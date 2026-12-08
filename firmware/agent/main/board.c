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
    sal_pushinteger(S, (int64_t)esp_reset_reason());
    sal_setfield(S, -2, "reset_reason");
    sal_pushstring(S, esp_get_idf_version());
    sal_setfield(S, -2, "idf");
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(buf, sizeof buf, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    sal_pushstring(S, buf);
    sal_setfield(S, -2, "mac");
    sal_pushstring(S, net_ip());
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

/* gpio.mode(pin, "in" | "in_pullup" | "in_pulldown" | "out" | "off") */
static int f_gpio_mode(sal_State *S, int nargs)
{
    int pin = board_check_pin(S, 1);
    const char *m = sal_checklstring(S, 2, NULL);
    (void)nargs;
    gpio_reset_pin(pin);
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

static const sal_Reg sys_funcs[] = {{"info", f_sys_info}, {"micros", f_sys_micros}, {"delay_us", f_sys_delay_us}, {NULL, NULL}};
static const sal_Reg gpio_funcs[] = {{"mode", f_gpio_mode}, {"read", f_gpio_read}, {"write", f_gpio_write}, {NULL, NULL}};

void board_setup_script(ag_Agent *A, sal_State *S, void *ud)
{
    (void)ud;
    sal_register(S, "sys", sys_funcs);
    sal_register(S, "gpio", gpio_funcs);
    ag_adddoc(A, "sys.info", "()", "Returns a table: free_internal, free_psram, min_free_internal (bytes), uptime_s, reset_reason, idf, mac, ip, rssi, stack_free, safe_mode.");
    ag_adddoc(A, "sys.micros", "()", "Microseconds since the board started.");
    ag_adddoc(A, "sys.delay_us", "(us)", "Waits 0 to 20000 microseconds with exact timing. A script instruction takes about 0.4 microseconds, a function call some microseconds. A script that runs longer than 50 ms is paused for up to 10 ms at times, so exact timing is possible only in short bursts.");
    ag_adddoc(A, "gpio.mode", "(pin, mode)", "mode is \"in\", \"in_pullup\", \"in_pulldown\", \"out\" or \"off\". Pins 19, 20 and 22-37 are refused.");
    ag_adddoc(A, "gpio.read", "(pin)", "Returns 0 or 1.");
    ag_adddoc(A, "gpio.write", "(pin, value)", "value is 0, 1 or a boolean. The pin must be in \"out\" mode.");
    store_setup_script(A, S);
    periph_setup_script(A, S);
    dma_setup_script(A, S);
    chip_setup_script(A, S);
    sock_setup_script(A, S);
    store_run_boot(A);      /* last: the boot scripts can use all functions */
}
