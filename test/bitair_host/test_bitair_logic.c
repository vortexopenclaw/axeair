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
    CHECK(bitair_preset_index("quiet") == 0);
    CHECK(bitair_preset_index("stock") == 1);
    CHECK(bitair_preset_index("performance") == 2);
    CHECK(bitair_preset_index("max") == 3);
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
        if (i > 0) {
            CHECK(p->frequency_mhz > bitair_preset_get(i - 1)->frequency_mhz);
            CHECK(p->expected_power_w > bitair_preset_get(i - 1)->expected_power_w);
            CHECK(p->min_fan >= bitair_preset_get(i - 1)->min_fan);
        }
        CHECK(bitair_preset_match(p->frequency_mhz, p->core_voltage_mv) == i);
    }
    CHECK(bitair_preset_get(BITAIR_PRESET_COUNT - 1)->beyond_spec);
    CHECK(bitair_preset_get(4) == NULL && bitair_preset_get(-1) == NULL);
    CHECK(bitair_preset_match(600.0f, 1200) == BITAIR_PRESET_CUSTOM);
    CHECK(bitair_preset_match(601.0f, 1150) == BITAIR_PRESET_CUSTOM);

    bitair_fan_reason_t r = BITAIR_FAN_REASON_NONE;
    CHECK(bitair_fan_apply_preset_min(0x17, BITAIR_FAN_TURBO, true, &r) == 0x2F && r == BITAIR_FAN_REASON_PRESET_MIN);
    r = BITAIR_FAN_REASON_NONE;
    CHECK(bitair_fan_apply_preset_min(0x17, BITAIR_FAN_TURBO, false, &r) == 0x17 && r == BITAIR_FAN_REASON_NONE);
    CHECK(bitair_fan_apply_preset_min(0x2F, BITAIR_FAN_AUTO, true, &r) == 0x2F && r == BITAIR_FAN_REASON_NONE);
    CHECK(bitair_fan_apply_preset_min(0x00, BITAIR_FAN_AUTO, true, &r) == 0x23);
    CHECK(bitair_fan_apply_preset_min(0x00, BITAIR_FAN_MANUAL, true, NULL) == 0x00);
}

static void test_stepdown(void)
{
    const int64_t S = 1000000;
    bitair_stepdown_t st = {0};
    bitair_step_reason_t why;
    // Below every limit: nothing.
    CHECK(bitair_stepdown_eval(&st, 3, 60.0f, 70.0f, 25.0f, 28.0f, 100 * S, &why) == -1 && why == BITAIR_STEP_NONE);
    // Chip at 67 C must hold for 10 s.
    CHECK(bitair_stepdown_eval(&st, 3, 67.0f, 70.0f, 25.0f, 28.0f, 101 * S, &why) == -1 && why == BITAIR_STEP_CHIP_TEMP);
    CHECK(bitair_stepdown_eval(&st, 3, 67.5f, 70.0f, 25.0f, 28.0f, 110 * S, &why) == -1);
    CHECK(bitair_stepdown_eval(&st, 3, 68.0f, 70.0f, 25.0f, 28.0f, 111 * S, &why) == 2);
    // Cooldown: another 10 s over the limit within 60 s does not step again.
    CHECK(bitair_stepdown_eval(&st, 2, 68.0f, 70.0f, 25.0f, 28.0f, 112 * S, &why) == -1);
    CHECK(bitair_stepdown_eval(&st, 2, 68.0f, 70.0f, 25.0f, 28.0f, 125 * S, &why) == -1);
    CHECK(bitair_stepdown_eval(&st, 2, 68.0f, 70.0f, 25.0f, 28.0f, 171 * S, &why) == 1);
    // A dip below the limit resets the hold timer.
    bitair_stepdown_t s2 = {0};
    CHECK(bitair_stepdown_eval(&s2, 3, 50.0f, 80.0f, 20.0f, 28.0f, 0 * S + 1, &why) == -1 && why == BITAIR_STEP_VR_TEMP);
    CHECK(bitair_stepdown_eval(&s2, 3, 50.0f, 79.0f, 20.0f, 28.0f, 5 * S, &why) == -1 && why == BITAIR_STEP_NONE);
    CHECK(bitair_stepdown_eval(&s2, 3, 50.0f, 81.0f, 20.0f, 28.0f, 9 * S, &why) == -1);
    CHECK(bitair_stepdown_eval(&s2, 3, 50.0f, 81.0f, 20.0f, 28.0f, 18 * S, &why) == -1);
    CHECK(bitair_stepdown_eval(&s2, 3, 50.0f, 81.0f, 20.0f, 28.0f, 19 * S, &why) == 2);
    // Power limit.
    bitair_stepdown_t s3 = {0};
    CHECK(bitair_stepdown_eval(&s3, 2, 50.0f, 60.0f, 28.5f, 28.0f, 1, &why) == -1 && why == BITAIR_STEP_POWER);
    CHECK(bitair_stepdown_eval(&s3, 2, 50.0f, 60.0f, 28.5f, 28.0f, 10 * S + 1, &why) == 1);
    // Lowest preset and custom never step; invalid temperatures are ignored.
    bitair_stepdown_t s4 = {0};
    CHECK(bitair_stepdown_eval(&s4, 0, 90.0f, 90.0f, 40.0f, 28.0f, 1, &why) == -1);
    CHECK(bitair_stepdown_eval(&s4, 0, 90.0f, 90.0f, 40.0f, 28.0f, 100 * S, &why) == -1);
    CHECK(bitair_stepdown_eval(&s4, BITAIR_PRESET_CUSTOM, 90.0f, 90.0f, 40.0f, 28.0f, 200 * S, &why) == -1);
    bitair_stepdown_t s5 = {0};
    CHECK(bitair_stepdown_eval(&s5, 3, 127.75f, -1.0f, 20.0f, 28.0f, 1, &why) == -1 && why == BITAIR_STEP_NONE);
    CHECK(bitair_stepdown_eval(&s5, 3, 127.75f, -1.0f, 20.0f, 28.0f, 100 * S, &why) == -1);
    CHECK(strcmp(bitair_step_reason_name(BITAIR_STEP_POWER), "power") == 0);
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
    test_tpm300a();
    test_aht20();
    test_led();
    test_presets();
    test_stepdown();
    test_air_quality();
    test_filter();
    test_off_axeos();
    test_off_cooldown_limits();
    test_off_button();
    test_off_overheat();
    test_off_pause_ownership();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
