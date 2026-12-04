// Chip lock state and the read-only NVS probe. Pure logic: no ESP-IDF
// dependencies, unit tested on the host (test/bitair_host).
#include <string.h>

#include "bitair_lock_logic.h"

uint32_t bitair_crc32_le(uint32_t crc, const uint8_t *buf, size_t len)
{
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// IDF nvs_page.hpp
#define PAGE_ACTIVE   0xFFFFFFFEu
#define PAGE_FULL     0xFFFFFFFCu
#define PAGE_FREEING  0xFFFFFFF8u
#define ENTRY_WRITTEN 2u

static bool header_ok(const uint8_t *page)
{
    // crc32 of mSeqNumber..mReserved (bytes 4-27), stored at byte 28
    return bitair_crc32_le(0xFFFFFFFFu, page + 4, 24) == rd32(page + 28);
}

static unsigned entry_state(const uint8_t *page, int i)
{
    uint32_t word = rd32(page + BITAIR_NVS_ENTRY_TABLE_OFFSET + (i / 16) * 4);
    return (word >> ((i % 16) * 2)) & 3u;
}

static bool item_ok(const uint8_t *e)
{
    // Item: nsIndex, datatype, span, chunkIndex, crc32, key[16], data[8].
    // The crc covers everything but the crc field itself.
    uint32_t c = bitair_crc32_le(0xFFFFFFFFu, e, 4);
    c = bitair_crc32_le(c, e + 8, 16);
    c = bitair_crc32_le(c, e + 24, 8);
    return c == rd32(e + 4);
}

void bitair_nvs_probe_begin(bitair_nvs_probe_t *p)
{
    memset(p, 0, sizeof(*p));
    p->verdict = BITAIR_NVS_EMPTY;
}

void bitair_nvs_probe_page(bitair_nvs_probe_t *p, const uint8_t *page)
{
    p->pages++;
    uint32_t st = rd32(page);
    if (st != PAGE_ACTIVE && st != PAGE_FULL && st != PAGE_FREEING) return;
    if (!header_ok(page)) return;
    p->pages_used++;
    for (int i = 0; i < BITAIR_NVS_ENTRY_COUNT; i++) {
        if (entry_state(page, i) != ENTRY_WRITTEN) continue;
        const uint8_t *e = page + BITAIR_NVS_ENTRIES_OFFSET + i * BITAIR_NVS_ENTRY_SIZE;
        p->entries_written++;
        if (item_ok(e)) {
            p->entries_good++;
            int span = e[2];
            // Variable-length data follows in span - 1 raw entries.
            if (span > 1 && i + span <= BITAIR_NVS_ENTRY_COUNT) i += span - 1;
        } else {
            p->entries_bad++;
        }
    }
}

bitair_nvs_verdict_t bitair_nvs_probe_end(bitair_nvs_probe_t *p)
{
    if (p->entries_written == 0) {
        p->verdict = BITAIR_NVS_EMPTY;
    } else if (p->entries_good == 0 || p->entries_bad > p->entries_good) {
        // A random 32-byte entry matches its CRC with odds of 1 in 2^32, so an
        // encrypted partition shows (almost) no good entries at all.
        p->verdict = BITAIR_NVS_UNREADABLE;
    } else {
        p->verdict = BITAIR_NVS_PLAIN;
    }
    return p->verdict;
}

bitair_nvs_verdict_t bitair_nvs_probe(const uint8_t *part, size_t len, bitair_nvs_probe_t *out)
{
    bitair_nvs_probe_t p;
    bitair_nvs_probe_begin(&p);
    for (size_t off = 0; part != NULL && off + BITAIR_NVS_PAGE_SIZE <= len; off += BITAIR_NVS_PAGE_SIZE) {
        bitair_nvs_probe_page(&p, part + off);
    }
    bitair_nvs_verdict_t v = bitair_nvs_probe_end(&p);
    if (out) *out = p;
    return v;
}

const char *bitair_nvs_verdict_name(bitair_nvs_verdict_t v)
{
    switch (v) {
        case BITAIR_NVS_EMPTY:      return "empty";
        case BITAIR_NVS_PLAIN:      return "plain";
        case BITAIR_NVS_UNREADABLE: return "encrypted";
    }
    return "unknown";
}

void bitair_lock_eval(const bitair_lock_in_t *in, bitair_lock_t *out)
{
    bitair_lock_t l = {.state = BITAIR_LOCK_UNLOCKED, .reason = "none"};
    bool chip_locked = in->secure_boot || in->flash_encryption || in->nvs_key;
    if (chip_locked) {
        l.state = BITAIR_LOCK_LOCKED;
        l.block_mining = true;
        l.reason = in->secure_boot ? "secure-boot" : in->flash_encryption ? "flash-encryption" : "nvs-key";
        // Unsigned images do not boot behind Secure Boot.
        l.block_ota = in->secure_boot;
        if (in->nvs == BITAIR_NVS_UNREADABLE) {
            // Opening it as plain NVS would erase the encrypted entries.
            l.state = BITAIR_LOCK_NVS_ENCRYPTED;
            l.block_nvs = true;
            l.reason = "nvs-encrypted";
        }
    }
    // Unreadable NVS on an unlocked chip is plain corruption: upstream
    // behaviour (NVS repairs itself) is kept.
    *out = l;
}

const char *bitair_lock_state_name(bitair_lock_state_t s)
{
    switch (s) {
        case BITAIR_LOCK_UNLOCKED:      return "unlocked";
        case BITAIR_LOCK_LOCKED:        return "locked";
        case BITAIR_LOCK_NVS_ENCRYPTED: return "nvs-encrypted";
    }
    return "unknown";
}

const char *bitair_lock_message(const bitair_lock_t *l)
{
    switch (l->state) {
        case BITAIR_LOCK_UNLOCKED:
            return "Chip unlocked: Secure Boot and Flash Encryption are off.";
        case BITAIR_LOCK_NVS_ENCRYPTED:
            return "This unit's settings storage is encrypted by Heatbit firmware. AxeAir left it untouched and will "
                   "not start. Reinstall the Heatbit firmware.";
        case BITAIR_LOCK_LOCKED:
            break;
    }
    if (strcmp(l->reason, "secure-boot") == 0) {
        return "Secure Boot is on in this chip's eFuses. AxeAir doesn't support locked units, so mining and the "
               "Heatbit app link are off.";
    }
    if (strcmp(l->reason, "flash-encryption") == 0) {
        return "Flash Encryption is on in this chip's eFuses. AxeAir doesn't support locked units, so mining and the "
               "Heatbit app link are off.";
    }
    return "An NVS encryption key is burned into this chip's eFuses. AxeAir doesn't support locked units, so mining "
           "and the Heatbit app link are off.";
}
