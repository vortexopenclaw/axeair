# Updates

Bitair only. How AxeAir finds, checks, and installs updates without losing the way back to the Heatbit firmware.

## Where updates come from

The Update page checks the GitHub releases of **one repository**, set at build time and reported by the firmware:

| Where | Value |
|---|---|
| Kconfig `CONFIG_BITAIR_UPDATE_REPO` (menu "Project name and updates") | default `vortexopenclaw/axeair` |
| NVS override `updateRepo` | PATCH `/api/system` `{"updateRepo":"owner/repo"}` (validated as `owner/repo`) |
| `/api/system/info` | `updateRepo`, `updateRepoDefault`, `projectName` (all boards of this build) |

The browser asks `https://api.github.com/repos/<updateRepo>/releases` after the usual privacy prompt. Upstream AxeOS
asked `bitaxeorg/esp-miner`, and on other boards without `updateRepo` the UI still falls back to it. Prereleases and
drafts are ignored. The device only contacts GitHub when you click **Install** (see
[Install on the device](#install-on-the-device)).

### Release format

A release must contain **`esp-miner.bin`** and **`SHA256SUMS`** (sha256sum format, with a line for
`esp-miner.bin`). `build.yml` publishes exactly that, plus the otadata files and the source archive. A release without
`SHA256SUMS` is shown but not offered for installation. There is no `www.bin`: the web UI is embedded in
`esp-miner.bin`, and the www-partition update path (`/api/system/OTAWWW`, custom web UI) is disabled on Bitair boards.

### Checks before anything is written

**Install** on the Update page has the device download the release itself and check it (see
[Install on the device](#install-on-the-device)). Browsers can't read GitHub release files: the download redirects to
a host that doesn't allow cross-origin reads, so the page leaves that to the device.

**Browse** (the manual way) reads the files in the browser:

1. Select `esp-miner.bin` and `SHA256SUMS` of the same release together. The browser compares the SHA-256. A single
   `esp-miner.bin` without `SHA256SUMS` is still accepted, marked as not verified.
2. The image header is read: it must be an ESP32-S3 app with project `esp-miner`, a version like `v2.15.4-air.1`, and
   the AxeAir image marker. Heatbit stock images (`bitair-miner`) and upstream ESP-Miner images are refused with a
   clear message.

On the device (`main/bitair/bitair_ota.c`), both ways run through the same image writer:

1. The slot policy (below) is checked before the slot is erased.
2. The first 512 bytes are checked like in the browser. A Heatbit image is only accepted on an upload with
   `?returnToStock=1` or `?storeStockCopy=1`, and never from a release. `?returnToStock=1` writes the Heatbit image to
   the inactive slot, selects it, and restarts into the Heatbit firmware right away. `?storeStockCopy=1` only stores
   it (see [Store a Heatbit stock copy](#store-a-heatbit-stock-copy)).
3. While writing, the firmware computes the SHA-256 and looks for the marker. A browser upload can send
   `X-Image-SHA256`. A release install always compares against its `SHA256SUMS`. A mismatch stops the update.
   ESP-IDF's own image validation runs at the end.
4. Only then is the new slot selected and the trial started.

The marker sits deep in the image, so it can only be checked once the whole image is written. If anything fails
after the slot was erased (no marker, a checksum mismatch, a broken upload), the firmware erases the first sector of
the slot again. That removes the image header, so the refused image can't be booted by hand either. Whatever the slot
held before is gone at that point, like with any failed update.

The marker (`ESP-MINER-BITAIR-OTA-IMAGE-V1`) doesn't contain the project name, so updates keep working across a
rename.

## Updating from the web UI

After the first install over USB, every update goes over Wi-Fi from the **Update** page. USB is only needed for
recovery.

1. Open **Update** and click **Check**. The page lists the newest release of the update repository.
2. Click **Install**. The miner downloads `SHA256SUMS` and `esp-miner.bin` of that release from GitHub, checks them,
   and installs the image. The page shows the progress. If that fails, the page says why. You can then download both
   files from the release page and select them together under **Update Firmware**.
3. The first update on a unit that still has the Heatbit copy in the inactive slot (usually `ota_1`) asks you to
   confirm replacing it. Factory keeps a Heatbit copy, so **Return to Heatbit firmware** still works afterwards.
   Later updates don't ask again.
4. The device restarts into the new version on trial. Keep it powered and on Wi-Fi for 10 minutes. The Update page
   shows the trial and then **committed**. It commits after 10 minutes in a row with Wi-Fi and the web UI up. If no
   such stretch has started within 30 minutes of a boot, or it crashes 3 times, the device returns to the previous
   version by itself (see [Trial and rollback](#trial-and-rollback)).

While a new version is on trial, nothing else can be installed: a second install, a browser upload (also with
`?returnToStock=1`), and a stored stock copy are refused with a 409 before anything is erased. The other slot is the
way back, so it has to stay intact. A refused upload is received to the end (30 seconds at most) without being stored,
so the browser can show the reason. Try again when the trial has finished. The rollback and **Return to Heatbit
firmware** work during the trial, because they only select a slot that's already on the unit.

Settings, Wi-Fi, and the pool are kept. Mining keeps running while the image downloads and is written. A browser
upload goes to `POST /api/system/OTA`, with `?replaceStock=1` only after the confirmation in step 3. Scripts and tools
must send the same confirmation.

**Heatbit app link.** Updates keep it working. Its server settings live in NVS, and the firmware finds them in the
Heatbit firmware copy on the unit when they're missing (see [heatbit-app-link.md](heatbit-app-link.md)).

## Install on the device

`POST /api/bitair/ota/github` with `{"tag":"v2.15.4-air.3","replaceStock":false}` starts it. The firmware:

1. Refuses right away (with the reason) in AP mode, on a chip with Secure Boot on, for a tag that isn't exactly
   `v<major>.<minor>.<patch>-air.<n>` (digits only), while the running version is on trial, while another upload or
   install runs, or when the slot policy says no. `replaceStock` is the same one-time confirmation as `?replaceStock=1`.
2. Builds the addresses from the configured `updateRepo` (validated as `owner/repo`) and the tag only:
   `https://github.com/<updateRepo>/releases/download/<tag>/SHA256SUMS` and `.../esp-miner.bin`. Nothing else from
   the request ends up in a URL.
3. Follows redirects only to `github.com`, `api.github.com`, `objects.githubusercontent.com`, and
   `release-assets.githubusercontent.com`, over HTTPS with the built-in CA bundle, at most 5 per file. No user info,
   no other port, no plain HTTP.
4. Reads `SHA256SUMS` (66 bytes to 4 KB) and takes the one line for `esp-miner.bin`. A missing, malformed, or
   doubled entry stops the install before anything is erased.
5. Streams `esp-miner.bin` straight into the inactive slot through the same image writer as an upload: slot policy,
   image head and marker, SHA-256 against `SHA256SUMS`, ESP-IDF validation, first-sector erase on any failure, then
   the trial and the early-boot guard. The size must be known and fit the slot.
6. Restarts into the new version about 3 seconds after it's verified and selected.

`GET /api/bitair/ota/github` reports the progress: `state` (`idle`, `starting`, `checksums`, `downloading`,
`verifying`, `rebooting`, `failed`), `tag`, `error`, `received`, `total`, `percent`, and `busy`. The Update page polls
it every second. The state lives in RAM, so after the restart it's `idle` again.

While the install runs, uploads, **Return to Heatbit firmware**, and `POST /api/system/boot` are refused.

## Slot policy

```
factory @0x10000   Heatbit stock (e.g. 0.0.30)   never written
ota_0   @0x710000  AxeAir (installed over USB)
ota_1   @0xb10000  Heatbit stock (e.g. 0.0.38)
otadata @0xf10000  which OTA slot boots
nvs     @0x9000    settings, Wi-Fi, identity: never erased
```

OTA always writes the **inactive OTA slot**, like upstream. On the unit above that is `ota_1`, which holds the newer
Heatbit copy. The rules:

| Inactive slot holds | Another verified Heatbit copy (factory or other OTA slot) | Result |
|---|---|---|
| this firmware, another firmware, or nothing | any | update allowed |
| Heatbit stock | yes | allowed after a one-time confirmation (`?replaceStock=1`) |
| Heatbit stock | no | **refused**: it's the only way back to stock |

"Verified" means the app description says `bitair-miner` and the whole image passes ESP-IDF's image verification.
The confirmation explains that the Heatbit copy in `ota_1` is replaced and that factory keeps a stock copy, so Return
to Heatbit firmware keeps working. After that first update both OTA slots hold AxeAir builds and the question never
comes up again. Factory, NVS, the bootloader, and the partition table are never written. `esp_ota_*` can't write
factory, and the target must be an OTA slot that isn't running.

The **Installed Firmware** table on the Update page labels each slot **AxeAir** or **Heatbit stock**. **Used** is how
much of the slot the firmware fills. On a Bitair, slots with Heatbit stock firmware have no **Activate** button. They
link to Settings > Danger Zone > **Return to Heatbit firmware** instead, so there's one way to boot Heatbit firmware
and it always shows the warnings first. `POST /api/system/boot` still accepts a stock slot for scripts.

`GET /api/bitair/ota` shows every slot (kind, version, verified), the next OTA target, and the policy result.
`/api/system/info` carries a cached summary: `otaTarget`, `otaTargetHoldsStock`, `otaTargetVersion`,
`otaStockFallback`, `otaPolicy`, `stockSlot`, `stockVersion`.

## Store a Heatbit stock copy

After both OTA slots hold AxeAir builds, the only Heatbit copy left is the one in factory (often an older version).
`POST /api/system/OTA?storeStockCopy=1` puts a Heatbit stock image back into the inactive OTA slot **without booting
it**. It's API only, for example:

```
curl -X POST --data-binary @heatbit-stock.bin -H "X-Image-SHA256: <sha256 of the file>" \
  "http://<miner>/api/system/OTA?storeStockCopy=1"
```

The firmware:

1. Refuses right away in AP mode, on a chip that reports any lock (`chipLock*` in `/api/system/info`), while the
   running AxeAir is still on trial (the inactive slot is its way back), without an `X-Image-SHA256` header, together
   with `returnToStock=1`, or while another upload or install runs.
2. Refuses when there's no inactive OTA slot (the next OTA slot would be the running one) or when otadata doesn't
   point at the running slot (a restart would then boot whatever is in the inactive slot). The slot policy above
   applies too: over a Heatbit copy it needs `replaceStock=1`, and it never overwrites the only one.
3. Accepts only a Heatbit stock image (`bitair-miner`). AxeAir, upstream ESP-Miner, and any other image get a 400
   before anything is erased.
4. Streams the image into the inactive slot, then runs the same checks as any upload: SHA-256 against the header,
   ESP-IDF's image validation (checksum and appended hash), and then reads the slot back from flash and hashes it
   again. Any failure erases the first sector of the slot again.
5. Changes nothing else: no otadata write, no trial record, no early-boot guard, no restart. The running AxeAir keeps
   mining.

The answer is JSON: `slot`, `version`, `sha256` (of the image read back from flash), `readBack`, and `restart`
(always `false`). Afterwards `/api/system/info` shows `otaTargetHoldsStock: 1`, `stockSlot`, and `stockVersion`, and the
Update page labels the slot **Heatbit stock**. The next AxeAir update then asks once before replacing that copy, like
the first update after a USB install. **Return to Heatbit firmware** prefers this copy over factory.

## Return to Heatbit firmware

Settings > Danger Zone > **Return to Heatbit firmware**, or `POST /api/bitair/return-to-stock` with
`{"confirm":"return-to-stock"}`.

1. The firmware verifies the app slots and picks a Heatbit image: an OTA slot first (the newer copy), else factory.
2. OTA slot: otadata selects it. Factory: otadata is erased, so the bootloader starts factory (ESP-IDF's
   `esp_ota_set_boot_partition` does this for factory).
3. It restarts. NVS is untouched, so the Heatbit firmware finds its Wi-Fi and identity.

The Heatbit firmware has no local web page, so coming back to AxeAir needs USB (write otadata selecting the AxeAir
slot, see the README). The same action is still available as `POST /api/system/boot {"partition":"<slot>"}`. On a
Bitair that call follows the same rules as uploads: it only boots a slot that holds a verified Heatbit image or a
verified AxeAir build (marker present), or the running slot. Anything else gets a 400 with the reason.

**Warning.** Keep the Heatbit firmware away from Heatbit cloud updates. A Heatbit production update can permanently
burn an eFuse HMAC key and re-encrypt the identity data in NVS with it. eFuses can't be reset. After that, AxeAir
refuses to start on the unit (see [chip-lock.md](chip-lock.md)), and only Heatbit's own firmware can read the
identity again.

Web updates are refused on a unit with Secure Boot on, because the bootloader would only start a signed image.
Return to Heatbit firmware still works there.

## Trial and rollback

The Heatbit bootloader stays (AxeAir is never written over it), and ESP-IDF's bootloader rollback is not enabled in
this build (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is off, and enabling it would need a new bootloader). AxeAir therefore
runs a **software trial** after every update:

- Before restarting, the update stores a trial record in NVS namespace `bitair_ota`: previous slot, new slot, version.
  If the record can't be saved (NVS full, for example), the update fails before the new slot is selected. Nothing
  restarts and the running version stays.
- Every boot of the new slot counts crash resets (panic, watchdog, brownout). **3 crash resets**: it selects the
  previous slot and restarts.
- The new version becomes permanent once **Wi-Fi is connected and the web server is up for 10 minutes without a
  break**. If no such stretch has started within **30 minutes** of a boot, it returns to the previous slot. A stretch
  that started before the 30 minutes may still finish, so a trial can commit up to about 40 minutes after a boot. If
  Wi-Fi or the web server drops after the 30 minutes and before the commit, it returns at that moment.
- The 30 minute deadline has its own timer, started early in the boot once settings storage is up. A build that never
  gets as far as Wi-Fi or its background tasks, but doesn't crash, returns to the previous slot too. So does a build
  whose Bitair task (purifier, power limiter, trial check) has stopped for a minute or more once the 30 minutes are
  over, even with Wi-Fi and the web server up. Without that task the 10 minutes can't be confirmed.
- The 30 minutes count from each boot (uptime). A restart during the trial that isn't a crash starts them again.
- If the bootloader never ran the new slot (invalid image), the record is closed as "not booted".
- After a rollback for crashes the previous version closes the record as `rolled-back` with the reason `crashes`, also
  when the early boot guard below did the switch.
- The previous slot must still hold an AxeAir build. Otherwise the trial is closed and the new version keeps running.
- **Early boot guard.** The steps above need NVS, so a build that crashes or hangs (watchdog) before NVS is up would
  loop forever. The upload therefore also arms a small record in RTC memory, which survives software and crash
  resets. The new build checks it first thing at boot and counts crash resets. After **3 crash resets** without the
  trial committing, it selects the previous slot (only if that still holds an AxeAir build) and restarts. A software
  restart from the web UI doesn't count. A power cut clears RTC memory, so it also clears this guard, and the NVS
  trial above takes over again.

Status in `/api/system/info`: `otaTrialState` (`none`, `trial`, `committed`, `rolled-back`, `not-booted`),
`otaTrialVersion`, `otaTrialPrev`, `otaTrialReason`, `otaTrialCrashes`, `otaTrialHealthyS`, `otaTrialHoldS`,
`otaTrialDeadlineS`, `otaEarlyGuardArmed`, `otaEarlyGuardResets`. The Update page shows it.

Slot verification reads the whole image, so the result is cached per slot and only redone after an upload.

## Endpoints changed from upstream

| Upstream | AxeAir on Bitair boards |
|---|---|
| Update page: `api.github.com/repos/bitaxeorg/esp-miner/releases` | `api.github.com/repos/<updateRepo>/releases` |
| Update page: link to `esp-miner.bin` only | Install downloaded and verified by the device, manual verify with `SHA256SUMS` |
| `POST /api/system/OTA`: any image to the next OTA slot | `bitair_ota_upload()`: image checks, slot policy, checksum, trial, `?storeStockCopy=1` |
| `POST /api/system/OTAWWW` | 403, the web UI is embedded |
| PATCH `useCustomWWW: 1` | refused on Bitair |
| `POST /api/system/boot`: any slot with an app description | Bitair slot rules: verified Heatbit or AxeAir image only |
| (none) | `GET /api/bitair/ota`, `POST /api/bitair/return-to-stock` |
| (none) | `POST /api/bitair/ota/github`, `GET /api/bitair/ota/github` (install from a release on the device) |

## Code and tests

- `main/bitair/bitair_ota_logic.c`: image parsing and classification, marker scan, slot policy, stock pick, trial
  state machine, and for the install on the device the tag check, URL building, redirect host check, `SHA256SUMS`
  parsing, and the download state machine (host tested in `test/bitair_host/test_bitair_power_ota.c`).
- `main/bitair/bitair_ota.c`: the ESP-IDF side (image writer, upload, download task). `test/bitair_host/ota_harness`
  compiles it against a fake flash, otadata, NVS, and HTTP request and counts every boot selection, trial record, and
  restart (store-only must never make one).
- `main/http_server/axe-os/src/app/bitair/update-checks.ts`: SHA-256, SHA256SUMS parsing, image checks (Angular tests).
- `main/http_server/axe-os/src/app/components/update/`: the Update page, including the install flow and its progress
  polling (Angular tests).
