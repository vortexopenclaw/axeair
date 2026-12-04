# Air page

Bitair only. The **Air** entry appears in the AxeOS menu when the board version is `bitair`. The dashboard also gets a
compact strip above the regular widgets with the air status, CO₂, TVOC, room temperature and humidity, the four main
fan modes, and a link to the Air page.

## Why a separate page

The AxeOS dashboard is a grid of mining widgets that users rearrange, and the layout is saved in the browser.
Putting the full purifier controls into that grid would mean a board-specific widget inside upstream's layout code,
which conflicts with upstream changes and crowds the mining view. So the dashboard keeps one compact strip for the
everyday action (fan mode), and the Air page holds the rest, like AxeOS's Pool, Network, and Settings pages.

## Indoor

- **Status banner**: Good, Moderate, Fair, or Poor, with the thresholds of the stock firmware:

  | Status | Rule |
  |---|---|
  | Good | TVOC at most 0.299 mg/m³ and CO₂ at most 599 ppm |
  | Poor | TVOC above 1.2 mg/m³ or CO₂ above 1500 ppm |
  | Fair | TVOC above 0.6 mg/m³ or CO₂ above 1000 ppm |
  | Moderate | everything else |

- **CO₂, TVOC, and formaldehyde** with rating bars. Formaldehyde uses the air sensor's third channel with the scale
  the stock firmware uses. It is not verified against a reference meter.
- **Room temperature and humidity** from the AHT20 sensor. The temperature follows the °C/°F setting.
- **Purifier**: fan mode (Off, Light, Medium, Turbo, Manual, Temp target), manual speed (0 to 75 %, the hardware
  maximum), status tiles (fan output, the mode the purifier's own controls request, safety override, and VBUS
  voltage), display LED brightness, and night mode (LED off). Off pauses mining, see [Off](#off).
- **HEPA filter** life estimate (below).
- **Last 24 hours** charts: CO₂, TVOC, room temperature and humidity, and fan speed, as 2-minute averages kept in RAM.
  They start empty after a restart.
- **Heatbit app** section: link toggle, status, and last command. It stays collapsed while the link is off. See
  [heatbit-app-link.md](heatbit-app-link.md).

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
itself. A pause from POST `/api/system/pause`, or the app's fan-only work mode, stays in place. While the purifier is
Off, mining stays paused even if another pause is released. Pick a fan mode to resume.

Safety rules still win during and after the cooldown: overheat protection and the 65 °C rule run the fan at Turbo,
and an input power trip keeps it at Medium or more.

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
