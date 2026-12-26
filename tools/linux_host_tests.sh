#!/bin/sh
# Run the CI host tests in Ubuntu (gcc + glibc), the same toolchain as the
# GitHub "Host tests" step. macOS clang accepts code that gcc/glibc rejects
# (strdup without _DEFAULT_SOURCE, -Wformat-truncation), so run this before
# pushing changes to C sources or host tests. Needs Docker.
#   IMAGE  container image (default ubuntu:24.04, matching ubuntu-latest)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${IMAGE:-ubuntu:24.04}
CJSON="$ROOT/managed_components/espressif__cjson/cJSON"
if [ ! -f "$CJSON/cJSON.c" ]; then
    echo "cJSON not found in $CJSON (run idf.py reconfigure once)" >&2
    exit 1
fi
# Mount the checkout and its git directory at their real paths so worktree
# .git files resolve for the gitignore guards.
GITDIR=$(cd "$ROOT" && cd "$(git rev-parse --git-common-dir)" && pwd)
exec docker run --rm -v "$ROOT:$ROOT:ro" -v "$GITDIR:$GITDIR:ro" -w "$ROOT" \
    -e DEBIAN_FRONTEND=noninteractive "$IMAGE" sh -euc '
apt-get update -qq >/dev/null
apt-get install -y -qq gcc libc6-dev libssl-dev python3 python3-cryptography git curl >/dev/null
git config --global --add safe.directory "*"
export TMPDIR=$(mktemp -d)
sh test/bitair_host/run.sh
sh test/heatbit_host/run.sh
python3 -I tools/test_extract_heatbit_endpoints.py
echo "linux_host_tests: OK"
'
