# Performance presets

Bitair only. **Settings > Performance** offers four presets. Each sets the ASIC frequency, the core voltage,
and a minimum fan mode. Manual frequency and core voltage stay available in the regular AxeOS form below the presets,
exactly as in AxeOS. Changing them by hand switches the preset to **Custom**.

| Preset | Frequency | Core voltage | Fan at least | Expected hashrate | Power in AxeOS | Input current (est.) |
|---|---|---|---|---|---|---|
| Quiet | 525 MHz | 1150 mV | Light | about 1.07 TH/s | about 17 W | 1.26 A |
| Stock | 600 MHz | 1150 mV | Light | about 1.22 TH/s | about 19 W | 1.42 A |
| Performance | 650 MHz | 1200 mV | Medium | about 1.33 TH/s | about 21 W | 1.66 A |
| Max (beyond spec) | 675 MHz | 1225 mV | Turbo | about 1.38 TH/s | about 23 W | 1.79 A |

"Power in AxeOS" is the power AxeOS shows (regulator output plus a fixed 5 W), which is also what the Heatbit app
shows as miner consumption. The input current is the estimated current from the 15 V input with a 10 % margin; every
preset stays at or below 1.8 A, under the 2.0 A input limit (see [power-safety.md](power-safety.md)). All values are
estimates to be confirmed on hardware with `tools/validate_power_presets.sh`.

Heatbit's spec is 25 W total and 17 W for the mining chip. Max is above the chip spec, so the UI marks it and asks for
confirmation, and the API refuses `{"ocPreset":"max"}` unless the request also has `"ocBeyondSpecAck":1`. Max and
Performance were lowered from 700/1250 and 650/1200 so that no preset relies on beyond-spec input power.

## Where the numbers come from

- **Stock** is the measured stock setting: 600 MHz and 1150 mV gave about 1.15 to 1.25 TH/s at about 18.8 W.
- Hashrate is frequency times the BM1370's 2040 cores, the same formula AxeOS uses for "expected hashrate".
- Power estimates scale the measured stock point by frequency times voltage squared.
- Reference measurements from another firmware on the same hardware: 700 MHz and 1250 mV ran at 1.43 TH/s with the
  regulator at 63 to 65 °C. 800 MHz and 1265 mV ran at 1.62 TH/s with the regulator at 73 °C and about 38 W at the
  wall, close to the 3 A input fuse at 15 V. Max now stops at 675 MHz / 1225 mV to keep the input at 1.8 A or less.

Your unit may differ. Watch the temperatures after you change presets.

## Safety rules

All upstream and Bitair safety rules stay on with every preset:

- The fan never drops below Light while the ASIC is powered.
- At 65 °C ASIC temperature the fan is forced to Turbo (released below 62 °C).
- If the ASIC temperature is unknown while hashing, the fan is forced to Turbo.
- Upstream overheat protection still stops mining and cools down. On a Bitair it then restarts on the Quiet preset
  (525 MHz / 1150 mV) instead of upstream's 100 MHz and 100 mV lower setting, which would undervolt the chip and,
  after a second event, go below the regulator's 1.0 V minimum. If you were already at Quiet or lower, your setting
  stays as it is.
- Frequency and core voltage only accept 400 to 800 MHz and 1000 to 1400 mV on a Bitair. Anything else is refused.
- The fan output stays capped at the hardware maximum (register 0x2F, about 75 % PWM).
- The TPS546 current limits (35 A warning, 40 A fault) are unchanged.
- The input power limiter (2.0 A sustained, 2.5 A hard trip) applies on top, to presets and manual settings alike.
  See [power-safety.md](power-safety.md).

## Automatic step-down

With **Automatic step-down** on (default), the firmware lowers the frequency in small steps instead of dropping a
whole preset. It works the same for presets and for manual (Custom) settings, and it never changes your saved
setting: it is a runtime cap, like the input power limiter.

- **Step down.** When the chip is at the **chip temp limit** (67 °C by default) or the voltage regulator at 80 °C,
  for 10 seconds in a row, the frequency drops 25 MHz. The core voltage follows the measured curve for the new
  frequency (525 MHz / 1150 mV, 600 / 1200, 650 / 1200, 675 / 1225, in between interpolated and rounded to 5 mV),
  never above your own voltage. On the test unit 600 MHz at 1150 mV gave 10 to 35 % ASIC errors, or one of the four
  hash domains stopped, while 1175 mV gave about 2.5 % and 1200 mV under 1 %, so the curve uses 1200 mV at 600 MHz.
- **Again if needed.** Every 60 seconds it checks again and drops another 25 MHz if still over.
- **Floor.** It stops at 400 MHz. If the chip is still too hot there, the upstream overheat protection (chip 75 °C,
  regulator 105 °C) is the last resort, as before.
- **Recover.** After 5 minutes with the chip below the limit minus 5 °C (62 °C by default), the regulator below
  75 °C and core power more than 1 W under the core power limit, it goes back up 25 MHz, then again every 5 minutes,
  until it reaches your setting. Between 62 and 67 °C it holds, so it does not bounce between two steps.
- **Core power.** Core power above the **core power limit** (default 28 W, settable from 15 to 30 W) is handled by
  the input power limiter, which also steps 25 MHz at a time (see [power-safety.md](power-safety.md)). The frequency
  that runs is the lowest of both caps.

The dashboard, the Air page and Settings show it as **Limited to 625 MHz (chip temp)**. A reboot clears the cap.
Invalid temperature readings (for example while the ASIC is unpowered) are ignored. While mining is paused the cap is
kept and the timers restart when mining resumes.

**Chip temp limit** (`ocChipLimitC`) can only be lowered: 45 to 67 °C, default 67 °C. Lower it if you want the unit to
run cooler or quieter at the cost of hashrate, or to test the step-down without real overheating.

## API

| Field | Where | Meaning |
|---|---|---|
| `ocPreset` | PATCH `/api/system`, info | selected preset: `quiet`, `stock`, `performance`, `max`, or `custom` |
| `ocBeyondSpecAck` | PATCH only | must be `1` to select a preset beyond spec |
| `ocPresetActive` | info | the preset whose values are in effect, or `custom` |
| `ocPowerLimit` | PATCH, info | core power limit in W for the step-down (15 to 30) |
| `ocAutoStepDown` | PATCH, info | 1 = step-down on (default) |
| `ocChipLimitC` | PATCH, info | chip temperature where the step-down starts, 45 to 67 °C (default 67, lower only) |
| `ocChipRecoverC`, `ocVrLimitC` | info | recovery chip temperature (limit - 5 °C) and the regulator limit (80 °C) |
| `thermalLimitMhz`, `thermalLimitReason` | info | the thermal cap in MHz (0 = none) and why: `chip-temp`, `vr-temp`, or `none` |
| `thermalLimitAtFloor`, `thermalLimitSteps`, `thermalLimitReleases`, `thermalLimitAgeS` | info | at 400 MHz, steps down and up since boot, seconds since the last change (-1 = none) |
| `frequencyLimitMhz`, `frequencyLimitReason` | info | the lowest cap in effect (thermal or input power, 0 = none) and why: `chip-temp`, `vr-temp`, `input-current`, `core-power`, `trip`, `sensor`, `none` |
| `frequencyEffective`, `coreVoltageEffective` | info | what actually runs, after every cap |

`GET /api/bitair/presets` returns the preset table and the step-down limits and timings.

## Measured on hardware

One Bitair, purifier fan on Light unless the preset sets a higher minimum, 3 minutes per setting. Input current is the firmware estimate, not a meter reading.

| Setting | Hashrate | Core power | Input estimate | Chip | Regulator |
| --- | --- | --- | --- | --- | --- |
| 525 MHz / 1150 mV | 1.07 TH/s | 12.3 W | 1.17 A | 40 C | 52 C |
| 600 MHz / 1150 mV | 1.19 TH/s | 14.1 W | 1.33 A | 43 C | 55 C |
| 650 MHz / 1200 mV | 1.32 TH/s | 16.9 W | 1.58 A | 47 C | 59 C |
| 675 MHz / 1225 mV | 1.36 TH/s | 18.1 W | 1.69 A | 45 C | 58 C |

525 MHz at 1100 mV hashed at only 0.79 TH/s with a high error rate, so Quiet uses 1150 mV. The table values above the measurements come from a conservative model with a 10% margin, so real draw is lower.

The Bitair has no fan on the heatsink. The purifier's main fan pushes air through it, so cooling depends on the purifier fan mode. Each preset sets a minimum fan mode for that reason.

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
  Medium, 36 % on Turbo), and after a restart one of the four hash domains can stop altogether. At 1175 mV errors were
  about 2.5 %, at 1200 mV under 1 % with the full 1.22 TH/s. The 600 MHz Light row above ran with one domain stopped.

## Wall power

Measured at the wall with a smart plug, one unit, case closed, HEPA filter in, 3 minutes per setting. Full table and
setup in [power-safety.md](power-safety.md#wall-power-measurements).

- Max with the fan on Turbo drew 30.56 W at the wall. The firmware estimated 25.0 W and 1.69 A for the board. That
  includes the adapter loss and the purifier fan, so the board itself draws less.
- Stock drew 21.81 W on Light and 24.78 W on Turbo. The fan accounts for about 3 W of that difference.
- The firmware estimate matches or slightly exceeds what the wall numbers leave for the board, so it errs safe.
- The worst case is about 1.8 A on the 15 V side, against the 3 A fuse.
- With the case closed, Quiet, Stock, Performance and Max averaged 37.0, 40.5, 42.6 and 45.2 °C at the chip and 45.2,
  48.0, 50.2 and 53.0 °C at the regulator. That is 3 to 7 °C cooler at the regulator than with the case open.
- Performance keeps its Medium minimum fan, because at 650 MHz / 1200 mV on Light the temperatures were still rising
  after 3 minutes.
- Two more readings (Max on Turbo again, and the idle draw with mining paused and the fan off) are being measured. See
  the placeholder rows in [power-safety.md](power-safety.md#wall-power-measurements).
