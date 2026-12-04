#!/bin/sh
# Host unit tests for the Bitair purifier logic, the fuse-safe power limiter,
# the update policy and the chip lock check (no ESP-IDF required).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${TMPDIR:-/tmp}/bitair_logic_test
CFLAGS="-std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined"
cc $CFLAGS -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_logic.c" "$HERE/test_bitair_logic.c" -lm -o "$OUT"
"$OUT"
cc $CFLAGS -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_logic.c" "$ROOT/main/bitair/bitair_power.c" \
   "$ROOT/main/bitair/bitair_ota_logic.c" "$HERE/test_bitair_power_ota.c" -lm -o "${OUT}_power_ota"
"${OUT}_power_ota"
cc $CFLAGS -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_lock_logic.c" "$HERE/test_bitair_lock.c" -o "${OUT}_lock"
"${OUT}_lock"
