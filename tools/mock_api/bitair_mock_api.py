#!/usr/bin/env python3
"""Mock device API for UI development and screenshots (stdlib only).

Serves a fake Bitair running this firmware: /api/system/info, statistics,
the Bitair endpoints and PATCH /api/system. Every value is made up: no real
device, address, or identity.

    python3 -I tools/mock_api/bitair_mock_api.py --port 8099
    cd main/http_server/axe-os
    BITAXE_IP=http://127.0.0.1:8099 npx ng serve --configuration=proxy --proxy-config proxy.conf.js

Options: --board 601 (a non-Bitair board), --heatbit-off, --unconfigured.
"""
import argparse
import json
import math
import random
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

START = time.time()

POOL = {
    "stratumProtocol": "SV1", "stratumURL": "pool.example.invalid", "stratumPort": 3333,
    "stratumUser": "demo.worker", "stratumPassword": "x", "stratumSuggestedDifficulty": 1000,
    "stratumExtranonceSubscribe": False, "stratumTLS": 0, "stratumCert": "", "stratumDecodeCoinbase": True,
    "stratumV2ChannelType": "extended", "stratumV2AuthorityPubkey": "", "stratumV2RequireAuth": False,
}


def base_info(board):
    info = {
        "power": 18.8, "voltage": 5100.0, "current": 3700.0, "temp": 41.0, "temp2": -1, "vrTemp": 50.0,
        "maxPower": 25, "nominalVoltage": 5, "hashRate": 1211.0, "hashRate_1m": 1205.0, "hashRate_10m": 1198.0,
        "hashRate_1h": 1190.0, "expectedHashrate": 1224.0, "errorPercentage": 0.31, "bestDiff": 238214491,
        "bestSessionDiff": 21212121, "cpuUsage": 11.0, "freeHeap": 8100000, "freeHeapInternal": 120000,
        "freeHeapSpiram": 7980000, "minFreeHeap": 7000000, "maxAllocHeap": 90000, "coreVoltage": 1200,
        "coreVoltageActual": 1198, "hostname": "bitair-demo", "macAddr": "02:00:00:00:00:01", "ssid": "demo-wifi",
        "ipv4": "192.0.2.50", "ipv6": "", "wifiStatus": "Connected!", "wifiRSSI": -48, "apEnabled": 0,
        "sharesAccepted": 1532, "sharesRejected": 2, "sharesPending": 0,
        "sharesRejectedReasons": [{"message": "Above target", "count": 2}],
        "uptimeSeconds": 0, "totalUptimeSeconds": 987654, "totalHashes": 456789012345, "totalLog2Work": 52.1,
        "smallCoreCount": 2040, "ASICModel": "BM1370", "primaryPoolIndex": 0, "secondaryPoolIndex": 1,
        "pools": [dict(POOL, id=0), dict(POOL, id=1, stratumURL="backup.example.invalid")],
        "stratumProtocol": "SV1", "stratumURL": "pool.example.invalid", "stratumPort": 3333,
        "stratumUser": "demo.worker", "poolDifficulty": 1000, "responseTime": 21.5, "responseShareBatch": 1,
        "isUsingFallbackStratum": 0, "poolConnectionInfo": "IPv4", "frequency": 600, "actualFrequency": 600,
        "version": "v2.15.4-air.1", "axeOSVersion": "v2.15.4-air.1", "idfVersion": "v6.0.2",
        "resetReason": "Power-on reset", "boardVersion": board, "display": "NONE", "rotation": 0,
        "invertscreen": 0, "displayTimeout": -1, "autofanspeed": 1, "isPSRAMAvailable": 1, "overclockEnabled": 0,
        "useCustomWWW": 0, "runningPartition": "ota_0", "minFanSpeed": 25, "fanspeed": 55.6, "manualFanSpeed": 70,
        "temptarget": 55, "statsFrequency": 30, "fanrpm": 0, "fan2rpm": 0, "overheat_mode": 0, "statsLimit": 720,
        "partitions": [], "blockHeight": 925000, "scriptsig": "demo", "networkDifficulty": 155970000000000,
        "blockSignals": [], "hashrateMonitor": {"asics": [{"total": 1211.0, "domains": [302.1, 301.5, 304.2, 303.2],
                                                            "errorCount": 3}], "hashrate": 1211.0},
        "blockFound": 0, "showNewBlock": False, "coinbaseOutputs": [], "coinbaseValueTotalSatoshis": 0,
        "miningPaused": False, "workReceived": 42,
    }
    return info


def bitair_info(heatbit_on, configured):
    return {
        "purifierFanMode": "auto", "purifierManualFanPercent": 56, "purifierInputMode": "auto",
        "purifierInputDuty": 74.0, "purifierInputPeriodUs": 50.0, "purifierOffState": "none", "purifierOffPaused": 0,
        "chipLockState": "unlocked", "chipLockReason": "none", "chipLocked": 0, "chipSecureBoot": 0,
        "chipFlashEncryption": 0, "chipNvsKey": 0, "chipNvsKeyBlock": -1, "chipNvsState": "plain",
        "chipLockMessage": "Chip unlocked: Secure Boot and Flash Encryption are off.", "chipLockBlocksMining": 0,
        "chipLockBlocksUpdates": 0,
        "fanDutyReg": 35, "fanPercent": 55.6,
        "fanMaxPercent": 74.6, "fanOverride": "none", "fanTach": 0, "airSensorOk": 1, "airCO2": 642,
        "airTVOC": 0.184, "airCH2O": 0.012, "airQuality": "moderate", "roomTemp": 21.4, "roomHumidity": 41.0,
        "ledBrightness": 80, "nightMode": 0, "inputVoltageVbus": 15.02,
        "filterLifeHours": 4380, "filterUsedHours": 1312.4, "filterRemainingPercent": 70.0,
        "ocPreset": "stock", "ocPresetActive": "stock", "ocPowerLimit": 28, "ocAutoStepDown": 1,
        "ocChipLimitC": 67, "ocChipRecoverC": 62, "ocVrLimitC": 80,
        "weatherPlace": "", "weatherLat": 0.0, "weatherLon": 0.0, "unitTemp": "c", "unitWind": "kmh",
        "heatbitLink": 1 if heatbit_on else 0, "heatbitPoolSync": 1, "heatbitMqtt": 1, "heatbitReportedVersion": "",
        "heatbitWorkMode": "heater", "heatbitPower": 1, "heatbitIdentity": 1,
        "heatbitConfigured": 1 if configured else 0, "heatbitMqttConfigured": 1 if configured else 0,
        "heatbitConnected": 1 if heatbit_on else 0, "heatbitMqttConnected": 1 if heatbit_on else 0,
        "heatbitStatus": "connected" if heatbit_on else "disabled", "heatbitLastError": "", "heatbitLastErrorAgeS": -1,
        "heatbitLastCommand": "fan_mode=auto -> ok" if heatbit_on else "",
        "heatbitLastCommandAgeS": 125 if heatbit_on else -1, "heatbitLastSyncAgeS": 12 if heatbit_on else -1,
        "heatbitConfigInfoHttp": 200 if heatbit_on else 0, "heatbitUpdateInfoHttp": 200 if heatbit_on else 0,
        "heatbitAppPoolUrl": "stratum+tcp://pool.example.invalid:3333" if heatbit_on else "",
        "heatbitAppPoolUser": "demo.worker" if heatbit_on else "", "heatbitAppPsuPowerLimit": -1,
        "heatbitPoolState": "", "heatbitRestartRequired": 0,
    }


PRESETS = {
    "presets": [
        {"id": "stock", "label": "Stock", "frequency": 600, "coreVoltage": 1200, "minFanMode": "silent",
         "expectedPowerW": 20.0, "expectedHashrate": 1224, "beyondSpec": False, "expectedCoreW": 16.5, "expectedInputA": 1.54},
        {"id": "performance", "label": "Performance", "frequency": 650, "coreVoltage": 1200, "minFanMode": "silent",
         "expectedPowerW": 21.3, "expectedHashrate": 1326, "beyondSpec": False, "expectedCoreW": 17.9, "expectedInputA": 1.66},
        {"id": "max", "label": "Max", "frequency": 675, "coreVoltage": 1225, "minFanMode": "silent",
         "expectedPowerW": 22.6, "expectedHashrate": 1377, "beyondSpec": True, "expectedCoreW": 19.4, "expectedInputA": 1.79},
    ],
    "specPowerW": 25, "specChipW": 17, "stepDownChipTemp": 67, "stepDownVrTemp": 80, "powerLimitMax": 30,
    "stepDownChipMin": 45, "stepDownRecoverMarginC": 5, "stepDownMhz": 25, "stepDownFloorMhz": 400,
    "stepDownRecheckS": 60, "stepDownRecoverS": 300,
    "presetTargetA": 1.8, "inputLimitDefaultA": 2.0, "inputLimitMaxA": 2.25, "inputTripA": 2.5,
}


THERMAL_CAP = 0.0
CURVE = [(525, 1175), (600, 1200), (650, 1200), (675, 1225)]


def curve_mv(f):
    """Measured voltage curve like bitair_curve_mv()."""
    if f <= CURVE[0][0]:
        return CURVE[0][1]
    for (f0, v0), (f1, v1) in zip(CURVE, CURVE[1:]):
        if f <= f1:
            return int(5 * round((v0 + (f - f0) / (f1 - f0) * (v1 - v0)) / 5))
    return int(5 * round((1225 + (f - 675)) / 5))


def thermal_fields(info):
    """Gradual thermal step-down (bitair_thermal_update), simplified: a cap from --thermal-limit,
    or 25 MHz below the setting while the chip is at or over ocChipLimitC."""
    f, mv = float(info.get("frequency", 600)), int(info.get("coreVoltage", 1200))
    cap = float(THERMAL_CAP or 0)
    limit = int(info.get("ocChipLimitC", 67))
    if not cap and info.get("temp", 41) >= limit:
        cap = max(400.0, f - 25)
    on = info.get("ocAutoStepDown", 1) == 1 and 0 < cap < f
    eff = cap if on else f
    return {
        "ocChipRecoverC": limit - 5, "thermalLimitMhz": cap if on else 0, "thermalLimitReason": "chip-temp" if on else "none",
        "thermalLimitAtFloor": 1 if on and cap <= 400 else 0, "thermalLimitSteps": 1 if on else 0,
        "thermalLimitReleases": 0, "thermalLimitAgeS": 95 if on else -1,
        "frequencyLimitMhz": eff if on else 0, "frequencyLimitReason": "chip-temp" if on else "none",
        "frequencyEffective": eff, "coreVoltageEffective": min(mv, curve_mv(eff)) if on else mv,
    }


def power_fields(info):
    """Input power estimate like main/bitair/bitair_power.c (f * V^2 from the stock point)."""
    th = thermal_fields(info)
    f, mv = float(th["frequencyEffective"]), float(th["coreVoltageEffective"])
    core = 13.8 * (f / 600) * (mv / 1150) ** 2 * random.uniform(0.98, 1.02)
    p_in = core / 0.85 / 0.90 + 1.5
    vbus = 15.0
    limit = info.get("inputCurrentLimitMa", 2000) / 1000
    return {
        "inputEstimateValid": 1, "inputPowerEstimate": round(p_in, 2), "inputCurrentEstimate": round(p_in / vbus, 3),
        "inputPowerEstimateRaw": round(p_in, 2), "inputCurrentEstimateRaw": round(p_in / vbus, 3),
        "inputEstimateVbus": vbus, "inputEstimateVbusAssumed": 0, "corePowerMeasured": round(core, 2),
        "inputCurrentLimit": limit, "inputCurrentLimitMa": int(limit * 1000), "inputCurrentLimitDefault": 2.0,
        "inputCurrentLimitSpec": 2.0, "inputCurrentLimitMax": 2.25, "inputCurrentTrip": 2.5, "inputFuseRating": 3.0,
        "powerLimiterState": "ok", "powerLimiterFreqCap": 0, **th,
        "powerLimiterPaused": 0, "powerLimiterStepDowns": 0, "powerLimiterTrips": 0, "powerLimiterLastEvent": "none",
        "powerLimiterLastReason": "none", "powerLimiterLastEventAgeS": -1, "powerLimiterHoldoffS": 0,
        "power": round(core + 5, 2),
    }


OTA = {
    "projectName": "AxeAir", "updateRepo": "vortexopenclaw/axeair", "updateRepoDefault": "vortexopenclaw/axeair",
    "otaTarget": "ota_1", "otaTargetHoldsStock": 1, "otaTargetVersion": "0.0.38", "otaStockFallback": "factory",
    "otaPolicy": "replace-stock-ack-required", "stockSlot": "ota_1", "stockVersion": "0.0.38",
    "otaTrialState": "none", "otaTrialVersion": "", "otaTrialPrev": "", "otaTrialReason": "", "otaTrialCrashes": 0,
    "otaTrialHealthyS": 0, "otaTrialHoldS": 600, "otaTrialDeadlineS": -1,
}
OTA_SLOTS = [
    {"label": "factory", "kind": "stock", "project": "bitair-miner", "version": "0.0.30", "verified": True,
     "running": False, "otaTarget": False},
    {"label": "ota_0", "kind": "ours", "project": "esp-miner", "version": "v2.15.4-air.1", "verified": True,
     "running": True, "otaTarget": False},
    {"label": "ota_1", "kind": "stock", "project": "bitair-miner", "version": "0.0.38", "verified": True,
     "running": False, "otaTarget": True},
]


def history():
    n = 720
    co2, tvoc, temp, rh, fan = [], [], [], [], []
    for i in range(n):
        t = i / n
        co2.append(round(520 + 260 * math.exp(-((t - 0.62) ** 2) / 0.01) + 40 * math.sin(t * 20)))
        tvoc.append(round(0.09 + 0.35 * math.exp(-((t - 0.64) ** 2) / 0.006) + 0.02 * math.sin(t * 31), 3))
        temp.append(round(20.5 + 1.5 * math.sin(t * 6.28), 1))
        rh.append(round(42 + 4 * math.cos(t * 6.28), 1))
        fan.append(56 if 0.55 < t < 0.75 else 37)
    return {"intervalS": 120, "count": n, "co2": co2, "tvoc": tvoc, "temp": temp, "rh": rh, "fan": fan,
            "lastAgeS": 35}


class State:
    def __init__(self, board, heatbit_on, configured):
        self.info = base_info(board)
        self.bitair = board == "bitair"
        if self.bitair:
            self.info.update(bitair_info(heatbit_on, configured))
            self.info.update(OTA)
            self.info["inputCurrentLimitMa"] = 2000
        empty = not configured
        self.endpoints = {
            "heatbitApiUrl": "" if empty else "https://api.example.invalid",
            "heatbitMetricsPath": "" if empty else "/v1/metrics/",
            "heatbitPoolConfigPath": "" if empty else "/v1/pool-config/",
            "heatbitWsUrl": "" if empty else "wss://api.example.invalid:8443/ws/device",
            "heatbitMqttHost": "" if empty else "mqtt.example.invalid",
            "heatbitMqttPort": 0 if empty else 1883,
            "heatbitMqttTelemetryTopic": "" if empty else "things/%s/up",
            "heatbitMqttCommandsTopic": "" if empty else "things/%s/down",
        }


class Handler(BaseHTTPRequestHandler):
    state: "State" = None  # type: ignore[assignment]

    def log_message(self, format, *args):  # noqa: A002
        pass

    def send_json(self, obj, status=200):
        body = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = urlparse(self.path).path
        st = self.state
        if path == "/api/system/info":
            info = dict(st.info)
            info["uptimeSeconds"] = int(time.time() - START) + 3600
            info["hashRate"] = round(info.get("frequency", 600) * 2.0 + random.uniform(-25, 25), 1)
            if st.bitair:
                info.update(power_fields(info))
            return self.send_json(info)
        if path == "/api/system/asic":
            asic = {"ASICModel": "BM1370", "asicCount": 1, "hashDomains": 4}
            if st.bitair:
                # Bitair model and lists (asic_settings.c, bitair_logic.h BITAIR_FREQUENCY_OPTIONS / BITAIR_VOLTAGE_OPTIONS)
                asic.update({"deviceModel": "Bitair", "swarmColor": "teal",
                             "defaultFrequency": 600, "frequencyOptions": [400, 450, 500, 525, 550, 575, 600, 625, 650, 675],
                             "defaultVoltage": 1200, "voltageOptions": [1150, 1175, 1200, 1225, 1250]})
            else:
                # Other boards keep their family name and colour (a Gamma here, like system.service.ts).
                asic.update({"deviceModel": "Gamma", "swarmColor": "purple",
                             "defaultFrequency": 525, "frequencyOptions": [400, 490, 525, 550, 600, 625, 690],
                             "defaultVoltage": 1150, "voltageOptions": [1000, 1060, 1100, 1150, 1200, 1250]})
            return self.send_json(asic)
        if path == "/api/system/statistics":
            now = int((time.time() - START) * 1000) + 3600_000
            cols = ["hashrate", "power", "asicTemp", "fanSpeed", "timestamp"]
            rows = [[1200 + 10 * math.sin(i / 3), 18.6 + 0.3 * math.sin(i / 5), 41.0, 55.6, now - (60 - i) * 30000]
                    for i in range(60)]
            return self.send_json({"currentTimestamp": now, "labels": cols, "statistics": rows})
        if path == "/api/system/scoreboard":
            return self.send_json([])
        if path.startswith("/api/bitair/") and st.bitair:
            what = path[len("/api/bitair/"):]
            if what == "history":
                return self.send_json(history())
            if what == "presets":
                return self.send_json(PRESETS)
            if what == "power":
                return self.send_json(dict(power_fields(st.info), effVr=0.85, effBuck=0.90, overheadW=1.5,
                                           vbusFallbackV=12.0, presetTargetA=1.8, events=[]))
            if what == "ota":
                return self.send_json(dict(OTA, slots=OTA_SLOTS))
            if what == "heatbit":
                return self.send_json(dict(st.endpoints, heatbitConfigured=st.info.get("heatbitConfigured", 0),
                                           heatbitMqttConfigured=st.info.get("heatbitMqttConfigured", 0),
                                           heatbitEndpointsEditableS=600, heatbitDetectState="saved",
                                           heatbitDetectSource="factory 0.0.30", heatbitDetectFields=8))
        if path.startswith("/api/theme"):
            return self.send_json({"colorScheme": "dark", "primaryColor": "#F80421"})
        self.send_json({"error": "not found"}, 404)

    def do_PATCH(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length) or b"{}")
        st = self.state
        if st.bitair and "ocPreset" in body:
            # Same rule as bitair_validate_patch: only the table ids or custom
            # (quiet was removed and is refused), and Max needs the acknowledgement.
            ids = {p["id"]: p for p in PRESETS["presets"]}
            pid = body["ocPreset"]
            ack = body.get("ocBeyondSpecAck") in (1, True)
            if not isinstance(pid, str) or (pid != "custom" and pid not in ids) or \
                    (pid in ids and ids[pid]["beyondSpec"] and not ack):
                self.send_json({"error": "invalid ocPreset"}, 400)
                return
        for k, v in body.items():
            if k in st.endpoints:
                st.endpoints[k] = v
            elif k not in ("ocBeyondSpecAck",):
                st.info[k] = v
        if st.bitair and "purifierFanMode" in body:
            # Purifier Off pauses mining (cooldown at Light, then fan off): docs/air.md
            off = body["purifierFanMode"] == "off"
            st.info["purifierOffState"] = "cooldown" if off else "none"
            st.info["purifierOffPaused"] = 1 if off else 0
            st.info["miningPaused"] = off
            st.info["fanOverride"] = "off-cooldown" if off else "none"
        if st.bitair and "ocPreset" in body:
            st.info["ocPresetActive"] = body["ocPreset"]
            for p in PRESETS["presets"]:
                if p["id"] == body["ocPreset"]:
                    st.info["frequency"], st.info["coreVoltage"] = p["frequency"], p["coreVoltage"]
        self.send_response(200)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_POST(self):
        self.send_json({"message": "ok (mock)"})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8099)
    ap.add_argument("--board", default="bitair")
    ap.add_argument("--heatbit-off", action="store_true")
    ap.add_argument("--unconfigured", action="store_true")
    ap.add_argument("--thermal-limit", type=float, default=0, help="simulate a thermal step-down cap (MHz)")
    a = ap.parse_args()
    global THERMAL_CAP
    THERMAL_CAP = a.thermal_limit
    Handler.state = State(a.board, not a.heatbit_off, not a.unconfigured)
    print(f"mock API on http://127.0.0.1:{a.port} (board {a.board})", flush=True)
    ThreadingHTTPServer(("127.0.0.1", a.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
