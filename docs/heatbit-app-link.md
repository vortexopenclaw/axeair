# Heatbit app link

The Heatbit app link lets the official Heatbit phone app keep working with your own Bitair after you install this
firmware: it shows the unit online with hashrate, power, CO₂, and TVOC, and its fan and on/off controls work.

- **Optional and off by default.** Nothing connects to Heatbit until you set the server settings and turn the link on.
- **For your own device.** It uses the identity the stock firmware stored on your unit (NVS namespace `device`, keys
  `uuid` and `worker_id`, opened read only). It never creates, registers, or copies an identity.
- **No addresses in this repository.** The firmware ships with every server setting empty. You copy them from your
  own stock firmware backup.
- **Heatbit firmware updates are disabled.** There is no Heatbit OTA client, and any firmware-update address is
  refused (see [Safety](#safety)).

Heatbit publishes the Bitair firmware under GPL-3.0 and its documentation allows owners to build and install changed
firmware on a Bitair they own. This link reuses message code from that firmware (see [NOTICE](../NOTICE)). It is not
made or endorsed by Heatbit Inc.

## What you need

- Your own full flash backup, made before you installed this firmware (see the [README](../readme.md#install)).
- Python 3.

## 1. Find the settings in your backup

```sh
python3 -I tools/extract_heatbit_endpoints.py my_bitair_backup.bin -o heatbit-endpoints.json
```

The script reads the stock firmware image in your backup and searches it for the server addresses (a static string
search). It opens no network connection. It prints which fields it found and writes a JSON file with only the server
settings, never your identity. Use `--quiet` to hide the values on screen.

Keep `heatbit-endpoints.json` private. Do not post it, commit it, or attach it to an issue.

| Setting | API field | Required |
|---|---|---|
| API base URL, `https://host[:port]` | `heatbitApiUrl` | yes |
| Metrics path | `heatbitMetricsPath` | yes |
| Pool config path | `heatbitPoolConfigPath` | yes |
| WebSocket URL, `wss://host[:port]/path` | `heatbitWsUrl` | yes |
| MQTT broker host | `heatbitMqttHost` | for telemetry |
| MQTT port | `heatbitMqttPort` | for telemetry |
| MQTT telemetry topic, one `%s` for the device ID | `heatbitMqttTelemetryTopic` | for telemetry |
| MQTT commands topic, one `%s` for the device ID | `heatbitMqttCommandsTopic` | for telemetry |

The MQTT port is a number inside the firmware code, not text, so the script finds it with a heuristic and says so. If
it cannot, it falls back to 1883: check it.

## 2. Save them on the device

The endpoints receive your unit's identity, and any device on your network can reach the web API. So the firmware
only accepts new endpoint values in the **first 10 minutes after the unit is plugged in** (a power-on, not a restart
from the web UI or a crash). Unplug the unit, plug it back in, and save within 10 minutes. Clearing the values and
saving the current values again work any time. The settings page shows whether the window is open.

Either paste them into **Settings > Advanced: Heatbit app link** and click **Save**, or send the JSON file:

```sh
curl -X PATCH http://<device-ip>/api/system -H 'Content-Type: application/json' -d @heatbit-endpoints.json
```

The settings are stored in NVS and survive restarts and firmware updates. The device checks every value when you save
it: malformed values and anything that looks like a firmware-update address are refused with HTTP 400.

## 3. Turn the link on

On the **Air** page, tick **Link** in the Heatbit app section, or:

```sh
curl -X PATCH http://<device-ip>/api/system -H 'Content-Type: application/json' -d '{"heatbitLink":1}'
```

The device refuses `heatbitLink` until the four required settings are set. Within about a minute the status pill
shows **Connected**, and the app shows the unit online.

### Pool from the app

`heatbitPoolSync` (on by default) applies the pool chosen in the app to the primary AxeOS pool. With it on, local pool
edits are replaced by the app's pool within about 30 seconds. The Air page shows the app's pool, so you can turn sync
off first and check it.

### Reported version

`heatbitReportedVersion` is empty by default, which reports this firmware's real version to Heatbit. You can set it,
for example to the stock version your unit last ran, if the backend expects a stock version.

### Lag between the app and the web UI

The device sends the app a status update every 10 seconds and right after each app command, plus a metrics upload
every 30 seconds. The web UI updates every second. So CO₂ and TVOC in the app can lag or briefly differ from the web
UI. That is expected.

## Commands from the app

| App action | Effect |
|---|---|
| Fan Light, Medium, Turbo | purifier fan mode Light, Medium, or Turbo, mining on |
| Fan Off | unit off: mining pauses, then the fan stops |
| Heater mode | mining runs |
| Air purifier mode | mining pauses, the fan keeps running |

Manual and Temp target modes set in the web UI show as Medium in the app.

## Turning it off

Untick **Link**, or PATCH `{"heatbitLink":0}`. The connections close at once and a mining pause set by the app is
released. **Clear all** in Settings removes the server settings too.

## Safety

- No Heatbit OTA client, no certificate enrollment, no device registration. The build fails if someone adds OTA or
  enrollment options.
- The allowlist is built from your settings: only `<API URL><metrics path>` and `<API URL><pool config path>` over
  HTTPS, the WebSocket URL over WSS, and the MQTT host. Anything with `/version`, `/download`, `ota`, `firmware`,
  `.bin`, `..`, or an `fw.*` host is refused, both when saved and before every request. HTTP redirects are disabled.
- HTTPS and WSS use the ESP-IDF certificate bundle.
- The identity and the pool password are never logged or shown in the API.
- Endpoint changes need someone at the unit: they're only accepted in the 10 minutes after plugging it in. Without
  that, any device on the network could point the link at its own server and collect the identity, which can't be
  changed. Other settings, like the pool, can still be changed by anyone who reaches the web API, so keep the device
  on a trusted network.

## Private builds (optional)

If you build the firmware yourself for your own unit, you can pre-seed the defaults of these settings at build time:
copy `sdkconfig.defaults.heatbit.example` to `sdkconfig.defaults.heatbit` (gitignored) and fill it in. Such a build
uses the built-in endpoints only: values stored in NVS are ignored, and the API refuses changes. Never publish a
binary built this way.

## API

`GET /api/bitair/heatbit` returns the endpoint settings, `heatbitEndpointsFixed` (1 in a build with built-in
endpoints) and `heatbitEndpointsEditableS` (seconds left to change them, 0 when closed). `GET /api/system/info` has the link status fields
(`heatbitLink`, `heatbitConfigured`, `heatbitStatus`, `heatbitConnected`, `heatbitLastCommand`, `heatbitLastError`,
and more). See [patch-layout.md](patch-layout.md#api) for the full list of Bitair fields.
