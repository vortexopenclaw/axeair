#!/bin/sh
# Host unit tests for the Bitair purifier logic, the fuse-safe power limiter,
# the update policy and the chip lock check (no ESP-IDF required). Then the
# power management loop and regulator harnesses, the fuzzers, the update and settings harnesses,
# and the release-notes and docs checks.
#   STRICT=0    report harness violations without failing
#   FUZZ_SCALE  fuzz iteration counts in percent (default 10, 100 = full run)
#   CJSON_DIR   directory with cJSON.c/cJSON.h (default: managed_components)
#   OPENSSL_DIR OpenSSL prefix (default: brew openssl@3)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${TMPDIR:-/tmp}/bitair_logic_test
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
CFLAGS="-std=c11 -Wall -Wextra -Werror -O1 $SAN"
cc $CFLAGS -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_logic.c" "$HERE/test_bitair_logic.c" -lm -o "$OUT"
"$OUT"
cc $CFLAGS -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_logic.c" "$ROOT/main/bitair/bitair_power.c" \
   -DVERSION_VECTORS="\"$ROOT/main/http_server/axe-os/src/app/bitair/version-looks-ours.vectors.json\"" \
   "$ROOT/main/bitair/bitair_ota_logic.c" "$HERE/test_bitair_power_ota.c" -lm -o "${OUT}_power_ota"
"${OUT}_power_ota"
cc $CFLAGS -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_lock_logic.c" "$HERE/test_bitair_lock.c" -o "${OUT}_lock"
"${OUT}_lock"

# Closed-loop harness around the real power management task, asic_init.c and
# the frequency transition (FreeRTOS, chip and plant are modelled). Firmware
# files are compiled as they are: warnings allowed, no -Werror.
echo
echo "== pm_harness: power_management_task.c + asic_init.c + frequency_transition_bmXX.c"
cc -std=gnu11 -O1 $SAN -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable \
   -I"$HERE/pm_harness/stubs" -I"$ROOT/main/bitair" -I"$ROOT/main/power" -I"$ROOT/components/asic/include" \
   "$ROOT/main/tasks/power_management_task.c" "$ROOT/main/power/asic_init.c" \
   "$ROOT/components/asic/frequency_transition_bmXX.c" \
   "$ROOT/main/bitair/bitair_logic.c" "$ROOT/main/bitair/bitair_power.c" \
   "$HERE/pm_harness/harness.c" -lm -o "${OUT}_pm_harness"
STRICT=${STRICT:-1} "${OUT}_pm_harness"
# app_main's cold-boot block is a transcription in that harness. The real one
# must set no_mining_tasks before the loop may start the chip.
awk '/no_mining_tasks = chips == 0/ { set = NR } /bitair_boot_init_end\(\);/ { end = NR } END { exit !(set && set < end) }' \
    "$ROOT/main/main.c" || { echo "FAIL main.c: no_mining_tasks is not set before bitair_boot_init_end()" >&2; exit 1; }
# And a stop by the loop before the block (an overheat) must defer the init.
awk '/bool bitair_held =/ { on = 1 } on && /bitair_boot_init_stopped\(\)/ { ok = 1 } on && /;$/ { exit } END { exit !ok }' \
    "$ROOT/main/main.c" || { echo "FAIL main.c: bitair_held ignores a stop by the power management loop" >&2; exit 1; }
# The API always has miningStartIssue, on every board: not inside an if (4 spaces).
awk '/^static void system_api_add_telemetry\(/ { on = 1 } on && /^    cJSON_AddStringToObject\(root, "miningStartIssue"/ { ok = 1 } on && /^}/ { exit } END { exit !ok }' \
    "$ROOT/main/http_server/system_api_json.c" || { echo "FAIL system_api_json.c: miningStartIssue is missing or conditional" >&2; exit 1; }

# The real regulator driver (main/power/TPS546.c) against a fake TPS546 whose
# VOUT_MODE register can stop answering. (No shift check: upstream's SLINEAR11
# conversion shifts a negative exponent, which gcc and clang define.)
echo
echo "== tps_harness: TPS546.c with failing VOUT_MODE reads"
cc -std=gnu11 -O1 $SAN -fno-sanitize=shift -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function \
   -I"$HERE/tps_harness/stubs" -I"$ROOT/main/power" -I"$ROOT/main" \
   "$HERE/tps_harness/harness.c" -lm -o "${OUT}_tps_harness"
"${OUT}_tps_harness"

echo
echo "== emc_harness: EMC2101.c, quiet fan start and fan setting check"
cc -std=gnu11 -O1 $SAN -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function \
   -I"$HERE/tps_harness/stubs" -I"$ROOT/main/thermal" -I"$ROOT/main" \
   "$HERE/emc_harness/harness.c" -lm -o "${OUT}_emc_harness"
"${OUT}_emc_harness"
grep -q 'return EMC2101_set_fan_reg_checked(reg);' "$ROOT/main/thermal/thermal.c" || { echo "Thermal_set_fan_reg must check the fan setting"; exit 1; }

export FUZZ_SCALE=${FUZZ_SCALE:-10}
echo
echo "== fuzz_logic (FUZZ_SCALE=$FUZZ_SCALE %)"
cc $CFLAGS -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_logic.c" "$ROOT/main/bitair/bitair_power.c" \
   "$ROOT/main/bitair/bitair_ota_logic.c" "$HERE/fuzz_logic.c" -lm -o "${OUT}_fuzz_logic"
"${OUT}_fuzz_logic"

echo
echo "== fuzz_endpoints (FUZZ_SCALE=$FUZZ_SCALE %)"
CJSON_DIR=${CJSON_DIR:-"$ROOT/managed_components/espressif__cjson/cJSON"}
OPENSSL_DIR=${OPENSSL_DIR:-$(brew --prefix openssl@3 2>/dev/null || echo /usr)}
if [ ! -f "$CJSON_DIR/cJSON.c" ]; then
    echo "cJSON not found in $CJSON_DIR (run idf.py reconfigure once, or set CJSON_DIR)" >&2
    exit 2
fi
cc -std=c11 -O1 $SAN -w -c "$CJSON_DIR/cJSON.c" -o "${OUT}_cjson.o"
cc $CFLAGS -I"$ROOT/main/heatbit_cloud" -I"$ROOT/main/bitair" -I"$CJSON_DIR" -I"$OPENSSL_DIR/include" \
   "$ROOT/main/heatbit_cloud/hb_protocol.c" "$ROOT/main/bitair/bitair_logic.c" \
   "$ROOT/test/heatbit_host/hb_crypto_openssl.c" "$HERE/fuzz_endpoints.c" "${OUT}_cjson.o" \
   -L"$OPENSSL_DIR/lib" -lcrypto -lm -o "${OUT}_fuzz_endpoints"
ASAN_OPTIONS=detect_leaks=0 "${OUT}_fuzz_endpoints"

# The real update handler and image writer (main/bitair/bitair_ota.c) against a
# fake flash, otadata, NVS and HTTP request: counts every call that changes
# what boots next (store-only must never make one).
echo
echo "== ota_harness: bitair_ota.c upload modes"
cc -std=c11 -O1 $SAN -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
   -I"$HERE/ota_harness/stubs" -I"$ROOT/main/bitair" -I"$CJSON_DIR" \
   "$HERE/ota_harness/harness.c" "$ROOT/main/bitair/bitair_ota_logic.c" "${OUT}_cjson.o" -o "${OUT}_ota_harness"
ASAN_OPTIONS=detect_leaks=0 "${OUT}_ota_harness"
# Findings N-1: inlined into bitair_ota_upload, the 1 KB buffer of drain_body
# sat on the web server stack during every upload. At the firmware's -O2 it
# must stay a function of its own.
cc -std=c11 -O2 -w -I"$HERE/ota_harness/stubs" -I"$ROOT/main/bitair" -I"$CJSON_DIR" \
   -c "$HERE/ota_harness/harness.c" -o "${OUT}_ota_o2.o"
if ! nm "${OUT}_ota_o2.o" | grep -q ' [tT] _*drain_body'; then
    echo "FAIL drain_body is inlined: its 1 KB buffer stays on the web server stack during uploads" >&2
    exit 1
fi
echo "drain_body is not inlined"

# The real settings cache (main/nvs_config.c) against a fake NVS store and
# save queue: a write of a missing key's default value must store the key.
# patch_functions.inc holds the settings PATCH, the pool delete and the preset poll, cut out of
# their files unchanged (neither file compiles on the host as a whole).
echo
echo "== nvs_harness: nvs_config.c settings cache"
cut_fn() {   # cut_fn <file> <function>: its definition, up to the closing brace
    awk -v fn="$2" '!on && $0 ~ "^[a-z].*[ *]" fn "\\(" && !/;$/ { on = 1 } on { print } on && /^}/ { exit }' "$1"
}
mkdir -p "${OUT}_inc"
{
    for f in str_in bitair_validate_patch preset_store bitair_patch_preset preset_apply presets_poll bitair_overheat_recovery; do
        cut_fn "$ROOT/main/bitair/bitair.c" "$f"
    done
    for f in add_string_field_default add_number_field_default add_bool_field_default update_pool_nvs load_saved_pools \
             check_settings_and_update DELETE_system_pool; do
        cut_fn "$ROOT/main/http_server/http_server.c" "$f"
    done
} > "${OUT}_inc/patch_functions.inc"
cc -std=c11 -O1 $SAN -Wall -Wextra -Werror \
   -D_DEFAULT_SOURCE -I"$HERE/nvs_harness/stubs" -I"$ROOT/main" -I"$ROOT/main/bitair" -I"$CJSON_DIR" \
   -I"${OUT}_inc" "$HERE/nvs_harness/harness.c" "$ROOT/main/bitair/bitair_logic.c" \
   "$ROOT/main/bitair/bitair_power.c" "$ROOT/main/bitair/bitair_ota_logic.c" "${OUT}_cjson.o" -lm -o "${OUT}_nvs_harness"
ASAN_OPTIONS=detect_leaks=0 "${OUT}_nvs_harness"

# The mock API used for UI work reports the right model for both board modes.
echo
echo "== mock_api: tools/mock_api/bitair_mock_api.py"
PYTHON=${PYTHON:-python3}
"$PYTHON" -I -B "$ROOT/tools/mock_api/test_bitair_mock_api.py"

# Release notes from build.yml and docs statements that no unit test reaches.
echo
echo "== check_docs: release notes, trial timing, install guide, preset migration"
sh "$HERE/check_docs.sh"

# The repository tools and workflows (temporary repositories, loopback mock).
echo
echo "== test_tooling: privacy check, pre-push, upstream sync, endpoint check, preset script"
bash "$ROOT/tools/test_tooling.sh"
