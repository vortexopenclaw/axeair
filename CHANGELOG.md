# Changelog

AxeAir changes that are on main but not in a release yet. When a release is cut, its notes start from this list and
the section moves under the release's tag. Released versions and their notes are on the GitHub Releases page.

## Unreleased (planned v2.15.4-air.7)

### Presets without voltage errors

- Stock is now 600 MHz at 1200 mV. That's Heatbit's own speed with 50 mV more voltage. Heatbit's 1150 mV gave about
  13 % ASIC errors and 95 % of the expected hashrate on our unit, and a tester saw the same. 1200 mV gives about 1 %
  errors and the full hashrate.
- Quiet is now 525 MHz at 1175 mV (1150 mV gave 1.4 % errors, 1175 mV 0.6 %).
- Performance (650 MHz, 1200 mV) and Max (675 MHz, 1225 mV) keep their values.
- Every preset now runs with the fan on Light. Performance no longer forces Medium and Max no longer forces Turbo.
  10-minute runs on Light settled 15 °C or more under the chip limit.
- 700 MHz at 1250 mV stays out: it read 1.89 A on Light, over the 1.8 A every preset has to stay under.
- The expected power and input current shown for Quiet and Stock follow the new voltages (1.31 A and 1.54 A, both
  estimates with a 10 % margin).

### Stock is the default, and existing units get the fix

- A new install starts on Stock. Heatbit's factory 600 MHz at 1150 mV becomes Stock at 1200 mV on the first boot.
- A unit saved on a preset gets that preset's new values at boot instead of being switched to Custom.
- Custom settings that equal a preset, or a value an older preset table used, become that preset.
- Any other custom frequency and voltage stay exactly as they are.

### Other changes

- The power limiter's trip cap is now Quiet at 1175 mV, its sensor fallback Stock at 1200 mV, and the thermal
  step-down voltage curve starts at 1175 mV, all matching the new presets. Overheat recovery restarts on Quiet at
  1175 mV.
- The manual Frequency and Core Voltage dropdowns on a Bitair now default to 600 MHz and 1200 mV, list the preset
  points (525, 600, 650, 675 MHz and 1175, 1200, 1225 mV), stop at Max (675 MHz), and no longer offer 1000, 1060 or
  1100 mV. The API still accepts 400 to 800 MHz and 1000 to 1400 mV. Other boards are unchanged.
- Purifier fan: the firmware writes the fan controller only when the fan setting changes, plus a refresh once a
  minute (it was every 5 seconds). A single failed write no longer stops mining until a reboot. It retries, flags a
  fault only after 10 failures in a row, and clears the fault once a write works again.
- Docs: readme.md, docs/overclock-presets.md (new error-rate table on fan Light), docs/power-safety.md and
  docs/patch-layout.md describe the new values.
