#!/usr/bin/env bash
# Privacy check for this fork's patch set.
#
# Scans everything this fork adds on top of upstream ESP-Miner: added lines in
# `git diff <base>..HEAD` and in every commit of <base>..HEAD (a push publishes
# lines that a later commit removed, too), the names of added files, text inside
# added images, and the commit messages and author/committer identities.
# Upstream's own files are not scanned (they contain upstream's examples).
#
# Generic checks (always on): private and public IPv4 addresses, MAC
# addresses, Bitcoin-address-like strings, email addresses, personal paths.
# Allowed: documentation addresses (RFC 5737, RFC 3849), *.invalid/example
# hosts, noreply emails, and the regexes in tools/privacy_allowlist.txt. Literal
# public identifiers in tools/privacy_public_ids.txt are ignored by the personal
# patterns.
#
# Personal patterns (optional): one regex per line in .privacy-patterns.local
# (gitignored) or the file named by $PRIVACY_PATTERNS_FILE. In CI, store them
# in a repository secret and write them to that file. Matches of personal
# patterns are reported by line and pattern number only, never by value.
#
# Usage: tools/privacy_check.sh [--base <git-rev>] [--head <git-rev>] [--worktree] [--all]
#   --base      upstream revision to diff against (default: the tag in UPSTREAM_VERSION)
#   --head      revision to scan instead of HEAD (default base: its UPSTREAM_VERSION)
#   --worktree  also scan uncommitted changes and untracked (not ignored) files
#   --all       scan every tracked file instead of the diff (noisy: includes upstream)
# Exit status: 0 clean, 1 findings, 2 usage or setup error.
set -euo pipefail

ROOT=$(git rev-parse --show-toplevel)
cd "$ROOT"
BASE=""
HEAD_REV=""
ALL=0
WORKTREE=0
while [ $# -gt 0 ]; do
    case "$1" in
        --base) BASE="$2"; shift 2 ;;
        --head) HEAD_REV="$2"; shift 2 ;;
        --all) ALL=1; shift ;;
        --worktree) WORKTREE=1; shift ;;
        -h|--help) sed -n '2,27p' "$0"; exit 0 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
if [ -z "$BASE" ] && [ -n "$HEAD_REV" ]; then
    BASE=$(git show "$HEAD_REV:UPSTREAM_VERSION" 2>/dev/null | tr -d ' \n') || BASE=""
fi
HEAD_REV=${HEAD_REV:-HEAD}
if ! git rev-parse -q --verify "$HEAD_REV^{commit}" >/dev/null; then
    echo "privacy_check: revision '$HEAD_REV' not found" >&2
    exit 2
fi
if [ -z "$BASE" ] && [ -f UPSTREAM_VERSION ]; then
    BASE=$(tr -d ' \n' < UPSTREAM_VERSION)
fi
if [ "$ALL" -eq 0 ] && ! git rev-parse -q --verify "$BASE^{commit}" >/dev/null; then
    echo "privacy_check: base '$BASE' not found (fetch upstream tags, or pass --base)" >&2
    exit 2
fi

PATTERNS_FILE=${PRIVACY_PATTERNS_FILE:-"$ROOT/.privacy-patterns.local"}
export PC_BASE="$BASE" PC_HEAD="$HEAD_REV" PC_ALL="$ALL" PC_WORKTREE="$WORKTREE" PC_PATTERNS="$PATTERNS_FILE" PC_ALLOW="$ROOT/tools/privacy_allowlist.txt" PC_PUBLIC="$ROOT/tools/privacy_public_ids.txt"

python3 -I - <<'PY'
import ipaddress
import os
import re
import subprocess
import sys

base = os.environ["PC_BASE"]
head = os.environ["PC_HEAD"]
scan_all = os.environ["PC_ALL"] == "1"
worktree = os.environ.get("PC_WORKTREE") == "1"


def git(*args, text=True):
    out = subprocess.run(["git", "-c", "core.quotePath=false", *args], check=True, capture_output=True).stdout
    return out.decode("utf-8", "replace") if text else out


allow = []
if os.path.exists(os.environ["PC_ALLOW"]):
    for line in open(os.environ["PC_ALLOW"], encoding="utf-8"):
        line = line.rstrip("\n")
        if line and not line.startswith("#"):
            allow.append(re.compile(line))

# Intentionally public identifiers (literal strings, e.g. the project's own
# GitHub repository). They are removed from a line before the personal
# patterns run, so anything else personal on the same line is still found.
public_ids = []
if os.path.exists(os.environ.get("PC_PUBLIC", "")):
    for line in open(os.environ["PC_PUBLIC"], encoding="utf-8"):
        line = line.strip()
        if line and not line.startswith("#"):
            public_ids.append(line)


def strip_public(line):
    for p in public_ids:
        line = re.sub(re.escape(p), "", line, flags=re.I)
    return line


personal = []
pf = os.environ["PC_PATTERNS"]
if os.path.exists(pf):
    for line in open(pf, encoding="utf-8"):
        line = line.rstrip("\n")
        if line and not line.startswith("#"):
            personal.append(re.compile(line, re.I))

IPV4 = re.compile(r"(?<![\w.])(\d{1,3}(?:\.\d{1,3}){3})(?![\w.]*\d)")
MAC = re.compile(r"(?<![\w:])([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})(?![\w:])")
BECH32 = re.compile(r"\b(bc1|tb1)[02-9ac-hj-np-z]{25,87}\b", re.I)
BASE58 = re.compile(r"(?<![A-Za-z0-9])[13][a-km-zA-HJ-NP-Z1-9]{25,34}(?![A-Za-z0-9])")
EMAIL = re.compile(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}")
VOL = "/Vol" + "umes/"   # split so this file does not match itself
PATHS = re.compile(r"(?<![\w.-])(/Users/[A-Za-z0-9._-]+|/home/[a-z][a-z0-9_-]+/|C:\\Users\\|" + VOL + r"[A-Za-z0-9][^/\s'\"]*)")

DOC_NETS = [ipaddress.ip_network(n) for n in ("192.0.2.0/24", "198.51.100.0/24", "203.0.113.0/24")]
SAFE_IPS = {"0.0.0.0", "127.0.0.1", "255.255.255.255", "255.255.255.0", "8.8.8.8", "1.1.1.1"}
SAFE_MACS = re.compile(r"^(00(:00){5}|ff(:ff){5}|02:00:00:00:00:0[0-9a-f])$", re.I)


def allowed(text):
    return any(a.search(text) for a in allow)


def mask(s):
    return s if len(s) <= 4 else s[:2] + "*" * (len(s) - 4) + s[-2:]


def has_base58_mix(s):
    return any(c.isdigit() for c in s) and any(c.isupper() for c in s) and any(c.islower() for c in s)


def generic(line):
    out = []
    for m in IPV4.finditer(line):
        ip = m.group(1)
        try:
            addr = ipaddress.IPv4Address(ip)
        except ValueError:
            continue
        if ip in SAFE_IPS or any(addr in n for n in DOC_NETS):
            continue
        out.append(("ipv4", ip))
    for m in MAC.finditer(line):
        if not SAFE_MACS.match(m.group(1)):
            out.append(("mac", m.group(1)))
    for m in BECH32.finditer(line):
        out.append(("bitcoin-address", m.group(0)))
    for m in BASE58.finditer(line):
        if has_base58_mix(m.group(0)):
            out.append(("bitcoin-address", m.group(0)))
    for m in EMAIL.finditer(line):
        e = m.group(0).lower()
        if "noreply" in e or e.endswith((".invalid", "example.com", "example.org", "example.net")) or e.endswith("@users.noreply.github.com"):
            continue
        out.append(("email", m.group(0)))
    for m in PATHS.finditer(line):
        out.append(("personal-path", m.group(0)))
    return [(k, v) for k, v in out if not allowed(v) and not allowed(line)]


findings = 0


def report(where, kind, value, is_personal):
    global findings
    findings += 1
    shown = "" if is_personal else f" {mask(value)}"
    print(f"{where}: {kind}{shown}")


def scan_text(where, text):
    for i, line in enumerate(text.splitlines(), 1):
        loc = f"{where}:{i}" if "\n" in text else where
        for kind, value in generic(line):
            report(loc, kind, value, False)
        for n, p in enumerate(personal, 1):
            if p.search(strip_public(line)):
                report(loc, f"personal pattern #{n}", "", True)


BINARY = (".png", ".jpg", ".jpeg", ".gif", ".webp", ".pdf", ".bin")
DIFF = ("--no-color", "--unified=0", "--no-ext-diff", "--no-textconv", "--src-prefix=a/", "--dst-prefix=b/")
seen = set()


def scan_diff(text, prefix=""):
    """Scans the added lines of a -U0 diff. The hunk header says how many lines
    follow, so an added line that starts with "++ " is not taken for a file header."""
    cur, lineno, adds, dels = "?", 0, 0, 0
    for raw in text.split("\n"):
        if dels and raw.startswith("-"):
            dels -= 1
        elif adds and raw.startswith("+"):
            adds -= 1
            line = raw[1:]
            hits = [(k, v, False) for k, v in generic(line)]
            hits += [(f"personal pattern #{n}", line, True) for n, p in enumerate(personal, 1) if p.search(strip_public(line))]
            for kind, value, is_personal in hits:
                if (cur, kind, value) not in seen:
                    report(f"{prefix}{cur}:{lineno}", kind, value, is_personal)
            batch.update((cur, kind, value) for kind, value, _ in hits)
            lineno += 1
        elif raw.startswith("+++ "):
            cur = raw[4:].rstrip("\t").strip('"')[2:]
        elif raw.startswith("@@ "):
            m = re.match(r"@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@", raw)
            dels, lineno, adds = int(m.group(1) or 1), int(m.group(2)), int(m.group(3) or 1)


def scan_binary(path, data):
    strings = "\n".join(s.decode() for s in re.findall(rb"[\x20-\x7e]{6,}", data))
    scan_text(f"{path} (embedded text)", strings)


if scan_all:
    for path in git("ls-files", "-z").split("\0"):
        if not path or not os.path.isfile(path):
            continue
        try:
            scan_text(path, open(path, encoding="utf-8", errors="ignore").read())
        except OSError:
            pass
else:
    rng = f"{base}..{head}"
    diff_args = [base] if worktree else [rng]
    # Added lines, per file: the net diff first, then what only single commits
    # show (the line was removed or changed again later).
    batch = set()
    scan_diff(git("diff", *DIFF, *diff_args, "--", "."))
    seen |= batch
    commits = git("rev-list", rng).split()
    for c in commits:
        scan_diff(git("show", "--format=", "--diff-merges=first-parent", *DIFF, c), f"commit {c[:10]} ")
    # Added file names and text chunks in added binaries (images), in any commit.
    blobs = {}
    for c in commits:
        fields = git("show", "--format=", "--raw", "--no-abbrev", "--no-renames", "--diff-filter=AM",
                     "--diff-merges=first-parent", "-z", c).split("\0")
        for meta, path in zip(fields[::2], fields[1::2]):
            blobs[(path, meta.split()[3])] = meta.split()[1]
    for path in dict.fromkeys(p for p, _ in blobs):
        scan_text(f"(file name) {path}", path)
    for (path, sha), mode in blobs.items():
        if path.lower().endswith(BINARY) and mode != "160000":
            scan_binary(path, git("cat-file", "blob", sha, text=False))
    if worktree:
        untracked = [p for p in git("ls-files", "--others", "--exclude-standard", "-z").split("\0") if p]
        for path in untracked:
            if os.path.isfile(path) and not path.lower().endswith(BINARY):
                scan_text(path, open(path, encoding="utf-8", errors="ignore").read())
        changed = [p for p in git("diff", "--name-only", "--diff-filter=AM", "-z", "HEAD").split("\0") if p]
        for path in changed + untracked:
            scan_text(f"(file name) {path}", path)
            if path.lower().endswith(BINARY) and os.path.exists(path):
                scan_binary(path, open(path, "rb").read())
    # Commit messages and identities.
    for c in commits:
        msg = git("log", "-1", "--format=%an <%ae>%n%cn <%ce>%n%B", c)
        scan_text(f"commit {c[:10]}", msg)

if not personal:
    print("note: no personal patterns loaded (.privacy-patterns.local or $PRIVACY_PATTERNS_FILE)", file=sys.stderr)
print(f"privacy_check: {findings} finding(s), {len(personal)} personal pattern(s), "
      f"scope: {'all tracked files' if scan_all else base + ('..worktree' if worktree else '..' + head)}", file=sys.stderr)
sys.exit(1 if findings else 0)
PY
