/* One Messages API request: build the request body, read the streamed response, assemble the answer into the content array */
#include <stdio.h>
#include "ag_int.h"

/* There is only one tool. Changing this text invalidates the prompt cache and old thinking blocks, so it cannot change mid-session. */
static const char TOOLS_JSON[] =
    "[{\"name\":\"run\","
    "\"description\":\"Run a sal script on the board. The result is what the script printed, then the values it "
    "returned after '=>', or its error message. Global variables and functions stay defined for later calls.\","
    "\"eager_input_streaming\":true,"
    "\"input_schema\":{\"type\":\"object\",\"properties\":{"
    "\"code\":{\"type\":\"string\",\"description\":\"The script source.\"},"
    "\"timeout_ms\":{\"type\":\"integer\",\"description\":\"Time limit in milliseconds. Default 10000, maximum 600000.\"}"
    "},\"required\":[\"code\"],\"additionalProperties\":false}}]";

typedef void (*Sink)(void *sud, const char *s, size_t n);

static void emit_request(ag_Agent *A, void *ud, Sink sink, void *sud)
{
    char tmp[160];
    int i, n;
    (void)ud;
#define P(s) sink(sud, s, sizeof(s) - 1)
    n = snprintf(tmp, sizeof tmp, "{\"model\":\"%s\",\"max_tokens\":%d,\"stream\":true,", A->cfg.model, A->cfg.max_tokens);
    sink(sud, tmp, (size_t)n);
    /* Thinking summaries are shown to people; for thinking blocks made invalid by a history change, let the API drop them and not return an error */
    P("\"thinking\":{\"type\":\"adaptive\",\"display\":\"summarized\","
      "\"block_binding\":{\"prefix_mismatch_behavior\":\"drop_block\"}},");
    n = snprintf(tmp, sizeof tmp, "\"output_config\":{\"effort\":\"%s\"},", A->cfg.effort);
    sink(sud, tmp, (size_t)n);
    P("\"fallbacks\":\"default\",\"cache_control\":{\"type\":\"ephemeral\"},");
    P("\"system\":[{\"type\":\"text\",\"text\":");
    sink(sud, A->sysprompt.p, A->sysprompt.len);
    P("}],\"tools\":");
    sink(sud, TOOLS_JSON, sizeof TOOLS_JSON - 1);
    P(",\"messages\":[");
    for (i = 0; i < A->nmsg; i++) {
        if (i)
            P(",");
        if (A->msgs[i].role == 'u')
            P("{\"role\":\"user\",\"content\":");
        else
            P("{\"role\":\"assistant\",\"content\":");
        sink(sud, A->msgs[i].json, A->msgs[i].len);
        P("}");
    }
    P("]}");
#undef P
}

/* ---- Stream ---- */

enum { B_NONE, B_TEXT, B_THINK, B_TOOL, B_RAW };

typedef struct Stream {
    ag_Agent *A;
    ag_Reply *r;
    ag_Http *h;
    ag_Sse sse;
    int btype;
    ag_Buf a, b;            /* a: text / thinking / tool input JSON / a block kept unchanged; b: signature of a thinking block */
    char id[96], name[48];
    int done;
    /* To find a reply that stalled. The server sends a "ping" event from time to time while it has nothing to say,
     * so the connection is not silent, and the read of the transport never gets to its time limit. Only an event
     * that is not a ping shows progress (also one without text: the server sends such events while the model thinks). */
    int64_t now;            /* the time when the data that is examined now arrived */
    int64_t progress;       /* the time of the last event that was not a ping; 0 = no data yet */
    ag_Buf errbody;         /* Response body when the status code is not 200 */
} Stream;

static void seterr(ag_Reply *r, int retryable, const char *fmt, ...)
{
    va_list ap;
    if (r->err[0])
        return;
    va_start(ap, fmt);
    vsnprintf(r->err, sizeof r->err, fmt, ap);
    va_end(ap);
    r->retryable = retryable;
}

static int retryable_type(const char *t)
{
    return strcmp(t, "overloaded_error") == 0 || strcmp(t, "api_error") == 0 || strcmp(t, "rate_limit_error") == 0 ||
           strcmp(t, "timeout_error") == 0;
}

/* {"type":"error","error":{"type":…,"message":…}} → r->err */
static void api_error(ag_Reply *r, int status, const char *p, const char *end)
{
    char type[48] = "error", msg[160] = "";
    const char *v, *ve;
    if (agj_path(p, end, "error.type", &v, &ve))
        agj_strn(type, sizeof type, v, ve);
    if (agj_path(p, end, "error.message", &v, &ve))
        agj_strn(msg, sizeof msg, v, ve);
    if (status)
        seterr(r, status == 408 || status == 409 || status == 429 || status >= 500, "HTTP %d %s: %s", status, type, msg);
    else
        seterr(r, retryable_type(type), "%s: %s", type, msg);
}

/* A token count from the reply; a value that cannot be a count (negative, or too large to multiply by a price) changes nothing */
#define TOKENS_MAX 1000000000
static void count(const char *p, const char *end, const char *name, int64_t *out)
{
    const char *v, *ve;
    if (agj_get(p, end, name, &v, &ve)) {
        int64_t n = agj_int(v, ve, *out);
        if (n >= 0 && n <= TOKENS_MAX)
            *out = n;
    }
}

static void usage(ag_Reply *r, const char *p, const char *end)
{
    count(p, end, "input_tokens", &r->in_tokens);
    count(p, end, "output_tokens", &r->out_tokens);
    count(p, end, "cache_read_input_tokens", &r->cache_read);
    count(p, end, "cache_creation_input_tokens", &r->cache_write);
}

/* input_transformations: record where the dropped thinking blocks are (path looks like "messages.3.content.0") */
static void note_dropped(ag_Reply *r, const char *p, const char *end)
{
    const char *it, *v, *ve, *ee;
    for (it = agj_first(p, end); it; it = agj_next(it, end)) {
        char path[64];
        int m = 0, b = 0, i;
        if (agj_skip(it, end, &ee) < 0)
            break;
        if (!agj_get(it, ee, "type", &v, &ve) || !agj_streq(v, ve, "thinking_dropped"))
            continue;
        r->dropped++;
        if (!agj_get(it, ee, "path", &v, &ve) || agj_strn(path, sizeof path, v, ve) < 0 || strncmp(path, "messages.", 9) != 0)
            continue;
        for (i = 9; path[i] >= '0' && path[i] <= '9' && m < 100000; i++)
            m = m * 10 + (path[i] - '0');
        if (i == 9 || strncmp(path + i, ".content.", 9) != 0)
            continue;
        for (i += 9; path[i] >= '0' && path[i] <= '9' && b < 100000; i++)
            b = b * 10 + (path[i] - '0');
        if (path[i] == 0 && r->ndrops < AG_MAX_DROPS) {
            r->drops[r->ndrops].msg = m;
            r->drops[r->ndrops].blk = b;
            r->ndrops++;
        }
    }
}

static int all_space(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] != ' ' && s[i] != '\n' && s[i] != '\r' && s[i] != '\t')
            return 0;
    return 1;
}

static void block_stop(Stream *st)
{
    ag_Reply *r = st->r;
    ag_Buf *c = &r->content;
    const char *e;
    switch (st->btype) {
    case B_TEXT:
        ag_event(st->A, AG_EV_TEXT_END, "", 0);
        if (all_space(st->a.p, st->a.len))      /* An empty text block would be rejected if sent back */
            break;
        agb_puts(c, r->nblocks++ ? ",{\"type\":\"text\",\"text\":" : "{\"type\":\"text\",\"text\":");
        agb_putjstr(c, st->a.p, st->a.len);
        agb_putc(c, '}');
        break;
    case B_THINK:
        if (st->a.len)
            ag_event(st->A, AG_EV_THINKING_END, "", 0);
        /* The signature comes last in the block. A block that was cut off before it (for example at max_tokens) has
         * none, and the API refuses a thinking block with an empty signature: then each later request of the
         * conversation would fail. The person saw the summary; the block does not go into the history. */
        if (!st->b.len)
            break;
        agb_puts(c, r->nblocks++ ? ",{\"type\":\"thinking\",\"thinking\":" : "{\"type\":\"thinking\",\"thinking\":");
        agb_putjstr(c, st->a.p, st->a.len);
        agb_puts(c, ",\"signature\":");
        agb_putjstr(c, st->b.p, st->b.len);
        agb_putc(c, '}');
        break;
    case B_TOOL:
        agb_puts(c, r->nblocks++ ? ",{\"type\":\"tool_use\",\"id\":" : "{\"type\":\"tool_use\",\"id\":");
        agb_putjstr(c, st->id, strlen(st->id));
        agb_puts(c, ",\"name\":");
        agb_putjstr(c, st->name, strlen(st->name));
        agb_puts(c, ",\"input\":");
        /* The input arrives while it is generated and the server did not check it: it must be one complete JSON object, else record an empty object
         * (when run, it returns an error result because there is no code, and the model sends it again) */
        {
            const char *in = st->a.p, *ine = st->a.p + st->a.len;
            while (in < ine && (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n'))
                in++;                   /* white space before the object is correct JSON */
            if (in < ine && *in == '{' && agj_skip(in, ine, &e) == 0 && all_space(e, (size_t)(ine - e)))
                agb_put(c, in, (size_t)(e - in));
            else
                agb_puts(c, "{}");
        }
        agb_putc(c, '}');
        r->flags |= MSG_TOOL_USE;
        break;
    case B_RAW:
        if (r->nblocks++)
            agb_putc(c, ',');
        agb_put(c, st->a.p, st->a.len);
        break;
    }
    st->btype = B_NONE;
}

static int on_event(void *ud, const char *p, size_t n)
{
    Stream *st = ud;
    ag_Reply *r = st->r;
    const char *end = p + n, *v, *ve, *t, *te;
    size_t before;

    if (!agj_get(p, end, "type", &t, &te))
        return 0;
    if (agj_streq(t, te, "ping"))
        return 0;               /* a keep-alive: it does not show progress */
    st->progress = st->now;
    if (agj_streq(t, te, "content_block_delta")) {
        if (!agj_path(p, end, "delta.type", &t, &te))
            return 0;
        before = st->a.len;
        if (agj_streq(t, te, "text_delta") && st->btype == B_TEXT) {
            if (agj_path(p, end, "delta.text", &v, &ve) && agj_str(&st->a, v, ve) == 0 && !st->a.oom)
                ag_event(st->A, AG_EV_TEXT, st->a.p + before, st->a.len - before);
        } else if (agj_streq(t, te, "input_json_delta") && st->btype == B_TOOL) {
            if (agj_path(p, end, "delta.partial_json", &v, &ve))
                agj_str(&st->a, v, ve);
        } else if (agj_streq(t, te, "thinking_delta") && st->btype == B_THINK) {
            if (agj_path(p, end, "delta.thinking", &v, &ve) && agj_str(&st->a, v, ve) == 0 && !st->a.oom)
                ag_event(st->A, AG_EV_THINKING, st->a.p + before, st->a.len - before);
        } else if (agj_streq(t, te, "signature_delta") && st->btype == B_THINK) {
            if (agj_path(p, end, "delta.signature", &v, &ve))
                agj_str(&st->b, v, ve);
        }
    } else if (agj_streq(t, te, "content_block_start")) {
        const char *cb, *cbe;
        if (st->btype != B_NONE)
            block_stop(st);
        if (!agj_get(p, end, "content_block", &cb, &cbe) || !agj_get(cb, cbe, "type", &t, &te))
            return 0;
        agb_reset(&st->a);
        agb_reset(&st->b);
        if (agj_streq(t, te, "text")) {
            st->btype = B_TEXT;
            if (agj_get(cb, cbe, "text", &v, &ve))
                agj_str(&st->a, v, ve);
            if (st->a.len && !st->a.oom)
                ag_event(st->A, AG_EV_TEXT, st->a.p, st->a.len);
        } else if (agj_streq(t, te, "thinking")) {
            st->btype = B_THINK;
            if (agj_get(cb, cbe, "thinking", &v, &ve))
                agj_str(&st->a, v, ve);
            if (agj_get(cb, cbe, "signature", &v, &ve))
                agj_str(&st->b, v, ve);
        } else if (agj_streq(t, te, "tool_use")) {
            st->btype = B_TOOL;
            st->id[0] = st->name[0] = 0;
            if (agj_get(cb, cbe, "id", &v, &ve))
                agj_strn(st->id, sizeof st->id, v, ve);
            if (agj_get(cb, cbe, "name", &v, &ve))
                agj_strn(st->name, sizeof st->name, v, ve);
            /* The input usually starts as {} and comes in pieces after this. If the start has a complete input
             * already, keep it. */
            if (agj_get(cb, cbe, "input", &v, &ve) && ve - v > 2 && *v == '{' && !all_space(v + 1, (size_t)(ve - v - 2)))
                agb_put(&st->a, v, (size_t)(ve - v));
        } else {            /* Unknown block (redacted_thinking, fallback...) is kept unchanged; it must not be missing when sent back */
            st->btype = B_RAW;
            agb_put(&st->a, cb, (size_t)(cbe - cb));
        }
    } else if (agj_streq(t, te, "content_block_stop")) {
        block_stop(st);
    } else if (agj_streq(t, te, "message_start")) {
        if (agj_path(p, end, "message.usage", &v, &ve))
            usage(r, v, ve);
        if (agj_path(p, end, "message.model", &v, &ve))
            agj_strn(r->model, sizeof r->model, v, ve);
        if (agj_path(p, end, "message.input_transformations", &v, &ve))
            note_dropped(r, v, ve);
    } else if (agj_streq(t, te, "message_delta")) {
        if (agj_path(p, end, "delta.stop_reason", &v, &ve))
            agj_strn(r->stop_reason, sizeof r->stop_reason, v, ve);
        if (agj_get(p, end, "usage", &v, &ve))
            usage(r, v, ve);
    } else if (agj_streq(t, te, "message_stop")) {
        if (st->btype != B_NONE)        /* a block that got no stop event: close it, so that its text is kept */
            block_stop(st);
        st->done = 1;
        return 1;
    } else if (agj_streq(t, te, "error")) {
        api_error(r, 0, p, end);
        return 1;
    }
    if (st->a.oom || st->b.oom || r->content.oom) {
        seterr(r, 0, "out of memory while reading the reply");
        return 1;
    }
    return 0;
}

static int on_body(void *ud, const char *data, size_t n)
{
    Stream *st = ud;
    if (st->h->status != 200) {
        if (st->errbody.len < 4096)
            agb_put(&st->errbody, data, n);
        return 0;
    }
    if (st->A->cfg.poll && st->A->cfg.poll(st->A->cfg.plat_ud)) {
        st->A->aborted = 1;
        seterr(st->r, 0, "interrupted");
        return 1;
    }
    st->now = st->A->cfg.now_ms(st->A->cfg.plat_ud);
    if (!st->progress)
        st->progress = st->now;     /* the time limit starts when the reply starts */
    {
        int rc = ag_sse_feed(&st->sse, data, n);
        if (rc < 0)
            seterr(st->r, 0, "reply line too long or out of memory");
        else if (rc == 0 && st->now - st->progress > st->A->cfg.stall_ms) {
            /* The connection is closed (the response is not complete), and the request goes out again. */
            seterr(st->r, 1, "the reply stalled: only keep-alive events for %d s", (int)((st->now - st->progress) / 1000));
            rc = 1;
        }
        return rc;
    }
}

int ag_api_request(ag_Agent *A, ag_Reply *r)
{
    Stream st;
    ag_Http h;
    char err[96];
    int rc;

    memset(&st, 0, sizeof st);
    st.A = A;
    st.r = r;
    st.h = &h;
    agb_init(&st.a, A);
    agb_init(&st.b, A);
    agb_init(&st.errbody, A);
    agb_init(&st.sse.line, A);
    st.sse.fn = on_event;
    st.sse.ud = &st;

    memset(r, 0, sizeof *r);
    agb_init(&r->content, A);
    agb_putc(&r->content, '[');

    {   /* The key goes into a header line as it is. The platform can change it after ag_open, so examine it for
         * each request: only printable ASCII without a space. Not a network problem: no new try. */
        const unsigned char *k = (const unsigned char *)A->cfg.api_key;
        size_t i;
        for (i = 0; k[i] > 0x20 && k[i] < 0x7f; i++)
            ;
        if (i == 0 || k[i]) {
            agb_free(&r->content);
            seterr(r, 0, i ? "the API key has a character that is not permitted" : "there is no API key");
            return -1;
        }
    }
    rc = ag_http_post(A, &h, A->cfg.api_path, emit_request, NULL, on_body, &st, err, sizeof err);
    if (rc == 0 && h.status == 200 && !st.done && !r->err[0])
        ag_sse_flush(&st.sse);          /* the last event can come without a line end */
    r->http_status = h.status;
    if (h.status && h.status != 200) {
        api_error(r, h.status, st.errbody.p ? st.errbody.p : "", st.errbody.p ? st.errbody.p + st.errbody.len : "");
        if (h.retry_after > 0 && r->retryable)      /* only for a status that permits a new try (not 400, 401...) */
            r->retryable = h.retry_after < 120 ? h.retry_after : 120;      /* >1: wait this many seconds, then try again */
    } else if (!r->err[0]) {
        if (rc < 0)
            seterr(r, 1, "%s", err);
        else if (!st.done)
            seterr(r, 1, "reply ended before it was complete");
        else if (!r->stop_reason[0])
            /* Each complete reply says why it stopped. Without this, the harness cannot know if a tool call is complete
             * or if the text was cut off: such a reply does not go into the history. */
            seterr(r, 1, "reply ended without a stop reason");
    }
    agb_putc(&r->content, ']');
    if (r->content.oom)
        seterr(r, 0, "out of memory while reading the reply");

    agb_free(&st.a);
    agb_free(&st.b);
    agb_free(&st.errbody);
    agb_free(&st.sse.line);
    if (r->err[0]) {
        agb_free(&r->content);
        return -1;
    }
    return 0;
}
