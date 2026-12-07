/* Test of the sal interpreter on the board: the same scripts as on the host, plus limits, timing and resource use.
 * The whole test set runs again every 5 seconds, so the host can connect to the serial port at any time and read one full round (SALTEST BEGIN ... SALTEST END).
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "sal.h"

#define TASK_STACK (48 * 1024)

#define EMBEDDED(name) \
    extern const char name##_start[] asm("_binary_" #name "_lua_start"); \
    extern const char name##_end[] asm("_binary_" #name "_lua_end");
EMBEDDED(basics) EMBEDDED(control) EMBEDDED(functions) EMBEDDED(tables) EMBEDDED(strings) EMBEDDED(gc) EMBEDDED(syntax) EMBEDDED(patterns)

static const struct {
    const char *name, *start, *end;
} scripts[] = {
    {"basics.lua", basics_start, basics_end},       {"control.lua", control_start, control_end},
    {"functions.lua", functions_start, functions_end}, {"tables.lua", tables_start, tables_end},
    {"strings.lua", strings_start, strings_end},    {"gc.lua", gc_start, gc_end},
    {"syntax.lua", syntax_start, syntax_end},   {"patterns.lua", patterns_start, patterns_end},
};

/* all memory of the interpreter is in PSRAM */
static size_t peak_bytes, cur_bytes;
static void *psram_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    void *p;
    (void)ud;
    if (nsize == 0) {
        heap_caps_free(ptr);
        cur_bytes -= osize;
        return NULL;
    }
    p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        cur_bytes = cur_bytes - osize + nsize;
        if (cur_bytes > peak_bytes)
            peak_bytes = cur_bytes;
    }
    return p;
}

static void writer(void *ud, const char *s, size_t n)
{
    (void)ud;
    fwrite(s, 1, n, stdout);
}

/* Hook: give up one tick for every 50 ms of CPU time (or the watchdog will complain); stop the script after the deadline */
static int64_t last_yield, deadline;
static void hook(sal_State *S, void *ud)
{
    int64_t now = esp_timer_get_time();
    (void)ud;
    if (deadline && now > deadline)
        sal_abort(S, "time limit exceeded");
    if (now - last_yield > 50000) {
        vTaskDelay(1);
        last_yield = esp_timer_get_time();
    }
}

static sal_State *open_state(size_t mem_limit)
{
    sal_Config cfg;
    sal_State *S;
    memset(&cfg, 0, sizeof cfg);
    cfg.alloc = psram_alloc;
    cfg.mem_limit = mem_limit;
    cfg.write = writer;
    S = sal_open(&cfg);
    if (S)
        sal_sethook(S, hook, NULL);
    deadline = 0;
    last_yield = esp_timer_get_time();
    return S;
}

static int pass, fail;

static void report(const char *name, int ok, const char *detail, int64_t us)
{
    if (ok)
        pass++;
    else
        fail++;
    printf("%s %-22s %6lld ms  %s\n", ok ? "ok  " : "FAIL", name, (long long)(us / 1000), detail ? detail : "");
}

/* Run a piece of code; the expected status code is want; the error message must contain text (can be NULL) */
static void expect(const char *name, const char *src, size_t mem_limit, int64_t budget, int64_t time_us, int want, const char *text)
{
    sal_State *S = open_state(mem_limit);
    char detail[160];
    int64_t t0;
    int st;
    const char *msg = "";
    if (!S) {
        report(name, 0, "cannot create state", 0);
        return;
    }
    if (budget)
        sal_setbudget(S, budget);
    t0 = esp_timer_get_time();
    if (time_us)
        deadline = t0 + time_us;
    st = sal_dostring(S, src, strlen(src), name);
    t0 = esp_timer_get_time() - t0;
    if (st != SAL_OK)
        msg = sal_tolstring(S, -1, NULL) ? sal_tolstring(S, -1, NULL) : "(not a string)";
    snprintf(detail, sizeof detail, "status %d %.100s", st, msg);
    report(name, st == want && (!text || strstr(msg, text)), detail, t0);
    sal_close(S);
}

static void run_all(void)
{
    size_t i;
    pass = fail = 0;
    printf("SALTEST BEGIN\n");
    for (i = 0; i < sizeof scripts / sizeof scripts[0]; i++) {
        sal_State *S = open_state(4 * 1024 * 1024);
        char detail[200];
        int64_t t0;
        int st;
        if (!S) {
            report(scripts[i].name, 0, "cannot create state", 0);
            continue;
        }
        peak_bytes = cur_bytes;
        t0 = esp_timer_get_time();
        /* the embedded text has one extra 0 at the end, so subtract it from the length */
        st = sal_dostring(S, scripts[i].start, (size_t)(scripts[i].end - scripts[i].start) - 1, scripts[i].name);
        t0 = esp_timer_get_time() - t0;
        if (st != SAL_OK)
            snprintf(detail, sizeof detail, "status %d: %.150s", st, sal_tolstring(S, -1, NULL) ? sal_tolstring(S, -1, NULL) : "?");
        else
            snprintf(detail, sizeof detail, "peak %u KB", (unsigned)(peak_bytes / 1024));
        report(scripts[i].name, st == SAL_OK, detail, t0);
        sal_close(S);
    }
    /* sandbox */
    expect("budget", "pcall(function() while true do end end)", 0, 200000, 0, SAL_ERRLIMIT, "instruction limit exceeded");
    expect("memory limit", "local t = {} pcall(function() for i = 1, 1e9 do t[i] = ('x'):rep(1000) .. i end end)",
           300 * 1024, 0, 0, SAL_ERRLIMIT, "not enough memory");
    expect("time limit 200 ms", "pcall(function() while true do end end)", 0, 0, 200000, SAL_ERRLIMIT, "time limit exceeded");
    expect("deep recursion", "local function f(n) return f(n + 1) + 1 end local ok, m = pcall(f, 1) assert(not ok and m:find('stack overflow', 1, true))",
           0, 0, 0, SAL_OK, NULL);
    /* speed */
    expect("fib(24)", "local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end assert(fib(24) == 46368)",
           0, 0, 0, SAL_OK, NULL);
    expect("loop 1e6", "local s = 0 for i = 1, 1000000 do s = s + i end assert(s == 500000500000)", 0, 0, 0, SAL_OK, NULL);
    expect("table 1e5", "local t = {} for i = 1, 100000 do t[i] = i end local s = 0 for i = 1, #t do s = s + t[i] end assert(s == 5000050000)",
           0, 0, 0, SAL_OK, NULL);
    expect("float math", "local s = 0.0 for i = 1, 100000 do s = s + i / 3 end assert(s > 0)", 0, 0, 0, SAL_OK, NULL);
    expect("string 1e4", "local p = {} for i = 1, 10000 do p[i] = 'k' .. i end assert(#table.concat(p) == 48894)", 0, 0, 0, SAL_OK, NULL);

    printf("leak check: %u bytes still allocated\n", (unsigned)cur_bytes);
    printf("task stack: %u of %u bytes never used\n", (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)TASK_STACK);
    printf("heap free: internal %u, psram %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    printf("SALTEST END pass=%d fail=%d\n", pass, fail);
    fflush(stdout);
}

static void test_task(void *arg)
{
    (void)arg;
    for (;;) {
        run_all();
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void app_main(void)
{
    xTaskCreatePinnedToCore(test_task, "saltest", TASK_STACK, NULL, 5, NULL, 1);
}
