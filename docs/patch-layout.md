# Patch layout

This fork is upstream ESP-Miner plus a patch set. The history is upstream's history up to the tag in
`UPSTREAM_VERSION`, then this fork's commits on top. Upstream syncs replay those commits onto each new upstream tag
(see [MAINTAINING.md](../MAINTAINING.md)), so the layout keeps almost all code in files upstream never touches and
only small hooks in upstream files.

## Fork-owned files (no conflicts)

| Path | What |
|---|---|
| `main/bitair/` | Bitair board: purifier fan logic and safety rules, sensors, LED, VBUS, filter estimate, air history, presets and step-down, input power estimator and limiter (`bitair_power.*`), update policy, trial and return to stock (`bitair_ota*`), boot-time chip lock check (`bitair_lock*`, see [chip-lock.md](chip-lock.md)), project name and update repository (`bitair_project.h`), settings validation, `/api/bitair/*` |
| `main/heatbit_cloud/` | Heatbit app link: protocol (ported, see NOTICE), runtime endpoints and allowlist, the endpoint search in the stock image on the unit (`hb_stock_scan.c`), connection task |
| `main/http_server/axe-os/src/app/bitair/` | Web UI: Air page, dashboard strip, presets, power limits, return to stock, update checks (SHA-256, image check), Heatbit app link settings, Open-Meteo client, and their tests |
| `test/bitair_host/`, `test/heatbit_host/` | Host unit tests (no ESP-IDF needed) |
| `tools/` (new files) | endpoint extractor, otadata maker, privacy check, sync script, mock API |
| `docs/`, `TRADEMARKS.md`, `CONTRIBUTING.md`, `MAINTAINING.md`, `UPSTREAM_VERSION` | documentation and sync metadata |
| `.github/workflows/`, `.github/bitair/` | this fork's CI (upstream's workflows are removed) |

`readme.md`, `flashing.md`, `AGENTS.md`, `NOTICE`, `UPSTREAM_VERSION`, `SECURITY.md`, `.github/workflows/*`, and
`.github/ISSUE_TEMPLATE/*` are listed in `.github/bitair/ours.txt`: on a sync conflict the fork's version wins
automatically. The fork removes upstream's issue templates, because Issues are off.

## Hooks in upstream files

| File | Hook |
|---|---|
| `CMakeLists.txt` | note that an old local `sdkconfig.defaults.heatbit` is ignored |
| `main/CMakeLists.txt` | Bitair and Heatbit sources, include dirs, and IDF components |
| `main/Kconfig.projbuild` | "Project name and updates" menu (`BITAIR_PROJECT_NAME`, `BITAIR_UPDATE_REPO`) and "Heatbit app link" menu (feature switch, MQTT, reported version) |
| `main/idf_component.yml` | `espressif/mqtt` (moved out of ESP-IDF in v6) |
| `main/nvs_config.c`, `main/nvs_config.h` | Bitair and Heatbit settings in the settings table (with the preset migration marker `oc_preset_mig` and `oc_preset_fw`, the last build that kept it), one-time import of the stock Wi-Fi settings, a string write of a missing key's default value that really stores the key, and setters that don't skip a value while an older write of the same setting is still queued, `nvs_config_wait_current()` |
| `main/main.c` | update trial check right after NVS init; `bitair_fw_lineage_check()` right after the firmware fingerprint check; start the Bitair task and the Heatbit app link on Bitair boards. On all boards: a flag when a failed ASIC init left no mining tasks |
| `main/system.c`, `main/system.h` | `SYSTEM_firmware_fingerprints()`: the previous and the current firmware fingerprint, for the preset migration marker |
| `main/tasks/power_management_task.c` | apply the input power limiter's frequency/voltage caps and pause (Bitair only). On all boards: retry a start that found no chip, with the power off in between, a power off that failed, and a core voltage that wasn't accepted, and hold a higher frequency until then |
| `main/power/TPS546.c`, `TPS546.h` | a counter of failed READ_VIN/IOUT/VOUT reads (limiter sensor check), a failed VOUT_MODE read uses the last good value, and no voltage is sent when there is none |
| `main/device_config.c`, `main/device_config.h`, `main/device_pins.h` | the `bitair` board entry, fan cap, BAP off on purifier pins |
| `main/adc.c`, `main/adc.h` | an auxiliary ADC channel (VBUS) |
| `main/thermal/*`, `main/tasks/fan_controller_task.c`, `main/display.c` | Bitair fan path, EMC2101 fan cap, ASIC diode grace time, no display |
| `main/http_server/http_server.c`, `http_server.h` | `bitair_validate_patch()` and `bitair_patch_preset()` in PATCH `/api/system` (a preset wins over `frequency` and `coreVoltage` in the same request), register `/api/bitair/*`, Bitair branch in `POST /api/system/OTA`, `OTAWWW` refused on Bitair, `HTTP_send_json_error` exported, a saved or deleted pool is loaded once the settings cache has it |
| `main/http_server/system_api_json.c` | add `projectName`/`updateRepo` and `miningStartIssue` (all boards) and the Bitair and Heatbit fields to `/api/system/info` |
| `axe-os/.../components/update/*`, `services/github-update.service.*` | release check of the configured repository, verified install, stock-copy confirmation, trial status, no custom web UI on Bitair |
| `axe-os/.../app-routing.module.ts`, `app.module.ts` | the `air` route and the dashboard strip component |
| `axe-os/.../layout/app.menu.component.ts` | the Air menu entry, shown on Bitair only |
| `axe-os/.../home/home.component.*` (+ spec) | the dashboard strip, the message from `miningStartIssue` when the mining chip didn't start, and on a Bitair: Input (est.) and core power, the 15 V input (VBUS) as Input Voltage, the step-down limit on the ASIC temperature bar |
| `axe-os/.../settings/settings.component.*` | presets and power limits above, the Heatbit app link section and the danger zone (return to stock) below the settings form |
| `axe-os/.../edit/edit.component.*` | on a Bitair: the upstream fan controls are hidden, the Temp target setpoint stays editable, a line says what Save covers |
| `axe-os/.../pool/pool.component.*` | notice when the Heatbit app link manages the primary pool |
| `axe-os/.../swarm/swarm.component.ts` | Swarm model name and colour for a Bitair |
| `axe-os/.../layout/app.topbar.component.html`, `app-routing.module.ts`, `src/index.html` | the AxeAir name next to the logo and in browser tab titles |
| `main/http_server/axe-os/api/system/asic_settings.c` | Bitair frequency and voltage lists, `deviceModel` `Bitair` |
| `.gitignore` | private files (`sdkconfig.defaults.heatbit`, `.privacy-patterns.local`, `build-*/`) |

The Bitair API fields are deliberately not in `main/http_server/openapi.yaml` (a large upstream file). They are
listed below instead.

## API

All Bitair-only unless noted. Settings are written with PATCH `/api/system` and validated by `bitair_validate_patch()`.

### Settings (PATCH `/api/system`, also in `/api/system/info`)

| Field | Values |
|---|---|
| `purifierFanMode` | `off`, `silent` (Light), `auto` (Medium), `turbo`, `manual`, `autotemp` (Temp target) |
| `purifierManualFanPercent` | 0 to 75 |
| `ledBrightness`, `nightMode` | 0 to 100, 0 or 1 |
| `filterLifeHours`, `filterUsedHours` | 100 to 20000, hours (0 resets) |
| `ocPreset`, `ocBeyondSpecAck`, `ocPowerLimit`, `ocAutoStepDown`, `ocChipLimitC` | see [overclock-presets.md](overclock-presets.md) |
| `inputCurrentLimitMa`, `inputBeyondSpecAck` | 1000 to 2000, up to 2250 with the acknowledgement, see [power-safety.md](power-safety.md) |
| `updateRepo` | `owner/repo`, see [updates.md](updates.md) |
| `weatherLat`, `weatherLon`, `weatherPlace` | -90 to 90, -180 to 180, up to 63 characters |
| `unitTemp`, `unitWind` | `c` or `f`, `kmh` or `mph` |
| `heatbitLink`, `heatbitPoolSync`, `heatbitMqtt`, `heatbitReportedVersion` | see [heatbit-app-link.md](heatbit-app-link.md) |
| `heatbitApiUrl`, `heatbitMetricsPath`, `heatbitPoolConfigPath`, `heatbitWsUrl`, `heatbitMqttHost`, `heatbitMqttPort`, `heatbitMqttTelemetryTopic`, `heatbitMqttCommandsTopic` | endpoint settings (only in GET `/api/bitair/heatbit`, not in info) |

### Status (`/api/system/info` and the `/api/ws/live` stream)

`purifierInputMode`, `purifierInputDuty`, `purifierInputPeriodUs`, `purifierOffState` (`none`, `cooldown`, `off`),
`purifierOffPaused` (1 while Off holds mining paused), `fanDutyReg`, `fanPercent`, `fanMaxPercent`,
`fanOverride` (`none`, `mining-min`, `temp`, `temp-unknown`, `overheat`, `preset-min`, `power-trip`, `off-cooldown`),
`fanTach` (always 0: the purifier fan has no tach line to this board), `airSensorOk`, `airCO2` (ppm, an estimate from
the gas sensor, eCO₂), `airTVOC` (mg/m³), `airCH2O` (mg/m³), `airQuality`, `roomTemp` and `roomHumidity` (the AHT20
inside the unit, which reads warmer and drier than the room), `inputVoltageVbus`, `filterRemainingPercent`,
`ocPresetActive`, `ocChipRecoverC`, `ocVrLimitC`, the thermal step-down fields `thermalLimitMhz`,
`thermalLimitReason`, `thermalLimitAtFloor`, `thermalLimitSteps`, `thermalLimitReleases`, `thermalLimitAgeS`, the
combined cap `frequencyLimitMhz` and `frequencyLimitReason`, the `heatbit*` link status fields (including
`heatbitLastError` and `heatbitLastErrorAgeS`, -1 when there is none), the input power fields of
[power-safety.md](power-safety.md), and the `ota*`/`stock*` update fields of [updates.md](updates.md). Unavailable
sensor values are `-1`.

`miningStartIssue` (all boards, always there): a text for the user when mining couldn't start, or `""`.

`/api/system/asic` reports `deviceModel` `Bitair` and `swarmColor` `teal` on a Bitair. Inside the firmware the board
stays in the Gamma family (same chip, regulator, and power path), and `/api/system/info` is unchanged.

`preset-min` stays in the list for older clients, but it can't show up with the current presets. Since air.7 every
preset's minimum fan is Light, and the `mining-min` rule already keeps the fan at Light or higher while the chip is
powered, so a preset never has to raise it.

### Endpoints

- `GET /api/bitair/history`: `{intervalS, count, lastAgeS, co2[], tvoc[], temp[], rh[], fan[]}`, oldest first, `null`
  for gaps, 2-minute averages for up to 24 h.
- `GET /api/bitair/presets`: the preset table and step-down limits.
- `GET /api/bitair/heatbit`: the Heatbit endpoint settings, whether they are complete, and where they came from.
- `POST /api/bitair/heatbit/detect`: find the Heatbit endpoints in the stock image on the unit again.
- `GET /api/bitair/power`, `POST /api/bitair/power-clear`: see [power-safety.md](power-safety.md).
- `GET /api/bitair/ota`, `POST /api/bitair/return-to-stock`, `POST` and `GET /api/bitair/ota/github` (install a
  release on the device): see [updates.md](updates.md).

## NVS keys added

All in namespace `main`: `pfan_mode`, `pfan_manual`, `led_bright`, `night_mode`, `hb_link`, `hb_pool_sync`,
`hb_mqtt`, `hb_rep_ver`, `hb_work_mode`, `hb_power`, `hb_api_url`, `hb_metrics_p`, `hb_config_p`, `hb_ws_url`,
`hb_mqtt_host`, `hb_mqtt_port`, `hb_topic_tel`, `hb_topic_cmd`, `flt_life_h`, `flt_used_h`, `oc_preset`,
`oc_pwr_limit`, `oc_stepdown`, `oc_chip_lim`, `wx_lat`, `wx_lon`, `wx_place`, `unit_temp`, `unit_wind`, `update_repo`,
`in_cur_lim_ma`, `oc_preset_mig`, `oc_preset_fw` and `oc_preset_keep` (preset migration marker, see
[overclock-presets.md](overclock-presets.md)), and `hb_migrated` (one-time import marker). Namespace `bitair_ota`, key `trial`: the update trial
record (written synchronously). The stock firmware's namespaces (`device`, `device_state`, and others) are read, never written.

AxeAir finds the board from Heatbit's own keys in namespace `main` (`boardversion` `bitair`, `asicfrequency`,
`asicvoltage`). There is no fallback detection from the Heatbit namespaces: if `main` is wiped (for example by a
merged image written at `0x0`), AxeAir boots as an unknown board without the purifier, limiter, and preset logic.
Restore your backup in that case. This is one more reason the install never writes at `0x0`.
