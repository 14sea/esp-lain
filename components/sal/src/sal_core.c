/* sal core: memory accounting, errors, strings, tables, garbage collection, state creation and destruction, number/text conversion */
#include "sal_int.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

const Value salx_nil = {{0}, V_NIL};

/* ================= Memory ================= */

static void *default_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)ud;
    (void)osize;
    if (nsize == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, nsize);
}

/* Make the VM take the slow path before the next instruction (to do a collection) */
void salx_forcetick(sal_State *S)
{
    if (!S->forced) {
        S->forced = 1;
        S->forced_left = S->countdown > 0 ? S->countdown : 0;
        S->countdown = 0;
    }
}

/* All allocations go through here. Allocation itself never starts a collection: collection runs only between two instructions,
 * so object pointers held in a native function stay valid until the function returns. */
void *salx_realloc(sal_State *S, void *p, size_t os, size_t ns)
{
    void *q;
    if (ns == 0) {
        if (p) {
            S->alloc(S->alloc_ud, p, os, 0);
            S->bytes -= os;
        }
        return NULL;
    }
    /* compared by subtraction: a sum of two large numbers can go around to a small one */
    if (ns > os && S->mem_limit && (S->bytes > S->mem_limit || ns - os > S->mem_limit - S->bytes))
        salx_memerror(S);
    q = S->alloc(S->alloc_ud, p, os, ns);
    if (!q)
        salx_memerror(S);
    S->bytes = S->bytes - os + ns;
    if (S->bytes > S->gc_threshold && !S->gc_pending) {
        S->gc_pending = 1;
        salx_forcetick(S);
    }
    return q;
}

/* ================= Errors ================= */

static const char *const typenames[] = {"nil", "boolean", "number", "number", "function", "string", "table", "function"};

const char *salx_typename(const Value *v)
{
    return typenames[v->t];
}

void salx_throw(sal_State *S)
{
    if (!S->jmp) {
        /* no protected point: the host did something that can fail outside sal_pcall */
        fprintf(stderr, "sal: unprotected error: %s\n", S->errval.t == V_STR ? strv(&S->errval)->s : "(not a string)");
        abort();
    }
    longjmp(S->jmp->b, 1);
}

void salx_memerror(sal_State *S)
{
    if (S->memerr)
        setobj(&S->errval, V_STR, S->memerr);
    else
        setnil(&S->errval);
    S->fatal = 1;
    /* The objects of the stopped script are garbage now. Without this, the next sal_load has no memory to compile with,
     * and it would not collect: the memory use can be below the collection threshold and above what the limit permits. */
    S->gc_pending = 1;
    salx_throw(S);
}

void salx_fatal(sal_State *S, const char *msg)
{
    S->fatal = 1;
    setobj(&S->errval, V_STR, salx_newstr(S, msg, strlen(msg)));
    salx_throw(S);
}

/* "source name:line number: "; level 1 = the running script function, 2 = its caller */
void salx_where(sal_State *S, int level, char *buf, size_t n)
{
    int fi = S->nframes - level;
    buf[0] = 0;
    if (level > 0 && fi >= 0) {
        Frame *fr = &S->frames[fi];
        Proto *p = fr->cl->p;
        int pc = (int)(fr->ip - p->code) - 1;
        if (pc < 0)
            pc = 0;
        snprintf(buf, n, "%.60s:%d: ", p->source->s, (int)p->lines[pc]);
    }
}

void salx_error(sal_State *S, const char *fmt, ...)
{
    char msg[360];
    size_t n;
    va_list ap;
    salx_where(S, 1, msg, 100);
    n = strlen(msg);
    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof msg - n, fmt, ap);
    va_end(ap);
    setobj(&S->errval, V_STR, salx_newstr(S, msg, strlen(msg)));
    salx_throw(S);
}

/* ================= Objects ================= */

static Obj *newobj(sal_State *S, int type, size_t size)
{
    Obj *o = salx_realloc(S, NULL, 0, size);
    o->type = (uint8_t)type;
    o->mark = 0;
    o->gray = NULL;
    o->next = S->objs;
    S->objs = o;
    return o;
}

size_t salx_arraybytes(sal_State *S, size_t n, size_t size)
{
    if (n > (size_t)-1 / size)
        salx_memerror(S);
    return n * size;
}

/* ---- Strings ---- */

uint32_t salx_strhash(const char *s, size_t len)
{
    /* Each byte counts up to 1023 bytes. Longer strings are sampled (approximately 1024 bytes of them): the hash
     * is calculated for each new string, and this keeps the cost small for large texts. Thus many long keys that
     * are different only in bytes that are not sampled make a table slow. */
    uint32_t h = 2166136261u ^ (uint32_t)len;
    size_t step = (len >> 10) + 1, i;
    for (i = 0; i < len; i += step)
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

Str *salx_newrawstr(sal_State *S, size_t len)
{
    Str *s;
    if (len > 0x7fffff00u)
        salx_error(S, "string too long");
    s = (Str *)newobj(S, O_STR, sizeof(Str) + len + 1);
    s->len = (uint32_t)len;
    s->hash = 0;
    s->s[len] = 0;
    return s;
}

Str *salx_newstr(sal_State *S, const char *p, size_t len)
{
    Str *s = salx_newrawstr(S, len);
    if (len)
        memcpy(s->s, p, len);
    s->hash = salx_strhash(s->s, len);
    return s;
}

int salx_streq(const Str *a, const Str *b)
{
    return a == b || (a->len == b->len && a->hash == b->hash && memcmp(a->s, b->s, a->len) == 0);
}

/* ---- String buffer ---- */

void salx_bufinit(sal_State *S, Buf *b)
{
    Str *s = salx_newrawstr(S, 63);
    if (S->sp >= S->stack_last)
        salx_error(S, "stack overflow");
    setobj(S->sp, V_STR, s);
    b->S = S;
    b->slot = S->sp++;
    b->len = 0;
    b->cap = 63;
}

char *salx_bufreserve(Buf *b, size_t n)
{
    if (b->cap - b->len < n) {
        size_t nc = b->cap < 0x3fffff00u ? b->cap * 2 + 1 : 0x7fffff00u;
        Str *ns;
        if (n > 0x7fffff00u - b->len)
            salx_error(b->S, "string too long");
        if (nc < b->len + n)
            nc = b->len + n;
        ns = salx_newrawstr(b->S, nc);
        memcpy(ns->s, strv(b->slot)->s, b->len);
        setobj(b->slot, V_STR, ns);
        b->cap = nc;
    }
    return strv(b->slot)->s + b->len;
}

void salx_bufadd(Buf *b, const char *s, size_t n)
{
    if (n) {
        memcpy(salx_bufreserve(b, n), s, n);
        b->len += n;
    }
}

void salx_bufaddc(Buf *b, int c)
{
    *salx_bufreserve(b, 1) = (char)c;
    b->len++;
}

void salx_buffinish(Buf *b)
{
    Str *s = salx_newstr(b->S, strv(b->slot)->s, b->len);
    setobj(b->slot, V_STR, s);
}

/* ---- Tables ---- */

Table *salx_newtable(sal_State *S)
{
    Table *t = (Table *)newobj(S, O_TABLE, sizeof(Table));
    t->arr = NULL;
    t->asize = t->alen = 0;
    t->node = NULL;
    t->ncap = t->nused = 0;
    return t;
}

static uint32_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (uint32_t)x;
}

static uint32_t hashval(const Value *k)
{
    switch (k->t) {
    case V_INT:
        return mix64((uint64_t)k->v.i);
    case V_FLT: {
        uint64_t x;
        memcpy(&x, &k->v.n, sizeof x);
        return mix64(x);
    }
    case V_BOOL:
        return k->v.b ? 1u : 2u;
    case V_STR:
        return strv(k)->hash;
    case V_CFUNC: {
        uintptr_t x = 0;
        memcpy(&x, &k->v.f, sizeof k->v.f < sizeof x ? sizeof k->v.f : sizeof x);
        return mix64((uint64_t)x);
    }
    default:
        return mix64((uint64_t)(uintptr_t)k->v.o);
    }
}

/* Key equality: same type and same value (number keys are already normalized) */
static int keyeq(const Value *a, const Value *b)
{
    if (a->t != b->t)
        return 0;
    switch (a->t) {
    case V_NIL:
        return 1;
    case V_BOOL:
        return a->v.b == b->v.b;
    case V_INT:
        return a->v.i == b->v.i;
    case V_FLT:
        return a->v.n == b->v.n;
    case V_CFUNC:
        return a->v.f == b->v.f;
    case V_STR:
        return salx_streq(strv(a), strv(b));
    default:
        return a->v.o == b->v.o;
    }
}

/* A float key with an integer value becomes an integer key. Returns 0 = the key cannot be used (nil or NaN) */
static int normkey(const Value *key, Value *out)
{
    if (key->t == V_NIL)
        return 0;
    if (key->t == V_FLT) {
        int64_t i;
        if (key->v.n != key->v.n)
            return 0;
        if (salx_flt2int(key->v.n, &i)) {
            setint(out, i);
            return 1;
        }
    }
    *out = *key;
    return 1;
}

static Node *findnode(Table *t, const Value *k)
{
    uint32_t mask, i;
    if (!t->ncap)
        return NULL;
    mask = t->ncap - 1;
    i = hashval(k) & mask;
    for (;;) {
        Node *n = &t->node[i];
        if (n->key.t == V_NIL)
            return NULL;
        if (keyeq(&n->key, k))
            return n;
        i = (i + 1) & mask;
    }
}

const Value *salx_tgeti(Table *t, int64_t i)
{
    Value k;
    Node *n;
    if ((uint64_t)i - 1 < t->alen)
        return &t->arr[i - 1];
    setint(&k, i);
    n = findnode(t, &k);
    return n ? &n->val : &salx_nil;
}

const Value *salx_tget(Table *t, const Value *key)
{
    Value k;
    Node *n;
    if (!normkey(key, &k))
        return &salx_nil;
    if (k.t == V_INT && (uint64_t)k.v.i - 1 < t->alen)
        return &t->arr[k.v.i - 1];
    n = findnode(t, &k);
    return n ? &n->val : &salx_nil;
}

/* Find a string key by content (the compiler uses it to merge identical names) */
Str *salx_tfindstr(Table *t, const char *s, size_t len, uint32_t hash)
{
    uint32_t mask, i;
    if (!t->ncap)
        return NULL;
    mask = t->ncap - 1;
    i = hash & mask;
    for (;;) {
        Node *n = &t->node[i];
        if (n->key.t == V_NIL)
            return NULL;
        if (n->key.t == V_STR) {
            Str *k = strv(&n->key);
            if (k->hash == hash && k->len == len && (len == 0 || memcmp(k->s, s, len) == 0))   /* s can be NULL when len is 0 */
                return k;
        }
        i = (i + 1) & mask;
    }
}

/* Rebuild the hash part and drop deleted entries. Allocate the new one first, then swap, so the table does not change if allocation fails. */
static void rehash(sal_State *S, Table *t)
{
    uint32_t live = 0, i, ncap = 4, mask;
    Node *nn;
    for (i = 0; i < t->ncap; i++)
        if (t->node[i].key.t != V_NIL && !isnil(&t->node[i].val))
            live++;
    while (ncap / 2 < live + 1) {
        if (ncap > 0x40000000u)     /* the next size does not fit in 32 bits */
            salx_memerror(S);
        ncap *= 2;
    }
    nn = salx_realloc(S, NULL, 0, salx_arraybytes(S, ncap, sizeof(Node)));
    for (i = 0; i < ncap; i++) {
        setnil(&nn[i].key);
        setnil(&nn[i].val);
    }
    mask = ncap - 1;
    for (i = 0; i < t->ncap; i++) {
        Node *o = &t->node[i];
        if (o->key.t != V_NIL && !isnil(&o->val)) {
            uint32_t j = hashval(&o->key) & mask;
            while (nn[j].key.t != V_NIL)
                j = (j + 1) & mask;
            nn[j] = *o;
        }
    }
    salx_realloc(S, t->node, (size_t)t->ncap * sizeof(Node), 0);
    t->node = nn;
    t->ncap = ncap;
    t->nused = live;
}

static void hset(sal_State *S, Table *t, const Value *k, const Value *v)
{
    Node *n = findnode(t, k);
    uint32_t mask, i;
    if (n) {
        n->val = *v;
        return;
    }
    if (isnil(v))
        return;
    if (t->nused >= t->ncap / 4 * 3)        /* more than 3/4 full with one more entry; ncap is 0 or a power of 2 from 4 */
        rehash(S, t);
    mask = t->ncap - 1;
    i = hashval(k) & mask;
    while (t->node[i].key.t != V_NIL)
        i = (i + 1) & mask;
    t->node[i].key = *k;
    t->node[i].val = *v;
    t->nused++;
}

static void arr_append(sal_State *S, Table *t, const Value *v)
{
    if (t->alen == t->asize) {
        uint32_t nc = t->asize ? t->asize * 2 : 4;
        if (nc <= t->asize)
            salx_memerror(S);
        t->arr = salx_realloc(S, t->arr, (size_t)t->asize * sizeof(Value), salx_arraybytes(S, nc, sizeof(Value)));
        t->asize = nc;
    }
    t->arr[t->alen++] = *v;
}

static void tset_norm(sal_State *S, Table *t, const Value *k, const Value *val)
{
    if (k->t == V_INT) {
        int64_t i = k->v.i;
        if ((uint64_t)i - 1 < t->alen) {
            t->arr[i - 1] = *val;
            if (isnil(val) && (uint64_t)i == t->alen) {
                /* the end became nil: the length shrinks to the last non-nil */
                do
                    t->alen--;
                while (t->alen && isnil(&t->arr[t->alen - 1]));
            }
            return;
        }
        if ((uint64_t)i == (uint64_t)t->alen + 1 && !isnil(val)) {
            arr_append(S, t, val);
            /* move the key that follows directly in the hash part over to here */
            while (t->nused) {
                Value nk;
                Node *n;
                setint(&nk, (int64_t)t->alen + 1);
                n = findnode(t, &nk);
                if (!n || isnil(&n->val))
                    break;
                arr_append(S, t, &n->val);
                setnil(&n->val);
            }
            return;
        }
    }
    hset(S, t, k, val);
}

void salx_tset(sal_State *S, Table *t, const Value *key, const Value *val)
{
    Value k;
    if (!normkey(key, &k))
        salx_error(S, key->t == V_NIL ? "table index is nil" : "table index is NaN");
    tset_norm(S, t, &k, val);
}

void salx_tseti(sal_State *S, Table *t, int64_t i, const Value *val)
{
    Value k;
    setint(&k, i);
    tset_norm(S, t, &k, val);
}

int salx_tnext(Table *t, Value *key, Value *val)
{
    uint32_t i;
    if (isnil(key)) {
        i = 0;
    } else {
        Value k;
        Node *n;
        if (!normkey(key, &k))
            return -1;
        if (k.t == V_INT && (uint64_t)k.v.i - 1 < t->alen) {
            i = (uint32_t)k.v.i;
        } else if ((n = findnode(t, &k)) != NULL) {
            i = t->alen + (uint32_t)(n - t->node) + 1;
        } else if (k.t == V_INT && k.v.i >= 1) {
            i = t->alen;    /* the array end was cleared to nil during traversal, so the array got shorter: the array part is already finished */
        } else {
            return -1;
        }
    }
    for (; i < t->alen; i++) {
        if (!isnil(&t->arr[i])) {
            setint(key, (int64_t)i + 1);
            *val = t->arr[i];
            return 1;
        }
    }
    for (i -= t->alen; i < t->ncap; i++) {
        Node *n = &t->node[i];
        if (n->key.t != V_NIL && !isnil(&n->val)) {
            *key = n->key;
            *val = n->val;
            return 1;
        }
    }
    return 0;
}

/* ---- Functions ---- */

Proto *salx_newproto(sal_State *S)
{
    Proto *p = (Proto *)newobj(S, O_PROTO, sizeof(Proto));
    memset((char *)p + sizeof(Obj), 0, sizeof(Proto) - sizeof(Obj));
    return p;
}

Closure *salx_newclosure(sal_State *S, Proto *p, int nup)
{
    Closure *c = (Closure *)newobj(S, O_CLOSURE, sizeof(Closure) + (size_t)nup * sizeof(Upval *));
    int i;
    c->p = p;
    c->nup = nup;
    for (i = 0; i < nup; i++)
        c->up[i] = NULL;
    return c;
}

Upval *salx_newupval(sal_State *S, Value *loc)
{
    Upval *u = (Upval *)newobj(S, O_UPVAL, sizeof(Upval));
    u->loc = loc;
    setnil(&u->closed);
    u->next_open = NULL;
    return u;
}

/* ================= Garbage collection: mark and sweep, objects do not move ================= */

static void markobj(sal_State *S, Obj *o)
{
    if (!o || o->mark)
        return;
    o->mark = 1;
    if (o->type != O_STR) {     /* a string has no next level; the others queue up for scanning (no recursion, no C stack use) */
        o->gray = S->gray;
        S->gray = o;
    }
}

static void markval(sal_State *S, const Value *v)
{
    if (v->t >= V_STR)
        markobj(S, v->v.o);
}

static void propagate(sal_State *S)
{
    while (S->gray) {
        Obj *o = S->gray;
        S->gray = o->gray;
        switch (o->type) {
        case O_TABLE: {
            Table *t = (Table *)o;
            uint32_t i;
            for (i = 0; i < t->alen; i++)
                markval(S, &t->arr[i]);
            for (i = 0; i < t->ncap; i++) {
                if (t->node[i].key.t != V_NIL) {
                    markval(S, &t->node[i].key);
                    markval(S, &t->node[i].val);
                }
            }
            break;
        }
        case O_CLOSURE: {
            Closure *c = (Closure *)o;
            int i;
            markobj(S, &c->p->h);
            for (i = 0; i < c->nup; i++)
                if (c->up[i])
                    markobj(S, &c->up[i]->h);
            break;
        }
        case O_PROTO: {
            Proto *p = (Proto *)o;
            int i;
            if (p->source)
                markobj(S, &p->source->h);
            for (i = 0; i < p->nk; i++)
                markval(S, &p->k[i]);
            for (i = 0; i < p->np; i++)
                if (p->p[i])
                    markobj(S, &p->p[i]->h);
            break;
        }
        case O_UPVAL:
            markval(S, ((Upval *)o)->loc);
            break;
        default:
            break;
        }
    }
}

static void freeobj(sal_State *S, Obj *o)
{
    switch (o->type) {
    case O_STR:
        salx_realloc(S, o, sizeof(Str) + ((Str *)o)->len + 1, 0);
        break;
    case O_TABLE: {
        Table *t = (Table *)o;
        salx_realloc(S, t->arr, (size_t)t->asize * sizeof(Value), 0);
        salx_realloc(S, t->node, (size_t)t->ncap * sizeof(Node), 0);
        salx_realloc(S, t, sizeof(Table), 0);
        break;
    }
    case O_CLOSURE:
        salx_realloc(S, o, sizeof(Closure) + (size_t)((Closure *)o)->nup * sizeof(Upval *), 0);
        break;
    case O_UPVAL:
        salx_realloc(S, o, sizeof(Upval), 0);
        break;
    case O_PROTO: {
        Proto *p = (Proto *)o;
        salx_realloc(S, p->code, (size_t)p->capcode * sizeof(uint32_t), 0);
        salx_realloc(S, p->lines, (size_t)p->caplines * sizeof(uint16_t), 0);
        salx_realloc(S, p->k, (size_t)p->capk * sizeof(Value), 0);
        salx_realloc(S, p->p, (size_t)p->capp * sizeof(Proto *), 0);
        salx_realloc(S, p->up, (size_t)p->nup * sizeof(UpDesc), 0);
        salx_realloc(S, p, sizeof(Proto), 0);
        break;
    }
    }
}

static void set_threshold(sal_State *S)
{
    size_t live = S->bytes, thr = live * 2;
    if (thr < SAL_GC_MIN)
        thr = SAL_GC_MIN;
    if (S->mem_limit) {
        size_t cap = live < S->mem_limit ? live + (S->mem_limit - live) / 2 : live;
        if (thr > cap)
            thr = cap;
    }
    S->gc_threshold = thr;
}

void sal_gc(sal_State *S)
{
    Value *v;
    Upval *u;
    Obj **pp;
    int i;

    /* objects being compiled are held only by C and the collector cannot see them; no collection during compilation */
    if (S->lex) {
        S->gc_pending = 0;
        return;
    }
    for (v = S->stack; v < S->sp; v++)
        markval(S, v);
    for (i = 0; i < S->nframes; i++)
        markobj(S, &S->frames[i].cl->h);
    for (u = S->open; u; u = u->next_open)
        markobj(S, &u->h);
    if (S->globals)
        markobj(S, &S->globals->h);
    if (S->strlib)
        markobj(S, &S->strlib->h);
    if (S->memerr)
        markobj(S, &S->memerr->h);
    markval(S, &S->errval);
    propagate(S);

    pp = &S->objs;
    while (*pp) {
        Obj *o = *pp;
        if (o->mark) {
            o->mark = 0;
            pp = &o->next;
        } else {
            *pp = o->next;
            freeobj(S, o);
        }
    }
    S->gc_pending = 0;
    set_threshold(S);
}

/* ================= State ================= */

static void default_write(void *ud, const char *s, size_t n)
{
    (void)ud;
    fwrite(s, 1, n, stdout);
}

sal_State *sal_open(const sal_Config *cfg)
{
    sal_Config c;
    sal_State *S;
    struct sal_jmp j;

    memset(&c, 0, sizeof c);
    if (cfg)
        c = *cfg;
    if (!c.alloc)
        c.alloc = default_alloc;
    if (c.stack_slots <= 0)
        c.stack_slots = 2048;
    if (c.stack_slots < SAL_STACK_MARGIN + 64)
        c.stack_slots = SAL_STACK_MARGIN + 64;
    if (c.max_frames <= 0)
        c.max_frames = 128;

    if (c.mem_limit && c.mem_limit < sizeof *S)
        return NULL;
    S = c.alloc(c.alloc_ud, NULL, 0, sizeof *S);
    if (!S)
        return NULL;
    memset(S, 0, sizeof *S);
    S->alloc = c.alloc;
    S->alloc_ud = c.alloc_ud;
    S->mem_limit = c.mem_limit;
    S->bytes = sizeof *S;
    S->gc_threshold = SAL_GC_MIN;
    S->write = c.write ? c.write : default_write;
    S->write_ud = c.write_ud;
    S->slice = S->countdown = SAL_SLICE;
    S->rng = 0x2545F4914F6CDD1DULL;
    setnil(&S->errval);

    j.prev = NULL;
    S->jmp = &j;
    if (setjmp(j.b)) {      /* out of memory during creation */
        S->jmp = NULL;
        sal_close(S);
        return NULL;
    }
    S->stack = salx_realloc(S, NULL, 0, salx_arraybytes(S, (size_t)c.stack_slots, sizeof(Value)));
    S->stack_size = c.stack_slots;
    S->sp = S->cbase = S->stack;
    S->stack_last = S->stack + c.stack_slots - SAL_STACK_MARGIN;
    S->frames = salx_realloc(S, NULL, 0, salx_arraybytes(S, (size_t)c.max_frames, sizeof(Frame)));
    S->max_frames = c.max_frames;
    S->handlers = salx_realloc(S, NULL, 0, salx_arraybytes(S, (size_t)c.max_frames, sizeof(Handler)));
    S->max_handlers = c.max_frames;
    S->memerr = salx_newstr(S, "not enough memory", 17);
    S->globals = salx_newtable(S);
    salx_openlibs(S);
    S->jmp = NULL;
    S->fatal = 0;
    S->gc_pending = 0;
    S->forced = 0;
    S->countdown = S->slice;
    set_threshold(S);
    return S;
}

void sal_close(sal_State *S)
{
    sal_Alloc alloc;
    void *ud;
    if (!S)
        return;
    salx_compile_cleanup(S);
    while (S->objs) {
        Obj *o = S->objs;
        S->objs = o->next;
        freeobj(S, o);
    }
    salx_realloc(S, S->stack, (size_t)S->stack_size * sizeof(Value), 0);
    salx_realloc(S, S->frames, (size_t)S->max_frames * sizeof(Frame), 0);
    salx_realloc(S, S->handlers, (size_t)S->max_handlers * sizeof(Handler), 0);
    alloc = S->alloc;
    ud = S->alloc_ud;
    alloc(ud, S, sizeof *S, 0);
}

size_t sal_memused(sal_State *S)
{
    return S->bytes;
}

void sal_gcstress(sal_State *S, int on)
{
    S->gc_stress = on;
    S->slice = S->countdown = on ? 1 : SAL_SLICE;
    S->forced = 0;
}

void sal_setbudget(sal_State *S, int64_t instructions)
{
    S->budget = instructions > 0 ? instructions : 0;
    S->used = 0;
    S->forced = 0;
    S->slice = S->gc_stress ? 1 : SAL_SLICE;
    if (S->budget && S->budget < S->slice)
        S->slice = (int32_t)S->budget;
    S->countdown = S->slice;
}

int64_t sal_instructions(sal_State *S)
{
    int32_t left = S->forced ? S->forced_left : (S->countdown > 0 ? S->countdown : 0);
    return S->used + (S->slice - left);
}

void sal_sethook(sal_State *S, sal_Hook hook, void *ud)
{
    S->hook = hook;
    S->hook_ud = ud;
}

void sal_setuserdata(sal_State *S, void *ud)
{
    S->host_ud = ud;
}

void *sal_getuserdata(sal_State *S)
{
    return S->host_ud;
}

/* ================= Numbers ================= */

int salx_flt2int(double d, int64_t *out)
{
    if (d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
        int64_t i = (int64_t)d;
        if ((double)i == d) {
            *out = i;
            return 1;
        }
    }
    return 0;
}

int salx_toint(const Value *v, int64_t *out)
{
    if (v->t == V_INT) {
        *out = v->v.i;
        return 1;
    }
    if (v->t == V_FLT)
        return salx_flt2int(v->v.n, out);
    return 0;
}

int salx_tonum(const Value *v, double *out)
{
    if (v->t == V_FLT) {
        *out = v->v.n;
        return 1;
    }
    if (v->t == V_INT) {
        *out = (double)v->v.i;
        return 1;
    }
    return 0;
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

/* Text -> number. Spaces are allowed around it. A decimal integer too big for 64 bits becomes a float; a hexadecimal integer wraps around. */
int salx_str2num(const char *s, size_t len, Value *out)
{
    const char *e = s + len, *p, *q;
    char buf[128], *endp;
    int neg = 0;
    double d;

    while (s < e && isspace((unsigned char)*s))
        s++;
    while (e > s && isspace((unsigned char)e[-1]))
        e--;
    if (s == e)
        return 0;
    p = s;
    if (*p == '-') {
        neg = 1;
        p++;
    } else if (*p == '+') {
        p++;
    }
    if (p == e)
        return 0;
    if (e - p > 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        uint64_t u = 0;
        for (q = p + 2; q < e; q++) {
            int h = hexval((unsigned char)*q);
            if (h < 0)
                break;
            u = u * 16 + (unsigned)h;
        }
        if (q == e) {
            setint(out, (int64_t)(neg ? 0u - u : u));
            return 1;
        }
        /* a hexadecimal float with a decimal point or a p exponent goes to strtod */
    } else {
        uint64_t u = 0, lim = (uint64_t)INT64_MAX + (unsigned)neg;
        int ovf = 0;
        for (q = p; q < e && *q >= '0' && *q <= '9'; q++) {
            unsigned dg = (unsigned)(*q - '0');
            if (u > (lim - dg) / 10)
                ovf = 1;
            else
                u = u * 10 + dg;
        }
        if (q == e && !ovf) {
            setint(out, (int64_t)(neg ? 0u - u : u));
            return 1;
        }
        if (!(*p >= '0' && *p <= '9') && *p != '.')
            return 0;       /* do not accept words like inf and nan that strtod knows */
    }
    if ((size_t)(e - s) >= sizeof buf)
        return 0;
    memcpy(buf, s, (size_t)(e - s));
    buf[e - s] = 0;
    d = strtod(buf, &endp);
    if (endp == buf || endp != buf + (e - s))
        return 0;
    setflt(out, d);
    return 1;
}

int salx_num2str(const Value *v, char *buf)
{
    int n;
    if (v->t == V_INT) {
        char tmp[24];
        uint64_t u = v->v.i < 0 ? 0u - (uint64_t)v->v.i : (uint64_t)v->v.i;
        int k = 0;
        n = 0;
        do {
            tmp[k++] = (char)('0' + u % 10);
            u /= 10;
        } while (u);
        if (v->v.i < 0)
            buf[n++] = '-';
        while (k)
            buf[n++] = tmp[--k];
        buf[n] = 0;
        return n;
    }
    n = snprintf(buf, 40, "%.14g", v->v.n);
    if (strspn(buf, "-0123456789") == (size_t)n) {     /* looks like an integer: add .0 */
        buf[n++] = '.';
        buf[n++] = '0';
        buf[n] = 0;
    }
    return n;
}
