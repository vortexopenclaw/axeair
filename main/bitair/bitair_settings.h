#ifndef BITAIR_SETTINGS_H_
#define BITAIR_SETTINGS_H_

// Defaults for the Bitair and Heatbit app link settings (main/nvs_config.c).
//
// Every Heatbit endpoint default is empty. The firmware finds the endpoints in
// the stock Heatbit image on the unit and saves them (heatbit_cloud.c,
// hb_stock_scan.h). Owners can also enter them at runtime (Settings >
// Advanced: Heatbit app link, or PATCH /api/system), but only right after a
// power-on. The reported firmware version is empty, which reports the real
// firmware version.

#include "sdkconfig.h"

#ifndef CONFIG_HEATBIT_REPORTED_VERSION
#define CONFIG_HEATBIT_REPORTED_VERSION ""
#endif

#define BITAIR_SEED_REPORTED_VERSION   CONFIG_HEATBIT_REPORTED_VERSION

// HEPA filter estimate: hours at full fan speed (turbo). The real life depends
// on room air, so this is only an estimate. About 6 months at turbo, or about
// 8 months at medium, around the clock.
#define BITAIR_FILTER_LIFE_DEFAULT_H 4380

// Overclock presets: core power (as AxeOS reports it) above which the
// auto step-down kicks in, and the highest limit a user may set.
#define BITAIR_OC_POWER_LIMIT_DEFAULT_W 28
#define BITAIR_OC_POWER_LIMIT_MAX_W     30

// Thermal step-down chip limit (ocChipLimitC): lower only. Must match
// BITAIR_STEP_CHIP_TEMP_C / BITAIR_STEP_CHIP_MIN_C in bitair_logic.h.
#define BITAIR_OC_CHIP_LIMIT_DEFAULT_C  67
#define BITAIR_OC_CHIP_LIMIT_MIN_C      45

#endif /* BITAIR_SETTINGS_H_ */
