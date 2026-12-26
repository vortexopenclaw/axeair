import 'chartjs-adapter-moment';
import { ComponentFixture, TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideRouter } from '@angular/router';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { provideToastr } from 'ngx-toastr';
import { BehaviorSubject } from 'rxjs';
import { AirComponent } from './air.component';
import { BitairSummaryComponent } from './bitair-summary.component';
import { LiveDataService } from '../services/live-data.service';

const BITAIR = {
  boardVersion: 'bitair', version: 'v-test', uptimeSeconds: 10, temptarget: 60,
  purifierFanMode: 'auto', purifierManualFanPercent: 56, purifierInputMode: 'auto', purifierInputDuty: 74,
  fanPercent: 55.6, fanOverride: 'none', airSensorOk: 1, airCO2: 1200, airTVOC: 0.2, airCH2O: 0.01,
  roomTemp: 21.5, roomHumidity: 40, ledBrightness: 80, nightMode: 0, inputVoltageVbus: 15,
  filterLifeHours: 4380, filterUsedHours: 100, filterRemainingPercent: 97.7,
  weatherPlace: '', weatherLat: 0, weatherLon: 0, unitTemp: 'c', unitWind: 'kmh',
  heatbitLink: 0, heatbitConfigured: 0,
};

describe('AirComponent', () => {
  let fixture: ComponentFixture<AirComponent>;
  let http: HttpTestingController;
  let el: HTMLElement;

  function setup(info: any) {
    const info$ = new BehaviorSubject<any>(info);
    TestBed.configureTestingModule({
      imports: [AirComponent],
      providers: [
        provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([]),
        { provide: LiveDataService, useValue: { info$ } },
      ],
    });
    fixture = TestBed.createComponent(AirComponent);
    http = TestBed.inject(HttpTestingController);
    fixture.detectChanges();
    el = fixture.nativeElement;
    return info$;
  }

  afterEach(() => fixture.destroy());

  it('is limited to Bitair boards', () => {
    setup({ boardVersion: '601', version: 'v-test' });
    expect(el.querySelector('[data-testid="air-not-bitair"]')).not.toBeNull();
    http.match(() => true).forEach(r => r.flush({ intervalS: 120, count: 0 }));
  });

  it('shows the overall status from the stock thresholds', () => {
    setup(BITAIR);
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="indoor-quality"]')?.textContent).toContain('Fair');
    expect(el.querySelector('[data-testid="ch2o-card"]')).not.toBeNull();
    expect(el.querySelector('[data-testid="filter-card"]')?.textContent).toContain('estimate');
    expect(el.querySelector('[data-testid="purifier-off-status"]')).toBeNull();
  });

  it('labels the sensor values as inside the unit and CO2 as an estimate', () => {
    setup({ ...BITAIR, heatbitLink: 1, heatbitConfigured: 1, heatbitConnected: 1,
            heatbitLastError: 'WS read error, reconnecting', heatbitLastErrorAgeS: 7200 });
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="sensor-note"]')?.textContent).toContain('inside the unit');
    expect(el.querySelector('[data-testid="co2-card"]')?.textContent).toContain('eCO₂ (estimated)');
    expect(el.querySelector('[data-testid="front-panel-request"]')).not.toBeNull();
    expect(el.querySelector('[data-testid="front-panel-note"]')?.textContent).toContain('Front panel request');
    const err = el.querySelector('[data-testid="heatbit-last-error"]')?.textContent ?? '';
    expect(err).toContain('Earlier error');
    expect(err).toContain('2 h ago');
  });

  it('shows the purifier Off pause on the Air page', () => {
    setup({ ...BITAIR, purifierFanMode: 'off', purifierOffState: 'cooldown', purifierOffPaused: 1, fanOverride: 'off-cooldown' });
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="purifier-off-status"]')?.textContent).toContain('Mining paused (purifier off)');
    expect(el.querySelector('[data-testid="purifier-tiles"]')?.textContent).toContain('cooling down after Off');
  });

  it('shows the chip lock state on the Air page', () => {
    setup({ ...BITAIR, chipLockState: 'unlocked', chipLocked: 0, chipSecureBoot: 0, chipFlashEncryption: 0, chipNvsKey: 0,
            chipNvsKeyBlock: -1, chipNvsState: 'plain', chipLockMessage: 'Chip unlocked' });
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="chip-lock-state"]')?.textContent).toContain('Unlocked');
    expect(el.querySelector('[data-testid="chip-secure-boot"]')?.textContent).toContain('Off');
    expect(el.querySelector('[data-testid="chip-nvs-state"]')?.textContent).toContain('Not encrypted');
    expect(el.querySelector('[data-testid="air-chip-locked"]')).toBeNull();
  });

  it('warns when the chip is locked', () => {
    setup({ ...BITAIR, chipLockState: 'locked', chipLocked: 1, chipLockReason: 'secure-boot', chipSecureBoot: 1,
            chipFlashEncryption: 0, chipNvsKey: 1, chipNvsKeyBlock: 3, chipNvsState: 'plain',
            chipLockMessage: 'Secure Boot is on in this chip\'s eFuses.' });
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="chip-lock-state"]')?.textContent).toContain('Locked');
    expect(el.querySelector('[data-testid="chip-nvs-key"]')?.textContent).toContain('block 3');
    expect(el.querySelector('[data-testid="air-chip-locked"]')?.textContent).toContain('Secure Boot is on');
  });

  it('keeps the Heatbit app section collapsed and locked until it is set up', async () => {
    setup(BITAIR);
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    fixture.detectChanges();
    await Promise.resolve();
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="heatbit-status"]')?.textContent).toContain('Not set up');
    expect(el.querySelector('[data-testid="heatbit-details"]')).toBeNull();
    expect((el.querySelector('#heatbitLinkToggle') as HTMLInputElement).disabled).toBeTrue();
  });

  it('puts the Heatbit Link box back when the save fails', async () => {
    const settle = async () => {
      fixture.detectChanges();
      await new Promise(r => setTimeout(r));
      fixture.detectChanges();
    };
    const info$ = setup({ ...BITAIR, heatbitConfigured: 1 });
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    await settle();
    const box = el.querySelector('#heatbitLinkToggle') as HTMLInputElement;
    box.click();
    fixture.detectChanges();
    http.expectOne(r => r.method === 'PATCH').flush(null, { status: 500, statusText: 'Server Error' });
    info$.next({ ...BITAIR, heatbitConfigured: 1 });
    await settle();
    expect(box.checked).toBeFalse();
  });

  describe('outdoor data', () => {
    const PLACE = { ...BITAIR, weatherPlace: 'Testville', weatherLat: 10, weatherLon: 20 };
    const wx = (t: number) => ({ current: { temperature_2m: t, relative_humidity_2m: 80, wind_speed_10m: 10, weather_code: 3, is_day: 1 } });
    const requests = (host: string) => http.match(r => r.url.startsWith(`https://${host}.open-meteo.com/`));
    const text = (id: string) => el.querySelector(`[data-testid="${id}"]`)?.textContent ?? '';

    it('does not show old numbers under a new unit when the refetch fails', () => {
      const info$ = setup(PLACE);
      fixture.componentInstance.setTab('outdoor');
      requests('api')[0].flush(wx(20));
      requests('air-quality-api')[0].flush({ current: { us_aqi: 30 } });
      fixture.detectChanges();
      expect(text('outdoor-temp')).toContain('20 °C');
      info$.next({ ...PLACE, unitTemp: 'f' });
      fixture.detectChanges();
      expect(text('outdoor-temp')).toBe('');
      requests('api')[0].flush(null, { status: 503, statusText: 'Unavailable' });
      requests('air-quality-api')[0].flush(null, { status: 503, statusText: 'Unavailable' });
      fixture.detectChanges();
      expect(text('weather-card')).toContain('Weather unavailable');
      expect(text('outdoor-air-card')).toContain('Air quality unavailable');
    });

    it('ignores a late answer for the previous place', () => {
      const info$ = setup(PLACE);
      fixture.componentInstance.setTab('outdoor');
      const old = [requests('api')[0], requests('air-quality-api')[0]];
      info$.next({ ...PLACE, weatherPlace: 'Newtown', weatherLat: 30 });
      requests('api')[0].flush(wx(5));
      requests('air-quality-api')[0].flush({ current: { us_aqi: 30 } });
      if (!old[0].cancelled) old[0].flush(wx(33));
      if (!old[1].cancelled) old[1].flush({ current: { us_aqi: 180 } });
      fixture.detectChanges();
      expect(text('outdoor-temp')).toContain('5 °C');
      expect(text('outdoor-aqi')).toContain('30');
    });
  });

  it('cuts a long place name to the 63 bytes the unit accepts', () => {
    setup(BITAIR);
    const place = (name: string) => {
      fixture.componentInstance.pick({ name, latitude: 1, longitude: 2, country: 'Canada' });
      const req = http.expectOne(r => r.method === 'PATCH');
      req.flush(null);
      return req.request.body.weatherPlace;
    };
    expect(place('É'.repeat(40))).toBe('É'.repeat(31));
    expect(place('a'.repeat(62) + 'É')).toBe('a'.repeat(62));
    expect(place('a'.repeat(70))).toBe('a'.repeat(63));
    expect(place('Montréal')).toBe('Montréal, Canada');
  });

  it('fetches outdoor data in the browser and credits Open-Meteo', () => {
    setup({ ...BITAIR, weatherPlace: 'Testville', weatherLat: 10, weatherLon: 20 });
    http.expectOne('/api/bitair/history').flush({ intervalS: 120, count: 0 });
    const wx = http.expectOne(r => r.url.startsWith('https://api.open-meteo.com/v1/forecast'));
    expect(wx.request.params.get('latitude')).toBe('10.0000');
    wx.flush({ current: { temperature_2m: 5, apparent_temperature: 3, relative_humidity_2m: 80, wind_speed_10m: 10, wind_direction_10m: 90, weather_code: 3, is_day: 1 }, daily: { temperature_2m_max: [7], temperature_2m_min: [1] } });
    http.expectOne(r => r.url.startsWith('https://air-quality-api.open-meteo.com/v1/air-quality'))
      .flush({ current: { us_aqi: 30, pm2_5: 4, pm10: 9 } });
    fixture.componentInstance.setTab('outdoor');
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="outdoor-temp"]')?.textContent).toContain('5');
    expect(el.querySelector('[data-testid="outdoor-aqi"]')?.textContent).toContain('30');
    expect(el.querySelector('[data-testid="open-meteo-attribution"]')?.textContent).toContain('CC BY 4.0');
  });
});

describe('BitairSummaryComponent', () => {
  it('changes the fan mode with one click', () => {
    TestBed.configureTestingModule({
      imports: [BitairSummaryComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([])],
    });
    const fixture = TestBed.createComponent(BitairSummaryComponent);
    fixture.componentInstance.info = { ...BITAIR, airCO2: 642, airTVOC: 0.18 } as any;
    fixture.detectChanges();
    const http = TestBed.inject(HttpTestingController);
    const el: HTMLElement = fixture.nativeElement;
    expect(el.querySelector('[data-testid="quality-pill"]')?.textContent).toContain('Moderate');
    (el.querySelector('[data-testid="fan-mode-turbo"]') as HTMLButtonElement).click();
    const req = http.expectOne(r => r.method === 'PATCH' && r.url === '/api/system');
    expect(req.request.body).toEqual({ purifierFanMode: 'turbo' });
    req.flush(null);
    http.verify();
  });

  it('shows the purifier Off pause in the Air strip', () => {
    TestBed.configureTestingModule({
      imports: [BitairSummaryComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([])],
    });
    const fixture = TestBed.createComponent(BitairSummaryComponent);
    fixture.componentInstance.info = { ...BITAIR, purifierFanMode: 'off', purifierOffState: 'off', purifierOffPaused: 1 } as any;
    fixture.detectChanges();
    const el: HTMLElement = fixture.nativeElement;
    expect(el.querySelector('[data-testid="summary-purifier-off"]')?.textContent).toContain('Mining paused (purifier off)');
    expect(el.querySelector('[data-testid="summary-purifier-off"]')?.textContent).toContain('Fan off');
    fixture.componentInstance.info = { ...BITAIR } as any;
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="summary-purifier-off"]')).toBeNull();
  });

  it('shows a locked chip in the Air strip', () => {
    TestBed.configureTestingModule({
      imports: [BitairSummaryComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([])],
    });
    const fixture = TestBed.createComponent(BitairSummaryComponent);
    fixture.componentInstance.info = { ...BITAIR, chipLocked: 1, chipLockMessage: 'Flash Encryption is on' } as any;
    fixture.detectChanges();
    const el: HTMLElement = fixture.nativeElement;
    expect(el.querySelector('[data-testid="summary-chip-locked"]')?.textContent).toContain('Flash Encryption is on');
    fixture.componentInstance.info = { ...BITAIR, chipLocked: 0 } as any;
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="summary-chip-locked"]')).toBeNull();
  });

  it('shows the room temperature in Fahrenheit when chosen', () => {
    TestBed.configureTestingModule({
      imports: [BitairSummaryComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([])],
    });
    const fixture = TestBed.createComponent(BitairSummaryComponent);
    fixture.componentInstance.info = { ...BITAIR, unitTemp: 'f' } as any;
    fixture.detectChanges();
    const el: HTMLElement = fixture.nativeElement;
    expect(el.querySelector('[data-testid="summary-room"]')?.textContent).toContain('70.7 °F');
    expect(el.querySelector('[data-testid="summary-room"]')?.textContent).not.toContain('°C');
  });

  it('keeps the air stats on one line in a phone-width card, even with the widest values', () => {
    TestBed.configureTestingModule({
      imports: [BitairSummaryComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([])],
    });
    const fixture = TestBed.createComponent(BitairSummaryComponent);
    fixture.componentInstance.info = { ...BITAIR, airCO2: 1999, airTVOC: 9.99, roomTemp: 40.3, roomHumidity: 100, unitTemp: 'f' } as any;
    const host: HTMLElement = fixture.nativeElement;
    host.style.display = 'block';
    host.style.width = '248px';   // the row's width on a 320 px phone
    document.body.appendChild(host);
    fixture.detectChanges();
    const row = host.querySelector('[data-testid="summary-air-stats"]') as HTMLElement;
    const tops = new Set(Array.from(row.children).map(c => Math.round(c.getBoundingClientRect().top)));
    expect(row.children.length).toBe(3);
    expect(tops.size).withContext('stats wrapped onto more than one line').toBe(1);
    host.remove();
  });

  it('asks before Off on the dashboard strip, because Off pauses mining', () => {
    TestBed.configureTestingModule({
      imports: [BitairSummaryComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([])],
    });
    const fixture = TestBed.createComponent(BitairSummaryComponent);
    const http = TestBed.inject(HttpTestingController);
    fixture.componentInstance.info = { ...BITAIR } as any;
    fixture.detectChanges();
    const el: HTMLElement = fixture.nativeElement;
    (el.querySelector('[data-testid="fan-mode-off"]') as HTMLButtonElement).click();
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="compact-off-confirm"]')?.textContent).toContain('Off pauses mining');
    http.expectNone(() => true);
    (el.querySelector('[data-testid="compact-off-yes"]') as HTMLButtonElement).click();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ purifierFanMode: 'off' });
    req.flush({});
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="compact-off-confirm"]')).toBeNull();
    // Light is sent at once.
    (el.querySelector('[data-testid="fan-mode-silent"]') as HTMLButtonElement).click();
    http.expectOne(r => r.method === 'PATCH' && r.body.purifierFanMode === 'silent').flush({});
  });

});
