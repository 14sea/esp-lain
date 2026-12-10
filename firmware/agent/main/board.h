/* Board functions for scripts. Each *_setup_script function adds one group to a new script state. */
#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stddef.h>
#include "agent.h"

/* board.c: system information, GPIO, and helpers for the other files */
void board_setup_script(ag_Agent *A, sal_State *S, void *ud);
int board_check_pin(sal_State *S, int arg);             /* raises a script error if the script may not use this pin */
int board_fail(sal_State *S, const char *fmt, ...);     /* pushes nil and a message; returns 2 */
void board_log_record_init(void);       /* starts the record of the ESP-IDF log lines for sys.log(); call it one time, early */
void *board_tmp(size_t n);      /* work buffer in PSRAM; the next call frees it, so an error exit cannot leak it */
/* For /halt: stops all PWM outputs, makes an input again each pin that a script made an output with gpio.mode, and
 * stops the DMA channels that scripts have. Call it in the agent task only. I2C, the WS2812 pin and pins and
 * peripherals that a script set through `reg` do not change. */
void board_outputs_off(int *pwm, int *pins, int *dma);

/* store.c: files in flash, boot scripts, safe mode, script record, memory of the model */
/* Call this first in app_main. If the last reset was a reset of the CPU only (a crash, a watchdog, code that restarted
 * the CPU), it resets the digital core of the chip one time and does not return: the start after that has all
 * peripherals in their start condition. */
void store_clean_start(void);
int store_reset_reason(void);   /* as esp_reset_reason(), but the reason of the first of the two resets */
void store_init(void);          /* mounts the file system; can take some seconds the first time */
bool store_mounted(void);
bool store_safe_mode(void);
const char *store_safe_reason(void);
void store_usage(size_t *total, size_t *used);
void store_setup_script(ag_Agent *A, sal_State *S);
void store_run_boot(ag_Agent *A);
void store_mark_script(void *ud, const char *code, size_t len, const char *chunkname);  /* for ag_Config.script_mark */
char *store_boot_note(void);    /* what the model must hear about the last reset (from malloc), or NULL */
size_t store_session_text(void *ud, char *buf, size_t cap);     /* for ag_Config.session_text */
int store_wipe_memory(void);    /* deletes the files "memory/..."; returns how many, or -1 */

/* periph.c: I2C, registers, ADC, PWM, WS2812 */
void periph_setup_script(ag_Agent *A, sal_State *S);
int periph_pwm_stop_all(void);  /* returns the number of outputs that ran */

/* dma.c: memory and GDMA channels for DMA transfers that scripts set up with reg */
void dma_setup_script(ag_Agent *A, sal_State *S);
void chip_setup_script(ag_Agent *A, sal_State *S);     /* chip.c: facts about the chip for scripts */
int dma_stop_all(void);         /* stops and resets the channels that scripts have; returns their number */

/* sock.c: TCP client connections */
void sock_setup_script(ag_Agent *A, sal_State *S);

/* peer.c: text messages to a second esp-lain board */
void peer_setup_script(ag_Agent *A, sal_State *S);

/* main.c: one status line to the console */
void board_log(const char *fmt, ...);

#endif
