/* Conversation program on the host: same harness as on the board, with OpenSSL for TLS. Checks the request format and loop before the board.
 *   agent [-k keyfile] [-m model] [-e effort] [-c spending limit in USD] [-H host] [-P path] [-q] [one sentence ...]
 * Without a sentence, read lines from stdin. /reset clears the context, /stats shows statistics, /quit exits. Ctrl-C interrupts this round.
 * Key file: it only needs a key starting with sk-; other content is ignored. A Claude key (sk-ant-) goes to the Claude
 * API only, and a different key does not go there. The key stays in memory only and is never printed.
 */
#include <poll.h>
#include <errno.h>
#include <netdb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include "agent.h"

/* ---- TLS ---- */
typedef struct Tls {
    SSL_CTX *ctx;
    SSL *ssl;
    int fd;
} Tls;

static int tls_open(void *ud, const char *host, int port)
{
    Tls *t = ud;
    struct addrinfo hints, *res, *ai;
    struct timeval tv = {180, 0};
    char portstr[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    snprintf(portstr, sizeof portstr, "%d", port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0)
        return -1;
    t->fd = -1;
    for (ai = res; ai; ai = ai->ai_next) {
        t->fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (t->fd < 0)
            continue;
        if (connect(t->fd, ai->ai_addr, ai->ai_addrlen) == 0)
            break;
        close(t->fd);
        t->fd = -1;
    }
    freeaddrinfo(res);
    if (t->fd < 0)
        return -1;
    setsockopt(t->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(t->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    t->ssl = SSL_new(t->ctx);
    if (!t->ssl || !SSL_set_fd(t->ssl, t->fd) || !SSL_set_tlsext_host_name(t->ssl, host) || !SSL_set1_host(t->ssl, host) ||
        SSL_connect(t->ssl) != 1) {
        fprintf(stderr, "TLS: %s\n", ERR_reason_error_string(ERR_peek_last_error()));
        if (t->ssl)
            SSL_free(t->ssl);
        t->ssl = NULL;
        close(t->fd);
        return -1;
    }
    return 0;
}

static int tls_write(void *ud, const void *data, size_t len)
{
    Tls *t = ud;
    const char *p = data;
    while (len) {
        int n = SSL_write(t->ssl, p, (int)len);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int tls_read(void *ud, void *buf, size_t cap)
{
    Tls *t = ud;
    int n = SSL_read(t->ssl, buf, (int)cap);
    if (n > 0)
        return n;
    return SSL_get_error(t->ssl, n) == SSL_ERROR_ZERO_RETURN ? 0 : -1;
}

/* As tls_read, with a short wait: -2 if no data came */
static int tls_read_ms(void *ud, void *buf, size_t cap, int ms)
{
    Tls *t = ud;
    if (!SSL_pending(t->ssl)) {
        struct pollfd p = {.fd = t->fd, .events = POLLIN};
        if (poll(&p, 1, ms) == 0)
            return -2;
    }
    return tls_read(ud, buf, cap);
}

static void tls_close(void *ud)
{
    Tls *t = ud;
    if (t->ssl) {
        SSL_shutdown(t->ssl);
        SSL_free(t->ssl);
        t->ssl = NULL;
        close(t->fd);
    }
}

/* ---- Platform ---- */
static volatile sig_atomic_t interrupted;
static void on_sigint(int sig)
{
    (void)sig;
    interrupted = 1;
}
static int64_t now_ms(void *ud)
{
    struct timespec ts;
    (void)ud;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static void sleep_ms(void *ud, int ms)
{
    struct timespec ts;
    (void)ud;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000;
    nanosleep(&ts, NULL);
}
static int poll_abort(void *ud)
{
    (void)ud;
    return interrupted;
}

static int quiet;
static void on_event(void *ud, int ev, const char *s, size_t n)
{
    (void)ud;
    switch (ev) {
    case AG_EV_TEXT: fwrite(s, 1, n, stdout); break;
    case AG_EV_TEXT_END: fputc('\n', stdout); break;
    case AG_EV_THINKING:
        if (!quiet)
            fprintf(stdout, "\033[2m%.*s\033[0m", (int)n, s);
        break;
    case AG_EV_THINKING_END:
        if (!quiet)
            fputc('\n', stdout);
        break;
    case AG_EV_TOOL_CODE: fprintf(stdout, "\033[36m--- run ---\n%.*s\n\033[0m", (int)n, s); break;
    case AG_EV_TOOL_RESULT: fprintf(stdout, "\033[33m--- result ---\n%.*s\n-----------\033[0m\n", (int)n, s); break;
    case AG_EV_STATUS: fprintf(stdout, "\033[2m%.*s\033[0m\n", (int)n, s); break;
    case AG_EV_ERROR: fprintf(stdout, "\033[31merror: %.*s\033[0m\n", (int)n, s); break;
    }
    fflush(stdout);
}

static int is_keychar(int c)
{
    return c == '-' || c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* Find the key in the file. Returns a malloc'ed string; NULL if not found */
static char *read_key(const char *path)
{
    static char buf[4096];
    FILE *f = fopen(path, "rb");
    size_t n, i;
    char *p, *key = NULL;
    if (!f)
        return NULL;
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    for (p = strstr(buf, "sk-"); p; p = strstr(p + 3, "sk-")) {
        if (p > buf && is_keychar((unsigned char)p[-1]))
            continue;
        for (i = 0; p[i] && is_keychar((unsigned char)p[i]); i++)
            ;
        if (i < 19)         /* sk- plus at least 16 characters; skips words like "sk-1" */
            continue;
        key = malloc(i + 1);
        if (key) {
            memcpy(key, p, i);
            key[i] = 0;
        }
        break;
    }
    OPENSSL_cleanse(buf, sizeof buf);
    return key;
}

static void show_stats(ag_Agent *A)
{
    ag_Stats st;
    ag_stats(A, &st);
    printf("requests %d on %d connections | messages %d (%lu bytes) | context %ld tokens | input %ld, cache read %ld, cache write %ld, output %ld | "
           "$%.4f | thinking blocks dropped %d\n",
           st.requests, st.connections, st.messages, (unsigned long)st.context_bytes, (long)st.context_tokens, (long)st.in_tokens,
           (long)st.cache_read_tokens, (long)st.cache_write_tokens, (long)st.out_tokens, (double)st.spent_nusd / 1e9, st.thinking_dropped);
}

int main(int argc, char **argv)
{
    ag_Config c;
    ag_Agent *A;
    Tls tls;
    const char *keyfile = "../secret/claude_api.txt";
    char *key, line[8192];
    int i, first_prompt = 0, rc = 0;

    memset(&c, 0, sizeof c);
    memset(&tls, 0, sizeof tls);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-k") == 0 && i + 1 < argc)
            keyfile = argv[++i];
        else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc)
            c.model = argv[++i];
        else if (strcmp(argv[i], "-H") == 0 && i + 1 < argc)
            c.api_host = argv[++i];
        else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc)
            c.api_path = argv[++i];
        else if (strcmp(argv[i], "-e") == 0 && i + 1 < argc)
            c.effort = argv[++i];
        else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
            c.spend_cap_nusd = (int64_t)(atof(argv[++i]) * 1e9);
        else if (strcmp(argv[i], "-q") == 0)
            quiet = 1;
        else if (strcmp(argv[i], "--") == 0) {      /* the prompts start here, also one that starts with - */
            first_prompt = i + 1 < argc ? i + 1 : 0;
            break;
        } else if (argv[i][0] == '-') {
            /* not a prompt: an option with a typing error, or --help, must not go to the API as a message that costs money */
            fprintf(stderr, "unknown option %s\nusage: agent [-k keyfile] [-m model] [-H host] [-P path] [-e effort] [-c cap] [-q] [--] [prompt ...]\n",
                    argv[i]);
            return 2;
        } else {
            first_prompt = i;
            break;
        }
    }
    key = read_key(keyfile);
    if (!key) {
        fprintf(stderr, "no API key (sk-...) found in %s\n", keyfile);
        return 2;
    }
    /* The key of one provider must not go to another one: a Claude key starts with sk-ant-, and only that host gets it. */
    {
        const char *host = c.api_host;
        if (!host)
            ag_provider(c.model, &host, NULL);
        if ((strncmp(key, "sk-ant-", 7) == 0) != (strcmp(host, "api.anthropic.com") == 0)) {
            fprintf(stderr, "the key in %s is not a key for %s; give the right file with -k\n", keyfile, host);
            rc = 2;
            goto cleanup;
        }
        fprintf(stderr, "API key loaded (%lu characters), for %s\n", (unsigned long)strlen(key), host);
    }

    tls.ctx = SSL_CTX_new(TLS_client_method());
    if (!tls.ctx || !SSL_CTX_set_default_verify_paths(tls.ctx)) {
        fprintf(stderr, "cannot set up TLS\n");
        rc = 2;
        goto cleanup;
    }
    SSL_CTX_set_verify(tls.ctx, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_min_proto_version(tls.ctx, TLS1_2_VERSION);

    c.transport.ud = &tls;
    c.transport.open = tls_open;
    c.transport.write = tls_write;
    c.transport.read = tls_read;
    c.transport.close = tls_close;
    c.transport.read_ms = tls_read_ms;
    c.keep_alive = 1;
    c.event = on_event;
    c.now_ms = now_ms;
    c.sleep_ms = sleep_ms;
    c.poll = poll_abort;
    c.api_key = key;
    c.platform = "a Linux computer used as a test rig for the harness (the real target is an ESP32-S3 board). "
                 "The person types in a terminal. There are no board functions here.";
    A = ag_open(&c);
    if (!A) {
        fprintf(stderr, "cannot start the agent (bad model, effort, host or path, or out of memory)\n");
        rc = 2;
        goto cleanup;
    }
    signal(SIGINT, on_sigint);

    if (first_prompt) {
        for (i = first_prompt; i < argc; i++) {
            printf("\033[1m> %s\033[0m\n", argv[i]);
            interrupted = 0;
            if (ag_turn(A, argv[i], strlen(argv[i])) < 0)
                rc = 1;
        }
    } else {
        for (;;) {
            size_t n;
            fputs("\033[1m> \033[0m", stdout);
            fflush(stdout);
            if (!fgets(line, sizeof line, stdin))
                break;
            n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
                line[--n] = 0;
            if (n == 0)
                continue;
            if (strcmp(line, "/quit") == 0)
                break;
            if (strcmp(line, "/reset") == 0) {
                ag_reset(A);
                continue;
            }
            if (strcmp(line, "/stats") == 0) {
                show_stats(A);
                continue;
            }
            interrupted = 0;
            ag_turn(A, line, n);
        }
    }
    show_stats(A);
    ag_close(A);
cleanup:
    if (key) {
        OPENSSL_cleanse(key, strlen(key));
        free(key);
    }
    if (tls.ctx)
        SSL_CTX_free(tls.ctx);
    return rc;
}
