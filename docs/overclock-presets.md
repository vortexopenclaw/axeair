# Performance presets

Bitair only. **Settings > Performance presets** offers four presets. Each sets the ASIC frequency, the core voltage,
and a minimum fan mode. Manual frequency and core voltage stay available in the regular AxeOS form below the presets,
exactly as in AxeOS. Changing them by hand switches the preset to **Custom**.

| Preset | Frequency | Core voltage | Fan at least | Expected hashrate | Power in AxeOS | Input current (est.) |
|---|---|---|---|---|---|---|
| Quiet | 525 MHz | 1100 mV | Light | about 1.07 TH/s | about 16 W | 1.16 A |
| Stock | 600 MHz | 1150 mV | Light | about 1.22 TH/s | about 19 W | 1.42 A |
| Performance | 625 MHz | 1175 mV | Medium | about 1.28 TH/s | about 20 W | 1.54 A |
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
