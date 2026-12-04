#ifndef BITAIR_SETTINGS_H_
#define BITAIR_SETTINGS_H_

// Defaults for the Bitair and Heatbit app link settings (main/nvs_config.c).
//
// Public builds: every Heatbit endpoint default is empty, so the app link
// cannot be enabled until the owner sets the endpoints at runtime (Settings >
// Advanced: Heatbit app link, or PATCH /api/system). The reported firmware
// version is empty, which reports the real firmware version.
//
// Private builds: an untracked sdkconfig.defaults.heatbit may set the Kconfig
// values below. The app link then uses them only (heatbit_cloud.c): NVS values
// are ignored and PATCH refuses changes, so no LAN client can redirect the
// identity. Public builds accept endpoint changes only right after a power-on.

#include "sdkconfig.h"

#ifndef CONFIG_HEATBIT_API_HOST
#define CONFIG_HEATBIT_API_HOST ""
#endif
#ifndef CONFIG_HEATBIT_API_METRICS_PATH
#define CONFIG_HEATBIT_API_METRICS_PATH ""
#endif
#ifndef CONFIG_HEATBIT_API_POOL_CONFIG_PATH
#define CONFIG_HEATBIT_API_POOL_CONFIG_PATH ""
#endif
#ifndef CONFIG_HEATBIT_API_WS_PATH
#define CONFIG_HEATBIT_API_WS_PATH ""
#endif
#ifndef CONFIG_HEATBIT_MQTT_BROKER_HOST
#define CONFIG_HEATBIT_MQTT_BROKER_HOST ""
#endif
#ifndef CONFIG_HEATBIT_MQTT_BROKER_PORT
#define CONFIG_HEATBIT_MQTT_BROKER_PORT 0
#endif
#ifndef CONFIG_HEATBIT_MQTT_TELEMETRY_TOPIC
#define CONFIG_HEATBIT_MQTT_TELEMETRY_TOPIC ""
#endif
#ifndef CONFIG_HEATBIT_MQTT_COMMANDS_TOPIC
#define CONFIG_HEATBIT_MQTT_COMMANDS_TOPIC ""
#endif
#ifndef CONFIG_HEATBIT_REPORTED_VERSION
#define CONFIG_HEATBIT_REPORTED_VERSION ""
#endif

#define BITAIR_STR_SET(s) (sizeof(s) > 1)

// API base URL and WebSocket URL are composed from the seed host and paths.
#define BITAIR_SEED_API_URL \
    (BITAIR_STR_SET(CONFIG_HEATBIT_API_HOST) ? "https://" CONFIG_HEATBIT_API_HOST : "")
#define BITAIR_SEED_WS_URL \
    ((BITAIR_STR_SET(CONFIG_HEATBIT_API_HOST) && BITAIR_STR_SET(CONFIG_HEATBIT_API_WS_PATH)) \
         ? "wss://" CONFIG_HEATBIT_API_HOST CONFIG_HEATBIT_API_WS_PATH : "")
#define BITAIR_SEED_METRICS_PATH       CONFIG_HEATBIT_API_METRICS_PATH
#define BITAIR_SEED_POOL_CONFIG_PATH   CONFIG_HEATBIT_API_POOL_CONFIG_PATH
#define BITAIR_SEED_MQTT_HOST          CONFIG_HEATBIT_MQTT_BROKER_HOST
#define BITAIR_SEED_MQTT_PORT          (BITAIR_STR_SET(CONFIG_HEATBIT_MQTT_BROKER_HOST) ? CONFIG_HEATBIT_MQTT_BROKER_PORT : 0)
#define BITAIR_SEED_TELEMETRY_TOPIC    CONFIG_HEATBIT_MQTT_TELEMETRY_TOPIC
#define BITAIR_SEED_COMMANDS_TOPIC     CONFIG_HEATBIT_MQTT_COMMANDS_TOPIC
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
