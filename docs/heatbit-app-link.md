# Heatbit app link

The Heatbit app link lets the official Heatbit phone app keep working with your own Bitair after you install this
firmware: it shows the unit online with hashrate, power, CO₂, and TVOC, and its fan and on/off controls work.

- **Optional and off by default.** Nothing connects to Heatbit until you turn the link on.
- **Sets itself up.** Every Bitair keeps a copy of the Heatbit firmware in its own flash. The firmware reads the
  Heatbit server settings from that copy, so there's nothing to type in. Entering them by hand is the fallback.
- **For your own device.** It uses the identity the stock firmware stored on your unit (NVS namespace `device`, keys
  `uuid` and `worker_id`, opened read only). It never creates, registers, or copies an identity.
- **No addresses in this repository.** The firmware ships with every server setting empty and finds them on your
  unit at runtime.
- **Heatbit firmware updates are disabled.** There is no Heatbit OTA client, and any firmware-update address is
  refused (see [Safety](#safety)).

Heatbit publishes the Bitair firmware under GPL-3.0 and its documentation allows owners to build and install changed
firmware on a Bitair they own. This link reuses message code from that firmware (see [NOTICE](../NOTICE)). It is not
made or endorsed by Heatbit Inc.

## Turn the link on

On the **Air** page, tick **Link** in the Heatbit app section, or:

```sh
curl -X PATCH http://<device-ip>/api/system -H 'Content-Type: application/json' -d '{"heatbitLink":1}'
```

Within about a minute the status pill shows **Connected**, and the app shows the unit online. That's all.

## Where the server settings come from

At boot, when the saved server settings are incomplete, the firmware looks for them in the Heatbit firmware copies on
the unit: the factory slot and, if an update left one there, a newer copy in an OTA slot. It only uses copies whose
whole image verifies, prefers the newest Heatbit version, and runs the same static string search as
`tools/extract_heatbit_endpoints.py`. Every value goes through the same checks as a value you save by hand, so
malformed values and anything that looks like a firmware-update address are refused. It saves what it finds in NVS
and never logs the values.

- It runs once per set of Heatbit copies. Restarts don't scan again, and neither does a boot after you cleared the
  settings on purpose. If a copy can't be read or verified, it tries again a minute later and at the next boot.
- It doesn't replace settings you entered yourself. **Detect from stock firmware** in Settings, under **Advanced**, **Heatbit
  App Link** (or `POST /api/bitair/heatbit/detect`) scans again and replaces them.
- The settings page shows the result, for example "Found in the Heatbit firmware on the unit (factory 0.0.30)".

The values come from the unit's own flash, not from the network, so the 10 minute rule below doesn't apply to them.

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

The device refuses `heatbitLink` until the four required settings are set.

## Entering them by hand (fallback)

You only need this if the unit has no Heatbit firmware copy left, or the copy doesn't have the settings. You need
your own full flash backup, made before you installed this firmware (see the [README](../readme.md#install)), and
Python 3.

```sh
python3 -I tools/extract_heatbit_endpoints.py my_bitair_backup.bin -o heatbit-endpoints.json
```

The script reads the stock firmware image in your backup and searches it for the server addresses, the same way the
firmware does. It opens no network connection. It prints which fields it found and writes a JSON file with only the
server settings, never your identity. Use `--quiet` to hide the values on screen. Keep `heatbit-endpoints.json`
private. Don't post it, commit it, or attach it to an issue.

The MQTT port is a number inside the firmware code, not text, so it's found with a heuristic. If it isn't found, set
it yourself.

The endpoints receive your unit's identity, and any device on your network can reach the web API. So the firmware
only accepts new endpoint values over the API in the **first 10 minutes after the unit is plugged in** (a power-on,
not a restart from the web UI or a crash). Unplug the unit, plug it back in, and save within 10 minutes. Clearing the
values, saving the current values again, and **Detect from stock firmware** work any time. The settings page shows
whether the window is open.

Either paste them into Settings, under **Advanced**, **Heatbit App Link**, and click **Save**, or send the JSON file:

```sh
curl -X PATCH http://<device-ip>/api/system -H 'Content-Type: application/json' -d @heatbit-endpoints.json
```

The settings are stored in NVS and survive restarts and firmware updates. Malformed values and anything that looks
like a firmware-update address are refused with HTTP 400.

## Options

### Pool from the app

`heatbitPoolSync` (on by default) applies the pool chosen in the app to the primary AxeOS pool. With it on, local pool
edits are replaced by the app's pool within about 30 seconds. The new pool is used without a restart when the primary
pool runs on Stratum V1. If the old pool is dead (no pool answers, or the fallback pool is in use), the unit tries the
new pool at its next check of the primary pool, within about a minute. Some changes are only saved, and
`heatbitRestartRequired` is 1 until you restart: when the primary pool runs on Stratum V2, or when the old connection
doesn't stop within 2 minutes. In the second case no restart is needed if the old pool fails later or another change
from the app is applied. The Air page shows the app's pool, so you can turn sync off first and check it.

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
| Fan Light, Medium, Turbo | purifier fan mode Light, Medium, or Turbo. Turning the unit on this way starts mining |
| Fan Off | unit off: mining pauses, then the fan stops |
| Heater mode | mining runs |
| Air purifier mode | mining pauses, the fan keeps running |

Manual and Temp target modes set in the web UI show as Medium in the app.

If you paused mining yourself with POST `/api/system/pause`, the pause ends with POST `/api/system/resume`, or when the
app turns the unit on or picks heater mode. Another fan speed in the app, a pool change from the app, or turning the
link off leaves it in place.

## Turning it off

Untick **Link**, or PATCH `{"heatbitLink":0}`. The connections close at once and a mining pause set by the app is
released. If a pool change from the app is in progress, it finishes first, which takes 2 minutes at most. Clearing a
required server setting releases the pause the same way. **Clear all** in Settings removes the server settings too. They stay cleared after a restart until you use
**Detect from stock firmware** or enter them again.

## Safety

- No Heatbit OTA client, no certificate enrollment, no device registration. The build fails if someone adds OTA or
  enrollment options.
- The allowlist is built from your settings: only `<API URL><metrics path>` and `<API URL><pool config path>` over
  HTTPS, the WebSocket URL over WSS, and the MQTT host. Anything with `/version`, `/download`, `ota`, `firmware`,
  `.bin`, `..`, or an `fw.*` host is refused, both when saved and before every request. HTTP redirects are disabled.
- HTTPS and WSS use the ESP-IDF certificate bundle.
- The identity and the pool password are never logged or shown in the API.
- Endpoint changes over the API need someone at the unit: they're only accepted in the 10 minutes after plugging it
  in. Without that, any device on the network could point the link at its own server and collect the identity, which
  can't be changed. **Detect from stock firmware** can only restore the values from the Heatbit copy on the unit, so
  it's allowed any time. Other settings, like the pool, can still be changed by anyone who reaches the web API, so keep
  the device on a trusted network.
- The search for the settings only reads the Heatbit copies in flash. It never writes to them, and it skips any copy
  that doesn't verify or that an update is replacing.

## API

`GET /api/bitair/heatbit` returns the endpoint settings, `heatbitEndpointsEditableS` (seconds left to change them over
the API, 0 when closed), and the result of the search in the Heatbit firmware: `heatbitDetectState` (for example
`saved`, `kept`, `not found`, `no stock image`, `running`), `heatbitDetectSource` (slot and Heatbit version, for
example `factory 0.0.30`), and `heatbitDetectFields` (0 to 8). `POST /api/bitair/heatbit/detect` searches again.
`GET /api/system/info` has the link status fields (`heatbitLink`, `heatbitConfigured`, `heatbitStatus`,
`heatbitConnected`, `heatbitLastCommand`, `heatbitLastError`, and more). See [patch-layout.md](patch-layout.md#api)
for the full list of Bitair fields.
