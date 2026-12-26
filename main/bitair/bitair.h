#ifndef BITAIR_H_
#define BITAIR_H_

// Heatbit Bitair purifier mainboard support (bitaxeGamma 601 derivative).
//
// Pin usage (verified from schematic + stock firmware):
//   GPIO40  purifier fan-mode request, ~20 kHz PWM INPUT. Never driven.
//   GPIO39  UART2 RX from TPM300A TVOC/CO2 sensor, 9600 8N1 (TX unused).
//   GPIO41  purifier display LED, LEDC 5 kHz 10-bit, active high.
//   GPIO6   VBUS sense, ADC1_CH5, V = pin_mV * 63 / 12.
//   I2C     AHT20 @0x38 on the main bus (SDA 47 / SCL 48).

#include "esp_err.h"
#include "cJSON.h"
#include "bitair_logic.h"

typedef struct GlobalState GlobalState;

esp_err_t bitair_init(GlobalState * GLOBAL_STATE);

// Every board, right after SYSTEM_check_firmware_migration: notes whether an
// older firmware ran since the last build that kept the preset migration
// marker (bitair_fw_foreign_between), and if so clears the marker.
void bitair_fw_lineage_check(void);

// Called by the fan controller task every poll on Bitair boards instead of the
// generic AxeOS fan logic. Writes the EMC2101 register (hard-capped at 0x2F).
void bitair_fan_update(GlobalState * GLOBAL_STATE);

// Adds the purifier telemetry/settings to the /api/system/info (and websocket) JSON.
void bitair_add_json(cJSON * root, GlobalState * GLOBAL_STATE);

typedef struct {
    bool air_ok;
    uint16_t co2_ppm;
    uint16_t tvoc_raw;   // TPM300A word 1 (ug/m3)
    uint16_t ch2o_raw;   // TPM300A word 2 (Heatbit reports it / 1000 as mg/m3 "gas")
    float room_temp;     // -1 = unknown
    float room_rh;       // -1 = unknown
    float input_duty;    // purifier PWM request, percent; -1 = unknown
    uint8_t fan_reg;     // EMC2101 register written last
} bitair_snapshot_t;

// Copy of the latest sensor/purifier readings (used by the Heatbit app link).
void bitair_get_snapshot(bitair_snapshot_t *out);

// GET /api/bitair/<what>: "history", "presets" or "heatbit". Returns a new
// cJSON object (caller deletes it) or NULL for an unknown path.
cJSON *bitair_api_get(const char *what);

// PATCH /api/system: validates every Bitair and Heatbit app link setting in
// the body. Returns false to reject the whole request.
bool bitair_validate_patch(const cJSON *root);

// PATCH /api/system, after the validation and before anything is stored: signals
// the preset in the body to presets_poll, or cancels a pending one when the body
// only has frequency or coreVoltage. True when that preset wins over
// frequency and coreVoltage in the same body: the caller must not store them,
// because a value still in the save queue would land after the preset's.
bool bitair_patch_preset(const cJSON *root);

// Fuse-safe input power limiter (docs/power-safety.md). Called by the power
// management task: caps the requested frequency/voltage and pauses mining
// after a hard trip. No-ops until bitair_init ran.
void bitair_power_apply_caps(float *frequency_mhz, uint16_t *core_voltage_mv);
bool bitair_power_wants_pause(void);
// The power management loop refreshed its sensor readings (voltage, current,
// power, temperatures). The limiter treats readings without a refresh for
// BITAIR_SAMPLE_MAX_AGE_US as invalid.
void bitair_pm_sample_done(void);
// Boot with mining paused: app_main skipped the cold-boot ASIC init. The power
// management task starts mining once nothing holds the pause any more, even
// if it never saw the pause itself. take() returns and clears the flag.
void bitair_set_init_deferred(void);
bool bitair_take_init_deferred(void);
// Upstream overheat recovery on a Bitair: caps the setting at the internal
// recovery point, 525 MHz / 1175 mV (frequency written first), and stores it
// as Custom. Returns true when it changed anything.
bool bitair_overheat_recovery(void);
// Clears a latched trip (POST /api/bitair/power-clear). True if one was cleared.
bool bitair_power_clear(void);

// Registers GET and POST /api/bitair/* (main/bitair/bitair_http.c).
#include "esp_http_server.h"
esp_err_t bitair_register_http(httpd_handle_t server);

#endif /* BITAIR_H_ */
