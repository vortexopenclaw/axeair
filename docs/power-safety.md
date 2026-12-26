# Power safety: staying far from the input fuse

Bitair only. AxeAir limits the estimated **input current** of the mining board, for presets and for manual
frequency and voltage alike, so the unit never gets close to its 3 A input fuse or overloads the power adapter.

## The hardware

| Part | Fact | Source |
|---|---|---|
| Input | 15 V nominal (USB-PD, "15V Type C" port on the purifier), into the mining board on CN1 pins 1-2 (VBUS) | mainboard schematic, readme |
| Fuse F1 | 3 A, 32 V, on the VBUS input: about 45 W at 15 V | `Power_15_5.kicad_sch` (F1 "3A 32V"), mainboard readme (CN1 VBUS "protected by fuse F1") |
| 5 V rail | NDP1415QF buck converter from VBUS; only switches on above about 12 V | `Power_15_5.kicad_sch` ("Uon=12V") |
| Core regulator | TPS546D24A, 5 V in, ~1.2 V out to the BM1370, reports READ_VIN, READ_VOUT, READ_IOUT | `power.kicad_sch` |
| VBUS sense | GPIO6, divider 51 k / 12 k (V = pin mV x 63 / 12) | readme, `esp32.kicad_sch` |
| Input current sensor | none | |
| Heatbit spec | 25 W total at max mode, mining chip 17 W | Heatbit product data |
| Adapter | rating unknown; assumed to be good for about 30 W | |

The TPS546D24A data sheet lists **READ_IIN as not supported** (it reads 0000h), so the regulator's input current
cannot be read. The estimate therefore starts from the regulator's output power.

### Is the purifier fan on this fuse? No.

`fan.kicad_sch` holds only the EMC2101 and its `FAN_PWM` output. The only fan-related pins on the system connector
CN1 are pin 10 `FAN_PWM` (EMC2101 PWM, 10 kΩ pull-up to 5 V) and pin 8 `FAN` (the purifier's mode request into
GPIO40). CN1 has no fan supply pin: its pins are VBUS, VBUS, GND, GND, SCL, LED, SDA, FAN, B, FAN_PWM. The fan motor
is therefore powered on the purifier side, before the mining board, and its current does **not** flow through F1.
It does load the adapter, which is one reason the default limit leaves headroom (see below). The display LED line
(GPIO41) is a logic signal as well; the LED itself is powered on the purifier side.

## The estimate

```
P_core  = READ_VOUT x READ_IOUT                         (TPS546 output, what AxeOS calls power minus its 5 W offset)
P_input = P_core / 0.85 / 0.90 + 1.5 W
I_input = P_input / V_vbus      (V_vbus from GPIO6; 12 V if the reading is missing or outside 9-22 V)
```

| Term | Value | Why |
|---|---|---|
| 0.85 | TPS546D24A efficiency | The data sheet curves at 5 V in and about 1 V out show roughly 88-90 % at 10-20 A. 0.85 is deliberately lower. |
| 0.90 | NDP1415QF 15 V to 5 V efficiency | A typical synchronous buck at 5-6 A is 92-95 %. 0.90 is deliberately lower. |
| 1.5 W | everything else on the board | ESP32-S3 with Wi-Fi, EMC2101, sensors, 3.3 V LDO loss. |
| 12 V fallback | divider when VBUS is unknown | The 5 V buck does not run below about 12 V, so the real VBUS is higher and the real current lower. |

The estimate is reported twice: raw (every 0.5 s) and as a 5-second moving average.

Check against measurements on this hardware (core W measured by the regulator):

| Point | Core | Estimated input | At 15 V |
|---|---|---|---|
| 600 MHz / 1150 mV, Heatbit's setting and Stock up to air.6 (AxeOS 18.8 W) | 13.8 W | 19.5 W | 1.30 A |
| 600 / 1240 (other firmware) | 16.5 W | 23.1 W | 1.54 A |
| 700 / 1250 (other firmware) | 20.0 W | 27.6 W | 1.84 A |
| 800 / 1265 (other firmware) | 23.6 W | 32.3 W | 2.16 A |

The other firmware showed its own "wall" estimates of 26-29 W, 32-33 W, and about 38 W (2.6 A) for the last three
points. Those include losses outside this board (the fan, the adapter) and use that firmware's own model, which is
not public.

**How accurate it is.** The [wall power measurements](#wall-power-measurements) below show the estimate errs on the
safe side. The estimate leaves out the adapter's conversion loss and the purifier fan (powered on the purifier side,
not through F1). With those taken out of the wall reading, the board input matches the estimate or sits slightly
below it. The limits below keep a wide margin on top of that.

### Uncertainty, in short

- No current sensor: every number is an estimate built on two assumed efficiencies.
- The efficiency assumptions are conservative (lower than the data sheets), which pushes the estimate up.
- TPS546 current readings have an offset of a few percent at light load.
- The fan and the adapter's own losses are not on F1 and are not included, but they matter for the adapter.
- Temperature: a hotter chip draws more current at the same settings. The limiter measures, so it follows this.

## The limits

| Limit | Default | Behaviour |
|---|---|---|
| Sustained input current | **2.0 A** (about 30 W at 15 V, 67 % of the fuse) | 5 s average above the limit for 3 s: frequency down 25 MHz, repeated every 8 s while still above. The voltage follows the measured curve at the capped frequency, never above the setting (the same curve as the thermal step-down). Back up one step after 60 s below limit - 0.15 A. |
| User setting | 1.0 to 2.0 A freely; up to **2.25 A** (75 % of the fuse) only with the beyond-spec acknowledgement | PATCH `inputCurrentLimitMa`, plus `inputBeyondSpecAck: 1` above 2000 |
| Hard trip | **2.5 A** raw for more than 2 s | Immediately capped at the recovery point (525 MHz / 1175 mV), an internal setting that isn't a preset. The voltage cap matches the measured curve (`bitair_curve_mv(525)`), because 525 MHz at 1100 mV hashed with a high error rate and 1150 mV still gave 1.4 % errors. If it's still above 2.5 A for 2 s after the 8 s step-down settle time, mining pauses. The fan stays at Medium or more, except once purifier Off has stopped mining and finished its cooldown (the chip is off then). Logged, alert in the UI. Normal limits return after 10 minutes. |
| Repeated trips | 3 trips within an hour | Mining stays paused until the user clears it (Settings, or POST `/api/bitair/power-clear`) or the unit restarts. Clearing an earlier trip that hasn't latched keeps the count, so clearing can't keep the latch from engaging. Clearing the latch starts the count over. |
| Floor | 400 MHz | The last step is shortened to land on 400 MHz. Still above the limit at 400 MHz (very high voltage or a fault): mining pauses like a trip, and it counts toward the 3-trip latch. |
| AxeOS power (`ocPowerLimit`, **Power Limit (AxeOS)** in Settings) | 28 W of AxeOS power, which is the measured core power plus 5 W (about 23 W of core power) | Same 25 MHz steps, for presets and manual settings. Whichever of this and the input current limit is reached first applies. |
| Chip / regulator temperature | chip 67 °C (`ocChipLimitC`, lower only, 45 to 67), regulator 80 °C | Gradual thermal step-down: 25 MHz down after 10 s over, again every 60 s while over, floor 400 MHz. Voltage follows the measured curve at the capped frequency, never above the setting. Back up 25 MHz per 5 min below chip limit - 5 °C, regulator 75 °C and AxeOS power below the Power Limit (AxeOS) - 1 W. See [overclock-presets.md](overclock-presets.md#automatic-step-down). |
| TPS546 current warn/fault | 35 A / 40 A | Unchanged (regulator protection). |
| Sensor failure | | Regulator readings missing or implausible for 5 s: capped at the Stock preset (600 MHz / 1200 mV, never above your own voltage) until they are valid again for 30 s. A lower cap that the limiter already set stays in place. If mining stops in between, the 30 s start over. The hard trip checks every reading during those 30 s. |
| Start-up | | No sustained limiting during the first 30 s after the ASIC starts, no hard trip during the first 10 s. One grace per 5 minutes: if mining stops and starts again sooner (a fan fault, pools, a pause), the earlier grace continues instead of starting over. Clearing a trip gives a fresh one. |

The limiter never changes your saved settings. It caps what is applied, and the UI shows both the set and the
effective frequency (`frequency` and `frequencyEffective`). A new manual setting or preset drops the cap and the
limiter checks the new setting from scratch.

The thermal step-down is a second, independent cap. The frequency that runs is the lowest of the two
(`frequencyEffective`), and `frequencyLimitMhz` / `frequencyLimitReason` say which one sets it. The thermal cap steps
down from whatever frequency is running, so the two never fight: when the input limiter already holds 625 MHz and the
chip is still too hot, the thermal cap goes to 600 MHz. The input limiter does the same: with a thermal cap of
500 MHz its next step goes to 475 MHz. The thermal cap is kept when you pick a new setting above it,
and dropped when the new setting is at or below it. On a step down, the frequency is lowered before the voltage.

## Presets

Every preset's estimated input current is at or below **1.8 A**, leaving room under the 2.0 A limit. Estimates scale
the measured 600 MHz / 1150 mV point by f x V² and add 10 % (which also covers the reference points above). The
firmware's own estimate measured on fan Light, in the last column, stays below the table value for every preset.

| Preset | Frequency | Voltage | Fan at least | Hashrate (est.) | AxeOS power (est.) | Core with margin | Input at 15 V (est.) | Measured on Light |
|---|---|---|---|---|---|---|---|---|
| Stock | 600 MHz | 1200 mV | Light | 1.22 TH/s | 20.0 W | 16.5 W | 1.54 A | about 1.46 A |
| Performance | 650 MHz | 1200 mV | Light | 1.33 TH/s | 21.3 W | 17.9 W | 1.66 A | 1.59 A |
| Max | 675 MHz | 1225 mV | Light | 1.38 TH/s | 22.6 W | 19.4 W | 1.79 A | 1.74 A |

Stock is Heatbit's 600 MHz with 50 mV more voltage, because Heatbit's 1150 mV gave about 13 % ASIC errors on our unit.
Max is above Heatbit's 17 W chip spec, so it still needs the beyond-spec confirmation. There's no Quiet preset any
more: the fan mode sets the noise. 525 MHz / 1175 mV (about 1.31 A estimated, about 1.30 A measured) is only the
internal recovery point for overheat recovery and the hard trip. 700 MHz / 1250 mV is not a
preset: it read 1.89 A on fan Light, over the 1.8 A target. See
[overclock-presets.md](overclock-presets.md#error-rate-on-fan-light) for the error-rate runs.

With the VBUS reading missing (12 V assumed) Max would read 2.24 A and be limited: that is intended.

## Wall power measurements

Measured on one unit with the case closed and the HEPA filter in. A Govee smart plug at the wall (about 118 V AC)
measured the whole unit: the power adapter, the purifier with its fan, and the mining board. Each setting ran for 3
minutes. The board input estimate is the firmware's own number (`inputPowerEstimate` and `inputCurrentEstimate`) read
at the same time.

| Setting | Fan | Wall | Board estimate | Estimated input current | Chip | Regulator |
|---|---|---|---|---|---|---|
| Max 675 MHz / 1225 mV | Turbo | 30.56 W | 25.0 W | 1.69 A | 45 °C | 53 °C |
| 650 MHz / 1200 mV | Light | 25.69 W | 23.7 W | 1.59 A | 49.9 °C, still rising | 58 °C |
| 600 MHz / 1150 mV (Stock up to air.6) | Turbo | 24.78 W | 19.5 W | 1.30 A | 39 °C | 46 °C |
| 600 MHz / 1150 mV (Stock up to air.6) | Light | 21.81 W | 19.8 W | 1.33 A | 44 °C | 52 °C |
| Max 675 MHz / 1225 mV (repeat) | Turbo | 30.5 W | not recorded | not recorded | not recorded | not recorded |
| Mining paused, idle | Off | 1.57 W | not recorded | not recorded | ASIC off | not recorded |

What this shows:

- **The purifier fan draws about 3 W more on Turbo than on Light.** At Stock the wall reading went from 21.81 W on
  Light to 24.78 W on Turbo while the board estimate stayed within 0.3 W.
- **The estimate errs on the safe side.** The wall number includes the adapter's conversion loss and the purifier fan,
  and the board estimate includes neither (the fan is powered on the purifier side, not through F1). Taking those
  out of the wall number leaves a board input that matches the estimate or sits slightly below it.
- **The fuse has a wide margin.** The worst case was Max with the fan on Turbo: 30.56 W at the wall. Even if all of
  it reached the 15 V side, with no adapter loss and the fan counted as well, that is about 2.0 A. With a typical
  adapter loss of about 12 % it is about 1.8 A. Either way it stays well below the 3 A fuse and close to the 1.69 A
  the firmware estimated.

### Closed-case preset test

An earlier preset table measured with the case closed, chip and regulator averages over each run:

| Setting | Chip | Regulator |
|---|---|---|
| 525 MHz / 1100 mV (an early Quiet) | 37.0 °C | 45.2 °C |
| 600 MHz / 1150 mV (Stock up to air.6) | 40.5 °C | 48.0 °C |
| 625 MHz / 1175 mV (an early Performance) | 42.6 °C | 50.2 °C |
| 675 MHz / 1225 mV (Max) | 45.2 °C | 53.0 °C |

The closed case ran 3 to 7 °C cooler at the regulator than the open case, because the case channels the purifier's
airflow over the heatsink. Run the unit with the case closed.

Up to air.6 Performance kept Medium and Max kept Turbo as their minimum fan modes, because at 650 MHz / 1200 mV on
Light the temperatures were still rising after 3 minutes. Longer runs on Light settled at 49 °C (Performance) and
52 °C (Max) at the chip, well under the 67 °C step-down limit, so since air.7 every preset runs on Light.

## API

`/api/system/info` (and the live websocket): `inputPowerEstimate`, `inputCurrentEstimate` (5 s average),
`inputPowerEstimateRaw`, `inputCurrentEstimateRaw`, `inputEstimateValid`, `inputEstimateVbus`,
`inputEstimateVbusAssumed`, `corePowerMeasured`, `inputCurrentLimit`, `inputCurrentLimitMa`,
`inputCurrentLimitDefault`, `inputCurrentLimitSpec`, `inputCurrentLimitMax`, `inputCurrentTrip`, `inputFuseRating`,
`powerLimiterState` (`idle`, `startup`, `ok`, `limiting`, `tripped`, `sensor-fallback`, `latched`),
`frequencyEffective`, `coreVoltageEffective` (after every cap), `frequencyLimitMhz`, `frequencyLimitReason`,
`thermalLimitMhz`, `thermalLimitReason`, `ocChipLimitC`, `powerLimiterFreqCap`, `powerLimiterPaused`, `powerLimiterStepDowns`,
`powerLimiterTrips`, `powerLimiterLastEvent`, `powerLimiterLastReason`, `powerLimiterLastEventAgeS`,
`powerLimiterHoldoffS`.

`GET /api/bitair/power`: the same plus the model constants and the last 10 limiter events.
`POST /api/bitair/power-clear`: clears a trip or latch.

## Code and tests

- `main/bitair/bitair_power.c`: estimator and limiter state machine, no ESP-IDF dependencies.
- Readings above the plausible range (core voltage above 1.8 V or current above 45 A) count as above the trip level,
  not as a sensor fault, so the hard trip and the latch still work. Settings outside 400 to 800 MHz and 1000 to
  1400 mV are refused, and stored values outside that range are capped.
- The power management loop changes the frequency 25 MHz per pass, so it keeps reading the sensors during a big
  change and a new cap takes effect right away. Each pass bumps a sample counter. If the limiter sees no new sample
  for 1.5 s (the loop is busy starting the ASIC, for example), the reading counts as invalid, and after 5 s the
  sensor fallback caps the unit at Stock.
- After a stop and start (purifier Off and On, or an overheat recovery), the loop ramps from the setting the restart
  applied, so the chip never runs faster than a new, lower setting.
- One owner for the first ASIC init after boot. If the purifier goes Off and On while the unit still waits for
  Wi-Fi, the power management loop starts mining and the boot code skips its own init. A fan fault that is active
  when Wi-Fi connects defers the init the same way, so mining starts once the fault clears. So does an overheat stop
  before Wi-Fi connects, until the loop starts the chip again.
- If a start after a pause finds no chip, the loop switches the ASIC power off and tries again after 30 s, then less
  often, up to every 5 minutes. A pause, purifier Off, a trip or a fan fault stops the retries, and they wait until
  the regulator is at 95 °C or below. A core voltage the regulator didn't accept is set again after 1 s, then every
  10 s at most. Until it's accepted, the frequency doesn't go up. Lowering the frequency always works. A start whose
  voltage isn't accepted ends the same way as one that finds no chip.
- If the regulator doesn't accept the power off at a stop, the loop tries again after 1 s, then less often, up to once
  a minute, for as long as mining is stopped (every 5 s during an overheat cool-down). The chip is in reset meanwhile.
- If the init at boot finds no chip, the firmware creates no mining tasks. The loop then keeps the ASIC power off until
  a restart, so a later pause and resume can't start a chip that has no work.
- `miningStartIssue` in `/api/system/info` says why there is no hashing after a failed start: the chip didn't answer or
  got no power (it's tried again), or the init at boot failed (restart the unit). It's an empty string otherwise, also
  while mining is paused.
- The limiter and the thermal step-down keep working when an old `overheat_mode` flag is left in NVS. The API reports
  the stored flag, also during the cool-down, a pause, or the wait for the next start.
- `main/bitair/bitair.c`: samples it every 0.5 s; `main/tasks/power_management_task.c` applies the caps and the pause.
- `test/bitair_host/test_bitair_power_ota.c`: estimator, sustained limit, hysteresis, hard trip and pause, latch,
  manual over-limit, start-up grace (once per 5 minutes, so quick stop/start cycles can't skip the checks), sensor
  failure fallback, preset table against 1.8 A, the input limiter
  together with the thermal step-down (lowest cap wins, the thermal cap steps from the limited frequency), a 1.9 V
  setting that trips and latches, the setting range, and stale samples during a blocked loop.
- `main/bitair/bitair_logic.c` (`bitair_thermal_update`) and `test/bitair_host/test_bitair_logic.c`: thermal
  step-down, repeat every 60 s, 400 MHz floor, recovery with hysteresis, no oscillation on a simulated chip,
  manual settings, the lowered chip limit, pause, disable, and the voltage curve.
- `test/bitair_host/pm_harness/`: compiles the real `power_management_task.c`, `asic_init.c` and the frequency
  transition against a modelled chip, plant and FreeRTOS clock. It covers overheat recovery, preset changes while
  Off, Off and On before Wi-Fi is up at boot, big frequency changes, preset switches while mining, and the hard trip.
- `test/bitair_host/fuzz_logic.c` and `fuzz_endpoints.c`: randomized checks of the purifier input parser, the
  limiter, the thermal step-down, the early-boot guard, the slot policy and the Heatbit endpoint edit window.
  `FUZZ_SCALE=100` runs them in full (CI runs 10 %).

## On-device validation

`tools/validate_power_presets.sh <device-ip>` steps through every preset (about 3 minutes each), logs hashrate, core
power, the input estimate, chip and VR temperatures, limiter state, and step-downs to a CSV, and returns to Stock if
the input estimate passes 2.0 A or the chip 67 °C. Run it with a USB-C power meter between the adapter and the unit
to measure the real input current next to the estimate.
