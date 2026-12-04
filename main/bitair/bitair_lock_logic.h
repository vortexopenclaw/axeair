#ifndef BITAIR_LOCK_LOGIC_H_
#define BITAIR_LOCK_LOGIC_H_

// Chip lock state for the Bitair (pure logic, host tested).
//
// Heatbit's production configuration can enable Secure Boot and Flash
// Encryption, and its application encrypts NVS with a key derived from an
// eFuse HMAC key that it burns on first boot. eFuses cannot be reset.
//
// The firmware must never run the plain NVS code on an encrypted NVS
// partition: IDF's page loader erases every entry whose CRC does not match,
// which would wipe the device identity (UUID, worker ID, certificate) for
// good. bitair_nvs_probe() reads the raw partition without writing anything
// and tells plain NVS apart from entries that only look like noise.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BITAIR_NVS_PAGE_SIZE      4096
#define BITAIR_NVS_ENTRY_SIZE     32
#define BITAIR_NVS_ENTRY_COUNT    126
#define BITAIR_NVS_ENTRY_TABLE_OFFSET 32
#define BITAIR_NVS_ENTRIES_OFFSET 64

// Same convention as esp_rom_crc32_le() (crc is inverted on entry and exit).
uint32_t bitair_crc32_le(uint32_t crc, const uint8_t *buf, size_t len);

typedef enum {
    BITAIR_NVS_EMPTY = 0,     // no written entries (blank or freshly erased)
    BITAIR_NVS_PLAIN,         // entries readable as plain NVS
    BITAIR_NVS_UNREADABLE,    // written entries fail their CRC: encrypted (or badly corrupt)
} bitair_nvs_verdict_t;

typedef struct {
    int pages;                // pages looked at
    int pages_used;           // ACTIVE, FULL or FREEING with a valid header
    int entries_written;      // first entries of written items checked
    int entries_good;         // item CRC matches
    int entries_bad;          // item CRC mismatch
    bitair_nvs_verdict_t verdict;
} bitair_nvs_probe_t;

// part: the raw NVS partition (len a multiple of BITAIR_NVS_PAGE_SIZE).
bitair_nvs_verdict_t bitair_nvs_probe(const uint8_t *part, size_t len, bitair_nvs_probe_t *out);
// Probes one page at a time (for reading the partition in page-sized chunks).
void bitair_nvs_probe_begin(bitair_nvs_probe_t *p);
void bitair_nvs_probe_page(bitair_nvs_probe_t *p, const uint8_t *page);
bitair_nvs_verdict_t bitair_nvs_probe_end(bitair_nvs_probe_t *p);

const char *bitair_nvs_verdict_name(bitair_nvs_verdict_t v);

typedef struct {
    bool secure_boot;         // esp_secure_boot_enabled()
    bool flash_encryption;    // esp_flash_encryption_enabled()
    bool nvs_key;             // an eFuse key block has the HMAC_UP purpose (NVS encryption key)
    int nvs_key_block;        // key block index (0-5) or -1
    bitair_nvs_verdict_t nvs; // raw NVS probe
} bitair_lock_in_t;

typedef enum {
    BITAIR_LOCK_UNLOCKED = 0,
    BITAIR_LOCK_LOCKED,       // locked: Bitair mining and the app link stay off
    BITAIR_LOCK_NVS_ENCRYPTED,// NVS is encrypted: do not even open NVS
} bitair_lock_state_t;

typedef struct {
    bitair_lock_state_t state;
    bool block_mining;        // do not start the ASIC or the Heatbit app link
    bool block_nvs;           // do not run nvs_flash_init() on the default partition
    bool block_ota;           // web updates would install unsigned images
    const char *reason;       // short machine-readable reason
} bitair_lock_t;

void bitair_lock_eval(const bitair_lock_in_t *in, bitair_lock_t *out);
const char *bitair_lock_state_name(bitair_lock_state_t s);
// One-line explanation for logs and the dashboard.
const char *bitair_lock_message(const bitair_lock_t *l);

#endif /* BITAIR_LOCK_LOGIC_H_ */
