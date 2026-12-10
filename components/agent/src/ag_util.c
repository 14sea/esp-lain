/* Buffer and JSON read/write */
#include <stdio.h>
#include <stdlib.h>
#include "ag_int.h"

void *ag_realloc(ag_Agent *A, void *p, size_t osize, size_t nsize)
{
    if (A->cfg.alloc)
        return A->cfg.alloc(A->cfg.alloc_ud, p, osize, nsize);
    if (nsize == 0) {
        free(p);
        return NULL;
    }
    return realloc(p, nsize);
}

/* ================= Buffer ================= */

void agb_init(ag_Buf *b, ag_Agent *A)
{
    b->A = A;
    b->p = NULL;
    b->len = b->cap = 0;
    b->oom = 0;
}

void agb_free(ag_Buf *b)
{
    if (b->p)
        ag_realloc(b->A, b->p, b->cap, 0);
    b->p = NULL;
    b->len = b->cap = 0;
    b->oom = 0;
}

void agb_reset(ag_Buf *b)
{
    b->len = 0;
    b->oom = 0;
}

static int agb_room(ag_Buf *b, size_t n)
{
    size_t need, cap;
    char *p;
    if (b->oom)
        return 0;
    need = b->len + n;
    if (need < b->len) {
        b->oom = 1;
        return 0;
    }
    if (need <= b->cap)
        return 1;
    cap = b->cap ? b->cap : 64;
    while (cap < need) {
        if (cap > ((size_t)-1) / 2) {
            b->oom = 1;
            return 0;
        }
        cap *= 2;
    }
    p = ag_realloc(b->A, b->p, b->cap, cap);
    if (!p) {
        b->oom = 1;
        return 0;
    }
    b->p = p;
    b->cap = cap;
    return 1;
}

void agb_put(ag_Buf *b, const void *data, size_t n)
{
    if (n && agb_room(b, n)) {
        memcpy(b->p + b->len, data, n);
        b->len += n;
    }
}

void agb_puts(ag_Buf *b, const char *s)
{
    agb_put(b, s, strlen(s));
}

void agb_putc(ag_Buf *b, char c)
{
    agb_put(b, &c, 1);
}

void agb_printf(ag_Buf *b, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof tmp)
        n = (int)sizeof tmp - 1;
    agb_put(b, tmp, (size_t)n);
}

char *agb_detach(ag_Buf *b, size_t *len, size_t *cap)
{
    char *p;
    if (b->oom || !agb_room(b, 1)) {    /* agb_room(1): make sure there is memory to hand over */
        agb_free(b);
        return NULL;
    }
    p = ag_realloc(b->A, b->p, b->cap, b->len + 1);     /* Shrink to the exact size; if it cannot shrink, use the old one */
    if (p) {
        b->p = p;
        b->cap = b->len + 1;
    }
    p = b->p;
    *len = b->len;
    *cap = b->cap;
    b->p = NULL;
    b->len = b->cap = 0;
    return p;
}

/* Decode one UTF-8 character from s. If valid, return its byte count; if not valid, return 0 */
static size_t utf8_len(const unsigned char *s, size_t n)
{
    unsigned c = s[0];
    if (c < 0x80)
        return 1;
    if (c >= 0xC2 && c <= 0xDF)
        return (n >= 2 && (s[1] & 0xC0) == 0x80) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if (n < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80)
            return 0;
        if (c == 0xE0 && s[1] < 0xA0)       /* Overlong encoding */
            return 0;
        if (c == 0xED && s[1] >= 0xA0)      /* Surrogate range */
            return 0;
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (n < 4 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80)
            return 0;
        if (c == 0xF0 && s[1] < 0x90)
            return 0;
        if (c == 0xF4 && s[1] >= 0x90)
            return 0;
        return 4;
    }
    return 0;
}

void agb_putb64(ag_Buf *b, const void *data, size_t n)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *d = data;
    char o[240];
    size_t i, k = 0;
    for (i = 0; i + 2 < n; i += 3) {
        unsigned v = (unsigned)d[i] << 16 | (unsigned)d[i + 1] << 8 | d[i + 2];
        o[k++] = T[v >> 18];
        o[k++] = T[v >> 12 & 63];
        o[k++] = T[v >> 6 & 63];
        o[k++] = T[v & 63];
        if (k == sizeof o) {
            agb_put(b, o, k);
            k = 0;
        }
    }
    if (i < n) {
        unsigned v = (unsigned)d[i] << 16 | (i + 1 < n ? (unsigned)d[i + 1] << 8 : 0);
        o[k++] = T[v >> 18];
        o[k++] = T[v >> 12 & 63];
        o[k++] = i + 1 < n ? T[v >> 6 & 63] : '=';
        o[k++] = '=';
    }
    agb_put(b, o, k);
}

void agb_putjstr(ag_Buf *b, const char *str, size_t n)
{
    const unsigned char *s = (const unsigned char *)str;
    size_t i = 0, run = 0;      /* run: start of a run of normal characters not yet written out */
    agb_putc(b, '"');
    while (i < n) {
        unsigned c = s[i];
        size_t k;
        if (c >= 0x20 && c < 0x80 && c != '"' && c != '\\') {
            i++;
            continue;
        }
        k = c >= 0x80 ? utf8_len(s + i, n - i) : 0;
        if (k) {
            i += k;
            continue;
        }
        agb_put(b, s + run, i - run);
        switch (c) {
        case '"': agb_puts(b, "\\\""); break;
        case '\\': agb_puts(b, "\\\\"); break;
        case '\n': agb_puts(b, "\\n"); break;
        case '\r': agb_puts(b, "\\r"); break;
        case '\t': agb_puts(b, "\\t"); break;
        default:
            if (c < 0x20)
                agb_printf(b, "\\u%04x", c);
            else
                agb_puts(b, "\\ufffd");     /* Byte that is not valid UTF-8 */
        }
        i++;
        run = i;
    }
    agb_put(b, s + run, i - run);
    agb_putc(b, '"');
}

/* ================= JSON read ================= */

#define JSON_MAX_DEPTH 64

static const char *ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t'))
        p++;
    return p;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* p points to the opening quote. Returns the position after the closing quote; NULL if invalid */
static const char *skip_string(const char *p, const char *end)
{
    p++;
    while (p < end) {
        unsigned char c = (unsigned char)*p;
        if (c == '"')
            return p + 1;
        if (c < 0x20)
            return NULL;
        if (c == '\\') {
            if (p + 1 >= end)
                return NULL;
            switch (p[1]) {
            case '"': case '\\': case '/': case 'b': case 'f': case 'n': case 'r': case 't':
                p += 2;
                break;
            case 'u':
                if (end - p < 6 || hexval(p[2]) < 0 || hexval(p[3]) < 0 || hexval(p[4]) < 0 || hexval(p[5]) < 0)
                    return NULL;
                p += 6;
                break;
            default:
                return NULL;
            }
        } else {
            p++;
        }
    }
    return NULL;
}

static const char *skip_number(const char *p, const char *end)
{
    const char *s = p;
    if (p < end && *p == '-')
        p++;
    if (p >= end || *p < '0' || *p > '9')
        return NULL;
    if (*p == '0')
        p++;
    else
        while (p < end && *p >= '0' && *p <= '9')
            p++;
    if (p < end && *p == '.') {
        p++;
        if (p >= end || *p < '0' || *p > '9')
            return NULL;
        while (p < end && *p >= '0' && *p <= '9')
            p++;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < end && (*p == '+' || *p == '-'))
            p++;
        if (p >= end || *p < '0' || *p > '9')
            return NULL;
        while (p < end && *p >= '0' && *p <= '9')
            p++;
    }
    return p > s ? p : NULL;
}

static const char *skip_value(const char *p, const char *end, int depth)
{
    p = ws(p, end);
    if (p >= end || depth > JSON_MAX_DEPTH)
        return NULL;
    switch (*p) {
    case '"':
        return skip_string(p, end);
    case '{':
        p = ws(p + 1, end);
        if (p < end && *p == '}')
            return p + 1;
        for (;;) {
            p = ws(p, end);
            if (p >= end || *p != '"')
                return NULL;
            p = skip_string(p, end);
            if (!p)
                return NULL;
            p = ws(p, end);
            if (p >= end || *p != ':')
                return NULL;
            p = skip_value(p + 1, end, depth + 1);
            if (!p)
                return NULL;
            p = ws(p, end);
            if (p >= end)
                return NULL;
            if (*p == '}')
                return p + 1;
            if (*p != ',')
                return NULL;
            p++;
        }
    case '[':
        p = ws(p + 1, end);
        if (p < end && *p == ']')
            return p + 1;
        for (;;) {
            p = skip_value(p, end, depth + 1);
            if (!p)
                return NULL;
            p = ws(p, end);
            if (p >= end)
                return NULL;
            if (*p == ']')
                return p + 1;
            if (*p != ',')
                return NULL;
            p++;
        }
    case 't':
        return (end - p >= 4 && memcmp(p, "true", 4) == 0) ? p + 4 : NULL;
    case 'f':
        return (end - p >= 5 && memcmp(p, "false", 5) == 0) ? p + 5 : NULL;
    case 'n':
        return (end - p >= 4 && memcmp(p, "null", 4) == 0) ? p + 4 : NULL;
    default:
        return skip_number(p, end);
    }
}

int agj_skip(const char *p, const char *end, const char **vend)
{
    const char *e = skip_value(p, end, 0);
    if (!e)
        return -1;
    if (vend)
        *vend = e;
    return 0;
}

int agj_get(const char *p, const char *end, const char *key, const char **vp, const char **vend)
{
    size_t klen = strlen(key);
    p = ws(p, end);
    if (p >= end || *p != '{')
        return 0;
    p = ws(p + 1, end);
    if (p < end && *p == '}')
        return 0;
    for (;;) {
        const char *ks, *ke, *v, *ve;
        p = ws(p, end);
        if (p >= end || *p != '"')
            return 0;
        ks = p + 1;
        p = skip_string(p, end);
        if (!p)
            return 0;
        ke = p - 1;
        p = ws(p, end);
        if (p >= end || *p != ':')
            return 0;
        v = ws(p + 1, end);
        ve = skip_value(v, end, 1);
        if (!ve)
            return 0;
        if ((size_t)(ke - ks) == klen && memcmp(ks, key, klen) == 0) {
            *vp = v;
            *vend = ve;
            return 1;
        }
        p = ws(ve, end);
        if (p >= end || *p != ',')
            return 0;
        p++;
    }
}

int agj_path(const char *p, const char *end, const char *path, const char **vp, const char **vend)
{
    char key[48];
    for (;;) {
        const char *dot = strchr(path, '.');
        size_t n = dot ? (size_t)(dot - path) : strlen(path);
        if (n >= sizeof key)
            return 0;
        memcpy(key, path, n);
        key[n] = 0;
        if (!agj_get(p, end, key, &p, &end))
            return 0;
        if (!dot)
            break;
        path = dot + 1;
    }
    *vp = p;
    *vend = end;
    return 1;
}

static void put_utf8(ag_Buf *out, unsigned cp)
{
    char u[4];
    if (cp < 0x80) {
        u[0] = (char)cp;
        agb_put(out, u, 1);
    } else if (cp < 0x800) {
        u[0] = (char)(0xC0 | (cp >> 6));
        u[1] = (char)(0x80 | (cp & 0x3F));
        agb_put(out, u, 2);
    } else if (cp < 0x10000) {
        u[0] = (char)(0xE0 | (cp >> 12));
        u[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[2] = (char)(0x80 | (cp & 0x3F));
        agb_put(out, u, 3);
    } else {
        u[0] = (char)(0xF0 | (cp >> 18));
        u[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        u[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[3] = (char)(0x80 | (cp & 0x3F));
        agb_put(out, u, 4);
    }
}

static unsigned hex4(const char *p)
{
    return (unsigned)(hexval(p[0]) << 12 | hexval(p[1]) << 8 | hexval(p[2]) << 4 | hexval(p[3]));
}

int agj_str(ag_Buf *out, const char *vp, const char *vend)
{
    const char *p, *e, *run;
    if (vend - vp < 2 || *vp != '"' || !skip_string(vp, vend))
        return -1;
    p = run = vp + 1;
    e = vend - 1;
    while (p < e) {
        unsigned cp;
        if (*p != '\\') {
            p++;
            continue;
        }
        agb_put(out, run, (size_t)(p - run));
        switch (p[1]) {
        case 'b': agb_putc(out, '\b'); p += 2; break;
        case 'f': agb_putc(out, '\f'); p += 2; break;
        case 'n': agb_putc(out, '\n'); p += 2; break;
        case 'r': agb_putc(out, '\r'); p += 2; break;
        case 't': agb_putc(out, '\t'); p += 2; break;
        case 'u':
            cp = hex4(p + 2);
            p += 6;
            if (cp >= 0xD800 && cp <= 0xDBFF) {     /* High surrogate: a low surrogate must follow */
                if (e - p >= 6 && p[0] == '\\' && p[1] == 'u' && hex4(p + 2) >= 0xDC00 && hex4(p + 2) <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (hex4(p + 2) - 0xDC00);
                    p += 6;
                } else {
                    cp = 0xFFFD;
                }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            put_utf8(out, cp);
            break;
        default:        /* \" \\ \/ */
            agb_putc(out, p[1]);
            p += 2;
        }
        run = p;
    }
    agb_put(out, run, (size_t)(p - run));
    return 0;
}

int agj_streq(const char *vp, const char *vend, const char *lit)
{
    size_t n = strlen(lit);
    return vend - vp == (ptrdiff_t)(n + 2) && vp[0] == '"' && memcmp(vp + 1, lit, n) == 0;
}

int64_t agj_int(const char *vp, const char *vend, int64_t def)
{
    int64_t v = 0;
    int neg = 0;
    const char *p = vp;
    if (p < vend && *p == '-') {
        neg = 1;
        p++;
    }
    if (p >= vend || *p < '0' || *p > '9')
        return def;
    while (p < vend && *p >= '0' && *p <= '9') {
        if (v > (INT64_MAX - 9) / 10)
            return def;
        v = v * 10 + (*p - '0');
        p++;
    }
    if (p != vend)      /* A number with a fraction or exponent is not an integer */
        return def;
    return neg ? -v : v;
}

int agj_strn(char *dst, size_t cap, const char *vp, const char *vend)
{
    /* Only for short values without escapes (id, type name); an escaped character keeps its backslash unchanged */
    size_t n;
    if (vend - vp < 2 || *vp != '"')
        return -1;
    n = (size_t)(vend - vp) - 2;
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, vp + 1, n);
    dst[n] = 0;
    return (int)n;
}

const char *agj_first(const char *p, const char *end)
{
    p = ws(p, end);
    if (p >= end || *p != '[')
        return NULL;
    p = ws(p + 1, end);
    if (p >= end || *p == ']')
        return NULL;
    return p;
}

const char *agj_next(const char *elem, const char *end)
{
    const char *p = skip_value(elem, end, 1);
    if (!p)
        return NULL;
    p = ws(p, end);
    if (p >= end || *p != ',')
        return NULL;
    return ws(p + 1, end);
}
