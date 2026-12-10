/* Script tool: one resident sal interpreter; each time the model calls run, a script runs in it.
 * Also registers platform-independent script functions: help, ctx.*, millis, sleep (task.* is in ag_task.c). The platform registers board functions in setup_script. */
#include <limits.h>
#include <stdio.h>
#include "ag_int.h"

#define CAPTURE_MAX (256u * 1024)       /* print output: keep at most this much, only count the rest */

static ag_Agent *agent_of(sal_State *S)
{
    return sal_getuserdata(S);
}

static void capture(void *ud, const char *s, size_t n)
{
    ag_Agent *A = ud;
    if (A->cur_task) {          /* a background task prints: this goes to its own log, not to the result of a script */
        ag_task_print(A, s, n);
        return;
    }
    if (A->out.len + n > CAPTURE_MAX || A->out.oom) {
        A->out_dropped += n;
        return;
    }
    agb_put(&A->out, s, n);
    if (A->out.oom) {
        A->out.oom = 0;         /* Keep what we have, drop the rest */
        A->out_dropped += n;
    }
}

static void hook(sal_State *S, void *ud)
{
    ag_Agent *A = ud;
    /* Always called: the platform also gives the CPU to its other tasks there. */
    int stop = A->cfg.poll && A->cfg.poll(A->cfg.plat_ud);
    if (!A->in_cleanup) {       /* a function from on_fail must do its work also after a stop request; it has a short time limit */
        if (stop) {
            A->aborted = 1;
            sal_abort(S, AG_MSG_INTERRUPT);
        }
        if (A->stop_upto && A->cur_task && A->cur_task <= A->stop_upto)     /* the task that runs now must go too */
            sal_abort(S, AG_MSG_STOP_ALL);
    }
    if (A->deadline && A->cfg.now_ms(A->cfg.plat_ud) > A->deadline)
        sal_abort(S, "time limit exceeded");
}

/* ---- Script functions ---- */

static int f_millis(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, agent_of(S)->cfg.now_ms(agent_of(S)->cfg.plat_ud));
    return 1;
}

static int f_sleep(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    int64_t ms = sal_checkinteger(S, 1), end;
    (void)nargs;
    if (ms < 0)
        ms = 0;
    if (ms > INT32_MAX)         /* 24 days: more than any time limit, and now + ms cannot overflow */
        ms = INT32_MAX;
    end = A->cfg.now_ms(A->cfg.plat_ud) + ms;
    for (;;) {      /* Sleep in small steps, so the time limit and user interrupt still work */
        int64_t left = end - A->cfg.now_ms(A->cfg.plat_ud);
        int next = -1;
        hook(S, A);
        if (left <= 0)
            break;
        if (!A->cur_task && !A->in_cleanup) {   /* the background tasks that are due run here; a task that sleeps does not run other tasks */
            next = ag_tasks_poll(A, 1);
            left = end - A->cfg.now_ms(A->cfg.plat_ud);
            if (left <= 0)
                continue;
        }
        if (left > 50)
            left = 50;
        if (next >= 0 && next < left)
            left = next > 0 ? next : 1;
        A->cfg.sleep_ms(A->cfg.plat_ud, (int)left);
    }
    return 0;
}

static int f_help(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    ag_Buf *b = &A->tmp;       /* Shared temporary buffer: no leak even if an error jumps away */
    int i, found = 0;
    const char *name = nargs >= 1 ? sal_checklstring(S, 1, NULL) : NULL;
    agb_reset(b);
    for (i = 0; i < A->ndocs; i++) {
        if (name) {
            /* help("gpio") lists gpio.*; help("gpio.read") lists only one */
            size_t n = strlen(name);
            if (strncmp(A->docs[i].name, name, n) != 0 || (A->docs[i].name[n] != 0 && A->docs[i].name[n] != '.'))
                continue;
        }
        agb_printf(b, "%s%s\n    ", A->docs[i].name, A->docs[i].sig);
        agb_puts(b, A->docs[i].doc);
        agb_putc(b, '\n');
        found++;
    }
    if (!found)
        agb_puts(b, name ? "no such function; call help() for the list\n" : "no functions registered\n");
    if (b->oom)
        sal_error(S, "not enough memory");
    sal_pushlstring(S, b->p, b->len ? b->len - 1 : 0);     /* Remove the last newline */
    return 1;
}

/* Render the content of one message as plain text for the model (at most limit bytes) */
static void render(ag_Buf *out, const ag_Msg *m, size_t limit)
{
    const char *end = m->json + m->len, *it, *ee, *v, *ve, *t, *te;
    size_t start = out->len;
    for (it = agj_first(m->json, end); it && out->len - start < limit; it = agj_next(it, end)) {
        if (agj_skip(it, end, &ee) < 0 || !agj_get(it, ee, "type", &t, &te))
            break;
        if (out->len > start)
            agb_putc(out, ' ');
        if (agj_streq(t, te, "text")) {
            if (agj_get(it, ee, "text", &v, &ve))
                agj_str(out, v, ve);
        } else if (agj_streq(t, te, "tool_use")) {
            agb_puts(out, "[run] ");
            if (agj_path(it, ee, "input.code", &v, &ve))
                agj_str(out, v, ve);
        } else if (agj_streq(t, te, "tool_result")) {
            agb_puts(out, "[result] ");
            if (agj_get(it, ee, "content", &v, &ve))
                ag_result_text(out, v, ve);
        } else if (agj_streq(t, te, "thinking")) {
            agb_puts(out, "[thinking]");
        } else {
            agb_puts(out, "[other]");
        }
    }
    if (out->len - start > limit) {
        out->len = start + limit;
        while (out->len > start && ((unsigned char)out->p[out->len - 1] & 0xC0) == 0x80)    /* Do not cut a UTF-8 character in half */
            out->len--;
        if (out->len > start && (unsigned char)out->p[out->len - 1] >= 0xC0)
            out->len--;
        agb_puts(out, "...");
    }
}

static int f_ctx_count(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, agent_of(S)->nmsg);
    return 1;
}

static int msg_index(sal_State *S, ag_Agent *A, int arg)
{
    int64_t i = sal_checkinteger(S, arg);
    if (i < 1 || i > A->nmsg)
        sal_error(S, "message index %d out of range (1..%d)", (int)i, A->nmsg);
    return (int)i - 1;
}

/* ctx.get(i [, limit]) → role, text, bytes */
static int f_ctx_get(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    int i = msg_index(S, A, 1);
    int64_t limit = sal_optinteger(S, nargs, 2, 2000);
    ag_Buf *b = &A->tmp;       /* Shared temporary buffer: no leak even if an error jumps away */
    agb_reset(b);
    render(b, &A->msgs[i], limit < 16 ? 16 : (size_t)limit);
    if (b->oom)
        sal_error(S, "not enough memory");
    sal_pushstring(S, A->msgs[i].role == 'u' ? "user" : "assistant");
    sal_pushlstring(S, b->p, b->len);
    sal_pushinteger(S, (int64_t)A->msgs[i].len);
    return 3;
}

/* ctx.list() → a string, one line per message */
static int f_ctx_list(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    ag_Buf *b = &A->tmp;       /* Shared temporary buffer: no leak even if an error jumps away */
    int i;
    (void)nargs;
    agb_reset(b);
    for (i = 0; i < A->nmsg; i++) {
        size_t k;
        agb_printf(b, "%d %s %lu bytes: ", i + 1, A->msgs[i].role == 'u' ? "user" : "assistant", (unsigned long)A->msgs[i].len);
        k = b->len;
        render(b, &A->msgs[i], 70);
        for (; k < b->len; k++)      /* One message per line */
            if (b->p[k] == '\n' || b->p[k] == '\r')
                b->p[k] = ' ';
        if (i + 1 < A->nmsg)
            agb_putc(b, '\n');
    }
    if (b->oom)
        sal_error(S, "not enough memory");
    sal_pushlstring(S, b->p, b->len);
    return 1;
}

static int f_ctx_drop(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    int64_t a = sal_checkinteger(S, 1);
    int64_t b = sal_optinteger(S, nargs, 2, a);
    const char *why;
    if (A->cur_task)
        sal_error(S, "ctx.drop is not available in a background task");
    if (a < 1 || b > A->nmsg || a > b)
        sal_error(S, "message range %d..%d out of range (1..%d)", (int)a, (int)b, A->nmsg);
    why = agc_drop(A, (int)a, (int)b);
    if (why)
        sal_error(S, "cannot drop: %s", why);
    sal_pushinteger(S, A->nmsg);
    return 1;
}

static int f_ctx_compact(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    size_t n;
    const char *s = sal_checklstring(S, 1, &n);
    char *copy;
    (void)nargs;
    if (A->cur_task)
        sal_error(S, "ctx.compact is not available in a background task");
    if (n < 20)
        sal_error(S, "the summary is too short to replace the conversation");
    copy = ag_realloc(A, NULL, 0, n);
    if (!copy)
        sal_error(S, "not enough memory");
    memcpy(copy, s, n);
    if (A->compact)
        ag_realloc(A, A->compact, A->compact_len, 0);
    A->compact = copy;
    A->compact_len = n;
    return 0;
}

static int f_ctx_stats(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    (void)nargs;
    sal_newtable(S);
    sal_pushinteger(S, A->nmsg);
    sal_setfield(S, -2, "messages");
    sal_pushinteger(S, (int64_t)A->ctx_bytes);
    sal_setfield(S, -2, "bytes");
    sal_pushinteger(S, A->st.context_tokens);
    sal_setfield(S, -2, "tokens");
    sal_pushinteger(S, A->st.requests);
    sal_setfield(S, -2, "requests");
    sal_pushnumber(S, (double)A->st.spent_nusd / 1e9);
    sal_setfield(S, -2, "spent_usd");
    sal_pushnumber(S, (double)A->cfg.spend_cap_nusd / 1e9);
    sal_setfield(S, -2, "cap_usd");
    return 1;
}

/* ---- Pictures for the model ---- */

static unsigned be16(const unsigned char *p)
{
    return (unsigned)p[0] << 8 | p[1];
}

/* The kind and the size of a picture file. Returns the media type and the short name; or NULL, and *why says what is
 * incorrect. The API refuses a request with data that it cannot read as a picture, so the examination is here first:
 * the usual error is a camera frame that is not complete. */
static const char *pic_kind(const unsigned char *d, size_t n, unsigned *w, unsigned *h, const char **name, const char **why)
{
    *why = "the data is not a JPEG, PNG or GIF file";
    if (n >= 24 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0 && memcmp(d + 12, "IHDR", 4) == 0) {
        *w = be16(d + 18) | (d[16] || d[17] ? 0x10000u : 0);
        *h = be16(d + 22) | (d[20] || d[21] ? 0x10000u : 0);
        *name = "PNG";
        return "image/png";
    }
    if (n >= 10 && (memcmp(d, "GIF87a", 6) == 0 || memcmp(d, "GIF89a", 6) == 0)) {
        *w = d[6] | (unsigned)d[7] << 8;
        *h = d[8] | (unsigned)d[9] << 8;
        *name = "GIF";
        return "image/gif";
    }
    if (n >= 4 && d[0] == 0xFF && d[1] == 0xD8) {
        size_t i = 2;
        *name = "JPEG";
        if (d[n - 2] != 0xFF || d[n - 1] != 0xD9) {
            *why = "the JPEG data does not end with FF D9: the picture is not complete, or bytes follow its end";
            return NULL;
        }
        *why = "the JPEG data is damaged before the start of the picture data";
        while (i + 4 <= n) {
            unsigned m;
            size_t len;
            if (d[i] != 0xFF)
                return NULL;
            while (i < n && d[i] == 0xFF)       /* a marker can have more than one FF */
                i++;
            if (i + 2 >= n)
                return NULL;
            m = d[i++];
            if (m == 0x01 || (m >= 0xD0 && m <= 0xD8))  /* markers without a length */
                continue;
            len = be16(d + i);
            if (m == 0xDA || m == 0xD9 || len < 2 || len > n - i)
                return NULL;
            if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {    /* a frame header */
                if (len < 7)
                    return NULL;
                *h = be16(d + i + 3);
                *w = be16(d + i + 5);
                return "image/jpeg";
            }
            i += len;
        }
        return NULL;
    }
    return NULL;
}

static int f_see(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    size_t n, before, lines_before;
    const unsigned char *d = (const unsigned char *)sal_checklstring(S, 1, &n);
    const char *type, *name = "", *why = "";
    unsigned w = 0, h = 0;
    (void)nargs;
    if (!A->pics_on || A->cur_task)
        sal_error(S, "see() operates only in a script that you run in a turn: not in a background task and not in a boot script");
    if (!A->pics_model)
        sal_error(S, "this model cannot get pictures");
    if (A->npics >= AG_PICS_MAX)
        sal_error(S, "a script can give %d pictures at most", AG_PICS_MAX);
    if (n > A->cfg.image_limit)
        sal_error(S, "the picture has %d bytes; the limit is %d", (int)n, (int)A->cfg.image_limit);
    type = pic_kind(d, n, &w, &h, &name, &why);
    if (!type)
        sal_error(S, "%s", why);
    if (w < 1 || h < 1 || w > 8000 || h > 8000)
        sal_error(S, "the picture is %u x %u pixels; the API takes 1 to 8000 for each side", w, h);
    before = A->pics.len;
    lines_before = A->pic_lines.len;
    agb_puts(&A->pics, ",{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"");
    agb_puts(&A->pics, type);
    agb_puts(&A->pics, "\",\"data\":\"");
    agb_putb64(&A->pics, d, n);
    agb_puts(&A->pics, "\"}}");
    agb_printf(&A->pic_lines, "\n[picture %d: %s, %u x %u pixels, %lu bytes]", A->npics + 1, name, w, h, (unsigned long)n);
    if (A->pics.oom || A->pic_lines.oom) {      /* take the half picture out again; the ones before it stay */
        A->pics.oom = A->pic_lines.oom = 0;
        A->pics.len = before;
        A->pic_lines.len = lines_before;
        sal_error(S, "not enough memory for the picture");
    }
    sal_pushinteger(S, ++A->npics);
    return 1;
}

/* ---- Functions for an end that is not normal ---- */

/* A script that the time limit or the person stops cannot run code of its own after that: pcall does not catch the
 * stop. A driver that started a clock or a transfer then leaves it on. Thus a script can register functions, and the
 * harness calls them after such an end. They are in a global table (index -> function), as the functions of the
 * background tasks are: the interpreter has no registry. */
#define FAIL_TABLE "__on_fail"

static int f_on_fail(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    int i;
    if (nargs < 1 || sal_type(S, 1) != SAL_TFUNCTION)
        sal_error(S, "on_fail needs a function");
    if (A->in_cleanup)
        sal_error(S, "on_fail does not operate in a function that on_fail called");
    sal_getglobal(S, FAIL_TABLE);
    if (sal_type(S, -1) != SAL_TTABLE) {
        sal_pop(S, 1);
        sal_newtable(S);
        sal_pushvalue(S, -1);
        sal_setglobal(S, FAIL_TABLE);
    }
    for (i = A->fail_base + 1; i <= A->nfail; i++) {    /* a driver function that runs many times registers one entry */
        int same;
        sal_geti(S, -1, i);
        same = sal_rawequal(S, -1, 1);
        sal_pop(S, 1);
        if (same)
            return 0;
    }
    if (A->nfail - A->fail_base >= AG_FAIL_MAX)
        sal_error(S, "there are already %d functions from on_fail", AG_FAIL_MAX);
    sal_pushvalue(S, 1);
    sal_seti(S, -2, A->nfail + 1);
    A->nfail++;
    return 0;
}

/* Calls entry A->fail_idx. An entry that a script removed from the table is not an error. */
static int f_fail_call(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    (void)nargs;
    sal_getglobal(S, FAIL_TABLE);
    if (sal_type(S, -1) != SAL_TTABLE)
        return 0;
    sal_geti(S, -1, A->fail_idx);
    if (sal_type(S, -1) == SAL_TFUNCTION)
        sal_call(S, 0, 0);
    return 0;
}

/* Removes the entries above A->fail_idx. */
static int f_fail_forget(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    int i;
    (void)nargs;
    sal_getglobal(S, FAIL_TABLE);
    if (sal_type(S, -1) == SAL_TTABLE)
        for (i = A->nfail; i > A->fail_idx; i--) {
            sal_pushnil(S);
            sal_seti(S, -2, i);
        }
    return 0;
}

int ag_fail_end(ag_Agent *A, int base, int failed, ag_Buf *note)
{
    sal_State *S = A->S;
    int top = sal_gettop(S), called = 0, i;
    if (A->nfail <= base)
        return 0;
    if (failed) {
        int64_t saved = A->deadline;
        int was = A->in_cleanup;
        A->in_cleanup = 1;
        for (i = A->nfail; i > base; i--) {
            int st;
            A->fail_idx = i;
            A->deadline = A->cfg.now_ms(A->cfg.plat_ud) + AG_FAIL_MS;
            sal_pushcfunction(S, f_fail_call);
            st = sal_pcall(S, 0, 0);
            called++;
            if (st != SAL_OK) {
                const char *msg = sal_tolstring(S, -1, NULL);
                agb_printf(note, "\n[harness] A function from on_fail did not end normally: %.160s", msg ? msg : "(error value is not a string)");
                if (st == SAL_ERRLIMIT && msg && strcmp(msg, "time limit exceeded") == 0)
                    agb_printf(note, " (%d ms)", AG_FAIL_MS);
            }
            sal_settop(S, top);
        }
        A->in_cleanup = was;
        A->deadline = saved;
    }
    A->fail_idx = base;
    sal_pushcfunction(S, f_fail_forget);
    sal_pcall(S, 0, 0);
    sal_settop(S, top);
    A->nfail = base;
    return called;
}

static const sal_Reg base_funcs[] = {{"help", f_help}, {"millis", f_millis},   {"sleep", f_sleep},
                                     {"see", f_see},   {"on_fail", f_on_fail}, {NULL, NULL}};
static const sal_Reg ctx_funcs[] = {{"count", f_ctx_count}, {"get", f_ctx_get},         {"list", f_ctx_list},
                                    {"drop", f_ctx_drop},   {"compact", f_ctx_compact}, {"stats", f_ctx_stats},
                                    {NULL, NULL}};

void ag_adddoc(ag_Agent *A, const char *name, const char *signature, const char *doc)
{
    if (A->ndocs < AG_MAX_DOCS) {
        A->docs[A->ndocs].name = name;
        A->docs[A->ndocs].sig = signature;
        A->docs[A->ndocs].doc = doc;
        A->ndocs++;
    }
}

int ag_script_open(ag_Agent *A)
{
    sal_Config c;
    memset(&c, 0, sizeof c);
    c.alloc = A->cfg.alloc;
    c.alloc_ud = A->cfg.alloc_ud;
    c.mem_limit = A->cfg.script_mem;
    c.write = capture;
    c.write_ud = A;
    A->S = sal_open(&c);
    if (!A->S)
        return -1;
    sal_setuserdata(A->S, A);
    sal_sethook(A->S, hook, A);
    sal_register(A->S, NULL, base_funcs);
    sal_register(A->S, "ctx", ctx_funcs);
    ag_adddoc(A, "help", "([name])", "Returns the descriptions of all functions that are not part of the standard libraries, or of one name or one group (\"fs\").");
    ag_adddoc(A, "millis", "()", "Milliseconds since the board started.");
    ag_adddoc(A, "sleep", "(ms)", "Waits. The time limit of the script still applies. Background tasks that are due run during the wait.");
    ag_adddoc(A, "see", "(data)",
              "Gives you a picture: data is a string with the bytes of a JPEG, PNG or GIF file, for example one frame of a camera. The picture "
              "comes with the result of this script, after its text, and you see it then. The person does not see it. Returns the number of the "
              "picture in this result (1 to 4). An error if the data is not such a file or is not complete (a JPEG file ends with FF D9), if it is "
              "larger than 256 KB, or after 4 pictures. Cost: approximately width x height / 784 input tokens, thus 108 for 320 x 240, 414 for "
              "640 x 480 and 2494 for 1600 x 1200. Start with a small picture and take a larger one only for details that you cannot read. A "
              "picture stays in the conversation, and all its bytes go to the API again with each request (a third more than its size), so "
              "requests become slower: remove old pictures with ctx.drop or ctx.compact when you do not need them. Operates only in a script "
              "that you run in a turn: not in a background task and not in a boot script.");
    ag_adddoc(A, "on_fail", "(fn)",
              "Registers a function for the script that runs now. If this script does not end normally (an error that no pcall caught, the time "
              "limit, the memory limit, a stop by the person), the harness calls fn() after it. pcall cannot catch a stop, so this is the only "
              "code of yours that runs then. Use it in a driver before it starts something that must not stay on, for example a clock, an output "
              "or a DMA transfer: on_fail(M.stop). After a normal end, the function is not called and is forgotten: each script registers again. "
              "The functions run in the opposite order, each one with a time limit of 2 seconds, and background tasks do not run during that "
              "time. The same function registered two times runs one time. At most 8 functions. In a background task, the function is for that "
              "run of the task. The result of the script tells you how many functions ran and which ones failed.");
    ag_adddoc(A, "ctx.list", "()", "Returns one line for each stored message: index, role, size, start of the text.");
    ag_adddoc(A, "ctx.get", "(i [, limit])", "Returns role, text, size in bytes of message i. The text is cut at limit bytes (default 2000).");
    ag_adddoc(A, "ctx.count", "()", "Number of stored messages.");
    ag_adddoc(A, "ctx.drop", "(i [, j])", "Deletes messages i..j at once. What remains must start with a user message and alternate, and a script call must keep its result. Returns the new count.");
    ag_adddoc(A, "ctx.compact", "(summary)", "When this script ends, replaces the whole conversation with the summary and the output of this script.");
    ag_adddoc(A, "ctx.stats", "()", "Returns a table: messages, bytes, tokens (context size at the last request), requests, spent_usd, cap_usd.");
    A->nfail = A->fail_base = A->in_cleanup = 0;
    ag_task_open(A);
    if (A->cfg.setup_script)
        A->cfg.setup_script(A, A->S, A->cfg.setup_ud);
    /* Not enough memory for a function table: a state with missing functions is of no use. ag_open then fails
     * and closes the state. */
    if (sal_register_failed(A->S))
        return -1;
    return 0;
}

void ag_script_close(ag_Agent *A)
{
    agb_free(&A->pics);
    agb_free(&A->pic_lines);
    ag_task_close(A);
    if (A->S)
        sal_close(A->S);
    A->S = NULL;
}

static int run_chunk(ag_Agent *A, const char *code, size_t len, const char *chunkname, int timeout_ms, ag_Buf *res)
{
    sal_State *S = A->S;
    ag_Buf full, note;
    size_t limit = A->cfg.result_limit, out0;
    int st, failed = 0, i, n, base = A->nfail, saved_base = A->fail_base, called;

    if (timeout_ms <= 0)
        timeout_ms = A->cfg.script_timeout_ms;
    if (timeout_ms > A->cfg.script_timeout_max_ms)
        timeout_ms = A->cfg.script_timeout_max_ms;
    agb_reset(&A->out);
    A->out_dropped = 0;
    A->deadline = A->cfg.now_ms(A->cfg.plat_ud) + timeout_ms;

    sal_settop(S, 0);
    A->cur_task = 0;        /* defensive: no background task runs at this point */
    A->in_script = 1;
    if (A->cfg.script_mark)
        A->cfg.script_mark(A->cfg.plat_ud, code, len, chunkname);
    A->fail_base = base;
    st = sal_load(S, code, len, chunkname);
    if (st == SAL_OK)
        st = sal_pcall(S, 0, SAL_MULTRET);
    /* The functions from on_fail run before the mark goes: a reset during one of them is a reset in this script.
     * The error message of the script stays on the stack below them. */
    out0 = A->out.len;
    agb_init(&note, A);
    called = ag_fail_end(A, base, st != SAL_OK, &note);
    A->fail_base = saved_base;
    if (A->cfg.script_mark)
        A->cfg.script_mark(A->cfg.plat_ud, NULL, 0, NULL);
    A->in_script = 0;
    A->deadline = 0;

    agb_init(&full, A);
    agb_put(&full, A->out.p, out0);
    if (A->out_dropped)
        agb_printf(&full, "\n[output stopped: %lu more bytes were printed]\n", (unsigned long)A->out_dropped);
    if (st != SAL_OK) {
        const char *msg = sal_tolstring(S, -1, NULL);
        failed = 1;
        if (full.len && full.p[full.len - 1] != '\n')
            agb_putc(&full, '\n');
        agb_puts(&full, st == SAL_ERRSYNTAX ? "syntax error: " : st == SAL_ERRLIMIT ? "stopped: " : "error: ");
        agb_puts(&full, msg ? msg : "(error value is not a string)");
        if (st == SAL_ERRLIMIT && msg && strcmp(msg, "time limit exceeded") == 0)
            agb_printf(&full, " (%d ms)", timeout_ms);
        if (called) {
            agb_printf(&full, "\n[harness] The script did not end normally. After it, the harness called %d function%s from on_fail.", called,
                       called == 1 ? "" : "s");
            if (A->out.len > out0) {    /* what they printed */
                agb_putc(&full, '\n');
                agb_put(&full, A->out.p + out0, A->out.len - out0);
                if (full.len && full.p[full.len - 1] == '\n')
                    full.len--;
            }
            agb_put(&full, note.p, note.len);
        }
    } else if ((n = sal_gettop(S)) > 0) {
        if (full.len && full.p[full.len - 1] != '\n')
            agb_putc(&full, '\n');
        agb_puts(&full, "=> ");
        for (i = 1; i <= n; i++) {
            /* We are outside sal_pcall here: an error would stop the program. sal_totext cannot raise one. */
            char tmp[SAL_TEXTBUF];
            size_t l;
            const char *s = sal_totext(S, i, tmp, &l);
            if (i > 1)
                agb_putc(&full, '\t');
            agb_put(&full, s, l);
        }
    }
    sal_settop(S, 0);
    if (full.len == 0)
        agb_puts(&full, "(no output)");

    if (full.len <= limit) {
        agb_put(res, full.p, full.len);
    } else {        /* Too long: keep the head and the tail, and say in the middle how much was left out */
        size_t head = limit * 2 / 3, tail = limit - head;
        agb_put(res, full.p, head);
        agb_printf(res, "\n[... %lu bytes omitted ...]\n", (unsigned long)(full.len - head - tail));
        agb_put(res, full.p + full.len - tail, tail);
    }
    if (full.oom || note.oom)
        res->oom = 1;
    agb_free(&full);
    agb_free(&note);
    agb_reset(&A->out);
    return failed;
}

int ag_script_run(ag_Agent *A, const char *code, size_t len, int timeout_ms, ag_Buf *res)
{
    int failed;
    agb_reset(&A->pics);
    agb_reset(&A->pic_lines);
    A->npics = 0;
    A->pics_on = 1;
    failed = run_chunk(A, code, len, "run", timeout_ms, res);
    A->pics_on = 0;
    if (A->npics) {     /* after the text, which is already cut to its limit; each line starts with a line end */
        size_t skip = res->len && res->p[res->len - 1] == '\n';
        agb_put(res, A->pic_lines.p + skip, A->pic_lines.len - skip);
    }
    agb_free(&A->pic_lines);
    return failed;
}

int ag_script_exec(ag_Agent *A, const char *code, size_t len, const char *chunkname, int timeout_ms, char *out, size_t outcap)
{
    ag_Buf res;
    int failed;
    size_t n;
    agb_init(&res, A);
    failed = run_chunk(A, code, len, chunkname, timeout_ms, &res);
    if (out && outcap) {
        n = res.len < outcap - 1 ? res.len : outcap - 1;
        if (n)
            memcpy(out, res.p, n);
        out[n] = 0;
    }
    agb_free(&res);
    return failed;
}

int ag_script_left(sal_State *S)
{
    ag_Agent *A = agent_of(S);
    int64_t left;
    hook(S, A);         /* does not return if the script must stop */
    if (!A->deadline)
        return INT_MAX;
    left = A->deadline - A->cfg.now_ms(A->cfg.plat_ud);
    return left < 1 ? 1 : left > INT_MAX ? INT_MAX : (int)left;
}
