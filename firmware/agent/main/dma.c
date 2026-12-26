/* Memory and channels for DMA, for scripts.
 *
 * Some peripherals of the chip move their data with DMA only (I2S, the camera interface) or need DMA for long
 * transfers (SPI). The firmware has no driver for them: a script sets up the peripheral and the GDMA channel with
 * `reg`. Two things are not possible with `reg`, and this file supplies them:
 *   - memory that DMA can use, with a known address, and functions to read and write it;
 *   - a GDMA channel that the firmware does not use. The drivers of ESP-IDF take channels when they need them (TLS
 *     uses one for AES), so a script cannot know which channel is free. dma.claim takes a channel from the same
 *     allocator. It changes no register of the channel.
 *
 * Internal RAM is short (approximately 20 KB for all blocks), and one picture from a camera can be larger. Thus a block
 * can also be in PSRAM: GDMA of the ESP32-S3 can use it. The CPU reads and writes PSRAM through the cache and GDMA does
 * not, so the functions here keep the two the same: before the CPU reads or writes a part of such a block, its cache
 * lines are dropped, and after the CPU writes, they go to the memory at once. The cache thus never holds data that
 * the memory does not have, and a script does not have to know about the cache.
 *
 * The functions do not let a script read or write other RAM: each address must be inside a block from dma.alloc.
 * (A DMA transfer that a script sets up wrongly can still write to all RAM. Then the board can crash, and the reset
 * record tells the model which script ran.)
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_private/gdma.h"
#include "board.h"

#define MAX_BLOCKS 8
#define MAX_PER_DIR 2
#define KEEP_FREE (36 * 1024)   /* internal RAM that must stay free after dma.alloc: TLS, Wi-Fi and Bluetooth need it */
#define MAX_WORDS 16
#define EXT_ALIGN 64                    /* address and size of a block in PSRAM: a multiple of the cache line and of each GDMA block size */
#define EXT_KEEP_FREE (2 * 1024 * 1024) /* PSRAM that must stay free: the conversation and the scripts are there */

static struct {
    uint8_t *p;
    size_t n;
    bool ext;   /* in PSRAM */
} s_blk[MAX_BLOCKS];

/* For a block in PSRAM. to_memory false: drop the cache lines of the range, so the CPU reads what DMA wrote.
 * true: write the cache lines to the memory, so DMA reads what the CPU wrote. */
static void ext_sync(int i, const uint8_t *p, size_t n, bool to_memory)
{
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)(EXT_ALIGN - 1), b = ((uintptr_t)p + n + EXT_ALIGN - 1) & ~(uintptr_t)(EXT_ALIGN - 1);
    if (s_blk[i].ext && n)
        esp_cache_msync((void *)a, b - a, to_memory ? ESP_CACHE_MSYNC_FLAG_DIR_C2M : ESP_CACHE_MSYNC_FLAG_DIR_M2C);
}

static struct {
    gdma_channel_handle_t h;    /* NULL = free entry */
    int id;
    bool tx;
} s_ch[2 * MAX_PER_DIR];

/* The memory of [addr, addr + n), or a script error if it is not inside one block. For a block in PSRAM, the cache
 * lines of the range are dropped first. After a write, the caller calls ext_sync(*blk, ..., true). */
static uint8_t *span(sal_State *S, int64_t addr, int64_t n, int *blk)
{
    int i;
    for (i = 0; i < MAX_BLOCKS; i++) {
        int64_t base = (int64_t)(uintptr_t)s_blk[i].p;
        if (s_blk[i].p && n >= 0 && addr >= base && addr - base <= (int64_t)s_blk[i].n && n <= (int64_t)s_blk[i].n - (addr - base)) {
            ext_sync(i, s_blk[i].p + (addr - base), (size_t)n, false);
            if (blk)
                *blk = i;
            return s_blk[i].p + (addr - base);
        }
    }
    sal_error(S, "the range (address 0x%08X, %d bytes) is not inside one block from dma.alloc", (unsigned)addr, (int)n);
    return NULL;
}

/* For the other files of the firmware (https.c): the memory of [addr, addr + n) if it is inside one block, or NULL.
 * No script error. For a block in PSRAM, the cache lines of the range are dropped first, as in span(). */
uint8_t *dma_block_span(int64_t addr, int64_t n, int *blk)
{
    int i;
    for (i = 0; i < MAX_BLOCKS; i++) {
        int64_t base = (int64_t)(uintptr_t)s_blk[i].p;
        if (s_blk[i].p && n >= 0 && addr >= base && addr - base <= (int64_t)s_blk[i].n && n <= (int64_t)s_blk[i].n - (addr - base)) {
            ext_sync(i, s_blk[i].p + (addr - base), (size_t)n, false);
            if (blk)
                *blk = i;
            return s_blk[i].p + (addr - base);
        }
    }
    return NULL;
}

/* After the firmware wrote n bytes at p in block blk: for a block in PSRAM, the bytes go to the memory at once. */
void dma_block_written(int blk, const uint8_t *p, size_t n)
{
    ext_sync(blk, p, n, true);
}

static int f_alloc(sal_State *S, int nargs)
{
    int64_t n = sal_checkinteger(S, 1);
    const char *where = nargs >= 2 ? sal_checklstring(S, 2, NULL) : "internal";
    size_t free_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    bool ext = strcmp(where, "psram") == 0;
    int i;
    if (!ext && strcmp(where, "internal") != 0)
        sal_error(S, "the second argument is \"internal\" or \"psram\"");
    if (n < 4 || n > 1024 * 1024)
        sal_error(S, "the size is 4 bytes to 1 MB");
    n = (n + 3) & ~(int64_t)3;
    for (i = 0; i < MAX_BLOCKS && s_blk[i].p; i++)
        ;
    if (i == MAX_BLOCKS)
        return board_fail(S, "there are already %d blocks; free one first", MAX_BLOCKS);
    if (ext) {
        size_t free_ext = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        n = (n + EXT_ALIGN - 1) & ~(int64_t)(EXT_ALIGN - 1);
        if (free_ext < EXT_KEEP_FREE || (size_t)n > free_ext - EXT_KEEP_FREE)
            return board_fail(S, "not enough PSRAM: %u bytes are free and %u must stay free", (unsigned)free_ext, (unsigned)EXT_KEEP_FREE);
        s_blk[i].p = heap_caps_aligned_calloc(EXT_ALIGN, 1, (size_t)n, MALLOC_CAP_SPIRAM);
        if (!s_blk[i].p)
            return board_fail(S, "no free piece of PSRAM with %d bytes", (int)n);
        s_blk[i].n = (size_t)n;
        s_blk[i].ext = true;
        ext_sync(i, s_blk[i].p, (size_t)n, true);       /* the zeros go to the memory */
        sal_pushinteger(S, (int64_t)(uintptr_t)s_blk[i].p);
        return 1;
    }
    if (free_now < KEEP_FREE || (size_t)n > free_now - KEEP_FREE)
        return board_fail(S, "not enough internal RAM: %u bytes are free and %u must stay free, so a new block can have %u bytes",
                          (unsigned)free_now, (unsigned)KEEP_FREE, (unsigned)(free_now > KEEP_FREE ? (free_now - KEEP_FREE) & ~(size_t)3 : 0));
    s_blk[i].p = heap_caps_aligned_calloc(4, 1, (size_t)n, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_blk[i].p)
        return board_fail(S, "no free piece of internal RAM with %d bytes (the largest one has %u)", (int)n,
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    s_blk[i].n = (size_t)n;
    s_blk[i].ext = false;
    sal_pushinteger(S, (int64_t)(uintptr_t)s_blk[i].p);
    return 1;
}

static int f_free(sal_State *S, int nargs)
{
    int64_t addr = sal_checkinteger(S, 1);
    int i;
    (void)nargs;
    for (i = 0; i < MAX_BLOCKS; i++)
        if (s_blk[i].p && (int64_t)(uintptr_t)s_blk[i].p == addr) {
            ext_sync(i, s_blk[i].p, s_blk[i].n, false);     /* the next owner of this memory does not get old cache lines */
            heap_caps_free(s_blk[i].p);
            s_blk[i].p = NULL;
            s_blk[i].n = 0;
            sal_pushboolean(S, 1);
            return 1;
        }
    sal_pushboolean(S, 0);
    return 1;
}

static int f_read(sal_State *S, int nargs)
{
    int64_t addr = sal_checkinteger(S, 1), n = sal_checkinteger(S, 2);
    (void)nargs;
    sal_pushlstring(S, (const char *)span(S, addr, n, NULL), (size_t)n);
    return 1;
}

static int f_write(sal_State *S, int nargs)
{
    int64_t addr = sal_checkinteger(S, 1);
    size_t n;
    const char *data = sal_checklstring(S, 2, &n);
    uint8_t *p;
    int blk = 0;
    (void)nargs;
    p = span(S, addr, (int64_t)n, &blk);
    memcpy(p, data, n);
    ext_sync(blk, p, n, true);
    sal_pushinteger(S, (int64_t)n);
    return 1;
}

static int f_read32(sal_State *S, int nargs)
{
    int64_t addr = sal_checkinteger(S, 1), count = sal_optinteger(S, nargs, 2, 1), i;
    uint8_t *p;
    if (count < 1 || count > MAX_WORDS)
        sal_error(S, "the count is 1 to %d", MAX_WORDS);
    if (addr & 3)
        sal_error(S, "the address of a 32-bit word is a multiple of 4");
    p = span(S, addr, count * 4, NULL);
    sal_checkstack(S, (int)count);
    for (i = 0; i < count; i++) {
        uint32_t v;
        memcpy(&v, p + 4 * i, 4);
        sal_pushinteger(S, (int64_t)v);
    }
    return (int)count;
}

static int f_write32(sal_State *S, int nargs)
{
    int64_t addr = sal_checkinteger(S, 1);
    uint32_t v[MAX_WORDS];
    uint8_t *p;
    int i, blk = 0, count = nargs - 1;
    if (count < 1 || count > MAX_WORDS)
        sal_error(S, "give 1 to %d values", MAX_WORDS);
    if (addr & 3)
        sal_error(S, "the address of a 32-bit word is a multiple of 4");
    for (i = 0; i < count; i++)         /* all arguments are examined before the first word changes */
        v[i] = (uint32_t)sal_checkinteger(S, 2 + i);
    p = span(S, addr, (int64_t)count * 4, &blk);
    memcpy(p, v, (size_t)count * 4);
    ext_sync(blk, p, (size_t)count * 4, true);
    return 0;
}

/* dma.scale16(address, bytes, mul, shift): each signed 16-bit sample becomes sample * mul >> shift, with a limit at
 * the two ends of the range. A script can do this itself, but it needs about 12 microseconds for each sample: 2
 * seconds for 6 seconds of speech at 24 kHz. Here it is about 1000 times faster. */
static int f_scale16(sal_State *S, int nargs)
{
    int64_t addr = sal_checkinteger(S, 1), n = sal_checkinteger(S, 2), mul = sal_checkinteger(S, 3), shift = sal_optinteger(S, nargs, 4, 0);
    int64_t i, off, clipped = 0;
    uint8_t *p;
    int blk = 0;
    if (addr & 1 || n & 1)
        sal_error(S, "the address and the number of bytes are multiples of 2");
    if (mul < -32768 || mul > 32767 || shift < 0 || shift > 15)
        sal_error(S, "mul is -32768 to 32767 and shift is 0 to 15");
    p = span(S, addr, n, &blk);
    /* In pieces of 64 KB: after each piece the bytes go to the memory (PSRAM), and then the time limit is examined.
     * ag_script_left does not return when the script must stop, and the cache must not keep bytes at that moment. */
    for (off = 0; off < n; off += 65536) {
        int64_t end = n - off < 65536 ? n : off + 65536;
        for (i = off; i < end; i += 2) {
            int32_t v = (int16_t)(p[i] | p[i + 1] << 8);
            v = (int32_t)(v * (int32_t)mul) >> shift;       /* an arithmetic shift: it rounds down, also below zero */
            if (v > 32767) {
                v = 32767;
                clipped++;
            } else if (v < -32768) {
                v = -32768;
                clipped++;
            }
            p[i] = (uint8_t)v;
            p[i + 1] = (uint8_t)((uint32_t)v >> 8);
        }
        ext_sync(blk, p + off, (size_t)(end - off), true);
        ag_script_left(S);
    }
    sal_pushinteger(S, clipped);
    return 1;
}

static bool dir_tx(sal_State *S, int arg)
{
    const char *d = sal_checklstring(S, arg, NULL);
    if (strcmp(d, "tx") != 0 && strcmp(d, "rx") != 0)
        sal_error(S, "the direction is \"tx\" (memory to peripheral) or \"rx\" (peripheral to memory)");
    return d[0] == 't';
}

static int f_claim(sal_State *S, int nargs)
{
    bool tx = dir_tx(S, 1);
    gdma_channel_alloc_config_t cfg = {.direction = tx ? GDMA_CHANNEL_DIRECTION_TX : GDMA_CHANNEL_DIRECTION_RX};
    int i, slot = -1, have = 0;
    esp_err_t e;
    (void)nargs;
    for (i = 0; i < 2 * MAX_PER_DIR; i++) {
        if (!s_ch[i].h)
            slot = slot < 0 ? i : slot;
        else if (s_ch[i].tx == tx)
            have++;
    }
    if (have >= MAX_PER_DIR || slot < 0)
        return board_fail(S, "you already have %d %s channels; release one first", MAX_PER_DIR, tx ? "tx" : "rx");
    e = gdma_new_ahb_channel(&cfg, &s_ch[slot].h);
    if (e != ESP_OK) {
        s_ch[slot].h = NULL;
        return board_fail(S, "no free GDMA channel (%s)", esp_err_to_name(e));
    }
    gdma_get_channel_id(s_ch[slot].h, &s_ch[slot].id);
    s_ch[slot].tx = tx;
    sal_pushinteger(S, s_ch[slot].id);
    return 1;
}

static void channel_quiet(gdma_channel_handle_t h)
{
    gdma_stop(h);
    gdma_reset(h);
}

static int f_release(sal_State *S, int nargs)
{
    bool tx = dir_tx(S, 1);
    int64_t id = sal_checkinteger(S, 2);
    int i;
    (void)nargs;
    for (i = 0; i < 2 * MAX_PER_DIR; i++)
        if (s_ch[i].h && s_ch[i].tx == tx && s_ch[i].id == id) {
            channel_quiet(s_ch[i].h);
            gdma_del_channel(s_ch[i].h);
            s_ch[i].h = NULL;
            sal_pushboolean(S, 1);
            return 1;
        }
    sal_pushboolean(S, 0);
    return 1;
}

static int f_info(sal_State *S, int nargs)
{
    char text[640];
    size_t len = 0, free_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int i;
    (void)nargs;
    for (i = 0; i < MAX_BLOCKS; i++)
        if (s_blk[i].p)
            len += (size_t)snprintf(text + len, sizeof text - len, "block 0x%08X %u bytes%s\n", (unsigned)(uintptr_t)s_blk[i].p, (unsigned)s_blk[i].n,
                                    s_blk[i].ext ? " in PSRAM" : "");
    for (i = 0; i < 2 * MAX_PER_DIR; i++)
        if (s_ch[i].h)
            len += (size_t)snprintf(text + len, sizeof text - len, "channel %s %d\n", s_ch[i].tx ? "tx" : "rx", s_ch[i].id);
    len += (size_t)snprintf(text + len, sizeof text - len, "free internal RAM %u bytes; a new block can have %u bytes, or 1 MB in PSRAM",
                            (unsigned)free_now, (unsigned)(free_now > KEEP_FREE ? (free_now - KEEP_FREE) & ~(size_t)3 : 0));
    sal_pushlstring(S, text, len);
    return 1;
}

int dma_stop_all(void)
{
    int i, n = 0;
    for (i = 0; i < 2 * MAX_PER_DIR; i++)
        if (s_ch[i].h) {
            channel_quiet(s_ch[i].h);
            n++;
        }
    return n;
}

static const sal_Reg dma_funcs[] = {{"alloc", f_alloc},     {"free", f_free},   {"read", f_read},       {"write", f_write}, {"read32", f_read32},
                                    {"write32", f_write32}, {"claim", f_claim}, {"release", f_release}, {"info", f_info},   {"scale16", f_scale16},
                                    {NULL, NULL}};

/* A new script state starts: no variable holds an address or a channel number of the old one, so nothing can use or
 * free them any more. A channel that stays connected to a peripheral also takes the data that a new channel for the
 * same peripheral must get. (Test of 2026-12-10: the camera frames of a new driver stopped after 4080 bytes.) Thus
 * give all of them back. The channels go first: after that, nothing writes into the blocks. */
static void forget_all(void)
{
    int i;
    for (i = 0; i < 2 * MAX_PER_DIR; i++)
        if (s_ch[i].h) {
            channel_quiet(s_ch[i].h);
            gdma_del_channel(s_ch[i].h);
            s_ch[i].h = NULL;
        }
    for (i = 0; i < MAX_BLOCKS; i++)
        if (s_blk[i].p) {
            ext_sync(i, s_blk[i].p, s_blk[i].n, false);
            heap_caps_free(s_blk[i].p);
            s_blk[i].p = NULL;
            s_blk[i].n = 0;
        }
}

void dma_setup_script(ag_Agent *A, sal_State *S)
{
    forget_all();
    sal_register(S, "dma", dma_funcs);
    ag_adddoc(A, "dma.alloc", "(bytes [, where])",
              "Allocates a block of memory that DMA can use, filled with zeros, and returns its address (an integer, a multiple of 4). Use it for "
              "the descriptors and the data of a DMA transfer that you set up with reg; no other function gives you memory with an address. where "
              "is \"internal\" (default) or \"psram\". Internal RAM: 36 KB must stay free for the network, so all blocks together can have "
              "approximately 20 KB, less while Wi-Fi operates (dma.info() gives the number). PSRAM: for data buffers that are larger, for example "
              "one picture of a camera; at most 1 MB for each block. The descriptors must be in internal RAM. The address and the size of a block in "
              "PSRAM are multiples of 64. GDMA moves data to and from PSRAM in pieces of 16 bytes (see chip.info(\"gdma\")), so give each "
              "descriptor a buffer size that is a multiple of 16, for example 4080. Returns nil and a message if there is not enough memory. At most "
              "8 blocks. A block stays until dma.free or a reset; a new conversation does not free it. All blocks and channels go when the "
              "person changes the model, the effort or the spending cap: your global variables go then too, and the boot scripts run again.");
    ag_adddoc(A, "dma.free", "(address)", "Frees a block; address is the value that dma.alloc returned. Returns true if there was such a block. Stop the DMA channel that uses the block first: a transfer that still runs then writes into memory of the firmware, and the board can crash.");
    ag_adddoc(A, "dma.read", "(address, length)", "Returns length bytes as a string. The range must be inside one block from dma.alloc; other memory cannot be read.");
    ag_adddoc(A, "dma.write", "(address, data)", "Copies the string data to address. The range must be inside one block from dma.alloc. Returns the number of bytes.");
    ag_adddoc(A, "dma.read32", "(address [, count])", "Returns count (default 1, at most 16) 32-bit words from address, as integers from 0 to 0xFFFFFFFF. The chip is little-endian. The address is a multiple of 4.");
    ag_adddoc(A, "dma.write32", "(address, value, ...)", "Writes 1 to 16 32-bit words to address and the addresses after it, for example the three words of a DMA descriptor.");
    ag_adddoc(A, "dma.scale16", "(address, bytes, mul [, shift])",
              "Changes sound samples in a block: each signed 16-bit little-endian sample becomes sample * mul >> shift (shift 0 to 15, default 0), "
              "and a result outside -32768 to 32767 gets the nearest limit. Returns the number of samples that got a limit. Use it for the volume "
              "of sound that you play (mul 1, shift 3 is one eighth) and for the gain of sound that you recorded (mul 8 is 8 times louder). It is "
              "about 1000 times faster than a loop in a script. The range must be inside one block from dma.alloc.");
    ag_adddoc(A, "dma.claim", "(direction)", "direction is \"tx\" (memory to peripheral, a GDMA OUT channel) or \"rx\" (peripheral to memory, a GDMA IN channel). Reserves a GDMA channel of that direction that the firmware does not use, and returns its number (0 to 4). The firmware uses GDMA channels too (for example for TLS), so use only a channel that this function gave you. The function changes no register of the channel: you set up the channel and the peripheral with reg (GDMA is at 0x6003F000). At most 2 channels for each direction. Returns nil and a message if no channel is free. A channel stays yours until dma.release or a reset. Two channels with the same peripheral number take the data from each other: release a channel that you do not use.");
    ag_adddoc(A, "dma.release", "(direction, channel)", "Stops and resets the channel and gives it back. Returns true if you had this channel.");
    ag_adddoc(A, "dma.info", "()", "Returns text: one line for each block (address, size), one line for each channel that you have, and the free internal RAM.");
}
