#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include "bitair_logic.h"

static const char *const FAN_MODE_NAMES[] = {
    [BITAIR_FAN_OFF] = "off",
    [BITAIR_FAN_SILENT] = "silent",
    [BITAIR_FAN_AUTO] = "auto",
    [BITAIR_FAN_TURBO] = "turbo",
    [BITAIR_FAN_MANUAL] = "manual",
    [BITAIR_FAN_AUTOTEMP] = "autotemp",
};

const char *bitair_fan_mode_name(bitair_fan_mode_t mode)
{
    if (mode >= BITAIR_FAN_OFF && mode < BITAIR_FAN_UNKNOWN) {
        return FAN_MODE_NAMES[mode];
    }
    return "unknown";
}

bitair_fan_mode_t bitair_fan_mode_from_name(const char *name)
{
    if (name == NULL) {
        return BITAIR_FAN_UNKNOWN;
    }
    for (int i = BITAIR_FAN_OFF; i < BITAIR_FAN_UNKNOWN; i++) {
        if (strcmp(name, FAN_MODE_NAMES[i]) == 0) {
            return (bitair_fan_mode_t)i;
        }
    }
    return BITAIR_FAN_UNKNOWN;
}

bool bitair_fan_mode_name_valid(const char *name)
{
    return bitair_fan_mode_from_name(name) != BITAIR_FAN_UNKNOWN;
}

const char *bitair_fan_reason_name(bitair_fan_reason_t reason)
{
    switch (reason) {
        case BITAIR_FAN_REASON_MINING_MIN:   return "mining-min";
        case BITAIR_FAN_REASON_TEMP:         return "temp";
        case BITAIR_FAN_REASON_TEMP_UNKNOWN: return "temp-unknown";
        case BITAIR_FAN_REASON_OVERHEAT:     return "overheat";
        case BITAIR_FAN_REASON_PRESET_MIN:   return "preset-min";
        case BITAIR_FAN_REASON_POWER_TRIP:   return "power-trip";
        case BITAIR_FAN_REASON_OFF_COOLDOWN: return "off-cooldown";
        case BITAIR_FAN_REASON_NONE:
        default:                             return "none";
    }
}

static uint8_t cap_reg(int reg)
{
    if (reg < 0) return 0;
    if (reg > BITAIR_FAN_REG_MAX) return BITAIR_FAN_REG_MAX;
    return (uint8_t)reg;
}

uint8_t bitair_fan_reg_for_mode(bitair_fan_mode_t mode, uint16_t manual_percent, float asic_temp, uint16_t temp_target)
{
    switch (mode) {
        case BITAIR_FAN_OFF:
            return BITAIR_FAN_REG_OFF;
        case BITAIR_FAN_SILENT:
            return BITAIR_FAN_REG_SILENT;
        case BITAIR_FAN_TURBO:
            return BITAIR_FAN_REG_TURBO;
        case BITAIR_FAN_MANUAL: {
            if (manual_percent > BITAIR_MANUAL_FAN_MAX_PERCENT) {
                manual_percent = BITAIR_MANUAL_FAN_MAX_PERCENT;
            }
            // percent of full PWM -> 6-bit register, rounded
            return cap_reg((manual_percent * BITAIR_FAN_REG_FULL_SCALE + 50) / 100);
        }
        case BITAIR_FAN_AUTOTEMP: {
            if (!(asic_temp > 0.0f)) {
                return BITAIR_FAN_REG_SILENT;
            }
            // Linear ramp: silent at (target - 10 C), turbo at target and above.
            float lo = (float)temp_target - BITAIR_AUTOTEMP_RAMP_C;
            float frac = (asic_temp - lo) / BITAIR_AUTOTEMP_RAMP_C;
            if (frac < 0.0f) frac = 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            float reg = BITAIR_FAN_REG_SILENT + frac * (BITAIR_FAN_REG_TURBO - BITAIR_FAN_REG_SILENT);
            return cap_reg((int)(reg + 0.5f));
        }
        case BITAIR_FAN_AUTO:
        case BITAIR_FAN_UNKNOWN:
        default:
            return BITAIR_FAN_REG_AUTO;
    }
}

uint8_t bitair_fan_apply_safety(uint8_t reg, bool asic_powered, bool asic_hashing, float asic_temp,
                                bool temp_unknown_too_long, bool overheat, bool *force_turbo_latch,
                                bitair_fan_reason_t *reason)
{
    bitair_fan_reason_t why = BITAIR_FAN_REASON_NONE;
    bool latch = force_turbo_latch ? *force_turbo_latch : false;
    bool temp_valid = asic_hashing && asic_temp > 0.0f;

    reg = cap_reg(reg);

    // 65 C rule with hysteresis (release below 62 C)
    if (temp_valid) {
        if (asic_temp >= BITAIR_FORCE_TURBO_TEMP) {
            latch = true;
        } else if (asic_temp < BITAIR_FORCE_TURBO_RELEASE_TEMP) {
            latch = false;
        }
    } else if (!asic_hashing) {
        latch = false;
    }

    if (overheat) {
        reg = BITAIR_FAN_REG_TURBO;
        why = BITAIR_FAN_REASON_OVERHEAT;
    } else if (latch) {
        reg = BITAIR_FAN_REG_TURBO;
        why = BITAIR_FAN_REASON_TEMP;
    } else if (asic_hashing && !temp_valid && temp_unknown_too_long) {
        reg = BITAIR_FAN_REG_TURBO;
        why = BITAIR_FAN_REASON_TEMP_UNKNOWN;
    } else if ((asic_powered || asic_hashing) && reg < BITAIR_FAN_REG_SILENT) {
        reg = BITAIR_FAN_REG_SILENT;
        why = BITAIR_FAN_REASON_MINING_MIN;
    }

    if (force_turbo_latch) *force_turbo_latch = latch;
    if (reason) *reason = why;
    return cap_reg(reg);
}

float bitair_fan_reg_to_percent(uint8_t reg)
{
    return (float)reg * 100.0f / (float)BITAIR_FAN_REG_FULL_SCALE;
}

bitair_fan_mode_t bitair_classify_duty(float duty_percent)
{
    if (duty_percent < BITAIR_DUTY_OFF_BELOW) return BITAIR_FAN_OFF;
    if (duty_percent <= BITAIR_DUTY_SILENT_MAX) return BITAIR_FAN_SILENT;
    if (duty_percent <= BITAIR_DUTY_AUTO_MAX) return BITAIR_FAN_AUTO;
    return BITAIR_FAN_TURBO;
}

bool bitair_duty_from_edges(const uint32_t *t, const uint8_t *lvl, int n, uint32_t ticks_per_us,
                            float *duty_percent, float *period_us)
{
    if (n < 4 || ticks_per_us == 0) {
        return false;
    }

    uint64_t high = 0, low = 0;
    int high_pairs = 0, low_pairs = 0;
    int ones = 0;

    for (int i = 0; i < n; i++) {
        if (lvl[i]) ones++;
    }

    for (int i = 0; i + 1 < n; i++) {
        uint32_t dt = t[i + 1] - t[i]; // unsigned wrap-safe
        if (lvl[i] && !lvl[i + 1]) {
            high += dt;
            high_pairs++;
        } else if (!lvl[i] && lvl[i + 1]) {
            low += dt;
            low_pairs++;
        }
    }

    if (high_pairs >= 2 && low_pairs >= 2 && (high + low) > 0) {
        // Use mean high and mean low intervals: the counts of high and low
        // intervals in a window can differ by one.
        float mean_high = (float)high / high_pairs;
        float mean_low = (float)low / low_pairs;
        float d = mean_high * 100.0f / (mean_high + mean_low);
        float p = (mean_high + mean_low) / (float)ticks_per_us;
        if (duty_percent) *duty_percent = d;
        if (period_us) *period_us = p;
        return true;
    }

    // Edges seen but pulses too short to read a consistent level (duty near 0 or 100 %):
    // fall back to the fraction of samples that read high.
    if (duty_percent) *duty_percent = (float)ones * 100.0f / (float)n;
    if (period_us) *period_us = 0.0f;
    return true;
}

bool bitair_edges_consistent(const uint32_t *t, int n)
{
    if (t == NULL || n < 3) return true;
    uint32_t min_period = UINT32_MAX;
    for (int i = 0; i + 2 < n; i++) {
        uint32_t p = t[i + 2] - t[i];   // one high plus one low interval
        if (p < min_period) min_period = p;
    }
    if (min_period == 0 || min_period == UINT32_MAX) return true;
    uint64_t max_gap = 2ULL * min_period;
    for (int i = 0; i + 1 < n; i++) {
        if ((uint64_t)(t[i + 1] - t[i]) > max_gap) return false;
    }
    return true;
}

void bitair_input_debounce_init(bitair_input_debounce_t *d)
{
    d->candidate = BITAIR_FAN_UNKNOWN;
    d->candidate_count = 0;
    d->accepted = BITAIR_FAN_UNKNOWN;
    d->has_baseline = false;
}

bitair_input_event_t bitair_input_debounce_feed(bitair_input_debounce_t *d, bitair_fan_mode_t sample, int required_samples)
{
    if (sample != d->candidate) {
        d->candidate = sample;
        d->candidate_count = 1;
    } else if (d->candidate_count < required_samples) {
        d->candidate_count++;
    }

    if (d->candidate_count < required_samples || d->candidate == d->accepted) {
        return BITAIR_INPUT_EVENT_NONE;
    }

    d->accepted = d->candidate;
    if (!d->has_baseline) {
        d->has_baseline = true;
        return BITAIR_INPUT_EVENT_BASELINE;
    }
    return BITAIR_INPUT_EVENT_CHANGED;
}

void bitair_input_apply_init(bitair_input_apply_t *a)
{
    a->last_write_us = 0;
    a->written = BITAIR_FAN_UNKNOWN;
    a->pending = BITAIR_FAN_UNKNOWN;
    a->base = BITAIR_FAN_UNKNOWN;
}

static bool input_mode_writable(bitair_fan_mode_t m)
{
    // The purifier input only ever requests off/silent/auto/turbo.
    return m == BITAIR_FAN_OFF || m == BITAIR_FAN_SILENT || m == BITAIR_FAN_AUTO || m == BITAIR_FAN_TURBO;
}

static bitair_input_apply_action_t input_write(bitair_input_apply_t *a, bitair_fan_mode_t m, int64_t now_us,
                                               bitair_fan_mode_t *out)
{
    a->last_write_us = now_us != 0 ? now_us : 1;
    a->written = m;
    a->pending = BITAIR_FAN_UNKNOWN;
    a->base = BITAIR_FAN_UNKNOWN;
    if (out) *out = m;
    return BITAIR_INPUT_APPLY_WRITE;
}

bitair_input_apply_action_t bitair_input_apply_change(bitair_input_apply_t *a, bitair_fan_mode_t mode,
                                                      bitair_fan_mode_t setting, int64_t now_us,
                                                      int64_t min_interval_us, bitair_fan_mode_t *out)
{
    if (!input_mode_writable(mode)) return BITAIR_INPUT_APPLY_IGNORED;
    if (a->last_write_us == 0 || now_us - a->last_write_us >= min_interval_us) {
        return input_write(a, mode, now_us, out);
    }
    // Too soon: keep it. The base is the setting before the first deferred
    // change, so a later web/app change can be told apart from our own.
    if (a->pending == BITAIR_FAN_UNKNOWN) a->base = setting;
    a->pending = mode;
    return BITAIR_INPUT_APPLY_DEFERRED;
}

bitair_input_apply_action_t bitair_input_apply_poll(bitair_input_apply_t *a, bitair_fan_mode_t setting, int64_t now_us,
                                                    int64_t min_interval_us, bitair_fan_mode_t *out)
{
    if (a->pending == BITAIR_FAN_UNKNOWN) return BITAIR_INPUT_APPLY_NONE;
    if (a->last_write_us != 0 && now_us - a->last_write_us < min_interval_us) return BITAIR_INPUT_APPLY_NONE;
    // The settings cache can lag our own write, so either value means nobody
    // else changed the setting. Anything else is a newer web or app change.
    if (setting != a->base && setting != a->written) {
        a->pending = BITAIR_FAN_UNKNOWN;
        a->base = BITAIR_FAN_UNKNOWN;
        return BITAIR_INPUT_APPLY_SUPERSEDED;
    }
    return input_write(a, a->pending, now_us, out);
}

void bitair_tpm300a_parser_init(bitair_tpm300a_parser_t *p)
{
    memset(p, 0, sizeof(*p));
}

bool bitair_tpm300a_feed(bitair_tpm300a_parser_t *p, uint8_t byte, bitair_tpm300a_reading_t *out)
{
    if (p->len == 0 && byte != 0x2C) {
        return false;
    }
    if (p->len == 1 && byte != 0xE4) {
        // not a TVOC/CO2 frame; resync (byte may itself be a new header)
        p->len = (byte == 0x2C) ? 1 : 0;
        if (p->len) p->buf[0] = byte;
        return false;
    }

    p->buf[p->len++] = byte;
    if (p->len < 9) {
        return false;
    }
    p->len = 0;

    uint8_t sum = 0;
    for (int i = 0; i < 8; i++) {
        sum += p->buf[i];
    }
    if (sum != p->buf[8]) {
        p->frames_bad++;
        return false;
    }

    uint16_t w1 = ((uint16_t)p->buf[2] << 8) | p->buf[3];
    uint16_t w2 = ((uint16_t)p->buf[4] << 8) | p->buf[5];
    uint16_t w3 = ((uint16_t)p->buf[6] << 8) | p->buf[7];

    // Sanity ranges (sensor spec: TVOC 0-10 mg/m3 scale, CO2-eq 400-5000 ppm)
    if (w1 > 10000 || w3 > 10000) {
        p->frames_bad++;
        return false;
    }

    p->frames_ok++;
    if (out) {
        out->tvoc_raw = w1;
        out->ch2o_raw = w2;
        out->co2_ppm = w3;
    }
    return true;
}

bool bitair_aht20_convert(const uint8_t b[6], float *temp_c, float *rh_percent)
{
    if (b[0] & 0x80) {
        return false; // busy
    }
    uint32_t h = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
    uint32_t t = (((uint32_t)b[3] & 0x0F) << 16) | ((uint32_t)b[4] << 8) | b[5];
    float rh = (float)h / 1048576.0f * 100.0f;
    float tc = (float)t / 1048576.0f * 200.0f - 50.0f;
    if (rh < 0.0f || rh > 100.0f || tc < -40.0f || tc > 85.0f) {
        return false;
    }
    if (temp_c) *temp_c = tc;
    if (rh_percent) *rh_percent = rh;
    return true;
}

uint32_t bitair_led_duty(uint16_t brightness_percent, bool night_mode)
{
    if (night_mode) {
        return 0;
    }
    if (brightness_percent > 100) {
        brightness_percent = 100;
    }
    return ((uint32_t)brightness_percent * 1023u + 50u) / 100u;
}

uint8_t bitair_fan_apply_preset_min(uint8_t reg, bitair_fan_mode_t min_mode, bool asic_powered, bitair_fan_reason_t *reason)
{
    if (!asic_powered) {
        return reg;
    }
    uint8_t min_reg;
    switch (min_mode) {
        case BITAIR_FAN_SILENT: min_reg = BITAIR_FAN_REG_SILENT; break;
        case BITAIR_FAN_AUTO:   min_reg = BITAIR_FAN_REG_AUTO; break;
        case BITAIR_FAN_TURBO:  min_reg = BITAIR_FAN_REG_TURBO; break;
        default:                return reg;
    }
    if (reg < min_reg) {
        if (reason) *reason = BITAIR_FAN_REASON_PRESET_MIN;
        return cap_reg(min_reg);
    }
    return reg;
}

void bitair_fan_writer_init(bitair_fan_writer_t *w)
{
    memset(w, 0, sizeof(*w));
}

bool bitair_fan_writer_due(const bitair_fan_writer_t *w, uint8_t reg, int64_t now_us)
{
    if (w->fault) return now_us - w->last_try_us >= BITAIR_FAN_FAULT_RETRY_US;
    if (!w->known || w->written != reg) return true;
    return now_us - w->last_ok_us >= BITAIR_FAN_REFRESH_US;
}

bitair_fan_write_event_t bitair_fan_writer_result(bitair_fan_writer_t *w, uint8_t reg, bool ok, int64_t now_us)
{
    w->last_try_us = now_us;
    if (ok) {
        w->known = true;
        w->written = reg;
        w->last_ok_us = now_us;
        w->fails = 0;
        if (!w->fault) return BITAIR_FAN_WRITE_OK;
        // Faulted: clear only after a run of good writes that lasts the hold
        // time (one retry a second), so an intermittent bus can't cycle
        // mining (and the limiter's start-up grace) every few seconds.
        if (w->ok_since_us == 0) w->ok_since_us = now_us;
        if (now_us - w->ok_since_us < BITAIR_FAN_FAULT_CLEAR_US) return BITAIR_FAN_WRITE_OK;
        w->fault = false;
        w->ok_since_us = 0;
        return BITAIR_FAN_WRITE_RECOVERED;
    }
    w->ok_since_us = 0;
    w->known = false;
    if (w->fails < UINT32_MAX) w->fails++;
    if (!w->fault && w->fails >= BITAIR_FAN_FAULT_FAILS) {
        w->fault = true;
        return BITAIR_FAN_WRITE_FAULT;
    }
    return BITAIR_FAN_WRITE_FAILED;
}

// ---------------------------------------------------------------------------
// Overclock presets (docs/overclock-presets.md, docs/power-safety.md)
// Nominal core power scales the measured reference point (600 MHz / 1150 mV,
// 18.8 W in AxeOS = 13.8 W core + 5 W offset) by f * V^2. The input current
// adds 10 % to that and uses the estimator of bitair_power.c at 15 V. Every
// preset stays at or below 1.8 A. Hashrate = frequency * 2040 cores.
// Voltages come from 10 min error-rate runs on fan Light (docs/overclock-presets.md):
// Heatbit's 600 MHz / 1150 mV gave about 13 % ASIC errors, 600 / 1200 about 1 %.
// Every preset runs on Light, so no preset raises the fan. Quiet (525/1175)
// is gone: the purifier fan mode sets the noise, and Heatbit itself only runs
// 600 MHz. 525/1175 stays as the internal recovery point (BITAIR_RECOVERY_*).
// ---------------------------------------------------------------------------
static const bitair_preset_t PRESETS[BITAIR_PRESET_COUNT] = {
    //  id             label          MHz   mV   min fan            AxeOS W  GH/s    beyond  core W  input A
    {"stock",       "Stock",       600, 1200, BITAIR_FAN_SILENT, 20.0f, 1224.0f, false, 16.5f, 1.54f},
    {"performance", "Performance", 650, 1200, BITAIR_FAN_SILENT, 21.3f, 1326.0f, false, 17.9f, 1.66f},
    {"max",         "Max",         675, 1225, BITAIR_FAN_SILENT, 22.6f, 1377.0f, true,  19.4f, 1.79f},
};

const uint16_t BITAIR_FREQUENCY_OPTIONS[] = {400, 450, 500, 525, 550, 575, 600, 625, 650, 675, 0};
const uint16_t BITAIR_VOLTAGE_OPTIONS[]   = {1150, 1175, 1200, 1225, 1250, 0};

// Frequency/voltage pairs that released preset tables used, with the preset
// that replaces each one and the migration schema that moves them. Only
// pairs that ran as a preset in a release belong here: pre-release points can
// only be a user's own Custom setting on a released unit, and those are never
// touched. Both old pairs hash badly on this chip (about 13 % errors at
// 600/1150, 1.4 % at 525/1150), so they move whatever the stored label.
// Schema 1 (builds of main before the release) moved 525/1150 to Quiet.
// Schema 2 removed Quiet: both move to Stock, also on units that stored
// schema 1 (a hand pick there moves too).
static const struct { uint16_t mhz; uint16_t mv; const char *id; uint16_t schema; } LEGACY_PRESET_POINTS[] = {
    {600, 1150, "stock", 2},     // Stock air.1 to air.6, and Heatbit's factory setting
    {525, 1150, "stock", 2},     // Quiet air.1 to air.6
};
#define LEGACY_PRESET_POINTS_N ((int)(sizeof(LEGACY_PRESET_POINTS) / sizeof(LEGACY_PRESET_POINTS[0])))

// Preset ids that a released table had and this one doesn't, with the values
// that preset ran and its replacement. Only units that stored one of these
// pairs under the old id move; any other value keeps the user's setting.
static const struct { const char *id; uint16_t mhz; uint16_t mv; const char *to; uint16_t schema; } RETIRED_PRESET_IDS[] = {
    {"quiet", 525, 1175, "stock", 2},   // Quiet in builds of main that stored schema 1
    {"quiet", 525, 1150, "stock", 2},   // Quiet air.1 to air.6 (also a legacy pair)
};
#define RETIRED_PRESET_IDS_N ((int)(sizeof(RETIRED_PRESET_IDS) / sizeof(RETIRED_PRESET_IDS[0])))

const bitair_preset_t *bitair_preset_get(int index)
{
    return (index >= 0 && index < BITAIR_PRESET_COUNT) ? &PRESETS[index] : NULL;
}

int bitair_preset_index(const char *id)
{
    if (id == NULL) return -2;
    if (strcmp(id, "custom") == 0) return BITAIR_PRESET_CUSTOM;
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        if (strcmp(id, PRESETS[i].id) == 0) return i;
    }
    return -2;
}

bool bitair_preset_id_valid(const char *id)
{
    return bitair_preset_index(id) >= BITAIR_PRESET_CUSTOM;
}

int bitair_preset_match(float frequency_mhz, uint16_t core_voltage_mv)
{
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        float d = frequency_mhz - (float)PRESETS[i].frequency_mhz;
        if (d > -0.5f && d < 0.5f && core_voltage_mv == PRESETS[i].core_voltage_mv) {
            return i;
        }
    }
    return BITAIR_PRESET_CUSTOM;
}

int bitair_preset_legacy_match(float frequency_mhz, uint16_t core_voltage_mv, uint16_t done_schema)
{
    for (int i = 0; i < LEGACY_PRESET_POINTS_N; i++) {
        if (done_schema >= LEGACY_PRESET_POINTS[i].schema) continue;   // migrated before
        float d = frequency_mhz - (float)LEGACY_PRESET_POINTS[i].mhz;
        if (d > -0.5f && d < 0.5f && core_voltage_mv == LEGACY_PRESET_POINTS[i].mv) {
            return bitair_preset_index(LEGACY_PRESET_POINTS[i].id);
        }
    }
    return BITAIR_PRESET_CUSTOM;
}

int bitair_preset_retired_match(const char *stored_id, bool core_settings_stored, float frequency_mhz,
                                uint16_t core_voltage_mv, uint16_t done_schema)
{
    if (stored_id == NULL) return BITAIR_PRESET_CUSTOM;
    for (int i = 0; i < RETIRED_PRESET_IDS_N; i++) {
        if (done_schema >= RETIRED_PRESET_IDS[i].schema) continue;   // migrated before
        if (strcmp(stored_id, RETIRED_PRESET_IDS[i].id) != 0) continue;
        float d = frequency_mhz - (float)RETIRED_PRESET_IDS[i].mhz;
        if (!core_settings_stored || (d > -0.5f && d < 0.5f && core_voltage_mv == RETIRED_PRESET_IDS[i].mv)) {
            return bitair_preset_index(RETIRED_PRESET_IDS[i].to);
        }
    }
    return BITAIR_PRESET_CUSTOM;
}

bitair_preset_boot_t bitair_preset_boot_resolve(const char *stored_id, bool core_settings_stored, uint16_t done_schema,
                                                float frequency_mhz, uint16_t core_voltage_mv, int *out_idx)
{
    int idx = stored_id != NULL ? bitair_preset_index(stored_id) : -2;
    int match = bitair_preset_match(frequency_mhz, core_voltage_mv);
    int legacy = bitair_preset_legacy_match(frequency_mhz, core_voltage_mv, done_schema);
    int retired = bitair_preset_retired_match(stored_id, core_settings_stored, frequency_mhz, core_voltage_mv, done_schema);
    bitair_preset_boot_t act = BITAIR_PRESET_BOOT_KEEP;
    int out = BITAIR_PRESET_CUSTOM;
    if (retired >= 0) {
        // Once per migration schema: a removed preset (Quiet) on its own
        // values moves to its replacement (Stock), with that preset's id.
        out = retired;
        act = BITAIR_PRESET_BOOT_APPLY;
    } else if (!core_settings_stored && (stored_id == NULL || idx >= 0)) {
        // Nothing stored (a new install): Stock. A stored preset whose values
        // were never written gets them.
        out = idx >= 0 ? idx : bitair_preset_index(BITAIR_PRESET_DEFAULT_ID);
        act = BITAIR_PRESET_BOOT_APPLY;
    } else if (legacy >= 0) {
        // Once per migration schema: a released old preset pair, whatever
        // the label, moves to today's values of that preset.
        out = legacy;
        act = BITAIR_PRESET_BOOT_APPLY;
    } else if (idx >= 0) {
        // A stored preset: nothing to do when its values match. Otherwise the
        // values were changed (by hand, or by overheat recovery) and a restart
        // came before the id was rewritten: keep them, as Custom. A boot never
        // raises a setting.
        out = match == idx ? idx : BITAIR_PRESET_CUSTOM;
        act = match == idx ? BITAIR_PRESET_BOOT_KEEP : BITAIR_PRESET_BOOT_SET_CUSTOM;
    } else if (idx == BITAIR_PRESET_CUSTOM) {
        // Apart from the two old pairs above, Custom stays Custom, also
        // when the values equal a preset or the recovery point.
        out = BITAIR_PRESET_CUSTOM;
        act = BITAIR_PRESET_BOOT_KEEP;
    } else {
        // Unset or unknown id with the user's own values: keep them, as Custom.
        out = BITAIR_PRESET_CUSTOM;
        act = BITAIR_PRESET_BOOT_SET_CUSTOM;
    }
    if (out_idx) *out_idx = out;
    return act;
}

bool bitair_fw_foreign_between(const char *prev_fp, const char *current_fp, const char *seen_fp)
{
    if (prev_fp == NULL || prev_fp[0] == '\0') return false;   // nothing recorded (new install, custom www reset)
    if (seen_fp == NULL || seen_fp[0] == '\0') return false;   // no marker-aware build ran before
    if (current_fp != NULL && strcmp(prev_fp, current_fp) == 0) return false;   // same build again
    return strcmp(prev_fp, seen_fp) != 0;
}

bool bitair_fw_foreign_emptied(const char *prev_fp, const char *seen_fp, const char *kept_fp)
{
    if (prev_fp != NULL && prev_fp[0] != '\0') return false;   // bitair_fw_foreign_between decides
    if (seen_fp == NULL || seen_fp[0] == '\0') return false;   // no marker-aware build ran before
    return kept_fp != NULL && strcmp(kept_fp, seen_fp) == 0;
}

bitair_preset_schema_when_t bitair_preset_schema_when(uint16_t done_schema, bool trial_pending)
{
    if (done_schema >= BITAIR_PRESET_MIGRATION_SCHEMA) return BITAIR_PRESET_SCHEMA_NONE;
    return trial_pending ? BITAIR_PRESET_SCHEMA_ON_COMMIT : BITAIR_PRESET_SCHEMA_NOW;
}

void bitair_mig_marker_step(bitair_mig_step_t step, const bitair_mig_in_t *in, bitair_mig_state_t *st,
                            bitair_mig_out_t *out)
{
    memset(out, 0, sizeof(*out));
    switch (step) {
        case BITAIR_MIG_LINEAGE: {
            st->foreign = bitair_fw_foreign_between(in->prev_fp, in->current_fp, in->seen_fp) ||
                          bitair_fw_foreign_emptied(in->prev_fp, in->seen_fp, in->kept_fp);
            if (st->foreign && in->stored_schema != 0) {
                out->write_schema = true;
                out->schema = 0;
            }
            const char *cur = in->current_fp;
            out->write_fw = cur != NULL && cur[0] != '\0' && (in->seen_fp == NULL || strcmp(in->seen_fp, cur) != 0);
            out->write_kept = cur != NULL && cur[0] != '\0' && (in->kept_fp == NULL || strcmp(in->kept_fp, cur) != 0);
            break;
        }
        case BITAIR_MIG_BOOT:
            out->boot_schema = st->foreign ? 0 : in->stored_schema;
            out->store = bitair_preset_schema_when(out->boot_schema, in->trial_pending);
            if (out->store == BITAIR_PRESET_SCHEMA_NOW) {
                out->write_schema = true;
                out->schema = BITAIR_PRESET_MIGRATION_SCHEMA;
            } else if (out->store == BITAIR_PRESET_SCHEMA_ON_COMMIT) {
                st->on_commit = true;
            }
            break;
        case BITAIR_MIG_POLL:
            if (st->on_commit && !in->trial_pending) {
                st->on_commit = false;
                out->write_schema = true;
                out->schema = BITAIR_PRESET_MIGRATION_SCHEMA;
            }
            break;
        default:
            break;
    }
}

static _Atomic int s_preset_pick = BITAIR_PRESET_CUSTOM;

void bitair_preset_pick(const char *id)
{
    atomic_store(&s_preset_pick, bitair_preset_index(id));
}

int bitair_preset_pick_take(void)
{
    return atomic_exchange(&s_preset_pick, BITAIR_PRESET_CUSTOM);
}

void bitair_preset_poll_decide(bool id_stored, const char *id, const char *seen, float frequency_mhz,
                               uint16_t core_voltage_mv, bool settled, int picked, bitair_preset_poll_t *out)
{
    memset(out, 0, sizeof(*out));
    if (bitair_preset_get(picked) != NULL) {
        out->apply = true;
        out->active = picked;
        out->set_active = true;
        return;
    }
    out->active = BITAIR_PRESET_CUSTOM;
    // A missing key reads as the default: not a choice, never applied.
    if (!id_stored || id == NULL) return;
    int idx = bitair_preset_index(id);
    if (seen == NULL || strcmp(id, seen) != 0) {
        out->update_seen = true;
        if (idx >= 0) {
            out->apply = true;
            out->active = idx;
            out->set_active = true;
            return;
        }
    }
    int match = bitair_preset_match(frequency_mhz, core_voltage_mv);
    if (idx >= 0 && match != idx) {
        // Frequency or voltage changed outside the preset (by hand, or by the
        // overheat protection): the preset no longer applies.
        if (settled) {
            out->to_custom = true;
            out->set_active = true;
        }
        return;
    }
    out->active = idx >= 0 ? idx : BITAIR_PRESET_CUSTOM;
    out->set_active = true;
}

bool bitair_core_pair_beyond_spec(float frequency_mhz, uint16_t core_voltage_mv)
{
    const bitair_preset_t *max = &PRESETS[BITAIR_PRESET_COUNT - 1];
    if (!(frequency_mhz > 0.0f) || core_voltage_mv == 0) return false;
    if (frequency_mhz > (float)max->frequency_mhz + 0.5f) return true;
    float v = (float)core_voltage_mv / 1150.0f;
    float core_w = BITAIR_STOCK_REF_CORE_W * (frequency_mhz / 600.0f) * v * v;
    return core_w > BITAIR_SPEC_CHIP_W;
}

bool bitair_core_patch_needs_ack(float cur_mhz, uint16_t cur_mv, bool has_mhz, float new_mhz, bool has_mv,
                                 uint16_t new_mv)
{
    if (!has_mhz && !has_mv) return false;
    float f = has_mhz ? new_mhz : cur_mhz;
    uint16_t v = has_mv ? new_mv : cur_mv;
    float d = f - cur_mhz;
    if (d > -0.5f && d < 0.5f && v == cur_mv) return false;   // unchanged
    return bitair_core_pair_beyond_spec(f, v);
}

bool bitair_preset_freq_first(float current_mhz, float new_mhz)
{
    return new_mhz < current_mhz;
}

bool bitair_overheat_recovery_setting(float mhz, uint16_t mv, float *out_mhz, uint16_t *out_mv)
{
    // The recovery point is a ceiling for each value on its own: recovery
    // lowers the frequency before the voltage (bitair_overheat_recovery writes
    // the frequency first) and never raises either.
    float f = mhz;
    uint16_t v = mv;
    if (!(mhz > 0.0f) || mhz > (float)BITAIR_RECOVERY_MHZ) f = (float)BITAIR_RECOVERY_MHZ;
    if (v > BITAIR_RECOVERY_MV) v = BITAIR_RECOVERY_MV;
    if (out_mhz) *out_mhz = f;
    if (out_mv) *out_mv = v;
    return f != mhz || v != mv;
}

float bitair_ramp_next_mhz(float current_mhz, float target_mhz, float max_step_mhz)
{
    if (!(max_step_mhz > 0.0f) || !(current_mhz > 0.0f)) return target_mhz;
    float d = target_mhz - current_mhz;
    if (d > max_step_mhz) return current_mhz + max_step_mhz;
    if (d < -max_step_mhz) return current_mhz - max_step_mhz;
    return target_mhz;
}

static _Atomic int s_boot_init = BITAIR_BOOT_INIT_PENDING;
static _Atomic bool s_boot_stopped;

bool bitair_boot_init_begin(void)
{
    int expected = BITAIR_BOOT_INIT_PENDING;
    if (atomic_compare_exchange_strong(&s_boot_init, &expected, BITAIR_BOOT_INIT_APP)) return true;
    return expected != BITAIR_BOOT_INIT_LOOP;
}

void bitair_boot_init_end(void)
{
    int expected = BITAIR_BOOT_INIT_APP;
    atomic_compare_exchange_strong(&s_boot_init, &expected, BITAIR_BOOT_INIT_DONE);
}

bool bitair_boot_init_loop_may_start(void)
{
    int expected = BITAIR_BOOT_INIT_PENDING;
    if (atomic_compare_exchange_strong(&s_boot_init, &expected, BITAIR_BOOT_INIT_LOOP)) return true;
    return expected != BITAIR_BOOT_INIT_APP;
}

void bitair_boot_init_note_stop(void)
{
    if (atomic_load(&s_boot_init) == BITAIR_BOOT_INIT_APP) atomic_store(&s_boot_stopped, true);
}

bool bitair_boot_init_stopped(void)
{
    return atomic_load(&s_boot_stopped);
}

bool bitair_boot_init_app_busy(void)
{
    return atomic_load(&s_boot_init) == BITAIR_BOOT_INIT_APP;
}

bitair_boot_init_t bitair_boot_init_state(void)
{
    return (bitair_boot_init_t)atomic_load(&s_boot_init);
}

void bitair_boot_init_reset(void)
{
    atomic_store(&s_boot_init, BITAIR_BOOT_INIT_PENDING);
    atomic_store(&s_boot_stopped, false);
}

const char *bitair_step_reason_name(bitair_step_reason_t reason)
{
    switch (reason) {
        case BITAIR_STEP_CHIP_TEMP: return "chip-temp";
        case BITAIR_STEP_VR_TEMP:   return "vr-temp";
        case BITAIR_STEP_POWER:     return "power";
        case BITAIR_STEP_NONE:
        default:                    return "none";
    }
}

static bool temp_valid(float t)
{
    return t > 0.0f && t < 127.0f;
}

// ---------------------------------------------------------------------------
// Gradual thermal step-down (see bitair_logic.h)
// ---------------------------------------------------------------------------
// Measured on one unit, 10 min per point on fan Light: 525 MHz is cleanest at
// 1175 mV (1150 mV gave 1.4 % errors), 600 MHz needs 1200 mV (1150 mV gave
// about 13 % errors), 650 MHz runs clean at 1200 mV and 675 MHz at 1225 mV.
// The points equal the presets (a host test keeps them in step).
static const struct { float mhz; float mv; } CURVE[] = {
    {525.0f, 1175.0f}, {600.0f, 1200.0f}, {650.0f, 1200.0f}, {675.0f, 1225.0f},
};
#define CURVE_N ((int)(sizeof(CURVE) / sizeof(CURVE[0])))

uint16_t bitair_curve_mv(float mhz)
{
    float mv;
    if (!(mhz > CURVE[0].mhz)) {
        mv = CURVE[0].mv;
    } else if (mhz >= CURVE[CURVE_N - 1].mhz) {
        // Beyond the measured range: continue the last segment's slope.
        const float slope = (CURVE[CURVE_N - 1].mv - CURVE[CURVE_N - 2].mv) / (CURVE[CURVE_N - 1].mhz - CURVE[CURVE_N - 2].mhz);
        mv = CURVE[CURVE_N - 1].mv + (mhz - CURVE[CURVE_N - 1].mhz) * slope;
    } else {
        int i = 1;
        while (i < CURVE_N - 1 && mhz > CURVE[i].mhz) i++;
        float t = (mhz - CURVE[i - 1].mhz) / (CURVE[i].mhz - CURVE[i - 1].mhz);
        mv = CURVE[i - 1].mv + t * (CURVE[i].mv - CURVE[i - 1].mv);
    }
    return (uint16_t)(5 * (int)floorf(mv / 5.0f + 0.5f));
}

void bitair_thermal_init(bitair_thermal_t *t)
{
    memset(t, 0, sizeof(*t));
}

float bitair_thermal_chip_limit(float requested_c)
{
    // Lower only: never above the default, never below the minimum. A missing
    // or invalid value means the default.
    if (!(requested_c > 0.0f) || requested_c > BITAIR_STEP_CHIP_TEMP_C) return BITAIR_STEP_CHIP_TEMP_C;
    if (requested_c < BITAIR_STEP_CHIP_MIN_C) return BITAIR_STEP_CHIP_MIN_C;
    return requested_c;
}

float bitair_thermal_effective_mhz(const bitair_thermal_t *t, float req_mhz)
{
    return (t->cap_mhz > 0.0f && req_mhz > t->cap_mhz) ? t->cap_mhz : req_mhz;
}

uint16_t bitair_thermal_effective_mv(const bitair_thermal_t *t, float req_mhz, uint16_t req_mv)
{
    if (!(t->cap_mhz > 0.0f && req_mhz > t->cap_mhz)) return req_mv;
    uint16_t c = bitair_curve_mv(t->cap_mhz);
    return c < req_mv ? c : req_mv;
}

const char *bitair_thermal_event_name(bitair_thermal_event_t ev)
{
    switch (ev) {
        case BITAIR_THERMAL_EV_STEP:    return "step-down";
        case BITAIR_THERMAL_EV_FLOOR:   return "floor";
        case BITAIR_THERMAL_EV_RELEASE: return "step-up";
        case BITAIR_THERMAL_EV_CLEARED: return "cleared";
        case BITAIR_THERMAL_EV_NONE:
        default:                        return "none";
    }
}

static void thermal_clear(bitair_thermal_t *t)
{
    t->cap_mhz = 0.0f;
    t->reason = BITAIR_STEP_NONE;
    t->at_floor = false;
    t->below_since_us = 0;
}

bitair_thermal_event_t bitair_thermal_update(bitair_thermal_t *t, const bitair_thermal_in_t *in)
{
    const int64_t now = in->now_us;
    if (!in->enabled) {
        t->over_since_us = 0;
        if (t->cap_mhz > 0.0f) {
            thermal_clear(t);
            t->last_change_us = now;
            return BITAIR_THERMAL_EV_CLEARED;
        }
        return BITAIR_THERMAL_EV_NONE;
    }
    if (t->cap_mhz > 0.0f && t->cap_mhz >= in->req_mhz) {
        // The setting is now at or below the cap: nothing left to limit.
        thermal_clear(t);
        t->last_change_us = now;
        return BITAIR_THERMAL_EV_CLEARED;
    }
    if (!in->running) {
        // Paused or not hashing: keep the cap, restart the timers on resume.
        t->over_since_us = 0;
        t->below_since_us = 0;
        return BITAIR_THERMAL_EV_NONE;
    }

    const float chip_limit = bitair_thermal_chip_limit(in->chip_limit_c);
    bitair_step_reason_t why = BITAIR_STEP_NONE;
    if (temp_valid(in->chip_temp) && in->chip_temp >= chip_limit) {
        why = BITAIR_STEP_CHIP_TEMP;
    } else if (temp_valid(in->vr_temp) && in->vr_temp >= BITAIR_STEP_VR_TEMP_C) {
        why = BITAIR_STEP_VR_TEMP;
    }

    if (why != BITAIR_STEP_NONE) {
        t->below_since_us = 0;
        if (t->over_since_us == 0) t->over_since_us = now;
        if (now - t->over_since_us < BITAIR_STEP_HOLD_US) return BITAIR_THERMAL_EV_NONE;
        if (t->last_change_us != 0 && now - t->last_change_us < BITAIR_STEP_RECHECK_US) return BITAIR_THERMAL_EV_NONE;
        float cur = in->eff_mhz > 0.0f && in->eff_mhz < in->req_mhz ? in->eff_mhz : in->req_mhz;
        if (t->cap_mhz > 0.0f && t->cap_mhz < cur) cur = t->cap_mhz;
        float next = cur - BITAIR_STEP_MHZ;
        if (next < BITAIR_STEP_FLOOR_MHZ) next = BITAIR_STEP_FLOOR_MHZ;
        if (next >= cur) {
            // At the floor already: hold here, the overheat protection is the last resort.
            if (!t->at_floor) {
                t->at_floor = true;
                t->reason = why;
                t->last_change_us = now;
                return BITAIR_THERMAL_EV_FLOOR;
            }
            return BITAIR_THERMAL_EV_NONE;
        }
        t->cap_mhz = next;
        t->reason = why;
        t->at_floor = next <= BITAIR_STEP_FLOOR_MHZ;
        t->steps++;
        t->last_change_us = now;
        return BITAIR_THERMAL_EV_STEP;
    }

    t->over_since_us = 0;
    if (t->cap_mhz <= 0.0f) {
        // A floor hold without a cap of our own (the fuse limiter was at the
        // floor) ends once nothing is over a limit.
        t->at_floor = false;
        return BITAIR_THERMAL_EV_NONE;
    }

    bool cool = temp_valid(in->chip_temp) && in->chip_temp < chip_limit - BITAIR_STEP_RECOVER_MARGIN_C &&
                (!temp_valid(in->vr_temp) || in->vr_temp < BITAIR_STEP_VR_TEMP_C - BITAIR_STEP_RECOVER_MARGIN_C) &&
                (in->power_limit_w <= 0.0f || in->core_power_w < in->power_limit_w - BITAIR_STEP_POWER_MARGIN_W);
    if (!cool) {
        // Between the recovery and the step-down thresholds: hold.
        t->below_since_us = 0;
        return BITAIR_THERMAL_EV_NONE;
    }
    if (t->below_since_us == 0) t->below_since_us = now;
    if (now - t->below_since_us < BITAIR_STEP_RECOVER_US || now - t->last_change_us < BITAIR_STEP_RECOVER_US) {
        return BITAIR_THERMAL_EV_NONE;
    }
    t->cap_mhz += BITAIR_STEP_MHZ;
    t->at_floor = false;
    t->releases++;
    t->last_change_us = now;
    t->below_since_us = now;
    if (t->cap_mhz >= in->req_mhz) {
        thermal_clear(t);
    }
    return BITAIR_THERMAL_EV_RELEASE;
}

// ---------------------------------------------------------------------------
// Purifier Off: pause mining, cool down at Light, then stop the fan
// ---------------------------------------------------------------------------
void bitair_off_init(bitair_off_t *s)
{
    memset(s, 0, sizeof(*s));
    s->phase = BITAIR_OFF_NONE;
    s->last_chip = -1.0f;
    s->last_vr = -1.0f;
}

const char *bitair_off_phase_name(bitair_off_phase_t phase)
{
    switch (phase) {
        case BITAIR_OFF_COOLDOWN: return "cooldown";
        case BITAIR_OFF_STOPPED:  return "off";
        case BITAIR_OFF_NONE:
        default:                  return "none";
    }
}

static void off_start_cooldown(bitair_off_t *s, int64_t now_us)
{
    s->phase = BITAIR_OFF_COOLDOWN;
    s->since_us = now_us;
}

bitair_off_action_t bitair_off_update(bitair_off_t *s, const bitair_off_in_t *in, bitair_off_event_t *event)
{
    bitair_off_event_t ev = BITAIR_OFF_EV_NONE;
    bitair_off_action_t act = BITAIR_OFF_ACT_NONE;

    if (!in->mode_off) {
        if (s->phase != BITAIR_OFF_NONE) {
            // Release only our own pause. A pause from the API, the app link or
            // the pool switch stays with its owner.
            if (s->we_paused && in->mining_paused && !in->keep_paused) {
                act = BITAIR_OFF_ACT_RESUME;
            }
            bitair_off_init(s);
            ev = BITAIR_OFF_EV_EXIT;
        }
        if (event) *event = ev;
        return act;
    }

    if (s->phase == BITAIR_OFF_NONE) {
        bitair_off_init(s);
        off_start_cooldown(s, in->now_us);
        ev = BITAIR_OFF_EV_ENTER;
    } else if (s->phase == BITAIR_OFF_STOPPED && in->asic_hashing) {
        // Someone released the pause and the ASIC came back: cool down again.
        off_start_cooldown(s, in->now_us);
        ev = BITAIR_OFF_EV_REHEAT;
    }

    // Off keeps mining paused. Re-assert when another owner released its pause.
    if (!in->mining_paused) {
        act = BITAIR_OFF_ACT_PAUSE;
        s->we_paused = true;
    }

    // The chip diode is only valid while the ASIC is initialized. The
    // regulator sensor stays readable with the core rail off.
    if (in->asic_hashing && temp_valid(in->chip_temp)) {
        s->last_chip = in->chip_temp;
    }
    if (temp_valid(in->vr_temp)) {
        s->last_vr = in->vr_temp;
    }

    if (s->phase == BITAIR_OFF_COOLDOWN) {
        int64_t elapsed = in->now_us - s->since_us;
        bool chip_ok = !(s->last_chip > 0.0f) || s->last_chip < BITAIR_OFF_CHIP_COOL_C;
        bool vr_ok = !(s->last_vr > 0.0f) || s->last_vr < BITAIR_OFF_VR_COOL_C;
        bool cooled = elapsed >= BITAIR_OFF_MIN_COOL_US && !in->asic_hashing && chip_ok && vr_ok;
        // After 3 min the chip counts as cool (its diode is unreadable), but
        // the fan keeps going while the regulator still reads hot, up to the
        // hard limit.
        bool chip_timeout = elapsed >= BITAIR_OFF_MAX_COOL_US && !in->asic_hashing && vr_ok;
        if (cooled || chip_timeout || elapsed >= BITAIR_OFF_VR_MAX_COOL_US) {
            s->phase = BITAIR_OFF_STOPPED;
            ev = BITAIR_OFF_EV_COOLED;
        }
    }

    if (event) *event = ev;
    return act;
}

uint8_t bitair_off_fan_floor(uint8_t reg, const bitair_off_t *s, bool *raised)
{
    bool r = s != NULL && s->phase == BITAIR_OFF_COOLDOWN && reg < BITAIR_FAN_REG_SILENT;
    if (raised) *raised = r;
    return r ? BITAIR_FAN_REG_SILENT : cap_reg(reg);
}

uint8_t bitair_trip_fan_floor(uint8_t reg, bool tripped, const bitair_off_t *off, bool *raised)
{
    bool stopped = off != NULL && off->phase == BITAIR_OFF_STOPPED;
    bool r = tripped && !stopped && reg < BITAIR_FAN_REG_AUTO;
    if (raised) *raised = r;
    return r ? BITAIR_FAN_REG_AUTO : reg;
}

// ---------------------------------------------------------------------------
// Air quality
// ---------------------------------------------------------------------------
bitair_air_quality_t bitair_air_quality(float tvoc_mg_m3, int co2_ppm)
{
    if (tvoc_mg_m3 < 0.0f || co2_ppm < 0) {
        return BITAIR_AQ_UNKNOWN;
    }
    if (tvoc_mg_m3 <= 0.299f && co2_ppm <= 599) return BITAIR_AQ_GOOD;
    if (tvoc_mg_m3 > 1.2f || co2_ppm > 1500) return BITAIR_AQ_POOR;
    if (tvoc_mg_m3 > 0.6f || co2_ppm > 1000) return BITAIR_AQ_FAIR;
    return BITAIR_AQ_MODERATE;
}

const char *bitair_air_quality_name(bitair_air_quality_t q)
{
    switch (q) {
        case BITAIR_AQ_GOOD:     return "good";
        case BITAIR_AQ_MODERATE: return "moderate";
        case BITAIR_AQ_FAIR:     return "fair";
        case BITAIR_AQ_POOR:     return "poor";
        case BITAIR_AQ_UNKNOWN:
        default:                 return "unknown";
    }
}

// ---------------------------------------------------------------------------
// Filter estimate
// ---------------------------------------------------------------------------
double bitair_filter_add_hours(double used_hours, uint8_t fan_reg, double elapsed_s)
{
    if (elapsed_s <= 0.0 || fan_reg == 0) {
        return used_hours;
    }
    if (fan_reg > BITAIR_FAN_REG_MAX) fan_reg = BITAIR_FAN_REG_MAX;
    double weight = (double)fan_reg / (double)BITAIR_FAN_REG_MAX;
    return used_hours + weight * elapsed_s / 3600.0;
}

float bitair_filter_remaining_percent(double used_hours, uint16_t life_hours)
{
    if (life_hours == 0) return 0.0f;
    double r = 100.0 * (1.0 - used_hours / (double)life_hours);
    if (r < 0.0) r = 0.0;
    if (r > 100.0) r = 100.0;
    return (float)r;
}
