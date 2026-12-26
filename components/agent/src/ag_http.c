/* HTTP/1.1 client (POST only, streaming read of the response) and SSE line splitting. TLS comes from the platform's ag_Transport. */
#include <stdio.h>
#include "ag_int.h"

/* ---- Request body: count the length first, then send it ---- */

static void count_sink(void *ud, const char *s, size_t n)
{
    (void)s;
    *(size_t *)ud += n;
}

typedef struct SendState {
    ag_Agent *A;
    char buf[2048];     /* Collect a full block before writing, to avoid one TLS record for every few bytes */
    size_t n;
    int failed;
} SendState;

static void send_flush(SendState *ss)
{
    if (ss->n && !ss->failed && ss->A->cfg.transport.write(ss->A->cfg.transport.ud, ss->buf, ss->n) < 0)
        ss->failed = 1;
    ss->n = 0;
}

static void send_sink(void *ud, const char *s, size_t n)
{
    SendState *ss = ud;
    while (n && !ss->failed) {
        size_t k = sizeof ss->buf - ss->n;
        if (k > n)
            k = n;
        memcpy(ss->buf + ss->n, s, k);
        ss->n += k;
        s += k;
        n -= k;
        if (ss->n == sizeof ss->buf)
            send_flush(ss);
    }
}

/* ---- Response ---- */

enum { CH_SIZE, CH_SIZE_LF, CH_DATA, CH_CRLF, CH_TRAILER, CH_DONE };
#define MAX_CHUNK 0x0fffffffu       /* one chunk cannot be larger than this */

typedef struct Resp {
    ag_Http *h;
    ag_BodyFn body;
    void *body_ud;
    char hdr[AG_MAX_HEADER];
    size_t hlen;
    int in_body;
    int chunked;
    int64_t remain;         /* Fixed length: bytes left; -1 = read until the connection closes */
    int cstate;
    size_t csize;
    int cdigits;            /* Hex digits read in the chunk-size line; -1 = semicolon or space seen, later characters do not count */
    int trailer_len;        /* Length of the current trailer line */
    int drain;              /* After `stop`: read on to the end of the body without delivery, so the connection can be used again */
    int conn_close;         /* The server said that it closes the connection after this response */
    size_t extra;           /* Bytes of chunk extensions and trailer lines in this response: they have a limit */
    int done, stop;
    const char *err;
} Resp;

static int ieq(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        int x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z')
            x += 32;
        if (x != y)
            return 0;
    }
    return 1;
}

/* Find a field in the headers (name is all lowercase, with colon); return the start of the value */
static const char *header(const char *hdr, size_t hlen, const char *name, size_t *vlen)
{
    size_t nl = strlen(name), i = 0;
    while (i < hlen) {
        size_t e = i;
        while (e < hlen && hdr[e] != '\n')
            e++;
        if (e - i > nl && ieq(hdr + i, name, nl)) {
            size_t v = i + nl, ve = e;
            while (v < ve && (hdr[v] == ' ' || hdr[v] == '\t'))
                v++;
            while (ve > v && (hdr[ve - 1] == '\r' || hdr[ve - 1] == ' ' || hdr[ve - 1] == '\t'))
                ve--;
            *vlen = ve - v;
            return hdr + v;
        }
        i = e + 1;
    }
    return NULL;
}

static int parse_headers(Resp *r)
{
    const char *v;
    size_t vl;
    /* Status line: HTTP/1.1 200 OK */
    size_t i;
    if (r->hlen < 13 || memcmp(r->hdr, "HTTP/1.", 7) != 0 || (r->hdr[7] != '0' && r->hdr[7] != '1') || r->hdr[8] != ' ' ||
        (r->hdr[12] != ' ' && r->hdr[12] != '\r'))
        return -1;
    for (i = 9; i < 12; i++)
        if (r->hdr[i] < '0' || r->hdr[i] > '9')
            return -1;
    i = (size_t)((r->hdr[9] - '0') * 100 + (r->hdr[10] - '0') * 10 + (r->hdr[11] - '0'));
    /* 1xx is an interim response with a second response after it. We do not ask for one, so we do not read one. */
    if (i < 200 || i > 599)
        return -1;
    r->h->status = (int)i;
    r->remain = -1;
    /* "chunked" must be the last coding, and a full word: not the end of a different word */
    if ((v = header(r->hdr, r->hlen, "transfer-encoding:", &vl)) != NULL && vl >= 7 && ieq(v + vl - 7, "chunked", 7) &&
        (vl == 7 || v[vl - 8] == ',' || v[vl - 8] == ' ' || v[vl - 8] == '\t')) {
        r->chunked = 1;
    } else if (v != NULL) {
        return -1;              /* a transfer coding that we cannot read */
    } else if ((v = header(r->hdr, r->hlen, "content-length:", &vl)) != NULL) {
        int64_t n = 0;
        if (vl == 0)
            return -1;
        for (i = 0; i < vl; i++) {      /* digits only, and not a number that goes around */
            if (v[i] < '0' || v[i] > '9' || n > (INT64_MAX - 9) / 10)
                return -1;
            n = n * 10 + (v[i] - '0');
        }
        r->remain = n;
        if (n == 0)
            r->done = 1;
    }
    if ((v = header(r->hdr, r->hlen, "connection:", &vl)) != NULL && vl == 5 && ieq(v, "close", 5))
        r->conn_close = 1;
    if ((v = header(r->hdr, r->hlen, "retry-after:", &vl)) != NULL) {
        int n = 0;
        for (i = 0; i < vl && v[i] >= '0' && v[i] <= '9' && n < 100000; i++)
            n = n * 10 + (v[i] - '0');
        r->h->retry_after = n;
    }
    return 0;
}

static void deliver(Resp *r, const char *p, size_t n)
{
    if (n && !r->stop && r->body(r->body_ud, p, n))
        r->stop = 1;
}

static int feed_body(Resp *r, const char *p, size_t n)
{
    if (!r->chunked) {
        if (r->remain >= 0) {
            if ((int64_t)n >= r->remain) {
                n = (size_t)r->remain;
                r->done = 1;
            }
            r->remain -= (int64_t)n;
        }
        deliver(r, p, n);
        return 0;
    }
    while (n && !r->done && (!r->stop || r->drain)) {
        char c = *p;
        switch (r->cstate) {
        case CH_SIZE:
            p++, n--;
            if (c == '\n' || c == '\r') {
                if (r->cdigits == 0)
                    return -1;
                if (c == '\r') {
                    r->cstate = CH_SIZE_LF;     /* only \n can come now */
                } else {
                    r->cstate = r->csize ? CH_DATA : CH_TRAILER;
                    r->cdigits = 0;
                    r->trailer_len = 0;
                }
            } else if (r->cdigits >= 0) {
                int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
                if (d < 0) {
                    if (r->cdigits == 0)
                        return -1;
                    r->cdigits = -1;        /* Chunk extension: ignore until the end of the line */
                } else {
                    /* The limit is on the value, so zeros at the start are permitted, but not without end */
                    if (r->csize > MAX_CHUNK / 16 || r->cdigits >= 16)
                        return -1;
                    r->csize = r->csize * 16 + (size_t)d;
                    r->cdigits++;
                }
            } else if (++r->extra > AG_MAX_HEADER) {
                return -1;                  /* a chunk extension without end */
            }
            break;
        case CH_SIZE_LF:
            p++, n--;
            if (c != '\n')
                return -1;
            r->cstate = r->csize ? CH_DATA : CH_TRAILER;
            r->cdigits = 0;
            r->trailer_len = 0;
            break;
        case CH_DATA: {
            size_t k = n < r->csize ? n : r->csize;
            deliver(r, p, k);
            p += k, n -= k;
            r->csize -= k;
            if (r->csize == 0)
                r->cstate = CH_CRLF;
            break;
        }
        case CH_CRLF:
            p++, n--;
            if (c == '\n') {
                r->cstate = CH_SIZE;
                r->cdigits = 0;
            } else if (c != '\r') {
                return -1;
            }
            break;
        case CH_TRAILER:    /* After the last chunk: some trailer field lines, ended by an empty line */
            p++, n--;
            if (c == '\n') {
                if (r->trailer_len == 0)
                    r->done = 1;
                r->trailer_len = 0;
            } else if (c != '\r') {
                r->trailer_len++;
                if (++r->extra > AG_MAX_HEADER)
                    return -1;              /* trailer lines without end */
            }
            break;
        }
    }
    return 0;
}

static int feed(Resp *r, const char *p, size_t n)
{
    if (!r->in_body) {
        while (n) {
            if (r->hlen >= sizeof r->hdr) {
                r->err = "response headers too long";
                return -1;
            }
            r->hdr[r->hlen++] = *p++;
            n--;
            if (r->hlen >= 4 && memcmp(r->hdr + r->hlen - 4, "\r\n\r\n", 4) == 0) {
                if (parse_headers(r) < 0) {
                    r->err = "malformed HTTP response";
                    return -1;
                }
                r->in_body = 1;
                break;
            }
        }
        if (!r->in_body)
            return 0;
    }
    if (n && !r->done && feed_body(r, p, n) < 0) {
        if (r->stop) {          /* the caller has all that it wanted: the rest is only not usable for a new request */
            r->drain = 0;
            return 0;
        }
        r->err = "malformed chunked encoding";
        return -1;
    }
    return 0;
}

void ag_http_close(ag_Agent *A)
{
    if (A->conn_up) {
        A->cfg.transport.close(A->cfg.transport.ud);
        A->conn_up = 0;
    }
}

/* Opens the connection to the API host. Returns 0, or -1 with the cause in err. */
static int conn_open(ag_Agent *A, char *err, size_t errcap)
{
    ag_Transport *t = &A->cfg.transport;
    ag_http_close(A);
    if (strlen(A->cfg.api_host) >= sizeof A->conn_host || t->open(t->ud, A->cfg.api_host, 443) < 0) {
        snprintf(err, errcap, "cannot connect to %s", A->cfg.api_host);
        return -1;
    }
    A->conn_up = 1;
    A->st.connections++;
    strcpy(A->conn_host, A->cfg.api_host);
    return 0;
}

int ag_connect(ag_Agent *A, char *err, size_t errcap)
{
    if (errcap)
        err[0] = 0;
    if (!A->cfg.keep_alive) {
        snprintf(err, errcap, "the platform does not keep a connection open");
        return -1;
    }
    if (A->posting)             /* the connection is in use, and the request keeps it open when it ends */
        return 0;
    if (A->conn_up && strcmp(A->conn_host, A->cfg.api_host) == 0 &&
        A->cfg.now_ms(A->cfg.plat_ud) - A->conn_idle_ms < AG_CONNECT_FRESH_MS)
        return 0;
    if (conn_open(A, err, errcap) < 0)
        return -1;
    A->conn_idle_ms = A->cfg.now_ms(A->cfg.plat_ud);
    return 1;
}

int ag_http_post(ag_Agent *A, ag_Http *h, const char *path, ag_EmitFn emit, void *emit_ud,
                 ag_BodyFn body, void *body_ud, char *err, size_t errcap)
{
    ag_Transport *t = &A->cfg.transport;
    SendState *ss;
    Resp *r;
    size_t body_len = 0;
    char head[512];
    char rbuf[1024];
    int n, rc = -1, reused, got = 0, keep = A->cfg.keep_alive != 0;

    h->status = 0;
    h->retry_after = 0;
    err[0] = 0;
    A->posting = 1;
    emit(A, emit_ud, count_sink, &body_len);

    /* These two structures together are over ten KB; do not put them on the stack */
    ss = ag_realloc(A, NULL, 0, sizeof *ss);
    r = ag_realloc(A, NULL, 0, sizeof *r);
    if (!ss || !r) {
        snprintf(err, errcap, "out of memory");
        goto out;
    }
    memset(r, 0, sizeof *r);
    r->h = h;
    r->body = body;
    r->body_ud = body_ud;
    ss->A = A;
    ss->n = 0;
    ss->failed = 0;

again:
    h->status = 0;
    h->retry_after = 0;
    memset(r, 0, sizeof *r);
    r->h = h;
    r->body = body;
    r->body_ud = body_ud;
    r->drain = keep;
    ss->n = 0;
    ss->failed = 0;
    /* The connection of the request before, if it is still there and goes to the same host */
    reused = A->conn_up && strcmp(A->conn_host, A->cfg.api_host) == 0 &&
             A->cfg.now_ms(A->cfg.plat_ud) - A->conn_idle_ms < AG_KEEP_IDLE_MS;
    if (!reused && conn_open(A, err, errcap) < 0)
        goto out;
    n = snprintf(head, sizeof head,
                 "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\nAccept: text/event-stream\r\n"
                 "anthropic-version: %s\r\nanthropic-beta: %s\r\nConnection: %s\r\nContent-Length: %lu\r\nx-api-key: ",
                 path, A->cfg.api_host, AG_API_VERSION, AG_BETAS, keep ? "keep-alive" : "close", (unsigned long)body_len);
    if (n < 0 || (size_t)n >= sizeof head) {        /* a very long host or path: do not send a cut header */
        snprintf(err, errcap, "request header too long");
        ag_http_close(A);
        goto out;
    }
    send_sink(ss, head, (size_t)n);
    send_sink(ss, A->cfg.api_key, strlen(A->cfg.api_key));      /* The key does not go through the temporary buffer of snprintf */
    send_sink(ss, "\r\n\r\n", 4);
    emit(A, emit_ud, send_sink, ss);
    send_flush(ss);
    memset(ss->buf, 0, sizeof ss->buf);     /* The send buffer held the key */
    if (ss->failed) {
        ag_http_close(A);
        if (reused)             /* the server closed the connection while nobody used it: this is usual. Send again. */
            goto again;
        snprintf(err, errcap, "connection lost while sending the request");
        goto out;
    }
    for (;;) {
        n = t->read(t->ud, rbuf, sizeof rbuf);
        if (n <= 0 && reused && !got && !(A->cfg.poll && A->cfg.poll(A->cfg.plat_ud))) {
            /* No byte of an answer on a connection that was open before: the server closed it while nobody used
             * it, and did not get this request. Send the request again on a new connection. */
            ag_http_close(A);
            goto again;
        }
        if (n < 0) {
            /* A transport can end a read that waits when the user wants to stop. This is not a network error:
             * do not try the request again. */
            if (A->cfg.poll && A->cfg.poll(A->cfg.plat_ud)) {
                A->aborted = 1;
                snprintf(err, errcap, "interrupted");
            } else
                snprintf(err, errcap, "connection lost while reading the response");
            break;
        }
        if (n == 0) {
            if (!r->in_body)
                snprintf(err, errcap, "connection closed before the response");
            else if (r->chunked && !r->done)
                snprintf(err, errcap, "response cut off");
            else if (!r->chunked && r->remain > 0)
                snprintf(err, errcap, "response cut off");
            else
                rc = 0;
            break;
        }
        got = 1;
        if (feed(r, rbuf, (size_t)n) < 0) {
            snprintf(err, errcap, "%s", r->err);
            break;
        }
        if (r->done || r->stop) {
            rc = 0;
            break;
        }
    }
    /* Keep the connection only if this response is complete: the caller usually stops at the last event of the
     * model, and the few bytes that end the body come after it. Wait a short time for them. */
    if (keep && rc == 0 && !A->aborted && h->status == 200 && !r->conn_close && n > 0) {
        int tries;
        for (tries = 0; tries < 4 && !r->done && r->drain && t->read_ms; tries++) {
            n = t->read_ms(t->ud, rbuf, sizeof rbuf, 250);
            if (n <= 0)
                break;
            feed(r, rbuf, (size_t)n);
        }
        if (!r->done || !r->drain || !(r->chunked || r->remain == 0))
            ag_http_close(A);
        else
            A->conn_idle_ms = A->cfg.now_ms(A->cfg.plat_ud);
    } else {
        ag_http_close(A);
    }
out:
    A->posting = 0;
    if (ss)
        ag_realloc(A, ss, sizeof *ss, 0);
    if (r)
        ag_realloc(A, r, sizeof *r, 0);
    return rc;
}

/* ================= SSE ================= */

/* One complete line: a "data:" line goes to the function of the stream */
static int sse_line(ag_Sse *s)
{
    const char *l = s->line.p;
    size_t len = s->line.len;
    int rc = 0;
    if (len && l[len - 1] == '\r')
        len--;
    if (len >= 5 && memcmp(l, "data:", 5) == 0) {
        l += 5, len -= 5;
        if (len && *l == ' ')
            l++, len--;
        rc = s->fn(s->ud, l, len);
    }
    agb_reset(&s->line);
    return rc;
}

/* The stream ended. A last line that has no line end is still an event. */
int ag_sse_flush(ag_Sse *s)
{
    return s->line.len && !s->line.oom ? sse_line(s) : 0;
}

int ag_sse_feed(ag_Sse *s, const char *data, size_t n)
{
    while (n) {
        const char *nl = memchr(data, '\n', n);
        size_t k = nl ? (size_t)(nl - data) : n;
        if (s->line.len + k > AG_MAX_LINE)
            return -1;
        agb_put(&s->line, data, k);
        if (s->line.oom)
            return -1;
        if (!nl)
            break;
        data += k + 1;
        n -= k + 1;
        {
            int rc = sse_line(s);
            if (rc)
                return rc;
        }
    }
    return 0;
}
