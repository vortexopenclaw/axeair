#!/bin/sh
# Host unit tests for the Heatbit app link protocol logic (no ESP-IDF needed).
#   CJSON_DIR   directory with cJSON.c/cJSON.h (default: managed_components)
#   OPENSSL_DIR OpenSSL prefix (default: brew openssl@3)
#   PYTHON      Python with the 'cryptography' package (default: python3)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SRC="$ROOT/main/heatbit_cloud"
CJSON_DIR=${CJSON_DIR:-"$ROOT/managed_components/espressif__cjson/cJSON"}
OPENSSL_DIR=${OPENSSL_DIR:-$(brew --prefix openssl@3 2>/dev/null || echo /usr)}
PYTHON=${PYTHON:-python3}
OUT=${TMPDIR:-/tmp}/hb_protocol_test
TOKENS=${TMPDIR:-/tmp}/hb_protocol_tokens.txt

if [ ! -f "$CJSON_DIR/cJSON.c" ]; then
    echo "cJSON not found in $CJSON_DIR (run idf.py reconfigure once, or set CJSON_DIR)" >&2
    exit 2
fi

SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
# Third-party cJSON is built without -Werror (it uses sprintf).
cc -std=c11 -O1 $SAN -w -c "$CJSON_DIR/cJSON.c" -o "$OUT.cjson.o"
cc -std=c11 -Wall -Wextra -Werror -O1 $SAN \
   -I"$SRC" -I"$ROOT/main/bitair" -I"$CJSON_DIR" -I"$OPENSSL_DIR/include" \
   "$SRC/hb_protocol.c" "$ROOT/main/bitair/bitair_logic.c" "$HERE/hb_crypto_openssl.c" "$HERE/test_hb_protocol.c" "$OUT.cjson.o" \
   -L"$OPENSSL_DIR/lib" -lcrypto -lm -o "$OUT"
ASAN_OPTIONS=detect_leaks=${DETECT_LEAKS:-0} "$OUT" "$TOKENS"
"$PYTHON" -I "$HERE/verify_fernet.py" "$TOKENS"

# Static guards: the app link must never contain an OTA client, and privately
# configured endpoints (untracked sdkconfig.defaults.heatbit) must never appear
# in tracked files. Public builds set the endpoints at runtime.
fail=0
for pat in esp_https_ota esp_ota_begin esp_ota_write esp_ota_set_boot_partition ota_manager; do
    if grep -rn -- "$pat" "$SRC" >/dev/null 2>&1; then
        echo "static guard: '$pat' found in $SRC" >&2
        fail=1
    fi
done
# Every configured host/path value must be absent from tracked files.
if [ -f "$ROOT/sdkconfig.defaults.heatbit" ]; then
    vals=$(sed -nE 's/^CONFIG_HEATBIT_(API_HOST|MQTT_BROKER_HOST|API_WS_PATH)="([^"]{4,})"$/\2/p' "$ROOT/sdkconfig.defaults.heatbit")
    for v in $vals; do
        if git -C "$ROOT" grep --untracked -nF -- "$v" -- . ':!sdkconfig.defaults.heatbit' >/dev/null 2>&1; then
            echo "static guard: a configured endpoint value appears in a tracked file" >&2
            fail=1
        fi
        if grep -rnF -- "$v" "$SRC" >/dev/null 2>&1; then
            echo "static guard: a configured endpoint value appears in $SRC" >&2
            fail=1
        fi
    done
fi
if git -C "$ROOT" ls-files --error-unmatch sdkconfig.defaults.heatbit >/dev/null 2>&1; then
    echo "static guard: sdkconfig.defaults.heatbit is tracked by git" >&2
    fail=1
fi
if ! git -C "$ROOT" check-ignore -q sdkconfig.defaults.heatbit; then
    echo "static guard: sdkconfig.defaults.heatbit is not gitignored" >&2
    fail=1
fi
[ $fail -eq 0 ] && echo "static guards: ok"
exit $fail
