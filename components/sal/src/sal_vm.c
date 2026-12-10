/* sal virtual machine: operation semantics, call and return, pcall, execution loop */
#include "sal_int.h"
#include <math.h>
#include <stdio.h>

/* ================= Operations ================= */

static int64_t idiv(sal_State *S, int64_t a, int64_t b)
{
    int64_t q;
    if (b == 0)
        salx_error(S, "attempt to perform 'n//0'");
    if (b == -1)
        return (int64_t)(0u - (uint64_t)a);
    q = a / b;
    if (a % b != 0 && (a ^ b) < 0)
        q--;
    return q;
}

static int64_t imod(sal_State *S, int64_t a, int64_t b)
{
    int64_t m;
    if (b == 0)
        salx_error(S, "attempt to perform 'n%%0'");
    if (b == -1)
        return 0;
    m = a % b;
    if (m != 0 && (m ^ b) < 0)
        m += b;
    return m;
}

static int64_t shiftl(int64_t x, int64_t n)
{
    if (n <= -64 || n >= 64)
        return 0;
    if (n >= 0)
        return (int64_t)((uint64_t)x << n);
    return (int64_t)((uint64_t)x >> (-n));
}

void salx_arith(sal_State *S, int op, const Value *a, const Value *b, Value *res)
{
    double x, y, r;

    if (op >= OP_BAND && op <= OP_SHR) {
        int64_t i, j, k;
        if (!isnum(a) || !isnum(b))
            salx_error(S, "attempt to perform bitwise operation on a %s value", salx_typename(isnum(a) ? b : a));
        if (!salx_toint(a, &i) || !salx_toint(b, &j))
            salx_error(S, "number has no integer representation");
        switch (op) {
        case OP_BAND: k = i & j; break;
        case OP_BOR: k = i | j; break;
        case OP_BXOR: k = i ^ j; break;
        case OP_SHL: k = shiftl(i, j); break;
        default: k = shiftl(i, j == INT64_MIN ? INT64_MAX : -j); break;
        }
        setint(res, k);
        return;
    }
    if (a->t == V_INT && b->t == V_INT && op != OP_DIV && op != OP_POW) {
        uint64_t i = (uint64_t)a->v.i, j = (uint64_t)b->v.i;
        int64_t k;
        switch (op) {
        case OP_ADD: k = (int64_t)(i + j); break;
        case OP_SUB: k = (int64_t)(i - j); break;
        case OP_MUL: k = (int64_t)(i * j); break;
        case OP_IDIV: k = idiv(S, a->v.i, b->v.i); break;
        default: k = imod(S, a->v.i, b->v.i); break;
        }
        setint(res, k);
        return;
    }
    if (!salx_tonum(a, &x) || !salx_tonum(b, &y))
        salx_error(S, "attempt to perform arithmetic on a %s value", salx_typename(isnum(a) ? b : a));
    switch (op) {
    case OP_ADD: r = x + y; break;
    case OP_SUB: r = x - y; break;
    case OP_MUL: r = x * y; break;
    case OP_DIV: r = x / y; break;
    case OP_IDIV: r = floor(x / y); break;
    case OP_MOD:
        r = fmod(x, y);
        if (r != 0 && (r < 0) != (y < 0))      /* fmod has the sign of x; the result must have the sign of y */
            r += y;
        break;
    default: r = (y == 2) ? x * x : pow(x, y); break;
    }
    setflt(res, r);
}

int salx_equal(const Value *a, const Value *b)
{
    if (a->t == b->t) {
        switch (a->t) {
        case V_NIL: return 1;
        case V_BOOL: return a->v.b == b->v.b;
        case V_INT: return a->v.i == b->v.i;
        case V_FLT: return a->v.n == b->v.n;
        case V_CFUNC: return a->v.f == b->v.f;
        case V_STR: return salx_streq(strv(a), strv(b));
        default: return a->v.o == b->v.o;
        }
    }
    if (a->t == V_INT && b->t == V_FLT) {
        int64_t i;
        return salx_flt2int(b->v.n, &i) && i == a->v.i;
    }
    if (a->t == V_FLT && b->t == V_INT) {
        int64_t i;
        return salx_flt2int(a->v.n, &i) && i == b->v.i;
    }
    return 0;
}

static int strcmp_(const Str *a, const Str *b)
{
    size_t n = a->len < b->len ? a->len : b->len;
    int c = memcmp(a->s, b->s, n);
    if (c)
        return c;
    return a->len < b->len ? -1 : (a->len > b->len ? 1 : 0);
}

/* Compare an integer and a float: cannot just convert to float (a big integer loses precision) */
#define TWO63 9223372036854775808.0
static int lt_if(int64_t i, double f)
{
    if (f != f) return 0;
    if (f >= TWO63) return 1;
    if (f > -TWO63) return i < (int64_t)ceil(f);
    return 0;
}
static int le_if(int64_t i, double f)
{
    if (f != f) return 0;
    if (f >= TWO63) return 1;
    if (f >= -TWO63) return i <= (int64_t)floor(f);
    return 0;
}
static int lt_fi(double f, int64_t i)
{
    if (f != f) return 0;
    if (f >= TWO63) return 0;
    if (f >= -TWO63) return (int64_t)floor(f) < i;
    return 1;
}
static int le_fi(double f, int64_t i)
{
    if (f != f) return 0;
    if (f >= TWO63) return 0;
    if (f > -TWO63) return (int64_t)ceil(f) <= i;
    return 1;
}

static SAL_NORETURN void cmp_error(sal_State *S, const Value *a, const Value *b)
{
    const char *ta = salx_typename(a), *tb = salx_typename(b);
    if (strcmp(ta, tb) == 0)
        salx_error(S, "attempt to compare two %s values", ta);
    salx_error(S, "attempt to compare %s with %s", ta, tb);
}

int salx_lessthan(sal_State *S, const Value *a, const Value *b)
{
    if (a->t == V_INT) {
        if (b->t == V_INT) return a->v.i < b->v.i;
        if (b->t == V_FLT) return lt_if(a->v.i, b->v.n);
    } else if (a->t == V_FLT) {
        if (b->t == V_FLT) return a->v.n < b->v.n;
        if (b->t == V_INT) return lt_fi(a->v.n, b->v.i);
    } else if (a->t == V_STR && b->t == V_STR) {
        return strcmp_(strv(a), strv(b)) < 0;
    }
    cmp_error(S, a, b);
}

int salx_lessequal(sal_State *S, const Value *a, const Value *b)
{
    if (a->t == V_INT) {
        if (b->t == V_INT) return a->v.i <= b->v.i;
        if (b->t == V_FLT) return le_if(a->v.i, b->v.n);
    } else if (a->t == V_FLT) {
        if (b->t == V_FLT) return a->v.n <= b->v.n;
        if (b->t == V_INT) return le_fi(a->v.n, b->v.i);
    } else if (a->t == V_STR && b->t == V_STR) {
        return strcmp_(strv(a), strv(b)) <= 0;
    }
    cmp_error(S, a, b);
}

/* The text of any value, without allocation: a string gives its own bytes, all other types are written to buf (64 bytes). */
const char *salx_totext(const Value *v, char *buf, size_t *len)
{
    int n;
    switch (v->t) {
    case V_STR:
        if (len)
            *len = strv(v)->len;
        return strv(v)->s;
    case V_NIL:
        n = snprintf(buf, 64, "nil");
        break;
    case V_BOOL:
        n = snprintf(buf, 64, v->v.b ? "true" : "false");
        break;
    case V_INT:
    case V_FLT:
        n = salx_num2str(v, buf);
        break;
    case V_CFUNC:
        n = snprintf(buf, 64, "function: builtin");
        break;
    case V_TABLE:
        n = snprintf(buf, 64, "table: %p", (void *)v->v.o);
        break;
    default:
        n = snprintf(buf, 64, "function: %p", (void *)v->v.o);
        break;
    }
    if (len)
        *len = n > 0 ? (size_t)n : 0;
    return buf;
}

Str *salx_tostr(sal_State *S, const Value *v)
{
    char buf[64];
    size_t n;
    const char *s;
    if (v->t == V_STR)
        return strv(v);
    s = salx_totext(v, buf, &n);
    return salx_newstr(S, s, n);
}

void salx_concat(sal_State *S, const Value *a, const Value *b, Value *res)
{
    char ba[48], bb[48];
    const char *pa, *pb;
    size_t la, lb;
    Str *s;

    if (a->t == V_STR) {
        pa = strv(a)->s;
        la = strv(a)->len;
    } else if (isnum(a)) {
        pa = ba;
        la = (size_t)salx_num2str(a, ba);
    } else {
        salx_error(S, "attempt to concatenate a %s value", salx_typename(a));
    }
    if (b->t == V_STR) {
        pb = strv(b)->s;
        lb = strv(b)->len;
    } else if (isnum(b)) {
        pb = bb;
        lb = (size_t)salx_num2str(b, bb);
    } else {
        salx_error(S, "attempt to concatenate a %s value", salx_typename(b));
    }
    s = salx_newrawstr(S, la + lb);
    memcpy(s->s, pa, la);
    memcpy(s->s + la, pb, lb);
    s->hash = salx_strhash(s->s, la + lb);
    setobj(res, V_STR, s);
}

/* res may be the same slot as o */
void salx_index(sal_State *S, const Value *o, const Value *key, Value *res)
{
    if (o->t == V_TABLE) {
        *res = *salx_tget(tblv(o), key);
        return;
    }
    if (o->t == V_STR) {    /* s:method() and s.method look in the string library */
        if (key->t == V_STR && S->strlib)
            *res = *salx_tget(S->strlib, key);
        else
            setnil(res);
        return;
    }
    if (key->t == V_STR)
        salx_error(S, "attempt to index a %s value (key '%.40s')", salx_typename(o), strv(key)->s);
    salx_error(S, "attempt to index a %s value", salx_typename(o));
}

static void settable(sal_State *S, const Value *t, const Value *k, const Value *v)
{
    if (t->t != V_TABLE) {
        if (k->t == V_STR)
            salx_error(S, "attempt to index a %s value (key '%.40s')", salx_typename(t), strv(k)->s);
        salx_error(S, "attempt to index a %s value", salx_typename(t));
    }
    salx_tset(S, tblv(t), k, v);
}

/* ================= Upvalues ================= */

static Upval *capture(sal_State *S, Value *slot)
{
    Upval **pp = &S->open, *u;
    while (*pp && (*pp)->loc > slot)
        pp = &(*pp)->next_open;
    if (*pp && (*pp)->loc == slot)
        return *pp;
    u = salx_newupval(S, slot);
    u->next_open = *pp;
    *pp = u;
    return u;
}

void salx_closeupvals(sal_State *S, Value *level)
{
    while (S->open && S->open->loc >= level) {
        Upval *u = S->open;
        u->closed = *u->loc;
        u->loc = &u->closed;
        S->open = u->next_open;
        u->next_open = NULL;
    }
}

/* ================= Slow path: accounting, collection, hook ================= */

void salx_tick(sal_State *S)
{
    int32_t left = S->forced ? S->forced_left : 0;
    int32_t slice;
    S->forced = 0;
    S->used += S->slice - left;
    slice = S->gc_stress ? 1 : SAL_SLICE;
    if (S->budget) {
        int64_t remain = S->budget - S->used;
        if (remain <= 0) {
            S->slice = S->countdown = 1;
            salx_fatal(S, "instruction limit exceeded");
        }
        if (remain < slice)
            slice = (int32_t)remain;
    }
    S->slice = slice;
    S->countdown = slice - 1;       /* the instruction that triggered the slow path also counts in the new slice */
    if (S->gc_pending || S->gc_stress)
        sal_gc(S);
    if (S->hook)
        S->hook(S, S->hook_ud);
}

/* ================= Calls ================= */

/* Move n results from res to the position starting at f, then pad or cut to the number the caller wants */
static void postcall(sal_State *S, Value *f, Value *res, int n, int want)
{
    int i;
    if (want < 0) {
        for (i = 0; i < n; i++)
            f[i] = res[i];
        S->sp = f + n;
        S->nmulti = n;
    } else {
        int m = n < want ? n : want;
        for (i = 0; i < m; i++)
            f[i] = res[i];
        for (; i < want; i++)
            setnil(&f[i]);
        S->sp = f + want;
    }
}

/* The callee of a pcall returned normally to slot r: add the true in front. Nested ones like pcall(pcall, f) are closed one level at a time. */
static void finish_pcalls(sal_State *S, Value *r)
{
    while (S->nhandlers > 0) {
        Handler *h = &S->handlers[S->nhandlers - 1];
        Value *pf = S->stack + h->func;
        if (pf != r - 1 || h->nframes != S->nframes)
            break;
        setbool(pf, 1);
        if (h->nresults < 0)
            S->nmulti++;
        else if (h->nresults == 0)
            S->sp = pf;
        S->nhandlers--;
        r = pf;
    }
}

/* Prepare to call f (stack: f, arguments...). Returns 1 = pushed a script frame, the execution loop runs it; 0 = native function, already called. */
int salx_precall(sal_State *S, Value *f, int nargs, int nres, int flags)
{
    if (f->t == V_CLOSURE) {
        Closure *cl = clv(f);
        Proto *p = cl->p;
        Frame *nf;
        Value *base;
        int nvar = 0, i, need;

        if (S->nframes >= S->max_frames)
            salx_error(S, "stack overflow (too many nested calls)");
        /* Room for the parameters that this call pushes, and one slot more: sp stays below stack_last. */
        need = p->is_vararg ? p->nparams : (nargs < p->nparams ? p->nparams - nargs : 0);
        if (S->stack_last - S->sp <= need)
            salx_error(S, "stack overflow");
        if (!p->is_vararg) {
            for (; nargs < p->nparams; nargs++)
                setnil(S->sp++);
            S->sp = f + 1 + p->nparams;
            base = f + 1;
        } else {
            /* copy the fixed parameters above all the arguments; the extra arguments stay below base */
            if (nargs > p->nparams)
                nvar = nargs - p->nparams;
            base = S->sp;
            for (i = 0; i < p->nparams; i++) {
                if (i < nargs)
                    *S->sp = f[1 + i];
                else
                    setnil(S->sp);
                S->sp++;
            }
        }
        nf = &S->frames[S->nframes++];
        nf->cl = cl;
        nf->ip = p->code;
        nf->base = base;
        nf->func = f;
        nf->nresults = nres;
        nf->nvarargs = nvar;
        nf->flags = flags;
        return 1;
    }
    if (f->t == V_CFUNC) {
        Value *save;
        int n;
        if (f->v.f == salx_pcall_marker) {
            Handler *h;
            if (nargs < 1)
                salx_error(S, "bad argument #1 to 'pcall' (value expected)");
            if (S->nhandlers >= S->max_handlers)
                salx_error(S, "stack overflow (too many nested pcalls)");
            h = &S->handlers[S->nhandlers++];
            h->nframes = S->nframes;
            h->ccalls = S->ccalls;
            h->nresults = nres;
            h->func = f - S->stack;
            /* the callee is at f+1; its results land directly from f+1, and f is left for true/false */
            return salx_precall(S, f + 1, nargs - 1, nres <= 0 ? nres : nres - 1, flags | FRAME_PCALL);
        }
        save = S->cbase;
        S->cbase = f + 1;
        n = f->v.f(S, nargs);
        S->cbase = save;
        postcall(S, f, S->sp - n, n, nres);
        if (flags & FRAME_PCALL)
            finish_pcalls(S, f);
        return 0;
    }
    salx_error(S, "attempt to call a %s value", salx_typename(f));
}

/* Protected call of f on the stack, with its arguments; takes all results. Returns 1 on success; on error returns 0, error value at the place of f.
 * Errors that pcall cannot catch (limit exceeded, abort) keep being thrown outward. */
static int call_protected(sal_State *S, int nargs)
{
    struct sal_jmp j;
    ptrdiff_t fo = (S->sp - nargs - 1) - S->stack;
    int nframes = S->nframes, nhandlers = S->nhandlers, ccalls = S->ccalls;
    Value *cbase = S->cbase;
    volatile int ok = 1;

    j.prev = S->jmp;
    S->jmp = &j;
    if (setjmp(j.b) == 0) {
        sal_call(S, nargs, SAL_MULTRET);
    } else {
        Value *f = S->stack + fo;
        S->jmp = j.prev;
        if (S->fatal)
            salx_throw(S);
        ok = 0;
        S->nframes = nframes;
        S->nhandlers = nhandlers;
        S->ccalls = ccalls;
        S->cbase = cbase;
        salx_closeupvals(S, f);
        *f = S->errval;
        setnil(&S->errval);
        S->sp = f + 1;
    }
    S->jmp = j.prev;
    return ok;
}

void sal_call(sal_State *S, int nargs, int nresults)
{
    Value *f;
    if (nargs < 0 || S->sp - S->cbase < (ptrdiff_t)nargs + 1)
        salx_error(S, "call: the function and its arguments are not on the stack");
    f = S->sp - nargs - 1;
    if (nresults > 0 && (S->stack + S->stack_size) - f < nresults)
        salx_error(S, "stack overflow");
    if (S->ccalls >= SAL_MAX_CCALLS)
        salx_error(S, "stack overflow (native calls nested too deep)");
    S->ccalls++;
    if (f->t == V_CFUNC && f->v.f == salx_pcall_marker) {
        /* C calls a script pcall: after an error we must return here, not go to the outer execution loop (that would skip the calling C function).
         * So we do not use a Handler, but set the protected point at this C level. */
        ptrdiff_t fo = f - S->stack;
        int ok;
        if (nargs < 1)
            salx_error(S, "bad argument #1 to 'pcall' (value expected)");
        ok = call_protected(S, nargs - 1);
        f = S->stack + fo;
        setbool(f, ok);
        postcall(S, f, f, (int)(S->sp - f), nresults);
    } else if (salx_precall(S, f, nargs, nresults, FRAME_FRESH)) {
        salx_execute(S);
    }
    S->ccalls--;
}

int sal_pcall(sal_State *S, int nargs, int nresults)
{
    struct sal_jmp j;
    /* With incorrect arguments there is no function slot: sal_call reports this, and the message goes on the top. */
    int bad = nargs < 0 || S->sp - S->cbase < (ptrdiff_t)nargs + 1;
    ptrdiff_t fo = (bad ? S->sp : S->sp - nargs - 1) - S->stack;
    int nframes = S->nframes, nhandlers = S->nhandlers, ccalls = S->ccalls;
    Value *cbase = S->cbase;
    volatile int status = SAL_OK;

    j.prev = S->jmp;
    S->jmp = &j;
    if (setjmp(j.b) == 0) {
        sal_call(S, nargs, nresults);
    } else {
        Value *f = S->stack + fo;
        status = S->fatal ? SAL_ERRLIMIT : SAL_ERRRUN;
        S->fatal = 0;
        S->nframes = nframes;
        S->nhandlers = nhandlers;
        S->ccalls = ccalls;
        S->cbase = cbase;
        salx_closeupvals(S, f);
        *f = S->errval;
        setnil(&S->errval);
        S->sp = f + 1;
    }
    S->jmp = j.prev;
    return status;
}

int sal_load(sal_State *S, const char *src, size_t len, const char *chunkname)
{
    struct sal_jmp j;
    volatile int status = SAL_OK;
    ptrdiff_t top = S->sp - S->stack;

    if (S->gc_pending && !S->lex)
        sal_gc(S);
    j.prev = S->jmp;
    S->jmp = &j;
    if (setjmp(j.b) == 0) {
        Proto *p = salx_compile(S, src, len, chunkname ? chunkname : "chunk");
        Closure *cl = salx_newclosure(S, p, 0);
        salx_compile_cleanup(S);
        if (S->sp >= S->stack_last)
            salx_error(S, "stack overflow");
        setobj(S->sp, V_CLOSURE, cl);
        S->sp++;
    } else {
        salx_compile_cleanup(S);
        status = S->fatal ? SAL_ERRLIMIT : SAL_ERRSYNTAX;
        S->fatal = 0;
        S->sp = S->stack + top;     /* sp at entry is not above stack_last + the margin, so one more value does not overflow */
        *S->sp++ = S->errval;
        setnil(&S->errval);
    }
    S->jmp = j.prev;
    return status;
}

int sal_dostring(sal_State *S, const char *src, size_t len, const char *chunkname)
{
    int st = sal_load(S, src, len, chunkname);
    if (st != SAL_OK)
        return st;
    return sal_pcall(S, 0, 0);
}

/* ================= Execution loop ================= */

#define PUSHCHK() do { if (S->sp >= S->stack_last) salx_error(S, "stack overflow"); } while (0)

void salx_execute(sal_State *S)
{
    struct sal_jmp j;
    const int entry_handlers = S->nhandlers;
    Value *const entry_cbase = S->cbase;
    Frame *fr;
    Value *base;
    const Value *k;

    j.prev = S->jmp;
    S->jmp = &j;
    if (setjmp(j.b)) {
        /* An error happened in this level. If there is an unfinished pcall, give it to the nearest one; otherwise throw outward. */
        Handler *h;
        Value *f;
        if (S->fatal || S->nhandlers <= entry_handlers) {
            S->jmp = j.prev;
            salx_throw(S);
        }
        h = &S->handlers[--S->nhandlers];
        S->cbase = entry_cbase;
        S->nframes = h->nframes;
        S->ccalls = h->ccalls;
        f = S->stack + h->func;
        salx_closeupvals(S, f);
        setbool(f, 0);
        f[1] = S->errval;
        setnil(&S->errval);
        postcall(S, f, f, 2, h->nresults);
        finish_pcalls(S, f);    /* this pcall is itself the callee of another pcall: the outer one counts as a normal return */
    }
    fr = &S->frames[S->nframes - 1];
    base = fr->base;
    k = fr->cl->p->k;

    for (;;) {
        uint32_t i;
        if (--S->countdown < 0)
            salx_tick(S);
        i = *fr->ip++;
        switch (GET_OP(i)) {
        case OP_NIL: {
            uint32_t n = GET_AX(i);
            if (S->stack_last - S->sp < (ptrdiff_t)n)      /* signed: a cast to unsigned would hide sp > stack_last */
                salx_error(S, "stack overflow");
            while (n--)
                setnil(S->sp++);
            break;
        }
        case OP_TRUE:
            PUSHCHK();
            setbool(S->sp, 1);
            S->sp++;
            break;
        case OP_FALSE:
            PUSHCHK();
            setbool(S->sp, 0);
            S->sp++;
            break;
        case OP_PUSHINT:
            PUSHCHK();
            setint(S->sp, GET_SAX(i));
            S->sp++;
            break;
        case OP_PUSHK:
            PUSHCHK();
            *S->sp++ = k[GET_AX(i)];
            break;
        case OP_POP:
            S->sp -= GET_AX(i);
            break;
        case OP_GETLOCAL:
            PUSHCHK();
            *S->sp++ = base[GET_AX(i)];
            break;
        case OP_SETLOCAL:
            base[GET_AX(i)] = *--S->sp;
            break;
        case OP_GETUPVAL:
            PUSHCHK();
            *S->sp++ = *fr->cl->up[GET_AX(i)]->loc;
            break;
        case OP_SETUPVAL:
            *fr->cl->up[GET_AX(i)]->loc = *--S->sp;
            break;
        case OP_GETGLOBAL:
            PUSHCHK();
            *S->sp++ = *salx_tget(S->globals, &k[GET_AX(i)]);
            break;
        case OP_SETGLOBAL:
            salx_tset(S, S->globals, &k[GET_AX(i)], S->sp - 1);
            S->sp--;
            break;
        case OP_GETTABLE:
            salx_index(S, S->sp - 2, S->sp - 1, S->sp - 2);
            S->sp--;
            break;
        case OP_SETTABLE:
            settable(S, S->sp - 3, S->sp - 2, S->sp - 1);
            S->sp -= 3;
            break;
        case OP_SETTABLEX: {
            uint32_t d = GET_AX(i);
            settable(S, S->sp - 3 - d, S->sp - 2 - d, S->sp - 1);
            S->sp--;
            break;
        }
        case OP_GETFIELD:
            salx_index(S, S->sp - 1, &k[GET_AX(i)], S->sp - 1);
            break;
        case OP_SETFIELD:
            settable(S, S->sp - 2, &k[GET_AX(i)], S->sp - 1);
            S->sp -= 2;
            break;
        case OP_SELF: {
            Value o = S->sp[-1];
            PUSHCHK();
            salx_index(S, &o, &k[GET_AX(i)], S->sp - 1);
            *S->sp++ = o;
            break;
        }
        case OP_NEWTABLE: {
            Table *t;
            PUSHCHK();
            t = salx_newtable(S);
            setobj(S->sp, V_TABLE, t);
            S->sp++;
            break;
        }
        case OP_INITFIELD:
            salx_tset(S, tblv(S->sp - 2), &k[GET_AX(i)], S->sp - 1);
            S->sp--;
            break;
        case OP_INITINDEX:
            salx_tset(S, tblv(S->sp - 3), S->sp - 2, S->sp - 1);
            S->sp -= 2;
            break;
        case OP_SETLIST:
        case OP_SETLISTM: {
            int n = (int)GET_A(i), m;
            int64_t start = (int64_t)GET_B(i);
            Table *t;
            if (GET_OP(i) == OP_SETLISTM)
                n += S->nmulti;
            t = tblv(S->sp - n - 1);
            for (m = 0; m < n; m++)
                salx_tseti(S, t, start + m, S->sp - n + m);
            S->sp -= n;
            break;
        }
        case OP_ADD:
        case OP_SUB:
        case OP_MUL: {
            Value *a = S->sp - 2, *b = S->sp - 1;
            if (a->t == V_INT && b->t == V_INT) {
                uint64_t x = (uint64_t)a->v.i, y = (uint64_t)b->v.i;
                int op = GET_OP(i);
                a->v.i = (int64_t)(op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y);
            } else {
                salx_arith(S, GET_OP(i), a, b, a);
            }
            S->sp--;
            break;
        }
        case OP_DIV:
        case OP_IDIV:
        case OP_MOD:
        case OP_POW:
        case OP_BAND:
        case OP_BOR:
        case OP_BXOR:
        case OP_SHL:
        case OP_SHR:
            salx_arith(S, GET_OP(i), S->sp - 2, S->sp - 1, S->sp - 2);
            S->sp--;
            break;
        case OP_CONCAT:
            salx_concat(S, S->sp - 2, S->sp - 1, S->sp - 2);
            S->sp--;
            break;
        case OP_UNM: {
            Value *a = S->sp - 1;
            if (a->t == V_INT)
                a->v.i = (int64_t)(0u - (uint64_t)a->v.i);
            else if (a->t == V_FLT)
                a->v.n = -a->v.n;
            else
                salx_error(S, "attempt to perform arithmetic on a %s value", salx_typename(a));
            break;
        }
        case OP_NOT: {
            Value *a = S->sp - 1;
            int f = isfalsy(a);
            setbool(a, f);
            break;
        }
        case OP_LEN: {
            Value *a = S->sp - 1;
            if (a->t == V_STR)
                setint(a, (int64_t)strv(a)->len);
            else if (a->t == V_TABLE)
                setint(a, (int64_t)tblv(a)->alen);
            else
                salx_error(S, "attempt to get length of a %s value", salx_typename(a));
            break;
        }
        case OP_BNOT: {
            Value *a = S->sp - 1;
            int64_t x;
            if (!isnum(a))
                salx_error(S, "attempt to perform bitwise operation on a %s value", salx_typename(a));
            if (!salx_toint(a, &x))
                salx_error(S, "number has no integer representation");
            setint(a, ~x);
            break;
        }
        case OP_EQ:
        case OP_NE: {
            int r = salx_equal(S->sp - 2, S->sp - 1);
            S->sp--;
            setbool(S->sp - 1, GET_OP(i) == OP_EQ ? r : !r);
            break;
        }
        case OP_LT:
        case OP_LE:
        case OP_GT:
        case OP_GE: {
            Value *a = S->sp - 2, *b = S->sp - 1;
            int r;
            switch (GET_OP(i)) {
            case OP_LT: r = salx_lessthan(S, a, b); break;
            case OP_LE: r = salx_lessequal(S, a, b); break;
            case OP_GT: r = salx_lessthan(S, b, a); break;
            default: r = salx_lessequal(S, b, a); break;
            }
            S->sp--;
            setbool(S->sp - 1, r);
            break;
        }
        case OP_JMP:
            fr->ip += GET_SAX(i);
            break;
        case OP_JMPF:
            S->sp--;
            if (isfalsy(S->sp))
                fr->ip += GET_SAX(i);
            break;
        case OP_JMPT:
            S->sp--;
            if (!isfalsy(S->sp))
                fr->ip += GET_SAX(i);
            break;
        case OP_AND:
            if (isfalsy(S->sp - 1))
                fr->ip += GET_SAX(i);
            else
                S->sp--;
            break;
        case OP_OR:
            if (!isfalsy(S->sp - 1))
                fr->ip += GET_SAX(i);
            else
                S->sp--;
            break;
        case OP_CALL: {
            int nargs = (int)GET_A(i);
            uint32_t b = GET_B(i);
            if (b & 0x8000)
                nargs += S->nmulti;
            if (salx_precall(S, S->sp - nargs - 1, nargs, (int)(b & 0x7fff) - 1, 0)) {
                fr = &S->frames[S->nframes - 1];
                base = fr->base;
                k = fr->cl->p->k;
            }
            break;
        }
        case OP_RETURN: {
            int n = (int)GET_A(i), flags = fr->flags;
            Value *f = fr->func;
            if (GET_B(i))
                n += S->nmulti;
            salx_closeupvals(S, fr->base);
            S->nframes--;
            postcall(S, f, S->sp - n, n, fr->nresults);
            if (flags & FRAME_PCALL)
                finish_pcalls(S, f);
            if (flags & FRAME_FRESH) {
                S->jmp = j.prev;
                return;
            }
            fr = &S->frames[S->nframes - 1];
            base = fr->base;
            k = fr->cl->p->k;
            break;
        }
        case OP_VARARG: {
            int want = (int)GET_B(i) - 1, n = fr->nvarargs, m;
            Value *src = fr->base - n;
            if (want < 0) {
                if (S->stack_last - S->sp < n)
                    salx_error(S, "stack overflow");
                for (m = 0; m < n; m++)
                    *S->sp++ = src[m];
                S->nmulti = n;
            } else {
                if (S->stack_last - S->sp < want)
                    salx_error(S, "stack overflow");
                for (m = 0; m < want; m++) {
                    if (m < n)
                        *S->sp = src[m];
                    else
                        setnil(S->sp);
                    S->sp++;
                }
            }
            break;
        }
        case OP_CLOSURE: {
            Proto *p = fr->cl->p->p[GET_AX(i)];
            Closure *c;
            int u;
            PUSHCHK();
            c = salx_newclosure(S, p, p->nup);
            setobj(S->sp, V_CLOSURE, c);
            S->sp++;
            for (u = 0; u < p->nup; u++)
                c->up[u] = p->up[u].instack ? capture(S, base + p->up[u].idx) : fr->cl->up[p->up[u].idx];
            break;
        }
        case OP_CLOSE: {
            Value *lvl = base + GET_AX(i);
            salx_closeupvals(S, lvl);
            S->sp = lvl;
            break;
        }
        case OP_FORPREP: {
            Value *init = S->sp - 3, *lim = S->sp - 2, *step = S->sp - 1;
            int skip = 0;
            if (init->t == V_INT && step->t == V_INT) {
                int64_t i0 = init->v.i, st = step->v.i, l = 0;
                if (st == 0)
                    salx_error(S, "'for' step is zero");
                if (lim->t == V_INT) {
                    l = lim->v.i;
                } else if (lim->t == V_FLT) {
                    /* the limit is a float: round it; if it is out of the 64-bit range, cut to the boundary or do not run */
                    double d = lim->v.n;
                    if (d != d) {
                        skip = 1;
                    } else if (st > 0) {
                        d = floor(d);
                        if (d >= TWO63) l = INT64_MAX;
                        else if (d < -TWO63) skip = 1;
                        else l = (int64_t)d;
                    } else {
                        d = ceil(d);
                        if (d < -TWO63) l = INT64_MIN;
                        else if (d >= TWO63) skip = 1;
                        else l = (int64_t)d;
                    }
                } else {
                    salx_error(S, "'for' limit must be a number");
                }
                if (!skip)
                    skip = st > 0 ? i0 > l : i0 < l;
                if (!skip) {
                    /* work out how many times to run first; the loop does not compare again, so adding cannot overflow */
                    uint64_t cnt = st > 0 ? ((uint64_t)l - (uint64_t)i0) / (uint64_t)st
                                          : ((uint64_t)i0 - (uint64_t)l) / ((uint64_t)(-(st + 1)) + 1u);
                    setint(lim, (int64_t)cnt);
                }
            } else {
                double i0, l, st;
                if (!salx_tonum(init, &i0))
                    salx_error(S, "'for' initial value must be a number");
                if (!salx_tonum(lim, &l))
                    salx_error(S, "'for' limit must be a number");
                if (!salx_tonum(step, &st))
                    salx_error(S, "'for' step must be a number");
                if (st == 0)
                    salx_error(S, "'for' step is zero");
                skip = st > 0 ? !(i0 <= l) : !(l <= i0);       /* written this way, a NaN skips the loop */
                setflt(init, i0);
                setflt(lim, l);
                setflt(step, st);
            }
            if (skip) {
                fr->ip += GET_SAX(i);
            } else {
                PUSHCHK();
                *S->sp = *init;
                S->sp++;
            }
            break;
        }
        case OP_FORLOOP: {
            Value *init = S->sp - 3, *lim = S->sp - 2, *step = S->sp - 1;
            int again = 0;
            if (init->t == V_INT) {
                uint64_t cnt = (uint64_t)lim->v.i;
                if (cnt > 0) {
                    lim->v.i = (int64_t)(cnt - 1);
                    init->v.i = (int64_t)((uint64_t)init->v.i + (uint64_t)step->v.i);
                    again = 1;
                }
            } else {
                double v = init->v.n + step->v.n;
                if (step->v.n > 0 ? v <= lim->v.n : lim->v.n <= v) {
                    init->v.n = v;
                    again = 1;
                }
            }
            if (again) {
                PUSHCHK();
                *S->sp = *init;
                S->sp++;
                fr->ip += GET_SAX(i);
            }
            break;
        }
        case OP_TFORLOOP: {
            Value *v1 = S->sp - GET_A(i);
            if (isnil(v1)) {
                S->sp = v1;
            } else {
                v1[-1] = *v1;
                fr->ip++;
            }
            break;
        }
        default:
            salx_error(S, "bad opcode %d", GET_OP(i));
        }
    }
}
