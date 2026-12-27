/*
 * agent - the esp-lain harness: conversation loop, Claude API client, context store, script tool.
 *
 * Pure C99, no platform dependency. The platform (the test program on the host, the ESP32-S3 firmware) provides:
 *   - A TLS byte stream to port 443 of the API host (ag_Transport). TLS itself is not implemented here.
 *   - A clock, output, and polling (yield the CPU, check if the user wants to interrupt)
 * HTTP/1.1, chunked encoding, SSE and JSON are all done inside this component.
 *
 * The one tool returns text. A script can also give pictures to the model (the script function see): they go into
 * the result of the tool as image blocks.
 *
 * The API key is kept in memory by the caller only. This component does not copy, store or print it.
 */
#ifndef AGENT_H
#define AGENT_H

#include <stddef.h>
#include <stdint.h>
#include "sal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ag_Agent ag_Agent;

/* Same convention as sal_Alloc: nsize == 0 frees; ptr == NULL allocates new */
typedef void *(*ag_Alloc)(void *ud, void *ptr, size_t osize, size_t nsize);

/* A TLS connection. There is one at a time. Without ag_Config.keep_alive, each request opens it once and closes it
 * once. With keep_alive, the harness keeps it open after a complete answer and sends the next request on it. */
typedef struct ag_Transport {
    void *ud;
    int (*open)(void *ud, const char *host, int port);          /* 0 = success; <0 = failure */
    int (*write)(void *ud, const void *data, size_t len);       /* 0 = all written; <0 = failure */
    int (*read)(void *ud, void *buf, size_t cap);               /* >0 = byte count; 0 = peer closed; <0 = failure */
    void (*close)(void *ud);
    /* Optional (can be NULL): as read, but waits ms milliseconds at most; -2 = no data in that time. With keep_alive,
     * the harness uses it to read the few bytes that end a response after the last event of the model. Without
     * it, the connection is kept only when these bytes came together with that event. */
    int (*read_ms)(void *ud, void *buf, size_t cap, int ms);
} ag_Transport;

/* Events for the UI. s is not 0-terminated; its length is n. */
enum {
    AG_EV_TEXT,         /* A piece of the model's answer text (streamed, a little at a time) */
    AG_EV_TEXT_END,     /* One text block ended */
    AG_EV_THINKING,     /* A piece of the thinking summary */
    AG_EV_THINKING_END,
    AG_EV_TOOL_CODE,    /* The script the model wants to run (complete) */
    AG_EV_TOOL_RESULT,  /* Script output (already truncated to what is sent back to the model) */
    AG_EV_STATUS,       /* Meter line, retry notice, etc. */
    AG_EV_ERROR         /* Error description */
};
typedef void (*ag_EventFn)(void *ud, int ev, const char *s, size_t n);

typedef struct ag_Config {
    /* Not 0: keep the connection to the API open between requests. This saves the start of a TLS connection (1 to
     * 2 seconds on an ESP32-S3) for each request after the first one. A connection that was idle for more than
     * 30 seconds is not used again. */
    int keep_alive;
    ag_Alloc alloc;             /* NULL = realloc/free */
    void *alloc_ud;
    ag_Transport transport;
    ag_EventFn event;
    void *event_ud;
    int64_t (*now_ms)(void *ud);        /* Monotonic clock */
    void (*sleep_ms)(void *ud, int ms);
    int (*poll)(void *ud);              /* Called about every 1000 script instructions; non-0 return = user wants to interrupt. May be NULL */
    void *plat_ud;                      /* ud for the three functions above and the two below */

    /* Called when a conversation starts (the first sentence into an empty context). Writes text for the end of the system
     * prompt to buf (at most cap bytes, no 0 at the end) and returns its length. The system prompt then stays the same
     * until the conversation is cleared: a change in the middle would make the cache and the thinking blocks invalid.
     * The platform uses it for what the model must know from earlier conversations. May be NULL. */
    size_t (*session_text)(void *ud, char *buf, size_t cap);
    /* Called before each script starts (source text, length, chunk name) and after it ends (code == NULL).
     * The platform can record this in memory that a reset keeps, to know later which script ran at a reset. May be NULL. */
    void (*script_mark)(void *ud, const char *code, size_t len, const char *chunkname);
    /* Called in the middle of a turn, when the harness makes the next message for the model (after the scripts of one
     * step ran). If the user said something in the meantime, the platform writes it to buf (at most cap bytes, no 0 at
     * the end) and returns its length. The text then goes into that message, so the model reads it at its next step
     * and not only after the turn. 0 = nothing. Not called when the user interrupted the turn. May be NULL. */
    size_t (*more_text)(void *ud, char *buf, size_t cap);

    const char *api_key;        /* The caller guarantees it stays valid until ag_close */
    const char *model;          /* NULL = "claude-opus-5-6" */
    /* Where the requests go. NULL = found from the name of the model with ag_provider(): the Claude API, or for
     * "deepseek-..." models the endpoint of DeepSeek that takes the message format of the Claude API. */
    const char *api_host, *api_path;
    const char *effort;         /* NULL = "high" */
    int max_tokens;             /* 0 = 32000 */
    /* The longest time that a reply can have keep-alive events only ("ping") and no other event. After it, the harness
     * closes the connection and sends the request again: bytes that arrive do not show that the reply makes progress.
     * A connection that is fully silent is a different case: the transport ends its read after its own time limit.
     * 0 = 5 minutes. */
    int stall_ms;
    const char *platform;       /* A short text for the system prompt: what hardware this is, how it talks to people */

    /* Prices in nano-USD per token (= USD per million tokens x 1000). 0 = the prices that ag_provider() knows for
     * the model */
    int64_t price_in, price_out, price_cache_read, price_cache_write;
    int64_t spend_cap_nusd;     /* Hard spending limit (nano-USD); 0 = 2 USD */

    size_t script_mem;          /* Memory limit of the script interpreter; 0 = 2 MB */
    int script_timeout_ms;      /* Default script time limit; 0 = 10 seconds */
    int script_timeout_max_ms;  /* Longest time limit the model can ask for; 0 = 10 minutes */
    size_t result_limit;        /* Max bytes of script output sent back to the model; 0 = 6000 */
    size_t image_limit;         /* Max bytes of one picture that a script gives to the model with see(); 0 = 256 KB */

    /* Called once after the interpreter is built. The platform registers board functions here (use ag_adddoc to add help text) */
    void (*setup_script)(ag_Agent *A, sal_State *S, void *ud);
    void *setup_ud;
} ag_Config;

typedef struct ag_Stats {
    int requests;               /* Requests that were sent and got an answer */
    int messages;               /* Number of messages in the context */
    size_t context_bytes;       /* Memory used by the context */
    int64_t context_tokens;     /* Size of the context at the latest request (tokens) */
    int64_t in_tokens, out_tokens, cache_read_tokens, cache_write_tokens;   /* Totals */
    int64_t spent_nusd;         /* Estimated total spending (nano-USD), with the costs that the platform added */
    int64_t other_nusd;         /* The part of the total that the platform added with ag_spend */
    int thinking_dropped;       /* Thinking blocks the API dropped because the history was changed, total */
    int connections;            /* Connections that were opened; with keep_alive this is less than the requests */
} ag_Stats;

/* The API host and path for a model name (the two can be NULL if not wanted). The platform uses the host to know if a
 * new model belongs to a different provider: the API key of one provider must never go to another one. */
void ag_provider(const char *model, const char **host, const char **path);

ag_Agent *ag_open(const ag_Config *cfg);        /* Returns NULL on failure */
/* Closes the connection that keep_alive holds open, if there is one. For the platform: call it when the network
 * or the credentials change. It is not necessary: a connection that is of no use any more is found at the next
 * request, and a new one is opened. Call it in the task that calls ag_turn. */
void ag_disconnect(ag_Agent *A);
/* With keep_alive: opens the connection to the API now, so that the next request does not wait for the start of TLS.
 * For a platform that knows that a request comes soon (a person started to speak). A connection that is open and was
 * used in the last 10 seconds stays; an older one is replaced. The next request uses the connection if the server
 * did not close it in the meantime (one API did this after approximately 15 seconds without a request); if it did,
 * the request opens a new one, as always.
 * Returns 1 = opened, 0 = nothing to do (also while a request is in progress), -1 = failure (err has the cause).
 * Call it in the task that calls ag_turn. */
int ag_connect(ag_Agent *A, char *err, size_t errcap);
void ag_close(ag_Agent *A);

/* The user says one sentence; run until the model stops calling tools. 0 = normal end; <0 = error (reported through AG_EV_ERROR) */
int ag_turn(ag_Agent *A, const char *text, size_t len);

/* For a platform that stops a turn because the person said something new, and not because the person wants to cancel
 * it. Call it during the turn, before the poll callback reports the stop. Without it, the sentence of a turn that was
 * stopped before its first request got an answer goes out of the conversation again (the person usually says it one
 * more time). With it, the sentence stays, so the model reads the two sentences in their sequence. The effect is for
 * the turn that runs now only. */
void ag_keep_sentence(ag_Agent *A);

void ag_stats(ag_Agent *A, ag_Stats *out);
void ag_reset(ag_Agent *A);                     /* Clear the context (the spending total is kept) */

/* Adds a cost that the platform made outside the requests to the model (for example a request of a script to a
 * service that costs money) to the estimated spending. All costs have one total and one cap. nusd can be 0, to read
 * the result only, or negative, to correct an amount that was added before (not more than the platform added in all).
 * Returns the amount that is left below the cap (0 or less = the cap is reached). */
int64_t ag_spend(ag_Agent *A, int64_t nusd);
/* Changes the spending cap (nano-USD; 0 = the default, 2 USD). The platform uses it for a turn that must stop at a
 * smaller amount than the usual cap, and sets the usual cap again after that turn. */
void ag_set_cap(ag_Agent *A, int64_t nusd);

/* A note from the harness to the model about something that happened outside the conversation (for example: the board
 * reset while a script ran). It goes in front of the next sentence of the user, in its own block that starts with
 * "[harness] ". It is sent one time: the note is dropped when a request that carries it gets an answer. The text is copied.
 * A second call before that replaces the note. len == 0 removes it. */
void ag_note(ag_Agent *A, const char *text, size_t len);

/* Register the description of a script function; help() in a script can show it, and the system prompt lists the name and
 * the signature. The strings must stay valid (usually literals). */
void ag_adddoc(ag_Agent *A, const char *name, const char *signature, const char *doc);

/* Background tasks are script functions that a script registered with task.every or task.after. This call runs the ones
 * that are due. The platform calls it when it waits: between conversation turns, and while it waits for data from the
 * network inside ag_turn (from its transport read). Call it only from the thread that calls the other functions.
 * It does nothing while a script runs or while a request of the user to interrupt waits.
 * Returns the milliseconds until the next task is due (0 = now), or -1 if no task is due at a known time (there are
 * no tasks, or only tasks that wait for an event). */
int ag_tasks_run(ag_Agent *A);
int ag_tasks_count(ag_Agent *A);
/* Not 0 while the function of a background task runs: for a board function that must know who called it (a
 * background task can run in the middle of a script of a turn, while that script is in sleep()). */
int ag_in_task(ag_Agent *A);

/* Tells the harness that an event of the platform occurred (for example: a pin changed). Each background task that a
 * script registered for this name with task.on then runs one time, at the next point where tasks run. Signals that
 * come before that run are one signal; a signal during the run starts one more run. The name has 1 to 15 characters.
 * The harness does not keep a signal that no task waits for. Call it from the thread that calls the other functions;
 * the poll callback is a permitted place. Returns the number of tasks that wait for this event. */
int ag_signal(ag_Agent *A, const char *event);

/* Removes all background tasks, for the platform (for example for a command of the user). Call it from the thread that
 * calls the other functions; the poll callback is a permitted place. The tasks go at the next point where a task can
 * start, and a task that runs at this moment is stopped first. A task that a script registers after this call stays.
 * The model gets a [harness] line for each removed task in its next message. Returns the number of tasks. */
int ag_tasks_stop_all(ag_Agent *A);

/* A line from the platform for the model about something that happened outside its scripts (for example: the user
 * stopped the outputs of the board). It goes the same way as the lines about stopped tasks: into the next message that
 * the harness makes for the model, also in the middle of a turn, and into task.log(). The text is copied (at most 300
 * bytes). Call it from the thread that calls the other functions; the poll callback is a permitted place. */
void ag_tell(ag_Agent *A, const char *text);

/* Runs a script in the script state, outside a conversation turn (for example a boot script).
 * `out` gets the same text that the model gets for a script: the printed output, the returned values or the error.
 * Returns 0 if the script ended normally, 1 if it failed or was stopped. Do not call it from a script function. */
int ag_script_exec(ag_Agent *A, const char *code, size_t len, const char *chunkname, int timeout_ms, char *out, size_t outcap);

/* For script functions that wait (I/O, network). Checks the time limit and the interrupt request of the user: if the
 * script must stop, this call does not return. If not, it returns the milliseconds left before the time limit (at least 1).
 * Call it between short waits, and keep no resource that a non-local exit would leak. */
int ag_script_left(sal_State *S);

#ifdef __cplusplus
}
#endif

#endif
