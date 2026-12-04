// Host-side unit tests for the chip lock check (main/bitair/bitair_lock_logic.c):
// the read-only NVS probe and the lock decision.
// Build & run: test/bitair_host/run.sh
#include <stdio.h>
#include <string.h>
#include "bitair_lock_logic.h"

static int failures = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define PAGES 6
static uint8_t part[PAGES * BITAIR_NVS_PAGE_SIZE];

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void set_entry_state(uint8_t *page, int i, unsigned st)
{
    uint8_t *w = page + BITAIR_NVS_ENTRY_TABLE_OFFSET + (i / 16) * 4;
    uint32_t v = (uint32_t)w[0] | ((uint32_t)w[1] << 8) | ((uint32_t)w[2] << 16) | ((uint32_t)w[3] << 24);
    int sh = (i % 16) * 2;
    v = (v & ~(3u << sh)) | ((st & 3u) << sh);
    wr32(w, v);
}

static void page_init(uint8_t *page, uint32_t state, uint32_t seq)
{
    memset(page, 0xFF, BITAIR_NVS_PAGE_SIZE);
    wr32(page, state);
    wr32(page + 4, seq);
    page[8] = 0xFE;   // NVS version 2
    wr32(page + 28, bitair_crc32_le(0xFFFFFFFFu, page + 4, 24));
}

// Writes a plain item (span 1, or a string header with span - 1 data entries).
static int put_item(uint8_t *page, int i, uint8_t ns, uint8_t type, uint8_t span, const char *key)
{
    uint8_t *e = page + BITAIR_NVS_ENTRIES_OFFSET + i * BITAIR_NVS_ENTRY_SIZE;
    memset(e, 0, BITAIR_NVS_ENTRY_SIZE);
    e[0] = ns; e[1] = type; e[2] = span; e[3] = 0xFF;
    strncpy((char *)e + 8, key, 15);
    for (int k = 0; k < 8; k++) e[24 + k] = (uint8_t)(k * 17 + i);
    uint32_t c = bitair_crc32_le(0xFFFFFFFFu, e, 4);
    c = bitair_crc32_le(c, e + 8, 16);
    c = bitair_crc32_le(c, e + 24, 8);
    wr32(e + 4, c);
    set_entry_state(page, i, 2);
    for (int s = 1; s < span; s++) {
        uint8_t *d = e + s * BITAIR_NVS_ENTRY_SIZE;
        for (int k = 0; k < BITAIR_NVS_ENTRY_SIZE; k++) d[k] = (uint8_t)('a' + (k + s) % 26);   // raw string data
        set_entry_state(page, i + s, 2);
    }
    return i + span;
}

static void build_plain(void)
{
    memset(part, 0xFF, sizeof(part));
    uint8_t *p0 = part;
    page_init(p0, 0xFFFFFFFCu, 0);   // FULL
    int i = 0;
    i = put_item(p0, i, 0, 0x01, 1, "main");          // namespace entry
    i = put_item(p0, i, 1, 0x21, 3, "wifissid");      // string, 2 data entries
    i = put_item(p0, i, 1, 0x02, 1, "asicfrequency");
    i = put_item(p0, i, 1, 0x21, 2, "stratumurl");
    // one erased entry
    set_entry_state(p0, i, 0);
    uint8_t *p1 = part + BITAIR_NVS_PAGE_SIZE;
    page_init(p1, 0xFFFFFFFEu, 1);   // ACTIVE
    put_item(p1, 0, 1, 0x02, 1, "fanspeed");
}

// Simulates NVS encryption: entries are XTS-encrypted, the page header and
// the entry state table stay plain.
static void encrypt_entries(void)
{
    uint32_t x = 0x12345678u;
    for (int p = 0; p < PAGES; p++) {
        uint8_t *page = part + p * BITAIR_NVS_PAGE_SIZE;
        for (int k = BITAIR_NVS_ENTRIES_OFFSET; k < BITAIR_NVS_PAGE_SIZE; k++) {
            x = x * 1103515245u + 12345u;
            page[k] ^= (uint8_t)(x >> 16);
        }
    }
}

static void test_crc(void)
{
    const uint8_t v[] = "123456789";
    CHECK(bitair_crc32_le(0, v, 9) == 0xCBF43926u);   // standard CRC-32 check value
    CHECK(bitair_crc32_le(0, v, 0) == 0);
    // Chaining matches one pass.
    CHECK(bitair_crc32_le(bitair_crc32_le(0, v, 4), v + 4, 5) == 0xCBF43926u);
}

static void test_probe(void)
{
    bitair_nvs_probe_t r;
    // Blank partition.
    memset(part, 0xFF, sizeof(part));
    CHECK(bitair_nvs_probe(part, sizeof(part), &r) == BITAIR_NVS_EMPTY);
    CHECK(r.pages == PAGES && r.pages_used == 0 && r.entries_written == 0);
    // Plain NVS: every item readable, string data entries skipped.
    build_plain();
    CHECK(bitair_nvs_probe(part, sizeof(part), &r) == BITAIR_NVS_PLAIN);
    CHECK(r.pages_used == 2);
    CHECK(r.entries_written == 5 && r.entries_good == 5 && r.entries_bad == 0);
    // Encrypted NVS: no entry matches its CRC.
    encrypt_entries();
    CHECK(bitair_nvs_probe(part, sizeof(part), &r) == BITAIR_NVS_UNREADABLE);
    CHECK(r.entries_good == 0 && r.entries_bad > 0);
    // Plain NVS with one corrupt entry stays plain (NVS repairs that itself).
    build_plain();
    part[BITAIR_NVS_ENTRIES_OFFSET + 10] ^= 0x01;
    CHECK(bitair_nvs_probe(part, sizeof(part), &r) == BITAIR_NVS_PLAIN);
    CHECK(r.entries_bad == 1);
    // A page with a broken header is ignored, not counted as encrypted.
    build_plain();
    part[5] ^= 0xFF;
    CHECK(bitair_nvs_probe(part, sizeof(part), &r) == BITAIR_NVS_PLAIN);
    CHECK(r.pages_used == 1 && r.entries_written == 1);
    // Uninitialized/corrupt page states are skipped.
    build_plain();
    wr32(part, 0xFFFFFFF0u);
    wr32(part + BITAIR_NVS_PAGE_SIZE, 0);
    CHECK(bitair_nvs_probe(part, sizeof(part), &r) == BITAIR_NVS_EMPTY);
    // Odd sizes and NULL are safe.
    CHECK(bitair_nvs_probe(part, 100, &r) == BITAIR_NVS_EMPTY && r.pages == 0);
    CHECK(bitair_nvs_probe(NULL, 4096, NULL) == BITAIR_NVS_EMPTY);
    // A span that runs past the page end is not followed.
    build_plain();
    uint8_t *p1 = part + BITAIR_NVS_PAGE_SIZE;
    put_item(p1, 125, 1, 0x21, 1, "last");
    p1[BITAIR_NVS_ENTRIES_OFFSET + 125 * 32 + 2] = 9;   // corrupt span, CRC now bad
    CHECK(bitair_nvs_probe(part, sizeof(part), &r) == BITAIR_NVS_PLAIN);
    CHECK(r.entries_bad == 1);
    // Paged API equals the one-shot API.
    build_plain();
    bitair_nvs_probe_t a, b;
    bitair_nvs_probe(part, sizeof(part), &a);
    bitair_nvs_probe_begin(&b);
    for (int p = 0; p < PAGES; p++) bitair_nvs_probe_page(&b, part + p * BITAIR_NVS_PAGE_SIZE);
    bitair_nvs_probe_end(&b);
    CHECK(memcmp(&a, &b, sizeof(a)) == 0);
    CHECK(strcmp(bitair_nvs_verdict_name(BITAIR_NVS_UNREADABLE), "encrypted") == 0);
    CHECK(strcmp(bitair_nvs_verdict_name(BITAIR_NVS_PLAIN), "plain") == 0);
}

static void test_eval(void)
{
    bitair_lock_t l;
    bitair_lock_in_t in = {.nvs_key_block = -1, .nvs = BITAIR_NVS_PLAIN};
    // Unlocked (this project's supported case).
    bitair_lock_eval(&in, &l);
    CHECK(l.state == BITAIR_LOCK_UNLOCKED && !l.block_mining && !l.block_nvs && !l.block_ota);
    CHECK(strcmp(l.reason, "none") == 0);
    CHECK(strstr(bitair_lock_message(&l), "unlocked") != NULL);
    // Unreadable NVS on an unlocked chip: plain corruption, upstream behaviour.
    in.nvs = BITAIR_NVS_UNREADABLE;
    bitair_lock_eval(&in, &l);
    CHECK(l.state == BITAIR_LOCK_UNLOCKED && !l.block_nvs && !l.block_mining);
    // Secure Boot: no mining, no web updates.
    in = (bitair_lock_in_t){.secure_boot = true, .nvs_key_block = -1, .nvs = BITAIR_NVS_PLAIN};
    bitair_lock_eval(&in, &l);
    CHECK(l.state == BITAIR_LOCK_LOCKED && l.block_mining && l.block_ota && !l.block_nvs);
    CHECK(strcmp(l.reason, "secure-boot") == 0);
    CHECK(strstr(bitair_lock_message(&l), "Secure Boot") != NULL);
    // Flash Encryption: no mining, web updates are encrypted by the chip and still boot.
    in = (bitair_lock_in_t){.flash_encryption = true, .nvs_key_block = -1, .nvs = BITAIR_NVS_PLAIN};
    bitair_lock_eval(&in, &l);
    CHECK(l.state == BITAIR_LOCK_LOCKED && l.block_mining && !l.block_ota && !l.block_nvs);
    CHECK(strcmp(l.reason, "flash-encryption") == 0);
    CHECK(strstr(bitair_lock_message(&l), "Flash Encryption") != NULL);
    // HMAC key burned, NVS still readable: locked, NVS may be opened.
    in = (bitair_lock_in_t){.nvs_key = true, .nvs_key_block = 3, .nvs = BITAIR_NVS_PLAIN};
    bitair_lock_eval(&in, &l);
    CHECK(l.state == BITAIR_LOCK_LOCKED && l.block_mining && !l.block_nvs);
    CHECK(strcmp(l.reason, "nvs-key") == 0);
    CHECK(strstr(bitair_lock_message(&l), "NVS encryption key") != NULL);
    // HMAC key burned and NVS encrypted (a Heatbit production update ran):
    // never open NVS, the plain NVS code would erase the identity entries.
    in.nvs = BITAIR_NVS_UNREADABLE;
    bitair_lock_eval(&in, &l);
    CHECK(l.state == BITAIR_LOCK_NVS_ENCRYPTED && l.block_nvs && l.block_mining);
    CHECK(strcmp(l.reason, "nvs-encrypted") == 0);
    CHECK(strcmp(bitair_lock_state_name(l.state), "nvs-encrypted") == 0);
    // Empty NVS on a locked chip: nothing to protect, but still no mining.
    in.nvs = BITAIR_NVS_EMPTY;
    bitair_lock_eval(&in, &l);
    CHECK(l.state == BITAIR_LOCK_LOCKED && !l.block_nvs && l.block_mining);
    // Every combination: block_nvs only with a lock and unreadable NVS;
    // block_mining exactly when any lock bit is set.
    for (int m = 0; m < 8; m++) {
        for (int v = 0; v <= BITAIR_NVS_UNREADABLE; v++) {
            in = (bitair_lock_in_t){.secure_boot = m & 1, .flash_encryption = m & 2, .nvs_key = m & 4,
                                    .nvs_key_block = -1, .nvs = (bitair_nvs_verdict_t)v};
            bitair_lock_eval(&in, &l);
            CHECK(l.block_mining == (m != 0));
            CHECK(l.block_nvs == (m != 0 && v == BITAIR_NVS_UNREADABLE));
            CHECK(l.block_ota == ((m & 1) != 0));
            CHECK(bitair_lock_message(&l) != NULL && strlen(bitair_lock_message(&l)) > 20);
        }
    }
}

int main(void)
{
    test_crc();
    test_probe();
    test_eval();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
