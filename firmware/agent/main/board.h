/* Board functions for scripts. Each *_setup_script function adds one group to a new script state. */
#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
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
bool board_pins_watched(void);          /* a script watches the edges of one pin or more (gpio.watch) */
void board_pin_signals(ag_Agent *A);    /* agent task: signals the events "gpio<pin>" for the edges that came */
void board_wake_from_isr(void);         /* in main.c: ends the wait of the agent task when it is idle */

/* store.c: files in flash, boot scripts, safe mode, script record, memory of the model */
/* Call this first in app_main. If the last reset was a reset of the CPU only (a crash, a watchdog, code that restarted
 * the CPU), it resets the digital core of the chip one time and does not return: the start after that has all
 * peripherals in their start condition. */
void store_clean_start(void);
int store_reset_reason(void);   /* as esp_reset_reason(), but the reason of the first of the two resets */
void store_init(void);          /* mounts the file system; can take some seconds the first time */
bool store_mounted(void);
int store_format(void);         /* for /format: 0 = new file system, 1 = mounted and nothing erased, -1 = failed, -2 = in use */
bool store_partition(uint32_t *offset, uint32_t *size);    /* where the file partition is in flash */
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
/* The memory of [addr, addr + n) if it is inside one block from dma.alloc, or NULL. After a write to it, call
 * dma_block_written with the block number that the first call gave. */
uint8_t *dma_block_span(int64_t addr, int64_t n, int *blk);
void dma_block_written(int blk, const uint8_t *p, size_t n);

/* sock.c: TCP client connections */
void sock_setup_script(ag_Agent *A, sal_State *S);

/* peer.c: text messages to a second esp-lain board */
void peer_setup_script(ag_Agent *A, sal_State *S);

/* https.c: HTTPS requests of scripts, and the key for the speech services */
void https_setup_script(ag_Agent *A, sal_State *S);
const char *https_set_speech_key(const char *key);      /* NULL = stored (RAM only); or the reason why not */
void https_forget_speech_key(void);
bool https_has_speech_key(void);
void https_copy_speech_key(char *dst, size_t cap);      /* for /save only; "" if there is no key */
void https_tick(void);          /* closes a connection that is of no more use; call it in the agent task, outside scripts */

/* main.c: one status line to the console */
void board_log(const char *fmt, ...);
void turn_setup_script(ag_Agent *A, sal_State *S);      /* turns that a script starts */
/* Money that a board function spends for a script (agent task only). board_spend_ok: is there room for nusd under the
 * cap, and under the amount that the owner permitted if the script does not run for the person at the console? If
 * not, `why` gets the reason. board_spend: adds nusd to the spending total (negative = a correction). */
bool board_spend_ok(int64_t nusd, char *why, size_t cap);
void board_spend(int64_t nusd);

/* save.c: the credentials in flash, an option that is off until the owner sends /save */
typedef struct {
    uint32_t magic;
    bool eap;                   /* the Wi-Fi network has an identity (WPA2-Enterprise) */
    char ssid[33], identity[96], password[65];
    char key[200], skey[200];   /* the API key; the speech key or "" */
    char model[64], effort[16];
    int64_t cap_nusd;
    int64_t amount_nusd;        /* the money that the board can spend from /save on, by scripts too; 0 = scripts get no permission */
    int64_t used_nusd;          /* of amount_nusd; kept as its own entry, not in the record */
} save_Data;
bool save_available(void);      /* the partition table has the partition */
bool save_present(void);        /* credentials are in flash */
bool save_read(save_Data *d);
const char *save_write(save_Data *d);   /* NULL = done; or the reason why not */
const char *save_erase(void);
bool save_set_used(int64_t nusd);

#endif
