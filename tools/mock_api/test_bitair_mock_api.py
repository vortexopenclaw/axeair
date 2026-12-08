#!/usr/bin/env python3
"""Checks the mock API's /api/system/asic for both board modes (stdlib only).

    python3 -I tools/mock_api/test_bitair_mock_api.py

--board 601 is the mode that checks the UI leaves other boards unchanged, so
it must report the non-Bitair model and colour (findings C-2).
"""
import importlib.util
import json
import pathlib
import sys
import threading
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

HERE = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("bitair_mock_api", HERE / "bitair_mock_api.py")
mock = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mock)


def asic(board):
    handler = type("H", (mock.Handler,), {"state": mock.State(board, True, True)})
    srv = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    try:
        url = f"http://127.0.0.1:{srv.server_address[1]}/api/system/asic"
        with urllib.request.urlopen(url, timeout=5) as r:
            return json.load(r)
    finally:
        srv.shutdown()
        srv.server_close()


def request(board, method, path, body=None):
    """(status, parsed JSON or None) for one request against a fresh mock."""
    handler = type("H", (mock.Handler,), {"state": mock.State(board, True, True)})
    srv = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    try:
        url = f"http://127.0.0.1:{srv.server_address[1]}{path}"
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(url, data=data, method=method, headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                raw = r.read()
                return r.status, (json.loads(raw) if raw else None)
        except urllib.error.HTTPError as e:
            return e.code, None
    finally:
        srv.shutdown()
        srv.server_close()


def main():
    failures = 0
    total = 0

    def check(cond, what):
        nonlocal failures, total
        total += 1
        if not cond:
            failures += 1
            print(f"FAIL {what}")

    b = asic("bitair")
    check(b.get("deviceModel") == "Bitair" and b.get("swarmColor") == "teal", "bitair model and colour")
    check(b.get("defaultFrequency") == 600 and b.get("defaultVoltage") == 1200, "bitair defaults")
    check(max(b.get("frequencyOptions", [999])) == 675, "bitair list stops at Max")
    g = asic("601")
    check(g.get("deviceModel") == "Gamma" and g.get("swarmColor") == "purple", "601 reports a Gamma, not a Bitair")
    check(g.get("defaultFrequency") == 525 and 690 in g.get("frequencyOptions", []), "601 keeps the Gamma lists")
    # Presets match the firmware table: Stock, Performance, Max. No Quiet.
    st, presets = request("bitair", "GET", "/api/bitair/presets")
    ids = [p["id"] for p in (presets or {}).get("presets", [])]
    check(st == 200 and ids == ["stock", "performance", "max"], f"preset ids {ids}")
    pts = [(p["frequency"], p["coreVoltage"]) for p in (presets or {}).get("presets", [])]
    check(pts == [(600, 1200), (650, 1200), (675, 1225)], f"preset points {pts}")
    # PATCH refuses the removed preset (400), like the firmware, and unknown ids.
    check(request("bitair", "PATCH", "/api/system", {"ocPreset": "quiet"})[0] == 400, "ocPreset quiet refused")
    check(request("bitair", "PATCH", "/api/system", {"ocPreset": "turbo"})[0] == 400, "unknown ocPreset refused")
    check(request("bitair", "PATCH", "/api/system", {"ocPreset": "stock"})[0] == 200, "ocPreset stock accepted")
    check(request("bitair", "PATCH", "/api/system", {"ocPreset": "max"})[0] == 400, "max needs the acknowledgement")
    check(request("bitair", "PATCH", "/api/system", {"ocPreset": "max", "ocBeyondSpecAck": 1})[0] == 200,
          "max with the acknowledgement")
    print(f"mock_api: {total} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
