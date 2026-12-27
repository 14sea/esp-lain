/* Tests of the HTTP response parser of the firmware (firmware/agent/main/httpc.c). The parser is pure C, so it runs
 * on the host. Each response goes through the parser in one piece, byte by byte, and in pieces of many sizes: the
 * result must be the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "httpc.h"

static int checks, failed;
#define CHECK(c)                                                                    \
    do {                                                                            \
        checks++;                                                                   \
        if (!(c)) {                                                                 \
            failed++;                                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                     \
        }                                                                           \
    } while (0)

typedef struct {
    char body[70000];
    size_t len;
} Sink;

static void sink(void *ud, const char *d, size_t n)
{
    Sink *s = ud;
    if (s->len + n <= sizeof s->body)
        memcpy(s->body + s->len, d, n);
    s->len += n;
}

/* Runs `in` through a new parser in pieces of `step` bytes (0 = one piece). eof: the connection closes after the data.
 * Returns the number of bytes that the parser used. */
static size_t run(httpc *p, Sink *s, const char *in, size_t n, size_t step, int eof, int head)
{
    size_t used = 0;
    httpc_init(p, head);
    s->len = 0;
    if (step == 0)
        step = n ? n : 1;
    while (used < n && !p->done && !p->err) {
        size_t k = n - used < step ? n - used : step;
        size_t got = httpc_feed(p, in + used, k, sink, s);
        used += got;
        if (got < k)
            break;
    }
    if (eof && used == n)
        httpc_eof(p);
    return used;
}

typedef struct {
    const char *name, *in;
    int eof, head;
    int status, done, err, keep;
    const char *body, *type;
    size_t rest;        /* bytes of `in` that are after the response: the parser must not use them */
} Case;

static const Case cases[] = {
    {"length", "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 13\r\n\r\n{\"text\":\"hi\"}", 0, 0, 200, 1, 0, 1,
     "{\"text\":\"hi\"}", "application/json", 0},
    {"length, bytes after it", "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nokHTTP/1.1 500", 0, 0, 200, 1, 0, 1, "ok", "", 12},
    {"length 0", "HTTP/1.1 200 OK\r\ncontent-length: 0\r\n\r\n", 0, 0, 200, 1, 0, 1, "", "", 0},
    {"header names in other case, spaces", "HTTP/1.1 404 Not Found\r\nCONTENT-LENGTH:   3  \r\ncontent-TYPE:\ttext/plain; charset=utf-8  \r\n\r\nabc", 0, 0,
     404, 1, 0, 1, "abc", "text/plain; charset=utf-8", 0},
    {"line ends without CR", "HTTP/1.1 200 OK\nContent-Length: 3\n\nabc", 0, 0, 200, 1, 0, 1, "abc", "", 0},
    {"chunked", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Type: audio/pcm; rate=24000\r\n\r\n3\r\nabc\r\nA\r\n0123456789\r\n0\r\n\r\n",
     0, 0, 200, 1, 0, 1, "abc0123456789", "audio/pcm; rate=24000", 0},
    {"chunked with extension and trailer",
     "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, Chunked\r\n\r\n4;name=value\r\nwxyz\r\n1 ; x\r\n!\r\n0\r\nX-Sum: 1\r\nX-More: 2\r\n\r\nnext", 0, 0, 200, 1,
     0, 1, "wxyz!", "", 4},
    {"chunked wins over a length", "HTTP/1.1 200 OK\r\nContent-Length: 999\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nhi\r\n0\r\n\r\n", 0, 0, 200, 1, 0, 1,
     "hi", "", 0},
    {"body until the connection closes", "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<p>all of it</p>", 1, 0, 200, 1, 0, 0, "<p>all of it</p>",
     "text/html", 0},
    {"connection: close", "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 1\r\n\r\nx", 0, 0, 200, 1, 0, 0, "x", "", 0},
    {"connection: a list with close", "HTTP/1.1 200 OK\r\nConnection: Upgrade, Close\r\nContent-Length: 1\r\n\r\nx", 0, 0, 200, 1, 0, 0, "x", "", 0},
    {"HTTP/1.0 closes", "HTTP/1.0 200 OK\r\nContent-Length: 1\r\n\r\nx", 0, 0, 200, 1, 0, 0, "x", "", 0},
    {"HTTP/1.0 with keep-alive", "HTTP/1.0 200 OK\r\nConnection: keep-alive\r\nContent-Length: 1\r\n\r\nx", 0, 0, 200, 1, 0, 1, "x", "", 0},
    {"100 Continue first", "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\nok", 0, 0, 201, 1, 0, 1, "ok", "", 0},
    {"103 with headers first", "HTTP/1.1 103 Early Hints\r\nLink: </a>\r\nContent-Type: no/no\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nz", 0, 0, 200,
     1, 0, 1, "z", "", 0},
    {"204 has no body", "HTTP/1.1 204 No Content\r\n\r\nHTTP/1.1 200", 0, 0, 204, 1, 0, 1, "", "", 12},
    {"304 has no body", "HTTP/1.1 304 Not Modified\r\nContent-Length: 50\r\n\r\n", 0, 0, 304, 1, 0, 1, "", "", 0},
    {"answer to HEAD has no body", "HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\n", 0, 1, 200, 1, 0, 1, "", "", 0},
    {"empty line before the status line", "\r\nHTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nq", 0, 0, 200, 1, 0, 1, "q", "", 0},
    {"status line without a reason", "HTTP/1.1 200\r\nContent-Length: 1\r\n\r\nq", 0, 0, 200, 1, 0, 1, "q", "", 0},
    {"old header continuation line", "HTTP/1.1 200 OK\r\nX-A: 1\r\n Content-Length: 9\r\nContent-Length: 1\r\n\r\nq", 0, 0, 200, 1, 0, 1, "q", "", 0},
    {"the same length two times", "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nq", 0, 0, 200, 1, 0, 1, "q", "", 0},
    /* errors */
    {"not HTTP", "SSH-2.0-OpenSSH\r\n", 0, 0, 0, 0, HTTPC_E_STATUS, 0, "", "", 0},
    {"HTTP/2 status line", "HTTP/2 200\r\n\r\n", 0, 0, 0, 0, HTTPC_E_STATUS, 0, "", "", 0},
    {"status with 2 digits", "HTTP/1.1 20 OK\r\n\r\n", 0, 0, 0, 0, HTTPC_E_STATUS, 0, "", "", 0},
    {"status 099", "HTTP/1.1 099 OK\r\n\r\n", 0, 0, 0, 0, HTTPC_E_STATUS, 0, "", "", 0},
    {"bad length", "HTTP/1.1 200 OK\r\nContent-Length: 12x\r\n\r\n", 0, 0, 200, 0, HTTPC_E_HEADER, 0, "", "", 0},
    {"empty length", "HTTP/1.1 200 OK\r\nContent-Length:\r\n\r\n", 0, 0, 200, 0, HTTPC_E_HEADER, 0, "", "", 0},
    {"two different lengths", "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nqq", 0, 0, 200, 0, HTTPC_E_HEADER, 0, "", "", 0},
    {"bad chunk size", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nxyz\r\n", 0, 0, 200, 0, HTTPC_E_CHUNK, 0, "", "", 0},
    {"empty chunk size", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n\r\n", 0, 0, 200, 0, HTTPC_E_CHUNK, 0, "", "", 0},
    {"no line end after chunk data", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nabcd\r\n", 0, 0, 200, 0, HTTPC_E_CHUNK, 0, "ab", "", 0},
    {"closed in the status line", "HTTP/1.1 2", 1, 0, 0, 0, HTTPC_E_EOF, 0, "", "", 0},
    {"closed in the headers", "HTTP/1.1 200 OK\r\nContent-Le", 1, 0, 200, 0, HTTPC_E_EOF, 0, "", "", 0},
    {"closed in a body with a length", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n12345", 1, 0, 200, 0, HTTPC_E_EOF, 0, "12345", "", 0},
    {"closed in a chunk", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n8\r\n1234", 1, 0, 200, 0, HTTPC_E_EOF, 0, "1234", "", 0},
    {"closed before the last chunk", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\n1234\r\n", 1, 0, 200, 0, HTTPC_E_EOF, 0, "1234", "", 0},
    {"closed in the trailer", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n", 1, 0, 200, 0, HTTPC_E_EOF, 0, "", "", 0},
    {"status 101", "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n", 0, 0, 101, 0, HTTPC_E_UPGRADE, 0, "", "", 0},
};

static void test_cases(void)
{
    static Sink s;
    static const size_t steps[] = {0, 1, 2, 3, 5, 7, 16, 61};
    size_t c, k;
    for (c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        const Case *t = &cases[c];
        size_t n = strlen(t->in);
        for (k = 0; k < sizeof steps / sizeof steps[0]; k++) {
            httpc p;
            size_t used = run(&p, &s, t->in, n, steps[k], t->eof, t->head);
            int ok = p.status == t->status && p.done == t->done && p.err == t->err && (!p.done || p.keep == t->keep) &&
                     s.len == strlen(t->body) && memcmp(s.body, t->body, s.len) == 0 && (int64_t)s.len == p.body_bytes &&
                     (!p.done || strcmp(p.type, t->type) == 0) && (!p.done || used == n - t->rest);
            checks++;
            if (!ok) {
                failed++;
                printf("FAIL case \"%s\", pieces of %lu: status %d done %d err %d keep %d body %lu bytes type \"%s\" used %lu of %lu\n", t->name,
                       (unsigned long)steps[k], p.status, p.done, p.err, p.keep, (unsigned long)s.len, p.type, (unsigned long)used, (unsigned long)n);
            }
        }
    }
}

/* A body of 65536 bytes in chunks of many sizes, with all byte values: the parser must give back the same bytes. */
static void test_large(void)
{
    static Sink s;
    static char in[90000], want[65536];
    static const size_t steps[] = {0, 1, 9, 100, 1460, 4096};
    size_t n = 0, off = 0, size = 1, k;
    httpc p;
    for (k = 0; k < sizeof want; k++)
        want[k] = (char)(k * 7 + k / 251);
    n += (size_t)sprintf(in + n, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n");
    while (off < sizeof want) {
        size_t len = size < sizeof want - off ? size : sizeof want - off;
        n += (size_t)sprintf(in + n, "%lX\r\n", (unsigned long)len);
        memcpy(in + n, want + off, len);
        n += len;
        in[n++] = '\r';
        in[n++] = '\n';
        off += len;
        size = size * 3 % 4099 + 1;
    }
    n += (size_t)sprintf(in + n, "0\r\n\r\n");
    for (k = 0; k < sizeof steps / sizeof steps[0]; k++) {
        size_t used = run(&p, &s, in, n, steps[k], 0, 0);
        CHECK(p.done && !p.err && p.keep && used == n);
        CHECK(s.len == sizeof want && memcmp(s.body, want, sizeof want) == 0);
    }
}

/* Long header lines are permitted (the part after the first bytes is ignored), but not too many header bytes. */
static void test_long_headers(void)
{
    static Sink s;
    static char in[HTTPC_HEAD_MAX + 4096];
    size_t n = 0, i;
    httpc p;
    n += (size_t)sprintf(in + n, "HTTP/1.1 200 OK\r\nSet-Cookie: ");
    for (i = 0; i < 3000; i++)
        in[n++] = (char)('a' + i % 26);
    n += (size_t)sprintf(in + n, "\r\nContent-Length: 2\r\n\r\nok");
    run(&p, &s, in, n, 0, 0, 0);
    CHECK(p.done && !p.err && s.len == 2 && memcmp(s.body, "ok", 2) == 0);
    run(&p, &s, in, n, 1, 0, 0);
    CHECK(p.done && !p.err && s.len == 2);

    /* a Content-Length line that is longer than the line buffer cannot be read: an error, not a wrong number */
    n = (size_t)sprintf(in, "HTTP/1.1 200 OK\r\nContent-Length: 2");
    for (i = 0; i < HTTPC_LINE; i++)
        in[n++] = ' ';
    n += (size_t)sprintf(in + n, "\r\n\r\nok");
    run(&p, &s, in, n, 0, 0, 0);
    CHECK(!p.done && p.err == HTTPC_E_HEADER);

    n = (size_t)sprintf(in, "HTTP/1.1 200 OK\r\n");
    while (n < HTTPC_HEAD_MAX + 100)
        n += (size_t)sprintf(in + n, "X-Pad: 0123456789012345678901234567890123456789\r\n");
    n += (size_t)sprintf(in + n, "\r\n");
    run(&p, &s, in, n, 0, 0, 0);
    CHECK(!p.done && p.err == HTTPC_E_BIG);
    run(&p, &s, in, n, 1, 0, 0);
    CHECK(!p.done && p.err == HTTPC_E_BIG);
}

/* After the end or an error, the parser takes no more bytes, and eof changes nothing. */
static void test_after_end(void)
{
    static Sink s;
    httpc p;
    const char *in = "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx";
    run(&p, &s, in, strlen(in), 0, 0, 0);
    CHECK(p.done && p.keep);
    CHECK(httpc_feed(&p, "more", 4, sink, &s) == 0 && s.len == 1);
    httpc_eof(&p);
    CHECK(p.done && !p.err && p.keep);
    run(&p, &s, "junk\r\n", 6, 0, 0, 0);
    CHECK(p.err == HTTPC_E_STATUS);
    CHECK(httpc_feed(&p, "more", 4, sink, &s) == 0);
    httpc_eof(&p);
    CHECK(p.err == HTTPC_E_STATUS && !p.done);
    /* a NULL function for the body is permitted */
    httpc_init(&p, 0);
    CHECK(httpc_feed(&p, in, strlen(in), NULL, NULL) == strlen(in) && p.done && p.body_bytes == 1);
}

/* in_body: the caller can use the status and the type before the body is complete. */
static void test_in_body(void)
{
    static Sink s;
    httpc p;
    const char *head = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nTransfer-Encoding: chunked\r\n";
    const char *in = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    httpc_init(&p, 0);
    s.len = 0;
    CHECK(httpc_feed(&p, head, strlen(head), sink, &s) == strlen(head));
    CHECK(p.status == 200 && !p.in_body && !p.done);        /* the empty line did not come yet */
    CHECK(httpc_feed(&p, "\r\n", 2, sink, &s) == 2);
    CHECK(p.in_body && !p.done && !p.err && strcmp(p.type, "audio/pcm") == 0 && s.len == 0);
    CHECK(httpc_feed(&p, "3\r\nabc\r\n", 8, sink, &s) == 8 && p.in_body && !p.done && s.len == 3);
    CHECK(httpc_feed(&p, "0\r\n\r\n", 5, sink, &s) == 5 && p.in_body && p.done && p.keep);
    run(&p, &s, in, strlen(in), 1, 0, 0);
    CHECK(p.in_body && p.done);                             /* a response without a body */
    run(&p, &s, "HTTP/1.1 200 OK\r\n\r\n", 19, 0, 0, 1);
    CHECK(p.in_body && p.done);                             /* the response to HEAD */
    run(&p, &s, "HTTP/1.1 200 OK\r\n\r\nabc", 22, 0, 0, 0);
    CHECK(p.in_body && !p.done && s.len == 3);              /* a body that ends with the connection */
    run(&p, &s, "junk\r\n\r\n", 8, 0, 0, 0);
    CHECK(!p.in_body && p.err);
}

int main(void)
{
    test_in_body();
    test_cases();
    test_large();
    test_long_headers();
    test_after_end();
    if (failed) {
        printf("httpc FAILED: %d of %d\n", failed, checks);
        return 1;
    }
    printf("httpc ok\t%d/%d\n", checks, checks);
    return 0;
}
