#!/usr/bin/env bash
# Tests for the repository tools and workflows. Works in temporary repositories
# and against a loopback mock, never a device or a remote.
# Usage: tools/test_tooling.sh [<tree with the scripts to test>]
set -u
S=${1:-$(cd "$(dirname "$0")/.." && pwd)}
MOCK=$(cd "$(dirname "$0")" && pwd)/mock_api/bitair_mock_api.py
T=$(mktemp -d "${TMPDIR:-/tmp}/test_tooling.XXXXXX")
M=""
trap '[ -z "$M" ] || kill "$M" 2>/dev/null; rm -rf "$T"' EXIT
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@t.invalid
export GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@t.invalid PRIVACY_PATTERNS_FILE="$T/none"
checks=0
fail=0
ok() {   # ok <description> <expected> <actual>
    checks=$((checks + 1))
    if [ "$2" != "$3" ]; then
        echo "FAIL $1: expected '$2', got '$3'" >&2
        fail=$((fail + 1))
    fi
}
repo() {   # a fresh repository with the scripts, tagged v1 as the upstream base
    rm -rf "$T/r"
    mkdir -p "$T/r/tools"
    cd "$T/r" || exit 2
    git init -q
    git checkout -q -b main
    echo base > a.c
    echo v1 > UPSTREAM_VERSION
    cp "$S"/tools/{privacy_check.sh,pre-push,sync_upstream.sh,privacy_allowlist.txt,privacy_public_ids.txt} tools/
    cp "$S/.gitignore" .
    commit base
    git tag v1
}
commit() { git add -A && git commit -qm "$1"; }
rc() { "$@" >"$T/out" 2>&1; echo $?; }
ADDR="ip 192.168.77"".23"

# Privacy check: single commits, file names git quotes, lines like a file header.
repo; echo "$ADDR" > n.txt; commit add
ok "privacy: address in the tree" 1 "$(rc bash tools/privacy_check.sh)"
ok "privacy: reported once" 1 "$(grep -c ipv4 "$T/out")"
echo gone > n.txt; commit clean
ok "privacy: address removed by a later commit" 1 "$(rc bash tools/privacy_check.sh)"
repo; echo "$ADDR" > 'notiz-ä.txt'; commit add
ok "privacy: non-ASCII file name" 1 "$(rc bash tools/privacy_check.sh)"
repo; printf '++ x\n%s\n' "$ADDR" > n.txt; commit add
ok "privacy: after an added line that starts with ++" 1 "$(rc bash tools/privacy_check.sh)"
repo; printf 'xxxxxx %s' "$ADDR" > p.png; commit add; git rm -q p.png; commit clean
ok "privacy: text in a removed image" 1 "$(rc bash tools/privacy_check.sh)"
repo; echo fine > n.txt; commit add
ok "privacy: clean patch set" 0 "$(rc bash tools/privacy_check.sh)"

# pre-push: scans what is pushed, runs the host tests for new and unknown refs.
URL=https://github.com/vortexopenclaw/axeair.git
Z=0000000000000000000000000000000000000000
push() { echo "refs/heads/x $1 refs/heads/x $2" | PATH="$T/bin:$PATH" sh tools/pre-push axeair "$URL" >"$T/out" 2>&1; echo $?; }
ran() { grep -c 'LINUX TESTS RAN' "$T/out"; }
mkdir "$T/bin"; printf '#!/bin/sh\nexit 0\n' > "$T/bin/docker"; chmod +x "$T/bin/docker"
repo; git checkout -q -b other; echo "$ADDR" > n.txt; commit add; git checkout -q main; echo ok > ok.txt; commit ok
ok "pre-push: finding on a branch that isn't checked out" 1 "$(push "$(git rev-parse other)" "$(git rev-parse v1)")"
ok "pre-push: clean branch" 0 "$(push "$(git rev-parse main)" "$(git rev-parse v1)")"
ok "pre-push: no host tests without C changes" 0 "$(ran)"
ok "pre-push: deleting a ref" 0 "$(push "$Z" "$(git rev-parse v1)")"
repo; echo 'echo LINUX TESTS RAN' > tools/linux_host_tests.sh; echo changed > a.c; commit c
for r in "$(git rev-parse v1)" "$Z" 1234567890123456789012345678901234567890; do
    push "$(git rev-parse main)" "$r" >/dev/null
    ok "pre-push: host tests run, remote at $r" 1 "$(ran)"
done
# The host tests run on the pushed commit, in a worktree that is gone afterwards.
repo; mkdir -p managed_components/espressif__cjson; echo c > managed_components/espressif__cjson/c.c
cat > tools/linux_host_tests.sh <<'P'
[ -f managed_components/espressif__cjson/c.c ] || { echo NO COMPONENTS; exit 1; }
[ "$(git rev-parse --show-toplevel)" = "$(pwd -P)" ] || { echo WRONG TREE; exit 1; }
! grep -q STOP a.c || { kill -TERM $PPID; exit 0; }
! grep -q BROKEN a.c || { echo HOST TESTS FAIL; exit 1; }
echo LINUX TESTS RAN
P
commit tests
for b in BROKEN STOP; do git checkout -q -b $b main; echo $b > a.c; commit $b; done
git checkout -q main; echo wip > a.c; echo new > wip.txt
state() { git symbolic-ref HEAD; git rev-parse HEAD; git status --porcelain; cat a.c; git worktree list; ls .git .git/worktrees 2>/dev/null; }
before=$(state)
ok "pre-push: broken branch that isn't checked out" 1 "$(push "$(git rev-parse BROKEN)" "$Z")"
ok "pre-push: its own host tests failed" 1 "$(grep -c 'HOST TESTS FAIL' "$T/out")"
ok "pre-push: checkout unchanged after a failure" "$before" "$(state)"
ok "pre-push: stopped by a signal" 143 "$(push "$(git rev-parse STOP)" "$Z")"
ok "pre-push: checkout unchanged after a signal" "$before" "$(state)"
echo BROKEN > a.c
before=$(state)
ok "pre-push: a broken uncommitted edit isn't pushed" "0 1" "$(push "$(git rev-parse main)" "$Z") $(ran)"
ok "pre-push: checkout unchanged after a pass" "$before" "$(state)"
# As a real hook, in a linked worktree (git sets GIT_DIR there), two refs with one commit.
mkdir "$T/vortexopenclaw"; git init -q --bare "$T/vortexopenclaw/axeair.git"
cp tools/pre-push .git/hooks/pre-push; chmod +x .git/hooks/pre-push
git worktree add -q -b linked "$T/linked" main; cp -R managed_components "$T/linked/"
hook() { PATH="$T/bin:$PATH" git -C "$T/linked" push "$T/vortexopenclaw/axeair.git" "$@" >"$T/out" 2>&1; echo $?; }
ok "pre-push: git push from a linked worktree, one run per commit" "0 1" "$(hook linked main) $(ran)"
ok "pre-push: git push of a broken branch" 1 "$(hook BROKEN)"
ok "pre-push: no worktree left" 2 "$(git worktree list | grep -c .)"

# Upstream sync: a patch upstream already has, and finishing by hand.
repo; echo fix > a.c; commit 'our fix'; echo two > b.c; commit 'second'
git checkout -q -b up v1; echo fix > a.c; commit 'upstream took it'; git tag v2; git checkout -q main
ok "sync: patch already upstream" 0 "$(rc bash tools/sync_upstream.sh v2 release/v2)"
ok "sync: later patch and base applied" "two v2" "$(cat b.c 2>/dev/null) $(cat UPSTREAM_VERSION)"
repo; echo ours > a.c; commit 'our change'
git checkout -q -b up v1; echo theirs > a.c; mkdir -p .github/workflows
echo 'on: push' > .github/workflows/new.yml; cp .github/workflows/new.yml .github/workflows/new2.yaml
commit up; git tag v2; git checkout -q main
ok "sync: conflict" 3 "$(rc bash tools/sync_upstream.sh v2 release/v2)"
ok "sync: --finish refuses an open conflict" 2 "$(rc bash tools/sync_upstream.sh --finish v2)"
echo ours > a.c; git add -A; GIT_EDITOR=true git cherry-pick --continue >/dev/null
ok "sync: --finish" 0 "$(rc bash tools/sync_upstream.sh --finish v2)"
ok "sync: no conflict list or upstream workflow left" "" "$(git ls-files | grep -E 'sync-conflicts|workflows')"
ok "sync: base recorded" v2 "$(git show HEAD:UPSTREAM_VERSION)"

# upstream-sync.yml: its push to the default branch must not drop a new commit.
W="$S/.github/workflows/upstream-sync.yml"
CMD=$(grep -E '^ *git push .*refs/heads/\$DEFAULT"$' "$W")
repo; git clone -q --bare . "$T/o.git"; git clone -q "$T/o.git" "$T/c"; cd "$T/c" || exit 2
MAIN_SHA=$(git rev-parse HEAD); DEFAULT=main; echo sync > s.txt; commit sync
export MAIN_SHA DEFAULT
git -C "$T/r" commit -q --allow-empty -m late; git -C "$T/r" push -q "$T/o.git" main
late=$(git -C "$T/o.git" rev-parse main)
rc sh -c "$CMD" >/dev/null
ok "upstream-sync: a commit that landed meanwhile stays" "$late" "$(git -C "$T/o.git" rev-parse main)"
git -C "$T/o.git" update-ref refs/heads/main "$MAIN_SHA"
ok "upstream-sync: normal push" 0 "$(rc sh -c "$CMD")"
ok "upstream-sync: upstream tag not pushed" 0 "$(grep -c 'git push.*refs/tags/\$TAG"' "$W")"
ok "upstream-sync: no issues (they are off)" 0 "$(grep -c 'gh issue' "$W")"

# Endpoint check: synthetic host names, built here so this file has none.
V=heat; V=${V}bit
E="$S/tools/check_no_endpoints.py"
repo; echo "see $V.status, docs/$V-app-link.md and ${V}_cloud.c" > n.txt; commit add
ok "endpoints: clean" 0 "$(rc python3 -I "$E")"
echo "\"https://synthetic.$V.example.com/x\"" > n.c; git add -A
ok "endpoints: tracked file" 1 "$(rc python3 -I "$E")"
ok "endpoints: names the file" 1 "$(grep -c '^n.c: 1 ' "$T/out")"
ok "endpoints: never the value" 0 "$(grep -c synthetic "$T/out")"
for h in "https://\${env}.$V.com/x" "*.$V.com" ".$V.com" "a_b.$V.com" "a_$V.com"; do
    echo "\"$h\"" > n.c
    ok "endpoints: $(echo "$h" | sed "s/$V/VENDOR/")" 1 "$(rc python3 -I "$E")"
    ok "endpoints: value not printed" 0 "$(grep -c "$V" "$T/out")"
done
echo x > "a_b.$V.com"; echo x > n.c; git add -A
ok "endpoints: file name" 1 "$(rc python3 -I "$E")"
ok "endpoints: file name not printed" 0 "$(grep -c "$V" "$T/out")"
git rm -qf n.c "a_b.$V.com"
printf 'x\0synthetic-%s.io\0' "$V" > "$T/fw.bin"
ok "endpoints: firmware image" 1 "$(rc python3 -I "$E" "$T/fw.bin")"
{ printf 'x\0'; echo "synthetic.$V.com" | gzip -c; printf 'tail'; } > "$T/fw.bin"
ok "endpoints: gzip data in the image" 1 "$(rc python3 -I "$E" "$T/fw.bin")"
ok "endpoints: missing image" 2 "$(rc python3 -I "$E" "$T/no.bin")"
ok "endpoints: CI scans the image" 1 "$(grep -c 'check_no_endpoints.py .*build/esp-miner.bin' "$S/.github/workflows/build.yml")"

# make_otadata.py on synthetic backups, checked with the selection rules of the
# ESP-IDF v6.0.2 bootloader (bootloader_common_loader.c).
cat > "$T/od.py" <<'P'
import struct, subprocess, sys, zlib
tool, tmp = sys.argv[1:]
SLOTS = {"factory": 0x10000, "ota_0": 0x710000, "ota_1": 0xB10000}
NEW, PENDING, VALID, INVALID, ABORTED, UNDEF = 0, 1, 2, 3, 4, 0xFFFFFFFF
crc = lambda seq: zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF)
def entry(e):
    if e is None: return b"\xff" * 0x1000
    seq, state, bad = (e + (0,))[:3]
    return (struct.pack("<I", seq) + b"\xff" * 20 + struct.pack("<II", state, crc(seq) ^ bad)).ljust(0x1000, b"\xff")
def active(od):   # (slot, sector) the bootloader selects
    ok = []
    for i in 0, 1:
        seq, state, c = struct.unpack("<I20xII", od[i * 0x1000:i * 0x1000 + 32])
        if seq != UNDEF and state not in (INVALID, ABORTED) and c == crc(seq): ok.append((seq, i))
    return ("ota_%d" % ((max(ok)[0] - 1) % 2), max(ok)[1]) if ok else ("factory", None)
def run(a, b, empty=()):
    od = entry(a) + entry(b)
    with open(tmp + "/dump.bin", "wb") as f:
        f.truncate(0x1000000)
        for s, off in SLOTS.items():
            f.seek(off); f.write(b"\xff" if s in empty else b"\xe9")
        f.seek(0xF10000); f.write(od)
    open(tmp + "/new.bin", "wb").close()
    p = subprocess.run([sys.executable, "-I", "-B", tool, "--backup", tmp + "/dump.bin", "-o", tmp + "/new.bin"], capture_output=True, text=True)
    return od, p, open(tmp + "/new.bin", "rb").read()
bad = 0
def check(name, cond, detail):
    global bad
    if not cond: bad += 1; print("FAIL otadata:", name, detail)
# (sector 0, sector 1): the slot in use, or None if the tool must refuse.
CASES = [
    ("blank", None, None, "factory"), ("one entry", (1, UNDEF), None, "ota_0"),
    ("both CRCs wrong", (1, VALID, 1), (2, VALID, 1), "factory"), ("newest CRC wrong", (5, VALID), (6, VALID, 1), "ota_0"),
    ("all rejected", (5, ABORTED), (6, INVALID), "factory"), ("only entry rejected", (1, ABORTED), None, "factory"),
    ("older entry rejected", (5, INVALID), (6, VALID), "ota_1"), ("older entry pending", (5, PENDING), (6, VALID), "ota_1"),
    ("newest pending", (5, VALID), (6, PENDING), None), ("newest left is pending", (5, PENDING), (6, ABORTED), None),
]
for n, s in ("new", NEW), ("valid", VALID), ("undefined", UNDEF): CASES.append(("newest " + n, (5, VALID), (6, s), "ota_1"))
for n, s in ("invalid", INVALID), ("aborted", ABORTED):
    CASES += [("newest " + n, (5, VALID), (6, s), "ota_0"), ("newest %s, sectors swapped" % n, (7, s), (6, VALID), "ota_1")]
for name, a, b, used in CASES:
    od, p, new = run(a, b)
    if used is None:
        check(name, p.returncode == 1 and not new and "Traceback" not in p.stderr and "new backup" in p.stderr, (p.returncode, p.stdout, p.stderr))
        continue
    slot, i = active(od)
    assert slot == used, name
    target = "ota_1" if used == "ota_0" else "ota_0"
    check(name, p.returncode == 0 and "runs from: %s\n" % used in p.stdout and " %#x esp-miner.bin" % SLOTS[target] in p.stdout, (p.stdout, p.stderr))
    check(name + ": new otadata", len(new) == 0x2000 and active(new)[0] == target, len(new) and active(new))
    if i is not None: check(name + ": entry in use kept", new[i * 0x1000:][:0x1000] == od[i * 0x1000:][:0x1000], "")
for used, a in ("ota_1", (2, VALID)), ("factory", None):
    od, p, new = run(a, None, {used})
    check("no firmware in " + used, p.returncode == 1 and not new and used in p.stderr and "Traceback" not in p.stderr, (p.returncode, p.stdout))
sys.exit(bad > 0)
P
ok "otadata: slot in use, target and kept entry" 0 "$(rc python3 -I -B "$T/od.py" "$S/tools/make_otadata.py" "$T")"
grep FAIL "$T/out" >&2

# The mock API test in run.sh writes nothing to the tree, and bytecode from other runs is ignored.
repo; mkdir tools/mock_api; cp "$S"/tools/mock_api/*.py tools/mock_api/; commit mock
CMD=$(grep '/test_bitair_mock_api.py"' "$S/test/bitair_host/run.sh")
ok "mock API test: passes" 0 "$(rc env ROOT="$T/r" PYTHON=python3 sh -c "$CMD")"
ok "mock API test: tree unchanged" "" "$(git status --porcelain --ignored)"
mkdir -p tools/mock_api/__pycache__; echo x > tools/mock_api/__pycache__/m.pyc
ok "bytecode is ignored" "" "$(git status --porcelain)"

# Preset test script against the mock: failed writes and an early stop.
cat > "$T/m.py" <<'P'
import importlib.util, sys
from http.server import ThreadingHTTPServer
s = importlib.util.spec_from_file_location("m", sys.argv[1]); m = importlib.util.module_from_spec(s); s.loader.exec_module(m)
n = 0
class H(m.Handler):
    state = m.State("bitair", True, True)
    def do_PATCH(self):
        global n; n += 1
        if int(sys.argv[2]) <= n <= int(sys.argv[3]): self.connection.close(); return
        super().do_PATCH()
srv = ThreadingHTTPServer(("127.0.0.1", 0), H)
open(sys.argv[4], "w").write(str(srv.server_port))
srv.serve_forever()
P
mock() {   # mock <first dropped PATCH> <last dropped PATCH>
    rm -f "$T/port"
    python3 -I -B "$T/m.py" "$MOCK" "$1" "$2" "$T/port" >/dev/null 2>&1 & M=$!
    for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do [ -s "$T/port" ] && break; sleep 0.25; done
    P=127.0.0.1:$(cat "$T/port")
}
unmock() { kill "$M"; wait "$M" 2>/dev/null; M=""; }
unit() { curl -s "http://$P/api/system/info" | python3 -I -c 'import json,sys; print(json.load(sys.stdin)["ocPresetActive"])'; }
export STEP_SECONDS=1 INTERVAL=1 RESTORE_TRIES=2
if command -v curl >/dev/null 2>&1; then
    V="$S/tools/validate_power_presets.sh"
    mock 4 4
    ok "presets: one failed restore write" "0 stock" "$(rc bash "$V" "$P" "$T/o.csv") $(unit)"; unmock
    mock 3 3
    rc bash "$V" "$P" "$T/o.csv" >/dev/null
    ok "presets: a failed step restores" stock "$(unit)"; unmock
    mock 4 99
    ok "presets: restore never works" "1 max" "$(rc bash "$V" "$P" "$T/o.csv") $(unit)"
    ok "presets: says so with the unit's state" 2 "$(grep -cE 'CHECK THE UNIT NOW|unit reports: max' "$T/out")"; unmock
    mock 0 0
    STEP_SECONDS=30 PRESETS=max bash "$V" "$P" "$T/o.csv" >"$T/out" 2>&1 & J=$!
    for _ in 1 2 3 4 5 6 7 8 9 10; do [ "$(unit)" = max ] && break; sleep 0.5; done
    kill -TERM $J; wait $J 2>/dev/null
    ok "presets: stopped early restores" stock "$(unit)"; unmock
else
    echo "test_tooling: no curl, preset script not tested" >&2
fi

echo "test_tooling: $checks checks, $fail failures"
[ "$fail" -eq 0 ]
