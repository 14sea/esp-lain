/* Tests of the host interface: native functions, calling scripts from C, hooks, limits, and allocation failures injected one by one.
 * The allocator stores the size in front of each block. A wrong old size from the interpreter, or memory not freed at the end, counts as a failure.
 */
#include "sal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- Allocator with checks and fault injection ---- */
typedef struct Mem {
    size_t outstanding, count, fail_at;
    int fail_once, bad;
} Mem;

#define HDR (2 * sizeof(size_t))

static void *talloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    Mem *m = ud;
    size_t *h = ptr ? (size_t *)((char *)ptr - HDR) : NULL, *nh;
    if (h && h[0] != osize) {
        m->bad++;
        fprintf(stderr, "old size mismatch: real %zu, given %zu\n", h[0], osize);
    }
    if (nsize == 0) {
        if (h) {
            m->outstanding -= h[0];
            free(h);
        }
        return NULL;
    }
    m->count++;
    if (m->fail_at && (m->fail_once ? m->count == m->fail_at : m->count >= m->fail_at))
        return NULL;
    nh = malloc(nsize + HDR);       /* always move on resize: if someone still holds the old pointer, the address check will find it */
    if (!nh)
        return NULL;
    if (h) {
        memcpy((char *)nh + HDR, ptr, h[0] < nsize ? h[0] : nsize);
        m->outstanding -= h[0];
        free(h);
    }
    nh[0] = nsize;
    m->outstanding += nsize;
    return (char *)nh + HDR;
}

/* ---- Native functions ---- */
static int n_add(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, sal_checkinteger(S, 1) + sal_checkinteger(S, 2));
    return 1;
}

static int n_fail(sal_State *S, int nargs)
{
    (void)nargs;
    sal_error(S, "native failure %d", 7);
    return 0;
}

static int n_vals(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, 1);
    sal_pushstring(S, "two");
    sal_pushnumber(S, 3.5);
    return 3;
}

/* callback(f, x) = f(x) + 1 */
static int n_callback(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushvalue(S, 1);
    sal_pushvalue(S, 2);
    sal_call(S, 1, 1);
    sal_pushinteger(S, sal_checkinteger(S, -1) + 1);
    return 1;
}

/* try(f): the pcall of the script, called from C */
static int n_try(sal_State *S, int nargs)
{
    (void)nargs;
    sal_getglobal(S, "pcall");
    sal_pushvalue(S, 1);
    sal_call(S, 1, 2);
    return 2;
}

static int n_setup(sal_State *S, int nargs)
{
    static const sal_Reg funcs[] = {
        {"add", n_add}, {"fail", n_fail}, {"vals", n_vals}, {"callback", n_callback}, {"try", n_try}, {NULL, NULL}
    };
    (void)nargs;
    sal_register(S, NULL, funcs);
    sal_register(S, "host", funcs);
    return 0;
}

static int setup(sal_State *S)
{
    sal_pushcfunction(S, n_setup);
    return sal_pcall(S, 0, 0);
}

/* ---- Output and hooks ---- */
static char outbuf[4096];
static size_t outlen;
static void capture(void *ud, const char *s, size_t n)
{
    (void)ud;
    if (outlen + n < sizeof outbuf) {
        memcpy(outbuf + outlen, s, n);
        outlen += n;
        outbuf[outlen] = 0;
    }
}
static void discard(void *ud, const char *s, size_t n) { (void)ud; (void)s; (void)n; }

static int hook_calls;
static void abort_hook(sal_State *S, void *ud)
{
    (void)ud;
    if (++hook_calls == 5)
        sal_abort(S, "cancelled");
}

static int run(sal_State *S, const char *src)
{
    return sal_dostring(S, src, strlen(src), "test");
}

static const char *topstr(sal_State *S)
{
    const char *s = sal_tolstring(S, -1, NULL);
    return s ? s : "";
}

static void test_basic(void)
{
    Mem m;
    sal_Config cfg;
    sal_State *S;
    int top, isnum, cnt;

    memset(&m, 0, sizeof m);
    memset(&cfg, 0, sizeof cfg);
    cfg.alloc = talloc;
    cfg.alloc_ud = &m;
    cfg.write = capture;
    S = sal_open(&cfg);
    CHECK(S != NULL);
    CHECK(setup(S) == SAL_OK);
    top = sal_gettop(S);

    /* globals and basic types */
    CHECK(run(S, "x = 1 + 2; s = 'str'; f = 1.5; b = true; t = {10, 20, 30, k = 'v'}") == SAL_OK);
    sal_getglobal(S, "x");
    CHECK(sal_type(S, -1) == SAL_TNUMBER && sal_isinteger(S, -1) && sal_tointegerx(S, -1, &isnum) == 3 && isnum);
    sal_getglobal(S, "s");
    CHECK(sal_type(S, -1) == SAL_TSTRING && strcmp(topstr(S), "str") == 0);
    CHECK(sal_tointegerx(S, -1, &isnum) == 0 && !isnum);
    sal_getglobal(S, "f");
    CHECK(sal_tonumberx(S, -1, NULL) == 1.5 && !sal_isinteger(S, -1));
    sal_getglobal(S, "b");
    CHECK(sal_type(S, -1) == SAL_TBOOLEAN && sal_toboolean(S, -1));
    sal_getglobal(S, "nosuch");
    CHECK(sal_type(S, -1) == SAL_TNIL && !sal_toboolean(S, -1));
    sal_pop(S, 5);
    CHECK(sal_gettop(S) == top);

    /* comparison without a script */
    sal_pushinteger(S, 3);
    sal_pushnumber(S, 3.0);
    sal_pushstring(S, "3");
    CHECK(sal_rawequal(S, -3, -2) == 1 && sal_rawequal(S, -2, -1) == 0 && sal_rawequal(S, -1, -1) == 1);
    sal_pop(S, 3);
    sal_getglobal(S, "t");
    sal_getglobal(S, "t");
    sal_newtable(S);
    sal_getglobal(S, "print");
    sal_getglobal(S, "print");
    CHECK(sal_rawequal(S, -5, -4) == 1 && sal_rawequal(S, -4, -3) == 0 && sal_rawequal(S, -2, -1) == 1 && sal_rawequal(S, -3, -1) == 0);
    sal_pop(S, 5);
    CHECK(sal_gettop(S) == top);

    /* tables */
    sal_getglobal(S, "t");
    CHECK(sal_type(S, -1) == SAL_TTABLE && sal_len(S, -1) == 3);
    sal_geti(S, -1, 2);
    CHECK(sal_tointegerx(S, -1, NULL) == 20);
    sal_pop(S, 1);
    sal_getfield(S, -1, "k");
    CHECK(strcmp(topstr(S), "v") == 0);
    sal_pop(S, 1);
    sal_pushinteger(S, 40);
    sal_seti(S, -2, 4);
    sal_pushstring(S, "new");
    sal_setfield(S, -2, "k2");
    sal_pushstring(S, "dyn");
    sal_pushboolean(S, 1);
    sal_settable(S, -3);
    CHECK(sal_len(S, -1) == 4);
    cnt = 0;
    sal_pushnil(S);
    while (sal_next(S, -2)) {
        cnt++;
        sal_pop(S, 1);
    }
    CHECK(cnt == 7);
    sal_pushstring(S, "k2");
    sal_gettable(S, -2);
    CHECK(strcmp(topstr(S), "new") == 0);
    sal_pop(S, 2);
    CHECK(sal_gettop(S) == top);
    sal_newtable(S);
    sal_pushfstring(S, "%s-%d", "fmt", 5);
    sal_setfield(S, -2, "name");
    sal_setglobal(S, "made");
    CHECK(run(S, "assert(made.name == 'fmt-5')") == SAL_OK);
    sal_pushinteger(S, 12);
    sal_pushtostring(S, -1);
    CHECK(strcmp(topstr(S), "12") == 0);
    {
        char tbuf[SAL_TEXTBUF];
        size_t tlen = 0;
        CHECK(strcmp(sal_totext(S, -1, tbuf, &tlen), "12") == 0 && tlen == 2);
        CHECK(strcmp(sal_totext(S, -1, tbuf, NULL), "12") == 0);
        sal_pushinteger(S, 99);
        CHECK(strcmp(sal_totext(S, -1, tbuf, NULL), "99") == 0);
    }
    sal_settop(S, top);

    /* native functions */
    CHECK(run(S, "assert(add(2, 3) == 5); assert(host.add(1, 1) == 2)") == SAL_OK);
    CHECK(run(S, "local a, b, c = vals(); assert(a == 1 and b == 'two' and c == 3.5)") == SAL_OK);
    CHECK(run(S, "assert(select('#', vals()) == 3)") == SAL_OK);
    CHECK(run(S, "local ok, msg = pcall(fail); assert(not ok and msg:find('native failure 7', 1, true))") == SAL_OK);
    CHECK(run(S, "local ok, msg = pcall(add, 'x', 1); assert(not ok and msg:find('bad argument #1 (number expected, got string)', 1, true))") == SAL_OK);
    CHECK(run(S, "local ok, msg = pcall(add, 1); assert(not ok and msg:find('bad argument #2 (number expected, got no value)', 1, true))") == SAL_OK);
    CHECK(run(S, "assert(callback(function(v) return v * 2 end, 5) == 11)") == SAL_OK);
    CHECK(run(S, "assert(callback(math.abs, -5) == 6)") == SAL_OK);
    CHECK(run(S, "local ok, msg = pcall(callback, function() error('deep', 0) end, 1); assert(not ok and msg == 'deep')") == SAL_OK);
    CHECK(run(S, "local ok, msg = try(function() error('caught in C', 0) end); assert(ok == false and msg == 'caught in C')") == SAL_OK);
    CHECK(run(S, "local ok, v = try(function() return 'fine' end); assert(ok == true and v == 'fine')") == SAL_OK);
    CHECK(run(S, "local ok, v = try(fail); assert(ok == false)") == SAL_OK);
    CHECK(run(S, "local ok, v = try(try); assert(ok == true and v == false)") == SAL_OK);
    /* native functions and scripts call each other too deeply */
    CHECK(run(S, "local function r(n) return callback(r, n + 1) end\n"
                 "local ok, msg = pcall(r, 1); assert(not ok and msg:find('nested too deep', 1, true), msg)") == SAL_OK);
    CHECK(run(S, "assert(callback(function(v) return v end, 1) == 2)") == SAL_OK);
    CHECK(sal_gettop(S) == top);

    /* calling a script function from C */
    CHECK(run(S, "function mul(a, b) return a * b, 'extra' end; function thrower() error('thrown', 0) end") == SAL_OK);
    sal_getglobal(S, "mul");
    sal_pushinteger(S, 6);
    sal_pushinteger(S, 7);
    CHECK(sal_pcall(S, 2, 1) == SAL_OK);
    CHECK(sal_tointegerx(S, -1, NULL) == 42 && sal_gettop(S) == top + 1);
    sal_pop(S, 1);
    sal_getglobal(S, "mul");
    sal_pushinteger(S, 2);
    sal_pushinteger(S, 3);
    CHECK(sal_pcall(S, 2, SAL_MULTRET) == SAL_OK && sal_gettop(S) == top + 2);
    sal_settop(S, top);
    sal_getglobal(S, "thrower");
    CHECK(sal_pcall(S, 0, 0) == SAL_ERRRUN);
    CHECK(strcmp(topstr(S), "thrown") == 0 && sal_gettop(S) == top + 1);
    sal_pop(S, 1);
    sal_getglobal(S, "pcall");      /* C calls the pcall of the script directly */
    sal_getglobal(S, "thrower");
    CHECK(sal_pcall(S, 1, SAL_MULTRET) == SAL_OK && sal_gettop(S) == top + 2);
    CHECK(sal_type(S, -2) == SAL_TBOOLEAN && !sal_toboolean(S, -2) && strcmp(topstr(S), "thrown") == 0);
    sal_settop(S, top);
    sal_getglobal(S, "pcall");
    sal_getglobal(S, "mul");
    sal_pushinteger(S, 2);
    sal_pushinteger(S, 5);
    CHECK(sal_pcall(S, 3, SAL_MULTRET) == SAL_OK && sal_gettop(S) == top + 3 && sal_toboolean(S, -3));
    sal_settop(S, top);
    sal_pushnil(S);
    CHECK(sal_pcall(S, 0, 0) == SAL_ERRRUN);
    CHECK(strstr(topstr(S), "attempt to call a nil value") != NULL);
    sal_settop(S, top);

    /* errors */
    CHECK(sal_load(S, "x = = 1", 7, "bad") == SAL_ERRSYNTAX);
    CHECK(strstr(topstr(S), "bad:1:") != NULL);
    sal_pop(S, 1);
    CHECK(run(S, "error('top level')") == SAL_ERRRUN);
    CHECK(strstr(topstr(S), "test:1: top level") != NULL);
    sal_pop(S, 1);
    CHECK(run(S, "error({})") == SAL_ERRRUN && sal_type(S, -1) == SAL_TTABLE);
    sal_pop(S, 1);
    CHECK(sal_gettop(S) == top);

    /* output of print */
    outlen = 0;
    CHECK(run(S, "print('a', 1, nil); print()") == SAL_OK);
    CHECK(strcmp(outbuf, "a\t1\tnil\n\n") == 0);

    /* instruction limit: pcall cannot catch it; after a reset it works as usual */
    sal_setbudget(S, 20000);
    CHECK(run(S, "reached = nil; pcall(function() while true do end end); reached = true") == SAL_ERRLIMIT);
    CHECK(strstr(topstr(S), "instruction limit exceeded") != NULL);
    sal_pop(S, 1);
    CHECK(sal_instructions(S) >= 20000 && sal_instructions(S) < 21100);
    CHECK(run(S, "y = 1") == SAL_ERRLIMIT);     /* without a reset it keeps going over the limit */
    sal_pop(S, 1);
    sal_setbudget(S, 0);
    CHECK(run(S, "assert(reached == nil); y = 5") == SAL_OK);
    sal_setbudget(S, 1000000);
    CHECK(run(S, "local s = 0; for i = 1, 1000 do s = s + i end; assert(s == 500500)") == SAL_OK);
    CHECK(sal_instructions(S) > 3000 && sal_instructions(S) < 20000);
    sal_setbudget(S, 0);

    /* stop inside a hook */
    hook_calls = 0;
    sal_sethook(S, abort_hook, NULL);
    CHECK(run(S, "reached = nil; pcall(function() while true do end end); reached = true") == SAL_ERRLIMIT);
    CHECK(strcmp(topstr(S), "cancelled") == 0 && hook_calls == 5);
    sal_pop(S, 1);
    sal_sethook(S, NULL, NULL);
    CHECK(run(S, "assert(reached == nil)") == SAL_OK);
    CHECK(sal_gettop(S) == top);

    /* still usable after collection */
    sal_gc(S);
    CHECK(run(S, "assert(t[1] == 10 and made.name == 'fmt-5' and mul(2, 2) == 4)") == SAL_OK);

    sal_close(S);
    CHECK(m.outstanding == 0);
    CHECK(m.bad == 0);
}

static void test_memlimit(void)
{
    Mem m;
    sal_Config cfg;
    sal_State *S;
    size_t before;

    memset(&m, 0, sizeof m);
    memset(&cfg, 0, sizeof cfg);
    cfg.alloc = talloc;
    cfg.alloc_ud = &m;
    cfg.write = discard;
    cfg.mem_limit = 400000;
    S = sal_open(&cfg);
    CHECK(S != NULL);
    before = sal_memused(S);
    CHECK(run(S, "local big = {}; pcall(function() for i = 1, 1e9 do big[i] = ('x'):rep(500) .. i end end)") == SAL_ERRLIMIT);
    CHECK(strcmp(topstr(S), "not enough memory") == 0);
    sal_pop(S, 1);
    CHECK(sal_memused(S) <= 400000);
    CHECK(run(S, "after = 1") == SAL_OK);       /* the host does not need to collect by hand, the next piece of code can run */
    sal_gc(S);
    CHECK(sal_memused(S) < before + 20000);
    CHECK(run(S, "local s = 0; for i = 1, 20000 do local g = ('y'):rep(200) .. i; s = s + #g end; assert(s > 0)") == SAL_OK);
    sal_close(S);
    CHECK(m.outstanding == 0 && m.bad == 0);

    /* the limit is so small that even setup does not fit */
    memset(&m, 0, sizeof m);
    cfg.mem_limit = 5000;
    CHECK(sal_open(&cfg) == NULL);
    CHECK(m.outstanding == 0 && m.bad == 0);
}

/* Make the k-th allocation fail, k from 1 to the allocation count of one full run. Each time: no crash, no leak, correct old sizes. */
static const char *const sweep_src =
    "local t = {}\n"
    "for i = 1, 40 do t[i] = {id = i, name = 'n' .. i}; t['k' .. i] = i * 1.5 end\n"
    "local function mk(v) local c = v; return function(d) c = c + d; return c end end\n"
    "local fs = {}\n"
    "for i = 1, 10 do fs[i] = mk(i) end\n"
    "local s = 0\n"
    "for i = 1, 10 do s = s + fs[i](i) end\n"
    "table.sort(t, function(a, b) return a.id > b.id end)\n"
    "local parts = {}\n"
    "for k, v in pairs(t) do parts[#parts + 1] = tostring(k) end\n"
    "local joined = table.concat(parts, ',') .. string.format('%5d|%s|%.2f', s, 'x', 1 / 3)\n"
    "local ok, err = pcall(function() local q = nil; return q.x end)\n"
    "local f = load('local a, b = ...; return {a, b, a .. b}')\n"
    "local r = f('p', 'q')\n"
    "local ok2, v = try(function() return callback(function(x) return x * 2 end, add(1, 2)) end)\n"
    "for i = 1, 30 do t['k' .. i] = nil end\n"
    "for i = 1, 60 do t['m' .. i] = ('z'):rep(i) end\n"
    "local up = ('abc'):upper() .. ('ABC'):lower() .. ('abc'):rep(3, '-')\n"
    "result = #joined + #r[3] + #up + (v or 0)\n";

static void test_alloc_failures(void)
{
    Mem m;
    sal_Config cfg;
    sal_State *S;
    size_t total, k;
    int mode, opened = 0, completed = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.alloc = talloc;
    cfg.alloc_ud = &m;
    cfg.write = discard;

    memset(&m, 0, sizeof m);
    S = sal_open(&cfg);
    CHECK(S != NULL && setup(S) == SAL_OK);
    CHECK(run(S, sweep_src) == SAL_OK);
    sal_getglobal(S, "result");
    CHECK(sal_tointegerx(S, -1, NULL) > 0);
    sal_close(S);
    total = m.count;
    CHECK(m.outstanding == 0 && m.bad == 0 && total > 200);

    for (mode = 0; mode < 2; mode++) {      /* 0: all fail from the k-th on; 1: only the k-th fails */
        for (k = 1; k <= total + 2; k++) {
            int st;
            memset(&m, 0, sizeof m);
            m.fail_at = k;
            m.fail_once = mode;
            S = sal_open(&cfg);
            if (S) {
                opened++;
                if (setup(S) == SAL_OK) {
                    st = run(S, sweep_src);
                    if (st == SAL_OK)
                        completed++;
                    sal_settop(S, 0);
                    if (mode == 1 && m.count >= k) {    /* after one failure, the interpreter must still work normally */
                        sal_gc(S);
                        st = run(S, "local t = {} for i = 1, 20 do t[i] = 'v' .. i end assert(#t == 20)");
                        if (st != SAL_OK) {
                            failures++;
                            printf("FAIL: state unusable after one failed allocation (k=%zu): %s\n", k, topstr(S));
                        }
                    }
                }
                sal_close(S);
            }
            if (m.outstanding != 0 || m.bad != 0) {
                failures++;
                printf("FAIL: alloc failure at %zu (mode %d): %zu bytes not freed, %d bad sizes\n", k, mode, m.outstanding, m.bad);
                return;
            }
            checks++;
        }
    }
    CHECK(opened > 0 && completed > 0);
    printf("alloc failures: %zu allocation points x 2 modes\n", total + 2);
}

/* A native function that uses the interface incorrectly: the result is nil or an error, and never memory of the
 * function that called it. */
static int f_misuse(sal_State *S, int nargs)
{
    int ok = 1;
    (void)nargs;                                        /* called with 2 arguments */
    ok = ok && sal_type(S, 0) == SAL_TNIL;              /* there is no index 0 */
    ok = ok && sal_type(S, -2) == SAL_TNUMBER;
    ok = ok && sal_type(S, -3) == SAL_TNIL;             /* below the first argument */
    ok = ok && sal_type(S, -100000) == SAL_TNIL;
    sal_pop(S, 100);                                    /* more than there is */
    ok = ok && sal_gettop(S) == 0;
    sal_pop(S, -5);
    ok = ok && sal_gettop(S) == 0;
    sal_pushinteger(S, 1);
    sal_settop(S, -50);
    ok = ok && sal_gettop(S) == 0;
    sal_pushinteger(S, 7);
    ok = ok && sal_pcall(S, 3, 0) == SAL_ERRRUN;        /* a call with 3 arguments, but the stack has 1 value */
    ok = ok && sal_gettop(S) == 2 && sal_type(S, -1) == SAL_TSTRING;
    ok = ok && sal_pcall(S, -1, 0) == SAL_ERRRUN;
    sal_settop(S, 0);
    sal_pushboolean(S, ok);
    return 1;
}

static int f_misuse_setup(sal_State *S, int nargs)
{
    static const sal_Reg funcs[] = {{"misuse", f_misuse}, {NULL, NULL}};
    (void)nargs;
    sal_register(S, NULL, funcs);
    return 0;
}

static void test_misuse(void)
{
    Mem m;
    sal_Config cfg;
    sal_State *S;

    memset(&m, 0, sizeof m);
    memset(&cfg, 0, sizeof cfg);
    cfg.alloc = talloc;
    cfg.alloc_ud = &m;
    cfg.write = capture;
    S = sal_open(&cfg);
    CHECK(S != NULL);
    sal_pushcfunction(S, f_misuse_setup);
    CHECK(sal_pcall(S, 0, 0) == SAL_OK);
    outlen = 0;
    CHECK(run(S, "local a, b = 'caller', 'values'; print(misuse(1, 2), a, b)") == SAL_OK);
    CHECK(strcmp(outbuf, "true\tcaller\tvalues\n") == 0);
    /* More results than the stack can hold */
    CHECK(sal_load(S, "return 1", 8, "t") == SAL_OK && sal_pcall(S, 0, 1000000) == SAL_ERRRUN);
    sal_settop(S, 0);
    sal_close(S);
    CHECK(m.outstanding == 0 && m.bad == 0);

    /* Limits that make no sense give no state, and no crash */
    memset(&m, 0, sizeof m);
    cfg.mem_limit = 16;
    CHECK(sal_open(&cfg) == NULL && m.outstanding == 0);
    cfg.mem_limit = 0;
    cfg.stack_slots = 0x7fffffff;
    m.fail_at = 2;                  /* a test must not really get this much memory: the second block fails */
    CHECK(sal_open(&cfg) == NULL && m.outstanding == 0);
}

int main(void)
{
    test_basic();
    test_misuse();
    test_memlimit();
    test_alloc_failures();
    printf("api %s %d/%d\n", failures ? "FAILED" : "ok", checks - failures, checks);
    return failures ? 1 : 0;
}
