#!/bin/sh
# Mining pause ownership and the app's pool switch: extracts the real functions
# from the firmware sources and runs them with stubs (pause_harness.c).
#   FW_ROOT      firmware tree to test (default: this one)
#   CJSON_DIR, OPENSSL_DIR, TMPDIR as in run.sh
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
FW_ROOT=${FW_ROOT:-$ROOT}
CJSON_DIR=${CJSON_DIR:-"$ROOT/managed_components/espressif__cjson/cJSON"}
OPENSSL_DIR=${OPENSSL_DIR:-$(brew --prefix openssl@3 2>/dev/null || echo /usr)}
GEN=$(mktemp -d "${TMPDIR:-/tmp}/hb_pause.XXXXXX")
trap 'rm -rf "$GEN"' EXIT

# fn <file> <start of the definition>: prints that function
fn() { awk -v p="$2" 'index($0,p)==1 && $0 !~ /;$/ {on=1} on {print} on && /^}/ {exit}' "$FW_ROOT/main/$1"; }

{
    grep '^static pthread_mutex_t pool_lock' "$FW_ROOT/main/system.c" || true
    for f in 'static void parse_pool_config_json(' 'void SYSTEM_free_pool(' 'void SYSTEM_copy_pool(' \
             'void SYSTEM_load_pool_from_nvs('; do
        fn system.c "$f"
    done
} > "$GEN/pause_ext_system.inc"
for f in POST_mining_pause POST_mining_resume; do
    fn http_server/http_server.c "static esp_err_t $f("
done > "$GEN/pause_ext_http.inc"
for f in 'static void app_fan_mode(' 'static bool app_power_pin(' 'static bool cloud_wants_pause(' 'static void apply_power_state(' 'static void sync_local_power(' \
         'bool heatbit_cloud_holds_pause(' 'static void release_pause(' 'static void handle_backend_message(' 'static bool json_str_eq(' \
         'static bool json_num_eq(' 'static bool pool_saved(' \
         'static bool primary_unused(' 'static bool pool_load_unused(' 'static void apply_app_pool(' \
         'static void pool_finish(' 'static void pool_try_finish(' 'static void heatbit_cloud_task('; do
    fn heatbit_cloud/heatbit_cloud.c "$f"
done > "$GEN/pause_ext_cloud.inc"
fn tasks/protocol_coordinator.c 'static bool probe_pool(' > "$GEN/pause_ext_coord.inc"
fn bitair/bitair.c 'static void purifier_off_poll(' > "$GEN/pause_ext_bitair.inc"

SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
cc -std=c11 -O1 $SAN -w -c "$CJSON_DIR/cJSON.c" -o "$GEN/cjson.o"
cc -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-variable -O1 $SAN \
   -I"$GEN" -I"$FW_ROOT/main/heatbit_cloud" -I"$FW_ROOT/main/bitair" -I"$CJSON_DIR" -I"$OPENSSL_DIR/include" \
   "$HERE/pause_harness.c" "$FW_ROOT/main/heatbit_cloud/hb_protocol.c" "$FW_ROOT/main/bitair/bitair_logic.c" \
   "$HERE/hb_crypto_openssl.c" "$GEN/cjson.o" -L"$OPENSSL_DIR/lib" -lcrypto -lm -o "$GEN/harness"
ASAN_OPTIONS=detect_leaks=0 "$GEN/harness"
