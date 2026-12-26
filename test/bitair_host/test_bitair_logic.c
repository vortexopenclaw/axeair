// Host-side unit tests for main/bitair/bitair_logic.c (no ESP-IDF needed).
// Build & run: test/bitair_host/run.sh
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "bitair_logic.h"

static int failures = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(fabsf((float)(a) - (float)(b)) <= (eps))

static void test_mode_names(void)
{
    const char *names[] = {"off", "silent", "auto", "turbo", "manual", "autotemp"};
    for (int i = 0; i < 6; i++) {
        CHECK(bitair_fan_mode_from_name(names[i]) == (bitair_fan_mode_t)i);
        CHECK(strcmp(bitair_fan_mode_name((bitair_fan_mode_t)i), names[i]) == 0);
        CHECK(bitair_fan_mode_name_valid(names[i]));
    }
    CHECK(!bitair_fan_mode_name_valid("light"));
    CHECK(!bitair_fan_mode_name_valid(""));
    CHECK(!bitair_fan_mode_name_valid(NULL));
    CHECK(strcmp(bitair_fan_mode_name(BITAIR_FAN_UNKNOWN), "unknown") == 0);
}

static void test_mode_regs(void)
{
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_OFF, 0, -1, 60) == 0x00);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_SILENT, 0, -1, 60) == 0x17);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_AUTO, 0, -1, 60) == 0x23);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_TURBO, 0, -1, 60) == 0x2F);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_UNKNOWN, 0, -1, 60) == 0x23);
    // manual: percent of full PWM, capped at 75 % (= 0x2F)
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_MANUAL, 0, -1, 60) == 0);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_MANUAL, 50, -1, 60) == 32);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_MANUAL, 75, -1, 60) == 0x2F);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_MANUAL, 100, -1, 60) == 0x2F);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_MANUAL, 65535, -1, 60) == 0x2F);
    // autotemp ramp
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_AUTOTEMP, 0, -1, 60) == 0x17);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_AUTOTEMP, 0, 40, 60) == 0x17);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_AUTOTEMP, 0, 55, 60) == 0x23);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_AUTOTEMP, 0, 60, 60) == 0x2F);
    CHECK(bitair_fan_reg_for_mode(BITAIR_FAN_AUTOTEMP, 0, 200, 60) == 0x2F);
}

static void test_cap_exhaustive(void)
{
    // No combination of inputs may ever produce a register above 0x2F.
    float temps[] = {-1, 0, 20, 50, 61.9f, 62, 64.9f, 65, 80, 127.75f, NAN};
    for (int m = 0; m <= BITAIR_FAN_UNKNOWN; m++)
        for (int pct = 0; pct <= 200; pct += 5)
            for (unsigned t = 0; t < sizeof(temps) / sizeof(temps[0]); t++)
                for (int flags = 0; flags < 32; flags++) {
                    bool latch = flags & 16;
                    bitair_fan_reason_t r;
                    uint8_t req = bitair_fan_reg_for_mode((bitair_fan_mode_t)m, pct, temps[t], 60);
                    CHECK(req <= 0x2F);
                    uint8_t reg = bitair_fan_apply_safety(req, flags & 1, flags & 2, temps[t], flags & 4, flags & 8, &latch, &r);
                    CHECK(reg <= 0x2F);
                    if (flags & 3) CHECK(reg >= 0x17); // powered or hashing: never below silent
                }
    // raw out-of-range request is capped too
    bitair_fan_reason_t r;
    bool latch = false;
    CHECK(bitair_fan_apply_safety(63, false, false, -1, false, false, &latch, &r) == 0x2F);
    CHECK(bitair_fan_apply_safety(255, false, false, -1, false, false, &latch, &r) == 0x2F);
}

static void test_safety(void)
{
    bool latch = false;
    bitair_fan_reason_t r;
    // idle: off allowed
    CHECK(bitair_fan_apply_safety(0x00, false, false, -1, false, false, &latch, &r) == 0x00 && r == BITAIR_FAN_REASON_NONE);
    // ASIC rail up (before init): min silent
    CHECK(bitair_fan_apply_safety(0x00, true, false, -1, false, false, &latch, &r) == 0x17 && r == BITAIR_FAN_REASON_MINING_MIN);
    // hashing, cool: min silent, silent/auto untouched
    CHECK(bitair_fan_apply_safety(0x00, true, true, 50, false, false, &latch, &r) == 0x17);
    CHECK(bitair_fan_apply_safety(0x23, true, true, 50, false, false, &latch, &r) == 0x23 && r == BITAIR_FAN_REASON_NONE);
    // 65 C -> turbo, hysteresis until < 62 C
    CHECK(bitair_fan_apply_safety(0x17, true, true, 65, false, false, &latch, &r) == 0x2F && r == BITAIR_FAN_REASON_TEMP && latch);
    CHECK(bitair_fan_apply_safety(0x17, true, true, 63, false, false, &latch, &r) == 0x2F && latch);
    CHECK(bitair_fan_apply_safety(0x17, true, true, 61.5f, false, false, &latch, &r) == 0x17 && !latch);
    // hashing with unknown temperature: turbo only after the grace period
    CHECK(bitair_fan_apply_safety(0x17, true, true, -1, false, false, &latch, &r) == 0x17);
    CHECK(bitair_fan_apply_safety(0x17, true, true, -1, true, false, &latch, &r) == 0x2F && r == BITAIR_FAN_REASON_TEMP_UNKNOWN);
    // diode fault code while hashing counts as hot (fail-safe)
    latch = false;
    CHECK(bitair_fan_apply_safety(0x00, true, true, 127.75f, false, false, &latch, &r) == 0x2F);
    // overheat safe mode, ASIC off: still turbo
    latch = false;
    CHECK(bitair_fan_apply_safety(0x00, false, false, -1, false, true, &latch, &r) == 0x2F && r == BITAIR_FAN_REASON_OVERHEAT);
    // ASIC stopped: latch released, off allowed again
    latch = true;
    CHECK(bitair_fan_apply_safety(0x00, false, false, -1, false, false, &latch, &r) == 0x00 && !latch);
    CHECK_NEAR(bitair_fan_reg_to_percent(0x2F), 74.6f, 0.05f);
}

static void test_duty_classify(void)
{
    CHECK(bitair_classify_duty(0) == BITAIR_FAN_OFF);
    CHECK(bitair_classify_duty(24.9f) == BITAIR_FAN_OFF);
    CHECK(bitair_classify_duty(25) == BITAIR_FAN_SILENT);
    CHECK(bitair_classify_duty(65) == BITAIR_FAN_SILENT);
    CHECK(bitair_classify_duty(65.1f) == BITAIR_FAN_AUTO);
    CHECK(bitair_classify_duty(85) == BITAIR_FAN_AUTO);
    CHECK(bitair_classify_duty(85.1f) == BITAIR_FAN_TURBO);
    CHECK(bitair_classify_duty(100) == BITAIR_FAN_TURBO);
}

// Synthesize edges of a PWM signal at 240 ticks/us
static int synth(uint32_t *t, uint8_t *lvl, int max, float period_us, float duty, uint32_t start)
{
    const uint32_t tpu = 240;
    uint32_t hi = (uint32_t)(period_us * duty / 100.0f * tpu), lo = (uint32_t)(period_us * tpu) - hi;
    uint32_t now = start;
    int n = 0;
    while (n + 1 < max) {
        t[n] = now; lvl[n] = 1; n++; now += hi;
        t[n] = now; lvl[n] = 0; n++; now += lo;
    }
    return n;
}

static void test_duty_from_edges(void)
{
    uint32_t t[96];
    uint8_t lvl[96];
    float duty, period;
    float duties[] = {10, 30, 50, 70, 80, 90};
    for (unsigned i = 0; i < sizeof(duties) / sizeof(duties[0]); i++) {
        int n = synth(t, lvl, 96, 48.0f, duties[i], 0xFFFFF000u); // also crosses the 32-bit wrap
        CHECK(bitair_duty_from_edges(t, lvl, n, 240, &duty, &period));
        CHECK_NEAR(duty, duties[i], 0.5f);
        CHECK_NEAR(period, 48.0f, 0.5f);
    }
    // too few edges -> static
    CHECK(!bitair_duty_from_edges(t, lvl, 3, 240, &duty, &period));
    // pulses too short to read a level: majority fallback
    for (int i = 0; i < 20; i++) { t[i] = i * 100; lvl[i] = 0; }
    CHECK(bitair_duty_from_edges(t, lvl, 20, 240, &duty, &period));
    CHECK(bitair_classify_duty(duty) == BITAIR_FAN_OFF);
    for (int i = 0; i < 20; i++) lvl[i] = 1;
    CHECK(bitair_duty_from_edges(t, lvl, 20, 240, &duty, &period));
    CHECK(bitair_classify_duty(duty) == BITAIR_FAN_TURBO);
}

static void test_debounce(void)
{
    bitair_input_debounce_t d;
    bitair_input_debounce_init(&d);
    int ev_base = 0, ev_change = 0;
    for (int i = 0; i < 10; i++) {
        bitair_input_event_t e = bitair_input_debounce_feed(&d, BITAIR_FAN_TURBO, 5);
        if (e == BITAIR_INPUT_EVENT_BASELINE) ev_base++;
        if (e == BITAIR_INPUT_EVENT_CHANGED) ev_change++;
    }
    CHECK(ev_base == 1 && ev_change == 0 && d.accepted == BITAIR_FAN_TURBO);
    // brief transient (< 5 samples) is ignored
    for (int i = 0; i < 4; i++) CHECK(bitair_input_debounce_feed(&d, BITAIR_FAN_OFF, 5) == BITAIR_INPUT_EVENT_NONE);
    for (int i = 0; i < 5; i++) CHECK(bitair_input_debounce_feed(&d, BITAIR_FAN_TURBO, 5) == BITAIR_INPUT_EVENT_NONE);
    // sustained change fires exactly once
    ev_change = 0;
    for (int i = 0; i < 12; i++) if (bitair_input_debounce_feed(&d, BITAIR_FAN_SILENT, 5) == BITAIR_INPUT_EVENT_CHANGED) ev_change++;
    CHECK(ev_change == 1 && d.accepted == BITAIR_FAN_SILENT);
}

static void feed_all(bitair_tpm300a_parser_t *p, const uint8_t *b, int n, int *frames, bitair_tpm300a_reading_t *r)
{
    for (int i = 0; i < n; i++) if (bitair_tpm300a_feed(p, b[i], r)) (*frames)++;
}

static void make_frame(uint8_t f[9], uint16_t w1, uint16_t w2, uint16_t w3)
{
    f[0] = 0x2C; f[1] = 0xE4;
    f[2] = w1 >> 8; f[3] = w1 & 0xFF; f[4] = w2 >> 8; f[5] = w2 & 0xFF; f[6] = w3 >> 8; f[7] = w3 & 0xFF;
    uint8_t s = 0;
    for (int i = 0; i < 8; i++) s += f[i];
    f[8] = s;
}

// Purifier button changes within the 2 s rate limit are deferred, not lost.
static void test_input_apply(void)
{
    const int64_t I = 2000000;
    bitair_input_apply_t a;
    bitair_fan_mode_t out;
    bitair_input_apply_init(&a);
    // First change: written at once.
    out = BITAIR_FAN_UNKNOWN;
    CHECK(bitair_input_apply_change(&a, BITAIR_FAN_AUTO, BITAIR_FAN_SILENT, 10 * I, I, &out) == BITAIR_INPUT_APPLY_WRITE);
    CHECK(out == BITAIR_FAN_AUTO);
    // Second press 0.5 s later: deferred. The settings cache may still show the old mode.
    CHECK(bitair_input_apply_change(&a, BITAIR_FAN_TURBO, BITAIR_FAN_SILENT, 10 * I + 500000, I, &out) ==
          BITAIR_INPUT_APPLY_DEFERRED);
    CHECK(a.pending == BITAIR_FAN_TURBO);
    CHECK(bitair_input_apply_poll(&a, BITAIR_FAN_AUTO, 10 * I + 1900000, I, &out) == BITAIR_INPUT_APPLY_NONE);
    // After the interval: the deferred change is written (cache now shows our own write).
    out = BITAIR_FAN_UNKNOWN;
    CHECK(bitair_input_apply_poll(&a, BITAIR_FAN_AUTO, 11 * I, I, &out) == BITAIR_INPUT_APPLY_WRITE);
    CHECK(out == BITAIR_FAN_TURBO && a.pending == BITAIR_FAN_UNKNOWN);
    CHECK(bitair_input_apply_poll(&a, BITAIR_FAN_TURBO, 12 * I, I, &out) == BITAIR_INPUT_APPLY_NONE);
    // The cache still lagging at the base value also counts as unchanged.
    bitair_input_apply_init(&a);
    bitair_input_apply_change(&a, BITAIR_FAN_AUTO, BITAIR_FAN_SILENT, 10 * I, I, &out);
    bitair_input_apply_change(&a, BITAIR_FAN_TURBO, BITAIR_FAN_SILENT, 10 * I + 100000, I, &out);
    out = BITAIR_FAN_UNKNOWN;
    CHECK(bitair_input_apply_poll(&a, BITAIR_FAN_SILENT, 11 * I, I, &out) == BITAIR_INPUT_APPLY_WRITE && out == BITAIR_FAN_TURBO);
    // Three quick presses: the newest one wins, the base stays the first one.
    bitair_input_apply_init(&a);
    bitair_input_apply_change(&a, BITAIR_FAN_AUTO, BITAIR_FAN_SILENT, 10 * I, I, &out);
    bitair_input_apply_change(&a, BITAIR_FAN_TURBO, BITAIR_FAN_SILENT, 10 * I + 300000, I, &out);
    bitair_input_apply_change(&a, BITAIR_FAN_OFF, BITAIR_FAN_AUTO, 10 * I + 600000, I, &out);
    CHECK(a.base == BITAIR_FAN_SILENT && a.pending == BITAIR_FAN_OFF);
    CHECK(bitair_input_apply_poll(&a, BITAIR_FAN_AUTO, 11 * I, I, &out) == BITAIR_INPUT_APPLY_WRITE && out == BITAIR_FAN_OFF);
    // A web/app change made meanwhile wins: the pending change is dropped.
    bitair_input_apply_init(&a);
    bitair_input_apply_change(&a, BITAIR_FAN_AUTO, BITAIR_FAN_SILENT, 10 * I, I, &out);
    bitair_input_apply_change(&a, BITAIR_FAN_TURBO, BITAIR_FAN_AUTO, 10 * I + 500000, I, &out);
    CHECK(bitair_input_apply_poll(&a, BITAIR_FAN_MANUAL, 11 * I, I, &out) == BITAIR_INPUT_APPLY_SUPERSEDED);
    CHECK(a.pending == BITAIR_FAN_UNKNOWN);
    CHECK(bitair_input_apply_poll(&a, BITAIR_FAN_MANUAL, 12 * I, I, &out) == BITAIR_INPUT_APPLY_NONE);
    // A later button press is applied normally again.
    CHECK(bitair_input_apply_change(&a, BITAIR_FAN_SILENT, BITAIR_FAN_MANUAL, 13 * I, I, &out) == BITAIR_INPUT_APPLY_WRITE &&
          out == BITAIR_FAN_SILENT);
    // "unknown" (and web-only modes) are never written and do not cancel a pending change.
    bitair_input_apply_init(&a);
    CHECK(bitair_input_apply_change(&a, BITAIR_FAN_UNKNOWN, BITAIR_FAN_AUTO, 10 * I, I, &out) == BITAIR_INPUT_APPLY_IGNORED);
    CHECK(bitair_input_apply_change(&a, BITAIR_FAN_MANUAL, BITAIR_FAN_AUTO, 10 * I, I, &out) == BITAIR_INPUT_APPLY_IGNORED);
    CHECK(a.last_write_us == 0);
    bitair_input_apply_change(&a, BITAIR_FAN_AUTO, BITAIR_FAN_SILENT, 10 * I, I, &out);
    bitair_input_apply_change(&a, BITAIR_FAN_TURBO, BITAIR_FAN_SILENT, 10 * I + 100000, I, &out);
    CHECK(bitair_input_apply_change(&a, BITAIR_FAN_UNKNOWN, BITAIR_FAN_AUTO, 10 * I + 200000, I, &out) == BITAIR_INPUT_APPLY_IGNORED);
    CHECK(a.pending == BITAIR_FAN_TURBO);
    // Exhaustive: whatever is written is a real purifier mode.
    for (int m = 0; m <= BITAIR_FAN_UNKNOWN; m++) {
        for (int s = 0; s <= BITAIR_FAN_UNKNOWN; s++) {
            bitair_input_apply_init(&a);
            bitair_input_apply_change(&a, BITAIR_FAN_SILENT, BITAIR_FAN_OFF, 10 * I, I, &out);
            out = BITAIR_FAN_UNKNOWN;
            bitair_input_apply_action_t r = bitair_input_apply_change(&a, (bitair_fan_mode_t)m, (bitair_fan_mode_t)s, 10 * I + 1, I, &out);
            if (r == BITAIR_INPUT_APPLY_WRITE) CHECK(0);
            r = bitair_input_apply_poll(&a, (bitair_fan_mode_t)s, 12 * I, I, &out);
            if (r == BITAIR_INPUT_APPLY_WRITE) {
                CHECK(out != BITAIR_FAN_UNKNOWN && strcmp(bitair_fan_mode_name(out), "unknown") != 0);
                CHECK(out <= BITAIR_FAN_TURBO);
            }
        }
    }
}

static void test_tpm300a(void)
{
    bitair_tpm300a_parser_t p;
    bitair_tpm300a_reading_t r = {0};
    bitair_tpm300a_parser_init(&p);
    uint8_t f[9];
    int frames = 0;
    // values seen in the probe log: w1=28 w2=2 w3=428
    make_frame(f, 28, 2, 428);
    uint8_t junk[] = {0x00, 0x2C, 0x11, 0xFF, 0x2C};
    feed_all(&p, junk, sizeof(junk), &frames, &r);
    feed_all(&p, f, 9, &frames, &r);
    CHECK(frames == 1 && r.tvoc_raw == 28 && r.ch2o_raw == 2 && r.co2_ppm == 428);
    // bad checksum rejected
    f[8] ^= 1;
    feed_all(&p, f, 9, &frames, &r);
    CHECK(frames == 1 && p.frames_bad == 1);
    // insane value rejected even with valid checksum
    make_frame(f, 28, 2, 60000);
    feed_all(&p, f, 9, &frames, &r);
    CHECK(frames == 1);
    // back-to-back frames
    make_frame(f, 7, 3, 407);
    feed_all(&p, f, 9, &frames, &r);
    make_frame(f, 31, 3, 432);
    feed_all(&p, f, 9, &frames, &r);
    CHECK(frames == 3 && r.co2_ppm == 432 && r.tvoc_raw == 31);
}

static void test_aht20(void)
{
    // 50 % RH (0x80000), 25 C ((25+50)/200 * 2^20 = 0x60000)
    uint8_t b[6] = {0x1C, 0x80, 0x00, 0x06, 0x00, 0x00};
    float t, rh;
    CHECK(bitair_aht20_convert(b, &t, &rh));
    CHECK_NEAR(rh, 50.0f, 0.01f);
    CHECK_NEAR(t, 25.0f, 0.01f);
    b[0] = 0x9C; // busy
    CHECK(!bitair_aht20_convert(b, &t, &rh));
}

static void test_led(void)
{
    CHECK(bitair_led_duty(100, false) == 1023);
    CHECK(bitair_led_duty(0, false) == 0);
    CHECK(bitair_led_duty(50, false) == 512);
    CHECK(bitair_led_duty(100, true) == 0);
    CHECK(bitair_led_duty(500, false) == 1023);
}

static void test_presets(void)
{
    // Three presets: Stock (default), Performance, Max. Quiet is gone: the
    // fan mode sets the noise, and 525 MHz is only the internal overheat
    // recovery point (BITAIR_RECOVERY_*), not a preset.
    CHECK(BITAIR_PRESET_COUNT == 3);
    CHECK(bitair_preset_index("stock") == 0);
    CHECK(bitair_preset_index("performance") == 1);
    CHECK(bitair_preset_index("max") == 2);
    CHECK(bitair_preset_index("quiet") == -2);
    CHECK(!bitair_preset_id_valid("quiet"));     // PATCH {"ocPreset":"quiet"} is refused (400)
    CHECK(!bitair_preset_id_valid("Quiet"));
    CHECK(bitair_preset_index("custom") == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_index("overdrive") == -2);
    CHECK(bitair_preset_index(NULL) == -2);
    CHECK(bitair_preset_id_valid("custom"));
    CHECK(!bitair_preset_id_valid("boosted"));
    // Presets are ordered from lowest to highest power; only the top one is beyond spec.
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        const bitair_preset_t *p = bitair_preset_get(i);
        CHECK(p != NULL);
        // Beyond spec = nominal core power above Heatbit's 17 W chip spec.
        CHECK(p->beyond_spec == (p->expected_power_w - BITAIR_AXEOS_POWER_OFFSET_W > BITAIR_SPEC_CHIP_W));
        CHECK(p->expected_power_w <= 28.0f);   // below the default step-down limit
        CHECK(p->core_voltage_mv <= 1250);
        // No preset runs Heatbit's 600 MHz with less than 1200 mV (no voltage starvation).
        CHECK(p->frequency_mhz >= 600 && p->core_voltage_mv >= 1200);
        // The recovery point is below every preset, so a recovered setting is never a preset.
        CHECK(p->frequency_mhz > BITAIR_RECOVERY_MHZ);
        if (i > 0) {
            CHECK(p->frequency_mhz > bitair_preset_get(i - 1)->frequency_mhz);
            CHECK(p->expected_power_w > bitair_preset_get(i - 1)->expected_power_w);
            CHECK(p->min_fan >= bitair_preset_get(i - 1)->min_fan);
        }
        CHECK(bitair_preset_match(p->frequency_mhz, p->core_voltage_mv) == i);
    }
    CHECK(bitair_preset_get(BITAIR_PRESET_COUNT - 1)->beyond_spec);
    CHECK(bitair_preset_get(3) == NULL && bitair_preset_get(-1) == NULL);
    CHECK(strcmp(bitair_preset_get(bitair_preset_index(BITAIR_PRESET_DEFAULT_ID))->id, "stock") == 0);
    // Measured on fan Light (docs/overclock-presets.md)
    CHECK(bitair_preset_match(600.0f, 1200) == 0);
    CHECK(bitair_preset_match(650.0f, 1200) == 1);
    CHECK(bitair_preset_match(675.0f, 1225) == 2);
    CHECK(bitair_preset_match(525.0f, 1175) == BITAIR_PRESET_CUSTOM);   // the old Quiet: now Custom
    CHECK(bitair_preset_match(600.0f, 1150) == BITAIR_PRESET_CUSTOM);   // Heatbit's 600/1150: about 13 % errors
    CHECK(bitair_preset_match(525.0f, 1150) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_match(601.0f, 1200) == BITAIR_PRESET_CUSTOM);
    // The recovery point sits on the measured curve (525 MHz / 1175 mV: 0.7 to 1.0 % errors).
    CHECK(BITAIR_RECOVERY_MHZ == 525 && BITAIR_RECOVERY_MV == 1175);
    CHECK(bitair_curve_mv(BITAIR_RECOVERY_MHZ) == BITAIR_RECOVERY_MV);
    // Every preset runs on Light: no preset raises the fan above it.
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) CHECK(bitair_preset_get(i)->min_fan == BITAIR_FAN_SILENT);
    // Every preset voltage is at least the measured curve at its frequency.
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        const bitair_preset_t *p = bitair_preset_get(i);
        CHECK(p->core_voltage_mv >= bitair_curve_mv(p->frequency_mhz));
    }

    bitair_fan_reason_t r = BITAIR_FAN_REASON_NONE;
    CHECK(bitair_fan_apply_preset_min(0x17, BITAIR_FAN_TURBO, true, &r) == 0x2F && r == BITAIR_FAN_REASON_PRESET_MIN);
    r = BITAIR_FAN_REASON_NONE;
    CHECK(bitair_fan_apply_preset_min(0x17, BITAIR_FAN_TURBO, false, &r) == 0x17 && r == BITAIR_FAN_REASON_NONE);
    CHECK(bitair_fan_apply_preset_min(0x2F, BITAIR_FAN_AUTO, true, &r) == 0x2F && r == BITAIR_FAN_REASON_NONE);
    CHECK(bitair_fan_apply_preset_min(0x00, BITAIR_FAN_AUTO, true, &r) == 0x23);
    CHECK(bitair_fan_apply_preset_min(0x00, BITAIR_FAN_MANUAL, true, NULL) == 0x00);
}

// ---------------------------------------------------------------------------
// Gradual thermal step-down
// ---------------------------------------------------------------------------
typedef struct {
    bitair_thermal_t t;
    int64_t now;
    float req;
    float eff;      // other caps (fuse limiter), 0 = none
    float limit;
    bool enabled, running;
    int steps, releases, floors, cleared;
} th_sim_t;

static void th_init(th_sim_t *s, float req)
{
    memset(s, 0, sizeof(*s));
    bitair_thermal_init(&s->t);
    s->now = 1000000;
    s->req = req;
    s->limit = 67.0f;
    s->enabled = s->running = true;
}

static bitair_thermal_event_t th_step(th_sim_t *s, float chip, float vr, float power_w)
{
    bitair_thermal_in_t in = {
        .now_us = s->now, .enabled = s->enabled, .running = s->running, .req_mhz = s->req,
        .eff_mhz = s->eff > 0.0f ? s->eff : s->req, .chip_temp = chip, .vr_temp = vr,
        .chip_limit_c = s->limit, .core_power_w = power_w, .power_limit_w = 28.0f,
    };
    bitair_thermal_event_t ev = bitair_thermal_update(&s->t, &in);
    if (ev == BITAIR_THERMAL_EV_STEP) s->steps++;
    if (ev == BITAIR_THERMAL_EV_RELEASE) s->releases++;
    if (ev == BITAIR_THERMAL_EV_FLOOR) s->floors++;
    if (ev == BITAIR_THERMAL_EV_CLEARED) s->cleared++;
    s->now += 1000000;   // 1 s per sample
    return ev;
}

static void th_run(th_sim_t *s, int seconds, float chip, float vr)
{
    for (int i = 0; i < seconds; i++) th_step(s, chip, vr, 20.0f);
}

static float th_eff(const th_sim_t *s)
{
    return bitair_thermal_effective_mhz(&s->t, s->req);
}

static void test_curve(void)
{
    CHECK(bitair_curve_mv(400) == 1175);
    CHECK(bitair_curve_mv(525) == 1175);      // 1150 mV gave 1.4 % errors at 525 MHz, 1175 mV 0.6 %
    CHECK(bitair_curve_mv(550) == 1185);      // 1183.3 rounds to 1185
    CHECK(bitair_curve_mv(575) == 1190);      // 1191.7 rounds to 1190
    CHECK(bitair_curve_mv(600) == 1200);      // 1150 mV gave about 13 % errors at 600 MHz
    CHECK(bitair_curve_mv(612.5f) == 1200);
    CHECK(bitair_curve_mv(625) == 1200);
    CHECK(bitair_curve_mv(650) == 1200);
    CHECK(bitair_curve_mv(662.5f) == 1215);
    CHECK(bitair_curve_mv(675) == 1225);
    CHECK(bitair_curve_mv(700) == 1250);
    for (float f = 400; f <= 700; f += 12.5f) CHECK(bitair_curve_mv(f) % 5 == 0);
    // The chip limit can only be lowered (45..67), anything else is the default.
    CHECK(bitair_thermal_chip_limit(67) == 67.0f);
    CHECK(bitair_thermal_chip_limit(46) == 46.0f);
    CHECK(bitair_thermal_chip_limit(30) == 45.0f);
    CHECK(bitair_thermal_chip_limit(80) == 67.0f);
    CHECK(bitair_thermal_chip_limit(0) == 67.0f);
    CHECK(bitair_thermal_chip_limit(NAN) == 67.0f);
}

static void test_thermal_step_down(void)
{
    th_sim_t s;
    th_init(&s, 675);
    // Below the limits: nothing.
    th_run(&s, 600, 60.0f, 70.0f);
    CHECK(s.steps == 0 && th_eff(&s) == 675.0f);
    // 67 C must hold 10 s before the first 25 MHz step.
    th_run(&s, 9, 67.0f, 70.0f);
    CHECK(s.steps == 0);
    th_run(&s, 2, 67.5f, 70.0f);
    CHECK(s.steps == 1 && th_eff(&s) == 650.0f);
    CHECK(s.t.reason == BITAIR_STEP_CHIP_TEMP);
    // Voltage follows the measured curve at the cap.
    CHECK(bitair_thermal_effective_mv(&s.t, 675, 1225) == 1200);
    // never above the user's voltage
    CHECK(bitair_thermal_effective_mv(&s.t, 675, 1150) == 1150);
    // Still over: one more step per 60 s, not faster.
    th_run(&s, 58, 68.0f, 70.0f);
    CHECK(s.steps == 1);
    th_run(&s, 3, 68.0f, 70.0f);
    CHECK(s.steps == 2 && th_eff(&s) == 625.0f);
    CHECK(bitair_thermal_effective_mv(&s.t, 675, 1225) == 1200);
    CHECK(bitair_thermal_effective_mv(&s.t, 675, 1175) == 1175);
    // A short dip below the limit restarts the 10 s hold.
    th_run(&s, 30, 66.0f, 70.0f);
    th_run(&s, 31, 66.0f, 70.0f);
    CHECK(s.steps == 2);
    th_run(&s, 5, 67.0f, 70.0f);
    th_step(&s, 66.0f, 70.0f, 20.0f);
    th_run(&s, 9, 67.0f, 70.0f);
    CHECK(s.steps == 2);
    th_run(&s, 2, 67.0f, 70.0f);
    CHECK(s.steps == 3 && th_eff(&s) == 600.0f);
    // VR limit (80 C) steps too, with its own reason.
    th_sim_t v;
    th_init(&v, 650);
    th_run(&v, 11, 50.0f, 80.0f);
    CHECK(v.steps == 1 && th_eff(&v) == 625.0f && v.t.reason == BITAIR_STEP_VR_TEMP);
    // Invalid readings (unpowered diode 127.75 C, -1) are ignored.
    th_sim_t z;
    th_init(&z, 650);
    th_run(&z, 300, 127.75f, -1.0f);
    CHECK(z.steps == 0 && th_eff(&z) == 650.0f);
    CHECK(strcmp(bitair_thermal_event_name(BITAIR_THERMAL_EV_STEP), "step-down") == 0);
}

static void test_thermal_floor(void)
{
    th_sim_t s;
    th_init(&s, 675);
    // Hot for an hour: 25 MHz per minute down to 400 MHz, never below.
    for (int i = 0; i < 3600; i++) {
        th_step(&s, 70.0f, 70.0f, 20.0f);
        CHECK(th_eff(&s) >= 400.0f);
    }
    CHECK(th_eff(&s) == 400.0f);
    CHECK(s.steps == 11);              // 675 -> 400
    CHECK(s.t.at_floor);
    CHECK(bitair_thermal_effective_mv(&s.t, 675, 1225) == 1175);
    // A setting at the floor already: one floor event, nothing else.
    th_sim_t f;
    th_init(&f, 400);
    th_run(&f, 600, 70.0f, 70.0f);
    CHECK(f.steps == 0 && f.floors == 1 && th_eff(&f) == 400.0f && f.t.at_floor);
    // Cooled down: the floor flag clears even though no cap of its own was
    // set (it used to stay set forever), so the next hot spell logs again.
    th_run(&f, 5, 50.0f, 50.0f);
    CHECK(!f.t.at_floor);
    th_run(&f, 11, 70.0f, 70.0f);
    CHECK(f.floors == 2 && f.t.at_floor);
    // The fuse limiter at the floor (eff 400) with a higher setting: same.
    th_sim_t g;
    th_init(&g, 600);
    g.eff = 400.0f;
    th_run(&g, 11, 70.0f, 70.0f);
    CHECK(g.floors == 1 && g.t.at_floor && g.t.cap_mhz == 0.0f);
    th_run(&g, 2, 50.0f, 50.0f);
    CHECK(!g.t.at_floor);
}

// ---------------------------------------------------------------------------
// Review fixes: ramp steps, preset write order, overheat recovery, PWM gaps
// ---------------------------------------------------------------------------
static void test_ramp_and_order(void)
{
    // One 25 MHz step per power management loop, both directions.
    CHECK(bitair_ramp_next_mhz(600, 1200, BITAIR_RAMP_STEP_MHZ) == 625.0f);
    CHECK(bitair_ramp_next_mhz(675, 525, BITAIR_RAMP_STEP_MHZ) == 650.0f);
    CHECK(bitair_ramp_next_mhz(600, 610, BITAIR_RAMP_STEP_MHZ) == 610.0f);
    CHECK(bitair_ramp_next_mhz(600, 600, BITAIR_RAMP_STEP_MHZ) == 600.0f);
    CHECK(bitair_ramp_next_mhz(0, 600, BITAIR_RAMP_STEP_MHZ) == 600.0f);   // first set: no previous value
    int loops = 0;
    for (float f = 600; f != 1200.0f && loops < 100; loops++) f = bitair_ramp_next_mhz(f, 1200, BITAIR_RAMP_STEP_MHZ);
    CHECK(loops == 24);
    // Preset switch: frequency first only on the way down.
    CHECK(bitair_preset_freq_first(675, 600));     // Max -> Stock
    CHECK(bitair_preset_freq_first(675, 525));     // Max -> recovery point
    CHECK(!bitair_preset_freq_first(525, 600));    // recovery point -> Stock
    CHECK(!bitair_preset_freq_first(600, 600));
    // Overheat recovery: the internal recovery point 525 MHz / 1175 mV as a
    // ceiling, never upstream's -100 MHz / -100 mV. Frequency min(setting,
    // 525), voltage min(setting, 1175): it never raises either.
    float f;
    uint16_t mv;
    CHECK(bitair_overheat_recovery_setting(600, 1150, &f, &mv) && f == 525.0f && mv == 1150);
    CHECK(bitair_overheat_recovery_setting(650, 1100, &f, &mv) && f == 525.0f && mv == 1100);
    CHECK(bitair_overheat_recovery_setting(675, 1225, &f, &mv) && f == 525.0f && mv == 1175);
    CHECK(bitair_overheat_recovery_setting(600, 1200, &f, &mv) && f == 525.0f && mv == 1175);
    // At or below 525 MHz the voltage is still capped at 1175 mV.
    CHECK(bitair_overheat_recovery_setting(500, 1250, &f, &mv) && f == 500.0f && mv == 1175);
    CHECK(bitair_overheat_recovery_setting(525, 1200, &f, &mv) && f == 525.0f && mv == 1175);
    // a second event at the recovery point changes nothing (upstream: 425 MHz / 1050 mV, then 950 mV)
    CHECK(!bitair_overheat_recovery_setting(525, 1175, &f, &mv) && f == 525.0f && mv == 1175);
    CHECK(!bitair_overheat_recovery_setting(450, 1100, &f, &mv) && f == 450.0f && mv == 1100);
    CHECK(!bitair_overheat_recovery_setting(400, 1175, &f, &mv) && f == 400.0f && mv == 1175);
    CHECK(bitair_overheat_recovery_setting(NAN, 1150, &f, &mv) && f == 525.0f && mv == 1150);
    // Whatever it writes is never a preset, so the setting is then Custom.
    for (int fi = 400; fi <= 800; fi += 5) {
        for (int vi = 1000; vi <= 1400; vi += 5) {
            bitair_overheat_recovery_setting((float)fi, (uint16_t)vi, &f, &mv);
            CHECK(f <= (float)fi && mv <= vi && f <= 525.0f && mv <= 1175);
            CHECK(bitair_preset_match(f, mv) == BITAIR_PRESET_CUSTOM);
        }
    }
}

// Boot-time preset migration (bitair_preset_boot_resolve). The boot helper in
// bitair.c applies the returned action: APPLY writes the table values and id,
// and BITAIR_PRESET_MIGRATION_SCHEMA is stored afterwards (at boot, or when
// the update trial commits, see test_preset_migration_lineage).
#define MIG_NONE 0                                 // no migration stored yet (air.6, or a new install)
#define MIG_SCHEMA1 1                              // builds of main with Quiet 525/1175 stored schema 1
#define MIG_DONE BITAIR_PRESET_MIGRATION_SCHEMA    // migrated on an earlier boot
typedef struct { const char *id; uint16_t mhz; uint16_t mv; } boot_out_t;

static boot_out_t boot_run_schema(const char *stored_id, bool core_stored, uint16_t schema, uint16_t mhz, uint16_t mv)
{
    int idx = -9;
    bitair_preset_boot_t act = bitair_preset_boot_resolve(stored_id, core_stored, schema, (float)mhz, mv, &idx);
    boot_out_t o = {stored_id, mhz, mv};
    const bitair_preset_t *p = bitair_preset_get(idx);
    switch (act) {
        case BITAIR_PRESET_BOOT_APPLY:
            CHECK(p != NULL);
            if (p) { o.id = p->id; o.mhz = p->frequency_mhz; o.mv = p->core_voltage_mv; }
            break;
        case BITAIR_PRESET_BOOT_SET_ID:
            CHECK(p != NULL);
            if (p) o.id = p->id;
            break;
        case BITAIR_PRESET_BOOT_SET_CUSTOM:
            CHECK(idx == BITAIR_PRESET_CUSTOM);
            o.id = "custom";
            break;
        case BITAIR_PRESET_BOOT_KEEP:
        default:
            CHECK(p != NULL || idx == BITAIR_PRESET_CUSTOM);
            break;
    }
    if (o.id == NULL) o.id = "(unset)";
    // The next boots (migration stored by then) change nothing.
    int idx2 = -9;
    CHECK(bitair_preset_boot_resolve(o.id, true, MIG_DONE, (float)o.mhz, o.mv, &idx2) == BITAIR_PRESET_BOOT_KEEP);
    return o;
}

// First boot after the update (no migration stored yet).
static boot_out_t boot_run(const char *stored_id, bool core_stored, uint16_t mhz, uint16_t mv)
{
    return boot_run_schema(stored_id, core_stored, MIG_NONE, mhz, mv);
}

#define BOOT_IS(o, ID, F, V) CHECK(strcmp((o).id, ID) == 0 && (o).mhz == (F) && (o).mv == (V))

static void test_preset_boot_migration(void)
{
    CHECK(BITAIR_PRESET_MIGRATION_SCHEMA == 2);   // raised for the Quiet removal: runs once more
    // Fresh install, nothing stored: Stock 600/1200 (also with defaults that look like an old preset).
    boot_out_t o = boot_run(NULL, false, 250, 1400);
    BOOT_IS(o, "stock", 600, 1200);
    o = boot_run(NULL, false, 525, 1150);
    BOOT_IS(o, "stock", 600, 1200);
    o = boot_run_schema(NULL, false, MIG_DONE, 525, 1150);
    BOOT_IS(o, "stock", 600, 1200);
    // First boot after Heatbit stock: no oc_preset, Heatbit's factory 600/1150 -> Stock 600/1200.
    o = boot_run(NULL, true, 600, 1150);
    BOOT_IS(o, "stock", 600, 1200);

    // The migration table, from air.6 (schema 0) and from a build of main with Quiet 525/1175 (schema 1).
    static const uint16_t from[] = {MIG_NONE, MIG_SCHEMA1};
    for (int i = 0; i < 2; i++) {
        uint16_t sc = from[i];
        // A stored Quiet label (Quiet 525/1175, or that build's overheat recovery) -> Stock 600/1200.
        o = boot_run_schema("quiet", true, sc, 525, 1175);
        BOOT_IS(o, "stock", 600, 1200);
        // Quiet stored without values (never written) -> Stock.
        o = boot_run_schema("quiet", false, sc, 0, 0);
        BOOT_IS(o, "stock", 600, 1200);
        // The old pairs 525/1150 (air.1 to air.6 Quiet) and 600/1150 (old Stock, Heatbit's
        // factory setting) -> Stock 600/1200, whatever the label: preset, Custom, unset or unknown.
        static const char *const labels[] = {"quiet", "stock", "custom", "max", "turbo", NULL};
        for (int k = 0; k < 6; k++) {
            o = boot_run_schema(labels[k], true, sc, 525, 1150);
            BOOT_IS(o, "stock", 600, 1200);
            o = boot_run_schema(labels[k], true, sc, 600, 1150);
            BOOT_IS(o, "stock", 600, 1200);
        }
        // Every other Custom value stays Custom, including a custom 525/1175.
        o = boot_run_schema("custom", true, sc, 525, 1175);
        BOOT_IS(o, "custom", 525, 1175);
        o = boot_run_schema(NULL, true, sc, 525, 1175);           // unset: Custom, values kept
        BOOT_IS(o, "custom", 525, 1175);
        o = boot_run_schema("custom", true, sc, 525, 1100);
        BOOT_IS(o, "custom", 525, 1100);
        o = boot_run_schema("custom", true, sc, 500, 1175);
        BOOT_IS(o, "custom", 500, 1175);
        o = boot_run_schema("custom", true, sc, 610, 1210);
        BOOT_IS(o, "custom", 610, 1210);
        o = boot_run_schema("custom", true, sc, 600, 1200);       // equals Stock: still Custom
        BOOT_IS(o, "custom", 600, 1200);
        // A Quiet label with values that were never Quiet (a hand edit that a restart
        // interrupted before the label changed): kept as Custom, never raised.
        o = boot_run_schema("quiet", true, sc, 450, 1150);
        BOOT_IS(o, "custom", 450, 1150);
        o = boot_run_schema("quiet", true, sc, 525, 1200);
        BOOT_IS(o, "custom", 525, 1200);
        // Stock, Performance and Max kept their values: nothing to do.
        CHECK(bitair_preset_boot_resolve("stock", true, sc, 600, 1200, NULL) == BITAIR_PRESET_BOOT_KEEP);
        CHECK(bitair_preset_boot_resolve("performance", true, sc, 650, 1200, NULL) == BITAIR_PRESET_BOOT_KEEP);
        CHECK(bitair_preset_boot_resolve("max", true, sc, 675, 1225, NULL) == BITAIR_PRESET_BOOT_KEEP);
        CHECK(bitair_preset_legacy_match(600, 1150, sc) == 0);
        CHECK(bitair_preset_legacy_match(525, 1150, sc) == 0);
        CHECK(bitair_preset_legacy_match(525, 1175, sc) == BITAIR_PRESET_CUSTOM);
        CHECK(bitair_preset_retired_match("quiet", true, 525, 1175, sc) == 0);
    }

    // Findings B-M1: pre-release points were never a released preset. On a
    // released unit they are the user's own setting and stay exactly as they are.
    int idx = -9;
    CHECK(bitair_preset_boot_resolve("custom", true, MIG_NONE, 525, 1100, &idx) == BITAIR_PRESET_BOOT_KEEP &&
          idx == BITAIR_PRESET_CUSTOM);
    o = boot_run("custom", true, 625, 1175);
    BOOT_IS(o, "custom", 625, 1175);
    o = boot_run("custom", true, 700, 1250);
    BOOT_IS(o, "custom", 700, 1250);
    o = boot_run(NULL, true, 625, 1175);
    BOOT_IS(o, "custom", 625, 1175);
    CHECK(bitair_preset_legacy_match(525, 1100, MIG_NONE) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_legacy_match(625, 1175, MIG_NONE) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_legacy_match(700, 1250, MIG_NONE) == BITAIR_PRESET_CUSTOM);

    // Findings B-M2: Custom that equals a current preset stays Custom.
    CHECK(bitair_preset_boot_resolve("custom", true, MIG_NONE, 600, 1200, &idx) == BITAIR_PRESET_BOOT_KEEP &&
          idx == BITAIR_PRESET_CUSTOM);
    o = boot_run("custom", true, 650, 1200);
    BOOT_IS(o, "custom", 650, 1200);
    o = boot_run("custom", true, 675, 1225);
    BOOT_IS(o, "custom", 675, 1225);
    // Unset with the user's own values (air.6 defaulted to custom): stored as Custom, values kept.
    o = boot_run(NULL, true, 610, 1210);
    BOOT_IS(o, "custom", 610, 1210);
    o = boot_run(NULL, true, 600, 1200);
    BOOT_IS(o, "custom", 600, 1200);
    // Genuine custom values stay untouched.
    o = boot_run("custom", true, 600, 1175);
    BOOT_IS(o, "custom", 600, 1175);
    o = boot_run("custom", true, 525, 1200);
    BOOT_IS(o, "custom", 525, 1200);
    // Unknown stored id: treated like unset.
    o = boot_run("turbo", true, 610, 1210);
    BOOT_IS(o, "custom", 610, 1210);

    // Findings B-L2: a stored preset with other values (a hand edit, or an
    // overheat recovery, that a restart interrupted before the id changed)
    // keeps the values as Custom. A boot never raises them.
    o = boot_run("max", true, 600, 1175);
    BOOT_IS(o, "custom", 600, 1175);
    o = boot_run_schema("max", true, MIG_DONE, 600, 1150);
    BOOT_IS(o, "custom", 600, 1150);
    o = boot_run("max", true, 700, 1250);
    BOOT_IS(o, "custom", 700, 1250);
    o = boot_run("stock", true, 525, 1175);       // overheat recovery wrote the recovery point, not yet the id
    BOOT_IS(o, "custom", 525, 1175);
    o = boot_run_schema("stock", true, MIG_SCHEMA1, 525, 1175);
    BOOT_IS(o, "custom", 525, 1175);
    // A stored preset whose values were never stored gets them.
    o = boot_run("performance", false, 0, 0);
    BOOT_IS(o, "performance", 650, 1200);

    // Once per migration schema (findings D-M2, B-L1): after the migration
    // boot, a Custom 525/1150 or 600/1150 chosen by hand stays as it is.
    o = boot_run_schema("custom", true, MIG_DONE, 600, 1150);
    BOOT_IS(o, "custom", 600, 1150);
    o = boot_run_schema("custom", true, MIG_DONE, 525, 1150);
    BOOT_IS(o, "custom", 525, 1150);
    // After the migration a Quiet label (only an older AxeAir writes one) is an
    // unknown id: Custom, values kept, never raised.
    o = boot_run_schema("quiet", true, MIG_DONE, 525, 1150);
    BOOT_IS(o, "custom", 525, 1150);
    o = boot_run_schema("quiet", true, MIG_DONE, 525, 1175);
    BOOT_IS(o, "custom", 525, 1175);
    CHECK(bitair_preset_retired_match("quiet", true, 525, 1175, MIG_DONE) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_retired_match("stock", true, 525, 1175, MIG_NONE) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_retired_match(NULL, true, 525, 1175, MIG_NONE) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_legacy_match(600, 1150, MIG_DONE) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_legacy_match(600, 1150, 0xFFFF) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_legacy_match(610, 1210, MIG_NONE) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_legacy_match(600, 1200, MIG_NONE) == BITAIR_PRESET_CUSTOM);
    CHECK(strcmp(BITAIR_PRESET_DEFAULT_ID, "stock") == 0);

    // Overheat recovery never leads to a later voltage raise: whatever it
    // writes (values first, id last, a restart anywhere in between), the
    // following boots keep the voltage at or below what recovery left.
    static const char *const ids[] = {"quiet", "stock", "performance", "max", "custom"};
    for (int i = 0; i < 5; i++) {
        for (int f = 400; f <= 800; f += 5) {
            for (int v = 1000; v <= 1400; v += 5) {
                float of; uint16_t ov;
                bitair_overheat_recovery_setting((float)f, (uint16_t)v, &of, &ov);
                const char *after[2] = {ids[i], "custom"};   // id not yet written / written
                for (int k = 0; k < 2; k++) {
                    int ix = -9;
                    bitair_preset_boot_t act = bitair_preset_boot_resolve(after[k], true, MIG_DONE, of, ov, &ix);
                    const bitair_preset_t *pp = bitair_preset_get(ix);
                    if (act == BITAIR_PRESET_BOOT_APPLY) CHECK(pp != NULL && pp->core_voltage_mv <= ov);
                }
            }
        }
    }
}

// Runtime preset check (presets_poll). Findings B-L1: while the oc_preset
// key is missing, the cached default ("stock") must not apply Stock over the
// user's own values.
static void test_preset_poll(void)
{
    bitair_preset_poll_t d;
    // Key missing: the default reads "stock", the boot step queued "custom".
    bitair_preset_poll_decide(false, "stock", "custom", 610, 1210, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && !d.to_custom && !d.update_seen && !d.set_active);
    // A new preset id without a pick (cancelled by a later manual value, or by
    // overheat recovery) never applies: the values stay, as Custom.
    bitair_preset_poll_decide(true, "stock", "custom", 610, 1210, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && d.update_seen && d.to_custom && d.active == BITAIR_PRESET_CUSTOM);
    bitair_preset_poll_decide(true, "stock", "custom", 610, 1210, false, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && d.update_seen && !d.to_custom);
    // With the pick it applies.
    bitair_preset_poll_decide(true, "stock", "custom", 610, 1210, true, bitair_preset_index("stock"), &d);
    CHECK(d.apply && d.active == bitair_preset_index("stock") && !d.to_custom);
    // Same id, values still settling after the apply: wait.
    bitair_preset_poll_decide(true, "stock", "stock", 610, 1210, false, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && !d.to_custom && !d.set_active);
    // Settled and still different: a hand edit, now Custom.
    bitair_preset_poll_decide(true, "stock", "stock", 610, 1210, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && d.to_custom && d.set_active && d.active == BITAIR_PRESET_CUSTOM);
    // Matching values: the preset is active.
    bitair_preset_poll_decide(true, "max", "max", 675, 1225, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && !d.to_custom && d.set_active && d.active == bitair_preset_index("max"));
    // Custom equal to a preset stays Custom (findings B-M2).
    bitair_preset_poll_decide(true, "custom", "custom", 600, 1200, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && !d.to_custom && d.set_active && d.active == BITAIR_PRESET_CUSTOM);
    // A new Custom id: seen updates, nothing applies.
    bitair_preset_poll_decide(true, "custom", "stock", 600, 1200, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(d.update_seen && !d.apply && d.active == BITAIR_PRESET_CUSTOM);
    bitair_preset_poll_decide(true, NULL, "stock", 600, 1200, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(!d.apply && !d.set_active);
    // The removed quiet id (an older build wrote it) never applies anything at runtime.
    bitair_preset_poll_decide(true, "quiet", "custom", 525, 1175, true, BITAIR_PRESET_CUSTOM, &d);
    CHECK(d.update_seen && !d.apply && !d.to_custom && d.active == BITAIR_PRESET_CUSTOM);

    // Performance is active, 550 MHz was set by hand and Performance is picked
    // again before the poll relabelled the setting: the pick applies it.
    int perf = bitair_preset_index("performance");
    bitair_preset_pick("performance");
    bitair_preset_poll_decide(true, "performance", "performance", 550, 1200, true, bitair_preset_pick_take(), &d);
    CHECK(d.apply && d.set_active && d.active == perf && !d.to_custom);
    // The poll wrote "custom" just as the pick came in: the pick still wins.
    bitair_preset_poll_decide(true, "custom", "custom", 550, 1200, true, perf, &d);
    CHECK(d.apply && d.active == perf && !d.to_custom);
    // The pick counts once. Without one the same values are a hand edit.
    CHECK(bitair_preset_pick_take() == BITAIR_PRESET_CUSTOM);
    bitair_preset_poll_decide(true, "performance", "performance", 550, 1200, true, bitair_preset_pick_take(), &d);
    CHECK(!d.apply && d.to_custom);
    // Custom (also from overheat recovery) cancels a pending pick, an unknown id is none.
    bitair_preset_pick("max");
    bitair_preset_pick("custom");
    CHECK(bitair_preset_pick_take() < 0);
    bitair_preset_pick("quiet");
    bitair_preset_poll_decide(true, "custom", "custom", 550, 1200, true, bitair_preset_pick_take(), &d);
    CHECK(!d.apply && !d.to_custom);
}

// Findings C-1: a manual pair beyond the chip spec needs the Max
// acknowledgement, like the Max preset.
static void test_beyond_spec_pairs(void)
{
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        const bitair_preset_t *p = bitair_preset_get(i);
        CHECK(bitair_core_pair_beyond_spec(p->frequency_mhz, p->core_voltage_mv) == p->beyond_spec);
    }
    CHECK(bitair_core_pair_beyond_spec(675, 1225));
    CHECK(bitair_core_pair_beyond_spec(675, 1250));
    CHECK(bitair_core_pair_beyond_spec(650, 1250));
    CHECK(bitair_core_pair_beyond_spec(690, 1150));      // above Max's frequency
    CHECK(bitair_core_pair_beyond_spec(700, 1250));
    CHECK(!bitair_core_pair_beyond_spec(650, 1225));     // 16.96 W nominal
    CHECK(!bitair_core_pair_beyond_spec(625, 1250));
    CHECK(!bitair_core_pair_beyond_spec(675, 1200));
    CHECK(!bitair_core_pair_beyond_spec(600, 1250));
    CHECK(!bitair_core_pair_beyond_spec(0, 1200) && !bitair_core_pair_beyond_spec(600, 0));
    // Every dropdown pair: beyond spec exactly when the nominal core power is over 17 W.
    for (int a = 0; BITAIR_FREQUENCY_OPTIONS[a]; a++) {
        for (int b = 0; BITAIR_VOLTAGE_OPTIONS[b]; b++) {
            float f = BITAIR_FREQUENCY_OPTIONS[a], v = BITAIR_VOLTAGE_OPTIONS[b] / 1150.0f;
            bool over = BITAIR_STOCK_REF_CORE_W * (f / 600.0f) * v * v > BITAIR_SPEC_CHIP_W;
            CHECK(bitair_core_pair_beyond_spec(f, BITAIR_VOLTAGE_OPTIONS[b]) == over);
        }
    }
    // PATCH: moving to a beyond-spec pair needs the ack, staying on one doesn't.
    CHECK(bitair_core_patch_needs_ack(600, 1200, true, 675, true, 1225));
    CHECK(bitair_core_patch_needs_ack(650, 1200, false, 0, true, 1250));   // only the voltage changes
    CHECK(bitair_core_patch_needs_ack(675, 1200, false, 0, true, 1225));
    CHECK(bitair_core_patch_needs_ack(675, 1225, false, 0, true, 1250));   // beyond -> another beyond pair
    CHECK(bitair_core_patch_needs_ack(600, 1200, true, 690, false, 0));
    CHECK(!bitair_core_patch_needs_ack(675, 1225, true, 675, true, 1225)); // Max saved again
    CHECK(!bitair_core_patch_needs_ack(675, 1225, false, 0, false, 0));
    CHECK(!bitair_core_patch_needs_ack(675, 1225, true, 650, true, 1200)); // down to Performance
    CHECK(!bitair_core_patch_needs_ack(600, 1200, true, 650, true, 1225));
}

static void test_bitair_asic_options(void)
{
    // Defaults are Stock.
    const bitair_preset_t *stock = bitair_preset_get(bitair_preset_index(BITAIR_PRESET_DEFAULT_ID));
    CHECK(stock != NULL && BITAIR_DEFAULT_FREQUENCY_MHZ == stock->frequency_mhz);
    CHECK(stock != NULL && BITAIR_DEFAULT_VOLTAGE_MV == stock->core_voltage_mv);
    // Every preset point is in the lists, nothing above Max, no known-bad low voltages.
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        const bitair_preset_t *p = bitair_preset_get(i);
        bool f_ok = false, v_ok = false;
        for (int k = 0; BITAIR_FREQUENCY_OPTIONS[k]; k++) f_ok |= BITAIR_FREQUENCY_OPTIONS[k] == p->frequency_mhz;
        for (int k = 0; BITAIR_VOLTAGE_OPTIONS[k]; k++) v_ok |= BITAIR_VOLTAGE_OPTIONS[k] == p->core_voltage_mv;
        CHECK(f_ok && v_ok);
    }
    const bitair_preset_t *max = bitair_preset_get(BITAIR_PRESET_COUNT - 1);
    int n = 0;
    for (int k = 0; BITAIR_FREQUENCY_OPTIONS[k]; k++, n++) {
        CHECK(BITAIR_FREQUENCY_OPTIONS[k] <= max->frequency_mhz);   // above Max needs the beyond-spec ack
        CHECK(BITAIR_FREQUENCY_OPTIONS[k] >= 400);
        if (k > 0) CHECK(BITAIR_FREQUENCY_OPTIONS[k] > BITAIR_FREQUENCY_OPTIONS[k - 1]);
    }
    CHECK(n >= 4);
    for (int k = 0; BITAIR_VOLTAGE_OPTIONS[k]; k++) {
        CHECK(BITAIR_VOLTAGE_OPTIONS[k] >= 1150 && BITAIR_VOLTAGE_OPTIONS[k] <= 1250);
        CHECK(BITAIR_VOLTAGE_OPTIONS[k] != 1000 && BITAIR_VOLTAGE_OPTIONS[k] != 1060 && BITAIR_VOLTAGE_OPTIONS[k] != 1100);
        if (k > 0) CHECK(BITAIR_VOLTAGE_OPTIONS[k] > BITAIR_VOLTAGE_OPTIONS[k - 1]);
    }
}

static void test_fan_writer(void)
{
    bitair_fan_writer_t w;
    bitair_fan_writer_init(&w);
    int64_t t = 1000;
    // First pass writes.
    CHECK(bitair_fan_writer_due(&w, 0x17, t));
    CHECK(bitair_fan_writer_result(&w, 0x17, true, t) == BITAIR_FAN_WRITE_OK);
    // Same target: one refresh a minute (was every 5 s).
    int writes = 0;
    for (int i = 1; i <= 600; i++) {   // 60 s at 100 ms
        t += 100000;
        if (bitair_fan_writer_due(&w, 0x17, t)) {
            writes++;
            bitair_fan_writer_result(&w, 0x17, true, t);
        }
    }
    CHECK(writes == 1);
    // A target change writes at once.
    t += 100000;
    CHECK(bitair_fan_writer_due(&w, 0x23, t));
    // One failed write: no fault, retried on the next pass.
    CHECK(bitair_fan_writer_result(&w, 0x23, false, t) == BITAIR_FAN_WRITE_FAILED);
    CHECK(!w.fault && w.fails == 1);
    t += 100000;
    CHECK(bitair_fan_writer_due(&w, 0x23, t));
    CHECK(bitair_fan_writer_result(&w, 0x23, true, t) == BITAIR_FAN_WRITE_OK && w.fails == 0);
    CHECK(!bitair_fan_writer_due(&w, 0x23, t + 100000));
    // Several failures in a row, but fewer than the limit: still no fault.
    for (int i = 0; i < BITAIR_FAN_FAULT_FAILS - 1; i++) {
        t += 100000;
        CHECK(bitair_fan_writer_due(&w, 0x2F, t));
        CHECK(bitair_fan_writer_result(&w, 0x2F, false, t) == BITAIR_FAN_WRITE_FAILED);
    }
    CHECK(!w.fault);
    // The limit: one fault event.
    t += 100000;
    CHECK(bitair_fan_writer_due(&w, 0x2F, t));
    CHECK(bitair_fan_writer_result(&w, 0x2F, false, t) == BITAIR_FAN_WRITE_FAULT && w.fault);
    // Faulted: retries once a second, more failures don't report again.
    CHECK(!bitair_fan_writer_due(&w, 0x2F, t + 100000));
    t += BITAIR_FAN_FAULT_RETRY_US;
    CHECK(bitair_fan_writer_due(&w, 0x2F, t));
    CHECK(bitair_fan_writer_result(&w, 0x2F, false, t) == BITAIR_FAN_WRITE_FAILED);
    // Findings B-L3: one good write doesn't clear it. Good writes once a
    // second for the hold time do, and a failure in between starts over.
    t += BITAIR_FAN_FAULT_RETRY_US;
    CHECK(bitair_fan_writer_result(&w, 0x2F, true, t) == BITAIR_FAN_WRITE_OK && w.fault && w.fails == 0);
    int64_t first_ok = t;
    for (int i = 0; i < 20; i++) {
        t += BITAIR_FAN_FAULT_RETRY_US;
        CHECK(bitair_fan_writer_due(&w, 0x2F, t));
        CHECK(bitair_fan_writer_result(&w, 0x2F, true, t) == BITAIR_FAN_WRITE_OK && w.fault);
    }
    t += BITAIR_FAN_FAULT_RETRY_US;
    CHECK(bitair_fan_writer_result(&w, 0x2F, false, t) == BITAIR_FAN_WRITE_FAILED && w.fault);
    // Fails 10 times, then succeeds once, over and over: the fault never clears.
    int recovered = 0;
    for (int cycle = 0; cycle < 30; cycle++) {
        for (int i = 0; i < BITAIR_FAN_FAULT_FAILS; i++) {
            t += BITAIR_FAN_FAULT_RETRY_US;
            if (bitair_fan_writer_result(&w, 0x2F, false, t) == BITAIR_FAN_WRITE_RECOVERED) recovered++;
        }
        t += BITAIR_FAN_FAULT_RETRY_US;
        if (bitair_fan_writer_result(&w, 0x2F, true, t) == BITAIR_FAN_WRITE_RECOVERED) recovered++;
    }
    CHECK(recovered == 0 && w.fault);
    CHECK(t - first_ok > BITAIR_FAN_FAULT_CLEAR_US);
    // An unbroken good run of the hold time clears it, once.
    t += BITAIR_FAN_FAULT_RETRY_US;
    CHECK(bitair_fan_writer_result(&w, 0x2F, false, t) == BITAIR_FAN_WRITE_FAILED);
    t += BITAIR_FAN_FAULT_RETRY_US;
    int64_t run_start = t;
    bitair_fan_write_event_t ev = bitair_fan_writer_result(&w, 0x2F, true, t);
    for (int guard = 0; ev == BITAIR_FAN_WRITE_OK && guard < 200; guard++) {
        CHECK(w.fault && t - run_start < BITAIR_FAN_FAULT_CLEAR_US);
        t += BITAIR_FAN_FAULT_RETRY_US;
        ev = bitair_fan_writer_result(&w, 0x2F, true, t);
    }
    CHECK(ev == BITAIR_FAN_WRITE_RECOVERED && !w.fault && w.fails == 0);
    CHECK(t - run_start >= BITAIR_FAN_FAULT_CLEAR_US);
    CHECK(!bitair_fan_writer_due(&w, 0x2F, t + 100000));
    CHECK(bitair_fan_writer_due(&w, 0x2F, t + BITAIR_FAN_REFRESH_US));
    t += 100000;
    CHECK(bitair_fan_writer_result(&w, 0x2F, true, t) == BITAIR_FAN_WRITE_OK);
}

static void test_boot_init_owner(void)
{
    // Normal boot: app_main owns the first init, the loop waits while it runs.
    bitair_boot_init_reset();
    CHECK(bitair_boot_init_state() == BITAIR_BOOT_INIT_PENDING);
    CHECK(bitair_boot_init_begin());
    CHECK(bitair_boot_init_app_busy());
    CHECK(!bitair_boot_init_loop_may_start());          // no init while app_main's runs
    CHECK(bitair_boot_init_state() == BITAIR_BOOT_INIT_APP);
    CHECK(!bitair_boot_init_stopped());
    bitair_boot_init_note_stop();                        // a pause during the block
    CHECK(bitair_boot_init_stopped());
    bitair_boot_init_end();
    CHECK(bitair_boot_init_state() == BITAIR_BOOT_INIT_DONE && !bitair_boot_init_app_busy());
    CHECK(bitair_boot_init_loop_may_start());            // later resumes as usual
    CHECK(bitair_boot_init_loop_may_start());
    CHECK(bitair_boot_init_state() == BITAIR_BOOT_INIT_DONE);
    bitair_boot_init_end();                              // idempotent
    CHECK(bitair_boot_init_state() == BITAIR_BOOT_INIT_DONE);

    // Resume while app_main still waits for Wi-Fi: the loop takes the init
    // over and app_main skips its own.
    bitair_boot_init_reset();
    CHECK(!bitair_boot_init_stopped());
    bitair_boot_init_note_stop();                        // a stop before app_main's block counts too
    CHECK(bitair_boot_init_stopped());
    CHECK(bitair_boot_init_loop_may_start());
    CHECK(bitair_boot_init_state() == BITAIR_BOOT_INIT_LOOP);
    CHECK(!bitair_boot_init_begin());
    CHECK(!bitair_boot_init_app_busy());
    bitair_boot_init_end();                              // no effect once the loop owns it
    CHECK(bitair_boot_init_state() == BITAIR_BOOT_INIT_LOOP);
    CHECK(bitair_boot_init_loop_may_start());
    bitair_boot_init_reset();
}

static void test_edges_consistent(void)
{
    uint32_t t[96];
    uint8_t lvl[96];
    float duty, period;
    // A clean 20 kHz capture at 45 % (Light) passes.
    int n = synth(t, lvl, 96, 50.0f, 45.0f, 0xFFFFF000u);
    CHECK(bitair_edges_consistent(t, n));
    // A flash write stalls the ISR for 1 ms in the middle: one long interval.
    // The duty would read as off or auto, so the capture is discarded.
    n = synth(t, lvl, 40, 50.0f, 45.0f, 1000);
    for (int i = 20; i < n; i++) t[i] += 1000 * 240;
    CHECK(bitair_duty_from_edges(t, lvl, n, 240, &duty, &period));
    CHECK(bitair_classify_duty(duty) != BITAIR_FAN_SILENT);
    CHECK(!bitair_edges_consistent(t, n));
    // A 100 us gap (two periods plus) is enough.
    n = synth(t, lvl, 40, 50.0f, 45.0f, 1000);
    for (int i = 21; i < n; i++) t[i] += 110 * 240;
    CHECK(!bitair_edges_consistent(t, n));
    // Slight jitter is fine.
    n = synth(t, lvl, 40, 50.0f, 45.0f, 1000);
    for (int i = 10; i < n; i++) t[i] += 5 * 240;
    CHECK(bitair_edges_consistent(t, n));
    // Every duty from 10 to 90 % passes when clean.
    for (int d = 10; d <= 90; d += 5) {
        n = synth(t, lvl, 96, 50.0f, (float)d, 7);
        CHECK(bitair_edges_consistent(t, n));
    }
    CHECK(bitair_edges_consistent(t, 2));
    CHECK(bitair_edges_consistent(NULL, 0));
}

static void test_thermal_recovery(void)
{
    th_sim_t s;
    th_init(&s, 675);
    th_run(&s, 11, 68.0f, 70.0f);
    th_run(&s, 60, 68.0f, 70.0f);
    CHECK(th_eff(&s) == 625.0f && s.steps == 2);
    // Between 62 and 67 C: hold, no matter how long (hysteresis band).
    th_run(&s, 3 * 3600, 64.0f, 70.0f);
    CHECK(th_eff(&s) == 625.0f && s.releases == 0 && s.steps == 2);
    // VR between 75 and 80 C also holds.
    th_run(&s, 1800, 55.0f, 77.0f);
    CHECK(th_eff(&s) == 625.0f && s.releases == 0);
    // Core power within 1 W of the limit holds as well.
    for (int i = 0; i < 1800; i++) th_step(&s, 55.0f, 60.0f, 27.5f);
    CHECK(th_eff(&s) == 625.0f && s.releases == 0);
    // Below 62 C, VR 75 C and the power margin for 5 min: one step up.
    th_run(&s, 299, 60.0f, 70.0f);
    CHECK(s.releases == 0);
    th_run(&s, 2, 60.0f, 70.0f);
    CHECK(s.releases == 1 && th_eff(&s) == 650.0f);
    // A 61 s blip above 62 C restarts the 5 min timer.
    th_run(&s, 200, 60.0f, 70.0f);
    th_run(&s, 61, 63.0f, 70.0f);
    th_run(&s, 280, 60.0f, 70.0f);
    CHECK(s.releases == 1);
    th_run(&s, 25, 60.0f, 70.0f);
    CHECK(s.releases == 2);
    // Back at the setting: the cap is gone.
    CHECK(s.t.cap_mhz == 0.0f && th_eff(&s) == 675.0f && s.t.reason == BITAIR_STEP_NONE);
    CHECK(bitair_thermal_effective_mv(&s.t, 675, 1225) == 1225);
}

// First-order plant: chip settles to base + k * f with a 2 min time constant.
static void th_plant(th_sim_t *s, int seconds, float base, float k, float *chip, int *changes)
{
    for (int i = 0; i < seconds; i++) {
        float target = base + k * th_eff(s);
        *chip += (target - *chip) / 120.0f;
        bitair_thermal_event_t ev = th_step(s, *chip, 60.0f, 20.0f);
        if (ev == BITAIR_THERMAL_EV_STEP || ev == BITAIR_THERMAL_EV_RELEASE) (*changes)++;
    }
}

static void test_thermal_no_oscillation(void)
{
    // 675 MHz settles at 68.3 C, 650 at 66.5 C: one step down, then it holds
    // (66.5 C is inside the 62..67 C band) for hours.
    th_sim_t s;
    th_init(&s, 675);
    float chip = 50.0f;
    int changes = 0;
    th_plant(&s, 3600, 21.0f, 0.07f, &chip, &changes);
    CHECK(th_eff(&s) == 650.0f);
    int c1 = changes;
    th_plant(&s, 6 * 3600, 21.0f, 0.07f, &chip, &changes);
    CHECK(changes == c1);
    // A room that cools by 6 C: the cap recovers to the setting and stays there.
    th_plant(&s, 3600, 15.0f, 0.07f, &chip, &changes);
    CHECK(th_eff(&s) == 675.0f && s.t.cap_mhz == 0.0f);
    int c2 = changes;
    th_plant(&s, 6 * 3600, 15.0f, 0.07f, &chip, &changes);
    CHECK(changes == c2);
    // Worst case: a plant whose band is narrower than one step (25 MHz = 5.25 C
    // here) still changes at most once per 5 min on the way up.
    th_sim_t w;
    th_init(&w, 675);
    float c = 50.0f;
    int ch = 0;
    th_plant(&w, 6 * 3600, 26.0f, 0.065f, &c, &ch);
    CHECK(ch <= 6 * 3600 / 300 + 12);
    CHECK(th_eff(&w) >= 400.0f);
}

static void test_thermal_manual_and_limits(void)
{
    // Manual settings are limited too (any frequency, not just presets).
    th_sim_t s;
    th_init(&s, 662.0f);
    th_run(&s, 11, 67.0f, 60.0f);
    CHECK(th_eff(&s) == 637.0f);
    // The user lowers the setting below the cap: the cap is dropped.
    s.req = 600.0f;
    CHECK(th_step(&s, 60.0f, 60.0f, 15.0f) == BITAIR_THERMAL_EV_CLEARED);
    CHECK(s.t.cap_mhz == 0.0f && th_eff(&s) == 600.0f);
    // Disabled: no cap, an existing cap is removed.
    th_sim_t d;
    th_init(&d, 675);
    th_run(&d, 11, 68.0f, 60.0f);
    CHECK(th_eff(&d) == 650.0f);
    d.enabled = false;
    th_run(&d, 600, 68.0f, 60.0f);
    CHECK(d.cleared == 1 && th_eff(&d) == 675.0f && d.steps == 1);
    // Paused: the cap stays, the timers restart on resume.
    th_sim_t p;
    th_init(&p, 675);
    th_run(&p, 11, 68.0f, 60.0f);
    p.running = false;
    th_run(&p, 3600, 30.0f, 30.0f);
    CHECK(th_eff(&p) == 650.0f && p.releases == 0);
    p.running = true;
    th_run(&p, 299, 50.0f, 60.0f);
    CHECK(p.releases == 0);
    th_run(&p, 2, 50.0f, 60.0f);
    CHECK(p.releases == 1 && th_eff(&p) == 675.0f);
    // A lowered chip limit (test setting): 46 C steps at 46, recovers below 41.
    th_sim_t l;
    th_init(&l, 650);
    l.limit = 46.0f;
    th_run(&l, 11, 46.0f, 55.0f);
    CHECK(th_eff(&l) == 625.0f);
    th_run(&l, 900, 43.0f, 55.0f);
    CHECK(th_eff(&l) == 625.0f && l.releases == 0);
    th_run(&l, 301, 40.5f, 55.0f);
    CHECK(l.releases == 1 && th_eff(&l) == 650.0f);
    // Raising the limit back to 67 C lets a capped unit recover at 62 C.
    th_sim_t r;
    th_init(&r, 650);
    r.limit = 46.0f;
    th_run(&r, 11, 50.0f, 55.0f);
    th_run(&r, 60, 50.0f, 55.0f);
    CHECK(th_eff(&r) == 600.0f);
    r.limit = 67.0f;
    th_run(&r, 301, 50.0f, 55.0f);
    CHECK(th_eff(&r) == 625.0f);
    th_run(&r, 300, 50.0f, 55.0f);
    CHECK(th_eff(&r) == 650.0f && r.t.cap_mhz == 0.0f);
    // An out-of-range limit is clamped: 30 C behaves like 45 C.
    th_sim_t c;
    th_init(&c, 650);
    c.limit = 30.0f;
    th_run(&c, 60, 44.0f, 55.0f);
    CHECK(c.steps == 0);
    th_run(&c, 11, 45.0f, 55.0f);
    CHECK(c.steps == 1);
}

static void test_thermal_other_caps(void)
{
    // The fuse limiter already holds 625 MHz: the thermal cap steps from there.
    th_sim_t s;
    th_init(&s, 675);
    s.eff = 625.0f;
    th_run(&s, 11, 68.0f, 60.0f);
    CHECK(s.t.cap_mhz == 600.0f);
    // The fuse cap releases; the thermal cap still limits to 600.
    s.eff = 0.0f;
    th_run(&s, 30, 64.0f, 60.0f);
    CHECK(th_eff(&s) == 600.0f);
}

static void test_air_quality(void)
{
    CHECK(bitair_air_quality(0.299f, 599) == BITAIR_AQ_GOOD);
    CHECK(bitair_air_quality(0.300f, 599) == BITAIR_AQ_MODERATE);
    CHECK(bitair_air_quality(0.1f, 600) == BITAIR_AQ_MODERATE);
    CHECK(bitair_air_quality(0.6f, 1000) == BITAIR_AQ_MODERATE);
    CHECK(bitair_air_quality(0.61f, 500) == BITAIR_AQ_FAIR);
    CHECK(bitair_air_quality(0.1f, 1001) == BITAIR_AQ_FAIR);
    CHECK(bitair_air_quality(1.2f, 1500) == BITAIR_AQ_FAIR);
    CHECK(bitair_air_quality(1.21f, 400) == BITAIR_AQ_POOR);
    CHECK(bitair_air_quality(0.1f, 1501) == BITAIR_AQ_POOR);
    CHECK(bitair_air_quality(-1.0f, 400) == BITAIR_AQ_UNKNOWN);
    CHECK(strcmp(bitair_air_quality_name(BITAIR_AQ_FAIR), "fair") == 0);
}

static void test_filter(void)
{
    double h = 0.0;
    h = bitair_filter_add_hours(h, 0x2F, 3600.0);       // 1 h at turbo = 1 h
    CHECK(fabs(h - 1.0) < 1e-9);
    h = bitair_filter_add_hours(h, 0x00, 3600.0);       // fan off adds nothing
    CHECK(fabs(h - 1.0) < 1e-9);
    h = bitair_filter_add_hours(h, 0x17, 3600.0);       // silent ~ 0.49 h
    CHECK(fabs(h - (1.0 + 23.0 / 47.0)) < 1e-9);
    CHECK(bitair_filter_add_hours(2.0, 0xFF, 3600.0) == 3.0);   // capped at the hardware max
    CHECK(bitair_filter_add_hours(2.0, 0x2F, -5.0) == 2.0);
    CHECK_NEAR(bitair_filter_remaining_percent(0.0, 4380), 100.0f, 0.001f);
    CHECK_NEAR(bitair_filter_remaining_percent(2190.0, 4380), 50.0f, 0.001f);
    CHECK_NEAR(bitair_filter_remaining_percent(9000.0, 4380), 0.0f, 0.001f);
    CHECK_NEAR(bitair_filter_remaining_percent(10.0, 0), 0.0f, 0.001f);
}

// ---------------------------------------------------------------------------
// Purifier Off: device model (state machine, power management, fan pipeline)
// ---------------------------------------------------------------------------
#define SEC (1000LL * 1000)

typedef struct {
    bitair_off_t off;
    bitair_fan_mode_t mode;
    bool mining_paused;
    bool hashing;
    bool stop_lag;          // power management reacts one tick late
    float chip, vr;         // live readings while hashing
    bool overheat;
    bool keep_paused;       // app link still wants mining paused
    bool latch;
    int64_t t;
    uint8_t reg;
    bitair_fan_reason_t reason;
    bitair_off_event_t ev;
} offdev_t;

static void offdev_init(offdev_t *d, bitair_fan_mode_t mode)
{
    memset(d, 0, sizeof(*d));
    bitair_off_init(&d->off);
    d->mode = mode;
    d->hashing = true;
    d->chip = 44.0f;
    d->vr = 49.0f;
    d->t = 1000 * SEC;
}

// One 1 s step in the order of bitair_fan_update: Off state machine, then the
// fan pipeline. Power management (mining_stop / mining_start) follows the
// pause flag, immediately or one step late.
static void offdev_tick(offdev_t *d)
{
    d->t += SEC;
    bool want_run = !d->mining_paused && !d->overheat;
    if (d->stop_lag) d->hashing = want_run;
    bitair_off_in_t in = {
        .now_us = d->t, .mode_off = d->mode == BITAIR_FAN_OFF, .mining_paused = d->mining_paused,
        .asic_hashing = d->hashing, .chip_temp = d->hashing ? d->chip : -1.0f, .vr_temp = d->vr,
        .keep_paused = d->keep_paused,
    };
    bitair_off_action_t act = bitair_off_update(&d->off, &in, &d->ev);
    if (act == BITAIR_OFF_ACT_PAUSE) d->mining_paused = true;
    if (act == BITAIR_OFF_ACT_RESUME) d->mining_paused = false;
    want_run = !d->mining_paused && !d->overheat;
    if (!d->stop_lag) d->hashing = want_run;
    if (!d->hashing && d->vr > 30.0f) d->vr -= 0.1f;   // regulator cools when idle

    float temp = d->hashing ? d->chip : -1.0f;
    bool raised;
    uint8_t reg = bitair_fan_reg_for_mode(d->mode, 0, temp, 60);
    reg = bitair_off_fan_floor(reg, &d->off, &raised);
    reg = bitair_fan_apply_safety(reg, d->hashing, d->hashing, temp, false, d->overheat, &d->latch, &d->reason);
    if (raised && d->reason == BITAIR_FAN_REASON_NONE) d->reason = BITAIR_FAN_REASON_OFF_COOLDOWN;
    d->reg = reg;
}

static int offdev_run_until_stopped(offdev_t *d, int max_s)
{
    for (int i = 1; i <= max_s; i++) {
        offdev_tick(d);
        if (d->off.phase == BITAIR_OFF_STOPPED) return i;
    }
    return -1;
}

static void test_off_axeos(void)
{
    offdev_t d;
    offdev_init(&d, BITAIR_FAN_AUTO);
    offdev_tick(&d);
    CHECK(d.off.phase == BITAIR_OFF_NONE && !d.mining_paused && d.reg == BITAIR_FAN_REG_AUTO);

    d.mode = BITAIR_FAN_OFF;                      // PATCH purifierFanMode=off
    offdev_tick(&d);
    CHECK(d.ev == BITAIR_OFF_EV_ENTER);
    CHECK(d.mining_paused && d.off.we_paused && !d.hashing);
    CHECK(d.off.phase == BITAIR_OFF_COOLDOWN);
    CHECK(d.reg == BITAIR_FAN_REG_SILENT && d.reason == BITAIR_FAN_REASON_OFF_COOLDOWN);
    CHECK(strcmp(bitair_off_phase_name(d.off.phase), "cooldown") == 0);
    CHECK(strcmp(bitair_fan_reason_name(d.reason), "off-cooldown") == 0);
    // chip 44 C (last valid) and VR 49 C: off after the 30 s minimum
    int s = offdev_run_until_stopped(&d, 300);
    CHECK(s == 30);                               // 30 s after entering
    CHECK(d.ev == BITAIR_OFF_EV_COOLED);
    CHECK(d.reg == BITAIR_FAN_REG_OFF && d.reason == BITAIR_FAN_REASON_NONE);
    CHECK(strcmp(bitair_off_phase_name(d.off.phase), "off") == 0);
    for (int i = 0; i < 600; i++) offdev_tick(&d);
    CHECK(d.mining_paused && d.reg == 0 && d.off.phase == BITAIR_OFF_STOPPED);

    d.mode = BITAIR_FAN_AUTO;                     // resume from AxeOS
    offdev_tick(&d);
    CHECK(d.ev == BITAIR_OFF_EV_EXIT);
    CHECK(!d.mining_paused && d.hashing && d.off.phase == BITAIR_OFF_NONE && !d.off.we_paused);
    CHECK(d.reg == BITAIR_FAN_REG_AUTO);
    CHECK(strcmp(bitair_off_phase_name(BITAIR_OFF_NONE), "none") == 0);
}

static void test_off_cooldown_limits(void)
{
    offdev_t d;
    // Chip above 45 C at the last valid reading: unreadable afterwards, so the
    // fan runs for the 3 min maximum.
    offdev_init(&d, BITAIR_FAN_TURBO);
    d.chip = 49.9f;
    offdev_tick(&d);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    CHECK(d.off.last_chip > 49.0f);
    CHECK(offdev_run_until_stopped(&d, 400) == 180);
    CHECK(d.reg == 0);

    // Regulator still hot at 3 min (it can't cool here): the fan keeps going
    // until it reads under 50 C, at most 15 min (it used to stop at 180 s).
    offdev_init(&d, BITAIR_FAN_TURBO);
    d.chip = 49.9f;
    d.vr = 75.0f;
    offdev_tick(&d);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    int hot = offdev_run_until_stopped(&d, 2000);
    // 75 C -> 50 C at 0.1 C/s while idle = about 250 s, past the 180 s mark
    CHECK(hot > 180 && hot < 300);
    CHECK(d.off.last_vr < BITAIR_OFF_VR_COOL_C);
    // A regulator that never cools: stop at the 15 min hard limit.
    offdev_init(&d, BITAIR_FAN_TURBO);
    d.vr = 100.0f;
    offdev_tick(&d);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    int never = -1;
    for (int i = 1; i <= 3000; i++) {
        d.vr = 100.0f;
        offdev_tick(&d);
        if (d.off.phase == BITAIR_OFF_STOPPED) { never = i; break; }
    }
    CHECK(never == 900);    // 15 min after entering Off
    CHECK(d.reg == 0);

    // Regulator at 55 C: cools 0.1 C/s while idle, under 50 C after ~51 s
    offdev_init(&d, BITAIR_FAN_SILENT);
    d.vr = 55.0f;
    offdev_tick(&d);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    int s = offdev_run_until_stopped(&d, 400);
    CHECK(s > 30 && s < 60);
    CHECK(d.off.last_vr < BITAIR_OFF_VR_COOL_C);

    // Never below the 30 s minimum, even fully cold
    offdev_init(&d, BITAIR_FAN_SILENT);
    d.chip = 30.0f;
    d.vr = 30.0f;
    d.mode = BITAIR_FAN_OFF;
    CHECK(offdev_run_until_stopped(&d, 400) == 31);

    // ASIC stops one step late: the chip reading of that step still counts,
    // and the 65 C turbo latch wins until the core is off.
    offdev_init(&d, BITAIR_FAN_AUTO);
    d.stop_lag = true;
    d.chip = 66.0f;
    offdev_tick(&d);
    CHECK(d.reg == BITAIR_FAN_REG_TURBO && d.reason == BITAIR_FAN_REASON_TEMP);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    CHECK(d.mining_paused && d.hashing);          // power management not there yet
    CHECK(d.reg == BITAIR_FAN_REG_TURBO && d.reason == BITAIR_FAN_REASON_TEMP);
    offdev_tick(&d);
    CHECK(!d.hashing && d.reg == BITAIR_FAN_REG_SILENT && d.reason == BITAIR_FAN_REASON_OFF_COOLDOWN);
    CHECK(d.off.last_chip >= 66.0f);
    CHECK(offdev_run_until_stopped(&d, 400) == 179);
}

static void test_off_button(void)
{
    // GPIO40 'off' from the purifier's own buttons goes through the debounce
    // and sets the same fan mode setting as AxeOS.
    offdev_t d;
    offdev_init(&d, BITAIR_FAN_SILENT);
    bitair_input_debounce_t deb;
    bitair_input_debounce_init(&deb);
    bitair_input_event_t ev = BITAIR_INPUT_EVENT_NONE;
    for (int i = 0; i < 5; i++) ev = bitair_input_debounce_feed(&deb, bitair_classify_duty(50.0f), 5);
    CHECK(ev == BITAIR_INPUT_EVENT_BASELINE);     // baseline is not applied
    offdev_tick(&d);
    CHECK(!d.mining_paused);
    for (int i = 0; i < 5; i++) ev = bitair_input_debounce_feed(&deb, bitair_classify_duty(0.0f), 5);
    CHECK(ev == BITAIR_INPUT_EVENT_CHANGED && deb.accepted == BITAIR_FAN_OFF);
    d.mode = deb.accepted;
    offdev_tick(&d);
    CHECK(d.mining_paused && d.off.we_paused && d.off.phase == BITAIR_OFF_COOLDOWN);
    CHECK(d.reg == BITAIR_FAN_REG_SILENT);
    CHECK(offdev_run_until_stopped(&d, 400) > 0 && d.reg == 0);
    // Button back to Light: resume
    for (int i = 0; i < 5; i++) ev = bitair_input_debounce_feed(&deb, bitair_classify_duty(50.0f), 5);
    CHECK(ev == BITAIR_INPUT_EVENT_CHANGED && deb.accepted == BITAIR_FAN_SILENT);
    d.mode = deb.accepted;
    offdev_tick(&d);
    CHECK(!d.mining_paused && d.hashing && d.reg == BITAIR_FAN_REG_SILENT && d.off.phase == BITAIR_OFF_NONE);
}

static void test_off_overheat(void)
{
    offdev_t d;
    offdev_init(&d, BITAIR_FAN_AUTO);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    for (int i = 0; i < 10; i++) offdev_tick(&d);
    CHECK(d.off.phase == BITAIR_OFF_COOLDOWN && d.reg == BITAIR_FAN_REG_SILENT);
    d.overheat = true;                            // overheat safe mode during the cooldown
    offdev_tick(&d);
    CHECK(d.reg == BITAIR_FAN_REG_TURBO && d.reason == BITAIR_FAN_REASON_OVERHEAT);
    for (int i = 0; i < 60; i++) offdev_tick(&d);
    CHECK(d.off.phase == BITAIR_OFF_STOPPED);     // the cooldown timer kept running
    CHECK(d.reg == BITAIR_FAN_REG_TURBO && d.reason == BITAIR_FAN_REASON_OVERHEAT);   // overheat still wins
    d.overheat = false;
    offdev_tick(&d);
    CHECK(d.reg == 0 && d.mining_paused);
    // Leaving Off while the overheat flag is set: pause released, overheat
    // still keeps the ASIC off and the fan at Turbo.
    d.overheat = true;
    d.mode = BITAIR_FAN_SILENT;
    offdev_tick(&d);
    CHECK(!d.mining_paused && !d.hashing && d.reg == BITAIR_FAN_REG_TURBO);
}

static void test_off_pause_ownership(void)
{
    offdev_t d;
    // Mining already paused (POST /api/system/pause): Off does not take it over
    offdev_init(&d, BITAIR_FAN_AUTO);
    d.mining_paused = true;
    offdev_tick(&d);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    CHECK(d.mining_paused && !d.off.we_paused);
    offdev_run_until_stopped(&d, 400);
    d.mode = BITAIR_FAN_AUTO;
    offdev_tick(&d);
    CHECK(d.ev == BITAIR_OFF_EV_EXIT && d.mining_paused);   // the other pause stays

    // Pause released elsewhere while Off: re-asserted, and a short restart of
    // the ASIC starts a new cooldown.
    offdev_init(&d, BITAIR_FAN_AUTO);
    d.mode = BITAIR_FAN_OFF;
    offdev_run_until_stopped(&d, 400);
    d.mining_paused = false;                      // e.g. POST /api/system/resume
    d.hashing = true;
    offdev_tick(&d);
    CHECK(d.ev == BITAIR_OFF_EV_REHEAT && d.mining_paused && d.off.phase == BITAIR_OFF_COOLDOWN);
    CHECK(d.reg == BITAIR_FAN_REG_SILENT);
    CHECK(offdev_run_until_stopped(&d, 400) > 0);

    // The app link still wants mining paused: leaving Off keeps the pause
    offdev_init(&d, BITAIR_FAN_AUTO);
    d.mode = BITAIR_FAN_OFF;
    offdev_tick(&d);
    CHECK(d.off.we_paused);
    d.keep_paused = true;
    d.mode = BITAIR_FAN_AUTO;
    offdev_tick(&d);
    CHECK(d.ev == BITAIR_OFF_EV_EXIT && d.mining_paused && !d.off.we_paused);

    // Floor never lowers the register and never exceeds the cap
    bitair_off_t s;
    bitair_off_init(&s);
    bool raised = true;
    CHECK(bitair_off_fan_floor(0, &s, &raised) == 0 && !raised);
    s.phase = BITAIR_OFF_COOLDOWN;
    for (int r = 0; r < 256; r++) {
        uint8_t o = bitair_off_fan_floor((uint8_t)r, &s, &raised);
        CHECK(o <= BITAIR_FAN_REG_MAX && o >= BITAIR_FAN_REG_SILENT);
        CHECK(raised == (r < BITAIR_FAN_REG_SILENT));
    }
    s.phase = BITAIR_OFF_STOPPED;
    CHECK(bitair_off_fan_floor(0, &s, &raised) == 0 && !raised);
    CHECK(bitair_off_fan_floor(0, NULL, &raised) == 0 && !raised);

    // Power trip fan floor: Medium while a trip holds, except once Off has
    // stopped mining and cooled down (the chip is off, Off means fan off).
    bitair_off_init(&s);
    CHECK(bitair_trip_fan_floor(0, true, &s, &raised) == BITAIR_FAN_REG_AUTO && raised);
    CHECK(bitair_trip_fan_floor(BITAIR_FAN_REG_SILENT, true, NULL, &raised) == BITAIR_FAN_REG_AUTO && raised);
    CHECK(bitair_trip_fan_floor(BITAIR_FAN_REG_MAX, true, &s, &raised) == BITAIR_FAN_REG_MAX && !raised);
    CHECK(bitair_trip_fan_floor(0, false, &s, &raised) == 0 && !raised);
    s.phase = BITAIR_OFF_COOLDOWN;
    CHECK(bitair_trip_fan_floor(BITAIR_FAN_REG_SILENT, true, &s, &raised) == BITAIR_FAN_REG_AUTO && raised);
    s.phase = BITAIR_OFF_STOPPED;
    CHECK(bitair_trip_fan_floor(0, true, &s, &raised) == 0 && !raised);
}

// Findings FX-3: the migration marker across rollbacks and downgrades. A unit
// model of NVS that mirrors SYSTEM_check_firmware_migration (last_fw_fp),
// bitair_fw_lineage_check, presets_boot and presets_mig_commit_poll. The
// marker writes come from bitair_mig_marker_step, as in bitair.c.
typedef struct {
    char id[16];
    bool id_set;
    bool core_set;
    uint16_t mhz, mv;
    uint16_t schema;       // oc_preset_mig, 0 when missing
    char last_fp[32];      // last_fw_fp, "" when missing
    char seen_fp[32];      // oc_preset_fw
    bool seen_set;
    char kept_fp[32];      // oc_preset_keep
    bool kept_set;
    bool on_commit;        // RAM of the running build
    bitair_mig_state_t mig;
} unit_t;

static void unit_mig_apply(unit_t *u, const bitair_mig_out_t *o)
{
    if (o->write_schema) u->schema = o->schema;
}

static void unit_set(unit_t *u, const char *id, uint16_t mhz, uint16_t mv)
{
    u->id_set = id != NULL;
    snprintf(u->id, sizeof(u->id), "%s", id ? id : "");
    u->core_set = true;
    u->mhz = mhz;
    u->mv = mv;
}

#define UNIT_IS(u, ID, F, V) CHECK(strcmp((u).id, ID) == 0 && (u).mhz == (F) && (u).mv == (V))

// A boot of a build that keeps the marker (this one or later), fingerprint fp.
static void unit_boot(unit_t *u, const char *fp, bool trial)
{
    char prev[32];
    snprintf(prev, sizeof(prev), "%s", u->last_fp);
    if (strcmp(u->last_fp, fp) != 0) snprintf(u->last_fp, sizeof(u->last_fp), "%s", fp);
    memset(&u->mig, 0, sizeof(u->mig));             // a new boot: RAM starts clear
    bitair_mig_in_t in = {.prev_fp = prev, .current_fp = fp, .seen_fp = u->seen_set ? u->seen_fp : NULL,
                          .kept_fp = u->kept_set ? u->kept_fp : NULL, .stored_schema = u->schema};
    bitair_mig_out_t o;
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &u->mig, &o);
    unit_mig_apply(u, &o);
    if (o.write_fw) {
        snprintf(u->seen_fp, sizeof(u->seen_fp), "%s", fp);
        u->seen_set = true;
    }
    if (o.write_kept) {
        snprintf(u->kept_fp, sizeof(u->kept_fp), "%s", fp);
        u->kept_set = true;
    }
    bitair_mig_in_t bin = {.stored_schema = u->schema, .trial_pending = trial};
    bitair_mig_out_t bo;
    bitair_mig_marker_step(BITAIR_MIG_BOOT, &bin, &u->mig, &bo);
    uint16_t schema = bo.boot_schema;
    int idx = -9;
    bitair_preset_boot_t act =
        bitair_preset_boot_resolve(u->id_set ? u->id : NULL, u->core_set, schema, (float)u->mhz, u->mv, &idx);
    const bitair_preset_t *p = bitair_preset_get(idx);
    switch (act) {
        case BITAIR_PRESET_BOOT_APPLY:
            CHECK(p != NULL);
            if (p) unit_set(u, p->id, p->frequency_mhz, p->core_voltage_mv);
            break;
        case BITAIR_PRESET_BOOT_SET_ID:
            CHECK(p != NULL);
            if (p) unit_set(u, p->id, u->mhz, u->mv);
            break;
        case BITAIR_PRESET_BOOT_SET_CUSTOM:
            unit_set(u, "custom", u->mhz, u->mv);
            break;
        case BITAIR_PRESET_BOOT_KEEP:
        default:
            break;
    }
    unit_mig_apply(u, &bo);                         // after the preset writes
    u->on_commit = u->mig.on_commit;
}

// The trial commits: the next bitair task pass (POLL with no trial pending).
static void unit_commit(unit_t *u)
{
    bitair_mig_in_t in = {.trial_pending = true};
    bitair_mig_out_t o;
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &u->mig, &o);   // still in the trial: nothing
    CHECK(!o.write_schema);
    in.trial_pending = false;
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &u->mig, &o);
    unit_mig_apply(u, &o);
    u->on_commit = u->mig.on_commit;
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &u->mig, &o);   // once only
    CHECK(!o.write_schema);
}

// A boot of air.6 or older: writes last_fw_fp, knows nothing about the marker.
static void unit_boot_old(unit_t *u, const char *fp)
{
    snprintf(u->last_fp, sizeof(u->last_fp), "%s", fp);
    u->on_commit = false;
    memset(&u->mig, 0, sizeof(u->mig));
}

// air.7 and older install the next build over the web UI: last_fw_fp is
// emptied just before the restart (findings L6-1). Builds from here on don't.
static void unit_web_update_old(unit_t *u)
{
    u->last_fp[0] = '\0';
}

static unit_t unit_on_air6(const char *id, uint16_t mhz, uint16_t mv)
{
    unit_t u;
    memset(&u, 0, sizeof(u));
    unit_set(&u, id, mhz, mv);
    unit_boot_old(&u, "air6");
    return u;
}

// A boot of a build of main before the Quiet removal ("pre7"): keeps the
// marker (oc_preset_fw, last_fw_fp) at schema 1.
// Its own preset rules are not modelled: tests set the values it leaves.
static void unit_boot_pre7(unit_t *u)
{
    char prev[32];
    snprintf(prev, sizeof(prev), "%s", u->last_fp);
    bool foreign = bitair_fw_foreign_between(prev, "pre7", u->seen_set ? u->seen_fp : NULL);
    if (foreign) u->schema = 0;
    snprintf(u->last_fp, sizeof(u->last_fp), "%s", "pre7");
    snprintf(u->seen_fp, sizeof(u->seen_fp), "%s", "pre7");
    u->seen_set = true;
    if (u->schema < 1) u->schema = 1;
    u->on_commit = false;
    memset(&u->mig, 0, sizeof(u->mig));
}

static unit_t unit_on_pre7(const char *id, uint16_t mhz, uint16_t mv)
{
    unit_t u;
    memset(&u, 0, sizeof(u));
    unit_set(&u, id, mhz, mv);
    unit_boot_pre7(&u);
    return u;
}

// A released air.7: marker at schema 2, but it empties last_fw_fp on updates
// and knows no oc_preset_keep.
static void unit_boot_rel7(unit_t *u)
{
    unit_boot_pre7(u);
    snprintf(u->last_fp, sizeof(u->last_fp), "%s", "rel7");
    snprintf(u->seen_fp, sizeof(u->seen_fp), "%s", "rel7");
    u->schema = 2;
}

// The marker writes of bitair_mig_marker_step, step by step (what bitair.c
// writes to NVS at each point of a boot).
static void test_mig_marker_step(void)
{
    const uint16_t M = BITAIR_PRESET_MIGRATION_SCHEMA;
    bitair_mig_state_t st;
    bitair_mig_out_t o;

    // Update trial that commits: air.6 -> air7, nothing stored yet.
    memset(&st, 0, sizeof(st));
    bitair_mig_in_t in = {.prev_fp = "air6", .current_fp = "air7", .seen_fp = NULL, .stored_schema = 0};
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &st, &o);
    CHECK(!st.foreign && !o.write_schema && o.write_fw);
    in = (bitair_mig_in_t){.stored_schema = 0, .trial_pending = true};
    bitair_mig_marker_step(BITAIR_MIG_BOOT, &in, &st, &o);
    CHECK(o.boot_schema == 0 && o.store == BITAIR_PRESET_SCHEMA_ON_COMMIT && !o.write_schema && st.on_commit);
    in = (bitair_mig_in_t){.trial_pending = true};
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &st, &o);       // trial still running
    CHECK(!o.write_schema && st.on_commit);
    in.trial_pending = false;
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &st, &o);       // committed
    CHECK(o.write_schema && o.schema == M && !st.on_commit);
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &st, &o);       // only once
    CHECK(!o.write_schema);

    // Restart after the commit: same build, marker kept, nothing written.
    memset(&st, 0, sizeof(st));
    in = (bitair_mig_in_t){.prev_fp = "air7", .current_fp = "air7", .seen_fp = "air7", .stored_schema = M};
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &st, &o);
    CHECK(!st.foreign && !o.write_schema && !o.write_fw);
    in = (bitair_mig_in_t){.stored_schema = M, .trial_pending = false};
    bitair_mig_marker_step(BITAIR_MIG_BOOT, &in, &st, &o);
    CHECK(o.boot_schema == M && o.store == BITAIR_PRESET_SCHEMA_NONE && !o.write_schema && !st.on_commit);

    // Downgrade to air.6 after the commit, then an update to air8 (trial).
    // air.6 left last_fw_fp = air6, oc_preset_fw still says air7.
    memset(&st, 0, sizeof(st));
    in = (bitair_mig_in_t){.prev_fp = "air6", .current_fp = "air8", .seen_fp = "air7", .stored_schema = M};
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &st, &o);
    CHECK(st.foreign && o.write_schema && o.schema == 0 && o.write_fw);
    // presets_boot may still read the old schema (queued write): it migrates from 0.
    in = (bitair_mig_in_t){.stored_schema = M, .trial_pending = true};
    bitair_mig_marker_step(BITAIR_MIG_BOOT, &in, &st, &o);
    CHECK(o.boot_schema == 0 && o.store == BITAIR_PRESET_SCHEMA_ON_COMMIT && !o.write_schema && st.on_commit);
    in = (bitair_mig_in_t){.trial_pending = false};
    bitair_mig_marker_step(BITAIR_MIG_POLL, &in, &st, &o);
    CHECK(o.write_schema && o.schema == M);
    // Same downgrade, then the new build over USB (no trial): stored at boot.
    memset(&st, 0, sizeof(st));
    in = (bitair_mig_in_t){.prev_fp = "air6", .current_fp = "air8", .seen_fp = "air7", .stored_schema = M};
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &st, &o);
    CHECK(st.foreign && o.write_schema && o.schema == 0);
    in = (bitair_mig_in_t){.stored_schema = 0, .trial_pending = false};
    bitair_mig_marker_step(BITAIR_MIG_BOOT, &in, &st, &o);
    CHECK(o.boot_schema == 0 && o.store == BITAIR_PRESET_SCHEMA_NOW && o.write_schema && o.schema == M);
    CHECK(!st.on_commit);
    // A foreign build with no schema stored: nothing to clear.
    memset(&st, 0, sizeof(st));
    in = (bitair_mig_in_t){.prev_fp = "air6", .current_fp = "air7", .seen_fp = "air7", .stored_schema = 0};
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &st, &o);
    CHECK(st.foreign && !o.write_schema && !o.write_fw);
    // No current fingerprint: oc_preset_fw isn't written.
    memset(&st, 0, sizeof(st));
    in = (bitair_mig_in_t){.prev_fp = "air7", .current_fp = "", .seen_fp = "air7", .stored_schema = M};
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &st, &o);
    CHECK(!o.write_fw);
    in.current_fp = NULL;
    bitair_mig_marker_step(BITAIR_MIG_LINEAGE, &in, &st, &o);
    CHECK(!o.write_fw);
}

static void test_preset_migration_lineage(void)
{
    // Pure rules.
    CHECK(!bitair_fw_foreign_between(NULL, "air7", "air7"));
    CHECK(!bitair_fw_foreign_between("", "air7", "air7"));        // custom www reset clears last_fw_fp
    CHECK(!bitair_fw_foreign_between("air6", "air7", NULL));      // first marker-aware build
    CHECK(!bitair_fw_foreign_between("air6", "air7", ""));
    CHECK(!bitair_fw_foreign_between("air7", "air7", "air7"));    // plain restart
    CHECK(!bitair_fw_foreign_between("air7", "air7", "old"));     // same build again (lost oc_preset_fw write)
    CHECK(!bitair_fw_foreign_between("air7", "air8", "air7"));    // update between marker-aware builds
    CHECK(bitair_fw_foreign_between("air6", "air7", "air7"));     // air.6 ran in between
    CHECK(bitair_fw_foreign_between("air6", "air8", "air7"));
    CHECK(bitair_fw_foreign_emptied("", "air8", "air8") && bitair_fw_foreign_emptied(NULL, "air8", "air8"));
    CHECK(!bitair_fw_foreign_emptied("", "air7", NULL));          // marker of a build that empties last_fw_fp
    CHECK(!bitair_fw_foreign_emptied("", "air7", "air8"));        // such a build ran last
    CHECK(!bitair_fw_foreign_emptied("", NULL, "air8") && !bitair_fw_foreign_emptied("", "", ""));
    CHECK(!bitair_fw_foreign_emptied("air8", "air8", "air8"));
    CHECK(bitair_preset_schema_when(0, false) == BITAIR_PRESET_SCHEMA_NOW);
    CHECK(bitair_preset_schema_when(0, true) == BITAIR_PRESET_SCHEMA_ON_COMMIT);
    CHECK(bitair_preset_schema_when(BITAIR_PRESET_MIGRATION_SCHEMA, false) == BITAIR_PRESET_SCHEMA_NONE);
    CHECK(bitair_preset_schema_when(BITAIR_PRESET_MIGRATION_SCHEMA, true) == BITAIR_PRESET_SCHEMA_NONE);
    CHECK(bitair_preset_schema_when(0xFFFF, true) == BITAIR_PRESET_SCHEMA_NONE);

    // 1. Trial rollback. air.6 Stock 600/1150 updates, the trial migrates it,
    // then rolls back. air.6's overheat recovery stores Quiet 525/1150 with
    // the id quiet. The next update migrates that too.
    unit_t u = unit_on_air6("stock", 600, 1150);
    unit_boot(&u, "air7", true);
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == 0 && u.on_commit);
    unit_boot(&u, "air7", true);                    // a restart inside the trial: no change
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == 0);
    unit_boot_old(&u, "air6");                      // rollback
    unit_set(&u, "quiet", 525, 1150);               // air.6 overheat recovery
    unit_boot(&u, "air7", true);
    UNIT_IS(u, "stock", 600, 1200);
    unit_commit(&u);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "stock", 600, 1200);
    // After the commit a hand-picked old pair stays, restart after restart.
    unit_set(&u, "custom", 600, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 600, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 600, 1150);
    // ... and across an update to a later build (trial and commit).
    unit_boot(&u, "air8", true);
    UNIT_IS(u, "custom", 600, 1150);
    unit_commit(&u);
    unit_boot(&u, "air8", false);
    UNIT_IS(u, "custom", 600, 1150);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);

    // 2. Rollback without anything stored in between: air.6 relabels Stock
    // 600/1200 to custom (values kept). The user picks Stock on air.6 again
    // (600/1150) and updates: it moves.
    u = unit_on_air6("stock", 600, 1150);
    unit_boot(&u, "air7", true);
    unit_boot_old(&u, "air6");
    unit_set(&u, "custom", 600, 1200);
    unit_set(&u, "stock", 600, 1150);
    unit_boot(&u, "air7", true);
    UNIT_IS(u, "stock", 600, 1200);
    unit_commit(&u);

    // 3. Downgrade after the commit, then an update again.
    u = unit_on_air6("quiet", 525, 1150);
    unit_boot(&u, "air7", true);
    unit_commit(&u);
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    unit_boot_old(&u, "air6");                      // manual downgrade
    unit_set(&u, "stock", 600, 1150);               // picked on air.6
    unit_boot(&u, "air7", true);                    // the same build again
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == 0);                           // a restart before the commit still migrates
    // Until the commit every boot runs the migration again. It only moves the
    // two old pairs, so values that moved already stay as they are.
    unit_boot(&u, "air7", true);
    UNIT_IS(u, "stock", 600, 1200);
    unit_commit(&u);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    unit_set(&u, "custom", 525, 1150);              // now a hand pick: stays
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 525, 1150);
    // Downgrade, then a later build installed over USB (no trial).
    unit_boot_old(&u, "air6");
    unit_boot(&u, "air8", false);
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);

    // 4. New install over USB or the browser (no trial, nothing stored):
    // Stock, and the migration is stored at once. Later hand picks stay.
    memset(&u, 0, sizeof(u));
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA && !u.on_commit);
    unit_set(&u, "custom", 525, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 525, 1150);
    // Heatbit stock firmware first (600/1150, no last_fw_fp), installed over USB.
    memset(&u, 0, sizeof(u));
    unit_set(&u, NULL, 600, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);

    // 5. Update from air.6 that commits: the migration runs exactly once.
    u = unit_on_air6("custom", 610, 1210);
    unit_boot(&u, "air7", true);
    UNIT_IS(u, "custom", 610, 1210);
    unit_commit(&u);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    unit_set(&u, "custom", 600, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 600, 1150);

    // 6. Findings L6-1: a downgrade to air.6, then an update over the web UI.
    // air.6 empties last_fw_fp, the marker of this build still shows it.
    unit_boot_old(&u, "air6");
    unit_set(&u, "stock", 600, 1150);
    unit_web_update_old(&u);
    unit_boot(&u, "air8", true);
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == 0);
    unit_commit(&u);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    unit_set(&u, "custom", 600, 1150);              // a hand pick afterwards stays
    unit_boot(&u, "air8", false);
    unit_boot(&u, "air9", true);                    // also over an update from this build
    unit_commit(&u);
    UNIT_IS(u, "custom", 600, 1150);
    // The same build again after air.6 switched slots or updated.
    unit_boot_old(&u, "air6");
    unit_set(&u, "quiet", 525, 1150);
    unit_web_update_old(&u);
    unit_boot(&u, "air9", true);
    UNIT_IS(u, "stock", 600, 1200);
    // An update from the released air.7 also comes with an empty last_fw_fp:
    // a pair picked by hand there never moves, on the first update ...
    memset(&u, 0, sizeof(u));
    unit_boot_rel7(&u);
    unit_set(&u, "custom", 600, 1150);
    unit_web_update_old(&u);
    unit_boot(&u, "air8", true);
    UNIT_IS(u, "custom", 600, 1150);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA && u.kept_set);
    // ... and after a rollback or downgrade to air.7 and back.
    unit_boot_rel7(&u);
    unit_web_update_old(&u);
    unit_boot(&u, "air8", true);
    unit_boot(&u, "air8", true);
    UNIT_IS(u, "custom", 600, 1150);
    // Documented gap: air.7, air.6, then an update can't be told apart.
    unit_boot_rel7(&u);
    unit_boot_old(&u, "air6");
    unit_web_update_old(&u);
    unit_boot(&u, "air8", true);
    UNIT_IS(u, "custom", 600, 1150);

    // 7. Update from a build of main before the Quiet removal (schema 1, keeps
    // the marker, Quiet 525/1175 was a preset). The raised schema runs the
    // migration once more.
    u = unit_on_pre7("quiet", 525, 1175);             // Quiet, or that build's overheat recovery
    unit_boot(&u, "air7", true);
    UNIT_IS(u, "stock", 600, 1200);
    CHECK(u.schema == 1 && u.on_commit);            // marker waits for the trial
    unit_boot(&u, "air7", true);                    // restart inside the trial: no change
    UNIT_IS(u, "stock", 600, 1200);
    unit_commit(&u);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "stock", 600, 1200);
    // Its Custom values stay, also a custom 525/1175; the old pairs move.
    u = unit_on_pre7("custom", 525, 1175);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 525, 1175);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    u = unit_on_pre7("custom", 525, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "stock", 600, 1200);
    u = unit_on_pre7("custom", 600, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "stock", 600, 1200);
    u = unit_on_pre7("performance", 650, 1200);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "performance", 650, 1200);
    u = unit_on_pre7("max", 675, 1225);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "max", 675, 1225);
    // Trial rollback to that build: the marker stays at 1, so a Quiet picked
    // there moves on the next update.
    u = unit_on_pre7("stock", 600, 1200);
    unit_boot(&u, "air7", true);
    unit_boot_pre7(&u);                             // rollback
    CHECK(u.schema == 1);
    unit_set(&u, "quiet", 525, 1175);
    unit_boot(&u, "air7", true);
    UNIT_IS(u, "stock", 600, 1200);
    unit_commit(&u);
    // Downgrade to that build after the commit: it keeps the marker, so the next
    // update doesn't migrate again. A Quiet picked there is an unknown id and
    // stays as Custom 525/1175 (documented).
    unit_boot_pre7(&u);
    CHECK(u.schema == BITAIR_PRESET_MIGRATION_SCHEMA);
    unit_set(&u, "quiet", 525, 1175);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 525, 1175);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "custom", 525, 1175);
    // Downgrade to air.6 and back: air.6's old pairs move again.
    unit_boot_old(&u, "air6");
    unit_set(&u, "quiet", 525, 1150);
    unit_boot(&u, "air7", false);
    UNIT_IS(u, "stock", 600, 1200);
}

int main(void)
{
    test_mode_names();
    test_mode_regs();
    test_cap_exhaustive();
    test_safety();
    test_duty_classify();
    test_duty_from_edges();
    test_debounce();
    test_input_apply();
    test_tpm300a();
    test_aht20();
    test_led();
    test_presets();
    test_preset_boot_migration();
    test_mig_marker_step();
    test_preset_migration_lineage();
    test_preset_poll();
    test_beyond_spec_pairs();
    test_bitair_asic_options();
    test_fan_writer();
    test_curve();
    test_thermal_step_down();
    test_thermal_floor();
    test_thermal_recovery();
    test_thermal_no_oscillation();
    test_thermal_manual_and_limits();
    test_thermal_other_caps();
    test_air_quality();
    test_filter();
    test_off_axeos();
    test_off_cooldown_limits();
    test_off_button();
    test_off_overheat();
    test_off_pause_ownership();
    test_ramp_and_order();
    test_boot_init_owner();
    test_edges_consistent();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
