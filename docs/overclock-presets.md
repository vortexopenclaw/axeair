# Performance presets

Bitair only. **Settings > Performance** offers three presets. Each sets the ASIC frequency and the core voltage.
Manual frequency and core voltage stay available in the regular AxeOS form below the presets, exactly as in AxeOS.
Changing them by hand switches the preset to **Custom**, and the setting then stays Custom, even when the values equal
a preset. The one exception is the one-time update step for the two old preset pairs (see Updating from an older
version). Selecting a preset always applies it, also when it is the preset you just changed by hand. The last change
wins: a frequency or voltage set by hand right after a preset replaces it, also before the preset took effect.
Stock is the default.

| Preset | Frequency | Core voltage | Fan at least | Expected hashrate | Power in AxeOS | Input current (est.) |
|---|---|---|---|---|---|---|
| Stock | 600 MHz | 1200 mV | Light | about 1.22 TH/s | about 20 W | 1.54 A |
| Performance | 650 MHz | 1200 mV | Light | about 1.33 TH/s | about 21 W | 1.66 A |
| Max (beyond spec) | 675 MHz | 1225 mV | Light | about 1.38 TH/s | about 23 W | 1.79 A |

"Power in AxeOS" is the power AxeOS shows (regulator output plus a fixed 5 W), which is also what the Heatbit app
shows as miner consumption. The input current is the estimated current from the 15 V input with a 10 % margin. Every
preset stays at or below 1.8 A, under the 2.0 A input limit (see [power-safety.md](power-safety.md)). The firmware's
own estimates measured on fan Light were lower: about 1.46 A for Stock, 1.59 A for Performance and 1.74 A for Max.

### Why there's no Quiet preset

Heatbit's own firmware only runs 600 MHz, so Stock matches it and the other two presets go above it. Earlier builds
also had Quiet (525 MHz, 1175 mV), but it didn't make the unit quieter: the noise comes from the purifier fan, and the
fan mode sets it (see [air.md](air.md)). Quiet is gone, and `{"ocPreset":"quiet"}` is refused with 400. You can still
pick 525 MHz or less by hand in the Frequency dropdown.

525 MHz at 1175 mV stays in the firmware as the internal recovery point (525 MHz / 1175 mV), which gave 0.7 to 1.0 %
ASIC errors on the test unit. Overheat recovery and the input power trip use it as a ceiling (see Safety rules). It's
not a preset you can pick, and a unit that recovery moved there shows Custom.

Heatbit's spec is 25 W total and 17 W for the mining chip. Max is above the chip spec, so the UI marks it and asks for
confirmation, and the API refuses `{"ocPreset":"max"}` unless the request also has `"ocBeyondSpecAck":1`.

The same rule covers frequency and core voltage set by hand. A pair is beyond spec when its nominal core power (the
model below: 13.8 W at 600 MHz / 1150 mV, scaled by frequency times voltage squared) is above 17 W, or when the
frequency is above Max's 675 MHz. From the dropdowns that is 675 MHz at 1225 or 1250 mV and 650 MHz at 1250 mV.
Settings shows a note and asks before it saves such a pair, and `PATCH /api/system` refuses a `frequency` or
`coreVoltage` that moves to a different beyond-spec pair unless the request also has `"ocBeyondSpecAck":1`. Saving
other settings while such a pair is already in effect doesn't ask again.

### Why Stock uses 1200 mV

Stock runs at Heatbit's own speed, 600 MHz, with 50 mV more voltage. Heatbit's firmware sets 600 MHz and 1150 mV on
every boot. On our unit that gave about 13 % ASIC errors and only 95 % of the expected hashrate, and a tester reported
the same. At 1200 mV the errors drop to about 1 % and the full 1.22 TH/s comes through. The 525 MHz recovery point
uses 1175 mV for the same reason. Performance and Max already had enough voltage.

Up to air.6 the presets were Quiet 525/1150, Stock 600/1150, Performance 650/1200 with a Medium minimum fan, and Max
675/1225 with a Turbo minimum fan. Builds from main before this change had Quiet 525/1175. The measurements below
showed that every preset runs fine on Light, so no preset raises the fan any more.

### Updating from an older version

The old preset values move once, on the first boot after the update, before mining starts:

- The two old preset pairs move to Stock and take the new preset's name. Old Quiet 525 MHz / 1150 mV and old Stock
  600 MHz / 1150 mV, which is also Heatbit's factory setting, both become Stock 600 / 1200 mV. This also happens when
  the unit had them saved as Custom: air.6 could show an old Stock or Quiet setting as Custom, and both pairs hash
  badly on this chip.
- A unit saved on Quiet moves to Stock 600 / 1200 mV. That covers Quiet 525 / 1175 mV from builds before this change,
  whose overheat recovery also saved Quiet. A Quiet label with other values (changed by hand just before a restart)
  keeps its values as Custom.
- Every other Custom setting stays Custom and keeps its values, even when they equal a preset. That includes values
  that only test builds used as presets (525/1100, 625/1175, 700/1250), and a Custom 525 / 1175 mV stays Custom.
- A new install starts on Stock.
- A unit saved on Stock 600 / 1200, Performance or Max keeps it: their values didn't change.

| Saved before the update | After |
|---|---|
| Quiet at 525 / 1175 mV, 525 / 1150 mV, or without stored values | Stock 600 / 1200 mV |
| 525 / 1150 mV or 600 / 1150 mV, under any name (preset, Custom, none) | Stock 600 / 1200 mV |
| Quiet with any other values | Custom, values kept |
| Custom (also 525 / 1175 mV) or no name, any other values | Custom, values kept |
| Stock 600 / 1200, Performance 650 / 1200, Max 675 / 1225 | unchanged |

The unit stores that the migration is done (schema 2 in the NVS key `oc_preset_mig`)
once the update is permanent: when the update trial passes, or right away on an install without a trial (USB or
browser). A unit that stored schema 1 (a build with Quiet 525/1175) runs the step once more on this update. Boots during the trial run the step again, which
changes nothing once the values have moved. After that, later boots never change the setting, and 525/1150 or
600/1150 picked by hand stays as it is. A power cut during the first boot after the update, while the new values are
being saved, can leave the setting labelled Custom: pick Stock to fix it.

If the trial rolls back, or the unit is downgraded to air.6 or older later, the older firmware may store an old pair
again (its own Quiet and Stock, or its overheat recovery). The next update then moves the two old pairs again. A
rollback never stored the marker, and a downgrade is noticed from the firmware fingerprint that every version keeps
in NVS (`last_fw_fp`, compared with `oc_preset_fw`):

- The next update comes over USB or the browser installer: `last_fw_fp` still names the older firmware, so the step
  runs again.
- The next update comes from the older firmware's own web UI: air.7 and older empty `last_fw_fp` when they install an
  update or switch slots. Builds after air.7 leave it alone and store their own fingerprint in `oc_preset_keep` as
  well. If the last build that kept the marker was one of those, an empty `last_fw_fp` can only come from an older
  firmware, and the step runs again.
- The last build that kept the marker was air.7: an empty `last_fw_fp` is then also what a normal update from air.7
  looks like, so the step **doesn't** run again. A pair picked by hand on air.7 stays. The price is that after air.7,
  a downgrade to air.6, and a web update from there, an old Stock or Quiet pair saved on air.6 stays as Custom. Pick
  Stock to fix it.

A build that already kept schema 1 keeps the marker itself, so after a downgrade to such a build and back, a Quiet
picked there stays as Custom 525 / 1175 mV. Pick Stock to leave it.

At every boot a unit saved on a preset whose frequency or voltage no longer match it (changed by hand, or by overheat
recovery, just before a restart) keeps those values as Custom. Apart from the step above, a boot never raises the
frequency or voltage.

### Manual dropdowns

On a Bitair the manual Frequency and Core Voltage dropdowns list 400 to 675 MHz and 1150 to 1250 mV, with the preset
points included and Stock (600 MHz, 1200 mV) marked as the default. They stop at Max's frequency. Pairs beyond the
chip spec (675 MHz at 1225 or 1250 mV, 650 MHz at 1250 mV) ask for the same confirmation as Max (see above). The low voltages from the Gamma list (1000, 1060 and 1100 mV) are gone because they
hash badly on this chip. The API still accepts 400 to 800 MHz and 1000 to 1400 mV for anyone who sets values by
hand, and the power limiter covers them.

## Where the numbers come from

- **Stock** uses Heatbit's frequency. 600 MHz at 1200 mV gave 1.23 TH/s (100 % of expected) with about 1 % errors
  at about 20.6 W in AxeOS. Heatbit's 1150 mV gave 1.16 TH/s at 19.1 W with about 13 % errors.
- Hashrate is frequency times the BM1370's 2040 cores, the same formula AxeOS uses for "expected hashrate".
- Power estimates scale a measured reference point (600 MHz / 1150 mV, 13.8 W core) by frequency times voltage
  squared and add 10 %.
- Reference measurements from another firmware on the same hardware: 700 MHz and 1250 mV ran at 1.43 TH/s with the
  regulator at 63 to 65 °C. 800 MHz and 1265 mV ran at 1.62 TH/s with the regulator at 73 °C and about 38 W at the
  wall, close to the 3 A input fuse at 15 V. Max now stops at 675 MHz / 1225 mV to keep the input at 1.8 A or less.

Your unit may differ. Watch the temperatures after you change presets.

## Safety rules

All upstream and Bitair safety rules stay on with every preset:

- The fan never drops below Light while the ASIC is powered.
- At 65 °C ASIC temperature the fan is forced to Turbo (released below 62 °C).
- If the ASIC temperature is unknown while hashing, the fan is forced to Turbo.
- Upstream overheat protection still stops mining and cools down. On a Bitair it then restarts at no more than the
  internal recovery point (525 MHz / 1175 mV): the lower of your frequency and 525 MHz, and the lower of your voltage
  and 1175 mV. Upstream instead lowers both by 100, which would undervolt the chip and, after a second event, go below
  the regulator's 1.0 V minimum. Recovery never raises your frequency or voltage, lowers the frequency before the
  voltage, and the setting is then Custom. No later boot raises it either. At or below 525 MHz and 1175 mV your
  setting stays as it is.
- Frequency and core voltage only accept 400 to 800 MHz and 1000 to 1400 mV on a Bitair. Anything else is refused.
  The manual dropdowns offer a smaller, tested list (see above).
- The fan output stays capped at the hardware maximum (register 0x2F, about 75 % PWM).
- The TPS546 current limits (35 A warning, 40 A fault) are unchanged.
- The input power limiter (2.0 A sustained, 2.5 A hard trip) applies on top, to presets and manual settings alike.
  See [power-safety.md](power-safety.md).

## Automatic step-down

With **Auto Step-down** on (default), the firmware lowers the frequency in small steps instead of dropping a
whole preset. It works the same for presets and for manual (Custom) settings, and it never changes your saved
setting: it is a runtime cap, like the input power limiter.

- **Step down.** When the chip is at the **chip temp limit** (67 °C by default) or the voltage regulator at 80 °C,
  for 10 seconds in a row, the frequency drops 25 MHz. The core voltage follows the measured curve for the new
  frequency (525 MHz / 1175 mV, 600 / 1200, 650 / 1200, 675 / 1225, in between interpolated and rounded to 5 mV,
  1175 mV below 525 MHz), never above your own voltage. The points are the preset settings and the recovery point. On the test unit 600 MHz
  at 1150 mV gave 10 to 35 % ASIC errors, or one of the four hash domains stopped, while 1200 mV gave about 1 %. At
  525 MHz, 1175 mV gave the fewest errors.
- **Again if needed.** Every 60 seconds it checks again and drops another 25 MHz if still over.
- **Floor.** It stops at 400 MHz. If the chip is still too hot there, the upstream overheat protection (chip 75 °C,
  regulator 105 °C) is the last resort, as before.
- **Recover.** After 5 minutes with the chip below the limit minus 5 °C (62 °C by default), the regulator below
  75 °C and AxeOS power more than 1 W under the **Power Limit (AxeOS)**, it goes back up 25 MHz, then again every 5 minutes,
  until it reaches your setting. Between 62 and 67 °C it holds, so it does not bounce between two steps.
- **AxeOS power.** Power above the **Power Limit (AxeOS)** (default 28 W, settable from 15 to 30 W) is handled by
  the input power limiter, which also steps 25 MHz at a time (see [power-safety.md](power-safety.md)). This limit
  compares AxeOS power, the measured core power plus 5 W, so 28 W means about 23 W of core power. The frequency that
  runs is the lowest of both caps.

The dashboard, the Air page and Settings show it as **Limited to 625 MHz (chip temp)**. A reboot clears the cap.
Invalid temperature readings (for example while the ASIC is unpowered) are ignored. While mining is paused the cap is
kept and the timers restart when mining resumes.

**Chip Temp Limit** (`ocChipLimitC`) can only be lowered: 45 to 67 °C, default 67 °C. Lower it if you want the unit to
run cooler or quieter at the cost of hashrate, or to test the step-down without real overheating.

## API

| Field | Where | Meaning |
|---|---|---|
| `ocPreset` | PATCH `/api/system`, info | selected preset: `stock`, `performance`, `max`, or `custom`. A PATCH applies the preset, also over a `frequency` or `coreVoltage` in the same request. Those values are still checked, but not stored. The preset's own pair is stored right away, so a restart after the request keeps the preset. A `frequency` or `coreVoltage` sent on its own later changes that pair |
| `ocBeyondSpecAck` | PATCH only | must be `1` to select a preset beyond spec, or to set `frequency` and `coreVoltage` to a different pair beyond spec |
| `ocPresetActive` | info | the preset whose values are in effect, or `custom` |
| `ocPowerLimit` | PATCH, info | Power Limit (AxeOS) in W, compared with AxeOS power (measured core power plus 5 W), 15 to 30 |
| `ocAutoStepDown` | PATCH, info | 1 = step-down on (default) |
| `ocChipLimitC` | PATCH, info | chip temperature where the step-down starts, 45 to 67 °C (default 67, lower only) |
| `ocChipRecoverC`, `ocVrLimitC` | info | recovery chip temperature (limit - 5 °C) and the regulator limit (80 °C) |
| `thermalLimitMhz`, `thermalLimitReason` | info | the thermal cap in MHz (0 = none) and why: `chip-temp`, `vr-temp`, or `none` |
| `thermalLimitAtFloor`, `thermalLimitSteps`, `thermalLimitReleases`, `thermalLimitAgeS` | info | at 400 MHz, steps down and up since boot, seconds since the last change (-1 = none) |
| `frequencyLimitMhz`, `frequencyLimitReason` | info | the lowest cap in effect (thermal or input power, 0 = none) and why: `chip-temp`, `vr-temp`, `input-current`, `core-power`, `trip`, `sensor`, `none` |
| `frequencyEffective`, `coreVoltageEffective` | info | what actually runs, after every cap |

`GET /api/bitair/presets` returns the preset table and the step-down limits and timings. PATCH refuses any other
`ocPreset` with 400, also the removed `quiet`: `{"ocPreset":"quiet"}` is refused with 400.

## Error rate on fan Light

One unit, case closed, purifier fan on Light (silent) the whole time, room about 26 °C. Each point ran 10 minutes:
2 minutes to settle, then 16 samples 30 s apart. Errors are the mean ASIC `errorPercentage`. Hashrate is the share of
the expected hashrate. Input is the firmware estimate.

| Setting | ASIC errors | Hashrate | AxeOS power | Input (est.) | Chip | Regulator |
|---|---|---|---|---|---|---|
| 525 MHz / 1150 mV | 1.35 % | 99.6 % | 17.2 W | not recorded | 40.1 °C | 48 °C |
| 525 MHz / 1175 mV (recovery point) | 0.64 % | 101.1 % | 17.9 W | about 1.30 A | 41.2 °C | 49 °C |
| 525 MHz / 1200 mV | 0.82 % | 99.0 % | 18.5 W | not recorded | 42.4 °C | 50 °C |
| 600 MHz / 1150 mV (Heatbit) | 12.87 % | 95.1 % | 19.1 W | not recorded | 43.6 °C | 52 °C |
| 600 MHz / 1175 mV | 1.22 % | 98.1 % | 19.8 W | not recorded | 44.7 °C | 53 °C |
| 600 MHz / 1200 mV (Stock) | 1.02 % | 100.4 % | 20.6 W | about 1.46 A | 46.4 °C | 55 °C |
| 650 MHz / 1200 mV (Performance) | 0.98 % | 101.0 % | 22.0 W | 1.59 A | 48.9 °C | 58 °C |
| 650 MHz / 1225 mV | 0.86 % | 99.8 % | 23.0 W | 1.67 A | 50.8 °C | 60 °C |
| 675 MHz / 1225 mV (Max) | 0.66 % | 99.4 % | 23.7 W | 1.74 A | 52.3 °C | 62 °C |
| 675 MHz / 1250 mV | 0.75 % | 100.4 % | 24.8 W | 1.83 A | 54.1 °C | 64 °C |
| 700 MHz / 1250 mV | stopped | | | 1.89 A | 54.8 °C | 65 °C |

- Heatbit's 600 MHz / 1150 mV is the only setting that fails Heatbit's own stability rule (at least 96 % of the
  expected hashrate and under 3 % errors). 25 to 50 mV more fixes it.
- More voltage than the preset gave no real gain at 650 or 675 MHz, only more current.
- 700 MHz / 1250 mV is not a preset. It read 1.89 A right away, over the 1.8 A every preset has to stay under, so the
  test stopped it. Above 675 MHz the limit is the input current (the fuse), not heat or noise.
- Every preset runs on Light with a wide margin: Max settles about 15 °C under the 67 °C chip limit.

## Measured on hardware

One Bitair, purifier fan on Light unless the preset set a higher minimum (up to air.6), 3 minutes per setting. Input current is the firmware estimate, not a meter reading. These are the old preset points.

| Setting | Hashrate | Core power | Input estimate | Chip | Regulator |
| --- | --- | --- | --- | --- | --- |
| 525 MHz / 1150 mV | 1.07 TH/s | 12.3 W | 1.17 A | 40 C | 52 C |
| 600 MHz / 1150 mV | 1.19 TH/s | 14.1 W | 1.33 A | 43 C | 55 C |
| 650 MHz / 1200 mV | 1.32 TH/s | 16.9 W | 1.58 A | 47 C | 59 C |
| 675 MHz / 1225 mV | 1.36 TH/s | 18.1 W | 1.69 A | 45 C | 58 C |

525 MHz at 1100 mV hashed at only 0.79 TH/s with a high error rate, and 1150 mV still gave 1.4 % errors, so the recovery point uses 1175 mV. The table values above the measurements come from a conservative model with a 10% margin, so real draw is lower.

The Bitair has no fan on the heatsink. The purifier's main fan pushes air through it, so cooling depends on the purifier fan mode. The fan never drops below Light while the chip is powered, and the measurements show Light is enough for every preset.

## Long runs on each fan mode

One unit, case closed, HEPA in, room about 27 °C, steady state (last 5 minutes of 20 to 45 minute runs). Hashrate is
the 10-minute average. Input is the firmware estimate.

| Setting | Fan | Chip | Regulator | Hashrate | Core power | Input (est.) |
|---|---|---|---|---|---|---|
| 600 MHz / 1150 mV | Light | 45.6 °C | 55 °C | see note | 14.8 W | 1.40 A |
| 600 MHz / 1150 mV | Medium | 40.0 °C | 48 °C | 1.14 TH/s (28 % ASIC errors) | 13.8 W | 1.31 A |
| 600 MHz / 1150 mV | Turbo | 38.5 °C | 45 °C | 1.11 TH/s (36 % ASIC errors) | 13.7 W | 1.30 A |
| 650 MHz / 1200 mV | Light | 50.1 °C | 59 °C | 1.32 TH/s | 17.2 W | 1.60 A |
| 650 MHz / 1200 mV | Medium | 44.8 °C | 53 °C | 1.32 TH/s | 16.6 W | 1.56 A |
| 650 MHz / 1200 mV | Turbo | 42.6 °C | 50 °C | 1.31 TH/s | 16.4 W | 1.55 A |
| 675 MHz / 1225 mV | Light | 53.0 °C | 63 °C | 1.38 TH/s | 18.9 W | 1.76 A |
| 675 MHz / 1225 mV | Medium | 47.1 °C | 56 °C | 1.38 TH/s | 18.2 W | 1.70 A |
| 675 MHz / 1225 mV | Turbo | 44.8 °C | 53 °C | 1.37 TH/s | 18.0 W | 1.67 A |

- Light is enough for every preset here: even Max settles 14 °C below the chip limit and 17 °C below the regulator
  limit. A hotter room raises these about one for one.
- 600 MHz at 1150 mV is marginal on this unit. The colder the chip, the more ASIC errors (10 % on Light, 28 % on
  Medium, 36 % on Turbo), and after a restart one of the four hash domains can stop altogether. At 1200 mV errors
  were about 1 % with the full 1.22 TH/s, so Stock now uses 1200 mV. The 600 MHz Light row above ran with one domain
  stopped.

## Wall power

Measured at the wall with a smart plug, one unit, case closed, HEPA filter in, 3 minutes per setting. Full table and
setup in [power-safety.md](power-safety.md#wall-power-measurements).

- Max with the fan on Turbo drew 30.56 W at the wall. The firmware estimated 25.0 W and 1.69 A for the board. That
  includes the adapter loss and the purifier fan, so the board itself draws less.
- The old Stock point (600 MHz / 1150 mV) drew 21.81 W on Light and 24.78 W on Turbo. The fan accounts for about
  3 W of that difference.
- The firmware estimate matches or slightly exceeds what the wall numbers leave for the board, so it errs safe.
- The worst case is about 1.8 A on the 15 V side, against the 3 A fuse.
- With the case closed, the old Quiet, Stock, Performance and Max points averaged 37.0, 40.5, 42.6 and 45.2 °C at the
  chip and 45.2, 48.0, 50.2 and 53.0 °C at the regulator. That is 3 to 7 °C cooler at the regulator than with the case open.
- Up to air.6 Performance kept a Medium minimum fan, because at 650 MHz / 1200 mV on Light the temperatures were
  still rising after 3 minutes. The 10-minute runs above show they settle at 49 °C at the chip, so air.7 dropped it.
- Max on Turbo measured again at 30.5 W. With mining paused and the fan off the whole unit drew 1.57 W.
