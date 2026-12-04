#ifndef BITAIR_LOGIC_H_
#define BITAIR_LOGIC_H_

// Pure (hardware independent) logic for the Heatbit Bitair purifier board.
// Kept free of ESP-IDF dependencies so it can be unit tested on the host.

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BITAIR_FAN_OFF = 0,
    BITAIR_FAN_SILENT,
    BITAIR_FAN_AUTO,
    BITAIR_FAN_TURBO,
    BITAIR_FAN_MANUAL,
    BITAIR_FAN_AUTOTEMP,
    BITAIR_FAN_UNKNOWN,
} bitair_fan_mode_t;

// EMC2101 register 0x4C values used by the stock Heatbit firmware
// (reg = pct/100 * 63 * 0.75, so the hardware maximum is 0x2F, ~75 % PWM).
#define BITAIR_FAN_REG_OFF    0x00
#define BITAIR_FAN_REG_SILENT 0x17
#define BITAIR_FAN_REG_AUTO   0x23
#define BITAIR_FAN_REG_TURBO  0x2F
#define BITAIR_FAN_REG_MAX    BITAIR_FAN_REG_TURBO
#define BITAIR_FAN_REG_FULL_SCALE 63

#define BITAIR_MANUAL_FAN_MAX_PERCENT 75
#define BITAIR_FORCE_TURBO_TEMP 65.0f
#define BITAIR_FORCE_TURBO_RELEASE_TEMP 62.0f
#define BITAIR_AUTOTEMP_RAMP_C 10.0f

// Purifier PWM request thresholds (percent duty)
#define BITAIR_DUTY_OFF_BELOW    25.0f
#define BITAIR_DUTY_SILENT_MAX   65.0f
#define BITAIR_DUTY_AUTO_MAX     85.0f

typedef enum {
    BITAIR_FAN_REASON_NONE = 0,
    BITAIR_FAN_REASON_MINING_MIN,   // ASIC powered: never below silent
    BITAIR_FAN_REASON_TEMP,         // ASIC temp >= 65 C: forced turbo
    BITAIR_FAN_REASON_TEMP_UNKNOWN, // hashing but no valid ASIC temp: forced turbo
    BITAIR_FAN_REASON_OVERHEAT,     // overheat safe mode: forced turbo
    BITAIR_FAN_REASON_PRESET_MIN,   // overclock preset minimum fan mode
    BITAIR_FAN_REASON_POWER_TRIP,   // input power trip: fan kept at Medium or more
    BITAIR_FAN_REASON_OFF_COOLDOWN, // purifier Off: Light until the chip has cooled
} bitair_fan_reason_t;

const char *bitair_fan_mode_name(bitair_fan_mode_t mode);
bitair_fan_mode_t bitair_fan_mode_from_name(const char *name);
bool bitair_fan_mode_name_valid(const char *name);
const char *bitair_fan_reason_name(bitair_fan_reason_t reason);

// Requested register for a user mode (before safety rules). Always <= BITAIR_FAN_REG_MAX.
uint8_t bitair_fan_reg_for_mode(bitair_fan_mode_t mode, uint16_t manual_percent, float asic_temp, uint16_t temp_target);

// Safety rules applied on top of the requested register. Always returns <= BITAIR_FAN_REG_MAX.
//  asic_powered:  core rail is up (ASIC initialized or VOUT present)
//  asic_hashing:  ASIC initialized, temperature diode expected to be valid
//  asic_temp:     last ASIC temperature (<= 0 means invalid/unknown)
//  temp_unknown_too_long: hashing with an invalid temperature for longer than the grace time
//  force_turbo_latch: hysteresis state for the 65 C rule (in/out)
uint8_t bitair_fan_apply_safety(uint8_t reg, bool asic_powered, bool asic_hashing, float asic_temp,
                                bool temp_unknown_too_long, bool overheat, bool *force_turbo_latch,
                                bitair_fan_reason_t *reason);

float bitair_fan_reg_to_percent(uint8_t reg);

// Purifier PWM input
bitair_fan_mode_t bitair_classify_duty(float duty_percent);

// Computes duty (percent) and period (us) from captured edges.
// t[] are timestamps in ticks, lvl[] the pin level read just after each edge.
// Returns false when there are too few edges (static level).
bool bitair_duty_from_edges(const uint32_t *t, const uint8_t *lvl, int n, uint32_t ticks_per_us,
                            float *duty_percent, float *period_us);

typedef enum {
    BITAIR_INPUT_EVENT_NONE = 0,
    BITAIR_INPUT_EVENT_BASELINE, // first stable mode after boot: not applied
    BITAIR_INPUT_EVENT_CHANGED,  // stable mode changed: treat as a user request
} bitair_input_event_t;

typedef struct {
    bitair_fan_mode_t candidate;
    int candidate_count;
    bitair_fan_mode_t accepted;
    bool has_baseline;
} bitair_input_debounce_t;

void bitair_input_debounce_init(bitair_input_debounce_t *d);
bitair_input_event_t bitair_input_debounce_feed(bitair_input_debounce_t *d, bitair_fan_mode_t sample, int required_samples);

// TPM300A TVOC/CO2 sensor stream parser (9-byte frames: 2C E4 w1 w2 w3 sum)
typedef struct {
    uint8_t buf[9];
    int len;
    uint32_t frames_ok;
    uint32_t frames_bad;
} bitair_tpm300a_parser_t;

typedef struct {
    uint16_t tvoc_raw; // w1, TVOC in ug/m3 (stock firmware reports w1 / 1000 as mg/m3)
    uint16_t ch2o_raw; // w2, formaldehyde raw (unverified scale)
    uint16_t co2_ppm;  // w3, CO2 equivalent in ppm
} bitair_tpm300a_reading_t;

void bitair_tpm300a_parser_init(bitair_tpm300a_parser_t *p);
// Feed one byte; returns true when a complete, checksum-valid, sane frame was decoded.
bool bitair_tpm300a_feed(bitair_tpm300a_parser_t *p, uint8_t byte, bitair_tpm300a_reading_t *out);

// AHT20: converts the 6 bytes read after a 0xAC 33 00 trigger.
bool bitair_aht20_convert(const uint8_t b[6], float *temp_c, float *rh_percent);

// LED duty for a 10-bit LEDC channel
uint32_t bitair_led_duty(uint16_t brightness_percent, bool night_mode);

// Raises reg to the preset's minimum fan register while the ASIC is powered.
// Returns reg unchanged (and leaves *reason alone) when no raise is needed.
uint8_t bitair_fan_apply_preset_min(uint8_t reg, bitair_fan_mode_t min_mode, bool asic_powered, bitair_fan_reason_t *reason);

// ---------------------------------------------------------------------------
// Purifier Off (docs/air.md). Off from AxeOS, from the purifier's own buttons
// (GPIO40) or from the Heatbit app pauses mining through SYSTEM_MODULE.mining_paused,
// the same path as POST /api/system/pause. The fan keeps running at Light
// until the chip is below 45 C and the regulator below 50 C, then stops. The
// chip diode is unreadable once the ASIC is unpowered, so the decision uses the
// last valid chip reading plus time: at least 30 s, at most 3 min. Any other
// mode releases only a pause this code set. Safety overrides still win: the
// state machine only raises the fan, bitair_fan_apply_safety runs after it.
// ---------------------------------------------------------------------------
#define BITAIR_OFF_CHIP_COOL_C   45.0f
#define BITAIR_OFF_VR_COOL_C     50.0f
#define BITAIR_OFF_MIN_COOL_US   (30LL * 1000 * 1000)
#define BITAIR_OFF_MAX_COOL_US   (180LL * 1000 * 1000)

typedef enum {
    BITAIR_OFF_NONE = 0,     // fan mode is not Off
    BITAIR_OFF_COOLDOWN,     // Off: mining paused, fan at Light while the chip cools
    BITAIR_OFF_STOPPED,      // Off: mining paused, fan off
} bitair_off_phase_t;

typedef enum {
    BITAIR_OFF_ACT_NONE = 0,
    BITAIR_OFF_ACT_PAUSE,    // set mining_paused = true
    BITAIR_OFF_ACT_RESUME,   // set mining_paused = false (only a pause this code set)
} bitair_off_action_t;

typedef enum {
    BITAIR_OFF_EV_NONE = 0,
    BITAIR_OFF_EV_ENTER,     // mode became Off
    BITAIR_OFF_EV_REHEAT,    // ASIC came back while Off (pause released elsewhere): cool again
    BITAIR_OFF_EV_COOLED,    // cooldown done, fan stops
    BITAIR_OFF_EV_EXIT,      // mode left Off
} bitair_off_event_t;

typedef struct {
    bitair_off_phase_t phase;
    int64_t since_us;        // cooldown start
    float last_chip;         // last valid chip temperature while hashing, -1 = none
    float last_vr;           // last valid regulator temperature, -1 = none
    bool we_paused;          // mining_paused was set by this state machine
} bitair_off_t;

typedef struct {
    int64_t now_us;
    bool mode_off;           // requested purifier fan mode is Off
    bool mining_paused;      // SYSTEM_MODULE.mining_paused right now
    bool asic_hashing;       // ASIC initialized (chip temperature readable)
    float chip_temp;
    float vr_temp;
    bool keep_paused;        // another owner (the Heatbit app link) still wants mining paused
} bitair_off_in_t;

void bitair_off_init(bitair_off_t *s);
bitair_off_action_t bitair_off_update(bitair_off_t *s, const bitair_off_in_t *in, bitair_off_event_t *event);
const char *bitair_off_phase_name(bitair_off_phase_t phase);
// Raises reg to Light during the Off cooldown (reason off-cooldown). Run
// bitair_fan_apply_safety afterwards so overheat and the 65 C latch still win.
uint8_t bitair_off_fan_floor(uint8_t reg, const bitair_off_t *s, bool *raised);

// ---------------------------------------------------------------------------
// Overclock presets (our own names and values, see docs/overclock-presets.md)
// ---------------------------------------------------------------------------
typedef struct {
    const char *id;
    const char *label;
    uint16_t frequency_mhz;
    uint16_t core_voltage_mv;
    bitair_fan_mode_t min_fan;
    float expected_power_w;    // power as AxeOS shows it (core + 5 W offset), nominal estimate
    float expected_ghs;
    bool beyond_spec;          // nominal core power above the Heatbit chip spec (17 W)
    float expected_core_w;     // VOUT * IOUT with the safety margin
    float expected_input_a;    // VBUS input current at 15 V with the margin (docs/power-safety.md)
} bitair_preset_t;

#define BITAIR_PRESET_COUNT 4
#define BITAIR_PRESET_CUSTOM (-1)
#define BITAIR_SPEC_POWER_W 25.0f       // Heatbit: 25 W total at max mode
#define BITAIR_SPEC_CHIP_W  17.0f       // Heatbit: mining chip 17 W
// Preset estimates: measured stock point (600 MHz / 1150 mV: 18.8 W in AxeOS,
// which adds a 5 W offset, so 13.8 W core), scaled by f * V^2, plus 10 %.
#define BITAIR_STOCK_REF_CORE_W 13.8f
#define BITAIR_AXEOS_POWER_OFFSET_W 5.0f
#define BITAIR_PRESET_MARGIN 1.10f

#define BITAIR_STEP_CHIP_TEMP_C   67.0f
#define BITAIR_STEP_VR_TEMP_C     80.0f
#define BITAIR_STEP_HOLD_US       (10LL * 1000 * 1000)
#define BITAIR_STEP_COOLDOWN_US   (60LL * 1000 * 1000)

const bitair_preset_t *bitair_preset_get(int index);
// Index of a preset id, BITAIR_PRESET_CUSTOM for "custom", -2 for unknown.
int bitair_preset_index(const char *id);
bool bitair_preset_id_valid(const char *id);
// Index of the preset whose frequency and voltage match, or BITAIR_PRESET_CUSTOM.
int bitair_preset_match(float frequency_mhz, uint16_t core_voltage_mv);

typedef enum {
    BITAIR_STEP_NONE = 0,
    BITAIR_STEP_CHIP_TEMP,
    BITAIR_STEP_VR_TEMP,
    BITAIR_STEP_POWER,
} bitair_step_reason_t;

typedef struct {
    int64_t over_since_us;   // 0 = not over a limit
    int64_t last_step_us;    // 0 = never stepped
} bitair_stepdown_t;

const char *bitair_step_reason_name(bitair_step_reason_t reason);

// Evaluates the auto step-down for the active preset. Returns the index of the
// next lower preset when a limit (chip >= 67 C, VR >= 80 C, or power above
// power_limit_w) has held for BITAIR_STEP_HOLD_US and no step happened in the
// last BITAIR_STEP_COOLDOWN_US. Returns -1 otherwise (also for custom and for
// the lowest preset). Invalid temperatures (<= 0 or >= 127) are ignored.
int bitair_stepdown_eval(bitair_stepdown_t *st, int preset_index, float chip_temp, float vr_temp, float power_w,
                         float power_limit_w, int64_t now_us, bitair_step_reason_t *reason);

// ---------------------------------------------------------------------------
// Indoor air quality (thresholds of the stock firmware)
// ---------------------------------------------------------------------------
typedef enum {
    BITAIR_AQ_UNKNOWN = 0,
    BITAIR_AQ_GOOD,
    BITAIR_AQ_MODERATE,
    BITAIR_AQ_FAIR,
    BITAIR_AQ_POOR,
} bitair_air_quality_t;

bitair_air_quality_t bitair_air_quality(float tvoc_mg_m3, int co2_ppm);
const char *bitair_air_quality_name(bitair_air_quality_t q);

// ---------------------------------------------------------------------------
// HEPA filter estimate: hours at full fan speed, weighted by fan duty
// ---------------------------------------------------------------------------
double bitair_filter_add_hours(double used_hours, uint8_t fan_reg, double elapsed_s);
float bitair_filter_remaining_percent(double used_hours, uint16_t life_hours);

#endif /* BITAIR_LOGIC_H_ */
