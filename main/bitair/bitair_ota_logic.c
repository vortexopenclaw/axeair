// Update policy for Bitair builds. Pure logic, unit tested on the host.
#include <string.h>
#include <ctype.h>
#include <stddef.h>
#include <stdio.h>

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

bool bitair_upload_mode_from_flags(bool return_to_stock, bool store_stock, bitair_upload_mode_t *out)
{
    bitair_upload_mode_t m = BITAIR_UPLOAD_INSTALL;
    if (return_to_stock && store_stock) return false;
    if (return_to_stock) m = BITAIR_UPLOAD_RETURN_TO_STOCK;
    if (store_stock) m = BITAIR_UPLOAD_STORE_STOCK;
    if (out) *out = m;
    return true;
}

const char *bitair_upload_mode_name(bitair_upload_mode_t m)
{
    switch (m) {
        case BITAIR_UPLOAD_INSTALL:         return "install";
        case BITAIR_UPLOAD_RETURN_TO_STOCK: return "return-to-stock";
        case BITAIR_UPLOAD_STORE_STOCK:     return "store-stock-copy";
    }
    return "install";
}

bitair_pre_t bitair_upload_precheck(const bitair_upload_pre_t *in)
{
    if (in == NULL || in->ap_mode) return BITAIR_PRE_AP_MODE;
    switch (in->mode) {
        case BITAIR_UPLOAD_INSTALL:
            if (in->secure_boot_blocks) return BITAIR_PRE_SECURE_BOOT;
            return in->trial_running ? BITAIR_PRE_TRIAL_RUNNING : BITAIR_PRE_OK;
        case BITAIR_UPLOAD_RETURN_TO_STOCK:
            return in->trial_running ? BITAIR_PRE_TRIAL_RUNNING : BITAIR_PRE_OK;
        case BITAIR_UPLOAD_STORE_STOCK:
            if (in->chip_locked || in->secure_boot_blocks) return BITAIR_PRE_CHIP_LOCKED;
            if (in->trial_running) return BITAIR_PRE_TRIAL_RUNNING;
            if (!in->has_sha) return BITAIR_PRE_NEEDS_SHA;
            return BITAIR_PRE_OK;
    }
    return BITAIR_PRE_AP_MODE;
}

bitair_head_t bitair_upload_head_check(bitair_upload_mode_t mode, const bitair_img_desc_t *d)
{
    if (d == NULL || !d->header_ok) return BITAIR_HEAD_INVALID;
    bool stock = strcmp(d->project, BITAIR_STOCK_PROJECT) == 0;
    bool wants_stock = mode == BITAIR_UPLOAD_RETURN_TO_STOCK || mode == BITAIR_UPLOAD_STORE_STOCK;
    if (stock && !wants_stock) return BITAIR_HEAD_STOCK_NEEDS_MODE;
    if (!stock && wants_stock) return BITAIR_HEAD_MODE_NEEDS_STOCK;
    if (!stock && (strcmp(d->project, BITAIR_OUR_PROJECT) != 0 || !bitair_img_version_looks_ours(d->version))) {
        return BITAIR_HEAD_NOT_OURS;
    }
    return BITAIR_HEAD_OK;
}

void bitair_upload_finish_plan(bitair_upload_mode_t mode, bitair_upload_finish_t *out)
{
    bitair_upload_finish_t f = {0};
    switch (mode) {
        case BITAIR_UPLOAD_INSTALL:
            f.save_trial = f.select_boot = f.arm_early = f.restart = true;
            break;
        case BITAIR_UPLOAD_RETURN_TO_STOCK:
            f.save_trial = f.select_boot = f.restart = true;   // trial record cleared
            break;
        case BITAIR_UPLOAD_STORE_STOCK:
            f.read_back = true;
            break;
    }
    if (out) *out = f;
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
        if (r->crashes > 0 && strcmp(running, r->prev) == 0) {
            // The new image ran and crashed, and the early-boot guard already
            // went back to the previous slot. It can't write this record.
            r->state = BITAIR_TRIAL_ROLLED_BACK;
            set_reason(r, "crashes");
            return BITAIR_TRIAL_ACT_SAVE;
        }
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

bool bitair_early_rolled_back(const bitair_early_rec_t *r, const char *running)
{
    return r != NULL && running != NULL && r->magic == BITAIR_EARLY_MAGIC && r->armed == 0 &&
           r->boots >= BITAIR_EARLY_MAX_RESETS && r->check == bitair_early_check(r) &&
           strncmp(r->prev, running, sizeof(r->prev)) == 0;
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

// ---------------------------------------------------------------------------
// Install from a GitHub release on the device
// ---------------------------------------------------------------------------
// Reads 1-5 digits at *p and advances it. False when there are none or more.
static bool take_digits(const char **p)
{
    int n = 0;
    while (isdigit((unsigned char)**p)) {
        (*p)++;
        if (++n > 5) return false;
    }
    return n > 0;
}

bool bitair_release_tag_valid(const char *tag)
{
    if (tag == NULL || strlen(tag) > 32 || tag[0] != 'v') return false;
    const char *p = tag + 1;
    if (!take_digits(&p) || *p++ != '.') return false;
    if (!take_digits(&p) || *p++ != '.') return false;
    if (!take_digits(&p)) return false;
    if (strncmp(p, "-air.", 5) != 0) return false;
    p += 5;
    if (!take_digits(&p)) return false;
    return *p == '\0';
}

bool bitair_release_asset_url(char *out, size_t out_len, const char *repo, const char *tag, const char *asset)
{
    if (out == NULL || out_len == 0) return false;
    out[0] = '\0';
    if (!bitair_repo_valid(repo) || !bitair_release_tag_valid(tag) || asset == NULL) return false;
    if (strcmp(asset, BITAIR_DL_ASSET_BIN) != 0 && strcmp(asset, BITAIR_DL_ASSET_SUMS) != 0) return false;
    int n = snprintf(out, out_len, "https://github.com/%s/releases/download/%s/%s", repo, tag, asset);
    if (n < 0 || (size_t)n >= out_len) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static const char *const s_dl_hosts[] = {
    "github.com",
    "api.github.com",
    "objects.githubusercontent.com",
    "release-assets.githubusercontent.com",
};

bool bitair_dl_url_allowed(const char *url)
{
    if (url == NULL) return false;
    size_t len = 0;
    while (len < BITAIR_DL_URL_MAX && url[len] != '\0') len++;
    if (len >= BITAIR_DL_URL_MAX) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7f || c == '\\') return false;
    }
    static const char scheme[] = "https://";
    if (strncmp(url, scheme, sizeof(scheme) - 1) != 0) return false;
    const char *host = url + sizeof(scheme) - 1;
    size_t host_len = strcspn(host, "/?#");
    if (host_len == 0) return false;
    // No user info (user@host) and no port: only the plain host names below.
    if (memchr(host, '@', host_len) != NULL || memchr(host, ':', host_len) != NULL) return false;
    for (size_t i = 0; i < sizeof(s_dl_hosts) / sizeof(s_dl_hosts[0]); i++) {
        size_t n = strlen(s_dl_hosts[i]);
        if (host_len != n) continue;
        bool same = true;
        for (size_t k = 0; k < n && same; k++) {
            same = tolower((unsigned char)host[k]) == s_dl_hosts[i][k];
        }
        if (same) return true;
    }
    return false;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool bitair_sha256sums_lookup(const char *text, size_t len, const char *name, uint8_t out[32])
{
    if (text == NULL || name == NULL || name[0] == '\0' || out == NULL) return false;
    size_t name_len = strlen(name);
    int found = 0;
    uint8_t hash[32];
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') end++;
        size_t line_len = end - pos;
        const char *line = text + pos;
        if (line_len > 0 && line[line_len - 1] == '\r') line_len--;
        // "<64 hex><space><space or *><name>"
        if (line_len == 66 + name_len && (line[64] == ' ') && (line[65] == ' ' || line[65] == '*') &&
            memcmp(line + 66, name, name_len) == 0) {
            uint8_t h[32];
            bool ok = true;
            for (int i = 0; i < 32 && ok; i++) {
                int hi = hex_val(line[2 * i]), lo = hex_val(line[2 * i + 1]);
                ok = hi >= 0 && lo >= 0;
                if (ok) h[i] = (uint8_t)((hi << 4) | lo);
            }
            if (!ok) return false;
            if (++found > 1) return false;
            memcpy(hash, h, sizeof(hash));
        }
        pos = end + 1;
    }
    if (found != 1) return false;
    memcpy(out, hash, sizeof(hash));
    return true;
}

bool bitair_dl_busy(const bitair_dl_t *d)
{
    return d != NULL && d->state >= BITAIR_DL_STARTING && d->state <= BITAIR_DL_REBOOTING;
}

bitair_dl_start_t bitair_dl_start(bitair_dl_t *d, const char *tag, bool other_update)
{
    if (d == NULL) return BITAIR_DL_START_BUSY;
    if (bitair_dl_busy(d) || other_update) return BITAIR_DL_START_BUSY;
    if (!bitair_release_tag_valid(tag)) return BITAIR_DL_START_BAD_TAG;
    memset(d, 0, sizeof(*d));
    d->state = BITAIR_DL_STARTING;
    strncpy(d->tag, tag, sizeof(d->tag) - 1);
    d->total = -1;
    return BITAIR_DL_START_OK;
}

bool bitair_dl_advance(bitair_dl_t *d, bitair_dl_state_t next)
{
    if (d == NULL || !bitair_dl_busy(d) || next != (bitair_dl_state_t)(d->state + 1) || next > BITAIR_DL_REBOOTING) {
        return false;
    }
    d->state = (uint8_t)next;
    if (next == BITAIR_DL_SUMS || next == BITAIR_DL_IMAGE) {
        d->hops = 0;
        d->total = -1;
        d->received = 0;
    }
    return true;
}

bool bitair_dl_fail(bitair_dl_t *d, const char *msg)
{
    if (d == NULL || !bitair_dl_busy(d)) return false;
    d->state = BITAIR_DL_FAILED;
    strncpy(d->error, msg ? msg : "Failed", sizeof(d->error) - 1);
    d->error[sizeof(d->error) - 1] = '\0';
    return true;
}

static void set_why(char *why, size_t why_len, const char *fmt, int v)
{
    if (why != NULL && why_len > 0) snprintf(why, why_len, fmt, v);
}

bitair_dl_hop_t bitair_dl_on_response(bitair_dl_t *d, int status, const char *location, int64_t content_len,
                                      int64_t min_len, int64_t max_len, char *why, size_t why_len)
{
    if (why != NULL && why_len > 0) why[0] = '\0';
    if (d == NULL || (d->state != BITAIR_DL_SUMS && d->state != BITAIR_DL_IMAGE)) {
        set_why(why, why_len, "Not downloading (%d)", status);
        return BITAIR_DL_HOP_FAIL;
    }
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
        if (d->hops >= BITAIR_DL_MAX_HOPS) {
            set_why(why, why_len, "Too many redirects (%d)", d->hops);
            return BITAIR_DL_HOP_FAIL;
        }
        if (!bitair_dl_url_allowed(location)) {
            set_why(why, why_len, "Redirect to a host that is not GitHub (HTTP %d)", status);
            return BITAIR_DL_HOP_FAIL;
        }
        d->hops++;
        return BITAIR_DL_HOP_FOLLOW;
    }
    if (status == 404) {
        set_why(why, why_len, "Not found in the release (HTTP %d)", status);
        return BITAIR_DL_HOP_FAIL;
    }
    if (status != 200) {
        set_why(why, why_len, "GitHub answered HTTP %d", status);
        return BITAIR_DL_HOP_FAIL;
    }
    if (content_len < 0) {
        set_why(why, why_len, "GitHub sent no file size (HTTP %d)", status);
        return BITAIR_DL_HOP_FAIL;
    }
    if (content_len < min_len || content_len > max_len) {
        set_why(why, why_len, "File size %d does not fit", content_len > 0x7fffffff ? 0x7fffffff : (int)content_len);
        return BITAIR_DL_HOP_FAIL;
    }
    d->total = content_len;
    d->received = 0;
    return BITAIR_DL_HOP_BODY;
}

bool bitair_dl_on_data(bitair_dl_t *d, int64_t n)
{
    if (d == NULL || n < 0 || d->total < 0) return false;
    d->received += n;
    return d->received <= d->total;
}

int bitair_dl_percent(const bitair_dl_t *d)
{
    if (d == NULL || d->total <= 0) return -1;
    int64_t r = d->received < 0 ? 0 : d->received > d->total ? d->total : d->received;
    return (int)(r * 100 / d->total);
}

const char *bitair_dl_state_name(uint8_t s)
{
    switch (s) {
        case BITAIR_DL_IDLE:      return "idle";
        case BITAIR_DL_STARTING:  return "starting";
        case BITAIR_DL_SUMS:      return "checksums";
        case BITAIR_DL_IMAGE:     return "downloading";
        case BITAIR_DL_VERIFYING: return "verifying";
        case BITAIR_DL_REBOOTING: return "rebooting";
        case BITAIR_DL_FAILED:    return "failed";
    }
    return "idle";
}
