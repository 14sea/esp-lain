/* Interface of sal for the host and native functions: stack operations, table operations, argument access */
#include "sal_int.h"
#include <stdio.h>

static Value *idx2val(sal_State *S, int idx)
{
    if (idx > 0) {
        Value *p = S->cbase + (idx - 1);
        return p < S->sp ? p : (Value *)&salx_nil;
    }
    /* 0 and a negative index below the values of this function give nil, not memory of a different function */
    if (idx < 0 && S->sp - S->cbase >= -(ptrdiff_t)idx)
        return S->sp + idx;
    return (Value *)&salx_nil;
}

static void push(sal_State *S, const Value *v)
{
    if (S->sp >= S->stack_last)
        salx_error(S, "stack overflow");
    *S->sp++ = *v;
}

int sal_gettop(sal_State *S)
{
    return (int)(S->sp - S->cbase);
}

void sal_settop(sal_State *S, int idx)
{
    if (idx >= 0) {
        Value *top = S->cbase + idx;
        if (top > S->sp)            /* only a longer stack needs room; to make it shorter is always possible */
            sal_checkstack(S, (int)(top - S->sp));
        while (S->sp < top)
            setnil(S->sp++);
        S->sp = top;
    } else {
        sal_pop(S, -(idx + 1));
    }
}

/* Never goes below the values of this function */
void sal_pop(sal_State *S, int n)
{
    if (n > S->sp - S->cbase)
        n = (int)(S->sp - S->cbase);
    if (n > 0)
        S->sp -= n;
}

void sal_pushvalue(sal_State *S, int idx)
{
    Value v = *idx2val(S, idx);
    push(S, &v);
}

void sal_checkstack(sal_State *S, int n)
{
    if (S->stack_last - S->sp < n)
        salx_error(S, "stack overflow");
}

int sal_type(sal_State *S, int idx)
{
    static const uint8_t map[] = {SAL_TNIL, SAL_TBOOLEAN, SAL_TNUMBER, SAL_TNUMBER, SAL_TFUNCTION, SAL_TSTRING, SAL_TTABLE, SAL_TFUNCTION};
    return map[idx2val(S, idx)->t];
}

int sal_rawequal(sal_State *S, int a, int b)
{
    return salx_equal(idx2val(S, a), idx2val(S, b));
}

const char *sal_typename(sal_State *S, int idx)
{
    return salx_typename(idx2val(S, idx));
}

int sal_isinteger(sal_State *S, int idx)
{
    return idx2val(S, idx)->t == V_INT;
}

int sal_toboolean(sal_State *S, int idx)
{
    const Value *v = idx2val(S, idx);
    return !isfalsy(v);
}

int64_t sal_tointegerx(sal_State *S, int idx, int *isnum)
{
    int64_t i = 0;
    int ok = salx_toint(idx2val(S, idx), &i);
    if (isnum)
        *isnum = ok;
    return ok ? i : 0;
}

double sal_tonumberx(sal_State *S, int idx, int *isnum)
{
    double d = 0;
    int ok = salx_tonum(idx2val(S, idx), &d);
    if (isnum)
        *isnum = ok;
    return ok ? d : 0;
}

const char *sal_tolstring(sal_State *S, int idx, size_t *len)
{
    const Value *v = idx2val(S, idx);
    if (v->t != V_STR)
        return NULL;
    if (len)
        *len = strv(v)->len;
    return strv(v)->s;
}

void sal_pushtostring(sal_State *S, int idx)
{
    Value v = *idx2val(S, idx), r;
    setobj(&r, V_STR, salx_tostr(S, &v));
    push(S, &r);
}

const char *sal_totext(sal_State *S, int idx, char *buf, size_t *len)
{
    return salx_totext(idx2val(S, idx), buf, len);
}

void sal_pushnil(sal_State *S)
{
    push(S, &salx_nil);
}

void sal_pushboolean(sal_State *S, int b)
{
    Value v;
    setbool(&v, b);
    push(S, &v);
}

void sal_pushinteger(sal_State *S, int64_t i)
{
    Value v;
    setint(&v, i);
    push(S, &v);
}

void sal_pushnumber(sal_State *S, double n)
{
    Value v;
    setflt(&v, n);
    push(S, &v);
}

void sal_pushlstring(sal_State *S, const char *s, size_t len)
{
    Value v;
    setobj(&v, V_STR, salx_newstr(S, s, len));
    push(S, &v);
}

void sal_pushstring(sal_State *S, const char *s)
{
    sal_pushlstring(S, s, strlen(s));
}

void sal_pushfstring(sal_State *S, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sal_pushlstring(S, buf, strlen(buf));
}

void sal_pushcfunction(sal_State *S, sal_CFunction f)
{
    Value v;
    v.v.f = f;
    v.t = V_CFUNC;
    push(S, &v);
}

/* ---- Tables ---- */

static Table *totable(sal_State *S, int idx)
{
    const Value *v = idx2val(S, idx);
    if (v->t != V_TABLE)
        salx_error(S, "table expected, got %s", salx_typename(v));
    return tblv(v);
}

void sal_newtable(sal_State *S)
{
    Value v;
    setobj(&v, V_TABLE, salx_newtable(S));
    push(S, &v);
}

void sal_gettable(sal_State *S, int idx)
{
    Value o = *idx2val(S, idx);
    salx_index(S, &o, S->sp - 1, S->sp - 1);
}

void sal_settable(sal_State *S, int idx)
{
    Table *t = totable(S, idx);
    salx_tset(S, t, S->sp - 2, S->sp - 1);
    S->sp -= 2;
}

void sal_getfield(sal_State *S, int idx, const char *name)
{
    Value o = *idx2val(S, idx);
    sal_pushstring(S, name);
    salx_index(S, &o, S->sp - 1, S->sp - 1);
}

void sal_setfield(sal_State *S, int idx, const char *name)
{
    Table *t = totable(S, idx);
    sal_pushstring(S, name);        /* stack: ... value key */
    salx_tset(S, t, S->sp - 1, S->sp - 2);
    S->sp -= 2;
}

void sal_geti(sal_State *S, int idx, int64_t i)
{
    Table *t = totable(S, idx);
    Value v = *salx_tgeti(t, i);
    push(S, &v);
}

void sal_seti(sal_State *S, int idx, int64_t i)
{
    Table *t = totable(S, idx);
    salx_tseti(S, t, i, S->sp - 1);
    S->sp--;
}

int64_t sal_len(sal_State *S, int idx)
{
    const Value *v = idx2val(S, idx);
    if (v->t == V_STR)
        return (int64_t)strv(v)->len;
    if (v->t == V_TABLE)
        return (int64_t)tblv(v)->alen;
    salx_error(S, "attempt to get length of a %s value", salx_typename(v));
}

int sal_next(sal_State *S, int idx)
{
    Table *t = totable(S, idx);
    Value val;
    int r = salx_tnext(t, S->sp - 1, &val);
    if (r < 0)
        salx_error(S, "invalid key to 'next'");
    if (r == 0) {
        S->sp--;
        return 0;
    }
    push(S, &val);
    return 1;
}

void sal_getglobal(sal_State *S, const char *name)
{
    Value v;
    sal_pushstring(S, name);
    v = *salx_tget(S->globals, S->sp - 1);
    S->sp[-1] = v;
}

void sal_setglobal(sal_State *S, const char *name)
{
    sal_pushstring(S, name);        /* stack: ... value key */
    salx_tset(S, S->globals, S->sp - 1, S->sp - 2);
    S->sp -= 2;
}

static void do_register(sal_State *S, const char *libname, const sal_Reg *list)
{
    if (libname) {
        sal_getglobal(S, libname);
        if (S->sp[-1].t != V_TABLE) {
            S->sp--;
            sal_newtable(S);
            sal_pushvalue(S, -1);
            sal_setglobal(S, libname);
        }
        for (; list->name; list++) {
            sal_pushcfunction(S, list->func);
            sal_setfield(S, -2, list->name);
        }
        S->sp--;
    } else {
        for (; list->name; list++) {
            sal_pushcfunction(S, list->func);
            sal_setglobal(S, list->name);
        }
    }
}

void sal_register(sal_State *S, const char *libname, const sal_Reg *list)
{
    struct sal_jmp j;
    ptrdiff_t top;
    if (S->jmp) {       /* in a protected call: an error goes to that call, as from each other function */
        do_register(S, libname, list);
        return;
    }
    /* Not protected. This is the usual case: a host registers its functions directly after sal_open. An error has
     * no place to go to, and the only possible one is "not enough memory". Catch it, so that the program does not
     * stop: some functions are then missing, and sal_register_failed tells the host. */
    top = S->sp - S->stack;
    j.prev = NULL;
    S->jmp = &j;
    if (setjmp(j.b) == 0) {
        do_register(S, libname, list);
    } else {
        S->fatal = 0;
        S->sp = S->stack + top;
        setnil(&S->errval);
        S->reg_failed = 1;
    }
    S->jmp = NULL;
}

int sal_register_failed(sal_State *S)
{
    return S->reg_failed;
}

/* ---- Errors ---- */

void sal_error(sal_State *S, const char *fmt, ...)
{
    char msg[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    salx_error(S, "%s", msg);
}

void sal_abort(sal_State *S, const char *msg)
{
    salx_fatal(S, msg);
}

/* ---- Get arguments ---- */

static SAL_NORETURN void argerror(sal_State *S, int arg, const char *expected)
{
    const Value *v = idx2val(S, arg);
    salx_error(S, "bad argument #%d (%s expected, got %s)", arg, expected, v == &salx_nil ? "no value" : salx_typename(v));
}

int64_t sal_checkinteger(sal_State *S, int arg)
{
    const Value *v = idx2val(S, arg);
    int64_t i;
    if (!isnum(v))
        argerror(S, arg, "number");
    if (!salx_toint(v, &i))
        salx_error(S, "bad argument #%d (number has no integer representation)", arg);
    return i;
}

double sal_checknumber(sal_State *S, int arg)
{
    double d;
    if (!salx_tonum(idx2val(S, arg), &d))
        argerror(S, arg, "number");
    return d;
}

const char *sal_checklstring(sal_State *S, int arg, size_t *len)
{
    const Value *v = idx2val(S, arg);
    if (v->t != V_STR)
        argerror(S, arg, "string");
    if (len)
        *len = strv(v)->len;
    return strv(v)->s;
}

void sal_checktable(sal_State *S, int arg)
{
    if (idx2val(S, arg)->t != V_TABLE)
        argerror(S, arg, "table");
}

int64_t sal_optinteger(sal_State *S, int nargs, int arg, int64_t def)
{
    if (arg > nargs || isnil(idx2val(S, arg)))
        return def;
    return sal_checkinteger(S, arg);
}
