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
  voltage), display LED brightness, and night mode (LED off).
- **HEPA filter** life estimate (below).
- **Last 24 hours** charts: CO₂, TVOC, room temperature and humidity, and fan speed, as 2-minute averages kept in RAM.
  They start empty after a restart.
- **Heatbit app** section: link toggle, status, and last command. It stays collapsed while the link is off. See
  [heatbit-app-link.md](heatbit-app-link.md).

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
