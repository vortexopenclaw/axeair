#!/bin/sh
# Host unit tests for the Bitair purifier logic (no ESP-IDF required).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${TMPDIR:-/tmp}/bitair_logic_test
cc -std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
   -I"$ROOT/main/bitair" "$ROOT/main/bitair/bitair_logic.c" "$HERE/test_bitair_logic.c" -lm -o "$OUT"
"$OUT"
