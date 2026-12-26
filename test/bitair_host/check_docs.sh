#!/bin/sh
# Checks for text that users and installed units read, where no unit test
# reaches it:
#  1. The release notes that build.yml writes. The Update page renders them
#     with a small Markdown parser: no tables, no heading that repeats the
#     release name, no Markdown links (older units show them as raw text),
#     install steps point to the README (MAINTAINING.md, Release notes).
#  2. The trial timing in the docs matches bitair_trial_tick: a 30 minute
#     deadline for the start of a healthy stretch, counted from each boot.
#  3. The browser install guide makes the NVS key a stop-or-continue decision
#     before anything is written.
#  4. The preset migration docs match bitair_preset_boot_resolve: once per
#     update, only the released old pairs (which take the new preset's name,
#     also from Custom), every other Custom setting stays Custom, and the
#     marker is stored once the update is permanent.
#  5. Quiet is gone: three presets (Stock, Performance, Max), the removed id
#     is refused, the second migration moves Quiet to Stock, and overheat
#     recovery and the trip cap name the internal recovery point.
#  6. The settings PATCH signals a picked preset.
#  7. No page tells users to write a factory image at 0x0, or to run an idf.py
#     flash target (bootloader, partition table and factory slot).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
fail=0
checks=0
check() {   # check <description> <command...>
    what=$1
    shift
    checks=$((checks + 1))
    if ! "$@"; then
        echo "FAIL $what" >&2
        fail=$((fail + 1))
    fi
}
has() { grep -qF -- "$2" "$1"; }
lacks() { ! grep -qF -- "$2" "$1"; }
before() {   # before <file> <first> <second>: first appears on an earlier line than second
    a=$(grep -nF -- "$2" "$1" | head -1 | cut -d: -f1)
    b=$(grep -nF -- "$3" "$1" | head -1 | cut -d: -f1)
    [ -n "$a" ] && [ -n "$b" ] && [ "$a" -lt "$b" ]
}

# 1. Render the release-notes block of build.yml with sample values.
TMP=$(mktemp -d "${TMPDIR:-/tmp}/check_docs.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
awk '/^ *\{$/ { inblk = 1; next } /^ *\} > notes\.md/ { inblk = 0 } inblk && /^ *echo/ { sub(/^ */, ""); print }' \
    "$ROOT/.github/workflows/build.yml" > "$TMP/notes.sh"
check "build.yml has a release-notes block" test -s "$TMP/notes.sh"
TAG=v0.0.0-air.0 base=v0.0.0 GITHUB_REPOSITORY=owner/repo sh "$TMP/notes.sh" > "$TMP/notes.md"
check "release notes: no table rows" lacks "$TMP/notes.md" "|"
check "release notes: no Markdown links" sh -c '! grep -qE "\]\(" "$1"' _ "$TMP/notes.md"
check "release notes: no headings (the page shows the release name)" sh -c '! grep -qE "^#" "$1"' _ "$TMP/notes.md"
check "release notes: title not repeated" lacks "$TMP/notes.md" "AxeAir v0.0.0-air.0"
check "release notes: no bold or code marks" sh -c '! grep -qE "\*\*|\`" "$1"' _ "$TMP/notes.md"
check "release notes: install steps point to the README" has "$TMP/notes.md" "https://github.com/owner/repo/blob/v0.0.0-air.0/readme.md#install"
check "release notes: otadata files described for USB installs and coming back" \
    has "$TMP/notes.md" "USB installs (esptool or the browser guide), and coming back to AxeAir after Return to Heatbit firmware"
check "release notes: current version stated" has "$TMP/notes.md" "Current version: v0.0.0-air.0."

# 2. Trial timing (bitair_ota_logic.c bitair_trial_tick).
for f in readme.md docs/updates.md docs/web-install.md \
         main/http_server/axe-os/src/app/components/update/update.component.html; do
    check "$f: no hard 30 minute cutoff after the update starts" lacks "$ROOT/$f" "30 minutes after it starts"
done
check "docs/updates.md: deadline counts from each boot" has "$ROOT/docs/updates.md" "The 30 minutes count from each boot"
check "docs/updates.md: a started stretch may finish" has "$ROOT/docs/updates.md" "may still finish, so a trial can commit up to about 40 minutes"

# 3. Browser install: the NVS key is a stop-or-continue decision before any write.
W="$ROOT/docs/web-install.md"
check "web-install.md: NVS key decision present" has "$W" "**Decide: stop or continue.**"
check "web-install.md: decision before the free-slot step" before "$W" "**Decide: stop or continue.**" "## Step 4: Find the free slot"
check "web-install.md: decision before the write step" before "$W" "**Decide: stop or continue.**" "## Step 5: Write AxeAir"
check "web-install.md: says nothing was written yet" has "$W" "has been written to the unit yet."
check "web-install.md: names the HMAC_UP key check" has "$W" "says \`HMAC_UP\`, stop"

# 4. Preset migration.
P="$ROOT/docs/overclock-presets.md"
check "overclock-presets.md: migration runs once" has "$P" "The old preset values move once, on the first boot after the update"
check "overclock-presets.md: names the NVS marker" has "$P" "oc_preset_mig"
check "overclock-presets.md: no per-boot migration" lacks "$P" "AxeAir checks them once at every boot"
check "overclock-presets.md: pre-release points are not migrated" lacks "$P" "become that preset with today's values"
# Findings FX-1: the two old pairs take the preset's name even from Custom,
# so no doc may say an unqualified "Custom stays Custom".
for d in "$P" "$ROOT/readme.md" "$ROOT/CHANGELOG.md"; do
    n=${d#"$ROOT/"}
    check "$n: old pairs take the new preset's name" has "$d" "take the new preset's name"
    check "$n: also when saved as Custom" has "$d" "saved as Custom"
    check "$n: every other Custom setting stays Custom" has "$d" "Every other Custom setting stays Custom"
    check "$n: no unqualified Custom stays Custom" lacks "$d" "Custom stays Custom"
done
# Findings FX-3: the marker waits for the update trial, rollbacks migrate again.
check "overclock-presets.md: marker once the update is permanent" has "$P" "once the update is permanent: when the update"
check "overclock-presets.md: rollback or downgrade migrates again" has "$P" "The next update then moves the two old pairs again."
# Findings L6-1: no Bitair path empties last_fw_fp, and the docs name the gap.
check "http_server.c: slot switch keeps last_fw_fp on a Bitair" \
    has "$ROOT/main/http_server/http_server.c" "if (GLOBAL_STATE->DEVICE_CONFIG.bitair) nvs_config_set_bool(NVS_CONFIG_USE_CUSTOM_WWW, false);"
check "overclock-presets.md: empty fingerprint after air.7 doesn't migrate again" has "$P" "so the step **doesn't** run again"
check "CHANGELOG.md: marker once the update is permanent" has "$ROOT/CHANGELOG.md" "once the update is permanent"
check "overclock-presets.md: manual beyond-spec pairs need the ack" has "$P" "unless the request also has \`\"ocBeyondSpecAck\":1\`. Saving"
check "readme.md: migration once, on the first boot" has "$ROOT/readme.md" "Once, on the first"
check "readme.md: manual beyond-spec pairs ask too" has "$ROOT/readme.md" "So does a manual setting beyond the spec"
check "CHANGELOG.md: no relabel of Custom" lacks "$ROOT/CHANGELOG.md" "Custom settings that equal a preset, or a value an older preset table used, become that preset."

# 5. Quiet removed (bitair_logic.c PRESETS, LEGACY_PRESET_POINTS, RETIRED_PRESET_IDS).
for d in "$P" "$ROOT/readme.md" "$ROOT/docs/power-safety.md"; do
    n=${d#"$ROOT/"}
    check "$n: no Quiet preset row" lacks "$d" "| Quiet |"
    check "$n: no Quiet preset as the trip cap" lacks "$d" "at the Quiet preset"
    check "$n: no recovery on Quiet" lacks "$d" "restarts at Quiet"
    check "$n: names the recovery point" has "$d" "recovery point (525 MHz / 1175 mV)"
done
check "overclock-presets.md: three presets" has "$P" "offers three presets"
check "overclock-presets.md: API lists no quiet" lacks "$P" "\`quiet\`, \`stock\`"
check "overclock-presets.md: quiet refused" has "$P" "\`{\"ocPreset\":\"quiet\"}\` is refused with 400"
check "overclock-presets.md: Quiet label moves to Stock" has "$P" "A unit saved on Quiet moves to Stock 600 / 1200 mV"
check "overclock-presets.md: custom 525/1175 stays" has "$P" "a Custom 525 / 1175 mV stays Custom"
check "overclock-presets.md: recovery is not a preset" has "$P" "not a preset you can pick"
check "readme.md: three presets" has "$ROOT/readme.md" "Three presets"
check "CHANGELOG.md: Quiet removed" has "$ROOT/CHANGELOG.md" "The Quiet preset is removed"
check "CHANGELOG.md: Quiet moves to Stock" has "$ROOT/CHANGELOG.md" "A unit saved on Quiet moves to Stock"
for f in main/http_server/axe-os/src/app/bitair/air.component.html \
         main/http_server/axe-os/src/app/bitair/bitair-summary.component.ts \
         main/http_server/axe-os/src/app/bitair/power-limits.component.ts; do
    check "$f: trip text names no Quiet preset" lacks "$ROOT/$f" "Quiet"
done

# 6. Selecting the active preset again applies it (test_preset_poll). The signal
# comes from the PATCH handler (nvs_harness runs it).
check "http_server.c: PATCH signals the picked preset" has "$ROOT/main/http_server/http_server.c" "bitair_patch_preset("

# 7. The inherited flashing page told users to write a Bitaxe factory image at 0x0.
F="$ROOT/flashing.md"
check "flashing.md: warns about 0x0" has "$F" "Don't write a merged or factory image at \`0x0\` on a Bitair"
check "flashing.md: points to the README install steps" has "$F" "(readme.md#install)"
check "flashing.md: points to the browser guide" has "$F" "(docs/web-install.md)"
check "ours.txt: an upstream sync keeps flashing.md" grep -qxF flashing.md "$ROOT/.github/bitair/ours.txt"
for f in "$ROOT"/*.md "$ROOT"/docs/*.md; do
    n=${f#"$ROOT/"}
    check "$n: no Bitaxe factory image steps" sh -c \
        '! grep -qiE "esp-miner-factory|\[factory images?\]\(|set the flash address to .?0x0|esptool-js" "$1"' _ "$f"
    check "$n: no idf.py flash command" sh -c '! grep -qE "^[[:space:]]*idf\.py [^#]*flash" "$1"' _ "$f"
done
A="$ROOT/AGENTS.md"
check "AGENTS.md: warns about the default flash targets" has "$A" "Never run \`idf.py flash\` or any other \`idf.py\` flash target on a Bitair"
check "AGENTS.md: warns about merged images" has "$A" "never write a merged or factory image to it"
check "AGENTS.md: points to the README install steps" has "$A" "(readme.md#install)"
check "ours.txt: an upstream sync keeps AGENTS.md" grep -qxF AGENTS.md "$ROOT/.github/bitair/ours.txt"

echo "check_docs: $checks checks, $fail failures"
[ "$fail" -eq 0 ]
