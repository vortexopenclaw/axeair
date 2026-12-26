// Fuse-safe input power limiting for the Bitair. Pure logic: no ESP-IDF
// dependencies, unit tested on the host (test/bitair_host).
#include <math.h>
#include <string.h>

#include "bitair_power.h"
#include "bitair_logic.h"

// ---------------------------------------------------------------------------
// Estimator
// ---------------------------------------------------------------------------
static bool finite_f(float v)
{
    return !isnan(v) && !isinf(v);
}

float bitair_input_w_from_core(float core_w)
{
    if (!(core_w > 0.0f)) core_w = 0.0f;
    return core_w / BITAIR_EFF_VR / BITAIR_EFF_BUCK + BITAIR_OVERHEAD_W;
}

float bitair_input_a_from_core(float core_w, float vbus_v)
{
    if (!(vbus_v >= BITAIR_VBUS_MIN_VALID_V && vbus_v <= BITAIR_VBUS_MAX_VALID_V)) {
        vbus_v = BITAIR_VBUS_FALLBACK_V;
    }
    return bitair_input_w_from_core(core_w) / vbus_v;
}

bool bitair_input_estimate(float vout_v, float iout_a, float vin_v, float vbus_v, bool read_ok, bool vr_on,
                           bitair_input_est_t *out)
{
    bitair_input_est_t e = {0};
    bool ok = read_ok && finite_f(vout_v) && finite_f(iout_a) && finite_f(vin_v);
    // Plausible TPS546 ranges for this board (20 A design, 35/40 A warn/fault).
    // Readings above the range are not a sensor fault to wait out: the
    // limiter treats them as above the trip level.
    if (ok && (vout_v > 1.8f || iout_a > 45.0f)) e.over_range = true;
    if (ok && (vout_v < -0.05f || vout_v > 1.8f)) ok = false;
    if (ok && (iout_a < -1.0f || iout_a > 45.0f)) ok = false;
    // With the core rail on, the regulator needs its 5 V input.
    if (ok && vr_on && (vin_v < 4.0f || vin_v > 6.0f)) ok = false;
    // Core rail commanded on but no output at all while current flows: bad reading.
    if (ok && vr_on && vout_v < 0.2f && iout_a > 2.0f) ok = false;

    if (ok) {
        float v = vout_v > 0.0f ? vout_v : 0.0f;
        float i = iout_a > 0.0f ? iout_a : 0.0f;   // small negative offsets at no load
        e.core_w = v * i;
        e.input_w = bitair_input_w_from_core(e.core_w);
        if (finite_f(vbus_v) && vbus_v >= BITAIR_VBUS_MIN_VALID_V && vbus_v <= BITAIR_VBUS_MAX_VALID_V) {
            e.vbus_v = vbus_v;
        } else {
            e.vbus_v = BITAIR_VBUS_FALLBACK_V;
            e.vbus_assumed = true;
        }
        e.input_a = e.input_w / e.vbus_v;
        e.valid = true;
    }
    if (out) *out = e;
    return e.valid;
}

bool bitair_sample_fresh(bitair_sample_age_t *a, uint32_t seq, int64_t now_us, int64_t max_age_us)
{
    if (!a->started || seq != a->seq) {
        a->started = true;
        a->seq = seq;
        a->changed_us = now_us;
        return true;
    }
    return now_us - a->changed_us <= max_age_us;
}

bool bitair_core_setting_valid(int frequency_mhz, int core_voltage_mv)
{
    return frequency_mhz >= BITAIR_FREQ_MIN_MHZ && frequency_mhz <= BITAIR_FREQ_MAX_MHZ &&
           core_voltage_mv >= BITAIR_CORE_MV_MIN && core_voltage_mv <= BITAIR_CORE_MV_MAX;
}

float bitair_predict_core_w(float ref_core_w, float ref_mhz, float ref_mv, float mhz, float mv)
{
    if (!(ref_mhz > 0.0f) || !(ref_mv > 0.0f)) return 0.0f;
    float vr = mv / ref_mv;
    return ref_core_w * (mhz / ref_mhz) * vr * vr;
}

// ---------------------------------------------------------------------------
// Limiter
// ---------------------------------------------------------------------------
static void filter_reset(bitair_limiter_t *l)
{
    l->s_n = 0;
    l->s_head = 0;
    l->avg_a = 0.0f;
    l->avg_core_w = 0.0f;
}

static void filter_push(bitair_limiter_t *l, float a, float w)
{
    l->s_a[l->s_head] = a;
    l->s_w[l->s_head] = w;
    l->s_head = (l->s_head + 1) % BITAIR_LIM_AVG_SAMPLES;
    if (l->s_n < BITAIR_LIM_AVG_SAMPLES) l->s_n++;
    float sa = 0.0f, sw = 0.0f;
    for (int i = 0; i < l->s_n; i++) {
        sa += l->s_a[i];
        sw += l->s_w[i];
    }
    l->avg_a = sa / (float)l->s_n;
    l->avg_core_w = sw / (float)l->s_n;
}

void bitair_limiter_set_limits(bitair_limiter_t *l, uint16_t limit_ma, float core_limit_w)
{
    if (limit_ma < BITAIR_INPUT_LIMIT_MIN_MA) limit_ma = BITAIR_INPUT_LIMIT_MIN_MA;
    if (limit_ma > BITAIR_INPUT_LIMIT_MAX_MA) limit_ma = BITAIR_INPUT_LIMIT_MAX_MA;
    l->limit_a = limit_ma / 1000.0f;
    l->trip_a = BITAIR_INPUT_TRIP_MA / 1000.0f;
    l->core_limit_w = core_limit_w > 0.0f ? core_limit_w : 0.0f;
}

void bitair_limiter_init(bitair_limiter_t *l, uint16_t limit_ma, float core_limit_w)
{
    memset(l, 0, sizeof(*l));
    bitair_limiter_set_limits(l, limit_ma, core_limit_w);
    l->state = BITAIR_LIM_IDLE;
}

float bitair_limiter_effective_mhz(const bitair_limiter_t *l, float req_mhz)
{
    float f = req_mhz;
    if (l->cap_mhz > 0.0f && f > l->cap_mhz) f = l->cap_mhz;
    if (l->trip_active && f > BITAIR_LIM_TRIP_MHZ) f = BITAIR_LIM_TRIP_MHZ;
    if (l->sensor_fallback && f > BITAIR_LIM_FALLBACK_MHZ) f = BITAIR_LIM_FALLBACK_MHZ;
    return f;
}

uint16_t bitair_limiter_effective_mv(const bitair_limiter_t *l, uint16_t req_mv)
{
    uint16_t v = req_mv;
    // The sustained cap lowers the voltage along the measured curve, the same
    // way the thermal step-down does. Never above the setting.
    if (l->cap_mhz > 0.0f && l->req_mhz > l->cap_mhz) {
        uint16_t c = bitair_curve_mv(l->cap_mhz);
        if (c < v) v = c;
    }
    if (l->trip_active && v > BITAIR_LIM_TRIP_MV) v = BITAIR_LIM_TRIP_MV;
    if (l->sensor_fallback && v > BITAIR_LIM_FALLBACK_MV) v = BITAIR_LIM_FALLBACK_MV;
    return v;
}

bool bitair_limiter_wants_pause(const bitair_limiter_t *l)
{
    return l->pause || l->latched;
}

static bitair_lim_event_t emit(bitair_limiter_t *l, bitair_lim_event_t ev, bitair_lim_why_t why, int64_t now)
{
    l->last_event = ev;
    l->last_why = why;
    l->last_event_us = now;
    return ev;
}

static void update_state(bitair_limiter_t *l)
{
    if (l->latched) {
        l->state = BITAIR_LIM_LATCHED;
    } else if (l->trip_active || l->pause) {
        l->state = BITAIR_LIM_TRIPPED;
    } else if (l->sensor_fallback) {
        l->state = BITAIR_LIM_SENSOR_FALLBACK;
    } else if (l->running_since_us == 0) {
        l->state = BITAIR_LIM_IDLE;
    } else if (l->cap_mhz > 0.0f && l->cap_mhz < l->req_mhz) {
        l->state = BITAIR_LIM_LIMITING;
    } else if (l->state == BITAIR_LIM_STARTUP) {
        // kept by the caller until the grace time is over
    } else {
        l->state = BITAIR_LIM_OK;
    }
}

static int recent_trips(const bitair_limiter_t *l, int64_t now)
{
    int n = 0;
    for (int i = 0; i < BITAIR_LIM_TRIP_LATCH_COUNT; i++) {
        if (l->trip_times[i] != 0 && now - l->trip_times[i] <= BITAIR_LIM_TRIP_LATCH_WINDOW_US) n++;
    }
    return n;
}

static void record_trip(bitair_limiter_t *l, int64_t now)
{
    // Replace the oldest entry.
    int oldest = 0;
    for (int i = 1; i < BITAIR_LIM_TRIP_LATCH_COUNT; i++) {
        if (l->trip_times[i] < l->trip_times[oldest]) oldest = i;
    }
    l->trip_times[oldest] = now;
    l->trips++;
}

// Latches (mining paused until the user clears it) once enough trips fall
// inside the latch window. Returns true when it latched.
static bool latch_if_repeated(bitair_limiter_t *l, int64_t now)
{
    if (recent_trips(l, now) < BITAIR_LIM_TRIP_LATCH_COUNT) return false;
    l->latched = true;
    l->pause = true;
    return true;
}

bitair_lim_event_t bitair_limiter_update(bitair_limiter_t *l, const bitair_lim_in_t *in)
{
    const int64_t now = in->now_us;
    bitair_lim_event_t ev = BITAIR_LIM_EV_NONE;

    // A new manual or preset request drops the sustained cap; the limiter
    // re-checks the new setting from scratch. Trip and fallback caps stay.
    if (in->req_mhz != l->req_mhz || in->req_mv != l->req_mv) {
        l->req_mhz = in->req_mhz;
        l->req_mv = in->req_mv;
        l->cap_mhz = 0.0f;
        l->over_since_us = 0;
        l->below_since_us = 0;
    }

    if (l->latched) {
        l->pause = true;
        update_state(l);
        return ev;
    }

    // Trip hold-off: capped at the recovery point (or paused) for a while after a trip.
    if (l->trip_until_us != 0 && now >= l->trip_until_us) {
        l->trip_until_us = 0;
        l->trip_active = false;
        l->trip_since_us = 0;
        l->trip_at_us = 0;
        bool was_paused = l->pause;
        l->pause = false;
        filter_reset(l);
        ev = emit(l, was_paused ? BITAIR_LIM_EV_RESUME : BITAIR_LIM_EV_RELEASE, BITAIR_LIM_WHY_TRIP, now);
    }

    if (l->pause) {
        // Mining is stopped by us: nothing to measure until the hold-off ends.
        update_state(l);
        return ev;
    }

    if (!in->running) {
        l->running_since_us = 0;
        l->over_since_us = 0;
        l->below_since_us = 0;
        l->trip_since_us = 0;
        l->bad_since_us = 0;
        l->good_since_us = 0;
        filter_reset(l);
        update_state(l);
        return ev;
    }
    if (l->running_since_us == 0) {
        l->running_since_us = now;
        if (l->grace_from_us == 0 || now - l->grace_from_us >= BITAIR_LIM_REGRACE_US) l->grace_from_us = now;
        l->state = BITAIR_LIM_STARTUP;
    }

    // Readings above the plausible range: a real overcurrent, not a sensor
    // fault, so they feed the hard trip below.
    bool est_valid = in->est_valid;
    float input_a = in->input_a;
    if (!est_valid && in->est_over_range) {
        est_valid = true;
        input_a = BITAIR_LIM_OVER_RANGE_A;
    }

    // Sensor validity
    if (!est_valid) {
        l->good_since_us = 0;
        if (l->bad_since_us == 0) l->bad_since_us = now;
        if (!l->sensor_fallback && now - l->bad_since_us >= BITAIR_LIM_SENSOR_BAD_US) {
            l->sensor_fallback = true;
            l->below_since_us = 0;    // the sustained cap stays, its release needs 60 s of readings again
            filter_reset(l);
            ev = emit(l, BITAIR_LIM_EV_SENSOR_FALLBACK, BITAIR_LIM_WHY_SENSOR, now);
        }
        update_state(l);
        return ev;
    }
    l->bad_since_us = 0;
    // Back from a sensor fallback: the cap stays for 30 s of good readings,
    // but the hard trip below still watches every one of them.
    bool fallback_window = false;
    if (l->sensor_fallback) {
        if (l->good_since_us == 0) l->good_since_us = now;
        if (now - l->good_since_us < BITAIR_LIM_SENSOR_GOOD_US) {
            fallback_window = true;
        } else {
            l->sensor_fallback = false;
            l->good_since_us = 0;
            ev = emit(l, BITAIR_LIM_EV_SENSOR_OK, BITAIR_LIM_WHY_SENSOR, now);
        }
    }

    l->raw_a = input_a;
    filter_push(l, input_a, in->core_power_w);
    int64_t up = now - l->grace_from_us;

    // Hard trip on the raw value. After a first-stage trip the frequency and
    // voltage ramp down to the trip cap and the regulator current follows slowly, so
    // the escalation hold only starts once the step-down settle time is over.
    bool trip_settling = l->trip_active && l->trip_at_us != 0 &&
                         now - l->trip_at_us < BITAIR_LIM_STEP_SETTLE_US;
    if (up >= BITAIR_LIM_TRIP_GRACE_US && input_a > l->trip_a && !trip_settling) {
        if (l->trip_since_us == 0) l->trip_since_us = now;
        if (now - l->trip_since_us >= BITAIR_LIM_TRIP_HOLD_US) {
            if (!l->trip_active) {
                record_trip(l, now);
                l->trip_active = true;
                l->trip_at_us = now;
                l->trip_since_us = 0;     // the escalation needs its own full hold after the settle time
                l->trip_until_us = now + BITAIR_LIM_TRIP_HOLDOFF_US;
                l->over_since_us = 0;
                if (latch_if_repeated(l, now)) {
                    ev = emit(l, BITAIR_LIM_EV_LATCH, BITAIR_LIM_WHY_TRIP, now);
                } else {
                    ev = emit(l, BITAIR_LIM_EV_TRIP, BITAIR_LIM_WHY_TRIP, now);
                }
            } else {
                // Still above the trip level at the trip cap: stop mining.
                l->pause = true;
                l->trip_since_us = 0;
                l->trip_until_us = now + BITAIR_LIM_TRIP_HOLDOFF_US;
                ev = emit(l, BITAIR_LIM_EV_PAUSE, BITAIR_LIM_WHY_TRIP, now);
            }
            update_state(l);
            return ev;
        }
    } else {
        l->trip_since_us = 0;
    }

    if (fallback_window || l->trip_active) {
        update_state(l);
        return ev;
    }

    if (up < BITAIR_LIM_STARTUP_US) {
        l->state = BITAIR_LIM_STARTUP;
        return ev;
    }
    if (l->state == BITAIR_LIM_STARTUP) l->state = BITAIR_LIM_OK;

    bool over_a = l->avg_a > l->limit_a;
    bool over_w = l->core_limit_w > 0.0f && l->avg_core_w > l->core_limit_w;
    if (over_a || over_w) {
        l->below_since_us = 0;
        if (l->over_since_us == 0) l->over_since_us = now;
        if (now - l->over_since_us >= BITAIR_LIM_OVER_HOLD_US &&
            (l->last_step_us == 0 || now - l->last_step_us >= BITAIR_LIM_STEP_SETTLE_US)) {
            float eff = bitair_limiter_effective_mhz(l, l->req_mhz);
            if (in->thermal_cap_mhz > 0.0f && in->thermal_cap_mhz < eff) eff = in->thermal_cap_mhz;
            float next = eff - BITAIR_LIM_STEP_MHZ;
            // Off the 25 MHz grid: try the floor itself before pausing.
            if (next < BITAIR_LIM_MIN_MHZ && eff > BITAIR_LIM_MIN_MHZ) next = BITAIR_LIM_MIN_MHZ;
            bitair_lim_why_t why = over_a ? BITAIR_LIM_WHY_INPUT_CURRENT : BITAIR_LIM_WHY_CORE_POWER;
            l->last_step_us = now;
            l->over_since_us = now;
            if (next < BITAIR_LIM_MIN_MHZ) {
                // Over the limit even at the lowest frequency (very high
                // voltage, or a fault): pause mining for the hold-off time.
                // This counts as a trip, so repeated floor pauses latch
                // instead of restarting at full power over and over.
                record_trip(l, now);
                l->pause = true;
                l->trip_active = true;
                l->trip_at_us = now;
                l->trip_since_us = 0;
                l->trip_until_us = now + BITAIR_LIM_TRIP_HOLDOFF_US;
                if (latch_if_repeated(l, now)) {
                    ev = emit(l, BITAIR_LIM_EV_LATCH, why, now);
                } else {
                    ev = emit(l, BITAIR_LIM_EV_PAUSE, why, now);
                }
            } else {
                l->cap_mhz = next;
                l->cap_why = why;
                l->steps++;
                ev = emit(l, BITAIR_LIM_EV_STEP, why, now);
            }
        }
    } else {
        l->over_since_us = 0;
        if (l->cap_mhz > 0.0f) {
            bool below = l->avg_a < l->limit_a - BITAIR_LIM_HYST_A &&
                         (l->core_limit_w <= 0.0f || l->avg_core_w < l->core_limit_w - BITAIR_LIM_HYST_W);
            if (below) {
                if (l->below_since_us == 0) l->below_since_us = now;
                if (now - l->below_since_us >= BITAIR_LIM_RELEASE_HOLD_US) {
                    l->cap_mhz += BITAIR_LIM_STEP_MHZ;
                    if (l->cap_mhz >= l->req_mhz) l->cap_mhz = 0.0f;
                    l->below_since_us = now;
                    l->last_step_us = now;
                    ev = emit(l, BITAIR_LIM_EV_RELEASE, l->cap_why, now);
                }
            } else {
                l->below_since_us = 0;
            }
        }
    }
    update_state(l);
    return ev;
}

// ---------------------------------------------------------------------------
// Fuse limiter + thermal step-down combined
// ---------------------------------------------------------------------------
float bitair_caps_effective_mhz(const bitair_limiter_t *l, const bitair_thermal_t *t, float req_mhz)
{
    float f = l ? bitair_limiter_effective_mhz(l, req_mhz) : req_mhz;
    float g = t ? bitair_thermal_effective_mhz(t, req_mhz) : req_mhz;
    f = g < f ? g : f;
    // A stored value from before the range check, or written past the API.
    return f > (float)BITAIR_FREQ_MAX_MHZ ? (float)BITAIR_FREQ_MAX_MHZ : f;
}

uint16_t bitair_caps_effective_mv(const bitair_limiter_t *l, const bitair_thermal_t *t, float req_mhz, uint16_t req_mv)
{
    uint16_t v = l ? bitair_limiter_effective_mv(l, req_mv) : req_mv;
    uint16_t w = t ? bitair_thermal_effective_mv(t, req_mhz, req_mv) : req_mv;
    v = w < v ? w : v;
    return v > BITAIR_CORE_MV_MAX ? BITAIR_CORE_MV_MAX : v;
}

const char *bitair_caps_reason(const bitair_limiter_t *l, const bitair_thermal_t *t, float req_mhz)
{
    float f = l ? bitair_limiter_effective_mhz(l, req_mhz) : req_mhz;
    float g = t ? bitair_thermal_effective_mhz(t, req_mhz) : req_mhz;
    if (f >= req_mhz && g >= req_mhz) return "none";
    if (g < f || (g == f && t && t->cap_mhz > 0.0f)) {
        return t->reason == BITAIR_STEP_VR_TEMP ? "vr-temp" : "chip-temp";
    }
    if (l->trip_active) return "trip";
    if (l->sensor_fallback && f >= BITAIR_LIM_FALLBACK_MHZ) return "sensor";   // else the sustained cap is lower
    return l->cap_why == BITAIR_LIM_WHY_CORE_POWER ? "core-power" : "input-current";
}

bool bitair_limiter_clear(bitair_limiter_t *l, int64_t now_us)
{
    if (!l->latched && !l->pause && !l->trip_active) return false;
    bool was_latched = l->latched;
    l->latched = false;
    l->pause = false;
    l->trip_active = false;
    l->trip_until_us = 0;
    l->trip_since_us = 0;
    l->trip_at_us = 0;
    // Clearing a latch starts the trip count over. Clearing an earlier stage
    // keeps it, so repeated clears can't keep the latch from ever engaging.
    if (was_latched) memset(l->trip_times, 0, sizeof(l->trip_times));
    l->running_since_us = 0;   // a fresh start-up grace
    l->grace_from_us = 0;
    filter_reset(l);
    emit(l, BITAIR_LIM_EV_CLEARED, BITAIR_LIM_WHY_NONE, now_us);
    update_state(l);
    return true;
}

const char *bitair_lim_state_name(bitair_lim_state_t s)
{
    switch (s) {
        case BITAIR_LIM_IDLE:            return "idle";
        case BITAIR_LIM_STARTUP:         return "startup";
        case BITAIR_LIM_OK:              return "ok";
        case BITAIR_LIM_LIMITING:        return "limiting";
        case BITAIR_LIM_TRIPPED:         return "tripped";
        case BITAIR_LIM_SENSOR_FALLBACK: return "sensor-fallback";
        case BITAIR_LIM_LATCHED:         return "latched";
    }
    return "unknown";
}

const char *bitair_lim_event_name(bitair_lim_event_t e)
{
    switch (e) {
        case BITAIR_LIM_EV_NONE:            return "none";
        case BITAIR_LIM_EV_STEP:            return "step-down";
        case BITAIR_LIM_EV_RELEASE:         return "release";
        case BITAIR_LIM_EV_TRIP:            return "trip";
        case BITAIR_LIM_EV_PAUSE:           return "pause";
        case BITAIR_LIM_EV_RESUME:          return "resume";
        case BITAIR_LIM_EV_SENSOR_FALLBACK: return "sensor-fallback";
        case BITAIR_LIM_EV_SENSOR_OK:       return "sensor-ok";
        case BITAIR_LIM_EV_LATCH:           return "latch";
        case BITAIR_LIM_EV_CLEARED:         return "cleared";
    }
    return "unknown";
}

const char *bitair_lim_why_name(bitair_lim_why_t w)
{
    switch (w) {
        case BITAIR_LIM_WHY_NONE:          return "none";
        case BITAIR_LIM_WHY_INPUT_CURRENT: return "input-current";
        case BITAIR_LIM_WHY_CORE_POWER:    return "core-power";
        case BITAIR_LIM_WHY_TRIP:          return "hard-trip";
        case BITAIR_LIM_WHY_SENSOR:        return "sensor";
    }
    return "unknown";
}

bool bitair_input_limit_valid(int limit_ma, bool beyond_ack)
{
    if (limit_ma < BITAIR_INPUT_LIMIT_MIN_MA || limit_ma > BITAIR_INPUT_LIMIT_MAX_MA) return false;
    if (limit_ma > BITAIR_INPUT_LIMIT_SPEC_MA && !beyond_ack) return false;
    return true;
}
