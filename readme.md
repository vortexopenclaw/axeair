# AxeAir

AxeAir is unofficial, AxeOS-based firmware for the **Heatbit Bitair**, the air purifier with a built-in Bitcoin
miner. It's a fork of [ESP-Miner](https://github.com/bitaxeorg/ESP-Miner) (AxeOS). It keeps everything AxeOS does and
adds purifier controls, indoor and outdoor air pages, fuse-safe power limits, performance presets, safe updates from
this project's releases, and an optional link to the official Heatbit phone app.

> Unofficial side project, and contributions are welcome. See [Support and contributing](#support-and-contributing).
>
> Not affiliated with or endorsed by Heatbit Inc. or the Bitaxe project. "Heatbit" and "Bitair" are trademarks of
> Heatbit Inc. and are used here only to describe compatibility. See [TRADEMARKS.md](TRADEMARKS.md).

> **Stay off Heatbit cloud updates.** If your unit ever runs the Heatbit firmware again, don't let it install a
> Heatbit update. A Heatbit production update can permanently burn an eFuse HMAC key and encrypt the identity data in
> NVS. eFuses can't be reset, so after that AxeAir can't run on the unit again. See [docs/chip-lock.md](docs/chip-lock.md).

## Download

[![Latest release](https://img.shields.io/github/v/release/vortexopenclaw/axeair?label=latest%20firmware)](https://github.com/vortexopenclaw/axeair/releases/latest)

Get the current firmware from the **[latest release](https://github.com/vortexopenclaw/axeair/releases/latest)**. Each
release lists its version and which file you need. For a first install, follow [Install](#install). Units already on
AxeAir can update from the Update page.

![AxeAir dashboard with the air strip, fan modes, and mining stats](docs/images/dashboard.png)

![AxeAir Air page with air quality, purifier controls, and HEPA filter life](docs/images/air.png)

## What it adds

- **Air page** (Bitair only, in the menu): indoor status (Good, Moderate, Fair, or Poor), estimated CO₂ (eCO₂) and
  TVOC with rating bars, formaldehyde, temperature and humidity from a sensor inside the unit, 24 h history charts, purifier fan modes, display LED and night
  mode, a HEPA filter life estimate, outdoor weather and air quality, and the chip lock state. See
  [docs/air.md](docs/air.md).
- **Dashboard strip**: air status and one-tap fan modes above the regular AxeOS dashboard.
- **Fuse-safe power limits** and **performance presets**, described [below](#presets-and-the-fuse-safe-power-limiter).
- **Updates** from this project's GitHub releases, checked against `SHA256SUMS`, with a software trial and rollback.
  An update never costs you the last Heatbit stock copy. **Return to Heatbit firmware** is in Settings. See
  [docs/updates.md](docs/updates.md).
- **Heatbit app link** (optional, off by default): lets the official Heatbit app monitor and control your own unit.
  It sets itself up from the Heatbit firmware copy on your unit, so you only tick **Link**. No server addresses are
  built in. See [docs/heatbit-app-link.md](docs/heatbit-app-link.md).

On other boards the firmware behaves like upstream ESP-Miner and none of the Bitair UI is shown. For everything else
(API, mDNS, recovery page, development container), see the
[upstream README](https://github.com/bitaxeorg/ESP-Miner#readme).

## Supported hardware

| Hardware | Status |
|---|---|
| Bitair mainboard (ESP32-S3, BM1370, TPS546, EMC2101, TPM300A, AHT20), **unlocked** | Supported, board version `bitair` |
| Bitair with Secure Boot, Flash Encryption, or an NVS key in its eFuses | **Not supported** |
| Other ESP-Miner boards | Upstream behaviour, not tested by this fork |

Unlocked means Secure Boot off, Flash Encryption off, and no NVS encryption key burned. Check this before you install
(step 2 below). The firmware checks it again at every boot. On a locked unit it keeps the ASIC off and doesn't start
the Heatbit app link, and it shows why on the dashboard and the Air page. If the NVS on a locked unit is encrypted, it
stops before touching NVS at all, so the device identity is never wiped. Details: [docs/chip-lock.md](docs/chip-lock.md).

The Bitair mainboard design is published by Heatbit under CERN-OHL-S-2.0
([bitair-mainboard](https://github.com/heatbitinc/bitair-mainboard)). It isn't part of this repository.

## Install

Read all of this first. You flash over USB, at your own risk.

No Python or esptool? You can do the same install from Chrome or Edge with ESPConnect. See
[docs/web-install.md](docs/web-install.md). Don't use the Bitaxe web flashers: they write a full image at `0x0`.

**What you need**

- [esptool](https://docs.espressif.com/projects/esptool/) (it includes `espefuse`). If `read-flash` stops partway
  with "No more data to read from the serial port", install esptool 4.x instead (`pip install "esptool<5"`). It
  reads the Bitair reliably. esptool 4.x names the commands `esptool.py` and `espefuse.py` and spells the
  subcommands and options with underscores (`read_flash`, `write_flash`, `verify_flash`, `--flash_mode`,
  `--flash_freq`, `--flash_size`), so swap those in the commands below.
- Python 3 for step 3. On Windows the command is usually `py` instead of `python3`.
- The **source code** of the release (the `Source code (zip)` link on the release page, or a clone of this
  repository), unpacked. Step 3 runs `tools/make_otadata.py` from its top folder.
- A USB data cable to the **internal USB-C port** J5 on the mining board (the board with the ESP32-S3 and the miner's
  heatsink) inside the unit. It carries data only and can't power the unit. The external 15 V port carries power only
  and has no data connection to the ESP32-S3. The Bitair mainboard files (linked under Supported hardware) show J5 on
  the board. It sits on the edge of the mining board, beside the miner's heatsink (photo below).

  ![The internal USB-C port (yellow box) on the edge of the mining board, beside the heatsink](docs/images/web-install/00-usb-port.jpg)
- The unit **powered normally** from its own 15 V adapter the whole time. The board's 5 V supply only starts at about
  12 V, so a computer's USB port alone won't run it.

The steps below never erase the NVS partition (your Wi-Fi, identity, and settings) or the factory copy of the stock
firmware.

`PORT` in the commands is the unit's serial port, for example `/dev/cu.usbmodem1101` on a Mac, `/dev/ttyACM0` on
Linux, or `COM5` on Windows. Compare the list of ports before and after you plug in the cable to find it.

1. **Back up the whole flash** and keep the file somewhere safe. It contains your Wi-Fi password and the device
   identity, so don't share it.

   ```sh
   esptool --chip esp32s3 -p PORT read-flash 0 0x1000000 my_bitair_backup.bin
   esptool --chip esp32s3 -p PORT read-flash 0 0x1000000 my_bitair_backup2.bin
   shasum -a 256 my_bitair_backup*.bin    # the two reads must match
   ```

   On Windows, compare the two files with `certutil -hashfile my_bitair_backup.bin SHA256` (once per file) or, in
   PowerShell, `Get-FileHash my_bitair_backup*.bin`.

2. **Check the lock state.** This only reads the eFuses:

   ```sh
   espefuse --chip esp32s3 -p PORT summary
   ```

   | Field | Must read |
   |---|---|
   | `SECURE_BOOT_EN` | `False` |
   | `SPI_BOOT_CRYPT_CNT` | `Disable` (`0b000`) |
   | `KEY_PURPOSE_0` to `KEY_PURPOSE_5` | `USER` (none of them `HMAC_UP`) |

   If anything differs, stop here. AxeAir won't run on that unit.

3. **Find the free slot.** The stock firmware runs from one OTA slot. AxeAir goes into the other one:

   ```sh
   python3 -I tools/make_otadata.py --backup my_bitair_backup.bin -o otadata-install.bin
   ```

   Run it from the top folder of the source code. It prints the slot the stock firmware uses and the exact write
   command. If stock runs from `ota_1`, AxeAir goes into `ota_0` at `0x710000`. If it runs from `factory`, AxeAir goes
   into `ota_0` too, and the file it makes is the same as the release's `otadata-select-ota0.bin`. Whatever is in the
   slot AxeAir goes into is replaced, often an older or newer Heatbit copy. The factory slot keeps its Heatbit copy.

4. **Write only the app slot and otadata** (here for `ota_0`):

   ```sh
   esptool --chip esp32s3 -p PORT write-flash --flash-mode keep --flash-freq keep --flash-size keep \
     0x710000 esp-miner.bin 0xf10000 otadata-install.bin
   esptool --chip esp32s3 -p PORT verify-flash 0x710000 esp-miner.bin 0xf10000 otadata-install.bin
   ```

   Don't write a merged or factory image at `0x0`, because it would erase NVS. Never write the bootloader or touch
   the eFuses. The release also has `otadata-select-ota0.bin` and `otadata-select-ota1.bin` if you already know which
   slot you need.

5. Power-cycle the unit. It joins your Wi-Fi with the credentials the stock firmware stored. Open
   `http://<device-ip>/`, set your pool, and check that the Air page shows **Chip lock: Unlocked**. In the router's
   device list it keeps the name the Heatbit firmware stored (often `bitair` or `Heatbit`, else `espressif`). If it
   can't join your Wi-Fi, it opens an open setup network named `Bitaxe_` plus 4 characters. Join it, and enter your
   Wi-Fi details on the setup page that opens (or at the gateway address of that network).

`esp-miner.bin` embeds the web UI. There's no separate `www.bin`.

### Updating

After the first install, updates go over Wi-Fi. Use the Update page: **Check** shows the latest release of this
project, and **Install** has the miner download `esp-miner.bin` and `SHA256SUMS` from that release and check them
itself. You can also download both files yourself and select them under **Update Firmware**. Only builds of this
firmware are accepted. The update goes into the other OTA slot. The first time, that slot holds the newer Heatbit
copy, so the page asks once before replacing it. The factory slot keeps a Heatbit copy for Return to Heatbit firmware.
If the inactive slot holds the only stock copy left, the update is refused. Each update runs on trial. It becomes
permanent after 10 minutes in a row with Wi-Fi and the web UI up. If no such stretch has started within 30 minutes of
a boot, or it crashes 3 times, it goes back to the previous version by itself. Details: [docs/updates.md](docs/updates.md).

### Return to stock

- Without USB: Settings > Danger Zone > **Return to Heatbit firmware**. It boots the Heatbit copy in an OTA slot, or
  factory if that's the only one left, and keeps your settings. The Heatbit firmware has no local web page, so coming
  back to AxeAir needs USB (write `otadata-select-ota0.bin` or `-ota1.bin` for the AxeAir slot at `0xf10000`). The
  browser guide has the same steps for ESPConnect: [Coming back to AxeAir](docs/web-install.md#coming-back-to-axeair-after-return-to-heatbit-firmware).
- Over USB: restore your backup with
  `esptool --chip esp32s3 -p PORT write-flash --flash-mode keep --flash-freq keep --flash-size keep 0x0 my_bitair_backup.bin`,
  then `esptool --chip esp32s3 -p PORT verify-flash 0x0 my_bitair_backup.bin`.

While the Heatbit firmware runs, stay off Heatbit cloud updates (see the warning at the top). If you want to come
back to AxeAir later, don't leave the Heatbit firmware online for long and don't accept firmware updates in the
Heatbit app.

## Presets and the fuse-safe power limiter

The Bitair's input fuse is rated 3 A at 15 V. The board has no input current sensor, so AxeAir estimates the input
current from the core regulator's output, with conservative efficiency numbers. Wall measurements on one unit show it
errs on the safe side: with the adapter's loss and the purifier fan taken out of the wall reading, the board input
matches the estimate or sits slightly below it ([measurements](docs/power-safety.md#wall-power-measurements)).

- **Sustained limit**: 2.0 A by default (about 67 % of the fuse). Above it, the frequency steps down 25 MHz at a time,
  with the voltage following a measured curve, and steps back up once the current has stayed lower for a minute. Up
  to 2.25 A is allowed with an explicit acknowledgement.
- **Hard trip**: 2.5 A for 2 seconds caps the unit at the recovery point (525 MHz / 1175 mV) for 10 minutes. If the
  current stays that high after the step-down has settled, mining pauses. Three trips in an hour latch the pause until
  you clear it in Settings. Clearing an earlier trip doesn't reset that count. A unit that's still over the limit at
  the lowest frequency counts as a trip too.
- **Sensor fallback**: if the regulator readings go bad, the unit runs at the Stock preset (600 MHz at 1200 mV) until
  they've been good for 30 seconds. The hard trip keeps watching during those 30 seconds.
- **Thermal step-down**: 25 MHz down when the chip reaches its limit (67 °C by default) or the regulator reaches
  80 °C, with the voltage following a measured curve.

Three presets, all with the fan at least on Light:

| Preset | Frequency | Core voltage | Minimum fan |
|---|---|---|---|
| Stock (default) | 600 MHz | 1200 mV | Light |
| Performance | 650 MHz | 1200 mV | Light |
| Max | 675 MHz | 1225 mV | Light |

Stock runs at the same speed as Heatbit's firmware, 600 MHz, with 50 mV more voltage. Heatbit's 1150 mV gave about
13 % ASIC errors on our unit, and 1200 mV brings that to about 1 %. There's no Quiet preset: the purifier fan mode
sets the noise, not the chip. Overheat recovery and the hard trip use an internal recovery point (525 MHz / 1175 mV)
that you can't pick as a preset. A new install starts on Stock. Once, on the first boot after updating to this
version, the two old preset pairs move to Stock and take the new preset's name: 525 MHz at 1150 mV and 600 MHz at
1150 mV, Heatbit's own setting, both become Stock (600 MHz, 1200 mV). This also happens when they were
saved as Custom. A unit saved on Quiet moves to Stock too. Every other Custom setting stays Custom, and every other frequency
and voltage stays exactly as it is, even when it equals a preset. Once the update is permanent, later boots change
nothing.

Every preset is estimated at 1.8 A input or less and runs fine with the fan on Light. Max is above the stock spec
and asks for a confirmation first. So does a manual setting beyond the spec, for example 675 MHz at 1225 or 1250 mV,
or 650 MHz at 1250 mV.
Manual frequency and voltage control stays as in AxeOS, and the limiter covers manual settings the same way. Measured
numbers: [docs/overclock-presets.md](docs/overclock-presets.md). The power model and its uncertainty:
[docs/power-safety.md](docs/power-safety.md).

## Heatbit app link

Optional and off by default. It uses the identity the stock firmware stored on your device, and it's meant for
owners' own devices. The app link never installs Heatbit firmware updates. The firmware reads the Heatbit server
settings from the Heatbit firmware copy your unit keeps in flash, so there's no manual setup: tick **Link** on the Air
page. If your unit has no Heatbit copy left, copy the settings from your own stock firmware backup with
`tools/extract_heatbit_endpoints.py` instead. Full guide: [docs/heatbit-app-link.md](docs/heatbit-app-link.md).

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
sh test/bitair_host/run.sh         # Bitair logic, power limiter, update policy, chip lock, power loop harness, fuzzers
sh test/heatbit_host/run.sh        # Heatbit app link host tests
cd main/http_server/axe-os && npm ci && npm test
tools/privacy_check.sh             # no personal data in the patch set
```

UI development against a fake device: run `python3 -I tools/mock_api/bitair_mock_api.py`, then
`BITAXE_IP=http://127.0.0.1:8099 npx ng serve --configuration=proxy --proxy-config proxy.conf.js` in
`main/http_server/axe-os`.

How the fork is organized and kept in sync with upstream: [docs/patch-layout.md](docs/patch-layout.md) and
[MAINTAINING.md](MAINTAINING.md). The project name and update repository are build settings. Every place the name
appears is listed in [docs/naming.md](docs/naming.md).

## Support and contributing

Pull requests are welcome. If you want to add a feature or fix a bug, go for it. This is a side project, so it may take
a while to get to them, and there's no dedicated support. See [CONTRIBUTING.md](CONTRIBUTING.md). Like other GPL-3.0
software, it comes without a warranty.

## License

GPL-3.0, like upstream ESP-Miner. See [LICENSE](LICENSE) and [NOTICE](NOTICE) for the upstream base, the code ported
from Heatbit's GPL-3.0 Bitair firmware, third-party components, and data attribution.

Binaries are published as GitHub Releases next to the tagged source they were built from, and each release attaches
the matching source archive. That's how this project provides the GPL corresponding source.

## Trademarks

"Heatbit", "Bitair", and the Heatbit logo are trademarks of Heatbit Inc. Bitaxe is a trademark of its respective
owner. This firmware isn't made or endorsed by Heatbit Inc. or by the Bitaxe project. It identifies itself with
upstream ESP-Miner names (hostname, Bluetooth name, and pool user agent `bitaxe/...`), never with Heatbit names. See
[TRADEMARKS.md](TRADEMARKS.md).

The display font is Portfolio 6x8 from https://int10h.org/oldschool-pc-fonts/ by VileR (upstream attribution).
