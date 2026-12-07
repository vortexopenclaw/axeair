# Security

AxeAir is unofficial firmware for the Heatbit Bitair, based on AxeOS (ESP-Miner). It's provided as is. There's no
security support team and no promised response time. Reports are still welcome, and they're read when someone can.

Please report security problems privately, not in a public place. Where a report goes depends on which code it's
in.

## AxeAir code: report it here

Use GitHub's private vulnerability reporting for this repository:
[Report a vulnerability](https://github.com/vortexopenclaw/axeair/security/advisories/new) (or the **Security** tab,
then **Report a vulnerability**).

This covers code that AxeAir added or changed for the Bitair:

- the Bitair board support in `main/bitair/` (purifier, sensors, fan, chip lock check)
- the Heatbit app link in `main/heatbit_cloud/`, including how the unit's Heatbit identity and server settings are
  read, stored, and sent
- the update path: image checks, slot policy, install from a release, trial and rollback, Return to Heatbit firmware
- the fuse-safe power limiter and thermal step-down
- the Bitair parts of the web UI in `main/http_server/axe-os/src/app/bitair/` and the AxeAir changes to the Update and
  Settings pages
- the AxeAir hooks in upstream files, listed in [docs/patch-layout.md](docs/patch-layout.md)

## AxeOS and ESP-Miner code: report it upstream

If the problem is in code AxeAir inherited unchanged from AxeOS (ESP-Miner), and it also affects upstream ESP-Miner,
report it to the ESP-Miner project with their
[security advisory form](https://github.com/bitaxeorg/ESP-Miner/security/advisories/new). Examples are the stratum
client, the general HTTP API, Wi-Fi setup, and the AxeOS pages AxeAir didn't change. AxeAir picks up upstream fixes
when it syncs with a new ESP-Miner release.

Not sure which one it is? Report it here, and say so.

Problems in third-party components (ESP-IDF, cJSON, and others) go to the people who maintain them.

## What helps

- the AxeAir version (Update page or `/api/system/info`)
- what an attacker needs (same network, physical access, a crafted file, and so on)
- steps to reproduce, and what happens

Please leave out your Wi-Fi password, wallet, pool login, device identity, flash backups, and Heatbit server
addresses. They aren't needed.

## Known and by design

- The web UI and API have no password, like AxeOS. Anyone on your network can change settings. Keep the unit on a
  network you trust.
- Units with Secure Boot, Flash Encryption, or an NVS key burned in their eFuses aren't supported. See
  [docs/chip-lock.md](docs/chip-lock.md).
