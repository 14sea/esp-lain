/* Parser for one HTTP/1.1 response, for https.c. Pure C99 with no platform dependency: tests/httpc_test.c runs it
 * on the host. The caller reads bytes from the connection and gives them to the parser; the parser gives the bytes of
 * the body to a function of the caller. It keeps no body data, so the size of a response has no limit here. */
#ifndef HTTPC_H
#define HTTPC_H

#include <stddef.h>
#include <stdint.h>

#define HTTPC_LINE 256          /* bytes of one header line that are kept; the rest of a longer line is ignored */
#define HTTPC_HEAD_MAX 32768    /* a response with more bytes than this before its body is an error */

enum {
    HTTPC_E_STATUS = 1,         /* the first line is not a status line of HTTP/1.x */
    HTTPC_E_HEADER,             /* a header that this parser needs has a bad value */
    HTTPC_E_CHUNK,              /* the chunked encoding is damaged */
    HTTPC_E_BIG,                /* too many header bytes */
    HTTPC_E_EOF,                /* the connection closed before the end of the response */
    HTTPC_E_UPGRADE             /* the server changes the protocol (status 101) */
};

typedef struct httpc {
    int status;                 /* the status code; 0 until the status line is complete */
    int in_body;                /* the headers are complete: status and type are final, and the body follows (or `done`) */
    int done;                   /* the response is complete */
    int err;                    /* not 0: one of HTTPC_E_...; the connection is of no use any more */
    int keep;                   /* after `done`: the connection can carry one more request */
    int64_t body_bytes;         /* body bytes given to the function until now */
    char type[80];              /* the value of Content-Type, or "" */
    /* The fields below are for the parser only. */
    int state, head, v11, chunked, has_len, close, keepalive, long_line;
    int64_t left;               /* body bytes that must still come: of the body (Content-Length) or of one chunk */
    size_t head_bytes, llen;
    char line[HTTPC_LINE];
} httpc;

typedef void (*httpc_body)(void *ud, const char *data, size_t n);

/* head_request: the request was HEAD, so the response has no body. */
void httpc_init(httpc *p, int head_request);
/* Gives n bytes from the connection to the parser. fn gets each piece of the body (fn can be NULL). Returns the
 * number of bytes that were used: less than n only when the response ended before them, or after an error. */
size_t httpc_feed(httpc *p, const char *data, size_t n, httpc_body fn, void *ud);
/* The server closed the connection. A body without a length ends in this way (done); each other case is an error. */
void httpc_eof(httpc *p);

#endif
