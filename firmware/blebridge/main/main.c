/* Bridge for the Bluetooth conversation: USB serial port <-> Bluetooth LE.
 *
 * For a computer that has no Bluetooth LE. Put this firmware on a second ESP32-S3 board and connect its native
 * USB port to the computer. The board looks for an esp-lain board (it advertises the Nordic UART Service and a
 * name that starts with "lain-"), connects, and then moves bytes in the two directions:
 *   - a line from the computer goes to the esp-lain board; the byte 0x03 (Ctrl-C) goes at once
 *   - what the esp-lain board sends goes to the computer unchanged
 *
 * Lines that start with '@' stay between this board and the computer:
 *   computer -> bridge:  @status   @ping   @scan (look for a board again)   @passkey <6 digits>
 *                        @drop (close the connection)   @unpair (delete the pairing keys)   @reboot
 *                        @test_itvl <n> (a test of the other board: change the connection interval to
 *                        n x 1.25 ms; the other board must ask for a slow interval again)
 *                        @test_noauth (a test of the other board: the next connection does not ask for
 *                        encryption and tries to write; the answer is "@test write status=..", not 0 if refused)
 *   bridge -> computer:  @boot ..   @up peer=.. mtu=..   @down reason=..   @passkey?   @hold <why>
 *                        @status ..   @pong   @ok ..   @err ..
 *
 * Pairing: the esp-lain board shows a 6-digit code on its USB console. This board sends "@passkey?" and the
 * computer answers "@passkey <code>". The keys go to NVS, so the next connection needs no code.
 * After a failed pairing the bridge waits ("@hold") for "@scan": the other board counts failed pairings and locks
 * after a few, so the bridge must not try again and again by itself. A link that only breaks (the other board was
 * reset or is out of range) is not a failed pairing: the bridge looks for the board again.
 *
 * Old keys. If the other board deleted its pairings, the Bluetooth stack of ESP-IDF starts a new pairing by itself
 * and keeps our old keys. Its key store then has a defect: new keys for a device that already has an entry change
 * only the copy in RAM, not the copy in flash (it writes only if the number of entries changed), so after a reset
 * the old keys come back and the link fails. So the bridge deletes its old entry when a new pairing starts.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/usb_serial_jtag.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "services/gap/ble_svc_gap.h"

void ble_store_config_init(void);

#define VERSION "0.3"
#define LINE_MAX_LEN 4200       /* the esp-lain firmware takes lines of up to 4095 bytes */
#define NAME_PREFIX "lain-"

/* Nordic UART Service: 6E400001-B5A3-F393-E0A9-E50E24DCCA9E (RX = ...0002, TX = ...0003) */
#define NUS(n) BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, n, 0x00, 0x40, 0x6e)
static const ble_uuid128_t s_svc_uuid = NUS(1), s_rx_uuid = NUS(2), s_tx_uuid = NUS(3);

/* Connection interval 50 to 100 ms: the other board uses the same radio for Wi-Fi, and a fast interval leaves
 * almost no time for that. Supervision timeout 4 s. */
static const struct ble_gap_conn_params s_conn_params = {
    .scan_itvl = 0x0010, .scan_window = 0x0010,
    .itvl_min = 40, .itvl_max = 80, .latency = 0,
    .supervision_timeout = 400, .min_ce_len = 0, .max_ce_len = 0,
};

static uint8_t s_own_addr_type;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_svc_start, s_svc_end, s_rx_handle, s_tx_handle, s_tx_def, s_tx_end, s_cccd;
static volatile bool s_ready, s_hold, s_want_passkey, s_pairing, s_synced;
static int s_key_fail;          /* links in a row that broke while the stored keys were in use */
static volatile uint16_t s_mtu = 23, s_itvl;
static char s_peer[18] = "-";
static SemaphoreHandle_t s_wr_done, s_usb_lock;
static volatile int s_wr_status;
static bool s_mid_line;         /* the last byte to the computer was not a line end */
static volatile int s_test_noauth;      /* test: 1 = the next connection does not ask for encryption, 2 = it runs now */

static void scan(void);
static int gap_event(struct ble_gap_event *ev, void *arg);

/* ---- To the computer ---- */
static void usb_raw(const char *s, size_t n)
{
    /* If the computer does not read the port, drop the data after 50 ms; the Bluetooth task must not stop here. */
    usb_serial_jtag_write_bytes(s, n, pdMS_TO_TICKS(50));
}

static void usb_data(const char *s, size_t n)
{
    xSemaphoreTake(s_usb_lock, portMAX_DELAY);
    usb_raw(s, n);
    s_mid_line = s[n - 1] != '\n';
    xSemaphoreGive(s_usb_lock);
}

static void usb_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void usb_printf(const char *fmt, ...)
{
    char buf[200];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int)sizeof buf - 2)
        n = sizeof buf - 2;
    buf[n++] = '\n';
    xSemaphoreTake(s_usb_lock, portMAX_DELAY);
    if (s_mid_line)             /* our line must not join a half line of the other board */
        usb_raw("\n", 1);
    s_mid_line = false;
    usb_raw(buf, (size_t)n);
    xSemaphoreGive(s_usb_lock);
}

/* ---- Find the service, then ask for notifications ---- */
static void give_up(uint16_t conn, const char *why, int status)
{
    usb_printf("@err %s status=%d", why, status);
    ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

static int on_test_written(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    usb_printf("@test write status=%d", err->status);
    return 0;
}

static int on_subscribed(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    (void)attr;
    (void)arg;
    if (err->status != 0) {
        give_up(conn, "subscribe", err->status);
        return 0;
    }
    if (s_test_noauth) {        /* the link is not encrypted: the other board must refuse this write */
        usb_printf("@test subscribed_without_encryption");
        if (ble_gattc_write_flat(conn, s_rx_handle, "/status\n", 8, on_test_written, NULL) != 0)
            usb_printf("@test write status=-1");
        return 0;
    }
    s_ready = true;
    s_key_fail = 0;
    usb_printf("@up peer=%s mtu=%u itvl=%d", s_peer, s_mtu, (int)(s_itvl * 5 / 4));
    return 0;
}

static int on_dsc(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc, void *arg)
{
    static const uint8_t on[2] = {1, 0};
    (void)chr_val_handle;
    (void)arg;
    if (err->status == 0) {
        if (ble_uuid_cmp(&dsc->uuid.u, BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16)) == 0)
            s_cccd = dsc->handle;
        return 0;
    }
    if (err->status != BLE_HS_EDONE || !s_cccd)
        give_up(conn, "no_notify_switch", err->status);
    else if (ble_gattc_write_flat(conn, s_cccd, on, sizeof on, on_subscribed, NULL) != 0)
        give_up(conn, "subscribe", -1);
    return 0;
}

static int on_chr(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg)
{
    (void)arg;
    if (err->status == 0) {
        if (ble_uuid_cmp(&chr->uuid.u, &s_rx_uuid.u) == 0) {
            s_rx_handle = chr->val_handle;
        } else if (ble_uuid_cmp(&chr->uuid.u, &s_tx_uuid.u) == 0) {
            s_tx_handle = chr->val_handle;
            s_tx_def = chr->def_handle;
        }
        if (s_tx_def && chr->def_handle > s_tx_def && s_tx_end == s_svc_end)    /* TX ends where the next one starts */
            s_tx_end = chr->def_handle - 1;
        return 0;
    }
    if (err->status != BLE_HS_EDONE || !s_rx_handle || !s_tx_handle)
        give_up(conn, "peer_lacks_characteristics", err->status);
    else if (ble_gattc_disc_all_dscs(conn, s_tx_handle, s_tx_end, on_dsc, NULL) != 0)
        give_up(conn, "discovery", -1);
    return 0;
}

static int on_svc(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg)
{
    (void)arg;
    if (err->status == 0) {
        s_svc_start = svc->start_handle;
        s_svc_end = s_tx_end = svc->end_handle;
        return 0;
    }
    if (err->status != BLE_HS_EDONE || !s_svc_start)
        give_up(conn, "peer_lacks_service", err->status);
    else if (ble_gattc_disc_all_chrs(conn, s_svc_start, s_svc_end, on_chr, NULL) != 0)
        give_up(conn, "discovery", -1);
    return 0;
}

/* ---- Connection ---- */
static bool is_lain_board(const struct ble_gap_disc_desc *d)
{
    struct ble_hs_adv_fields f;
    int i;
    if (d->event_type != BLE_HCI_ADV_RPT_EVTYPE_ADV_IND)
        return false;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data) != 0)
        return false;
    if (f.name_len < strlen(NAME_PREFIX) || memcmp(f.name, NAME_PREFIX, strlen(NAME_PREFIX)) != 0)
        return false;
    for (i = 0; i < f.num_uuids128; i++)
        if (ble_uuid_cmp(&f.uuids128[i].u, &s_svc_uuid.u) == 0)
            return true;
    return false;
}

/* When this bridge has keys, it connects only to the board that the keys are for. Without this, a second esp-lain
 * board in range can be seen first: the bridge then starts a new pairing with it, the pairing fails, and that
 * board counts a failed pairing. A bridge without keys takes the first esp-lain board that it sees. */
static bool is_wanted(const ble_addr_t *a)
{
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
    int n = 0, i;
    if (ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) != 0 || n == 0)
        return true;
    for (i = 0; i < n; i++)
        if (ble_addr_cmp(&peers[i], a) == 0)
            return true;
    return false;
}

static void connect_to(const struct ble_gap_disc_desc *d)
{
    const uint8_t *a = d->addr.val;
    if (ble_gap_disc_cancel() != 0)
        return;
    snprintf(s_peer, sizeof s_peer, "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    if (ble_gap_connect(s_own_addr_type, &d->addr, 10000, &s_conn_params, gap_event, NULL) != 0)
        scan();
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        if (is_lain_board(&ev->disc) && is_wanted(&ev->disc.addr))
            connect_to(&ev->disc);
        return 0;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        scan();
        return 0;

    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) {
            scan();
            return 0;
        }
        s_conn = ev->connect.conn_handle;
        s_mtu = 23;
        s_pairing = false;
        s_svc_start = s_svc_end = s_rx_handle = s_tx_handle = s_tx_def = s_tx_end = s_cccd = 0;
        if (ble_gap_conn_find(s_conn, &d) == 0)
            s_itvl = d.conn_itvl;
        ble_gap_set_data_len(s_conn, 251, 2120);        /* long packets: one notification in one radio packet */
        ble_gattc_exchange_mtu(s_conn, NULL, NULL);
        if (s_test_noauth) {
            s_test_noauth = 2;
            if (ble_gattc_disc_svc_by_uuid(s_conn, &s_svc_uuid.u, on_svc, NULL) != 0)
                give_up(s_conn, "discovery", -1);
            return 0;
        }
        /* Encryption first: the other board refuses writes before the link is authenticated. */
        ble_gap_security_initiate(s_conn);
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        s_want_passkey = false;
        if (ev->enc_change.status == 0 && ble_gap_conn_find(ev->enc_change.conn_handle, &d) == 0 &&
            d.sec_state.encrypted && d.sec_state.authenticated && d.sec_state.key_size == 16) {
            if (ble_gattc_disc_svc_by_uuid(ev->enc_change.conn_handle, &s_svc_uuid.u, on_svc, NULL) != 0)
                give_up(ev->enc_change.conn_handle, "discovery", -1);
        } else {
            /* The other board has no keys for us any more (somebody sent /ble forget there): our keys are useless. */
            if (ev->enc_change.status == BLE_HS_ERR_HCI_BASE + BLE_ERR_PINKEY_MISSING &&
                ble_gap_conn_find(ev->enc_change.conn_handle, &d) == 0) {
                ble_store_util_delete_peer(&d.peer_id_addr);
                usb_printf("@err peer_lost_keys local_keys_deleted");
            } else {
                /* Stop only if this was a pairing that failed (a wrong code, no code in time). If the link broke
                 * while stored keys were in use, the other board was reset or went away: try again. */
                int st = ev->enc_change.status;
                usb_printf("@err encryption status=%d", st);
                if (s_pairing || (st >= BLE_HS_ERR_SM_US_BASE && st < BLE_HS_ERR_SM_PEER_BASE + 0x100)) {
                    s_hold = true;
                } else if (++s_key_fail >= 3) {
                    /* Three times in a row: most probably the two boards hold different keys. Send @unpair here
                     * and /ble forget on the USB console of the other board, then pair again. */
                    usb_printf("@err stored_keys_do_not_work");
                    s_key_fail = 0;
                    s_hold = true;
                }
            }
            ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_AUTH_FAIL);
        }
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        s_pairing = true;
        if (ble_gap_conn_find(ev->passkey.conn_handle, &d) == 0)       /* see "Old keys" at the top */
            ble_store_util_delete_peer(&d.peer_id_addr);
        if (ev->passkey.params.action == BLE_SM_IOACT_INPUT) {
            s_want_passkey = true;
            usb_printf("@passkey?");
        } else {
            usb_printf("@err pairing_method action=%d", ev->passkey.params.action);
            s_hold = true;
            ble_gap_terminate(ev->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
        }
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0)
            ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;

    case BLE_GAP_EVENT_NOTIFY_RX:
        if (ev->notify_rx.attr_handle == s_tx_handle) {
            static uint8_t buf[520];
            uint16_t n = 0;
            if (ble_hs_mbuf_to_flat(ev->notify_rx.om, buf, sizeof buf, &n) == 0 && n)
                usb_data((const char *)buf, n);
        }
        return 0;

    case BLE_GAP_EVENT_MTU:
        s_mtu = ev->mtu.value;
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0)
            s_itvl = d.conn_itvl;
        return 0;

    case BLE_GAP_EVENT_DISCONNECT: {
        bool was_ready = s_ready;
        if (s_want_passkey)             /* the pairing ended without a code */
            s_hold = true;
        s_ready = s_want_passkey = false;
        if (s_test_noauth == 2) {
            usb_printf("@test closed reason=0x%x", ev->disconnect.reason);
            s_test_noauth = 0;
            s_hold = true;
        }
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_wr_status = BLE_HS_ENOTCONN;
        xSemaphoreGive(s_wr_done);      /* the USB task perhaps waits for the answer to a write */
        if (was_ready)
            usb_printf("@down reason=0x%x", ev->disconnect.reason);
        else if (!s_hold && ev->disconnect.reason == BLE_HS_ERR_HCI_BASE + BLE_ERR_AUTH_FAIL) {
            /* The other board closed the link for a security reason: it holds old keys for this bridge (send
             * /ble forget on its USB console), or it is locked after failed pairings (send /ble pair there). */
            usb_printf("@err refused_by_board");
            s_hold = true;
        }
        if (s_hold)
            usb_printf("@hold send @scan to try again");
        scan();
        return 0;
    }

    default:
        return 0;
    }
}

static void scan(void)
{
    struct ble_gap_disc_params p = {0};
    if (!s_synced || s_hold || s_conn != BLE_HS_CONN_HANDLE_NONE)
        return;
    /* No filter for duplicates: the filter keeps an address that was seen one time, so a board that changed what it
     * advertises (new firmware, a new name) would stay invisible until this bridge starts again. */
    p.filter_duplicates = 0;
    p.passive = 1;
    ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, gap_event, NULL);
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_synced = true;
    scan();
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---- From the computer ---- */
static int on_written(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    s_wr_status = err->status;
    xSemaphoreGive(s_wr_done);
    return 0;
}

/* Sends in pieces that fit the link; each piece waits for its answer, so the order is kept and nothing is lost.
 * If the other board has no room for the moment, the piece is sent again for up to 3 seconds. */
static bool ble_send(const char *s, size_t n, char *why, size_t why_len)
{
    int64_t t0 = esp_timer_get_time();
    while (n) {
        size_t chunk = s_mtu > 23 ? (size_t)s_mtu - 3 : 20;
        int rc;
        if (!s_ready) {
            snprintf(why, why_len, "not_connected");
            return false;
        }
        if (chunk > n)
            chunk = n;
        xSemaphoreTake(s_wr_done, 0);
        rc = ble_gattc_write_flat(s_conn, s_rx_handle, s, (uint16_t)chunk, on_written, NULL);
        if (rc == 0 && xSemaphoreTake(s_wr_done, pdMS_TO_TICKS(5000)) != pdTRUE) {
            snprintf(why, why_len, "timeout");
            return false;
        }
        if (rc == 0)
            rc = s_wr_status;
        if (rc == 0) {
            s += chunk;
            n -= chunk;
            t0 = esp_timer_get_time();
        } else if ((rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY || rc == BLE_HS_ERR_ATT_BASE + BLE_ATT_ERR_INSUFFICIENT_RES) &&
                   esp_timer_get_time() - t0 < 3000000) {
            vTaskDelay(pdMS_TO_TICKS(20));
        } else {
            snprintf(why, why_len, "status=%d", rc);
            return false;
        }
    }
    return true;
}

static void local_cmd(const char *line)
{
    if (strcmp(line, "@ping") == 0) {
        usb_printf("@pong");
    } else if (strcmp(line, "@status") == 0) {
        int8_t rssi = 0;
        int bonds = 0;
        uint8_t m[6];
        if (s_conn != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_conn_rssi(s_conn, &rssi);
        ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &bonds);
        esp_read_mac(m, ESP_MAC_WIFI_STA);
        usb_printf("@status bridge=%s ready=%d hold=%d passkey=%d peer=%s mtu=%u itvl=%d rssi=%d bonds=%d uptime=%lld "
                   "mac=%02x:%02x:%02x:%02x:%02x:%02x",
                   VERSION, (int)s_ready, (int)s_hold, (int)s_want_passkey, s_conn != BLE_HS_CONN_HANDLE_NONE ? s_peer : "-",
                   s_mtu, s_conn != BLE_HS_CONN_HANDLE_NONE ? (int)(s_itvl * 5 / 4) : 0, rssi, bonds,
                   esp_timer_get_time() / 1000000, m[0], m[1], m[2], m[3], m[4], m[5]);
    } else if (strcmp(line, "@scan") == 0) {
        s_hold = false;
        scan();
        usb_printf("@ok scanning");
    } else if (strncmp(line, "@passkey ", 9) == 0) {
        struct ble_sm_io io = {.action = BLE_SM_IOACT_INPUT, .passkey = (uint32_t)strtoul(line + 9, NULL, 10)};
        if (!s_want_passkey || s_conn == BLE_HS_CONN_HANDLE_NONE)
            usb_printf("@err no_pairing_in_progress");
        else if (strlen(line + 9) != 6 || strspn(line + 9, "0123456789") != 6)
            usb_printf("@err the code has 6 digits");
        else {
            s_want_passkey = false;
            usb_printf(ble_sm_inject_io(s_conn, &io) == 0 ? "@ok passkey" : "@err passkey_not_accepted");
        }
    } else if (strcmp(line, "@unpair") == 0) {
        ble_store_clear();
        if (s_conn != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        usb_printf("@ok unpaired");
    } else if (strncmp(line, "@test_itvl ", 11) == 0) {
        int v = atoi(line + 11);
        struct ble_gap_upd_params p = {.itvl_min = (uint16_t)v, .itvl_max = (uint16_t)v, .latency = 0, .supervision_timeout = 400};
        if (v < 6 || v > 800 || s_conn == BLE_HS_CONN_HANDLE_NONE)
            usb_printf("@err usage: @test_itvl 6..800, with a connection");
        else
            usb_printf("@ok test_itvl rc=%d", ble_gap_update_params(s_conn, &p));
    } else if (strcmp(line, "@test_noauth") == 0) {
        s_test_noauth = 1;
        s_hold = false;
        if (s_conn != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        else
            scan();
        usb_printf("@ok test_noauth");
    } else if (strcmp(line, "@drop") == 0) {
        if (s_conn != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
        usb_printf("@ok dropping");
    } else if (strcmp(line, "@reboot") == 0) {
        usb_printf("@ok rebooting");
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    } else {
        usb_printf("@err unknown_local_cmd");
    }
}

static void usb_task(void *arg)
{
    static char line[LINE_MAX_LEN + 2];
    size_t len = 0;
    bool overflow = false;
    char why[24];
    (void)arg;
    for (;;) {
        uint8_t buf[256];
        int n = usb_serial_jtag_read_bytes(buf, sizeof buf, portMAX_DELAY), i;
        for (i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == 3) {               /* Ctrl-C: do not wait for the end of the line */
                if (s_ready)
                    ble_send(&c, 1, why, sizeof why);
                continue;
            }
            if (c == '\r')
                continue;
            if (c != '\n') {
                if (len < LINE_MAX_LEN)
                    line[len++] = c;
                else
                    overflow = true;
                continue;
            }
            if (overflow) {
                usb_printf("@err line_too_long");
            } else if (len && line[0] == '@') {
                line[len] = 0;
                local_cmd(line);
            } else if (len) {
                line[len] = '\n';
                if (!ble_send(line, len + 1, why, sizeof why))
                    usb_printf("@err write_failed %s", why);
            }
            memset(line, 0, len);       /* the line may be a key or a password */
            len = 0;
            overflow = false;
        }
        memset(buf, 0, sizeof buf);
    }
}

void app_main(void)
{
    usb_serial_jtag_driver_config_t ucfg = {.rx_buffer_size = 8192, .tx_buffer_size = 8192};
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    s_wr_done = xSemaphoreCreateBinary();
    s_usb_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&ucfg));

    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_KEYBOARD_ONLY;     /* the other board shows a code, the person types it here */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_svc_gap_init();
    ble_svc_gap_device_name_set("lain-bridge");
    ble_store_config_init();
    nimble_port_freertos_init(host_task);

    xTaskCreate(usb_task, "usb_rx", 6144, NULL, 5, NULL);
    usb_printf("@boot bridge=%s", VERSION);
}
