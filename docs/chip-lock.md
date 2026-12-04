# Chip lock check

AxeAir only supports **unlocked** Bitair units: Secure Boot off, Flash Encryption off, and no NVS encryption key in
the eFuses. Heatbit's production configuration can turn all three on, and eFuses can't be reset. This page explains
what the firmware checks at boot and what it does on a locked unit.

## What's checked

At every boot, before anything opens NVS, the firmware reads:

| Check | Source | API field |
|---|---|---|
| Secure Boot | `esp_secure_boot_enabled()` | `chipSecureBoot` |
| Flash Encryption | `esp_efuse_is_flash_encryption_enabled()` (`SPI_BOOT_CRYPT_CNT` odd) | `chipFlashEncryption` |
| NVS encryption key | an eFuse key block with purpose `HMAC_UP` | `chipNvsKey`, `chipNvsKeyBlock` |
| NVS contents | read-only scan of the `nvs` partition: do the entries match their CRC? | `chipNvsState` (`plain`, `empty`, `encrypted`) |

The result is in `/api/system/info` as `chipLockState` (`unlocked`, `locked`, `nvs-encrypted`), `chipLockReason`,
`chipLockMessage`, `chipLocked`, `chipLockBlocksMining`, and `chipLockBlocksUpdates`. The Air page shows it in the
**Chip lock** card, and the dashboard strip shows a red banner on a locked unit.

## What happens on a locked unit

| State | When | What the firmware does |
|---|---|---|
| `unlocked` | nothing is set | runs normally |
| `locked` | Secure Boot, Flash Encryption, or an NVS key is set, and NVS is readable | web UI and API run, the ASIC stays powered off and in reset, no pool connection, the Heatbit app link doesn't start |
| `nvs-encrypted` | a lock is set and the NVS entries don't match their CRC | stops before opening NVS and logs the reason on the USB serial console every minute |

The last case needs care. ESP-IDF's plain NVS code erases every entry whose CRC doesn't match when it opens the
partition. On encrypted NVS that's every entry, so opening it would wipe the device identity (UUID, worker ID,
certificate) for good. AxeAir doesn't open it. Wi-Fi needs NVS, so there's no web page in this state, only the serial
log. Reinstall the Heatbit firmware.

On a unit with Secure Boot on, web updates are refused too (the bootloader only starts signed images). Return to
Heatbit firmware still works.

An unlocked chip with unreadable NVS is plain corruption. The firmware then behaves like upstream ESP-Miner and lets
NVS repair itself.

## How a unit gets locked

Heatbit's published firmware has a production configuration (`sdkconfig.defaults.security`). Secure Boot and Flash
Encryption are turned on at the factory with `espefuse`. The application itself encrypts NVS with a key derived from
an eFuse HMAC key, and **burns that key on first boot if the key block is empty**. So a Heatbit production update,
installed while the unit runs the Heatbit firmware, can burn the key and encrypt the identity data in NVS even on a
unit that left the factory unlocked.

That's why the README and the Return to Heatbit firmware dialog warn you to stay off Heatbit cloud updates.

## Checking before you install

Over the internal USB-C, with the unit powered by its own adapter (read only):

```sh
espefuse --chip esp32s3 -p PORT summary
```

| Field | Unlocked value |
|---|---|
| `SECURE_BOOT_EN` | `False` |
| `SPI_BOOT_CRYPT_CNT` | `Disable` (`0b000`). An odd number of set bits means Flash Encryption is on |
| `KEY_PURPOSE_0` to `KEY_PURPOSE_5` | `USER` for all. `HMAC_UP` means an NVS key is burned |

If any of these differ, don't install AxeAir.

## Code and tests

- `main/bitair/bitair_lock_logic.c`: NVS probe and lock decision (pure C)
- `main/bitair/bitair_lock.c`: eFuse reads, raw partition read, API fields
- `main/main.c`: the check runs before `nvs_config_init()`, the mining and app link starts are skipped on a locked
  Bitair
- `test/bitair_host/test_bitair_lock.c`: CRC, probe on plain, encrypted, blank and damaged NVS images, and every lock
  combination
