/* sal internal header: values, objects, state, bytecode. Only for files in src/. */
#ifndef SAL_INT_H
#define SAL_INT_H

#include "sal.h"
#include <setjmp.h>
#include <stdarg.h>
#include <string.h>

/* ---- Adjustable limits ---- */
#ifndef SAL_MAX_NEST
#define SAL_MAX_NEST 100        /* recursion depth of the parser (decides how much C stack the compiler uses) */
#endif
#ifndef SAL_MAX_CCALLS
#define SAL_MAX_CCALLS 16       /* nesting depth of native function -> script -> native function ... */
#endif
#define SAL_MAX_LOCALS 200      /* active local variables in one function at the same time */
#define SAL_MAX_UPVALS 60
#define SAL_MAX_ASSIGN 32       /* number of targets on the left side of a multiple assignment */
#define SAL_SLICE 1024          /* after this many instructions, take the slow path once (accounting, collection, hook) */
#define SAL_STACK_MARGIN 256    /* reserve at the stack top: one operation can push this many values without a separate check */
#define SAL_GC_MIN (32 * 1024)
/* Pattern matching runs in native functions, outside the instruction budget, so it limits itself. Over a limit: normal error (pcall catches it). */
#ifndef SAL_PATTERN_MAXSTEPS
#define SAL_PATTERN_MAXSTEPS 1000000    /* maximum steps for one library call (find/match/gsub, and each round of gmatch) */
#endif
#ifndef SAL_PATTERN_MAXDEPTH
#define SAL_PATTERN_MAXDEPTH 200        /* number of backtrack points open at the same time; 20 bytes each, kept on the C stack */
#endif
#define SAL_PATTERN_MAXCAPS 32          /* number of captures in one pattern (a 32-bit mask records which are still open, so it cannot be larger) */

#if defined(__GNUC__)
#define SAL_NORETURN __attribute__((noreturn))
#define SAL_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define SAL_NORETURN
#define SAL_PRINTF(a, b)
#endif

/* ---- Values ---- */
enum { V_NIL = 0, V_BOOL, V_INT, V_FLT, V_CFUNC, V_STR, V_TABLE, V_CLOSURE };   /* types >= V_STR are collectable objects */

typedef struct Obj Obj;

typedef struct Value {
    union {
        int64_t i;
        double n;
        Obj *o;
        sal_CFunction f;
        int b;
    } v;
    uint8_t t;
} Value;

#define setnil(p)       ((p)->t = V_NIL)
#define setbool(p, x)   ((p)->v.b = (x) ? 1 : 0, (p)->t = V_BOOL)
#define setint(p, x)    ((p)->v.i = (x), (p)->t = V_INT)
#define setflt(p, x)    ((p)->v.n = (x), (p)->t = V_FLT)
#define setobj(p, tag, x) ((p)->v.o = (Obj *)(x), (p)->t = (tag))
#define isnil(p)        ((p)->t == V_NIL)
#define isfalsy(p)      ((p)->t == V_NIL || ((p)->t == V_BOOL && !(p)->v.b))
#define isnum(p)        ((p)->t == V_INT || (p)->t == V_FLT)
#define strv(p)         ((Str *)(p)->v.o)
#define tblv(p)         ((Table *)(p)->v.o)
#define clv(p)          ((Closure *)(p)->v.o)

/* ---- Objects ---- */
enum { O_STR, O_TABLE, O_CLOSURE, O_PROTO, O_UPVAL };

struct Obj {
    Obj *next;      /* list of all objects */
    Obj *gray;      /* list of objects waiting to be scanned during collection */
    uint8_t type;
    uint8_t mark;
};

typedef struct Str {
    Obj h;
    uint32_t hash;
    uint32_t len;
    char s[];       /* always followed by a 0, but the content may contain 0 */
} Str;

typedef struct Node {
    Value key;      /* nil = empty slot */
    Value val;      /* key present and value is nil = deleted (the key stays, so deleting during traversal is safe) */
} Node;

typedef struct Table {
    Obj h;
    Value *arr;         /* keys 1..alen are stored in arr[0..alen-1] */
    uint32_t asize;     /* capacity of arr */
    uint32_t alen;
    Node *node;         /* other keys: open addressing, linear probing */
    uint32_t ncap;      /* 0 or a power of 2 */
    uint32_t nused;     /* number of used positions (including deleted ones) */
} Table;

typedef struct UpDesc {
    uint8_t instack;    /* 1 = local variable of the enclosing function; 0 = upvalue of the enclosing function */
    uint8_t idx;
} UpDesc;

typedef struct Proto {
    Obj h;
    uint32_t *code;
    uint16_t *lines;    /* line number of each instruction */
    int ncode, capcode, caplines;
    Value *k;
    int nk, capk;
    struct Proto **p;
    int np, capp;
    UpDesc *up;
    int nup;
    uint8_t nparams;
    uint8_t is_vararg;
    Str *source;
    int linedefined;
} Proto;

typedef struct Upval {
    Obj h;
    Value *loc;         /* open: points to the slot on the stack; closed: points to closed */
    Value closed;
    struct Upval *next_open;
} Upval;

typedef struct Closure {
    Obj h;
    Proto *p;
    int nup;
    Upval *up[];
} Closure;

/* ---- Runtime state ---- */
#define FRAME_FRESH 1   /* entered from C: when this frame returns, execute returns too */
#define FRAME_PCALL 2   /* is the callee of a pcall */

typedef struct Frame {
    Closure *cl;
    const uint32_t *ip;
    Value *base;        /* local variable number 0 */
    Value *func;        /* slot of the function; the return values are placed starting here */
    int nresults;       /* how many results the caller wants; -1 = all */
    int nvarargs;       /* number of extra arguments, kept below base */
    int flags;
} Frame;

typedef struct Handler {    /* a pcall that has not finished yet */
    int nframes;
    int ccalls;
    int nresults;
    ptrdiff_t func;         /* slot of the pcall (relative to the stack bottom) */
} Handler;

struct sal_jmp {
    jmp_buf b;
    struct sal_jmp *prev;
};

typedef struct Lex Lex;

struct sal_State {
    sal_Alloc alloc;
    void *alloc_ud;
    size_t bytes, mem_limit, gc_threshold;
    Obj *objs, *gray;

    Value *stack, *sp, *stack_last;
    int stack_size;
    Value *cbase;               /* first argument of the current native function */
    Frame *frames;
    int nframes, max_frames;
    Handler *handlers;
    int nhandlers, max_handlers;
    Upval *open;                /* open upvalues, ordered by slot address from high to low */

    Table *globals;
    Table *strlib;              /* table of the string library: s:method() looks here */
    Str *memerr;                /* message "not enough memory", built in advance */

    struct sal_jmp *jmp;
    Value errval;
    int fatal;                  /* the error being thrown now cannot be caught by pcall */
    int reg_failed;             /* a sal_register call outside a protected call had not enough memory */
    int nmulti;                 /* number of values actually pushed by the last "all results" call or ... */
    int ccalls;
    Lex *lex;                   /* lexer state during compilation (must be freed on error) */

    int32_t countdown, slice, forced_left;
    int forced;
    int64_t used, budget;
    int gc_pending, gc_stress;
    sal_Hook hook;
    void *hook_ud;
    sal_Writer write;
    void *write_ud;
    void *host_ud;          /* the host's own pointer (sal_setuserdata); the interpreter does not touch it */
    uint64_t rng;
};

/* ---- Bytecode ----
 * Stack-based virtual machine; local variables are stack slots. An instruction has 32 bits: the low 8 bits are the opcode, the rest are operands.
 *   AX: 24 bits unsigned; SAX: 24 bits signed (jumps, relative to the next instruction); A/B: 8 bits + 16 bits.
 */
enum {
    OP_NIL,         /* AX=n        push n nils */
    OP_TRUE, OP_FALSE,
    OP_PUSHINT,     /* SAX */
    OP_PUSHK,       /* AX=constant */
    OP_POP,         /* AX=n */
    OP_GETLOCAL, OP_SETLOCAL,       /* AX=slot */
    OP_GETUPVAL, OP_SETUPVAL,
    OP_GETGLOBAL, OP_SETGLOBAL,     /* AX=constant (name) */
    OP_GETTABLE,    /* t k → v */
    OP_SETTABLE,    /* t k v → */
    OP_SETTABLEX,   /* AX=d        t k [d slots] v → t k [d slots]      used for multiple assignment */
    OP_GETFIELD,    /* AX=constant     t → v */
    OP_SETFIELD,    /* AX=constant     t v → */
    OP_SELF,        /* AX=constant     o → o[k] o */
    OP_NEWTABLE,
    OP_INITFIELD,   /* AX=constant     t v → t */
    OP_INITINDEX,   /* t k v → t */
    OP_SETLIST,     /* A=n B=start index   t v1..vn → t */
    OP_SETLISTM,    /* same as above, n plus nmulti */
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_MOD, OP_POW,
    OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR,
    OP_CONCAT,
    OP_UNM, OP_NOT, OP_LEN, OP_BNOT,
    OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE,
    OP_JMP,         /* SAX */
    OP_JMPF,        /* SAX         pop; jump if false */
    OP_JMPT,
    OP_AND,         /* SAX         top is false: keep it and jump; otherwise pop */
    OP_OR,
    OP_CALL,        /* A=number of arguments B=(number of wanted results+1; 0=all) | 0x8000 (number of arguments plus nmulti) */
    OP_RETURN,      /* A=n B=1 means plus nmulti */
    OP_VARARG,      /* B=number wanted+1; 0=all */
    OP_CLOSURE,     /* AX=child function */
    OP_CLOSE,       /* AX=slot       close the upvalues >= slot, cut the stack to this slot */
    OP_FORPREP,     /* SAX         check and convert start/limit/step; jump if the loop does not run; otherwise push the loop variable */
    OP_FORLOOP,     /* SAX         step forward; if the loop continues, push the loop variable and jump back */
    OP_TFORLOOP     /* A=number of variables  first is nil: pop, run next instruction (exit); else update control variable, skip next instruction */
};

#define MK_AX(op, ax)   ((uint32_t)(op) | ((uint32_t)(ax) << 8))
#define MK_AB(op, a, b) ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(b) << 16))
#define GET_OP(i)   ((int)((i) & 0xff))
#define GET_AX(i)   ((i) >> 8)
#define GET_SAX(i)  ((int32_t)(i) >> 8)
#define GET_A(i)    (((i) >> 8) & 0xff)
#define GET_B(i)    ((i) >> 16)
#define MAX_AX      0xffffff
#define MAX_SAX     0x7fffff

/* ---- Internal functions ---- */
extern const Value salx_nil;

/* sal_core.c */
void *salx_realloc(sal_State *S, void *p, size_t os, size_t ns);
/* The bytes of n elements of `size` bytes each. Reports "not enough memory" if the number does not fit in a size_t
 * (on a 32-bit chip, a product can go around to a small number). */
size_t salx_arraybytes(sal_State *S, size_t n, size_t size);
SAL_NORETURN void salx_throw(sal_State *S);
SAL_NORETURN void salx_memerror(sal_State *S);
SAL_NORETURN void salx_fatal(sal_State *S, const char *msg);
SAL_NORETURN void salx_error(sal_State *S, const char *fmt, ...) SAL_PRINTF(2, 3);
void salx_where(sal_State *S, int level, char *buf, size_t n);
const char *salx_typename(const Value *v);

uint32_t salx_strhash(const char *s, size_t len);
Str *salx_newstr(sal_State *S, const char *s, size_t len);
Str *salx_newrawstr(sal_State *S, size_t len);      /* content and hash are both not filled in */
int salx_streq(const Str *a, const Str *b);

Table *salx_newtable(sal_State *S);
const Value *salx_tget(Table *t, const Value *key);
const Value *salx_tgeti(Table *t, int64_t i);
Str *salx_tfindstr(Table *t, const char *s, size_t len, uint32_t hash);
void salx_tset(sal_State *S, Table *t, const Value *key, const Value *val);
void salx_tseti(sal_State *S, Table *t, int64_t i, const Value *val);
int salx_tnext(Table *t, Value *key, Value *val);   /* 1 = found; 0 = finished; -1 = invalid key */

Proto *salx_newproto(sal_State *S);
Closure *salx_newclosure(sal_State *S, Proto *p, int nup);
Upval *salx_newupval(sal_State *S, Value *loc);

void salx_forcetick(sal_State *S);

int salx_flt2int(double d, int64_t *out);
int salx_toint(const Value *v, int64_t *out);
int salx_tonum(const Value *v, double *out);
int salx_str2num(const char *s, size_t len, Value *out);
int salx_num2str(const Value *v, char *buf);        /* buf has at least 48 bytes; returns the length */

/* Growable string buffer: the content lives in a Str managed by the collector. The Str takes one stack slot, so no leak if an error jumps away */
typedef struct Buf {
    sal_State *S;
    Value *slot;
    size_t len, cap;
} Buf;
void salx_bufinit(sal_State *S, Buf *b);            /* push one slot */
char *salx_bufreserve(Buf *b, size_t n);
void salx_bufadd(Buf *b, const char *s, size_t n);
void salx_bufaddc(Buf *b, int c);
void salx_buffinish(Buf *b);                        /* that slot becomes the final string */

/* sal_compile.c */
Proto *salx_compile(sal_State *S, const char *src, size_t len, const char *name);
void salx_compile_cleanup(sal_State *S);

/* sal_vm.c */
int salx_precall(sal_State *S, Value *f, int nargs, int nresults, int flags);
void salx_execute(sal_State *S);
void salx_tick(sal_State *S);
void salx_closeupvals(sal_State *S, Value *level);
int salx_equal(const Value *a, const Value *b);
int salx_lessthan(sal_State *S, const Value *a, const Value *b);
int salx_lessequal(sal_State *S, const Value *a, const Value *b);
void salx_arith(sal_State *S, int op, const Value *a, const Value *b, Value *res);
void salx_concat(sal_State *S, const Value *a, const Value *b, Value *res);
void salx_index(sal_State *S, const Value *o, const Value *key, Value *res);
Str *salx_tostr(sal_State *S, const Value *v);
const char *salx_totext(const Value *v, char *buf, size_t *len);

/* sal_lib.c */
void salx_openlibs(sal_State *S);
int salx_pcall_marker(sal_State *S, int nargs);     /* value of the global pcall; the VM recognizes it and handles it inline */

#endif
