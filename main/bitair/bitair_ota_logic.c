// Update policy for Bitair builds. Pure logic, unit tested on the host.
#include <string.h>
#include <ctype.h>
#include <stddef.h>

#include "bitair_ota_logic.h"

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void copy_str(char *dst, size_t dst_len, const uint8_t *src, size_t src_len)
{
    size_t n = 0;
    while (n < src_len && n + 1 < dst_len && src[n] != 0) {
        char c = (char)src[n];
        dst[n] = (c >= 0x20 && c < 0x7f) ? c : '?';
        n++;
    }
    dst[n] = '\0';
}

bool bitair_img_parse(const uint8_t *buf, size_t len, bitair_img_desc_t *out)
{
    bitair_img_desc_t d = {0};
    if (buf != NULL && len >= BITAIR_APP_DESC_MIN_LEN && buf[0] == BITAIR_IMG_HEADER_MAGIC) {
        d.chip_id = (uint16_t)(buf[12] | (buf[13] << 8));
        const uint8_t *desc = buf + BITAIR_IMG_APP_DESC_OFFSET;
        if (le32(desc) == BITAIR_APP_DESC_MAGIC) {
            // esp_app_desc_t: magic, secure_version, reserv1[2], version[32], project_name[32], ...
            copy_str(d.version, sizeof(d.version), desc + 16, 32);
            copy_str(d.project, sizeof(d.project), desc + 48, 32);
            d.header_ok = d.chip_id == BITAIR_CHIP_ID_ESP32S3;
        }
    }
    if (out) *out = d;
    return d.header_ok;
}

bool bitair_img_version_looks_ours(const char *v)
{
    // git describe of this repository: v<major>.<minor>.<patch>[-air.N][-N-gHASH][-dirty]
    if (v == NULL || v[0] != 'v' || !isdigit((unsigned char)v[1])) return false;
    int dots = 0;
    for (const char *p = v + 1; *p && *p != '-'; p++) {
        if (*p == '.') dots++;
        else if (!isdigit((unsigned char)*p)) return false;
    }
    return dots == 2;
}

bitair_img_kind_t bitair_img_classify(const bitair_img_desc_t *d, bool marker_found)
{
    if (d == NULL || !d->header_ok) return BITAIR_IMG_INVALID;
    if (strcmp(d->project, BITAIR_STOCK_PROJECT) == 0) return BITAIR_IMG_STOCK;
    if (marker_found && strcmp(d->project, BITAIR_OUR_PROJECT) == 0 && bitair_img_version_looks_ours(d->version)) {
        return BITAIR_IMG_OURS;
    }
    return BITAIR_IMG_FOREIGN;
}

const char *bitair_img_kind_name(bitair_img_kind_t k)
{
    switch (k) {
        case BITAIR_IMG_OURS:    return "ours";
        case BITAIR_IMG_STOCK:   return "stock";
        case BITAIR_IMG_FOREIGN: return "foreign";
        case BITAIR_IMG_INVALID: return "invalid";
    }
    return "invalid";
}

// KMP over a constant pattern. The failure table is computed on the fly
// (pattern is short), so the scanner needs no allocation.
static const char s_marker[] = BITAIR_IMAGE_MARKER;
#define MARKER_LEN (sizeof(s_marker) - 1)

static size_t marker_fail(size_t k)
{
    // Length of the longest proper prefix of s_marker[0..k) that is also a suffix.
    for (size_t len = k - 1; len > 0; len--) {
        if (memcmp(s_marker, s_marker + k - len, len) == 0) return len;
    }
    return 0;
}

void bitair_marker_init(bitair_marker_scan_t *s)
{
    s->matched = 0;
    s->found = false;
}

bool bitair_marker_feed(bitair_marker_scan_t *s, const uint8_t *data, size_t len)
{
    if (s->found) return true;
    for (size_t i = 0; i < len; i++) {
        char c = (char)data[i];
        while (s->matched > 0 && s_marker[s->matched] != c) {
            s->matched = marker_fail(s->matched);
        }
        if (s_marker[s->matched] == c) {
            s->matched++;
            if (s->matched == MARKER_LEN) {
                s->found = true;
                return true;
            }
        }
    }
    return false;
}

bitair_slot_decision_t bitair_slot_policy(const bitair_slot_in_t *in)
{
    if (!in->target_is_ota || in->target_is_running) return BITAIR_SLOT_REFUSE_TARGET;
    if (!in->target_holds_stock) return BITAIR_SLOT_OK;
    if (!in->factory_holds_stock && !in->other_ota_holds_stock) return BITAIR_SLOT_REFUSE_ONLY_STOCK;
    return in->ack_replace_stock ? BITAIR_SLOT_OK : BITAIR_SLOT_NEEDS_ACK;
}

const char *bitair_slot_decision_name(bitair_slot_decision_t d)
{
    switch (d) {
        case BITAIR_SLOT_OK:                return "ok";
        case BITAIR_SLOT_NEEDS_ACK:         return "replace-stock-ack-required";
        case BITAIR_SLOT_REFUSE_ONLY_STOCK: return "only-stock-copy";
        case BITAIR_SLOT_REFUSE_TARGET:     return "bad-target";
    }
    return "bad-target";
}

int bitair_stock_pick(const bitair_slot_info_t *slots, int n)
{
    int factory = -1;
    for (int i = 0; i < n; i++) {
        if (!slots[i].holds_stock || slots[i].is_running) continue;
        if (slots[i].is_factory) {
            if (factory < 0) factory = i;
        } else {
            return i;
        }
    }
    return factory;
}

static void set_reason(bitair_trial_rec_t *r, const char *why)
{
    strncpy(r->reason, why, sizeof(r->reason) - 1);
    r->reason[sizeof(r->reason) - 1] = '\0';
}

bitair_trial_action_t bitair_trial_on_boot(bitair_trial_rec_t *r, const char *running, bool crash_reset)
{
    if (r == NULL || r->state != BITAIR_TRIAL_PENDING || running == NULL) return BITAIR_TRIAL_ACT_NONE;
    r->next[sizeof(r->next) - 1] = '\0';
    if (strcmp(running, r->next) != 0) {
        // The bootloader did not run the new image (invalid image, or the
        // slot was switched by hand). Nothing to roll back.
        r->state = BITAIR_TRIAL_NOT_BOOTED;
        set_reason(r, "not-booted");
        return BITAIR_TRIAL_ACT_SAVE;
    }
    if (crash_reset) {
        r->crashes++;
        if (r->crashes >= BITAIR_TRIAL_MAX_CRASHES) {
            r->state = BITAIR_TRIAL_ROLLED_BACK;
            set_reason(r, "crashes");
            return BITAIR_TRIAL_ACT_ROLLBACK;
        }
    }
    return BITAIR_TRIAL_ACT_CONTINUE;
}

bitair_trial_tick_t bitair_trial_tick(bitair_trial_rt_t *rt, bool healthy_now, int64_t uptime_us)
{
    if (healthy_now) {
        if (rt->healthy_since_us == 0) rt->healthy_since_us = uptime_us > 0 ? uptime_us : 1;
        if (uptime_us - rt->healthy_since_us >= BITAIR_TRIAL_HEALTHY_HOLD_US) return BITAIR_TRIAL_TICK_COMMIT;
    } else {
        rt->healthy_since_us = 0;
    }
    // Past the deadline only an unbroken healthy stretch may still finish.
    if (uptime_us >= BITAIR_TRIAL_DEADLINE_US && rt->healthy_since_us == 0) {
        return BITAIR_TRIAL_TICK_ROLLBACK;
    }
    return BITAIR_TRIAL_TICK_WAIT;
}

const char *bitair_trial_state_name(uint8_t s)
{
    switch (s) {
        case BITAIR_TRIAL_NONE:        return "none";
        case BITAIR_TRIAL_PENDING:     return "trial";
        case BITAIR_TRIAL_COMMITTED:   return "committed";
        case BITAIR_TRIAL_ROLLED_BACK: return "rolled-back";
        case BITAIR_TRIAL_NOT_BOOTED:  return "not-booted";
    }
    return "none";
}

uint32_t bitair_early_check(const bitair_early_rec_t *r)
{
    // FNV-1a over everything before the check field.
    const uint8_t *p = (const uint8_t *)r;
    size_t len = offsetof(bitair_early_rec_t, check);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

void bitair_early_arm(bitair_early_rec_t *r, const char *prev, const char *next)
{
    memset(r, 0, sizeof(*r));
    r->magic = BITAIR_EARLY_MAGIC;
    r->armed = 1;
    strncpy(r->prev, prev ? prev : "", sizeof(r->prev) - 1);
    strncpy(r->next, next ? next : "", sizeof(r->next) - 1);
    r->check = bitair_early_check(r);
}

void bitair_early_disarm(bitair_early_rec_t *r)
{
    memset(r, 0, sizeof(*r));
}

bool bitair_early_armed(const bitair_early_rec_t *r)
{
    return r != NULL && r->magic == BITAIR_EARLY_MAGIC && r->armed == 1 && r->check == bitair_early_check(r) &&
           memchr(r->prev, 0, sizeof(r->prev)) != NULL && memchr(r->next, 0, sizeof(r->next)) != NULL &&
           r->prev[0] != '\0' && r->next[0] != '\0';
}

bitair_early_action_t bitair_early_on_boot(bitair_early_rec_t *r, const char *running, bool crash_reset)
{
    if (!bitair_early_armed(r)) {
        // Random RTC memory after a power cut, or nothing armed.
        if (r != NULL) bitair_early_disarm(r);
        return BITAIR_EARLY_ACT_NONE;
    }
    if (running == NULL || strcmp(running, r->next) != 0) {
        bitair_early_disarm(r);
        return BITAIR_EARLY_ACT_DISARM;
    }
    if (crash_reset) r->boots++;
    if (r->boots >= BITAIR_EARLY_MAX_RESETS) {
        r->armed = 0;
        r->check = bitair_early_check(r);
        return BITAIR_EARLY_ACT_ROLLBACK;
    }
    r->check = bitair_early_check(r);
    return BITAIR_EARLY_ACT_CONTINUE;
}

bool bitair_boot_target_allowed(bitair_img_kind_t kind, bool verified, bool is_running)
{
    if (is_running) return true;
    return verified && (kind == BITAIR_IMG_OURS || kind == BITAIR_IMG_STOCK);
}

bool bitair_repo_valid(const char *repo)
{
    if (repo == NULL) return false;
    size_t len = strlen(repo);
    if (len < 3 || len > 100) return false;
    const char *slash = strchr(repo, '/');
    if (slash == NULL || slash == repo || slash[1] == '\0' || strchr(slash + 1, '/') != NULL) return false;
    // GitHub owner: alphanumerics and single hyphens, max 39. Repo: alphanumerics, '-', '_', '.'.
    size_t owner_len = (size_t)(slash - repo);
    if (owner_len > 39 || repo[0] == '-' || slash[-1] == '-') return false;
    for (const char *p = repo; p < slash; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '-')) return false;
    }
    const char *name = slash + 1;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    for (const char *p = name; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.')) return false;
    }
    return true;
}
