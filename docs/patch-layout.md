# Patch layout

This fork is upstream ESP-Miner plus a patch set. The history is upstream's history up to the tag in
`UPSTREAM_VERSION`, then this fork's commits on top. Upstream syncs replay those commits onto each new upstream tag
(see [MAINTAINING.md](../MAINTAINING.md)), so the layout keeps almost all code in files upstream never touches and
only small hooks in upstream files.

## Fork-owned files (no conflicts)

| Path | What |
|---|---|
| `main/bitair/` | Bitair board: purifier fan logic and safety rules, sensors, LED, VBUS, filter estimate, air history, presets and step-down, settings validation, `GET /api/bitair/*` |
| `main/heatbit_cloud/` | Heatbit app link: protocol (ported, see NOTICE), runtime endpoints and allowlist, connection task |
| `main/http_server/axe-os/src/app/bitair/` | Web UI: Air page, dashboard strip, presets, Heatbit app link settings, Open-Meteo client, and their tests |
| `test/bitair_host/`, `test/heatbit_host/` | Host unit tests (no ESP-IDF needed) |
| `tools/` (new files) | endpoint extractor, otadata maker, privacy check, sync script, mock API |
| `docs/`, `TRADEMARKS.md`, `CONTRIBUTING.md`, `MAINTAINING.md`, `UPSTREAM_VERSION` | documentation and sync metadata |
| `.github/workflows/`, `.github/bitair/` | this fork's CI (upstream's workflows are removed) |

`readme.md`, `NOTICE`, `UPSTREAM_VERSION`, `.github/workflows/*`, and `.github/ISSUE_TEMPLATE/*` are listed in
`.github/bitair/ours.txt`: on a sync conflict the fork's version wins automatically.

## Hooks in upstream files

| File | Hook |
|---|---|
| `CMakeLists.txt` | optional private `sdkconfig.defaults.heatbit` with a guard against OTA options |
| `main/CMakeLists.txt` | Bitair and Heatbit sources, include dirs, and IDF components |
| `main/Kconfig.projbuild` | "Heatbit app link" menu (feature switch and optional private seeds) |
| `main/idf_component.yml` | `espressif/mqtt` (moved out of ESP-IDF in v6) |
| `main/nvs_config.c`, `main/nvs_config.h` | Bitair and Heatbit settings in the settings table, one-time import of the stock Wi-Fi settings |
| `main/main.c` | start the Bitair task and the Heatbit app link on Bitair boards |
| `main/device_config.c`, `main/device_config.h`, `main/device_pins.h` | the `bitair` board entry, fan cap, BAP off on purifier pins |
| `main/adc.c`, `main/adc.h` | an auxiliary ADC channel (VBUS) |
| `main/thermal/*`, `main/tasks/fan_controller_task.c`, `main/display.c` | Bitair fan path, EMC2101 fan cap, ASIC diode grace time, no display |
| `main/http_server/http_server.c` | one call to `bitair_validate_patch()` in PATCH `/api/system`, register `/api/bitair/*` |
| `main/http_server/system_api_json.c` | add the Bitair and Heatbit fields to `/api/system/info` |
| `axe-os/.../app-routing.module.ts`, `app.module.ts` | the `air` route and the dashboard strip component |
| `axe-os/.../layout/app.menu.component.ts` | the Air menu entry, shown on Bitair only |
| `axe-os/.../home/home.component.html` (+ spec) | the dashboard strip |
| `axe-os/.../settings/settings.component.*` | presets above and the Heatbit app link section below the settings form |
| `.gitignore` | private files (`sdkconfig.defaults.heatbit`, `.privacy-patterns.local`, `build-*/`) |

The Bitair API fields are deliberately not in `main/http_server/openapi.yaml` (a large upstream file). They are
listed below instead.

## API

All Bitair-only. Settings are written with PATCH `/api/system` and validated by `bitair_validate_patch()`.

### Settings (PATCH `/api/system`, also in `/api/system/info`)

| Field | Values |
|---|---|
| `purifierFanMode` | `off`, `silent` (Light), `auto` (Medium), `turbo`, `manual`, `autotemp` (Temp target) |
| `purifierManualFanPercent` | 0 to 75 |
| `ledBrightness`, `nightMode` | 0 to 100, 0 or 1 |
| `filterLifeHours`, `filterUsedHours` | 100 to 20000, hours (0 resets) |
| `ocPreset`, `ocBeyondSpecAck`, `ocPowerLimit`, `ocAutoStepDown` | see [overclock-presets.md](overclock-presets.md) |
| `weatherLat`, `weatherLon`, `weatherPlace` | -90 to 90, -180 to 180, up to 63 characters |
| `unitTemp`, `unitWind` | `c` or `f`, `kmh` or `mph` |
| `heatbitLink`, `heatbitPoolSync`, `heatbitMqtt`, `heatbitReportedVersion` | see [heatbit-app-link.md](heatbit-app-link.md) |
| `heatbitApiUrl`, `heatbitMetricsPath`, `heatbitPoolConfigPath`, `heatbitWsUrl`, `heatbitMqttHost`, `heatbitMqttPort`, `heatbitMqttTelemetryTopic`, `heatbitMqttCommandsTopic` | endpoint settings (only in GET `/api/bitair/heatbit`, not in info) |

### Status (`/api/system/info` and the `/api/ws/live` stream)

`purifierInputMode`, `purifierInputDuty`, `purifierInputPeriodUs`, `fanDutyReg`, `fanPercent`, `fanMaxPercent`,
`fanOverride` (`none`, `mining-min`, `temp`, `temp-unknown`, `overheat`, `preset-min`), `fanTach`, `airSensorOk`,
`airCO2` (ppm), `airTVOC` (mg/m³), `airCH2O` (mg/m³), `airQuality`, `roomTemp`, `roomHumidity`, `inputVoltageVbus`,
`filterRemainingPercent`, `ocPresetActive`, `ocStepDownReason`, `ocStepDownFrom`, `ocStepDownAgeS`, and the
`heatbit*` link status fields. Unavailable sensor values are `-1`.

### Endpoints

- `GET /api/bitair/history`: `{intervalS, count, lastAgeS, co2[], tvoc[], temp[], rh[], fan[]}`, oldest first, `null`
  for gaps, 2-minute averages for up to 24 h.
- `GET /api/bitair/presets`: the preset table and step-down limits.
- `GET /api/bitair/heatbit`: the Heatbit endpoint settings and whether they are complete.

## NVS keys added

All in namespace `main`: `pfan_mode`, `pfan_manual`, `led_bright`, `night_mode`, `hb_link`, `hb_pool_sync`,
`hb_mqtt`, `hb_rep_ver`, `hb_work_mode`, `hb_power`, `hb_api_url`, `hb_metrics_p`, `hb_config_p`, `hb_ws_url`,
`hb_mqtt_host`, `hb_mqtt_port`, `hb_topic_tel`, `hb_topic_cmd`, `flt_life_h`, `flt_used_h`, `oc_preset`,
`oc_pwr_limit`, `oc_stepdown`, `wx_lat`, `wx_lon`, `wx_place`, `unit_temp`, `unit_wind`, and `hb_migrated` (one-time
import marker). The stock firmware's namespaces (`device`, `device_state`, and others) are read, never written.
