// Host-side unit tests for the Bitair input power estimator, the fuse-safe
// limiter state machine (main/bitair/bitair_power.c), the preset table
// against the 1.8 A preset target, and the update policy
// (main/bitair/bitair_ota_logic.c).
// Build & run: test/bitair_host/run.sh
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "bitair_power.h"
#include "bitair_logic.h"
#include "bitair_ota_logic.h"

static int failures = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(fabsf((float)(a) - (float)(b)) <= (eps))

#define S (1000LL * 1000)
#define MS (1000LL)

// ---------------------------------------------------------------------------
// Estimator
// ---------------------------------------------------------------------------
static void test_estimator(void)
{
    bitair_input_est_t e;
    // 1.15 V x 12 A = 13.8 W core (stock): 13.8 / 0.85 / 0.90 + 1.5 = 19.54 W
    CHECK(bitair_input_estimate(1.15f, 12.0f, 5.0f, 15.0f, true, true, &e));
    CHECK_NEAR(e.core_w, 13.8f, 0.01f);
    CHECK_NEAR(e.input_w, 19.54f, 0.02f);
    CHECK_NEAR(e.input_a, 19.54f / 15.0f, 0.005f);
    CHECK(!e.vbus_assumed);
    // ChippyOS reference points (core W): 20 W -> 27.6 W, 23.6 W -> 32.3 W
    CHECK_NEAR(bitair_input_w_from_core(20.0f), 27.64f, 0.05f);
    CHECK_NEAR(bitair_input_w_from_core(23.6f), 32.35f, 0.05f);
    // Lower VBUS -> higher current for the same power.
    CHECK(bitair_input_estimate(1.15f, 12.0f, 5.0f, 14.0f, true, true, &e));
    CHECK_NEAR(e.input_a, 19.54f / 14.0f, 0.005f);
    // VBUS unknown or implausible: divide by 12 V (conservative).
    CHECK(bitair_input_estimate(1.15f, 12.0f, 5.0f, -1.0f, true, true, &e));
    CHECK(e.vbus_assumed);
    CHECK_NEAR(e.input_a, 19.54f / 12.0f, 0.005f);
    CHECK(bitair_input_estimate(1.15f, 12.0f, 5.0f, 40.0f, true, true, &e) && e.vbus_assumed);
    CHECK(bitair_input_estimate(1.15f, 12.0f, 5.0f, NAN, true, true, &e) && e.vbus_assumed);
    // Core off: only the overhead.
    CHECK(bitair_input_estimate(0.0f, 0.0f, 5.0f, 15.0f, true, false, &e));
    CHECK_NEAR(e.input_w, BITAIR_OVERHEAD_W, 0.001f);
    // Small negative IOUT offset at no load is clamped.
    CHECK(bitair_input_estimate(1.15f, -0.3f, 5.0f, 15.0f, true, true, &e));
    CHECK_NEAR(e.core_w, 0.0f, 0.001f);
    // Invalid readings
    CHECK(!bitair_input_estimate(1.15f, 12.0f, 5.0f, 15.0f, false, true, &e));   // I2C failing
    CHECK(!e.valid);
    CHECK(!bitair_input_estimate(NAN, 12.0f, 5.0f, 15.0f, true, true, &e));
    CHECK(!bitair_input_estimate(1.15f, INFINITY, 5.0f, 15.0f, true, true, &e));
    CHECK(!bitair_input_estimate(1.15f, 60.0f, 5.0f, 15.0f, true, true, &e));    // beyond the 40 A fault
    CHECK(!bitair_input_estimate(3.0f, 12.0f, 5.0f, 15.0f, true, true, &e));     // VOUT implausible
    CHECK(!bitair_input_estimate(1.15f, 12.0f, 0.0f, 15.0f, true, true, &e));    // no 5 V rail while on
    CHECK(!bitair_input_estimate(0.0f, 10.0f, 5.0f, 15.0f, true, true, &e));     // current without voltage
    CHECK(bitair_input_estimate(0.0f, 0.0f, 0.0f, 15.0f, true, false, &e));      // rail off, 5 V not needed
    // Prediction (f * V^2)
    CHECK_NEAR(bitair_predict_core_w(13.8f, 600, 1150, 600, 1150), 13.8f, 0.001f);
    CHECK_NEAR(bitair_predict_core_w(13.8f, 600, 1150, 1200, 1150), 27.6f, 0.01f);
    CHECK_NEAR(bitair_predict_core_w(10.0f, 600, 1000, 600, 2000), 40.0f, 0.01f);
    CHECK(bitair_predict_core_w(13.8f, 0, 1150, 600, 1150) == 0.0f);
}

// ---------------------------------------------------------------------------
// Preset table vs the 1.8 A preset target
// ---------------------------------------------------------------------------
static void test_preset_currents(void)
{
    const bitair_preset_t *stock = bitair_preset_get(bitair_preset_index("stock"));
    CHECK(stock && stock->frequency_mhz == 600 && stock->core_voltage_mv == 1200);
    for (int i = 0; i < BITAIR_PRESET_COUNT; i++) {
        const bitair_preset_t *p = bitair_preset_get(i);
        float nominal = bitair_predict_core_w(BITAIR_STOCK_REF_CORE_W, 600, 1150, p->frequency_mhz, p->core_voltage_mv);
        CHECK_NEAR(p->expected_power_w, nominal + BITAIR_AXEOS_POWER_OFFSET_W, 0.1f);
        CHECK_NEAR(p->expected_core_w, nominal * BITAIR_PRESET_MARGIN, 0.1f);
        float a = bitair_input_a_from_core(nominal * BITAIR_PRESET_MARGIN, BITAIR_VBUS_NOMINAL_V);
        CHECK_NEAR(p->expected_input_a, a, 0.01f);
        CHECK(a <= BITAIR_PRESET_TARGET_MA / 1000.0f);
        CHECK(a < BITAIR_INPUT_LIMIT_DEFAULT_MA / 1000.0f - 0.15f);  // below the release hysteresis too
        CHECK_NEAR(p->expected_ghs, p->frequency_mhz * 2.04f, 1.0f);
    }
    // ChippyOS's 700/1250 point (measured 20 W core) must not fit the target:
    CHECK(bitair_input_a_from_core(20.0f, 15.0f) > BITAIR_PRESET_TARGET_MA / 1000.0f);
    // and the margin covers the measured reference points.
    CHECK(bitair_predict_core_w(13.8f, 600, 1150, 700, 1250) * BITAIR_PRESET_MARGIN >= 20.0f);
    CHECK(bitair_predict_core_w(13.8f, 600, 1150, 800, 1265) * BITAIR_PRESET_MARGIN >= 23.6f);
    CHECK(bitair_predict_core_w(13.8f, 600, 1150, 600, 1240) * BITAIR_PRESET_MARGIN >= 16.5f);
}

// ---------------------------------------------------------------------------
// Limiter
// ---------------------------------------------------------------------------
typedef struct {
    bitair_limiter_t l;
    int64_t t;
    float req_mhz;
    uint16_t req_mv;
    float th_cap;              // thermal cap, 0 = none
    bool running;
    int steps, releases, trips, pauses, resumes, fallbacks, sensor_ok, latches;
} sim_t;

static void sim_init(sim_t *s, uint16_t limit_ma, float req_mhz, uint16_t req_mv)
{
    memset(s, 0, sizeof(*s));
    bitair_limiter_init(&s->l, limit_ma, 0.0f);
    s->t = 1 * S;
    s->req_mhz = req_mhz;
    s->req_mv = req_mv;
    s->running = true;
}

static bitair_lim_event_t sim_step(sim_t *s, bool valid, float amps, float core_w)
{
    bitair_lim_in_t in = {
        .now_us = s->t, .running = s->running && !bitair_limiter_wants_pause(&s->l),
        .req_mhz = s->req_mhz, .req_mv = s->req_mv, .thermal_cap_mhz = s->th_cap,
        .est_valid = valid, .input_a = amps, .core_power_w = core_w,
    };
    bitair_lim_event_t ev = bitair_limiter_update(&s->l, &in);
    switch (ev) {
        case BITAIR_LIM_EV_STEP: s->steps++; break;
        case BITAIR_LIM_EV_RELEASE: s->releases++; break;
        case BITAIR_LIM_EV_TRIP: s->trips++; break;
        case BITAIR_LIM_EV_PAUSE: s->pauses++; break;
        case BITAIR_LIM_EV_RESUME: s->resumes++; break;
        case BITAIR_LIM_EV_SENSOR_FALLBACK: s->fallbacks++; break;
        case BITAIR_LIM_EV_SENSOR_OK: s->sensor_ok++; break;
        case BITAIR_LIM_EV_LATCH: s->latches++; break;
        default: break;
    }
    s->t += BITAIR_LIM_SAMPLE_US;
    return ev;
}

static void sim_run(sim_t *s, int64_t dur, bool valid, float amps)
{
    int64_t end = s->t + dur;
    while (s->t < end) sim_step(s, valid, amps, 10.0f);
}

// A simple plant: input current proportional to f * V^2 from the stock point.
static float plant_amps(const sim_t *s, float a_at_stock)
{
    float f = bitair_limiter_effective_mhz(&s->l, s->req_mhz);
    float v = bitair_limiter_effective_mv(&s->l, s->req_mv);
    if (bitair_limiter_wants_pause(&s->l)) return BITAIR_OVERHEAD_W / 15.0f;
    float core = bitair_predict_core_w(13.8f, 600, 1150, f, v) * (a_at_stock > 0 ? 1.0f : 1.0f);
    (void)a_at_stock;
    return bitair_input_a_from_core(core, 15.0f);
}

static void test_limiter_startup_and_ok(void)
{
    sim_t s;
    sim_init(&s, 2000, 600, 1150);
    // During ASIC init: well over the limit (and briefly over the trip) but no action.
    sim_run(&s, 9 * S, true, 2.6f);
    CHECK(s.trips == 0 && s.steps == 0);
    CHECK(s.l.state == BITAIR_LIM_STARTUP);
    sim_run(&s, 20 * S, true, 1.4f);
    CHECK(s.steps == 0);
    sim_run(&s, 5 * S, true, 1.4f);
    CHECK(s.l.state == BITAIR_LIM_OK);
    CHECK(bitair_limiter_effective_mhz(&s.l, 600) == 600.0f);
    CHECK_NEAR(s.l.avg_a, 1.4f, 0.001f);
    // Not running: idle, timers reset.
    s.running = false;
    sim_run(&s, 2 * S, true, 0.1f);
    CHECK(s.l.state == BITAIR_LIM_IDLE);
}

static void test_limiter_sustained(void)
{
    sim_t s;
    sim_init(&s, 2000, 700, 1250);
    sim_run(&s, 31 * S, true, 1.5f);           // past start-up
    CHECK(s.l.state == BITAIR_LIM_OK);
    // The 5 s average crosses 2.0 A after 4.5 s, then is held 3 s: one 25 MHz step.
    sim_run(&s, 5 * S, true, 2.1f);
    CHECK(s.steps == 0);
    sim_run(&s, 3 * S, true, 2.1f);
    CHECK(s.steps == 1);
    CHECK(bitair_limiter_effective_mhz(&s.l, 700) == 675.0f);
    CHECK(s.l.state == BITAIR_LIM_LIMITING);
    CHECK(s.l.last_why == BITAIR_LIM_WHY_INPUT_CURRENT);
    // Still over: the next step waits for the settle time.
    sim_run(&s, 4 * S, true, 2.1f);
    CHECK(s.steps == 1);
    sim_run(&s, 5 * S, true, 2.1f);
    CHECK(s.steps == 2);
    CHECK(bitair_limiter_effective_mhz(&s.l, 700) == 650.0f);
    // Hysteresis: 1.9 A is under the limit but not under limit - 0.15 A: hold.
    sim_run(&s, 120 * S, true, 1.9f);
    CHECK(s.releases == 0 && s.steps == 2);
    CHECK(bitair_limiter_effective_mhz(&s.l, 700) == 650.0f);
    // Well below for 60 s: one step back up, then another after 60 s more.
    sim_run(&s, 66 * S, true, 1.7f);
    CHECK(s.releases == 1);
    CHECK(bitair_limiter_effective_mhz(&s.l, 700) == 675.0f);
    sim_run(&s, 61 * S, true, 1.7f);
    CHECK(s.releases == 2);
    CHECK(s.l.cap_mhz == 0.0f);
    CHECK(s.l.state == BITAIR_LIM_OK);
    // A single 0.5 s spike to 3 A is averaged out and is shorter than the trip hold.
    sim_step(&s, true, 3.0f, 10.0f);
    sim_run(&s, 10 * S, true, 1.5f);
    CHECK(s.steps == 2 && s.trips == 0);
}

static void test_limiter_manual_over_limit(void)
{
    // The user asks for 800 MHz / 1265 mV by hand (about 2.2 A in this plant).
    sim_t s;
    sim_init(&s, 2000, 800, 1265);
    CHECK(plant_amps(&s, 1) > 2.0f && plant_amps(&s, 1) < 2.5f);
    for (int64_t end = s.t + 400 * S; s.t < end;) sim_step(&s, true, plant_amps(&s, 1), 10.0f);
    float eff = bitair_limiter_effective_mhz(&s.l, 800);
    CHECK(s.steps >= 1);
    CHECK(eff < 800.0f && eff >= 700.0f);
    CHECK(plant_amps(&s, 1) <= 2.0f);
    CHECK(s.l.state == BITAIR_LIM_LIMITING);
    CHECK(s.trips == 0);
    // The sustained cap never raises the voltage. Above Max the curve stays
    // over 1265 mV here, so the setting is kept.
    CHECK(bitair_limiter_effective_mv(&s.l, 1265) == (bitair_curve_mv(eff) < 1265 ? bitair_curve_mv(eff) : 1265));
    CHECK(bitair_limiter_effective_mv(&s.l, 1265) <= 1265);
    // It settles: no further steps or releases for a long time.
    int st = s.steps, rel = s.releases;
    for (int64_t end = s.t + 600 * S; s.t < end;) sim_step(&s, true, plant_amps(&s, 1), 10.0f);
    CHECK(s.steps - st <= 1 && s.releases - rel <= 1);
    CHECK(plant_amps(&s, 1) <= 2.0f + 0.001f);
    // A new request drops the cap and starts over.
    s.req_mhz = 600; s.req_mv = 1150;
    sim_step(&s, true, plant_amps(&s, 1), 10.0f);
    CHECK(s.l.cap_mhz == 0.0f);
    CHECK(bitair_limiter_effective_mhz(&s.l, 600) == 600.0f);
}

static void test_limiter_core_power(void)
{
    sim_t s;
    sim_init(&s, 2000, 650, 1200);
    bitair_limiter_set_limits(&s.l, 2000, 20.0f);
    for (int i = 0; i < 70; i++) sim_step(&s, true, 1.5f, 18.0f);
    CHECK(s.steps == 0);
    for (int i = 0; i < 20; i++) sim_step(&s, true, 1.5f, 22.0f);
    CHECK(s.steps == 1);
    CHECK(s.l.last_why == BITAIR_LIM_WHY_CORE_POWER);
}

// The fuse limiter and the thermal step-down together: the lowest cap wins,
// each one keeps its own timers, and neither writes the setting.
static void test_limiter_with_thermal(void)
{
    sim_t s;
    sim_init(&s, 2000, 700, 1250);
    bitair_thermal_t th;
    bitair_thermal_init(&th);
    sim_run(&s, 31 * S, true, 1.5f);
    CHECK(bitair_caps_effective_mhz(&s.l, &th, 700) == 700.0f);
    CHECK(strcmp(bitair_caps_reason(&s.l, &th, 700), "none") == 0);
    // Input current over the limit: the fuse limiter caps at 675, then 650.
    sim_run(&s, 8 * S, true, 2.1f);
    sim_run(&s, 9 * S, true, 2.1f);
    CHECK(bitair_limiter_effective_mhz(&s.l, 700) == 650.0f);
    CHECK(bitair_caps_effective_mhz(&s.l, &th, 700) == 650.0f);
    CHECK(strcmp(bitair_caps_reason(&s.l, &th, 700), "input-current") == 0);
    // The fuse limiter's cap lowers the voltage along the curve, like the thermal cap.
    CHECK(bitair_caps_effective_mv(&s.l, &th, 700, 1250) == bitair_curve_mv(650));
    CHECK(bitair_limiter_effective_mv(&s.l, 1250) == 1200);
    CHECK(bitair_limiter_effective_mv(&s.l, 1150) == 1150);   // never raises
    // Now the chip is hot as well: the thermal cap steps from the effective 650.
    int64_t t0 = s.t;
    for (int i = 0; i <= 11; i++) {
        bitair_thermal_in_t in = {
            .now_us = t0 + i * S, .enabled = true, .running = true, .req_mhz = 700,
            .eff_mhz = bitair_limiter_effective_mhz(&s.l, 700), .chip_temp = 68.0f, .vr_temp = 60.0f,
            .chip_limit_c = 67.0f, .core_power_w = 18.0f, .power_limit_w = 28.0f,
        };
        bitair_thermal_update(&th, &in);
    }
    CHECK(th.cap_mhz == 625.0f);
    CHECK(bitair_caps_effective_mhz(&s.l, &th, 700) == 625.0f);
    CHECK(strcmp(bitair_caps_reason(&s.l, &th, 700), "chip-temp") == 0);
    CHECK(bitair_caps_effective_mv(&s.l, &th, 700, 1250) == 1200);
    // The fuse limiter releases fully (current well below): still 625 from the thermal cap.
    sim_run(&s, 200 * S, true, 1.5f);
    CHECK(bitair_limiter_effective_mhz(&s.l, 700) == 700.0f);
    CHECK(bitair_caps_effective_mhz(&s.l, &th, 700) == 625.0f);
    // A hard trip caps at the recovery point: the trip wins and the voltage drops to the trip voltage.
    sim_run(&s, 3 * S, true, 2.7f);
    CHECK(s.l.trip_active);
    CHECK(bitair_caps_effective_mhz(&s.l, &th, 700) == BITAIR_LIM_TRIP_MHZ);
    CHECK(bitair_caps_effective_mv(&s.l, &th, 700, 1250) == BITAIR_LIM_TRIP_MV);
    CHECK(strcmp(bitair_caps_reason(&s.l, &th, 700), "trip") == 0);
    // Without a thermal state the combined helpers equal the fuse limiter alone.
    CHECK(bitair_caps_effective_mhz(&s.l, NULL, 700) == bitair_limiter_effective_mhz(&s.l, 700));
}

static void test_limiter_hard_trip(void)
{
    sim_t s;
    sim_init(&s, 2000, 650, 1200);
    sim_run(&s, 31 * S, true, 1.5f);
    // 1.5 s above the trip level: no trip.
    sim_run(&s, 1500 * MS, true, 2.6f);
    CHECK(s.trips == 0);
    sim_run(&s, 2 * S, true, 1.5f);
    // Held 2 s: trip -> capped at the recovery point (frequency and voltage).
    sim_run(&s, 2500 * MS, true, 2.6f);
    CHECK(s.trips == 1);
    CHECK(s.l.state == BITAIR_LIM_TRIPPED);
    CHECK(bitair_limiter_effective_mhz(&s.l, 650) == BITAIR_LIM_TRIP_MHZ);
    CHECK(bitair_limiter_effective_mv(&s.l, 1200) == BITAIR_LIM_TRIP_MV);
    CHECK(bitair_limiter_effective_mhz(&s.l, 500) == 500.0f);   // never raises
    CHECK(!bitair_limiter_wants_pause(&s.l));
    // Still above the trip level while the step-down settles: no escalation yet.
    sim_run(&s, 2500 * MS, true, 2.6f);
    CHECK(s.pauses == 0);
    CHECK(!bitair_limiter_wants_pause(&s.l));
    // Still above it after the settle time plus the 2 s hold: pause mining.
    sim_run(&s, 8 * S, true, 2.6f);
    CHECK(s.pauses == 1);
    CHECK(bitair_limiter_wants_pause(&s.l));
    CHECK(s.l.state == BITAIR_LIM_TRIPPED);
    // Paused for the hold-off, then resumes (still needs the start-up grace).
    sim_run(&s, 9 * 60 * S, true, 0.1f);
    CHECK(bitair_limiter_wants_pause(&s.l));
    sim_run(&s, 61 * S, true, 0.1f);
    CHECK(s.resumes == 1);
    CHECK(!bitair_limiter_wants_pause(&s.l));
    CHECK(bitair_limiter_effective_mhz(&s.l, 650) == 650.0f);
}

static void test_limiter_trip_latch(void)
{
    sim_t s;
    sim_init(&s, 2000, 650, 1200);
    for (int k = 0; k < 3; k++) {
        sim_run(&s, 31 * S, true, 1.5f);
        sim_run(&s, 2500 * MS, true, 2.7f);
        if (k < 2) {
            CHECK(s.trips == k + 1);
            sim_run(&s, 11 * 60 * S, true, 1.5f);  // hold-off ends
        }
    }
    CHECK(s.latches == 1);
    CHECK(s.l.state == BITAIR_LIM_LATCHED);
    CHECK(bitair_limiter_wants_pause(&s.l));
    sim_run(&s, 3 * 3600 * S, true, 0.1f);
    CHECK(bitair_limiter_wants_pause(&s.l));     // stays latched until cleared
    CHECK(bitair_limiter_clear(&s.l, s.t));
    CHECK(!bitair_limiter_wants_pause(&s.l));
    CHECK(!bitair_limiter_clear(&s.l, s.t));
    sim_run(&s, 5 * S, true, 1.0f);
    CHECK(s.l.state == BITAIR_LIM_STARTUP);
}

static void test_limiter_sensor_failure(void)
{
    sim_t s;
    sim_init(&s, 2000, 675, 1225);
    sim_run(&s, 31 * S, true, 1.7f);
    // Short dropout (< 5 s): hold.
    sim_run(&s, 4 * S, false, 0.0f);
    CHECK(s.fallbacks == 0);
    sim_run(&s, 2 * S, true, 1.7f);
    // Invalid for 5 s: conservative Stock preset.
    sim_run(&s, 6 * S, false, 0.0f);
    CHECK(s.fallbacks == 1);
    CHECK(s.l.state == BITAIR_LIM_SENSOR_FALLBACK);
    CHECK(bitair_limiter_effective_mhz(&s.l, 675) == BITAIR_LIM_FALLBACK_MHZ);
    CHECK(bitair_limiter_effective_mv(&s.l, 1225) == BITAIR_LIM_FALLBACK_MV);
    CHECK(bitair_limiter_effective_mhz(&s.l, 525) == 525.0f);
    CHECK(bitair_limiter_effective_mv(&s.l, 1100) == 1100);
    // Valid again: back only after 30 s of good readings.
    sim_run(&s, 20 * S, true, 1.3f);
    CHECK(s.l.state == BITAIR_LIM_SENSOR_FALLBACK);
    sim_run(&s, 11 * S, true, 1.3f);
    CHECK(s.sensor_ok == 1);
    CHECK(bitair_limiter_effective_mhz(&s.l, 675) == 675.0f);
    // Invalid from the start (TPS546 never answers) also falls back.
    sim_t s2;
    sim_init(&s2, 2000, 675, 1225);
    sim_run(&s2, 6 * S, false, 0.0f);
    CHECK(s2.fallbacks == 1);
    CHECK(bitair_limiter_effective_mhz(&s2.l, 675) == 600.0f);
}

static void test_limiter_floor_pause(void)
{
    // Over the limit no matter the frequency (fault): steps to the floor, then pauses.
    sim_t s;
    sim_init(&s, 2000, 450, 1300);
    sim_run(&s, 31 * S, true, 1.0f);
    sim_run(&s, 60 * S, true, 2.3f);
    CHECK(s.steps == 2);                 // 450 -> 425 -> 400
    CHECK(s.pauses == 1);
    CHECK(bitair_limiter_wants_pause(&s.l));
}

// A recoverable trip must not become a pause just because the current is
// still falling while the frequency ramps down to the trip cap.
static void test_limiter_trip_escalation_settles(void)
{
    sim_t s;
    sim_init(&s, 2000, 675, 1225);
    sim_run(&s, 31 * S, true, 1.5f);
    // Trip after the 2 s hold.
    for (int i = 0; i < 40 && s.trips == 0; i++) sim_step(&s, true, 2.7f, 18.0f);
    CHECK(s.trips == 1);
    int64_t trip_t = s.l.trip_at_us;
    CHECK(trip_t != 0);
    // The current stays above the trip level for most of the settle time.
    while (s.t < trip_t + BITAIR_LIM_STEP_SETTLE_US - 500 * MS) sim_step(&s, true, 2.7f, 18.0f);
    CHECK(s.pauses == 0 && s.latches == 0);
    CHECK(!bitair_limiter_wants_pause(&s.l));
    // Then it falls below the trip level: capped at the trip cap, never paused.
    sim_run(&s, 60 * S, true, 1.2f);
    CHECK(s.pauses == 0);
    CHECK(s.l.trip_active && !bitair_limiter_wants_pause(&s.l));
    CHECK(s.l.state == BITAIR_LIM_TRIPPED);
    CHECK(bitair_limiter_effective_mhz(&s.l, 675) == BITAIR_LIM_TRIP_MHZ);
    // The hold-off ends normally.
    sim_run(&s, 10 * 60 * S, true, 1.2f);
    CHECK(!s.l.trip_active && s.l.trip_at_us == 0);
    CHECK(s.pauses == 0 && s.latches == 0);

    // Short spikes during the settle time do not count toward the escalation hold.
    sim_t s2;
    sim_init(&s2, 2000, 675, 1225);
    sim_run(&s2, 31 * S, true, 1.5f);
    for (int i = 0; i < 40 && s2.trips == 0; i++) sim_step(&s2, true, 2.7f, 18.0f);
    trip_t = s2.l.trip_at_us;
    while (s2.t < trip_t + BITAIR_LIM_STEP_SETTLE_US) sim_step(&s2, true, 2.7f, 18.0f);
    // 1.5 s more above the trip level after settling: still short of the hold.
    sim_run(&s2, 1500 * MS, true, 2.7f);
    CHECK(s2.pauses == 0);
    sim_run(&s2, 1 * S, true, 2.7f);
    CHECK(s2.pauses == 1);
}

// Leaving a sensor fallback: the hard trip still watches the 30 s of good
// readings the fallback waits for.
static void test_limiter_fallback_window_trips(void)
{
    sim_t s;
    sim_init(&s, 2000, 675, 1225);
    sim_run(&s, 31 * S, true, 1.5f);
    sim_run(&s, 6 * S, false, 0.0f);
    CHECK(s.l.sensor_fallback);
    int64_t t0 = s.t;
    while (s.t < t0 + 20 * S && s.trips == 0) sim_step(&s, true, 3.0f, 18.0f);
    CHECK(s.trips == 1);
    CHECK(s.t - t0 <= 3 * S);
    CHECK(s.l.trip_active);
    CHECK(bitair_limiter_effective_mhz(&s.l, 675) == BITAIR_LIM_TRIP_MHZ);
    // Normal readings in the window: no trip, the fallback ends after 30 s.
    sim_t s2;
    sim_init(&s2, 2000, 675, 1225);
    sim_run(&s2, 31 * S, true, 1.5f);
    sim_run(&s2, 6 * S, false, 0.0f);
    sim_run(&s2, 31 * S, true, 1.5f);
    CHECK(s2.trips == 0 && !s2.l.sensor_fallback && s2.sensor_ok == 1);
}

// Clearing a first-stage trip keeps the trip count: three trips within the
// hour still latch, however often the user clears in between.
static void test_limiter_clear_keeps_count(void)
{
    sim_t s;
    sim_init(&s, 2000, 650, 1200);
    for (int k = 0; k < 3; k++) {
        sim_run(&s, 31 * S, true, 1.5f);
        sim_run(&s, 2500 * MS, true, 2.7f);
        if (k < 2) {
            CHECK(s.trips == k + 1 && s.latches == 0);
            CHECK(bitair_limiter_clear(&s.l, s.t));
            CHECK(!s.l.trip_active);
        }
    }
    CHECK(s.latches == 1);
    CHECK(s.l.latched);
    // Clearing the latch starts the count over.
    CHECK(bitair_limiter_clear(&s.l, s.t));
    sim_run(&s, 31 * S, true, 1.5f);
    sim_run(&s, 2500 * MS, true, 2.7f);
    CHECK(s.trips == 3 && s.latches == 1 && !s.l.latched);
}

// The trip and fallback caps sit on the measured voltage curve's safe side.
// Findings B-L3: mining that stops and starts again quickly (a fan fault
// that comes and goes, pools dropping in and out) must not get a new
// start-up grace every time, or the hard trip and the sustained limit are
// never checked.
static void test_limiter_rapid_restart_no_regrace(void)
{
    sim_t s;
    // Above the trip level the whole time, running 8 s out of every 9 s.
    sim_init(&s, 2000, 650, 1200);
    for (int c = 0; c < 10 && s.trips == 0; c++) {
        s.running = true;
        sim_run(&s, 8 * S, true, 2.6f);
        s.running = false;
        sim_run(&s, 1 * S, true, 0.1f);
    }
    CHECK(s.trips == 1);
    // Above the sustained limit, running 20 s out of every 21 s: it steps down.
    sim_init(&s, 2000, 650, 1200);
    for (int c = 0; c < 6; c++) {
        s.running = true;
        sim_run(&s, 20 * S, true, 2.2f);
        s.running = false;
        sim_run(&s, 1 * S, true, 0.1f);
    }
    CHECK(s.steps >= 1);
    CHECK(s.trips == 0);
    // A restart after the re-grace window gets the full grace again.
    sim_init(&s, 2000, 650, 1200);
    sim_run(&s, 40 * S, true, 1.5f);
    s.running = false;
    sim_run(&s, BITAIR_LIM_REGRACE_US, true, 0.1f);
    s.running = true;
    sim_run(&s, 9 * S, true, 2.6f);
    CHECK(s.trips == 0 && s.steps == 0 && s.l.state == BITAIR_LIM_STARTUP);
    // Clearing a trip (user action) gives a fresh grace too.
    sim_init(&s, 2000, 650, 1200);
    sim_run(&s, 31 * S, true, 1.5f);
    sim_run(&s, 3 * S, true, 2.6f);
    CHECK(s.trips == 1);
    CHECK(bitair_limiter_clear(&s.l, s.t));
    sim_run(&s, 9 * S, true, 2.6f);
    CHECK(s.trips == 1);
}

static void test_limiter_trip_voltage(void)
{
    CHECK(BITAIR_LIM_TRIP_MV == bitair_curve_mv(BITAIR_LIM_TRIP_MHZ));
    // Trip cap = the internal overheat recovery point (not a preset).
    CHECK(BITAIR_LIM_TRIP_MHZ == (float)BITAIR_RECOVERY_MHZ && BITAIR_LIM_TRIP_MV == BITAIR_RECOVERY_MV);
    CHECK(bitair_preset_match(BITAIR_LIM_TRIP_MHZ, BITAIR_LIM_TRIP_MV) == BITAIR_PRESET_CUSTOM);
    const bitair_preset_t *stock = bitair_preset_get(bitair_preset_index("stock"));
    CHECK(stock && stock->frequency_mhz == BITAIR_LIM_FALLBACK_MHZ && stock->core_voltage_mv == BITAIR_LIM_FALLBACK_MV);
    CHECK(BITAIR_LIM_FALLBACK_MV <= bitair_curve_mv(BITAIR_LIM_FALLBACK_MHZ));
    // The trip cap never raises a lower request.
    bitair_limiter_t l;
    bitair_limiter_init(&l, 2000, 0);
    l.trip_active = true;
    CHECK(bitair_limiter_effective_mv(&l, 1225) == 1175);
    CHECK(bitair_limiter_effective_mv(&l, 1100) == 1100);
    // The fallback cap never raises a lower request either.
    bitair_limiter_init(&l, 2000, 0);
    l.sensor_fallback = true;
    CHECK(bitair_limiter_effective_mv(&l, 1225) == 1200);
    CHECK(bitair_limiter_effective_mv(&l, 1150) == 1150);
}

// Over the limit even at 400 MHz, again and again: the floor pauses count as
// trips and latch instead of restarting at full power forever.
static void test_limiter_floor_pause_latches(void)
{
    sim_t s;
    sim_init(&s, 2000, 450, 1300);
    sim_run(&s, 31 * S, true, 1.0f);
    for (int64_t end = s.t + 45 * 60 * S; s.t < end;) {
        sim_step(&s, true, bitair_limiter_wants_pause(&s.l) ? 0.1f : 2.3f, 10.0f);
    }
    CHECK(s.pauses == BITAIR_LIM_TRIP_LATCH_COUNT - 1);
    CHECK(s.latches == 1);
    CHECK(s.l.latched);
    CHECK(s.l.state == BITAIR_LIM_LATCHED);
    CHECK(s.l.last_event == BITAIR_LIM_EV_LATCH);
    CHECK(s.l.last_why == BITAIR_LIM_WHY_INPUT_CURRENT);
    CHECK(s.l.trips == BITAIR_LIM_TRIP_LATCH_COUNT);
    // Stays paused until cleared.
    sim_run(&s, 2 * 3600 * S, true, 0.1f);
    CHECK(bitair_limiter_wants_pause(&s.l));
    CHECK(s.latches == 1);
    CHECK(bitair_limiter_clear(&s.l, s.t));
    CHECK(!bitair_limiter_wants_pause(&s.l));

    // Floor pauses and hard trips share the latch count.
    sim_t s2;
    sim_init(&s2, 2000, 450, 1300);
    sim_run(&s2, 31 * S, true, 1.0f);
    sim_run(&s2, 60 * S, true, 2.3f);           // floor pause 1
    CHECK(s2.pauses == 1 && s2.latches == 0);
    sim_run(&s2, 11 * 60 * S, true, 1.0f);      // resumes
    CHECK(!bitair_limiter_wants_pause(&s2.l));
    sim_run(&s2, 31 * S, true, 1.0f);
    sim_run(&s2, 2500 * MS, true, 2.7f);        // hard trip 2
    CHECK(s2.trips == 1 && s2.latches == 0);
}

// Losing the readings must never raise a unit that a low limit already holds
// under the fallback point: the sustained cap stays.
static void test_limiter_fallback_keeps_cap(void)
{
    sim_t s;
    sim_init(&s, 1200, 600, 1200);
    for (int i = 0; i < 220; i++) sim_step(&s, true, plant_amps(&s, 1), 10.0f);
    float mhz = bitair_limiter_effective_mhz(&s.l, 600);
    uint16_t mv = bitair_limiter_effective_mv(&s.l, 1200);
    CHECK(mhz < BITAIR_LIM_FALLBACK_MHZ);
    // Well below the limit for 50 s: not long enough for a release.
    sim_run(&s, 50 * S, true, 0.9f);
    CHECK(s.releases == 0);
    sim_run(&s, 6 * S, false, 0.0f);
    CHECK(s.fallbacks == 1);
    CHECK(bitair_limiter_effective_mhz(&s.l, 600) <= mhz);
    CHECK(bitair_limiter_effective_mv(&s.l, 1200) <= mv);
    // Readings back: the time without readings doesn't count toward the
    // release, so the cap still holds right after the fallback ends.
    sim_run(&s, 40 * S, true, 0.9f);
    CHECK(s.sensor_ok == 1 && s.releases == 0);
    CHECK(bitair_limiter_effective_mhz(&s.l, 600) <= mhz);
    sim_run(&s, 55 * S, true, 0.9f);
    CHECK(s.releases == 1);
}

// A stop inside the sensor fallback: the 30 s of good readings start over.
static void test_limiter_fallback_stop_restarts_window(void)
{
    sim_t s;
    sim_init(&s, 2000, 675, 1225);
    sim_run(&s, 31 * S, true, 1.7f);
    sim_run(&s, 6 * S, false, 0.0f);
    CHECK(s.fallbacks == 1);
    sim_run(&s, 1 * S, true, 1.5f);
    s.running = false;
    sim_run(&s, 60 * S, false, 0.0f);
    s.running = true;
    sim_run(&s, 29 * S, true, 1.5f);
    CHECK(s.sensor_ok == 0);
    CHECK(bitair_limiter_effective_mhz(&s.l, 675) == BITAIR_LIM_FALLBACK_MHZ);
    CHECK(bitair_limiter_effective_mv(&s.l, 1225) == BITAIR_LIM_FALLBACK_MV);
    sim_run(&s, 2 * S, true, 1.5f);
    CHECK(s.sensor_ok == 1);
    CHECK(bitair_limiter_effective_mhz(&s.l, 675) == 675.0f);
}

// A setting off the 25 MHz grid: the last step lands on the 400 MHz floor
// before the limiter gives up and pauses.
static void test_limiter_floor_off_grid(void)
{
    sim_t s;
    sim_init(&s, 2000, 420, 1250);
    bitair_limiter_set_limits(&s.l, 2000, 16.0f);
    float lowest = 420.0f;
    for (int i = 0; i < 2 * 2400; i++) {
        float f = bitair_limiter_effective_mhz(&s.l, 420), v = bitair_limiter_effective_mv(&s.l, 1250);
        if (f < lowest) lowest = f;
        float core = bitair_predict_core_w(13.8f, 600, 1150, f, v);
        sim_step(&s, true, bitair_input_a_from_core(core, 15.0f), core + BITAIR_AXEOS_POWER_OFFSET_W);
    }
    CHECK(s.steps >= 1);
    CHECK(lowest == BITAIR_LIM_MIN_MHZ);
    CHECK(s.pauses == 0 && s.latches == 0);
    // Still over the limit at 400 MHz: pauses as before.
    sim_t s2;
    sim_init(&s2, 2000, 420, 1250);
    sim_run(&s2, 31 * S, true, 1.0f);
    sim_run(&s2, 30 * S, true, 2.3f);
    CHECK(s2.steps == 1 && s2.pauses == 1);
    CHECK(bitair_limiter_wants_pause(&s2.l));
}

// The reason names the limit that set the cap, whatever event came last.
static void test_limiter_cap_reason(void)
{
    sim_t s;
    sim_init(&s, 2000, 675, 1225);
    bitair_limiter_set_limits(&s.l, 2000, 21.0f);
    for (int i = 0; i < 400 && s.steps < 2; i++) sim_step(&s, true, 1.2f, 22.0f);
    CHECK(s.steps == 2);
    CHECK(strcmp(bitair_caps_reason(&s.l, NULL, 675), "core-power") == 0);
    // One release step, a cap is left: still the AxeOS power limit.
    for (int i = 0; i < 400 && s.releases < 1; i++) sim_step(&s, true, 1.2f, 19.5f);
    CHECK(s.releases == 1 && s.l.cap_mhz == 650.0f);
    CHECK(s.l.last_why == BITAIR_LIM_WHY_CORE_POWER);
    CHECK(strcmp(bitair_caps_reason(&s.l, NULL, 675), "core-power") == 0);
    // A trip and its release rewrite the last event, not the cap's cause.
    sim_run(&s, 3 * S, true, 2.7f);
    CHECK(s.trips == 1);
    CHECK(strcmp(bitair_caps_reason(&s.l, NULL, 675), "trip") == 0);
    for (int i = 0; i < 1300 && s.l.trip_active; i++) sim_step(&s, true, 1.2f, 20.5f);
    CHECK(!s.l.trip_active && s.l.cap_mhz == 650.0f);
    CHECK(strcmp(bitair_caps_reason(&s.l, NULL, 675), "core-power") == 0);
    // Sensor fallback: named while it sets the frequency, not when the cap is lower.
    for (int i = 0; i < 12; i++) sim_step(&s, false, 0.0f, 0.0f);
    CHECK(s.fallbacks == 1);
    CHECK(strcmp(bitair_caps_reason(&s.l, NULL, 675), "sensor") == 0);
    sim_t s2;
    sim_init(&s2, 1200, 600, 1200);
    for (int i = 0; i < 220; i++) sim_step(&s2, true, plant_amps(&s2, 1), 10.0f);
    sim_run(&s2, 6 * S, false, 0.0f);
    CHECK(s2.fallbacks == 1 && s2.l.cap_mhz < BITAIR_LIM_FALLBACK_MHZ);
    CHECK(strcmp(bitair_caps_reason(&s2.l, NULL, 600), "input-current") == 0);
}

// With a lower thermal cap in effect the first limiter step must lower what
// the chip runs, not only the cap above it.
static void test_limiter_steps_below_thermal_cap(void)
{
    sim_t s;
    sim_init(&s, 2000, 675, 1225);
    bitair_thermal_t th;
    bitair_thermal_init(&th);
    th.cap_mhz = 500.0f;
    s.th_cap = th.cap_mhz;
    sim_run(&s, 40 * S, true, 1.15f);
    CHECK(s.steps == 0);
    bitair_limiter_set_limits(&s.l, 1000, 28.0f);
    sim_run(&s, 5 * S, true, 1.15f);
    CHECK(s.steps == 1);
    CHECK(bitair_caps_effective_mhz(&s.l, &th, 675) == 475.0f);
    CHECK(bitair_caps_effective_mv(&s.l, &th, 675, 1225) <= bitair_curve_mv(500));
    // A thermal cap above the limiter's own cap changes nothing.
    s.th_cap = 600.0f;
    sim_run(&s, 8 * S, true, 1.15f);
    CHECK(s.steps == 2 && s.l.cap_mhz == 450.0f);
    // Already at the 400 MHz floor and still over the limit: pause.
    sim_t s2;
    sim_init(&s2, 2000, 675, 1225);
    s2.th_cap = BITAIR_LIM_MIN_MHZ;
    sim_run(&s2, 31 * S, true, 1.0f);
    sim_run(&s2, 10 * S, true, 2.3f);
    CHECK(s2.steps == 0 && s2.pauses == 1);
}

static void test_limit_settings(void)
{
    CHECK(bitair_input_limit_valid(2000, false));
    CHECK(bitair_input_limit_valid(1000, false));
    CHECK(!bitair_input_limit_valid(999, false));
    CHECK(!bitair_input_limit_valid(2100, false));
    CHECK(bitair_input_limit_valid(2100, true));
    CHECK(bitair_input_limit_valid(2250, true));
    CHECK(!bitair_input_limit_valid(2251, true));
    CHECK(!bitair_input_limit_valid(2500, true));
    bitair_limiter_t l;
    bitair_limiter_init(&l, 5000, 0);
    CHECK_NEAR(l.limit_a, 2.25f, 0.0001f);   // clamped to the hard ceiling
    bitair_limiter_set_limits(&l, 10, 0);
    CHECK_NEAR(l.limit_a, 1.0f, 0.0001f);
    CHECK_NEAR(l.trip_a, 2.5f, 0.0001f);
    CHECK(strcmp(bitair_lim_state_name(BITAIR_LIM_LIMITING), "limiting") == 0);
    CHECK(strcmp(bitair_lim_event_name(BITAIR_LIM_EV_TRIP), "trip") == 0);
    CHECK(strcmp(bitair_lim_why_name(BITAIR_LIM_WHY_INPUT_CURRENT), "input-current") == 0);
}

// ---------------------------------------------------------------------------
// Update policy
// ---------------------------------------------------------------------------
static void make_image(uint8_t *buf, size_t len, const char *project, const char *version, uint16_t chip)
{
    memset(buf, 0, len);
    buf[0] = 0xE9;
    buf[12] = (uint8_t)(chip & 0xff);
    buf[13] = (uint8_t)(chip >> 8);
    uint8_t *d = buf + 32;
    d[0] = 0x32; d[1] = 0x54; d[2] = 0xCD; d[3] = 0xAB;
    strncpy((char *)d + 16, version, 32);
    strncpy((char *)d + 48, project, 32);
}

// Shared with the web UI's versionLooksOurs() (update-checks.spec.ts): every
// line of the vectors file is ["version", true|false].
#ifndef VERSION_VECTORS
#define VERSION_VECTORS "main/http_server/axe-os/src/app/bitair/version-looks-ours.vectors.json"
#endif
static void test_version_vectors(void)
{
    FILE *fp = fopen(VERSION_VECTORS, "r");
    CHECK(fp != NULL);
    if (fp == NULL) return;
    char line[160];
    int n = 0;
    while (fgets(line, sizeof(line), fp)) {
        char *a = strchr(line, '"');
        if (a == NULL) continue;
        char *b = strchr(a + 1, '"');
        if (b == NULL) continue;
        *b = '\0';
        bool want = strstr(b + 1, "true") != NULL;
        CHECK(strstr(b + 1, "true") != NULL || strstr(b + 1, "false") != NULL);
        if (bitair_img_version_looks_ours(a + 1) != want) {
            printf("FAIL version vector \"%s\": expected %s\n", a + 1, want ? "true" : "false");
            failures++;
        }
        n++;
    }
    fclose(fp);
    CHECK(n > 10);
}

static void test_image_classify(void)
{
    uint8_t img[512];
    bitair_img_desc_t d;
    make_image(img, sizeof(img), "esp-miner", "v2.15.4-air.1", 9);
    CHECK(bitair_img_parse(img, sizeof(img), &d));
    CHECK(strcmp(d.project, "esp-miner") == 0 && strcmp(d.version, "v2.15.4-air.1") == 0);
    CHECK(bitair_img_classify(&d, true) == BITAIR_IMG_OURS);
    CHECK(bitair_img_classify(&d, false) == BITAIR_IMG_FOREIGN);     // upstream ESP-Miner
    make_image(img, sizeof(img), "esp-miner", "v2.15.4-1-ga6a2ab37-dirty", 9);
    CHECK(bitair_img_parse(img, sizeof(img), &d) && bitair_img_classify(&d, true) == BITAIR_IMG_OURS);
    make_image(img, sizeof(img), "bitair-miner", "0.0.38", 9);
    CHECK(bitair_img_parse(img, sizeof(img), &d) && bitair_img_classify(&d, false) == BITAIR_IMG_STOCK);
    CHECK(bitair_img_classify(&d, true) == BITAIR_IMG_STOCK);
    make_image(img, sizeof(img), "esp-miner", "0.0.38", 9);
    CHECK(bitair_img_parse(img, sizeof(img), &d) && bitair_img_classify(&d, true) == BITAIR_IMG_FOREIGN);
    make_image(img, sizeof(img), "other-fw", "v1.2.3", 9);
    CHECK(bitair_img_parse(img, sizeof(img), &d) && bitair_img_classify(&d, true) == BITAIR_IMG_FOREIGN);
    make_image(img, sizeof(img), "esp-miner", "v2.15.4", 0);          // ESP32 (not S3)
    CHECK(!bitair_img_parse(img, sizeof(img), &d) && bitair_img_classify(&d, true) == BITAIR_IMG_INVALID);
    make_image(img, sizeof(img), "esp-miner", "v2.15.4", 9);
    img[32] = 0;                                                     // no app description
    CHECK(!bitair_img_parse(img, sizeof(img), &d));
    make_image(img, sizeof(img), "esp-miner", "v2.15.4", 9);
    img[0] = 0;                                                      // not an image
    CHECK(!bitair_img_parse(img, sizeof(img), &d));
    CHECK(!bitair_img_parse(img, 40, &d));                           // too short
    CHECK(!bitair_img_parse(NULL, 400, &d));
    CHECK(bitair_img_version_looks_ours("v2.16.0"));
    CHECK(!bitair_img_version_looks_ours("v2.16"));
    CHECK(!bitair_img_version_looks_ours("2.16.0"));
    CHECK(!bitair_img_version_looks_ours("vx.1.2"));
    CHECK(!bitair_img_version_looks_ours(NULL));
    test_version_vectors();
}

static void test_marker_scan(void)
{
    const char *m = BITAIR_IMAGE_MARKER;
    size_t ml = strlen(m);
    uint8_t buf[300];
    memset(buf, 'E', sizeof(buf));        // repeated first letter stresses the fallback
    memcpy(buf + 150, m, ml);
    // Every split point across two chunks.
    for (size_t cut = 0; cut <= sizeof(buf); cut++) {
        bitair_marker_scan_t s;
        bitair_marker_init(&s);
        bitair_marker_feed(&s, buf, cut);
        bitair_marker_feed(&s, buf + cut, sizeof(buf) - cut);
        CHECK(s.found);
    }
    // Byte by byte.
    bitair_marker_scan_t s;
    bitair_marker_init(&s);
    for (size_t i = 0; i < sizeof(buf); i++) bitair_marker_feed(&s, buf + i, 1);
    CHECK(s.found);
    // Near misses
    uint8_t miss[300];
    memset(miss, 'E', sizeof(miss));
    memcpy(miss + 10, m, ml - 1);
    miss[99] = 'x';
    memcpy(miss + 100, m + 1, ml - 1);
    bitair_marker_init(&s);
    CHECK(!bitair_marker_feed(&s, miss, sizeof(miss)));
    // Overlapping prefix: "ESP-MINER-ESP-MINER-BITAIR..." still matches.
    char ov[128];
    snprintf(ov, sizeof(ov), "ESP-MINER-%s", m);
    bitair_marker_init(&s);
    CHECK(bitair_marker_feed(&s, (const uint8_t *)ov, strlen(ov)));
}

static void test_slot_policy(void)
{
    bitair_slot_in_t in = {.target_is_ota = true};
    CHECK(bitair_slot_policy(&in) == BITAIR_SLOT_OK);                 // ota_0 holds an old build of ours
    in.target_holds_stock = true;                                     // ota_1 = stock 0.0.38
    CHECK(bitair_slot_policy(&in) == BITAIR_SLOT_REFUSE_ONLY_STOCK); // factory not stock: only copy
    in.factory_holds_stock = true;
    CHECK(bitair_slot_policy(&in) == BITAIR_SLOT_NEEDS_ACK);
    in.ack_replace_stock = true;
    CHECK(bitair_slot_policy(&in) == BITAIR_SLOT_OK);
    in.factory_holds_stock = false;
    in.other_ota_holds_stock = true;
    CHECK(bitair_slot_policy(&in) == BITAIR_SLOT_OK);
    in.other_ota_holds_stock = false;
    CHECK(bitair_slot_policy(&in) == BITAIR_SLOT_REFUSE_ONLY_STOCK); // ack never overrides the last copy
    bitair_slot_in_t bad = {.target_is_ota = false};
    CHECK(bitair_slot_policy(&bad) == BITAIR_SLOT_REFUSE_TARGET);     // factory is never a target
    bitair_slot_in_t run = {.target_is_ota = true, .target_is_running = true};
    CHECK(bitair_slot_policy(&run) == BITAIR_SLOT_REFUSE_TARGET);
    CHECK(strcmp(bitair_slot_decision_name(BITAIR_SLOT_NEEDS_ACK), "replace-stock-ack-required") == 0);
}

static void test_stock_pick(void)
{
    // factory, ota_0, ota_1
    bitair_slot_info_t a[3] = {{.is_factory = true, .holds_stock = true}, {.is_running = true}, {.holds_stock = true}};
    CHECK(bitair_stock_pick(a, 3) == 2);                              // prefer the newer OTA copy
    a[2].holds_stock = false;
    CHECK(bitair_stock_pick(a, 3) == 0);                              // else factory
    a[0].holds_stock = false;
    CHECK(bitair_stock_pick(a, 3) == -1);
    bitair_slot_info_t b[3] = {{.is_factory = true}, {.holds_stock = true, .is_running = true}, {0}};
    CHECK(bitair_stock_pick(b, 3) == -1);                             // never the running slot
}

static void test_trial(void)
{
    bitair_trial_rec_t r = {.state = BITAIR_TRIAL_PENDING};
    strcpy(r.prev, "ota_0");
    strcpy(r.next, "ota_1");
    // Normal boots don't count; crashes do.
    CHECK(bitair_trial_on_boot(&r, "ota_1", false) == BITAIR_TRIAL_ACT_CONTINUE && r.crashes == 0);
    CHECK(bitair_trial_on_boot(&r, "ota_1", true) == BITAIR_TRIAL_ACT_CONTINUE && r.crashes == 1);
    CHECK(bitair_trial_on_boot(&r, "ota_1", true) == BITAIR_TRIAL_ACT_CONTINUE && r.crashes == 2);
    CHECK(bitair_trial_on_boot(&r, "ota_1", true) == BITAIR_TRIAL_ACT_ROLLBACK);
    CHECK(r.state == BITAIR_TRIAL_ROLLED_BACK && strcmp(r.reason, "crashes") == 0);
    CHECK(bitair_trial_on_boot(&r, "ota_0", false) == BITAIR_TRIAL_ACT_NONE);
    // The bootloader ran the old slot: nothing to roll back.
    bitair_trial_rec_t r2 = {.state = BITAIR_TRIAL_PENDING};
    strcpy(r2.prev, "ota_0");
    strcpy(r2.next, "ota_1");
    CHECK(bitair_trial_on_boot(&r2, "ota_0", false) == BITAIR_TRIAL_ACT_SAVE && r2.state == BITAIR_TRIAL_NOT_BOOTED);
    CHECK(bitair_trial_on_boot(NULL, "ota_0", false) == BITAIR_TRIAL_ACT_NONE);
    // It ran and crashed, and the early guard went back (findings OTA-1).
    bitair_trial_rec_t r3 = {.state = BITAIR_TRIAL_PENDING, .crashes = 2};
    strcpy(r3.prev, "ota_0");
    strcpy(r3.next, "ota_1");
    CHECK(bitair_trial_on_boot(&r3, "ota_0", false) == BITAIR_TRIAL_ACT_SAVE && r3.state == BITAIR_TRIAL_ROLLED_BACK);
    CHECK(strcmp(r3.reason, "crashes") == 0);

    // Healthy for 10 min -> commit.
    bitair_trial_rt_t rt = {0};
    int64_t t = 0;
    for (; t < 60 * S; t += S) CHECK(bitair_trial_tick(&rt, false, t) == BITAIR_TRIAL_TICK_WAIT);
    bitair_trial_tick_t res = BITAIR_TRIAL_TICK_WAIT;
    for (; t < 12 * 60 * S && res == BITAIR_TRIAL_TICK_WAIT; t += S) res = bitair_trial_tick(&rt, true, t);
    CHECK(res == BITAIR_TRIAL_TICK_COMMIT);
    CHECK(t >= 11 * 60 * S && t <= 11 * 60 * S + 2 * S);
    // A dropout restarts the 10 min hold.
    bitair_trial_rt_t rt2 = {0};
    res = BITAIR_TRIAL_TICK_WAIT;
    for (t = 0; t < 9 * 60 * S; t += S) res = bitair_trial_tick(&rt2, true, t);
    CHECK(res == BITAIR_TRIAL_TICK_WAIT);
    bitair_trial_tick(&rt2, false, t);
    t += S;
    for (; t < 18 * 60 * S; t += S) res = bitair_trial_tick(&rt2, true, t);
    CHECK(res == BITAIR_TRIAL_TICK_WAIT);
    // Never healthy -> roll back at the 30 min deadline.
    bitair_trial_rt_t rt3 = {0};
    res = BITAIR_TRIAL_TICK_WAIT;
    for (t = 0; res == BITAIR_TRIAL_TICK_WAIT && t < 40 * 60 * S; t += S) res = bitair_trial_tick(&rt3, false, t);
    CHECK(res == BITAIR_TRIAL_TICK_ROLLBACK);
    CHECK(t >= 30 * 60 * S && t <= 30 * 60 * S + 2 * S);
    // Healthy stretch running across the deadline may still finish.
    bitair_trial_rt_t rt4 = {0};
    res = BITAIR_TRIAL_TICK_WAIT;
    for (t = 0; t < 25 * 60 * S; t += S) bitair_trial_tick(&rt4, false, t);
    for (; res == BITAIR_TRIAL_TICK_WAIT && t < 40 * 60 * S; t += S) res = bitair_trial_tick(&rt4, true, t);
    CHECK(res == BITAIR_TRIAL_TICK_COMMIT);
    CHECK(strcmp(bitair_trial_state_name(BITAIR_TRIAL_PENDING), "trial") == 0);
}

static void test_repo(void)
{
    CHECK(bitair_repo_valid("vortexopenclaw/axeair"));
    CHECK(bitair_repo_valid("Some-Owner/repo.name_2"));
    CHECK(!bitair_repo_valid("ownerwithoutrepo"));
    CHECK(!bitair_repo_valid("/axeair"));
    CHECK(!bitair_repo_valid("owner/"));
    CHECK(!bitair_repo_valid("a/b/c"));
    CHECK(!bitair_repo_valid("owner/../x"));
    CHECK(!bitair_repo_valid("owner/.."));
    CHECK(!bitair_repo_valid("-owner/x"));
    CHECK(!bitair_repo_valid("own er/x"));
    CHECK(!bitair_repo_valid("owner/x?y"));
    CHECK(!bitair_repo_valid("https://github.com/o/r"));
    CHECK(!bitair_repo_valid(NULL));
}

// ---------------------------------------------------------------------------
// Review fixes: over-range readings trip, setting range, stale samples,
// early-boot guard, boot target policy
// ---------------------------------------------------------------------------
static void test_over_range_trips(void)
{
    bitair_input_est_t e;
    // 1.9 V read back: invalid as an estimate, but flagged over range.
    CHECK(!bitair_input_estimate(1.9f, 14.0f, 5.0f, 15.0f, true, true, &e));
    CHECK(e.over_range);
    CHECK(!bitair_input_estimate(1.15f, 60.0f, 5.0f, 15.0f, true, true, &e) && e.over_range);
    // I2C failing or NaN: a sensor fault, not over range.
    CHECK(!bitair_input_estimate(1.9f, 14.0f, 5.0f, 15.0f, false, true, &e) && !e.over_range);
    CHECK(!bitair_input_estimate(NAN, 14.0f, 5.0f, 15.0f, true, true, &e) && !e.over_range);
    CHECK(bitair_input_estimate(1.15f, 12.0f, 5.0f, 15.0f, true, true, &e) && !e.over_range);

    // The audit's scenario: 600 MHz at 1.9 V for an hour. It used to cycle
    // through sensor fallback with no trip at all. Now: trip, then latch.
    sim_t s;
    sim_init(&s, 2000, 600, 1900);
    int64_t end = s.t + 3600 * S;
    while (s.t < end) {
        float v = bitair_limiter_effective_mv(&s.l, s.req_mv) / 1000.0f;
        bool paused = bitair_limiter_wants_pause(&s.l);
        float core = paused ? 0.0f : bitair_predict_core_w(13.8f, 600, 1150, bitair_limiter_effective_mhz(&s.l, 600), v * 1000.0f);
        bitair_input_estimate(paused ? 0.0f : v, paused || v <= 0.0f ? 0.0f : core / v, 5.0f, 15.0f, true, !paused, &e);
        bitair_lim_in_t in = {
            .now_us = s.t, .running = s.running && !paused, .req_mhz = s.req_mhz, .req_mv = s.req_mv,
            .est_valid = e.valid, .est_over_range = e.over_range, .input_a = e.input_a, .core_power_w = core,
        };
        bitair_lim_event_t ev = bitair_limiter_update(&s.l, &in);
        if (ev == BITAIR_LIM_EV_TRIP) s.trips++;
        if (ev == BITAIR_LIM_EV_LATCH) s.latches++;
        if (ev == BITAIR_LIM_EV_SENSOR_FALLBACK) s.fallbacks++;
        s.t += BITAIR_LIM_SAMPLE_US;
    }
    CHECK(s.trips >= 1);
    CHECK(s.latches == 1 && s.l.latched);
    CHECK(s.fallbacks == 0);
    // While tripped the voltage is capped at the recovery point's 1175 mV.
    CHECK(bitair_limiter_effective_mv(&s.l, 1900) == BITAIR_LIM_TRIP_MV);
}

static void test_setting_range_and_clamp(void)
{
    CHECK(bitair_core_setting_valid(600, 1200));
    CHECK(bitair_core_setting_valid(400, 1000));
    CHECK(bitair_core_setting_valid(800, 1400));
    CHECK(!bitair_core_setting_valid(6000, 1200));   // typo
    CHECK(!bitair_core_setting_valid(1200, 1200));
    CHECK(!bitair_core_setting_valid(399, 1200));
    CHECK(!bitair_core_setting_valid(600, 1900));
    CHECK(!bitair_core_setting_valid(600, 950));      // below the regulator minimum
    CHECK(!bitair_core_setting_valid(600, 1401));
    // Stored values from before the range check are clamped by the caps.
    bitair_limiter_t l;
    bitair_thermal_t t;
    bitair_limiter_init(&l, 2000, 0.0f);
    bitair_thermal_init(&t);
    CHECK(bitair_caps_effective_mv(&l, &t, 600, 1900) == BITAIR_CORE_MV_MAX);
    CHECK(bitair_caps_effective_mhz(&l, &t, 1200) == (float)BITAIR_FREQ_MAX_MHZ);
    CHECK(bitair_caps_effective_mv(&l, &t, 600, 1200) == 1200);
    CHECK(bitair_caps_effective_mhz(&l, &t, 600) == 600.0f);
    // At the highest allowed point the model stays inside the estimator range.
    float core = bitair_predict_core_w(13.8f, 600, 1150, BITAIR_FREQ_MAX_MHZ, BITAIR_CORE_MV_MAX);
    bitair_input_est_t e;
    CHECK(bitair_input_estimate(BITAIR_CORE_MV_MAX / 1000.0f, core / (BITAIR_CORE_MV_MAX / 1000.0f), 5.0f, 15.0f, true, true, &e));
    CHECK(e.input_a > BITAIR_INPUT_LIMIT_MAX_MA / 1000.0f);   // a valid reading, so the limiter steps it down
}

static void test_stale_samples(void)
{
    bitair_sample_age_t a = {0};
    CHECK(bitair_sample_fresh(&a, 0, 0, BITAIR_SAMPLE_MAX_AGE_US));             // first sample
    CHECK(bitair_sample_fresh(&a, 0, 1000 * MS, BITAIR_SAMPLE_MAX_AGE_US));     // 1 s without a refresh: ok
    CHECK(!bitair_sample_fresh(&a, 0, 1600 * MS, BITAIR_SAMPLE_MAX_AGE_US));    // 1.6 s: stale
    CHECK(bitair_sample_fresh(&a, 1, 1700 * MS, BITAIR_SAMPLE_MAX_AGE_US));     // refreshed
    CHECK(bitair_sample_fresh(&a, 1, 3200 * MS, BITAIR_SAMPLE_MAX_AGE_US));
    CHECK(!bitair_sample_fresh(&a, 1, 3300 * MS, BITAIR_SAMPLE_MAX_AGE_US));
    CHECK(bitair_sample_fresh(&a, 5, 9000 * MS, BITAIR_SAMPLE_MAX_AGE_US));     // any change counts

    // The audit's ramp scenario: a blocking 9.6 s ramp froze the readings at
    // the pre-ramp value, so the limiter saw a valid 1.4 A the whole time.
    // Frozen readings now count as invalid: the limiter falls back after 5 s
    // instead of trusting them.
    sim_t s;
    sim_init(&s, 2000, 600, 1300);
    sim_run(&s, 31 * S, true, 1.4f);
    bitair_sample_age_t age = {0};
    uint32_t seq = 7;
    int fallbacks = 0;
    for (int i = 0; i < 20; i++) {          // 10 s with the PM loop blocked
        bool fresh = bitair_sample_fresh(&age, seq, s.t, BITAIR_SAMPLE_MAX_AGE_US);
        if (sim_step(&s, fresh, 1.4f, 10.0f) == BITAIR_LIM_EV_SENSOR_FALLBACK) fallbacks++;
    }
    CHECK(fallbacks == 1);
    CHECK(bitair_limiter_effective_mhz(&s.l, 1200) == BITAIR_LIM_FALLBACK_MHZ);
}

static void test_early_guard(void)
{
    bitair_early_rec_t r;
    memset(&r, 0xA5, sizeof(r));                         // random RTC memory after a power cut
    CHECK(!bitair_early_armed(&r));
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_NONE);
    CHECK(r.magic == 0);
    // Upload from ota_1 to ota_0 arms it.
    bitair_early_arm(&r, "ota_1", "ota_0");
    CHECK(bitair_early_armed(&r));
    // First boot after the upload (a software restart): not a crash.
    CHECK(bitair_early_on_boot(&r, "ota_0", false) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 0);
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 1);
    CHECK(bitair_early_on_boot(&r, "ota_0", false) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 1);  // user restart
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_CONTINUE && r.boots == 2);
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_ROLLBACK);
    CHECK(!bitair_early_armed(&r));
    // The previous slot boots next: it sees the rollback once, nothing armed any more.
    CHECK(bitair_early_rolled_back(&r, "ota_1") && !bitair_early_rolled_back(&r, "ota_0") && !bitair_early_rolled_back(&r, NULL));
    CHECK(bitair_early_on_boot(&r, "ota_1", true) == BITAIR_EARLY_ACT_NONE);
    CHECK(!bitair_early_rolled_back(&r, "ota_1") && !bitair_early_rolled_back(NULL, "ota_1"));
    // Bootloader ran another slot: disarm.
    bitair_early_arm(&r, "ota_1", "ota_0");
    CHECK(bitair_early_on_boot(&r, "ota_1", false) == BITAIR_EARLY_ACT_DISARM && !bitair_early_armed(&r));
    // A corrupted record (bit flip) is ignored.
    bitair_early_arm(&r, "ota_1", "ota_0");
    r.boots ^= 4;
    CHECK(!bitair_early_armed(&r));
    CHECK(bitair_early_on_boot(&r, "ota_0", true) == BITAIR_EARLY_ACT_NONE);
    // Unterminated labels are refused.
    bitair_early_arm(&r, "ota_1", "ota_0");
    memset(r.next, 'x', sizeof(r.next));
    r.check = bitair_early_check(&r);
    CHECK(!bitair_early_armed(&r));
    // Disarm after a commit.
    bitair_early_arm(&r, "ota_1", "ota_0");
    bitair_early_disarm(&r);
    CHECK(!bitair_early_armed(&r));
    CHECK(bitair_early_on_boot(NULL, "ota_0", true) == BITAIR_EARLY_ACT_NONE);
}

static void test_boot_target(void)
{
    CHECK(bitair_boot_target_allowed(BITAIR_IMG_OURS, true, false));
    CHECK(bitair_boot_target_allowed(BITAIR_IMG_STOCK, true, false));
    CHECK(!bitair_boot_target_allowed(BITAIR_IMG_FOREIGN, true, false));   // upstream ESP-Miner
    CHECK(!bitair_boot_target_allowed(BITAIR_IMG_OURS, false, false));     // does not verify
    CHECK(!bitair_boot_target_allowed(BITAIR_IMG_INVALID, false, false));  // erased first sector
    CHECK(bitair_boot_target_allowed(BITAIR_IMG_FOREIGN, false, true));    // the running slot: a no-op
}


// ---------------------------------------------------------------------------
// Install from a GitHub release on the device
// ---------------------------------------------------------------------------
static void test_release_tag(void)
{
    CHECK(bitair_release_tag_valid("v2.15.4-air.3"));
    CHECK(bitair_release_tag_valid("v10.0.12-air.123"));
    CHECK(bitair_release_tag_valid("v99999.99999.99999-air.99999"));
    CHECK(!bitair_release_tag_valid("v123456.0.0-air.1"));        // over 5 digits
    CHECK(!bitair_release_tag_valid("2.15.4-air.3"));
    CHECK(!bitair_release_tag_valid("V2.15.4-air.3"));
    CHECK(!bitair_release_tag_valid("v2.15.4"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air."));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3-1-gdeadbee"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3-dirty"));
    CHECK(!bitair_release_tag_valid("v2.15-air.3"));
    CHECK(!bitair_release_tag_valid("v2..4-air.3"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3/../x"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3/"));
    CHECK(!bitair_release_tag_valid("../v2.15.4-air.3"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3?x=1"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3#"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3 "));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.3\n"));
    CHECK(!bitair_release_tag_valid("v2.15.4-air.%33"));
    CHECK(!bitair_release_tag_valid("v2.15.4-beta.3"));
    CHECK(!bitair_release_tag_valid("v-2.15.4-air.3"));
    CHECK(!bitair_release_tag_valid(""));
    CHECK(!bitair_release_tag_valid(NULL));
}

static void test_release_url(void)
{
    char u[256];
    CHECK(bitair_release_asset_url(u, sizeof(u), "vortexopenclaw/axeair", "v2.15.4-air.3", BITAIR_DL_ASSET_BIN));
    CHECK(strcmp(u, "https://github.com/vortexopenclaw/axeair/releases/download/v2.15.4-air.3/esp-miner.bin") == 0);
    CHECK(bitair_dl_url_allowed(u));
    CHECK(bitair_release_asset_url(u, sizeof(u), "Some-Owner/repo.name_2", "v1.0.0-air.1", BITAIR_DL_ASSET_SUMS));
    CHECK(strcmp(u, "https://github.com/Some-Owner/repo.name_2/releases/download/v1.0.0-air.1/SHA256SUMS") == 0);
    // Anything not validated never becomes a URL.
    CHECK(!bitair_release_asset_url(u, sizeof(u), "owner/../x", "v2.15.4-air.3", BITAIR_DL_ASSET_BIN) && u[0] == '\0');
    CHECK(!bitair_release_asset_url(u, sizeof(u), "evil.example/x", "v2.15.4-air.3", BITAIR_DL_ASSET_BIN));
    CHECK(!bitair_release_asset_url(u, sizeof(u), "a/b/c", "v2.15.4-air.3", BITAIR_DL_ASSET_BIN));
    CHECK(!bitair_release_asset_url(u, sizeof(u), "o/r", "v2.15.4-air.3/../../x", BITAIR_DL_ASSET_BIN));
    CHECK(!bitair_release_asset_url(u, sizeof(u), "o/r", "main", BITAIR_DL_ASSET_BIN));
    CHECK(!bitair_release_asset_url(u, sizeof(u), "o/r", "v2.15.4-air.3", "www.bin"));
    CHECK(!bitair_release_asset_url(u, sizeof(u), "o/r", "v2.15.4-air.3", "../esp-miner.bin"));
    CHECK(!bitair_release_asset_url(u, sizeof(u), "o/r", "v2.15.4-air.3", NULL));
    CHECK(!bitair_release_asset_url(u, sizeof(u), NULL, "v2.15.4-air.3", BITAIR_DL_ASSET_BIN));
    // Truncation is a failure, not a shorter URL.
    char small[40];
    CHECK(!bitair_release_asset_url(small, sizeof(small), "vortexopenclaw/axeair", "v2.15.4-air.3", BITAIR_DL_ASSET_BIN));
    CHECK(small[0] == '\0');
    CHECK(!bitair_release_asset_url(NULL, 10, "o/r", "v2.15.4-air.3", BITAIR_DL_ASSET_BIN));
}

static void test_dl_hosts(void)
{
    CHECK(bitair_dl_url_allowed("https://github.com/o/r/releases/download/v1.0.0-air.1/esp-miner.bin"));
    CHECK(bitair_dl_url_allowed("https://api.github.com/repos/o/r/releases/assets/1"));
    CHECK(bitair_dl_url_allowed("https://objects.githubusercontent.com/github-production-release-asset-2e65be/1?X-Amz=1&b=2"));
    CHECK(bitair_dl_url_allowed("https://release-assets.githubusercontent.com/github-production-release-asset/1/abc?sp=r&sv=2018-11-09&sig=a%2Bb%3D"));
    CHECK(bitair_dl_url_allowed("https://GitHub.com/o/r"));
    CHECK(bitair_dl_url_allowed("https://github.com"));
    CHECK(bitair_dl_url_allowed("https://github.com?x"));
    CHECK(!bitair_dl_url_allowed("http://github.com/o/r"));                     // no TLS
    CHECK(!bitair_dl_url_allowed("HTTPS://github.com/o/r"));
    CHECK(!bitair_dl_url_allowed("ftp://github.com/o/r"));
    CHECK(!bitair_dl_url_allowed("//github.com/o/r"));                         // scheme-relative
    CHECK(!bitair_dl_url_allowed("/o/r/releases"));                            // relative
    CHECK(!bitair_dl_url_allowed("https://evil.example/o/r"));
    CHECK(!bitair_dl_url_allowed("https://github.com.evil.example/o/r"));
    CHECK(!bitair_dl_url_allowed("https://evilgithub.com/o/r"));
    CHECK(!bitair_dl_url_allowed("https://x.github.com/o/r"));                 // other subdomain
    CHECK(!bitair_dl_url_allowed("https://raw.githubusercontent.com/o/r/main/x"));
    CHECK(!bitair_dl_url_allowed("https://githubusercontent.com/x"));
    CHECK(!bitair_dl_url_allowed("https://github.com./o/r"));
    CHECK(!bitair_dl_url_allowed("https://github.com:443/o/r"));               // no port
    CHECK(!bitair_dl_url_allowed("https://github.com:8443/o/r"));
    // User info (built at run time, so the privacy check doesn't read it as an address)
    char ui[96];
    snprintf(ui, sizeof(ui), "https://user%cgithub.com/o/r", '@');
    CHECK(!bitair_dl_url_allowed(ui));
    snprintf(ui, sizeof(ui), "https://github.com%cevil.example/o/r", '@');
    CHECK(!bitair_dl_url_allowed(ui));
    CHECK(!bitair_dl_url_allowed("https://evil.example\\@github.com/o/r"));
    CHECK(!bitair_dl_url_allowed("https://evil.example#@github.com/o/r"));
    CHECK(!bitair_dl_url_allowed("https://evil.example?@github.com/o/r"));
    CHECK(!bitair_dl_url_allowed("https:///o/r"));
    CHECK(!bitair_dl_url_allowed("https://"));
    CHECK(!bitair_dl_url_allowed("https://github.com/o r"));
    CHECK(!bitair_dl_url_allowed("https://github.com/o\r\nX-Evil: 1"));
    CHECK(!bitair_dl_url_allowed("https://git\thub.com/"));
    CHECK(!bitair_dl_url_allowed("https://github.com/\x7f"));
    CHECK(!bitair_dl_url_allowed("https://github.com/\xc3\xa9"));
    CHECK(!bitair_dl_url_allowed(""));
    CHECK(!bitair_dl_url_allowed(NULL));
    // Length cap
    static char lng[BITAIR_DL_URL_MAX + 8];
    strcpy(lng, "https://github.com/");
    size_t n = strlen(lng);
    memset(lng + n, 'a', BITAIR_DL_URL_MAX - 1 - n);
    lng[BITAIR_DL_URL_MAX - 1] = '\0';
    CHECK(bitair_dl_url_allowed(lng));                                          // 2047 chars
    lng[BITAIR_DL_URL_MAX - 1] = 'a';
    lng[BITAIR_DL_URL_MAX] = '\0';
    CHECK(!bitair_dl_url_allowed(lng));                                         // 2048 chars
}

static void test_sha256sums(void)
{
    const char *h1 = "38f27675aff6a1e577f259b50da98908efc44c90826781d3923c8e67319772c1";
    char text[512];
    uint8_t got[32];
    snprintf(text, sizeof(text), "%s  esp-miner.bin\n%s  otadata-select-ota0.bin\n", h1,
             "4187e23640ddb4d9e00a91376d2df4aec3b0316e51b2f8f784bd43df49ce8ba9");
    CHECK(bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    CHECK(got[0] == 0x38 && got[1] == 0xf2 && got[31] == 0xc1);
    CHECK(bitair_sha256sums_lookup(text, strlen(text), "otadata-select-ota0.bin", got) && got[0] == 0x41);
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "www.bin", got));
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "esp-miner", got));       // prefix only
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "", got));
    CHECK(!bitair_sha256sums_lookup(NULL, 10, "esp-miner.bin", got));
    // Binary mode marker, CRLF, upper case hex, no trailing newline
    snprintf(text, sizeof(text), "%s *esp-miner.bin\r\n", "38F27675AFF6A1E577F259B50DA98908EFC44C90826781D3923C8E67319772C1");
    CHECK(bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got) && got[31] == 0xc1);
    snprintf(text, sizeof(text), "%s  esp-miner.bin", h1);
    CHECK(bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    // Only the first len bytes count.
    CHECK(!bitair_sha256sums_lookup(text, 60, "esp-miner.bin", got));
    // Two entries for the same name: refused, even if equal.
    snprintf(text, sizeof(text), "%s  esp-miner.bin\n%s  esp-miner.bin\n", h1, h1);
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    // Malformed hash on the matching line
    snprintf(text, sizeof(text), "%.63sg  esp-miner.bin\n", h1);
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    // Short hash, path prefix, single space, trailing space: no match.
    snprintf(text, sizeof(text), "%.62s  esp-miner.bin\n", h1);
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    snprintf(text, sizeof(text), "%s  dir/esp-miner.bin\n", h1);
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    snprintf(text, sizeof(text), "%s esp-miner.bin\n", h1);
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    snprintf(text, sizeof(text), "%s  esp-miner.bin \n", h1);
    CHECK(!bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
    // Garbage around a good line is ignored.
    snprintf(text, sizeof(text), "junk\n\n# comment\n%s  esp-miner.bin\nmore junk", h1);
    CHECK(bitair_sha256sums_lookup(text, strlen(text), "esp-miner.bin", got));
}

static void test_dl_state_machine(void)
{
    bitair_dl_t d;
    memset(&d, 0, sizeof(d));
    char why[96];
    CHECK(!bitair_dl_busy(&d));
    CHECK(strcmp(bitair_dl_state_name(d.state), "idle") == 0);
    CHECK(bitair_dl_percent(&d) == -1);
    // Nothing runs yet: no transitions, no failure, no responses.
    CHECK(!bitair_dl_advance(&d, BITAIR_DL_SUMS));
    CHECK(!bitair_dl_fail(&d, "x") && d.state == BITAIR_DL_IDLE);
    CHECK(bitair_dl_on_response(&d, 200, NULL, 100, 1, 1000, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    // Bad tags and other updates are refused.
    CHECK(bitair_dl_start(&d, "v2.15.4-air.3/x", false) == BITAIR_DL_START_BAD_TAG && d.state == BITAIR_DL_IDLE);
    CHECK(bitair_dl_start(&d, "v2.15.4-air.3", true) == BITAIR_DL_START_BUSY && d.state == BITAIR_DL_IDLE);
    CHECK(bitair_dl_start(NULL, "v2.15.4-air.3", false) == BITAIR_DL_START_BUSY);
    CHECK(bitair_dl_start(&d, "v2.15.4-air.3", false) == BITAIR_DL_START_OK);
    CHECK(bitair_dl_busy(&d) && d.state == BITAIR_DL_STARTING && strcmp(d.tag, "v2.15.4-air.3") == 0);
    // A second start while busy is refused and changes nothing.
    CHECK(bitair_dl_start(&d, "v2.15.4-air.4", false) == BITAIR_DL_START_BUSY && strcmp(d.tag, "v2.15.4-air.3") == 0);
    // Only one step forward at a time.
    CHECK(!bitair_dl_advance(&d, BITAIR_DL_IMAGE));
    CHECK(!bitair_dl_advance(&d, BITAIR_DL_REBOOTING));
    CHECK(!bitair_dl_advance(&d, BITAIR_DL_FAILED));
    CHECK(!bitair_dl_advance(&d, BITAIR_DL_STARTING));
    CHECK(d.state == BITAIR_DL_STARTING);
    // No response handling before an asset is being fetched.
    CHECK(bitair_dl_on_response(&d, 200, NULL, 100, 1, 1000, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_advance(&d, BITAIR_DL_SUMS) && d.total == -1 && d.hops == 0);
    CHECK(strcmp(bitair_dl_state_name(d.state), "checksums") == 0);

    // Redirect chain: github.com -> release-assets
    CHECK(bitair_dl_on_response(&d, 302, "https://release-assets.githubusercontent.com/a?b=c", -1,
                                BITAIR_DL_SUMS_MIN, BITAIR_DL_SUMS_MAX, why, sizeof(why)) == BITAIR_DL_HOP_FOLLOW);
    CHECK(d.hops == 1);
    // Redirect to anything else fails, and so does one without a location.
    bitair_dl_t e = d;
    CHECK(bitair_dl_on_response(&e, 302, "https://evil.example/x", -1, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(strstr(why, "not GitHub") != NULL);
    CHECK(bitair_dl_on_response(&e, 301, NULL, -1, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_on_response(&e, 307, "http://github.com/x", -1, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_on_response(&e, 308, "/relative", -1, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    // Status codes that aren't 200 or a redirect fail.
    CHECK(bitair_dl_on_response(&e, 404, NULL, 9, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL && strstr(why, "Not found"));
    CHECK(bitair_dl_on_response(&e, 403, NULL, 9, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL && strstr(why, "403"));
    CHECK(bitair_dl_on_response(&e, 304, "https://github.com/x", 9, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_on_response(&e, 206, NULL, 9, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_on_response(&e, 0, NULL, 9, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    // Hop limit
    e = d;
    for (int i = 1; i < BITAIR_DL_MAX_HOPS; i++) {
        CHECK(bitair_dl_on_response(&e, 302, "https://github.com/x", -1, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FOLLOW);
    }
    CHECK(e.hops == BITAIR_DL_MAX_HOPS);
    CHECK(bitair_dl_on_response(&e, 302, "https://github.com/x", -1, 1, 10, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(strstr(why, "redirects") != NULL);
    // Size limits on the body: unknown, too small, too large.
    e = d;
    CHECK(bitair_dl_on_response(&e, 200, NULL, -1, BITAIR_DL_SUMS_MIN, BITAIR_DL_SUMS_MAX, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_on_response(&e, 200, NULL, BITAIR_DL_SUMS_MIN - 1, BITAIR_DL_SUMS_MIN, BITAIR_DL_SUMS_MAX, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_on_response(&e, 200, NULL, BITAIR_DL_SUMS_MAX + 1, BITAIR_DL_SUMS_MIN, BITAIR_DL_SUMS_MAX, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    CHECK(bitair_dl_on_response(&e, 200, NULL, 5000000000LL, 1, 0x400000, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);
    // Body
    CHECK(bitair_dl_on_response(&d, 200, NULL, 361, BITAIR_DL_SUMS_MIN, BITAIR_DL_SUMS_MAX, why, sizeof(why)) == BITAIR_DL_HOP_BODY);
    CHECK(d.total == 361 && d.received == 0 && bitair_dl_percent(&d) == 0);
    CHECK(bitair_dl_on_data(&d, 300) && bitair_dl_percent(&d) == 83);
    CHECK(bitair_dl_on_data(&d, 61) && bitair_dl_percent(&d) == 100);
    e = d;
    CHECK(!bitair_dl_on_data(&e, 1));                     // more than announced
    CHECK(!bitair_dl_on_data(&e, -1));

    // Image: counters reset, own hop budget
    CHECK(bitair_dl_advance(&d, BITAIR_DL_IMAGE) && d.total == -1 && d.received == 0 && d.hops == 0);
    CHECK(strcmp(bitair_dl_state_name(d.state), "downloading") == 0);
    CHECK(!bitair_dl_on_data(&d, 1));                     // no size yet
    CHECK(bitair_dl_on_response(&d, 302, "https://release-assets.githubusercontent.com/x?y", -1, 512, 0x400000, why, sizeof(why)) == BITAIR_DL_HOP_FOLLOW);
    CHECK(bitair_dl_on_response(&d, 200, NULL, 2000000, 512, 0x400000, why, sizeof(why)) == BITAIR_DL_HOP_BODY);
    CHECK(bitair_dl_on_data(&d, 1000000) && bitair_dl_percent(&d) == 50);
    CHECK(bitair_dl_advance(&d, BITAIR_DL_VERIFYING));
    CHECK(bitair_dl_on_response(&d, 200, NULL, 10, 1, 100, why, sizeof(why)) == BITAIR_DL_HOP_FAIL);   // not fetching now
    CHECK(bitair_dl_start(&d, "v2.15.4-air.3", false) == BITAIR_DL_START_BUSY);
    CHECK(bitair_dl_advance(&d, BITAIR_DL_REBOOTING) && bitair_dl_busy(&d));
    CHECK(!bitair_dl_advance(&d, BITAIR_DL_FAILED));      // the end of the line
    CHECK(strcmp(bitair_dl_state_name(d.state), "rebooting") == 0);

    // Failure from any busy state, then a fresh start clears the error.
    for (int st = BITAIR_DL_STARTING; st <= BITAIR_DL_REBOOTING; st++) {
        bitair_dl_t f = d;
        f.state = (uint8_t)st;
        CHECK(bitair_dl_fail(&f, "SHA-256 does not match the release checksum"));
        CHECK(f.state == BITAIR_DL_FAILED && !bitair_dl_busy(&f) && strstr(f.error, "SHA-256") != NULL);
        CHECK(!bitair_dl_fail(&f, "again"));          // already failed: keeps the first reason
        CHECK(strstr(f.error, "SHA-256") != NULL);
        CHECK(!bitair_dl_advance(&f, BITAIR_DL_REBOOTING));
        CHECK(bitair_dl_start(&f, "v2.15.4-air.4", false) == BITAIR_DL_START_OK);
        CHECK(f.error[0] == '\0' && f.state == BITAIR_DL_STARTING && strcmp(f.tag, "v2.15.4-air.4") == 0);
    }
    // Long messages are cut, not overflowed.
    bitair_dl_t g;
    memset(&g, 0, sizeof(g));
    CHECK(bitair_dl_start(&g, "v1.0.0-air.1", false) == BITAIR_DL_START_OK);
    char lng[300];
    memset(lng, 'x', sizeof(lng) - 1);
    lng[sizeof(lng) - 1] = '\0';
    CHECK(bitair_dl_fail(&g, lng) && strlen(g.error) == sizeof(g.error) - 1);
    CHECK(strcmp(bitair_dl_state_name(BITAIR_DL_FAILED), "failed") == 0);
    CHECK(strcmp(bitair_dl_state_name(200), "idle") == 0);
}

int main(void)
{
    test_estimator();
    test_preset_currents();
    test_limiter_startup_and_ok();
    test_limiter_sustained();
    test_limiter_manual_over_limit();
    test_limiter_core_power();
    test_limiter_with_thermal();
    test_limiter_hard_trip();
    test_limiter_trip_latch();
    test_limiter_sensor_failure();
    test_limiter_floor_pause();
    test_limiter_floor_pause_latches();
    test_limiter_trip_escalation_settles();
    test_limiter_trip_voltage();
    test_limiter_fallback_window_trips();
    test_limiter_clear_keeps_count();
    test_limiter_rapid_restart_no_regrace();
    test_limiter_fallback_keeps_cap();
    test_limiter_fallback_stop_restarts_window();
    test_limiter_floor_off_grid();
    test_limiter_cap_reason();
    test_limiter_steps_below_thermal_cap();
    test_limit_settings();
    test_image_classify();
    test_marker_scan();
    test_slot_policy();
    test_stock_pick();
    test_trial();
    test_repo();
    test_over_range_trips();
    test_setting_range_and_clamp();
    test_stale_samples();
    test_early_guard();
    test_boot_target();
    test_release_tag();
    test_release_url();
    test_dl_hosts();
    test_sha256sums();
    test_dl_state_machine();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
