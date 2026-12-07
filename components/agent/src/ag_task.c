/* Background tasks: script functions that the harness calls later, in the same interpreter.
 *
 * A script registers a function with task.every or task.after. The function then runs when it is due and no other
 * script runs: when the platform calls ag_tasks_run (between conversation turns, while it waits for the network), while
 * the harness waits before a retry, and while a script is in sleep(). There is one interpreter and no preemption, so a
 * task can be late, and two script functions never run at the same time.
 *
 * The functions are kept in the global table __tasks (id -> function), because the interpreter has no registry.
 * Each run has its own time limit. A task that raises an error or passes its limit is removed; the model gets a line
 * about it in its next message. What a task prints goes to a log of limited size, which task.log() returns.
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

/* A task was removed because it failed: write it to the log, and keep a line for the next message to the model */
static void report(ag_Agent *A, const char *name, const char *kind, const char *msg)
{
    char line[320];
    snprintf(line, sizeof line, "Background task \"%s\" was stopped: %s%.220s", name, kind, msg);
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
    if (t && t->period_ms == 0) {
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
    int top = sal_gettop(S), id = t->id, st;
    char label[64], name[sizeof t->name];

    /* Before any state changes: inside sleep() the stack of the script can be full, and the error leaves this function. */
    sal_checkstack(S, 4);
    strcpy(name, t->name);
    strcpy(A->cur_name, name);
    A->cur_task = id;
    A->deadline = t0 + t->limit_ms;     /* its own limit, also inside the sleep() of a script that has less time left */
    if (!nested && A->cfg.script_mark) {
        snprintf(label, sizeof label, "background task \"%s\"", name);
        A->cfg.script_mark(A->cfg.plat_ud, label, strlen(label), "task");
    }
    sal_pushcfunction(S, f_tramp);
    st = sal_pcall(S, 0, 0);
    if (!nested && A->cfg.script_mark)
        A->cfg.script_mark(A->cfg.plat_ud, NULL, 0, NULL);
    A->cur_task = 0;
    if (st != SAL_OK) {
        const char *msg = sal_tolstring(S, -1, NULL);
        char text[240];
        if (st == SAL_ERRLIMIT && msg && strcmp(msg, "time limit exceeded") == 0)
            snprintf(text, sizeof text, "%s (%d ms)", msg, (int)(A->deadline - t0));
        else
            snprintf(text, sizeof text, "%.200s", msg ? msg : "(error value is not a string)");
        report(A, name, st == SAL_ERRLIMIT ? "" : "error: ", text);
    }
    A->deadline = saved;
    sal_settop(S, top);
    t = find_id(A, id);         /* the function can stop or replace its own task */
    if (!t)
        return;
    t->runs++;
    t->last_ms = (int)(now(A) - t0);
    if (st != SAL_OK || t->period_ms == 0) {
        remove_task(A, t);
        return;
    }
    t->due += t->period_ms;
    if (t->due <= now(A))       /* late by a period or more: do not run the missed times */
        t->due = now(A) + t->period_ms;
}

/* Milliseconds until the next task is due; -1 = no tasks */
static int next_due(ag_Agent *A)
{
    int64_t best = -1, t = now(A);
    int i;
    for (i = 0; i < AG_MAX_TASKS; i++)
        if (A->tasks[i].id && (best < 0 || A->tasks[i].due < best))
            best = A->tasks[i].due;
    if (best < 0)
        return -1;
    return best <= t ? 0 : best - t > 1000000 ? 1000000 : (int)(best - t);
}

/* Run the tasks that are due, each one at most one time, the earliest first */
int ag_tasks_poll(ag_Agent *A, int nested)
{
    unsigned done = 0;
    int pass, was_aborted = A->aborted;
    if (!A->S || A->cur_task)
        return -1;
    for (pass = 0; pass < AG_MAX_TASKS; pass++) {
        int64_t t = now(A);
        int i, pick = -1;
        for (i = 0; i < AG_MAX_TASKS; i++)
            if (A->tasks[i].id && !(done & (1u << i)) && A->tasks[i].due <= t && (pick < 0 || A->tasks[i].due < A->tasks[pick].due))
                pick = i;
        if (pick < 0)
            break;
        done |= 1u << pick;
        run_task(A, &A->tasks[pick], nested);
        if (A->aborted && !was_aborted)     /* the user asked to stop while a task ran: the others wait */
            break;
    }
    return next_due(A);
}

int ag_tasks_run(ag_Agent *A)
{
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

static int add_task(sal_State *S, int nargs, int repeat)
{
    ag_Agent *A = agent_of(S);
    int64_t ms = sal_checkinteger(S, 1), limit;
    const char *name = NULL;
    size_t nlen = 0, k;
    ag_Task *t, *old;
    int i, id;
    char auto_name[16];

    if (ms < (repeat ? PERIOD_MIN_MS : 0) || ms > PERIOD_MAX_MS)
        sal_error(S, repeat ? "the period is %d to %d ms" : "the delay is %d to %d ms", repeat ? PERIOD_MIN_MS : 0, PERIOD_MAX_MS);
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
    t->limit_ms = (int)limit;
    sal_pushinteger(S, id);
    return 1;
}

static int f_every(sal_State *S, int nargs)
{
    return add_task(S, nargs, 1);
}

static int f_after(sal_State *S, int nargs)
{
    return add_task(S, nargs, 0);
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
        if (k->period_ms)
            agb_printf(b, "every %d ms, ", (int)k->period_ms);
        else
            agb_puts(b, "one time, ");
        agb_printf(b, "limit %d ms, runs %d, last run took %d ms, next in %d ms%s", k->limit_ms, k->runs, k->last_ms,
                   k->due > t ? (int)(k->due - t) : 0, k->id == A->cur_task ? " (running now)" : "");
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

static const sal_Reg task_funcs[] = {{"every", f_every}, {"after", f_after}, {"stop", f_stop}, {"list", f_list}, {"log", f_log}, {NULL, NULL}};

void ag_task_open(ag_Agent *A)
{
    A->tasklog_bol = 1;
    sal_register(A->S, "task", task_funcs);
    ag_adddoc(A, "task.every", "(ms, fn [, name [, limit_ms]])", "Registers fn as a background task: the harness calls fn() every ms milliseconds (at least 10), also after this script has ended. Returns the id of the task. A task with the same name is replaced. One run of fn can take limit_ms (default 1000, at most 10000). A task does not run while another script runs, except when that script is in sleep(), so it can be late. If fn raises an error or passes its limit, the task is stopped and a [harness] line tells you. ctx.drop and ctx.compact are not available in a task.");
    ag_adddoc(A, "task.after", "(ms, fn [, name [, limit_ms]])", "As task.every, but fn runs one time, ms milliseconds from now.");
    ag_adddoc(A, "task.stop", "(id or name)", "Removes a task. Returns true if there was one.");
    ag_adddoc(A, "task.list", "()", "Returns one line for each task: id, name, period, limit, number of runs, time of the last run, time to the next run.");
    ag_adddoc(A, "task.log", "([clear])", "Returns what the tasks printed (each line starts with the task name) and the lines about stopped tasks. Only the newest 4096 bytes are kept. task.log(true) also empties the log.");
}

void ag_task_close(ag_Agent *A)
{
    agb_free(&A->tasklog);
    agb_free(&A->tnote);
    memset(A->tasks, 0, sizeof A->tasks);
}
