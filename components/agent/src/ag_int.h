/* Declarations used inside the agent component */
#ifndef AG_INT_H
#define AG_INT_H

#include <stdarg.h>
#include <string.h>
#include "agent.h"

#define AG_API_VERSION "2026-10-21"
/* thinking-binding-controls: after the model edits its own history, the API drops invalid thinking blocks and does not return an error
 * server-side-fallback: when the safety classifier refuses, the server switches the model and runs again */
#define AG_BETAS "thinking-binding-controls-2026-08-01,server-side-fallback-2026-07-01"

#define AG_MAX_DOCS 80
#define AG_MAX_DROPS 64
#define AG_MAX_LINE (2u * 1024 * 1024)      /* Longest SSE line */
#define AG_MAX_HEADER 8192
#define AG_MAX_TASKS 16
/* keep_alive: a connection that nobody used for this time is not used again. A router or the server can drop an idle
 * connection without a message, and a request on it would then wait for the read timeout of the platform. */
#define AG_KEEP_IDLE_MS 30000
/* ag_connect: a connection that was idle for less than this time stays. An older one is replaced, so that a request
 * that comes in the next AG_KEEP_IDLE_MS - AG_CONNECT_FRESH_MS milliseconds can use the connection. */
#define AG_CONNECT_FRESH_MS 10000
#define AG_SESSION_CAP 8192                 /* Most bytes that cfg.session_text can add to the system prompt */

/* ---- Growable byte buffer. On out of memory, oom is set and later appends do nothing; check it once when done ---- */
typedef struct ag_Buf {
    ag_Agent *A;
    char *p;
    size_t len, cap;
    int oom;
} ag_Buf;

void agb_init(ag_Buf *b, ag_Agent *A);
void agb_free(ag_Buf *b);
void agb_reset(ag_Buf *b);                          /* Length to zero, memory kept */
void agb_put(ag_Buf *b, const void *data, size_t n);
void agb_puts(ag_Buf *b, const char *s);
void agb_putc(ag_Buf *b, char c);
void agb_printf(ag_Buf *b, const char *fmt, ...);   /* At most 255 bytes per call */
void agb_putjstr(ag_Buf *b, const char *s, size_t n);   /* Quoted JSON string; invalid UTF-8 becomes U+FFFD */
void agb_putb64(ag_Buf *b, const void *data, size_t n);  /* Base64 with padding, no line breaks */
char *agb_detach(ag_Buf *b, size_t *len, size_t *cap);  /* Hand over the memory; free it later by cap; returns NULL on oom */

void *ag_realloc(ag_Agent *A, void *p, size_t osize, size_t nsize);

/* ---- JSON: no tree is built; search directly in the text ---- */
/* Skip one value at p; *vend points after it. 0 = valid; -1 = invalid or truncated */
int agj_skip(const char *p, const char *end, const char **vend);
/* p points to an object. Find key; if found, return 1 and give the range of the value */
int agj_get(const char *p, const char *end, const char *key, const char **vp, const char **vend);
/* Look up "a.b.c" level by level */
int agj_path(const char *p, const char *end, const char *path, const char **vp, const char **vend);
/* The value is a string: decode and append to out, return 0; if it is not a string, return -1 */
int agj_str(ag_Buf *out, const char *vp, const char *vend);
/* The value is a string and equals lit */
int agj_streq(const char *vp, const char *vend, const char *lit);
/* If the value is an integer, return it; else return def */
int64_t agj_int(const char *vp, const char *vend, int64_t def);
/* Decode a short string value into a fixed array (truncate if too long), return the length; -1 if not a string */
int agj_strn(char *dst, size_t cap, const char *vp, const char *vend);
/* Array: p points to '['. Get the elements in order; use: for (it = agj_first(p, end); it; it = agj_next(it, end, &ve)) */
const char *agj_first(const char *p, const char *end);              /* First element; NULL for an empty array */
const char *agj_next(const char *elem, const char *end);            /* Next element; NULL when there are no more */

/* ---- Context (conversation record) ---- */
#define MSG_TOOL_USE 1u         /* The assistant message contains tool_use */
#define MSG_TOOL_RESULT 2u      /* The user message contains tool_result */
#define MSG_PICTURE 4u          /* The user message contains an image block that no answer of the API confirmed yet */

typedef struct ag_Msg {
    char role;                  /* 'u' or 'a' */
    unsigned flags;
    char *json;                 /* JSON text of the content array, sent back unchanged */
    size_t len, cap;
} ag_Msg;

int agc_append(ag_Agent *A, char role, unsigned flags, ag_Buf *content);    /* Takes over the memory of content; 0 = success */
void agc_clear(ag_Agent *A);
/* Delete block blk of message msg (both count from 0). Only thinking blocks, and never make a message empty */
void agc_remove_thinking(ag_Agent *A, int msg, int blk);
void agc_pop(ag_Agent *A);                     /* Delete the last one */
/* Delete messages a..b (count from 1). If the rules are broken, return a description; on success, return NULL */
const char *agc_drop(ag_Agent *A, int a, int b);
/* Replace each image block in the script results of message msg (counts from 0) with a text block that says why.
 * Returns the number of pictures that were removed, or -1 if there was not enough memory (the message is not changed). */
int agc_strip_pictures(ag_Agent *A, int msg, const char *why);
/* Appends the text of the content of a tool_result: a string, or an array of text and image blocks */
int ag_result_text(ag_Buf *out, const char *v, const char *ve);    /* returns the number of pictures */

/* ---- HTTP + SSE ---- */
typedef struct ag_Http {
    int status;                 /* HTTP status code; 0 = not read yet */
    int retry_after;            /* Seconds; 0 if none */
} ag_Http;
/* Send one POST and pass the response body to body(). The request body of body_len bytes is written by emit() (emit is called once).
 * Returns 0 = all received; <0 = connection or protocol error (description in err). The HTTP status code is in h->status. */
typedef void (*ag_EmitFn)(ag_Agent *A, void *ud, void (*sink)(void *sud, const char *s, size_t n), void *sud);
typedef int (*ag_BodyFn)(void *ud, const char *data, size_t n);     /* Non-0 return = not wanted, stop */
int ag_http_post(ag_Agent *A, ag_Http *h, const char *path, ag_EmitFn emit, void *emit_ud,
                 ag_BodyFn body, void *body_ud, char *err, size_t errcap);
void ag_http_close(ag_Agent *A);    /* closes the connection that is kept for the next request, if there is one */

/* SSE line splitter: feed bytes in; fn is called once for each data: line */
typedef struct ag_Sse {
    ag_Buf line;
    int (*fn)(void *ud, const char *data, size_t n);
    void *ud;
} ag_Sse;
int ag_sse_feed(ag_Sse *s, const char *data, size_t n);
int ag_sse_flush(ag_Sse *s);        /* at the end of the stream: a last line without a line end */

/* ---- Result of one API request ---- */
typedef struct ag_Reply {
    ag_Buf content;             /* The assistant content array (JSON) */
    int nblocks;
    unsigned flags;             /* MSG_TOOL_USE */
    char stop_reason[24];
    char model[48];             /* The model that actually answered (may be the fallback) */
    int64_t in_tokens, out_tokens, cache_read, cache_write;
    int dropped;                /* Thinking blocks the API dropped in this request */
    struct {
        int msg, blk;           /* Which block of which message (count from 0) */
    } drops[AG_MAX_DROPS];
    int ndrops;
    char err[256];              /* Not empty = this request failed */
    int retryable;
    int http_status;            /* The status code of the response; 0 = there was none */
} ag_Reply;

/* Send one request (no retry). Returns 0 = got a complete answer */
int ag_api_request(ag_Agent *A, ag_Reply *r);

/* ---- Script tool ---- */
int ag_script_open(ag_Agent *A);
void ag_script_close(ag_Agent *A);
/* Run a script and append the result (truncated) to out. Returns 1 = script error or limit exceeded.
 * The pictures that the script gave with see() are then in A->pics (A->npics of them); the caller frees A->pics. */
int ag_script_run(ag_Agent *A, const char *code, size_t len, int timeout_ms, ag_Buf *out);
#define AG_PICS_MAX 4           /* pictures in the result of one script */
/* The functions that on_fail registered. A script or one run of a background task started when A->nfail was base and
 * has ended now. failed not 0: call its functions, the newest first, each one with a time limit of AG_FAIL_MS; a line
 * for each one that fails goes to note. Then forget them. Returns the number of functions that were called. */
int ag_fail_end(ag_Agent *A, int base, int failed, ag_Buf *note);
#define AG_FAIL_MAX 8           /* functions that one script or one run of a task can register */
#define AG_FAIL_MS 2000

/* ---- Background tasks (ag_task.c) ---- */
typedef struct ag_Task {
    int id;                     /* 0 = free entry */
    char name[24];
    int64_t period_ms;          /* 0 = one time, or a task that waits for an event */
    int64_t due;                /* value of now_ms at which it runs next; for an event task, the time of the signal */
    char event[16];             /* not empty: the task runs after ag_signal with this name, and not on a timer */
    int signalled;              /* event task: a signal came since its last run started */
    int limit_ms;               /* time limit of one run */
    int runs, last_ms;          /* number of runs; time that the last run took */
} ag_Task;

#define AG_MSG_INTERRUPT "interrupted by the user"      /* error text of a script that the user stopped */
#define AG_MSG_STOP_ALL "the user removed all background tasks"
#define AG_MORE_MAX 4096        /* bytes of text of the user that one message can take in the middle of a turn */

void ag_task_open(ag_Agent *A);                 /* registers task.* in a new script state */
void ag_task_close(ag_Agent *A);
/* Run the tasks that are due. nested = called from inside a script (its sleep). Returns ms to the next task, -1 = none */
int ag_tasks_poll(ag_Agent *A, int nested);
void ag_task_print(ag_Agent *A, const char *s, size_t n);      /* print output of the task that runs now */
void ag_wait(ag_Agent *A, int ms);              /* wait outside a script; the tasks that are due run */
int ag_task_note_put(ag_Agent *A, ag_Buf *c, int first);       /* block with the lines about failed tasks; 1 = written */
void ag_task_note_sent(ag_Agent *A);

void ag_event(ag_Agent *A, int ev, const char *s, size_t n);
void ag_eventf(ag_Agent *A, int ev, const char *fmt, ...);

struct ag_Agent {
    ag_Config cfg;
    ag_Msg *msgs;
    int nmsg, capmsg;
    size_t ctx_bytes;
    ag_Buf sysprompt;           /* JSON string; built again each time a conversation starts */
    ag_Buf note;                /* Text of ag_note that was not delivered yet */

    sal_State *S;
    ag_Buf out;                 /* Output printed by the script */
    ag_Buf tmp;                 /* Temporary buffer for script functions to build return values */
    size_t out_dropped;         /* Bytes dropped because they exceeded the kept amount */
    int64_t deadline;           /* Deadline of the current script (now_ms) */
    int aborted;                /* The user asked to interrupt */
    int keep_sentence;          /* ag_keep_sentence: an interrupt does not take the sentence of this turn out */
    ag_Buf pics;                /* Image blocks (JSON, each one after a comma) of the script of the run tool that runs now */
    ag_Buf pic_lines;           /* One text line for each of them */
    int npics;
    int pics_on;                /* A script of the run tool runs now: see() operates */
    int pics_model;             /* The model takes pictures */
    char *compact;              /* Summary given when the script asks for compaction; non-NULL = compact after this round of tools ends */
    size_t compact_len;

    struct {
        const char *name, *sig, *doc;
    } docs[AG_MAX_DOCS];
    int ndocs;

    ag_Task tasks[AG_MAX_TASKS];
    int next_task_id;
    int cur_task;               /* Id of the task whose function runs now; 0 = none */
    char cur_name[24];
    int forget_id;              /* Argument of the protected call that removes a function from the table */
    int stop_upto;              /* ag_tasks_stop_all was called: the tasks with an id up to this one must go; 0 = no request */
    int in_script;              /* A script of the run tool, the platform or a boot file runs now */
    int nfail;                  /* Functions in the table of on_fail */
    int fail_base;              /* The entries above this one are from the script or the task run that runs now */
    int fail_idx;               /* Argument for the two functions that use the table inside a protected call */
    int in_cleanup;             /* A function from on_fail runs now: only its time limit stops it */
    ag_Buf tasklog;             /* What tasks printed, and the lines about stopped tasks */
    size_t tasklog_lost;        /* Bytes of older output that were dropped */
    int tasklog_bol;            /* The log is at the start of a line */
    ag_Buf tnote;               /* Lines about stopped tasks that the model did not get yet */
    size_t tnote_sent;          /* How much of tnote is in the message that waits for its answer */
    int tnote_more, tnote_sent_more;    /* Lines that did not fit into tnote */

    ag_Stats st;
    int conn_up;                /* keep_alive: the transport is open and no response is in progress on it */
    char conn_host[80];         /* the host of that connection */
    int64_t conn_idle_ms;       /* the time (cfg.now_ms) when its last response ended, or when ag_connect opened it */
    int posting;                /* a request is in progress (the platform can run code of scripts while it waits) */
    int turn;                   /* Request number */
    char meter[400];            /* Meter line of the previous request; the next user message carries it */
};

#endif
