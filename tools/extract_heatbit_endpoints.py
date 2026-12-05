#!/usr/bin/env python3
"""Find the Heatbit app link endpoints in YOUR OWN stock firmware backup.

You don't normally need this: the firmware finds the same settings in the
Heatbit firmware copy on the unit by itself (docs/heatbit-app-link.md). Use
this script as the manual fallback, for example when the unit no longer has a
stock copy.

Static string search only: this script reads a flash image from disk and never
opens a network connection. Make the backup from your own Bitair before you
install anything else:

    python -m esptool --chip esp32s3 -p PORT read-flash 0 0x1000000 my_bitair_backup.bin

Then:

    python3 -I tools/extract_heatbit_endpoints.py my_bitair_backup.bin            # print
    python3 -I tools/extract_heatbit_endpoints.py my_bitair_backup.bin -o hb.json # JSON for the API
    curl -X PATCH http://<device>/api/system -H 'Content-Type: application/json' -d @hb.json

The JSON holds only the endpoint settings, never the device identity. Keep it
private: do not post it, commit it, or attach it to an issue.

Accepts a full 16 MB dump (it reads the partition table) or a single app image.
Firmware update addresses (/version, /download, fw.* hosts) are skipped; this
firmware refuses them anyway.
"""
import argparse
import ipaddress
import json
import re
import struct
import sys
from urllib.parse import urlsplit

APP_DESC_MAGIC = 0xABCD5432
PT_OFFSET = 0x8000
STR_RE = re.compile(rb"[\x20-\x7e]{4,}")
OTA_RE = re.compile(r"(/download|/version|ota|firmware|/fw|fw\.|\.bin)", re.I)
DOMAIN_RE = re.compile(r"^[a-z0-9-]+(\.[a-z0-9-]+)+\.[a-z]{2,}$", re.I)
WS_PORT_PATH_RE = re.compile(r"^:\d{2,5}/[\w/.~-]+$")
PATH_RE = re.compile(r"^/[\w.~-]+(/[\w.~-]*)*$")
TOPIC_RE = re.compile(r"^[\w-]+(/[\w-]*)*%s(/[\w-]+)+$|^[\w-]+(/[\w-]+)+/%s$")
COMMON_MQTT_PORTS = (1883, 8883, 1884, 8884, 8083, 8084)
GENERIC_HOSTS = re.compile(r"(^|\.)(pool\.ntp\.org|ntp\.org|time\.|google|cloudflare|espressif|github|amazonaws\.com$)", re.I)


def partitions(img):
    """Yields (label, type, subtype, offset, size) from the partition table."""
    if len(img) < PT_OFFSET + 0xC00:
        return
    pt = img[PT_OFFSET:PT_OFFSET + 0xC00]
    for i in range(0, len(pt), 32):
        e = pt[i:i + 32]
        if e[:2] != b"\xaa\x50":
            break
        off, size = struct.unpack("<II", e[4:12])
        yield e[12:28].rstrip(b"\0").decode(errors="replace"), e[2], e[3], off, size


def app_desc(app):
    """Returns (project, version) from the esp_app_desc_t of an app image."""
    if len(app) < 0x20 + 256 or app[0] != 0xE9:
        return None
    magic, = struct.unpack("<I", app[0x20:0x24])
    if magic != APP_DESC_MAGIC:
        return None
    version = app[0x30:0x50].split(b"\0")[0].decode(errors="replace")
    project = app[0x50:0x70].split(b"\0")[0].decode(errors="replace")
    return project, version


def app_images(img, only=None):
    found = False
    for label, typ, _sub, off, size in partitions(img):
        if typ != 0 or (only and label != only):
            continue
        app = img[off:off + size]
        desc = app_desc(app)
        if desc:
            found = True
            yield label, desc, app
    desc = app_desc(img)
    if not found and desc:
        yield "image", desc, img


def public_ipv4(s):
    try:
        ip = ipaddress.IPv4Address(s)
    except ValueError:
        return False
    return ip.is_global


def extract(app):
    strs = sorted({m.group().decode() for m in STR_RE.finditer(app)})
    res = {}
    skipped = 0

    https, wss = [], []
    for s in strs:
        if s.startswith(("https://", "wss://")) and " " not in s and "%" not in s:
            if OTA_RE.search(s):
                skipped += 1
                continue
            (https if s.startswith("https://") else wss).append(s)

    # API: two https URLs on one host, the metrics (update-info) and pool
    # config (config-info) endpoints.
    for u in https:
        p = urlsplit(u)
        base = f"https://{p.netloc}"
        if "update-info" in p.path:
            res.setdefault("heatbitApiUrl", base)
            res.setdefault("heatbitMetricsPath", p.path)
        elif "config-info" in p.path:
            res.setdefault("heatbitApiUrl", base)
            res.setdefault("heatbitPoolConfigPath", p.path)
    if wss:
        api_host = urlsplit(res.get("heatbitApiUrl", "")).hostname
        same = [u for u in wss if urlsplit(u).hostname == api_host]
        res["heatbitWsUrl"] = (same or wss)[0]

    # Newer builds keep host and paths as separate strings (Kconfig style).
    if "heatbitApiUrl" not in res or "heatbitWsUrl" not in res:
        domains = [s for s in strs if DOMAIN_RE.match(s) and not OTA_RE.search(s) and not GENERIC_HOSTS.search(s)]
        api = [d for d in domains if d.lower().startswith("api.")] or domains
        paths = [s for s in strs if PATH_RE.match(s)]
        if api:
            res.setdefault("heatbitApiUrl", f"https://{api[0]}")
            for p in paths:
                if "update-info" in p:
                    res.setdefault("heatbitMetricsPath", p)
                elif "config-info" in p:
                    res.setdefault("heatbitPoolConfigPath", p)
            ws = [s for s in strs if WS_PORT_PATH_RE.match(s)]
            if ws:
                res.setdefault("heatbitWsUrl", f"wss://{api[0]}{ws[0]}")

    # MQTT broker: a public IPv4 address or an mqtt.* host.
    ips = [s for s in strs if public_ipv4(s)]
    mq = [s for s in strs if DOMAIN_RE.match(s) and s.lower().startswith(("mqtt", "broker"))]
    if ips or mq:
        res["heatbitMqttHost"] = (ips or mq)[0]
    topics = [s for s in strs if TOPIC_RE.match(s) and s.count("%s") == 1]
    for t in topics:
        if "command" in t.lower():
            res.setdefault("heatbitMqttCommandsTopic", t)
        elif any(k in t.lower() for k in ("telemetry", "state", "status", "data")):
            res.setdefault("heatbitMqttTelemetryTopic", t)

    # The port is a compiled integer, not a string. Heuristic: the one common
    # MQTT port stored as a 32-bit literal exactly once, else the only one
    # stored at all (factory 0.0.30 stores it twice). Never a guess. The
    # firmware uses the same rule (main/heatbit_cloud/hb_stock_scan.c).
    counts = {p: app.count(struct.pack("<I", p)) for p in COMMON_MQTT_PORTS}
    once = [p for p, n in counts.items() if n == 1]
    present = [p for p, n in counts.items() if n >= 1]
    port_note = ""
    if len(once) == 1 or len(present) == 1:
        res["heatbitMqttPort"] = once[0] if len(once) == 1 else present[0]
        port_note = "heuristic"
    elif "heatbitMqttHost" in res:
        port_note = "not found, set it by hand"
    return res, skipped, port_note


def version_key(v):
    return tuple(int(x) if x.isdigit() else 0 for x in re.split(r"[.\-+]", v.lstrip("v")))


REQUIRED = ["heatbitApiUrl", "heatbitMetricsPath", "heatbitPoolConfigPath", "heatbitWsUrl"]
OPTIONAL = ["heatbitMqttHost", "heatbitMqttPort", "heatbitMqttTelemetryTopic", "heatbitMqttCommandsTopic"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", help="your own flash backup (full dump) or a stock app image")
    ap.add_argument("-o", "--output", help="write a JSON body for PATCH /api/system")
    ap.add_argument("--partition", help="app partition to read (default: every app partition with stock firmware)")
    ap.add_argument("--quiet", action="store_true", help="print only which fields were found, not their values")
    a = ap.parse_args()

    with open(a.image, "rb") as f:
        img = f.read()

    best = None
    for label, (project, version), app in app_images(img, a.partition):
        if project in ("esp-miner",):
            print(f"{label}: {project} {version} (this firmware, skipped)", file=sys.stderr)
            continue
        res, skipped, port_note = extract(app)
        n = sum(1 for k in REQUIRED + OPTIONAL if k in res)
        print(f"{label}: {project} {version}: {n}/8 fields, {skipped} firmware-update address(es) skipped", file=sys.stderr)
        # Prefer the most complete result, then a port found in the image,
        # then the newest stock version.
        rank = (n, port_note == "heuristic", version_key(version))
        if best is None or rank > best[0]:
            best = (rank, label, res, port_note)

    if best is None:
        sys.exit("No stock app image found. Pass your full flash backup, or use --partition.")
    _n, label, res, port_note = best
    missing = [k for k in REQUIRED if k not in res]

    print(f"\nFrom {label}:")
    for k in REQUIRED + OPTIONAL:
        state = "found" if k in res else "MISSING"
        note = f" ({port_note})" if k == "heatbitMqttPort" and port_note else ""
        value = "" if a.quiet or k not in res else f": {res[k]}"
        print(f"  {k:28s} {state}{note}{value}")

    if a.output:
        body = {k: res[k] for k in REQUIRED + OPTIONAL if k in res}
        with open(a.output, "w") as f:
            json.dump(body, f, indent=2)
            f.write("\n")
        print(f"\nWrote {a.output}. Keep it private. Apply it with:")
        print(f"  curl -X PATCH http://<device>/api/system -H 'Content-Type: application/json' -d @{a.output}")
    if missing:
        print("\nMissing required fields: " + ", ".join(missing), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
