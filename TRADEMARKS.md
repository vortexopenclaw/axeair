# Trademarks and disclaimer

ESP-Miner Air is not affiliated with, sponsored by, or endorsed by **Heatbit Inc.** or the **Bitaxe** project.

- "Heatbit", "Bitair", and the Heatbit logo are trademarks of Heatbit Inc.
- Bitaxe is a trademark of its respective owner. This firmware is not an official Bitaxe product.

These names appear in this project only to describe compatibility: the firmware runs on Bitair hardware, it can link
to the Heatbit phone app, and it is based on ESP-Miner and on code from the Bitair firmware. The GPL-3.0 license of
this code grants no trademark rights.

## How this firmware identifies itself

Heatbit's [TRADEMARKS.md](https://github.com/heatbitinc/bitair-firmware/blob/main/TRADEMARKS.md) asks distributors of
modified Bitair firmware not to present it as Heatbit's and to change the names the firmware uses to identify itself.
This firmware does not use any of them:

| Identifier | Heatbit stock firmware | This firmware |
|---|---|---|
| Bluetooth name | `Heatbit-<id>` | upstream ESP-Miner setup name `Bitaxe-<mac>`, only during Wi-Fi setup mode |
| Wi-Fi hostname | `heatbit-<id>` | upstream default (`hostname` setting), user-changeable |
| Pool user agent | `bitair/<asic>/<version>` | upstream `bitaxe/<asic>/<version>` |
| Default pool | Heatbit's solo pool | upstream default, never a Heatbit pool |
| Firmware version | Bitair firmware version | upstream version plus `-air.N`, for example `v2.15.4-air.1` |

The optional Heatbit app link reports a device model to the Heatbit servers because their protocol requires it, and
only for the owner's own unit after the owner sets it up. See [docs/heatbit-app-link.md](docs/heatbit-app-link.md).

## If you fork this

Keep these rules if you distribute your own build: do not present it as made or endorsed by Heatbit or by the Bitaxe
project, and do not use their names or logos as your product's name.
