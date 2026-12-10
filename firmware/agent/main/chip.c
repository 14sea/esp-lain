/* Facts about the chip (ESP32-S3) for scripts: chip.info().
 *
 * The firmware has no driver for most peripherals: a script operates them with `reg` and `dma`. For that it needs
 * numbers that it cannot measure: the address of the registers, the bit that gives the peripheral its clock, the bit
 * that holds it in reset, the numbers of its signals in the GPIO matrix, and its number for GDMA. The model does not
 * always remember these numbers correctly, and an incorrect one gives no error: a peripheral without a clock reads
 * 0, and an incorrect signal number connects a different signal. (Test of 2026-12-08: 11 requests without a sound
 * from the speaker, because of an incorrect clock bit and incorrect signal numbers.)
 *
 * All the numbers come from the macros of the ESP-IDF headers, so they are correct for the chip that we build for.
 * The bit fields of the registers of each peripheral are not here: there are too many of them. One exception: the
 * camera part of LCD_CAM has 2 control registers only, and the camera is the main device of the board.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "soc/soc.h"
#include "soc/system_reg.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_pins.h"
#include "soc/gpio_sig_map.h"
#include "soc/io_mux_reg.h"
#include "soc/gdma_reg.h"
#include "soc/gdma_channel.h"
#include "soc/lcd_cam_reg.h"
#include "board.h"

#define NONE (-1)
#define STR2(x) #x
#define STR(x) STR2(x)

/* One signal of the GPIO matrix, or `count` signals with numbers one after the other. For these, a name with %d
 * becomes "NAME0 to NAMEn"; a name without %d is a list of the signals in the sequence of their numbers. */
typedef struct {
    const char *name;
    int16_t in, out;        /* number of the input signal and of the output signal; NONE = there is none */
    uint8_t count;          /* 0 or 1 = one signal */
} chip_sig;

typedef struct {
    const char *name;
    uint32_t base;
    uint8_t reg;            /* 0 = SYSTEM_PERIP_CLK_EN0 / RST_EN0, 1 = SYSTEM_PERIP_CLK_EN1 / RST_EN1 */
    uint8_t clk_bit, rst_bit;
    int8_t gdma;            /* GDMA peripheral number; NONE = the peripheral cannot use GDMA */
    const chip_sig *sigs;
    const char *note;
} chip_per;

#define END {NULL, 0, 0, 0}

static const chip_sig sig_i2s0[] = {{"MCLK", I2S0_MCLK_IN_IDX, I2S0_MCLK_OUT_IDX, 1},
                                    {"TX BCK", I2S0O_BCK_IN_IDX, I2S0O_BCK_OUT_IDX, 1},
                                    {"TX WS", I2S0O_WS_IN_IDX, I2S0O_WS_OUT_IDX, 1},
                                    {"TX SD (data out)", NONE, I2S0O_SD_OUT_IDX, 1},
                                    {"RX BCK", I2S0I_BCK_IN_IDX, I2S0I_BCK_OUT_IDX, 1},
                                    {"RX WS", I2S0I_WS_IN_IDX, I2S0I_WS_OUT_IDX, 1},
                                    {"RX SD (data in)", I2S0I_SD_IN_IDX, NONE, 1},
                                    END};
static const chip_sig sig_i2s1[] = {{"MCLK", I2S1_MCLK_IN_IDX, I2S1_MCLK_OUT_IDX, 1},
                                    {"TX BCK", I2S1O_BCK_IN_IDX, I2S1O_BCK_OUT_IDX, 1},
                                    {"TX WS", I2S1O_WS_IN_IDX, I2S1O_WS_OUT_IDX, 1},
                                    {"TX SD (data out)", NONE, I2S1O_SD_OUT_IDX, 1},
                                    {"RX BCK", I2S1I_BCK_IN_IDX, I2S1I_BCK_OUT_IDX, 1},
                                    {"RX WS", I2S1I_WS_IN_IDX, I2S1I_WS_OUT_IDX, 1},
                                    {"RX SD (data in)", I2S1I_SD_IN_IDX, NONE, 1},
                                    END};
static const chip_sig sig_spi2[] = {{"CLK", FSPICLK_IN_IDX, FSPICLK_OUT_IDX, 1}, {"D (MOSI)", FSPID_IN_IDX, FSPID_OUT_IDX, 1},
                                    {"Q (MISO)", FSPIQ_IN_IDX, FSPIQ_OUT_IDX, 1}, {"WP", FSPIWP_IN_IDX, FSPIWP_OUT_IDX, 1},
                                    {"HD", FSPIHD_IN_IDX, FSPIHD_OUT_IDX, 1},     {"CS0", FSPICS0_IN_IDX, FSPICS0_OUT_IDX, 1},
                                    {"CS%d", NONE, FSPICS1_OUT_IDX, 5},           END};
static const chip_sig sig_spi3[] = {{"CLK", SPI3_CLK_IN_IDX, SPI3_CLK_OUT_IDX, 1}, {"D (MOSI)", SPI3_D_IN_IDX, SPI3_D_OUT_IDX, 1},
                                    {"Q (MISO)", SPI3_Q_IN_IDX, SPI3_Q_OUT_IDX, 1}, {"WP", SPI3_WP_IN_IDX, SPI3_WP_OUT_IDX, 1},
                                    {"HD", SPI3_HD_IN_IDX, SPI3_HD_OUT_IDX, 1},     {"CS0", SPI3_CS0_IN_IDX, SPI3_CS0_OUT_IDX, 1},
                                    {"CS1", NONE, SPI3_CS1_OUT_IDX, 1},             {"CS2", NONE, SPI3_CS2_OUT_IDX, 1},
                                    END};
static const chip_sig sig_uart1[] = {{"TXD", NONE, U1TXD_OUT_IDX, 1}, {"RXD", U1RXD_IN_IDX, NONE, 1}, {"RTS", NONE, U1RTS_OUT_IDX, 1},
                                     {"CTS", U1CTS_IN_IDX, NONE, 1},  END};
static const chip_sig sig_uart2[] = {{"TXD", NONE, U2TXD_OUT_IDX, 1}, {"RXD", U2RXD_IN_IDX, NONE, 1}, {"RTS", NONE, U2RTS_OUT_IDX, 1},
                                     {"CTS", U2CTS_IN_IDX, NONE, 1},  END};
static const chip_sig sig_i2c0[] = {{"SCL", I2CEXT0_SCL_IN_IDX, I2CEXT0_SCL_OUT_IDX, 1}, {"SDA", I2CEXT0_SDA_IN_IDX, I2CEXT0_SDA_OUT_IDX, 1}, END};
static const chip_sig sig_i2c1[] = {{"SCL", I2CEXT1_SCL_IN_IDX, I2CEXT1_SCL_OUT_IDX, 1}, {"SDA", I2CEXT1_SDA_IN_IDX, I2CEXT1_SDA_OUT_IDX, 1}, END};
static const chip_sig sig_rmt[] = {{"transmit channels 0, 1, 2, 3", NONE, RMT_SIG_OUT0_IDX, 4}, {"receive channels 4, 5, 6, 7", RMT_SIG_IN0_IDX, NONE, 4}, END};
static const chip_sig sig_pcnt[] = {{"unit 0: SIG_CH0, SIG_CH1, CTRL_CH0, CTRL_CH1", PCNT_SIG_CH0_IN0_IDX, NONE, 4},
                                    {"unit 1: SIG_CH0, SIG_CH1, CTRL_CH0, CTRL_CH1", PCNT_SIG_CH0_IN1_IDX, NONE, 4},
                                    {"unit 2: SIG_CH0, SIG_CH1, CTRL_CH0, CTRL_CH1", PCNT_SIG_CH0_IN2_IDX, NONE, 4},
                                    {"unit 3: SIG_CH0, SIG_CH1, CTRL_CH0, CTRL_CH1", PCNT_SIG_CH0_IN3_IDX, NONE, 4},
                                    END};
static const chip_sig sig_ledc[] = {{"channel %d", NONE, LEDC_LS_SIG_OUT0_IDX, 8}, END};
static const chip_sig sig_mcpwm0[] = {{"OUT0A, OUT0B, OUT1A, OUT1B, OUT2A, OUT2B", NONE, PWM0_OUT0A_IDX, 6},
                                      {"SYNC%d", PWM0_SYNC0_IN_IDX, NONE, 3},
                                      {"FAULT%d", PWM0_F0_IN_IDX, NONE, 3},
                                      {"CAP%d", PWM0_CAP0_IN_IDX, NONE, 3},
                                      END};
static const chip_sig sig_mcpwm1[] = {{"OUT0A, OUT0B, OUT1A, OUT1B, OUT2A, OUT2B", NONE, PWM1_OUT0A_IDX, 6},
                                      {"SYNC%d", PWM1_SYNC0_IN_IDX, NONE, 3},
                                      {"FAULT%d", PWM1_F0_IN_IDX, NONE, 3},
                                      {"CAP%d", PWM1_CAP0_IN_IDX, NONE, 3},
                                      END};
static const chip_sig sig_twai[] = {{"TX", NONE, TWAI_TX_IDX, 1}, {"RX", TWAI_RX_IDX, NONE, 1}, {"BUS_OFF_ON", NONE, TWAI_BUS_OFF_ON_IDX, 1},
                                    {"CLKOUT", NONE, TWAI_CLKOUT_IDX, 1}, END};
static const chip_sig sig_lcd_cam[] = {{"CAM_DATA%d", CAM_DATA_IN0_IDX, NONE, 16}, {"CAM_PCLK", CAM_PCLK_IDX, NONE, 1},
                                       {"CAM_H_ENABLE", CAM_H_ENABLE_IDX, NONE, 1}, {"CAM_H_SYNC", CAM_H_SYNC_IDX, NONE, 1},
                                       {"CAM_V_SYNC", CAM_V_SYNC_IDX, NONE, 1},     {"CAM_CLK (clock to the camera)", NONE, CAM_CLK_IDX, 1},
                                       {"LCD_DATA%d", NONE, LCD_DATA_OUT0_IDX, 16}, {"LCD_PCLK", NONE, LCD_PCLK_IDX, 1},
                                       {"LCD_CS", NONE, LCD_CS_IDX, 1},             {"LCD_DC", NONE, LCD_DC_IDX, 1},
                                       {"LCD_H_ENABLE", NONE, LCD_H_ENABLE_IDX, 1}, {"LCD_H_SYNC", NONE, LCD_H_SYNC_IDX, 1},
                                       {"LCD_V_SYNC", NONE, LCD_V_SYNC_IDX, 1},     END};
static const chip_sig sig_none[] = {END};

#define EN0(name) 0, SYSTEM_##name##_CLK_EN_S, SYSTEM_##name##_RST_S
#define EN1(name) 1, SYSTEM_##name##_CLK_EN_S, SYSTEM_##name##_RST_S

static const chip_per pers[] = {
    {"i2s0", DR_REG_I2S_BASE, EN0(I2S0), SOC_GDMA_TRIG_PERIPH_I2S0, sig_i2s0, "The data goes through GDMA only."},
    {"i2s1", DR_REG_I2S1_BASE, EN0(I2S1), SOC_GDMA_TRIG_PERIPH_I2S1, sig_i2s1, "The data goes through GDMA only."},
    {"spi2", DR_REG_SPI2_BASE, EN0(SPI2), SOC_GDMA_TRIG_PERIPH_SPI2, sig_spi2,
     "Its DMA part has a second clock bit and reset bit in the same two registers: bit " STR(SYSTEM_SPI2_DMA_CLK_EN_S) "."},
    {"spi3", DR_REG_SPI3_BASE, EN0(SPI3), SOC_GDMA_TRIG_PERIPH_SPI3, sig_spi3,
     "Its DMA part has a second clock bit and reset bit in the same two registers: bit " STR(SYSTEM_SPI3_DMA_CLK_EN_S) "."},
    {"uart1", DR_REG_UART1_BASE, EN0(UART1), NONE, sig_uart1,
     "The FIFO memory of all UARTs has its own clock bit and reset bit in the same two registers: bit " STR(SYSTEM_UART_MEM_CLK_EN_S) "."},
    {"uart2", DR_REG_UART2_BASE, EN1(UART2), NONE, sig_uart2,
     "The FIFO memory of all UARTs has its own clock bit and reset bit in SYSTEM_PERIP_CLK_EN0 and SYSTEM_PERIP_RST_EN0: bit " STR(SYSTEM_UART_MEM_CLK_EN_S) "."},
    {"i2c0", DR_REG_I2C_EXT_BASE, EN0(I2C_EXT0), NONE, sig_i2c0, "The i2c functions of the firmware use this peripheral: do not change it with reg."},
    {"i2c1", DR_REG_I2C1_EXT_BASE, EN0(I2C_EXT1), NONE, sig_i2c1, "The firmware does not use this peripheral."},
    {"rmt", DR_REG_RMT_BASE, EN0(RMT), SOC_GDMA_TRIG_PERIPH_RMT0, sig_rmt,
     "Channels 0 to 3 transmit, channels 4 to 7 receive. ws2812.write takes one transmit channel from the driver of ESP-IDF and keeps it."},
    {"pcnt", DR_REG_PCNT_BASE, EN0(PCNT), NONE, sig_pcnt, "A pulse counter with 4 units."},
    {"ledc", DR_REG_LEDC_BASE, EN0(LEDC), NONE, sig_ledc, "pwm.start uses this peripheral: do not change it with reg."},
    {"mcpwm0", DR_REG_PWM0_BASE, EN0(PWM0), NONE, sig_mcpwm0, "The CAP inputs record the time of an edge."},
    {"mcpwm1", DR_REG_PWM1_BASE, EN0(PWM1), NONE, sig_mcpwm1, "The CAP inputs record the time of an edge."},
    {"twai", DR_REG_TWAI_BASE, EN0(TWAI), NONE, sig_twai, "CAN bus."},
    {"lcd_cam", DR_REG_LCD_CAM_BASE, EN1(LCD_CAM), SOC_GDMA_TRIG_PERIPH_CAM0, sig_lcd_cam,
     "The camera interface (parallel data in) and the LCD interface (parallel data out). The data goes through GDMA only."},
    {"adc", DR_REG_APB_SARADC_BASE, EN0(APB_SARADC), SOC_GDMA_TRIG_PERIPH_ADC0, sig_none,
     "adc.read uses this peripheral. The ADC inputs are not signals of the GPIO matrix: ADC1 channel n is GPIO n + 1."},
};
#define NPERS ((int)(sizeof pers / sizeof pers[0]))

static char s_text[3072];       /* only the agent task uses it */
static size_t s_len;

static void add(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (s_len >= sizeof s_text - 1)
        return;
    va_start(ap, fmt);
    n = vsnprintf(s_text + s_len, sizeof s_text - s_len, fmt, ap);
    va_end(ap);
    if (n > 0)
        s_len = s_len + (size_t)n < sizeof s_text ? s_len + (size_t)n : sizeof s_text - 1;
}

static void add_names(void)
{
    int i;
    add("pins, gdma");
    for (i = 0; i < NPERS; i++)
        add(", %s", pers[i].name);
}

static void add_cam(void);

static void add_per(const chip_per *p)
{
    const chip_sig *s;
    uint32_t clk = p->reg ? SYSTEM_PERIP_CLK_EN1_REG : SYSTEM_PERIP_CLK_EN0_REG;
    uint32_t rst = p->reg ? SYSTEM_PERIP_RST_EN1_REG : SYSTEM_PERIP_RST_EN0_REG;
    add("%s: the registers start at 0x%08X.\n", p->name, (unsigned)p->base);
    add("Clock: bit %d of 0x%08X (1 = on). Reset: bit %d of 0x%08X (1 = held in reset, 0 = runs). While the clock is off or the reset is 1, "
        "all registers read 0 and writes have no effect.\n",
        p->clk_bit, (unsigned)clk, p->rst_bit, (unsigned)rst);
    if (p->gdma != NONE)
        add("GDMA peripheral number: %d (see chip.info(\"gdma\")).\n", p->gdma);
    else
        add("No GDMA.\n");
    if (p->sigs[0].name) {
        add("Signals in the GPIO matrix (see chip.info(\"pins\")):\n");
        for (s = p->sigs; s->name; s++) {
            add("  ");
            if (s->count > 1 && strstr(s->name, "%d")) {
                add(s->name, 0);
                add(" to ");
                add(s->name, s->count - 1);
            } else {
                add("%s", s->name);
            }
            add(":");
            if (s->in != NONE)
                add(s->count > 1 ? " in %d to %d" : " in %d", s->in, s->in + s->count - 1);
            if (s->out != NONE)
                add(s->count > 1 ? " out %d to %d" : " out %d", s->out, s->out + s->count - 1);
            add("\n");
        }
    }
    add("%s", p->note);
    if (p->base == DR_REG_LCD_CAM_BASE)
        add_cam();
}

#define CAM_OFF(r) ((unsigned)(LCD_CAM_##r##_REG - DR_REG_LCD_CAM_BASE))

static void add_cam(void)
{
    add("\nRegisters of the camera part, offsets: CAM_CTRL 0x%X (bit %d: 1 = stop when the GDMA FIFO is full; bits %d to %d: threshold of the VSYNC "
        "filter; bit %d update: write 1 after a change of this register; bit %d: 1 = an edge of VSYNC ends the data of GDMA (suc_eof), 0 = the "
        "byte count in CAM_CTRL1 does; bits %d to %d: clock divider N, CAM_CLK = source / N; bits %d to %d and %d to %d: b and a of a fraction, CAM_CLK = source / (N + b / a), 0 and 0 = no fraction; bits %d and %d: clock source, 0 = off, 3 = 160 MHz), "
        "CAM_CTRL1 0x%X (bits 0 to 15: byte count - 1; bit %d inverts PCLK; bit %d VSYNC filter on; bit %d: 1 = 16 data pins, 0 = 8; bits %d, %d, "
        "%d invert H_ENABLE, H_SYNC, VSYNC; bit %d: 1 = H_SYNC is used too; bit %d start; bit %d reset; bit %d FIFO reset), CAM_RGB_YUV 0x%X (0 = "
        "no conversion), INT_RAW 0x%X and INT_CLR 0x%X (bit %d VSYNC, bit %d H_SYNC).\n",
        CAM_OFF(CAM_CTRL), LCD_CAM_CAM_STOP_EN_S, LCD_CAM_CAM_VSYNC_FILTER_THRES_S, LCD_CAM_CAM_VSYNC_FILTER_THRES_S + 2, LCD_CAM_CAM_UPDATE_S,
        LCD_CAM_CAM_VS_EOF_EN_S, LCD_CAM_CAM_CLKM_DIV_NUM_S, LCD_CAM_CAM_CLKM_DIV_NUM_S + 7, LCD_CAM_CAM_CLKM_DIV_B_S, LCD_CAM_CAM_CLKM_DIV_B_S + 5,
        LCD_CAM_CAM_CLKM_DIV_A_S, LCD_CAM_CAM_CLKM_DIV_A_S + 5, LCD_CAM_CAM_CLK_SEL_S, LCD_CAM_CAM_CLK_SEL_S + 1,
        CAM_OFF(CAM_CTRL1), LCD_CAM_CAM_CLK_INV_S, LCD_CAM_CAM_VSYNC_FILTER_EN_S, LCD_CAM_CAM_2BYTE_EN_S, LCD_CAM_CAM_DE_INV_S,
        LCD_CAM_CAM_HSYNC_INV_S, LCD_CAM_CAM_VSYNC_INV_S, LCD_CAM_CAM_VH_DE_MODE_EN_S, LCD_CAM_CAM_START_S, LCD_CAM_CAM_RESET_S,
        LCD_CAM_CAM_AFIFO_RESET_S, CAM_OFF(CAM_RGB_YUV), CAM_OFF(LC_DMA_INT_RAW), CAM_OFF(LC_DMA_INT_CLR), LCD_CAM_CAM_VSYNC_INT_RAW_S,
        LCD_CAM_CAM_HS_INT_RAW_S);
    add("The interface takes a data byte at each PCLK edge while H_ENABLE is high. From a test with an OV2640 and not from the headers: after the "
        "start bit, the first data that came was always the start of a frame.");
}

static void add_pins(void)
{
    add("How to connect a signal of a peripheral to a pin (the GPIO matrix). The signal numbers are in chip.info(\"<peripheral>\"). "
        "An input signal and an output signal can have the same number: they are different signals.\n");
    add("Output signal to a pin: call gpio.mode(pin, \"out\"), then write the output signal number to bits %d to %d of the register 0x%08X + 4 * pin. "
        "In this register, bit %d inverts the signal. Bit %d: 0 = the peripheral controls when the pin drives, 1 = the pin always drives. "
        "The number %d gives the pin back to gpio.write.\n",
        GPIO_FUNC0_OUT_SEL_S, GPIO_FUNC0_OUT_SEL_S + 8, (unsigned)GPIO_FUNC0_OUT_SEL_CFG_REG, GPIO_FUNC0_OUT_INV_SEL_S, GPIO_FUNC0_OEN_SEL_S,
        SIG_GPIO_OUT_IDX);
    add("Pin to an input signal: call gpio.mode(pin, \"in\") (or \"in_pullup\", \"in_pulldown\"), then write pin | 1 << %d to the register "
        "0x%08X + 4 * (input signal number). In this register, bits %d to %d are the pin, bit %d inverts, and bit %d = 1 takes the signal from the "
        "matrix. The pin value 0x%02X gives the signal a constant 1, and 0x%02X a constant 0. A pin in the mode \"out\" has its input on too, so "
        "the same pin can be an output signal and an input signal (a loopback).\n",
        GPIO_SIG0_IN_SEL_S, (unsigned)GPIO_FUNC0_IN_SEL_CFG_REG, GPIO_FUNC0_IN_SEL_S, GPIO_FUNC0_IN_SEL_S + 5, GPIO_FUNC0_IN_INV_SEL_S,
        GPIO_SIG0_IN_SEL_S, GPIO_MATRIX_CONST_ONE_INPUT, GPIO_MATRIX_CONST_ZERO_INPUT);
    add("gpio.mode sets the pin to its GPIO function and removes an output signal from it. An input signal stays connected to its pin until you "
        "write its register again.\n");
    add("IO MUX register of a pin: 0x%08X + 4 * pin. Bit 7 pull-down, bit 8 pull-up, bit 9 input on, bits %d and %d drive strength, bits %d to %d "
        "function (%d = GPIO matrix). gpio.mode writes it, so usually you do not.\n",
        (unsigned)IO_MUX_GPIO0_REG, FUN_DRV_S, FUN_DRV_S + 1, MCU_SEL_S, MCU_SEL_S + 2, PIN_FUNC_GPIO);
    add("Levels of the pins: 0x%08X (bit n = pin n, pins 0 to 31) and 0x%08X (bit n = pin 32 + n).", (unsigned)GPIO_IN_REG, (unsigned)GPIO_IN1_REG);
}

#define IN_OFF(r) ((unsigned)(GDMA_##r##_CH0_REG - GDMA_IN_CONF0_CH0_REG))
#define OUT_OFF(r) ((unsigned)(GDMA_##r##_CH0_REG - GDMA_OUT_CONF0_CH0_REG))

static void add_gdma(void)
{
    add("gdma: the DMA controller for the peripherals that have a GDMA peripheral number. Take a channel with dma.claim (it also turns the clock of "
        "GDMA on) and memory with dma.alloc.\n");
    add("Registers of channel n (the number from dma.claim): the IN side (\"rx\", peripheral to memory) starts at 0x%08X + 0x%X * n, the OUT side "
        "(\"tx\", memory to peripheral) at 0x%08X + 0x%X * n.\n",
        (unsigned)GDMA_IN_CONF0_CH0_REG, (unsigned)(GDMA_IN_CONF0_CH1_REG - GDMA_IN_CONF0_CH0_REG), (unsigned)GDMA_OUT_CONF0_CH0_REG,
        (unsigned)(GDMA_OUT_CONF0_CH1_REG - GDMA_OUT_CONF0_CH0_REG));
    add("IN side, offsets: CONF0 0x%X (bit %d reset: write 1, then 0; bit %d memory to memory), CONF1 0x%X (bit %d owner check), INT_RAW 0x%X (bit %d "
        "done, %d suc_eof, %d err_eof, %d descriptor error, %d no more descriptors), INT_CLR 0x%X, LINK 0x%X (bits 0 to 19: the low 20 bits of the "
        "address of the first descriptor; bit %d auto_ret, %d stop, %d start, %d restart), STATE 0x%X, DSCR 0x%X (the descriptor in use), PERI_SEL "
        "0x%X (the GDMA peripheral number).\n",
        IN_OFF(IN_CONF0), GDMA_IN_RST_CH0_S, GDMA_MEM_TRANS_EN_CH0_S, IN_OFF(IN_CONF1), GDMA_IN_CHECK_OWNER_CH0_S, IN_OFF(IN_INT_RAW),
        GDMA_IN_DONE_CH0_INT_RAW_S, GDMA_IN_SUC_EOF_CH0_INT_RAW_S, GDMA_IN_ERR_EOF_CH0_INT_RAW_S, GDMA_IN_DSCR_ERR_CH0_INT_RAW_S,
        GDMA_IN_DSCR_EMPTY_CH0_INT_RAW_S, IN_OFF(IN_INT_CLR), IN_OFF(IN_LINK), GDMA_INLINK_AUTO_RET_CH0_S, GDMA_INLINK_STOP_CH0_S,
        GDMA_INLINK_START_CH0_S, GDMA_INLINK_RESTART_CH0_S, IN_OFF(IN_STATE), IN_OFF(IN_DSCR), IN_OFF(IN_PERI_SEL));
    add("OUT side, offsets: CONF0 0x%X (bit %d reset: write 1, then 0; bit %d auto write-back, bit %d eof mode, bit %d burst), CONF1 0x%X (bit %d "
        "owner check), INT_RAW 0x%X (bit %d done, %d eof, %d descriptor error, %d total_eof), INT_CLR 0x%X, LINK 0x%X (bits 0 to 19: the address; bit "
        "%d stop, %d start, %d restart), STATE 0x%X, DSCR 0x%X, PERI_SEL 0x%X.\n",
        OUT_OFF(OUT_CONF0), GDMA_OUT_RST_CH0_S, GDMA_OUT_AUTO_WRBACK_CH0_S, GDMA_OUT_EOF_MODE_CH0_S, GDMA_OUT_DATA_BURST_EN_CH0_S, OUT_OFF(OUT_CONF1),
        GDMA_OUT_CHECK_OWNER_CH0_S, OUT_OFF(OUT_INT_RAW), GDMA_OUT_DONE_CH0_INT_RAW_S, GDMA_OUT_EOF_CH0_INT_RAW_S, GDMA_OUT_DSCR_ERR_CH0_INT_RAW_S,
        GDMA_OUT_TOTAL_EOF_CH0_INT_RAW_S, OUT_OFF(OUT_INT_CLR), OUT_OFF(OUT_LINK), GDMA_OUTLINK_STOP_CH0_S, GDMA_OUTLINK_START_CH0_S,
        GDMA_OUTLINK_RESTART_CH0_S, OUT_OFF(OUT_STATE), OUT_OFF(OUT_DSCR), OUT_OFF(OUT_PERI_SEL));
    /* The layout of dma_descriptor_align4_t in hal/dma_types.h */
    add("A descriptor has 3 words. Word 0: bits 0 to 11 the size of the buffer in bytes (at most 4095: 4096 becomes 0), bits 12 to 23 the number of "
        "data bytes (OUT: you write it; IN: GDMA writes it), bit 28 err_eof, bit 30 suc_eof (OUT: set it in the last descriptor), bit 31 owner (1 = "
        "GDMA). Word 1: the address of the buffer. Word 2: the address of the next descriptor, or 0. For a memory-to-memory transfer, set the bit in "
        "CONF0 of the IN side and write the same free peripheral number to the two PERI_SEL registers.\n");
    add("A buffer in PSRAM (dma.alloc(bytes, \"psram\")): GDMA moves its data in pieces. Bits %d and %d of CONF1 give the size of a piece: 0 = 16 "
        "bytes (the value after a reset), 1 = 32, 2 = 64. The address of the buffer and the size in the descriptor must be multiples of it. The "
        "descriptors must be in internal RAM.",
        GDMA_IN_EXT_MEM_BK_SIZE_CH0_S, GDMA_IN_EXT_MEM_BK_SIZE_CH0_S + 1);
}

static int f_info(sal_State *S, int nargs)
{
    const char *name = nargs >= 1 ? sal_checklstring(S, 1, NULL) : NULL;
    int i;
    s_len = 0;
    s_text[0] = 0;
    if (!name) {
        add("Facts about the ESP32-S3 from the ESP-IDF headers. Call chip.info(name) with one of: ");
        add_names();
        add(".");
    } else if (strcmp(name, "pins") == 0) {
        add_pins();
    } else if (strcmp(name, "gdma") == 0) {
        add_gdma();
    } else {
        for (i = 0; i < NPERS && strcmp(name, pers[i].name) != 0; i++)
            ;
        if (i == NPERS) {
            add_names();
            sal_error(S, "no facts about \"%.20s\"; the names are: %s", name, s_text);
        }
        add_per(&pers[i]);
    }
    sal_pushlstring(S, s_text, s_len);
    return 1;
}

static const sal_Reg chip_funcs[] = {{"info", f_info}, {NULL, NULL}};

void chip_setup_script(ag_Agent *A, sal_State *S)
{
    sal_register(S, "chip", chip_funcs);
    ag_adddoc(A, "chip.info", "([name])",
              "Returns facts about the chip as text, taken from the ESP-IDF headers: for a peripheral (\"i2s0\", \"spi2\", \"uart1\", ...) the address "
              "of its registers, its clock bit and reset bit, its signal numbers for the GPIO matrix and its GDMA peripheral number; \"pins\" tells how "
              "to connect a signal to a pin; \"gdma\" gives the registers of a GDMA channel and the descriptor format. Without name: the list of "
              "names. Read these numbers here before you operate a peripheral with reg; do not take them from memory. They come from the header files of ESP-IDF for this chip: where your memory or a document gives a different number, the number here is the correct one. The bit fields of the registers "
              "of a peripheral are not included (only \"lcd_cam\" has the ones of the camera part).");
}
