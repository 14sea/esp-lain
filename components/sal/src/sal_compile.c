/* sal compiler: lexer + recursive descent parser, generates bytecode directly in one pass */
#include "sal_int.h"
#include <stdio.h>

/* ================= Lexer ================= */

enum {
    TK_AND = 257, TK_BREAK, TK_DO, TK_ELSE, TK_ELSEIF, TK_END, TK_FALSE, TK_FOR, TK_FUNCTION, TK_GOTO, TK_IF,
    TK_IN, TK_LOCAL, TK_NIL, TK_NOT, TK_OR, TK_REPEAT, TK_RETURN, TK_THEN, TK_TRUE, TK_UNTIL, TK_WHILE,
    TK_IDIV, TK_CONCAT, TK_DOTS, TK_EQ, TK_GE, TK_LE, TK_NE, TK_SHL, TK_SHR, TK_DBCOLON,
    TK_EOS, TK_FLT, TK_INT, TK_NAME, TK_STRING
};

static const char *const toknames[] = {
    "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if",
    "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while",
    "//", "..", "...", "==", ">=", "<=", "~=", "<<", ">>", "::",
    "<eof>", "<number>", "<integer>", "<name>", "<string>"
};
#define NUM_KEYWORDS (TK_WHILE - TK_AND + 1)

typedef struct Token {
    int type;
    int line;
    Value v;        /* value of a number, or the Str of a name/string */
} Token;

struct FuncState;

struct Lex {
    sal_State *S;
    const char *p, *end;
    int line;           /* line being read */
    int lastline;       /* line of the last consumed token (used to record line numbers for instructions) */
    Token t, ahead;
    int has_ahead;
    char *buf;
    size_t buflen, bufcap;
    Str *source;
    Table *strtab;      /* names and strings seen in this compilation: the same content makes only one Str, so later we can compare pointers */
    struct FuncState *fs;
    int nest;
};

static SAL_NORETURN void comp_error(Lex *L, const char *fmt, ...) SAL_PRINTF(2, 3);
static SAL_NORETURN void comp_error(Lex *L, const char *fmt, ...)
{
    char msg[360];
    int n;
    va_list ap;
    n = snprintf(msg, 100, "%.60s:%d: ", L->source ? L->source->s : "?", L->line);
    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof msg - (size_t)n, fmt, ap);
    va_end(ap);
    setobj(&L->S->errval, V_STR, salx_newstr(L->S, msg, strlen(msg)));
    salx_throw(L->S);
}

static void tok2str(int type, const Token *t, char *buf, size_t n)
{
    if (t && (type == TK_NAME || type == TK_STRING)) {
        snprintf(buf, n, "'%.40s'", strv(&t->v)->s);
    } else if (t && (type == TK_INT || type == TK_FLT)) {
        char nb[48];
        salx_num2str(&t->v, nb);
        snprintf(buf, n, "'%s'", nb);
    } else if (type == TK_EOS) {
        snprintf(buf, n, "<eof>");
    } else if (type >= TK_AND) {
        snprintf(buf, n, "'%s'", toknames[type - TK_AND]);
    } else if (type >= 32 && type < 127) {
        snprintf(buf, n, "'%c'", type);
    } else {
        snprintf(buf, n, "'<\\%d>'", type);
    }
}

static SAL_NORETURN void syntax_error(Lex *L, const char *msg)
{
    char tb[64];
    tok2str(L->t.type, &L->t, tb, sizeof tb);
    comp_error(L, "%s near %s", msg, tb);
}

static void save(Lex *L, int c)
{
    if (L->buflen + 1 > L->bufcap) {
        size_t nc = L->bufcap ? salx_arraybytes(L->S, L->bufcap, 2) : 64;
        L->buf = salx_realloc(L->S, L->buf, L->bufcap, nc);
        L->bufcap = nc;
    }
    L->buf[L->buflen++] = (char)c;
}

static Str *lexstr(Lex *L, const char *s, size_t len)
{
    uint32_t h = salx_strhash(s, len);
    Str *str = salx_tfindstr(L->strtab, s, len, h);
    if (!str) {
        Value k, v;
        str = salx_newstr(L->S, s, len);
        setobj(&k, V_STR, str);
        setbool(&v, 1);
        salx_tset(L->S, L->strtab, &k, &v);
    }
    return str;
}

static int isalpha_(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int isdigit_(int c) { return c >= '0' && c <= '9'; }
static int isxdigit_(int c) { return isdigit_(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int hexdigit(int c) { return isdigit_(c) ? c - '0' : (c | 32) - 'a' + 10; }

#define CUR(L) ((L)->p < (L)->end ? (unsigned char)*(L)->p : -1)
#define AT(L, n) ((L)->p + (n) < (L)->end ? (unsigned char)(L)->p[n] : -1)

/* At '[': returns the level of the long bracket ([[ is 0, [=[ is 1...); returns -1 if it is not a long bracket; -2 if [= is not followed by [ */
static int long_level(Lex *L)
{
    int n = 0;
    while (AT(L, 1 + n) == '=')
        n++;
    if (AT(L, 1 + n) == '[')
        return n;
    return n == 0 ? -1 : -2;
}

/* Read the content of a long string or long comment; tok == NULL means a comment, which is not stored */
static void read_long(Lex *L, Token *tok, int level)
{
    int startline = L->line;
    L->p += level + 2;
    L->buflen = 0;
    if (CUR(L) == '\r')
        L->p++;
    if (CUR(L) == '\n') {
        L->line++;
        L->p++;
    }
    for (;;) {
        int c = CUR(L);
        if (c < 0) {
            L->line = startline;
            comp_error(L, "unfinished long %s", tok ? "string" : "comment");
        }
        if (c == ']') {
            int n = 0;
            while (AT(L, 1 + n) == '=')
                n++;
            if (n == level && AT(L, 1 + n) == ']') {
                L->p += level + 2;
                break;
            }
        }
        if (c == '\n')
            L->line++;
        if (tok)
            save(L, c);
        L->p++;
    }
    if (tok)
        setobj(&tok->v, V_STR, lexstr(L, L->buf, L->buflen));
}

static void utf8_save(Lex *L, unsigned long cp)
{
    if (cp < 0x80) {
        save(L, (int)cp);
    } else if (cp < 0x800) {
        save(L, (int)(0xC0 | (cp >> 6)));
        save(L, (int)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        save(L, (int)(0xE0 | (cp >> 12)));
        save(L, (int)(0x80 | ((cp >> 6) & 0x3F)));
        save(L, (int)(0x80 | (cp & 0x3F)));
    } else {
        save(L, (int)(0xF0 | (cp >> 18)));
        save(L, (int)(0x80 | ((cp >> 12) & 0x3F)));
        save(L, (int)(0x80 | ((cp >> 6) & 0x3F)));
        save(L, (int)(0x80 | (cp & 0x3F)));
    }
}

static void read_string(Lex *L, Token *tok)
{
    int q = CUR(L);
    L->p++;
    L->buflen = 0;
    for (;;) {
        int c = CUR(L);
        if (c < 0 || c == '\n' || c == '\r')
            comp_error(L, "unfinished string");
        L->p++;
        if (c == q)
            break;
        if (c != '\\') {
            save(L, c);
            continue;
        }
        c = CUR(L);
        if (c < 0)
            comp_error(L, "unfinished string");
        L->p++;
        switch (c) {
        case 'a': save(L, '\a'); break;
        case 'b': save(L, '\b'); break;
        case 'f': save(L, '\f'); break;
        case 'n': save(L, '\n'); break;
        case 'r': save(L, '\r'); break;
        case 't': save(L, '\t'); break;
        case 'v': save(L, '\v'); break;
        case '\\': case '"': case '\'': save(L, c); break;
        case '\n': L->line++; save(L, '\n'); break;
        case '\r':
            if (CUR(L) == '\n')
                L->p++;
            L->line++;
            save(L, '\n');
            break;
        case 'x': {
            int h1 = CUR(L), h2 = AT(L, 1);
            if (!isxdigit_(h1) || !isxdigit_(h2))
                comp_error(L, "hexadecimal digit expected in string");
            save(L, hexdigit(h1) * 16 + hexdigit(h2));
            L->p += 2;
            break;
        }
        case 'z':
            while (CUR(L) == ' ' || CUR(L) == '\t' || CUR(L) == '\n' || CUR(L) == '\r') {
                if (CUR(L) == '\n')
                    L->line++;
                L->p++;
            }
            break;
        case 'u': {
            unsigned long cp = 0;
            int nd = 0;
            if (CUR(L) != '{')
                comp_error(L, "missing '{' in \\u{xxxx}");
            L->p++;
            while (isxdigit_(CUR(L))) {
                cp = cp * 16 + (unsigned)hexdigit(CUR(L));
                if (cp > 0x10FFFF)
                    comp_error(L, "UTF-8 value too large");
                L->p++;
                nd++;
            }
            if (nd == 0 || CUR(L) != '}')
                comp_error(L, "malformed \\u{xxxx}");
            L->p++;
            utf8_save(L, cp);
            break;
        }
        default:
            if (isdigit_(c)) {
                int v = c - '0', n = 1;
                while (n < 3 && isdigit_(CUR(L))) {
                    v = v * 10 + (CUR(L) - '0');
                    L->p++;
                    n++;
                }
                if (v > 255)
                    comp_error(L, "decimal escape too large");
                save(L, v);
            } else {
                comp_error(L, "invalid escape sequence '\\%c'", c);
            }
        }
    }
    setobj(&tok->v, V_STR, lexstr(L, L->buf, L->buflen));
}

static int read_number(Lex *L, Token *tok)
{
    const char *start = L->p;
    int exp1 = 'e', exp2 = 'E';
    if (CUR(L) == '0' && (AT(L, 1) == 'x' || AT(L, 1) == 'X')) {
        exp1 = 'p';
        exp2 = 'P';
        L->p += 2;
    }
    for (;;) {
        int c = CUR(L);
        if (c == exp1 || c == exp2) {
            L->p++;
            if (CUR(L) == '+' || CUR(L) == '-')
                L->p++;
        } else if (isxdigit_(c) || c == '.') {
            L->p++;
        } else {
            break;
        }
    }
    if (isalpha_(CUR(L)) || !salx_str2num(start, (size_t)(L->p - start), &tok->v))
        comp_error(L, "malformed number near '%.*s'", (int)(L->p - start > 40 ? 40 : L->p - start), start);
    return tok->v.t == V_INT ? TK_INT : TK_FLT;
}

static int lex(Lex *L, Token *tok)
{
    for (;;) {
        int c = CUR(L);
        switch (c) {
        case -1:
            return TK_EOS;
        case '\n':
            L->line++;
            L->p++;
            continue;
        case ' ': case '\t': case '\r': case '\f': case '\v':
            L->p++;
            continue;
        case '-':
            if (AT(L, 1) != '-') {
                L->p++;
                return '-';
            }
            L->p += 2;
            if (CUR(L) == '[') {
                int lvl = long_level(L);
                if (lvl >= 0) {
                    read_long(L, NULL, lvl);
                    continue;
                }
            }
            while (CUR(L) >= 0 && CUR(L) != '\n')
                L->p++;
            continue;
        case '[': {
            int lvl = long_level(L);
            if (lvl >= 0) {
                read_long(L, tok, lvl);
                return TK_STRING;
            }
            if (lvl == -2)
                comp_error(L, "invalid long string delimiter");
            L->p++;
            return '[';
        }
        case '=':
            L->p++;
            if (CUR(L) == '=') { L->p++; return TK_EQ; }
            return '=';
        case '<':
            L->p++;
            if (CUR(L) == '=') { L->p++; return TK_LE; }
            if (CUR(L) == '<') { L->p++; return TK_SHL; }
            return '<';
        case '>':
            L->p++;
            if (CUR(L) == '=') { L->p++; return TK_GE; }
            if (CUR(L) == '>') { L->p++; return TK_SHR; }
            return '>';
        case '/':
            L->p++;
            if (CUR(L) == '/') { L->p++; return TK_IDIV; }
            return '/';
        case '~':
            L->p++;
            if (CUR(L) == '=') { L->p++; return TK_NE; }
            return '~';
        case ':':
            L->p++;
            if (CUR(L) == ':') { L->p++; return TK_DBCOLON; }
            return ':';
        case '"': case '\'':
            read_string(L, tok);
            return TK_STRING;
        case '.':
            if (AT(L, 1) == '.') {
                if (AT(L, 2) == '.') { L->p += 3; return TK_DOTS; }
                L->p += 2;
                return TK_CONCAT;
            }
            if (isdigit_(AT(L, 1)))
                return read_number(L, tok);
            L->p++;
            return '.';
        default:
            if (isdigit_(c))
                return read_number(L, tok);
            if (isalpha_(c)) {
                const char *start = L->p;
                size_t len;
                int i;
                while (isalpha_(CUR(L)) || isdigit_(CUR(L)))
                    L->p++;
                len = (size_t)(L->p - start);
                for (i = 0; i < NUM_KEYWORDS; i++)
                    if (strlen(toknames[i]) == len && memcmp(toknames[i], start, len) == 0)
                        return TK_AND + i;
                setobj(&tok->v, V_STR, lexstr(L, start, len));
                return TK_NAME;
            }
            L->p++;
            return c;
        }
    }
}

static void next(Lex *L)
{
    L->lastline = L->t.line;
    if (L->has_ahead) {
        L->t = L->ahead;
        L->has_ahead = 0;
    } else {
        L->t.type = lex(L, &L->t);
        L->t.line = L->line;
    }
}

static int peek(Lex *L)
{
    if (!L->has_ahead) {
        L->ahead.type = lex(L, &L->ahead);
        L->ahead.line = L->line;
        L->has_ahead = 1;
    }
    return L->ahead.type;
}

/* ================= Parser state ================= */

typedef struct Block {
    struct Block *prev;
    int nactvar;        /* number of active local variables when this block was entered */
    int isloop;
    int breaklist;      /* break jumps whose target is not set yet, linked as a chain; -1 = none */
} Block;

typedef struct FuncState {
    struct FuncState *prev;
    Lex *L;
    Proto *p;
    Block *bl;
    int nactvar;                        /* number of active local variables = stack depth between statements */
    int nlocals;                        /* number declared (in local a = a, the a on the right side is not active yet while it is evaluated) */
    Str *locals[SAL_MAX_LOCALS];
    int nup;
    Str *upname[SAL_MAX_UPVALS];
    UpDesc up[SAL_MAX_UPVALS];
} FuncState;

/* State of an expression in mid-parse: what can wait gets no load instruction yet, so assignment targets and multiple results are easy to handle */
enum { E_VOID, E_VALUE, E_LOCAL, E_UPVAL, E_GLOBAL, E_INDEXED, E_FIELD, E_CALL, E_VARARG };
typedef struct ExpDesc {
    int k;
    int info;       /* slot number, constant number, or instruction position */
} ExpDesc;

static void enter_nest(Lex *L)
{
    if (++L->nest > SAL_MAX_NEST)
        comp_error(L, "chunk has too many nesting levels");
}
#define leave_nest(L) ((L)->nest--)

static int testnext(Lex *L, int type)
{
    if (L->t.type == type) {
        next(L);
        return 1;
    }
    return 0;
}

static void checknext(Lex *L, int type)
{
    if (L->t.type != type) {
        char tb[32], msg[64];
        tok2str(type, NULL, tb, sizeof tb);
        snprintf(msg, sizeof msg, "%s expected", tb);
        syntax_error(L, msg);
    }
    next(L);
}

static void check_match(Lex *L, int what, int who, int line)
{
    if (L->t.type != what) {
        char a[32], b[32], msg[120];
        tok2str(what, NULL, a, sizeof a);
        tok2str(who, NULL, b, sizeof b);
        if (line == L->line)
            snprintf(msg, sizeof msg, "%s expected", a);
        else
            snprintf(msg, sizeof msg, "%s expected (to close %s at line %d)", a, b, line);
        syntax_error(L, msg);
    }
    next(L);
}

static Str *checkname(Lex *L)
{
    Str *s;
    if (L->t.type != TK_NAME)
        syntax_error(L, "<name> expected");
    s = strv(&L->t.v);
    next(L);
    return s;
}

/* ---- Generate instructions ---- */

static int emit(FuncState *fs, uint32_t ins)
{
    Proto *p = fs->p;
    sal_State *S = fs->L->S;
    int line = fs->L->lastline;
    if (p->ncode == p->capcode) {
        int nc = p->capcode ? p->capcode * 2 : 32;
        p->code = salx_realloc(S, p->code, (size_t)p->capcode * sizeof(uint32_t), salx_arraybytes(S, (size_t)nc, sizeof(uint32_t)));
        p->capcode = nc;
    }
    if (p->ncode == p->caplines) {
        int nc = p->caplines ? p->caplines * 2 : 32;
        p->lines = salx_realloc(S, p->lines, (size_t)p->caplines * sizeof(uint16_t), salx_arraybytes(S, (size_t)nc, sizeof(uint16_t)));
        p->caplines = nc;
    }
    p->code[p->ncode] = ins;
    p->lines[p->ncode] = (uint16_t)(line > 0xffff ? 0xffff : line);
    return p->ncode++;
}

static void emit_ax(FuncState *fs, int op, int ax)
{
    if (ax < 0 || ax > MAX_AX)
        comp_error(fs->L, "function or expression too complex");
    emit(fs, MK_AX(op, ax));
}

static int emit_jump(FuncState *fs, int op)
{
    return emit(fs, MK_AX(op, 0));
}

static void patch_jump(FuncState *fs, int pc, int target)
{
    int off = target - (pc + 1);
    if (off > MAX_SAX || off < -MAX_SAX)
        comp_error(fs->L, "control structure too long");
    fs->p->code[pc] = (fs->p->code[pc] & 0xff) | ((uint32_t)off << 8);
}

#define patch_here(fs, pc) patch_jump(fs, pc, (fs)->p->ncode)

static void emit_loop(FuncState *fs, int op, int target)
{
    int pc = emit(fs, MK_AX(op, 0));
    patch_jump(fs, pc, target);
}

/* Jumps whose target is not known yet are linked as a chain: the operand temporarily holds "position of the previous one + 1" */
static void chain_jump(FuncState *fs, int *list, int pc)
{
    fs->p->code[pc] = (fs->p->code[pc] & 0xff) | ((uint32_t)(*list + 1) << 8);
    *list = pc;
}

static void patch_chain(FuncState *fs, int list)
{
    while (list >= 0) {
        int prev = (int)GET_AX(fs->p->code[list]) - 1;
        patch_here(fs, list);
        list = prev;
    }
}

#define KDEDUP 256

static int addk(FuncState *fs, const Value *v)
{
    Proto *p = fs->p;
    int i;
    /* Look for an equal constant only in the newest KDEDUP ones. A search through all of them makes the compile time
     * of N different constants grow with N * N, and no limit of a script stops the compiler (it runs inside one
     * instruction of load). A constant that comes again after many others gets a second slot: this costs 16 bytes. */
    for (i = p->nk > KDEDUP ? p->nk - KDEDUP : 0; i < p->nk; i++) {
        const Value *k = &p->k[i];
        if (k->t != v->t)
            continue;
        if (v->t == V_STR ? k->v.o == v->v.o : memcmp(&k->v.i, &v->v.i, 8) == 0)
            return i;
    }
    if (p->nk == p->capk) {
        int nc = p->capk ? p->capk * 2 : 8;
        p->k = salx_realloc(fs->L->S, p->k, (size_t)p->capk * sizeof(Value), salx_arraybytes(fs->L->S, (size_t)nc, sizeof(Value)));
        p->capk = nc;
    }
    if (p->nk >= MAX_AX)
        comp_error(fs->L, "too many constants");
    p->k[p->nk] = *v;
    return p->nk++;
}

static int strk(FuncState *fs, Str *s)
{
    Value v;
    setobj(&v, V_STR, s);
    return addk(fs, &v);
}

/* ---- Functions and blocks ---- */

static FuncState *open_func(Lex *L)
{
    sal_State *S = L->S;
    FuncState *fs = salx_realloc(S, NULL, 0, sizeof(FuncState));
    fs->prev = L->fs;
    fs->L = L;
    fs->p = NULL;
    fs->bl = NULL;
    fs->nactvar = fs->nlocals = fs->nup = 0;
    L->fs = fs;
    fs->p = salx_newproto(S);
    fs->p->source = L->source;
    return fs;
}

static Proto *close_func(Lex *L)
{
    sal_State *S = L->S;
    FuncState *fs = L->fs;
    Proto *p = fs->p;
    emit(fs, MK_AB(OP_RETURN, 0, 0));
    if (fs->nup) {
        p->up = salx_realloc(S, NULL, 0, (size_t)fs->nup * sizeof(UpDesc));
        memcpy(p->up, fs->up, (size_t)fs->nup * sizeof(UpDesc));
        p->nup = fs->nup;
    }
    L->fs = fs->prev;
    salx_realloc(S, fs, sizeof(FuncState), 0);
    return p;
}

static void new_local(FuncState *fs, Str *name)
{
    if (fs->nlocals >= SAL_MAX_LOCALS)
        comp_error(fs->L, "too many local variables in function");
    fs->locals[fs->nlocals++] = name;
}

#define activate(fs, n) ((fs)->nactvar += (n))

static void enter_block(FuncState *fs, Block *bl, int isloop)
{
    bl->prev = fs->bl;
    bl->nactvar = fs->nactvar;
    bl->isloop = isloop;
    bl->breaklist = -1;
    fs->bl = bl;
}

static void leave_block(FuncState *fs)
{
    Block *bl = fs->bl;
    fs->bl = bl->prev;
    if (fs->nactvar > bl->nactvar)
        emit_ax(fs, OP_CLOSE, bl->nactvar);
    fs->nactvar = fs->nlocals = bl->nactvar;
    if (bl->isloop)
        patch_chain(fs, bl->breaklist);
}

/* ---- Variables ---- */

static int find_local(FuncState *fs, Str *name)
{
    int i;
    for (i = fs->nactvar - 1; i >= 0; i--)
        if (fs->locals[i] == name)
            return i;
    return -1;
}

static int find_upval(FuncState *fs, Str *name)
{
    int i, idx, instack;
    for (i = 0; i < fs->nup; i++)
        if (fs->upname[i] == name)
            return i;
    if (!fs->prev)
        return -1;
    idx = find_local(fs->prev, name);
    if (idx >= 0) {
        instack = 1;
    } else {
        idx = find_upval(fs->prev, name);
        if (idx < 0)
            return -1;
        instack = 0;
    }
    if (fs->nup >= SAL_MAX_UPVALS)
        comp_error(fs->L, "too many upvalues");
    fs->upname[fs->nup] = name;
    fs->up[fs->nup].instack = (uint8_t)instack;
    fs->up[fs->nup].idx = (uint8_t)idx;
    return fs->nup++;
}

static void singlevar(Lex *L, ExpDesc *e)
{
    FuncState *fs = L->fs;
    Str *name = checkname(L);
    int idx = find_local(fs, name);
    if (idx >= 0) {
        e->k = E_LOCAL;
        e->info = idx;
    } else if ((idx = find_upval(fs, name)) >= 0) {
        e->k = E_UPVAL;
        e->info = idx;
    } else {
        e->k = E_GLOBAL;
        e->info = strk(fs, name);
    }
}

/* ---- Expressions ---- */

static void expr(Lex *L, ExpDesc *e);
static void body(Lex *L, ExpDesc *e, int ismethod, int line);
static void statlist(Lex *L);

/* Make the value of the expression (exactly one) land on the top of the stack */
static void discharge(FuncState *fs, ExpDesc *e)
{
    switch (e->k) {
    case E_LOCAL: emit_ax(fs, OP_GETLOCAL, e->info); break;
    case E_UPVAL: emit_ax(fs, OP_GETUPVAL, e->info); break;
    case E_GLOBAL: emit_ax(fs, OP_GETGLOBAL, e->info); break;
    case E_INDEXED: emit(fs, MK_AX(OP_GETTABLE, 0)); break;
    case E_FIELD: emit_ax(fs, OP_GETFIELD, e->info); break;
    default: break;     /* E_CALL / E_VARARG take one value by default when generated */
    }
    e->k = E_VALUE;
}

/* Change the number of values wanted from a call or ...; -1 = all */
static void setreturns(FuncState *fs, ExpDesc *e, int n)
{
    uint32_t *ins = &fs->p->code[e->info];
    if (n > 250)
        comp_error(fs->L, "too many values");
    if (e->k == E_CALL)
        *ins = (*ins & 0x8000ffffu) | ((uint32_t)(n + 1) << 16);
    else
        *ins = MK_AB(OP_VARARG, 0, n + 1);
}

/* e1, e2, ... all except the last are already on the stack; the last stays in e untouched. Returns the count. */
static int explist(Lex *L, ExpDesc *e)
{
    int n = 1;
    expr(L, e);
    while (testnext(L, ',')) {
        discharge(L->fs, e);
        expr(L, e);
        n++;
    }
    return n;
}

static void flush_list(FuncState *fs, int *pending, int *stored)
{
    if (*pending) {
        if (*stored + *pending > 0xffff)
            comp_error(fs->L, "table constructor too long");
        emit(fs, MK_AB(OP_SETLIST, *pending, *stored + 1));
        *stored += *pending;
        *pending = 0;
    }
}

static void constructor(Lex *L, ExpDesc *e)
{
    FuncState *fs = L->fs;
    int line = L->line;
    int pending = 0;    /* positional items on the stack not yet stored in the table */
    int stored = 0;     /* positional items already stored */
    ExpDesc v;
    v.k = E_VOID;
    emit(fs, MK_AX(OP_NEWTABLE, 0));
    checknext(L, '{');
    while (L->t.type != '}') {
        if (v.k != E_VOID) {    /* something follows the previous positional item: it takes only one value */
            discharge(fs, &v);
            v.k = E_VOID;
            if (++pending == 50)
                flush_list(fs, &pending, &stored);
        }
        if (L->t.type == TK_NAME && peek(L) == '=') {
            int kidx;
            flush_list(fs, &pending, &stored);
            kidx = strk(fs, checkname(L));
            next(L);
            expr(L, e);
            discharge(fs, e);
            emit_ax(fs, OP_INITFIELD, kidx);
        } else if (L->t.type == '[') {
            flush_list(fs, &pending, &stored);
            next(L);
            expr(L, e);
            discharge(fs, e);
            checknext(L, ']');
            checknext(L, '=');
            expr(L, e);
            discharge(fs, e);
            emit(fs, MK_AX(OP_INITINDEX, 0));
        } else {
            expr(L, &v);
        }
        if (!testnext(L, ',') && !testnext(L, ';'))
            break;
    }
    check_match(L, '}', '{', line);
    if (v.k == E_CALL || v.k == E_VARARG) {     /* the last positional item is a call or ...: expand all values */
        if (stored + pending + 1 > 0xffff)
            comp_error(L, "table constructor too long");
        setreturns(fs, &v, -1);
        emit(fs, MK_AB(OP_SETLISTM, pending, stored + 1));
    } else {
        if (v.k != E_VOID) {
            discharge(fs, &v);
            pending++;
        }
        flush_list(fs, &pending, &stored);
    }
    e->k = E_VALUE;
}

/* Arguments of a call. The function (and self) is already on the stack; nargs is the number of arguments already there. */
static void funcargs(Lex *L, ExpDesc *e, int nargs)
{
    FuncState *fs = L->fs;
    int line = L->line, open = 0, pc;
    ExpDesc a;
    switch (L->t.type) {
    case '(':
        next(L);
        if (L->t.type != ')') {
            nargs += explist(L, &a);
            if (a.k == E_CALL || a.k == E_VARARG) {
                setreturns(fs, &a, -1);
                open = 1;
                nargs--;
            } else {
                discharge(fs, &a);
            }
        }
        check_match(L, ')', '(', line);
        break;
    case '{':
        constructor(L, &a);
        nargs++;
        break;
    case TK_STRING:
        emit_ax(fs, OP_PUSHK, strk(fs, strv(&L->t.v)));
        next(L);
        nargs++;
        break;
    default:
        syntax_error(L, "function arguments expected");
    }
    if (nargs > 250)
        comp_error(L, "too many arguments");
    pc = emit(fs, MK_AB(OP_CALL, nargs, 2 | (open ? 0x8000 : 0)));
    fs->p->lines[pc] = (uint16_t)(line > 0xffff ? 0xffff : line);
    e->k = E_CALL;
    e->info = pc;
}

static void suffixedexp(Lex *L, ExpDesc *e)
{
    FuncState *fs = L->fs;
    int line = L->line;
    /* first part: a name, or an expression in parentheses */
    if (L->t.type == TK_NAME) {
        singlevar(L, e);
    } else if (L->t.type == '(') {
        next(L);
        expr(L, e);
        check_match(L, ')', '(', line);
        discharge(fs, e);       /* with parentheses, only one value is taken */
    } else {
        syntax_error(L, "unexpected symbol");
    }
    for (;;) {
        switch (L->t.type) {
        case '.':
            discharge(fs, e);
            next(L);
            e->info = strk(fs, checkname(L));
            e->k = E_FIELD;
            break;
        case '[': {
            ExpDesc key;
            discharge(fs, e);
            next(L);
            expr(L, &key);
            discharge(fs, &key);
            checknext(L, ']');
            e->k = E_INDEXED;
            break;
        }
        case ':': {
            int kidx;
            discharge(fs, e);
            next(L);
            kidx = strk(fs, checkname(L));
            emit_ax(fs, OP_SELF, kidx);
            funcargs(L, e, 1);
            break;
        }
        case '(': case '{': case TK_STRING:
            discharge(fs, e);
            funcargs(L, e, 0);
            break;
        default:
            return;
        }
    }
}

static void simpleexp(Lex *L, ExpDesc *e)
{
    FuncState *fs = L->fs;
    switch (L->t.type) {
    case TK_INT:
        if (L->t.v.v.i >= -MAX_SAX && L->t.v.v.i <= MAX_SAX)
            emit(fs, MK_AX(OP_PUSHINT, (uint32_t)L->t.v.v.i & 0xffffff));
        else
            emit_ax(fs, OP_PUSHK, addk(fs, &L->t.v));
        break;
    case TK_FLT:
        emit_ax(fs, OP_PUSHK, addk(fs, &L->t.v));
        break;
    case TK_STRING:
        emit_ax(fs, OP_PUSHK, strk(fs, strv(&L->t.v)));
        break;
    case TK_NIL:
        emit(fs, MK_AX(OP_NIL, 1));
        break;
    case TK_TRUE:
        emit(fs, MK_AX(OP_TRUE, 0));
        break;
    case TK_FALSE:
        emit(fs, MK_AX(OP_FALSE, 0));
        break;
    case TK_DOTS:
        if (!fs->p->is_vararg)
            syntax_error(L, "cannot use '...' outside a vararg function");
        next(L);
        e->info = emit(fs, MK_AB(OP_VARARG, 0, 2));
        e->k = E_VARARG;
        return;
    case '{':
        constructor(L, e);
        return;
    case TK_FUNCTION: {
        int line = L->line;
        next(L);
        body(L, e, 0, line);
        return;
    }
    default:
        suffixedexp(L, e);
        return;
    }
    next(L);
    e->k = E_VALUE;
}

enum {
    B_ADD, B_SUB, B_MUL, B_DIV, B_IDIV, B_MOD, B_POW, B_BAND, B_BOR, B_BXOR, B_SHL, B_SHR, B_CONCAT,
    B_EQ, B_NE, B_LT, B_LE, B_GT, B_GE, B_AND, B_OR, B_NONE
};

static const struct {
    uint8_t left, right;    /* right-associative operators (only ^) have lower priority on the right. .. is right-associative in Lua too,
                             * here it is left-associative: same result without metamethods, and a long concatenation does not recurse deeply. */
} prio[] = {
    {10, 10}, {10, 10}, {11, 11}, {11, 11}, {11, 11}, {11, 11}, {14, 13}, {6, 6}, {4, 4}, {5, 5}, {7, 7}, {7, 7}, {9, 9},
    {3, 3}, {3, 3}, {3, 3}, {3, 3}, {3, 3}, {3, 3}, {2, 2}, {1, 1}
};
#define UNARY_PRIO 12

static const uint8_t binopcode[] = {
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_MOD, OP_POW, OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR, OP_CONCAT,
    OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE
};

static int getbinop(int t)
{
    switch (t) {
    case '+': return B_ADD;
    case '-': return B_SUB;
    case '*': return B_MUL;
    case '/': return B_DIV;
    case TK_IDIV: return B_IDIV;
    case '%': return B_MOD;
    case '^': return B_POW;
    case '&': return B_BAND;
    case '|': return B_BOR;
    case '~': return B_BXOR;
    case TK_SHL: return B_SHL;
    case TK_SHR: return B_SHR;
    case TK_CONCAT: return B_CONCAT;
    case TK_EQ: return B_EQ;
    case TK_NE: return B_NE;
    case '<': return B_LT;
    case TK_LE: return B_LE;
    case '>': return B_GT;
    case TK_GE: return B_GE;
    case TK_AND: return B_AND;
    case TK_OR: return B_OR;
    default: return B_NONE;
    }
}

static void emit_at(FuncState *fs, uint32_t ins, int line)
{
    int pc = emit(fs, ins);
    fs->p->lines[pc] = (uint16_t)(line > 0xffff ? 0xffff : line);
}

static void subexpr(Lex *L, ExpDesc *e, int limit)
{
    FuncState *fs = L->fs;
    int uop = -1, op;
    enter_nest(L);
    switch (L->t.type) {
    case TK_NOT: uop = OP_NOT; break;
    case '-': uop = OP_UNM; break;
    case '#': uop = OP_LEN; break;
    case '~': uop = OP_BNOT; break;
    default: break;
    }
    if (uop >= 0) {
        int line = L->line;
        next(L);
        subexpr(L, e, UNARY_PRIO);
        discharge(fs, e);
        emit_at(fs, MK_AX(uop, 0), line);
    } else {
        simpleexp(L, e);
    }
    op = getbinop(L->t.type);
    while (op != B_NONE && prio[op].left > limit) {
        ExpDesc e2;
        int line = L->line;
        next(L);
        discharge(fs, e);
        if (op == B_AND || op == B_OR) {
            int j = emit_jump(fs, op == B_AND ? OP_AND : OP_OR);
            subexpr(L, &e2, prio[op].right);
            discharge(fs, &e2);
            patch_here(fs, j);
        } else {
            subexpr(L, &e2, prio[op].right);
            discharge(fs, &e2);
            emit_at(fs, MK_AX(binopcode[op], 0), line);
        }
        op = getbinop(L->t.type);
    }
    leave_nest(L);
}

static void expr(Lex *L, ExpDesc *e)
{
    subexpr(L, e, 0);
}

/* ---- Statements ---- */

static int block_follow(int t)
{
    return t == TK_ELSE || t == TK_ELSEIF || t == TK_END || t == TK_EOS || t == TK_UNTIL;
}

static void block(Lex *L)
{
    Block bl;
    enter_block(L->fs, &bl, 0);
    statlist(L);
    leave_block(L->fs);
}

/* Store the value on the top of the stack into an assignment target */
static void store(FuncState *fs, ExpDesc *v)
{
    switch (v->k) {
    case E_LOCAL: emit_ax(fs, OP_SETLOCAL, v->info); break;
    case E_UPVAL: emit_ax(fs, OP_SETUPVAL, v->info); break;
    case E_GLOBAL: emit_ax(fs, OP_SETGLOBAL, v->info); break;
    case E_INDEXED: emit(fs, MK_AX(OP_SETTABLE, 0)); break;
    case E_FIELD: emit_ax(fs, OP_SETFIELD, v->info); break;
    default: comp_error(fs->L, "cannot assign to this expression");
    }
}

/* Adjust the nexps expressions on the right (the last one is in e and not yet on the stack) to exactly nvars values */
static void adjust_assign(FuncState *fs, int nvars, int nexps, ExpDesc *e)
{
    int extra = nvars - nexps;
    if (e->k == E_CALL || e->k == E_VARARG) {
        extra++;
        if (extra < 0)
            extra = 0;
        setreturns(fs, e, extra);
        e->k = E_VALUE;
        if (nexps - 1 > nvars)
            emit_ax(fs, OP_POP, nexps - 1 - nvars);
    } else {
        if (e->k != E_VOID)
            discharge(fs, e);
        if (extra > 0)
            emit_ax(fs, OP_NIL, extra);
        else if (extra < 0)
            emit_ax(fs, OP_POP, -extra);
    }
}

static void check_target(Lex *L, ExpDesc *e)
{
    if (e->k != E_LOCAL && e->k != E_UPVAL && e->k != E_GLOBAL && e->k != E_INDEXED && e->k != E_FIELD)
        syntax_error(L, "syntax error");
}

static void assignment(Lex *L, ExpDesc *first)
{
    FuncState *fs = L->fs;
    ExpDesc tg[SAL_MAX_ASSIGN], e;
    int n = 1, nexps, i, slots = 0;

    tg[0] = *first;
    check_target(L, &tg[0]);
    if (L->t.type == ',') {
        /* multiple targets: for a.b, push the key too, so every target is the two slots "table, key" */
        if (tg[0].k == E_FIELD) {
            emit_ax(fs, OP_PUSHK, tg[0].info);
            tg[0].k = E_INDEXED;
        }
        while (testnext(L, ',')) {
            if (n >= SAL_MAX_ASSIGN)
                comp_error(L, "too many variables in assignment");
            suffixedexp(L, &tg[n]);
            check_target(L, &tg[n]);
            if (tg[n].k == E_FIELD) {
                emit_ax(fs, OP_PUSHK, tg[n].info);
                tg[n].k = E_INDEXED;
            }
            n++;
        }
    }
    checknext(L, '=');
    nexps = explist(L, &e);
    adjust_assign(fs, n, nexps, &e);
    if (n == 1) {
        store(fs, &tg[0]);
        return;
    }
    /* Store from right to left. Stack: [table and key of each target...][v1 ... vn]; each store pops one value. */
    for (i = n - 1; i >= 0; i--) {
        if (tg[i].k == E_INDEXED) {
            emit_ax(fs, OP_SETTABLEX, i + slots);
            slots += 2;
        } else {
            store(fs, &tg[i]);
        }
    }
    if (slots)
        emit_ax(fs, OP_POP, slots);
}

static void exprstat(Lex *L)
{
    ExpDesc e;
    suffixedexp(L, &e);
    if (L->t.type == '=' || L->t.type == ',') {
        assignment(L, &e);
    } else {
        if (e.k != E_CALL)
            syntax_error(L, "syntax error");
        setreturns(L->fs, &e, 0);
    }
}

static void localstat(Lex *L)
{
    FuncState *fs = L->fs;
    ExpDesc e;
    int nvars = 0, nexps = 0;
    do {
        new_local(fs, checkname(L));
        if (L->t.type == '<')
            syntax_error(L, "attributes (<const>, <close>) are not supported");
        nvars++;
    } while (testnext(L, ','));
    e.k = E_VOID;
    if (testnext(L, '='))
        nexps = explist(L, &e);
    adjust_assign(fs, nvars, nexps, &e);
    activate(fs, nvars);
}

static void localfunc(Lex *L)
{
    FuncState *fs = L->fs;
    ExpDesc b;
    int line = L->line;
    new_local(fs, checkname(L));
    activate(fs, 1);            /* activate first, so the function body can call itself recursively */
    body(L, &b, 0, line);       /* the closure lands exactly in the slot of this variable */
}

static void funcstat(Lex *L)
{
    FuncState *fs = L->fs;
    ExpDesc v, b;
    int line = L->line, ismethod = 0;
    next(L);
    singlevar(L, &v);
    while (L->t.type == '.') {
        discharge(fs, &v);
        next(L);
        v.info = strk(fs, checkname(L));
        v.k = E_FIELD;
    }
    if (L->t.type == ':') {
        discharge(fs, &v);
        next(L);
        v.info = strk(fs, checkname(L));
        v.k = E_FIELD;
        ismethod = 1;
    }
    body(L, &b, ismethod, line);
    store(fs, &v);
}

static void body(Lex *L, ExpDesc *e, int ismethod, int line)
{
    FuncState *fs = open_func(L), *parent;
    Proto *p;
    int idx;
    fs->p->linedefined = line;
    checknext(L, '(');
    if (ismethod) {
        new_local(fs, lexstr(L, "self", 4));
        activate(fs, 1);
    }
    if (L->t.type != ')') {
        do {
            if (L->t.type == TK_DOTS) {
                next(L);
                fs->p->is_vararg = 1;
                break;
            }
            new_local(fs, checkname(L));
            activate(fs, 1);
        } while (testnext(L, ','));
    }
    fs->p->nparams = (uint8_t)fs->nactvar;
    checknext(L, ')');
    statlist(L);
    check_match(L, TK_END, TK_FUNCTION, line);
    p = close_func(L);

    parent = L->fs;
    if (parent->p->np == parent->p->capp) {
        int nc = parent->p->capp ? parent->p->capp * 2 : 4;
        parent->p->p = salx_realloc(L->S, parent->p->p, (size_t)parent->p->capp * sizeof(Proto *), salx_arraybytes(L->S, (size_t)nc, sizeof(Proto *)));
        parent->p->capp = nc;
    }
    idx = parent->p->np;
    parent->p->p[parent->p->np++] = p;
    emit_ax(parent, OP_CLOSURE, idx);
    e->k = E_VALUE;
}

static void retstat(Lex *L)
{
    FuncState *fs = L->fs;
    ExpDesc e;
    int n = 0, open = 0;
    next(L);
    if (!block_follow(L->t.type) && L->t.type != ';') {
        n = explist(L, &e);
        if (e.k == E_CALL || e.k == E_VARARG) {
            setreturns(fs, &e, -1);
            open = 1;
            n--;
        } else {
            discharge(fs, &e);
        }
    }
    if (n > 250)
        comp_error(L, "too many return values");
    emit(fs, MK_AB(OP_RETURN, n, open));
    testnext(L, ';');
}

static void breakstat(Lex *L)
{
    FuncState *fs = L->fs;
    Block *bl = fs->bl;
    next(L);
    while (bl && !bl->isloop)
        bl = bl->prev;
    if (!bl)
        comp_error(L, "break outside a loop");
    emit_ax(fs, OP_CLOSE, bl->nactvar);     /* cut the stack back to the depth outside the loop */
    chain_jump(fs, &bl->breaklist, emit_jump(fs, OP_JMP));
}

static void ifstat(Lex *L)
{
    FuncState *fs = L->fs;
    int line = L->line, escapes = -1;
    for (;;) {      /* if or elseif */
        ExpDesc c;
        int jf;
        next(L);
        expr(L, &c);
        discharge(fs, &c);
        checknext(L, TK_THEN);
        jf = emit_jump(fs, OP_JMPF);
        block(L);
        if (L->t.type == TK_ELSE || L->t.type == TK_ELSEIF)
            chain_jump(fs, &escapes, emit_jump(fs, OP_JMP));
        patch_here(fs, jf);
        if (L->t.type != TK_ELSEIF)
            break;
    }
    if (testnext(L, TK_ELSE))
        block(L);
    check_match(L, TK_END, TK_IF, line);
    patch_chain(fs, escapes);
}

static void whilestat(Lex *L)
{
    FuncState *fs = L->fs;
    Block bl;
    ExpDesc c;
    int line = L->line, start, jexit;
    next(L);
    start = fs->p->ncode;
    expr(L, &c);
    discharge(fs, &c);
    jexit = emit_jump(fs, OP_JMPF);
    checknext(L, TK_DO);
    enter_block(fs, &bl, 1);
    block(L);
    emit_loop(fs, OP_JMP, start);
    check_match(L, TK_END, TK_WHILE, line);
    patch_here(fs, jexit);
    leave_block(fs);
}

static void repeatstat(Lex *L)
{
    FuncState *fs = L->fs;
    Block loop, scope;
    ExpDesc c;
    int line = L->line, start = fs->p->ncode;
    next(L);
    enter_block(fs, &loop, 1);
    enter_block(fs, &scope, 0);
    statlist(L);
    check_match(L, TK_UNTIL, TK_REPEAT, line);
    expr(L, &c);                /* the condition can see the local variables of the loop body */
    discharge(fs, &c);
    if (fs->nactvar > scope.nactvar) {
        int jexit = emit_jump(fs, OP_JMPT);
        emit_ax(fs, OP_CLOSE, scope.nactvar);
        emit_loop(fs, OP_JMP, start);
        patch_here(fs, jexit);
    } else {
        emit_loop(fs, OP_JMPF, start);
    }
    leave_block(fs);
    leave_block(fs);
}

static void fornum(Lex *L, Str *varname)
{
    FuncState *fs = L->fs;
    Block scope;
    ExpDesc e;
    int prep;
    next(L);                    /* skip '=' */
    expr(L, &e);
    discharge(fs, &e);
    checknext(L, ',');
    expr(L, &e);
    discharge(fs, &e);
    if (testnext(L, ',')) {
        expr(L, &e);
        discharge(fs, &e);
    } else {
        emit(fs, MK_AX(OP_PUSHINT, 1));
    }
    new_local(fs, lexstr(L, "(for index)", 11));
    new_local(fs, lexstr(L, "(for limit)", 11));
    new_local(fs, lexstr(L, "(for step)", 10));
    activate(fs, 3);
    checknext(L, TK_DO);
    prep = emit_jump(fs, OP_FORPREP);
    enter_block(fs, &scope, 0);
    new_local(fs, varname);     /* a new loop variable for each round, pushed by FORPREP/FORLOOP */
    activate(fs, 1);
    block(L);
    leave_block(fs);
    emit_loop(fs, OP_FORLOOP, prep + 1);
    patch_here(fs, prep);
}

static void forlist(Lex *L, Str *firstname)
{
    FuncState *fs = L->fs;
    Block scope;
    ExpDesc e;
    Str *names[SAL_MAX_ASSIGN];
    int nvars = 1, nexps, i, start, jexit, base;
    names[0] = firstname;
    while (testnext(L, ',')) {
        if (nvars >= SAL_MAX_ASSIGN)
            comp_error(L, "too many variables in 'for'");
        names[nvars++] = checkname(L);
    }
    checknext(L, TK_IN);
    nexps = explist(L, &e);
    adjust_assign(fs, 3, nexps, &e);
    base = fs->nactvar;
    new_local(fs, lexstr(L, "(for iterator)", 14));
    new_local(fs, lexstr(L, "(for state)", 11));
    new_local(fs, lexstr(L, "(for control)", 13));
    activate(fs, 3);
    checknext(L, TK_DO);
    start = fs->p->ncode;
    emit_ax(fs, OP_GETLOCAL, base);
    emit_ax(fs, OP_GETLOCAL, base + 1);
    emit_ax(fs, OP_GETLOCAL, base + 2);
    emit(fs, MK_AB(OP_CALL, 2, nvars + 1));
    emit(fs, MK_AB(OP_TFORLOOP, nvars, 0));
    jexit = emit_jump(fs, OP_JMP);
    enter_block(fs, &scope, 0);
    for (i = 0; i < nvars; i++)
        new_local(fs, names[i]);
    activate(fs, nvars);
    block(L);
    leave_block(fs);
    emit_loop(fs, OP_JMP, start);
    patch_here(fs, jexit);
}

static void forstat(Lex *L)
{
    FuncState *fs = L->fs;
    Block loop;
    Str *name;
    int line = L->line;
    next(L);
    name = checkname(L);
    enter_block(fs, &loop, 1);
    if (L->t.type == '=')
        fornum(L, name);
    else if (L->t.type == ',' || L->t.type == TK_IN)
        forlist(L, name);
    else
        syntax_error(L, "'=' or 'in' expected");
    check_match(L, TK_END, TK_FOR, line);
    leave_block(fs);            /* pop the three hidden variables; break jumps to after this */
}

static void statement(Lex *L)
{
    int line = L->line;
    enter_nest(L);
    switch (L->t.type) {
    case ';':
        next(L);
        break;
    case TK_IF:
        ifstat(L);
        break;
    case TK_WHILE:
        whilestat(L);
        break;
    case TK_DO:
        next(L);
        block(L);
        check_match(L, TK_END, TK_DO, line);
        break;
    case TK_FOR:
        forstat(L);
        break;
    case TK_REPEAT:
        repeatstat(L);
        break;
    case TK_FUNCTION:
        funcstat(L);
        break;
    case TK_LOCAL:
        next(L);
        if (testnext(L, TK_FUNCTION))
            localfunc(L);
        else
            localstat(L);
        break;
    case TK_BREAK:
        breakstat(L);
        break;
    case TK_GOTO:
    case TK_DBCOLON:
        syntax_error(L, "goto and labels are not supported");
    default:
        exprstat(L);
        break;
    }
    leave_nest(L);
}

static void statlist(Lex *L)
{
    while (!block_follow(L->t.type)) {
        if (L->t.type == TK_RETURN) {
            retstat(L);
            return;
        }
        statement(L);
    }
}

/* ================= Entry ================= */

Proto *salx_compile(sal_State *S, const char *src, size_t len, const char *name)
{
    Lex *L = salx_realloc(S, NULL, 0, sizeof(Lex));
    memset(L, 0, sizeof *L);
    S->lex = L;         /* from here on, any error is cleaned up by salx_compile_cleanup */
    L->S = S;
    L->p = src;
    L->end = src + len;
    L->line = L->lastline = 1;
    L->t.line = 1;
    L->strtab = salx_newtable(S);
    L->source = salx_newstr(S, name, strlen(name));
    open_func(L)->p->is_vararg = 1;     /* the whole chunk is a function with variable arguments */
    next(L);
    statlist(L);
    if (L->t.type != TK_EOS)
        syntax_error(L, "'<eof>' expected");
    return close_func(L);
}

void salx_compile_cleanup(sal_State *S)
{
    Lex *L = S->lex;
    if (!L)
        return;
    while (L->fs) {
        FuncState *fs = L->fs;
        L->fs = fs->prev;
        salx_realloc(S, fs, sizeof(FuncState), 0);
    }
    salx_realloc(S, L->buf, L->bufcap, 0);
    salx_realloc(S, L, sizeof(Lex), 0);
    S->lex = NULL;
}
