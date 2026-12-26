/* WiFi station + TLS. The same lesson as board_wifi.c of ramboot:
 *   - reconnect with exponential backoff, and never delay inside the event handler (use a one-shot timer)
 *   - set pmf_cfg.capable to true explicitly
 *   - turn off power saving (modem sleep makes the round-trip time almost 100 ms)
 * The difference: credentials are not built into the firmware. They come over serial, stay in RAM, and the driver does not store them in NVS.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_eap_client.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"
#include "net.h"

static const char *TAG = "net";
#define BIT_UP BIT0

static EventGroupHandle_t s_ev;
static esp_timer_handle_t s_retry;
static volatile bool s_have;
static bool s_started;
static int s_retries;
/* The Wi-Fi events, the console task and the agent task use these two texts: read and write them with the lock. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_ip[NET_IP_LEN] = "0.0.0.0";
static char s_err[NET_ERR_LEN] = "";

static void set_text(char *dst, size_t cap, const char *src)
{
    taskENTER_CRITICAL(&s_mux);
    strlcpy(dst, src, cap);
    taskEXIT_CRITICAL(&s_mux);
}

static const char *get_text(char *buf, size_t cap, const char *src)
{
    taskENTER_CRITICAL(&s_mux);
    strlcpy(buf, src, cap);
    taskEXIT_CRITICAL(&s_mux);
    return buf;
}
static struct {
    char ssid[33], identity[96], password[65];
    bool eap;
} s_cred;

static void retry_cb(void *arg)
{
    if (s_have)
        esp_wifi_connect();
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        int shift, delay;
        char err[NET_ERR_LEN];
        xEventGroupClearBits(s_ev, BIT_UP);
        set_text(s_ip, sizeof s_ip, "0.0.0.0");
        if (!s_have)
            return;
        snprintf(err, sizeof err, "disconnected, reason %d", d->reason);
        set_text(s_err, sizeof s_err, err);
        shift = s_retries < 5 ? s_retries : 5;
        s_retries++;
        delay = 1000 << shift;      /* 1 s, 2 s, ... up to 32 s */
        esp_timer_stop(s_retry);
        esp_timer_start_once(s_retry, (uint64_t)delay * 1000);
    }
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *e = data;
    char ip[NET_IP_LEN];
    snprintf(ip, sizeof ip, IPSTR, IP2STR(&e->ip_info.ip));
    set_text(s_ip, sizeof s_ip, ip);
    s_retries = 0;
    set_text(s_err, sizeof s_err, "");
    xEventGroupSetBits(s_ev, BIT_UP);
}

void net_init(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    const esp_timer_create_args_t targs = {.callback = retry_cb, .name = "wifi_retry"};
    esp_err_t err = nvs_flash_init();       /* only for the radio calibration data, no credentials are stored */
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    s_ev = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_set_hostname(esp_netif_create_default_wifi_sta(), "esp-lain");
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    s_started = true;
}

void net_forget(void)
{
    s_have = false;
    esp_timer_stop(s_retry);
    esp_wifi_disconnect();
    esp_wifi_sta_enterprise_disable();
    esp_eap_client_clear_identity();
    esp_eap_client_clear_username();
    esp_eap_client_clear_password();
    {
        wifi_config_t wc;
        memset(&wc, 0, sizeof wc);
        esp_wifi_set_config(WIFI_IF_STA, &wc);
    }
    memset(&s_cred, 0, sizeof s_cred);
}

bool net_copy_wifi(char *ssid, size_t scap, char *identity, size_t icap, char *password, size_t pcap, bool *eap)
{
    if (!s_have)
        return false;
    snprintf(ssid, scap, "%s", s_cred.ssid);
    snprintf(identity, icap, "%s", s_cred.eap ? s_cred.identity : "");
    snprintf(password, pcap, "%s", s_cred.password);
    *eap = s_cred.eap;
    return true;
}

bool net_set_wifi(const char *ssid, const char *identity, const char *password)
{
    esp_err_t e;
    wifi_config_t wc;
    net_forget();
    snprintf(s_cred.ssid, sizeof s_cred.ssid, "%s", ssid);
    snprintf(s_cred.password, sizeof s_cred.password, "%s", password);
    s_cred.eap = identity != NULL;
    if (identity)
        snprintf(s_cred.identity, sizeof s_cred.identity, "%s", identity);

    memset(&wc, 0, sizeof wc);
    memcpy(wc.sta.ssid, s_cred.ssid, strnlen(s_cred.ssid, sizeof wc.sta.ssid));
    wc.sta.pmf_cfg.capable = true;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    if (s_cred.eap) {
        wc.sta.threshold.authmode = WIFI_AUTH_WPA2_ENTERPRISE;
    } else {
        memcpy(wc.sta.password, s_cred.password, strnlen(s_cred.password, sizeof wc.sta.password));
        wc.sta.threshold.authmode = s_cred.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    }
    /* No ESP_ERROR_CHECK here: bad input from the console must not restart the board (it would lose the keys in RAM). */
    e = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof wc);
    if (e == ESP_OK && s_cred.eap) {
        /* PEAP/TTLS + MSCHAPv2, the same eduroam configuration as in earlier projects; the certificate of the RADIUS server is not checked */
        esp_eap_client_set_identity((const unsigned char *)s_cred.identity, (int)strlen(s_cred.identity));
        esp_eap_client_set_username((const unsigned char *)s_cred.identity, (int)strlen(s_cred.identity));
        esp_eap_client_set_password((const unsigned char *)s_cred.password, (int)strlen(s_cred.password));
        esp_eap_client_set_ttls_phase2_method(ESP_EAP_TTLS_PHASE2_MSCHAPV2);
        e = esp_wifi_sta_enterprise_enable();
    }
    if (e != ESP_OK) {
        net_forget();
        set_text(s_err, sizeof s_err, esp_err_to_name(e));
        return false;
    }
    s_retries = 0;
    set_text(s_err, sizeof s_err, "");
    s_have = true;
    esp_wifi_connect();
    return true;
}

bool net_has_wifi(void)
{
    return s_have;
}

bool net_up(void)
{
    return s_ev && (xEventGroupGetBits(s_ev) & BIT_UP) != 0;
}

bool net_wait_up(int timeout_ms)
{
    return s_ev && (xEventGroupWaitBits(s_ev, BIT_UP, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms)) & BIT_UP) != 0;
}

const char *net_ip(char buf[NET_IP_LEN])
{
    return get_text(buf, NET_IP_LEN, s_ip);
}

int net_rssi(void)
{
    wifi_ap_record_t ap;
    return (net_up() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : 0;
}

const char *net_last_error(char buf[NET_ERR_LEN])
{
    return get_text(buf, NET_ERR_LEN, s_err);
}

int net_scan(void (*fn)(void *ud, const char *ssid, int rssi, bool enterprise), void *ud)
{
    wifi_scan_config_t sc = {.show_hidden = false};
    wifi_ap_record_t *recs;
    uint16_t n = 0, i, j;
    esp_timer_stop(s_retry);        /* during the scan, do not let a reconnect interrupt it */
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) {
        if (s_have && !net_up())    /* the timer for the next try was stopped above: connect now */
            esp_wifi_connect();
        return -1;
    }
    esp_wifi_scan_get_ap_num(&n);
    if (n > 40)
        n = 40;
    recs = calloc(n ? n : 1, sizeof *recs);
    if (!recs) {
        esp_wifi_clear_ap_list();
        if (s_have && !net_up())
            esp_wifi_connect();
        return -1;
    }
    esp_wifi_scan_get_ap_records(&n, recs);
    for (i = 0; i < n; i++) {
        for (j = 0; j < i; j++)
            if (strcmp((char *)recs[i].ssid, (char *)recs[j].ssid) == 0)
                break;
        if (j == i && recs[i].ssid[0])
            fn(ud, (char *)recs[i].ssid, recs[i].rssi, recs[i].authmode == WIFI_AUTH_WPA2_ENTERPRISE);
    }
    free(recs);
    if (s_have && !net_up())
        esp_wifi_connect();
    return n;
}

/* ================= TLS ================= */

static esp_tls_t *s_tls;
static int (*s_idle)(void);
static int (*s_stop)(void);
#define READ_TIMEOUT_US (180 * 1000000LL)
#define WRITE_TIMEOUT_US (60 * 1000000LL)

void net_set_idle(int (*fn)(void))
{
    s_idle = fn;
}

void net_set_stop(int (*fn)(void))
{
    s_stop = fn;
}

static int tls_open(void *ud, const char *host, int port)
{
    esp_tls_cfg_t cfg = {.crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 20000};
    struct timeval tv = {.tv_sec = 180}, tvs = {.tv_sec = 5};
    int fd;
    if (!net_wait_up(15000)) {
        ESP_LOGW(TAG, "no network");
        return -1;
    }
    s_tls = esp_tls_init();
    if (!s_tls)
        return -1;
    if (esp_tls_conn_new_sync(host, (int)strlen(host), port, &cfg, s_tls) != 1) {
        esp_tls_conn_destroy(s_tls);
        s_tls = NULL;
        return -1;
    }
    /* the server sends a heartbeat while the model thinks for a long time; this timeout only guards against a connection that breaks silently */
    if (esp_tls_get_conn_sockfd(s_tls, &fd) == ESP_OK) {
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        /* a write that cannot continue comes back after 5 seconds, so that tls_write can look at the stop request */
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tvs, sizeof tvs);
    }
    return 0;
}

static int tls_write(void *ud, const void *data, size_t len)
{
    const char *p = data;
    int64_t give_up = esp_timer_get_time() + WRITE_TIMEOUT_US;
    while (len) {
        int n = esp_tls_conn_write(s_tls, p, len);
        if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
            /* the other side does not take data: stop when the user wants to, or after a long time */
            if ((s_stop && s_stop()) || esp_timer_get_time() > give_up)
                return -1;
            vTaskDelay(1);
            continue;
        }
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

/* Waits for data in short steps and calls the idle function between them: the background tasks of scripts run
 * while the model thinks. The server sends a heartbeat during a long wait; the timeout only guards against a
 * connection that breaks silently. A stop request of the user ends the wait: the harness sees a failed read,
 * asks its poll function and reports "interrupted". */
static int tls_read(void *ud, void *buf, size_t cap)
{
    int64_t give_up = esp_timer_get_time() + READ_TIMEOUT_US;
    for (;;) {
        int n, fd = -1, wait = s_idle ? s_idle() : -1;
        if (esp_tls_get_bytes_avail(s_tls) <= 0 && esp_tls_get_conn_sockfd(s_tls, &fd) == ESP_OK && fd >= 0) {
            fd_set r;
            struct timeval tv;
            if (wait < 0 || wait > 1000)
                wait = 1000;
            if (wait < 10)
                wait = 10;
            tv.tv_sec = wait / 1000;
            tv.tv_usec = (wait % 1000) * 1000;
            FD_ZERO(&r);
            FD_SET(fd, &r);
            if (select(fd + 1, &r, NULL, NULL, &tv) == 0) {
                if (esp_timer_get_time() > give_up || (s_stop && s_stop()))
                    return -1;
                continue;
            }
        }
        n = esp_tls_conn_read(s_tls, buf, cap);
        if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
            if (esp_timer_get_time() > give_up || (s_stop && s_stop()))
                return -1;
            continue;
        }
        return n < 0 ? -1 : n;
    }
}

/* For the harness when it keeps a connection open: the last bytes of a response, with a short wait */
static int tls_read_ms(void *ud, void *buf, size_t cap, int ms)
{
    int n, fd = -1;
    if (!s_tls)
        return -1;
    if (esp_tls_get_bytes_avail(s_tls) <= 0) {
        fd_set r;
        struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
        if (esp_tls_get_conn_sockfd(s_tls, &fd) != ESP_OK || fd < 0)
            return -1;
        FD_ZERO(&r);
        FD_SET(fd, &r);
        if (select(fd + 1, &r, NULL, NULL, &tv) == 0)
            return -2;
    }
    n = esp_tls_conn_read(s_tls, buf, cap);
    if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE)
        return -2;
    return n < 0 ? -1 : n;
}

static void tls_close(void *ud)
{
    if (s_tls) {
        esp_tls_conn_destroy(s_tls);
        s_tls = NULL;
    }
}

void net_transport(ag_Transport *t)
{
    t->ud = NULL;
    t->open = tls_open;
    t->write = tls_write;
    t->read = tls_read;
    t->close = tls_close;
    t->read_ms = tls_read_ms;
}
