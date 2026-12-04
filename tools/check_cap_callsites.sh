#!/usr/bin/env bash
# Fails when the call sites of the functions that set the core voltage or the
# ASIC frequency differ from .github/bitair/cap-callsites.txt.
#
# The Bitair fuse limiter and thermal step-down cap the frequency and voltage
# in main/tasks/power_management_task.c (bitair_power_apply_caps). A new call
# from an upstream release (an autotune feature, a refactor) could bypass
# those caps without any test noticing, so the automatic upstream sync must
# stop for a person to review it. After the review, update the list:
#
#   tools/check_cap_callsites.sh --update
#
# Usage: tools/check_cap_callsites.sh [--update]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LIST="$ROOT/.github/bitair/cap-callsites.txt"
cd "$ROOT"

current() {
    # Calls only: skip headers and the definitions themselves.
    git grep -n -E '(VCORE_set_voltage|ASIC_set_frequency|do_frequency_transition) *\(' -- main components \
        | grep -v -E '^[^:]+\.h:' \
        | grep -v -E ':[0-9]+:(void|esp_err_t) +(VCORE_set_voltage|ASIC_set_frequency|do_frequency_transition) *\(' \
        | sed -E 's/^([^:]+):[0-9]+:.*(VCORE_set_voltage|ASIC_set_frequency|do_frequency_transition).*/\1 \2/' \
        | sort | uniq -c | awk '{print $2, $3, $1}'
}

if [ "${1:-}" = "--update" ]; then
    {
        echo "# Reviewed call sites: <file> <function> <count>. See tools/check_cap_callsites.sh."
        current
    } > "$LIST"
    echo "updated $LIST"
    exit 0
fi

want=$(grep -v '^#' "$LIST" | sed '/^$/d' | sort)
have=$(current | sort)
if [ "$want" != "$have" ]; then
    echo "Core voltage or ASIC frequency call sites changed. Check that every new call goes" >&2
    echo "through the Bitair caps (bitair_power_apply_caps), then run tools/check_cap_callsites.sh --update." >&2
    diff <(echo "$want") <(echo "$have") >&2 || true
    exit 1
fi
echo "cap call sites unchanged ($(echo "$have" | wc -l | tr -d ' ') entries)"
