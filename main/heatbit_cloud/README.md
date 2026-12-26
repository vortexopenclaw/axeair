# Heatbit app link (Bitair)

Lets the official Heatbit phone app monitor and control a Bitair that runs
this firmware. It uses the cloud identity the stock firmware stored in NVS and
talks the protocol the stock firmware (bitair-miner v0.0.38) uses on units
without a client certificate. Owner guide: [docs/heatbit-app-link.md](../../docs/heatbit-app-link.md).

- Built with `CONFIG_HEATBIT_CLOUD=y` (default), started on Bitair boards only.
- Backend endpoints are not in this source. They are runtime settings stored
  in NVS (`heatbitApiUrl`, `heatbitMetricsPath`, `heatbitPoolConfigPath`,
  `heatbitWsUrl`, `heatbitMqttHost`, `heatbitMqttPort`,
  `heatbitMqttTelemetryTopic`, `heatbitMqttCommandsTopic`), empty by default.
  At boot, when they're incomplete, `heatbit_cloud.c` finds them in the
  verified stock Heatbit images on the unit (factory, or a newer copy in an
  OTA slot) with the static string search of `hb_stock_scan.c`, a port of
  `tools/extract_heatbit_endpoints.py`, and saves them. POST
  `/api/bitair/heatbit/detect` searches again. Owners can also set them in
  Settings or with PATCH `/api/system` (only right after a power-on). GET
  `/api/bitair/heatbit` returns them.
- `heatbitLink` (off by default) is refused until the four REST/WebSocket
  settings are set and valid. While the link is off or not configured, the
  task makes no network connections.

Heatbit's own documentation allows owners to build and install modified
firmware on their own Bitair (`doc/installing-your-own-firmware.md`,
`TRADEMARKS.md` "Your own device" in heatbitinc/bitair-firmware). If you
distribute a build, follow their trademark rules.

## Origin of the code

`hb_protocol.c` ports these parts of Heatbit's published GPL-3.0 firmware
(heatbitinc/bitair-firmware, commit 14ec84b), Copyright (C) 2025-2026 Heatbit
Inc.:

| Published file | Ported as |
|---|---|
| `backend_auth/backend_auth.c` `encrypt_auth_token` | `hb_fernet_token`, `hb_ws_headers` |
| `heatbit/ws_backend_service.c` command handlers, ack, status messages, air quality | `hb_command_*`, `hb_build_ack`, `hb_build_ws_*`, `hb_air_quality_*` |
| `heatbit/pool_config.c` | `hb_pool_config_parse` (same validation) |
| `heatbit/metrics_service.c` `build_metrics_payload` | `hb_build_metrics` |
| `heatbit/security_info.c` | `hb_security_add_to_json` |
| `heatbit/mqtt_service.c` `build_state_payload`, `format_topic` | `hb_build_telemetry`, `hb_format_topic` |
| `heatbit/backoff.c` | `hb_backoff_*` |
| `device_identity/device_id.c` | `hb_uuid_valid`, `hb_worker_id_valid`, `load_identity` |

`heatbit_cloud.c` (task, transport, AxeOS integration) is new. See the
repository NOTICE.

## Published client vs. stock v0.0.38 without a client certificate

| | Published client (repo) | Stock v0.0.38, no certificate | This build |
|---|---|---|---|
| Client certificate | mutual TLS on every channel, cert issued at manufacturing | the code supports it, but units without a certificate have an empty `dev_cert` NVS namespace | none |
| REST auth (metrics, pool config) | mTLS only | mTLS if a cert exists, else HTTP Basic `uuid:worker_id` | HTTP Basic `uuid:worker_id` |
| WebSocket auth | `Auth` Fernet header + mTLS | `Auth` Fernet header, CA bundle | `Auth` Fernet header, CA bundle |
| Fernet token | key = UUID's 32 hex chars, HMAC key 0..15, AES key 16..31, ts = uptime s | same | same (verified against Python `cryptography`) |
| WS headers | `Auth`, `Miner: <uuid>`, `Model: bitair` | same | same |
| MQTT | TLS with client cert, no user/password, does not start without a cert | plain TCP, client id and user = UUID, password = worker_id | plain TCP like stock (`heatbitMqtt`, default on) |
| Metrics body | `miner_id, ssid, mhs_5s, fan_mode, work_mode, power_pin, firmware_version, sensor_data{voc,gas,co2}, miner_consumption (int), temp_sensor_fault, security{...}` | same field set | same |
| Pool config | POST form `miner_id=<uuid>`, reply `{"body":{url,worker,password,psu_power_limit}}` | same | same parser and validation |
| WS status | air `{voc/1000, co2, gas, air_quality_status, color, miner_id}`, miner `{miner_consumption, heater_consumption, mhs_5s, miner_id}`, power `{work_mode, fan_mode, power_pin, power_mode, miner_id}` every 10 s and on change | same | same |
| Commands / ack | `work_mode`, `fan_mode`, `monitor_logging_enabled`; ack = command + `success`, `error`, `miner_id` | same | same |
| MQTT telemetry | 30 s, field list without `stratum_diag` | 30 s, adds `stratum_diag` | published field list |
| Unregistered device | none | update-info code 40502 triggers a device-create call with a key embedded in the image | not implemented, reported as `heatbitLastError` |
| Cert enrollment | renewal only (`CONFIG_HEATBIT_ENROLL_ENABLED`, CSR signed with the current cert); first cert only at manufacturing | n/a | not implemented |
| OTA | device pull from the OTA server | same | none (see Safety) |

So the published client has no no-certificate path, and nothing in it can
give a unit its first certificate. This build follows what the stock firmware
does on units without a certificate.

## Command mapping

| App command | AxeOS action |
|---|---|
| `fan_mode` off | app power off: pause mining (AxeOS pause path), then `purifierFanMode=off`. The fan stays at >= silent until the ASIC is unpowered, then stops. |
| `fan_mode` silent / auto / turbo | `purifierFanMode` = the same value, app power on, mining resumes in heater mode |
| `work_mode` heater | mining runs (if the app has the unit on) |
| `work_mode` air_purifier | mining paused, fan keeps running |
| `monitor_logging_enabled` | debug logging of this component on/off |

The app state (`heatbitPower`, `heatbitWorkMode`) persists across reboots in
the AxeOS namespace. Turning the link off releases a pause the link set.
`fan_mode` reported to the app: `off` while the app has the unit off,
otherwise `purifierFanMode` (manual and autotemp are reported as `auto`).

## Pool from the app

`heatbitPoolSync` (default on) applies the pool from the pool-config reply to
the primary AxeOS pool whenever it differs (URL, port, TLS, user, password).
The switch is live: mining pauses, the stratum connection closes, the pool is
reloaded and mining resumes. If stratum does not stop within 120 s, the pool
is saved and `heatbitRestartRequired` is set. While the fallback runs or no
pool answers, nothing has to stop: the pool is reloaded at once and the
coordinator's next probe uses it. An SV2 primary needs a restart. `psu_power_limit` is logged and
shown as `heatbitAppPsuPowerLimit` but ignored. The app's pool is always shown
as `heatbitAppPoolUrl` / `heatbitAppPoolUser`, so you can check it with
`heatbitPoolSync=0` before letting it take over.

## Security block (metrics)

| Field | Value sent | Source |
|---|---|---|
| `device_cert.enrolled` | `false` | no client certificate (stock sends the same in that case) |
| `secure_boot` | eFuse | `esp_secure_boot_enabled()` |
| `flash_encryption` | eFuse | `esp_efuse_is_flash_encryption_enabled()` |
| `key_purposes[6]` | eFuse | `esp_efuse_get_key_purpose(BLOCK_KEY0..5)` |
| `sb_key_revoked[3]` | eFuse | `SECURE_BOOT_KEY_REVOKE0..2` |
| `dis_pad_jtag`, `dis_usb_jtag`, `dis_download_mode`, `security_download` | eFuse | same eFuse fields as stock |
| `app_secure_version` | eFuse | `SECURE_VERSION` |
| `running_partition` | running slot | the slot this firmware runs from, or `CONFIG_HEATBIT_REPORTED_PARTITION` if a build sets it |
| `bootloader{version, idf, secure_version}` | bootloader description | the Heatbit bootloader stays on the unit, so the values match stock |

The chip, eFuses and bootloader are the same ones stock reads, so every
field except `running_partition` is what stock would send.

## Reported version

`heatbitReportedVersion` is sent as `firmware_version` and MQTT
`app_version`. It is empty by default, which reports the real firmware
version. Owners can set it, for example to the stock version their unit last
ran, if the backend expects one.

## Safety

- No Heatbit OTA client, no enrollment, no device registration.
- Static guards: `#error` if HEATBIT_OTA_*/HEATBIT_ENROLL_* options exist,
  and `test/heatbit_host/run.sh` fails if the component references the OTA
  API or if an endpoint value from a local `sdkconfig.defaults.heatbit`
  appears in a tracked file.
- URL allowlist, derived from the configured settings: only
  `<api url><metrics path>` and `<api url><pool-config path>` (https),
  `<ws url>` (wss) and the MQTT broker host. Anything that looks like a
  firmware download or version check (`/version`, `/download`, `fw.*` hosts,
  `.bin`, `..`) is refused when you save it and again before every request.
  Redirects are disabled.
- Anyone who can reach the device's web API can change these settings, the
  same as the pool settings. Keep the device on a trusted network.
- The NVS `device` namespace is opened read-only, and stock namespaces are never
  written. The UUID, worker_id and pool password are never logged or exposed
  in the API.

## Tests

`test/heatbit_host/run.sh` builds `hb_protocol.c` on the host with
AddressSanitizer/UBSan and OpenSSL, runs the unit tests (fake identity and
`example.invalid` hosts only), checks the Fernet tokens with Python
`cryptography`, and runs the static guards.
