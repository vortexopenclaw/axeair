# Air page

Bitair only. The **Air** entry appears in the AxeOS menu when the board version is `bitair`. The dashboard also gets a
compact strip above the regular widgets with the air status, eCO₂, TVOC, the sensor temperature and humidity, the
four main fan modes, and a link to the Air page. Off on the strip asks once before it pauses mining.

On a Bitair the dashboard's Power card shows **Input (est.)**, the estimated power from the 15 V input that the fuse
limiter watches, with the measured core power below it. **Input Voltage** is the 15 V input (VBUS) with a 15 V marker.
The ASIC temperature bar marks the Auto Step-down limit (67 °C unless you lowered it). Settings shows only the **Temp
target setpoint** of the upstream fan controls, because the purifier fan is set on this page.

## Why a separate page

The AxeOS dashboard is a grid of mining widgets that users rearrange, and the layout is saved in the browser.
Putting the full purifier controls into that grid would mean a board-specific widget inside upstream's layout code,
which conflicts with upstream changes and crowds the mining view. So the dashboard keeps one compact strip for the
everyday action (fan mode), and the Air page holds the rest, like AxeOS's Pool, Network, and Settings pages.

The page has two tabs at the top: **Indoor** (everything below, up to Outdoor) and **Outdoor**.

## Indoor

- **Status banner**: Good, Moderate, Fair, or Poor, with the thresholds of the stock firmware:

  | Status | Rule |
  |---|---|
  | Good | TVOC at most 0.299 mg/m³ and CO₂ at most 599 ppm |
  | Poor | TVOC above 1.2 mg/m³ or CO₂ above 1500 ppm |
  | Fair | TVOC above 0.6 mg/m³ or CO₂ above 1000 ppm |
  | Moderate | everything else |

- **eCO₂ (estimated), TVOC, and formaldehyde** with rating bars. The gas sensor (TPM300A) estimates CO₂ from the
  gases it measures. It isn't a true CO₂ (NDIR) sensor, so it stays close to 400 ppm in most rooms.
- **Sensor temp and Sensor humidity** from the AHT20. The sensor sits inside the unit, which warms it, so it reads
  warmer than the room (about 6 °C, 11 °F, on our unit) and its humidity reads lower. There's no correction for this
  yet. The temperature follows the °C/°F setting.
- **Purifier**: fan mode (Off, Light, Medium, Turbo, Manual, Temp target), manual speed (0 to 75 %, the hardware
  maximum), status tiles (fan output, **Front panel request**, safety override, and VBUS voltage), display LED
  brightness, and night mode (LED off). Off pauses mining, see [Off](#off). **Front panel request** is what the
  purifier's own buttons last asked for. AxeAir follows a button press when it happens, so the fan mode can differ
  from it after a change here or in the app. The Temp target setpoint is in Settings, next to the frequency and
  voltage.
- **HEPA filter** life estimate (below).
- **Last 24 hours** charts: eCO₂, TVOC, sensor temperature and humidity, and fan speed, as 2-minute averages kept in
  RAM, lightly smoothed, with a minimum axis range so steady readings stay flat. They start empty after a restart.
- **Power** card: the input current and power estimate against the limit, the measured core power, the frequency that
  runs, and the limiter state. A step-down shows why. After an input power trip it says the unit is capped at
  525 MHz / 1175 mV, the internal recovery point. See [power-safety.md](power-safety.md).
- **Noise** comes from the purifier fan, so the fan mode sets it. The performance presets in Settings only change the
  chip's frequency and voltage, and every preset runs with the fan on Light. That's why there's no Quiet preset.
- **Heatbit app** section: **Link** toggle, status, last command, the app's pool, and the last error with its age. A
  normal close by the server isn't shown as an error. **Link** can't be ticked until the unit has the Heatbit server
  settings, found in its Heatbit firmware copy or entered in Settings. See [heatbit-app-link.md](heatbit-app-link.md).
- **Chip lock** card: Secure Boot, Flash Encryption, NVS key, and settings storage, read at boot.

## Off

Off pauses mining, the same way the Heatbit app's Off does. It works the same from all three places:

- the fan mode buttons on the dashboard strip and the Air page (PATCH `{"purifierFanMode":"off"}`)
- the purifier's own buttons (the Off request on GPIO40)
- the Heatbit app, when the app link is on

What happens:

1. Mining pauses through the regular AxeOS pause (`miningPaused`). The ASIC drops to 50 MHz, its core rail turns off,
   and it is held in reset.
2. The fan keeps running at Light (`fanOverride` is `off-cooldown`) until the chip is below 45 °C and the voltage
   regulator below 50 °C. The chip sensor can't be read once the ASIC is unpowered, so the firmware uses the last
   reading from before the pause plus time: at least 30 seconds, and at most 3 minutes for the chip. The regulator
   sensor stays readable, so if it's still at 50 °C or more after 3 minutes the fan keeps going until it cools, for
   15 minutes at most.
3. The fan stops (`purifierOffState` is `off`).

If the unit restarts while the purifier is Off (a power cut, an update), mining stays paused and the firmware skips
the ASIC start at boot. Picking a fan mode later starts the ASIC and mining as usual.

Picking any other fan mode, from any of the three places, resumes mining. Off only releases a pause that it set
itself. A pause from the app's fan-only work mode stays in place. A pause from POST `/api/system/pause` also stays in
place, whether it was sent before or during Off. It ends with POST `/api/system/resume`, or when the Heatbit app turns
the unit on or picks heater mode. Another fan speed in the app doesn't end it while the unit is on. While the purifier
is Off, mining stays paused even if another pause is released. Pick a fan mode to resume.

From a stop, the fan starts at 50 % for 0.8 seconds and then goes to its setting. The fan controller's own default is
100 % for up to 3.2 seconds, which is loud and past the 75 % cap.

Safety rules still win during and after the cooldown: overheat protection and the 65 °C rule run the fan at Turbo,
and an input power trip keeps it at Medium or more until the cooldown is done. After that the chip is off, so the fan
stops even while a trip is still held.

When the local fan mode leaves Off after the app turned the unit off, the app link sets its power flag back to on, so
the app doesn't keep mining paused. The app sees Off from AxeOS or the purifier buttons as fan mode `off`.

The dashboard strip and the Air page show **Mining paused (purifier off)** while this pause is active. API:
`purifierOffState` (`none`, `cooldown`, `off`) and `purifierOffPaused` (1 while Off holds mining paused).

## HEPA filter estimate

The firmware counts fan run time weighted by fan speed: one hour at Turbo counts as one hour, one hour at Light as
about half an hour, and the fan off counts nothing. It saves the total to NVS at most every 30 minutes to spare the
flash, so up to 30 minutes can be lost at a power cut.

The filter life setting (default 4380 hours at full speed, about 6 months at Turbo or 8 months at Medium around the
clock) is an **estimate**, not a measurement. Dusty or smoky rooms wear filters faster. Change it to match your
filter maker's advice. After a filter change, click **I replaced the filter**.

API: `filterLifeHours` (100 to 20000) and `filterUsedHours` (PATCH `{"filterUsedHours":0}` resets it). Info also has
`filterRemainingPercent`.

## Outdoor

Weather (temperature, feels like, high and low, condition, wind, and humidity) and outdoor air quality (US AQI, PM2.5,
and PM10) for a location you choose.

- **Your browser fetches the data** from Open-Meteo's forecast and air-quality APIs. The device never contacts a
  weather service. No API key, no account.
- **Location**: search a city or postal code (Open-Meteo geocoding, also from the browser), or enter latitude and
  longitude. The place name and coordinates are saved on the device (`weatherPlace`, `weatherLat`, `weatherLon`), so
  every browser shows the same place.
- **Units**: `unitTemp` (`c` or `f`) and `unitWind` (`kmh` or `mph`), also saved on the device.
- The page refreshes outdoor data every 15 minutes while it is open.
- When indoor and outdoor ratings differ, the page suggests opening a window or keeping it closed.

Attribution: weather and air quality data by [Open-Meteo.com](https://open-meteo.com/), licensed under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Air quality data includes CAMS (Copernicus Atmosphere
Monitoring Service) forecasts.
