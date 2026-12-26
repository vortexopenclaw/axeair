#ifndef BITAIR_OTA_LOGIC_H_
#define BITAIR_OTA_LOGIC_H_

// Update policy for Bitair builds (pure logic, host tested). See docs/updates.md.
//
// Flash layout of a Bitair as shipped and after our install:
//   factory @0x10000  Heatbit stock (bitair-miner)      never written
//   ota_0   @0x710000 this firmware                      OTA target when running from ota_1
//   ota_1   @0xb10000 Heatbit stock (newer)              OTA target when running from ota_0
//   otadata @0xf10000, nvs @0x9000                        nvs is never erased
//
// OTA always writes the inactive OTA slot. It refuses when that slot holds the
// only remaining Heatbit stock copy, and needs an explicit acknowledgement
// when it replaces a stock copy while factory still holds one.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Present in every image of this firmware (it is the string the update code
// itself compares against). Name independent, so a project rename keeps
// updates working. Upstream ESP-Miner and Heatbit images do not contain it.
#define BITAIR_IMAGE_MARKER       "ESP-MINER-BITAIR-OTA-IMAGE-V1"
#define BITAIR_STOCK_PROJECT      "bitair-miner"
#define BITAIR_OUR_PROJECT        "esp-miner"

// ESP image header (24 bytes) + first segment header (8 bytes), then esp_app_desc_t.
#define BITAIR_IMG_HEADER_MAGIC   0xE9
#define BITAIR_IMG_APP_DESC_OFFSET 32
#define BITAIR_APP_DESC_MAGIC     0xABCD5432u
#define BITAIR_APP_DESC_MIN_LEN   (BITAIR_IMG_APP_DESC_OFFSET + 112)
#define BITAIR_CHIP_ID_ESP32S3    9

typedef struct {
    bool header_ok;     // image magic, chip id and app description magic
    uint16_t chip_id;
    char version[33];
    char project[33];
} bitair_img_desc_t;

typedef enum {
    BITAIR_IMG_INVALID = 0,   // not an ESP32-S3 app image
    BITAIR_IMG_OURS,          // this firmware (marker present, esp-miner, v<digit>...)
    BITAIR_IMG_STOCK,         // Heatbit stock firmware
    BITAIR_IMG_FOREIGN,       // any other app (upstream ESP-Miner, other firmware)
} bitair_img_kind_t;

bool bitair_img_parse(const uint8_t *buf, size_t len, bitair_img_desc_t *out);
bool bitair_img_version_looks_ours(const char *version);
bitair_img_kind_t bitair_img_classify(const bitair_img_desc_t *d, bool marker_found);
const char *bitair_img_kind_name(bitair_img_kind_t k);

// Streaming search for BITAIR_IMAGE_MARKER (KMP), for uploads in chunks.
typedef struct {
    size_t matched;
    bool found;
} bitair_marker_scan_t;

void bitair_marker_init(bitair_marker_scan_t *s);
bool bitair_marker_feed(bitair_marker_scan_t *s, const uint8_t *data, size_t len);

// ---------------------------------------------------------------------------
// Slot policy
// ---------------------------------------------------------------------------
typedef struct {
    bool target_is_ota;           // inactive OTA slot (ota_x), never factory
    bool target_is_running;
    bool target_holds_stock;      // verified Heatbit image in the target slot
    bool factory_holds_stock;     // verified Heatbit image in factory
    bool other_ota_holds_stock;   // verified Heatbit image in another OTA slot
    bool ack_replace_stock;       // user confirmed replacing the stock copy
} bitair_slot_in_t;

typedef enum {
    BITAIR_SLOT_OK = 0,
    BITAIR_SLOT_NEEDS_ACK,        // replaces a stock copy; factory keeps another
    BITAIR_SLOT_REFUSE_ONLY_STOCK,// target holds the only stock copy
    BITAIR_SLOT_REFUSE_TARGET,    // target is not an inactive OTA slot
} bitair_slot_decision_t;

bitair_slot_decision_t bitair_slot_policy(const bitair_slot_in_t *in);
const char *bitair_slot_decision_name(bitair_slot_decision_t d);

// ---------------------------------------------------------------------------
// Return to stock: which slot to boot
// ---------------------------------------------------------------------------
typedef struct {
    bool is_factory;
    bool is_running;
    bool holds_stock;             // verified Heatbit image
} bitair_slot_info_t;

// Prefers a stock OTA slot (the newer copy), else factory. -1 = none.
int bitair_stock_pick(const bitair_slot_info_t *slots, int n);

// ---------------------------------------------------------------------------
// Upload modes of POST /api/system/OTA
// ---------------------------------------------------------------------------
typedef enum {
    BITAIR_UPLOAD_INSTALL = 0,       // build of this firmware: trial, boot it, restart
    BITAIR_UPLOAD_RETURN_TO_STOCK,   // ?returnToStock=1, Heatbit image: boot it, restart
    BITAIR_UPLOAD_STORE_STOCK,       // ?storeStockCopy=1, Heatbit image: write only
} bitair_upload_mode_t;

// Query flags to a mode. Both flags together is no valid mode (false).
bool bitair_upload_mode_from_flags(bool return_to_stock, bool store_stock, bitair_upload_mode_t *out);
const char *bitair_upload_mode_name(bitair_upload_mode_t m);

// Checks before anything is read from the request body or erased.
typedef struct {
    bitair_upload_mode_t mode;
    bool ap_mode;                // Wi-Fi in AP or AP+STA mode
    bool secure_boot_blocks;     // bitair_lock_blocks_ota(): Secure Boot is on
    bool chip_locked;            // any chip lock (Secure Boot, Flash Encryption, NVS key)
    bool has_sha;                // X-Image-SHA256 was sent and parsed
    bool trial_running;          // the running build is still on trial (or the early guard is armed)
} bitair_upload_pre_t;

typedef enum {
    BITAIR_PRE_OK = 0,
    BITAIR_PRE_AP_MODE,
    BITAIR_PRE_SECURE_BOOT,      // AxeAir image on a Secure Boot chip
    BITAIR_PRE_CHIP_LOCKED,      // store-only on any locked chip
    BITAIR_PRE_NEEDS_SHA,        // store-only needs X-Image-SHA256
    BITAIR_PRE_TRIAL_RUNNING,    // store-only would replace the rollback copy of a build on trial
} bitair_pre_t;

bitair_pre_t bitair_upload_precheck(const bitair_upload_pre_t *in);

// The image head (bitair_img_parse) against the mode, before the slot is erased.
typedef enum {
    BITAIR_HEAD_OK = 0,
    BITAIR_HEAD_INVALID,             // not an ESP32-S3 app image
    BITAIR_HEAD_STOCK_NEEDS_MODE,    // Heatbit image without returnToStock/storeStockCopy
    BITAIR_HEAD_MODE_NEEDS_STOCK,    // returnToStock/storeStockCopy with a non-Heatbit image
    BITAIR_HEAD_NOT_OURS,            // neither Heatbit nor a build of this firmware
} bitair_head_t;

bitair_head_t bitair_upload_head_check(bitair_upload_mode_t mode, const bitair_img_desc_t *d);

// What happens after the image is written and verified. Store-only does none
// of it: otadata, the trial record, the early-boot guard and the running
// firmware stay exactly as they were. It reads the slot back instead.
typedef struct {
    bool save_trial;      // write the NVS trial record
    bool select_boot;     // esp_ota_set_boot_partition (otadata)
    bool arm_early;       // RTC early-boot guard
    bool restart;         // esp_restart after answering
    bool read_back;       // hash the written slot from flash and compare
} bitair_upload_finish_t;

void bitair_upload_finish_plan(bitair_upload_mode_t mode, bitair_upload_finish_t *out);

// ---------------------------------------------------------------------------
// Software trial (the Heatbit bootloader stays, so no bootloader rollback)
// ---------------------------------------------------------------------------
#define BITAIR_TRIAL_HEALTHY_HOLD_US  (10LL * 60 * 1000 * 1000)  // Wi-Fi and web server up this long
#define BITAIR_TRIAL_DEADLINE_US      (30LL * 60 * 1000 * 1000)  // per boot
#define BITAIR_TRIAL_MAX_CRASHES      3

typedef enum {
    BITAIR_TRIAL_NONE = 0,
    BITAIR_TRIAL_PENDING = 1,
    BITAIR_TRIAL_COMMITTED = 2,
    BITAIR_TRIAL_ROLLED_BACK = 3,
    BITAIR_TRIAL_NOT_BOOTED = 4,   // the bootloader never ran the new image
} bitair_trial_state_t;

typedef struct {
    uint8_t state;        // bitair_trial_state_t
    uint8_t crashes;
    uint8_t reserved[2];
    char prev[17];        // slot to return to
    char next[17];        // slot on trial
    char version[33];     // version on trial
    char reason[23];      // why it rolled back
} bitair_trial_rec_t;

typedef enum {
    BITAIR_TRIAL_ACT_NONE = 0,
    BITAIR_TRIAL_ACT_CONTINUE,    // trial continues this boot
    BITAIR_TRIAL_ACT_ROLLBACK,    // too many crashes: boot prev
    BITAIR_TRIAL_ACT_SAVE,        // record changed, no trial this boot
} bitair_trial_action_t;

// Called once per boot. crash_reset: the reset reason was a panic, a watchdog
// or a brownout. Updates the record (caller persists it).
bitair_trial_action_t bitair_trial_on_boot(bitair_trial_rec_t *r, const char *running, bool crash_reset);

typedef struct {
    int64_t healthy_since_us;   // 0 = not healthy
} bitair_trial_rt_t;

typedef enum {
    BITAIR_TRIAL_TICK_WAIT = 0,
    BITAIR_TRIAL_TICK_COMMIT,
    BITAIR_TRIAL_TICK_ROLLBACK,
} bitair_trial_tick_t;

bitair_trial_tick_t bitair_trial_tick(bitair_trial_rt_t *rt, bool healthy_now, int64_t uptime_us);
const char *bitair_trial_state_name(uint8_t s);

// ---------------------------------------------------------------------------
// Early-boot guard. The NVS trial above only starts once NVS is up, so a build
// that crashes or hangs (watchdog) before that would loop forever. The upload
// arms a small record in RTC memory that survives software and crash resets
// (not a power cut). The new build counts its boots at the very top of
// app_main and returns to the previous slot after BITAIR_EARLY_MAX_RESETS
// crash resets without reaching the commit point.
// ---------------------------------------------------------------------------
#define BITAIR_EARLY_MAGIC        0x41584541u   // "AXEA"
#define BITAIR_EARLY_MAX_RESETS   3

typedef struct {
    uint32_t magic;
    uint32_t armed;           // 1 = trial running
    uint32_t boots;           // crash resets of the new image so far
    char prev[17];            // slot to return to
    char next[17];            // slot on trial
    uint8_t pad[2];
    uint32_t check;           // bitair_early_check() over the fields above
} bitair_early_rec_t;

typedef enum {
    BITAIR_EARLY_ACT_NONE = 0,    // no valid armed record
    BITAIR_EARLY_ACT_CONTINUE,    // counted this boot, keep going
    BITAIR_EARLY_ACT_ROLLBACK,    // too many resets: boot prev
    BITAIR_EARLY_ACT_DISARM,      // running another slot than the one on trial
} bitair_early_action_t;

uint32_t bitair_early_check(const bitair_early_rec_t *r);
void bitair_early_arm(bitair_early_rec_t *r, const char *prev, const char *next);
void bitair_early_disarm(bitair_early_rec_t *r);
// Valid magic, checksum and an armed trial.
bool bitair_early_armed(const bitair_early_rec_t *r);
// The record that bitair_early_on_boot leaves on ROLLBACK, seen from the
// previous slot: the guard brought the unit back here on the last boot. Check
// it before bitair_early_on_boot, which clears it.
bool bitair_early_rolled_back(const bitair_early_rec_t *r, const char *running);
// Called once per boot, first thing. crash_reset: panic, watchdog or brownout
// (a software restart from the API doesn't count). Updates the record.
bitair_early_action_t bitair_early_on_boot(bitair_early_rec_t *r, const char *running, bool crash_reset);

// ---------------------------------------------------------------------------
// POST /api/system/boot on Bitair: only a verified Heatbit stock image or a
// verified build of this firmware (marker present), or the running slot.
// ---------------------------------------------------------------------------
bool bitair_boot_target_allowed(bitair_img_kind_t kind, bool verified, bool is_running);

// Owner/name validation for the update repository setting ("owner/repo").
bool bitair_repo_valid(const char *repo);

// ---------------------------------------------------------------------------
// Install from a GitHub release on the device (POST /api/bitair/ota/github).
// Browsers can't read release assets (the download redirects to a host that
// sends no CORS header), so the firmware downloads SHA256SUMS and
// esp-miner.bin itself and streams the image through the upload checks.
// ---------------------------------------------------------------------------
#define BITAIR_DL_ASSET_BIN   "esp-miner.bin"
#define BITAIR_DL_ASSET_SUMS  "SHA256SUMS"
#define BITAIR_DL_URL_MAX     2048    // longest URL followed (GitHub's signed asset URLs are ~900)
#define BITAIR_DL_MAX_HOPS    5       // redirects per asset
#define BITAIR_DL_SUMS_MIN    66      // one "<64 hex>  x" line
#define BITAIR_DL_SUMS_MAX    4096

// Release tag of this project: v<major>.<minor>.<patch>-air.<n>, digits only
// (1-5 each), nothing else. Keeps the tag safe to put into a URL path.
bool bitair_release_tag_valid(const char *tag);

// https://github.com/<repo>/releases/download/<tag>/<asset>. repo must pass
// bitair_repo_valid, tag bitair_release_tag_valid, and asset must be
// BITAIR_DL_ASSET_BIN or BITAIR_DL_ASSET_SUMS. False (out = "") otherwise.
bool bitair_release_asset_url(char *out, size_t out_len, const char *repo, const char *tag, const char *asset);

// Absolute https URL on github.com, api.github.com, objects.githubusercontent.com
// or release-assets.githubusercontent.com: no user info, no port, no spaces or
// control characters, shorter than BITAIR_DL_URL_MAX.
bool bitair_dl_url_allowed(const char *url);

// Finds the SHA-256 of `name` in a sha256sum file ("<hex>  name" or
// "<hex> *name" per line). Fails on a missing entry, a malformed hash on that
// entry, or two entries for the same name.
bool bitair_sha256sums_lookup(const char *text, size_t len, const char *name, uint8_t out[32]);

typedef enum {
    BITAIR_DL_IDLE = 0,
    BITAIR_DL_STARTING,     // accepted, download task starting
    BITAIR_DL_SUMS,         // downloading SHA256SUMS
    BITAIR_DL_IMAGE,        // streaming esp-miner.bin into the inactive slot
    BITAIR_DL_VERIFYING,    // image written, ESP-IDF validation, marker, SHA-256
    BITAIR_DL_REBOOTING,    // verified and selected, restarting into the trial
    BITAIR_DL_FAILED,
} bitair_dl_state_t;

typedef struct {
    uint8_t state;          // bitair_dl_state_t
    uint8_t hops;           // redirects followed for the current asset
    char tag[33];
    char error[128];
    int64_t total;          // bytes of the current asset, -1 = not known yet
    int64_t received;
} bitair_dl_t;

typedef enum {
    BITAIR_DL_START_OK = 0,
    BITAIR_DL_START_BAD_TAG,
    BITAIR_DL_START_BUSY,   // a download or another update is running
} bitair_dl_start_t;

// STARTING up to REBOOTING.
bool bitair_dl_busy(const bitair_dl_t *d);
// IDLE or FAILED -> STARTING (error cleared). other_update: an upload runs.
bitair_dl_start_t bitair_dl_start(bitair_dl_t *d, const char *tag, bool other_update);
// One step forward only: STARTING -> SUMS -> IMAGE -> VERIFYING -> REBOOTING.
// Anything else is refused (false, no change). SUMS and IMAGE reset the
// counters for the new asset.
bool bitair_dl_advance(bitair_dl_t *d, bitair_dl_state_t next);
// A busy download -> FAILED with the message. False when nothing was running.
bool bitair_dl_fail(bitair_dl_t *d, const char *msg);

typedef enum {
    BITAIR_DL_HOP_BODY = 0, // 200 with an acceptable size: read the body
    BITAIR_DL_HOP_FOLLOW,   // redirect to an allowed host: open location next
    BITAIR_DL_HOP_FAIL,     // anything else: *why says what
} bitair_dl_hop_t;

// Response headers of one request for the current asset. content_len -1 =
// not sent. A body needs a known size within [min_len, max_len]. Sets total.
bitair_dl_hop_t bitair_dl_on_response(bitair_dl_t *d, int status, const char *location, int64_t content_len,
                                      int64_t min_len, int64_t max_len, char *why, size_t why_len);
// Body bytes arrived. False once more than the announced size came in.
bool bitair_dl_on_data(bitair_dl_t *d, int64_t n);
// 0-100 of the current asset, -1 when the size is unknown.
int bitair_dl_percent(const bitair_dl_t *d);
const char *bitair_dl_state_name(uint8_t s);

#endif /* BITAIR_OTA_LOGIC_H_ */
