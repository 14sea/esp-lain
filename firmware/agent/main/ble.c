/* The conversation over Bluetooth LE.
 *
 * The board is a peripheral with one service that works like a serial cable. It uses the UUIDs of the "Nordic UART
 * Service", so the usual serial terminal apps for telephones know it: the other side writes bytes to RX and gets
 * bytes from TX as notifications. main.c handles these bytes exactly like the bytes of the USB port.
 *
 * Security. Someone who can write to this service can run scripts on the board and can send the credentials, so:
 *   - The link must be encrypted and authenticated: LE Secure Connections pairing with a 6-digit code. Pairing
 *     without a code ("Just Works") and the old pairing methods are not accepted.
 *   - The board makes a new random code for each pairing and shows it on the USB console only. So the first pairing
 *     needs the USB port; after that the keys are in flash (NVS) and the device connects again without a code.
 *   - After PAIR_FAIL_MAX failed pairings, new pairings are refused until /ble pair is sent on the USB console.
 *   - A device that is already paired cannot pair again (somebody could use its address to delete the pairing).
 *     Send /ble forget first.
 *   - A connection that is not authenticated within AUTH_MS is closed. There is one connection at a time for this
 *     service. A second connection is possible for the peer link (peer.c): the board on that connection cannot
 *     use this service, and a device of this service cannot use that one.
 *
 * Wi-Fi and Bluetooth share one radio. A fast connection interval (7.5 to 15 ms) leaves almost no time for Wi-Fi
 * (measured in an earlier project), so the board asks for 50 to 100 ms again and again until the other side agrees,
 * and it advertises slowly.
 *
 * The functions of the Bluetooth stack call back in its own task. That task must not print (printing can wait for
 * the stack itself), so it puts lines into a queue and the console task prints them.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "ble.h"
#include "ble_int.h"

void ble_store_config_init(void);

#define TX_CAP (16 * 1024)      /* output that waits for the radio */
#define RX_CAP 4096
#define AUTH_MS 30000
#define PAIR_FAIL_MAX 5
#define ITVL_SLOW_MIN 40        /* connection interval that we want, in units of 1.25 ms: 50 ms */
#define ITVL_SLOW_MAX 80        /* 100 ms */
#define ITVL_TOO_FAST 24        /* below 30 ms we ask for a slower interval */
#define ADV_ITVL 400            /* in units of 0.625 ms: 250 ms */
#define MBUF_RESERVE 8          /* buffers that sending leaves free, so that writes of the other side still get in */

/* Nordic UART Service: 6E400001-B5A3-F393-E0A9-E50E24DCCA9E (RX = ...0002, TX = ...0003) */
#define NUS(n) BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, n, 0x00, 0x40, 0x6e)
static const ble_uuid128_t s_svc_uuid = NUS(1), s_rx_uuid = NUS(2), s_tx_uuid = NUS(3);

static uint16_t s_tx_handle;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_secure, s_subscribed, s_pairing, s_off, s_synced;
static volatile uint16_t s_mtu = 23, s_itvl;
static volatile int s_pair_fail;
static volatile int s_last_reason;     /* why the last connection ended (code of the Bluetooth stack), for /ble */
static volatile unsigned s_lost;        /* output bytes that were dropped */
static portMUX_TYPE s_lost_mux = portMUX_INITIALIZER_UNLOCKED;     /* the writer and the sender task change s_lost and s_stalled */
static volatile bool s_stalled;         /* the link did not take data for a long time: drop instead of waiting */
static uint8_t s_own_addr_type;
static char s_name[20], s_short[12];
static StreamBufferHandle_t s_tx, s_rx;
static QueueHandle_t s_events;
static esp_timer_handle_t s_auth_timer, s_sec_timer, s_itvl_timer;

static void advertise(void);

#define EVENT_LEN 144
#define event ble_note
void ble_note(const char *fmt, ...)
{
    char line[EVENT_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    xQueueSend(s_events, line, 0);      /* if the queue is full, the line is lost */
}

bool ble_event(char *buf, size_t cap)
{
    char line[EVENT_LEN];
    if (!s_events || xQueueReceive(s_events, line, 0) != pdTRUE)
        return false;
    snprintf(buf, cap, "%s", line);
    return true;
}

bool ble_ready(void)
{
    return s_conn != BLE_HS_CONN_HANDLE_NONE && s_secure && s_subscribed;
}

/* ---- Data ---- */
static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint8_t tmp[512];
    uint16_t len = 0;
    (void)attr;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
        return BLE_ATT_ERR_UNLIKELY;
    if (conn != s_conn || !s_secure)    /* the stack checks this already; this is the second lock */
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (OS_MBUF_PKTLEN(ctxt->om) > sizeof tmp)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (ble_hs_mbuf_to_flat(ctxt->om, tmp, sizeof tmp, &len) != 0)
        return BLE_ATT_ERR_UNLIKELY;
    if (xStreamBufferSpacesAvailable(s_rx) < len)       /* the console task is slow: the other side must try again */
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    xStreamBufferSend(s_rx, tmp, len, 0);
    return 0;
}

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = &s_rx_uuid.u,
                .access_cb = chr_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC |
                         BLE_GATT_CHR_F_WRITE_AUTHEN,
            },
            {
                .uuid = &s_tx_uuid.u,
                .access_cb = chr_access,
                .val_handle = &s_tx_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {0},
        },
    },
    {0},
};

size_t ble_read(char *buf, size_t cap)
{
    return s_rx ? xStreamBufferReceive(s_rx, buf, cap, 0) : 0;
}

void ble_write(const char *p, size_t n)
{
    size_t k;
    if (!ble_ready() || n == 0)
        return;
    if (s_stalled) {
        taskENTER_CRITICAL(&s_lost_mux);
        s_lost += (unsigned)n;
        taskEXIT_CRITICAL(&s_lost_mux);
        return;
    }
    while (n && ble_ready()) {      /* in pieces: one large write would wait until all of it fits */
        size_t piece = n > 512 ? 512 : n;
        k = xStreamBufferSend(s_tx, p, piece, pdMS_TO_TICKS(2000));
        if (k < piece) {    /* 16 KB wait already and nothing moved for 2 seconds */
            taskENTER_CRITICAL(&s_lost_mux);
            s_lost += (unsigned)(n - k);
            s_stalled = true;
            taskEXIT_CRITICAL(&s_lost_mux);
            return;
        }
        p += k;
        n -= k;
    }
}

/* Sends one piece as a notification. Returns false if the link is gone. */
static bool notify(const uint8_t *p, size_t n)
{
    int64_t t0 = esp_timer_get_time();
    for (;;) {
        struct os_mbuf *om;
        int rc;
        if (!ble_ready())
            return false;
        /* Flow control: when the buffers of the stack are full, the other side reads slowly, so we wait. */
        if (os_msys_num_free() < MBUF_RESERVE && esp_timer_get_time() - t0 < 5000000) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        om = ble_hs_mbuf_from_flat(p, (uint16_t)n);
        rc = om ? ble_gatts_notify_custom(s_conn, s_tx_handle, om) : BLE_HS_ENOMEM;    /* this call frees om */
        if (rc == 0)
            return true;
        if ((rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY) || esp_timer_get_time() - t0 > 5000000)
            return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void tx_task(void *arg)
{
    static uint8_t buf[512];
    (void)arg;
    for (;;) {
        size_t chunk = s_mtu > 23 ? (size_t)s_mtu - 3 : 20, n;
        if (chunk > sizeof buf)
            chunk = sizeof buf;
        n = xStreamBufferReceive(s_tx, buf, chunk, pdMS_TO_TICKS(500));
        if (n)
            notify(buf, n);     /* if the link is gone, the data is dropped: nobody listens */
        if (s_stalled && xStreamBufferIsEmpty(s_tx)) {
            char line[80];
            int k = snprintf(line, sizeof line, "\r\n[lain] bluetooth: %u bytes of output were lost\r\n", s_lost);
            if (ble_ready())
                notify((const uint8_t *)line, (size_t)k);
            taskENTER_CRITICAL(&s_lost_mux);
            s_lost = 0;
            s_stalled = false;
            taskEXIT_CRITICAL(&s_lost_mux);
        }
    }
}

/* ---- Connection ---- */
/* The three timers below run in the esp_timer task, and the timers of the Bluetooth host run there too. A function of
 * the host can wait for the controller. Thus a timer only puts an event into the queue of the host task, and the
 * work is done there. */
static struct ble_npl_event s_ev_auth, s_ev_sec, s_ev_itvl;
static void to_host(void *arg)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), arg);
}

static void auth_timeout(struct ble_npl_event *ev)
{
    uint16_t c = s_conn;
    (void)ev;
    if (c != BLE_HS_CONN_HANDLE_NONE && !s_secure)
        ble_gap_terminate(c, BLE_ERR_AUTH_FAIL);
}

/* A telephone does not always start the encryption by itself. Ask for it. */
static void ask_security(struct ble_npl_event *ev)
{
    uint16_t c = s_conn;
    (void)ev;
    if (c != BLE_HS_CONN_HANDLE_NONE && !s_secure && !s_pairing)
        ble_gap_security_initiate(c);
}

/* The other side decides the connection interval, and a request for a slower one is often refused or forgotten
 * after a reconnect. So this runs every second and asks again while the interval is too fast. */
static void itvl_keeper(struct ble_npl_event *ev)
{
    struct ble_gap_upd_params p = {.itvl_min = ITVL_SLOW_MIN, .itvl_max = ITVL_SLOW_MAX, .latency = 0, .supervision_timeout = 400};
    (void)ev;
    peer_tick();
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !s_secure || s_itvl >= ITVL_TOO_FAST)
        return;
    ble_gap_update_params(s_conn, &p);
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;
    int rc = 0;
    (void)arg;
    if (peer_listener_event(ev, &rc))       /* the connection of the peer link, when this board is its listener */
        return rc;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) {
            advertise();
            return 0;
        }
        if (peer_claim(ev->connect.conn_handle)) {
            advertise();
            return 0;
        }
        /* There is one console connection. The board of the peer link never gets it: its keys must not give it the
         * rights of this service. */
        if (s_off || s_conn != BLE_HS_CONN_HANDLE_NONE ||
            (ble_gap_conn_find(ev->connect.conn_handle, &d) == 0 && peer_is_addr(&d.peer_id_addr))) {
            ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        s_conn = ev->connect.conn_handle;
        s_secure = s_subscribed = s_pairing = false;
        s_mtu = 23;
        s_itvl = 0;
        if (ble_gap_conn_find(s_conn, &d) == 0)
            s_itvl = d.conn_itvl;
        esp_timer_stop(s_auth_timer);
        esp_timer_start_once(s_auth_timer, (uint64_t)AUTH_MS * 1000);
        esp_timer_stop(s_sec_timer);
        esp_timer_start_once(s_sec_timer, 2000000);
        advertise();        /* the peer link perhaps waits for its connection */
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        if (ev->disconnect.conn.conn_handle != s_conn) {       /* a connection that was refused above */
            advertise();
            return 0;
        }
        s_last_reason = ev->disconnect.reason;
        if (s_pairing && !s_secure)     /* the other side gave up or the pairing timed out */
            s_pair_fail++;
        if (s_secure)
            event("bluetooth: disconnected (reason 0x%x)", ev->disconnect.reason);
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_secure = s_subscribed = s_pairing = false;
        advertise();
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        /* key_size: the two sides agree on the key length without protection, so an attacker between them
         * could ask for a short key. Accept the full length only. */
        if (ev->enc_change.conn_handle != s_conn)
            return 0;
        /* The address is examined again here: before the encryption, a device can show a different address. */
        if (ev->enc_change.status == 0 && ble_gap_conn_find(ev->enc_change.conn_handle, &d) == 0 &&
            d.sec_state.encrypted && d.sec_state.authenticated && d.sec_state.key_size == 16 &&
            !peer_is_addr(&d.peer_id_addr)) {
            const uint8_t *a = d.peer_id_addr.val;
            if (s_pairing)
                s_pair_fail = 0;
            s_pairing = false;
            s_secure = true;
            event("bluetooth: %02x:%02x:%02x:%02x:%02x:%02x connected, link encrypted", a[5], a[4], a[3], a[2], a[1], a[0]);
        } else {
            if (s_pairing) {
                s_pair_fail++;
                s_pairing = false;
                event("bluetooth: pairing failed (%d of %d tries)", s_pair_fail, PAIR_FAIL_MAX);
            }
            ble_drop_weak_keys(ev->enc_change.conn_handle);
            ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_AUTH_FAIL);
        }
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        struct ble_sm_io io = {.action = ev->passkey.params.action};
        if (ev->passkey.conn_handle != s_conn) {
            ble_gap_terminate(ev->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
        } else if (s_pair_fail >= PAIR_FAIL_MAX) {
            event("bluetooth: too many failed pairings; send /ble pair here to allow a new one");
            ble_gap_terminate(ev->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
        } else if (io.action == BLE_SM_IOACT_DISP) {
            io.passkey = esp_random() % 1000000;
            s_pairing = true;
            ble_sm_inject_io(ev->passkey.conn_handle, &io);
            event("bluetooth: pairing code %06u (type it on the other device)", (unsigned)io.passkey);
        } else {        /* a pairing method without a code that the person reads here */
            ble_gap_terminate(ev->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
        }
        return 0;
    }

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        event("bluetooth: a paired device asked to pair again; send /ble forget here first if that is wanted");
        ble_gap_terminate(ev->repeat_pairing.conn_handle, BLE_ERR_AUTH_FAIL);  /* or the other side waits 30 seconds */
        return BLE_GAP_REPEAT_PAIRING_IGNORE;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.conn_handle == s_conn && ev->subscribe.attr_handle == s_tx_handle)
            s_subscribed = ev->subscribe.cur_notify;
        return 0;

    case BLE_GAP_EVENT_MTU:
        if (ev->mtu.conn_handle == s_conn)
            s_mtu = ev->mtu.value;
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ev->conn_update.conn_handle == s_conn && ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0)
            s_itvl = d.conn_itvl;
        return 0;

    default:
        return 0;
    }
}

static void advertise(void)
{
    struct ble_hs_adv_fields f = {0}, rsp = {0};
    struct ble_gap_adv_params p = {0};
    bool console = !s_off && s_conn == BLE_HS_CONN_HANDLE_NONE;
    int peer = peer_wants_adv();
    if (!s_synced)
        return;
    ble_gap_adv_stop();         /* what is wanted can be different from what runs */
    if (!console && !peer)
        return;
    /* 31 bytes: flags (3), the service (18) and a short name (10). The full name is in the scan response.
     * There is room for one service. A device of the console looks for the console service. The other board
     * of the peer link looks for the peer service only during a pairing; later it knows the address. */
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = peer == 2 || !console ? &peer_svc_uuid : &s_svc_uuid;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    f.name = (const uint8_t *)s_short;
    f.name_len = (uint8_t)strlen(s_short);
    f.name_is_complete = 0;
    if (ble_gap_adv_set_fields(&f) != 0)
        return;
    rsp.name = (const uint8_t *)s_name;
    rsp.name_len = (uint8_t)strlen(s_name);
    rsp.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = p.itvl_max = ADV_ITVL;
    ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
}

/* Two devices that cannot show and type a code (or a device that says so) pair without a code. The stack then
 * stores keys, and only after that this firmware sees the result and closes the connection. The keys give no
 * rights, but they use one of the few places in the key store, and the device counts as paired: it could not do
 * a correct pairing later. So they are deleted at once. */
void ble_drop_weak_keys(uint16_t conn)
{
    struct ble_gap_conn_desc d;
    if (ble_gap_conn_find(conn, &d) == 0 && d.sec_state.encrypted && (!d.sec_state.authenticated || d.sec_state.key_size != 16))
        ble_store_util_delete_peer(&d.peer_id_addr);
}

/* When the key store is full, the function of the stack (ble_store_util_status_rr) deletes the oldest pairing to
 * make room. A device in range could then remove the pairings of the owner with a few pairings without a code.
 * So a full store refuses new keys, and the owner must make room. */
static int store_status(struct ble_store_status_event *ev, void *arg)
{
    if (ev->event_code == BLE_STORE_EVENT_OVERFLOW && ev->overflow.obj_type != BLE_STORE_OBJ_TYPE_CCCD) {
        event("bluetooth: the key store is full (%d pairings); send /ble forget or /peer forget before a new pairing",
              (int)MYNEWT_VAL(BLE_STORE_MAX_BONDS));
        return BLE_HS_ESTORE_CAP;
    }
    return ble_store_util_status_rr(ev, arg);
}

void ble_advertise(void)
{
    advertise();
}

uint8_t ble_own_addr_type(void)
{
    return s_own_addr_type;
}

bool ble_synced(void)
{
    return s_synced;
}

bool ble_pair_locked(void)
{
    return s_pair_fail >= PAIR_FAIL_MAX;
}

void ble_pair_result(bool ok)
{
    if (ok)
        s_pair_fail = 0;
    else
        s_pair_fail++;
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_synced = true;
    advertise();
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_enable(bool on)
{
    s_off = !on;
    if (!s_synced)
        return;
    advertise();        /* off: the advertising stops, or it continues for the peer link only */
    if (!on && s_conn != BLE_HS_CONN_HANDLE_NONE)
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
}

int ble_forget(void)
{
    int n = 0;
    if (!s_synced)
        return 0;
    ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &n);
    ble_store_clear();
    peer_bonds_cleared();
    if (s_conn != BLE_HS_CONN_HANDLE_NONE)
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    return n;
}

void ble_allow_pairing(void)
{
    s_pair_fail = 0;
}

void ble_info(char *buf, size_t cap)
{
    int bonds = 0;
    if (s_synced)
        ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &bonds);
    /* ble_end: 0x213 = the other side closed the link, 0x208 = the link was lost, 0x23d = the keys of the two
     * sides do not match (delete the pairing on both sides and pair again) */
    snprintf(buf, cap, "ble=%s ble_itvl=%d ble_mtu=%d bonds=%d pair_fail=%d ble_end=0x%x",
             !s_synced ? "none" : s_off ? "off" : ble_ready() ? "up" : s_conn != BLE_HS_CONN_HANDLE_NONE ? "connecting" : "adv",
             s_conn == BLE_HS_CONN_HANDLE_NONE ? 0 : (int)(s_itvl * 5 / 4), (int)s_mtu, bonds, (int)s_pair_fail,
             (unsigned)s_last_reason);
}

/* The storage of a stream buffer can be in PSRAM; only its small control block must be in internal RAM. */
static StreamBufferHandle_t stream(size_t cap)
{
    static StaticStreamBuffer_t ctl[2];
    static int used;
    uint8_t *mem = heap_caps_malloc(cap + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return mem && used < 2 ? xStreamBufferCreateStatic(cap + 1, 1, mem, &ctl[used++]) : NULL;
}

void ble_init(void)
{
    const esp_timer_create_args_t ta = {.callback = to_host, .arg = &s_ev_auth, .name = "ble_auth"};
    const esp_timer_create_args_t sa = {.callback = to_host, .arg = &s_ev_sec, .name = "ble_sec"};
    const esp_timer_create_args_t ka = {.callback = to_host, .arg = &s_ev_itvl, .name = "ble_itvl"};
    uint8_t mac[6];
    s_events = xQueueCreate(6, EVENT_LEN);
    peer_init();
    s_tx = stream(TX_CAP);
    s_rx = stream(RX_CAP);
    if (!s_events || !s_tx || !s_rx || nimble_port_init() != ESP_OK) {
        event("bluetooth: cannot start (out of memory)");
        return;
    }
    ble_npl_event_init(&s_ev_auth, auth_timeout, NULL);
    ble_npl_event_init(&s_ev_sec, ask_security, NULL);
    ble_npl_event_init(&s_ev_itvl, itvl_keeper, NULL);
    esp_timer_create(&ta, &s_auth_timer);
    esp_timer_create(&sa, &s_sec_timer);
    esp_timer_create(&ka, &s_itvl_timer);
    esp_timer_start_periodic(s_itvl_timer, 1000000);
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    /* The advertising packet has room for 8 bytes of name beside the service UUID, so it carries the start of the
     * name ("lain-7ee"); the scan response carries all of it. firmware/blebridge looks for "lain-". */
    snprintf(s_name, sizeof s_name, "lain-%02x%02x", mac[4], mac[5]);
    snprintf(s_short, sizeof s_short, "%.8s", s_name);

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = store_status;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;     /* we show a code, the other side types it */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) != 0 || ble_gatts_add_svcs(s_svcs) != 0 ||
        ble_gatts_count_cfg(peer_svcs) != 0 || ble_gatts_add_svcs(peer_svcs) != 0) {
        event("bluetooth: cannot register the service");
        return;
    }
    ble_svc_gap_device_name_set(s_name);
    ble_store_config_init();
    xTaskCreatePinnedToCore(tx_task, "ble_tx", 3072, NULL, 5, NULL, 0);
    nimble_port_freertos_init(host_task);
}
