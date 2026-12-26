/* The credentials in flash: an option that is off until the owner sends /save.
 *
 * Without /save, the firmware keeps the Wi-Fi credentials and the keys in RAM only, and a computer must send them
 * after each start. A board that works alone (push to talk, no computer) cannot do that. /save writes them to flash,
 * and the firmware reads them at each start. The price: a person who has the board can read them from the flash
 * (esptool is sufficient; they are not encrypted, see below). The README tells the owner to use keys with a limit.
 *
 * Where: the partition "creds", which holds nothing else. It is an NVS partition without encryption.
 *   - /unsave, and each /save before it writes, erases the full partition. A deleted NVS entry stays in the flash
 *     until its page is erased, so a delete of the entries only would leave the keys there.
 *   - No encryption: NVS encryption needs a key in eFuse (permanent), and it protects only against a copy of the
 *     flash. A person with the board can load a different firmware, which reads the data through the same key.
 *   - A script cannot read the partition: SPI1, the cache and the MMU are read-only for scripts (periph.c).
 *
 * What is written again and again: only "used", the money that the board spent since /save, in steps of one cent
 * (main.c). NVS adds each new value as one entry of 32 bytes and erases a page only when its 126 entries are used.
 * The partition has 6 pages, so one page is erased one time for about 600 new values: 100,000 erase cycles are
 * about 60 million cents. Do not replace this with code that erases a sector for each new value. */
#include <string.h>
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "board.h"

#define PART "creds"
#define SPACE "lain"
#define MAGIC 0x3156534cu       /* "LSV1" */

static const esp_partition_t *s_part;
static bool s_open;             /* the NVS library has the partition */
static bool s_present;          /* the partition holds credentials */

static bool open_part(void)
{
    if (!s_part)
        s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, PART);
    if (!s_part)
        return false;
    if (!s_open) {
        esp_err_t e = nvs_flash_init_partition(PART);
        if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {    /* not a good NVS partition: start again */
            esp_partition_erase_range(s_part, 0, s_part->size);
            e = nvs_flash_init_partition(PART);
        }
        s_open = e == ESP_OK;
    }
    return s_open;
}

bool save_available(void)
{
    if (!s_part)
        s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, PART);
    return s_part != NULL;
}

bool save_present(void)
{
    return s_present;
}

/* Reads the credentials. false = there are none (d is then all zero). Call it one time at the start. */
bool save_read(save_Data *d)
{
    nvs_handle_t h;
    size_t n = sizeof *d;
    bool ok = false;
    memset(d, 0, sizeof *d);
    if (!open_part() || nvs_open_from_partition(PART, SPACE, NVS_READONLY, &h) != ESP_OK)
        return false;
    if (nvs_get_blob(h, "cred", d, &n) == ESP_OK && n == sizeof *d && d->magic == MAGIC) {
        if (nvs_get_i64(h, "used", &d->used_nusd) != ESP_OK)
            d->used_nusd = d->amount_nusd;      /* the record of the money is lost: permit no more */
        /* The texts come from flash: make sure that each one ends. */
        d->ssid[sizeof d->ssid - 1] = d->identity[sizeof d->identity - 1] = d->password[sizeof d->password - 1] = 0;
        d->key[sizeof d->key - 1] = d->skey[sizeof d->skey - 1] = d->model[sizeof d->model - 1] = d->effort[sizeof d->effort - 1] = 0;
        ok = true;
    } else {
        memset(d, 0, sizeof *d);
    }
    nvs_close(h);
    s_present = ok;
    return ok;
}

/* Erases the full partition. Returns NULL, or the reason why not. */
const char *save_erase(void)
{
    if (!save_available())
        return "this board has the partition table of an older firmware, without the partition for /save";
    if (s_open) {
        nvs_flash_deinit_partition(PART);
        s_open = false;
    }
    s_present = false;
    if (esp_partition_erase_range(s_part, 0, s_part->size) != ESP_OK)
        return "the flash did not erase";
    return NULL;
}

/* Writes the credentials with used = 0, after it erased what was there. Returns NULL, or the reason why not. */
const char *save_write(save_Data *d)
{
    nvs_handle_t h;
    const char *why = save_erase();
    bool ok;
    if (why)
        return why;
    if (!open_part() || nvs_open_from_partition(PART, SPACE, NVS_READWRITE, &h) != ESP_OK)
        return "the partition for /save does not open";
    d->magic = MAGIC;
    d->used_nusd = 0;
    ok = nvs_set_i64(h, "used", 0) == ESP_OK && nvs_set_blob(h, "cred", d, sizeof *d) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (!ok) {
        save_erase();           /* no half record with keys in it */
        return "the write to flash failed";
    }
    s_present = true;
    return NULL;
}

/* The money that the board spent since /save. The caller writes a new value only when it is one cent more. */
bool save_set_used(int64_t nusd)
{
    nvs_handle_t h;
    bool ok;
    if (!s_present || !open_part() || nvs_open_from_partition(PART, SPACE, NVS_READWRITE, &h) != ESP_OK)
        return false;
    ok = nvs_set_i64(h, "used", nusd) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}
