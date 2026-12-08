import { ComponentFixture, TestBed, fakeAsync, tick } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { provideToastr } from 'ngx-toastr';
import { HEATBIT_PATTERNS, HeatbitSettingsComponent, otaLike } from './heatbit-settings.component';

describe('HeatbitSettingsComponent', () => {
  it('mirrors the firmware endpoint checks', () => {
    expect(HEATBIT_PATTERNS.apiUrl.test('https://api.example.invalid')).toBeTrue();
    expect(HEATBIT_PATTERNS.apiUrl.test('https://api.example.invalid:8443')).toBeTrue();
    expect(HEATBIT_PATTERNS.apiUrl.test('https://api.example.invalid/x')).toBeFalse();
    expect(HEATBIT_PATTERNS.apiUrl.test('http://api.example.invalid')).toBeFalse();
    expect(HEATBIT_PATTERNS.wsUrl.test('wss://api.example.invalid:8443/ws/thing')).toBeTrue();
    expect(HEATBIT_PATTERNS.wsUrl.test('wss://api.example.invalid')).toBeFalse();
    expect(HEATBIT_PATTERNS.topic.test('things/%s/up')).toBeTrue();
    expect(HEATBIT_PATTERNS.topic.test('things/up')).toBeFalse();
    expect(HEATBIT_PATTERNS.version.test('')).toBeTrue();
    expect(otaLike('https://fw.example.invalid')).toBeTrue();
    expect(otaLike('/version')).toBeTrue();
    expect(otaLike('/v1/metrics/')).toBeFalse();
  });

  describe('form', () => {
    let fixture: ComponentFixture<HeatbitSettingsComponent>;
    let http: HttpTestingController;

    beforeEach(() => {
      TestBed.configureTestingModule({
        imports: [HeatbitSettingsComponent],
        providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr()],
      });
      fixture = TestBed.createComponent(HeatbitSettingsComponent);
      fixture.componentInstance.info = { boardVersion: 'bitair', heatbitLink: 0, heatbitMqtt: 1, heatbitPoolSync: 1 } as any;
      http = TestBed.inject(HttpTestingController);
      fixture.detectChanges();
      http.expectOne('/api/bitair/heatbit').flush({
        heatbitApiUrl: '', heatbitMetricsPath: '', heatbitPoolConfigPath: '', heatbitWsUrl: '', heatbitMqttHost: '',
        heatbitMqttPort: 0, heatbitMqttTelemetryTopic: '', heatbitMqttCommandsTopic: '', heatbitConfigured: 0,
      });
      fixture.detectChanges();
    });

    afterEach(() => http.verify());

    it('lets older firmware (no lock fields) edit the endpoints', () => {
      const c = fixture.componentInstance;
      c.open = true;
      fixture.detectChanges();
      expect(c.endpointsEditable).toBeTrue();
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeFalse();
    });

    it('starts collapsed and reports that nothing is set up', () => {
      const el: HTMLElement = fixture.nativeElement;
      expect(el.querySelector('[data-testid="heatbit-configured"]')?.textContent).toContain('Not set up');
      expect(el.querySelector('form')).toBeNull();
    });

    it('rejects an OTA-like address and saves valid endpoints', () => {
      const c = fixture.componentInstance;
      c.open = true;
      fixture.detectChanges();
      c.form!.patchValue({ heatbitApiUrl: 'https://fw.example.invalid' });
      expect(c.form!.invalid).toBeTrue();
      c.form!.patchValue({
        heatbitApiUrl: 'https://api.example.invalid', heatbitMetricsPath: '/v1/m/', heatbitPoolConfigPath: '/v1/p/',
        heatbitWsUrl: 'wss://api.example.invalid/ws',
      });
      c.form!.markAsDirty();
      expect(c.form!.valid).toBeTrue();
      c.save();
      const req = http.expectOne(r => r.method === 'PATCH' && r.url === '/api/system');
      expect(req.request.body.heatbitApiUrl).toBe('https://api.example.invalid');
      expect(req.request.body.heatbitLink).toBeUndefined();
      req.flush(null);
      http.expectOne('/api/bitair/heatbit').flush({ heatbitConfigured: 1 });
    });
  });

  describe('endpoint lock', () => {
    let fixture: ComponentFixture<HeatbitSettingsComponent>;
    let http: HttpTestingController;
    const base = {
      heatbitApiUrl: 'https://api.example.invalid', heatbitMetricsPath: '/v1/m/', heatbitPoolConfigPath: '/v1/p/',
      heatbitWsUrl: 'wss://api.example.invalid/ws', heatbitMqttHost: '', heatbitMqttPort: 0, heatbitMqttTelemetryTopic: '',
      heatbitMqttCommandsTopic: '', heatbitConfigured: 1,
    };

    function load(extra: object): HeatbitSettingsComponent {
      TestBed.configureTestingModule({
        imports: [HeatbitSettingsComponent],
        providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations()],
      });
      fixture = TestBed.createComponent(HeatbitSettingsComponent);
      fixture.componentInstance.info = { boardVersion: 'bitair', heatbitLink: 1, heatbitMqtt: 1, heatbitPoolSync: 1 } as any;
      http = TestBed.inject(HttpTestingController);
      fixture.detectChanges();
      http.expectOne('/api/bitair/heatbit').flush({ ...base, ...extra });
      fixture.componentInstance.open = true;
      fixture.detectChanges();
      return fixture.componentInstance;
    }

    afterEach(() => http.verify());

    it('says where the endpoints came from', () => {
      load({ heatbitEndpointsEditableS: 0, heatbitDetectState: 'saved', heatbitDetectSource: 'factory 0.0.30', heatbitDetectFields: 8 });
      const el: HTMLElement = fixture.nativeElement;
      expect(el.querySelector('[data-testid="heatbit-detect-state"]')?.textContent).toContain('Found in the Heatbit firmware on the unit (factory 0.0.30)');
      expect(el.textContent).toContain('Clear all');
      expect(el.querySelector('[data-testid="heatbit-detect"]')).not.toBeNull();
    });

    // Findings C-3: the "Turn on Link" hint only while Link is off.
    it('asks to turn on Link only while it is off', () => {
      const c = load({ heatbitEndpointsEditableS: 0, heatbitDetectState: 'not needed' });
      const state = () => (fixture.nativeElement as HTMLElement).querySelector('[data-testid="heatbit-detect-state"]')?.textContent ?? '';
      expect(state()).toContain('Already saved on the unit.');
      expect(state()).not.toContain('Turn on Link');
      c.info = { ...c.info, heatbitLink: 0 };
      fixture.detectChanges();
      expect(state()).toContain('Turn on Link on the Air page');
    });

    it('finds the endpoints again on request, outside the edit window too', fakeAsync(() => {
      const c = load({ heatbitEndpointsEditableS: 0, heatbitDetectState: 'scanned before' });
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeTrue();
      (fixture.nativeElement.querySelector('[data-testid="heatbit-detect"]') as HTMLButtonElement).click();
      const post = http.expectOne(r => r.method === 'POST' && r.url === '/api/bitair/heatbit/detect');
      post.flush({ message: 'ok' });
      expect(c.detecting).toBeTrue();
      tick(HeatbitSettingsComponent.DETECT_POLL_MS);
      http.expectOne('/api/bitair/heatbit').flush({ ...base, heatbitEndpointsEditableS: 0, heatbitDetectState: 'running' });
      expect(c.detecting).toBeTrue();
      tick(HeatbitSettingsComponent.DETECT_POLL_MS);
      http.expectOne('/api/bitair/heatbit').flush({
        ...base, heatbitEndpointsEditableS: 0, heatbitDetectState: 'saved', heatbitDetectSource: 'ota_1 0.0.38', heatbitDetectFields: 8,
      });
      expect(c.detecting).toBeFalse();
      expect(c.detectText).toContain('ota_1 0.0.38');
      tick(HeatbitSettingsComponent.DETECT_POLL_MS * 3);
      http.expectNone('/api/bitair/heatbit');
    }));

    it('shows when the stock firmware has no endpoints', () => {
      const c = load({ heatbitEndpointsEditableS: 0, heatbitDetectState: 'not found', heatbitDetectSource: 'factory 0.0.1' });
      expect(c.detectText).toContain('Enter them by hand');
      const c2 = c;
      c2.endpoints = { ...c2.endpoints!, heatbitDetectState: 'no stock image', heatbitDetectSource: '' };
      expect(c2.detectText).toContain('no Heatbit firmware copy');
    });

    it('locks the endpoints outside the window after plugging in', () => {
      const c = load({ heatbitEndpointsEditableS: 0 });
      expect(c.form!.get('heatbitWsUrl')!.disabled).toBeTrue();
      const el: HTMLElement = fixture.nativeElement;
      expect(el.querySelector('[data-testid="heatbit-endpoint-lock"]')?.textContent).toContain('unplug the unit');
      expect(el.textContent).toContain('Clear all');
    });

    it('allows changes inside the window and says how long', () => {
      const c = load({ heatbitEndpointsEditableS: 290 });
      expect(c.endpointsEditable).toBeTrue();
      expect(c.editableMin).toBe(5);
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeFalse();
    });
  });
});
