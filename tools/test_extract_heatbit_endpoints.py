#!/usr/bin/env python3
"""Tests for extract_heatbit_endpoints.py with a synthetic image (fake hosts only)."""
import json
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "extract_heatbit_endpoints.py")


def app_image(project, version, strings, port=None):
    img = bytearray(b"\x00" * 0x400)
    img[0] = 0xE9
    img[0x20:0x24] = struct.pack("<I", 0xABCD5432)
    img[0x30:0x30 + len(version)] = version.encode()
    img[0x50:0x50 + len(project)] = project.encode()
    for s in strings:
        img += s.encode() + b"\x00" * 4
    if port:
        img += b"\x00" * (-len(img) % 4) + struct.pack("<I", port)
    return bytes(img)


def full_dump(app, slot_offset=0xB10000):
    dump = bytearray(b"\xff" * 0x1000000)
    def pt_entry(label, typ, sub, off, size):
        return b"\xaa\x50" + bytes([typ, sub]) + struct.pack("<II", off, size) + label.encode().ljust(16, b"\0") + b"\0" * 4
    pt = pt_entry("nvs", 1, 2, 0x9000, 0x6000) + pt_entry("ota_0", 0, 16, 0x710000, 0x400000) + \
        pt_entry("ota_1", 0, 17, 0xB10000, 0x400000)
    dump[0x8000:0x8000 + len(pt)] = pt
    dump[slot_offset:slot_offset + len(app)] = app
    return bytes(dump)


def run(path, *args):
    return subprocess.run([sys.executable, "-I", TOOL, path, *args], capture_output=True, text=True)


def main():
    fails = 0
    full_urls = [
        "https://api.example.invalid/v9/things/update-info/",
        "https://api.example.invalid/v9/things/config-info/",
        "wss://api.example.invalid:8443/ws/things",
        "https://fw.example.invalid/version",       # firmware update address: must be skipped
        "198.51.100.7",                              # documentation range: not a public broker
        "203.0.113.9",
        "things/%s/telemetry",
        "things/%s/commands",
        "pool.ntp.org",
    ]
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "dump.bin")
        with open(p, "wb") as f:
            f.write(full_dump(app_image("bitair-miner", "0.0.99", full_urls, port=8883)))
        out = os.path.join(d, "hb.json")
        r = run(p, "-o", out)
        j = json.load(open(out)) if os.path.exists(out) else {}
        checks = {
            "exit 0": r.returncode == 0,
            "api url": j.get("heatbitApiUrl") == "https://api.example.invalid",
            "metrics path": j.get("heatbitMetricsPath") == "/v9/things/update-info/",
            "pool config path": j.get("heatbitPoolConfigPath") == "/v9/things/config-info/",
            "ws url": j.get("heatbitWsUrl") == "wss://api.example.invalid:8443/ws/things",
            "telemetry topic": j.get("heatbitMqttTelemetryTopic") == "things/%s/telemetry",
            "commands topic": j.get("heatbitMqttCommandsTopic") == "things/%s/commands",
            "port heuristic": j.get("heatbitMqttPort") == 8883,
            "no OTA address": "fw.example.invalid" not in json.dumps(j),
            "no identity keys": not any(k in j for k in ("uuid", "worker_id")),
        }
        r2 = run(p, "--quiet")
        checks["quiet hides values"] = "api.example.invalid" not in r2.stdout and "found" in r2.stdout

        # Kconfig-style build: host and paths as separate strings.
        split = ["api.example.invalid", "/v9/things/update-info/", "/v9/things/config-info/", ":8443/ws/things"]
        p2 = os.path.join(d, "app.bin")
        with open(p2, "wb") as f:
            f.write(app_image("bitair-miner", "0.1.0", split))
        r3 = run(p2, "-o", out)
        j3 = json.load(open(out))
        checks["split: api url"] = j3.get("heatbitApiUrl") == "https://api.example.invalid"
        checks["split: ws url"] = j3.get("heatbitWsUrl") == "wss://api.example.invalid:8443/ws/things"
        checks["split: exit 0"] = r3.returncode == 0

        # Port stored twice (like factory 0.0.30) and no other candidate: found.
        img = app_image("bitair-miner", "0.0.30", full_urls, port=8883)
        img += b"\x00" * (-len(img) % 4) + struct.pack("<I", 8883)
        with open(p2, "wb") as f:
            f.write(img)
        run(p2, "-o", out)
        checks["port stored twice"] = json.load(open(out)).get("heatbitMqttPort") == 8883
        # No port literal: not guessed.
        with open(p2, "wb") as f:
            f.write(app_image("bitair-miner", "0.0.30", full_urls))
        run(p2, "-o", out)
        checks["no port, no guess"] = "heatbitMqttPort" not in json.load(open(out))

        # This firmware's own image is skipped.
        p3 = os.path.join(d, "own.bin")
        with open(p3, "wb") as f:
            f.write(full_dump(app_image("esp-miner", "v2.15.4", full_urls)))
        checks["own image skipped"] = run(p3).returncode != 0

    for name, ok in checks.items():
        if not ok:
            fails += 1
            print("FAIL", name)
    print(f"extract_heatbit_endpoints tests: {len(checks)} checks, {fails} failures")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
