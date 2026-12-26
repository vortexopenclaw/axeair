# Flashing a Bitair

**Don't write a merged or factory image at `0x0` on a Bitair.** It erases your Wi-Fi, your settings, and the unit's
identity, and it replaces the bootloader and the factory copy of the Heatbit firmware. The factory images on the
ESP-Miner release page are for Bitaxe boards, not for the Bitair.

To install AxeAir, use one of these guides. Both keep your settings:

- [Install steps in the README](readme.md#install), with esptool.
- [Browser guide](docs/web-install.md), with Chrome or Edge.

The only file that belongs at `0x0` is your own full backup of the same unit. See
[Return to stock](readme.md#return-to-stock).
