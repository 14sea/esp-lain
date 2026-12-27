/* Files in flash for scripts, the scripts that run at every start, the safe mode, and the memory of the model.
 *
 * The file system is SPIFFS (a part of ESP-IDF) in the "storage" partition. SPIFFS has no
 * directories: "boot/10-led.lua" is one name that contains a slash.
 *
 * A mount that fails does not format the partition: a failure can have a cause that goes away (a write that a power
 * loss stopped, a bad read), and a format erases every file of the owner and the memory of the model. The firmware
 * makes a new file system by itself only in a partition where every byte is 0xff, as in a new flash chip. In all other
 * cases the partition stays as it is, the fs functions give an error, and the person decides (/format).
 *
 * fs.write is safe against a power loss: it writes "<name>~" first, then replaces the file.
 * store_init finishes or removes a "<name>~" file that a reset left behind.
 *
 * Boot scripts: every file "boot/<something>.lua" runs when a script state starts, in name order.
 * Safe mode: the boot scripts do not run if the last start stopped while they ran, if the last reset
 * came while a background task ran, or if the firmware crashed three times in a row. The record of this is in RTC memory, which a reset keeps.
 *
 * Script record: while a script runs, its text is in RTC memory too. If the board resets in that time, the next
 * start finds the text and the model gets it in a note. Nothing is written to flash for this.
 *
 * Memory of the model: ordinary files with names that start with "memory/". The model writes them with the fs
 * functions. The firmware only copies "memory/index.md" into the system prompt when a conversation starts.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "soc/reset_reasons.h"
#include "board.h"

#define MOUNT "/fs"
#define LABEL "storage"
#define NAME_MAX_LEN 56             /* SPIFFS names are at most 63 bytes with the leading '/' and the '~' */
#define PATH_CAP 72
#define READ_MAX (512 * 1024)       /* one fs.read call; the script memory limit is not much larger */
#define TMP_MARK '~'
#define BOOT_PREFIX "boot/"
#define BOOT_MAX 32
#define LIST_MAX 400                /* most names that one fs.list call returns */
#define BOOT_TIMEOUT_MS 5000
#define CRASH_LIMIT 3
#define STABLE_US (60 * 1000000LL)  /* after this time without a crash, the crash count starts again */

#define REC_MAGIC 0x66683031u
enum { ST_IDLE = 0, ST_LOADING = 1 };
static RTC_NOINIT_ATTR struct {
    uint32_t magic, stage, crashes;
} s_rec;

/* The script that runs now. `magic` is written last when a script starts and cleared first when it ends,
 * so a record with the magic value is complete. */
#define RUN_MAGIC 0x66683032u
#define RUN_TEXT 3072               /* RTC slow memory has 8 KB in total */
#define RUN_NAME 60
static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    uint32_t len;                   /* length of the script; only the first RUN_TEXT bytes are in text */
    char name[RUN_NAME];
    char text[RUN_TEXT];
} s_run;

/* A reset of the CPU only keeps the registers of the peripherals: a PWM output or an I2S transfer that a script
 * started continues after a crash. The restart after a crash or a watchdog timeout is such a reset (the panic code
 * of ESP-IDF does it), and no code of ours runs before it. So the next start looks at the reset type and, after a
 * reset of the CPU only, resets the digital core. The reason of the first reset is kept here for the second start. */
#define FIRST_MAGIC 0x66683033u
static RTC_NOINIT_ATTR struct {
    uint32_t magic, reason;
} s_first;
static esp_reset_reason_t s_reason;

void store_clean_start(void)
{
    soc_reset_reason_t rom = esp_rom_get_reset_reason(0);
    s_reason = esp_reset_reason();
    if (s_first.magic == FIRST_MAGIC) {     /* a start that our own reset caused, or the record of one that did not come */
        s_first.magic = 0;      /* never two of our resets one after the other */
        if (rom == RESET_REASON_CORE_SW)
            s_reason = (esp_reset_reason_t)s_first.reason;
        return;
    }
    if (rom == RESET_REASON_CPU0_SW || rom == RESET_REASON_CPU0_MWDT0 || rom == RESET_REASON_CPU0_MWDT1 || rom == RESET_REASON_CPU0_RTC_WDT) {
        s_first.reason = (uint32_t)s_reason;
        s_first.magic = FIRST_MAGIC;
        esp_rom_software_reset_system();
    }
}

int store_reset_reason(void)
{
    return (int)s_reason;
}

#define MEMORY_PREFIX "memory/"
#define MEMORY_INDEX "memory/index.md"
#define INDEX_SHOW 2048             /* most bytes of the index that go into the system prompt */
#define BOARD_FILE "board.md"       /* facts about the board from its owner; it goes into the system prompt too */
#define BOARD_SHOW 2048

static bool s_mounted, s_safe;
static const char *s_safe_why = "";
static char *s_last_text;           /* the script that ran when the board reset; NULL = none */
static size_t s_last_kept, s_last_len;
static char s_last_name[RUN_NAME];
static DIR *s_dir;      /* open directory; kept here so that the next call can close it after an error exit */

bool store_mounted(void) { return s_mounted; }
bool store_safe_mode(void) { return s_safe; }
const char *store_safe_reason(void) { return s_safe_why; }

void store_usage(size_t *total, size_t *used)
{
    *total = *used = 0;
    if (s_mounted)
        esp_spiffs_info(LABEL, total, used);
}

static void stable(void *arg)
{
    (void)arg;
    s_rec.crashes = 0;
}

/* A reset can leave "<name>~" behind. If "<name>" exists, the new copy was not complete: remove it.
 * If not, the old file was already removed and the new copy is complete: finish the rename. */
static void recover(void)
{
    int files;
    for (files = 0; files < 64; files++) {      /* a limit, in case a file cannot be removed */
        char tmp[PATH_CAP + 2], real[PATH_CAP + 2];
        struct stat st;
        struct dirent *e;
        DIR *d = opendir(MOUNT);
        bool found = false;
        if (!d)
            return;
        while (!found && (e = readdir(d)) != NULL) {
            const char *name = e->d_name[0] == '/' ? e->d_name + 1 : e->d_name;
            size_t n = strlen(name);
            if (n < 2 || n > NAME_MAX_LEN + 1 || name[n - 1] != TMP_MARK)
                continue;
            snprintf(tmp, sizeof tmp, MOUNT "/%.*s", NAME_MAX_LEN + 1, name);
            snprintf(real, sizeof real, MOUNT "/%.*s", (int)(n - 1), name);
            found = true;
        }
        closedir(d);        /* change the directory only after it is closed */
        if (!found)
            return;
        if ((stat(real, &st) == 0 || rename(tmp, real) != 0) && unlink(tmp) != 0)
            return;     /* cannot repair this one; the same file would be found again */
    }
}

/* Mounts the file system. With `format`, a partition that cannot be mounted gets a new, empty file system first. */
static bool fs_mount(bool format)
{
    esp_vfs_spiffs_conf_t conf = {.base_path = MOUNT, .partition_label = LABEL, .max_files = 4, .format_if_mount_failed = format};
    if (esp_vfs_spiffs_register(&conf) != ESP_OK)
        return false;
    s_mounted = true;
    recover();
    return true;
}

/* Is every byte of the file partition 0xff? This is the condition of a flash chip that was never written, or
 * that was erased. A partition that cannot be read is not blank. */
static bool blank(void)
{
    enum { STEP = 16384 };
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, LABEL);
    uint8_t *buf;
    size_t off, i;
    bool yes = true;
    if (!p)
        return false;
    buf = heap_caps_malloc(STEP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf)
        return false;
    for (off = 0; yes && off < p->size; off += STEP) {
        size_t n = p->size - off < STEP ? p->size - off : STEP;
        if (esp_partition_read(p, off, buf, n) != ESP_OK)
            yes = false;
        for (i = 0; yes && i < n; i++)
            if (buf[i] != 0xff)
                yes = false;
    }
    free(buf);
    return yes;
}

/* For /format: makes a new file system in a partition that cannot be mounted. All that was in the partition is lost.
 * Returns 0 = a new, empty file system is there; 1 = the mount was successful this time, and nothing was erased;
 * -1 = the format or the mount after it failed; -2 = the file system is in use (nothing was done). */
int store_format(void)
{
    if (s_mounted)
        return -2;
    if (fs_mount(false))
        return 1;
    return fs_mount(true) ? 0 : -1;
}

/* Where the file partition is in flash, for a person who wants a copy before /format. false = there is no such partition. */
bool store_partition(uint32_t *offset, uint32_t *size)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, LABEL);
    if (!p)
        return false;
    *offset = p->address;
    *size = p->size;
    return true;
}

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_SW: return "software restart (the /reboot command, or code that restarted the chip)";
    case ESP_RST_PANIC: return "panic (the firmware crashed)";
    case ESP_RST_INT_WDT: return "interrupt watchdog (interrupts were off for too long)";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout (the supply voltage was too low)";
    case ESP_RST_USB: return "USB (the host computer reset the board)";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_PWR_GLITCH: return "power glitch";
    case ESP_RST_CPU_LOCKUP: return "CPU lock-up (the firmware crashed)";
    default: return "unknown";
    }
}

/* ag_Config.script_mark: a script starts (code != NULL) or ends (code == NULL) */
void store_mark_script(void *ud, const char *code, size_t len, const char *chunkname)
{
    size_t kept = len < RUN_TEXT ? len : RUN_TEXT;
    (void)ud;
    s_run.magic = 0;
    if (!code)
        return;
    memcpy(s_run.text, code, kept);
    snprintf(s_run.name, sizeof s_run.name, "%s", chunkname ? chunkname : "?");
    s_run.len = (uint32_t)len;
    s_run.magic = RUN_MAGIC;
}

/* Returns a text for the model about the last reset (from malloc; the caller frees it), or NULL if there is nothing to tell */
char *store_boot_note(void)
{
    size_t cap = s_last_kept + 1280, n = 0;
    char *b;
    if (!s_last_text && !s_safe)
        return NULL;
    b = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b)
        return NULL;
    b[0] = 0;
    if (s_last_text) {
        n += (size_t)snprintf(b + n, cap - n,
                              "The board reset while a script was running, and that ended the conversation before this one. "
                              "Reset reason: %s. Chunk name of the script: \"%s\" (\"run\" is a script that you sent, "
                              "\"console\" is one that the person sent with /run, \"boot/...\" is a boot script, \"task\" is a "
                              "background task and the text is only its name). "
                              "The script had %u bytes; here are the first %u:\n----\n",
                              reset_name(s_reason), s_last_name, (unsigned)s_last_len, (unsigned)s_last_kept);
        memcpy(b + n, s_last_text, s_last_kept);
        n += s_last_kept;
        n += (size_t)snprintf(b + n, cap - n, "\n----");
    }
    if (s_safe)
        snprintf(b + n, cap - n, "%sSafe mode is on at this start: the boot scripts did not run, because %s. The files are still there. "
                                 "The next reset tries the boot scripts again.", n ? "\n" : "", s_safe_why);
    return b;
}

void store_init(void)
{
    esp_timer_create_args_t ta = {.callback = stable, .name = "stable"};
    esp_timer_handle_t t;
    esp_reset_reason_t r = s_reason;
    bool crash = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT || r == ESP_RST_BROWNOUT ||
                 r == ESP_RST_CPU_LOCKUP;

    if (s_rec.magic != REC_MAGIC) {     /* first start after power-on: RTC memory has no record */
        s_rec.magic = REC_MAGIC;
        s_rec.stage = ST_IDLE;
        s_rec.crashes = 0;
    }
    if (s_rec.stage == ST_LOADING) {
        s_safe = true;
        s_safe_why = "the last start stopped while the boot scripts ran";
    } else if (crash) {
        if (++s_rec.crashes >= CRASH_LIMIT) {
            s_safe = true;
            s_safe_why = "the firmware crashed 3 times in a row";
        }
    } else {
        s_rec.crashes = 0;
    }
    s_rec.stage = ST_IDLE;
    if (s_safe)
        s_rec.crashes = 0;      /* the next reset tries the boot scripts again */

    /* A script record that is still there: the board reset while that script ran. Keep a copy for the note to the model. */
    if (s_run.magic == RUN_MAGIC) {
        s_last_len = s_run.len;
        s_last_kept = s_last_len < RUN_TEXT ? s_last_len : RUN_TEXT;
        s_last_text = heap_caps_malloc(s_last_kept + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_last_text) {
            memcpy(s_last_text, s_run.text, s_last_kept);
            s_last_text[s_last_kept] = 0;
            s_run.name[RUN_NAME - 1] = 0;
            strcpy(s_last_name, s_run.name);
            board_log("the last reset (%s) came while a script ran (\"%s\", %u bytes); the model will be told", reset_name(r),
                      s_last_name, (unsigned)s_last_len);
        }
    }
    if (s_run.magic == RUN_MAGIC && !s_safe && strncmp(s_run.name, "task", RUN_NAME) == 0) {
        /* a background task ran at the reset. A boot script has probably started it, so it would run again now. */
        s_safe = true;
        s_safe_why = "the last reset came while a background task ran";
    }
    s_run.magic = 0;
    if (esp_timer_create(&ta, &t) == ESP_OK)
        esp_timer_start_once(t, STABLE_US);

    if (!fs_mount(false) && blank()) {
        /* a new board, or a flash that was erased: there is nothing to lose */
        if (fs_mount(true))
            board_log("the file partition was empty: made a new file system");
    }
}

/* ---- Script functions ---- */

static int by_name(const void *a, const void *b)
{
    return strcmp(a, b);
}

static void cleanup(sal_State *S)
{
    if (s_dir) {
        closedir(s_dir);
        s_dir = NULL;
    }
    if (!s_mounted)
        sal_error(S, "the file system is not available");
}

/* Argument `arg` is a file name. Writes the full path to buf (PATH_CAP bytes). */
static const char *full_path(sal_State *S, int arg, char *buf)
{
    size_t n, i;
    const char *name = sal_checklstring(S, arg, &n);
    if (n == 0 || n > NAME_MAX_LEN)
        sal_error(S, "a file name has 1 to %d characters", NAME_MAX_LEN);
    if (name[0] == '/')
        sal_error(S, "a file name does not start with '/'");
    for (i = 0; i < n; i++)
        if (name[i] <= ' ' || name[i] >= 127 || name[i] == TMP_MARK || name[i] == '\\')
            sal_error(S, "a file name can contain only visible ASCII characters, and not '~' or '\\'");
    snprintf(buf, PATH_CAP, MOUNT "/%.*s", NAME_MAX_LEN, name);
    return buf;
}

/* Reads a part of a file into a board_tmp buffer. Returns NULL and sets *err on failure. */
static char *read_part(const char *path, int64_t offset, int64_t want, size_t *got, const char **err)
{
    struct stat st;
    FILE *f;
    char *buf;
    if (stat(path, &st) != 0) {
        *err = "no such file";
        return NULL;
    }
    if (offset < 0 || offset > st.st_size)
        offset = st.st_size;
    if (want < 0 || want > st.st_size - offset)
        want = st.st_size - offset;
    if (want > READ_MAX) {
        *err = "too large for one read: give an offset and a length of at most 524288 bytes";
        return NULL;
    }
    buf = board_tmp((size_t)want + 1);
    f = buf ? fopen(path, "rb") : NULL;
    if (!f) {
        *err = buf ? "cannot open the file" : "not enough memory";
        return NULL;
    }
    if (offset)
        fseek(f, (long)offset, SEEK_SET);
    *got = fread(buf, 1, (size_t)want, f);
    fclose(f);
    return buf;
}

/* fs.read(name [, offset [, length]]) */
static int f_read(sal_State *S, int nargs)
{
    char path[PATH_CAP];
    const char *err = NULL;
    size_t got = 0;
    char *buf;
    cleanup(S);
    full_path(S, 1, path);
    buf = read_part(path, sal_optinteger(S, nargs, 2, 0), sal_optinteger(S, nargs, 3, -1), &got, &err);
    if (!buf)
        return board_fail(S, "%s", err);
    sal_pushlstring(S, buf, got);
    return 1;
}

static int write_file(sal_State *S, bool append)
{
    char path[PATH_CAP], tmp[PATH_CAP + 2];
    size_t len;
    const char *data;
    FILE *f;
    bool ok;
    cleanup(S);
    full_path(S, 1, path);
    data = sal_checklstring(S, 2, &len);
    snprintf(tmp, sizeof tmp, "%s%c", path, TMP_MARK);
    f = fopen(append ? path : tmp, append ? "ab" : "wb");
    if (!f)
        return board_fail(S, "cannot open the file for writing: %s", strerror(errno));
    ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (ok && !append) {
        struct stat st;
        unlink(path);
        ok = rename(tmp, path) == 0;
        /* The old file is gone and the new one did not get its name: the copy with the mark is the only one.
         * Keep it; the next start gives it its name (see recover). */
        if (!ok && stat(path, &st) != 0)
            return board_fail(S, "the write is not complete: the new content gets its name at the next start (/reboot)");
    }
    if (!ok) {
        if (!append)
            unlink(tmp);
        return board_fail(S, "the write failed (is the file system full?)");
    }
    sal_pushinteger(S, (int64_t)len);
    return 1;
}

static int f_write(sal_State *S, int nargs)
{
    (void)nargs;
    return write_file(S, false);
}

static int f_append(sal_State *S, int nargs)
{
    (void)nargs;
    return write_file(S, true);
}

/* fs.list([prefix]) -> list of names, sorted */
static int f_list(sal_State *S, int nargs)
{
    size_t plen = 0;
    const char *prefix = nargs >= 1 ? sal_checklstring(S, 1, &plen) : "";
    char (*names)[NAME_MAX_LEN + 1];
    struct dirent *e;
    int n = 0, i;
    cleanup(S);
    names = board_tmp(LIST_MAX * sizeof names[0]);
    if (!names)
        return board_fail(S, "not enough memory");
    s_dir = opendir(MOUNT);
    if (!s_dir)
        return board_fail(S, "cannot read the file list");
    while (n < LIST_MAX && (e = readdir(s_dir)) != NULL) {
        const char *name = e->d_name[0] == '/' ? e->d_name + 1 : e->d_name;
        size_t len = strlen(name);
        if (len == 0 || len > NAME_MAX_LEN || name[len - 1] == TMP_MARK || strncmp(name, prefix, plen) != 0)
            continue;
        memcpy(names[n++], name, len + 1);
    }
    closedir(s_dir);        /* before the pushes below: they can leave with an error */
    s_dir = NULL;
    qsort(names, (size_t)n, sizeof names[0], by_name);
    sal_newtable(S);
    for (i = 0; i < n; i++) {
        sal_pushstring(S, names[i]);
        sal_seti(S, -2, i + 1);
    }
    return 1;
}

static int f_remove(sal_State *S, int nargs)
{
    char path[PATH_CAP];
    (void)nargs;
    cleanup(S);
    sal_pushboolean(S, unlink(full_path(S, 1, path)) == 0);
    return 1;
}

static int f_rename(sal_State *S, int nargs)
{
    char from[PATH_CAP], to[PATH_CAP];
    struct stat st;
    (void)nargs;
    cleanup(S);
    full_path(S, 1, from);
    full_path(S, 2, to);
    if (stat(from, &st) != 0)
        return board_fail(S, "no such file");
    if (strcmp(from, to) != 0) {
        unlink(to);
        if (rename(from, to) != 0)
            return board_fail(S, "the rename failed");
    }
    sal_pushboolean(S, 1);
    return 1;
}

static int f_size(sal_State *S, int nargs)
{
    char path[PATH_CAP];
    struct stat st;
    (void)nargs;
    cleanup(S);
    if (stat(full_path(S, 1, path), &st) != 0)
        sal_pushnil(S);
    else
        sal_pushinteger(S, (int64_t)st.st_size);
    return 1;
}

static int f_info(sal_State *S, int nargs)
{
    size_t total, used;
    (void)nargs;
    cleanup(S);
    store_usage(&total, &used);
    sal_newtable(S);
    sal_pushinteger(S, (int64_t)total);
    sal_setfield(S, -2, "total");
    sal_pushinteger(S, (int64_t)used);
    sal_setfield(S, -2, "used");
    return 1;
}

/* dofile(name): compiles and runs a file; returns what the file returns */
static int f_dofile(sal_State *S, int nargs)
{
    char path[PATH_CAP];
    const char *err = NULL, *name;
    size_t got = 0;
    char *buf;
    cleanup(S);
    name = sal_checklstring(S, 1, NULL);
    full_path(S, 1, path);
    buf = read_part(path, 0, -1, &got, &err);
    if (!buf)
        sal_error(S, "dofile '%s': %s", name, err);
    if (sal_load(S, buf, got, name) != SAL_OK)
        sal_error(S, "%s", sal_tolstring(S, -1, NULL));
    sal_call(S, 0, SAL_MULTRET);
    return sal_gettop(S) - nargs;
}

static const sal_Reg fs_funcs[] = {
    {"read", f_read}, {"write", f_write}, {"append", f_append}, {"list", f_list}, {"remove", f_remove},
    {"rename", f_rename}, {"size", f_size}, {"info", f_info}, {NULL, NULL}};
static const sal_Reg base_funcs[] = {{"dofile", f_dofile}, {NULL, NULL}};

void store_setup_script(ag_Agent *A, sal_State *S)
{
    sal_register(S, "fs", fs_funcs);
    sal_register(S, NULL, base_funcs);
    ag_adddoc(A, "fs.read", "(name [, offset [, length]])", "Returns the contents of a file in flash as a string, or nil and a message. At most 524288 bytes in one call.");
    ag_adddoc(A, "fs.write", "(name, data)", "Creates or replaces a file. Safe against a power loss. Returns the number of bytes, or nil and a message. Names have no leading '/', at most 56 characters; '/' in a name is permitted, for example \"lib/bme280.lua\".");
    ag_adddoc(A, "fs.append", "(name, data)", "Adds data to the end of a file. Returns the number of bytes, or nil and a message.");
    ag_adddoc(A, "fs.list", "([prefix])", "Returns a list of the file names that start with prefix (all names without it), sorted, at most 400. A name can contain '/'. fs.size gives the size of a file.");
    ag_adddoc(A, "fs.remove", "(name)", "Deletes a file. Returns true if the file existed.");
    ag_adddoc(A, "fs.rename", "(old, new)", "Renames a file and replaces new if it exists. Returns true, or nil and a message.");
    ag_adddoc(A, "fs.size", "(name)", "Returns the size in bytes, or nil if there is no such file.");
    ag_adddoc(A, "fs.info", "()", "Returns a table: total, used (bytes of the file system).");
    ag_adddoc(A, "dofile", "(name)", "Runs a file from flash as a script and returns its results. Files named \"boot/<something>.lua\" run automatically at every start, in name order, each with a limit of 5 seconds.");
}

/* ---- Memory of the model ---- */

static const char MEMORY_TEXT[] =
    "Memory. This conversation exists only in the RAM of the board. A reset ends it without warning, and a reset can "
    "come at any moment: a script that crashes the firmware, a loss of power, or the person. The person can also "
    "clear the conversation with /reset. So there is no end of a session at which you could save things: write "
    "down what you want to know later at the moment when you learn it.\n"
    "Your memory is a set of files in flash that you keep with the fs functions. memory/index.md is the index, with "
    "one line for each entry: a short fact, or the name of a file memory/<name>.md and what is in it. The harness "
    "copies the index into this prompt when a conversation starts, and at most the first 2048 bytes of it, so keep "
    "the lines short and put the details into the other files. What you write during this conversation does not "
    "change the copy below; it appears in the next conversation. /reset does not touch these files. Only the "
    "command /wipe of the person deletes them.\n"
    "Worth an entry: facts about the hardware that you measured or that the person told you (what is connected to "
    "which pin, addresses, things that behave in an unexpected way); drivers and tools that you stored in flash, "
    "with the file name and how to call them; how the person wants things done; mistakes that cost time, and how "
    "to avoid them. Not worth an entry: credentials (never), values that are true only now (the IP address, the "
    "free memory), and the course of the conversation. An entry can be out of date. When it is cheap to check an "
    "entry against the hardware, do it, and correct or delete an entry that is wrong.\n\n";

/* Copies the first `limit` bytes of a file to buf + n and returns the new n. A file that is longer is cut after its
 * last complete line, and a [harness] line tells the model. */
static size_t show_file(char *buf, size_t cap, size_t n, FILE *f, size_t size, size_t limit, const char *what)
{
    size_t got = fread(buf + n, 1, limit, f);
    if (size > got) {
        size_t k = got;
        while (k > 0 && buf[n + k - 1] != '\n')
            k--;
        if (k > 0)
            got = k;
        n += got;
        n += (size_t)snprintf(buf + n, cap - n, "%s[harness] %s has %u bytes. Only the first %u are shown here. Make it shorter.",
                              got && buf[n - 1] == '\n' ? "" : "\n", what, (unsigned)size, (unsigned)got);
    } else {
        n += got;
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
            n--;
        if (got == 0)
            n += (size_t)snprintf(buf + n, cap - n, "(the file is empty)");
    }
    return n;
}

static const char BOARD_TEXT[] =
    "\n\nBoard profile. The file " BOARD_FILE " in flash has the facts about this board that its owner gives: which "
    "device is on which pin, and what must not be done. Where it disagrees with the description of the board above "
    "or with your memory, the file is correct. It is the file of the owner: change it only when the person tells "
    "you to. /wipe does not delete it. ";

/* ag_Config.session_text: the rules of the memory, the index as it is now, and the board profile of the owner */
size_t store_session_text(void *ud, char *buf, size_t cap)
{
    size_t n = 0;
    struct stat st;
    FILE *f;
    (void)ud;
    if (cap < sizeof MEMORY_TEXT + INDEX_SHOW + sizeof BOARD_TEXT + BOARD_SHOW + 800)
        return 0;
    if (!s_mounted)
        return (size_t)snprintf(buf, cap, "The file system is not available at this start. Thus nothing can be stored in flash, "
                                          "and there is no memory of earlier conversations.");
    memcpy(buf, MEMORY_TEXT, sizeof MEMORY_TEXT - 1);
    n = sizeof MEMORY_TEXT - 1;
    f = stat(MOUNT "/" MEMORY_INDEX, &st) == 0 ? fopen(MOUNT "/" MEMORY_INDEX, "rb") : NULL;
    if (!f) {
        n += (size_t)snprintf(buf + n, cap - n, "memory/index.md does not exist: nothing is recorded yet.");
    } else {
        n += (size_t)snprintf(buf + n, cap - n, "memory/index.md at the start of this conversation:\n");
        n = show_file(buf, cap, n, f, (size_t)st.st_size, INDEX_SHOW, "The index");
        fclose(f);
    }
    memcpy(buf + n, BOARD_TEXT, sizeof BOARD_TEXT - 1);
    n += sizeof BOARD_TEXT - 1;
    f = stat(MOUNT "/" BOARD_FILE, &st) == 0 ? fopen(MOUNT "/" BOARD_FILE, "rb") : NULL;
    if (!f) {
        n += (size_t)snprintf(buf + n, cap - n, BOARD_FILE " does not exist.");
    } else {
        n += (size_t)snprintf(buf + n, cap - n, BOARD_FILE " at the start of this conversation:\n");
        n = show_file(buf, cap, n, f, (size_t)st.st_size, BOARD_SHOW, BOARD_FILE);
        fclose(f);
    }
    return n;
}

/* Deletes all memory files. Returns how many files there were, or -1 if the file system is not available. */
int store_wipe_memory(void)
{
    int count = 0;
    if (!s_mounted)
        return -1;
    for (;;) {
        char path[PATH_CAP + 2] = "";
        struct dirent *e;
        DIR *d = opendir(MOUNT);
        if (!d)
            return count;
        while (!path[0] && (e = readdir(d)) != NULL) {
            const char *name = e->d_name[0] == '/' ? e->d_name + 1 : e->d_name;
            if (strncmp(name, MEMORY_PREFIX, sizeof MEMORY_PREFIX - 1) == 0 && strlen(name) <= NAME_MAX_LEN + 1)
                snprintf(path, sizeof path, MOUNT "/%.*s", NAME_MAX_LEN + 1, name);
        }
        closedir(d);        /* change the directory only after it is closed */
        if (!path[0] || unlink(path) != 0)
            return count;
        count++;
    }
}

/* ---- Boot scripts ---- */

void store_run_boot(ag_Agent *A)
{
    static char names[BOOT_MAX][NAME_MAX_LEN + 1];
    struct dirent *e;
    DIR *d;
    int n = 0, i;

    if (!s_mounted)
        return;
    d = opendir(MOUNT);
    if (!d)
        return;
    while (n < BOOT_MAX && (e = readdir(d)) != NULL) {
        const char *name = e->d_name[0] == '/' ? e->d_name + 1 : e->d_name;
        size_t len = strlen(name);
        if (len <= sizeof BOOT_PREFIX - 1 + 4 || len > NAME_MAX_LEN || strncmp(name, BOOT_PREFIX, sizeof BOOT_PREFIX - 1) != 0 ||
            strcmp(name + len - 4, ".lua") != 0)
            continue;
        strcpy(names[n++], name);
    }
    closedir(d);
    if (n == 0)
        return;
    if (s_safe) {
        board_log("safe mode: %d boot script(s) did not run", n);
        return;
    }
    qsort(names, (size_t)n, sizeof names[0], by_name);

    s_rec.stage = ST_LOADING;       /* if the board resets before ST_IDLE, the next start is in safe mode */
    for (i = 0; i < n; i++) {
        char path[PATH_CAP], out[200];
        const char *err = NULL;
        size_t got = 0, k;
        char *buf;
        snprintf(path, sizeof path, MOUNT "/%.*s", NAME_MAX_LEN, names[i]);
        buf = read_part(path, 0, -1, &got, &err);
        if (!buf) {
            board_log("boot %s: %s", names[i], err);
            continue;
        }
        if (ag_script_exec(A, buf, got, names[i], BOOT_TIMEOUT_MS, out, sizeof out) == 0) {
            board_log("boot %s: ok", names[i]);
            continue;
        }
        for (k = 0; out[k]; k++)
            if (out[k] == '\n' || out[k] == '\r')
                out[k] = ' ';
        board_log("boot %s: %s", names[i], out);
    }
    s_rec.stage = ST_IDLE;
}
