import { HttpClient, HttpEvent, HttpHeaders } from '@angular/common/http';
import { Injectable } from '@angular/core';
import { Observable, of, timeout } from 'rxjs';
import { environment } from 'src/environments/environment';
import { BitairHistory, BitairPower, BitairPresets, HeatbitEndpoints } from './bitair.models';

export interface BitairOtaSlot {
  label: string;
  kind: 'stock' | 'ours' | 'other' | 'empty';
  project: string;
  version: string;
  verified: boolean;
  running: boolean;
  otaTarget: boolean;
}

// GET /api/bitair/ota (docs/updates.md)
export interface BitairOtaStatus {
  slots: BitairOtaSlot[];
  projectName: string;
  updateRepo: string;
  otaTarget: string;
  otaTargetHoldsStock: number;
  otaTargetVersion: string;
  otaStockFallback: string;
  otaPolicy: 'ok' | 'replace-stock-ack-required' | 'only-stock-copy' | 'bad-target';
  stockSlot: string;
  stockVersion: string;
  otaTrialState?: string;
}

// GET /api/bitair/ota/github: install of a release, downloaded by the device
export type GithubInstallState = 'idle' | 'starting' | 'checksums' | 'downloading' | 'verifying' | 'rebooting' | 'failed';

export interface GithubInstallStatus {
  state: GithubInstallState;
  tag: string;
  error: string;
  received: number;
  total: number;
  percent: number;
  busy: boolean;
}

const API_TIMEOUT = 15000;

// Same numbers as main/bitair/bitair_logic.c (estimates, see docs/power-safety.md).
export const MOCK_PRESETS: BitairPresets = {
  presets: [
    { id: 'quiet', label: 'Quiet', frequency: 525, coreVoltage: 1175, minFanMode: 'silent', expectedPowerW: 17.6, expectedHashrate: 1071, beyondSpec: false, expectedCoreW: 13.9, expectedInputA: 1.31 },
    { id: 'stock', label: 'Stock', frequency: 600, coreVoltage: 1200, minFanMode: 'silent', expectedPowerW: 20.0, expectedHashrate: 1224, beyondSpec: false, expectedCoreW: 16.5, expectedInputA: 1.54 },
    { id: 'performance', label: 'Performance', frequency: 650, coreVoltage: 1200, minFanMode: 'silent', expectedPowerW: 21.3, expectedHashrate: 1326, beyondSpec: false, expectedCoreW: 17.9, expectedInputA: 1.66 },
    { id: 'max', label: 'Max', frequency: 675, coreVoltage: 1225, minFanMode: 'silent', expectedPowerW: 22.6, expectedHashrate: 1377, beyondSpec: true, expectedCoreW: 19.4, expectedInputA: 1.79 },
  ],
  specPowerW: 25,
  specChipW: 17,
  stepDownChipTemp: 67,
  stepDownChipMin: 45,
  stepDownVrTemp: 80,
  stepDownRecoverMarginC: 5,
  stepDownMhz: 25,
  stepDownFloorMhz: 400,
  stepDownRecheckS: 60,
  stepDownRecoverS: 300,
  powerLimitMax: 30,
  presetTargetA: 1.8,
  inputLimitDefaultA: 2.0,
  inputLimitMaxA: 2.25,
  inputTripA: 2.5,
};

// Bitair endpoints (GET /api/bitair/*) and PATCH /api/system for Bitair settings.
@Injectable({ providedIn: 'root' })
export class BitairApiService {
  constructor(private http: HttpClient) {}

  public update(settings: Record<string, unknown>, uri: string = ''): Observable<unknown> {
    if (environment.mock) {
      return of(null);
    }
    return this.http.patch(`${uri}/api/system`, settings).pipe(timeout(API_TIMEOUT));
  }

  public presets(uri: string = ''): Observable<BitairPresets> {
    if (environment.mock) {
      return of(MOCK_PRESETS);
    }
    return this.http.get<BitairPresets>(`${uri}/api/bitair/presets`).pipe(timeout(API_TIMEOUT));
  }

  public history(uri: string = ''): Observable<BitairHistory> {
    if (environment.mock) {
      return of({ intervalS: 120, count: 0 });
    }
    return this.http.get<BitairHistory>(`${uri}/api/bitair/history`).pipe(timeout(API_TIMEOUT));
  }

  public power(uri: string = ''): Observable<BitairPower> {
    return this.http.get<BitairPower>(`${uri}/api/bitair/power`).pipe(timeout(API_TIMEOUT));
  }

  public powerClear(uri: string = ''): Observable<{ message: string }> {
    return this.http.post<{ message: string }>(`${uri}/api/bitair/power-clear`, {}).pipe(timeout(API_TIMEOUT));
  }

  public otaStatus(uri: string = ''): Observable<BitairOtaStatus> {
    return this.http.get<BitairOtaStatus>(`${uri}/api/bitair/ota`).pipe(timeout(API_TIMEOUT));
  }

  public returnToStock(uri: string = ''): Observable<{ message: string }> {
    return this.http.post<{ message: string }>(`${uri}/api/bitair/return-to-stock`, { confirm: 'return-to-stock' })
      .pipe(timeout(API_TIMEOUT));
  }

  // POST /api/system/OTA with the browser-verified checksum; the firmware
  // checks it again and refuses a stock-copy replacement without replaceStock.
  public uploadFirmware(blob: Blob, opts: { sha256?: string; replaceStock?: boolean }, uri: string = ''): Observable<HttpEvent<string>> {
    let headers = new HttpHeaders({ 'Content-Type': 'application/octet-stream' });
    if (opts.sha256) {
      headers = headers.set('X-Image-SHA256', opts.sha256);
    }
    const q = opts.replaceStock ? '?replaceStock=1' : '';
    return this.http.post(`${uri}/api/system/OTA${q}`, blob, {
      headers, reportProgress: true, observe: 'events', responseType: 'text',
    });
  }

  // The device downloads SHA256SUMS and esp-miner.bin of `tag` from the
  // configured update repository and installs it with the upload checks.
  public installFromGithub(tag: string, replaceStock: boolean, uri: string = ''): Observable<{ message: string }> {
    return this.http.post<{ message: string }>(`${uri}/api/bitair/ota/github`, { tag, replaceStock })
      .pipe(timeout(API_TIMEOUT));
  }

  public githubInstallStatus(uri: string = ''): Observable<GithubInstallStatus> {
    return this.http.get<GithubInstallStatus>(`${uri}/api/bitair/ota/github`).pipe(timeout(5000));
  }

  public heatbitEndpoints(uri: string = ''): Observable<HeatbitEndpoints> {
    if (environment.mock) {
      return of({
        heatbitApiUrl: '', heatbitMetricsPath: '', heatbitPoolConfigPath: '', heatbitWsUrl: '',
        heatbitMqttHost: '', heatbitMqttPort: 0, heatbitMqttTelemetryTopic: '', heatbitMqttCommandsTopic: '',
        heatbitConfigured: 0, heatbitMqttConfigured: 0,
      });
    }
    return this.http.get<HeatbitEndpoints>(`${uri}/api/bitair/heatbit`).pipe(timeout(API_TIMEOUT));
  }

  // Finds the endpoints in the stock Heatbit firmware on the unit again. The
  // device scans in the background: poll heatbitEndpoints() for the result.
  public heatbitDetect(uri: string = ''): Observable<{ message: string }> {
    return this.http.post<{ message: string }>(`${uri}/api/bitair/heatbit/detect`, {}).pipe(timeout(API_TIMEOUT));
  }
}
