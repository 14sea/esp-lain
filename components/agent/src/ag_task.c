/* Background tasks: script functions that the harness calls later, in the same interpreter.
 *
 * A script registers a function with task.every, task.after or task.on. The function then runs when it is due and no other
 * script runs: when the platform calls ag_tasks_run (between conversation turns, while it waits for the network), while
 * the harness waits before a retry, and while a script is in sleep(). There is one interpreter and no preemption, so a
 * task can be late, and two script functions never run at the same time.
 *
 * The functions are kept in the global table __tasks (id -> function), because the interpreter has no registry.
 * Each run has its own time limit. A task that raises an error or passes its limit is removed; the model gets a line
 * about it in its next message. What a task prints goes to a log of limited size, which task.log() returns.
 *
 * A task from task.on has no time: it is due when the platform signalled its event (ag_signal) since its last run
 * started. The platform records what occurred (for example the edges of a pin); the task reads that record.
 *
 * An interrupt of the user (Ctrl-C) stops one run only: a task that repeats stays. A driver is a task that always runs,
 * and the user must be able to stop a turn without the loss of the drivers. The platform removes tasks for the user
 * with ag_tasks_stop_all.
 */
#include <stdio.h>
#include "ag_int.h"

#define FN_TABLE "__tasks"
#define PERIOD_MIN_MS 10
#define PERIOD_MAX_MS 86400000
#define LIMIT_DEFAULT_MS 1000
#define LIMIT_MAX_MS 10000
#define LOG_MAX 4096            /* bytes of task output that are kept */
#define NOTE_MAX 1200           /* bytes of failure lines that wait for the model */

static ag_Agent *agent_of(sal_State *S)
{
    return sal_getuserdata(S);
}

static int64_t now(ag_Agent *A)
{
    return A->cfg.now_ms(A->cfg.plat_ud);
}

static ag_Task *find_id(ag_Agent *A, int id)
{
    int i;
    for (i = 0; i < AG_MAX_TASKS; i++)
        if (A->tasks[i].id == id && id)
            return &A->tasks[i];
    return NULL;
}

static ag_Task *find_name(ag_Agent *A, const char *name)
{
    int i;
    for (i = 0; i < AG_MAX_TASKS; i++)
        if (A->tasks[i].id && strcmp(A->tasks[i].name, name) == 0)
            return &A->tasks[i];
    return NULL;
}

/* Does the task stay after a run? */
static int repeats(const ag_Task *t)
{
    return t->period_ms != 0 || t->event[0] != 0;
}

static int is_due(const ag_Task *t, int64_t t_now)
{
    return t->event[0] ? t->signalled : t->due <= t_now;
}

int ag_signal(ag_Agent *A, const char *event)
{
    int i, n = 0;
    for (i = 0; i < AG_MAX_TASKS; i++) {
        ag_Task *t = &A->tasks[i];
        if (!t->id || !t->event[0] || strcmp(t->event, event) != 0)
            continue;
        n++;
        if (!t->signalled) {
            t->signalled = 1;
            t->due = now(A);        /* the sequence of the runs: the task that waits longest runs first */
        }
    }
    return n;
}

int ag_in_task(ag_Agent *A)
{
    return A->cur_task != 0;
}

int ag_tasks_count(ag_Agent *A)
{
    int i, n = 0;
    for (i = 0; i < AG_MAX_TASKS; i++)
        n += A->tasks[i].id != 0;
    return n;
}

/* ---- Log ---- */

static void log_raw(ag_Agent *A, const char *s, size_t n)
{
    ag_Buf *b = &A->tasklog;
    if (n > LOG_MAX / 2) {
        A->tasklog_lost += n - LOG_MAX / 2;
        s += n - LOG_MAX / 2;
        n = LOG_MAX / 2;
    }
    if (b->len + n > LOG_MAX) {     /* full: keep the newer half, and start it at a line start if there is one */
        size_t drop = b->len + n - LOG_MAX / 2;
        if (drop > b->len)
            drop = b->len;
        while (drop < b->len && b->p[drop - 1] != '\n')
            drop++;
        memmove(b->p, b->p + drop, b->len - drop);
        b->len -= drop;
        A->tasklog_lost += drop;
    }
    agb_put(b, s, n);
    if (b->oom) {                   /* no memory: this piece is lost; the log still works */
        b->oom = 0;
        A->tasklog_lost += n;
    }
}

/* Output of the task that runs now: each line gets the name of the task in front */
void ag_task_print(ag_Agent *A, const char *s, size_t n)
{
    size_t i, run = 0;
    for (i = 0; i <= n; i++) {
        if (i < n && s[i] != '\n')
            continue;
        if (i > run || i < n) {
            if (A->tasklog_bol) {
                log_raw(A, A->cur_name, strlen(A->cur_name));
                log_raw(A, ": ", 2);
                A->tasklog_bol = 0;
            }
            log_raw(A, s + run, i - run + (i < n));
            if (i < n)
                A->tasklog_bol = 1;
        }
        run = i + 1;
    }
}

static void log_line(ag_Agent *A, const char *line)
{
    if (!A->tasklog_bol)
        log_raw(A, "\n", 1);
    log_raw(A, line, strlen(line));
    log_raw(A, "\n", 1);
    A->tasklog_bol = 1;
}

/* Write a line to the log, and keep it for the next message to the model */
static void note_line(ag_Agent *A, const char *line)
{
    log_line(A, line);
    if (A->tnote.len + strlen(line) + 1 > NOTE_MAX) {
        A->tnote_more++;
        return;
    }
    agb_puts(&A->tnote, line);
    agb_putc(&A->tnote, '\n');
    if (A->tnote.oom) {
        A->tnote.oom = 0;
        A->tnote_more++;
    }
}

/* A task was removed: the model must know it */
static void report(ag_Agent *A, const char *name, const char *kind, const char *msg)
{
    char line[320];
    snprintf(line, sizeof line, "Background task \"%s\" was stopped: %s%.220s", name, kind, msg);
    note_line(A, line);
}

void ag_tell(ag_Agent *A, const char *text)
{
    char line[320];
    snprintf(line, sizeof line, "%.300s", text);
    note_line(A, line);
}

/* ---- Functions that run inside a protected call ---- */

/* Gets the function of task A->cur_task from the table and calls it. A one-time task leaves the table first. */
static int f_tramp(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    ag_Task *t = find_id(A, A->cur_task);
    (void)nargs;
    sal_getglobal(S, FN_TABLE);
    if (sal_type(S, -1) != SAL_TTABLE)
        sal_error(S, "the table " FN_TABLE " is gone");
    sal_geti(S, -1, A->cur_task);
    if (sal_type(S, -1) != SAL_TFUNCTION)
        sal_error(S, "the function of the task is gone");
    if (t && !repeats(t)) {
        sal_pushnil(S);
        sal_seti(S, -3, A->cur_task);
    }
    sal_call(S, 0, 0);
    return 0;
}

/* __tasks[A->forget_id] = nil */
static int f_forget(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    (void)nargs;
    sal_getglobal(S, FN_TABLE);
    if (sal_type(S, -1) == SAL_TTABLE) {
        sal_pushnil(S);
        sal_seti(S, -2, A->forget_id);
    }
    return 0;
}

/* Remove a task. Safe to call outside a script: the table access is inside a protected call. */
static void remove_task(ag_Agent *A, ag_Task *t)
{
    sal_State *S = A->S;
    int top = sal_gettop(S);
    A->forget_id = t->id;
    t->id = 0;
    sal_pushcfunction(S, f_forget);
    sal_pcall(S, 0, 0);
    sal_settop(S, top);
}

/* ---- Run ---- */

static void run_task(ag_Agent *A, ag_Task *t, int nested)
{
    sal_State *S = A->S;
    int64_t saved = A->deadline, t0 = now(A);
    int top = sal_gettop(S), id = t->id, st, base = A->nfail, saved_base = A->fail_base;
    char label[64], name[sizeof t->name];

    /* Before any state changes: inside sleep() the stack of the script can be full, and the error leaves this function. */
    sal_checkstack(S, 4);
    strcpy(name, t->name);
    strcpy(A->cur_name, name);
    t->signalled = 0;           /* a signal that comes during the run is for the next run */
    A->cur_task = id;
    A->deadline = t0 + t->limit_ms;     /* its own limit, also inside the sleep() of a script that has less time left */
    if (!nested && A->cfg.script_mark) {
        snprintf(label, sizeof label, "background task \"%s\"", name);
        A->cfg.script_mark(A->cfg.plat_ud, label, strlen(label), "task");
    }
    A->fail_base = base;
    sal_pushcfunction(S, f_tramp);
    st = sal_pcall(S, 0, 0);
    if (A->nfail > base) {      /* the run registered functions with on_fail; the error message stays on the stack below them */
        ag_Buf note;
        agb_init(&note, A);
        if (ag_fail_end(A, base, st != SAL_OK, &note) && note.len > 11) {
            char line[240];     /* the note without its line end and "[harness] " */
            snprintf(line, sizeof line, "Background task \"%s\": %.*s", name, (int)(note.len - 11 < 180 ? note.len - 11 : 180), note.p + 11);
            log_line(A, line);
        }
        agb_free(&note);
    }
    A->fail_base = saved_base;
    if (!nested && A->cfg.script_mark)
        A->cfg.script_mark(A->cfg.plat_ud, NULL, 0, NULL);
    A->cur_task = 0;
    t = find_id(A, id);         /* the function can stop or replace its own task */
    if (st != SAL_OK) {
        const char *msg = sal_tolstring(S, -1, NULL);
        char text[240];
        if (st == SAL_ERRLIMIT && msg && strcmp(msg, AG_MSG_INTERRUPT) == 0 && t && repeats(t)) {
            /* The user interrupted: only this run stops. (A one-time task cannot run again: its function is gone.) */
            snprintf(text, sizeof text, "Background task \"%s\": the user interrupted one run; the task stays", name);
            log_line(A, text);
            st = SAL_OK;
        } else {
            if (st == SAL_ERRLIMIT && msg && strcmp(msg, "time limit exceeded") == 0)
                snprintf(text, sizeof text, "%s (%d ms)", msg, (int)(A->deadline - t0));
            else
                snprintf(text, sizeof text, "%.200s", msg ? msg : "(error value is not a string)");
            report(A, name, st == SAL_ERRLIMIT ? "" : "error: ", text);
        }
    }
    A->deadline = saved;
    sal_settop(S, top);
    if (!t)
        return;
    t->runs++;
    t->last_ms = (int)(now(A) - t0);
    if (st != SAL_OK || !repeats(t)) {
        remove_task(A, t);
        return;
    }
    if (t->event[0])
        return;
    t->due += t->period_ms;
    if (t->due <= now(A))       /* late by a period or more: do not run the missed times */
        t->due = now(A) + t->period_ms;
}

/* Milliseconds until the next task is due; -1 = no tasks */
static int next_due(ag_Agent *A)
{
    int64_t best = -1, t = now(A);
    int i;
    for (i = 0; i < AG_MAX_TASKS; i++) {
        if (!A->tasks[i].id || (A->tasks[i].event[0] && !A->tasks[i].signalled))
            continue;           /* a task that waits for an event has no time */
        if (best < 0 || A->tasks[i].due < best)
            best = A->tasks[i].due;
    }
    if (best < 0)
        return -1;
    return best <= t ? 0 : best - t > 1000000 ? 1000000 : (int)(best - t);
}

/* The work of ag_tasks_stop_all. Call it only when no task runs: it changes the table of the functions. */
static void stop_all_now(ag_Agent *A)
{
    int i, upto = A->stop_upto;
    A->stop_upto = 0;
    for (i = 0; i < AG_MAX_TASKS; i++)
        if (A->tasks[i].id && A->tasks[i].id <= upto) {
            report(A, A->tasks[i].name, "", AG_MSG_STOP_ALL);
            remove_task(A, &A->tasks[i]);
        }
}

int ag_tasks_stop_all(ag_Agent *A)
{
    int n = ag_tasks_count(A);
    if (n)
        A->stop_upto = A->next_task_id;     /* a task that a script registers after this call stays */
    return n;
}

/* Run the tasks that are due, each one at most one time, the earliest first */
int ag_tasks_poll(ag_Agent *A, int nested)
{
    unsigned done = 0;
    int pass, was_aborted = A->aborted;
    if (!A->S || A->cur_task)
        return -1;
    if (A->stop_upto)
        stop_all_now(A);
    for (pass = 0; pass < AG_MAX_TASKS; pass++) {
        int64_t t = now(A);
        int i, pick = -1;
        for (i = 0; i < AG_MAX_TASKS; i++)
            if (A->tasks[i].id && !(done & (1u << i)) && is_due(&A->tasks[i], t) && (pick < 0 || A->tasks[i].due < A->tasks[pick].due))
                pick = i;
        if (pick < 0)
            break;
        done |= 1u << pick;
        run_task(A, &A->tasks[pick], nested);
        if (A->stop_upto) {                 /* the request came while the task ran */
            stop_all_now(A);
            break;
        }
        if (A->aborted && !was_aborted)     /* the user asked to stop while a task ran: the others wait */
            break;
    }
    return next_due(A);
}

int ag_tasks_run(ag_Agent *A)
{
    if (A->stop_upto && A->S && !A->in_script && !A->cur_task)      /* also when an interrupt request waits */
        stop_all_now(A);
    if (A->in_script || A->cur_task || ag_tasks_count(A) == 0)
        return next_due(A);
    if (A->cfg.poll && A->cfg.poll(A->cfg.plat_ud))     /* an interrupt request waits: do not start a task now */
        return next_due(A);
    return ag_tasks_poll(A, 0);
}

/* Wait ms milliseconds outside a script; the tasks that are due run. Stops early if the user asks to interrupt. */
void ag_wait(ag_Agent *A, int ms)
{
    int64_t end = now(A) + ms;
    for (;;) {
        int64_t left = end - now(A);
        int next;
        if (left <= 0)
            return;
        if (A->cfg.poll && A->cfg.poll(A->cfg.plat_ud)) {
            A->aborted = 1;
            return;
        }
        next = A->in_script ? -1 : ag_tasks_poll(A, 0);
        left = end - now(A);
        if (left <= 0)
            return;
        if (left > 100)
            left = 100;
        if (next >= 0 && next < left)
            left = next > 0 ? next : 1;
        A->cfg.sleep_ms(A->cfg.plat_ud, (int)left);
    }
}

/* Lines about failed tasks for the next message to the model. Returns 1 if a block was written.
 * The lines stay until ag_task_note_sent is called. */
int ag_task_note_put(ag_Agent *A, ag_Buf *c, int first)
{
    ag_Buf text;
    if (!A->tnote.len && !A->tnote_more)
        return 0;
    agb_init(&text, A);
    agb_puts(&text, "[harness] ");
    if (A->tnote.len)
        agb_put(&text, A->tnote.p, A->tnote.len);
    if (A->tnote_more)
        agb_printf(&text, "%d more task failure(s) are not shown here. task.log() has them.\n", A->tnote_more);
    if (text.len && text.p[text.len - 1] == '\n')
        text.len--;
    agb_puts(c, first ? "{\"type\":\"text\",\"text\":" : ",{\"type\":\"text\",\"text\":");
    agb_putjstr(c, text.p, text.len);
    agb_putc(c, '}');
    if (text.oom)
        c->oom = 1;
    agb_free(&text);
    A->tnote_sent = A->tnote.len;
    A->tnote_sent_more = A->tnote_more;
    return 1;
}

/* The message with the lines is in the context for good: remove what was sent (new lines can have arrived since) */
void ag_task_note_sent(ag_Agent *A)
{
    if (A->tnote_sent > A->tnote.len)
        A->tnote_sent = A->tnote.len;
    if (A->tnote_sent)
        memmove(A->tnote.p, A->tnote.p + A->tnote_sent, A->tnote.len - A->tnote_sent);
    A->tnote.len -= A->tnote_sent;
    A->tnote_more -= A->tnote_sent_more;
    A->tnote_sent = 0;
    A->tnote_sent_more = 0;
}

/* ---- Script functions ---- */

enum { T_AFTER, T_EVERY, T_ON };

static int add_task(sal_State *S, int nargs, int kind)
{
    ag_Agent *A = agent_of(S);
    int repeat = kind == T_EVERY;
    int64_t ms = 0, limit;
    const char *name = NULL, *event = NULL;
    size_t nlen = 0, elen = 0, k;
    ag_Task *t, *old;
    int i, id;
    char auto_name[16];

    if (kind == T_ON) {
        event = sal_checklstring(S, 1, &elen);
        if (elen == 0 || elen >= sizeof t->event)
            sal_error(S, "an event name has 1 to %d characters", (int)sizeof t->event - 1);
        for (k = 0; k < elen; k++)
            if (event[k] <= ' ' || event[k] >= 127 || event[k] == '"' || event[k] == '\\')
                sal_error(S, "an event name can contain only visible ASCII characters, and not '\"' or '\\'");
    } else {
        ms = sal_checkinteger(S, 1);
        if (ms < (repeat ? PERIOD_MIN_MS : 0) || ms > PERIOD_MAX_MS)
            sal_error(S, repeat ? "the period is %d to %d ms" : "the delay is %d to %d ms", repeat ? PERIOD_MIN_MS : 0, PERIOD_MAX_MS);
    }
    if (sal_type(S, 2) != SAL_TFUNCTION)
        sal_error(S, "argument 2 must be a function");
    if (nargs >= 3 && sal_type(S, 3) != SAL_TNIL)
        name = sal_checklstring(S, 3, &nlen);
    limit = sal_optinteger(S, nargs, 4, LIMIT_DEFAULT_MS);
    if (limit < 1 || limit > LIMIT_MAX_MS)
        sal_error(S, "the time limit of one run is 1 to %d ms", LIMIT_MAX_MS);
    if (name) {
        if (nlen == 0 || nlen >= sizeof t->name)
            sal_error(S, "a task name has 1 to %d characters", (int)sizeof t->name - 1);
        for (k = 0; k < nlen; k++)
            if (name[k] <= ' ' || name[k] >= 127 || name[k] == '"' || name[k] == '\\')
                sal_error(S, "a task name can contain only visible ASCII characters, and not '\"' or '\\'");
        if (name[0] >= '0' && name[0] <= '9')
            sal_error(S, "a task name does not start with a digit");
    }

    old = name ? find_name(A, name) : NULL;
    t = old;
    for (i = 0; !t && i < AG_MAX_TASKS; i++)
        if (!A->tasks[i].id)
            t = &A->tasks[i];
    if (!t)
        sal_error(S, "there are already %d tasks; stop one first", AG_MAX_TASKS);

    /* The table first: these calls can fail, and then nothing has changed */
    sal_getglobal(S, FN_TABLE);
    if (sal_type(S, -1) != SAL_TTABLE) {
        sal_pop(S, 1);
        sal_newtable(S);
        sal_pushvalue(S, -1);
        sal_setglobal(S, FN_TABLE);
    }
    id = ++A->next_task_id;
    sal_pushvalue(S, 2);
    sal_seti(S, -2, id);
    if (old) {                  /* a task with this name exists: the new one replaces it */
        sal_pushnil(S);
        sal_seti(S, -2, old->id);
    }
    sal_pop(S, 1);

    if (!name) {
        snprintf(auto_name, sizeof auto_name, "task%d", id);
        name = auto_name;
        nlen = strlen(auto_name);
    }
    memset(t, 0, sizeof *t);
    t->id = id;
    memcpy(t->name, name, nlen);
    t->period_ms = repeat ? ms : 0;
    t->due = now(A) + ms;
    if (event)
        memcpy(t->event, event, elen);     /* it runs after the next signal; one that came before this call is not for it */
    t->limit_ms = (int)limit;
    sal_pushinteger(S, id);
    return 1;
}

static int f_every(sal_State *S, int nargs)
{
    return add_task(S, nargs, T_EVERY);
}

static int f_after(sal_State *S, int nargs)
{
    return add_task(S, nargs, T_AFTER);
}

static int f_on(sal_State *S, int nargs)
{
    return add_task(S, nargs, T_ON);
}

static int f_stop(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    ag_Task *t;
    (void)nargs;
    if (sal_type(S, 1) == SAL_TSTRING)
        t = find_name(A, sal_checklstring(S, 1, NULL));
    else
        t = find_id(A, (int)sal_checkinteger(S, 1));
    if (t) {
        sal_getglobal(S, FN_TABLE);
        if (sal_type(S, -1) == SAL_TTABLE) {
            sal_pushnil(S);
            sal_seti(S, -2, t->id);
        }
        sal_pop(S, 1);
        t->id = 0;
    }
    sal_pushboolean(S, t != NULL);
    return 1;
}

static int f_list(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    ag_Buf *b = &A->tmp;
    int64_t t = now(A);
    int i;
    (void)nargs;
    agb_reset(b);
    for (i = 0; i < AG_MAX_TASKS; i++) {
        const ag_Task *k = &A->tasks[i];
        if (!k->id)
            continue;
        if (b->len)
            agb_putc(b, '\n');
        agb_printf(b, "%d %s: ", k->id, k->name);
        if (k->event[0])
            agb_printf(b, "on event %s, ", k->event);
        else if (k->period_ms)
            agb_printf(b, "every %d ms, ", (int)k->period_ms);
        else
            agb_puts(b, "one time, ");
        agb_printf(b, "limit %d ms, runs %d, last run took %d ms, ", k->limit_ms, k->runs, k->last_ms);
        if (k->event[0])
            agb_puts(b, k->signalled ? "next now" : "waits for the event");
        else
            agb_printf(b, "next in %d ms", k->due > t ? (int)(k->due - t) : 0);
        if (k->id == A->cur_task)
            agb_puts(b, " (running now)");
    }
    if (b->oom)
        sal_error(S, "not enough memory");
    sal_pushlstring(S, b->p, b->len);
    return 1;
}

static int f_log(sal_State *S, int nargs)
{
    ag_Agent *A = agent_of(S);
    ag_Buf *b = &A->tmp;
    int clear = nargs >= 1 && sal_toboolean(S, 1);
    agb_reset(b);
    if (A->tasklog_lost)
        agb_printf(b, "[%lu bytes of older output are gone]\n", (unsigned long)A->tasklog_lost);
    if (A->tasklog.len)
        agb_put(b, A->tasklog.p, A->tasklog.len);
    if (b->oom)
        sal_error(S, "not enough memory");
    sal_pushlstring(S, b->p, b->len);
    if (clear) {
        agb_reset(&A->tasklog);
        A->tasklog_lost = 0;
        A->tasklog_bol = 1;
    }
    return 1;
}

static const sal_Reg task_funcs[] = {{"every", f_every}, {"after", f_after}, {"on", f_on},  {"stop", f_stop},
                                     {"list", f_list},   {"log", f_log},     {NULL, NULL}};

void ag_task_open(ag_Agent *A)
{
    A->tasklog_bol = 1;
    sal_register(A->S, "task", task_funcs);
    ag_adddoc(A, "task.every", "(ms, fn [, name [, limit_ms]])", "Registers fn as a background task: the harness calls fn() every ms milliseconds (at least 10), also after this script has ended. Returns the id of the task. A task with the same name is replaced. One run of fn can take limit_ms (default 1000, at most 10000). A task does not run while another script runs, except when that script is in sleep(), so it can be late. If fn raises an error or passes its limit, the task is stopped and a [harness] line tells you. An interrupt of the user stops one run only; the task stays. ctx.drop and ctx.compact are not available in a task.");
    ag_adddoc(A, "task.after", "(ms, fn [, name [, limit_ms]])", "As task.every, but fn runs one time, ms milliseconds from now.");
    ag_adddoc(A, "task.on", "(event, fn [, name [, limit_ms]])", "As task.every, but without a period: fn runs one time after the firmware signalled the event with this name. The help of the function that makes an event gives its name (for example gpio.watch). Signals that come before fn starts are one run; a signal during the run starts one more run. fn gets no arguments: it reads what occurred with the function of that device. A signal that came before this call does not start fn.");
    ag_adddoc(A, "task.stop", "(id or name)", "Removes a task. Returns true if there was one.");
    ag_adddoc(A, "task.list", "()", "Returns one line for each task: id, name, period or event, limit, number of runs, time of the last run, time to the next run.");
    ag_adddoc(A, "task.log", "([clear])", "Returns what the tasks printed (each line starts with the task name) and the lines about stopped tasks. Only the newest 4096 bytes are kept. task.log(true) also empties the log.");
}

void ag_task_close(ag_Agent *A)
{
    agb_free(&A->tasklog);
    agb_free(&A->tnote);
    memset(A->tasks, 0, sizeof A->tasks);
    A->stop_upto = 0;
}
