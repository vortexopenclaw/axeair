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
- Upstream overheat protection still stops mining, cools down, and restarts at lower settings. That switches the
  preset to Custom.
- The fan output stays capped at the hardware maximum (register 0x2F, about 75 % PWM).
- The TPS546 current limits (35 A warning, 40 A fault) are unchanged.
- The input power limiter (2.0 A sustained, 2.5 A hard trip) applies on top, to presets and manual settings alike.
  See [power-safety.md](power-safety.md).

## Automatic step-down

With **Automatic step-down** on (default), the firmware drops to the next lower preset (Max to Performance to Stock
to Quiet) when, for 10 seconds in a row:

- the chip is at 67 °C or more, or
- the voltage regulator is at 80 °C or more, or
- core power is above the **core power limit** (default 28 W, settable from 15 to 30 W).

After a step it waits at least 60 seconds before stepping again. Quiet is the lowest preset, and Custom settings are
never changed by the step-down. The Settings page shows the last step-down and its reason. Invalid temperature
readings (for example while the ASIC is unpowered) are ignored.

## API

| Field | Where | Meaning |
|---|---|---|
| `ocPreset` | PATCH `/api/system`, info | selected preset: `quiet`, `stock`, `performance`, `max`, or `custom` |
| `ocBeyondSpecAck` | PATCH only | must be `1` to select a preset beyond spec |
| `ocPresetActive` | info | the preset whose values are in effect, or `custom` |
| `ocPowerLimit` | PATCH, info | core power limit in W for the step-down (15 to 30) |
| `ocAutoStepDown` | PATCH, info | 1 = step-down on (default) |
| `ocStepDownReason`, `ocStepDownFrom`, `ocStepDownAgeS` | info | last step-down: `chip-temp`, `vr-temp`, or `power`, the preset it left, seconds ago (-1 = none) |

`GET /api/bitair/presets` returns the preset table and the step-down limits.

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
