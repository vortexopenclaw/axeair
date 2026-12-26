#ifndef BITAIR_POWER_H_
#define BITAIR_POWER_H_

// Fuse-safe input power limiting for the Bitair (pure logic, host tested).
// See docs/power-safety.md for the hardware facts and the uncertainty.
//
// Power path: 15 V VBUS (CN1) -> fuse F1 (3 A) -> NDP1415QF buck -> 5 V rail
//   -> TPS546D24A core regulator -> BM1370
//   -> 3.3 V LDO -> ESP32-S3, sensors
// The purifier fan is NOT powered through this board (CN1 only carries its
// PWM line), so it is not part of the F1 current.
//
// There is no VBUS current sensor and the TPS546D24A does not implement
// READ_IIN, so the input current is estimated from the regulator output:
//   P_vbus = VOUT * IOUT / EFF_VR / EFF_BUCK + OVERHEAD
//   I_vbus = P_vbus / V_vbus (GPIO6), or / 12 V when V_vbus is unknown.

#include <stdbool.h>
#include <stdint.h>

#define BITAIR_FUSE_A                   3.0f
#define BITAIR_VBUS_NOMINAL_V           15.0f
// The 5 V buck only runs above about 12 V, so dividing by 12 V can only
// over-estimate the current when the VBUS reading is missing.
#define BITAIR_VBUS_FALLBACK_V          12.0f
#define BITAIR_VBUS_MIN_VALID_V         9.0f
#define BITAIR_VBUS_MAX_VALID_V         22.0f

#define BITAIR_EFF_VR                   0.85f   // TPS546D24A, 5 V in, ~1.2 V out, 10-20 A (datasheet ~88-90 %)
#define BITAIR_EFF_BUCK                 0.90f   // NDP1415QF 15 V -> 5 V
#define BITAIR_OVERHEAD_W               1.5f    // ESP32-S3, Wi-Fi, sensors, EMC2101, LDO loss

// Limits (input current, mA)
#define BITAIR_INPUT_LIMIT_DEFAULT_MA   2000    // ~30 W at 15 V, 67 % of the 3 A fuse
#define BITAIR_INPUT_LIMIT_MIN_MA       1000
#define BITAIR_INPUT_LIMIT_SPEC_MA      2000    // above this needs the beyond-spec acknowledgement
#define BITAIR_INPUT_LIMIT_MAX_MA       2250    // hard ceiling, 75 % of the fuse
#define BITAIR_INPUT_TRIP_MA            2500    // hard trip (raw value, held 2 s)
#define BITAIR_PRESET_TARGET_MA         1800    // every preset's estimate stays at or below this

// Limiter timing
#define BITAIR_LIM_SAMPLE_US            (500LL * 1000)
#define BITAIR_LIM_AVG_SAMPLES          10                       // 5 s moving average at 2 Hz
#define BITAIR_LIM_STARTUP_US           (30LL * 1000 * 1000)     // sustained-limit grace after the ASIC starts
#define BITAIR_LIM_TRIP_GRACE_US        (10LL * 1000 * 1000)     // hard-trip grace after the ASIC starts
// One start-up grace per window: a restart within this time of the last grace
// start (a fault, pool or pause that comes and goes) continues the earlier
// grace instead of getting a new one, so rapid stop/start cycles can't keep
// the hard trip and the sustained limit from ever being checked.
#define BITAIR_LIM_REGRACE_US           (5LL * 60 * 1000 * 1000)
#define BITAIR_LIM_TRIP_HOLD_US         (2LL * 1000 * 1000)
#define BITAIR_LIM_OVER_HOLD_US         (3LL * 1000 * 1000)
#define BITAIR_LIM_STEP_SETTLE_US       (8LL * 1000 * 1000)
#define BITAIR_LIM_RELEASE_HOLD_US      (60LL * 1000 * 1000)
#define BITAIR_LIM_TRIP_HOLDOFF_US      (10LL * 60 * 1000 * 1000)
#define BITAIR_LIM_TRIP_LATCH_COUNT     3
#define BITAIR_LIM_TRIP_LATCH_WINDOW_US (60LL * 60 * 1000 * 1000)
#define BITAIR_LIM_SENSOR_BAD_US        (5LL * 1000 * 1000)
#define BITAIR_LIM_SENSOR_GOOD_US       (30LL * 1000 * 1000)

#define BITAIR_LIM_STEP_MHZ             25.0f
#define BITAIR_LIM_HYST_A               0.15f
#define BITAIR_LIM_HYST_W               1.0f
#define BITAIR_LIM_MIN_MHZ              400.0f
// Trip cap = the internal recovery point (BITAIR_RECOVERY_MHZ/MV in
// bitair_logic.h, not a preset), 525 MHz at the measured curve voltage
// (bitair_curve_mv(525) = 1175 mV). 525 MHz at 1100 mV hashed badly with a
// high error rate, so the safe state must not undervolt. A host test keeps
// this equal to the curve and to the recovery point.
#define BITAIR_LIM_TRIP_MHZ             525.0f
#define BITAIR_LIM_TRIP_MV              1175
// Sensor fallback = the Stock preset (600 MHz / 1200 mV), the measured clean
// voltage for 600 MHz (1150 mV gave about 13 % errors). A host test keeps it
// equal to the Stock preset. It only lowers the voltage, it never raises it.
#define BITAIR_LIM_FALLBACK_MHZ         600.0f
#define BITAIR_LIM_FALLBACK_MV          1200
// Input current assumed when the regulator reads above its plausible range.
#define BITAIR_LIM_OVER_RANGE_A         9.9f

// ---------------------------------------------------------------------------
// Estimator
// ---------------------------------------------------------------------------
typedef struct {
    bool valid;
    bool over_range;     // invalid because VOUT or IOUT read above the plausible range: the limiter trips
    bool vbus_assumed;   // VBUS reading missing: divided by BITAIR_VBUS_FALLBACK_V
    float core_w;        // VOUT * IOUT
    float input_w;
    float input_a;
    float vbus_v;        // voltage used for the current
} bitair_input_est_t;

// vout_v/iout_a/vin_v: TPS546 READ_VOUT, READ_IOUT, READ_VIN (5 V rail).
// vbus_v: VBUS from GPIO6, < 0 = unknown. read_ok: the TPS546 reads succeed.
// vr_on: the core rail is commanded on (the 5 V rail must then be present).
// Returns out->valid.
bool bitair_input_estimate(float vout_v, float iout_a, float vin_v, float vbus_v, bool read_ok, bool vr_on,
                           bitair_input_est_t *out);

float bitair_input_w_from_core(float core_w);

// Readings are only fresh when the power management loop refreshed them. A
// long blocking step there (ASIC init, a frequency ramp) freezes the values
// the limiter samples. The loop bumps a sequence number after every refresh.
// A sample whose sequence number hasn't changed for longer than max_age_us is
// stale and counts as an invalid estimate.
#define BITAIR_SAMPLE_MAX_AGE_US (1500LL * 1000)
typedef struct {
    uint32_t seq;
    int64_t changed_us;
    bool started;
} bitair_sample_age_t;
bool bitair_sample_fresh(bitair_sample_age_t *a, uint32_t seq, int64_t now_us, int64_t max_age_us);

// Accepted range for the frequency and core voltage settings on a Bitair
// (PATCH /api/system). The caps below clamp stored values to it as well.
// 1.0 V is the regulator minimum. 1400 mV keeps the core estimate well inside
// the estimator's plausible range, so an overcurrent is never mistaken for a
// sensor fault.
#define BITAIR_FREQ_MIN_MHZ    400
#define BITAIR_FREQ_MAX_MHZ    800
#define BITAIR_CORE_MV_MIN     1000
#define BITAIR_CORE_MV_MAX     1400
bool bitair_core_setting_valid(int frequency_mhz, int core_voltage_mv);
float bitair_input_a_from_core(float core_w, float vbus_v);

// Core power scaled from a reference point with P ~ f * V^2.
float bitair_predict_core_w(float ref_core_w, float ref_mhz, float ref_mv, float mhz, float mv);

// ---------------------------------------------------------------------------
// Limiter state machine
// ---------------------------------------------------------------------------
typedef enum {
    BITAIR_LIM_IDLE = 0,       // ASIC not running
    BITAIR_LIM_STARTUP,        // grace after the ASIC started
    BITAIR_LIM_OK,
    BITAIR_LIM_LIMITING,       // frequency capped below the request
    BITAIR_LIM_TRIPPED,        // hard trip: capped at the recovery point, or mining paused
    BITAIR_LIM_SENSOR_FALLBACK,// readings invalid: capped at Stock
    BITAIR_LIM_LATCHED,        // repeated trips: mining paused until cleared
} bitair_lim_state_t;

typedef enum {
    BITAIR_LIM_EV_NONE = 0,
    BITAIR_LIM_EV_STEP,
    BITAIR_LIM_EV_RELEASE,
    BITAIR_LIM_EV_TRIP,
    BITAIR_LIM_EV_PAUSE,
    BITAIR_LIM_EV_RESUME,
    BITAIR_LIM_EV_SENSOR_FALLBACK,
    BITAIR_LIM_EV_SENSOR_OK,
    BITAIR_LIM_EV_LATCH,
    BITAIR_LIM_EV_CLEARED,
} bitair_lim_event_t;

typedef enum {
    BITAIR_LIM_WHY_NONE = 0,
    BITAIR_LIM_WHY_INPUT_CURRENT,
    BITAIR_LIM_WHY_CORE_POWER,
    BITAIR_LIM_WHY_TRIP,
    BITAIR_LIM_WHY_SENSOR,
} bitair_lim_why_t;

typedef struct {
    // settings
    float limit_a;
    float trip_a;
    float core_limit_w;        // AxeOS power limit (ocPowerLimit), 0 = off
    // filter
    float s_a[BITAIR_LIM_AVG_SAMPLES];
    float s_w[BITAIR_LIM_AVG_SAMPLES];
    int s_n;
    int s_head;
    float raw_a;
    float avg_a;
    float avg_core_w;
    // state
    bitair_lim_state_t state;
    float cap_mhz;             // sustained-limit cap, 0 = none
    bitair_lim_why_t cap_why;  // the limit that last lowered cap_mhz
    bool trip_active;          // capped at BITAIR_LIM_TRIP_MHZ/MV
    bool pause;                // mining paused by the limiter
    bool latched;
    bool sensor_fallback;
    float req_mhz;
    uint16_t req_mv;
    int64_t running_since_us;
    int64_t grace_from_us;     // start of the current start-up grace (0 = none yet)
    int64_t over_since_us;
    int64_t below_since_us;
    int64_t last_step_us;
    int64_t trip_since_us;     // raw current above the trip level since
    int64_t trip_at_us;        // first-stage trip time (escalation waits for the step-down to settle)
    int64_t trip_until_us;
    int64_t bad_since_us;
    int64_t good_since_us;
    int64_t trip_times[BITAIR_LIM_TRIP_LATCH_COUNT];
    uint32_t steps;
    uint32_t trips;
    bitair_lim_event_t last_event;
    bitair_lim_why_t last_why;
    int64_t last_event_us;
} bitair_limiter_t;

typedef struct {
    int64_t now_us;
    bool running;              // ASIC initialised and not paused by the user or a fault
    float req_mhz;             // requested frequency (manual setting or preset)
    uint16_t req_mv;           // requested core voltage
    float thermal_cap_mhz;     // thermal step-down cap in effect, 0 = none: steps start from the lower of both
    bool est_valid;
    bool est_over_range;       // invalid because the readings were too high: handled as above the trip level
    float input_a;             // raw estimate
    float core_power_w;        // power as AxeOS reports it (for ocPowerLimit)
} bitair_lim_in_t;

void bitair_limiter_init(bitair_limiter_t *l, uint16_t limit_ma, float core_limit_w);
void bitair_limiter_set_limits(bitair_limiter_t *l, uint16_t limit_ma, float core_limit_w);
bitair_lim_event_t bitair_limiter_update(bitair_limiter_t *l, const bitair_lim_in_t *in);
// Clears a trip, a pause or a latch (user action). Returns true when something
// was cleared. Only clearing a latch resets the trip count of the latch window.
bool bitair_limiter_clear(bitair_limiter_t *l, int64_t now_us);

float bitair_limiter_effective_mhz(const bitair_limiter_t *l, float req_mhz);
uint16_t bitair_limiter_effective_mv(const bitair_limiter_t *l, uint16_t req_mv);
bool bitair_limiter_wants_pause(const bitair_limiter_t *l);

const char *bitair_lim_state_name(bitair_lim_state_t s);
const char *bitair_lim_event_name(bitair_lim_event_t e);
const char *bitair_lim_why_name(bitair_lim_why_t w);

// ---------------------------------------------------------------------------
// Fuse limiter + gradual thermal step-down (bitair_logic.h) combined.
// Effective frequency = min(setting, fuse cap, thermal cap). Voltage: the
// measured curve at the fuse limiter's sustained cap, its trip/fallback caps,
// then the curve at the thermal cap, never above the setting.
// ---------------------------------------------------------------------------
struct bitair_thermal_s;
float bitair_caps_effective_mhz(const bitair_limiter_t *l, const struct bitair_thermal_s *t, float req_mhz);
uint16_t bitair_caps_effective_mv(const bitair_limiter_t *l, const struct bitair_thermal_s *t, float req_mhz, uint16_t req_mv);
// Which cap sets the effective frequency: "chip-temp", "vr-temp", "input-current",
// "core-power", "trip", "sensor", or "none" when nothing limits.
const char *bitair_caps_reason(const bitair_limiter_t *l, const struct bitair_thermal_s *t, float req_mhz);

// Validates a requested sustained limit. beyond_ack must be set for values
// above BITAIR_INPUT_LIMIT_SPEC_MA.
bool bitair_input_limit_valid(int limit_ma, bool beyond_ack);

#endif /* BITAIR_POWER_H_ */
