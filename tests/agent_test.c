/* Offline test of the harness: a fake transport replays HTTP responses written in advance. No network, no cost.
 * Checks: the request body is valid JSON and its length matches Content-Length; the history is sent again unchanged (the prefix is byte-identical);
 *     chunked encoding and SSE decode under any split; the rules for the tool loop, retry, compaction and deleting messages;
 *     the system prompt of a conversation (function list, session text of the platform), harness notes, script marks;
 *     background tasks; a reply that stalls, a reply without a stop reason, thinking blocks without a signature. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../components/agent/src/ag_int.h"

static int checks, failures;
#define CHECK(c) \
    do { \
        checks++; \
        if (!(c)) { \
            failures++; \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        } \
    } while (0)

/* ---- Fake transport ---- */
#define MAX_REQ 8
static struct {
    const char *responses[MAX_REQ];     /* each open uses the next one */
    int nresp, next;
    char *req[MAX_REQ];                 /* the raw text of the received request */
    size_t reqlen[MAX_REQ];
    const char *cur;
    size_t curlen, pos;
    size_t step;                        /* the most bytes each read gives */
    int opens, slept_ms;
    const char *host;                   /* the only host that t_open accepts; NULL = api.anthropic.com */
    int64_t clock;
} net;

static int t_open(void *ud, const char *host, int port)
{
    (void)ud;
    if (strcmp(host, net.host ? net.host : "api.anthropic.com") != 0 || port != 443 || net.next >= net.nresp)
        return -1;
    net.cur = net.responses[net.next];
    net.curlen = strlen(net.cur);
    net.pos = 0;
    net.opens++;
    return 0;
}
static int t_write(void *ud, const void *data, size_t len)
{
    int i = net.next;
    (void)ud;
    net.req[i] = realloc(net.req[i], net.reqlen[i] + len + 1);
    memcpy(net.req[i] + net.reqlen[i], data, len);
    net.reqlen[i] += len;
    net.req[i][net.reqlen[i]] = 0;
    return 0;
}
static ag_Agent *read_agent;     /* not NULL: the transport runs the background tasks while it "waits", as a platform does */
static int read_fails;           /* this many reads fail: a connection that broke, or a wait that the platform ended */
static int read_wait_ms;         /* each read takes this long on the test clock: a server that sends slowly */
static int t_read(void *ud, void *buf, size_t cap)
{
    size_t n = net.curlen - net.pos;
    (void)ud;
    if (read_fails > 0) {
        read_fails--;
        return -1;
    }
    if (read_agent) {
        net.clock += 40;
        ag_tasks_run(read_agent);
    }
    net.clock += read_wait_ms;
    if (n > cap)
        n = cap;
    if (n > net.step)
        n = net.step;
    memcpy(buf, net.cur + net.pos, n);
    net.pos += n;
    return (int)n;
}
static void t_close(void *ud)
{
    (void)ud;
    net.next++;
}
static int64_t t_now(void *ud)
{
    (void)ud;
    return net.clock += 7;
}
static void t_sleep(void *ud, int ms)
{
    (void)ud;
    net.slept_ms += ms;
    net.clock += ms;
}

static char events[8192];
static void on_event(void *ud, int ev, const char *s, size_t n)
{
    static const char *names[] = {"TEXT", "TEXT_END", "THINK", "THINK_END", "CODE", "RESULT", "STATUS", "ERROR"};
    size_t l = strlen(events);
    (void)ud;
    snprintf(events + l, sizeof events - l, "<%s:%.*s>", names[ev], (int)n, s);
}

/* ---- Generate responses ---- */
static char *chunked(const char *body, size_t piece)
{
    size_t n = strlen(body), i = 0;
    char *out = malloc(n * 3 + 512), *p = out;
    p += sprintf(p, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n");
    while (i < n) {
        size_t k = n - i < piece ? n - i : piece;
        p += sprintf(p, "%lx\r\n", (unsigned long)k);
        memcpy(p, body + i, k);
        p += k;
        p += sprintf(p, "\r\n");
        i += k;
    }
    sprintf(p, "0\r\n\r\n");
    return out;
}

#define EV(type, json) "event: " type "\ndata: " json "\n\n"
static const char SSE_TOOL[] =
    EV("message_start", "{\"type\":\"message_start\",\"message\":{\"id\":\"msg_1\",\"model\":\"claude-opus-5-5\",\"input_transformations\":[],"
                        "\"usage\":{\"input_tokens\":1000,\"cache_read_input_tokens\":0,\"cache_creation_input_tokens\":500,\"output_tokens\":1}}}")
    EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"\"}}")
    EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"Add \\\"1+1\\\"\"}}")
    EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":\"SIG+/=abc\"}}")
    EV("content_block_stop", "{\"type\":\"content_block_stop\",\"index\":0}")
    EV("ping", "{\"type\":\"ping\"}")
    EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}")
    EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"\\u4f60\\u597d \\ud83d\\ude00\\n\"}}")
    EV("content_block_stop", "{\"type\":\"content_block_stop\",\"index\":1}")
    EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_01\",\"name\":\"run\",\"input\":{}}}")
    EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"code\\\": \\\"g = (g or 0) + 1\\\\npri\"}}")
    EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"nt(1+1)\\\\nreturn 'x', g\\\"}\"}}")
    EV("content_block_stop", "{\"type\":\"content_block_stop\",\"index\":2}")
    EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":40}}")
    EV("message_stop", "{\"type\":\"message_stop\"}");

#define SSE_TEXT(text, in, out) \
    EV("message_start", "{\"type\":\"message_start\",\"message\":{\"model\":\"claude-opus-5-5\",\"usage\":{\"input_tokens\":" #in ",\"output_tokens\":1}}}") \
    EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}") \
    EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"" text "\"}}") \
    EV("content_block_stop", "{\"type\":\"content_block_stop\",\"index\":0}") \
    EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":" #out "}}") \
    EV("message_stop", "{\"type\":\"message_stop\"}")

#define SSE_RUN(code_json, in) \
    EV("message_start", "{\"type\":\"message_start\",\"message\":{\"model\":\"claude-opus-5-5\",\"usage\":{\"input_tokens\":" #in ",\"output_tokens\":1}}}") \
    EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_x\",\"name\":\"run\",\"input\":{}}}") \
    EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":" code_json "}}") \
    EV("content_block_stop", "{\"type\":\"content_block_stop\",\"index\":0}") \
    EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":9}}") \
    EV("message_stop", "{\"type\":\"message_stop\"}")

static void net_reset(size_t step)
{
    int i;
    for (i = 0; i < MAX_REQ; i++) {
        free(net.req[i]);
        net.req[i] = NULL;
        net.reqlen[i] = 0;
    }
    net.nresp = net.next = net.opens = net.slept_ms = 0;
    net.step = step;
    events[0] = 0;
}
static void net_add(const char *resp)
{
    net.responses[net.nresp++] = resp;
}

static size_t result_limit = 300;
static const char *test_model;          /* NULL = the default model */
static int test_stall_ms;               /* 0 = the default time limit for a reply that has keep-alive events only */

static ag_Agent *open_agent(void)
{
    ag_Config c;
    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.event = on_event;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.platform = "test rig with a \"quoted\" name.";
    c.result_limit = result_limit;
    c.model = test_model;
    c.stall_ms = test_stall_ms;
    return ag_open(&c);
}

/* raw request -> request body; also check Content-Length */
static const char *body_of(int i, size_t *len)
{
    const char *sep = net.req[i] ? strstr(net.req[i], "\r\n\r\n") : NULL, *cl;
    if (!sep) {
        *len = 0;
        return "";
    }
    *len = net.reqlen[i] - (size_t)(sep + 4 - net.req[i]);
    cl = strstr(net.req[i], "Content-Length: ");
    CHECK(cl && cl < sep && (size_t)atol(cl + 16) == *len);
    return sep + 4;
}

/* text range of the messages array in the request body */
static const char *messages_of(int i, size_t *len)
{
    size_t bl;
    const char *b = body_of(i, &bl), *v = NULL, *ve = NULL, *e;
    CHECK(agj_skip(b, b + bl, &e) == 0 && e == b + bl);     /* the whole request body is one valid JSON value */
    CHECK(agj_get(b, b + bl, "messages", &v, &ve));
    *len = v ? (size_t)(ve - v) : 0;
    return v;
}

static void test_json(void)
{
    ag_Agent *A = open_agent();
    ag_Buf b, d;
    const char *v, *ve, *e;
    static const char raw[] = "a\"b\\c\n\t\x01 \xe4\xbd\xa0 \xff \xed\xa0\x80 \xf0\x9f\x98\x80 end";
    static const char doc[] = " {\"a\": {\"b\": [1, 2.5e3, true, null, \"x\\ny\"], \"c\": -42}, \"s\": \"\\ud83d\\ude00\\u00e9\\ud800z\", \"e\": {}} ";
    CHECK(A != NULL);
    agb_init(&b, A);
    agb_init(&d, A);
    agb_putjstr(&b, raw, sizeof raw - 1);
    CHECK(agj_skip(b.p, b.p + b.len, &e) == 0 && e == b.p + b.len);
    CHECK(agj_str(&d, b.p, b.p + b.len) == 0);
    /* the valid parts come back unchanged; \xff and the three bytes of the surrogate range each become one U+FFFD */
    CHECK(d.len > 10 && memcmp(d.p, "a\"b\\c\n\t\x01 \xe4\xbd\xa0 \xef\xbf\xbd \xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd \xf0\x9f\x98\x80 end", d.len) == 0);
    CHECK(agj_skip(doc, doc + sizeof doc - 1, &e) == 0);
    CHECK(agj_path(doc, doc + sizeof doc - 1, "a.c", &v, &ve) && agj_int(v, ve, 0) == -42);
    CHECK(agj_path(doc, doc + sizeof doc - 1, "a.b", &v, &ve) && *v == '[');
    v = agj_first(v, ve);
    CHECK(v && agj_int(v, v + 1, 0) == 1);
    v = agj_next(v, ve);
    CHECK(v && agj_int(v, v + 5, 7) == 7);      /* 2.5e3 is not an integer -> default value */
    v = agj_next(agj_next(agj_next(v, ve), ve), ve);
    CHECK(v && *v == '"' && agj_next(v, ve) == NULL);
    agb_reset(&d);
    CHECK(agj_get(doc, doc + sizeof doc - 1, "s", &v, &ve) && agj_str(&d, v, ve) == 0);
    CHECK(d.len == 4 + 2 + 3 + 1 && memcmp(d.p, "\xf0\x9f\x98\x80\xc3\xa9\xef\xbf\xbdz", d.len) == 0);
    CHECK(!agj_get(doc, doc + sizeof doc - 1, "zz", &v, &ve));
    CHECK(agj_skip("{\"a\":}", "{\"a\":}" + 6, &e) < 0);
    CHECK(agj_skip("[1,2", "[1,2" + 4, &e) < 0);
    CHECK(agj_skip("\"abc", "\"abc" + 4, &e) < 0);
    CHECK(agj_skip("\"a\\x\"", "\"a\\x\"" + 5, &e) < 0);
    CHECK(agj_skip("01", "01" + 2, &e) == 0 && *e == '1');  /* leading zero: it eats only the 0 */
    agb_free(&b);
    agb_free(&d);
    ag_close(A);
}

static void test_tool_loop(size_t step, size_t piece)
{
    ag_Agent *A = open_agent();
    char *r1 = chunked(SSE_TOOL, piece), *r2 = chunked(SSE_TEXT("done", 1600, 5), piece), *r3 = chunked(SSE_TEXT("again", 1700, 3), piece);
    const char *m1, *m2, *m3;
    size_t l1, l2, l3;
    ag_Stats st;

    net_reset(step);
    net_add(r1);
    net_add(r2);
    net_add(r3);
    CHECK(A != NULL);
    CHECK(ag_turn(A, "say \"hi\"\n", 9) == 0);
    CHECK(net.opens == 2);
    /* header */
    CHECK(strncmp(net.req[0], "POST /v1/messages HTTP/1.1\r\nHost: api.anthropic.com\r\n", 53) == 0);
    CHECK(strstr(net.req[0], "\r\nx-api-key: sk-test-KEY\r\n\r\n") != NULL);
    CHECK(strstr(net.req[0], "\r\nanthropic-version: 2026-10-21\r\n") != NULL);
    CHECK(strstr(net.req[0], "thinking-binding-controls-2026-08-01") != NULL);
    m1 = messages_of(0, &l1);
    m2 = messages_of(1, &l2);
    CHECK(strstr(m1, "sk-test-KEY") == NULL);       /* the key is only in the header */
    CHECK(l1 == strlen("[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"say \\\"hi\\\"\\n\"}]}]") &&
          memcmp(m1, "[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"say \\\"hi\\\"\\n\"}]}]", l1) == 0);
    /* the start of the second request is byte-identical to the first (only the later messages are added) */
    CHECK(l2 > l1 && memcmp(m1, m2, l1 - 1) == 0 && m2[l1 - 1] == ',');
    /* the thinking block is sent back unchanged with its signature; the Unicode escapes of the text block are decoded and sent back as UTF-8 */
    CHECK(strstr(m2, "{\"type\":\"thinking\",\"thinking\":\"Add \\\"1+1\\\"\",\"signature\":\"SIG+/=abc\"}") != NULL);
    CHECK(strstr(m2, "{\"type\":\"text\",\"text\":\"\xe4\xbd\xa0\xe5\xa5\xbd \xf0\x9f\x98\x80\\n\"}") != NULL);
    CHECK(strstr(m2, "{\"type\":\"tool_use\",\"id\":\"toolu_01\",\"name\":\"run\",\"input\":{\"code\": \"g = (g or 0) + 1\\nprint(1+1)\\nreturn 'x', g\"}}") != NULL);
    CHECK(strstr(m2, "{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_01\",\"content\":\"2\\n=> x\\t1\"},{\"type\":\"text\",\"text\":\"[harness] request 1 | context 1.5k tokens") != NULL);
    CHECK(strstr(events, "<THINK:Add \"1+1\">") != NULL || step < 64);    /* with a small step the delta is split, so check only with a large step */
    CHECK(strstr(events, "<CODE:g = (g or 0) + 1\nprint(1+1)\nreturn 'x', g><RESULT:2\n=> x\t1>") != NULL);
    CHECK(strstr(events, "<ERROR") == NULL);
    ag_stats(A, &st);
    CHECK(st.requests == 2 && st.messages == 4);
    CHECK(st.in_tokens == 2600 && st.out_tokens == 45 && st.cache_write_tokens == 500);
    /* 1000×4000 + 500×5000 + 40×20000 + 1600×4000 + 5×20000 nano-dollars */
    CHECK(st.spent_nusd == 4000000 + 2500000 + 800000 + 6400000 + 100000);
    CHECK(st.context_tokens == 1605);

    /* next sentence: it carries the metering line of the last request; the global variable g is still there */
    CHECK(ag_turn(A, "more", 4) == 0);
    m3 = messages_of(2, &l3);
    CHECK(l3 > l2 && memcmp(m2, m3, l2 - 1) == 0);
    CHECK(strstr(m3, "{\"type\":\"text\",\"text\":\"more\"},{\"type\":\"text\",\"text\":\"[harness] request 2 |") != NULL);
    ag_close(A);
    free(r1);
    free(r2);
    free(r3);
}

/* The API report dropped the thinking block: later requests no longer carry it */
static void test_dropped(void)
{
    ag_Agent *A = open_agent();
    char *r1 = chunked(SSE_TOOL, 200);
    static const char R2[] =
        "HTTP/1.1 200 OK\r\n\r\n"
        EV("message_start", "{\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":9},\"input_transformations\":["
                            "{\"type\":\"thinking_dropped\",\"path\":\"messages.1.content.0\",\"reason\":\"prefix_binding_mismatch\"},"
                            "{\"type\":\"something_new\",\"path\":\"messages.0.content.0\"}]}}")
        EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"ok\"}}")
        EV("content_block_stop", "{\"type\":\"content_block_stop\",\"index\":0}")
        EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":2}}")
        EV("message_stop", "{\"type\":\"message_stop\"}");
    char *r3 = chunked(SSE_TEXT("three", 10, 2), 80);
    const char *m;
    size_t l;
    ag_Stats st;
    net_reset(4096);
    net_add(r1);
    net_add(R2);
    net_add(r3);
    CHECK(A != NULL && ag_turn(A, "a", 1) == 0);
    m = messages_of(1, &l);
    CHECK(strstr(m, "SIG+/=abc") != NULL);
    CHECK(strstr(events, "<STATUS:the API discarded 1 earlier thinking block(s)") != NULL && strstr(events, "<TEXT:ok>") != NULL);
    CHECK(ag_turn(A, "b", 1) == 0);
    m = messages_of(2, &l);
    CHECK(strstr(m, "SIG+/=abc") == NULL && strstr(m, "\"thinking\"") == NULL);
    CHECK(strstr(m, "{\"role\":\"assistant\",\"content\":[{\"type\":\"text\",\"text\":\"\xe4\xbd\xa0\xe5\xa5\xbd") != NULL);
    CHECK(strstr(m, "\"type\":\"tool_use\",\"id\":\"toolu_01\"") != NULL);
    ag_stats(A, &st);
    CHECK(st.thinking_dropped == 1 && st.messages == 6);
    ag_close(A);
    free(r1);
    free(r3);
}

static void test_errors(void)
{
    ag_Agent *A = open_agent();
    char *ok = chunked(SSE_TEXT("fine", 10, 2), 50);
    char *bad_input = chunked(SSE_RUN("\"{\\\"code\\\": \\\"print(1\"", 10), 64);     /* half a JSON */
    char *cut = chunked(SSE_TEXT("partial", 10, 2), 64);
    static const char overloaded[] = "HTTP/1.1 529 Overloaded\r\nContent-Type: application/json\r\nretry-after: 3\r\nContent-Length: 75\r\n\r\n"
                                     "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"Overloaded\"}}";
    static const char unauthorized[] = "HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\n\r\n"
                                       "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}";
    static const char midstream[] = "HTTP/1.1 200 OK\r\n\r\n"
                                    EV("message_start", "{\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":5}}}")
                                    EV("error", "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"busy\"}}");
    size_t l;
    const char *m;
    ag_Stats st;

    CHECK(A != NULL);
    CHECK(strlen(strstr(overloaded, "\r\n\r\n") + 4) == 75);
    /* 529 -> wait for retry-after -> success */
    net_reset(4096);
    net_add(overloaded);
    net_add(ok);
    CHECK(ag_turn(A, "q1", 2) == 0);
    CHECK(net.opens == 2 && net.slept_ms > 2000 && net.slept_ms <= 3000);    /* the wait is in steps; the test clock also moves at each reading */
    CHECK(strstr(events, "<STATUS:request failed (HTTP 529 overloaded_error: Overloaded); retrying in 3 s>") != NULL);
    CHECK(strstr(events, "<TEXT:fine>") != NULL);

    /* 401 is not retried; the failed sentence does not stay in the context */
    net_reset(4096);
    net_add(unauthorized);
    CHECK(ag_turn(A, "q2", 2) < 0);
    CHECK(net.opens == 1 && strstr(events, "<ERROR:HTTP 401 authentication_error: invalid x-api-key>") != NULL);
    ag_stats(A, &st);
    CHECK(st.messages == 2);

    /* error in the middle of the stream, truncated response: both are retried */
    cut[strlen(cut) - 40] = 0;
    net_reset(4096);
    net_add(midstream);
    net_add(cut);
    net_add(ok);
    CHECK(ag_turn(A, "q3", 2) == 0);
    CHECK(net.opens == 3 && strstr(events, "retrying") != NULL);
    ag_stats(A, &st);
    CHECK(st.messages == 4 && st.requests == 2);

    /* the tool input is not complete JSON: do not run it, return an error result, record an empty object in the history */
    net_reset(4096);
    net_add(bad_input);
    net_add(ok);
    CHECK(ag_turn(A, "q4", 2) == 0);
    m = messages_of(1, &l);
    CHECK(strstr(m, "\"name\":\"run\",\"input\":{}}") != NULL);
    CHECK(strstr(m, "\"content\":\"not run: the tool input was not valid JSON") != NULL && strstr(m, "\"is_error\":true") != NULL);

    /* cannot connect */
    net_reset(4096);
    CHECK(ag_turn(A, "q5", 2) < 0);
    CHECK(strstr(events, "<ERROR:cannot connect to api.anthropic.com>") != NULL);

    /* a refusal of the first request of a turn: the sentence goes out of the conversation again, and the harness note stays */
    {
        static const char refusal_body[] =
            "HTTP/1.1 200 OK\r\n\r\n"
            EV("message_start", "{\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":5,\"output_tokens\":-7}}}")
            EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"refusal\"},\"usage\":{\"output_tokens\":-3}}")
            EV("message_stop", "{\"type\":\"message_stop\"}");
        static const char unauthorized_wait[] = "HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\nretry-after: 2\r\n\r\n"
                                                "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}";
        int before;
        int64_t spent;
        ag_stats(A, &st);
        before = st.messages;
        spent = st.spent_nusd;
        ag_note(A, "note for the model", 18);
        net_reset(4096);
        net_add(refusal_body);
        CHECK(ag_turn(A, "refuse me", 9) < 0);
        CHECK(strstr(events, "stop_reason: refusal") != NULL);
        ag_stats(A, &st);
        CHECK(st.messages == before && A->note.len > 0);
        CHECK(st.spent_nusd >= spent);          /* a negative token count in a reply does not lower the cost */
        /* a status that does not permit a new try stays that way with a retry-after header */
        net_reset(4096);
        net_add(unauthorized_wait);
        net_add(ok);
        CHECK(ag_turn(A, "q6", 2) < 0 && net.opens == 1);
        /* sleep with the largest integer: stops at the time limit, no overflow */
        CHECK(ag_script_exec(A, "sleep(math.maxinteger)", 22, "s", 40, NULL, 0) == 1);
        /* at the spending cap, the new sentence is not stored */
        ag_stats(A, &st);
        before = st.messages;
        A->st.spent_nusd = A->cfg.spend_cap_nusd;
        net_reset(4096);
        net_add(ok);
        CHECK(ag_turn(A, "q7", 2) < 0 && net.opens == 0 && strstr(events, "spending cap reached") != NULL);
        ag_stats(A, &st);
        CHECK(st.messages == before);
    }
    ag_close(A);
    free(ok);
    free(bad_input);
    free(cut);
}

/* A reply that makes no progress, a reply without a stop reason, and thinking blocks that cannot go back to the API */
#define PING EV("ping", "{\"type\":\"ping\"}")
#define PING5 PING PING PING PING PING
#define PING40 PING5 PING5 PING5 PING5 PING5 PING5 PING5 PING5
#define MSG_START EV("message_start", "{\"type\":\"message_start\",\"message\":{\"model\":\"claude-opus-5-5\",\"usage\":{\"input_tokens\":10,\"output_tokens\":1}}}")
#define TEXT_START(i) EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":" #i ",\"content_block\":{\"type\":\"text\",\"text\":\"\"}}")
#define TEXT_DELTA(i, text) EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":" #i ",\"delta\":{\"type\":\"text_delta\",\"text\":\"" text "\"}}")
#define THINK_START(i) EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":" #i ",\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"\"}}")
#define THINK_DELTA(i, text) EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":" #i ",\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"" text "\"}}")
#define SIGNATURE(i, sig) EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":" #i ",\"delta\":{\"type\":\"signature_delta\",\"signature\":\"" sig "\"}}")
#define BLOCK_STOP(i) EV("content_block_stop", "{\"type\":\"content_block_stop\",\"index\":" #i "}")
#define MSG_END(reason) EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"" reason "\"},\"usage\":{\"output_tokens\":5}}") \
                        EV("message_stop", "{\"type\":\"message_stop\"}")
static void test_stall(void)
{
    /* the model said a part, then the server sends keep-alive events only, without an end */
    static const char stalled[] = "HTTP/1.1 200 OK\r\n\r\n" MSG_START TEXT_START(0) TEXT_DELTA(0, "half") PING40;
    /* keep-alive events before the first event of the reply: the time limit starts at the first data, not at the first event */
    static const char stalled_start[] = "HTTP/1.1 200 OK\r\n\r\n" PING40;
    char *ok = chunked(SSE_TEXT("fine", 10, 2), 50);
    /* many keep-alive events, but never for a long time without an event of the reply between them. One of these
     * events has no text: the server sends such events while the model thinks. */
    char *slow = chunked(MSG_START THINK_START(0) PING5 THINK_DELTA(0, "") PING5 THINK_DELTA(0, "") PING5 THINK_DELTA(0, "Plan")
                         PING5 SIGNATURE(0, "SIGSLOW") BLOCK_STOP(0) PING5 TEXT_START(1) PING5 TEXT_DELTA(1, "slow ")
                         PING5 TEXT_DELTA(1, "answer") PING5 BLOCK_STOP(1) PING5 MSG_END("end_turn"), 4096);
    char *pings = chunked(MSG_START TEXT_START(0) PING40 TEXT_DELTA(0, "late") BLOCK_STOP(0) MSG_END("end_turn"), 4096);
    static const char no_reason[] = "HTTP/1.1 200 OK\r\n\r\n" MSG_START TEXT_START(0) TEXT_DELTA(0, "no reason") BLOCK_STOP(0)
                                    EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{},\"usage\":{\"output_tokens\":5}}")
                                    EV("message_stop", "{\"type\":\"message_stop\"}");
    static const char null_reason[] = "HTTP/1.1 200 OK\r\n\r\n" MSG_START TEXT_START(0) TEXT_DELTA(0, "null reason") BLOCK_STOP(0)
                                      EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":null},\"usage\":{\"output_tokens\":5}}")
                                      EV("message_stop", "{\"type\":\"message_stop\"}");
    /* the reply got to max_tokens in the thinking: the block has no signature */
    char *cut_think = chunked(MSG_START THINK_START(0) THINK_DELTA(0, "Long plan") BLOCK_STOP(0) MSG_END("max_tokens"), 4096);
    /* the same, and the stream has no stop event for the block */
    char *cut_open = chunked(MSG_START THINK_START(0) THINK_DELTA(0, "Open plan") MSG_END("max_tokens"), 4096);
    /* a block without a signature before a text block and a tool call that are complete */
    char *unsigned_tool = chunked(MSG_START THINK_START(0) THINK_DELTA(0, "Unsigned") BLOCK_STOP(0) TEXT_START(1) TEXT_DELTA(1, "I look.") BLOCK_STOP(1)
                                  EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_u\",\"name\":\"run\",\"input\":{}}}")
                                  EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"code\\\": \\\"return 5\\\"}\"}}")
                                  BLOCK_STOP(2) MSG_END("tool_use"), 4096);
    /* a block with a signature and no text is correct (the summary can be absent): it stays */
    char *empty_signed = chunked(MSG_START THINK_START(0) THINK_DELTA(0, "") SIGNATURE(0, "SIGEMPTY") BLOCK_STOP(0) TEXT_START(1) TEXT_DELTA(1, "done")
                                 BLOCK_STOP(1) MSG_END("end_turn"), 4096);
    ag_Agent *A;
    ag_Stats st;
    size_t l;
    const char *m;

    /* ---- a reply with keep-alive events only ---- */
    test_stall_ms = 15000;
    A = open_agent();
    CHECK(A != NULL);
    /* Each read gives 30 bytes at most and takes one second: a keep-alive event (35 bytes) comes each 1.2 seconds, and
     * the longest event of a reply needs 5 seconds. */
    read_wait_ms = 1000;
    net_reset(30);
    net_add(stalled);
    net_add(ok);
    CHECK(ag_turn(A, "q1", 2) == 0);
    CHECK(net.opens == 2);
    CHECK(strstr(events, "<STATUS:request failed (the reply stalled: only keep-alive events for 1") != NULL);
    CHECK(strstr(events, "<TEXT:fine>") != NULL);
    ag_stats(A, &st);
    CHECK(st.messages == 2 && st.requests == 1);        /* the part of the stalled reply is not in the history */
    m = messages_of(1, &l);
    CHECK(strstr(m, "half") == NULL);

    net_reset(30);
    net_add(stalled_start);
    net_add(ok);
    CHECK(ag_turn(A, "q2", 2) == 0);
    CHECK(net.opens == 2 && strstr(events, "the reply stalled") != NULL);

    /* events of the reply between the keep-alive events: no stall, although the full reply takes much longer than the limit */
    net_reset(30);
    net_add(slow);
    CHECK(ag_turn(A, "q3", 2) == 0);
    CHECK(net.opens == 1 && strstr(events, "stalled") == NULL);
    CHECK(strstr(events, "<THINK:Plan>") != NULL && strstr(events, "<TEXT:slow ><TEXT:answer>") != NULL);
    ag_close(A);

    /* the default limit is 5 minutes: 40 seconds of keep-alive events are not a stall */
    test_stall_ms = 0;
    A = open_agent();
    net_reset(30);
    net_add(pings);
    CHECK(ag_turn(A, "q4", 2) == 0);
    CHECK(net.opens == 1 && strstr(events, "<TEXT:late>") != NULL && strstr(events, "stalled") == NULL);
    read_wait_ms = 0;

    /* ---- a reply that ends without a stop reason: a new try, and the reply does not go into the history ---- */
    net_reset(4096);
    net_add(no_reason);
    net_add(null_reason);
    net_add(ok);
    CHECK(ag_turn(A, "q5", 2) == 0);
    CHECK(net.opens == 3);
    CHECK(strstr(events, "<STATUS:request failed (reply ended without a stop reason); retrying in 2 s>") != NULL);
    m = messages_of(2, &l);
    CHECK(strstr(m, "no reason") == NULL && strstr(m, "null reason") == NULL);
    ag_stats(A, &st);
    CHECK(st.messages == 4);
    ag_close(A);

    /* ---- thinking blocks without a signature ---- */
    A = open_agent();
    net_reset(4096);
    net_add(cut_think);
    CHECK(ag_turn(A, "think long", 10) == 0);
    CHECK(strstr(events, "<THINK:Long plan><THINK_END:>") != NULL);         /* the person saw the summary */
    CHECK(strstr(events, "<STATUS:the reply stopped with stop_reason: max_tokens>") != NULL);
    ag_stats(A, &st);
    CHECK(st.messages == 1 && st.requests == 1);        /* the reply had no block that can go back: no assistant message */
    net_reset(4096);
    net_add(cut_open);
    CHECK(ag_turn(A, "again", 5) == 0);
    CHECK(strstr(events, "<THINK:Open plan><THINK_END:>") != NULL);
    m = messages_of(0, &l);
    CHECK(strstr(m, "thinking") == NULL && strstr(m, "signature") == NULL);
    CHECK(strstr(m, "think long") != NULL && strstr(m, "again") != NULL);
    ag_stats(A, &st);
    CHECK(st.messages == 1);
    /* the blocks after it stay, and the tool call runs */
    net_reset(4096);
    net_add(unsigned_tool);
    net_add(empty_signed);
    CHECK(ag_turn(A, "look", 4) == 0);
    CHECK(strstr(events, "<THINK:Unsigned>") != NULL && strstr(events, "<RESULT:=> 5>") != NULL);
    m = messages_of(1, &l);
    CHECK(strstr(m, "Unsigned") == NULL && strstr(m, "\"signature\":\"\"") == NULL);
    CHECK(strstr(m, "{\"role\":\"assistant\",\"content\":[{\"type\":\"text\",\"text\":\"I look.\"},{\"type\":\"tool_use\",\"id\":\"toolu_u\"") != NULL);
    /* a signature without text: the block is correct and goes back unchanged */
    net_reset(4096);
    net_add(ok);
    CHECK(ag_turn(A, "last", 4) == 0);
    m = messages_of(0, &l);
    CHECK(strstr(m, "[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"SIGEMPTY\"},{\"type\":\"text\",\"text\":\"done\"}]") != NULL);
    ag_close(A);

    free(ok);
    free(slow);
    free(pings);
    free(cut_think);
    free(cut_open);
    free(unsigned_tool);
    free(empty_signed);
}

static void test_context(void)
{
    ag_Agent *A = (result_limit = 1200, open_agent());
    char *t1 = chunked(SSE_TEXT("one", 10, 2), 80), *t2 = chunked(SSE_TEXT("two", 10, 2), 80);
    /* the script looks at and edits the context by itself */
    char *drop = chunked(SSE_RUN("\"{\\\"code\\\": \\\"local n = ctx.count() local ok1, e1 = pcall(ctx.drop, 1, 1) local ok2, e2 = pcall(ctx.drop, n) "
                                 "local left = ctx.drop(1, 2) print(n, ok1, ok2, left) print(e1) print(e2) print(ctx.list())\\\"}\"", 30), 80);
    char *big = chunked(SSE_RUN("\"{\\\"code\\\": \\\"for i = 1, 100 do print(i, 'xxxxxxxxxx') end\\\"}\"", 30), 80);
    char *slow = chunked(SSE_RUN("\"{\\\"code\\\": \\\"local ok = pcall(function() while true do end end) print('not reached')\\\", \\\"timeout_ms\\\": 50}\"", 30), 80);
    char *compact = chunked(SSE_RUN("\"{\\\"code\\\": \\\"ctx.compact('The person asked two things; both are done.') return 'bye'\\\"}\"", 30), 80);
    char *t3 = chunked(SSE_TEXT("three", 10, 2), 80), *t4 = chunked(SSE_TEXT("four", 10, 2), 80), *t5 = chunked(SSE_TEXT("five", 10, 2), 80),
         *t6 = chunked(SSE_TEXT("six", 10, 2), 80);
    const char *m;
    size_t l;
    ag_Stats st;

    CHECK(A != NULL);
    net_reset(4096);
    net_add(t1);
    net_add(t2);
    CHECK(ag_turn(A, "first", 5) == 0 && ag_turn(A, "second", 6) == 0);
    net_reset(4096);
    net_add(drop);
    net_add(t3);
    CHECK(ag_turn(A, "third", 5) == 0);
    /* 6 messages before the deletion (3 questions, 2 answers, the answer in progress); deleting only #1 would start with assistant -> refused; the last cannot go; after deleting 1..2, 4 remain */
    CHECK(strstr(events, "<RESULT:6\tfalse\tfalse\t4\n") != NULL);
    CHECK(strstr(events, "cannot drop: the first remaining message must be a user message") != NULL);
    CHECK(strstr(events, "cannot drop: the last message is the one you are answering now") != NULL);
    CHECK(strstr(events, "\n1 user ") != NULL && strstr(events, "bytes: second [harness] request 1") != NULL);
    CHECK(strstr(events, "\n4 assistant ") != NULL && strstr(events, "bytes: [run] local n = ctx.count()") != NULL);
    m = messages_of(1, &l);
    CHECK(strncmp(m, "[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"second\"}", 58) == 0);
    ag_stats(A, &st);
    CHECK(st.messages == 6);

    /* output too long: keep the head and the tail */
    net_reset(4096);
    net_add(big);
    net_add(t4);
    CHECK(ag_turn(A, "fourth", 6) == 0);
    CHECK(strstr(events, "<RESULT:1\txxxxxxxxxx\n2\txxxxxxxxxx\n") != NULL && strstr(events, " bytes omitted ...]\n") != NULL &&
          strstr(events, "100\txxxxxxxxxx\n>") != NULL);

    /* timeout: pcall of the script cannot catch it */
    net_reset(4096);
    net_add(slow);
    net_add(t5);
    CHECK(ag_turn(A, "fifth", 5) == 0);
    CHECK(strstr(events, "<RESULT:stopped: time limit exceeded (50 ms)>") != NULL);
    m = messages_of(1, &l);
    CHECK(strstr(m, "\"content\":\"stopped: time limit exceeded (50 ms)\",\"is_error\":true}") != NULL);

    /* compaction: the next request has only one message */
    net_reset(4096);
    net_add(compact);
    net_add(t6);
    CHECK(ag_turn(A, "sixth", 5) == 0);
    CHECK(strstr(events, "<STATUS:context compacted at the model's request>") != NULL);
    m = messages_of(1, &l);
    CHECK(strncmp(m, "[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"[harness] The conversation was replaced by your summary", 100) == 0);
    CHECK(strstr(m, "The person asked two things; both are done.\\n\\n[harness] Result of the script that asked for the compaction:\\n=> bye\\n\"}") != NULL);
    CHECK(strstr(m, "\"role\":\"assistant\"") == NULL);
    ag_stats(A, &st);
    CHECK(st.messages == 2);

    /* The request after a compaction fails. The summary is all that is left of the conversation, so it must stay.
     * (With a new conversation the summary is message 1, where the sentence of the person was.) */
    ag_reset(A);
    net_reset(4096);
    net_add(compact);
    CHECK(ag_turn(A, "compact now", 11) == -1);
    ag_stats(A, &st);
    CHECK(st.messages == 1 && A->msgs[0].role == 'u' && strstr(A->msgs[0].json, "The person asked two things; both are done.") != NULL);
    /* and in a new conversation, a request that fails at the start of a turn still removes the new sentence */
    ag_reset(A);
    net_reset(4096);
    CHECK(ag_turn(A, "again", 5) == -1);
    ag_stats(A, &st);
    CHECK(st.messages == 0);

    /* ctx.compact from a script outside a turn does nothing to the next turn, and ag_reset forgets it */
    {
        char out[64];
        char *tool = chunked(SSE_RUN("\"{\\\"code\\\": \\\"return 7\\\"}\"", 30), 80);
        ag_reset(A);
        CHECK(ag_script_exec(A, "ctx.compact('a stale summary, from a boot script')", 50, "boot/x.lua", 1000, out, sizeof out) == 0);
        CHECK(A->compact != NULL);
        net_reset(4096);
        net_add(tool);
        net_add(t6);
        CHECK(ag_turn(A, "hello", 5) == 0);
        ag_stats(A, &st);
        CHECK(st.messages == 4 && A->compact == NULL && strstr(events, "context compacted") == NULL);
        free(tool);
    }
    ag_close(A);
    free(t1), free(t2), free(t3), free(t4), free(t5), free(t6), free(drop), free(big), free(slow), free(compact);
}

/* ---- Session text, function list, harness note, script marks ---- */
static int session_calls;
static size_t session_text(void *ud, char *buf, size_t cap)
{
    (void)ud;
    session_calls++;
    return (size_t)snprintf(buf, cap, "Memory index, version %d: \"quoted\"\n- line", session_calls);
}

static char marks[512];
static void script_mark(void *ud, const char *code, size_t len, const char *chunkname)
{
    size_t l = strlen(marks);
    (void)ud;
    if (code)
        snprintf(marks + l, sizeof marks - l, "<%s:%.*s>", chunkname, (int)len, code);
    else
        snprintf(marks + l, sizeof marks - l, "<end>");
}

/* text range of the system prompt (the JSON string, with its quotes) in the request body */
static const char *system_of(int i, size_t *len)
{
    size_t bl;
    const char *b = body_of(i, &bl), *v = NULL, *ve = NULL, *t = NULL, *te = NULL;
    CHECK(agj_get(b, b + bl, "system", &v, &ve));
    v = v ? agj_first(v, ve) : NULL;
    CHECK(v && agj_get(v, ve, "text", &t, &te));
    *len = t ? (size_t)(te - t) : 0;
    return t;
}

static void test_session(void)
{
    ag_Config c;
    ag_Agent *A;
    char *run = chunked(SSE_RUN("\"{\\\"code\\\": \\\"return 7\\\"}\"", 30), 80);
    char *t1 = chunked(SSE_TEXT("one", 10, 2), 80), *t2 = chunked(SSE_TEXT("two", 10, 2), 80), *t3 = chunked(SSE_TEXT("three", 10, 2), 80);
    static const char unauthorized[] = "HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\n\r\n"
                                       "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}";
    const char *s1, *s2, *m;
    char *copy;
    size_t n1, n2, l;

    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.event = on_event;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.platform = "test rig.";
    c.session_text = session_text;
    c.script_mark = script_mark;
    A = ag_open(&c);
    CHECK(A != NULL);
    CHECK(session_calls == 0);          /* the session text is read when a conversation starts, not when the agent opens */

    /* first conversation: the note goes in front of the sentence, one time; the system prompt has the function list and the session text */
    ag_note(A, "replaced", 8);
    ag_note(A, "the board reset \"hard\"", 22);
    net_reset(4096);
    net_add(run);
    net_add(t1);
    marks[0] = 0;
    CHECK(ag_turn(A, "hello", 5) == 0);
    CHECK(session_calls == 1);
    s1 = system_of(0, &n1);
    copy = malloc(n1 + 1);
    memcpy(copy, s1, n1);
    copy[n1] = 0;
    CHECK(strstr(copy, "Device: test rig.\\n\\nYou have one tool") != NULL);
    CHECK(strstr(copy, "for the first time:\\nhelp([name]), millis(), sleep(ms), see(data), on_fail(fn)\\nctx.list(), ctx.get(i [, limit]), ctx.count(), ") != NULL);
    CHECK(strstr(copy, "ctx.stats()\\ntask.every(ms, fn [, name [, limit_ms]]), task.after(") != NULL);
    CHECK(strstr(copy, "task.log([clear])\\n\\nBackground tasks: ") != NULL);
    {
        static const char tail[] = "Markdown.\\n\\nMemory index, version 1: \\\"quoted\\\"\\n- line\"";
        CHECK(n1 > sizeof tail && strcmp(copy + n1 - (sizeof tail - 1), tail) == 0);
    }
    s2 = system_of(1, &n2);
    CHECK(n2 == n1 && memcmp(s2, copy, n1) == 0);       /* the same bytes in each request of the conversation */
    m = messages_of(0, &l);
    CHECK(strncmp(m, "[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"[harness] the board reset \\\"hard\\\"\"},"
                     "{\"type\":\"text\",\"text\":\"hello\"}]}]", l) == 0);
    CHECK(strcmp(marks, "<run:return 7><end>") == 0);

    /* second sentence: the same system prompt (the session text is not read again), and no note */
    net_reset(4096);
    net_add(t2);
    CHECK(ag_turn(A, "more", 4) == 0);
    CHECK(session_calls == 1);
    s2 = system_of(0, &n2);
    CHECK(n2 == n1 && memcmp(s2, copy, n1) == 0);
    m = messages_of(0, &l);
    CHECK(strstr(m, "\"text\":\"more\"") != NULL && strstr(m + 100, "the board reset") == NULL);

    /* a new conversation reads the session text again. A note stays when the request fails, and goes out with the next one */
    ag_reset(A);
    ag_note(A, "second note", 11);
    net_reset(4096);
    net_add(unauthorized);
    CHECK(ag_turn(A, "x", 1) < 0);
    net_reset(4096);
    net_add(t3);
    CHECK(ag_turn(A, "again", 5) == 0);
    s2 = system_of(0, &n2);
    {       /* built again for the failed sentence and for this one */
        static const char tail[] = "version 3: \\\"quoted\\\"\\n- line\"";
        CHECK(session_calls == 3 && n2 > sizeof tail && strncmp(s2 + n2 - (sizeof tail - 1), tail, sizeof tail - 1) == 0);
    }
    m = messages_of(0, &l);
    CHECK(strncmp(m, "[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"[harness] second note\"},{\"type\":\"text\",\"text\":\"again\"}]}]", l) == 0);
    net_reset(4096);
    net_add(t3);
    CHECK(ag_turn(A, "last", 4) == 0);
    m = messages_of(0, &l);
    CHECK(strstr(m, "\"text\":\"last\"") != NULL && strstr(m + 100, "second note") == NULL);

    /* ag_script_exec is marked too, with its chunk name; a note of length 0 removes the note */
    marks[0] = 0;
    CHECK(ag_script_exec(A, "x = 1", 5, "boot/a.lua", 1000, NULL, 0) == 0);
    CHECK(strcmp(marks, "<boot/a.lua:x = 1><end>") == 0);
    ag_note(A, "never sent", 10);
    ag_note(A, "", 0);
    net_reset(4096);
    net_add(t1);
    CHECK(ag_turn(A, "end", 3) == 0);
    m = messages_of(0, &l);
    CHECK(strstr(m, "never sent") == NULL);
    ag_close(A);
    free(copy);
    free(run), free(t1), free(t2), free(t3);
}

/* ---- Background tasks ---- */
static const char *run(ag_Agent *A, const char *code)
{
    static char out[2048];
    out[0] = 0;
    ag_script_exec(A, code, strlen(code), "t", 2000, out, sizeof out);
    return out;
}

static void test_tasks(void)
{
    ag_Config c;
    ag_Agent *A;
    char *t1 = chunked(SSE_TEXT("one", 10, 2), 80), *t2 = chunked(SSE_TEXT("two", 10, 2), 80), *t3 = chunked(SSE_TEXT("three", 10, 2), 80);
    char *stop = chunked(SSE_RUN("\"{\\\"code\\\": \\\"task.stop('tick') return 2\\\"}\"", 30), 80);
    char *late = chunked(SSE_RUN("\"{\\\"code\\\": \\\"task.after(10, function() error('too late') end, 'late') sleep(200) return 1\\\"}\"", 30), 80);
    const char *m, *o;
    size_t l;
    int next;

    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.event = on_event;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.script_mark = script_mark;
    A = ag_open(&c);
    CHECK(A != NULL);
    CHECK(ag_tasks_run(A) == -1 && ag_tasks_count(A) == 0);

    /* a periodic task: not before its time; one run when it is due; missed periods are not run later */
    CHECK(strcmp(run(A, "n = 0 return task.every(100, function() n = n + 1 print('tick', n) end, 'tick')"), "=> 1") == 0);
    next = ag_tasks_run(A);
    CHECK(next > 0 && next <= 100 && strcmp(run(A, "return n"), "=> 0") == 0);
    net.clock += 150;
    marks[0] = 0;
    next = ag_tasks_run(A);
    CHECK(next >= 0 && next <= 100 && strcmp(run(A, "return n"), "=> 1") == 0);    /* 0: the test clock moves at each reading */
    CHECK(strncmp(marks, "<task:background task \"tick\"><end>", 34) == 0);     /* the platform sees which task runs */
    net.clock += 1000;
    ag_tasks_run(A);
    ag_tasks_run(A);
    CHECK(strcmp(run(A, "return n"), "=> 2") == 0);
    /* what a task prints goes to the log, with its name; not to the result of a script */
    CHECK(strcmp(run(A, "return task.log(true)"), "=> tick: tick\t1\ntick: tick\t2\n") == 0);
    CHECK(strcmp(run(A, "return task.log()"), "=> ") == 0);
    o = run(A, "return task.list()");
    CHECK(strncmp(o, "=> 1 tick: every 100 ms, limit 1000 ms, runs 2, last run took ", 62) == 0);

    /* a script without sleep() keeps the tasks waiting; sleep() lets them run */
    CHECK(strcmp(run(A, "n = 0 local t = millis() while millis() - t < 400 do end return n"), "=> 0") == 0);
    CHECK(strcmp(run(A, "n = 0 sleep(450) return n >= 3 and n <= 5"), "=> true") == 0);

    /* a one-time task runs one time and is gone; the same name replaces a task; stop by name and by id */
    run(A, "task.stop('tick') once = 0 task.after(50, function() once = once + 1 end)");
    CHECK(ag_tasks_count(A) == 1);
    net.clock += 60;
    ag_tasks_run(A);
    net.clock += 60;
    CHECK(ag_tasks_run(A) == -1 && ag_tasks_count(A) == 0);
    CHECK(strcmp(run(A, "return once, __tasks[2]"), "=> 1\tnil") == 0);
    CHECK(strcmp(run(A, "a, b = 0, 0 task.every(50, function() a = a + 1 end, 'x') local id = task.every(50, function() b = b + 1 end, 'x') "
                        "return id, task.stop('nothing'), task.stop(99)"), "=> 4\tfalse\tfalse") == 0);
    CHECK(ag_tasks_count(A) == 1);
    net.clock += 60;
    ag_tasks_run(A);
    CHECK(strcmp(run(A, "return a, b, task.stop(4), task.stop(4)"), "=> 0\t1\ttrue\tfalse") == 0);

    /* a task can stop itself, and register its own name again */
    run(A, "s = 0 task.every(20, function() s = s + 1 task.stop('self') end, 'self') "
           "r = 0 task.every(20, function() r = r + 1 if r == 1 then task.every(20, function() r = r + 10 end, 're') end end, 're')");
    net.clock += 30;
    ag_tasks_run(A);
    net.clock += 30;
    ag_tasks_run(A);
    net.clock += 30;
    ag_tasks_run(A);
    CHECK(strcmp(run(A, "return s, r"), "=> 1\t21") == 0);
    CHECK(ag_tasks_count(A) == 1);
    run(A, "task.stop('re')");

    /* bad arguments */
    CHECK(strstr(run(A, "task.every(5, print)"), "the period is 10 to") != NULL);
    CHECK(strstr(run(A, "task.every(50, 'x')"), "argument 2 must be a function") != NULL);
    CHECK(strstr(run(A, "task.every(50, print, 'a b')"), "a task name can contain only") != NULL);
    CHECK(strstr(run(A, "task.after(50, print, 'n', 20000)"), "the time limit of one run is 1 to 10000 ms") != NULL);
    CHECK(strstr(run(A, "for i = 1, 17 do task.after(100000, print) end"), "there are already 16 tasks") != NULL);
    run(A, "for i = 1, 200 do task.stop(i) end");
    CHECK(ag_tasks_count(A) == 0);

    /* an error and a time limit stop a task; the functions that change the context are refused in a task */
    run(A, "task.every(20, function() error('boom') end, 'bad') task.every(20, function() while true do end end, 'spin', 30) "
           "task.after(20, function() d1, d2 = pcall(ctx.drop, 1) c1, c2 = pcall(ctx.compact, 'a long enough summary text') end, 'ctx')");
    net.clock += 30;
    ag_tasks_run(A);
    CHECK(ag_tasks_count(A) == 0);
    o = run(A, "return d1, d2, c1, c2");
    CHECK(strstr(o, "=> false\t") != NULL && strstr(o, "ctx.drop is not available in a background task\tfalse\t") != NULL);
    o = run(A, "return task.log(true)");
    CHECK(strstr(o, "Background task \"bad\" was stopped: error: t:1: boom\n") != NULL);
    CHECK(strstr(o, "Background task \"spin\" was stopped: time limit exceeded (30 ms)\n") != NULL);

    /* the next message tells the model, one time. The meter line counts the tasks. Tasks run while the request waits. */
    run(A, "n = 0 task.every(100, function() n = n + 1 end, 'tick')");
    read_agent = A;
    net_reset(64);
    net_add(t1);
    CHECK(ag_turn(A, "hello", 5) == 0);
    read_agent = NULL;
    m = messages_of(0, &l);
    CHECK(strncmp(m, "[{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"[harness] Background task \\\"bad\\\" was stopped: error: t:1: boom\\n"
                     "Background task \\\"spin\\\" was stopped: time limit exceeded (30 ms)\"},{\"type\":\"text\",\"text\":\"hello\"}]}]", l) == 0);
    CHECK(strcmp(run(A, "return n > 3"), "=> true") == 0);
    net_reset(4096);
    net_add(late);
    net_add(t2);
    CHECK(ag_turn(A, "more", 4) == 0);
    m = messages_of(0, &l);
    CHECK(strstr(m, "was stopped") == strstr(m, "was stopped: error: t:1: boom") && strstr(strstr(m, "spin") + 10, "was stopped") == NULL);
    CHECK(strstr(m, "| background tasks: 1\"}") != NULL);
    /* a task that fails while a tool script sleeps: the line comes with the result of that script */
    m = messages_of(1, &l);
    CHECK(strstr(m, "\"content\":\"=> 1\"},{\"type\":\"text\",\"text\":\"[harness] Background task \\\"late\\\" was stopped: error: run:1: too late\"},"
                    "{\"type\":\"text\",\"text\":\"[harness] request ") != NULL);
    net_reset(4096);
    net_add(t3);
    CHECK(ag_turn(A, "end", 3) == 0);
    m = messages_of(0, &l);
    CHECK(strstr(strstr(m, "stopped: error: run:1: too late") + 8, "stopped: error: run:1: too late") == NULL);     /* not a second time */

    /* a new conversation keeps the tasks */
    ag_reset(A);
    CHECK(ag_tasks_count(A) == 1);
    /* the meter line counts the tasks when it is written: a script of the model stops the last task, and the line
     * that goes back with the result of that script shows no task any more */
    net_reset(4096);
    net_add(stop);
    net_add(t2);
    CHECK(ag_turn(A, "stop it", 7) == 0);
    m = messages_of(1, &l);
    CHECK(strstr(m, "\"content\":\"=> 2\"}") != NULL && strstr(strstr(m, "=> 2"), "[harness] request ") != NULL);
    CHECK(strstr(strstr(m, "=> 2"), "background tasks") == NULL);
    CHECK(ag_tasks_count(A) == 0);
    /* sleep() runs the tasks also when the value stack of the script is almost full. An error at that point must not leave
     * the harness in the state "a task is running" (all later print output would go to the task log). */
    {
        static const char deep[] = "task.every(10, function() ticks = (ticks or 0) + 1 end, 'tick') local function w(...) sleep(10) return 1 end local args, good, bad = {}, 0, 0 for i = 1, 240 do args[i] = i end local function deep(n, j, ...) local l0, l1, l2, l3, l4, l5, l6, l7, l8, l9, l10, l11, l12, l13, l14, l15, l16, l17, l18, l19, l20, l21, l22, l23, l24, l25, l26, l27, l28, l29, l30, l31, l32, l33, l34, l35, l36, l37, l38, l39, l40, l41, l42, l43, l44, l45, l46, l47, l48, l49, l50, l51, l52, l53, l54, l55, l56, l57, l58, l59, l60, l61, l62, l63, l64, l65, l66, l67, l68, l69, l70, l71, l72, l73, l74, l75, l76, l77, l78, l79, l80, l81, l82, l83, l84, l85, l86, l87, l88, l89, l90, l91, l92, l93, l94, l95, l96, l97, l98, l99, l100, l101, l102, l103, l104, l105, l106, l107, l108, l109, l110, l111, l112, l113, l114, l115, l116, l117, l118, l119, l120, l121, l122, l123, l124, l125, l126, l127, l128, l129, l130, l131, l132, l133, l134, l135, l136, l137, l138, l139, l140, l141, l142, l143, l144, l145, l146, l147, l148, l149 if n > 0 then return deep(n - 1, j, ...) end return w(table.unpack(args, 1, j)) end for k = 120, 160 do for j = 0, 6 do if pcall(deep, 5, j, table.unpack(args, 1, k)) then good = good + 1 else bad = bad + 1 end end end print(good > 0, bad > 0, ticks > 0)";
        char out[64];
        ag_script_exec(A, "task.stop('tick')", 17, "t", 1000, NULL, 0);
        ag_script_exec(A, deep, sizeof deep - 1, "deep", 120000, out, sizeof out);
        CHECK(strcmp(out, "true\ttrue\ttrue\n") == 0);
        CHECK(A->cur_task == 0);
        /* The way to a stack with no free slot: a native function gets its arguments with no stack check, and
         * "..." can fill the stack to the last slot. So sleep(10, ...) can start with a full stack. The task that is due
         * then cannot run; this must be an error of that sleep call only. (Before the correction, the harness stayed in
         * the state "a task is running" and the output of the script went to the task log.) */
        {
            static const char direct[] =
                "local args, bad = {}, 0 for i = 1, 1000 do args[i] = i end "
                "local function f(...) sleep(10, ...) end "
                "for k = 860, 900 do task.every(10, function() end, 'tick') sleep(10) "     /* a new task that is due at the next sleep */
                "if not pcall(f, table.unpack(args, 1, k)) then bad = bad + 1 end end "
                "task.stop('tick') print('still visible', bad > 0)";
            ag_script_exec(A, direct, sizeof direct - 1, "direct", 120000, out, sizeof out);
            CHECK(strcmp(out, "still visible\ttrue\n") == 0);
            CHECK(A->cur_task == 0);
        }
        CHECK(strcmp(run(A, "task.stop('tick') print('visible')"), "visible\n") == 0);
    }
    ag_close(A);
    free(t1), free(t2), free(t3), free(late), free(stop);
}

/* ---- What the user does while the model or a task works: interrupt, remove the tasks, say more ---- */
static ag_Agent *ctl_agent;
static int ctl_calls, ctl_interrupt_at, ctl_stop_at, ctl_stopped;
static int ctl_keep;            /* the stop is for a new sentence: the platform calls ag_keep_sentence before it reports the stop */
static int ctl_poll(void *ud)
{
    (void)ud;
    ctl_calls++;
    if (ctl_keep && ctl_interrupt_at > 0 && ctl_calls >= ctl_interrupt_at) {
        ag_keep_sentence(ctl_agent);
        ctl_keep = 0;
    }
    if (ctl_stop_at && ctl_calls == ctl_stop_at)
        ctl_stopped = ag_tasks_stop_all(ctl_agent);     /* the platform does this in its poll function */
    if (ctl_interrupt_at < 0)           /* interrupt as soon as a script runs */
        return ctl_agent->in_script;
    return ctl_interrupt_at && ctl_calls >= ctl_interrupt_at;
}

static const char *more_pending;
static int more_calls;
static size_t more_text(void *ud, char *buf, size_t cap)
{
    size_t n = more_pending ? strlen(more_pending) : 0;
    (void)ud;
    more_calls++;
    if (n > cap)
        n = cap;
    if (n)
        memcpy(buf, more_pending, n);
    more_pending = NULL;
    return n;
}

static int count_of(const char *hay, const char *needle)
{
    int n = 0;
    for (; (hay = strstr(hay, needle)) != NULL; hay += strlen(needle))
        n++;
    return n;
}

/* The lines that wait for the model, as a string (the buffer of the harness has no 0 at the end) */
static const char *tnote_of(ag_Agent *A)
{
    static char copy[2048];
    size_t n = A->tnote.len < sizeof copy - 1 ? A->tnote.len : sizeof copy - 1;
    if (n)
        memcpy(copy, A->tnote.p, n);
    copy[n] = 0;
    return copy;
}

/* Background tasks that wait for an event of the platform (task.on, ag_signal) */
static int sig_at, sig_calls;
static ag_Agent *sig_agent;
static int sig_poll(void *ud)
{
    (void)ud;
    if (sig_at && ++sig_calls == sig_at)
        ag_signal(sig_agent, "gpio4");      /* the platform signals from its poll function */
    return 0;
}

static void test_events(void)
{
    ag_Config c;
    ag_Agent *A;
    const char *o;
    int next;

    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.event = on_event;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.poll = sig_poll;
    sig_agent = A = ag_open(&c);
    CHECK(A != NULL);
    CHECK(ag_signal(A, "gpio4") == 0);      /* nobody waits: nothing occurs */

    /* without a signal the task never runs, and it gives no time to wait for */
    CHECK(strcmp(run(A, "n, m, other = 0, 0, 0 task.on('gpio5', function() other = other + 1 end, 'five') "
                        "return task.on('gpio4', function() n = n + 1 print('edge', n) end, 'edge')"), "=> 2") == 0);
    CHECK(ag_tasks_count(A) == 2 && ag_tasks_run(A) == -1);
    net.clock += 100000;
    CHECK(ag_tasks_run(A) == -1 && strcmp(run(A, "return n, other"), "=> 0\t0") == 0);
    o = run(A, "return task.list()");
    CHECK(strstr(o, "2 edge: on event gpio4, limit 1000 ms, runs 0, last run took 0 ms, waits for the event") != NULL);

    /* a signal: one run of the tasks with this name; many signals before the run are one run */
    CHECK(ag_signal(A, "gpio4") == 1 && ag_signal(A, "gpio4") == 1 && ag_signal(A, "gpio4") == 1);
    CHECK(strstr(run(A, "return task.list()"), "runs 0, last run took 0 ms, next now") != NULL);
    CHECK(ag_tasks_run(A) == -1);       /* it ran, and nothing more is due */
    CHECK(strcmp(run(A, "return n, other"), "=> 1\t0") == 0);
    CHECK(ag_tasks_run(A) == -1 && strcmp(run(A, "return n"), "=> 1") == 0);
    CHECK(strcmp(run(A, "return task.log(true)"), "=> edge: edge\t1\n") == 0);

    /* two tasks for one event run after one signal; a timer task beside them keeps its time */
    run(A, "task.on('gpio4', function() m = m + 1 end, 'second') t = 0 task.every(100, function() t = t + 1 end, 'timer')");
    CHECK(ag_signal(A, "gpio4") == 2);
    next = ag_tasks_run(A);
    CHECK(next > 0 && next <= 100 && strcmp(run(A, "return n, m, t"), "=> 2\t1\t0") == 0);
    net.clock += 150;
    ag_tasks_run(A);
    CHECK(strcmp(run(A, "return n, m, t"), "=> 2\t1\t1") == 0);
    run(A, "task.stop('timer') task.stop('second')");

    /* a signal during the run starts one more run */
    run(A, "n = 0");
    sig_calls = 0, sig_at = 2;          /* the poll function signals while the task function runs */
    run(A, "task.on('gpio4', function() n = n + 1 local x = 0 for i = 1, 20000 do x = x + i end end, 'edge')");
    sig_at = 0;
    CHECK(ag_signal(A, "gpio4") == 1);
    sig_calls = 0, sig_at = 3;
    next = ag_tasks_run(A);
    sig_at = 0;
    CHECK(next == 0 && strcmp(run(A, "return n"), "=> 1") == 0);       /* due again at once */
    CHECK(ag_tasks_run(A) == -1 && strcmp(run(A, "return n"), "=> 2") == 0);

    /* the task runs while a script sleeps, soon after the signal */
    run(A, "n = 0 task.on('gpio4', function() n = n + 1 end, 'edge')");
    sig_calls = 0, sig_at = 4;
    CHECK(strcmp(run(A, "sleep(300) return n"), "=> 1") == 0);
    sig_at = 0;

    /* a task that fails is removed and the model gets a line, as for a timer task; a signal then finds nobody */
    run(A, "task.on('gpio4', function() error('bad edge') end, 'edge')");
    CHECK(ag_signal(A, "gpio4") == 1);
    ag_tasks_run(A);
    CHECK(ag_signal(A, "gpio4") == 0 && ag_tasks_count(A) == 1);
    CHECK(strstr(tnote_of(A), "Background task \"edge\" was stopped: error: ") != NULL && strstr(tnote_of(A), "bad edge") != NULL);
    CHECK(strcmp(run(A, "return __tasks[2], __tasks[1] ~= nil"), "=> nil\ttrue") == 0);

    /* task.stop removes it; bad names are refused; a signal that came before task.on does not count */
    CHECK(strcmp(run(A, "return task.stop('five')"), "=> true") == 0 && ag_tasks_count(A) == 0);
    CHECK(strstr(run(A, "task.on('', function() end)"), "an event name has 1 to 15 characters") != NULL);
    CHECK(strstr(run(A, "task.on('0123456789abcdef', function() end)"), "an event name has 1 to 15 characters") != NULL);
    CHECK(strstr(run(A, "task.on('a b', function() end)"), "only visible ASCII characters") != NULL);
    CHECK(strstr(run(A, "task.on('gpio4', 5)"), "argument 2 must be a function") != NULL);
    ag_signal(A, "gpio4");
    run(A, "n = 0 task.on('gpio4', function() n = n + 1 end, 'edge')");
    CHECK(ag_tasks_run(A) == -1 && strcmp(run(A, "return n"), "=> 0") == 0);
    /* the system prompt and help() know the function */
    CHECK(strstr(run(A, "return help('task.on')"), "task.on(event, fn [, name [, limit_ms]])") != NULL);
    ag_close(A);
    sig_agent = NULL;
}

static void test_user_control(void)
{
    ag_Config c;
    ag_Agent *A;
    char *t1 = chunked(SSE_TEXT("one", 10, 2), 80), *t2 = chunked(SSE_TEXT("two", 10, 2), 80);
    char *r1 = chunked(SSE_RUN("\"{\\\"code\\\": \\\"return 7\\\"}\"", 30), 80);
    char *r2 = chunked(SSE_RUN("\"{\\\"code\\\": \\\"while true do end\\\"}\"", 30), 80);
    const char *m, *o;
    size_t l;

    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.event = on_event;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.poll = ctl_poll;
    c.more_text = more_text;
    ctl_agent = A = ag_open(&c);
    CHECK(A != NULL);

    /* An interrupt stops one run of a task that repeats. The task stays and runs again, and the model gets no line. */
    run(A, "n = 0 spin = true task.every(100, function() n = n + 1 while spin do end end, 'drv')");
    net.clock += 150;
    ctl_calls = 0, ctl_interrupt_at = 3;
    ag_tasks_run(A);
    CHECK(ctl_calls >= 3 && ag_tasks_count(A) == 1 && A->cur_task == 0);
    ctl_interrupt_at = 0;
    CHECK(strcmp(run(A, "spin = false return n"), "=> 1") == 0);
    CHECK(A->tnote.len == 0);
    CHECK(strcmp(run(A, "return task.log(true)"), "=> Background task \"drv\": the user interrupted one run; the task stays\n") == 0);
    net.clock += 150;
    ag_tasks_run(A);
    CHECK(strcmp(run(A, "return n"), "=> 2") == 0);
    /* The same in the sleep of a script: the script stops, the task stays. */
    run(A, "spin = true");
    ctl_calls = 0, ctl_interrupt_at = 4;
    o = run(A, "sleep(500) return 'not here'");
    CHECK(strstr(o, "stopped: interrupted by the user") != NULL && ag_tasks_count(A) == 1 && A->cur_task == 0);
    ctl_interrupt_at = 0;
    run(A, "spin = false task.log(true)");
    /* A one-time task cannot run again: it goes, and the model gets a line. */
    run(A, "spin = true task.after(10, function() while spin do end end, 'once')");
    net.clock += 150;
    ctl_calls = 0, ctl_interrupt_at = 3;
    ag_tasks_run(A);
    ctl_interrupt_at = 0;
    run(A, "spin = false");
    CHECK(ag_tasks_count(A) == 1);
    CHECK(strstr(tnote_of(A), "Background task \"once\" was stopped: interrupted by the user\n") != NULL);

    /* ag_tasks_stop_all: the tasks go at the next point where a task can start; a task that comes later stays. */
    run(A, "task.every(100, function() end, 'b')");
    CHECK(ag_tasks_stop_all(A) == 2 && ag_tasks_count(A) == 2);
    run(A, "task.every(100, function() end, 'later')");
    ag_tasks_run(A);
    CHECK(ag_tasks_count(A) == 1 && A->stop_upto == 0);
    CHECK(strncmp(run(A, "return task.list()"), "=> 4 later: ", 12) == 0);
    CHECK(count_of(tnote_of(A), "was stopped: the user removed all background tasks\n") == 2);
    CHECK(strcmp(run(A, "local k = 0 for _ in pairs(__tasks) do k = k + 1 end return k"), "=> 1") == 0);    /* the functions are gone too */
    /* The request comes while a task runs: this run stops, and the model gets one line for the task, not two. */
    run(A, "task.stop('later') spin = true task.every(100, function() while spin do end end, 'busy')");
    net.clock += 150;
    A->tnote.len = 0;
    ctl_calls = 0, ctl_stop_at = 3, ctl_stopped = -1;
    ag_tasks_run(A);
    ctl_stop_at = 0;
    CHECK(ctl_stopped == 1 && ag_tasks_count(A) == 0 && A->cur_task == 0 && A->stop_upto == 0);
    CHECK(count_of(tnote_of(A), "Background task \"busy\" was stopped: the user removed all background tasks\n") == 1);
    CHECK(count_of(tnote_of(A), "was stopped") == 1);
    /* The same in the sleep of a script: the task goes, the script continues. */
    run(A, "spin = true task.every(20, function() while spin do end end, 'busy2')");
    ctl_calls = 0, ctl_stop_at = 4, ctl_stopped = -1;
    o = run(A, "sleep(200) return 'script continues', spin");
    ctl_stop_at = 0;
    CHECK(strcmp(o, "=> script continues\ttrue") == 0 && ctl_stopped == 1 && ag_tasks_count(A) == 0);
    /* Without tasks there is no request that waits. */
    CHECK(ag_tasks_stop_all(A) == 0 && A->stop_upto == 0);

    /* ag_tell: the line goes to the model with the lines about the tasks, and into the log. */
    ag_tell(A, "The user sent /halt: 2 PWM outputs stopped.");
    CHECK(strstr(run(A, "return task.log(true)"), "The user sent /halt: 2 PWM outputs stopped.\n") != NULL);
    net_reset(4096);
    net_add(t1);
    more_calls = 0;
    CHECK(ag_turn(A, "hello", 5) == 0);
    m = messages_of(0, &l);
    CHECK(strstr(m, "{\"type\":\"text\",\"text\":\"[harness] Background task \\\"once\\\" was stopped") == NULL);    /* tnote was emptied above */
    CHECK(strstr(m, "The user sent /halt: 2 PWM outputs stopped.\"},{\"type\":\"text\",\"text\":\"hello\"}") != NULL);
    CHECK(more_calls == 0);             /* no step with scripts: nothing to ask the platform */

    /* What the user says during a turn goes into the message with the results of the scripts. */
    net_reset(4096);
    net_add(r1);
    net_add(t2);
    more_pending = "too loud,\nmake it \"quiet\"";
    more_calls = 0;
    CHECK(ag_turn(A, "play", 4) == 0);
    CHECK(more_calls == 1 && more_pending == NULL);
    m = messages_of(1, &l);
    CHECK(strstr(m, "\"content\":\"=> 7\"},{\"type\":\"text\",\"text\":\"[harness] The user sent this while you worked:\"},"
                    "{\"type\":\"text\",\"text\":\"too loud,\\nmake it \\\"quiet\\\"\"},{\"type\":\"text\",\"text\":\"[harness] request ") != NULL);
    /* Nothing was said: the message has no such block. */
    net_reset(4096);
    net_add(r1);
    net_add(t1);
    more_calls = 0;
    CHECK(ag_turn(A, "again", 5) == 0 && more_calls == 1);
    m = messages_of(1, &l);
    CHECK(count_of(m, "The user sent this while you worked") == 1);     /* only the one from the turn before */
    /* The user interrupted the turn: the platform keeps the words, they are the next sentence. */
    net_reset(4096);
    net_add(r2);
    more_pending = "stop that";
    more_calls = 0;
    ctl_interrupt_at = -1;
    CHECK(ag_turn(A, "loop", 4) < 0);
    ctl_interrupt_at = 0;
    CHECK(more_calls == 0 && more_pending != NULL);
    CHECK(strstr(events, "<RESULT:stopped: interrupted by the user>") != NULL && strstr(events, "<STATUS:interrupted>") != NULL);
    more_pending = NULL;
    /* The user interrupts while the transport waits for data, and the platform ends the read: this is not a
     * network error, so the harness does not try the request again. */
    net_reset(4096);
    net_add(t1);
    net_add(t1);
    read_fails = 1;
    ctl_calls = 0, ctl_interrupt_at = 1;
    events[0] = 0;
    CHECK(ag_turn(A, "wait", 4) < 0);
    ctl_interrupt_at = 0;
    CHECK(net.opens == 1 && read_fails == 0 && net.slept_ms == 0);
    CHECK(strstr(events, "<ERROR:interrupted>") != NULL && strstr(events, "retrying") == NULL);
    /* The same failed read without a stop request is a network error: the harness tries again. */
    net_reset(4096);
    net_add(t1);
    net_add(t1);
    read_fails = 1;
    events[0] = 0;
    CHECK(ag_turn(A, "wait", 4) == 0);
    CHECK(net.opens == 2 && strstr(events, "retrying") != NULL && strstr(events, "<TEXT:one>") != NULL);
    /* A turn that stops before its first answer: the sentence goes out of the conversation again... */
    {
        ag_Stats st;
        int before;
        ag_stats(A, &st);
        before = st.messages;
        net_reset(4096);
        net_add(t1);
        read_fails = 1;
        ctl_calls = 0, ctl_interrupt_at = 1;
        CHECK(ag_turn(A, "first words", 11) < 0);
        ctl_interrupt_at = 0;
        ag_stats(A, &st);
        CHECK(st.messages == before);
        /* ...but not when the platform stopped the turn for a new sentence (ag_keep_sentence): then the two
         * sentences go to the model in their sequence, with the line of the platform between them. */
        net_reset(4096);
        net_add(t1);
        net_add(t2);
        read_fails = 1;
        ctl_calls = 0, ctl_interrupt_at = 1;
        ctl_keep = 1;
        events[0] = 0;
        CHECK(ag_turn(A, "light on", 8) < 0);
        ctl_interrupt_at = 0;
        CHECK(ctl_keep == 0 && strstr(events, "<ERROR:interrupted>") != NULL);
        ag_stats(A, &st);
        CHECK(st.messages == before + 1);
        ag_tell(A, "A new sentence stopped the turn.");
        CHECK(ag_turn(A, "no, the fan", 11) == 0);
        m = messages_of(1, &l);
        o = strstr(m, "{\"type\":\"text\",\"text\":\"light on\"}");
        CHECK(o != NULL && strstr(m, "first words") == NULL);
        CHECK(o && (o = strstr(o, "A new sentence stopped the turn.")) != NULL);
        CHECK(o && (o = strstr(o, "{\"type\":\"text\",\"text\":\"no, the fan\"}")) != NULL);
        CHECK(o && strstr(o, "\"role\":\"assistant\"") == NULL);       /* one user message with the two sentences: nothing came between them */
        ag_stats(A, &st);
        CHECK(st.messages == before + 2);
        /* the effect was for that turn only */
        net_reset(4096);
        net_add(t1);
        read_fails = 1;
        ctl_calls = 0, ctl_interrupt_at = 1;
        CHECK(ag_turn(A, "third words", 11) < 0);
        ctl_interrupt_at = 0;
        ag_stats(A, &st);
        CHECK(st.messages == before + 2);
    }
    ag_close(A);
    ctl_agent = NULL;
    free(t1), free(t2), free(r1), free(r2);
}

/* on_fail: functions that the harness calls after a script or a run of a task that did not end normally */
static void test_on_fail(void)
{
    static const char line1[] = "\n[harness] The script did not end normally. After it, the harness called 1 function from on_fail.";
    ag_Agent *A = open_agent();
    const char *o;
    char want[400];
    CHECK(A != NULL);
    A->cfg.poll = ctl_poll;
    ctl_agent = A;
    ctl_calls = ctl_interrupt_at = ctl_stop_at = 0;
    run(A, "log = {} function stop_a() log[#log + 1] = 'a' end function stop_b() log[#log + 1] = 'b' print('b ran') end");

    /* a normal end: the function is not called, and the next script does not have it */
    CHECK(strcmp(run(A, "on_fail(stop_a) return 1"), "=> 1") == 0);
    CHECK(A->nfail == 0);
    CHECK(strcmp(run(A, "error('x')"), "error: t:1: x") == 0);
    CHECK(strcmp(run(A, "on_fail(stop_a) pcall(error, 'caught') return #log"), "=> 0") == 0);

    /* an error: the newest function first, the same function one time, their output after the line of the harness */
    o = run(A, "on_fail(stop_a) on_fail(stop_b) on_fail(stop_a) print('work') error('bad')");
    CHECK(strcmp(o, "work\nerror: t:1: bad\n[harness] The script did not end normally. After it, the harness called 2 functions from on_fail.\nb ran") == 0);
    CHECK(strcmp(run(A, "local s = table.concat(log) log = {} return s"), "=> ba") == 0);

    /* the time limit */
    o = run(A, "on_fail(stop_a) while true do end");
    snprintf(want, sizeof want, "stopped: time limit exceeded (2000 ms)%s", line1);
    CHECK(strcmp(o, want) == 0);
    CHECK(strcmp(run(A, "local s = table.concat(log) log = {} return s"), "=> a") == 0);

    /* a stop by the person: the function runs although the request still stands, and it can sleep */
    run(A, "function stop_s() sleep(30) log[#log + 1] = 's' end");
    ctl_calls = 0;
    ctl_interrupt_at = 10;
    o = run(A, "on_fail(stop_s) sleep(100000)");
    snprintf(want, sizeof want, "stopped: interrupted by the user%s", line1);
    CHECK(strcmp(o, want) == 0);
    CHECK(A->aborted == 1 && A->in_cleanup == 0);
    ctl_interrupt_at = 0;
    A->aborted = 0;
    CHECK(strcmp(run(A, "local s = table.concat(log) log = {} return s"), "=> s") == 0);

    /* a function that fails and one that does not end: the others still run, and the result tells it */
    run(A, "function bad() error('worse') end function hang() while true do end end");
    o = run(A, "on_fail(stop_a) on_fail(bad) on_fail(hang) error('first')");
    CHECK(strcmp(o, "error: t:1: first\n[harness] The script did not end normally. After it, the harness called 3 functions from on_fail."
                    "\n[harness] A function from on_fail did not end normally: time limit exceeded (2000 ms)"
                    "\n[harness] A function from on_fail did not end normally: t:1: worse") == 0);
    CHECK(strcmp(run(A, "local s = table.concat(log) log = {} return s"), "=> a") == 0);
    CHECK(strcmp(run(A, "return 1 + 1"), "=> 2") == 0);        /* the time limit of the function is not the one of the next script */

    /* arguments and limits */
    CHECK(strcmp(run(A, "on_fail(1)"), "error: t:1: on_fail needs a function") == 0);
    CHECK(strcmp(run(A, "on_fail()"), "error: t:1: on_fail needs a function") == 0);
    o = run(A, "n = 0 for i = 1, 9 do on_fail(function() n = n + 1 end) end");
    CHECK(strstr(o, "error: t:1: there are already 8 functions from on_fail\n[harness]") == o && strstr(o, "called 8 functions") != NULL);
    CHECK(strcmp(run(A, "return n"), "=> 8") == 0);
    run(A, "function re() r1, r2 = pcall(on_fail, stop_a) end");
    run(A, "on_fail(re) error('x')");
    CHECK(strcmp(run(A, "return r1, r2"), "=> false\tt:1: on_fail does not operate in a function that on_fail called") == 0);

    /* a script that removes the table: nothing is called, and the next script operates */
    o = run(A, "on_fail(stop_a) __on_fail = nil error('gone')");
    CHECK(strstr(o, "error: t:1: gone") == o);
    CHECK(strcmp(run(A, "return #log"), "=> 0") == 0 && A->nfail == 0);
    run(A, "on_fail(stop_a) error('again')");
    CHECK(strcmp(run(A, "local s = table.concat(log) log = {} return s"), "=> a") == 0);

    /* a background task: the function is for one run. The run with the error calls it; the run without one does not. */
    run(A, "task.every(20, function() on_fail(stop_a) error('boom') end, 'bad') task.every(20, function() on_fail(stop_b) end, 'good')");
    net.clock += 30;
    ag_tasks_run(A);
    CHECK(ag_tasks_count(A) == 1 && A->nfail == 0 && A->cur_task == 0);
    CHECK(strcmp(run(A, "task.stop('good') local s = table.concat(log) log = {} return s"), "=> a") == 0);
    o = run(A, "return task.log(true)");
    CHECK(strstr(o, "Background task \"bad\" was stopped: error: t:1: boom\n") != NULL && strstr(o, "on_fail") == NULL);
    /* a function of a task that fails: a line in the log of the tasks */
    run(A, "task.after(20, function() on_fail(bad) while true do end end, 'spin', 30)");
    net.clock += 30;
    ag_tasks_run(A);
    o = run(A, "return task.log(true)");
    CHECK(strstr(o, "Background task \"spin\": A function from on_fail did not end normally: t:1: worse\n") != NULL);
    CHECK(strstr(o, "Background task \"spin\" was stopped: time limit exceeded (30 ms)\n") != NULL);

    /* a task that fails during the sleep of a script: its function runs then; the function of the script, which ends normally, does not */
    o = run(A, "on_fail(stop_b) task.after(10, function() on_fail(stop_a) error('t') end) sleep(100) return table.concat(log)");
    CHECK(strcmp(o, "=> a") == 0 && A->nfail == 0 && A->fail_base == 0);
    ctl_agent = NULL;
    ag_close(A);
}

/* A script function of the platform that waits: it must see the time limit through ag_script_left. */
static int f_wait(sal_State *S, int nargs)
{
    int first = ag_script_left(S);
    (void)nargs;
    for (;;) {
        int left = ag_script_left(S);
        if (left > first)
            sal_error(S, "the time left grew");
    }
    return 0;
}

static void test_exec(void)
{
    static const sal_Reg funcs[] = {{"wait", f_wait}, {NULL, NULL}};
    ag_Agent *A = open_agent();
    char out[64];
    CHECK(A != NULL);
    sal_register(A->S, NULL, funcs);
    /* ag_script_exec: same result text as a tool call; the chunk name is in error messages; globals stay */
    CHECK(ag_script_exec(A, "boot_x = 41 print('hi') return boot_x + 1", 41, "boot/a.lua", 1000, out, sizeof out) == 0);
    CHECK(strcmp(out, "hi\n=> 42") == 0);
    CHECK(ag_script_exec(A, "error('bad')", 12, "boot/b.lua", 1000, out, sizeof out) == 1);
    CHECK(strcmp(out, "error: boot/b.lua:1: bad") == 0);
    CHECK(ag_script_exec(A, "return boot_x", 13, "c", 1000, out, 5) == 0 && strcmp(out, "=> 4") == 0);    /* output cut to the buffer */
    CHECK(ag_script_exec(A, "x = = 1", 7, "boot/d.lua", 1000, NULL, 0) == 1);
    /* a waiting script function stops at the time limit, and a script cannot catch that */
    CHECK(ag_script_exec(A, "print(pcall(wait)) return 'not reached'", 39, "w", 30, out, sizeof out) == 1);
    CHECK(strncmp(out, "stopped: time limit exceeded", 28) == 0);
    /* outside a script run there is no limit */
    CHECK(ag_script_exec(A, "return 1", 8, "e", 1000, out, sizeof out) == 0 && strcmp(out, "=> 1") == 0);
    /* Return values are made into text outside the protected call. This must not need stack room or memory:
     * a script that fills the value stack, or that uses all the script memory, still gives its result. */
    {
        char code[320];
        int n, full = 0, over = 0;
        for (n = 1500; n <= 2100; n += 7) {
            int len = snprintf(code, sizeof code, "local t = {} for i = 1, %d do t[i] = i end return table.unpack(t)", n);
            int st = ag_script_exec(A, code, (size_t)len, "many", 2000, out, sizeof out);
            if (st == 0 && strncmp(out, "=> 1\t2\t3", 8) == 0)
                full++;
            else if (st == 1 && strstr(out, "too many results"))
                over++;
            else
                CHECK(0);
        }
        CHECK(full > 0 && over > 0);
        full = over = 0;
        /* Fill the script memory (2 MB by default) to k bytes below the limit, then return values that are not strings. */
        for (n = 0; n <= 240; n += 4) {
            int len = snprintf(code, sizeof code,
                               "collectgarbage() local lim, h, s, i = 2097152 - %d, nil, string.rep('x', 1000), 0 "
                               "while collectgarbage('count') * 1024 < lim - 4000 do i = i + 1 h = {h, s .. i} end "
                               "while collectgarbage('count') * 1024 < lim do h = {h} end return h, print, 1.5, true, nil", n);
            int st = ag_script_exec(A, code, (size_t)len, "mem", 5000, out, sizeof out);
            if (st == 0 && strncmp(out, "=> table: ", 10) == 0 && strstr(out, "\tfunction: builtin\t1.5\ttrue\tnil"))
                full++;
            else if (st == 1 && strstr(out, "not enough memory"))
                over++;
            else
                CHECK(0);
        }
        CHECK(full > 2 && over > 2);
        /* after a stop at the memory limit, the next script has memory again */
        CHECK(ag_script_exec(A, "local t = {} for i = 1, 3000000 do t[i] = {} end", 48, "big", 5000, out, sizeof out) == 1 &&
              strstr(out, "not enough memory"));
        CHECK(ag_script_exec(A, "return 1 + 1", 12, "next", 1000, out, sizeof out) == 0 && strcmp(out, "=> 2") == 0);
    }
    ag_close(A);
}

/* The name of the model selects the host, the path and the prices. */
static void test_provider(void)
{
    const char *host = NULL, *path = NULL;
    char *r1 = chunked(SSE_TEXT("hello", 1000, 100), 1000);
    ag_Agent *A;
    ag_Stats st;

    ag_provider(NULL, &host, &path);
    CHECK(strcmp(host, "api.anthropic.com") == 0 && strcmp(path, "/v1/messages") == 0);
    ag_provider("claude-opus-5-5", &host, NULL);
    CHECK(strcmp(host, "api.anthropic.com") == 0);
    ag_provider("deepseek-v4-pro", &host, &path);
    CHECK(strcmp(host, "api.deepseek.com") == 0 && strcmp(path, "/anthropic/v1/messages") == 0);
    ag_provider("deepseek-flash", NULL, &path);
    CHECK(strcmp(path, "/anthropic/v1/messages") == 0);

    /* a request for a DeepSeek model goes to the DeepSeek host only, and the cost uses the DeepSeek prices */
    test_model = "deepseek-flash";
    A = open_agent();
    net_reset(1000);
    net_add(r1);
    CHECK(A != NULL && ag_turn(A, "hi", 2) != 0);       /* the test network takes only the Claude host: no connection */
    CHECK(net.opens == 0 && strstr(events, "cannot connect to api.deepseek.com") != NULL);
    net.host = "api.deepseek.com";
    net_reset(1000);
    net_add(r1);
    CHECK(ag_turn(A, "hi", 2) == 0 && net.opens == 1);
    CHECK(strncmp(net.req[0], "POST /anthropic/v1/messages HTTP/1.1\r\nHost: api.deepseek.com\r\n", 62) == 0);
    CHECK(strstr(net.req[0], "\"model\":\"deepseek-flash\"") != NULL);
    ag_stats(A, &st);
    CHECK(st.spent_nusd == 1000 * 300 + 100 * 1200);    /* 1000 input and 100 output tokens */
    ag_close(A);
    free(r1);
    net.host = NULL;
    test_model = NULL;

    /* bad api_host or api_path is rejected by ag_open */
    {
        ag_Config bad;
        memset(&bad, 0, sizeof bad);
        bad.transport.open = t_open;
        bad.transport.write = t_write;
        bad.transport.read = t_read;
        bad.transport.close = t_close;
        bad.now_ms = t_now;
        bad.sleep_ms = t_sleep;
        bad.api_key = "sk-test-KEY";
        {       /* the control: with a good host and path, this configuration opens */
            ag_Agent *G;
            bad.api_host = "api.example.com:8443";
            bad.api_path = "/v1/messages?x=1";
            G = ag_open(&bad);
            CHECK(G != NULL);
            if (G)
                ag_close(G);
            bad.api_path = NULL;
        }
        CHECK(ag_open(NULL) == NULL);
        bad.transport.read = NULL;      /* each function of the transport is necessary */
        CHECK(ag_open(&bad) == NULL);
        bad.transport.read = t_read;
        bad.transport.close = NULL;
        CHECK(ag_open(&bad) == NULL);
        bad.transport.close = t_close;
        {       /* a key that would add a header line, and an empty key: no connection, no new try */
            static char key[40];
            static const char *const keys[] = {"sk-test\r\nX-Bad: 1", "sk test", "sk-\x7f", ""};
            ag_Agent *G;
            size_t ki;
            bad.api_key = key;
            bad.event = on_event;
            strcpy(key, "sk-test-KEY");
            G = ag_open(&bad);
            CHECK(G != NULL);
            for (ki = 0; G && ki < sizeof keys / sizeof keys[0]; ki++) {
                strcpy(key, keys[ki]);      /* the platform changes the key after ag_open, as the firmware does */
                net_reset(4096);
                CHECK(ag_turn(G, "hi", 2) < 0);
                CHECK(net.opens == 0 && net.slept_ms == 0 && strstr(events, "API key") != NULL);
            }
            if (G)
                ag_close(G);
            bad.api_key = "sk-test-KEY";
        }
        bad.api_host = "api.anthropic.com\r\nX-Bad: 1";
        CHECK(ag_open(&bad) == NULL);
        bad.api_host = "";
        CHECK(ag_open(&bad) == NULL);
        bad.api_host = "api.anthropic.com";
        bad.api_path = "v1/messages";
        CHECK(ag_open(&bad) == NULL);
        bad.api_path = "/v1/messages HTTP/1.1";
        CHECK(ag_open(&bad) == NULL);
    }
}

/* ---- Responses that are not correct HTTP, and correct ones in a form that is not usual ---- */
/* Costs that the platform adds (ag_spend), a cap for one turn (ag_set_cap), and ag_in_task */
static int task_seen = -1;
static int f_in_task(sal_State *S, int nargs)
{
    (void)nargs;
    task_seen = ag_in_task(sal_getuserdata(S));
    return 0;
}

static void test_spend(void)
{
    static const sal_Reg funcs[] = {{"in_task", f_in_task}, {NULL, NULL}};
    char *r1 = chunked(SSE_TEXT("hello", 1000, 100), 1000);
    ag_Agent *A = open_agent();
    ag_Stats st;
    int64_t cap, cost;
    CHECK(A != NULL);
    if (A) {
        cap = A->cfg.spend_cap_nusd;
        CHECK(ag_spend(A, 0) == cap);
        CHECK(ag_spend(A, 5000) == cap - 5000);
        CHECK(ag_spend(A, -2000) == cap - 3000);
        CHECK(ag_spend(A, -900000) == cap);     /* a correction takes back only what was added */
        ag_stats(A, &st);
        CHECK(st.spent_nusd == 0 && st.other_nusd == 0);
        /* the total and the status line have the two kinds of cost */
        ag_spend(A, 7000000);
        net_reset(1000);
        net_add(r1);
        CHECK(ag_turn(A, "hi", 2) == 0);
        ag_stats(A, &st);
        cost = st.spent_nusd - 7000000;
        CHECK(cost > 0 && st.other_nusd == 7000000);
        CHECK(strstr(A->meter, "(with $0.0070 from scripts)") != NULL);
        CHECK(strstr(A->meter, " of $2.00 |") != NULL);         /* a cap in full cents has two decimal places */
        /* a cap for one turn: the turn does not start at this amount, and starts again with the usual cap */
        ag_set_cap(A, st.spent_nusd);
        net_reset(1000);
        net_add(r1);
        events[0] = 0;
        CHECK(ag_turn(A, "q", 1) < 0 && net.opens == 0 && strstr(events, "spending cap reached") != NULL);
        /* a cap that is not a full number of cents shows four decimal places, in the error and in the status line */
        ag_set_cap(A, 1234500000LL);
        net_reset(1000);
        net_add(r1);
        CHECK(ag_turn(A, "q", 1) == 0 && strstr(A->meter, " of $1.2345 |") != NULL);
        ag_set_cap(A, st.spent_nusd - 5000);
        events[0] = 0;
        CHECK(ag_turn(A, "q", 1) < 0 && strstr(events, "spending cap reached ($0.0") != NULL && strstr(events, "); no more") != NULL);
        ag_set_cap(A, cap);
        net_reset(1000);
        net_add(r1);
        CHECK(ag_turn(A, "q", 1) == 0 && net.opens == 1);
        ag_set_cap(A, 0);
        CHECK(A->cfg.spend_cap_nusd == 2000000000LL);
        /* a cost of the platform can use the cap up, and a correction gives the room back */
        ag_stats(A, &st);
        CHECK(ag_spend(A, 2000000000LL) < 0);
        net_reset(1000);
        net_add(r1);
        CHECK(ag_turn(A, "q", 1) < 0 && net.opens == 0);
        CHECK(ag_spend(A, -2000000000LL) == 2000000000LL - st.spent_nusd);
        /* ag_in_task: 0 in a script, 1 in the function of a background task, also when that runs in the sleep() of a script */
        sal_register(A->S, NULL, funcs);
        CHECK(ag_in_task(A) == 0);
        CHECK(ag_script_exec(A, "in_task()", 9, "s", 1000, NULL, 0) == 0 && task_seen == 0);
        CHECK(ag_script_exec(A, "task.after(1, in_task) sleep(30)", 32, "s", 1000, NULL, 0) == 0 && task_seen == 1);
        CHECK(ag_in_task(A) == 0);
        ag_close(A);
    }
    free(r1);
}

static void test_parsing(void)
{
    static const char body[] = SSE_TEXT("zz", 10, 2);
    static const char open_block[] =
        EV("message_start", "{\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":5,\"output_tokens\":1}}}")
        EV("content_block_start", "{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}")
        EV("content_block_delta", "{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"open\"}}")
        EV("message_delta", "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":2}}")
        EV("message_stop", "{\"type\":\"message_stop\"}");
    static const struct {
        const char *head, *want;        /* want: text that must be in the events */
    } bad[] = {
        {"HTTP/1.1 2/: OK\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.1 200OK\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.x 200 OK\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.1 100 Continue\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.1 200 OK\r\nContent-Length: abc\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.1 200 OK\r\nContent-Length:\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.1 200 OK\r\nContent-Length: 99999999999999999999\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: notchunked\r\n\r\n", "malformed HTTP response"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1\r0\r\nX\r\n0\r\n\r\n", "malformed chunked encoding"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n00000000000000005\r\n", "malformed chunked encoding"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nfffffffff\r\n", "malformed chunked encoding"},
    };
    ag_Config c;
    ag_Agent *A;
    char *resp = malloc(sizeof body + 16384), *p;
    size_t i;

    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.event = on_event;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    A = ag_open(&c);
    CHECK(A != NULL && resp != NULL);
    if (!A || !resp)
        return;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        net_reset(i % 2 ? 4096 : 3);
        net_add(bad[i].head);
        CHECK(ag_turn(A, "x", 1) < 0);
        if (!strstr(events, bad[i].want)) {
            failures++;
            printf("FAIL: response %d was not refused as \"%s\": %s\n", (int)i, bad[i].want, events);
        }
        checks++;
    }
    /* a chunk extension and trailer lines without end */
    p = resp + sprintf(resp, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;");
    memset(p, 'x', 9000);
    p[9000] = 0;
    net_reset(4096);
    net_add(resp);
    CHECK(ag_turn(A, "x", 1) < 0 && strstr(events, "malformed chunked encoding") != NULL);
    p = resp + sprintf(resp, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n");
    for (i = 0; i < 1000; i++)
        p += sprintf(p, "X-T: abcdef\r\n");
    net_reset(4096);
    net_add(resp);
    CHECK(ag_turn(A, "x", 1) < 0 && strstr(events, "malformed chunked encoding") != NULL);

    /* Correct, but not in the usual form: zeros before the chunk size, an extension, a tab after a header value */
    sprintf(resp, "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip,\tchunked\t\r\n\r\n%08lx;ext=1\r\n%s\r\n0\r\nX-T: 1\r\n\r\n",
            (unsigned long)strlen(body), body);
    net_reset(5);
    net_add(resp);
    CHECK(ag_turn(A, "x", 1) == 0 && strstr(events, "<TEXT:zz>") != NULL);
    /* The stream ends with no line end after the last event */
    sprintf(resp, "HTTP/1.1 200 OK\r\n\r\n%s", body);
    resp[strlen(resp) - 2] = 0;
    net_reset(4096);
    net_add(resp);
    CHECK(ag_turn(A, "x", 1) == 0 && strstr(events, "<TEXT:zz>") != NULL && net.opens == 1);
    /* The message ends, and the text block got no stop event: the text is kept */
    sprintf(resp, "HTTP/1.1 200 OK\r\n\r\n%s", open_block);
    net_reset(4096);
    net_add(resp);
    CHECK(ag_turn(A, "x", 1) == 0 && strstr(events, "<TEXT:open><TEXT_END:>") != NULL);
    /* White space before the input object of a script call is correct JSON: the script runs */
    {
        char *r1 = chunked(SSE_RUN("\" \\n {\\\"code\\\": \\\"return 7\\\"}\"", 30), 80);
        char *t1 = chunked(SSE_TEXT("end", 10, 2), 80);
        net_reset(4096);
        net_add(r1);
        net_add(t1);
        CHECK(ag_turn(A, "x", 1) == 0 && strstr(events, "<RESULT:=> 7>") != NULL);
        {       /* the text of the block without a stop event is in the conversation that this request sent */
            size_t ml;
            const char *m = messages_of(0, &ml);
            CHECK(m != NULL && strstr(m, "\"text\":\"open\"") != NULL);
        }
        free(r1), free(t1);
    }
    ag_close(A);
    free(resp);
}

/* ---- A connection that stays open between requests (ag_Config.keep_alive) ---- */
static struct {
    const char *responses[MAX_REQ];
    int nresp, idx;
    const char *cur;            /* the response in progress on this connection */
    size_t len, pos, step;
    int up, served;             /* served: this connection carried a complete request before */
    int opens, closes, requests;
    int stale;                  /* the server closes the connection while nobody uses it: the next request gets no answer */
    int fail_write;             /* the next write on a connection that was used before fails */
    int fail_read;              /* the next read fails (the platform ended it, or the network broke) */
    int keep_header;            /* requests that asked for keep-alive */
    int dead;
} ka;
static void ka_reset(size_t step)
{
    memset(&ka, 0, sizeof ka);
    ka.step = step;
    events[0] = 0;
}
static int ka_open(void *ud, const char *host, int port)
{
    (void)ud, (void)host, (void)port;
    ka.opens++;
    ka.up = 1;
    ka.served = ka.dead = 0;
    ka.cur = NULL;
    return 0;
}
static int ka_write(void *ud, const void *data, size_t len)
{
    (void)ud;
    if (!ka.up)
        return -1;
    if (ka.served && ka.fail_write) {
        ka.fail_write = 0;
        return -1;
    }
    if (len >= 5 && memcmp(data, "POST ", 5) == 0) {       /* a new request starts */
        ka.requests++;
        if (len > 30 && strstr((const char *)data, "Connection: keep-alive\r\n"))    /* the header is in the first block */
            ka.keep_header++;
        if (ka.served && ka.stale) {
            ka.stale = 0;
            ka.dead = 1;        /* the server is not there any more: the bytes go nowhere */
        } else if (ka.idx < ka.nresp) {
            ka.cur = ka.responses[ka.idx++];
            ka.len = strlen(ka.cur);
            ka.pos = 0;
        } else {
            ka.dead = 1;
        }
    }
    return 0;
}
static int ka_take(void *buf, size_t cap)
{
    size_t n = ka.len - ka.pos;
    if (n > cap)
        n = cap;
    if (n > ka.step)
        n = ka.step;
    memcpy(buf, ka.cur + ka.pos, n);
    ka.pos += n;
    if (ka.pos == ka.len)
        ka.served = 1;
    return (int)n;
}
static ag_Agent *ka_probe;      /* ka_read calls ag_connect on it one time: a call while a request is in progress */
static int ka_probe_rc;
static int ka_read(void *ud, void *buf, size_t cap)
{
    (void)ud;
    if (ka_probe) {
        char err[64];
        ag_Agent *A = ka_probe;
        ka_probe = NULL;
        ka_probe_rc = ag_connect(A, err, sizeof err);
    }
    if (ka.fail_read) {
        ka.fail_read = 0;
        return -1;
    }
    if (!ka.up || ka.dead)
        return 0;
    if (!ka.cur || ka.pos == ka.len)
        return -1;              /* a real connection waits here without end: the harness must not read now */
    return ka_take(buf, cap);
}
static int ka_read_ms(void *ud, void *buf, size_t cap, int ms)
{
    (void)ud, (void)ms;
    if (!ka.up || ka.dead)
        return 0;
    if (!ka.cur || ka.pos == ka.len)
        return -2;
    return ka_take(buf, cap);
}
static void ka_close(void *ud)
{
    (void)ud;
    if (ka.up)
        ka.closes++;
    ka.up = 0;
    ka.cur = NULL;
}
static int ka_poll_now;
static int ka_poll(void *ud)
{
    (void)ud;
    return ka_poll_now;
}

static void test_keep_alive(void)
{
    static const char overloaded[] = "HTTP/1.1 529 Overloaded\r\nContent-Type: application/json\r\nretry-after: 1\r\nContent-Length: 75\r\n\r\n"
                                     "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"Overloaded\"}}";
    ag_Config c;
    ag_Agent *A;
    ag_Stats st;
    char *r1 = chunked(SSE_RUN("\"{\\\"code\\\": \\\"return 7\\\"}\"", 30), 80);
    char *t1 = chunked(SSE_TEXT("one", 10, 2), 80), *t2 = chunked(SSE_TEXT("two", 10, 2), 80);
    char *closing = malloc(strlen(t1) + 64);
    int with_ms;
    size_t step;

    sprintf(closing, "HTTP/1.1 200 OK\r\nConnection: close\r\n%s", t1 + strlen("HTTP/1.1 200 OK\r\n"));
    memset(&c, 0, sizeof c);
    c.transport.open = ka_open;
    c.transport.write = ka_write;
    c.transport.read = ka_read;
    c.transport.close = ka_close;
    c.event = on_event;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.poll = ka_poll;
    c.keep_alive = 1;

    /* Three requests (a script call, its answer, a second turn) on one connection. With small reads, the bytes that
     * end a response come after the last event: then the connection is kept only if the transport has read_ms. */
    for (with_ms = 0; with_ms < 2; with_ms++) {
        for (step = 7; step <= 4096; step += 4089) {
            int one = with_ms || step == 4096;
            c.transport.read_ms = with_ms ? ka_read_ms : NULL;
            ka_reset(step);
            ka.responses[0] = r1, ka.responses[1] = t1, ka.responses[2] = t2;
            ka.nresp = 3;
            A = ag_open(&c);
            CHECK(A != NULL);
            CHECK(ag_turn(A, "go", 2) == 0 && strstr(events, "<RESULT:=> 7>") != NULL && strstr(events, "<TEXT:one>") != NULL);
            CHECK(ag_turn(A, "more", 4) == 0 && strstr(events, "<TEXT:two>") != NULL);
            ag_stats(A, &st);
            CHECK(ka.requests == 3 && ka.keep_header == 3 && st.requests == 3);
            CHECK(ka.opens == (one ? 1 : 3) && st.connections == ka.opens && ka.closes == ka.opens - (one ? 1 : 0));
            CHECK(strstr(events, "retrying") == NULL);
            ag_close(A);
            CHECK(ka.closes == ka.opens && !ka.up);
        }
    }
    c.transport.read_ms = ka_read_ms;

    /* The server closed the connection while nobody used it: the request goes again on a new connection, with no
     * wait and no message. The same when the write fails. */
    ka_reset(4096);
    ka.responses[0] = t1, ka.responses[1] = t2, ka.responses[2] = t1;
    ka.nresp = 3;
    A = ag_open(&c);
    CHECK(ag_turn(A, "a", 1) == 0 && ka.opens == 1);
    ka.stale = 1;
    net.slept_ms = 0;
    CHECK(ag_turn(A, "b", 1) == 0 && strstr(events, "<TEXT:two>") != NULL);
    CHECK(ka.opens == 2 && ka.closes == 1 && ka.requests == 3 && net.slept_ms == 0 && strstr(events, "retrying") == NULL);
    ka.fail_write = 1;
    CHECK(ag_turn(A, "c", 1) == 0 && ka.opens == 3 && ka.closes == 2 && net.slept_ms == 0);
    ag_stats(A, &st);
    CHECK(st.requests == 3 && st.connections == 3);
    /* A connection that was idle for a long time is not used again */
    net.clock += 31000;
    ka.responses[ka.nresp++] = t2;
    CHECK(ag_turn(A, "late", 4) == 0 && ka.opens == 4 && ka.closes == 3 && ka.up);
    ka.opens--, ka.closes--;        /* the checks below count from the state before this request */
    /* The user interrupts while a request waits on a connection that was used before: no new connection */
    ka.fail_read = 1;
    ka_poll_now = 1;
    events[0] = 0;
    CHECK(ag_turn(A, "d", 1) < 0 && strstr(events, "<ERROR:interrupted>") != NULL);
    ka_poll_now = 0;
    CHECK(ka.opens == 3 && ka.closes == 3 && !ka.up);
    ag_close(A);

    /* ag_connect opens the connection before the request: the request uses it and opens none. */
    {
        char err[96] = "x";
        ka_reset(4096);
        ka.responses[0] = t1, ka.responses[1] = t2, ka.responses[2] = t1, ka.responses[3] = t2;
        ka.nresp = 4;
        A = ag_open(&c);
        CHECK(ag_connect(A, err, sizeof err) == 1 && ka.opens == 1 && ka.up && err[0] == 0);
        CHECK(ag_connect(A, err, sizeof err) == 0 && ka.opens == 1);      /* it is new: nothing to do */
        net.clock += 15000;
        CHECK(ag_turn(A, "a", 1) == 0 && strstr(events, "<TEXT:one>") != NULL && ka.opens == 1 && ka.requests == 1);
        ag_stats(A, &st);
        CHECK(st.connections == 1 && st.requests == 1);
        /* a connection that was used a short time ago stays; after 10 seconds without use, ag_connect replaces it */
        net.clock += 5000;
        CHECK(ag_connect(A, err, sizeof err) == 0 && ka.opens == 1);
        net.clock += 7000;
        CHECK(ag_connect(A, err, sizeof err) == 1 && ka.opens == 2 && ka.closes == 1 && ka.up);
        /* the request comes 25 seconds later: the connection is too old then, as without ag_connect */
        net.clock += 31000;
        CHECK(ag_turn(A, "b", 1) == 0 && strstr(events, "<TEXT:two>") != NULL && ka.opens == 3 && ka.closes == 2);
        /* the server closed the prepared connection in the meantime: the request goes on a new one, with no message */
        net.clock += 12000;
        CHECK(ag_connect(A, err, sizeof err) == 1 && ka.opens == 4);
        ka.served = 1;          /* for the test server: as a connection that carried a request */
        ka.stale = 1;
        net.slept_ms = 0;
        CHECK(ag_turn(A, "c", 1) == 0 && ka.opens == 5 && net.slept_ms == 0 && strstr(events, "retrying") == NULL);
        /* a call while a request is in progress does nothing and does not touch the connection */
        ka_probe = A;
        ka_probe_rc = -9;
        CHECK(ag_turn(A, "d", 1) == 0 && ka_probe_rc == 0 && ka.opens == 5 && ka.up && ka.requests == 5);
        /* the transport cannot connect */
        net.clock += 12000;
        c.transport.open = t_open;
        net.opens = 0;
        {
            const char *host = net.host;
            ag_Agent *B;
            net.host = "nobody.example";
            B = ag_open(&c);
            CHECK(ag_connect(B, err, sizeof err) == -1 && strstr(err, "cannot connect to api.anthropic.com") != NULL && net.opens == 0);
            ag_close(B);
            net.host = host;
        }
        c.transport.open = ka_open;
        ag_close(A);
        /* without keep_alive there is nothing to prepare */
        c.keep_alive = 0;
        ka_reset(4096);
        A = ag_open(&c);
        CHECK(ag_connect(A, err, sizeof err) == -1 && ka.opens == 0 && err[0] != 0);
        ag_close(A);
        c.keep_alive = 1;
    }

    /* Not kept: the server says "Connection: close"; an error status; a response that is cut off */
    ka_reset(4096);
    ka.responses[0] = closing, ka.responses[1] = overloaded, ka.responses[2] = t2;
    ka.nresp = 3;
    A = ag_open(&c);
    CHECK(ag_turn(A, "a", 1) == 0 && ka.opens == 1 && ka.closes == 1);
    CHECK(ag_turn(A, "b", 1) == 0 && strstr(events, "<TEXT:two>") != NULL);       /* 529, a wait, then the answer */
    CHECK(ka.opens == 3 && ka.closes == 2 && ka.up && strstr(events, "retrying") != NULL);
    ag_disconnect(A);
    CHECK(ka.closes == 3 && !ka.up);
    ag_disconnect(A);
    CHECK(ka.closes == 3);
    ag_close(A);
    CHECK(ka.closes == 3);
    free(r1), free(t1), free(t2), free(closing);
}

/* ---- Not enough memory when the harness starts: ag_open gives NULL or a complete agent, and it does not stop the
 * program (the functions of scripts are registered outside a protected call). ---- */
static struct {
    size_t count, fail_at, outstanding;
    int once;
} am;
static void *a_alloc(void *ud, void *p, size_t osize, size_t nsize)
{
    void *q;
    (void)ud;
    if (nsize == 0) {
        if (p)
            am.outstanding -= osize;
        free(p);
        return NULL;
    }
    am.count++;
    if (am.fail_at && (am.once ? am.count == am.fail_at : am.count >= am.fail_at))
        return NULL;
    q = realloc(p, nsize);
    if (q)
        am.outstanding += nsize - (p ? osize : 0);
    return q;
}
static int f_one(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, 1);
    return 1;
}
static void a_setup(ag_Agent *A, sal_State *S, void *ud)
{
    static const sal_Reg funcs[] = {{"one", f_one}, {"two", f_one}, {NULL, NULL}};
    (void)A;
    (void)ud;
    sal_register(S, "plat", funcs);     /* as a platform does: not in a protected call */
    sal_register(S, NULL, funcs);
}

static void test_open_alloc(void)
{
    ag_Config c;
    ag_Agent *A;
    size_t total, k;
    int mode, opened = 0, refused = 0;

    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.alloc = a_alloc;
    c.setup_script = a_setup;
    memset(&am, 0, sizeof am);
    A = ag_open(&c);
    CHECK(A != NULL);
    if (!A)
        return;
    CHECK(strcmp(run(A, "return plat.one() + two()"), "=> 2") == 0);
    ag_close(A);
    total = am.count;
    CHECK(am.outstanding == 0 && total > 20);
    for (mode = 0; mode < 2; mode++) {      /* 0: all fail from the k-th on; 1: only the k-th fails */
        for (k = 1; k <= total + 1; k++) {
            memset(&am, 0, sizeof am);
            am.fail_at = k;
            am.once = mode;
            A = ag_open(&c);
            if (A) {
                opened++;
                am.fail_at = 0;
                if (strcmp(run(A, "return plat.one() + two()"), "=> 2") != 0) {
                    failures++;
                    printf("FAIL: ag_open gave an agent with missing functions (k=%zu, mode %d)\n", k, mode);
                }
                ag_close(A);
            } else
                refused++;
            if (am.outstanding != 0) {
                failures++;
                printf("FAIL: ag_open with a failed allocation at %zu (mode %d): %zu bytes not freed\n", k, mode, am.outstanding);
                return;
            }
            checks++;
        }
    }
    CHECK(opened > 0 && refused > 2 * 20);
}

/* Not enough memory during a turn (a request, a script of the model, the next request): the turn ends with an error or
 * normally, nothing is written out of bounds (the checked build finds that), and all memory is free at the end. After
 * one failed allocation, the next turn must operate. */
static void test_turn_alloc(void)
{
    ag_Config c;
    ag_Agent *A;
    char *r1 = chunked(SSE_RUN("\"{\\\"code\\\": \\\"local t = {} for i = 1, 50 do t[i] = 'v' .. i end print(#t) return plat.one()\\\"}\"", 30), 80);
    char *t1 = chunked(SSE_TEXT("one", 10, 2), 80);
    size_t base, total, k;
    int mode, good = 0, bad = 0;

    memset(&c, 0, sizeof c);
    c.transport.open = t_open;
    c.transport.write = t_write;
    c.transport.read = t_read;
    c.transport.close = t_close;
    c.now_ms = t_now;
    c.sleep_ms = t_sleep;
    c.api_key = "sk-test-KEY";
    c.alloc = a_alloc;
    c.setup_script = a_setup;
    memset(&am, 0, sizeof am);
    A = ag_open(&c);
    CHECK(A != NULL);
    if (!A)
        return;
    base = am.count;
    net_reset(4096);
    net_add(r1);
    net_add(t1);
    CHECK(ag_turn(A, "go", 2) == 0);
    total = am.count - base;
    ag_close(A);
    CHECK(am.outstanding == 0 && total > 20);
    for (mode = 0; mode < 2; mode++) {      /* 0: all fail from the k-th on; 1: only the k-th fails */
        for (k = 1; k <= total + 1; k++) {
            int rc;
            memset(&am, 0, sizeof am);
            A = ag_open(&c);
            if (!A) {
                failures++;
                printf("FAIL: ag_open failed with no failed allocation\n");
                return;
            }
            am.fail_at = am.count + k;
            am.once = mode;
            net_reset(4096);
            net_add(r1);
            net_add(t1);
            net_add(r1);        /* for the new tries after an error */
            net_add(t1);
            rc = ag_turn(A, "go", 2);
            if (rc == 0)
                good++;
            else
                bad++;
            if (mode == 1) {    /* memory is available again: a new turn operates */
                am.fail_at = 0;
                net_reset(4096);
                net_add(t1);
                net_add(t1);
                if (ag_turn(A, "again", 5) != 0) {
                    failures++;
                    printf("FAIL: no turn after one failed allocation (k=%zu): %s\n", k, events);
                }
            }
            ag_close(A);
            if (am.outstanding != 0) {
                failures++;
                printf("FAIL: a turn with a failed allocation at %zu (mode %d): %zu bytes not freed\n", k, mode, am.outstanding);
                return;
            }
            checks++;
        }
    }
    CHECK(bad > 0);
    printf("turn alloc failures: %zu allocation points x 2 modes (%d turns completed, %d ended with an error)\n", total + 1, good, bad);
    free(r1), free(t1);
}

/* ---- Pictures in the result of a script (see) ---- */
static const char PIC_JPEG[] = "\xFF\xD8\xFF\xE0\x00\x04\x4A\x46\xFF\xC0\x00\x0B\x08\x00\xF0\x01\x40\x01\x01\x11\x00\xFF\xDA\x00\x02\x12\x34\xFF\xD9";        /* 320 x 240 */
static const char PIC_PNG[] = "\x89\x50\x4E\x47\x0D\x0A\x1A\x0A\x00\x00\x00\x0D\x49\x48\x44\x52\x00\x00\x00\x03\x00\x00\x00\x02\x08\x02\x00\x00\x00\x12\x34\x56\x78";         /* 3 x 2 */
static const char PIC_GIF[] = "\x47\x49\x46\x38\x39\x61\x05\x00\x04\x00\x00\x00\x00\x3B";         /* 5 x 4 */
#define PIC_JPEG_B64 "/9j/4AAESkb/wAALCADwAUABAREA/9oAAhI0/9k="
#define PIC_PNG_B64 "iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAIAAAASNFZ4"

/* pic(name): test data for see() */
static int f_pic(sal_State *S, int nargs)
{
    const char *name = sal_checklstring(S, 1, NULL);
    (void)nargs;
    if (strcmp(name, "jpeg") == 0)
        sal_pushlstring(S, PIC_JPEG, sizeof PIC_JPEG - 1);
    else if (strcmp(name, "png") == 0)
        sal_pushlstring(S, PIC_PNG, sizeof PIC_PNG - 1);
    else if (strcmp(name, "gif") == 0)
        sal_pushlstring(S, PIC_GIF, sizeof PIC_GIF - 1);
    else if (strcmp(name, "cut") == 0)          /* a frame that lost its end */
        sal_pushlstring(S, PIC_JPEG, sizeof PIC_JPEG - 3);
    else if (strcmp(name, "nohead") == 0)       /* start and end only */
        sal_pushlstring(S, "\xFF\xD8\x00\x00\xFF\xD9", 6);
    else
        sal_pushnil(S);
    return 1;
}

static int has(const char *m, size_t l, const char *needle)
{
    size_t n = strlen(needle), i;
    for (i = 0; i + n <= l; i++)
        if (memcmp(m + i, needle, n) == 0)
            return 1;
    return 0;
}

static void test_pictures(void)
{
    static const sal_Reg funcs[] = {{"pic", f_pic}, {NULL, NULL}};
    static const char refused[] = "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\n\r\n"
                                  "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"Could not process image\"}}";
    ag_Agent *A = (result_limit = 1200, open_agent());
    char *two = chunked(SSE_RUN("\"{\\\"code\\\": \\\"print('a') see(pic('jpeg')) return see(pic('png'))\\\"}\"", 30), 80);
    char *bad = chunked(SSE_RUN("\"{\\\"code\\\": \\\"for _, d in ipairs({'hello', pic('cut'), pic('nohead'), ('x'):rep(300000)}) do print(pcall(see, d)) end "
                                "for i = 1, 5 do print(pcall(see, pic('gif'))) end\\\"}\"", 30), 80);
    char *one = chunked(SSE_RUN("\"{\\\"code\\\": \\\"return see(pic('jpeg'))\\\"}\"", 30), 80);
    char *look = chunked(SSE_RUN("\"{\\\"code\\\": \\\"local n = ctx.count() print(ctx.get(n - 1))\\\"}\"", 30), 80);
    char *compact = chunked(SSE_RUN("\"{\\\"code\\\": \\\"see(pic('jpeg')) ctx.compact('The person asked five things; all of them are done.') return 'bye'\\\"}\"", 30), 80);
    char *t1 = chunked(SSE_TEXT("one", 10, 2), 80), *t2 = chunked(SSE_TEXT("two", 10, 2), 80), *t3 = chunked(SSE_TEXT("three", 10, 2), 80),
         *t4 = chunked(SSE_TEXT("four", 10, 2), 80), *t5 = chunked(SSE_TEXT("five", 10, 2), 80);
    const char *m;
    char out[200];
    size_t l, l2;
    ag_Stats st;
    ag_Buf b;
    int i;

    CHECK(A != NULL);
    sal_register(A->S, NULL, funcs);

    /* base64: each length of the last group, and a length that passes the internal buffer */
    {
        static const char *want[] = {"", "QQ==", "QUI=", "QUJD", "QUJDRA==", "QUJDREU="};
        unsigned char longdata[181];
        agb_init(&b, A);
        for (i = 0; i < 6; i++) {
            agb_reset(&b);
            agb_putb64(&b, "ABCDE", (size_t)i);
            CHECK(b.len == strlen(want[i]) && memcmp(b.p ? b.p : "", want[i], b.len) == 0);
        }
        for (i = 0; i < 181; i++)
            longdata[i] = (unsigned char)i;
        agb_reset(&b);
        agb_putb64(&b, longdata, sizeof longdata);
        CHECK(b.len == 244 && memcmp(b.p, "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8gISIjJCUmJygpKissLS4vMDEyMzQ1Njc4OTo7PD0+P0BBQkNERUZHSElKS0xNTk9QUVJTVFVWV1hZWltcXV5fYGFiY2RlZmdoaWprbG1ub3BxcnN0dXZ3eHl6e3x9fn+AgYKDhIWGh4iJiouMjY6PkJGSk5SVlpeYmZqbnJ2en6ChoqOkpaanqKmqq6ytrq+wsbKztA==", 244) == 0);
        agb_free(&b);
    }

    /* two pictures: the result is an array with the text, which has a line for each picture, and then the image blocks */
    net_reset(4096);
    net_add(two);
    net_add(t1);
    CHECK(ag_turn(A, "look", 4) == 0 && net.opens == 2);
    m = messages_of(1, &l);
    CHECK(has(m, l, "{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_x\",\"content\":[{\"type\":\"text\",\"text\":\"a\\n=> 2\\n"
                    "[picture 1: JPEG, 320 x 240 pixels, 29 bytes]\\n[picture 2: PNG, 3 x 2 pixels, 33 bytes]\"},"
                    "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"image/jpeg\",\"data\":\"" PIC_JPEG_B64 "\"}},"
                    "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"image/png\",\"data\":\"" PIC_PNG_B64 "\"}}]},"
                    "{\"type\":\"text\",\"text\":\"[harness] request 1 |"));
    CHECK(strstr(events, "[picture 2: PNG, 3 x 2 pixels, 33 bytes]>") != NULL);

    /* data that is not a picture, a frame without its end, a file without a frame header, too many bytes, a fifth picture */
    net_reset(4096);
    net_add(bad);
    net_add(t2);
    CHECK(ag_turn(A, "bad", 3) == 0);
    m = messages_of(1, &l);
    CHECK(has(m, l, "false\\trun:1: the data is not a JPEG, PNG or GIF file\\n"));
    CHECK(has(m, l, "false\\trun:1: the JPEG data does not end with FF D9"));
    CHECK(has(m, l, "false\\trun:1: the JPEG data is damaged before the start of the picture data\\n"));
    CHECK(has(m, l, "false\\trun:1: the picture has 300000 bytes; the limit is 262144\\n"));
    CHECK(has(m, l, "true\\t4\\nfalse\\trun:1: a script can give 4 pictures at most\\n[picture 1: GIF, 5 x 4 pixels, 14 bytes]\\n[picture 2: GIF"));
    CHECK(count_of(m, "\"media_type\":\"image/gif\"") == 4);
    /* these pictures are in the later requests too, byte for byte */
    net_reset(4096);
    net_add(t3);
    CHECK(ag_turn(A, "again", 5) == 0);
    m = messages_of(0, &l);
    CHECK(count_of(m, "\"type\":\"image\"") == 6);

    /* not in a script that the platform runs */
    CHECK(ag_script_exec(A, "return see(pic('jpeg'))", 23, "boot/x.lua", 1000, out, sizeof out) == 1);
    CHECK(strstr(out, "see() operates only in a script that you run in a turn") != NULL);

    /* The API refuses the request with a new picture: the harness takes the picture out, tells the model, and sends the
     * request again. The older pictures stay. */
    net_reset(4096);
    net_add(one);
    net_add(refused);
    net_add(look);
    net_add(t4);
    CHECK(ag_turn(A, "third", 5) == 0 && net.opens == 4);
    CHECK(strstr(events, "<STATUS:the API refused the request (HTTP 400 invalid_request_error: Could not process image); 1 picture(s) removed, "
                         "sending it again>") != NULL);
    CHECK(strstr(events, "<ERROR") == NULL);
    m = messages_of(1, &l);
    CHECK(count_of(m, "\"type\":\"image\"") == 7);
    m = messages_of(2, &l2);
    CHECK(count_of(m, "\"type\":\"image\"") == 6);
    CHECK(has(m, l2, "\"content\":[{\"type\":\"text\",\"text\":\"=> 1\\n[picture 1: JPEG, 320 x 240 pixels, 29 bytes]\"},{\"type\":\"text\",\"text\":"
                     "\"[harness] A picture was here. The API refused the request with it (HTTP 400 invalid_request_error: Could not process image), "
                     "so the harness removed it.\"}]},{\"type\":\"text\",\"text\":\"[harness] request"));
    /* ctx.get gives the text of such a result */
    m = messages_of(3, &l);
    CHECK(has(m, l, "user\\t[result] => 1\\n[picture 1: JPEG, 320 x 240 pixels, 29 bytes][harness] A picture was here."));
    ag_stats(A, &st);
    CHECK(st.messages == 16);

    /* a request that the API refuses for a different cause is not sent again */
    net_reset(4096);
    net_add(refused);
    CHECK(ag_turn(A, "fourth", 6) < 0 && net.opens == 1);
    CHECK(strstr(events, "<ERROR:HTTP 400 invalid_request_error: Could not process image>") != NULL);

    /* a compaction keeps the text of the result and says that the picture is gone */
    net_reset(4096);
    net_add(compact);
    net_add(t5);
    CHECK(ag_turn(A, "fifth", 5) == 0);
    m = messages_of(1, &l);
    CHECK(count_of(m, "\"type\":\"image\"") == 0);
    CHECK(has(m, l, "=> bye\\n[picture 1: JPEG, 320 x 240 pixels, 29 bytes]\\n[harness] The pictures of this result are not kept in a compaction."));
    ag_close(A);

    /* a model of a provider that takes no pictures */
    test_model = "deepseek-flash";
    net.host = "api.deepseek.com";
    A = open_agent();
    CHECK(A != NULL);
    sal_register(A->S, NULL, funcs);
    free(one);
    one = chunked(SSE_RUN("\"{\\\"code\\\": \\\"print(pcall(see, pic('jpeg')))\\\"}\"", 30), 80);
    net_reset(4096);
    net_add(one);
    net_add(t1);
    CHECK(ag_turn(A, "look", 4) == 0);
    m = messages_of(1, &l);
    CHECK(has(m, l, "false\\trun:1: this model cannot get pictures") && count_of(m, "\"type\":\"image\"") == 0);
    ag_close(A);
    net.host = NULL;
    test_model = NULL;
    result_limit = 300;
    free(two);
    free(bad);
    free(one);
    free(look);
    free(compact);
    free(t1);
    free(t2);
    free(t3);
    free(t4);
    free(t5);
}

int main(void)
{
    static const size_t steps[] = {1, 3, 7, 64, 4096};
    size_t i;
    test_json();
    for (i = 0; i < sizeof steps / sizeof steps[0]; i++)
        test_tool_loop(steps[i], i % 2 ? 5 : 1000);
    test_dropped();
    test_errors();
    test_stall();
    test_context();
    test_exec();
    test_session();
    test_tasks();
    test_events();
    test_user_control();
    test_provider();
    test_spend();
    test_parsing();
    test_keep_alive();
    test_open_alloc();
    test_turn_alloc();
    test_pictures();
    test_on_fail();
    net_reset(1);
    if (failures)
        printf("agent FAILED %d/%d\n", checks - failures, checks);
    else
        printf("agent ok %d/%d\n", checks, checks);
    return failures ? 1 : 0;
}
