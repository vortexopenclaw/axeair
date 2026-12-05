# Installing from a browser (no Python, no esptool)

This does the same first install as the README's Install section, but in a web page. You need Chrome or Edge on
Windows, macOS, or Linux. Nothing gets installed on your computer.

Use [ESPConnect](https://thelastoutpostworkshop.github.io/ESPConnect/). It can back up the flash, show the lock
state and which app slot is active, and write a file at any address you type.

**Don't use the Bitaxe web flashers** (the official Bitaxe Web Flasher or the Solo Satoshi flasher) for AxeAir. They
write a full factory image at `0x0`. That replaces the bootloader and partition table, erases the stock firmware,
and (without "keep settings") erases NVS with your Wi-Fi and device identity. They also don't offer AxeAir images.

Read the README's Install section first for the cable and power setup. The unit stays powered from its own 15 V
adapter the whole time, and USB goes to the internal USB-C port on the mainboard.

## Steps

1. **Download** `esp-miner.bin`, `otadata-select-ota0.bin`, and `otadata-select-ota1.bin` from the latest release.
2. **Connect.** Open ESPConnect, click **Connect**, and pick the unit's USB serial port. If it doesn't connect, set
   the baud rate to 115200 and try again.
3. **Back up.** Open **Flash Tools** and click **Download Flash Backup**. It saves everything up to the end of the
   last partition (about 15 MB) and takes a few minutes. Keep the file somewhere safe. It holds your Wi-Fi
   password and device identity, so don't share it.
4. **Check the lock state** on **Device Info**, under Security:
   - Secure Boot: disabled
   - Flash Encryption: disabled

   If either one is enabled, stop here. AxeAir won't run on that unit. ESPConnect doesn't show eFuse key purposes.
   If your unit has an NVS HMAC key, AxeAir finds it at first boot, shows **Chip lock: Locked**, and won't mine.
   Restore your backup in that case.
5. **Find the free slot** on the **Apps** page. The top line says which slot is active (the stock firmware).
   - Active slot `ota_1`: AxeAir goes into `ota_0` at `0x710000`, and you'll use `otadata-select-ota0.bin`.
   - Active slot `ota_0`: AxeAir goes into `ota_1` at `0xb10000`, and you'll use `otadata-select-ota1.bin`.
   - Active slot `factory`, or "unknown": stop and use the README's esptool steps instead.
6. **Write AxeAir into the free slot.** In **Flash Tools** under Flash Firmware, choose `esp-miner.bin`, type the
   address from step 5 (`0x710000` or `0xb10000`) in **Flash offset**, and leave **Erase entire flash before
   writing** unchecked. Click **Flash Firmware**. The confirmation must say `at 0x710000?` or `at 0xB10000?`. If it
   says `at 0x0?`, click Cancel.
7. **Point the boot selector at it.** Choose the matching `otadata-select-ota0.bin` or `otadata-select-ota1.bin`,
   type `0xf10000`, leave erase unchecked, and flash. The confirmation must say `at 0xF10000?`.
8. Optional: open **Apps** again. The active slot should now be the one you wrote, showing the AxeAir version.
9. Click **Disconnect**, then power-cycle the unit. Open `http://<device-ip>/`, set your pool if needed, and check
   that the Air page shows **Chip lock: Unlocked**.

Only two places get written: the free app slot and otadata. Never write anything else at `0x0`, never check "Erase
entire flash", and never write a bootloader or partition table.

## Switching versions later

Updates normally go over Wi-Fi from the Update page. To switch versions over USB instead, repeat steps 2 to 9. The
Apps page tells you which slot is active, and the new version goes into the other one.

## If something goes wrong

Restore your backup: in **Flash Tools** choose your backup file, type `0x0`, leave erase unchecked, and flash. The
confirmation will say `at 0x0?`, which is correct for a restore only. That puts the unit back exactly as it was when
you took the backup.
