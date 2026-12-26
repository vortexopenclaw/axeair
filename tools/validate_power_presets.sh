#!/bin/bash
# On-device validation of the Bitair performance presets and the input power
# limiter (docs/power-safety.md). Steps through every preset for STEP_SECONDS
# (default 180) and logs, every INTERVAL seconds, hashrate, core power, the
# input power/current estimate, chip and VR temperatures, the limiter state,
# and step-downs to a CSV.
#
# Safety: if the input current estimate goes above ABORT_AMPS (default 2.0 A)
# or the chip above ABORT_CHIP_C (default 67 C), it switches to the Stock
# preset at once and stops. On a normal finish it restores the preset (or the
# manual frequency/voltage) that was set before. It does the same when it fails
# or is interrupted. Each of these writes is tried RESTORE_TRIES times (default
# 5), and if none gets through it says so and shows what the unit reports.
#
# The Max preset is beyond Heatbit's chip spec: it is only run with
# INCLUDE_MAX=1 (default) and sends the beyond-spec acknowledgement.
# Measure the real input current with a USB-C power meter alongside.
#
# Usage: tools/validate_power_presets.sh <device-ip> [out.csv]
# Needs bash, curl, and python3 (JSON parsing, standard library only).
set -euo pipefail

IP="${1:?usage: validate_power_presets.sh <device-ip> [out.csv]}"
OUT="${2:-power-presets-$(date +%Y%m%d-%H%M%S).csv}"
STEP_SECONDS="${STEP_SECONDS:-180}"
INTERVAL="${INTERVAL:-5}"
ABORT_AMPS="${ABORT_AMPS:-2.0}"
ABORT_CHIP_C="${ABORT_CHIP_C:-67}"
INCLUDE_MAX="${INCLUDE_MAX:-1}"
RESTORE_TRIES="${RESTORE_TRIES:-5}"
PRESETS="${PRESETS:-stock performance max}"
API="http://$IP/api"

info() { curl -fsS --max-time 10 "$API/system/info"; }
patch() { curl -fsS --max-time 10 -X PATCH -H 'Content-Type: application/json' -d "$1" "$API/system" >/dev/null; }

# Prints the requested fields of an info JSON (stdin) as CSV, in order.
fields() {
    python3 -I -c '
import json, sys
keys = sys.argv[1:]
d = json.load(sys.stdin)
def v(k):
    x = d.get(k, "")
    if isinstance(x, float):
        return "%.3f" % x
    return str(x).replace(",", ";")
print(",".join(v(k) for k in keys))
' "$@"
}

COLS=(ocPresetActive frequency coreVoltage frequencyEffective coreVoltageEffective hashRate expectedHashrate
      errorPercentage power corePowerMeasured inputPowerEstimate inputCurrentEstimate inputCurrentEstimateRaw
      inputEstimateVbus inputEstimateVbusAssumed inputCurrentLimit temp vrTemp fanPercent powerLimiterState
      powerLimiterFreqCap powerLimiterStepDowns powerLimiterTrips powerLimiterLastEvent powerLimiterLastReason
      ocStepDownReason miningPaused)

patch_retry() {
    local n=1
    until patch "$1"; do
        [ "$n" -ge "$RESTORE_TRIES" ] && return 1
        n=$((n + 1))
        sleep 2
    done
}

warn_state() {
    echo "!! $1 after $RESTORE_TRIES tries. CHECK THE UNIT NOW, it may still run a test preset." >&2
    echo "!! unit reports: $(info 2>/dev/null | fields ocPresetActive frequency coreVoltage 2>/dev/null || echo 'no answer')" >&2
}

restore() {
    local body
    case "$ORIG_PRESET" in
        stock|performance) body="{\"ocPreset\":\"$ORIG_PRESET\"}" ;;
        max) body='{"ocPreset":"max","ocBeyondSpecAck":1}' ;;
        # The unit ran this pair before the test: the ack covers a Custom pair
        # beyond spec, which the firmware refuses without it.
        *) body="{\"frequency\":$ORIG_FREQ,\"coreVoltage\":$ORIG_MV,\"ocBeyondSpecAck\":1}" ;;
    esac
    if patch_retry "$body"; then
        echo "restored: preset $ORIG_PRESET ($ORIG_FREQ MHz, $ORIG_MV mV)"
    else
        warn_state "could not restore preset $ORIG_PRESET ($ORIG_FREQ MHz, $ORIG_MV mV)"
        return 1
    fi
}

# What the unit still needs when the script ends early: restore, stock or nothing.
pending=""
on_exit() {
    local rc=$? todo="$pending"
    trap '' INT TERM HUP
    pending=""
    case "$todo" in
        restore) echo "!! stopped early, restoring the setting from before the test" >&2; restore || rc=1 ;;
        stock) patch_retry '{"ocPreset":"stock"}' || warn_state "could not switch to Stock"; rc=1 ;;
    esac
    exit "$rc"
}
trap on_exit EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

to_stock() {
    pending=stock
    echo "!! $1: switching to the Stock preset" >&2
    patch_retry '{"ocPreset":"stock"}' || warn_state "could not switch to Stock"
    pending=""
    echo "$(date -u +%FT%TZ),ABORT,$1" >> "$OUT"
}

first=$(info) || { echo "device not reachable at $IP" >&2; exit 1; }
board=$(echo "$first" | fields boardVersion)
if [ "$board" != "bitair" ]; then
    echo "not a Bitair (boardVersion=$board)" >&2
    exit 1
fi
if [ -z "$(echo "$first" | fields inputCurrentEstimate)" ]; then
    echo "this firmware has no input power estimate (inputCurrentEstimate missing): update first" >&2
    exit 1
fi
orig=$(echo "$first" | fields ocPreset frequency coreVoltage)
IFS=, read -r ORIG_PRESET ORIG_FREQ ORIG_MV <<< "$orig"
echo "device $IP, firmware $(echo "$first" | fields version), was: preset $ORIG_PRESET, $ORIG_FREQ MHz, $ORIG_MV mV"
echo "logging to $OUT (abort at > $ABORT_AMPS A input estimate or > $ABORT_CHIP_C C chip)"

{ printf 'time,step,elapsed_s'; printf ',%s' "${COLS[@]}"; echo; } > "$OUT"

aborted=0
for p in $PRESETS; do
    if [ "$p" = "max" ] && [ "$INCLUDE_MAX" != "1" ]; then
        continue
    fi
    echo "== $p for ${STEP_SECONDS}s"
    pending=restore
    if [ "$p" = "max" ]; then
        patch '{"ocPreset":"max","ocBeyondSpecAck":1}'
    else
        patch "{\"ocPreset\":\"$p\"}"
    fi
    start=$(date +%s)
    while :; do
        now=$(date +%s)
        el=$((now - start))
        [ "$el" -ge "$STEP_SECONDS" ] && break
        j=$(info) || { echo "  (no answer)"; sleep "$INTERVAL"; continue; }
        row=$(echo "$j" | fields "${COLS[@]}")
        echo "$(date -u +%FT%TZ),$p,$el,$row" >> "$OUT"
        IFS=, read -r amps chip state hr pw <<< "$(echo "$j" | fields inputCurrentEstimate temp powerLimiterState hashRate power)"
        printf '  %4ss  %6s GH/s  %6s W  input %5s A  chip %5s C  limiter %s\n' "$el" "$hr" "$pw" "$amps" "$chip" "$state"
        if python3 -I -c 'import sys; a=float(sys.argv[1] or -1); sys.exit(0 if a > float(sys.argv[2]) else 1)' "$amps" "$ABORT_AMPS"; then
            to_stock "input current estimate $amps A > $ABORT_AMPS A during $p"
            aborted=1
            break 2
        fi
        if python3 -I -c 'import sys; t=float(sys.argv[1] or -1); sys.exit(0 if 0 < t < 127 and t > float(sys.argv[2]) else 1)' "$chip" "$ABORT_CHIP_C"; then
            to_stock "chip $chip C > $ABORT_CHIP_C C during $p"
            aborted=1
            break 2
        fi
        sleep "$INTERVAL"
    done
done

rc=$aborted
if [ "$pending" = restore ]; then
    restore || rc=1
    pending=""
fi

# Per-preset summary from the CSV.
python3 -I - "$OUT" <<'PY'
import csv, sys
rows = [r for r in csv.DictReader(open(sys.argv[1])) if r.get("step") not in (None, "", "ABORT")]
def f(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return None
for step in dict.fromkeys(r["step"] for r in rows):
    rs = [r for r in rows if r["step"] == step and f(r["elapsed_s"]) is not None and f(r["elapsed_s"]) >= 60]
    if not rs:
        continue
    def avg(k):
        v = [f(r[k]) for r in rs if f(r[k]) is not None and f(r[k]) >= 0]
        return sum(v) / len(v) if v else float("nan")
    def mx(k):
        v = [f(r[k]) for r in rs if f(r[k]) is not None]
        return max(v) if v else float("nan")
    print(f"{step:12s} {avg('hashRate'):7.0f} GH/s  core {avg('corePowerMeasured'):5.1f} W  "
          f"input {avg('inputCurrentEstimate'):4.2f} A (max {mx('inputCurrentEstimateRaw'):4.2f})  "
          f"chip {avg('temp'):4.1f} C  VR {avg('vrTemp'):4.1f} C  step-downs {rs[-1]['powerLimiterStepDowns']}")
PY
exit "$rc"
