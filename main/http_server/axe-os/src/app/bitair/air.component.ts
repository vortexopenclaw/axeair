import { Component, OnDestroy, OnInit } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormsModule, NgModel } from '@angular/forms';
import { RouterModule } from '@angular/router';
import { HttpErrorResponse } from '@angular/common/http';
import { EMPTY, Observable, Subscription, distinctUntilChanged, filter, map, interval, merge, startWith, switchMap, tap, catchError, of } from 'rxjs';
import { ToastrService } from 'ngx-toastr';
import { LiveDataService } from '../services/live-data.service';
import { ProgressbarComponent } from '../components/progressbar/progressbar.component';
import { CheckboxComponent } from '../components/checkbox/checkbox.component';
import { AppChartComponent } from '../components/chart/app-chart.component';
import { SegmentedComponent, SegmentOption } from './segmented.component';
import { RatingBarComponent, QUALITY_COLOR } from './rating-bar.component';
import { QualityPillComponent } from './quality-pill.component';
import { PurifierControlComponent } from './purifier-control.component';
import { BitairApiService } from './bitair-api.service';
import { GeoResult, OpenMeteoService, OutdoorAir, OutdoorWeather, compass, weatherIcon, weatherText } from './open-meteo.service';
import {
  AirQuality, BitairHistory, BitairInfo, CO2_SCALE, QUALITY_LABEL, QUALITY_TEXT, RatingScale, TVOC_SCALE,
  airQuality, ageLabel, celsiusTo, chartSpan, chipLockLabel, chipLocked, chipNvsLabel, formatRoomTemp, frequencyLimitLabel, isBitair,
  limiterAlert, limiterLabel, resetCheckbox, smoothSeries, usAqiCategory
} from './bitair.models';
import { TooltipDirective } from '../directives/tooltip.directive';

// US EPA breakpoints (2024) for the outdoor particulate bars.
const PM25_SCALE: RatingScale = {
  max: 75,
  segments: [
    { upTo: 9, quality: 'good' },
    { upTo: 35.4, quality: 'moderate' },
    { upTo: 55.4, quality: 'fair' },
    { upTo: 75, quality: 'poor' },
  ],
};
const PM10_SCALE: RatingScale = {
  max: 300,
  segments: [
    { upTo: 54, quality: 'good' },
    { upTo: 154, quality: 'moderate' },
    { upTo: 254, quality: 'fair' },
    { upTo: 300, quality: 'poor' },
  ],
};

const OUTDOOR_REFRESH_MS = 15 * 60 * 1000;
const HISTORY_REFRESH_MS = 2 * 60 * 1000;

@Component({
  selector: 'app-air',
  standalone: true,
  imports: [
    CommonModule, FormsModule, RouterModule, ProgressbarComponent, CheckboxComponent, AppChartComponent,
    SegmentedComponent, RatingBarComponent, QualityPillComponent, PurifierControlComponent, TooltipDirective,
  ],
  templateUrl: './air.component.html',
  styles: [`
    .aq-banner { border-left-width: 4px; }
    .result { background: transparent; color: var(--color-text-main); border-radius: var(--border-radius, 2px); cursor: pointer; }
    .result:hover { background: var(--color-bg-hover); }
    .status-pill {
      display: inline-flex; align-items: center; padding: .1rem .6rem; border-radius: 999px;
      font-size: .8rem; font-weight: 500; border: 1px solid var(--color-border-content); color: var(--color-text-secondary);
    }
    .status-pill.ok { color: #22c55e; border-color: color-mix(in srgb, #22c55e 45%, transparent); background: color-mix(in srgb, #22c55e 14%, transparent); }
    .status-pill.bad { color: #ef4444; border-color: color-mix(in srgb, #ef4444 45%, transparent); background: color-mix(in srgb, #ef4444 14%, transparent); }
    .lock-alert { border: 1px solid color-mix(in srgb, #ef4444 50%, transparent); }
    .status-pill.warn { color: #eab308; border-color: color-mix(in srgb, #eab308 45%, transparent); background: color-mix(in srgb, #eab308 14%, transparent); }
  `]
})
export class AirComponent implements OnInit, OnDestroy {
  public readonly limiterAlert = limiterAlert;
  public readonly limiterLabel = limiterLabel;
  public readonly frequencyLimitLabel = frequencyLimitLabel;
  public readonly chipLocked = chipLocked;
  public readonly chipLockLabel = chipLockLabel;
  public readonly chipNvsLabel = chipNvsLabel;

  public info$: Observable<BitairInfo>;
  public tab: 'indoor' | 'outdoor' = 'indoor';
  public readonly tabs: SegmentOption[] = [{ value: 'indoor', label: 'Indoor' }, { value: 'outdoor', label: 'Outdoor' }];
  public readonly tempUnits: SegmentOption[] = [{ value: 'c', label: '°C' }, { value: 'f', label: '°F' }];
  public readonly windUnits: SegmentOption[] = [{ value: 'kmh', label: 'km/h' }, { value: 'mph', label: 'mph' }];
  public readonly historyOptions: SegmentOption[] = [
    { value: 'co2', label: 'eCO₂' }, { value: 'tvoc', label: 'TVOC' }, { value: 'room', label: 'Sensor' }, { value: 'fan', label: 'Fan' },
  ];

  public readonly QUALITY_COLOR = QUALITY_COLOR;
  public readonly QUALITY_LABEL = QUALITY_LABEL;
  public readonly QUALITY_TEXT = QUALITY_TEXT;
  public readonly CO2_SCALE = CO2_SCALE;
  public readonly TVOC_SCALE = TVOC_SCALE;
  public readonly PM25_SCALE = PM25_SCALE;
  public readonly PM10_SCALE = PM10_SCALE;
  public readonly isBitair = isBitair;
  public readonly weatherIcon = weatherIcon;
  public readonly weatherText = weatherText;
  public readonly compass = compass;

  // Filter
  public filterLife = 4380;
  private filterLifeLoaded = false;

  // History
  public historySeries = 'co2';
  public history?: BitairHistory;
  public chartData: any = { labels: [], datasets: [] };
  public chartOptions: any = {};

  // Outdoor
  public query = '';
  public results: GeoResult[] = [];
  public searching = false;
  public searchError = '';
  public lat?: number;
  public lon?: number;
  public weather?: OutdoorWeather;
  public outdoorAir?: OutdoorAir;
  public weatherError = '';
  public airError = '';
  private latest?: BitairInfo;
  private subs: Subscription[] = [];

  constructor(
    private liveData: LiveDataService,
    private api: BitairApiService,
    private meteo: OpenMeteoService,
    private toastr: ToastrService,
  ) {
    this.info$ = this.liveData.info$ as Observable<BitairInfo>;
  }

  ngOnInit(): void {
    this.subs.push(this.info$.subscribe(info => {
      this.latest = info;
      if (!this.filterLifeLoaded && info.filterLifeHours) {
        this.filterLife = info.filterLifeHours;
        this.filterLifeLoaded = true;
      }
    }));
    this.subs.push(interval(HISTORY_REFRESH_MS).pipe(
      startWith(0),
      switchMap(() => this.api.history().pipe(catchError(() => of(undefined))))
    ).subscribe(h => {
      if (h) {
        this.history = h;
        this.buildChart();
      }
    }));
    // Outdoor data: refetch when the place or units change, and every 15 min.
    this.subs.push(this.info$.pipe(
      filter(i => isBitair(i)),
      map(i => `${i.weatherPlace}|${i.weatherLat}|${i.weatherLon}|${i.unitTemp}|${i.unitWind}`),
      distinctUntilChanged(),
      tap(() => {
        // The old numbers belong to the old place or units.
        this.weather = undefined;
        this.outdoorAir = undefined;
        this.weatherError = '';
        this.airError = '';
      }),
      switchMap(() => interval(OUTDOOR_REFRESH_MS).pipe(startWith(0), switchMap(() => this.loadOutdoor())))
    ).subscribe());
  }

  ngOnDestroy(): void {
    this.subs.forEach(s => s.unsubscribe());
  }

  setTab(t: string): void {
    this.tab = t === 'outdoor' ? 'outdoor' : 'indoor';
  }

  quality(info: BitairInfo): AirQuality {
    return info.airSensorOk === 0 ? 'unknown' : (info.airQuality ?? airQuality(info.airTVOC, info.airCO2));
  }

  tempSuffix(info: BitairInfo): string {
    return info.unitTemp === 'f' ? ' °F' : ' °C';
  }

  roomTemp(info: BitairInfo): string {
    return formatRoomTemp(info);
  }

  // ---- Filter ----
  get filterLifeValid(): boolean {
    return Number.isFinite(this.filterLife) && this.filterLife >= 100 && this.filterLife <= 20000;
  }

  saveFilterLife(): void {
    this.save({ filterLifeHours: Math.round(this.filterLife) }, 'Filter life saved');
  }

  resetFilter(): void {
    if (!window.confirm('Reset the filter estimate to a new filter?')) return;
    this.save({ filterUsedHours: 0 }, 'Filter estimate reset');
  }

  // ---- History ----
  setHistorySeries(s: string): void {
    this.historySeries = s;
    this.buildChart();
  }

  get historyCount(): number {
    return this.history?.count ?? 0;
  }

  private buildChart(): void {
    const h = this.history;
    if (!h || h.count < 2) return;
    const style = getComputedStyle(document.documentElement);
    const primary = style.getPropertyValue('--color-primary').trim() || '#F80421';
    const secondary = style.getPropertyValue('--color-text-secondary').trim() || '#808080';
    const border = style.getPropertyValue('--color-border-content').trim() || '#333';
    const end = Date.now() - (h.lastAgeS ?? 0) * 1000;
    const labels = Array.from({ length: h.count }, (_, i) => end - (h.count - 1 - i) * h.intervalS * 1000);
    const unitF = this.latest?.unitTemp === 'f';
    // Light smoothing (3-point average, 6 min) so sensor noise doesn't look
    // like swings. The fan series is shown as it is.
    const line = (label: string, data: (number | null)[] | undefined, color: string, axis: 'y' | 'y2', fill: boolean, smooth = true) => ({
      type: 'line', label, data: smooth ? smoothSeries(data ?? [], 3) : (data ?? []), borderColor: color,
      backgroundColor: `color-mix(in srgb, ${color}, transparent 81%)`,
      fill, tension: 0.3, pointRadius: 0, pointHoverRadius: 4, borderWidth: 1.5, yAxisID: axis, spanGaps: false,
    });
    let datasets: any[];
    let yTitle = '';
    let y2Title = '';
    // Minimum axis spans: a stable reading stays a flat line, not a big swing.
    let yRange: { min?: number; max?: number; suggestedMin?: number; suggestedMax?: number } = {};
    let y2Range: { suggestedMin?: number; suggestedMax?: number } = {};
    switch (this.historySeries) {
      case 'tvoc':
        datasets = [line('TVOC (mg/m³)', h.tvoc, primary, 'y', true)];
        yTitle = 'mg/m³';
        yRange = { min: 0, suggestedMax: 0.6 };
        break;
      case 'room': {
        const temps = (h.temp ?? []).map(v => celsiusTo(this.latest?.unitTemp, v));
        datasets = [
          line(unitF ? 'Sensor temp (°F)' : 'Sensor temp (°C)', temps, primary, 'y', false),
          line('Sensor humidity (%)', h.rh, secondary, 'y2', false),
        ];
        yTitle = unitF ? '°F' : '°C';
        y2Title = '%';
        yRange = chartSpan(temps, unitF ? 10 : 6);
        y2Range = chartSpan(h.rh ?? [], 20);
        break;
      }
      case 'fan':
        datasets = [line('Fan (%)', h.fan, primary, 'y', true, false)];
        yTitle = '%';
        yRange = { min: 0, max: 100 };
        break;
      default:
        datasets = [line('eCO₂ (ppm)', h.co2, primary, 'y', true)];
        yTitle = 'ppm';
        yRange = { suggestedMin: 400, suggestedMax: 1000 };
    }
    this.chartData = { labels, datasets };
    this.chartOptions = {
      responsive: true,
      animation: false,
      maintainAspectRatio: false,
      interaction: { intersect: false, mode: 'index' },
      plugins: { legend: { display: true, position: 'top', labels: { color: secondary } } },
      scales: {
        x: {
          type: 'time',
          time: { displayFormats: { minute: 'HH:mm', hour: 'HH:mm' } },
          ticks: { color: secondary, maxTicksLimit: 8 },
          grid: { color: border },
        },
        y: { ...yRange, ticks: { color: primary }, grid: { color: border }, title: { display: !!yTitle, text: yTitle, color: secondary } },
        y2: {
          ...y2Range, display: !!y2Title, position: 'right', ticks: { color: secondary }, grid: { drawOnChartArea: false },
          title: { display: !!y2Title, text: y2Title, color: secondary },
        },
      },
    };
  }

  // ---- Heatbit app ----
  errorAge(s?: number): string {
    return ageLabel(s);
  }

  heatbitStatusLabel(info: BitairInfo): string {
    if (info.heatbitLink !== 1) return info.heatbitConfigured === 1 ? 'Off' : 'Not set up';
    if (info.heatbitConnected === 1) return 'Connected';
    const s = info.heatbitStatus || 'unknown';
    return s.charAt(0).toUpperCase() + s.slice(1);
  }

  heatbitPillClass(info: BitairInfo): string {
    if (info.heatbitLink !== 1) return '';
    return info.heatbitConnected === 1 ? 'ok' : 'warn';
  }

  setHeatbitLink(on: boolean, box: NgModel): void {
    this.save({ heatbitLink: on ? 1 : 0 }, on ? 'Heatbit app link on' : 'Heatbit app link off',
      () => resetCheckbox(box, this.latest?.heatbitLink === 1));
  }

  // ---- Outdoor ----
  hasPlace(info: BitairInfo): boolean {
    return !!info.weatherPlace;
  }

  aqiCategory(aqi: number | null) {
    return usAqiCategory(aqi);
  }

  comparison(info: BitairInfo): string {
    const indoor = this.quality(info);
    const outdoor = usAqiCategory(this.outdoorAir?.usAqi).quality;
    if (indoor === 'unknown' || outdoor === 'unknown') return '';
    const rank: Record<AirQuality, number> = { good: 0, moderate: 1, fair: 2, poor: 3, unknown: 9 };
    if (rank[outdoor] < rank[indoor]) return 'Outdoor air is cleaner than indoors right now: opening a window may help.';
    if (rank[outdoor] > rank[indoor]) return 'Outdoor air is worse than indoors: keep windows closed and let the purifier run.';
    return '';
  }

  search(): void {
    const q = this.query.trim();
    if (!q) return;
    this.searching = true;
    this.searchError = '';
    this.meteo.search(q).subscribe({
      next: r => {
        this.results = r;
        this.searching = false;
        if (!r.length) this.searchError = 'No match. Try a city name, a US ZIP code, or latitude and longitude.';
      },
      error: () => {
        this.searching = false;
        this.searchError = 'Search failed. Check that this browser can reach open-meteo.com and zippopotam.us.';
      }
    });
  }

  pick(r: GeoResult): void {
    const label = cutUtf8([r.name, r.admin1, r.country].filter(Boolean).join(', '), 63);
    this.results = [];
    this.query = '';
    this.save({ weatherLat: round4(r.latitude), weatherLon: round4(r.longitude), weatherPlace: label }, 'Location saved');
  }

  get latLonValid(): boolean {
    return this.lat !== undefined && this.lon !== undefined && this.lat !== null && this.lon !== null &&
      Math.abs(this.lat) <= 90 && Math.abs(this.lon) <= 180;
  }

  saveLatLon(): void {
    if (!this.latLonValid) return;
    const lat = round4(this.lat!), lon = round4(this.lon!);
    this.save({ weatherLat: lat, weatherLon: lon, weatherPlace: `${lat.toFixed(4)}, ${lon.toFixed(4)}` }, 'Location saved');
  }

  setUnit(key: 'unitTemp' | 'unitWind', value: string): void {
    this.save({ [key]: value }, 'Units saved');
  }

  private loadOutdoor(): Observable<unknown> {
    const i = this.latest;
    if (!i || !i.weatherPlace || i.weatherLat === undefined || i.weatherLon === undefined) return EMPTY;
    return merge(
      this.meteo.weather(i.weatherLat, i.weatherLon, i.unitTemp ?? 'c', i.unitWind ?? 'kmh').pipe(
        tap(w => { this.weather = w; this.weatherError = ''; }),
        catchError(() => {
          this.weatherError = 'Weather unavailable. Check that this browser can reach open-meteo.com.';
          return EMPTY;
        })
      ),
      this.meteo.air(i.weatherLat, i.weatherLon).pipe(
        tap(a => { this.outdoorAir = a; this.airError = ''; }),
        catchError(() => {
          this.airError = 'Air quality unavailable. Check that this browser can reach open-meteo.com.';
          return EMPTY;
        })
      ),
    );
  }

  private save(update: Record<string, unknown>, ok: string, failed?: () => void): void {
    this.api.update(update).subscribe({
      next: () => this.toastr.success(ok),
      error: (err: HttpErrorResponse) => {
        failed?.();
        this.toastr.error(`Could not save (${err.status || 'no response'})`);
      }
    });
  }
}

// The unit counts bytes, not characters.
function cutUtf8(text: string, maxBytes: number): string {
  const enc = new TextEncoder();
  let out = '';
  let bytes = 0;
  for (const ch of text) {
    bytes += enc.encode(ch).length;
    if (bytes > maxBytes) break;
    out += ch;
  }
  return out;
}

function round4(v: number): number {
  return Math.round(v * 10000) / 10000;
}
