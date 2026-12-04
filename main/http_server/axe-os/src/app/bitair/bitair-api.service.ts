import { HttpClient } from '@angular/common/http';
import { Injectable } from '@angular/core';
import { Observable, of, timeout } from 'rxjs';
import { environment } from 'src/environments/environment';
import { BitairHistory, BitairPresets, HeatbitEndpoints } from './bitair.models';

const API_TIMEOUT = 15000;

const MOCK_PRESETS: BitairPresets = {
  presets: [
    { id: 'quiet', label: 'Quiet', frequency: 525, coreVoltage: 1100, minFanMode: 'silent', expectedPowerW: 15, expectedHashrate: 1071, beyondSpec: false },
    { id: 'stock', label: 'Stock', frequency: 600, coreVoltage: 1150, minFanMode: 'silent', expectedPowerW: 18.8, expectedHashrate: 1224, beyondSpec: false },
    { id: 'performance', label: 'Performance', frequency: 650, coreVoltage: 1200, minFanMode: 'auto', expectedPowerW: 22.2, expectedHashrate: 1326, beyondSpec: false },
    { id: 'max', label: 'Max', frequency: 700, coreVoltage: 1250, minFanMode: 'turbo', expectedPowerW: 25.9, expectedHashrate: 1428, beyondSpec: true },
  ],
  specPowerW: 25,
  stepDownChipTemp: 67,
  stepDownVrTemp: 80,
  powerLimitMax: 30,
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
}
