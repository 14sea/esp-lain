/* sal standard library: basic functions, string, table, math. Pure computation only; no files or hardware (the host registers those). */
#include "sal_int.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>

#define ARG(i) (S->cbase + (i) - 1)     /* only valid when i <= nargs */

static void pushv(sal_State *S, const Value *v)
{
    if (S->sp >= S->stack_last)
        salx_error(S, "stack overflow");
    *S->sp++ = *v;
}

static Table *argtable(sal_State *S, int nargs, int arg)
{
    if (arg > nargs || ARG(arg)->t != V_TABLE)
        salx_error(S, "bad argument #%d (table expected, got %s)", arg, arg > nargs ? "no value" : salx_typename(ARG(arg)));
    return tblv(ARG(arg));
}

static void needarg(sal_State *S, int nargs, int arg)
{
    if (arg > nargs)
        salx_error(S, "bad argument #%d (value expected)", arg);
}

/* ================= Basic functions ================= */

int salx_pcall_marker(sal_State *S, int nargs)
{
    (void)nargs;
    salx_error(S, "pcall: internal error");     /* the VM recognizes this function and handles it inline, so we never get here */
}

static int b_print(sal_State *S, int nargs)
{
    int i;
    for (i = 1; i <= nargs; i++) {
        Str *s = salx_tostr(S, ARG(i));
        if (i > 1)
            S->write(S->write_ud, "\t", 1);
        S->write(S->write_ud, s->s, s->len);
    }
    S->write(S->write_ud, "\n", 1);
    return 0;
}

static int b_type(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    sal_pushstring(S, salx_typename(ARG(1)));
    return 1;
}

static int b_tostring(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    sal_pushtostring(S, 1);
    return 1;
}

static int b_tonumber(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    if (nargs >= 2 && !isnil(ARG(2))) {
        int64_t base = sal_checkinteger(S, 2);
        size_t len;
        const char *s = sal_checklstring(S, 1, &len), *e = s + len;
        uint64_t u = 0;
        int neg = 0, any = 0;
        if (base < 2 || base > 36)
            salx_error(S, "bad argument #2 (base out of range)");
        while (s < e && (*s == ' ' || (*s >= '\t' && *s <= '\r')))
            s++;
        while (e > s && (e[-1] == ' ' || (e[-1] >= '\t' && e[-1] <= '\r')))
            e--;
        if (s < e && *s == '-') {
            neg = 1;
            s++;
        } else if (s < e && *s == '+') {
            s++;
        }
        for (; s < e; s++) {
            int c = (unsigned char)*s, d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
            else break;
            if (d >= base)
                break;
            u = u * (uint64_t)base + (unsigned)d;
            any = 1;
        }
        if (!any || s != e)
            sal_pushnil(S);
        else
            sal_pushinteger(S, (int64_t)(neg ? 0u - u : u));
        return 1;
    }
    if (isnum(ARG(1))) {
        sal_pushvalue(S, 1);
    } else if (ARG(1)->t == V_STR) {
        Value v;
        if (salx_str2num(strv(ARG(1))->s, strv(ARG(1))->len, &v))
            pushv(S, &v);
        else
            sal_pushnil(S);
    } else {
        sal_pushnil(S);
    }
    return 1;
}

static int b_next(sal_State *S, int nargs)
{
    argtable(S, nargs, 1);
    if (nargs < 2)
        sal_pushnil(S);
    else
        sal_settop(S, 2);
    if (sal_next(S, 1))
        return 2;
    sal_pushnil(S);
    return 1;
}

static int b_pairs(sal_State *S, int nargs)
{
    argtable(S, nargs, 1);
    sal_pushcfunction(S, b_next);
    sal_pushvalue(S, 1);
    sal_pushnil(S);
    return 3;
}

static int ipairs_iter(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    int64_t i = sal_checkinteger(S, 2) + 1;
    const Value *v = salx_tgeti(t, i);
    if (isnil(v)) {
        sal_pushnil(S);
        return 1;
    }
    sal_pushinteger(S, i);
    pushv(S, v);
    return 2;
}

static int b_ipairs(sal_State *S, int nargs)
{
    argtable(S, nargs, 1);
    sal_pushcfunction(S, ipairs_iter);
    sal_pushvalue(S, 1);
    sal_pushinteger(S, 0);
    return 3;
}

static int b_select(sal_State *S, int nargs)
{
    int64_t n;
    needarg(S, nargs, 1);
    if (ARG(1)->t == V_STR && strv(ARG(1))->len == 1 && strv(ARG(1))->s[0] == '#') {
        sal_pushinteger(S, nargs - 1);
        return 1;
    }
    n = sal_checkinteger(S, 1);
    if (n < 0)
        n = nargs + n;
    else if (n > nargs)
        n = nargs;
    if (n < 1)
        salx_error(S, "bad argument #1 to 'select' (index out of range)");
    return nargs - (int)n;      /* the values to return are already on the top of the stack */
}

static int b_error(sal_State *S, int nargs)
{
    int64_t level = sal_optinteger(S, nargs, 2, 1);
    Value v = nargs >= 1 ? *ARG(1) : salx_nil;
    if (v.t == V_STR && level > 0) {
        char pos[100];
        salx_where(S, level > 1000 ? 1000 : (int)level, pos, sizeof pos);
        if (pos[0]) {
            Buf b;
            salx_bufinit(S, &b);
            salx_bufadd(&b, pos, strlen(pos));
            salx_bufadd(&b, strv(&v)->s, strv(&v)->len);
            salx_buffinish(&b);
            v = *b.slot;
        }
    }
    S->errval = v;
    salx_throw(S);
}

static int b_assert(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    if (!isfalsy(ARG(1)))
        return nargs;
    if (nargs >= 2) {
        S->errval = *ARG(2);
        salx_throw(S);
    }
    salx_error(S, "assertion failed!");
}

static int b_rawget(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    needarg(S, nargs, 2);
    pushv(S, salx_tget(t, ARG(2)));
    return 1;
}

static int b_rawset(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    needarg(S, nargs, 3);
    salx_tset(S, t, ARG(2), ARG(3));
    sal_settop(S, 1);
    return 1;
}

static int b_rawequal(sal_State *S, int nargs)
{
    needarg(S, nargs, 2);
    sal_pushboolean(S, salx_equal(ARG(1), ARG(2)));
    return 1;
}

static int b_rawlen(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    sal_pushinteger(S, sal_len(S, 1));
    return 1;
}

static int b_load(sal_State *S, int nargs)
{
    size_t len;
    const char *src = sal_checklstring(S, 1, &len);
    const char *name = nargs >= 2 && ARG(2)->t == V_STR ? strv(ARG(2))->s : "(load)";
    int st = sal_load(S, src, len, name);
    if (st == SAL_OK)
        return 1;
    if (st == SAL_ERRLIMIT) {       /* an error such as out of memory cannot become a normal return value */
        S->errval = S->sp[-1];
        S->fatal = 1;
        salx_throw(S);
    }
    sal_pushnil(S);
    sal_pushvalue(S, -2);
    return 2;
}

static int b_collectgarbage(sal_State *S, int nargs)
{
    const char *opt = nargs >= 1 ? sal_checklstring(S, 1, NULL) : "collect";
    if (strcmp(opt, "count") == 0) {
        sal_pushnumber(S, (double)S->bytes / 1024.0);
        return 1;
    }
    if (strcmp(opt, "collect") == 0 || strcmp(opt, "step") == 0)
        sal_gc(S);
    sal_pushinteger(S, 0);
    return 1;
}

/* ================= string ================= */

static int s_len(sal_State *S, int nargs)
{
    size_t len;
    (void)nargs;
    sal_checklstring(S, 1, &len);
    sal_pushinteger(S, (int64_t)len);
    return 1;
}

static int s_sub(sal_State *S, int nargs)
{
    size_t len;
    const char *s = sal_checklstring(S, 1, &len);
    int64_t l = (int64_t)len, i = sal_optinteger(S, nargs, 2, 1), j = sal_optinteger(S, nargs, 3, -1);
    if (i < 0) {
        i = l + i + 1;
        if (i < 1)
            i = 1;
    } else if (i == 0) {
        i = 1;
    }
    if (j < 0)
        j = l + j + 1;
    else if (j > l)
        j = l;
    if (i > j)
        sal_pushlstring(S, "", 0);
    else
        sal_pushlstring(S, s + i - 1, (size_t)(j - i + 1));
    return 1;
}

static int s_byte(sal_State *S, int nargs)
{
    size_t len;
    const char *s = sal_checklstring(S, 1, &len);
    int64_t l = (int64_t)len, i = sal_optinteger(S, nargs, 2, 1), j, k;
    if (i < 0) {
        i = l + i + 1;
        if (i < 1)
            i = 1;
    } else if (i == 0) {
        i = 1;
    }
    j = sal_optinteger(S, nargs, 3, i);
    if (j < 0)
        j = l + j + 1;
    else if (j > l)
        j = l;
    if (i > j)
        return 0;
    if (j - i + 1 > INT_MAX / 2)
        salx_error(S, "string slice too long");
    sal_checkstack(S, (int)(j - i + 1));
    for (k = i; k <= j; k++)
        sal_pushinteger(S, (unsigned char)s[k - 1]);
    return (int)(j - i + 1);
}

static int s_char(sal_State *S, int nargs)
{
    Buf b;
    int i;
    salx_bufinit(S, &b);
    for (i = 1; i <= nargs; i++) {
        int64_t c = sal_checkinteger(S, i);
        if (c < 0 || c > 255)
            salx_error(S, "bad argument #%d (value out of range)", i);
        salx_bufaddc(&b, (int)c);
    }
    salx_buffinish(&b);
    return 1;
}

static int s_rep(sal_State *S, int nargs)
{
    size_t len, seplen = 0, total;
    const char *s = sal_checklstring(S, 1, &len), *sep = NULL;
    int64_t n = sal_checkinteger(S, 2), i;
    Buf b;
    if (nargs >= 3 && !isnil(ARG(3)))
        sep = sal_checklstring(S, 3, &seplen);
    /* An empty result must return here: the loop below does not count as script instructions, so a large n would stop the script limits. */
    if (n <= 0 || len + seplen == 0) {
        sal_pushlstring(S, "", 0);
        return 1;
    }
    if ((uint64_t)n > 0x7fffff00u / (len + seplen))
        salx_error(S, "resulting string too large");
    total = (size_t)n * len + (size_t)(n - 1) * seplen;
    salx_bufinit(S, &b);
    salx_bufreserve(&b, total);
    for (i = 0; i < n; i++) {
        salx_bufadd(&b, s, len);
        if (sep && i < n - 1)
            salx_bufadd(&b, sep, seplen);
    }
    salx_buffinish(&b);
    return 1;
}

static int s_map(sal_State *S, int mode)
{
    size_t len, i;
    const char *s = sal_checklstring(S, 1, &len);
    Str *r = salx_newrawstr(S, len);
    Value v;
    for (i = 0; i < len; i++) {
        int c = (unsigned char)s[i];
        if (mode == 0)
            r->s[i] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
        else if (mode == 1)
            r->s[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
        else
            r->s[i] = s[len - 1 - i];
    }
    r->hash = salx_strhash(r->s, len);
    setobj(&v, V_STR, r);
    pushv(S, &v);
    return 1;
}

static int s_upper(sal_State *S, int nargs) { (void)nargs; return s_map(S, 0); }
static int s_lower(sal_State *S, int nargs) { (void)nargs; return s_map(S, 1); }
static int s_reverse(sal_State *S, int nargs) { (void)nargs; return s_map(S, 2); }

/* ---- Pattern matching (Lua 5.4 manual §6.4.1). The code is written from the manual; it does not copy another implementation. ----
 *
 * Lua patterns have no "or", and a quantifier can only follow one character class, so a pattern is a list of items matched once each, left to right.
 * This gives two simplifications:
 *   1. No recursion. Only quantifiers can go back (* + ? take one less, - takes one more). These backtrack points are kept in a fixed-size array;
 *      when the array is full, we report "pattern too complex". C stack use is fixed (about 4 KB, freed when one match ends).
 *   2. At any position of the pattern, how many captures are opened and which are closed is fixed,
 *      so a backtrack point only records the capture count and the mask of captures that are still open; going back just restores them.
 * All positions are offsets from the start (uint32_t; a string is shorter than 2 GB).
 * The instruction budget does not reach into native functions, so each step is counted; over SAL_PATTERN_MAXSTEPS it is an error.
 * A pattern error is reported only when matching reaches the bad item (as in Lua). We never read outside the pattern or the subject string.
 *
 * We try the start positions one by one. If the pattern starts with "X*", "X+" or "X-" (only left parentheses may come before), this is quadratic:
 * (.-)\n on a subject with no newline, or .*x on a subject with no x, rescans from every start, and a short subject can reach the step limit.
 * But we can skip. Say from start i this item eats at most up to e. The rest of the pattern was tried at every position in i..e and never matched;
 * for a start in (i, e], this item still eats up to the same e, and the positions the rest must try were all tried already, so it fails again.
 * So after a failure the next start is simply e + 1 (see Pat.next). Only back references make the result of "the rest" depend on the start;
 * if this attempt used a back reference, we do not skip.
 * Character classes know only ASCII and ignore the locale: bytes >= 128 belong to no class (they belong to all complement classes).
 */
#define PAT_FAIL 0xffffffffu        /* match result: no match */
#define PAT_POSITION 0xffffffffu    /* special value of capture length: position capture () */

typedef struct PatCap {
    uint32_t start, len;
} PatCap;

typedef struct Pat {
    sal_State *S;
    const char *s, *p;      /* subject string; pattern (the leading anchor ^ is already removed) */
    uint32_t slen, plen;
    uint32_t steps;         /* steps left */
    uint32_t next;          /* after pat_match fails: the next start worth trying (all before it need no try) */
    uint32_t open;          /* bit i = capture i is open and not yet closed */
    int ncap;
    PatCap cap[SAL_PATTERN_MAXCAPS];
} Pat;

typedef struct PatChoice {  /* a backtrack point */
    uint32_t p;             /* greedy: pattern position after this item; lazy: position of this item itself */
    uint32_t lo, cur;       /* this item has now eaten up to cur of the subject; a greedy item must eat at least up to lo */
    uint32_t open;
    uint8_t ncap, lazy;     /* lazy: 0 = greedy, 1 = lazy, 2 = lazy and the first item of the pattern */
} PatChoice;

static void pat_init(Pat *m, sal_State *S, const char *s, size_t ls, const char *p, size_t lp)
{
    m->S = S;
    m->s = s;
    m->slen = (uint32_t)ls;
    m->p = p;
    m->plen = (uint32_t)lp;
    m->steps = SAL_PATTERN_MAXSTEPS;
    m->next = 0;
    m->open = 0;
    m->ncap = 0;
}

static void pat_step(Pat *m, uint32_t n)
{
    if (m->steps < n)
        salx_error(m->S, "pattern too complex");
    m->steps -= n;
}

/* Does byte c belong to %cl? If cl is not a class letter, %cl is the character cl itself. */
static int pat_class(int cl, int c)
{
    int lower = c >= 'a' && c <= 'z', upper = c >= 'A' && c <= 'Z', digit = c >= '0' && c <= '9';
    int neg = cl >= 'A' && cl <= 'Z', r;
    switch (neg ? cl + 32 : cl) {
    case 'a': r = lower || upper; break;
    case 'c': r = (c >= 0 && c < 32) || c == 127; break;
    case 'd': r = digit; break;
    case 'g': r = c > 32 && c < 127; break;
    case 'l': r = lower; break;
    case 'p': r = c > 32 && c < 127 && !lower && !upper && !digit; break;
    case 's': r = c == ' ' || (c >= '\t' && c <= '\r'); break;
    case 'u': r = upper; break;
    case 'w': r = lower || upper || digit; break;
    case 'x': r = digit || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); break;
    default: return cl == c;
    }
    return neg ? !r : r;
}

/* Walk over a set: p points after '[', returns the position after ']'; error if there is no ']'.
 * If in is not NULL, also work out whether byte c is in the set. Format check and membership use one scan, so they cannot disagree.
 * In a set: a leading ^ means complement; if the first character is ']' it is a normal character; %x is a class or an escape;
 * "a-b" is a range (b is taken literally and cannot be the closing ']'); everything else is the character itself. */
static uint32_t pat_set(Pat *m, uint32_t p, int c, int *in)
{
    const char *pat = m->p;
    const uint32_t n = m->plen;
    int neg = 0, hit = 0, first = 1;
    if (p < n && pat[p] == '^') {
        neg = 1;
        p++;
    }
    for (;; first = 0) {
        int a;
        if (p >= n)
            salx_error(m->S, "malformed pattern (missing ']')");
        a = (unsigned char)pat[p++];
        if (a == ']' && !first)
            break;
        if (a == '%') {
            if (p >= n)
                salx_error(m->S, "malformed pattern (missing ']')");
            hit |= pat_class((unsigned char)pat[p++], c);
        } else if (p + 1 < n && pat[p] == '-' && pat[p + 1] != ']') {
            hit |= a <= c && c <= (unsigned char)pat[p + 1];
            p += 2;
        } else {
            hit |= a == c;
        }
    }
    if (in)
        *in = hit != neg;
    return p;
}

/* A single-character class starting at p (p < plen); returns the position after it */
static uint32_t pat_classend(Pat *m, uint32_t p)
{
    int c = m->p[p++];
    if (c == '%') {
        if (p >= m->plen)
            salx_error(m->S, "malformed pattern (ends with '%%')");
        return p + 1;
    }
    if (c == '[')
        return pat_set(m, p, -1, NULL);
    return p;
}

/* Does byte c match the single-character class [p, pe) */
static int pat_single(Pat *m, uint32_t p, uint32_t pe, int c)
{
    int in;
    switch (m->p[p]) {
    case '.':
        return 1;
    case '%':
        return pat_class((unsigned char)m->p[p + 1], c);
    case '[':
        pat_step(m, (pe - p) >> 4);     /* the set is scanned every time: count more steps for a long set */
        pat_set(m, p + 1, c, &in);
        return in;
    default:
        return (unsigned char)m->p[p] == c;
    }
}

/* Match the whole pattern starting at position s of the subject (the start does not move forward).
 * On success: returns the end position of the match, captures in m->cap. On failure: returns PAT_FAIL, m->next is the next start worth trying. */
static uint32_t pat_match(Pat *m, const uint32_t start)
{
    PatChoice stack[SAL_PATTERN_MAXDEPTH], *ch;
    const char *const pat = m->p, *const sub = m->s;
    const uint32_t plen = m->plen, slen = m->slen;
    uint32_t s = start, p = 0, pe, i;
    uint32_t skip = start;  /* if this attempt fails, a start in (start, skip] must fail too (if no back reference was used) */
    int depth = 0, q, x;
    int lead = 1, first;    /* lead: so far only left parentheses were passed */
    int backref = 0;

    m->ncap = 0;
    m->open = 0;
    for (;;) {
        /* ---- Step forward by one item. If it does not match, goto fail, which goes back to the nearest backtrack point below ---- */
        if (p >= plen) {
            if (m->open)
                salx_error(m->S, "malformed pattern (unfinished capture)");
            return s;
        }
        pat_step(m, 1);
        first = lead;
        if (pat[p] != '(')
            lead = 0;
        switch (pat[p]) {
        case '(':
            if (m->ncap >= SAL_PATTERN_MAXCAPS)
                salx_error(m->S, "too many captures");
            m->cap[m->ncap].start = s;
            if (p + 1 < plen && pat[p + 1] == ')') {    /* () records the current position */
                m->cap[m->ncap].len = PAT_POSITION;
                p += 2;
            } else {
                m->cap[m->ncap].len = 0;
                m->open |= (uint32_t)1 << m->ncap;
                p++;
            }
            m->ncap++;
            continue;
        case ')':       /* close the last capture that is still open */
            for (x = m->ncap - 1; x >= 0 && !((m->open >> x) & 1); x--)
                ;
            if (x < 0)
                salx_error(m->S, "malformed pattern (unexpected ')')");
            m->cap[x].len = s - m->cap[x].start;
            m->open &= ~((uint32_t)1 << x);
            p++;
            continue;
        case '$':
            if (p + 1 != plen)
                break;          /* a $ that is not at the end of the pattern is a normal character */
            if (s != slen)
                goto fail;
            p++;
            continue;
        case '%':
            x = p + 1 < plen ? (unsigned char)pat[p + 1] : -1;
            if (x == 'b') {     /* %bxy: from x to the balanced y */
                uint32_t level = 1;
                if (p + 3 >= plen)
                    salx_error(m->S, "malformed pattern (missing arguments to '%%b')");
                if (s >= slen || sub[s] != pat[p + 2])
                    goto fail;
                for (i = s + 1; i < slen; i++) {
                    if (sub[i] == pat[p + 3]) {     /* check y first: when x and y are the same, it ends at the next x */
                        if (--level == 0)
                            break;
                    } else if (sub[i] == pat[p + 2]) {
                        level++;
                    }
                }
                pat_step(m, (i - s) >> 3);
                if (i >= slen)
                    goto fail;
                s = i + 1;
                p += 4;
                continue;
            }
            if (x == 'f') {     /* %f[set]: the previous byte is not in the set and the next one is; outside both ends of the subject counts as \0 */
                int inprev, innext;
                if (p + 2 >= plen || pat[p + 2] != '[')
                    salx_error(m->S, "malformed pattern (missing '[' after '%%f')");
                pe = pat_set(m, p + 3, s > 0 ? (unsigned char)sub[s - 1] : 0, &inprev);
                pat_set(m, p + 3, s < slen ? (unsigned char)sub[s] : 0, &innext);
                pat_step(m, (pe - p) >> 3);
                if (inprev || !innext)
                    goto fail;
                p = pe;
                continue;
            }
            if (x >= '0' && x <= '9') {     /* %1-%9: the same text as the n-th earlier capture */
                uint32_t len;
                x -= '1';
                backref = 1;
                if (x < 0 || x >= m->ncap || ((m->open >> x) & 1))
                    salx_error(m->S, "malformed pattern (invalid capture index %%%d)", x + 1);
                len = m->cap[x].len;
                if (len == PAT_POSITION || slen - s < len)      /* a position capture is not a string, so it cannot match */
                    goto fail;
                pat_step(m, len >> 4);
                if (memcmp(sub + m->cap[x].start, sub + s, len) != 0)
                    goto fail;
                s += len;
                p += 2;
                continue;
            }
            break;
        default:
            break;
        }

        /* single-character class, maybe followed by a quantifier */
        pe = pat_classend(m, p);
        q = pe < plen ? pat[pe] : 0;
        if (q == '*' || q == '+' || q == '?') {
            /* greedy: eat as much as possible; when the rest does not match, the backtrack point makes it eat one less each time, down to lo */
            const uint32_t lo = q == '+' ? s + 1 : s, hi = q != '?' ? slen : s < slen ? s + 1 : s;
            for (i = s; i < hi && pat_single(m, p, pe, (unsigned char)sub[i]); i++)
                pat_step(m, 1);
            if (first && q != '?')
                skip = i;
            if (i < lo)
                goto fail;
            if (i > lo) {
                if (depth >= SAL_PATTERN_MAXDEPTH)
                    salx_error(m->S, "pattern too complex");
                ch = &stack[depth++];
                ch->p = pe + 1;
                ch->lo = lo;
                ch->cur = i;
                ch->open = m->open;
                ch->ncap = (uint8_t)m->ncap;
                ch->lazy = 0;
            }
            s = i;
            p = pe + 1;
        } else if (q == '-') {
            /* lazy: eat nothing first; when the rest does not match, the backtrack point makes it eat one more and try again */
            if (depth >= SAL_PATTERN_MAXDEPTH)
                salx_error(m->S, "pattern too complex");
            ch = &stack[depth++];
            ch->p = p;
            ch->lo = ch->cur = s;
            ch->open = m->open;
            ch->ncap = (uint8_t)m->ncap;
            ch->lazy = first ? 2 : 1;
            p = pe + 1;
        } else {
            if (s >= slen || !pat_single(m, p, pe, (unsigned char)sub[s]))
                goto fail;
            s++;
            p = pe;
        }
        continue;

    fail:
        /* ---- Go back to the nearest backtrack point that has another way; if there is none, the match fails ---- */
        for (;;) {
            if (depth == 0) {
                m->next = (backref ? start : skip) + 1;
                return PAT_FAIL;
            }
            pat_step(m, 1);
            ch = &stack[depth - 1];
            m->ncap = ch->ncap;
            m->open = ch->open;
            if (!ch->lazy) {
                s = --ch->cur;
                p = ch->p;
                if (ch->cur == ch->lo)
                    depth--;
                break;
            }
            pe = pat_classend(m, ch->p);
            if (ch->cur < slen && pat_single(m, ch->p, pe, (unsigned char)sub[ch->cur])) {
                s = ++ch->cur;
                p = pe + 1;
                break;
            }
            if (ch->lazy == 2)
                skip = ch->cur;
            depth--;
        }
    }
}

/* Push the i-th capture. If the pattern has no captures, capture 0 is the whole match [s, e). */
static void pat_pushcap(Pat *m, int i, uint32_t s, uint32_t e)
{
    if (m->ncap == 0 && i == 0)
        sal_pushlstring(m->S, m->s + s, e - s);
    else if (m->cap[i].len == PAT_POSITION)
        sal_pushinteger(m->S, (int64_t)m->cap[i].start + 1);
    else
        sal_pushlstring(m->S, m->s + m->cap[i].start, m->cap[i].len);
}

/* Push all captures and return the count. whole: if the pattern has no captures, push the whole match. */
static int pat_pushcaps(Pat *m, uint32_t s, uint32_t e, int whole)
{
    int n = m->ncap == 0 && whole ? 1 : m->ncap, i;
    for (i = 0; i < n; i++)
        pat_pushcap(m, i, s, e);
    return n;
}

/* Start position argument → position counted from 1 (negative counts from the end; the result may be over len + 1) */
static int64_t str_init(int64_t init, size_t len)
{
    if (init < 0) {
        init = (int64_t)len + init + 1;
        if (init < 1)
            init = 1;
    } else if (init == 0) {
        init = 1;
    }
    return init;
}

/* Does the pattern have special characters? If not, find searches as plain text directly.
 * A single ')' or ']' does not count (same as Lua): find("a)") looks for the literal "a)". */
static int pat_hasmagic(const char *p, size_t lp)
{
    size_t i;
    for (i = 0; i < lp; i++)
        if (p[i] && strchr("^$*+?.([%-", p[i]))
            return 1;
    return 0;
}

/* Plain text search: find p from from (<= ls), return the position or PAT_FAIL. The first byte is found with memchr.
 * A short p counts no steps (work is proportional to the subject length); a long p counts its length on each compare (not quadratic). */
static uint32_t plain_search(sal_State *S, const char *s, size_t ls, const char *p, size_t lp, size_t from)
{
    uint32_t steps = SAL_PATTERN_MAXSTEPS;
    const uint32_t cost = (uint32_t)(lp >> 4);
    if (lp == 0)
        return (uint32_t)from;
    while (from + lp <= ls) {
        const char *q = memchr(s + from, p[0], ls - lp - from + 1);
        if (!q)
            break;
        if (steps < cost)
            salx_error(S, "pattern too complex");
        steps -= cost;
        if (memcmp(q + 1, p + 1, lp - 1) == 0)
            return (uint32_t)(q - s);
        from = (size_t)(q - s) + 1;
    }
    return PAT_FAIL;
}

/* string.find(s, pattern [, init [, plain]]) → start, end, captures...
 * string.match(s, pattern [, init]) → captures... (no captures: the whole match) */
static int find_or_match(sal_State *S, int nargs, int find)
{
    size_t ls, lp;
    const char *s = sal_checklstring(S, 1, &ls), *p = sal_checklstring(S, 2, &lp);
    int64_t init = str_init(sal_optinteger(S, nargs, 3, 1), ls);
    uint32_t from;
    if ((uint64_t)init > ls + 1) {      /* start is after the end: not found */
        sal_pushnil(S);
        return 1;
    }
    from = (uint32_t)(init - 1);
    if (find && ((nargs >= 4 && !isfalsy(ARG(4))) || !pat_hasmagic(p, lp))) {
        uint32_t at = plain_search(S, s, ls, p, lp, from);
        if (at != PAT_FAIL) {
            sal_pushinteger(S, (int64_t)at + 1);
            sal_pushinteger(S, (int64_t)at + (int64_t)lp);
            return 2;
        }
    } else {
        Pat m;
        int anchor = lp > 0 && p[0] == '^';
        pat_init(&m, S, s, ls, p + anchor, lp - (size_t)anchor);
        for (;; from = m.next) {
            uint32_t e = pat_match(&m, from);
            if (e != PAT_FAIL) {
                if (!find)
                    return pat_pushcaps(&m, from, e, 1);
                sal_pushinteger(S, (int64_t)from + 1);
                sal_pushinteger(S, (int64_t)e);
                return 2 + pat_pushcaps(&m, from, e, 0);
            }
            if (anchor || m.next > m.slen)
                break;
        }
    }
    sal_pushnil(S);
    return 1;
}

static int s_find(sal_State *S, int nargs) { return find_or_match(S, nargs, 1); }
static int s_match(sal_State *S, int nargs) { return find_or_match(S, nargs, 0); }

/* gmatch. A native function has no upvalues, so the state is kept in a table and comes back through the "state" argument of the generic for:
 *   s:gmatch(p [, init]) returns iterator function, state table, nil
 *   state table = { subject, pattern, where to search next (counted from 0), end position of the last match (-1 = none yet) }
 * Difference from Lua: call the iterator with the state table (for ... in does this); calling it alone with no arguments gives an error.
 * A script can get and change the state table, so every time we check it again and do not trust the numbers in it.
 * Same as Lua 5.4: a leading ^ is not an anchor here; an empty match right after the previous match does not count (otherwise it cannot move on). */
static int gmatch_iter(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    const Value *vs = salx_tgeti(t, 1), *vp = salx_tgeti(t, 2), *vsrc = salx_tgeti(t, 3), *vlast = salx_tgeti(t, 4);
    int64_t src, last;
    Value v;
    Pat m;
    if (vs->t != V_STR || vp->t != V_STR || vsrc->t != V_INT || vlast->t != V_INT || vsrc->v.i < 0)
        salx_error(S, "bad argument #1 (gmatch state expected)");
    src = vsrc->v.i;
    last = vlast->v.i;
    pat_init(&m, S, strv(vs)->s, strv(vs)->len, strv(vp)->s, strv(vp)->len);
    while (src <= (int64_t)m.slen) {
        uint32_t e = pat_match(&m, (uint32_t)src);
        if (e != PAT_FAIL && (int64_t)e != last) {
            setint(&v, (int64_t)e);
            salx_tseti(S, t, 3, &v);
            salx_tseti(S, t, 4, &v);
            return pat_pushcaps(&m, (uint32_t)src, e, 1);
        }
        src = e == PAT_FAIL ? (int64_t)m.next : src + 1;
    }
    setint(&v, (int64_t)m.slen + 1);    /* finished; calling again still gives nil */
    salx_tseti(S, t, 3, &v);
    sal_pushnil(S);
    return 1;
}

static int s_gmatch(sal_State *S, int nargs)
{
    size_t ls;
    int64_t init;
    Table *t;
    Value v;
    sal_checklstring(S, 1, &ls);
    sal_checklstring(S, 2, NULL);
    init = str_init(sal_optinteger(S, nargs, 3, 1), ls);
    if ((uint64_t)init > ls + 1)
        init = (int64_t)ls + 2;         /* start is after the end: no match at all */
    sal_pushcfunction(S, gmatch_iter);
    sal_newtable(S);
    t = tblv(S->sp - 1);
    salx_tseti(S, t, 1, ARG(1));
    salx_tseti(S, t, 2, ARG(2));
    setint(&v, init - 1);
    salx_tseti(S, t, 3, &v);
    setint(&v, -1);
    salx_tseti(S, t, 4, &v);
    sal_pushnil(S);
    return 3;
}

/* %0-%9 in the replacement string of gsub: i = -1 is the whole match, otherwise the i-th capture (counted from 0) */
static void gsub_addcap(Pat *m, Buf *b, int i, uint32_t s, uint32_t e)
{
    if (i < 0 || (m->ncap == 0 && i == 0)) {
        salx_bufadd(b, m->s + s, e - s);
    } else if (i >= m->ncap) {
        salx_error(m->S, "invalid capture index %%%d in replacement string", i + 1);
    } else if (m->cap[i].len == PAT_POSITION) {
        char nb[48];
        Value v;
        setint(&v, (int64_t)m->cap[i].start + 1);
        salx_bufadd(b, nb, (size_t)salx_num2str(&v, nb));
    } else {
        salx_bufadd(b, m->s + m->cap[i].start, m->cap[i].len);
    }
}

/* Replacement string: %0 the whole match, %1-%9 captures, %% one %, anything else is copied */
static void gsub_addrepl(Pat *m, Buf *b, const char *r, size_t lr, uint32_t s, uint32_t e)
{
    size_t i = 0;
    while (i < lr) {
        const char *q = memchr(r + i, '%', lr - i);
        size_t k = q ? (size_t)(q - r) : lr;
        int c;
        salx_bufadd(b, r + i, k - i);
        if (!q)
            break;
        c = k + 1 < lr ? (unsigned char)r[k + 1] : -1;
        if (c == '%')
            salx_bufaddc(b, '%');
        else if (c >= '0' && c <= '9')
            gsub_addcap(m, b, c - '1', s, e);
        else
            salx_error(m->S, "invalid use of '%%' in replacement string");
        i = k + 2;
    }
}

/* Replacement value from a table or a function: false/nil keeps the original text, a string or number is substituted, anything else is an error */
static void gsub_addvalue(Pat *m, Buf *b, const Value *v, uint32_t s, uint32_t e)
{
    if (isfalsy(v)) {
        salx_bufadd(b, m->s + s, e - s);
    } else if (v->t == V_STR) {
        salx_bufadd(b, strv(v)->s, strv(v)->len);
    } else if (isnum(v)) {
        char nb[48];
        salx_bufadd(b, nb, (size_t)salx_num2str(v, nb));
    } else {
        salx_error(m->S, "invalid replacement value (a %s)", salx_typename(v));
    }
}

/* string.gsub(s, pattern, repl [, n]) → new string, number of replacements
 * If repl is a function, the script runs again and a collection may happen: subject, pattern and repl are arguments, the result buffer holds a slot,
 * so all are reachable from the stack, and pointers to them stay valid after the callback. Captures are pushed as stack values before the callback.
 * Same as Lua 5.4: an empty match right after the previous match does not count; move one byte forward and search again. */
static int s_gsub(sal_State *S, int nargs)
{
    size_t ls, lp, lr = 0;
    const char *s = sal_checklstring(S, 1, &ls), *p = sal_checklstring(S, 2, &lp), *r = NULL;
    int anchor = lp > 0 && p[0] == '^', rt;
    int64_t max, n = 0;
    uint32_t src = 0, copied = 0, last = PAT_FAIL;
    Pat m;
    Buf b;
    needarg(S, nargs, 3);
    if (isnum(ARG(3)))
        setobj(ARG(3), V_STR, salx_tostr(S, ARG(3)));
    rt = ARG(3)->t;
    if (rt == V_STR)
        r = sal_checklstring(S, 3, &lr);
    else if (rt != V_TABLE && rt != V_CLOSURE && rt != V_CFUNC)
        salx_error(S, "bad argument #3 (string/function/table expected, got %s)", salx_typename(ARG(3)));
    max = sal_optinteger(S, nargs, 4, (int64_t)ls + 1);
    pat_init(&m, S, s, ls, p + anchor, lp - (size_t)anchor);
    salx_bufinit(S, &b);
    while (n < max) {
        uint32_t e = pat_match(&m, src);
        if (e != PAT_FAIL && e != last) {
            n++;
            salx_bufadd(&b, s + copied, src - copied);      /* original text between the previous match and this one */
            if (r) {
                gsub_addrepl(&m, &b, r, lr, src, e);
            } else if (rt == V_TABLE) {
                pat_pushcap(&m, 0, src, e);
                gsub_addvalue(&m, &b, salx_tget(tblv(ARG(3)), S->sp - 1), src, e);
                S->sp--;
            } else {
                int nc;
                sal_pushvalue(S, 3);
                nc = pat_pushcaps(&m, src, e, 1);
                sal_call(S, nc, 1);
                gsub_addvalue(&m, &b, S->sp - 1, src, e);
                S->sp--;
            }
            src = copied = last = e;
        } else {
            src = e == PAT_FAIL ? m.next : src + 1;
            if (src > m.slen)
                break;
        }
        if (anchor)
            break;
    }
    salx_bufadd(&b, s + copied, ls - copied);
    salx_buffinish(&b);
    sal_pushinteger(S, n);
    return 2;
}

static void add_quoted(Buf *b, const char *s, size_t len)
{
    size_t i;
    salx_bufaddc(b, '"');
    for (i = 0; i < len; i++) {
        int c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            salx_bufaddc(b, '\\');
            salx_bufaddc(b, c);
        } else if (c == '\n') {
            salx_bufadd(b, "\\n", 2);
        } else if (c == '\r') {
            salx_bufadd(b, "\\r", 2);
        } else if (c < 32 || c == 127) {
            char tmp[8];
            int n = snprintf(tmp, sizeof tmp, "\\%03d", c);
            salx_bufadd(b, tmp, (size_t)n);
        } else {
            salx_bufaddc(b, c);
        }
    }
    salx_bufaddc(b, '"');
}

static int s_format(sal_State *S, int nargs)
{
    size_t flen;
    const char *f = sal_checklstring(S, 1, &flen), *e = f + flen;
    int arg = 1;
    Buf b;
    salx_bufinit(S, &b);
    while (f < e) {
        char spec[24], out[512];
        int n = 0, width = 0, prec = -1, left = 0, digits, conv, olen;
        if (*f != '%') {
            salx_bufaddc(&b, *f++);
            continue;
        }
        if (++f >= e)
            salx_error(S, "invalid conversion '%%' to 'format'");
        if (*f == '%') {
            salx_bufaddc(&b, '%');
            f++;
            continue;
        }
        spec[n++] = '%';
        while (f < e && *f && strchr("-+ #0", *f) && n < 6) {
            if (*f == '-')
                left = 1;
            spec[n++] = *f++;
        }
        /* At most two digits each for the width and the precision: this also keeps spec inside its buffer
         * (1 + 5 flags + 2 + 1 + 2 bytes here, then at most 4 more for the conversion). */
        for (digits = 0; f < e && *f >= '0' && *f <= '9' && digits < 2; digits++) {
            width = width * 10 + (*f - '0');
            spec[n++] = *f++;
        }
        if (f < e && *f == '.') {
            spec[n++] = *f++;
            prec = 0;
            for (digits = 0; f < e && *f >= '0' && *f <= '9' && digits < 2; digits++) {
                prec = prec * 10 + (*f - '0');
                spec[n++] = *f++;
            }
        }
        if (f >= e || (*f >= '0' && *f <= '9'))
            salx_error(S, "invalid conversion to 'format' (the width and the precision have at most 2 digits)");
        conv = (unsigned char)*f++;
        if (++arg > nargs)
            salx_error(S, "bad argument #%d to 'format' (no value)", arg);
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
            int64_t v = sal_checkinteger(S, arg);
            spec[n++] = 'l';
            spec[n++] = 'l';
            spec[n++] = (char)conv;
            spec[n] = 0;
            if (conv == 'd' || conv == 'i')
                olen = snprintf(out, sizeof out, spec, (long long)v);
            else
                olen = snprintf(out, sizeof out, spec, (unsigned long long)v);
            salx_bufadd(&b, out, (size_t)olen);
            break;
        }
        case 'c':
            salx_bufaddc(&b, (int)sal_checkinteger(S, arg));
            break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': {
            double v = sal_checknumber(S, arg);
            spec[n++] = (char)conv;
            spec[n] = 0;
            olen = snprintf(out, sizeof out, spec, v);
            if (olen >= (int)sizeof out)
                olen = (int)sizeof out - 1;
            salx_bufadd(&b, out, (size_t)olen);
            break;
        }
        case 's': {
            Str *s = salx_tostr(S, ARG(arg));
            size_t len = s->len, pad;
            if (prec >= 0 && (size_t)prec < len)
                len = (size_t)prec;
            pad = (size_t)width > len ? (size_t)width - len : 0;
            if (!left)
                while (pad--)
                    salx_bufaddc(&b, ' ');
            salx_bufadd(&b, s->s, len);
            if (left)
                while (pad--)
                    salx_bufaddc(&b, ' ');
            break;
        }
        case 'q': {
            const Value *v = ARG(arg);
            if (v->t == V_STR) {
                add_quoted(&b, strv(v)->s, strv(v)->len);
            } else {
                Str *s = salx_tostr(S, v);
                salx_bufadd(&b, s->s, s->len);
            }
            break;
        }
        default:
            salx_error(S, "invalid conversion '%%%c' to 'format'", conv);
        }
    }
    salx_buffinish(&b);
    return 1;
}

/* ================= table ================= */

static int t_insert(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    int64_t n = t->alen, pos, i;
    if (nargs == 2) {
        salx_tseti(S, t, n + 1, ARG(2));
        return 0;
    }
    if (nargs != 3)
        salx_error(S, "wrong number of arguments to 'insert'");
    pos = sal_checkinteger(S, 2);
    if (pos < 1 || pos > n + 1)
        salx_error(S, "bad argument #2 to 'insert' (position out of bounds)");
    for (i = n + 1; i > pos; i--) {
        Value v = *salx_tgeti(t, i - 1);
        salx_tseti(S, t, i, &v);
    }
    salx_tseti(S, t, pos, ARG(3));
    return 0;
}

static int t_remove(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    int64_t n = t->alen, pos = sal_optinteger(S, nargs, 2, n);
    Value v;
    if (nargs >= 2 && pos != n && (pos < 1 || pos > n + 1))
        salx_error(S, "bad argument #2 to 'remove' (position out of bounds)");
    v = *salx_tgeti(t, pos);
    for (; pos < n; pos++) {
        Value x = *salx_tgeti(t, pos + 1);
        salx_tseti(S, t, pos, &x);
    }
    salx_tseti(S, t, pos, &salx_nil);
    pushv(S, &v);
    return 1;
}

static int t_concat(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    size_t seplen = 0;
    const char *sep = "";
    int64_t i, j, k;
    Buf b;
    if (nargs >= 2 && !isnil(ARG(2)))
        sep = sal_checklstring(S, 2, &seplen);
    i = sal_optinteger(S, nargs, 3, 1);
    j = sal_optinteger(S, nargs, 4, (int64_t)t->alen);
    salx_bufinit(S, &b);
    for (k = i; k <= j; k++) {
        const Value *v = salx_tgeti(t, k);
        if (v->t == V_STR) {
            salx_bufadd(&b, strv(v)->s, strv(v)->len);
        } else if (isnum(v)) {
            char nb[48];
            int n = salx_num2str(v, nb);
            salx_bufadd(&b, nb, (size_t)n);
        } else {
            salx_error(S, "invalid value (at index %lld) in table for 'concat'", (long long)k);
        }
        if (k == j)
            break;
        salx_bufadd(&b, sep, seplen);
    }
    salx_buffinish(&b);
    return 1;
}

static int t_unpack(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    int64_t i = sal_optinteger(S, nargs, 2, 1), j = sal_optinteger(S, nargs, 3, (int64_t)t->alen), k;
    ptrdiff_t room;
    if (i > j)
        return 0;
    room = S->stack_last - S->sp;
    if (room <= 0 || (uint64_t)j - (uint64_t)i >= (uint64_t)room)
        salx_error(S, "too many results to unpack");
    for (k = i;; k++) {
        pushv(S, salx_tgeti(t, k));
        if (k == j)
            break;
    }
    return (int)(j - i + 1);
}

static int t_pack(sal_State *S, int nargs)
{
    Table *t = salx_newtable(S);
    Value tv, n;
    int i;
    setobj(&tv, V_TABLE, t);
    pushv(S, &tv);
    for (i = 1; i <= nargs; i++)
        salx_tseti(S, t, i, ARG(i));
    setint(&n, nargs);
    sal_pushstring(S, "n");
    salx_tset(S, t, S->sp - 1, &n);
    S->sp--;
    return 1;
}

/* Sort: heap sort. It reads and writes the table by index each time, so even if the comparison function changes the table, it stays in bounds. */
static int sort_lt(sal_State *S, Table *t, int64_t i, int64_t j, int hascmp)
{
    Value a = *salx_tgeti(t, i), b = *salx_tgeti(t, j);
    int r;
    if (!hascmp)
        return salx_lessthan(S, &a, &b);
    sal_pushvalue(S, 2);
    pushv(S, &a);
    pushv(S, &b);
    sal_call(S, 2, 1);
    r = !isfalsy(S->sp - 1);
    S->sp--;
    return r;
}

static void sort_swap(sal_State *S, Table *t, int64_t i, int64_t j)
{
    Value a = *salx_tgeti(t, i), b = *salx_tgeti(t, j);
    salx_tseti(S, t, i, &b);
    salx_tseti(S, t, j, &a);
}

static void sort_sift(sal_State *S, Table *t, int64_t root, int64_t n, int hascmp)
{
    for (;;) {
        int64_t child = root * 2;
        if (child > n)
            break;
        if (child < n && sort_lt(S, t, child, child + 1, hascmp))
            child++;
        if (!sort_lt(S, t, root, child, hascmp))
            break;
        sort_swap(S, t, root, child);
        root = child;
    }
}

static int t_sort(sal_State *S, int nargs)
{
    Table *t = argtable(S, nargs, 1);
    int64_t n = t->alen, i;
    int hascmp = nargs >= 2 && !isnil(ARG(2));
    if (hascmp && ARG(2)->t != V_CLOSURE && ARG(2)->t != V_CFUNC)
        salx_error(S, "bad argument #2 (function expected, got %s)", salx_typename(ARG(2)));
    for (i = n / 2; i >= 1; i--)
        sort_sift(S, t, i, n, hascmp);
    for (i = n; i > 1; i--) {
        sort_swap(S, t, 1, i);
        sort_sift(S, t, 1, i - 1, hascmp);
    }
    return 0;
}

/* ================= math ================= */

static int push_rounded(sal_State *S, double d)
{
    int64_t i;
    if (salx_flt2int(d, &i))
        sal_pushinteger(S, i);
    else
        sal_pushnumber(S, d);
    return 1;
}

static int m_floor(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    if (ARG(1)->t == V_INT) {
        sal_pushvalue(S, 1);
        return 1;
    }
    return push_rounded(S, floor(sal_checknumber(S, 1)));
}

static int m_ceil(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    if (ARG(1)->t == V_INT) {
        sal_pushvalue(S, 1);
        return 1;
    }
    return push_rounded(S, ceil(sal_checknumber(S, 1)));
}

static int m_abs(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    if (ARG(1)->t == V_INT) {
        int64_t i = ARG(1)->v.i;
        sal_pushinteger(S, i < 0 ? (int64_t)(0u - (uint64_t)i) : i);
    } else {
        sal_pushnumber(S, fabs(sal_checknumber(S, 1)));
    }
    return 1;
}

static int m_minmax(sal_State *S, int nargs, int ismax)
{
    int i, best = 1;
    needarg(S, nargs, 1);
    for (i = 1; i <= nargs; i++) {
        if (!isnum(ARG(i)))
            salx_error(S, "bad argument #%d (number expected, got %s)", i, salx_typename(ARG(i)));
        if (ismax ? salx_lessthan(S, ARG(best), ARG(i)) : salx_lessthan(S, ARG(i), ARG(best)))
            best = i;
    }
    sal_pushvalue(S, best);
    return 1;
}

static int m_max(sal_State *S, int nargs) { return m_minmax(S, nargs, 1); }
static int m_min(sal_State *S, int nargs) { return m_minmax(S, nargs, 0); }

#define MATH1(name, fn) \
    static int name(sal_State *S, int nargs) { (void)nargs; sal_pushnumber(S, fn(sal_checknumber(S, 1))); return 1; }
MATH1(m_sqrt, sqrt)
MATH1(m_sin, sin)
MATH1(m_cos, cos)
MATH1(m_tan, tan)
MATH1(m_asin, asin)
MATH1(m_acos, acos)
MATH1(m_exp, exp)

static int m_atan(sal_State *S, int nargs)
{
    double y = sal_checknumber(S, 1), x = nargs >= 2 ? sal_checknumber(S, 2) : 1.0;
    sal_pushnumber(S, atan2(y, x));
    return 1;
}

static int m_log(sal_State *S, int nargs)
{
    double x = sal_checknumber(S, 1);
    if (nargs >= 2) {
        double b = sal_checknumber(S, 2);
        sal_pushnumber(S, b == 2.0 ? log2(x) : b == 10.0 ? log10(x) : log(x) / log(b));
    } else {
        sal_pushnumber(S, log(x));
    }
    return 1;
}

static int m_fmod(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushnumber(S, fmod(sal_checknumber(S, 1), sal_checknumber(S, 2)));
    return 1;
}

static int m_tointeger(sal_State *S, int nargs)
{
    int64_t i;
    needarg(S, nargs, 1);
    if (salx_toint(ARG(1), &i))
        sal_pushinteger(S, i);
    else
        sal_pushnil(S);
    return 1;
}

static int m_type(sal_State *S, int nargs)
{
    needarg(S, nargs, 1);
    if (ARG(1)->t == V_INT)
        sal_pushstring(S, "integer");
    else if (ARG(1)->t == V_FLT)
        sal_pushstring(S, "float");
    else
        sal_pushnil(S);
    return 1;
}

static uint64_t rng_next(sal_State *S)
{
    uint64_t x = S->rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    S->rng = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static int m_random(sal_State *S, int nargs)
{
    uint64_t r = rng_next(S), range;
    int64_t lo, hi;
    if (nargs == 0) {
        sal_pushnumber(S, (double)(r >> 11) * (1.0 / 9007199254740992.0));
        return 1;
    }
    if (nargs == 1) {
        lo = 1;
        hi = sal_checkinteger(S, 1);
    } else {
        lo = sal_checkinteger(S, 1);
        hi = sal_checkinteger(S, 2);
    }
    if (lo > hi)
        salx_error(S, "bad argument to 'random' (interval is empty)");
    range = (uint64_t)hi - (uint64_t)lo;
    if (range != UINT64_MAX)
        r %= range + 1;
    sal_pushinteger(S, (int64_t)((uint64_t)lo + r));
    return 1;
}

static int m_randomseed(sal_State *S, int nargs)
{
    uint64_t x = nargs >= 1 ? (uint64_t)sal_checkinteger(S, 1) : 0;
    S->rng = x ? x : 0x2545F4914F6CDD1DULL;
    return 0;
}

/* ================= Registration ================= */

static const sal_Reg base_funcs[] = {
    {"print", b_print}, {"type", b_type}, {"tostring", b_tostring}, {"tonumber", b_tonumber},
    {"pairs", b_pairs}, {"ipairs", b_ipairs}, {"next", b_next}, {"select", b_select},
    {"error", b_error}, {"assert", b_assert}, {"pcall", salx_pcall_marker},
    {"rawget", b_rawget}, {"rawset", b_rawset}, {"rawequal", b_rawequal}, {"rawlen", b_rawlen},
    {"load", b_load}, {"collectgarbage", b_collectgarbage}, {"unpack", t_unpack},
    {NULL, NULL}
};

static const sal_Reg string_funcs[] = {
    {"len", s_len}, {"sub", s_sub}, {"byte", s_byte}, {"char", s_char}, {"rep", s_rep},
    {"upper", s_upper}, {"lower", s_lower}, {"reverse", s_reverse}, {"format", s_format}, {"find", s_find},
    {"match", s_match}, {"gmatch", s_gmatch}, {"gsub", s_gsub},
    {NULL, NULL}
};

static const sal_Reg table_funcs[] = {
    {"insert", t_insert}, {"remove", t_remove}, {"concat", t_concat}, {"unpack", t_unpack},
    {"pack", t_pack}, {"sort", t_sort},
    {NULL, NULL}
};

static const sal_Reg math_funcs[] = {
    {"floor", m_floor}, {"ceil", m_ceil}, {"abs", m_abs}, {"max", m_max}, {"min", m_min},
    {"sqrt", m_sqrt}, {"sin", m_sin}, {"cos", m_cos}, {"tan", m_tan}, {"asin", m_asin}, {"acos", m_acos},
    {"atan", m_atan}, {"exp", m_exp}, {"log", m_log}, {"fmod", m_fmod},
    {"tointeger", m_tointeger}, {"type", m_type}, {"random", m_random}, {"randomseed", m_randomseed},
    {NULL, NULL}
};

void salx_openlibs(sal_State *S)
{
    Value g;
    sal_register(S, NULL, base_funcs);
    sal_register(S, "string", string_funcs);
    sal_register(S, "table", table_funcs);
    sal_register(S, "math", math_funcs);

    sal_getglobal(S, "string");
    S->strlib = tblv(S->sp - 1);
    S->sp--;

    sal_getglobal(S, "math");
    sal_pushnumber(S, 3.14159265358979323846);
    sal_setfield(S, -2, "pi");
    sal_pushnumber(S, HUGE_VAL);
    sal_setfield(S, -2, "huge");
    sal_pushinteger(S, INT64_MAX);
    sal_setfield(S, -2, "maxinteger");
    sal_pushinteger(S, INT64_MIN);
    sal_setfield(S, -2, "mininteger");
    S->sp--;

    setobj(&g, V_TABLE, S->globals);
    pushv(S, &g);
    sal_setglobal(S, "_G");
    sal_pushstring(S, "sal 0.1 (Lua subset)");
    sal_setglobal(S, "_VERSION");
}
