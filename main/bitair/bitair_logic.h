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

// False when a capture window holds a gap longer than two PWM periods (the
// shortest pair of consecutive edge intervals). The GPIO ISR can't run while
// the flash cache is off, so a flash write in the window merges many periods
// into one interval and the duty reads wrong. Discard such a capture.
// Fewer than 3 edges: nothing to compare, returns true.
bool bitair_edges_consistent(const uint32_t *t, int n);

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

// Applying purifier-button changes to the fan mode setting. Changes are
// rate limited: one that arrives within min_interval of the last write is
// kept as pending and written once the interval has passed, unless the
// setting was changed by someone else (web UI, Heatbit app) meanwhile. The
// newest change wins. "unknown" is never written.
typedef enum {
    BITAIR_INPUT_APPLY_NONE = 0,
    BITAIR_INPUT_APPLY_WRITE,       // write *out to the fan mode setting now
    BITAIR_INPUT_APPLY_DEFERRED,    // too soon after the last write: pending
    BITAIR_INPUT_APPLY_SUPERSEDED,  // pending change dropped: newer web/app change
    BITAIR_INPUT_APPLY_IGNORED,     // not a writable mode
} bitair_input_apply_action_t;

typedef struct {
    int64_t last_write_us;          // 0 = never
    bitair_fan_mode_t written;      // last mode written by this path, UNKNOWN = none
    bitair_fan_mode_t pending;      // UNKNOWN = none
    bitair_fan_mode_t base;         // setting when the pending change was queued
} bitair_input_apply_t;

void bitair_input_apply_init(bitair_input_apply_t *a);
// An accepted input change (BITAIR_INPUT_EVENT_CHANGED). setting = the fan
// mode setting as read now.
bitair_input_apply_action_t bitair_input_apply_change(bitair_input_apply_t *a, bitair_fan_mode_t mode,
                                                      bitair_fan_mode_t setting, int64_t now_us,
                                                      int64_t min_interval_us, bitair_fan_mode_t *out);
// Called every poll: writes a pending change once the interval has passed.
bitair_input_apply_action_t bitair_input_apply_poll(bitair_input_apply_t *a, bitair_fan_mode_t setting, int64_t now_us,
                                                    int64_t min_interval_us, bitair_fan_mode_t *out);

// TPM300A TVOC/CO2 sensor stream parser (9-byte frames: 2C E4 w1 w2 w3 sum)
typedef struct {
    uint8_t buf[9];
    int len;
    uint32_t frames_ok;
    uint32_t frames_bad;
} bitair_tpm300a_parser_t;

typedef struct {
    uint16_t tvoc_raw; // w1, TVOC in ug/m3 (stock firmware reports w1 / 1000 as mg/m3)
    uint16_t ch2o_raw; // w2, formaldehyde raw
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

// EMC2101 fan register writes. Write when the target changes, plus a refresh
// at most once a minute. A failed write is retried on the next pass (100 ms).
// Only BITAIR_FAN_FAULT_FAILS failures in a row report a fault (mining stops
// through SYSTEM_MODULE.hardware_fault). While faulted it retries once a
// second. The fault clears only after BITAIR_FAN_FAULT_CLEAR_US of good
// writes with no failure in between, so a flaky bus can't start and stop
// mining every few seconds.
#define BITAIR_FAN_REFRESH_US       (60LL * 1000 * 1000)
#define BITAIR_FAN_FAULT_FAILS      10
#define BITAIR_FAN_FAULT_RETRY_US   (1000LL * 1000)
#define BITAIR_FAN_FAULT_CLEAR_US   (60LL * 1000 * 1000)
typedef struct {
    bool known;            // the EMC2101 holds `written`
    uint8_t written;
    int64_t last_ok_us;
    int64_t last_try_us;
    uint32_t fails;        // failed writes in a row
    bool fault;
    int64_t ok_since_us;   // while faulted: first good write of the current good run, 0 = none
} bitair_fan_writer_t;
typedef enum {
    BITAIR_FAN_WRITE_OK = 0,
    BITAIR_FAN_WRITE_FAILED,     // failed, retried on the next pass
    BITAIR_FAN_WRITE_FAULT,      // this failure reached the limit: report the fault (once)
    BITAIR_FAN_WRITE_RECOVERED,  // good writes for BITAIR_FAN_FAULT_CLEAR_US after a fault: clear it
} bitair_fan_write_event_t;
void bitair_fan_writer_init(bitair_fan_writer_t *w);
bool bitair_fan_writer_due(const bitair_fan_writer_t *w, uint8_t reg, int64_t now_us);
bitair_fan_write_event_t bitair_fan_writer_result(bitair_fan_writer_t *w, uint8_t reg, bool ok, int64_t now_us);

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
// The chip diode is unreadable once the ASIC is off, so after 3 min the chip
// counts as cool. The regulator sensor stays readable: while it's still at or
// above BITAIR_OFF_VR_COOL_C the fan keeps running, up to this hard limit.
#define BITAIR_OFF_VR_MAX_COOL_US (15LL * 60 * 1000 * 1000)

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
    bool keep_paused;        // another owner (POST pause, the Heatbit app link) still wants mining paused
} bitair_off_in_t;

void bitair_off_init(bitair_off_t *s);
bitair_off_action_t bitair_off_update(bitair_off_t *s, const bitair_off_in_t *in, bitair_off_event_t *event);
const char *bitair_off_phase_name(bitair_off_phase_t phase);
// Raises reg to Light during the Off cooldown (reason off-cooldown). Run
// bitair_fan_apply_safety afterwards so overheat and the 65 C latch still win.
uint8_t bitair_off_fan_floor(uint8_t reg, const bitair_off_t *s, bool *raised);
// Input power trip, pause or latch: the fan runs at least at Medium so the
// chip and regulator cool. Not once purifier Off has stopped mining and its
// cooldown is done: the chip is off then, and Off must turn the fan off.
uint8_t bitair_trip_fan_floor(uint8_t reg, bool tripped, const bitair_off_t *off, bool *raised);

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

#define BITAIR_PRESET_COUNT 3
#define BITAIR_PRESET_CUSTOM (-1)
#define BITAIR_SPEC_POWER_W 25.0f       // Heatbit: 25 W total at max mode
#define BITAIR_SPEC_CHIP_W  17.0f       // Heatbit: mining chip 17 W
// Preset estimates: measured reference point (600 MHz / 1150 mV, Heatbit's
// factory setting: 18.8 W in AxeOS, which adds a 5 W offset, so 13.8 W core),
// scaled by f * V^2, plus 10 %. Only the model uses this point. Stock runs
// 600 MHz at 1200 mV.
#define BITAIR_STOCK_REF_CORE_W 13.8f
#define BITAIR_AXEOS_POWER_OFFSET_W 5.0f
#define BITAIR_PRESET_MARGIN 1.10f

// Gradual thermal step-down (docs/power-safety.md, docs/overclock-presets.md)
#define BITAIR_STEP_CHIP_TEMP_C   67.0f   // default chip limit (ocChipLimitC)
#define BITAIR_STEP_CHIP_MIN_C    45.0f   // ocChipLimitC can only be lowered, down to this
#define BITAIR_STEP_VR_TEMP_C     80.0f
#define BITAIR_STEP_RECOVER_MARGIN_C 5.0f // recover below chip limit - 5 C and VR 75 C
#define BITAIR_STEP_POWER_MARGIN_W   1.0f // and core power below ocPowerLimit - 1 W
#define BITAIR_STEP_MHZ           25.0f
#define BITAIR_STEP_FLOOR_MHZ     400.0f
#define BITAIR_STEP_HOLD_US       (10LL * 1000 * 1000)       // over a limit this long before the first step
#define BITAIR_STEP_RECHECK_US    (60LL * 1000 * 1000)       // then one more step per minute while over
#define BITAIR_STEP_RECOVER_US    (5LL * 60 * 1000 * 1000)   // one step back up per 5 min below

const bitair_preset_t *bitair_preset_get(int index);
// Index of a preset id, BITAIR_PRESET_CUSTOM for "custom", -2 for unknown.
int bitair_preset_index(const char *id);
bool bitair_preset_id_valid(const char *id);
// Index of the preset whose frequency and voltage match, or BITAIR_PRESET_CUSTOM.
int bitair_preset_match(float frequency_mhz, uint16_t core_voltage_mv);
// Order of the two settings writes for a preset switch: frequency first when
// it goes down (the chip never runs the old frequency on a lower voltage),
// voltage first otherwise.
bool bitair_preset_freq_first(float current_mhz, float new_mhz);
// Preset migration schema. presets_boot stores it in NVS (oc_preset_mig)
// once the boot step ran on a build that stays installed (no update trial, or
// the trial committed), so the migration of old preset values runs once per
// firmware that raises it, not at every boot. Raise it when the preset table
// changes, and add the old values to the legacy table with the new number.
// Schema 1 (builds of main before air.7): the old Quiet 525/1150 and Stock
// 600/1150 pairs moved to Quiet 525/1175 and Stock 600/1200.
// Schema 2: Quiet is removed. A stored quiet label and both old pairs move to
// Stock 600/1200, so the step runs once more on units that stored schema 1.
#define BITAIR_PRESET_MIGRATION_SCHEMA 2
// Preset index for a frequency/voltage pair that a released preset table used
// and that a unit with migration schema `done_schema` hasn't been migrated
// from yet, else BITAIR_PRESET_CUSTOM. 525/1150 (Quiet air.1 to air.6) and
// 600/1150 (Stock air.1 to air.6, Heatbit's factory setting) both hash badly
// here and move to Stock 600/1200 up to schema 2.
int bitair_preset_legacy_match(float frequency_mhz, uint16_t core_voltage_mv, uint16_t done_schema);
// Preset index that replaces a removed preset id, else BITAIR_PRESET_CUSTOM.
// Matches when stored_id is a removed id, the unit hasn't been migrated past
// its schema, and the stored values are the ones that preset ran (or none
// are stored). Quiet (525/1175 in schema 1 builds, 525/1150 up to air.6) ->
// Stock, schema 2.
// A quiet label with other values was a hand edit that a restart interrupted
// before the label changed: no match, it stays the user's own setting.
int bitair_preset_retired_match(const char *stored_id, bool core_settings_stored, float frequency_mhz,
                                uint16_t core_voltage_mv, uint16_t done_schema);

// Preset state at boot, before mining starts (docs/overclock-presets.md):
//  - nothing stored at all (no preset, frequency or voltage): Stock,
//  - once per migration schema (done_schema < BITAIR_PRESET_MIGRATION_SCHEMA):
//    the released old preset pairs 525/1150 and 600/1150 become Stock
//    600/1200, whatever the stored label (preset, Custom or unset), and a
//    stored quiet label on Quiet's values becomes Stock 600/1200
//    (bitair_preset_retired_match). Nothing else is migrated,
//  - a stored preset id whose values equal the table: nothing to do,
//  - a stored preset id with other values (a hand edit or an overheat
//    recovery that a restart interrupted before the id was rewritten):
//    stored as Custom, the values stay. A boot never raises a setting,
//  - apart from the two old pairs above, a stored Custom stays Custom, even
//    when its values equal a preset (also a Custom 525/1175),
//  - an unset or unknown id with the user's own values is stored as Custom,
//    and the values stay as they are (air.6 showed these as Custom).
// stored_id is NULL when the oc_preset key is missing. core_settings_stored:
// the frequency or voltage key exists in NVS. done_schema: the stored
// migration schema (0 when missing).
typedef enum {
    BITAIR_PRESET_BOOT_KEEP = 0,    // nothing to write
    BITAIR_PRESET_BOOT_SET_ID,      // the values already match *out_idx: store its id
    BITAIR_PRESET_BOOT_APPLY,       // store the id of *out_idx and write its frequency and voltage
    BITAIR_PRESET_BOOT_SET_CUSTOM,  // store "custom", keep the values
} bitair_preset_boot_t;
bitair_preset_boot_t bitair_preset_boot_resolve(const char *stored_id, bool core_settings_stored, uint16_t done_schema,
                                                float frequency_mhz, uint16_t core_voltage_mv, int *out_idx);

// Firmware lineage for the migration marker (findings FX-3). prev_fp: the
// firmware fingerprint the previous boot left in last_fw_fp (every build since
// air.1 writes it when it changes). current_fp: this build's. seen_fp: the
// fingerprint that a build keeping oc_preset_mig last recorded (oc_preset_fw),
// NULL when missing. True when a build that doesn't know the marker (air.6 or
// older, after a rollback or a downgrade) ran in between: it may have stored an
// old preset pair again, so the marker no longer holds and the migration has to
// run again. Missing or empty values never count as such a build.
bool bitair_fw_foreign_between(const char *prev_fp, const char *current_fp, const char *seen_fp);

// The same for an empty last_fw_fp (findings L6-1). air.7 and older empty it
// when they install an update or switch slots, builds from here on leave it
// alone. kept_fp: the fingerprint of the last build that leaves it alone
// (oc_preset_keep), NULL when missing. True only when that is also the build
// that last recorded the marker (seen_fp): then an older build must have run
// and emptied it. An empty value after an older marker (an update from air.7)
// says nothing and never counts, so a pair picked by hand there stays.
bool bitair_fw_foreign_emptied(const char *prev_fp, const char *seen_fp, const char *kept_fp);

// When presets_boot stores BITAIR_PRESET_MIGRATION_SCHEMA. done_schema is the
// schema the boot step used (0 after a foreign build, see above).
//  - NONE: already stored,
//  - NOW: this build stays (no update trial running): store it at boot. A new
//    install from USB or the browser migrates exactly once this way,
//  - ON_COMMIT: an update trial is running. Store it when the trial commits.
//    A rollback leaves it unset, so the next update migrates again. Boots
//    before the commit run the migration again, which only moves the two old
//    pairs and is a no-op once they moved.
typedef enum {
    BITAIR_PRESET_SCHEMA_NONE = 0,
    BITAIR_PRESET_SCHEMA_NOW,
    BITAIR_PRESET_SCHEMA_ON_COMMIT,
} bitair_preset_schema_when_t;
bitair_preset_schema_when_t bitair_preset_schema_when(uint16_t done_schema, bool trial_pending);

// The migration marker writes (oc_preset_mig, oc_preset_fw), decided in one
// place. bitair.c calls this at three points of a boot and only does the NVS
// reads and writes:
//  - LINEAGE (bitair_fw_lineage_check, early boot): prev_fp, current_fp,
//    seen_fp, kept_fp and stored_schema. Sets st->foreign
//    (bitair_fw_foreign_between, bitair_fw_foreign_emptied).
//    A foreign build clears a nonzero stored schema at once, kept also if this
//    boot never reaches presets_boot. Records current_fp in oc_preset_fw and
//    oc_preset_keep when it differs.
//  - BOOT (presets_boot): stored_schema and trial_pending. out->boot_schema is
//    the schema the preset boot step migrates from (0 after a foreign build:
//    the stored value may still be the old one, queued write). out->store says
//    when the new schema is stored (bitair_preset_schema_when): NOW writes it
//    (after the preset writes), ON_COMMIT sets st->on_commit.
//  - POLL (bitair task, after the trial poll): trial_pending. The trial
//    committed while st->on_commit: write the schema, once.
// stored_schema is 0 when the key is missing. seen_fp and kept_fp are NULL when
// missing.
typedef enum {
    BITAIR_MIG_LINEAGE = 0,
    BITAIR_MIG_BOOT,
    BITAIR_MIG_POLL,
} bitair_mig_step_t;
typedef struct {
    const char *prev_fp;
    const char *current_fp;
    const char *seen_fp;
    const char *kept_fp;
    uint16_t stored_schema;
    bool trial_pending;
} bitair_mig_in_t;
typedef struct {
    bool foreign;      // an older build ran in between (LINEAGE)
    bool on_commit;    // store the schema once the update trial commits (BOOT)
} bitair_mig_state_t;
typedef struct {
    bool write_schema;                  // write oc_preset_mig = schema
    uint16_t schema;
    bool write_fw;                      // write oc_preset_fw = current_fp
    bool write_kept;                    // then write oc_preset_keep = current_fp
    uint16_t boot_schema;               // BOOT: schema for bitair_preset_boot_resolve
    bitair_preset_schema_when_t store;  // BOOT: when the new schema is stored
} bitair_mig_out_t;
void bitair_mig_marker_step(bitair_mig_step_t step, const bitair_mig_in_t *in, bitair_mig_state_t *st,
                            bitair_mig_out_t *out);

// One pass of the runtime preset check (bitair.c presets_poll).
//  id_stored: the oc_preset key exists in NVS. While it doesn't, the cached
//    value is only the default and says nothing about the user's choice, so
//    nothing is applied or relabelled.
//  seen: the id handled last.
//  settled: the last preset apply is old enough that the values must match.
typedef struct {
    bool update_seen;     // store id as the new seen value
    bool apply;           // apply preset *active (picked)
    bool to_custom;       // values no longer match the stored preset: store "custom"
    bool set_active;      // active holds the preset in effect (or BITAIR_PRESET_CUSTOM)
    int active;
} bitair_preset_poll_t;
//  picked: preset index from bitair_preset_pick_take(), applied even when it is
//    the id handled last and only the values changed. Negative = none. Only a
//    pick applies a preset. A stored preset id whose values don't match turns
//    Custom, because values set after the pick win.
void bitair_preset_poll_decide(bool id_stored, const char *id, const char *seen, float frequency_mhz,
                               uint16_t core_voltage_mv, bool settled, int picked, bitair_preset_poll_t *out);
// Explicit preset selection. The PATCH handler sets it whenever the body has
// ocPreset, presets_poll takes it once. "custom" cancels a pending one, and so
// does a PATCH with frequency or coreVoltage and no ocPreset.
void bitair_preset_pick(const char *id);
int bitair_preset_pick_take(void);

// Beyond the Heatbit chip spec: nominal core power (the preset model, f * V^2
// from the 600 MHz / 1150 mV reference) above BITAIR_SPEC_CHIP_W, or a
// frequency above the Max preset. The Max preset is beyond spec by the same
// rule. Setting such a pair by hand needs the same acknowledgement as Max.
bool bitair_core_pair_beyond_spec(float frequency_mhz, uint16_t core_voltage_mv);
// PATCH /api/system on a Bitair: true when the request moves frequency and
// voltage to a different pair that is beyond spec, so it needs
// ocBeyondSpecAck. Missing fields keep the current value. A request that
// leaves an already acknowledged pair as it is needs nothing.
bool bitair_core_patch_needs_ack(float cur_mhz, uint16_t cur_mv, bool has_mhz, float new_mhz, bool has_mv,
                                 uint16_t new_mv);
#define BITAIR_PRESET_DEFAULT_ID "stock"

// Manual frequency and voltage dropdowns on a Bitair (/api/system/asic). The
// Gamma lists don't fit this board: they mark 525 MHz / 1150 mV as default,
// lack the preset points and offer voltages that hash badly here. Frequencies
// stop at Max (675 MHz). Pairs beyond spec (bitair_core_pair_beyond_spec, for
// example 675/1225, 675/1250 or 650/1250) need ocBeyondSpecAck in the PATCH,
// like the Max preset, and the Settings form asks first. PATCH still accepts
// the full range.
// Zero-terminated, like the AsicConfig lists.
#define BITAIR_DEFAULT_FREQUENCY_MHZ 600
#define BITAIR_DEFAULT_VOLTAGE_MV    1200
extern const uint16_t BITAIR_FREQUENCY_OPTIONS[];
extern const uint16_t BITAIR_VOLTAGE_OPTIONS[];

// Internal recovery point: 525 MHz at the measured curve voltage 1175 mV
// (0.7 to 1.0 % ASIC errors on the test unit, 1150 mV gave 1.4 %). Not a
// preset you can pick: overheat recovery and the power limiter's trip cap use
// it as a ceiling. Below every preset, so a recovered setting is Custom.
#define BITAIR_RECOVERY_MHZ 525
#define BITAIR_RECOVERY_MV  1175
// Upstream overheat recovery (chip 75 C or VR 105 C) on a Bitair: frequency
// min(setting, 525 MHz) and voltage min(setting, 1175 mV) instead of
// upstream's fixed -100 MHz and -100 mV, which leaves an undervolted setting
// and can reach 950 mV, below the regulator minimum. Never raises either
// value. A missing or invalid frequency gives 525 MHz. Returns true when the
// setting changes.
bool bitair_overheat_recovery_setting(float mhz, uint16_t mv, float *out_mhz, uint16_t *out_mv);

// Frequency changes on Bitair run one step per power management loop, so the
// sensors keep being read and a new cap applies mid-ramp. Returns the next
// frequency on the way from current to target.
#define BITAIR_RAMP_STEP_MHZ 25.0f
float bitair_ramp_next_mhz(float current_mhz, float target_mhz, float max_step_mhz);

// One owner for the first ASIC init after boot. app_main's cold-boot block
// waits for Wi-Fi, while the power management task already runs. If a pause
// (purifier Off) comes and goes during that wait, the task starts mining by
// itself, and app_main must then not initialise the running chip again.
// Thread safe (atomic): app_main and the task run on different cores.
typedef enum {
    BITAIR_BOOT_INIT_PENDING = 0, // app_main hasn't reached its cold-boot block
    BITAIR_BOOT_INIT_APP,         // app_main is in its cold-boot block
    BITAIR_BOOT_INIT_DONE,        // app_main left it (init done, deferred or failed)
    BITAIR_BOOT_INIT_LOOP,        // the power management task started mining first
} bitair_boot_init_t;
// app_main, entering the cold-boot block. False: the task already started
// mining, so skip the cold-boot init (the mining tasks are still created).
bool bitair_boot_init_begin(void);
// app_main, once its init is done, deferred or failed (before any return).
void bitair_boot_init_end(void);
// Power management task, at the start of every mining stop. From then on the
// task owns the rail, and it starts the chip itself when the stop ends.
void bitair_boot_init_note_stop(void);
// app_main: true if the task stopped mining since boot. Before the cold-boot
// init: leave it to the task. After a failed one: the stop cut the rail under
// it, so wait for the task instead of giving up.
bool bitair_boot_init_stopped(void);
// Power management task, before mining_start() on a resume. Takes the first
// init over while app_main hasn't reached its block. False while app_main is
// in its block: wait and ask again on the next loop.
bool bitair_boot_init_loop_may_start(void);
// True while app_main is in its cold-boot block (no side effect).
bool bitair_boot_init_app_busy(void);
bitair_boot_init_t bitair_boot_init_state(void);
void bitair_boot_init_reset(void); // host tests only

typedef enum {
    BITAIR_STEP_NONE = 0,
    BITAIR_STEP_CHIP_TEMP,
    BITAIR_STEP_VR_TEMP,
    BITAIR_STEP_POWER,
} bitair_step_reason_t;

const char *bitair_step_reason_name(bitair_step_reason_t reason);

// Gradual thermal step-down. A runtime frequency cap (never written to NVS),
// for presets and manual settings alike:
//  - chip >= the chip limit (67 C, or lower via ocChipLimitC) or VR >= 80 C for
//    10 s: cap = current effective frequency - 25 MHz,
//  - still over 60 s after the last change: another 25 MHz, down to 400 MHz.
//    Still over at 400 MHz: the cap holds and the stock overheat protection
//    (chip 75 C / VR 105 C) remains the last resort,
//  - 5 min below chip limit - 5 C, VR 75 C and core power limit - 1 W: the cap
//    rises 25 MHz, again every 5 min, until it reaches the user's setting.
// Core power above ocPowerLimit is handled by the fuse limiter (bitair_power.c),
// which already steps 25 MHz at a time. The effective frequency is the lowest
// of both caps; the thermal cap steps down from that effective frequency.
typedef enum {
    BITAIR_THERMAL_EV_NONE = 0,
    BITAIR_THERMAL_EV_STEP,      // cap lowered 25 MHz
    BITAIR_THERMAL_EV_FLOOR,     // over a limit at the 400 MHz floor
    BITAIR_THERMAL_EV_RELEASE,   // cap raised 25 MHz (or removed)
    BITAIR_THERMAL_EV_CLEARED,   // cap removed (disabled, or the setting is now below the cap)
} bitair_thermal_event_t;

typedef struct bitair_thermal_s {
    float cap_mhz;               // 0 = no cap
    bitair_step_reason_t reason; // why the cap was last lowered
    bool at_floor;
    int64_t over_since_us;
    int64_t below_since_us;
    int64_t last_change_us;
    uint32_t steps;
    uint32_t releases;
} bitair_thermal_t;

typedef struct {
    int64_t now_us;
    bool enabled;                // ocAutoStepDown
    bool running;                // ASIC hashing, not paused
    float req_mhz;               // the user's setting (manual or preset)
    float eff_mhz;               // effective frequency from the other caps (fuse limiter), <= req_mhz
    float chip_temp;
    float vr_temp;
    float chip_limit_c;          // ocChipLimitC, clamped to 45..67
    float core_power_w;
    float power_limit_w;         // ocPowerLimit, 0 = none (only gates recovery)
} bitair_thermal_in_t;

void bitair_thermal_init(bitair_thermal_t *t);
bitair_thermal_event_t bitair_thermal_update(bitair_thermal_t *t, const bitair_thermal_in_t *in);
float bitair_thermal_chip_limit(float requested_c);
// min(req, cap)
float bitair_thermal_effective_mhz(const bitair_thermal_t *t, float req_mhz);
// While capped: the measured voltage curve at the capped frequency, never above
// the user's voltage. Otherwise req_mv.
uint16_t bitair_thermal_effective_mv(const bitair_thermal_t *t, float req_mhz, uint16_t req_mv);
// Measured voltage curve (525/1175, 600/1200, 650/1200, 675/1225), linear in
// between, 1175 mV at 525 MHz and below, rounded to 5 mV.
uint16_t bitair_curve_mv(float mhz);
const char *bitair_thermal_event_name(bitair_thermal_event_t ev);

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
