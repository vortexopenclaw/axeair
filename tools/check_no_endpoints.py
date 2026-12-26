#!/usr/bin/env python3
"""Fails when a tracked file or a build output names a host of the vendor.

    python3 -I tools/check_no_endpoints.py [build/esp-miner.bin ...]

The Heatbit endpoints are private, so this check doesn't know them (a hash of a
guessable name could be reversed). It flags every host name with the vendor's
name in it that isn't in ALLOWED, also inside gzip data (the web UI in the
image). It prints file names and counts, never the match. It can't see a host
without the vendor's name (a cloud provider's, for example): MAINTAINING.md has
the manual comparison for the release.
Exit status: 0 clean, 1 findings, 2 a file can't be read.
"""
import os
import re
import subprocess
import sys
import zlib

# Public strings in this repository that look like a host name (.md is a TLD).
ALLOWED = {b"heatbit-app-link.md"}
LABEL = rb"[a-z0-9-]{1,63}"
# Any country code except the file endings .ts and .js, or a common generic TLD.
TLD = (rb"(?:(?!ts|js)[a-z]{2}|com|net|org|info|biz|app|dev|cloud|tech|online|site|store|shop|live|link|life|home|"
       rb"energy|systems|solutions|services|network|digital|global|world|space|zone|pro|xyz|air|house|health)")
# A "." or "_" can come before the match: "*.host", "${env}.host", "a_b.host".
HOST = re.compile(rb"(?<![a-z0-9-])(?:" + LABEL + rb"\.)+" + TLD + rb"(?![a-z0-9_-]|\.[a-z0-9_])", re.I)
GZIP = b"\x1f\x8b\x08"


def count(data):
    return sum(1 for m in HOST.finditer(data) if b"heatbit" in m.group(0).lower() and m.group(0).lower() not in ALLOWED)


def count_all(data):
    n = count(data)
    at = data.find(GZIP)
    while at >= 0:
        try:
            n += count(zlib.decompressobj(31).decompress(data[at:]))
        except zlib.error:
            pass
        at = data.find(GZIP, at + 1)
    return n


def main():
    root = subprocess.run(["git", "rev-parse", "--show-toplevel"], check=True, capture_output=True).stdout.rstrip(b"\n")
    names = subprocess.run(["git", "-C", root, "ls-files", "-z"], check=True, capture_output=True).stdout.split(b"\0")
    paths = [(n, os.path.join(root, n)) for n in names if n]
    paths = [(n, p) for n, p in paths if os.path.isfile(p)] + [(os.fsencode(a), os.fsencode(a)) for a in sys.argv[1:]]
    bad = 0
    for name, path in paths:
        try:
            with open(path, "rb") as f:
                n = count_all(f.read())
        except OSError:
            print("check_no_endpoints: cannot read a file given to the check", file=sys.stderr)
            return 2
        shown = os.fsdecode(name)
        if count(name):
            n, shown = n + 1, "(a file whose name has the host in it)"
        if n:
            bad += 1
            print(f"{shown}: {n} vendor host name(s)")
    print(f"check_no_endpoints: {len(paths)} files, {bad} with vendor host names")
    return 1 if bad else 0


sys.exit(main())
