# Install AxeAir from your web browser

This guide installs AxeAir with a free web page called ESPConnect. You don't need Python, esptool, or Linux. It
works in **Chrome or Edge** on Windows, Mac, or Linux. Nothing gets installed on your computer.

It takes about 15 minutes. Most of that is waiting for the backup.

> **Don't use the Bitaxe web flashers** (the official Bitaxe Web Flasher or the Solo Satoshi flasher) for AxeAir.
> They write a full image to the whole chip. That wipes your Wi-Fi settings and the stock Heatbit firmware, and they
> don't offer AxeAir anyway.

## Before you start

You need:

- **Chrome or Edge.** Firefox and Safari can't talk to USB devices.
- **A USB-C data cable.** Some cables only charge. If the unit never shows up, try another cable.
- **The unit plugged into its normal power adapter.** Keep it powered the whole time. Your computer's USB port
  can't power it.
- **The internal USB-C port.** It's on the mainboard inside the unit, not the power port on the outside. The
  README's Install section shows where it is.

Then download three files from the
[latest AxeAir release](https://github.com/vortexopenclaw/axeair/releases/latest) (scroll down to **Assets**):

- `esp-miner.bin`
- `otadata-select-ota0.bin`
- `otadata-select-ota1.bin`

## Step 1: Connect

1. Plug the USB cable into the internal port and into your computer.
2. Open [ESPConnect](https://thelastoutpostworkshop.github.io/ESPConnect/) in Chrome or Edge.
3. Click **Connect** at the top.

   ![The ESPConnect start screen with the Connect button outlined](images/web-install/01-connect.png)

4. Your browser shows a list of devices. Pick the one that says **USB JTAG/serial debug unit** (it may also show
   as a COM port on Windows), then click **Connect**.
5. Wait about 10 seconds. The page fills in with details about the chip.

If it doesn't connect, change **Baud rate** at the top to **115200** and click **Connect** again.

## Step 2: Make a backup (don't skip this)

The backup is your undo button. If anything goes wrong later, it puts the unit back exactly as it is now.

1. Click **Flash Tools** on the left.
2. Click **Download Flash Backup**.

   ![The Flash Backup section with the Download Flash Backup button outlined](images/web-install/03-backup-button.png)

3. Wait while it reads the chip. This takes about 4 minutes.

   ![The backup progress window](images/web-install/04-backup-progress.png)

4. When it finishes, your browser saves a file called `used_flash_0x0.bin` (about 15 MB). Move it somewhere safe
   and give it a name you'll recognize, like `bitair-backup.bin`.

The backup contains your Wi-Fi password, so don't share it or post it anywhere.

## Step 3: Check that your unit can run AxeAir

1. Click **Device Info** on the left.
2. Scroll to the **Security** box. Check two lines:
   - **Flash Encryption** must say **disabled**.
   - **Secure Boot** must say **disabled**.

   ![The Security box with Flash Encryption and Secure Boot outlined, both disabled](images/web-install/02-device-info-security.png)

If either one says **enabled**, stop here. AxeAir can't run on that unit, and nothing has been changed yet.

## Step 4: Find the free slot

The chip has two places for firmware, called `ota_0` and `ota_1`. The stock firmware runs from one of them. AxeAir
goes into the other one, so the stock firmware stays as a fallback.

1. Click **Apps** on the left.
2. Read the blue line at the top that says **Active slot**. The slot marked **Active** is the one running now.

   ![The Apps page with the Active slot line and the Active badge outlined](images/web-install/05-apps-active-slot.png)

3. Find your numbers here and write them down:

   | If the active slot is | Put AxeAir at | Then use this file |
   |---|---|---|
   | `ota_1` | `0x710000` | `otadata-select-ota0.bin` |
   | `ota_0` | `0xb10000` | `otadata-select-ota1.bin` |
   | `factory` or "unknown" | Stop. Use the README's esptool steps instead. | |

## Step 5: Write AxeAir

1. Click **Flash Tools** on the left and scroll down to **Flash Firmware**.
2. Click the **Firmware binary** box and choose `esp-miner.bin`.
3. Click the **Flash offset** box, delete what's there, and type your address from step 4 (`0x710000` or
   `0xb10000`).
4. Make sure **Erase entire flash before writing** is **not** checked.
5. Click **Flash Firmware**.

   ![The Flash Firmware section filled in, with the file, offset, unchecked erase box, and button outlined](images/web-install/06-flash-firmware.png)

6. A box asks you to confirm. **Check the address in it.** It must match the address you typed. If it says
   `at 0x0?`, click **Cancel** and fix the offset.

   ![The Confirm Flash box showing the address](images/web-install/07-confirm.png)

7. Click **Flash**. It takes about 30 seconds.

## Step 6: Tell the unit to start AxeAir

This small file tells the unit which slot to start from.

1. In **Flash Firmware**, choose your file from step 4 (`otadata-select-ota0.bin` or `otadata-select-ota1.bin`).
2. Change **Flash offset** to `0xf10000`.
3. Make sure the erase box is still **not** checked, and click **Flash Firmware**.
4. The confirm box must say `at 0xF10000?`. Click **Flash**. It takes a few seconds.

Optional: click **Apps** again. The **Active** badge should now be on the slot you just wrote, showing the AxeAir
version.

## Step 7: Start it up

1. Click **Disconnect** at the top.
2. Unplug the unit's power, wait 5 seconds, and plug it back in.
3. Wait a minute. AxeAir joins your Wi-Fi with the same settings the stock firmware used.
4. Find the unit's address in your router's list of connected devices, and type it into your browser's address
   bar.
5. Set up your pool if it isn't set already. Then open the **Air** page and check that it says **Chip lock:
   Unlocked**.

That's it. You can unplug the USB cable.

## Updating later

You don't need USB for updates. In the AxeAir web page:

1. Click **Update** on the left.
2. Click **Check**. The first time, it asks to connect to GitHub. Click **Continue**.
3. If a newer version is out, click **Install**. If it says **This version is installed**, you're already up to
   date.

   ![The AxeAir Update page after checking, showing the current and latest version](images/web-install/08-update-page.png)

The update installs itself. If the new version doesn't come up properly, the unit goes back to the previous
version by itself within 10 minutes.

### Updating over USB instead

Only use this if the unit can't reach the internet. Download the new release's three files, then do step 1
(connect), step 2 (backup), step 4 (free slot), step 5 (write AxeAir), step 6 (start file), and step 7 (start up).
The **Apps** page tells you which slot is active, and the new version goes into the other one. Your settings carry
over. A USB update can't roll back by itself, so keep your backup.

## If something goes wrong

Put your backup back:

1. Connect as in step 1, and click **Flash Tools**.
2. Choose your backup file, type `0x0` in **Flash offset**, and leave the erase box unchecked.
3. Click **Flash Firmware**. This is the only time the confirm box should say `at 0x0?`. Click **Flash**.
4. It takes about 2 minutes. Then disconnect and power-cycle the unit. It's back exactly as it was when you made
   the backup.

## Rules that keep you safe

- Only write to the addresses in this guide: `0x710000` or `0xb10000` for AxeAir, `0xf10000` for the start file,
  and `0x0` only for restoring your own backup.
- Never check **Erase entire flash before writing**.
- Never click **Erase Entire Flash**.
