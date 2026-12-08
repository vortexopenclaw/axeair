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


def main():
    failures = 0

    def check(cond, what):
        nonlocal failures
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
    print(f"mock_api: 5 checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
