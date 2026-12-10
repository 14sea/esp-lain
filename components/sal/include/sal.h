/*
 * sal - the esp-lain script language: a subset of Lua syntax. All of it is written from scratch.
 *
 * Design goals:
 *   - Pure C99, no platform dependence (tested on the host, runs on ESP32-S3)
 *   - Sandbox: instruction budget, memory limit, call depth limit. Over a limit, the script stops at once, and pcall cannot catch it
 *   - All memory goes through the allocator that the host gives (on the board it points to PSRAM)
 *
 * Differences from Lua 5.4: see README.
 */
#ifndef SAL_H
#define SAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sal_State sal_State;

/* Allocator: nsize == 0 means free; ptr == NULL means new allocation; otherwise resize. osize is the old size. */
typedef void *(*sal_Alloc)(void *ud, void *ptr, size_t osize, size_t nsize);
/* Native function: the arguments are stack 1..nargs; the return value is the number of values taken from the top of the stack */
typedef int (*sal_CFunction)(sal_State *S, int nargs);
/* Where the output of print goes */
typedef void (*sal_Writer)(void *ud, const char *s, size_t n);
/* Called once per small group of instructions (about 1000); it may call sal_abort to stop the script */
typedef void (*sal_Hook)(sal_State *S, void *ud);

enum { SAL_OK = 0, SAL_ERRSYNTAX, SAL_ERRRUN, SAL_ERRLIMIT };
enum { SAL_TNIL = 0, SAL_TBOOLEAN, SAL_TNUMBER, SAL_TSTRING, SAL_TTABLE, SAL_TFUNCTION };
#define SAL_MULTRET (-1)

typedef struct sal_Config {
    sal_Alloc alloc;        /* NULL = use realloc/free */
    void *alloc_ud;
    size_t mem_limit;       /* bytes; 0 = no limit */
    int stack_slots;        /* number of value stack slots; 0 = default 2048 (16 bytes per slot) */
    int max_frames;         /* script call depth; 0 = default 128 */
    sal_Writer write;       /* NULL = write to stdout */
    void *write_ud;
} sal_Config;

typedef struct sal_Reg {
    const char *name;
    sal_CFunction func;
} sal_Reg;

/* ---- Life cycle ---- */
sal_State *sal_open(const sal_Config *cfg);     /* returns NULL on failure */
void sal_close(sal_State *S);

/* ---- Load and run ---- */
/* Compile source code. On success: push the function and return SAL_OK. On failure: push the error message and return the error code. */
int sal_load(sal_State *S, const char *src, size_t len, const char *chunkname);
/* Protected call: the stack holds function, arguments... On success the stack then holds the results; on failure it holds one error value. */
int sal_pcall(sal_State *S, int nargs, int nresults);
/* Unprotected call: on error, jump to the outer protected point. Use it only inside native functions. */
void sal_call(sal_State *S, int nargs, int nresults);
/* sal_load + sal_pcall (no results). On failure the error message stays on the top of the stack. */
int sal_dostring(sal_State *S, const char *src, size_t len, const char *chunkname);

/* ---- Sandbox ---- */
void sal_setbudget(sal_State *S, int64_t instructions);    /* maximum number of instructions to run from now on; 0 = no limit */
int64_t sal_instructions(sal_State *S);                    /* instructions run since the last setbudget (counted in small groups, not exact) */
void sal_sethook(sal_State *S, sal_Hook hook, void *ud);
void sal_setuserdata(sal_State *S, void *ud);                /* the host's own pointer; get it back with sal_getuserdata in native functions */
void *sal_getuserdata(sal_State *S);
size_t sal_memused(sal_State *S);
void sal_gc(sal_State *S);
void sal_gcstress(sal_State *S, int on);                   /* for tests: do a full collection at every instruction */

/* ---- Stack ---- Index: positive = from the first argument of the current native function (1 = first), negative = from the top (-1 = top) */
int sal_gettop(sal_State *S);
void sal_settop(sal_State *S, int idx);
void sal_pop(sal_State *S, int n);
void sal_pushvalue(sal_State *S, int idx);
void sal_checkstack(sal_State *S, int n);

int sal_type(sal_State *S, int idx);
int sal_rawequal(sal_State *S, int a, int b);    /* 1 if the two values are equal, as the == operator says */
const char *sal_typename(sal_State *S, int idx);
int sal_isinteger(sal_State *S, int idx);
int sal_toboolean(sal_State *S, int idx);
int64_t sal_tointegerx(sal_State *S, int idx, int *isnum);
double sal_tonumberx(sal_State *S, int idx, int *isnum);
const char *sal_tolstring(sal_State *S, int idx, size_t *len);     /* returns NULL if the value is not a string; no conversion */
void sal_pushtostring(sal_State *S, int idx);                      /* any value -> string, push it */
/* Any value -> text, with no allocation and no push, so it cannot raise an error (safe outside sal_pcall).
 * A string gives its own bytes; other types are written to buf, which has SAL_TEXTBUF bytes. */
#define SAL_TEXTBUF 64
const char *sal_totext(sal_State *S, int idx, char *buf, size_t *len);

void sal_pushnil(sal_State *S);
void sal_pushboolean(sal_State *S, int b);
void sal_pushinteger(sal_State *S, int64_t i);
void sal_pushnumber(sal_State *S, double n);
void sal_pushlstring(sal_State *S, const char *s, size_t len);
void sal_pushstring(sal_State *S, const char *s);
void sal_pushfstring(sal_State *S, const char *fmt, ...);          /* printf format, the result is at most 255 bytes */
void sal_pushcfunction(sal_State *S, sal_CFunction f);

/* ---- Tables ---- */
void sal_newtable(sal_State *S);
void sal_gettable(sal_State *S, int idx);       /* replace the key on the top with its value */
void sal_settable(sal_State *S, int idx);       /* the top is key, value; both are popped */
void sal_getfield(sal_State *S, int idx, const char *name);
void sal_setfield(sal_State *S, int idx, const char *name);         /* the value is on the top, popped */
void sal_geti(sal_State *S, int idx, int64_t i);
void sal_seti(sal_State *S, int idx, int64_t i);                    /* the value is on the top, popped */
int64_t sal_len(sal_State *S, int idx);
int sal_next(sal_State *S, int idx);            /* top = key; if next item exists: replace with key, value, return 1; else pop key, return 0 */
void sal_getglobal(sal_State *S, const char *name);
void sal_setglobal(sal_State *S, const char *name);                 /* the value is on the top, popped */
/* libname == NULL: register as a global function; otherwise put it in the global table named libname (create the table if it does not exist) */
void sal_register(sal_State *S, const char *libname, const sal_Reg *list);
/* Not 0: a sal_register call outside a protected call had not enough memory, so some functions are missing.
 * (In a protected call, sal_register raises the error as each other function does.) */
int sal_register_failed(sal_State *S);

/* ---- Errors (none of them return) ---- */
void sal_error(sal_State *S, const char *fmt, ...);     /* normal error; the pcall of the script can catch it */
void sal_abort(sal_State *S, const char *msg);          /* stop the script; pcall cannot catch it; sal_pcall returns SAL_ERRLIMIT */

/* ---- Native functions: get arguments ---- */
int64_t sal_checkinteger(sal_State *S, int arg);
double sal_checknumber(sal_State *S, int arg);
const char *sal_checklstring(sal_State *S, int arg, size_t *len);
void sal_checktable(sal_State *S, int arg);
int64_t sal_optinteger(sal_State *S, int nargs, int arg, int64_t def);

#ifdef __cplusplus
}
#endif

#endif
