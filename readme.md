# AxeAir

AxeAir is AxeOS-based firmware for the **Heatbit Bitair**, the air purifier with a built-in Bitcoin miner. It is a
fork of [ESP-Miner](https://github.com/bitaxeorg/ESP-Miner) (AxeOS) that keeps everything AxeOS does and adds purifier
controls, indoor and outdoor air pages, fuse-safe power limits, performance presets, safe updates from this
project's releases, and an optional link to the official Heatbit phone app.

> Provided as is, without support. See [Support](#support).
>
> Not affiliated with or endorsed by Heatbit Inc. or the Bitaxe project. "Heatbit" and "Bitair" are trademarks of
> Heatbit Inc. and are used here only to describe compatibility. See [TRADEMARKS.md](TRADEMARKS.md).

## What it adds

- **Air page** (Bitair only, in the menu): indoor status (Good, Moderate, Fair, or Poor), CO₂ and TVOC with rating
  bars, formaldehyde, room temperature and humidity, 24 h history charts, purifier fan modes, display LED and night
  mode, a HEPA filter life estimate, and outdoor weather and air quality. See [docs/air.md](docs/air.md).
- **Dashboard strip**: air status and one-tap fan modes above the regular AxeOS dashboard.
- **Fuse-safe power limits**: the estimated input current stays under 2.0 A (the input fuse is 3 A), for presets and
  manual settings alike, with a hard trip at 2.5 A. See [docs/power-safety.md](docs/power-safety.md).
- **Performance presets** (Settings): Quiet, Stock, Performance, and Max, each estimated at 1.8 A input or less, with
  an automatic step-down on high temperature or power. Manual frequency and voltage control stays as in AxeOS. See
  [docs/overclock-presets.md](docs/overclock-presets.md).
- **Updates** from this project's GitHub releases, checked against `SHA256SUMS`, with a software trial and rollback,
  and never at the cost of the last Heatbit stock copy. **Return to Heatbit firmware** in Settings. See
  [docs/updates.md](docs/updates.md).
- **Heatbit app link** (optional, off by default): lets the official Heatbit app monitor and control your own unit.
  No server addresses are built in. See [docs/heatbit-app-link.md](docs/heatbit-app-link.md).

On other boards the firmware behaves like upstream ESP-Miner: none of the Bitair UI is shown. For everything else
(API, mDNS, recovery page, development container), see the
[upstream README](https://github.com/bitaxeorg/ESP-Miner#readme).

## Supported hardware

| Hardware | Status |
|---|---|
| Bitair mainboard (ESP32-S3, BM1370, TPS546, EMC2101, TPM300A, AHT20) | Supported, board version `bitair` |
| Other ESP-Miner boards | Upstream behaviour, not tested by this fork |

The Bitair mainboard design is published by Heatbit under CERN-OHL-S-2.0
([bitair-mainboard](https://github.com/heatbitinc/bitair-mainboard)). It is not part of this repository.

## Install

Read all of this first. You flash over USB, at your own risk.

You need [esptool](https://docs.espressif.com/projects/esptool/) and a data connection to the ESP32-S3 (on the Bitair,
the internal USB-C on the mainboard, because the external 15 V port only carries power). The steps below never erase the
NVS partition (your Wi-Fi, identity, and settings) or the stock firmware.

1. **Back up the whole flash** and keep the file somewhere safe. It contains your Wi-Fi password and the device
   identity, so do not share it.

   ```sh
   esptool --chip esp32s3 -p PORT read-flash 0 0x1000000 my_bitair_backup.bin
   esptool --chip esp32s3 -p PORT read-flash 0 0x1000000 my_bitair_backup2.bin
   shasum -a 256 my_bitair_backup*.bin    # the two reads must match
   ```

2. **Find the free slot.** The stock firmware runs from one OTA slot. This firmware goes into the other one:

   ```sh
   python3 -I tools/make_otadata.py --backup my_bitair_backup.bin -o otadata-install.bin
   ```

   It prints the slot the stock firmware uses and the exact write command. If stock runs from `ota_1`, this
   firmware goes into `ota_0` at `0x710000`.

3. **Write only the app slot and otadata** (here for `ota_0`):

   ```sh
   esptool --chip esp32s3 -p PORT write-flash --flash-mode keep --flash-freq keep --flash-size keep \
     0x710000 esp-miner.bin 0xf10000 otadata-install.bin
   esptool --chip esp32s3 -p PORT verify-flash 0x710000 esp-miner.bin 0xf10000 otadata-install.bin
   ```

   Do not write a merged or factory image at `0x0`: it would erase NVS. The release also has
   `otadata-select-ota0.bin` and `otadata-select-ota1.bin` if you already know which slot you need.

4. Power-cycle the unit. It joins your Wi-Fi with the credentials the stock firmware stored. Open
   `http://<device-ip>/` and set your pool.

`esp-miner.bin` embeds the web UI. There is no separate `www.bin`.

### Updating

Use the Update page: **Check** shows the latest release of this project, **Install** downloads `esp-miner.bin` and
`SHA256SUMS` and verifies them in the browser (or select both files you downloaded yourself). Only builds of this
firmware are accepted. The update goes into the other OTA slot. The first time, that slot holds the newer Heatbit
copy: the page asks once before replacing it, because the factory slot keeps a Heatbit copy for Return to Heatbit
firmware. If the inactive slot holds the only stock copy left, the update is refused. Each update runs on trial and
returns to the previous version by itself if Wi-Fi and the web UI are not up for 10 minutes. Details:
[docs/updates.md](docs/updates.md).

You can also install a newer `esp-miner.bin` over USB into the running slot with the command above.

### Return to stock

- Without USB: Settings > Danger zone > **Return to Heatbit firmware**. It boots the Heatbit copy in an OTA slot, or
  factory if that is the only one left, and keeps your settings. The Heatbit firmware has no local web page, so coming
  back to AxeAir then needs USB (write `otadata-select-ota0.bin` or `-ota1.bin` for the AxeAir slot at `0xf10000`).
- Over USB: restore your backup with
  `esptool --chip esp32s3 -p PORT write-flash --flash-mode keep --flash-freq keep --flash-size keep 0x0 my_bitair_backup.bin`,
  then `esptool --chip esp32s3 -p PORT verify-flash 0x0 my_bitair_backup.bin`.

## Heatbit app link

Optional and off by default. It uses the identity the stock firmware stored on your device, it is meant for owners'
own devices, and Heatbit firmware updates are blocked. You copy the server settings from your own stock firmware
backup with `tools/extract_heatbit_endpoints.py`. Full guide: [docs/heatbit-app-link.md](docs/heatbit-app-link.md).

## Privacy

- The device talks to your mining pool, and to the Heatbit servers only if you set up and turn on the app link.
- Weather and outdoor air quality come from [Open-Meteo](https://open-meteo.com/). Your **browser** fetches them, and
  the device never contacts a weather service. Only the location you choose is sent. Data by Open-Meteo.com under
  [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
- The location, units, and all other settings stay on the device (NVS).
- No telemetry to this project and no analytics code.

## Building

Same as upstream: ESP-IDF v6.0.2 and Node.js 22 or later.

```sh
git submodule update --init
idf.py build                       # firmware with the embedded web UI
sh test/bitair_host/run.sh         # Bitair logic, power limiter and update policy host tests
sh test/heatbit_host/run.sh        # Heatbit app link host tests
cd main/http_server/axe-os && npm ci && npm test
tools/privacy_check.sh             # no personal data in the patch set
```

UI development against a fake device: run `python3 -I tools/mock_api/bitair_mock_api.py`, then
`BITAXE_IP=http://127.0.0.1:8099 npx ng serve --configuration=proxy --proxy-config proxy.conf.js` in
`main/http_server/axe-os`.

How the fork is organized and kept in sync with upstream: [docs/patch-layout.md](docs/patch-layout.md) and
[MAINTAINING.md](MAINTAINING.md). The project name and update repository are build settings; every place the name
appears is listed in [docs/naming.md](docs/naming.md).

## Support

This project is provided **as is, with no support and no warranty**. Issues and pull requests may not be read or
answered. If you need a change, fork the repository. Forks are encouraged. See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

GPL-3.0, like upstream ESP-Miner. See [LICENSE](LICENSE) and [NOTICE](NOTICE) for the upstream base, the code ported
from Heatbit's GPL-3.0 Bitair firmware, third-party components, and data attribution.

Binaries are published as GitHub Releases next to the tagged source they were built from, and each release attaches
the matching source archive. That is how this project provides the GPL corresponding source.

## Trademarks

"Heatbit", "Bitair", and the Heatbit logo are trademarks of Heatbit Inc. Bitaxe is a trademark of its respective
owner. This firmware is not made or endorsed by Heatbit Inc. or by the Bitaxe project. It identifies itself with
upstream ESP-Miner names (hostname, Bluetooth name, and pool user agent `bitaxe/...`), never with Heatbit names. See
[TRADEMARKS.md](TRADEMARKS.md).

The display font is Portfolio 6x8 from https://int10h.org/oldschool-pc-fonts/ by VileR (upstream attribution).
