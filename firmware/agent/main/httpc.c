/* Parser for one HTTP/1.1 response. See httpc.h. */
#include <string.h>
#include "httpc.h"

enum { S_STATUS, S_HEADER, S_BODY_LEN, S_BODY_EOF, S_CHUNK_SIZE, S_CHUNK_DATA, S_CHUNK_END, S_TRAILER };

void httpc_init(httpc *p, int head_request)
{
    memset(p, 0, sizeof *p);
    p->state = S_STATUS;
    p->head = head_request;
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* Is `name` (lower case) the name of the header in `line`? Returns the start of the value, or NULL. */
static const char *header(const char *line, const char *name)
{
    size_t i;
    for (i = 0; name[i]; i++)
        if (lower((unsigned char)line[i]) != name[i])
            return NULL;
    if (line[i] != ':')
        return NULL;
    for (i++; line[i] == ' ' || line[i] == '\t'; i++)
        ;
    return line + i;
}

/* Does the list of words in `v` (divided by commas) contain `word` (lower case)? */
static int has_word(const char *v, const char *word)
{
    size_t n = strlen(word);
    while (*v) {
        size_t i;
        while (*v == ' ' || *v == '\t' || *v == ',')
            v++;
        for (i = 0; i < n && lower((unsigned char)v[i]) == word[i]; i++)
            ;
        if (i == n && (v[n] == 0 || v[n] == ',' || v[n] == ' ' || v[n] == '\t' || v[n] == ';'))
            return 1;
        while (*v && *v != ',')
            v++;
    }
    return 0;
}

static void finish(httpc *p)
{
    p->done = 1;
    /* HTTP/1.1 keeps the connection unless a side says "close"; HTTP/1.0 closes it unless the server says "keep-alive".
     * A body that ends with the connection (S_BODY_EOF) never comes here: httpc_eof ends it. */
    p->keep = p->v11 ? !p->close : p->keepalive && !p->close;
}

static void status_line(httpc *p)
{
    const char *s = p->line;
    if (p->llen == 0)           /* an empty line before the status line: some servers send one after a response */
        return;
    if (p->long_line || strncmp(s, "HTTP/1.", 7) != 0 || (s[7] != '0' && s[7] != '1') || s[8] != ' ' || s[9] < '1' || s[9] > '9' ||
        s[10] < '0' || s[10] > '9' || s[11] < '0' || s[11] > '9' || (s[12] != ' ' && s[12] != 0)) {
        p->err = HTTPC_E_STATUS;
        return;
    }
    p->v11 = s[7] == '1';
    p->status = (s[9] - '0') * 100 + (s[10] - '0') * 10 + (s[11] - '0');
    p->state = S_HEADER;
}

static void header_line(httpc *p)
{
    const char *v;
    if (p->llen == 0) {         /* the end of the headers */
        if (p->status == 101) {
            p->err = HTTPC_E_UPGRADE;
        } else if (p->status < 200) {       /* 100 Continue and the like: the real response comes after it */
            int head = p->head;
            size_t used = p->head_bytes;
            httpc_init(p, head);
            p->head_bytes = used;
        } else if (p->head || p->status == 204 || p->status == 304) {
            p->in_body = 1;
            finish(p);
        } else if (p->chunked) {
            p->in_body = 1;
            p->state = S_CHUNK_SIZE;
        } else if (p->has_len) {
            p->in_body = 1;
            if (p->left == 0)
                finish(p);
            else
                p->state = S_BODY_LEN;
        } else {
            p->in_body = 1;
            p->state = S_BODY_EOF;
        }
        return;
    }
    if (p->line[0] == ' ' || p->line[0] == '\t')    /* an old way to continue the header of the line before: ignore it */
        return;
    if ((v = header(p->line, "content-length")) != NULL) {
        int64_t n = 0;
        size_t i;
        for (i = 0; v[i] >= '0' && v[i] <= '9' && i < 15; i++)
            n = n * 10 + (v[i] - '0');
        while (v[i] == ' ' || v[i] == '\t')
            i++;
        if (i == 0 || v[i] != 0 || p->long_line || (p->has_len && p->left != n)) {
            p->err = HTTPC_E_HEADER;
            return;
        }
        p->has_len = 1;
        p->left = n;
    } else if ((v = header(p->line, "transfer-encoding")) != NULL) {
        if (has_word(v, "chunked"))
            p->chunked = 1;
    } else if ((v = header(p->line, "connection")) != NULL) {
        if (has_word(v, "close"))
            p->close = 1;
        if (has_word(v, "keep-alive"))
            p->keepalive = 1;
    } else if ((v = header(p->line, "content-type")) != NULL) {
        size_t n = strlen(v);
        while (n && (v[n - 1] == ' ' || v[n - 1] == '\t'))
            n--;
        if (n >= sizeof p->type)
            n = sizeof p->type - 1;
        memcpy(p->type, v, n);
        p->type[n] = 0;
    }
}

static void chunk_size_line(httpc *p)
{
    int64_t n = 0;
    size_t i;
    for (i = 0; i < 12; i++) {
        int c = lower((unsigned char)p->line[i]);
        if (c >= '0' && c <= '9')
            n = n * 16 + (c - '0');
        else if (c >= 'a' && c <= 'f')
            n = n * 16 + (c - 'a' + 10);
        else
            break;
    }
    /* After the number: the end of the line, or an extension that starts with ';' (spaces before it are permitted). */
    while (p->line[i] == ' ' || p->line[i] == '\t')
        i++;
    if (i == 0 || (p->line[i] != 0 && p->line[i] != ';')) {
        p->err = HTTPC_E_CHUNK;
        return;
    }
    p->left = n;
    p->state = n ? S_CHUNK_DATA : S_TRAILER;
}

static void line_done(httpc *p)
{
    if (p->llen && p->line[p->llen - 1] == '\r')
        p->llen--;
    p->line[p->llen] = 0;
    switch (p->state) {
    case S_STATUS: status_line(p); break;
    case S_HEADER: header_line(p); break;
    case S_CHUNK_SIZE: chunk_size_line(p); break;
    case S_CHUNK_END:           /* the line end after the data of a chunk */
        if (p->llen)
            p->err = HTTPC_E_CHUNK;
        else
            p->state = S_CHUNK_SIZE;
        break;
    case S_TRAILER:             /* headers after the last chunk: not used; an empty line ends the response */
        if (p->llen == 0)
            finish(p);
        break;
    default: break;
    }
    p->llen = 0;
    p->long_line = 0;
}

size_t httpc_feed(httpc *p, const char *data, size_t n, httpc_body fn, void *ud)
{
    size_t i = 0;
    while (i < n && !p->done && !p->err) {
        if (p->state == S_BODY_LEN || p->state == S_CHUNK_DATA || p->state == S_BODY_EOF) {
            size_t k = n - i;
            if (p->state != S_BODY_EOF && (int64_t)k > p->left)
                k = (size_t)p->left;
            if (fn)
                fn(ud, data + i, k);
            p->body_bytes += (int64_t)k;
            i += k;
            if (p->state == S_BODY_EOF)
                continue;
            p->left -= (int64_t)k;
            if (p->left == 0) {
                if (p->state == S_BODY_LEN)
                    finish(p);
                else
                    p->state = S_CHUNK_END;
            }
        } else {
            char c = data[i++];
            if (p->state == S_STATUS || p->state == S_HEADER || p->state == S_TRAILER)
                if (++p->head_bytes > HTTPC_HEAD_MAX) {
                    p->err = HTTPC_E_BIG;
                    break;
                }
            if (c == '\n')
                line_done(p);
            else if (p->llen < HTTPC_LINE - 1)
                p->line[p->llen++] = c;
            else
                p->long_line = 1;       /* the start of the line is kept: it has the name of the header */
        }
    }
    return i;
}

void httpc_eof(httpc *p)
{
    if (p->done || p->err)
        return;
    if (p->state == S_BODY_EOF) {
        p->done = 1;
        p->keep = 0;
    } else {
        p->err = HTTPC_E_EOF;
    }
}
