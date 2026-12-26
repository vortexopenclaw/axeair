// Bitair (purifier board) fields and helpers. The firmware adds these fields
// to /api/system/info on Bitair boards only, so every one is optional here.
import type { NgModel } from '@angular/forms';
import { SystemInfo as ISystemInfo } from 'src/app/generated/models';

export type PurifierFanMode = 'off' | 'silent' | 'auto' | 'turbo' | 'manual' | 'autotemp';
export type AirQuality = 'good' | 'moderate' | 'fair' | 'poor' | 'unknown';
export type PresetId = 'stock' | 'performance' | 'max' | 'custom';

export interface BitairFields {
  purifierFanMode?: PurifierFanMode;
  purifierManualFanPercent?: number;
  purifierInputMode?: string;
  purifierInputDuty?: number;
  purifierOffState?: 'none' | 'cooldown' | 'off';
  purifierOffPaused?: number;
  miningStartIssue?: string;    // why the mining chip didn't start, '' when fine
  fanPercent?: number;
  fanMaxPercent?: number;
  fanOverride?: string;
  airSensorOk?: number;
  airCO2?: number;
  airTVOC?: number;
  airCH2O?: number;
  airQuality?: AirQuality;
  roomTemp?: number;
  roomHumidity?: number;
  ledBrightness?: number;
  nightMode?: number;
  inputVoltageVbus?: number;
  filterLifeHours?: number;
  filterUsedHours?: number;
  filterRemainingPercent?: number;
  ocPreset?: PresetId;
  ocPresetActive?: PresetId;
  ocPowerLimit?: number;
  ocAutoStepDown?: number;
  ocChipLimitC?: number;        // thermal step-down chip limit, lower only (45..67)
  ocChipRecoverC?: number;
  ocVrLimitC?: number;
  // Gradual thermal step-down (runtime cap, docs/power-safety.md)
  thermalLimitMhz?: number;     // 0 = none
  thermalLimitReason?: string;  // chip-temp | vr-temp | none
  thermalLimitAtFloor?: number;
  thermalLimitSteps?: number;
  thermalLimitReleases?: number;
  thermalLimitAgeS?: number;
  // Lowest of the thermal and fuse limiter caps, and what set it
  frequencyLimitMhz?: number;   // 0 = not limited
  frequencyLimitReason?: string; // chip-temp | vr-temp | input-current | core-power | trip | sensor | none
  weatherPlace?: string;
  weatherLat?: number;
  weatherLon?: number;
  unitTemp?: 'c' | 'f';
  unitWind?: 'kmh' | 'mph';
  heatbitLink?: number;
  heatbitPoolSync?: number;
  heatbitMqtt?: number;
  heatbitReportedVersion?: string;
  heatbitWorkMode?: string;
  heatbitPower?: number;
  heatbitIdentity?: number;
  heatbitConfigured?: number;
  heatbitConnected?: number;
  heatbitMqttConnected?: number;
  heatbitStatus?: string;
  heatbitLastError?: string;
  heatbitLastErrorAgeS?: number;
  heatbitLastCommand?: string;
  heatbitLastCommandAgeS?: number;
  heatbitAppPoolUrl?: string;
  heatbitAppPoolUser?: string;
  heatbitPoolState?: string;
  heatbitRestartRequired?: number;
  // Fork name and updates (docs/updates.md, docs/naming.md)
  projectName?: string;
  updateRepo?: string;
  updateRepoDefault?: string;
  otaTrialState?: 'none' | 'trial' | 'committed' | 'rolled-back' | 'not-booted';
  otaTrialVersion?: string;
  otaTrialPrev?: string;
  otaTrialReason?: string;
  otaTrialCrashes?: number;
  otaTrialHealthyS?: number;
  otaTrialHoldS?: number;
  otaTrialDeadlineS?: number;
  otaTarget?: string;
  otaTargetHoldsStock?: number;
  otaTargetVersion?: string;
  otaStockFallback?: string;
  otaPolicy?: string;
  stockSlot?: string;
  stockVersion?: string;
  // Fuse-safe input power limiting (docs/power-safety.md)
  inputEstimateValid?: number;
  inputPowerEstimate?: number;
  inputCurrentEstimate?: number;
  inputPowerEstimateRaw?: number;
  inputCurrentEstimateRaw?: number;
  inputEstimateVbus?: number;
  inputEstimateVbusAssumed?: number;
  corePowerMeasured?: number;
  inputCurrentLimit?: number;
  inputCurrentLimitMa?: number;
  inputCurrentLimitDefault?: number;
  inputCurrentLimitSpec?: number;
  inputCurrentLimitMax?: number;
  inputCurrentTrip?: number;
  inputFuseRating?: number;
  powerLimiterState?: PowerLimiterState;
  frequencyEffective?: number;
  coreVoltageEffective?: number;
  powerLimiterFreqCap?: number;
  powerLimiterPaused?: number;
  powerLimiterStepDowns?: number;
  powerLimiterTrips?: number;
  powerLimiterLastEvent?: string;
  powerLimiterLastReason?: string;
  powerLimiterLastEventAgeS?: number;
  powerLimiterHoldoffS?: number;
  // Chip lock state read at boot (docs/chip-lock.md)
  chipLockState?: 'unlocked' | 'locked' | 'nvs-encrypted';
  chipLockReason?: string;      // none | secure-boot | flash-encryption | nvs-key | nvs-encrypted
  chipLockMessage?: string;
  chipLocked?: number;
  chipSecureBoot?: number;
  chipFlashEncryption?: number;
  chipNvsKey?: number;          // an eFuse key block holds an NVS (HMAC) key
  chipNvsKeyBlock?: number;
  chipNvsState?: 'empty' | 'plain' | 'encrypted' | 'unknown';
  chipLockBlocksMining?: number;
  chipLockBlocksUpdates?: number;
}

export type PowerLimiterState = 'idle' | 'startup' | 'ok' | 'limiting' | 'tripped' | 'sensor-fallback' | 'latched';

export interface BitairPowerEvent {
  event: string;
  reason: string;
  inputCurrent: number;
  frequency: number;
  ageS: number;
}

export interface BitairPower extends BitairFields {
  effVr: number;
  effBuck: number;
  overheadW: number;
  vbusFallbackV: number;
  presetTargetA: number;
  events: BitairPowerEvent[];
}

export function isBitairBoard(info?: Partial<BitairInfo> | null): boolean {
  return !!info && info.boardVersion === 'bitair';
}

export function limiterLabel(state?: string): string {
  switch (state) {
    case 'idle': return 'Idle (not mining)';
    case 'startup': return 'Starting (grace period)';
    case 'ok': return 'Within limits';
    case 'limiting': return 'Limiting frequency';
    case 'tripped': return 'Tripped';
    case 'sensor-fallback': return 'Sensor fallback (Stock limits)';
    case 'latched': return 'Stopped after repeated trips';
    default: return state ?? 'Unknown';
  }
}

// Purifier Off pauses mining (docs/air.md). Empty when not paused by Off.
export function purifierOffLabel(info?: Partial<BitairInfo> | null): string {
  if (!info || info.purifierOffPaused !== 1) return '';
  return 'Mining paused (purifier off)';
}

export function purifierOffDetail(info?: Partial<BitairInfo> | null): string {
  if (!info || info.purifierOffPaused !== 1) return '';
  return info.purifierOffState === 'cooldown' ? 'Fan at Light while the chip cools' : 'Fan off';
}

export function frequencyLimitReasonLabel(reason?: string): string {
  switch (reason) {
    case 'chip-temp': return 'chip temp';
    case 'vr-temp': return 'regulator temp';
    case 'input-current': return 'input current';
    case 'core-power': return 'core power';
    case 'trip': return 'power trip';
    case 'sensor': return 'sensor fallback';
    default: return reason ?? '';
  }
}

// 'Limited to 625 MHz (chip temp)', or '' when the setting runs unlimited.
export function frequencyLimitLabel(info?: Partial<BitairInfo> | null): string {
  if (!info) return '';
  const mhz = info.frequencyLimitMhz ?? 0;
  if (!(mhz > 0) || !info.frequencyLimitReason || info.frequencyLimitReason === 'none') return '';
  return `Limited to ${Math.round(mhz * 10) / 10} MHz (${frequencyLimitReasonLabel(info.frequencyLimitReason)})`;
}

// True when the firmware found Secure Boot, Flash Encryption or an NVS
// encryption key in the eFuses and kept mining and the app link off.
export function chipLocked(info?: Partial<BitairInfo> | null): boolean {
  return !!info && info.chipLocked === 1;
}

export function chipLockLabel(info?: Partial<BitairInfo> | null): string {
  if (!info || info.chipLockState === undefined) return 'Unknown';
  return info.chipLocked === 1 ? 'Locked' : 'Unlocked';
}

export function chipNvsLabel(state?: string): string {
  switch (state) {
    case 'plain': return 'Not encrypted';
    case 'empty': return 'Empty';
    case 'encrypted': return 'Encrypted';
    default: return 'Unknown';
  }
}

export function limiterAlert(info?: Partial<BitairInfo> | null): boolean {
  return !!info && (info.powerLimiterState === 'tripped' || info.powerLimiterState === 'latched');
}

export type BitairInfo = ISystemInfo & BitairFields;

export interface BitairPreset {
  id: Exclude<PresetId, 'custom'>;
  label: string;
  frequency: number;
  coreVoltage: number;
  minFanMode: PurifierFanMode;
  expectedPowerW: number;
  expectedHashrate: number; // GH/s
  beyondSpec: boolean;
  expectedCoreW?: number;    // VOUT x IOUT with margin
  expectedInputA?: number;   // VBUS input current at 15 V with margin
}

export interface BitairPresets {
  presets: BitairPreset[];
  specPowerW: number;
  specChipW?: number;
  stepDownChipTemp: number;
  stepDownChipMin?: number;
  stepDownVrTemp: number;
  stepDownRecoverMarginC?: number;
  stepDownMhz?: number;
  stepDownFloorMhz?: number;
  stepDownRecheckS?: number;
  stepDownRecoverS?: number;
  powerLimitMax: number;
  presetTargetA?: number;
  inputLimitDefaultA?: number;
  inputLimitMaxA?: number;
  inputTripA?: number;
}

export interface BitairHistory {
  intervalS: number;
  count: number;
  lastAgeS?: number;
  co2?: (number | null)[];
  tvoc?: (number | null)[];
  temp?: (number | null)[];
  rh?: (number | null)[];
  fan?: number[];
}

export interface HeatbitEndpoints {
  heatbitApiUrl: string;
  heatbitMetricsPath: string;
  heatbitPoolConfigPath: string;
  heatbitWsUrl: string;
  heatbitMqttHost: string;
  heatbitMqttPort: number;
  heatbitMqttTelemetryTopic: string;
  heatbitMqttCommandsTopic: string;
  heatbitConfigured?: number;
  heatbitMqttConfigured?: number;
  // Seconds left to change them after the unit was plugged in, 0 = closed
  heatbitEndpointsEditableS?: number;
  // Finding the endpoints in the stock Heatbit firmware on the unit:
  // 'running', 'saved', 'kept', 'not found', 'no stock image', 'not needed', ...
  heatbitDetectState?: string;
  // Slot and stock version the values came from, e.g. 'factory 0.0.30'
  heatbitDetectSource?: string;
  heatbitDetectFields?: number;
}

export const FAN_MODES: { value: PurifierFanMode; label: string }[] = [
  { value: 'off', label: 'Off' },
  { value: 'silent', label: 'Light' },
  { value: 'auto', label: 'Medium' },
  { value: 'turbo', label: 'Turbo' },
  { value: 'manual', label: 'Manual' },
  { value: 'autotemp', label: 'Temp target' },
];

export const MANUAL_FAN_MAX = 75;

export function isBitair(info?: Partial<BitairInfo> | null): boolean {
  return !!info && info.boardVersion === 'bitair' && info.purifierFanMode !== undefined;
}

export function fanModeLabel(mode?: string): string {
  if (mode === 'unknown' || !mode) {
    return 'Unknown';
  }
  return FAN_MODES.find(m => m.value === mode)?.label ?? mode;
}

export function fanOverrideLabel(reason?: string): string {
  switch (reason) {
    case 'mining-min': return 'Light minimum while mining';
    case 'temp': return 'Turbo, ASIC at 65 °C or more';
    case 'temp-unknown': return 'Turbo, ASIC temperature unknown';
    case 'overheat': return 'Turbo, overheat protection';
    case 'preset-min': return 'Preset minimum';
    case 'power-trip': return 'Medium, input power trip';
    case 'off-cooldown': return 'Light, cooling down after Off';
    case 'none':
    case undefined:
    case '':
      return 'None';
    default: return reason;
  }
}

// Stock firmware thresholds.
export function airQuality(tvoc?: number, co2?: number): AirQuality {
  if (tvoc === undefined || co2 === undefined || tvoc < 0 || co2 < 0) {
    return 'unknown';
  }
  if (tvoc <= 0.299 && co2 <= 599) return 'good';
  if (tvoc > 1.2 || co2 > 1500) return 'poor';
  if (tvoc > 0.6 || co2 > 1000) return 'fair';
  return 'moderate';
}

export const QUALITY_LABEL: Record<AirQuality, string> = {
  good: 'Good',
  moderate: 'Moderate',
  fair: 'Fair',
  poor: 'Poor',
  unknown: 'No data',
};

export const QUALITY_TEXT: Record<AirQuality, string> = {
  good: 'The air in this room is clean.',
  moderate: 'Air quality is acceptable.',
  fair: 'Consider ventilating the room or raising the fan speed.',
  poor: 'Ventilate the room. Turbo cleans the air fastest.',
  unknown: 'Waiting for the air sensor.',
};

// Rating scale segments: [upper bound, quality]. The last bound is open.
export interface RatingScale {
  max: number;
  segments: { upTo: number; quality: AirQuality }[];
}

export const CO2_SCALE: RatingScale = {
  max: 2000,
  segments: [
    { upTo: 599, quality: 'good' },
    { upTo: 1000, quality: 'moderate' },
    { upTo: 1500, quality: 'fair' },
    { upTo: 2000, quality: 'poor' },
  ],
};

export const TVOC_SCALE: RatingScale = {
  max: 1.6,
  segments: [
    { upTo: 0.299, quality: 'good' },
    { upTo: 0.6, quality: 'moderate' },
    { upTo: 1.2, quality: 'fair' },
    { upTo: 1.6, quality: 'poor' },
  ],
};

export function ratingFor(scale: RatingScale, value?: number): AirQuality {
  if (value === undefined || value < 0) {
    return 'unknown';
  }
  for (const s of scale.segments) {
    if (value <= s.upTo) {
      return s.quality;
    }
  }
  return scale.segments[scale.segments.length - 1].quality;
}

// US AQI categories (EPA), used for the outdoor card.
export function usAqiCategory(aqi?: number | null): { label: string; quality: AirQuality } {
  if (aqi === undefined || aqi === null || aqi < 0) return { label: 'No data', quality: 'unknown' };
  if (aqi <= 50) return { label: 'Good', quality: 'good' };
  if (aqi <= 100) return { label: 'Moderate', quality: 'moderate' };
  if (aqi <= 150) return { label: 'Unhealthy for sensitive groups', quality: 'fair' };
  if (aqi <= 200) return { label: 'Unhealthy', quality: 'poor' };
  if (aqi <= 300) return { label: 'Very unhealthy', quality: 'poor' };
  return { label: 'Hazardous', quality: 'poor' };
}

export function celsiusTo(unit: 'c' | 'f' | undefined, c?: number | null): number | null {
  if (c === undefined || c === null) return null;
  return unit === 'f' ? c * 9 / 5 + 32 : c;
}

// Room temperature in the unit chosen on the Air page (unitTemp). '--' when unknown.
export function formatRoomTemp(info?: Partial<BitairInfo> | null): string {
  if (!info || (info.roomTemp ?? -1) <= -1) return '--';
  const v = celsiusTo(info.unitTemp, info.roomTemp);
  return v === null ? '--' : `${v.toFixed(1)} ${info.unitTemp === 'f' ? '°F' : '°C'}`;
}

// "3 min ago" style age for seconds, '' when unknown.
export function ageLabel(s?: number): string {
  if (s === undefined || s === null || s < 0) return '';
  if (s < 90) return `${Math.round(s)} s ago`;
  if (s < 5400) return `${Math.round(s / 60)} min ago`;
  if (s < 172800) return `${Math.round(s / 3600)} h ago`;
  return `${Math.round(s / 86400)} days ago`;
}

// Centred moving average over `window` points (odd), skipping gaps. A gap
// stays a gap.
export function smoothSeries(data: (number | null)[], window: number): (number | null)[] {
  const half = Math.max(0, Math.floor(window / 2));
  return data.map((v, i) => {
    if (v === null || v === undefined) return null;
    let sum = 0, n = 0;
    for (let k = i - half; k <= i + half; k++) {
      const x = data[k];
      if (x !== null && x !== undefined && Number.isFinite(x)) { sum += x; n++; }
    }
    return n ? sum / n : v;
  });
}

// Chart axis hints that keep at least `minSpan` around the data, so a steady
// reading doesn't fill the whole height.
export function chartSpan(data: (number | null)[], minSpan: number): { suggestedMin?: number; suggestedMax?: number } {
  const vals = data.filter((x): x is number => x !== null && x !== undefined && Number.isFinite(x));
  if (!vals.length) return {};
  const lo = Math.min(...vals), hi = Math.max(...vals);
  if (hi - lo >= minSpan) return {};
  const mid = (lo + hi) / 2;
  return { suggestedMin: Math.floor(mid - minSpan / 2), suggestedMax: Math.ceil(mid + minSpan / 2) };
}

// Dashboard Power card on a Bitair: the input estimate (what the fuse limiter
// protects), the measured core power, the input current limit in watts and
// the 15 V input (VBUS). -1 = unknown.
export interface BitairDashboardPower {
  inputW: number;
  coreW: number;
  limitW: number;
  vbus: number;
}

export function bitairDashboardPower(info?: Partial<BitairInfo> | null): BitairDashboardPower {
  const v = info?.inputEstimateVbus && info.inputEstimateVbus > 0 ? info.inputEstimateVbus : 15;
  const limitA = info?.inputCurrentLimit && info.inputCurrentLimit > 0 ? info.inputCurrentLimit : 2;
  return {
    inputW: info?.inputPowerEstimate ?? -1,
    coreW: info?.corePowerMeasured ?? -1,
    limitW: limitA * v,
    vbus: info?.inputVoltageVbus ?? -1,
  };
}

// Chip temperature where Auto Step-down starts (ocChipLimitC, default 67 C).
export function bitairChipLimitC(info?: Partial<BitairInfo> | null): number {
  return info?.ocChipLimitC && info.ocChipLimitC > 0 ? info.ocChipLimitC : 67;
}

// Beyond Heatbit's chip spec, the same rule as bitair_core_pair_beyond_spec()
// in bitair_logic.c: nominal core power (13.8 W at 600 MHz / 1150 mV, scaled
// by f * V^2) above the 17 W chip spec, or a frequency above Max (675 MHz).
// The Max preset is beyond spec by this rule. The firmware refuses such a
// manual pair without ocBeyondSpecAck.
export const BITAIR_REF_CORE_W = 13.8;
export const BITAIR_SPEC_CHIP_W = 17;
export const BITAIR_MAX_PRESET_MHZ = 675;
export function bitairNominalCoreW(mhz: number, mv: number): number {
  const k = Number(mv) / 1150;
  return BITAIR_REF_CORE_W * (Number(mhz) / 600) * k * k;
}
export function bitairPairBeyondSpec(mhz: number, mv: number): boolean {
  const f = Number(mhz), v = Number(mv);
  if (!(f > 0) || !(v > 0)) return false;
  if (f > BITAIR_MAX_PRESET_MHZ + 0.5) return true;
  return bitairNominalCoreW(f, v) > BITAIR_SPEC_CHIP_W;
}

// A failed save leaves the info value unchanged, so ngModel doesn't write it
// back to the checkbox by itself.
export function resetCheckbox(box: NgModel, on: boolean): void {
  box.viewModel = on;
  box.control.setValue(on, { emitViewToModelChange: false });
}
