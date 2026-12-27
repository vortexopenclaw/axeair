# Changelog

AxeAir changes. The Unreleased section lists what is on main but not in a release yet. When a release is cut, its
notes start from that list and the section moves under the release's tag. Released versions and their notes are on
the GitHub Releases page.

## Unreleased

### Power and mining

- When no mining chip is found after a pause or an overheat, the unit switches the chip power off and tries again after
  30 seconds, then less often, up to every 5 minutes.
- When no chip is found at power-on, the chip stays off until you restart the unit. Before, a later pause and resume
  could run it at full power with no work.
- The dashboard says when the mining chip didn't start, and why.
- A new core voltage that the regulator refused is set again until it is accepted.
- The frequency only rises once the regulator accepted the higher voltage.
- A power-off that failed is tried again.
- The dashboard shows an overheat at once. Before, it could take 20 seconds or more.
- After a restart or power cut during an overheat cooldown, the unit starts at the reduced setting and leaves overheat
  mode by itself. Before, the fan stayed on Turbo until you turned overheat mode off.
- A failed read from the regulator can no longer lead to a wrong core voltage.

### Fan

- Quiet start: the fan now starts at 50 % for 0.8 seconds. Before, the fan controller ran it at 100 % for about
  3 seconds at every power-on and every time it started from Off.
- The unit reads every fan setting back from the fan controller. If the controller doesn't take the setting several
  times in a row, mining stops and the dashboard says so. The fan has no speed sensor, so the unit can't tell whether it
  really turns.

### Settings

- Changing a setting and quickly changing it back keeps the last value.
- After you save or delete a pool, the unit no longer loads the old pool again.
- A preset set over the API is stored at once. Before, a restart right after it could leave the unit on Custom with the
  old values.
- Saving other settings no longer ends an overheat cooldown or turns overheat mode back on.

### Updates and install

- The release notes on the Update page keep their paragraphs.
- Installing an update needs less web server memory.
- `tools/make_otadata.py` ignores boot entries that the bootloader rejects, so it picks the right free slot after a
  failed update.
- `flashing.md` no longer tells you to write a factory image at `0x0`. That would erase the settings and identity of a
  Bitair.

## v2.15.4-air.8 (December 26, 2026)

- Dashboard: the air readings stay on one line on phones.
- Settings: on a Bitair, Save sends the frequency and voltage only when you changed one of them. Before, saving
  another setting could be refused after the unit had lowered its own frequency while the page was open.
- Update page: the text about the update trial now states the rule the firmware uses. Once a boot is 30 minutes old,
  the unit goes back to the previous version whenever no 10-minute stretch with Wi-Fi and the web UI up is under way.
- Preset test script (`tools/validate_power_presets.sh`): a Custom setting beyond the chip spec is restored after the
  test instead of being refused.
- Docs: a power cut during the first boot after the update can leave the setting labelled Custom. Pick Stock to fix
  it.
- Contributing: pull requests are welcome, see CONTRIBUTING.md.
- For developers: `tools/linux_host_tests.sh` runs the CI host tests on Linux with Docker, and the `tools/pre-push`
  hook runs it and the privacy check before a push. The preset migration marker is now decided in one tested
  function, with the same behavior.

### Updates

- While a new version is on trial, no other install or upload is accepted. The other slot is the way back, so it stays
  untouched. The page shows this reason and no longer suggests a manual upload that would be refused too.
- When the unit refuses an upload, the page shows the reason. Before, the connection was often cut first.
- An update is not installed when the unit can't save its trial record, because it would have no way back.
- A new version that hangs, before or after Wi-Fi is up, now goes back to the previous version once the 30-minute trial
  limit has passed.
- After a rollback because of crashes, the Update page says that the update was rolled back.
- An older release is offered as **Downgrade to**, with a note. This also works on development builds.
- The page shows next to Browse whether the selected file was checked against SHA256SUMS. The result of an earlier file
  no longer stays there.
- A second click on Install no longer hides the running install, and slow status answers no longer stop the progress
  display.
- After a downgrade to air.6 or older, the next update moves the old presets again in more cases. See
  docs/overclock-presets.md.

### Power, fan and presets

- The power limiter tries 400 MHz before it pauses mining.
- When the power readings fail, a lower limit that is already active stays. The 30 seconds of good readings before the
  normal limit returns start again after mining stops.
- With an active temperature limit, the power limiter lowers the frequency from that limit, so it takes effect sooner.
- The reason shown for a limit is the one that caused it.
- A fan fault during startup only delays mining. It starts once the fault clears.
- Selecting the active preset again applies it, also after you changed the frequency or voltage by hand. The last
  choice wins, and a preset wins over a frequency or voltage sent in the same request.

### Settings and Air page

- Switches go back to the unit's real setting when a save fails.
- Edits made while a save is running are kept. Applying a preset also keeps your other unsaved edits.
- A pair beyond the chip spec asks for confirmation also when the unit had lowered its own setting meanwhile.
- Picking another fan mode cancels a manual speed that wasn't sent yet.
- Changing the place or the units no longer shows old weather under the new label.
- A failed ZIP code lookup shows an error instead of "no match". Long place names are cut to the length the unit
  accepts.

### Heatbit app link

- Saving the link settings no longer turns MQTT telemetry or pool sync back on.
- The page follows the 10-minute window for changing the endpoints. If it closes before you save, a warning says that
  the endpoint changes were not saved.
- A pause set with `POST /api/system/pause` stays when you change the purifier mode, turn the link off, or the app
  changes the pool. It ends with `POST /api/system/resume` or when the app turns mining on.
- Turning the unit on or off in the app during a pool change now takes effect.
- A pool change from the app is used without a restart when the primary pool runs on Stratum V1, also when the old pool
  is dead. With Stratum V2 it is saved and the unit asks for a restart. The restart notice clears after a later change
  is used without one.
- Very deeply nested JSON is refused, so it can't crash the unit.

### For developers

- `tools/pre-push` runs the privacy check and the Linux host tests on the pushed commits, not on the checked-out files.
- The privacy check scans every commit and any file name. CI also checks tracked files and the built image for host
  names with the vendor's name.
- `tools/sync_upstream.sh` skips patches that upstream already has, and `--finish` completes a sync done by hand.
- The preset test script tries again when restoring your setting fails, and warns when it can't.
- The repository tools have their own tests, which run with the host tests. The host tests leave no files in the tree.

## v2.15.4-air.7 (December 8, 2026)

### Presets without voltage errors

- Stock is now 600 MHz at 1200 mV. That's Heatbit's own speed with 50 mV more voltage. Heatbit's 1150 mV gave about
  13 % ASIC errors and 95 % of the expected hashrate on our unit, and a tester saw the same. 1200 mV gives about 1 %
  errors and the full hashrate.
- The Quiet preset is removed. Three presets remain: Stock (600 MHz, 1200 mV, the default), Performance (650 MHz,
  1200 mV) and Max (675 MHz, 1225 mV, beyond spec, asks first). Heatbit itself only runs 600 MHz, and Quiet didn't
  make the unit quieter: the purifier fan mode sets the noise. The Frequency and Core Voltage dropdowns stay, so
  525 MHz or less can still be set by hand. `PATCH /api/system` now refuses `{"ocPreset":"quiet"}` with 400.
- Performance and Max keep their values.
- Every preset now runs with the fan on Light. Performance no longer forces Medium and Max no longer forces Turbo.
  10-minute runs on Light settled 15 °C or more under the chip limit.
- 700 MHz at 1250 mV stays out: it read 1.89 A on Light, over the 1.8 A every preset has to stay under.
- The expected power and input current shown for Stock follow the new voltage (1.54 A, an estimate with a 10 %
  margin).

### Stock is the default, and existing units get the fix

- A new install starts on Stock.
- Once, on the first boot after the update, the two old preset pairs move to Stock and take the new preset's name:
  525 MHz at 1150 mV (old Quiet) and 600 MHz at 1150 mV (old Stock and Heatbit's factory setting) both become Stock
  (600 MHz, 1200 mV). This also happens when the unit had them saved as Custom, because air.6 could show an old
  Stock or Quiet setting as Custom, and 1150 mV hashes badly at both speeds.
- A unit saved on Quiet moves to Stock (600 MHz, 1200 mV). That includes Quiet 525 MHz at 1175 mV from builds of main
  before this change: the migration marker is now schema 2, so units that stored schema 1 run the step once more.
  A Quiet label with other values keeps them as Custom.
- Every other Custom setting stays Custom and keeps its values, also when it equals a preset. Values that only test
  builds used as presets (525/1100, 625/1175, 700/1250), and a Custom 525/1175, are a user's own setting and stay as
  they are.
- The unit stores that the migration is done (`oc_preset_mig`) once the update is permanent: when the update trial
  passes, or on the first boot of an install without a trial. From then on boots never change the setting, and
  525/1150 or 600/1150 picked by hand afterwards stays. After a rollback or a downgrade to air.6 or older, the next
  update moves the two old pairs again.
- A unit saved on a preset whose values were changed just before a restart (by hand, or by overheat recovery) keeps
  those values as Custom at boot. A boot never raises the frequency or voltage.
- The preset id is now really saved when it equals the default (`stock`). Before, the write was skipped, the key
  stayed missing, and the runtime check could read the default as a Stock selection.

### Other changes

- The power limiter's trip cap is now an internal recovery point, 525 MHz at 1175 mV (0.7 to 1.0 % errors on the test
  unit), its sensor fallback Stock at 1200 mV, and the thermal step-down voltage curve starts at 1175 mV, all
  matching the measurements. The recovery point isn't a preset you can pick.
- Overheat recovery restarts at no more than the recovery point: the lower of your frequency and 525 MHz, and the
  lower of your voltage and 1175 mV, frequency first. The setting then shows Custom. It used to restart on Quiet.
- The manual Frequency and Core Voltage dropdowns on a Bitair now default to 600 MHz and 1200 mV, list the preset
  points and the recovery point (525, 600, 650, 675 MHz and 1175, 1200, 1225 mV), stop at Max (675 MHz), and no longer offer 1000, 1060 or
  1100 mV. The API still accepts 400 to 800 MHz and 1000 to 1400 mV. Other boards are unchanged.
- Purifier fan: the firmware writes the fan controller only when the fan setting changes, plus a refresh once a
  minute (it was every 5 seconds). A single failed write no longer stops mining until a reboot. It retries, flags a
  fault only after 10 failures in a row, and clears the fault only after a minute of good writes, so a flaky bus
  can't start and stop mining every few seconds.
- The power limiter's start-up grace (10 s for the hard trip, 30 s for the sustained limit) is given once per
  5 minutes. Mining that stops and starts again sooner continues the earlier grace instead of getting a new one.
- Manual frequency and voltage beyond the chip spec (for example 675 MHz at 1225 or 1250 mV, or 650 MHz at 1250 mV)
  now ask for the same confirmation as Max, in Settings and in the Swarm edit window, and `PATCH /api/system`
  refuses them without `ocBeyondSpecAck`.
- Docs: readme.md, docs/overclock-presets.md (new error-rate table on fan Light), docs/power-safety.md and
  docs/patch-layout.md describe the new values.

### Clearer pages (from the December audit)

- Settings: on a Bitair the upstream fan controls (Automatic Fan Control, Minimum Fan Speed, manual fan speed) are
  gone, because the purifier fan has its own modes on the Air page. The **Temp target setpoint** stays, and it can
  now be changed even after an overheat event. A line under it points to the Air page, and a line above Save says what
  Save covers.
- Settings: the active preset is highlighted, Custom shows as its own highlighted tile, and a line says presets apply
  right away. "Core Power Limit" is now **Power Limit (AxeOS)**, with a tooltip: it compares AxeOS power (core plus
  5 W), and whichever of it and the input current limit is reached first applies.
- Dashboard: the Power card on a Bitair shows **Input (est.)** and the measured core power, scaled to the input
  limit, and **Input Voltage** shows the 15 V input with a 15 V marker instead of the 5 V rail. The ASIC temperature
  marker sits at the step-down limit (67 °C) instead of the fan target. Off on the dashboard strip asks first, because
  it pauses mining.
- Air page: the temperature and humidity are labelled **Sensor temp** and **Sensor humidity** with a note that the
  sensor sits inside the warm unit. CO₂ is labelled **eCO₂ (estimated)**. "Purifier requests" is now **Front panel
  request**, with a visible explanation. On phones the six fan modes form a 3 by 2 grid, and the Power and Chip lock
  cards show one value per row. Charts keep a minimum range and are lightly smoothed.
- Pool page: a notice when the Heatbit app link manages the primary pool.
- Update page: Heatbit stock slots are labelled and link to Return to Heatbit firmware (with its warnings) instead of
  a plain Activate button. "Space" is now "Used". The release notes no longer repeat the title, and "this repository"
  names the repository. The update safety card gives the real trial timing.
- Heatbit app link: a normal close by the server (code 1000) isn't shown as an error, the last error shows its age,
  and the backend's short heartbeat frames are logged at debug level instead of as warnings. The settings no longer
  ask to turn on Link when it's already on.
- Swarm: the edit window for another Bitair links to that unit's Air page (new tab), not the local one.
- Browser tabs and the top bar say AxeAir. `/api/system/asic` and Swarm show the model as **Bitair** with its own
  colour.
- The log keeps more than 30 minutes: per-nonce ASIC result lines and full stratum messages are no longer logged at
  info level on a Bitair.

### Store a Heatbit stock copy without booting it

- New `POST /api/system/OTA?storeStockCopy=1` (API only, needs `X-Image-SHA256`): writes a verified Heatbit stock image
  to the inactive OTA slot and reads it back. It never changes the boot selection, never starts a trial, and never
  restarts, so the running AxeAir keeps mining. It refuses AxeAir, upstream, and other images, AP mode, locked chips,
  a running trial, and a missing inactive slot. Return to Heatbit firmware then has a newer copy than factory, and
  the next AxeAir update asks once before replacing it. See docs/updates.md.
- Host harness `test/bitair_host/ota_harness` runs the real update handler against fake flash and otadata and
  counts every boot selection and restart.
- A slot check that overlapped the write (the boot-time slot refresh) can no longer leave a stale result behind that
  hides the stored copy and lets the next update replace it without asking.

### Safety fixes

- The power limiter's sustained cap now lowers the voltage along the measured curve, like the thermal step-down.
- Overheat recovery never raises the frequency or the voltage. A setting below 1175 mV keeps its voltage.
- After a sensor fallback, the hard trip checks every reading during the 30 s wait.
- Clearing a trip that hasn't latched keeps the trip count, so repeated clears can't keep the latch from engaging.
- After purifier Off has stopped mining and cooled down, a held power trip no longer keeps the fan at Medium.
- A stalled client can't hold the web server in a POST to `/api/bitair/*` any more.
- The browser's AxeAir version check now uses exactly the firmware's rule, with shared test cases.

### Docs and repository

- Rollback timing everywhere: permanent after 10 minutes in a row with Wi-Fi and the web UI up, back to the previous
  version if no such stretch has started within 30 minutes of a boot, or after 3 crashes.
- Release notes from CI are plain lines: no table, no heading that repeats the release name, and full URLs instead of
  Markdown links, so every unit's Update page shows them cleanly. The install steps point to the README.
- Browser install guide: checking for an NVS key is now an explicit stop-or-continue step before anything is written.
- Browser install guide: an NVS check, the factory-slot path (`otadata-select-ota0.bin`, checked to equal the
  `make_otadata.py` output), where the internal USB port is, help when the unit doesn't show up on Wi-Fi, coming back
  to AxeAir after Return to Heatbit firmware, and a warning that a USB install replaces the Heatbit copy in that slot.
- README: the source archive for `make_otadata.py`, `py` on Windows, esptool 4.x command names, Windows hash commands,
  PORT examples, and one statement about how accurate the power estimate is.
- New SECURITY.md for AxeAir with private vulnerability reporting, and the upstream form for inherited AxeOS code.
- Removed the dead Discussions links and the issue template config (Issues are off).
