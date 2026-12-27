/* Conversation loop: user sentence → request → run the script if the model asks, send the result back → until the model stops calling tools */
#include <stdio.h>
#include "ag_int.h"

#define MAX_ATTEMPTS 4

void ag_event(ag_Agent *A, int ev, const char *s, size_t n)
{
    if (A->cfg.event)
        A->cfg.event(A->cfg.event_ud, ev, s, n);
}

void ag_eventf(ag_Agent *A, int ev, const char *fmt, ...)
{
    char tmp[320];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof tmp)
        n = (int)sizeof tmp - 1;
    ag_event(A, ev, tmp, (size_t)n);
}

/* System prompt: PROMPT_1, the platform text, PROMPT_2, the list of functions, PROMPT_3, the session text of the platform.
 * It is built when a conversation starts and cannot change before the conversation is cleared (a change invalidates the
 * cache and thinking blocks). */
static const char PROMPT_1[] =
    "You are running in esp-lain, a small agent harness. The harness itself runs on the device described below: "
    "it sends this conversation to the API and executes your tool calls on the device.\n\n"
    "Device: ";
static const char PROMPT_2[] =
    "\n\n"
    "You have one tool, `run`. It executes a script on the device in an interpreter called sal and returns what the "
    "script printed, the values it returned, or its error, and the pictures that the script gave to see(). sal is "
    "this project's own implementation of a subset of Lua 5.4.\n"
    "- Available: integers and floats, strings, tables, functions and closures, varargs, multiple results, both "
    "kinds of for loop, pcall and error, load, and the string, table and math libraries, with string patterns.\n"
    "- Not available: metatables, coroutines, goto, xpcall, require, and the io, os, debug and utf8 libraries. "
    "`#t` is the length of the array part of a table. Arithmetic does not convert strings to numbers. A gmatch "
    "iterator works only in a for loop.\n"
    "- Global variables and functions that a script defines stay defined for later calls, so you can build up "
    "helpers. Local variables do not.\n"
    "- A script is stopped when it passes its time limit or the memory limit of the interpreter. pcall cannot "
    "catch that. Code that starts something that must not stay on (a clock, an output, a transfer) registers its "
    "stop function with on_fail(fn) first: the harness calls it after an error or a stop.\n"
    "- A long result is cut in the middle.\n"
    "These are all the functions outside the standard libraries, with their parameters. What a function returns "
    "is not shown here: help(\"name\") returns the description of one function or of one group (\"fs\"), so read "
    "it before you use a function for the first time:\n";
static const char PROMPT_3[] =
    "\n\n"
    "Background tasks: task.every(ms, fn) and task.after(ms, fn) register a function that the harness calls later "
    "in the same interpreter, also after your script has ended: between your tool calls, while a request to the "
    "API is open, and while nobody talks to you. This is how a driver or a monitor keeps working. There is one "
    "interpreter, so a task waits while another script runs (it does run while that script is in sleep()), and it "
    "can be late. What a task prints goes to task.log(). A task that raises an error or passes its time limit is "
    "stopped, and a [harness] line in your next message tells you. The person can also remove your tasks; a "
    "[harness] line tells you that too.\n\n"
    "The person can speak while you work. Their words then come in your next message, after the results of your "
    "scripts and after a [harness] line that says so. Read them before you continue: they can change what you must "
    "do.\n\n"
    "The conversation is stored in the memory of the device and you manage it. Nothing is compacted automatically. "
    "Each message from the user side ends with a line that starts with [harness]; it gives the request number, the "
    "size of the context, the token counts, the estimated cost against the spending cap, and memory use. "
    "ctx.list() shows the stored messages, ctx.drop(i, j) deletes messages, and ctx.compact(summary) replaces the "
    "whole conversation with your summary when the current script ends. After messages are deleted the API "
    "discards your reasoning from before that point and rebuilds its cache, so do it seldom and in large steps. "
    "A summary is all that remains after compaction: put into it what the person asked for, what you found, and "
    "what is still open.\n\n"
    "The person reads your replies on a plain text terminal that does not render Markdown.";

static int ident_ok(const char *s)
{
    size_t i;
    if (!s[0] || strlen(s) > 60)
        return 0;
    for (i = 0; s[i]; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-' ||
              s[i] == '.' || s[i] == '_'))
            return 0;
    return 1;
}

static int host_ok(const char *s)
{
    size_t i;
    if (!s[0] || strlen(s) > 253)
        return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ':'))
            return 0;
    }
    return 1;
}

static int path_ok(const char *s)
{
    size_t i;
    if (s[0] != '/' || strlen(s) > 255)
        return 0;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= ' ' || c >= 127)
            return 0;
    }
    return 1;
}

/* Length of the group name: "fs.read" -> 2; a name without '.' -> 0 */
static size_t group_len(const char *name)
{
    const char *dot = strchr(name, '.');
    return dot ? (size_t)(dot - name) : 0;
}

/* Build the system prompt for a new conversation. 0 = success; -1 = out of memory (the old prompt is kept) */
static int build_sysprompt(ag_Agent *A)
{
    ag_Buf raw, js;
    int i;
    agb_init(&raw, A);
    agb_init(&js, A);
    agb_put(&raw, PROMPT_1, sizeof PROMPT_1 - 1);
    agb_puts(&raw, A->cfg.platform);
    agb_put(&raw, PROMPT_2, sizeof PROMPT_2 - 1);
    for (i = 0; i < A->ndocs; i++) {        /* one line for each group, in the order of registration */
        const char *name = A->docs[i].name;
        if (i) {
            size_t g = group_len(name);
            int same = g == group_len(A->docs[i - 1].name) && strncmp(name, A->docs[i - 1].name, g) == 0;
            agb_puts(&raw, same ? ", " : "\n");
        }
        agb_puts(&raw, name);
        agb_puts(&raw, A->docs[i].sig);
    }
    agb_put(&raw, PROMPT_3, sizeof PROMPT_3 - 1);
    if (A->cfg.session_text) {
        char *buf = ag_realloc(A, NULL, 0, AG_SESSION_CAP);
        if (!buf) {
            raw.oom = 1;
        } else {
            size_t n = A->cfg.session_text(A->cfg.plat_ud, buf, AG_SESSION_CAP);
            if (n > AG_SESSION_CAP)
                n = AG_SESSION_CAP;
            if (n) {
                agb_puts(&raw, "\n\n");
                agb_put(&raw, buf, n);
            }
            ag_realloc(A, buf, AG_SESSION_CAP, 0);
        }
    }
    if (!raw.oom)
        agb_putjstr(&js, raw.p, raw.len);
    if (raw.oom || js.oom) {
        agb_free(&raw);
        agb_free(&js);
        return -1;
    }
    agb_free(&raw);
    agb_free(&A->sysprompt);
    A->sysprompt = js;
    return 0;
}

/* ---- Providers ----
 * The model name selects the API endpoint and the prices (nano-USD per token) for the cost estimate.
 * Claude Opus 5.6 (and 5.5): 4 / 20 USD per million tokens, cache read 0.20, cache write estimated at 1.25x the input price.
 * DeepSeek (prices of 2026-12, peak hours; off-peak is half, so the estimate is an upper limit): its endpoint takes the
 * message format of the Claude API and ignores the fields it does not know. */
typedef struct Provider {
    const char *prefix, *host, *path;
    int64_t in, out, cache_read, cache_write;
    int pictures;       /* the models take image blocks (see() in a script) */
} Provider;

static const Provider PROVIDERS[] = {
    {"deepseek-v4-pro", "api.deepseek.com", "/anthropic/v1/messages", 1320, 3960, 44, 1320, 0},
    {"deepseek-", "api.deepseek.com", "/anthropic/v1/messages", 300, 1200, 6, 300, 0},
    {"", "api.anthropic.com", "/v1/messages", 4000, 20000, 200, 5000, 1},
};

static const Provider *provider_of(const char *model)
{
    const Provider *p = PROVIDERS;
    while (model && strncmp(model, p->prefix, strlen(p->prefix)) != 0)
        p++;
    return model ? p : &PROVIDERS[sizeof PROVIDERS / sizeof PROVIDERS[0] - 1];
}

void ag_provider(const char *model, const char **host, const char **path)
{
    const Provider *p = provider_of(model);
    if (host)
        *host = p->host;
    if (path)
        *path = p->path;
}

ag_Agent *ag_open(const ag_Config *cfg)
{
    ag_Agent tmp, *A;
    if (!cfg)
        return NULL;
    memset(&tmp, 0, sizeof tmp);
    tmp.cfg = *cfg;
    A = ag_realloc(&tmp, NULL, 0, sizeof *A);
    if (!A)
        return NULL;
    memset(A, 0, sizeof *A);
    A->cfg = *cfg;
    if (!A->cfg.model)
        A->cfg.model = "claude-opus-5-6";
    if (!A->cfg.effort)
        A->cfg.effort = "high";
    if (A->cfg.max_tokens <= 0)
        A->cfg.max_tokens = 32000;
    if (A->cfg.stall_ms <= 0)
        A->cfg.stall_ms = 300000;
    if (!A->cfg.platform)
        A->cfg.platform = "not described.";
    {
        const Provider *pv = provider_of(A->cfg.model);
        if (!A->cfg.api_host)
            A->cfg.api_host = pv->host;
        if (!A->cfg.api_path)
            A->cfg.api_path = pv->path;
        if (!A->cfg.price_in) {
            A->cfg.price_in = pv->in;
            A->cfg.price_out = pv->out;
            A->cfg.price_cache_read = pv->cache_read;
            A->cfg.price_cache_write = pv->cache_write;
        }
    }
    if (!A->cfg.spend_cap_nusd)
        A->cfg.spend_cap_nusd = 2000000000LL;
    if (!A->cfg.script_mem)
        A->cfg.script_mem = 2u * 1024 * 1024;
    if (A->cfg.script_timeout_ms <= 0)
        A->cfg.script_timeout_ms = 10000;
    if (A->cfg.script_timeout_max_ms <= 0)
        A->cfg.script_timeout_max_ms = 600000;
    if (!A->cfg.result_limit)
        A->cfg.result_limit = 6000;
    if (!A->cfg.image_limit)
        A->cfg.image_limit = 256 * 1024;
    A->pics_model = provider_of(A->cfg.model)->pictures;
    agb_init(&A->sysprompt, A);
    agb_init(&A->note, A);
    agb_init(&A->tasklog, A);
    agb_init(&A->tnote, A);
    agb_init(&A->out, A);
    agb_init(&A->tmp, A);
    agb_init(&A->pics, A);
    agb_init(&A->pic_lines, A);
    if (!A->cfg.api_key || !A->cfg.transport.open || !A->cfg.transport.write || !A->cfg.transport.read ||
        !A->cfg.transport.close || !A->cfg.now_ms || !A->cfg.sleep_ms || !ident_ok(A->cfg.model) ||
        !ident_ok(A->cfg.effort) || !host_ok(A->cfg.api_host) || !path_ok(A->cfg.api_path))
        goto fail;
    /* The system prompt is built later, by the first ag_turn: it lists the functions that ag_script_open registers */
    if (ag_script_open(A) < 0)
        goto fail;
    return A;
fail:
    ag_close(A);
    return NULL;
}

void ag_close(ag_Agent *A)
{
    ag_Agent tmp;
    if (!A)
        return;
    ag_http_close(A);
    ag_script_close(A);
    agc_clear(A);
    if (A->msgs)
        ag_realloc(A, A->msgs, (size_t)A->capmsg * sizeof(ag_Msg), 0);
    if (A->compact)
        ag_realloc(A, A->compact, A->compact_len, 0);
    agb_free(&A->sysprompt);
    agb_free(&A->note);
    agb_free(&A->out);
    agb_free(&A->tmp);
    tmp = *A;
    ag_realloc(&tmp, A, sizeof *A, 0);
}

/* Forget a compaction that a script asked for and that did not happen */
static void clear_compact(ag_Agent *A)
{
    if (A->compact)
        ag_realloc(A, A->compact, A->compact_len, 0);
    A->compact = NULL;
    A->compact_len = 0;
}

/* The tool results cannot be stored: remove the assistant message with the tool calls, because the API refuses
 * a conversation where a tool call has no result. */
static void drop_open_calls(ag_Agent *A)
{
    if (A->nmsg && A->msgs[A->nmsg - 1].role == 'a' && (A->msgs[A->nmsg - 1].flags & MSG_TOOL_USE))
        agc_pop(A);
}

void ag_disconnect(ag_Agent *A)
{
    ag_http_close(A);
}

void ag_reset(ag_Agent *A)
{
    agc_clear(A);
    clear_compact(A);
    A->meter[0] = 0;
    A->st.context_tokens = 0;
}

void ag_note(ag_Agent *A, const char *text, size_t len)
{
    agb_reset(&A->note);
    A->note.oom = 0;
    if (len) {
        agb_puts(&A->note, "[harness] ");
        agb_put(&A->note, text, len);
    }
    if (A->note.oom) {          /* no memory: the note is lost; the conversation still works */
        agb_reset(&A->note);
        A->note.oom = 0;
    }
}

void ag_keep_sentence(ag_Agent *A)
{
    A->keep_sentence = 1;
}

void ag_stats(ag_Agent *A, ag_Stats *out)
{
    *out = A->st;
    out->messages = A->nmsg;
    out->context_bytes = A->ctx_bytes;
}

int64_t ag_spend(ag_Agent *A, int64_t nusd)
{
    if (nusd < -A->st.other_nusd)       /* a correction cannot take back more than the platform added */
        nusd = -A->st.other_nusd;
    A->st.spent_nusd += nusd;
    A->st.other_nusd += nusd;
    return A->cfg.spend_cap_nusd - A->st.spent_nusd;
}

void ag_set_cap(ag_Agent *A, int64_t nusd)
{
    A->cfg.spend_cap_nusd = nusd > 0 ? nusd : 2000000000LL;
}

/* The cap in dollars: "2.00"; "0.2259" when it is not a full number of cents (a cap for one turn that the platform
 * set), so that a total below the cap never shows as a total above it. Writes into dst, returns dst. */
static const char *capfmt(char *dst, size_t cap, int64_t nusd)
{
    if (nusd % 10000000 == 0)
        snprintf(dst, cap, "%d.%02d", (int)(nusd / 1000000000), (int)(nusd % 1000000000 / 10000000));
    else
        snprintf(dst, cap, "%d.%04d", (int)(nusd / 1000000000), (int)(nusd % 1000000000 / 100000));
    return dst;
}

/* 1234 → "1.2k"; write into dst, return dst */
static const char *kfmt(char *dst, size_t cap, int64_t n)
{
    if (n < 1000)
        snprintf(dst, cap, "%d", (int)n);
    else if (n < 1000000)
        snprintf(dst, cap, "%d.%dk", (int)(n / 1000), (int)(n % 1000 / 100));
    else
        snprintf(dst, cap, "%d.%02dM", (int)(n / 1000000), (int)(n % 1000000 / 10000));
    return dst;
}

static void account(ag_Agent *A, const ag_Reply *r, int64_t ms)
{
    char a[16], b[16], c[16], d[16], e[24], other[48] = "";
    int64_t cost = r->in_tokens * A->cfg.price_in + r->out_tokens * A->cfg.price_out + r->cache_read * A->cfg.price_cache_read +
                   r->cache_write * A->cfg.price_cache_write;
    A->st.requests++;
    A->st.in_tokens += r->in_tokens;
    A->st.out_tokens += r->out_tokens;
    A->st.cache_read_tokens += r->cache_read;
    A->st.cache_write_tokens += r->cache_write;
    A->st.spent_nusd += cost;
    A->st.thinking_dropped += r->dropped;
    A->st.context_tokens = r->in_tokens + r->cache_read + r->cache_write + r->out_tokens;
    if (A->st.other_nusd)       /* costs that the platform added with ag_spend: the total is more than the sum of the requests */
        snprintf(other, sizeof other, " (with $%d.%04d from scripts)", (int)(A->st.other_nusd / 1000000000),
                 (int)(A->st.other_nusd % 1000000000 / 100000));
    snprintf(A->meter, sizeof A->meter,
             "[harness] request %d | context %s tokens in %d messages | this request: input %s (%s from cache), output %s | "
             "cost $%d.%04d, total $%d.%04d%s of $%s | %d.%d s | memory: context %lu KB, script %lu KB",
             A->st.requests, kfmt(a, sizeof a, A->st.context_tokens), A->nmsg,
             kfmt(b, sizeof b, r->in_tokens + r->cache_read + r->cache_write), kfmt(c, sizeof c, r->cache_read),
             kfmt(d, sizeof d, r->out_tokens), (int)(cost / 1000000000), (int)(cost % 1000000000 / 100000),
             (int)(A->st.spent_nusd / 1000000000), (int)(A->st.spent_nusd % 1000000000 / 100000), other,
             capfmt(e, sizeof e, A->cfg.spend_cap_nusd), (int)(ms / 1000),
             (int)(ms % 1000 / 100), (unsigned long)(A->ctx_bytes / 1024), (unsigned long)(sal_memused(A->S) / 1024));
}

/* The meter line with the number of background tasks. The number is read at this moment, not when the request
 * ended: a script of that request can start or stop tasks, and an old number makes the model check again. */
static size_t meter_line(ag_Agent *A, char *line, size_t cap)
{
    int tasks = ag_tasks_count(A);
    if (tasks)
        snprintf(line, cap, "%s | background tasks: %d", A->meter, tasks);
    else
        snprintf(line, cap, "%s", A->meter);
    return strlen(line);
}

static void show_meter(ag_Agent *A)
{
    char line[sizeof A->meter + 40];
    ag_event(A, AG_EV_STATUS, line, meter_line(A, line, sizeof line));
}

/* Append one text block to the content array */
static void put_text_block(ag_Buf *c, int first, const char *s, size_t n)
{
    agb_puts(c, first ? "{\"type\":\"text\",\"text\":" : ",{\"type\":\"text\",\"text\":");
    agb_putjstr(c, s, n);
    agb_putc(c, '}');
}

static void put_meter(ag_Agent *A, ag_Buf *c)
{
    char line[sizeof A->meter + 40];
    put_text_block(c, 0, line, meter_line(A, line, sizeof line));
}

/* What the user said while the model worked goes into the message with the results of the scripts */
static void put_more(ag_Agent *A, ag_Buf *c)
{
    static const char head[] = "[harness] The user sent this while you worked:";
    char text[AG_MORE_MAX];
    size_t n;
    if (!A->cfg.more_text || (n = A->cfg.more_text(A->cfg.plat_ud, text, sizeof text)) == 0)
        return;
    put_text_block(c, 0, head, sizeof head - 1);
    put_text_block(c, 0, text, n > sizeof text ? sizeof text : n);
}

/* Request with retry. 0 = success */
static int request(ag_Agent *A, ag_Reply *r)
{
    int attempt, wait = 2;
    for (attempt = 1;; attempt++) {
        if (ag_api_request(A, r) == 0)
            return 0;
        if (!r->retryable || attempt >= MAX_ATTEMPTS || A->aborted)
            return -1;
        if (r->retryable > 1)
            wait = r->retryable;
        ag_eventf(A, AG_EV_STATUS, "request failed (%s); retrying in %d s", r->err, wait);
        ag_wait(A, wait * 1000);        /* background tasks run during the wait */
        if (A->aborted)
            return -1;
        wait = wait < 30 ? wait * 2 : 60;
    }
}

/* Run each tool_use in content; build the next user message's content from the results. skip_reason not empty: do not run, reply with it.
 * Returns the number of pictures in the results. */
static int run_tools(ag_Agent *A, const char *content, size_t content_len, ag_Buf *c, const char *skip_reason)
{
    const char *end = content + content_len, *it, *ee, *v, *ve, *t, *te;
    ag_Buf code, res;
    int first = 1, pics = 0;
    agb_init(&code, A);
    agb_init(&res, A);
    for (it = agj_first(content, end); it; it = agj_next(it, end)) {
        char id[96] = "", name[48] = "";
        int failed = 1;
        if (agj_skip(it, end, &ee) < 0)
            break;
        if (!agj_get(it, ee, "type", &t, &te) || !agj_streq(t, te, "tool_use"))
            continue;
        if (agj_get(it, ee, "id", &v, &ve))
            agj_strn(id, sizeof id, v, ve);
        if (agj_get(it, ee, "name", &v, &ve))
            agj_strn(name, sizeof name, v, ve);
        agb_reset(&code);
        agb_reset(&res);
        A->npics = 0;
        if (skip_reason) {
            agb_puts(&res, skip_reason);
        } else if (A->aborted) {
            agb_puts(&res, "not run: interrupted by the user");
        } else if (strcmp(name, "run") != 0) {
            agb_printf(&res, "unknown tool '%s'; the only tool is run", name);
        } else if (!agj_path(it, ee, "input.code", &v, &ve) || agj_str(&code, v, ve) < 0 || code.oom) {
            agb_puts(&res, "not run: the tool input was not valid JSON with a \"code\" string. Send the call again.");
        } else {
            int64_t tmo = 0;
            if (agj_path(it, ee, "input.timeout_ms", &v, &ve))
                tmo = agj_int(v, ve, 0);
            if (tmo < 0 || tmo > 86400000)
                tmo = 0;
            ag_event(A, AG_EV_TOOL_CODE, code.p ? code.p : "", code.len);
            failed = ag_script_run(A, code.p ? code.p : "", code.len, (int)tmo, &res);
        }
        ag_event(A, AG_EV_TOOL_RESULT, res.p ? res.p : "", res.len);
        agb_puts(c, first ? "{\"type\":\"tool_result\",\"tool_use_id\":" : ",{\"type\":\"tool_result\",\"tool_use_id\":");
        agb_putjstr(c, id, strlen(id));
        agb_puts(c, ",\"content\":");
        if (A->npics) {         /* text first, then the pictures: the text has a line for each one */
            agb_puts(c, "[{\"type\":\"text\",\"text\":");
            agb_putjstr(c, res.p, res.len);
            agb_putc(c, '}');
            agb_put(c, A->pics.p, A->pics.len);
            agb_putc(c, ']');
            pics += A->npics;
            A->npics = 0;
        } else {
            agb_putjstr(c, res.p, res.len);
        }
        agb_free(&A->pics);
        if (failed)
            agb_puts(c, ",\"is_error\":true");
        agb_putc(c, '}');
        first = 0;
        if (res.oom)
            c->oom = 1;
    }
    agb_free(&code);
    agb_free(&res);
    return pics;
}

/* The model asks for compaction: replace the whole conversation with one user message = summary + result of the script just run */
static int do_compact(ag_Agent *A, const ag_Buf *results)
{
    ag_Buf text, c;
    const char *end = results->p + results->len, *it, *ee, *v, *ve;
    agb_init(&text, A);
    agb_init(&c, A);
    agb_puts(&text, "[harness] The conversation was replaced by your summary, as you asked with ctx.compact. Your summary:\n\n");
    agb_put(&text, A->compact, A->compact_len);
    agb_puts(&text, "\n\n[harness] Result of the script that asked for the compaction:\n");
    for (it = agj_first(results->p, end); it; it = agj_next(it, end)) {
        if (agj_skip(it, end, &ee) < 0)
            break;
        if (agj_get(it, ee, "content", &v, &ve) && ag_result_text(&text, v, ve))
            agb_puts(&text, "\n[harness] The pictures of this result are not kept in a compaction.");
        agb_putc(&text, '\n');
    }
    ag_realloc(A, A->compact, A->compact_len, 0);
    A->compact = NULL;
    agb_putc(&c, '[');
    put_text_block(&c, 1, text.p, text.len);
    put_meter(A, &c);
    agb_putc(&c, ']');
    if (text.oom)
        c.oom = 1;
    agb_free(&text);
    if (c.oom) {
        agb_free(&c);
        return -1;
    }
    agc_clear(A);
    return agc_append(A, 'u', 0, &c);
}

int ag_turn(ag_Agent *A, const char *text, size_t len)
{
    ag_Buf c;
    ag_Reply r;
    int was = A->nmsg, tnote, first = 1, pics = 0;

    A->aborted = 0;
    A->keep_sentence = 0;
    /* Before the sentence is stored: at the cap, each new try would add it to the conversation again. */
    if (A->st.spent_nusd >= A->cfg.spend_cap_nusd) {
        char capbuf[24];
        ag_eventf(A, AG_EV_ERROR, "spending cap reached ($%s); no more requests", capfmt(capbuf, sizeof capbuf, A->cfg.spend_cap_nusd));
        return -1;
    }
    if (A->nmsg == 0 && build_sysprompt(A) < 0) {       /* a new conversation starts here */
        ag_eventf(A, AG_EV_ERROR, "out of memory");
        return -1;
    }
    agb_init(&c, A);
    agb_putc(&c, '[');
    if (A->note.len)
        put_text_block(&c, 1, A->note.p, A->note.len);
    tnote = ag_task_note_put(A, &c, A->note.len == 0);
    put_text_block(&c, A->note.len == 0 && !tnote, text, len);
    if (A->meter[0])
        put_meter(A, &c);
    agb_putc(&c, ']');
    if (agc_append(A, 'u', 0, &c) < 0) {
        ag_eventf(A, AG_EV_ERROR, "out of memory");
        return -1;
    }
    if (A->nmsg == was) {       /* merged into the user message before it: a failed request cannot take it out again */
        agb_reset(&A->note);
        ag_task_note_sent(A);
    }

    for (;;) {
        int64_t t0;
        const char *skip = NULL, *content;
        size_t content_len;
        int has_tools, unsay, rc;

        if (A->st.spent_nusd >= A->cfg.spend_cap_nusd) {
            char capbuf[24];
            ag_eventf(A, AG_EV_ERROR, "spending cap reached ($%s); no more requests", capfmt(capbuf, sizeof capbuf, A->cfg.spend_cap_nusd));
            return -1;
        }
        t0 = A->cfg.now_ms(A->cfg.plat_ud);
        rc = request(A, &r);
        if (rc < 0 && (r.http_status == 400 || r.http_status == 413) && !A->aborted && A->nmsg &&
            (A->msgs[A->nmsg - 1].flags & MSG_PICTURE)) {
            /* The API refused the request, and the last message has pictures that no answer confirmed. A picture that the
             * API cannot read stays in the conversation, and then each later request fails too. Thus take the new pictures
             * out, tell the model why, and send the request one more time. */
            char why[sizeof r.err + 120];
            int n;
            snprintf(why, sizeof why, "[harness] A picture was here. The API refused the request with it (%s), so the harness removed it.", r.err);
            n = agc_strip_pictures(A, A->nmsg - 1, why);
            if (n > 0) {
                ag_eventf(A, AG_EV_STATUS, "the API refused the request (%s); %d picture(s) removed, sending it again", r.err, n);
                rc = request(A, &r);
            }
        }
        if (rc < 0) {
            ag_eventf(A, AG_EV_ERROR, "%s", r.err);
            /* This sentence failed before getting any answer: remove it, so it does not become two sentences when the user says it again */
            /* Only for the first request of the turn: later, a script can have changed the conversation (ctx.compact, ctx.drop),
             * and message `was` is then not the sentence of the person. */
            /* Not after ag_keep_sentence: the turn stopped for a new sentence of the person, and that one follows this one. */
            if (first && A->nmsg == was + 1 && A->msgs[was].role == 'u' && !(A->msgs[was].flags & MSG_TOOL_RESULT) &&
                !(A->aborted && A->keep_sentence))
                agc_pop(A);
            return -1;
        }
        /* A refusal of the sentence of the person: take the sentence out again, or it goes to the model once more
         * together with the next one. The harness notes then stay for the next sentence. */
        unsay = first && strcmp(r.stop_reason, "refusal") == 0 && A->nmsg == was + 1 && A->msgs[was].role == 'u' &&
                !(A->msgs[was].flags & MSG_TOOL_RESULT);
        first = 0;
        if (A->nmsg)            /* the API took the pictures of the last message */
            A->msgs[A->nmsg - 1].flags &= ~MSG_PICTURE;
        if (!unsay) {
            agb_reset(&A->note);        /* delivered: it is in the context now */
            ag_task_note_sent(A);
        }
        if (r.dropped) {
            /* History was changed, so earlier thinking blocks no longer match; the API hid them from the model. Delete them from the record too,
             * so they are not sent again each time. Delete from back to front, so earlier indexes stay the same */
            int i, j;
            for (i = 1; i < r.ndrops; i++)
                for (j = i; j > 0 && (r.drops[j].msg > r.drops[j - 1].msg ||
                                      (r.drops[j].msg == r.drops[j - 1].msg && r.drops[j].blk > r.drops[j - 1].blk)); j--) {
                    int m = r.drops[j].msg, b = r.drops[j].blk;
                    r.drops[j] = r.drops[j - 1];
                    r.drops[j - 1].msg = m;
                    r.drops[j - 1].blk = b;
                }
            for (i = 0; i < r.ndrops; i++)
                agc_remove_thinking(A, r.drops[i].msg, r.drops[i].blk);
            ag_eventf(A, AG_EV_STATUS, "the API discarded %d earlier thinking block(s) because the history changed", r.dropped);
        }
        if (strcmp(r.stop_reason, "refusal") == 0) {
            /* Refused by the safety classifier: this answer does not go into the context (it may contain a half tool call) */
            agb_free(&r.content);
            if (unsay)
                agc_pop(A);
            account(A, &r, A->cfg.now_ms(A->cfg.plat_ud) - t0);
            show_meter(A);
            ag_eventf(A, AG_EV_ERROR, "the model declined this request (stop_reason: refusal)");
            return -1;
        }
        has_tools = (r.flags & MSG_TOOL_USE) != 0;
        if (!r.nblocks) {
            agb_free(&r.content);
        } else if (agc_append(A, 'a', r.flags, &r.content) < 0) {
            ag_eventf(A, AG_EV_ERROR, "out of memory");
            return -1;
        }
        account(A, &r, A->cfg.now_ms(A->cfg.plat_ud) - t0);
        show_meter(A);
        if (!has_tools) {
            if (strcmp(r.stop_reason, "end_turn") != 0)
                ag_eventf(A, AG_EV_STATUS, "the reply stopped with stop_reason: %s", r.stop_reason);
            return 0;
        }
        if (strcmp(r.stop_reason, "tool_use") != 0)     /* For example max_tokens: the tool input may be cut in half, so it must not run */
            skip = "not run: the reply was cut off before the tool call was complete. Send the call again, shorter if needed.";

        /* The assistant message just stored. ctx.drop in a script cannot delete the last message, so this memory does not move while tools run */
        content = A->msgs[A->nmsg - 1].json;
        content_len = A->msgs[A->nmsg - 1].len;
        agb_init(&c, A);
        agb_putc(&c, '[');
        clear_compact(A);       /* a request from a script that ran outside a turn (/run, boot script) does not count */
        pics = run_tools(A, content, content_len, &c, skip);
        if (A->compact && !c.oom) {
            agb_putc(&c, ']');
            if (do_compact(A, &c) < 0) {
                agb_free(&c);
                drop_open_calls(A);
                ag_eventf(A, AG_EV_ERROR, "out of memory during compaction");
                return -1;
            }
            agb_free(&c);
            ag_eventf(A, AG_EV_STATUS, "context compacted at the model's request");
        } else {
            ag_task_note_put(A, &c, 0);         /* a task that stopped while the tools ran */
            if (!A->aborted)                    /* after an interrupt the turn ends here: these words are the next sentence */
                put_more(A, &c);
            put_meter(A, &c);
            agb_putc(&c, ']');
            if (agc_append(A, 'u', MSG_TOOL_RESULT | (pics ? MSG_PICTURE : 0), &c) < 0) {
                clear_compact(A);
                drop_open_calls(A);
                ag_eventf(A, AG_EV_ERROR, "out of memory");
                return -1;
            }
            ag_task_note_sent(A);               /* this message stays in the context */
        }
        A->meter[0] = 0;        /* Already written into this message */
        if (A->aborted) {
            ag_eventf(A, AG_EV_STATUS, "interrupted");
            return -1;
        }
    }
}
