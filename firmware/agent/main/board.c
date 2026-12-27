/* Board functions that scripts can call. For now there are only a few basic ones: system information and GPIO. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "board.h"
#include "net.h"

int board_fail(sal_State *S, const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sal_pushnil(S);
    sal_pushstring(S, buf);
    return 2;
}

void *board_tmp(size_t n)
{
    static void *last;
    heap_caps_free(last);
    last = heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return last;
}

/* ---- The log lines of ESP-IDF, kept for the model ----
 * The drivers of ESP-IDF report problems as log lines (level "warning" and above in this firmware). The lines go to the
 * USB console, where only the person sees them. This record keeps the newest ones, and sys.log() gives them to a
 * script: the model can then see why a function failed. The record is in PSRAM, because internal RAM is short. */
#define LOG_CAP 4096
static char *s_log;
static size_t s_log_head, s_log_len;        /* head: where the next byte goes; len: bytes in the record */
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_log_prev;

/* Each task can call this, also one with a small stack: one line of 128 bytes at most, and a short lock. */
static int log_vprintf(const char *fmt, va_list ap)
{
    char line[128];
    va_list cp;
    int n, i, esc = 0;
    va_copy(cp, ap);
    n = vsnprintf(line, sizeof line, fmt, cp);
    va_end(cp);
    if (n > (int)sizeof line - 1)
        n = (int)sizeof line - 1;
    taskENTER_CRITICAL(&s_log_mux);
    for (i = 0; i < n; i++) {
        char c = line[i];
        if (c == '\033')            /* a colour code for the terminal: skip it up to its last character, 'm' */
            esc = 1;
        if (esc) {
            if (c == 'm')
                esc = 0;
            continue;
        }
        if (c == '\r')
            continue;
        s_log[s_log_head] = c;
        s_log_head = (s_log_head + 1) % LOG_CAP;
        if (s_log_len < LOG_CAP)
            s_log_len++;
    }
    taskEXIT_CRITICAL(&s_log_mux);
    return s_log_prev ? s_log_prev(fmt, ap) : n;
}

void board_log_record_init(void)
{
    s_log = heap_caps_malloc(LOG_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_log)
        s_log_prev = esp_log_set_vprintf(log_vprintf);
}

/* sys.log([clear]) returns the record as one string, the oldest line first */
static int f_sys_log(sal_State *S, int nargs)
{
    char *copy = board_tmp(LOG_CAP);
    size_t n = 0, start;
    int clear = nargs >= 1 && sal_toboolean(S, 1);
    if (!s_log || !copy)
        return board_fail(S, "the log record is not available");
    taskENTER_CRITICAL(&s_log_mux);
    n = s_log_len;
    start = (s_log_head + LOG_CAP - n) % LOG_CAP;
    if (start + n <= LOG_CAP) {
        memcpy(copy, s_log + start, n);
    } else {
        memcpy(copy, s_log + start, LOG_CAP - start);
        memcpy(copy + (LOG_CAP - start), s_log, n - (LOG_CAP - start));
    }
    if (clear)
        s_log_len = 0;
    taskEXIT_CRITICAL(&s_log_mux);
    if (n == LOG_CAP) {         /* the oldest line is cut: start at the first complete line */
        char *nl = memchr(copy, '\n', n);
        size_t skip = nl ? (size_t)(nl - copy) + 1 : 0;
        sal_pushlstring(S, copy + skip, n - skip);
    } else {
        sal_pushlstring(S, copy, n);
    }
    return 1;
}

/* sys.info() returns a table */
static int f_sys_info(sal_State *S, int nargs)
{
    uint8_t mac[6] = {0};
    char buf[24];
    (void)nargs;
    sal_newtable(S);
    sal_pushinteger(S, (int64_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    sal_setfield(S, -2, "free_internal");
    sal_pushinteger(S, (int64_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    sal_setfield(S, -2, "free_psram");
    sal_pushinteger(S, (int64_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    sal_setfield(S, -2, "min_free_internal");
    sal_pushinteger(S, esp_timer_get_time() / 1000000);
    sal_setfield(S, -2, "uptime_s");
    sal_pushinteger(S, (int64_t)store_reset_reason());
    sal_setfield(S, -2, "reset_reason");
    sal_pushstring(S, esp_get_idf_version());
    sal_setfield(S, -2, "idf");
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(buf, sizeof buf, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    sal_pushstring(S, buf);
    sal_setfield(S, -2, "mac");
    {
        char ip[NET_IP_LEN];
        sal_pushstring(S, net_ip(ip));
    }
    sal_setfield(S, -2, "ip");
    sal_pushinteger(S, net_rssi());
    sal_setfield(S, -2, "rssi");
    sal_pushinteger(S, (int64_t)uxTaskGetStackHighWaterMark(NULL));
    sal_setfield(S, -2, "stack_free");
    sal_pushboolean(S, store_safe_mode());
    sal_setfield(S, -2, "safe_mode");
    return 1;
}

static int f_sys_micros(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, esp_timer_get_time());
    return 1;
}

/* sys.delay_us(us): waits without giving up the CPU, for short exact delays */
static int f_sys_delay_us(sal_State *S, int nargs)
{
    int64_t us = sal_checkinteger(S, 1);
    (void)nargs;
    if (us < 0 || us > 20000)
        sal_error(S, "sys.delay_us takes 0 to 20000; use sleep(ms) for longer waits");
    /* The interpreter looks at the time limit only once in many instructions, and many delays add up to seconds:
     * check the limit here too. poll_abort() also gives the idle task one tick every 50 ms. */
    ag_script_left(S);
    esp_rom_delay_us((uint32_t)us);
    return 0;
}

/* Scripts must not touch these pins: 19/20 are USB (the conversation uses it), 26-37 connect flash and PSRAM */
int board_check_pin(sal_State *S, int arg)
{
    int64_t pin = sal_checkinteger(S, arg);
    if (pin < 0 || pin > 48 || pin == 19 || pin == 20 || (pin >= 22 && pin <= 37))
        sal_error(S, "GPIO %d is not available (19, 20: USB; 22-37: not bonded or flash and PSRAM)", (int)pin);
    return (int)pin;
}

static uint64_t s_out_pins;     /* the pins that gpio.mode made an output, for board_outputs_off */

void board_outputs_off(int *pwm, int *pins, int *dma)
{
    int pin;
    *pwm = periph_pwm_stop_all();
    *dma = dma_stop_all();
    *pins = 0;
    for (pin = 0; pin <= 48; pin++)
        if (s_out_pins >> pin & 1) {
            gpio_set_direction(pin, GPIO_MODE_INPUT);       /* as gpio.mode(pin, "in") */
            gpio_set_pull_mode(pin, GPIO_FLOATING);
            ++*pins;
        }
    s_out_pins = 0;
}

/* ---- The record of the edges of a pin ----
 *
 * A script cannot use interrupts, and a background task that reads a pin again and again sees only the level at
 * that moment: it loses short pulses, and it cannot measure times. So the firmware records the edges: an interrupt
 * writes the time and the level into a small ring for each watched pin, and a script reads the ring later
 * (gpio.events). The interrupt also sets a bit for the agent task, which then signals the event "gpio<pin>" to the
 * harness (board_pin_signals): a task from task.on runs soon after the edge, without a timer that polls.
 *
 * The interrupt handler is not in IRAM. While the flash is written (fs.write, /save) interrupts of this kind wait,
 * so an edge in that time gets a late time. */
#define WATCH_MAX 8
#define WATCH_RING 64               /* one entry stays empty: 63 edges */
#define WATCH_WIN_US 100000         /* more than WATCH_WIN_MAX edges in this time: the signal is too fast for this function */
#define WATCH_WIN_MAX 5000          /* (50,000 edges in a second; an interrupt for each one then takes most of the CPU time) */
typedef struct {
    int pin;                        /* -1 = free */
    gpio_int_type_t type;
    int64_t min_us, last_us;
    uint32_t head, tail;            /* the interrupt writes at head, the script reads at tail */
    uint32_t dropped;
    int64_t win_us;                 /* the start of the time window in which win_n counts the interrupts */
    uint32_t win_n;
    bool stopped;                   /* the edges came too fast: the interrupt of the pin is off until gpio.events */
    int64_t ev[WATCH_RING];         /* time in microseconds * 2 + level */
} Watch;
static Watch *s_watch[WATCH_MAX];   /* from the heap when a script asks for the first time; then kept */
static portMUX_TYPE s_watch_mux = portMUX_INITIALIZER_UNLOCKED;
static uint64_t s_watch_pending;    /* with the lock: pins that got an edge since the agent task looked */
static bool s_isr_service;

static void watch_isr(void *arg)
{
    Watch *w = arg;
    int64_t now = esp_timer_get_time();
    bool wake = false, stop = false;
    int pin;
    portENTER_CRITICAL_ISR(&s_watch_mux);
    pin = w->pin;
    /* A clock or a PWM output on a watched pin would make interrupts without end, and no task would run. */
    if (now - w->win_us > WATCH_WIN_US) {
        w->win_us = now;
        w->win_n = 0;
    }
    if (pin >= 0 && ++w->win_n > WATCH_WIN_MAX) {
        w->stopped = stop = true;
        s_watch_pending |= 1ULL << pin;
        wake = true;
    } else if (pin >= 0 && !(w->min_us && now - w->last_us < w->min_us)) {
        uint32_t next = (w->head + 1) % WATCH_RING;
        w->last_us = now;
        if (next == w->tail) {
            w->dropped++;
        } else {
            w->ev[w->head] = now * 2 + (gpio_get_level(w->pin) ? 1 : 0);
            w->head = next;
        }
        s_watch_pending |= 1ULL << w->pin;
        wake = true;
    }
    portEXIT_CRITICAL_ISR(&s_watch_mux);
    if (stop)
        gpio_intr_disable(pin);
    if (wake)
        board_wake_from_isr();      /* the agent task can be in a wait without a time limit */
}

static Watch *watch_of(int pin)
{
    int i;
    for (i = 0; i < WATCH_MAX; i++)
        if (s_watch[i] && s_watch[i]->pin == pin)
            return s_watch[i];
    return NULL;
}

/* gpio.mode resets the pin, and that switches its interrupt off: switch it on again */
static void watch_apply(Watch *w)
{
    gpio_set_intr_type(w->pin, w->type);
    if (!w->stopped)
        gpio_intr_enable(w->pin);
}

static void watch_remove(Watch *w)
{
    int pin = w->pin;
    gpio_intr_disable(pin);
    gpio_set_intr_type(pin, GPIO_INTR_DISABLE);
    gpio_isr_handler_remove(pin);
    portENTER_CRITICAL(&s_watch_mux);
    w->pin = -1;
    s_watch_pending &= ~(1ULL << pin);
    portEXIT_CRITICAL(&s_watch_mux);
}

bool board_pins_watched(void)
{
    int i;
    for (i = 0; i < WATCH_MAX; i++)
        if (s_watch[i] && s_watch[i]->pin >= 0)
            return true;
    return false;
}

/* Agent task: gives the edges that came since the last call to the harness as signals. */
void board_pin_signals(ag_Agent *A)
{
    uint64_t m;
    int pin;
    if (!s_isr_service)             /* no script asked for a watch since the start */
        return;
    portENTER_CRITICAL(&s_watch_mux);
    m = s_watch_pending;
    s_watch_pending = 0;
    portEXIT_CRITICAL(&s_watch_mux);
    for (pin = 0; A && m; pin++, m >>= 1)
        if (m & 1) {
            char name[16];
            snprintf(name, sizeof name, "gpio%d", pin);
            ag_signal(A, name);
        }
}

/* gpio.watch(pin, edge [, min_us]) -> true; or nil, message */
static int f_gpio_watch(sal_State *S, int nargs)
{
    int pin = board_check_pin(S, 1), i;
    const char *e = sal_checklstring(S, 2, NULL);
    int64_t min_us = sal_optinteger(S, nargs, 3, 0);
    gpio_int_type_t type = strcmp(e, "rising") == 0 ? GPIO_INTR_POSEDGE : strcmp(e, "falling") == 0 ? GPIO_INTR_NEGEDGE :
                           strcmp(e, "both") == 0 ? GPIO_INTR_ANYEDGE : GPIO_INTR_DISABLE;
    Watch *w = watch_of(pin);
    if (type == GPIO_INTR_DISABLE)
        sal_error(S, "edge is \"rising\", \"falling\" or \"both\"");
    if (min_us < 0 || min_us > 10000000)
        sal_error(S, "min_us is 0 to 10000000");
    if (!s_isr_service) {
        esp_err_t e = gpio_install_isr_service(0);
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE)      /* INVALID_STATE: it is installed already */
            return board_fail(S, "cannot install the interrupt service for the pins");
        s_isr_service = true;
    }
    if (w)                          /* a second call for the same pin starts the record again */
        watch_remove(w);
    for (i = 0; !w && i < WATCH_MAX; i++) {
        if (!s_watch[i]) {
            s_watch[i] = heap_caps_calloc(1, sizeof(Watch), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);     /* the interrupt writes it */
            if (!s_watch[i])
                return board_fail(S, "not enough memory");
            s_watch[i]->pin = -1;
        }
        if (s_watch[i]->pin < 0)
            w = s_watch[i];
    }
    if (!w)
        return board_fail(S, "there are already %d watched pins; call gpio.unwatch for one first", WATCH_MAX);
    portENTER_CRITICAL(&s_watch_mux);
    w->head = w->tail = w->dropped = 0;
    w->win_us = 0;
    w->win_n = 0;
    w->stopped = false;
    w->min_us = min_us;
    w->last_us = 0;
    w->type = type;
    w->pin = pin;
    portEXIT_CRITICAL(&s_watch_mux);
    if (gpio_isr_handler_add(pin, watch_isr, w) != ESP_OK) {
        w->pin = -1;
        return board_fail(S, "cannot add the interrupt handler for GPIO %d", pin);
    }
    watch_apply(w);
    sal_pushboolean(S, 1);
    return 1;
}

/* gpio.events(pin) -> list of {us, level}, dropped, stopped */
static int f_gpio_events(sal_State *S, int nargs)
{
    int pin = board_check_pin(S, 1), n = 0;
    Watch *w = watch_of(pin);
    uint32_t dropped;
    bool stopped;
    (void)nargs;
    if (!w)
        sal_error(S, "GPIO %d is not watched; call gpio.watch first", pin);
    sal_newtable(S);
    for (;;) {
        int64_t v = -1;
        portENTER_CRITICAL(&s_watch_mux);
        if (w->tail != w->head && n < WATCH_RING) {
            v = w->ev[w->tail];
            w->tail = (w->tail + 1) % WATCH_RING;
        }
        portEXIT_CRITICAL(&s_watch_mux);
        if (v < 0)
            break;
        sal_newtable(S);
        sal_pushinteger(S, v / 2);
        sal_seti(S, -2, 1);
        sal_pushinteger(S, v & 1);
        sal_seti(S, -2, 2);
        sal_seti(S, -2, ++n);
    }
    portENTER_CRITICAL(&s_watch_mux);
    dropped = w->dropped;
    w->dropped = 0;
    stopped = w->stopped;
    w->stopped = false;
    w->win_n = 0;
    portEXIT_CRITICAL(&s_watch_mux);
    if (stopped)
        gpio_intr_enable(pin);      /* one more try: if the fast signal is still there, the record stops again */
    sal_pushinteger(S, dropped);
    sal_pushboolean(S, stopped);
    return 3;
}

/* gpio.unwatch(pin) -> true if the pin was watched */
static int f_gpio_unwatch(sal_State *S, int nargs)
{
    Watch *w = watch_of(board_check_pin(S, 1));
    (void)nargs;
    if (w)
        watch_remove(w);
    sal_pushboolean(S, w != NULL);
    return 1;
}

/* A new script state has no tasks and no drivers: its watches go too. */
static void watch_remove_all(void)
{
    int i;
    for (i = 0; i < WATCH_MAX; i++)
        if (s_watch[i] && s_watch[i]->pin >= 0)
            watch_remove(s_watch[i]);
}

/* gpio.mode(pin, "in" | "in_pullup" | "in_pulldown" | "out" | "off") */
static int f_gpio_mode(sal_State *S, int nargs)
{
    int pin = board_check_pin(S, 1);
    const char *m = sal_checklstring(S, 2, NULL);
    Watch *w = watch_of(pin);
    (void)nargs;
    gpio_reset_pin(pin);
    if (w)
        watch_apply(w);     /* the reset switched the interrupt of the pin off; the watch stays */
    s_out_pins &= ~(1ULL << pin);
    if (strcmp(m, "out") == 0) {
        gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT);    /* with input enabled: the written value can be read back */
        gpio_set_pull_mode(pin, GPIO_FLOATING);
        s_out_pins |= 1ULL << pin;
    } else if (strcmp(m, "in") == 0) {
        gpio_set_direction(pin, GPIO_MODE_INPUT);
        gpio_set_pull_mode(pin, GPIO_FLOATING);
    } else if (strcmp(m, "in_pullup") == 0) {
        gpio_set_direction(pin, GPIO_MODE_INPUT);
        gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
    } else if (strcmp(m, "in_pulldown") == 0) {
        gpio_set_direction(pin, GPIO_MODE_INPUT);
        gpio_set_pull_mode(pin, GPIO_PULLDOWN_ONLY);
    } else if (strcmp(m, "off") == 0) {
        gpio_set_direction(pin, GPIO_MODE_DISABLE);
    } else {
        sal_error(S, "mode must be \"in\", \"in_pullup\", \"in_pulldown\", \"out\" or \"off\"");
    }
    return 0;
}

static int f_gpio_read(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, gpio_get_level(board_check_pin(S, 1)));
    return 1;
}

static int f_gpio_write(sal_State *S, int nargs)
{
    int pin = board_check_pin(S, 1);
    (void)nargs;
    gpio_set_level(pin, sal_type(S, 2) == SAL_TBOOLEAN ? sal_toboolean(S, 2) : sal_checkinteger(S, 2) != 0);
    return 0;
}

static const sal_Reg sys_funcs[] = {{"info", f_sys_info}, {"micros", f_sys_micros}, {"delay_us", f_sys_delay_us}, {"log", f_sys_log}, {NULL, NULL}};
static const sal_Reg gpio_funcs[] = {{"mode", f_gpio_mode},   {"read", f_gpio_read},     {"write", f_gpio_write}, {"watch", f_gpio_watch},
                                     {"events", f_gpio_events}, {"unwatch", f_gpio_unwatch}, {NULL, NULL}};

void board_setup_script(ag_Agent *A, sal_State *S, void *ud)
{
    (void)ud;
    watch_remove_all();
    sal_register(S, "sys", sys_funcs);
    sal_register(S, "gpio", gpio_funcs);
    ag_adddoc(A, "sys.info", "()", "Returns a table: free_internal, free_psram, min_free_internal (bytes), uptime_s, reset_reason, idf, mac, ip, rssi, stack_free, safe_mode.");
    ag_adddoc(A, "sys.micros", "()", "Microseconds since the board started.");
    ag_adddoc(A, "sys.log", "([clear])", "Returns the newest warnings and errors that the firmware and its drivers wrote (the log lines of ESP-IDF, at most 4096 bytes, the oldest first). sys.log(true) also empties the record. Read it when a function fails and its message does not tell why.");
    ag_adddoc(A, "sys.delay_us", "(us)", "Waits 0 to 20000 microseconds with exact timing. A script instruction takes about 0.4 microseconds, a function call some microseconds. A script that runs longer than 50 ms is paused for up to 10 ms at times, so exact timing is possible only in short bursts.");
    ag_adddoc(A, "gpio.mode", "(pin, mode)", "mode is \"in\", \"in_pullup\", \"in_pulldown\", \"out\" or \"off\". Pins 19, 20 and 22-37 are refused.");
    ag_adddoc(A, "gpio.read", "(pin)", "Returns 0 or 1.");
    ag_adddoc(A, "gpio.write", "(pin, value)", "value is 0, 1 or a boolean. The pin must be in \"out\" mode.");
    ag_adddoc(A, "gpio.watch", "(pin, edge [, min_us])",
              "Starts a record of the edges of a pin. An interrupt in the firmware makes the record, so no edge is lost while scripts do "
              "other work. edge is \"rising\", \"falling\" or \"both\". Each edge gets its time (the clock of sys.micros) and the level of "
              "the pin directly after the edge. The record holds 63 edges; edges that come while it is full are counted and lost. With "
              "min_us, an edge that comes less than min_us microseconds after the last recorded edge is ignored (a switch that bounces). "
              "gpio.events reads the record. The firmware also signals the event \"gpio<pin>\" (for example \"gpio4\"): a function from "
              "task.on(\"gpio4\", fn) runs some milliseconds after an edge while the board is idle, up to approximately 50 ms after it "
              "while a script is in sleep() or the board waits for the model, and later while a script runs without sleep(). Set the mode "
              "of the pin with gpio.mode (a pin in \"out\" mode records the edges that the script itself writes). At most 8 pins. A second "
              "call for a pin starts its record again. A new script state has no watches, so a boot script must start them. An edge that "
              "comes while a file is written gets a late time. Returns true, or nil and a message.");
    ag_adddoc(A, "gpio.events", "(pin)",
              "Returns list, dropped, stopped. list has the edges that gpio.watch recorded since the last call, the oldest first: each one "
              "is {us, level}, with level 0 or 1. dropped is the number of edges that were lost because the record was full, so the number "
              "of edges since the last call is #list + dropped. stopped is true if more than 5000 edges came in 0.1 s (a clock or a PWM "
              "signal): that is too fast for this function, so the firmware stopped the record of the pin; this call starts it again.");
    ag_adddoc(A, "gpio.unwatch", "(pin)", "Stops the record of the pin. Returns true if the pin was watched.");
    store_setup_script(A, S);
    periph_setup_script(A, S);
    dma_setup_script(A, S);
    chip_setup_script(A, S);
    sock_setup_script(A, S);
    peer_setup_script(A, S);
    https_setup_script(A, S);
    turn_setup_script(A, S);
    store_run_boot(A);      /* last: the boot scripts can use all functions */
}
