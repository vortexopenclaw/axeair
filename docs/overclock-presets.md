# Performance presets

Bitair only. **Settings > Performance presets** offers four presets. Each sets the ASIC frequency, the core voltage,
and a minimum fan mode. Manual frequency and core voltage stay available in the regular AxeOS form below the presets,
exactly as in AxeOS. Changing them by hand switches the preset to **Custom**.

| Preset | Frequency | Core voltage | Fan at least | Expected hashrate | Expected core power |
|---|---|---|---|---|---|
| Quiet | 525 MHz | 1100 mV | Light | about 1.07 TH/s | about 15 W |
| Stock | 600 MHz | 1150 mV | Light | about 1.22 TH/s | about 19 W |
| Performance | 650 MHz | 1200 mV | Medium | about 1.33 TH/s | about 22 W |
| Max (beyond spec) | 700 MHz | 1250 mV | Turbo | about 1.43 TH/s | about 26 W |

"Core power" is the power AxeOS shows, which is also what the Heatbit app shows as miner consumption. Heatbit's spec
for the unit is 25 W. Max is above it, so the UI marks it and asks for confirmation, and the API refuses
`{"ocPreset":"max"}` unless the request also has `"ocBeyondSpecAck":1`.

## Where the numbers come from

- **Stock** is the measured stock setting: 600 MHz and 1150 mV gave about 1.15 to 1.25 TH/s at about 18.8 W.
- Hashrate is frequency times the BM1370's 2040 cores, the same formula AxeOS uses for "expected hashrate".
- Power estimates scale the measured stock point by frequency times voltage squared.
- Reference measurements from another firmware on the same hardware: 700 MHz and 1250 mV ran at 1.43 TH/s with the
  regulator at 63 to 65 °C. 800 MHz and 1265 mV ran at 1.62 TH/s with the regulator at 73 °C and about 38 W at the
  wall, close to the 3 A input fuse at 15 V. That is why Max stops at 700 MHz.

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
