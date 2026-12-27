/* HTTPS requests for scripts, and the key for the speech services.
 *
 * A script sends one request and gets one response: https.request. The connection is the one of the script, not the
 * one that the harness has to the API of the model, and it stays open for some time, because the start of a TLS
 * connection takes 1 to 2 seconds on this chip. The body of a request can come from a block of dma.alloc, and the
 * body of a response can go into one: sound that a script recorded or will play does not go through the memory of
 * the interpreter (2 MB).
 *
 * A response in pieces (the option stream). A speech service sends sound at approximately the speed at which it is
 * played, so a script that waits for the full response starts to play some seconds late. With stream = true,
 * https.request returns when the headers of the response are complete, and the script gets the body with calls to
 * https.more while it plays the first part. There is no second task for this: the script calls https.more between
 * its other work, and the TCP stack holds the bytes that came in the meantime. https.cancel, a different request, or
 * the end of the script run closes the connection, so the part that nobody wants is not downloaded.
 *
 * The speech key. The model has no sound input or output, so a script that wants speech uses a service: speech to
 * text and text to speech. That service has its own key, and the owner gives it with the command /speechkey. The key
 * is in RAM only, as the key of the model is. A script never gets it: a script asks for it with key = "speech", and
 * the firmware puts it into the request, and only for the addresses in the table `s_paid`. The key of one provider
 * thus never goes to another host.
 *
 * Costs. A request with the key costs money. The firmware has the prices of the addresses in the table, adds an
 * estimate to the spending total of the harness (board_spend), and refuses a request when the main program says that
 * there is no room (board_spend_ok): the cap, or the amount that the owner permitted for scripts that work by
 * themselves. The estimate is added when the request is sent, not when the response is complete: a script that the
 * time limit stops in the middle of a response has possibly made a cost. It is corrected when the response shows the
 * real amount. The prices are the list prices of 2026-12; a discount makes the real cost lower than the estimate.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "lwip/sockets.h"
#include "board.h"
#include "httpc.h"
#include "net.h"

#define KEEP_MS 50000                   /* an idle connection is used again within this time */
#define HEAD_CAP 3072                   /* request line and headers */
#define RX_CAP 4096
#define PARTS 8
#define STR_DEFAULT (64 * 1024)
#define STR_MAX (512 * 1024)
#define BODY_MAX (8 * 1024 * 1024)
#define TIMEOUT_DEFAULT 30000
#define TIMEOUT_MAX 300000
#define SLICE_MS 50                     /* the longest wait between two checks of the time limit */
#define MORE_WAIT_MAX 1000              /* the longest wait of one https.more call */
#define MORE_BYTES_MAX (64 * 1024)      /* one https.more call reads this much at most, then the script gets control again */

/* ---- The speech key and the addresses that get it ---- */

enum { K_ASR = 1, K_TTS };
static const struct {
    const char *host, *path;
    int kind;
} s_paid[] = {
    {"api.deepseek.com", "/v1/tools/asr", K_ASR},
    {"api.deepseek.com", "/v1/tools/tts", K_TTS},
};
#define PRICE_TTS_CHAR 45000            /* nano-USD for one character: 0.45 USD for 10,000 characters */
#define PRICE_ASR_MS 33                 /* nano-USD for one millisecond of sound: 0.116 USD for one hour, rounded up */
#define ASR_MAX_MS 120000               /* the service takes 120 seconds of sound in one request */

static char s_skey[200];
static portMUX_TYPE s_key_mux = portMUX_INITIALIZER_UNLOCKED;   /* the console task writes the key, the agent task reads it */

const char *https_set_speech_key(const char *key)
{
    size_t i, n = strlen(key);
    if (n < 20 || n >= sizeof s_skey)
        return "that does not look like an API key";
    for (i = 0; i < n; i++)             /* it goes into a header line: no spaces, no control characters */
        if (key[i] <= ' ' || key[i] >= 127)
            return "that does not look like an API key";
    if (strncmp(key, "sk-ant-", 7) == 0)
        return "this is a key for the Claude API; the speech key is for " "api.deepseek.com";
    taskENTER_CRITICAL(&s_key_mux);
    memcpy(s_skey, key, n + 1);
    taskEXIT_CRITICAL(&s_key_mux);
    return NULL;
}

void https_forget_speech_key(void)
{
    taskENTER_CRITICAL(&s_key_mux);
    memset(s_skey, 0, sizeof s_skey);
    taskEXIT_CRITICAL(&s_key_mux);
}

bool https_has_speech_key(void)
{
    return s_skey[0] != 0;
}

void https_copy_speech_key(char *dst, size_t cap)
{
    taskENTER_CRITICAL(&s_key_mux);
    snprintf(dst, cap, "%s", s_skey);
    taskEXIT_CRITICAL(&s_key_mux);
}

/* The number of characters that the speech service counts for the JSON body of a request: the characters of the
 * string "text" of the object, and a character outside ASCII counts 2. If the body is not such an object, all its
 * characters are counted: an estimate that is too high is better than one that is too low. */
static int64_t count_chars(const char *s, const char *end, bool until_quote, const char **after)
{
    int64_t n = 0;
    while (s < end && !(until_quote && *s == '"')) {
        unsigned char c = (unsigned char)*s++;
        if (until_quote && c == '\\' && s < end) {
            if (*s == 'u' && end - s >= 5) {    /* \uXXXX: ASCII only if the first three digits are 0 and the next is below 8 */
                n += s[1] == '0' && s[2] == '0' && s[3] >= '0' && s[3] <= '7' ? 1 : 2;
                s += 5;
            } else {
                n++;
                s++;
            }
        } else if (c < 0x80) {
            n++;
        } else if ((c & 0xC0) != 0x80) {        /* the first byte of a character; the bytes after it are not counted */
            n += 2;
        }
    }
    if (after)
        *after = s;
    return n;
}

static const char *skip_ws(const char *s, const char *end)
{
    while (s < end && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n'))
        s++;
    return s;
}

static int64_t tts_chars(const char *body, size_t len)
{
    const char *s = body, *end = body + len;
    s = skip_ws(s, end);
    if (s < end && *s == '{') {
        s++;
        for (;;) {
            const char *key, *kend;
            int depth = 0;
            s = skip_ws(s, end);
            if (s >= end || *s != '"')
                break;
            key = ++s;
            count_chars(s, end, true, &kend);
            if (kend >= end)
                break;
            s = skip_ws(kend + 1, end);
            if (s >= end || *s != ':')
                break;
            s = skip_ws(s + 1, end);
            if (s < end && *s == '"' && kend - key == 4 && memcmp(key, "text", 4) == 0) {
                const char *vend;
                int64_t n = count_chars(s + 1, end, true, &vend);
                if (vend < end)
                    return n;
                break;
            }
            /* skip this value: to the comma or the brace that ends the member */
            while (s < end && !(depth == 0 && (*s == ',' || *s == '}'))) {
                if (*s == '"') {
                    count_chars(s + 1, end, true, &s);
                    if (s >= end)
                        break;
                } else if (*s == '{' || *s == '[') {
                    depth++;
                } else if (*s == '}' || *s == ']') {
                    depth--;
                }
                s++;
            }
            if (s >= end || *s != ',')
                break;
            s++;
        }
    }
    return count_chars(body, end, false, NULL);
}

/* The number after "duration_ms": in the JSON answer of the speech to text service, or -1. */
static int64_t asr_duration_ms(const char *body, size_t len)
{
    static const char name[] = "\"duration_ms\"";
    size_t i, n = sizeof name - 1;
    for (i = 0; i + n < len; i++)
        if (memcmp(body + i, name, n) == 0) {
            int64_t v = 0;
            int digits = 0;
            for (i += n; i < len && (body[i] == ' ' || body[i] == ':'); i++)
                ;
            for (; i < len && body[i] >= '0' && body[i] <= '9' && digits < 9; i++, digits++)
                v = v * 10 + (body[i] - '0');
            return digits ? v : -1;
        }
    return -1;
}

/* ---- The connection ---- */

static esp_tls_t *s_tls;
static char s_host[128];
static int s_port;
static int64_t s_idle_ms;       /* when the last request on the connection ended */
static bool s_open_req;         /* a request began and did not end: the time limit of the script stopped it */
static char *s_head, *s_rx;     /* work memory in PSRAM, allocated at the first use and kept */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* A response whose body comes in pieces (the option stream): the state between https.request and the https.more
 * calls. The memory of the block is found again at each call, because the script can free the block in the meantime. */
static struct {
    bool active;
    bool ended, cut;            /* the last request with the option stream is complete: https.more tells this again */
    httpc resp;
    int64_t addr, cap, len;     /* the range of the block, and the bytes that are in it */
    int64_t deadline;
} s_stream;

static void conn_close(void)
{
    if (s_tls)
        esp_tls_conn_destroy(s_tls);
    s_tls = NULL;
    s_open_req = false;
    s_stream.active = false;
}

/* Did the server close an idle connection, or send something that nobody asked for? Then it is of no use.
 * (This is correct for TLS 1.2, which this firmware uses: there the server sends nothing after the start of TLS.) */
static bool conn_stale(void)
{
    int fd = -1;
    fd_set r;
    struct timeval tv = {0, 0};
    if (esp_tls_get_bytes_avail(s_tls) > 0 || esp_tls_get_conn_sockfd(s_tls, &fd) != ESP_OK || fd < 0)
        return true;
    FD_ZERO(&r);
    FD_SET(fd, &r);
    return select(fd + 1, &r, NULL, NULL, &tv) != 0;
}

static bool conn_usable(const char *host, int port)
{
    return s_tls && !s_open_req && s_port == port && strcmp(s_host, host) == 0 && now_ms() - s_idle_ms < KEEP_MS && !conn_stale();
}

/* Opens a new connection. Returns NULL, or a message (in `msg`). The script cannot stop during this call: the TCP
 * connection and each step of the start of TLS have timeout_ms as their limit (the name lookup has the limits of lwIP). */
static const char *conn_open(const char *host, int port, int timeout_ms, char *msg, size_t cap)
{
    esp_tls_cfg_t cfg = {.crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = timeout_ms};
    struct timeval tv = {.tv_sec = 2};
    int fd = -1, rc;
    conn_close();
    if (!net_up())
        return "Wi-Fi is not connected";
    s_tls = esp_tls_init();
    if (!s_tls)
        return "not enough memory for a connection";
    rc = esp_tls_conn_new_sync(host, (int)strlen(host), port, &cfg, s_tls);
    if (rc != 1) {
        esp_tls_error_handle_t h = NULL;
        int code = 0, flags = 0;
        esp_err_t e = ESP_OK;
        if (esp_tls_get_error_handle(s_tls, &h) == ESP_OK && h)
            e = esp_tls_get_and_clear_last_error(h, &code, &flags);
        if (flags)      /* the checks of the certificate that failed (bits of mbedTLS) */
            snprintf(msg, cap, "cannot connect: the certificate of the server was not accepted (flags 0x%X)", (unsigned)flags);
        else if (rc == 0 || e == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT)
            snprintf(msg, cap, "cannot connect: timeout");
        else
            snprintf(msg, cap, "cannot connect: %s", e != ESP_OK ? esp_err_to_name(e) : "the connection failed");
        conn_close();
        return msg;
    }
    /* A read or a write that cannot continue comes back after 2 seconds, so that the loops below can look at the time. */
    if (esp_tls_get_conn_sockfd(s_tls, &fd) == ESP_OK && fd >= 0) {
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    }
    snprintf(s_host, sizeof s_host, "%s", host);
    s_port = port;
    s_idle_ms = now_ms();
    return NULL;
}

/* The agent task calls this between two pieces of work (no script is in a request then): closes a connection that
 * was idle too long, and one with a request that the time limit of its script stopped. */
void https_tick(void)
{
    if (s_tls && (s_open_req || now_ms() - s_idle_ms >= KEEP_MS))
        conn_close();
}

/* Writes all bytes. 0 = done, -1 = failure. S == NULL: the script cannot stop in this call (for the bytes with the key). */
static int write_all(sal_State *S, const char *p, size_t len, int64_t deadline)
{
    while (len) {
        size_t piece = len < 4096 ? len : 4096;
        int n;
        if (S)
            ag_script_left(S);
        n = esp_tls_conn_write(s_tls, p, piece);
        if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
            if (now_ms() > deadline)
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

/* Reads some bytes. > 0 = the number, 0 = the server closed the connection, -1 = failure, -2 = the time is over. */
static int read_some(sal_State *S, char *buf, size_t cap, int64_t deadline)
{
    for (;;) {
        int n, fd = -1;
        ag_script_left(S);
        if (now_ms() > deadline)
            return -2;
        if (esp_tls_get_bytes_avail(s_tls) <= 0) {
            fd_set r;
            struct timeval tv = {0, SLICE_MS * 1000};
            if (esp_tls_get_conn_sockfd(s_tls, &fd) != ESP_OK || fd < 0)
                return -1;
            FD_ZERO(&r);
            FD_SET(fd, &r);
            if (select(fd + 1, &r, NULL, NULL, &tv) == 0)
                continue;
        }
        n = esp_tls_conn_read(s_tls, buf, cap);
        if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE)
            continue;
        return n < 0 ? -1 : n;
    }
}

/* For https.more: reads the bytes that are there, or waits for the first ones until the time `until`.
 * > 0 = the number, 0 = the server closed the connection, -1 = failure, -2 = nothing came. */
static int read_now(sal_State *S, char *buf, size_t cap, int64_t until)
{
    for (;;) {
        int n, fd = -1;
        ag_script_left(S);
        if (esp_tls_get_bytes_avail(s_tls) <= 0) {
            int64_t left = until - now_ms();
            fd_set r;
            struct timeval tv = {0, 0};
            if (left > SLICE_MS)
                left = SLICE_MS;
            if (left > 0)
                tv.tv_usec = (suseconds_t)(left * 1000);
            if (esp_tls_get_conn_sockfd(s_tls, &fd) != ESP_OK || fd < 0)
                return -1;
            FD_ZERO(&r);
            FD_SET(fd, &r);
            if (select(fd + 1, &r, NULL, NULL, &tv) == 0) {
                if (now_ms() >= until)
                    return -2;
                continue;
            }
        }
        n = esp_tls_conn_read(s_tls, buf, cap);
        if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {    /* a TLS record that is not complete */
            if (now_ms() >= until)
                return -2;
            continue;
        }
        return n < 0 ? -1 : n;
    }
}

/* ---- The request ---- */

typedef struct {
    const char *p;
    size_t len;
} Part;

typedef struct {
    char *dst;
    size_t cap, len;
    bool cut, block;
    int blk;
} Sink;

static void sink_put(void *ud, const char *d, size_t n)
{
    Sink *k = ud;
    size_t room = k->cap - k->len;
    if (n > room) {
        n = room;
        k->cut = true;
    }
    if (!n)
        return;
    memcpy(k->dst + k->len, d, n);
    if (k->block)
        dma_block_written(k->blk, (const uint8_t *)k->dst + k->len, n);
    k->len += n;
}

static size_t s_hlen;
static bool s_hover;

static void head_add(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void head_add(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (s_hover)
        return;
    va_start(ap, fmt);
    n = vsnprintf(s_head + s_hlen, HEAD_CAP - s_hlen, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= HEAD_CAP - s_hlen)
        s_hover = true;
    else
        s_hlen += (size_t)n;
}

static bool same_name(const char *a, size_t n, const char *lower)
{
    size_t i;
    if (strlen(lower) != n)
        return false;
    for (i = 0; i < n; i++)
        if ((a[i] >= 'A' && a[i] <= 'Z' ? a[i] + 32 : a[i]) != lower[i])
            return false;
    return true;
}

static void check_host(sal_State *S, const char *host)
{
    size_t i, n = strlen(host);
    if (n < 1 || n >= sizeof s_host)
        sal_error(S, "the host name has 1 to %d characters", (int)sizeof s_host - 1);
    for (i = 0; i < n; i++) {
        char c = host[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.'))
            sal_error(S, "the host is a name such as \"example.com\": no \"https://\", no path and no port (the port is an option)");
    }
}

static bool work_memory(void)
{
    if (!s_head)
        s_head = heap_caps_malloc(HEAD_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_rx)
        s_rx = heap_caps_malloc(RX_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return s_head && s_rx;
}

/* Pushes options[name] and returns its stack index, or 0 if there is no such option. */
static int option(sal_State *S, int nargs, const char *name)
{
    if (nargs < 4 || sal_type(S, 4) == SAL_TNIL)
        return 0;
    sal_getfield(S, 4, name);
    if (sal_type(S, -1) == SAL_TNIL) {
        sal_pop(S, 1);
        return 0;
    }
    return sal_gettop(S);
}

static int64_t option_int(sal_State *S, int idx, const char *name, int64_t lo, int64_t hi)
{
    int ok;
    int64_t v = sal_tointegerx(S, idx, &ok);
    if (!ok || v < lo || v > hi)
        sal_error(S, "option %s: an integer from %d to %d", name, (int)lo, (int)hi);
    return v;
}

static void option_table(sal_State *S, int idx, const char *name)
{
    if (sal_type(S, idx) != SAL_TTABLE)
        sal_error(S, "option %s: a table is expected, got %s", name, sal_typename(S, idx));
}

/* An {address, bytes} table at stack index idx: a range inside one block from dma.alloc. */
static uint8_t *block_range(sal_State *S, int idx, const char *what, size_t *len, int *blk)
{
    int64_t addr, n;
    int ok1, ok2;
    uint8_t *p;
    sal_geti(S, idx, 1);
    sal_geti(S, idx, 2);
    addr = sal_tointegerx(S, -2, &ok1);
    n = sal_tointegerx(S, -1, &ok2);
    sal_pop(S, 2);
    if (!ok1 || !ok2 || n < 0)
        sal_error(S, "%s: a range is {address, bytes}", what);
    p = dma_block_span(addr, n, blk);
    if (!p)
        sal_error(S, "%s: the range (address 0x%08X, %d bytes) is not inside one block from dma.alloc", what, (unsigned)addr, (int)n);
    *len = (size_t)n;
    return p;
}

/* https.request(method, host, path [, options]) -> status, body or length, content_type, cut; or nil, message */
static int f_request(sal_State *S, int nargs)
{
    static const char *const methods[] = {"GET", "POST", "PUT", "PATCH", "DELETE", "HEAD"};
    static const char *const known[] = {"headers", "body", "into", "max", "timeout_ms", "port", "key", "stream"};
    static const char *const fixed[] = {"host", "content-length", "transfer-encoding", "connection", "expect", "upgrade", "accept-encoding"};
    const char *method = sal_checklstring(S, 1, NULL), *host = sal_checklstring(S, 2, NULL), *path = sal_checklstring(S, 3, NULL);
    Part parts[PARTS];
    Sink sink = {0};
    httpc resp;
    char err[112] = "";
    const char *fail = NULL;
    size_t body_len = 0, i, max = STR_DEFAULT;
    int64_t timeout = TIMEOUT_DEFAULT, port = 443, deadline, cost = 0, charged = 0;
    int nparts = 0, idx, kind = 0, attempt, m;
    bool has_body = false, keyed = false, head_only, own_agent = false, stream = false;
    int64_t into_addr = 0;

    sal_checkstack(S, 40);
    for (m = 0; m < (int)(sizeof methods / sizeof methods[0]) && strcmp(method, methods[m]) != 0; m++)
        ;
    if (m == (int)(sizeof methods / sizeof methods[0]))
        sal_error(S, "the method is \"GET\", \"POST\", \"PUT\", \"PATCH\", \"DELETE\" or \"HEAD\"");
    head_only = strcmp(method, "HEAD") == 0;
    check_host(S, host);
    if (path[0] != '/' || strlen(path) > 1024)
        sal_error(S, "the path starts with \"/\" and has at most 1024 characters");
    for (i = 0; path[i]; i++)
        if (path[i] <= ' ' || path[i] >= 127)
            sal_error(S, "the path cannot contain spaces, control characters or characters outside ASCII: write them as %%XX");
    if (nargs >= 4 && sal_type(S, 4) != SAL_TNIL) {
        if (sal_type(S, 4) != SAL_TTABLE)
            sal_error(S, "the options are a table, for example {body = \"...\", timeout_ms = 10000}");
        sal_pushnil(S);
        while (sal_next(S, 4)) {        /* a wrong name must not be ignored: timeout = 5000 would wait 30 seconds */
            const char *name = sal_tolstring(S, -2, NULL);
            size_t k;
            for (k = 0; name && k < sizeof known / sizeof known[0] && strcmp(name, known[k]) != 0; k++)
                ;
            if (!name || k == sizeof known / sizeof known[0])
                sal_error(S, "unknown option \"%.30s\"; the options are headers, body, into, max, timeout_ms, port, key, stream", name ? name : "(not a string)");
            sal_pop(S, 1);
        }
    }
    if ((idx = option(S, nargs, "timeout_ms")) != 0)
        timeout = option_int(S, idx, "timeout_ms", 100, TIMEOUT_MAX);
    if ((idx = option(S, nargs, "port")) != 0)
        port = option_int(S, idx, "port", 1, 65535);
    if ((idx = option(S, nargs, "max")) != 0)
        max = (size_t)option_int(S, idx, "max", 1, STR_MAX);
    if ((idx = option(S, nargs, "key")) != 0) {
        const char *k = sal_tolstring(S, idx, NULL);
        size_t t;
        if (!k || strcmp(k, "speech") != 0)
            sal_error(S, "option key: the only key is \"speech\"");
        for (t = 0; t < sizeof s_paid / sizeof s_paid[0]; t++)
            if (strcmp(host, s_paid[t].host) == 0 && strcmp(path, s_paid[t].path) == 0)
                kind = s_paid[t].kind;
        if (!kind || port != 443 || strcmp(method, "POST") != 0)
            sal_error(S, "the speech key goes only to POST api.deepseek.com with the path /v1/tools/asr or /v1/tools/tts");
        keyed = true;
    }
    if ((idx = option(S, nargs, "body")) != 0) {
        has_body = true;
        if (sal_type(S, idx) == SAL_TSTRING) {
            parts[0].p = sal_tolstring(S, idx, &parts[0].len);
            nparts = 1;
        } else {
            int64_t count;
            option_table(S, idx, "body");
            count = sal_len(S, idx);
            if (count > PARTS)
                sal_error(S, "body: at most %d parts", PARTS);
            for (i = 0; i < (size_t)count; i++) {       /* the parts stay on the stack: their strings must stay alive */
                sal_geti(S, idx, (int64_t)i + 1);
                if (sal_type(S, -1) == SAL_TSTRING)
                    parts[nparts].p = sal_tolstring(S, -1, &parts[nparts].len);
                else if (sal_type(S, -1) == SAL_TTABLE)
                    parts[nparts].p = (const char *)block_range(S, sal_gettop(S), "body", &parts[nparts].len, NULL);
                else
                    sal_error(S, "body: each part is a string or {address, bytes}");
                nparts++;
            }
        }
        for (i = 0; i < (size_t)nparts; i++)
            body_len += parts[i].len;
        if (body_len > BODY_MAX)
            sal_error(S, "the body can have %d bytes at most", BODY_MAX);
    }
    if ((idx = option(S, nargs, "into")) != 0) {
        option_table(S, idx, "into");
        sink.dst = (char *)block_range(S, idx, "into", &sink.cap, &sink.blk);
        sink.block = true;
        into_addr = (int64_t)(uintptr_t)sink.dst;
    }
    if ((idx = option(S, nargs, "stream")) != 0) {
        if (sal_type(S, idx) != SAL_TBOOLEAN)
            sal_error(S, "option stream: true or false");
        stream = sal_toboolean(S, idx);
        if (stream && (!sink.block || head_only))
            sal_error(S, "option stream: it needs the option into, and a method that is not \"HEAD\"");
        if (stream && kind == K_ASR)    /* the cost of this service is in its answer, which the firmware then does not read */
            sal_error(S, "option stream: not for /v1/tools/asr");
    }
    if (!work_memory())
        return board_fail(S, "not enough memory");
    s_stream.ended = false;     /* https.more is for the newest request only */

    /* The request line and the headers. The key is not here yet. */
    s_hlen = 0;
    s_hover = false;
    head_add("%s %s HTTP/1.1\r\nHost: %s", method, path, host);
    if (port != 443)
        head_add(":%d", (int)port);
    head_add("\r\nAccept-Encoding: identity\r\n");       /* the firmware cannot decompress a body */
    if (has_body || m == 1 || m == 2 || m == 3)         /* POST, PUT and PATCH always tell the length */
        head_add("Content-Length: %u\r\n", (unsigned)body_len);
    if ((idx = option(S, nargs, "headers")) != 0) {
        option_table(S, idx, "headers");
        sal_pushnil(S);
        while (sal_next(S, idx)) {
            size_t nl, vl, k;
            const char *name = sal_tolstring(S, -2, &nl), *value = sal_tolstring(S, -1, &vl);
            if (!name || !value)
                sal_error(S, "headers: a table {name = \"value\", ...} with strings");
            if (nl < 1 || nl > 64)
                sal_error(S, "headers: a name has 1 to 64 characters");
            for (k = 0; k < nl; k++)
                if (!((name[k] >= 'a' && name[k] <= 'z') || (name[k] >= 'A' && name[k] <= 'Z') || (name[k] >= '0' && name[k] <= '9') ||
                      name[k] == '-' || name[k] == '_'))
                    sal_error(S, "headers: a name can contain letters, digits, '-' and '_'");
            for (k = 0; k < vl; k++)
                if ((unsigned char)value[k] < ' ' || value[k] == 127)
                    sal_error(S, "headers: the value of %.64s contains a control character or a line end", name);
            for (k = 0; k < sizeof fixed / sizeof fixed[0]; k++)
                if (same_name(name, nl, fixed[k]))
                    sal_error(S, "headers: the firmware sets %s itself", fixed[k]);
            if (keyed && same_name(name, nl, "authorization"))
                sal_error(S, "headers: with key = \"speech\" the firmware sets Authorization itself");
            if (same_name(name, nl, "user-agent"))
                own_agent = true;
            head_add("%.*s: %.*s\r\n", (int)nl, name, (int)vl, value);
            sal_pop(S, 1);
        }
    }
    if (!own_agent)
        head_add("User-Agent: esp-lain\r\n");
    if (s_hover || s_hlen + sizeof s_skey + 32 > HEAD_CAP)
        sal_error(S, "the path and the headers are too long (%d bytes at most)", HEAD_CAP - (int)sizeof s_skey - 32);

    if (keyed) {
        if (!https_has_speech_key())
            return board_fail(S, "no speech key: the owner gives it with the command /speechkey");
        if (kind == K_TTS) {
            /* The text is in the body, so the cost is known now. A body in several parts is counted as a whole. */
            int64_t chars = 0;
            if (nparts == 1)
                chars = tts_chars(parts[0].p, parts[0].len);
            else
                for (i = 0; i < (size_t)nparts; i++)
                    chars += count_chars(parts[i].p, parts[i].p + parts[i].len, false, NULL);
            cost = chars * PRICE_TTS_CHAR;
        } else {
            /* The service tells the length of the sound in its answer. Until then: the longest sound that it takes. */
            cost = (int64_t)ASR_MAX_MS * PRICE_ASR_MS;
        }
        if (!board_spend_ok(cost, err, sizeof err))
            return board_fail(S, "%s", err);
    }
    if (!sink.block) {
        sink.dst = board_tmp(max);
        sink.cap = max;
        if (!sink.dst)
            return board_fail(S, "not enough memory");
    }

    deadline = now_ms() + timeout;
    for (attempt = 0;; attempt++) {
        bool reused = conn_usable(host, (int)port), sent = false;
        int64_t left = deadline - now_ms();
        int n = 0;
        size_t hlen = s_hlen, klen;
        fail = NULL;
        httpc_init(&resp, head_only);
        sink.len = 0;
        sink.cut = false;
        if (!reused) {
            int t = ag_script_left(S);      /* the start of a connection cannot be interrupted: bound it */
            if (left < 100) {
                fail = "timeout";
                break;
            }
            if (t > 15000)
                t = 15000;
            fail = conn_open(host, (int)port, t < left ? t : (int)left, err, sizeof err);
            if (fail)
                break;
        }
        s_open_req = true;
        /* The key goes in last and the memory is erased directly after the write. Between the two there is no point
         * where the script can stop. */
        if (keyed) {
            static const char auth[] = "Authorization: Bearer ";
            memcpy(s_head + hlen, auth, sizeof auth - 1);
            hlen += sizeof auth - 1;
            taskENTER_CRITICAL(&s_key_mux);
            klen = strlen(s_skey);
            memcpy(s_head + hlen, s_skey, klen);
            taskEXIT_CRITICAL(&s_key_mux);
            hlen += klen;
            memcpy(s_head + hlen, "\r\n", 2);
            hlen += 2;
        }
        memcpy(s_head + hlen, "\r\n", 2);
        hlen += 2;
        n = write_all(NULL, s_head, hlen, now_ms() + 10000);
        memset(s_head + s_hlen, 0, HEAD_CAP - s_hlen);
        for (i = 0; n == 0 && i < (size_t)nparts; i++)
            n = write_all(S, parts[i].p, parts[i].len, deadline);
        if (n == 0) {
            sent = true;
            if (keyed) {        /* from here the service can have done the work, also if the script stops before the end */
                board_spend(cost);
                charged = cost;
            }
            while (!resp.done && !resp.err && !sink.cut) {
                /* stream: the script gets control when the headers are complete. Not for a status that is not 2xx: its
                 * body is the reason of the failure and it is short, so it comes in this call, as without the option. */
                if (stream && resp.in_body && resp.status >= 200 && resp.status <= 299)
                    break;
                n = read_some(S, s_rx, RX_CAP, deadline);
                if (n <= 0)
                    break;
                httpc_feed(&resp, s_rx, (size_t)n, sink_put, &sink);
            }
            if (n == 0)
                httpc_eof(&resp);
        }
        if (sent && n > 0 && stream && !resp.done && !resp.err && !sink.cut && resp.in_body && resp.status >= 200 && resp.status <= 299) {
            /* The body comes with https.more. The connection has a request that is not complete (s_open_req stays
             * set), so nothing else uses it. The cost was added when the request was sent, and that is the real
             * cost: the status tells that the service accepted the request. */
            s_stream.resp = resp;
            s_stream.addr = into_addr;
            s_stream.cap = (int64_t)sink.cap;
            s_stream.len = (int64_t)sink.len;
            s_stream.deadline = deadline;
            s_stream.active = true;
            sal_pushinteger(S, resp.status);
            sal_pushinteger(S, (int64_t)sink.len);
            sal_pushstring(S, resp.type);
            sal_pushboolean(S, 0);
            return 4;
        }
        /* Complete, or cut at the size that the script permitted: the two are an answer for the script. */
        if (sent && !resp.err && (resp.done || (sink.cut && resp.status)))
            break;
        /* No complete response. A connection that was open before can be one that the server closed in the meantime:
         * if no byte of a response came, try one time with a new connection. */
        if (reused && attempt == 0 && (!sent || (resp.status == 0 && resp.head_bytes == 0 && n != -2))) {
            conn_close();
            board_spend(-charged);      /* the server did not read this request */
            charged = 0;
            continue;
        }
        if (n == -2)
            fail = "timeout";
        else if (!sent)
            fail = "the connection closed while the request was sent";
        else if (resp.err && resp.err != HTTPC_E_EOF)
            snprintf(err, sizeof err, "the response is not correct HTTP/1.1 (error %d of the parser)", resp.err), fail = err;
        else
            fail = "the connection closed before the end of the response";
        break;
    }
    if (fail) {
        if (fail != err)
            snprintf(err, sizeof err, "%s", fail);
        conn_close();
        return board_fail(S, "%s", err);
    }
    s_open_req = false;
    if (resp.keep && !sink.cut)
        s_idle_ms = now_ms();
    else
        conn_close();

    if (charged) {      /* the response is complete: the real amount replaces the estimate */
        int64_t real = charged;
        if (resp.status < 200 || resp.status > 299) {
            real = 0;           /* the service refused the request */
        } else if (kind == K_ASR) {
            int64_t ms = asr_duration_ms(sink.dst, sink.len);
            if (ms >= 0)
                real = (ms > ASR_MAX_MS ? ASR_MAX_MS : ms) * PRICE_ASR_MS;
        }
        board_spend(real - charged);
    }
    if (stream) {       /* the response was complete at once (or was not 2xx): https.more then tells "done" and reads nothing */
        s_stream.ended = true;
        s_stream.cut = sink.cut;
        s_stream.len = (int64_t)sink.len;
    }
    sal_pushinteger(S, resp.status);
    if (sink.block)
        sal_pushinteger(S, (int64_t)sink.len);
    else
        sal_pushlstring(S, sink.dst, sink.len);
    sal_pushstring(S, resp.type);
    sal_pushboolean(S, sink.cut);
    return 4;
}

/* The response that came in pieces is at its end, or failed. */
static void stream_end(bool keep)
{
    s_stream.active = false;
    s_open_req = false;
    if (keep)
        s_idle_ms = now_ms();
    else
        conn_close();
}

/* https.more([wait_ms]) -> bytes, done, cut; or nil, message */
static int f_more(sal_State *S, int nargs)
{
    int64_t wait = sal_optinteger(S, nargs, 1, 0), until, got = 0;
    Sink sink = {0};
    httpc *r = &s_stream.resp;
    const char *fail = NULL;
    int n = 1;
    if (wait < 0 || wait > MORE_WAIT_MAX)
        sal_error(S, "wait_ms is 0 to %d", MORE_WAIT_MAX);
    if (!s_stream.active && s_stream.ended) {   /* complete already: the same answer again, so a loop of the script ends correctly */
        sal_pushinteger(S, s_stream.len);
        sal_pushboolean(S, 1);
        sal_pushboolean(S, s_stream.cut);
        return 3;
    }
    if (!s_stream.active || !s_tls)
        return board_fail(S, "no response is in progress (a request with the option stream starts one; a different request, "
                             "https.cancel, an error or the end of the script run ends it)");
    sink.dst = (char *)dma_block_span(s_stream.addr, s_stream.cap, &sink.blk);
    if (!sink.dst) {
        conn_close();
        return board_fail(S, "the block for the response is not there any more");
    }
    sink.cap = (size_t)s_stream.cap;
    sink.len = (size_t)s_stream.len;
    sink.block = true;
    until = now_ms() + wait;
    while (!r->done && !r->err && !sink.cut && got < MORE_BYTES_MAX) {
        if (now_ms() > s_stream.deadline) {
            fail = "timeout: the time limit of the request (timeout_ms) is over";
            break;
        }
        n = read_now(S, s_rx, RX_CAP, until);
        if (n <= 0)
            break;
        httpc_feed(r, s_rx, (size_t)n, sink_put, &sink);
        s_stream.len = (int64_t)sink.len;       /* before the next point where the script can stop */
        got += n;
        until = 0;      /* after the first bytes: take what is there, and do not wait for more */
    }
    if (n == 0)
        httpc_eof(r);
    if (!fail && n == -1)
        fail = "the connection failed in the middle of the response";
    else if (!fail && r->err == HTTPC_E_EOF)
        fail = "the connection closed before the end of the response";
    else if (!fail && r->err)
        fail = "the response is not correct HTTP/1.1";
    if (fail) {
        conn_close();
        return board_fail(S, "%s", fail);
    }
    sal_pushinteger(S, (int64_t)sink.len);
    sal_pushboolean(S, r->done || sink.cut);
    sal_pushboolean(S, sink.cut);
    if (r->done || sink.cut) {
        s_stream.ended = true;
        s_stream.cut = sink.cut;
        stream_end(r->done && r->keep && !sink.cut);
    }
    return 3;
}

/* https.cancel() -> true if a response was in progress */
static int f_cancel(sal_State *S, int nargs)
{
    bool was = s_stream.active;
    (void)nargs;
    s_stream.ended = false;
    if (was)
        conn_close();       /* the server stops when the connection is gone: the rest is not downloaded */
    sal_pushboolean(S, was);
    return 1;
}

/* https.open(host [, port]) -> true; or nil, message */
static int f_open(sal_State *S, int nargs)
{
    const char *host = sal_checklstring(S, 1, NULL), *fail;
    int64_t port = sal_optinteger(S, nargs, 2, 443);
    char err[112];
    int t;
    check_host(S, host);
    if (port < 1 || port > 65535)
        sal_error(S, "the port is 1 to 65535");
    if (!conn_usable(host, (int)port)) {
        t = ag_script_left(S);
        fail = conn_open(host, (int)port, t > 15000 ? 15000 : t, err, sizeof err);
        if (fail)
            return board_fail(S, "%s", fail);
    }
    sal_pushboolean(S, 1);
    return 1;
}

static const sal_Reg https_funcs[] = {{"request", f_request}, {"more", f_more}, {"cancel", f_cancel}, {"open", f_open}, {NULL, NULL}};

void https_setup_script(ag_Agent *A, sal_State *S)
{
    conn_close();       /* a new script state starts with no connection */
    s_stream.ended = false;
    sal_register(S, "https", https_funcs);
    ag_adddoc(A, "https.request", "(method, host, path [, options])",
              "Sends one HTTPS request and waits for the response (TLS; the certificate of the server is checked). method is \"GET\", \"POST\", "
              "\"PUT\", \"PATCH\", \"DELETE\" or \"HEAD\". host is a name such as \"example.com\". path starts with \"/\" and includes the query. "
              "options is a table, and each field is optional: headers = {name = \"value\", ...}; body = a string, or a list of parts that are sent "
              "one after the other, each part a string or {address, bytes} for a range of a block from dma.alloc (the firmware adds "
              "Content-Length); into = {address, bytes}: the body of the response goes into this range of a block and not into a string; max = "
              "the largest body that comes back as a string (default 65536, at most 524288); timeout_ms for the full request (default 30000); "
              "port (default 443); key = \"speech\" (see below); stream = true (see https.more). Returns status, body, content_type, cut: the status code, the body as a string "
              "(with into: the number of bytes that were written), the Content-Type of the response, and true if the body was larger than max or "
              "than the range, so that its end is missing. Returns nil and a message if no complete response came (no Wi-Fi, no connection, "
              "timeout); sys.log() then has more details. A redirect is not followed. The connection stays open about 50 seconds for the next "
              "request to the same host, which is then 1 to 2 seconds faster. Background tasks do not run during a request.\n"
              "key = \"speech\": the firmware adds the speech key of the owner to the request (Authorization: Bearer); you never see this key. "
              "It is permitted only for POST to the host api.deepseek.com with one of two paths. /v1/tools/asr is speech to text: the body is "
              "multipart/form-data with one field named file that holds a WAV file (16-bit PCM, mono, 8000, 16000, 24000 or 48000 Hz, at most "
              "120 seconds); the response is JSON with \"text\" and \"duration_ms\". /v1/tools/tts is text to speech: the body is JSON, "
              "{\"text\": \"...\", \"voice_id\": \"stella\" (a woman) or \"tide\" (a man), \"format\": \"pcm\"} with Content-Type "
              "application/json; the body of the response is the sound, 24000 Hz, signed 16-bit little-endian, mono, 48000 bytes for each second, "
              "so use into; the languages include Chinese and English. A status that is not 200 has a JSON body with the reason. These requests "
              "cost money (speech to text 0.116 USD for an hour of sound; text to speech 0.45 USD for 10000 characters, a character outside ASCII "
              "counts 2). The firmware adds its estimate to your spending total, and it refuses the request (nil and a message) when the cap has "
              "no room, or when the owner did not permit scripts to spend money by themselves (see turn.start).");
    ag_adddoc(A, "https.more", "([wait_ms])",
              "Gets more of a response that comes in pieces. A request with the options into = {address, bytes} and stream = true returns "
              "when the headers of the response are complete (status, the bytes that are in the range until now, content_type, false), and "
              "the rest of the body comes with this function: each call reads what the server sent since the last call and writes it into "
              "the range, after the bytes that are there. If nothing came, it waits wait_ms (0 to 1000, default 0) for the first bytes. "
              "Returns bytes, done, cut: the total number of bytes in the range, done = true when no more bytes come, and cut = true when "
              "that is because the range was full before the end of the body. After done, each more call gives the same answer, also when "
              "the full response came with the request already. Returns nil and a message when the response failed (the connection "
              "closed, the time limit timeout_ms of the request is over) or when no request with stream was made. Use it to "
              "play sound while it arrives: the text to speech service sends sound at approximately the speed of speech, so start to play "
              "when some tenths of a second are there, and call https.more between the pieces that you play; the bytes wait in the "
              "network stack between the calls, so call it at least each 100 ms. Background tasks run when you call sleep() between the "
              "calls. One response at a time. Get all of it in the script that made the request: the firmware closes the connection "
              "when the board has no more work (after the turn, after the run of a background task, after the function from "
              "turn.on_reply). A different https.request closes it too. A response with a status that is not 2xx is never in pieces: the "
              "request returns it complete. The speech "
              "key is permitted with stream for /v1/tools/tts; the cost is the same.");
    ag_adddoc(A, "https.cancel", "()",
              "Stops a response that comes in pieces: the connection closes, and the part that did not come is not downloaded. Use it when "
              "the sound is not wanted any more. Returns true if a response was in progress.");
    ag_adddoc(A, "https.open", "(host [, port])",
              "Opens the connection for https.request before the request is ready, for example while a recording runs: the request that comes "
              "then does not wait for the start of TLS. Returns true (also if the connection is open already), or nil and a message. There is one "
              "connection: a request to a different host closes it.");
}
