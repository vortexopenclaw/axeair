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
# Same JSON depth limit as the firmware build (cJSON's own default is 1000).
NEST=$(sed -n 's/^CONFIG_CJSON_NESTING_LIMIT=//p' "$ROOT/sdkconfig.defaults")
# Third-party cJSON is built without -Werror (it uses sprintf).
cc -std=c11 -O1 $SAN -w -DCJSON_NESTING_LIMIT="${NEST:-1000}" -c "$CJSON_DIR/cJSON.c" -o "$OUT.cjson.o"
cc -std=c11 -Wall -Wextra -Werror -O1 $SAN \
   -I"$SRC" -I"$ROOT/main/bitair" -I"$CJSON_DIR" -I"$OPENSSL_DIR/include" \
   "$SRC/hb_protocol.c" "$ROOT/main/bitair/bitair_logic.c" "$HERE/hb_crypto_openssl.c" "$HERE/test_hb_protocol.c" "$OUT.cjson.o" \
   -L"$OPENSSL_DIR/lib" -lcrypto -lm -o "$OUT"
ASAN_OPTIONS=detect_leaks=${DETECT_LEAKS:-0} "$OUT" "$TOKENS"
"$PYTHON" -I "$HERE/verify_fernet.py" "$TOKENS"

# Who may pause and resume mining, and the app's pool switch.
CJSON_DIR="$CJSON_DIR" OPENSSL_DIR="$OPENSSL_DIR" sh "$HERE/pause_harness.sh"

# Finding the endpoints in a stock image (hb_stock_scan.c), then the same
# images through tools/extract_heatbit_endpoints.py: both must agree.
cc -std=c11 -Wall -Wextra -Werror -O1 $SAN \
   -I"$SRC" -I"$ROOT/main/bitair" -I"$CJSON_DIR" -I"$OPENSSL_DIR/include" \
   "$SRC/hb_protocol.c" "$SRC/hb_stock_scan.c" "$ROOT/main/bitair/bitair_logic.c" "$HERE/hb_crypto_openssl.c" \
   "$HERE/test_hb_stock_scan.c" "$OUT.cjson.o" -L"$OPENSSL_DIR/lib" -lcrypto -lm -o "$OUT.scan"
FIX=$(mktemp -d "${TMPDIR:-/tmp}/hb_scan.XXXXXX")
ASAN_OPTIONS=detect_leaks=${DETECT_LEAKS:-0} "$OUT.scan" --fixtures "$FIX"
for f in "$FIX"/xcheck_*.bin; do
    ASAN_OPTIONS=detect_leaks=0 "$OUT.scan" --scan "$f" > "$f.c.json"
    "$PYTHON" -I "$ROOT/tools/extract_heatbit_endpoints.py" "$f" -o "$f.py.json" >/dev/null 2>&1
    if ! "$PYTHON" -I -c 'import json, sys; sys.exit(json.load(open(sys.argv[1])) != json.load(open(sys.argv[2])))' \
            "$f.c.json" "$f.py.json"; then
        echo "cross-check: hb_stock_scan.c and extract_heatbit_endpoints.py disagree on $(basename "$f")" >&2
        exit 1
    fi
done
rm -rf "$FIX"
echo "cross-check with extract_heatbit_endpoints.py: ok"

# Static guards: the app link must never contain an OTA client, and endpoint
# values from a local sdkconfig.defaults.heatbit (left over from the old
# private builds, untracked) must never appear in tracked files. The firmware
# finds the endpoints in the stock image on the unit at runtime.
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
