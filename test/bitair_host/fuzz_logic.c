// Adversarial host tests for the Bitair pure logic. Compiles the repository's
// bitair_logic.c, bitair_power.c and bitair_ota_logic.c with ASan + UBSan.
//
// FUZZ_SCALE (percent, default 100) scales the random iteration counts.
// test/bitair_host/run.sh uses 10 to keep CI fast. The directed probes and
// the exhaustive parts always run in full.
//
//   1. GPIO40 duty parser + capture gap filter + debounce (fuzz, stall model)
//   2. Fuse limiter state machine (random walk invariants, directed probes
//      for staleness, over-range and the sensor-fallback path)
//   3. Thermal step-down (random walk invariants, at_floor)
//   4. Frequency ramp helper, overheat recovery setting, PATCH range
//   5. Early-boot guard record (random RTC contents, bit flips, boot
//      sequences together with the NVS trial counter)
//   6. Slot policy and /api/system/boot policy (exhaustive)
//
// "CHECK" lines are hard assertions. "NOTE" lines print measured behaviour
// worth knowing (no pass or fail).
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <strings.h>
#include "bitair_logic.h"
#include "bitair_power.h"
#include "bitair_ota_logic.h"

static long checks, failures;
#define CHECK(c, ...)                                                    \
    do {                                                                 \
        checks++;                                                        \
        if (!(c)) {                                                      \
            failures++;                                                  \
            if (failures <= 40) {                                        \
                printf("  FAIL %s:%d: ", __FILE__, __LINE__);            \
                printf(__VA_ARGS__);                                     \
                printf("\n");                                            \
            }                                                            \
        }                                                                \
    } while (0)

// xorshift64*
static uint64_t rs = 0x9E3779B97F4A7C15ULL;
static uint64_t rnd(void)
{
    rs ^= rs >> 12;
    rs ^= rs << 25;
    rs ^= rs >> 27;
    return rs * 2685821657736338717ULL;
}
static double urand(void) { return (double)(rnd() >> 11) / 9007199254740992.0; }
static long scale_pct = 100;
static long N(long n)
{
    long v = n * scale_pct / 100;
    return v < 1 ? 1 : v;
}
static int irand(int lo, int hi) { return lo + (int)(rnd() % (uint64_t)(hi - lo + 1)); }

// ---------------------------------------------------------------------------
// 1. Purifier PWM input
// ---------------------------------------------------------------------------
#define EDGE_BUF 96           // PWM_EDGE_BUF in bitair.c
#define WINDOW_US 3000.0      // PWM_CAPTURE_WINDOW_MS
#define TICKS_PER_US 240u
#define STABLE 5              // INPUT_STABLE_SAMPLES

static int level_at(double t_us, double period, double duty, double phase)
{
    double x = fmod(t_us - phase + 1000.0 * period, period);
    return x < duty * period ? 1 : 0;
}

// Models the any-edge ISR of bitair.c during one capture window.
//
// A flash operation disables the cache on both cores and suspends the
// scheduler (esp-idf spi_flash cache_utils), so it stalls the GPIO ISR (not
// in IRAM, service installed with flags 0) AND the bitair task. A stall can
// therefore only begin while the task sleeps inside its window (stall_at in
// [0, window)); one that began earlier simply delays the whole capture. No
// edge is recorded during the stall. One latched interrupt runs when it ends
// and reads the level then. If the stall ran past the end of the window, the
// task closes the window close_lag_us after the stall (it has to be scheduled
// first), otherwise at the normal 3 ms.
// *end_us returns when the window closed (for the static-level pin read).
static int capture(double period, double duty, double phase, double stall_at, double stall_len, double close_lag_us,
                   uint32_t base, uint32_t *t, uint8_t *lvl, double *end_us)
{
    int n = 0;
    bool has_stall = stall_len > 0.0 && stall_at >= 0.0 && stall_at < WINDOW_US;
    double stall_end = has_stall ? stall_at + stall_len : -1.0;
    double end = WINDOW_US;
    if (has_stall && stall_end + close_lag_us > WINDOW_US) end = stall_end + close_lag_us;
    bool pending = false, delivered = !has_stall;
    if (end_us) *end_us = end;
    double k0 = floor((0.0 - phase) / period) - 1.0;
    for (double k = k0;; k += 1.0) {
        double rise = k * period + phase;
        double ev[2] = {rise, rise + duty * period};
        int after[2] = {1, 0};
        if (rise > end + period) break;
        for (int j = 0; j < 2; j++) {
            double e = ev[j];
            if (e < 0.0) continue;
            if (!delivered && e >= stall_end) {
                // the stall is over before this edge: the latched interrupt runs first
                if (pending && stall_end < end && n < EDGE_BUF) {
                    t[n] = base + (uint32_t)(stall_end * TICKS_PER_US);
                    lvl[n] = (uint8_t)level_at(stall_end + 0.01, period, duty, phase);
                    n++;
                }
                delivered = true;
            }
            if (e >= end) return n;
            if (has_stall && e >= stall_at && e < stall_end) {
                pending = true;
                continue;
            }
            if (n < EDGE_BUF) {
                t[n] = base + (uint32_t)(e * TICKS_PER_US);
                lvl[n] = (uint8_t)after[j];
                n++;
            }
        }
    }
    return n;
}

// What purifier_input_sample() returns for a capture (bitair.c:165-192).
static bitair_fan_mode_t sample_mode(const uint32_t *t, const uint8_t *lvl, int n, int pin_level_now, bool use_filter,
                                     float *duty_out)
{
    float duty = 0.0f, period = 0.0f;
    if (use_filter && !bitair_edges_consistent(t, n)) return BITAIR_FAN_UNKNOWN;
    if (!bitair_duty_from_edges(t, lvl, n, TICKS_PER_US, &duty, &period)) {
        duty = pin_level_now ? 100.0f : 0.0f;
    }
    if (duty_out) *duty_out = duty;
    return bitair_classify_duty(duty);
}

static void test_pwm(void)
{
    printf("1. Purifier PWM input\n");
    static uint32_t t[EDGE_BUF + 8];
    static uint8_t lvl[EDGE_BUF + 8];

    // 1a. Garbage in: no crash, no out-of-range duty, for any n and contents.
    for (long i = 0; i < N(300000); i++) {
        int n = irand(0, EDGE_BUF);
        uint32_t cur = (uint32_t)rnd();
        for (int k = 0; k < n; k++) {
            int mode = irand(0, 3);
            cur += mode == 0 ? (uint32_t)rnd() : mode == 1 ? (uint32_t)irand(0, 3) : (uint32_t)irand(0, 200000);
            t[k] = cur;
            lvl[k] = (uint8_t)(irand(0, 9) < 8 ? (k & 1) : irand(0, 1));
        }
        float d = -1.0f, p = -1.0f;
        bool cons = bitair_edges_consistent(t, n);
        (void)cons;
        if (bitair_duty_from_edges(t, lvl, n, irand(0, 20) == 0 ? 0u : TICKS_PER_US, &d, &p)) {
            CHECK(isfinite(d) && d >= 0.0f && d <= 100.001f, "garbage edges gave duty %f", d);
            CHECK(isfinite(p) && p >= 0.0f, "garbage edges gave period %f", p);
        }
        bitair_fan_mode_t mclass = bitair_classify_duty(d);
        CHECK(mclass == BITAIR_FAN_OFF || mclass == BITAIR_FAN_SILENT || mclass == BITAIR_FAN_AUTO || mclass == BITAIR_FAN_TURBO,
              "classify out of range");
    }
    CHECK(bitair_edges_consistent(NULL, 50), "NULL edges");

    // 1b. Clean PWM at any duty, frequency, phase and counter wrap: never
    // rejected by the gap filter, duty within 1.5 % of the truth.
    long clean_reject = 0;
    for (long i = 0; i < N(200000); i++) {
        double duty = 0.03 + urand() * 0.94;
        double period = 30.0 + urand() * 40.0;     // 14-33 kHz
        double phase = urand() * period;
        uint32_t base = irand(0, 3) == 0 ? 0xFFFFFFFFu - (uint32_t)irand(0, 700000) : (uint32_t)rnd();
        int n = capture(period, duty, phase, -1.0, 0.0, 0.0, base, t, lvl, NULL);
        float d = 0.0f;
        bitair_fan_mode_t mm = sample_mode(t, lvl, n, 0, true, &d);
        if (mm == BITAIR_FAN_UNKNOWN) clean_reject++;
        else CHECK(fabs(d - duty * 100.0) < 1.5, "clean duty %.2f read as %.2f (n=%d)", duty * 100.0, d, n);
    }
    CHECK(clean_reject == 0, "gap filter rejected %ld clean captures", clean_reject);

    // 1c. One stall per capture, beginning anywhere in the window, 60 us to
    // 60 ms long (page program to sector erase). Period 49.2 us (live unit).
    const double duties[4] = {0.10, 0.49, 0.75, 0.95};
    for (int di = 0; di < 4; di++) {
        long total = 0, rejected = 0, wrong_f = 0, wrong_nf = 0, wrong_static = 0;
        bitair_fan_mode_t truth = bitair_classify_duty((float)(duties[di] * 100.0));
        for (long i = 0; i < N(300000); i++) {
            double period = 49.2, phase = urand() * period;
            double len = 60.0 * pow(1000.0, urand());
            double at = urand() * WINDOW_US;
            double lag = irand(0, 1) ? 5.0 + urand() * 55.0 : urand() * 2000.0;
            double tend = 0.0;
            int n = capture(period, duties[di], phase, at, len, lag, (uint32_t)rnd(), t, lvl, &tend);
            int pin = level_at(tend, period, duties[di], phase);
            bitair_fan_mode_t with = sample_mode(t, lvl, n, pin, true, NULL);
            bitair_fan_mode_t without = sample_mode(t, lvl, n, pin, false, NULL);
            total++;
            if (with == BITAIR_FAN_UNKNOWN) rejected++;
            else if (with != truth) {
                wrong_f++;
                if (n <= 5) wrong_static++;
            }
            if (without != truth) wrong_nf++;
        }
        printf("  NOTE duty %2.0f %%: %ld stalled captures: filter rejects %.2f %%, a wrong mode passes the filter in %.3f %% "
               "(%ld of them captures with 5 edges or fewer; a clean window holds 96); without the filter %.2f %% wrong\n",
               duties[di] * 100.0, total, 100.0 * rejected / total, 100.0 * wrong_f / total, wrong_static, 100.0 * wrong_nf / total);
        CHECK(wrong_f * 50 < total, "more than 2 %% of stalled captures misread through the filter at duty %.0f", duties[di] * 100.0);
        CHECK(wrong_f == wrong_static, "a wrong mode passed the filter with more than 5 edges at duty %.0f", duties[di] * 100.0);
    }

    // 1d. Debounce under sustained flash activity: every capture of a 30 s
    // phase is hit by a stall (worse than any real phase: uploads skip the
    // sampling altogether). Count accepted fake mode changes.
    long fake_with = 0, fake_without = 0, phases = N(3000);
    for (long ph = 0; ph < phases; ph++) {
        bitair_input_debounce_t a, b;
        bitair_input_debounce_init(&a);
        bitair_input_debounce_init(&b);
        for (int k = 0; k < STABLE; k++) {
            bitair_input_debounce_feed(&a, BITAIR_FAN_SILENT, STABLE);
            bitair_input_debounce_feed(&b, BITAIR_FAN_SILENT, STABLE);
        }
        for (int s = 0; s < 300; s++) {
            double period = 49.2, phase = urand() * period;
            double len = 300.0 * pow(150.0, urand());      // 0.3 - 45 ms
            double at = urand() * WINDOW_US;
            double lag = irand(0, 1) ? 5.0 + urand() * 55.0 : urand() * 2000.0;
            double tend = 0.0;
            int n = capture(period, 0.49, phase, at, len, lag, (uint32_t)rnd(), t, lvl, &tend);
            int pin = level_at(tend, period, 0.49, phase);
            bitair_fan_mode_t with = sample_mode(t, lvl, n, pin, true, NULL);
            bitair_fan_mode_t without = sample_mode(t, lvl, n, pin, false, NULL);
            if (with != BITAIR_FAN_UNKNOWN && bitair_input_debounce_feed(&a, with, STABLE) == BITAIR_INPUT_EVENT_CHANGED) fake_with++;
            if (bitair_input_debounce_feed(&b, without, STABLE) == BITAIR_INPUT_EVENT_CHANGED) fake_without++;
        }
    }
    printf("  NOTE %ld flash-heavy 30 s phases at a true Light request (%ld stalled captures): fake mode changes "
           "with the gap filter %ld, without it %ld\n", phases, phases * 300, fake_with, fake_without);
    CHECK(fake_with == 0, "gap filter let %ld fake mode changes through", fake_with);
}

// ---------------------------------------------------------------------------
// 2. Fuse limiter
// ---------------------------------------------------------------------------
#define STEP_US BITAIR_LIM_SAMPLE_US

static bitair_lim_event_t lim_step(bitair_limiter_t *l, int64_t now, bool running, float mhz, uint16_t mv, bool valid,
                                   bool over_range, float amps)
{
    bitair_lim_in_t in = {
        .now_us = now, .running = running, .req_mhz = mhz, .req_mv = mv, .est_valid = valid,
        .est_over_range = over_range, .input_a = amps, .core_power_w = 15.0f,
    };
    return bitair_limiter_update(l, &in);
}

static void test_limiter(void)
{
    printf("2. Fuse limiter\n");

    // 2a. Random walk: structural invariants.
    for (long run = 0; run < N(400); run++) {
        bitair_limiter_t l;
        bitair_thermal_t th;
        bitair_limiter_init(&l, (uint16_t)irand(900, 2400), irand(0, 1) ? 28.0f : 0.0f);
        bitair_thermal_init(&th);
        int64_t now = 1000000;
        float mhz = 600.0f;
        uint16_t mv = 1200;
        bool running = true, latched_seen = false;
        float amps = 1.5f;
        int64_t pause_until = 0;
        for (int i = 0; i < 6000; i++) {
            now += STEP_US + irand(-20000, 20000);
            if (irand(0, 400) == 0) running = !running;
            if (irand(0, 300) == 0) mhz = (float)(irand(0, 40) * 25);          // includes 0 and values above 800
            if (irand(0, 300) == 0) mv = (uint16_t)irand(900, 1500);
            if (irand(0, 30) == 0) amps = (float)(urand() * 4.0);
            float a = amps + (float)(urand() - 0.5) * 0.1f;
            int v = irand(0, 99);
            bool valid = v >= 6;
            bool over = !valid && irand(0, 2) == 0;
            bool was_pause = l.pause, was_latched = l.latched;
            bitair_lim_event_t ev = lim_step(&l, now, running, mhz, mv, valid, over, a);
            if (l.latched) latched_seen = true;
            if (was_latched) CHECK(l.latched && l.pause, "latch dropped without a clear");
            if (!was_pause && l.pause) pause_until = now + BITAIR_LIM_TRIP_HOLDOFF_US;
            if (was_pause && !l.pause) CHECK(now >= pause_until - 1, "pause ended %lld us early", (long long)(pause_until - now));
            CHECK(bitair_limiter_wants_pause(&l) == (l.pause || l.latched), "wants_pause");
            float eff = bitair_caps_effective_mhz(&l, &th, mhz);
            uint16_t emv = bitair_caps_effective_mv(&l, &th, mhz, mv);
            CHECK(eff <= mhz && eff <= (float)BITAIR_FREQ_MAX_MHZ, "effective %.0f MHz above request %.0f or the range", eff, mhz);
            CHECK(emv <= mv && emv <= BITAIR_CORE_MV_MAX, "effective %u mV above request %u or the range", emv, mv);
            CHECK(eff >= fminf(mhz, BITAIR_LIM_MIN_MHZ) || mhz > (float)BITAIR_FREQ_MAX_MHZ, "effective %.0f MHz below the floor (req %.0f)", eff, mhz);
            if (l.trip_active) CHECK(eff <= BITAIR_LIM_TRIP_MHZ && emv <= BITAIR_LIM_TRIP_MV, "trip cap not applied");
            if (l.sensor_fallback) CHECK(eff <= BITAIR_LIM_FALLBACK_MHZ && emv <= BITAIR_LIM_FALLBACK_MV, "fallback cap not applied");
            CHECK(l.cap_mhz == 0.0f || l.cap_mhz >= BITAIR_LIM_MIN_MHZ, "cap %.0f below the floor", l.cap_mhz);
            CHECK(ev >= BITAIR_LIM_EV_NONE && ev <= BITAIR_LIM_EV_CLEARED, "event out of range");
            if (latched_seen && irand(0, 2000) == 0) {
                bitair_limiter_clear(&l, now);
                latched_seen = false;
                CHECK(!l.latched && !l.pause, "clear");
            }
        }
    }

    // 2b. Directed probes. Returns seconds from t0 until trip_active or pause, -1 if never within max_s.
    {
        // steady 3.0 A from the ASIC start: trips right after the 10 s grace + 2 s hold
        bitair_limiter_t l;
        bitair_limiter_init(&l, 2000, 0.0f);
        int64_t now = 0;
        double tripped = -1.0;
        for (int i = 0; i < 100 && tripped < 0; i++) {
            now += STEP_US;
            lim_step(&l, now, true, 800.0f, 1400, true, false, 3.0f);
            if (l.trip_active) tripped = now / 1e6;
        }
        printf("  NOTE 3.0 A from the start: hard trip after %.1f s\n", tripped);
        CHECK(tripped > 0 && tripped <= 12.6, "hard trip late: %.1f s", tripped);
    }
    {
        // over-range readings (VOUT > 1.8 V) while running normally: trip within 2.5 s
        bitair_limiter_t l;
        bitair_limiter_init(&l, 2000, 0.0f);
        int64_t now = 0;
        for (int i = 0; i < 80; i++) { now += STEP_US; lim_step(&l, now, true, 600.0f, 1200, true, false, 1.5f); }
        int64_t t0 = now;
        double tripped = -1.0;
        for (int i = 0; i < 100 && tripped < 0; i++) {
            now += STEP_US;
            lim_step(&l, now, true, 600.0f, 1200, false, true, 0.0f);
            if (l.trip_active) tripped = (now - t0) / 1e6;
        }
        printf("  NOTE over-range readings: hard trip after %.1f s, never treated as a sensor fault: %s\n", tripped,
               l.sensor_fallback ? "NO" : "yes");
        CHECK(tripped > 0 && tripped <= 2.6 && !l.sensor_fallback, "over-range did not trip in time (%.1f s)", tripped);
    }
    {
        // over-range through the real estimator: 1.9 V core voltage
        bitair_input_est_t e;
        bitair_input_estimate(1.9f, 20.0f, 5.0f, 15.0f, true, true, &e);
        CHECK(!e.valid && e.over_range, "1.9 V must be over-range");
        bitair_input_estimate(1.2f, 46.0f, 5.0f, 15.0f, true, true, &e);
        CHECK(!e.valid && e.over_range, "46 A must be over-range");
        bitair_input_estimate(1.9f, 20.0f, 5.0f, 15.0f, false, true, &e);
        CHECK(!e.valid && !e.over_range, "a failed or stale read is never over-range");
        bitair_input_estimate(NAN, 20.0f, 5.0f, 15.0f, true, true, &e);
        CHECK(!e.valid && !e.over_range, "NaN is a sensor fault");
    }
    {
        // stale forever (power management loop hung): fallback caps within 5.5 s and they stay
        bitair_limiter_t l;
        bitair_sample_age_t age = {0};
        bitair_limiter_init(&l, 2000, 0.0f);
        int64_t now = 0;
        uint32_t seq = 0;
        for (int i = 0; i < 80; i++) {
            now += STEP_US;
            seq++;
            bool fresh = bitair_sample_fresh(&age, seq, now, BITAIR_SAMPLE_MAX_AGE_US);
            lim_step(&l, now, true, 800.0f, 1400, fresh, false, 1.5f);
        }
        int64_t t0 = now;
        double fb = -1.0;
        bool ever_released = false;
        for (int i = 0; i < 7200; i++) {      // one hour
            now += STEP_US;
            bool fresh = bitair_sample_fresh(&age, seq, now, BITAIR_SAMPLE_MAX_AGE_US);
            lim_step(&l, now, true, 800.0f, 1400, fresh, false, 1.5f);
            if (l.sensor_fallback && fb < 0) fb = (now - t0) / 1e6;
            if (fb >= 0 && !l.sensor_fallback) ever_released = true;
        }
        printf("  NOTE readings stale from t0: counted invalid, fallback cap (600 MHz / 1200 mV) after %.1f s, held for the hour: %s\n",
               fb, ever_released ? "NO" : "yes");
        CHECK(fb > 0 && fb <= 7.1 && !ever_released, "stale readings not handled");
        // and it recovers once the loop runs again (not disabled for good)
        double ok = -1.0;
        t0 = now;
        for (int i = 0; i < 200 && ok < 0; i++) {
            now += STEP_US;
            seq++;
            bool fresh = bitair_sample_fresh(&age, seq, now, BITAIR_SAMPLE_MAX_AGE_US);
            lim_step(&l, now, true, 800.0f, 1400, fresh, false, 1.5f);
            if (!l.sensor_fallback) ok = (now - t0) / 1e6;
        }
        CHECK(ok > 0 && ok <= 31.0, "limiter did not leave the fallback after fresh readings (%.1f s)", ok);
    }
    {
        // sequence counter wrap and a counter that never moves from the start
        bitair_sample_age_t age = {0};
        CHECK(bitair_sample_fresh(&age, 0xFFFFFFFFu, 1000, 1500000), "first sample");
        CHECK(bitair_sample_fresh(&age, 0u, 2000, 1500000), "wrap is a change");
        CHECK(bitair_sample_fresh(&age, 0u, 2000 + 1500000, 1500000), "at the age limit");
        CHECK(!bitair_sample_fresh(&age, 0u, 2001 + 1500000, 1500000), "past the age limit");
        CHECK(bitair_sample_fresh(&age, 1u, 9000000, 1500000), "fresh again after one refresh");
    }
    {
        // 3.0 A samples interleaved with invalid samples: the 2 s trip hold must survive them
        bitair_limiter_t l;
        bitair_limiter_init(&l, 2000, 0.0f);
        int64_t now = 0;
        for (int i = 0; i < 60; i++) { now += STEP_US; lim_step(&l, now, true, 600.0f, 1200, true, false, 1.5f); }
        int64_t t0 = now;
        double tripped = -1.0;
        for (int i = 0; i < 60 && tripped < 0; i++) {
            now += STEP_US;
            lim_step(&l, now, true, 600.0f, 1200, (i & 1) == 0, false, 3.0f);
            if (l.trip_active) tripped = (now - t0) / 1e6;
        }
        CHECK(tripped > 0 && tripped <= 3.1, "trip defeated by interleaved invalid samples (%.1f s)", tripped);
    }
    {
        // The limiter in sensor fallback, then over-range (or plainly valid
        // 3 A) readings: how long until the hard trip?
        for (int kind = 0; kind < 2; kind++) {
            bitair_limiter_t l;
            bitair_limiter_init(&l, 2000, 0.0f);
            int64_t now = 0;
            for (int i = 0; i < 60; i++) { now += STEP_US; lim_step(&l, now, true, 800.0f, 1400, true, false, 1.5f); }
            for (int i = 0; i < 14; i++) { now += STEP_US; lim_step(&l, now, true, 800.0f, 1400, false, false, 0.0f); }
            CHECK(l.sensor_fallback, "fallback expected");
            int64_t t0 = now;
            double tripped = -1.0;
            for (int i = 0; i < 200 && tripped < 0; i++) {
                now += STEP_US;
                lim_step(&l, now, true, 800.0f, 1400, kind == 1, kind == 0, 3.0f);
                if (l.trip_active || l.pause) tripped = (now - t0) / 1e6;
            }
            printf("  NOTE in sensor fallback, then %s: hard trip after %.1f s (2.0 s outside the fallback)\n",
                   kind == 0 ? "over-range readings" : "valid 3.0 A readings", tripped);
            CHECK(tripped > 0, "no trip at all from the fallback state");
        }
    }
    {
        // One over-range glitch sample in a steady 1.5 A run.
        bitair_limiter_t l;
        bitair_limiter_init(&l, 2000, 0.0f);
        int64_t now = 0;
        for (int i = 0; i < 120; i++) { now += STEP_US; lim_step(&l, now, true, 650.0f, 1200, true, false, 1.5f); }
        now += STEP_US;
        lim_step(&l, now, true, 650.0f, 1200, false, true, 0.0f);
        int steps = 0;
        for (int i = 0; i < 60; i++) {
            now += STEP_US;
            if (lim_step(&l, now, true, 650.0f, 1200, true, false, 1.5f) == BITAIR_LIM_EV_STEP) steps++;
        }
        printf("  NOTE one over-range glitch sample at a steady 1.5 A: %d step-down(s), trip: %s\n", steps, l.trip_active ? "YES" : "no");
        CHECK(!l.trip_active && !l.pause, "a single glitch sample must not trip");
    }
}

// ---------------------------------------------------------------------------
// 3. Thermal step-down
// ---------------------------------------------------------------------------
static void test_thermal(void)
{
    printf("3. Thermal step-down\n");
    for (long run = 0; run < N(400); run++) {
        bitair_thermal_t t;
        bitair_thermal_init(&t);
        int64_t now = 1000000;
        float req = 650.0f, eff = 650.0f, chip = 50.0f, vr = 60.0f;
        bool running = true, enabled = true;
        for (int i = 0; i < 8000; i++) {
            now += 500000;
            if (irand(0, 500) == 0) running = !running;
            if (irand(0, 2000) == 0) enabled = !enabled;
            if (irand(0, 400) == 0) req = (float)(irand(12, 34) * 25);
            if (irand(0, 100) == 0) chip = (float)(30.0 + urand() * 50.0);
            if (irand(0, 300) == 0) chip = irand(0, 1) ? -1.0f : 127.75f;     // invalid diode readings
            if (irand(0, 100) == 0) vr = (float)(40.0 + urand() * 50.0);
            eff = irand(0, 20) == 0 ? fminf(req, (float)(irand(16, 30) * 25)) : fminf(eff, req);
            if (irand(0, 50) == 0) eff = req;
            bitair_thermal_in_t in = {
                .now_us = now, .enabled = enabled, .running = running, .req_mhz = req, .eff_mhz = eff,
                .chip_temp = chip, .vr_temp = vr, .chip_limit_c = (float)irand(0, 80), .core_power_w = 15.0f, .power_limit_w = 28.0f,
            };
            float before = t.cap_mhz;
            bitair_thermal_event_t ev = bitair_thermal_update(&t, &in);
            CHECK(t.cap_mhz == 0.0f || (t.cap_mhz >= BITAIR_STEP_FLOOR_MHZ && t.cap_mhz < req) || t.cap_mhz < before + 0.01f,
                  "cap %.0f outside [floor, setting %.0f)", t.cap_mhz, req);
            CHECK(bitair_thermal_effective_mhz(&t, req) <= req, "thermal effective above the setting");
            CHECK(bitair_thermal_effective_mv(&t, req, 1225) <= 1225, "thermal voltage above the setting");
            if (ev == BITAIR_THERMAL_EV_STEP) CHECK(t.cap_mhz < before || before == 0.0f, "step-down raised the cap");
            if (!enabled) CHECK(t.cap_mhz == 0.0f, "disabled keeps a cap");
            bool over = (chip > 0.0f && chip < 127.0f && chip >= bitair_thermal_chip_limit(in.chip_limit_c)) ||
                        (vr > 0.0f && vr < 127.0f && vr >= BITAIR_STEP_VR_TEMP_C);
            if (enabled && running && !over && t.cap_mhz == 0.0f) CHECK(!t.at_floor, "at_floor stuck without a cap and nothing over a limit");
        }
    }
    {
        // Floor hold without a cap of its own (the fuse limiter holds 400 MHz
        // and the chip is still over its limit), then the user switches the
        // auto step-down off.
        bitair_thermal_t f;
        bitair_thermal_init(&f);
        int64_t n2 = 0;
        for (int i = 0; i < 200; i++) {
            n2 += 500000;
            bitair_thermal_in_t in = {.now_us = n2, .enabled = true, .running = true, .req_mhz = 650, .eff_mhz = 400,
                                      .chip_temp = 70, .vr_temp = 60, .chip_limit_c = 67, .core_power_w = 15, .power_limit_w = 28};
            bitair_thermal_update(&f, &in);
        }
        bool held = f.at_floor && f.cap_mhz == 0.0f;
        for (int i = 0; i < 200; i++) {
            n2 += 500000;
            bitair_thermal_in_t in = {.now_us = n2, .enabled = false, .running = true, .req_mhz = 650, .eff_mhz = 650,
                                      .chip_temp = 45, .vr_temp = 50, .chip_limit_c = 67, .core_power_w = 15, .power_limit_w = 28};
            bitair_thermal_update(&f, &in);
        }
        printf("  NOTE floor hold without a cap, then ocAutoStepDown switched off and the chip cool: thermalLimitAtFloor %s\n",
               held && f.at_floor ? "stays 1 (display only, the cap itself is 0)" : "clears");
        for (int i = 0; i < 4; i++) {
            n2 += 500000;
            bitair_thermal_in_t in = {.now_us = n2, .enabled = true, .running = true, .req_mhz = 650, .eff_mhz = 650,
                                      .chip_temp = 45, .vr_temp = 50, .chip_limit_c = 67, .core_power_w = 15, .power_limit_w = 28};
            bitair_thermal_update(&f, &in);
        }
        CHECK(!f.at_floor, "at_floor must clear once enabled, running and nothing over a limit");
    }
    // a fault code (127.75 C) or -1 never steps down and never releases a cap
    bitair_thermal_t t;
    bitair_thermal_init(&t);
    int64_t now = 0;
    for (int i = 0; i < 400; i++) {
        now += 500000;
        bitair_thermal_in_t in = {.now_us = now, .enabled = true, .running = true, .req_mhz = 675, .eff_mhz = 675,
                                  .chip_temp = 127.75f, .vr_temp = 60, .chip_limit_c = 67, .core_power_w = 15, .power_limit_w = 28};
        bitair_thermal_update(&t, &in);
    }
    CHECK(t.cap_mhz == 0.0f, "diode fault code stepped the cap");
}

// ---------------------------------------------------------------------------
// 4. Ramp helper, overheat recovery, PATCH range
// ---------------------------------------------------------------------------
static void test_ramp_and_recovery(void)
{
    printf("4. Ramp helper, overheat recovery setting, PATCH range\n");
    for (long i = 0; i < N(300000); i++) {
        float cur = (float)(urand() * 1000.0 + 0.001);
        float tgt = (float)(urand() * 1000.0);
        if (irand(0, 3) == 0) { cur = (float)(irand(1, 160) * 6.25); tgt = (float)(irand(0, 160) * 6.25); }
        float start = cur;
        int n = 0;
        int max_steps = (int)ceilf(fabsf(tgt - cur) / BITAIR_RAMP_STEP_MHZ) + 1;
        while (cur != tgt && n < 100) {
            float nx = bitair_ramp_next_mhz(cur, tgt, BITAIR_RAMP_STEP_MHZ);
            CHECK(fabsf(nx - cur) <= BITAIR_RAMP_STEP_MHZ + 0.001f, "ramp step %.3f too large", nx - cur);
            CHECK((tgt >= start) ? (nx >= cur && nx <= tgt) : (nx <= cur && nx >= tgt), "ramp overshoot %.3f -> %.3f (target %.3f)", cur, nx, tgt);
            cur = nx;
            n++;
        }
        CHECK(cur == tgt && n <= max_steps, "ramp %.3f -> %.3f took %d steps (max %d)", start, tgt, n, max_steps);
    }
    CHECK(bitair_ramp_next_mhz(0.0f, 600.0f, 25.0f) == 600.0f, "no current frequency: straight to the target");
    CHECK(bitair_ramp_next_mhz(600.0f, 600.0f, 25.0f) == 600.0f, "at target");

    long raised_mv = 0, total = 0;
    for (int f = 0; f <= 1000; f += 5) {
        for (int v = 900; v <= 1500; v += 5) {
            float of = -1.0f;
            uint16_t ov = 0;
            bool ch = bitair_overheat_recovery_setting((float)f, (uint16_t)v, &of, &ov);
            total++;
            CHECK(f == 0 || of <= (float)f, "overheat recovery raised the frequency %d -> %.0f", f, of);
            CHECK(of <= 525.0f || of == (float)f, "overheat recovery left %.0f MHz", of);
            CHECK(ch == (of != (float)f || ov != v), "change flag");
            CHECK(ov >= 1000 || ov == v, "recovery voltage below the regulator minimum");
            if (ov > v) raised_mv++;
            CHECK(ov <= v, "overheat recovery raised the voltage %d -> %u", v, ov);
            if (f > 525) CHECK(of == 525.0f, "above the recovery point must give its frequency");
            CHECK(ov == (v < BITAIR_RECOVERY_MV ? v : BITAIR_RECOVERY_MV),
                  "recovery voltage must be min(setting, %u mV): %d -> %u", BITAIR_RECOVERY_MV, v, ov);
            CHECK(bitair_preset_match(of, ov) == BITAIR_PRESET_CUSTOM || !ch, "a recovered setting is never a preset");
        }
    }
    long power_up = 0, in_range_raised = 0;
    float worst_gain = 0.0f;
    int wf = 0, wv = 0;
    for (int f = BITAIR_FREQ_MIN_MHZ; f <= BITAIR_FREQ_MAX_MHZ; f += 5) {
        for (int v = BITAIR_CORE_MV_MIN; v <= BITAIR_CORE_MV_MAX; v += 5) {
            float of = 0.0f;
            uint16_t ov = 0;
            bitair_overheat_recovery_setting((float)f, (uint16_t)v, &of, &ov);
            if (ov > v) in_range_raised++;
            float before = bitair_predict_core_w(13.8f, 600, 1150, (float)f, (float)v);
            float after = bitair_predict_core_w(13.8f, 600, 1150, of, (float)ov);
            if (after > before * 1.0001f) {
                power_up++;
                if (after / before > worst_gain) { worst_gain = after / before; wf = f; wv = v; }
            }
        }
    }
    CHECK(in_range_raised == 0, "overheat recovery raised the voltage for %ld settings", in_range_raised);
    CHECK(power_up == 0, "overheat recovery raised the model core power for %ld settings (worst %d MHz / %d mV, +%.0f %%)",
          power_up, wf, wv, (worst_gain - 1.0f) * 100.0f);
    (void)raised_mv;
    (void)total;

    CHECK(bitair_core_setting_valid(400, 1000) && bitair_core_setting_valid(800, 1400), "range ends");
    CHECK(!bitair_core_setting_valid(399, 1000) && !bitair_core_setting_valid(801, 1400), "frequency range");
    CHECK(!bitair_core_setting_valid(400, 999) && !bitair_core_setting_valid(800, 1401), "voltage range");
    // every preset and the upstream BM1370 dropdown values pass the range check
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        const bitair_preset_t *p = bitair_preset_get(i);
        CHECK(p != NULL && bitair_core_setting_valid(p->frequency_mhz, p->core_voltage_mv), "preset %d outside the PATCH range", i);
    }
    const int up_f[] = {400, 490, 525, 550, 600, 625}, up_v[] = {1000, 1060, 1100, 1150, 1200, 1250};
    for (int i = 0; i < 6; i++) CHECK(bitair_core_setting_valid(up_f[i], up_v[i]), "upstream option outside the range");
    for (int i = 0; BITAIR_FREQUENCY_OPTIONS[i]; i++)
        for (int k = 0; BITAIR_VOLTAGE_OPTIONS[k]; k++)
            CHECK(bitair_core_setting_valid(BITAIR_FREQUENCY_OPTIONS[i], BITAIR_VOLTAGE_OPTIONS[k]), "Bitair dropdown option outside the range");
    // worst accepted setting against the fuse
    float worst = bitair_input_a_from_core(bitair_predict_core_w(13.8f, 600, 1150, 800, 1400), 15.0f);
    printf("  NOTE highest accepted setting 800 MHz / 1400 mV: model input %.2f A (trip 2.5 A, fuse 3 A)\n", worst);
    CHECK(worst < 3.0f, "accepted range reaches the fuse rating");
}

// ---------------------------------------------------------------------------
// 5. Early-boot guard
// ---------------------------------------------------------------------------
static void test_early_guard(void)
{
    printf("5. Early-boot guard record\n");
    bitair_early_rec_t r;

    // 5a. Random RTC memory (power-on) never looks armed.
    long armed = 0;
    for (long i = 0; i < N(2000000); i++) {
        uint8_t *p = (uint8_t *)&r;
        for (size_t k = 0; k < sizeof(r); k++) p[k] = (uint8_t)rnd();
        if (irand(0, 3) == 0) r.magic = BITAIR_EARLY_MAGIC;
        if (irand(0, 3) == 0) r.armed = 1;
        bitair_early_action_t a = bitair_early_on_boot(&r, "ota_1", true);
        if (a != BITAIR_EARLY_ACT_NONE) armed++;
        CHECK(!bitair_early_armed(&r), "record armed after a NONE boot");
    }
    CHECK(armed == 0, "random RTC contents acted on %ld times", armed);
    memset(&r, 0, sizeof(r));
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_NONE, "all zero");
    memset(&r, 0xFF, sizeof(r));
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_NONE, "all ones");
    CHECK(bitair_early_on_boot(NULL, "ota_0", true) == BITAIR_EARLY_ACT_NONE, "NULL record");

    // 5b. Any single bit flip in an armed record (boots 0..2) disarms it: a
    // corrupted prev label can never be used for a rollback.
    for (uint32_t boots = 0; boots < BITAIR_EARLY_MAX_RESETS; boots++) {
        for (size_t bit = 0; bit < sizeof(r) * 8; bit++) {
            bitair_early_arm(&r, "ota_0", "ota_1");
            for (uint32_t b = 0; b < boots; b++) bitair_early_on_boot(&r, "ota_1", true);
            ((uint8_t *)&r)[bit / 8] ^= (uint8_t)(1u << (bit % 8));
            bitair_early_action_t a = bitair_early_on_boot(&r, "ota_1", true);
            CHECK(a == BITAIR_EARLY_ACT_NONE, "bit %zu flipped (boots %u): action %d", bit, boots, (int)a);
        }
    }

    // 5c. The counter: only crash resets of the slot on trial count, the
    // third one rolls back, exactly once.
    bitair_early_arm(&r, "ota_0", "ota_1");
    CHECK(bitair_early_armed(&r), "armed");
    for (int i = 0; i < 1000; i++) CHECK(bitair_early_on_boot(&r, "ota_1", false) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 0, "clean restarts never count");
    CHECK(bitair_early_on_boot(&r, "ota_1", true) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 1, "crash 1");
    CHECK(bitair_early_on_boot(&r, "ota_1", false) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 1, "clean restart keeps the count");
    CHECK(bitair_early_on_boot(&r, "ota_1", true) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 2, "crash 2");
    CHECK(bitair_early_on_boot(&r, "ota_1", true) == BITAIR_EARLY_ACT_ROLLBACK, "crash 3 rolls back");
    CHECK(strcmp(r.prev, "ota_0") == 0, "prev label still readable for the rollback");
    CHECK(!bitair_early_armed(&r), "disarmed by the rollback decision");
    CHECK(bitair_early_on_boot(&r, "ota_1", true) == BITAIR_EARLY_ACT_NONE, "no second rollback (set_boot failed, still on the new slot)");
    bitair_early_arm(&r, "ota_0", "ota_1");
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_DISARM && !bitair_early_armed(&r), "other slot running: disarm");
    bitair_early_arm(&r, "ota_0", "ota_1");
    CHECK(bitair_early_on_boot(&r, NULL, true) == BITAIR_EARLY_ACT_DISARM, "unknown running slot: disarm");
    bitair_early_arm(&r, NULL, "ota_1");
    CHECK(!bitair_early_armed(&r), "no previous slot: not armed");
    bitair_early_arm(&r, "a_label_longer_than_sixteen_chars", "ota_1");
    CHECK(bitair_early_armed(&r) && strlen(r.prev) == 16, "long labels are cut, still terminated");

    // 5d. Random boot sequences with both counters (RTC guard at the top of
    // app_main, NVS trial after nvs_config_init). The NVS part only runs when
    // the boot gets that far.
    long rollbacks_early = 0, rollbacks_nvs = 0, loops = 0, sequences = N(200000);
    for (long run = 0; run < sequences; run++) {
        bitair_early_rec_t e;
        bitair_trial_rec_t tr;
        memset(&tr, 0, sizeof(tr));
        tr.state = BITAIR_TRIAL_PENDING;
        strcpy(tr.prev, "ota_0");
        strcpy(tr.next, "ota_1");
        bitair_early_arm(&e, "ota_0", "ota_1");
        const char *running = "ota_1";
        double p_early_crash = urand() < 0.5 ? urand() : 0.0;   // build that dies before NVS
        double p_late_crash = urand() < 0.5 ? urand() * 0.5 : 0.0;
        bool crash = false, committed = false, rolled = false;
        int crash_boots_on_new = 0, boots = 0;
        for (boots = 0; boots < 200 && !committed && !rolled; boots++) {
            if (irand(0, 60) == 0) {               // power cut: RTC memory is random, reset reason power-on
                for (size_t k = 0; k < sizeof(e); k++) ((uint8_t *)&e)[k] = (uint8_t)rnd();
                crash = false;
            }
            if (crash) crash_boots_on_new++;
            bitair_early_action_t a = bitair_early_on_boot(&e, running, crash);
            if (a == BITAIR_EARLY_ACT_ROLLBACK) {
                rollbacks_early++;
                rolled = true;
                CHECK(crash_boots_on_new >= BITAIR_EARLY_MAX_RESETS, "early rollback after %d crash boots", crash_boots_on_new);
                break;
            }
            if (urand() < p_early_crash) { crash = true; continue; }      // died before NVS
            bitair_trial_action_t ta = bitair_trial_on_boot(&tr, running, crash);
            if (ta == BITAIR_TRIAL_ACT_ROLLBACK) {
                rollbacks_nvs++;
                rolled = true;
                break;
            }
            if (urand() < p_late_crash) { crash = true; continue; }       // died during the 10 min hold
            crash = false;
            if (irand(0, 3) == 0) committed = true;                        // healthy for 10 min
        }
        if (!committed && !rolled) loops++;
        // A build that always dies before NVS must be rolled back by the RTC
        // guard within 3 crash resets, unless a power cut wiped the record.
        if (rolled) {
            // after the rollback the old slot boots: nothing may act again
            bitair_early_disarm(&e);
            CHECK(bitair_early_on_boot(&e, "ota_0", false) == BITAIR_EARLY_ACT_NONE, "guard acted on the old slot");
            bitair_trial_action_t ta = bitair_trial_on_boot(&tr, "ota_0", false);
            CHECK(ta == BITAIR_TRIAL_ACT_SAVE || ta == BITAIR_TRIAL_ACT_NONE, "NVS trial acted on the old slot: %d", (int)ta);
            CHECK(tr.state != BITAIR_TRIAL_PENDING, "trial still pending on the old slot");
        }
    }
    printf("  NOTE %ld random boot sequences: %ld rolled back by the RTC guard, %ld by the NVS trial, %ld still looping after 200 boots "
           "(only with a build that dies before NVS and a power cut that wiped the RTC record)\n",
           sequences, rollbacks_early, rollbacks_nvs, loops);

    // 5e. Deterministic: a build that always panics before NVS, no power cut.
    bitair_early_arm(&r, "ota_0", "ota_1");
    int n = 0;
    bitair_early_action_t a = bitair_early_on_boot(&r, "ota_1", false);   // first boot after the upload (software reset)
    while (a == BITAIR_EARLY_ACT_CONTINUE && n < 50) { n++; a = bitair_early_on_boot(&r, "ota_1", true); }
    CHECK(a == BITAIR_EARLY_ACT_ROLLBACK && n == BITAIR_EARLY_MAX_RESETS, "early crash loop ended after %d crash resets", n);
    // ... and after a power cut in the middle of that loop the guard is gone
    bitair_early_arm(&r, "ota_0", "ota_1");
    bitair_early_on_boot(&r, "ota_1", true);
    for (size_t k = 0; k < sizeof(r); k++) ((uint8_t *)&r)[k] = (uint8_t)rnd();
    CHECK(bitair_early_on_boot(&r, "ota_1", false) == BITAIR_EARLY_ACT_NONE, "power cut drops the guard");
    printf("  NOTE a power cut during an early crash loop removes the RTC record: the loop then has no rollback (as documented, USB recovery)\n");
}

// ---------------------------------------------------------------------------
// 6. Slot policy and boot policy
// ---------------------------------------------------------------------------
static void test_slot_policy(void)
{
    printf("6. Slot policy and /api/system/boot policy\n");
    for (int k = BITAIR_IMG_OURS; k <= BITAIR_IMG_INVALID; k++) {
        for (int v = 0; v < 2; v++) {
            for (int run = 0; run < 2; run++) {
                bool ok = bitair_boot_target_allowed((bitair_img_kind_t)k, v, run);
                bool want = run || (v && (k == BITAIR_IMG_OURS || k == BITAIR_IMG_STOCK));
                CHECK(ok == want, "boot policy kind %d verified %d running %d", k, v, run);
            }
        }
    }
    // classification behind it
    bitair_img_desc_t d = {0};
    d.header_ok = true;
    strcpy(d.project, "esp-miner");
    strcpy(d.version, "v2.15.4");
    CHECK(bitair_img_classify(&d, false) == BITAIR_IMG_FOREIGN, "upstream ESP-Miner (no marker) is foreign");
    CHECK(bitair_img_classify(&d, true) == BITAIR_IMG_OURS, "marker + project + version = ours");
    strcpy(d.version, "v2.15.4-air.1");
    CHECK(bitair_img_classify(&d, true) == BITAIR_IMG_OURS, "release tag version");
    strcpy(d.version, "v2.15.4-11-g3aa0a494");
    CHECK(bitair_img_classify(&d, true) == BITAIR_IMG_OURS, "git describe version (the build on the live unit)");
    strcpy(d.project, "bitair-miner");
    strcpy(d.version, "0.0.30");
    CHECK(bitair_img_classify(&d, false) == BITAIR_IMG_STOCK, "stock 0.0.30 (factory on the live unit) stays bootable");
    strcpy(d.project, "chippyos");
    CHECK(bitair_img_classify(&d, true) == BITAIR_IMG_FOREIGN, "other firmware is foreign even with the marker string");
    d.header_ok = false;
    CHECK(bitair_img_classify(&d, true) == BITAIR_IMG_INVALID, "no header");

    for (int m = 0; m < 64; m++) {
        bitair_slot_in_t in = {
            .target_is_ota = m & 1, .target_is_running = (m >> 1) & 1, .target_holds_stock = (m >> 2) & 1,
            .factory_holds_stock = (m >> 3) & 1, .other_ota_holds_stock = (m >> 4) & 1, .ack_replace_stock = (m >> 5) & 1,
        };
        bitair_slot_decision_t dec = bitair_slot_policy(&in);
        if (dec == BITAIR_SLOT_OK) {
            CHECK(in.target_is_ota && !in.target_is_running, "upload allowed to a bad target");
            CHECK(!in.target_holds_stock || ((in.factory_holds_stock || in.other_ota_holds_stock) && in.ack_replace_stock),
                  "upload allowed over the last stock copy or without the confirmation");
        }
        if (in.target_is_ota && !in.target_is_running && !in.target_holds_stock) CHECK(dec == BITAIR_SLOT_OK, "plain update refused");
    }
    // return to stock on the live layout: factory stock, both OTA slots ours, ota_1 running
    bitair_slot_info_t live[3] = {{true, false, true}, {false, false, false}, {false, true, false}};
    CHECK(bitair_stock_pick(live, 3) == 0, "return to stock picks factory on the live layout");
}

// ---------------------------------------------------------------------------
static bool ref_host_ok(const char *url)
{
    static const char *hosts[] = {"github.com", "api.github.com", "objects.githubusercontent.com",
                                  "release-assets.githubusercontent.com"};
    if (strncmp(url, "https://", 8) != 0) return false;
    const char *h = url + 8;
    size_t n = strcspn(h, "/?#");
    for (size_t i = 0; i < 4; i++) {
        if (strlen(hosts[i]) == n && strncasecmp(h, hosts[i], n) == 0) return true;
    }
    return false;
}

static void test_release_install(void)
{
    printf("7. Install on the device: tag, URL, redirect host, SHA256SUMS, download state machine\n");
    static const char alpha[] = "v0123456789.-airAIR/:@?#%\\ \t\r\nghubtsecomx";
    char buf[96];
    long accepted_tags = 0;
    for (long i = 0; i < N(400000); i++) {
        int len = irand(0, 40);
        for (int k = 0; k < len; k++) buf[k] = alpha[irand(0, (int)sizeof(alpha) - 2)];
        buf[len] = '\0';
        if (i % 3 == 0) {
            // mutate a real tag
            snprintf(buf, sizeof(buf), "v%d.%d.%d-air.%d", irand(0, 120000), irand(0, 99), irand(0, 99), irand(0, 999));
            if (rnd() % 2) buf[irand(0, (int)strlen(buf) - 1)] = alpha[irand(0, (int)sizeof(alpha) - 2)];
        }
        bool ok = bitair_release_tag_valid(buf);
        if (!ok) continue;
        accepted_tags++;
        CHECK(buf[0] == 'v' && strlen(buf) <= 32, "tag %s", buf);
        CHECK(strspn(buf + 1, "0123456789.-air") == strlen(buf + 1), "tag with odd characters %s", buf);
        char url[256];
        CHECK(bitair_release_asset_url(url, sizeof(url), "vortexopenclaw/axeair", buf, "esp-miner.bin"), "url for %s", buf);
        CHECK(strncmp(url, "https://github.com/vortexopenclaw/axeair/releases/download/", 59) == 0, "url prefix %s", url);
        CHECK(strstr(url, "..") == NULL && strpbrk(url + 8, "?#@\\ ") == NULL, "url %s", url);
        CHECK(bitair_dl_url_allowed(url), "built url not allowed %s", url);
    }
    CHECK(accepted_tags > 0, "no tag accepted at all");

    // Redirect targets
    static const char *pre[] = {"https://", "http://", "HTTPS://", "//", "", "https:/"};
    static const char *hosts[] = {"github.com", "api.github.com", "objects.githubusercontent.com",
                                  "release-assets.githubusercontent.com", "evil.example", "github.com.evil.example",
                                  "GITHUB.COM", "raw.githubusercontent.com", "github.co", ""};
    static const char *mid[] = {"", ":443", "@evil.example", ".", "\\@x", "%2e"};
    static const char *tail[] = {"", "/", "/a?b=c&d=%2F", "?x", "#y", "/a b", "/a\r\nX: y", "/\x7f"};
    for (long i = 0; i < N(200000); i++) {
        char url[512];
        snprintf(url, sizeof(url), "%s%s%s%s", pre[irand(0, 5)], hosts[irand(0, 9)], mid[irand(0, 5)], tail[irand(0, 7)]);
        if (rnd() % 4 == 0) url[irand(0, (int)strlen(url))] = alpha[irand(0, (int)sizeof(alpha) - 2)];
        bool ok = bitair_dl_url_allowed(url);
        if (!ok) continue;
        CHECK(ref_host_ok(url), "allowed a foreign host: %s", url);
        size_t hl = strcspn(url + 8, "/?#");
        CHECK(memchr(url + 8, '@', hl) == NULL && memchr(url + 8, ':', hl) == NULL, "user info or port: %s", url);
        for (const char *p = url; *p; p++) CHECK((unsigned char)*p > 0x20 && (unsigned char)*p < 0x7f && *p != '\\', "char in %s", url);
    }

    // SHA256SUMS parser: no crash, and a found hash is a real line of the input
    for (long i = 0; i < N(100000); i++) {
        char text[700];
        size_t pos = 0;
        int lines = irand(0, 6);
        for (int l = 0; l < lines && pos < 500; l++) {
            for (int k = 0; k < 64; k++) text[pos++] = "0123456789abcdefABCDEFg"[irand(0, rnd() % 50 ? 21 : 22)];
            text[pos++] = ' ';
            text[pos++] = rnd() % 5 ? ' ' : '*';
            const char *nm = rnd() % 2 ? "esp-miner.bin" : "otadata-select-ota0.bin";
            memcpy(text + pos, nm, strlen(nm));
            pos += strlen(nm);
            if (rnd() % 4 == 0) text[pos++] = '\r';
            text[pos++] = '\n';
        }
        if (pos > 0 && rnd() % 3 == 0) text[irand(0, (int)pos - 1)] = alpha[irand(0, (int)sizeof(alpha) - 2)];
        uint8_t h[32];
        size_t cut = pos ? (size_t)irand(0, (int)pos) : 0;
        if (bitair_sha256sums_lookup(text, cut, "esp-miner.bin", h)) {
            char hex[65];
            for (int k = 0; k < 32; k++) snprintf(hex + 2 * k, 3, "%02x", h[k]);
            bool seen = false;
            for (size_t p = 0; p + 64 <= cut && !seen; p++) {
                if (p == 0 || text[p - 1] == '\n') seen = strncasecmp(text + p, hex, 64) == 0;
            }
            CHECK(seen, "hash not from a line of the input");
        }
    }

    // Download state machine: random operations
    for (long run = 0; run < N(20000); run++) {
        bitair_dl_t d;
        memset(&d, 0, sizeof(d));
        uint8_t prev = d.state;
        for (int step = 0; step < 60; step++) {
            char why[96];
            int op = irand(0, 6);
            switch (op) {
                case 0: bitair_dl_start(&d, rnd() % 4 ? "v2.15.4-air.3" : "bad/../tag", rnd() % 8 == 0); break;
                case 1: bitair_dl_advance(&d, (bitair_dl_state_t)irand(0, 7)); break;
                case 2: bitair_dl_fail(&d, "x"); break;
                case 3: {
                    static const int codes[] = {200, 301, 302, 303, 307, 308, 304, 404, 403, 500, 0, -1};
                    static const char *locs[] = {NULL, "https://release-assets.githubusercontent.com/a", "https://evil.example/",
                                                 "http://github.com/", ""};
                    bitair_dl_on_response(&d, codes[irand(0, 11)], locs[irand(0, 4)], (int64_t)irand(-1, 5000), 66, 4096,
                                          why, sizeof(why));
                    break;
                }
                case 4: bitair_dl_on_data(&d, irand(-2, 3000)); break;
                default: break;
            }
            CHECK(d.state <= BITAIR_DL_FAILED, "state %u", d.state);
            CHECK(d.hops <= BITAIR_DL_MAX_HOPS, "hops %u", d.hops);
            int pc = bitair_dl_percent(&d);
            CHECK(pc >= -1 && pc <= 100, "percent %d", pc);
            CHECK(d.state == BITAIR_DL_FAILED || d.error[0] == '\0', "error outside FAILED");
            CHECK(memchr(d.error, 0, sizeof(d.error)) != NULL && memchr(d.tag, 0, sizeof(d.tag)) != NULL, "unterminated");
            if (d.state != BITAIR_DL_IDLE) CHECK(bitair_release_tag_valid(d.tag), "busy with a bad tag");
            // Forward only, except a failure or a fresh start after IDLE/FAILED.
            if (d.state != prev && d.state != BITAIR_DL_FAILED) {
                CHECK(d.state == prev + 1 || (d.state == BITAIR_DL_STARTING && (prev == BITAIR_DL_IDLE || prev == BITAIR_DL_FAILED)),
                      "transition %u -> %u", prev, d.state);
            }
            if (d.state == BITAIR_DL_FAILED && prev != BITAIR_DL_FAILED) CHECK(bitair_dl_busy(&(bitair_dl_t){.state = prev}), "failed from idle");
            prev = d.state;
        }
    }
}

int main(void)
{
    const char *scale = getenv("FUZZ_SCALE");
    if (scale != NULL && atol(scale) > 0) scale_pct = atol(scale);
    test_pwm();
    test_limiter();
    test_thermal();
    test_ramp_and_recovery();
    test_early_guard();
    test_slot_policy();
    test_release_install();
    printf("fuzz_logic: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}
