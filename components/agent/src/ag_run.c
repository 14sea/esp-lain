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
    if (A->cfg.poll && A->cfg.poll(A->cfg.plat_ud)) {
        A->aborted = 1;
        sal_abort(S, AG_MSG_INTERRUPT);
    }
    if (A->stop_upto && A->cur_task && A->cur_task <= A->stop_upto)     /* the task that runs now must go too */
        sal_abort(S, AG_MSG_STOP_ALL);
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
        if (!A->cur_task) {     /* the background tasks that are due run here; a task that sleeps does not run other tasks */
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
                agj_str(out, v, ve);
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

static const sal_Reg base_funcs[] = {{"help", f_help}, {"millis", f_millis}, {"sleep", f_sleep}, {NULL, NULL}};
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
    ag_adddoc(A, "ctx.list", "()", "Returns one line for each stored message: index, role, size, start of the text.");
    ag_adddoc(A, "ctx.get", "(i [, limit])", "Returns role, text, size in bytes of message i. The text is cut at limit bytes (default 2000).");
    ag_adddoc(A, "ctx.count", "()", "Number of stored messages.");
    ag_adddoc(A, "ctx.drop", "(i [, j])", "Deletes messages i..j at once. What remains must start with a user message and alternate, and a script call must keep its result. Returns the new count.");
    ag_adddoc(A, "ctx.compact", "(summary)", "When this script ends, replaces the whole conversation with the summary and the output of this script.");
    ag_adddoc(A, "ctx.stats", "()", "Returns a table: messages, bytes, tokens (context size at the last request), requests, spent_usd, cap_usd.");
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
    ag_task_close(A);
    if (A->S)
        sal_close(A->S);
    A->S = NULL;
}

static int run_chunk(ag_Agent *A, const char *code, size_t len, const char *chunkname, int timeout_ms, ag_Buf *res)
{
    sal_State *S = A->S;
    ag_Buf full;
    size_t limit = A->cfg.result_limit;
    int st, failed = 0, i, n;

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
    st = sal_load(S, code, len, chunkname);
    if (st == SAL_OK)
        st = sal_pcall(S, 0, SAL_MULTRET);
    if (A->cfg.script_mark)
        A->cfg.script_mark(A->cfg.plat_ud, NULL, 0, NULL);
    A->in_script = 0;
    A->deadline = 0;

    agb_init(&full, A);
    agb_put(&full, A->out.p, A->out.len);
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
    if (full.oom)
        res->oom = 1;
    agb_free(&full);
    agb_reset(&A->out);
    return failed;
}

int ag_script_run(ag_Agent *A, const char *code, size_t len, int timeout_ms, ag_Buf *res)
{
    return run_chunk(A, code, len, "run", timeout_ms, res);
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
