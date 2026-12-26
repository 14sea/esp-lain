/* Hardware access for scripts: I2C, peripheral registers, ADC, PWM and WS2812 LEDs.
 *
 * These functions are small and general, so that a script can be the driver of a device.
 * Timing that a script cannot do (a clock of some MHz, the WS2812 bit stream) is done here.
 */
#include <math.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/rmt_tx.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "board.h"

/* ---------------- I2C (one bus, the script is the master) ---------------- */

#define I2C_MAX 1024
#define I2C_TIMEOUT_MS 100

/* The chip has two I2C controllers. Each function takes the bus number (0 or 1) as its last argument, and uses
 * bus 0 without it: a camera on one pair of pins and a sensor on a different pair then do not change the setup
 * of each other. */
#define I2C_BUSES 2
static struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t dev;    /* the device that was used last; the driver needs one handle for each address */
    int dev_addr;
    uint32_t hz;
} s_i2c[I2C_BUSES];

static void i2c_down(int b)
{
    if (s_i2c[b].dev)
        i2c_master_bus_rm_device(s_i2c[b].dev);
    if (s_i2c[b].bus)
        i2c_del_master_bus(s_i2c[b].bus);
    s_i2c[b].dev = NULL;
    s_i2c[b].bus = NULL;
    s_i2c[b].dev_addr = -1;
}

/* The bus number in argument `arg` (default 0) */
static int i2c_bus(sal_State *S, int nargs, int arg)
{
    int64_t b = sal_optinteger(S, nargs, arg, 0);
    if (b < 0 || b >= I2C_BUSES)
        sal_error(S, "the I2C bus number is 0 or 1");
    return (int)b;
}

/* i2c.setup(sda, scl [, hz [, bus]]) */
static int f_i2c_setup(sal_State *S, int nargs)
{
    i2c_master_bus_config_t bc = {.clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7};
    int64_t hz = sal_optinteger(S, nargs, 3, 100000);
    int b = i2c_bus(S, nargs, 4);
    bc.i2c_port = b;
    bc.sda_io_num = board_check_pin(S, 1);
    bc.scl_io_num = board_check_pin(S, 2);
    bc.flags.enable_internal_pullup = true;
    if (hz < 1000 || hz > 1000000)
        sal_error(S, "the bus speed must be 1000 to 1000000 Hz");
    i2c_down(b);
    if (i2c_new_master_bus(&bc, &s_i2c[b].bus) != ESP_OK) {
        s_i2c[b].bus = NULL;
        return board_fail(S, "cannot start the I2C bus on these pins");
    }
    s_i2c[b].hz = (uint32_t)hz;
    sal_pushboolean(S, 1);
    return 1;
}

/* i2c.stop([bus]) */
static int f_i2c_stop(sal_State *S, int nargs)
{
    i2c_down(i2c_bus(S, nargs, 1));
    return 0;
}

/* Returns the device handle on bus b for the address in argument `arg`, or NULL. */
static i2c_master_dev_handle_t i2c_dev(sal_State *S, int b, int arg)
{
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .scl_speed_hz = s_i2c[b].hz};
    int64_t addr = sal_checkinteger(S, arg);
    if (!s_i2c[b].bus)
        sal_error(S, b ? "call i2c.setup for bus 1 first" : "call i2c.setup first");
    if (addr < 0 || addr > 127)
        sal_error(S, "an I2C address is 0 to 127 (7 bits, without the read/write bit)");
    if (s_i2c[b].dev && s_i2c[b].dev_addr == (int)addr)
        return s_i2c[b].dev;
    if (s_i2c[b].dev)
        i2c_master_bus_rm_device(s_i2c[b].dev);
    s_i2c[b].dev = NULL;
    s_i2c[b].dev_addr = -1;
    dc.device_address = (uint16_t)addr;
    if (i2c_master_bus_add_device(s_i2c[b].bus, &dc, &s_i2c[b].dev) != ESP_OK) {
        s_i2c[b].dev = NULL;
        return NULL;
    }
    s_i2c[b].dev_addr = (int)addr;
    return s_i2c[b].dev;
}

static int i2c_result(sal_State *S, esp_err_t e)
{
    if (e == ESP_OK)
        return 0;
    return board_fail(S, e == ESP_ERR_TIMEOUT ? "timeout (is the bus stuck?)" : "no answer from the device (%s)", esp_err_to_name(e));
}

/* i2c.scan([bus]) -> list of the addresses that answer */
static int f_i2c_scan(sal_State *S, int nargs)
{
    int addr, n = 0, b = i2c_bus(S, nargs, 1);
    if (!s_i2c[b].bus)
        sal_error(S, b ? "call i2c.setup for bus 1 first" : "call i2c.setup first");
    sal_newtable(S);
    for (addr = 0x08; addr <= 0x77; addr++) {
        if ((addr & 15) == 0)
            ag_script_left(S);
        if (i2c_master_probe(s_i2c[b].bus, (uint16_t)addr, 20) == ESP_OK) {
            sal_pushinteger(S, addr);
            sal_seti(S, -2, ++n);
        }
    }
    return 1;
}

/* i2c.write(addr, data [, bus]) */
static int f_i2c_write(sal_State *S, int nargs)
{
    size_t len;
    i2c_master_dev_handle_t dev = i2c_dev(S, i2c_bus(S, nargs, 3), 1);
    const char *data = sal_checklstring(S, 2, &len);
    ag_script_left(S);      /* each call can wait for the bus: look at the time limit */
    if (len == 0 || len > I2C_MAX)
        sal_error(S, "write 1 to %d bytes", I2C_MAX);
    if (!dev)
        return board_fail(S, "cannot add the device");
    if (i2c_result(S, i2c_master_transmit(dev, (const uint8_t *)data, len, I2C_TIMEOUT_MS)))
        return 2;
    sal_pushboolean(S, 1);
    return 1;
}

/* i2c.read(addr, n [, bus])  and  i2c.xfer(addr, data, n [, bus]): write, repeated start, read */
static int i2c_read(sal_State *S, int nargs, bool with_write)
{
    static uint8_t buf[I2C_MAX];
    size_t wlen = 0;
    i2c_master_dev_handle_t dev = i2c_dev(S, i2c_bus(S, nargs, with_write ? 4 : 3), 1);
    const char *data = with_write ? sal_checklstring(S, 2, &wlen) : NULL;
    int64_t n = sal_checkinteger(S, with_write ? 3 : 2);
    esp_err_t e;
    ag_script_left(S);
    if (n < 1 || n > I2C_MAX || (with_write && (wlen == 0 || wlen > I2C_MAX)))
        sal_error(S, "read and write 1 to %d bytes", I2C_MAX);
    if (!dev)
        return board_fail(S, "cannot add the device");
    if (with_write)
        e = i2c_master_transmit_receive(dev, (const uint8_t *)data, wlen, buf, (size_t)n, I2C_TIMEOUT_MS);
    else
        e = i2c_master_receive(dev, buf, (size_t)n, I2C_TIMEOUT_MS);
    if (i2c_result(S, e))
        return 2;
    sal_pushlstring(S, (const char *)buf, (size_t)n);
    return 1;
}

static int f_i2c_read(sal_State *S, int nargs)
{
    return i2c_read(S, nargs, false);
}

static int f_i2c_xfer(sal_State *S, int nargs)
{
    return i2c_read(S, nargs, true);
}

/* ---------------- Peripheral registers ---------------- */

#define REG_LO 0x60000000u
#define REG_HI 0x600D1000u      /* end of the peripheral address range of the ESP32-S3 */

static bool in_block(uint32_t addr, uint32_t base)
{
    return addr >= base && addr < base + 0x1000;
}

static volatile uint32_t *reg_addr(sal_State *S, int arg, bool write)
{
    int64_t a = sal_checkinteger(S, arg);
    uint32_t addr = (uint32_t)a;
    if (a < REG_LO || a >= REG_HI || (a & 3))
        sal_error(S, "a register address is a multiple of 4 from 0x60000000 to 0x600D0FFC");
    /* The conversation uses the USB serial port: reading its data register removes input bytes. */
    if (in_block(addr, 0x60038000u))
        sal_error(S, "the USB serial port registers (0x60038000) are not available: the conversation uses this port");
    if (write) {
        /* eFuse bits cannot be changed back. SPI0 and SPI1 connect the flash and the PSRAM that the firmware runs from. */
        if (in_block(addr, 0x60007000u))
            sal_error(S, "the eFuse registers (0x60007000) are read-only here: a write to eFuse is permanent");
        if (in_block(addr, 0x60002000u) || in_block(addr, 0x60003000u))
            sal_error(S, "the SPI0 and SPI1 registers (0x60002000, 0x60003000) are read-only here: flash and PSRAM use them");
        /* The cache and the MMU table decide which flash and PSRAM pages the program sees. No driver needs a write
         * there, a wrong write damages memory, and a new mapping would let a script read the partition of /save. */
        if (in_block(addr, 0x600C4000u) || in_block(addr, 0x600C5000u))
            sal_error(S, "the cache and MMU registers (0x600C4000, 0x600C5000) are read-only here: the memory of the program depends on them");
    }
    return (volatile uint32_t *)(uintptr_t)addr;
}

static int f_reg_read(sal_State *S, int nargs)
{
    (void)nargs;
    sal_pushinteger(S, (int64_t)*reg_addr(S, 1, false));
    return 1;
}

/* reg.write(addr, value [, mask]): with a mask, only the bits that are 1 in the mask change */
static int f_reg_write(sal_State *S, int nargs)
{
    volatile uint32_t *r = reg_addr(S, 1, true);
    uint32_t v = (uint32_t)sal_checkinteger(S, 2);
    if (nargs >= 3) {
        uint32_t mask = (uint32_t)sal_checkinteger(S, 3);
        v = (*r & ~mask) | (v & mask);
    }
    *r = v;
    return 0;
}

/* ---------------- ADC (unit 1: GPIO 1-10; unit 2 is not usable while Wi-Fi is on) ---------------- */

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;

/* adc.read(pin) -> millivolts, raw value */
static int f_adc_read(sal_State *S, int nargs)
{
    adc_oneshot_chan_cfg_t cc = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    int64_t pin = sal_checkinteger(S, 1);
    int raw = 0, mv = 0;
    (void)nargs;
    if (pin < 1 || pin > 10)
        sal_error(S, "the ADC can read GPIO 1 to 10");
    if (!s_adc) {
        adc_oneshot_unit_init_cfg_t uc = {.unit_id = ADC_UNIT_1};
        adc_cali_curve_fitting_config_t cal = {.unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
        if (adc_oneshot_new_unit(&uc, &s_adc) != ESP_OK) {
            s_adc = NULL;
            return board_fail(S, "cannot start the ADC");
        }
        if (adc_cali_create_scheme_curve_fitting(&cal, &s_cali) != ESP_OK)
            s_cali = NULL;
    }
    if (adc_oneshot_config_channel(s_adc, (adc_channel_t)(pin - 1), &cc) != ESP_OK ||
        adc_oneshot_read(s_adc, (adc_channel_t)(pin - 1), &raw) != ESP_OK)
        return board_fail(S, "the ADC read failed");
    if (s_cali && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK)
        sal_pushinteger(S, mv);
    else
        sal_pushnil(S);
    sal_pushinteger(S, raw);
    return 2;
}

/* ---------------- PWM (LEDC; also a clock source of up to 40 MHz for a device) ---------------- */

#define PWM_SLOTS 4
#define PWM_CLK 80000000u
static int s_pwm_pin[PWM_SLOTS] = {-1, -1, -1, -1};

static void pwm_free(int slot)
{
    if (s_pwm_pin[slot] < 0)
        return;
    ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)slot, 0);
    gpio_reset_pin(s_pwm_pin[slot]);
    s_pwm_pin[slot] = -1;
}

/* pwm.start(pin, hz [, duty]) -> the frequency that was set. duty is 0.0 to 1.0, default 0.5. */
int periph_pwm_stop_all(void)
{
    int i, n = 0;
    for (i = 0; i < PWM_SLOTS; i++)
        if (s_pwm_pin[i] >= 0) {
            pwm_free(i);
            n++;
        }
    return n;
}

static int f_pwm_start(sal_State *S, int nargs)
{
    ledc_timer_config_t tc = {.speed_mode = LEDC_LOW_SPEED_MODE, .clk_cfg = LEDC_USE_APB_CLK};
    ledc_channel_config_t cc = {.speed_mode = LEDC_LOW_SPEED_MODE};
    int pin = board_check_pin(S, 1), slot = -1, i, bits = 1;
    int64_t hz = sal_checkinteger(S, 2);
    double duty = nargs >= 3 ? sal_checknumber(S, 3) : 0.5;
    if (hz < 10 || hz > PWM_CLK / 2)
        sal_error(S, "the frequency must be 10 to 40000000 Hz");
    if (!(duty >= 0.0 && duty <= 1.0))
        sal_error(S, "the duty must be 0.0 to 1.0");
    for (i = 0; i < PWM_SLOTS; i++)
        if (s_pwm_pin[i] == pin)
            slot = i;
    for (i = 0; slot < 0 && i < PWM_SLOTS; i++)
        if (s_pwm_pin[i] < 0)
            slot = i;
    if (slot < 0)
        return board_fail(S, "all %d PWM outputs are in use; stop one first", PWM_SLOTS);
    while (bits < 14 && (PWM_CLK >> (bits + 1)) >= (uint64_t)hz)     /* the most duty bits that this frequency permits */
        bits++;
    tc.timer_num = (ledc_timer_t)slot;
    tc.freq_hz = (uint32_t)hz;
    tc.duty_resolution = (ledc_timer_bit_t)bits;
    cc.channel = (ledc_channel_t)slot;
    cc.timer_sel = (ledc_timer_t)slot;
    cc.gpio_num = pin;
    cc.duty = (uint32_t)lround(duty * (double)(1u << bits));
    if (ledc_timer_config(&tc) != ESP_OK || ledc_channel_config(&cc) != ESP_OK)
        return board_fail(S, "cannot set this frequency");
    s_pwm_pin[slot] = pin;
    sal_pushinteger(S, (int64_t)ledc_get_freq(LEDC_LOW_SPEED_MODE, (ledc_timer_t)slot));
    return 1;
}

static int f_pwm_stop(sal_State *S, int nargs)
{
    int pin = board_check_pin(S, 1), i;
    (void)nargs;
    for (i = 0; i < PWM_SLOTS; i++)
        if (s_pwm_pin[i] == pin)
            pwm_free(i);
    return 0;
}

/* ---------------- WS2812 LEDs (RMT makes the bit timing) ---------------- */

#define WS_MAX 768      /* 256 LEDs */
static rmt_channel_handle_t s_ws_ch;
static rmt_encoder_handle_t s_ws_enc;
static int s_ws_pin = -1;

static void ws_down(void)
{
    if (s_ws_ch) {
        rmt_disable(s_ws_ch);
        rmt_del_channel(s_ws_ch);
    }
    if (s_ws_enc)
        rmt_del_encoder(s_ws_enc);
    s_ws_ch = NULL;
    s_ws_enc = NULL;
    s_ws_pin = -1;
}

/* ws2812.write(pin, data): data has 3 bytes for each LED, in the order green, red, blue */
static int f_ws_write(sal_State *S, int nargs)
{
    static uint8_t buf[WS_MAX];     /* the transmission reads the data after this function could exit */
    rmt_transmit_config_t tx = {.loop_count = 0};
    int pin = board_check_pin(S, 1);
    size_t len;
    const char *data = sal_checklstring(S, 2, &len);
    (void)nargs;
    if (len == 0 || len > WS_MAX || len % 3)
        sal_error(S, "the data has 3 bytes for each LED, at most %d bytes", WS_MAX);
    if (s_ws_pin != pin) {
        /* 10 MHz: one tick is 0.1 us. A 0 bit is 0.3 us high and 0.9 us low; a 1 bit is 0.9 us high and 0.3 us low. */
        rmt_tx_channel_config_t cc = {.clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10000000, .mem_block_symbols = 64, .trans_queue_depth = 1};
        rmt_bytes_encoder_config_t ec = {
            .bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
            .bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
            .flags.msb_first = 1,
        };
        ws_down();
        cc.gpio_num = pin;
        if (rmt_new_tx_channel(&cc, &s_ws_ch) != ESP_OK) {
            s_ws_ch = NULL;
            return board_fail(S, "cannot use this pin for WS2812");
        }
        if (rmt_new_bytes_encoder(&ec, &s_ws_enc) != ESP_OK || rmt_enable(s_ws_ch) != ESP_OK) {
            ws_down();
            return board_fail(S, "cannot start the WS2812 output");
        }
        s_ws_pin = pin;
    }
    memcpy(buf, data, len);
    ag_script_left(S);
    if (rmt_transmit(s_ws_ch, s_ws_enc, buf, len, &tx) != ESP_OK || rmt_tx_wait_all_done(s_ws_ch, 200) != ESP_OK)
        return board_fail(S, "the WS2812 transmission failed");
    sal_pushboolean(S, 1);
    return 1;
}

static const sal_Reg i2c_funcs[] = {{"setup", f_i2c_setup}, {"stop", f_i2c_stop},   {"scan", f_i2c_scan}, {"write", f_i2c_write},
                                    {"read", f_i2c_read},   {"xfer", f_i2c_xfer}, {NULL, NULL}};
static const sal_Reg reg_funcs[] = {{"read", f_reg_read}, {"write", f_reg_write}, {NULL, NULL}};
static const sal_Reg adc_funcs[] = {{"read", f_adc_read}, {NULL, NULL}};
static const sal_Reg pwm_funcs[] = {{"start", f_pwm_start}, {"stop", f_pwm_stop}, {NULL, NULL}};
static const sal_Reg ws_funcs[] = {{"write", f_ws_write}, {NULL, NULL}};

void periph_setup_script(ag_Agent *A, sal_State *S)
{
    int i;
    /* A new script state starts with the peripherals released; the old state can have left them in use. */
    i2c_down(0);
    i2c_down(1);
    ws_down();
    for (i = 0; i < PWM_SLOTS; i++)
        pwm_free(i);
    esp_log_level_set("i2c.master", ESP_LOG_NONE);      /* a device that does not answer is normal; keep the console clean */

    sal_register(S, "i2c", i2c_funcs);
    sal_register(S, "reg", reg_funcs);
    sal_register(S, "adc", adc_funcs);
    sal_register(S, "pwm", pwm_funcs);
    sal_register(S, "ws2812", ws_funcs);
    ag_adddoc(A, "i2c.setup", "(sda, scl [, hz [, bus]])", "Starts an I2C bus as master on two pins, with the internal pull-ups. Default 100000 Hz. There are two buses, 0 and 1: each i2c function takes the bus number as its last argument and uses bus 0 without it. Use bus 1 for a second pair of pins, so that the two do not replace each other. Returns true, or nil and a message.");
    ag_adddoc(A, "i2c.stop", "([bus])", "Releases the I2C bus and its pins.");
    ag_adddoc(A, "i2c.scan", "([bus])", "Returns a list of the 7-bit addresses (8 to 119) that answer.");
    ag_adddoc(A, "i2c.write", "(addr, data [, bus])", "Writes the bytes of the string data to a device. Returns true, or nil and a message.");
    ag_adddoc(A, "i2c.read", "(addr, n [, bus])", "Reads n bytes from a device. Returns a string, or nil and a message.");
    ag_adddoc(A, "i2c.xfer", "(addr, data, n [, bus])", "Writes data, then reads n bytes after a repeated start (the usual way to read a register). Returns a string, or nil and a message.");
    ag_adddoc(A, "reg.read", "(addr)", "Returns the 32-bit value of a peripheral register (0x60000000 to 0x600D0FFC). A wrong address can crash the board.");
    ag_adddoc(A, "reg.write", "(addr, value [, mask])", "Writes a peripheral register. With mask, only the bits that are 1 in mask change. eFuse, SPI0, SPI1, the cache and the MMU are read-only; the USB serial port is not available.");
    ag_adddoc(A, "adc.read", "(pin)", "Reads the voltage on GPIO 1 to 10 (0 to about 3100 mV). Returns millivolts and the raw 12-bit value.");
    ag_adddoc(A, "pwm.start", "(pin, hz [, duty])", "Starts a square wave: 10 Hz to 40 MHz, duty 0.0 to 1.0 (default 0.5). At most 4 pins. At high frequencies the duty has few steps. Returns the frequency that was set, or nil and a message.");
    ag_adddoc(A, "pwm.stop", "(pin)", "Stops the square wave on a pin.");
    ag_adddoc(A, "ws2812.write", "(pin, data)", "Sends data to WS2812 LEDs: 3 bytes for each LED, in the order green, red, blue. Returns true, or nil and a message.");
}
