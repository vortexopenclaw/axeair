import { ComponentFixture, TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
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
        providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr()],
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

    it('shows compiled-in endpoints read-only, without Clear all', () => {
      const c = load({ heatbitEndpointsFixed: 1, heatbitEndpointsEditableS: 0 });
      expect(c.endpointsEditable).toBeFalse();
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeTrue();
      expect(c.form!.get('heatbitMqtt')!.disabled).toBeFalse();
      const el: HTMLElement = fixture.nativeElement;
      expect(el.querySelector('[data-testid="heatbit-endpoint-lock"]')?.textContent).toContain('built in');
      expect(el.textContent).not.toContain('Clear all');
    });

    it('locks the endpoints outside the window after plugging in', () => {
      const c = load({ heatbitEndpointsFixed: 0, heatbitEndpointsEditableS: 0 });
      expect(c.form!.get('heatbitWsUrl')!.disabled).toBeTrue();
      const el: HTMLElement = fixture.nativeElement;
      expect(el.querySelector('[data-testid="heatbit-endpoint-lock"]')?.textContent).toContain('unplug the unit');
      expect(el.textContent).toContain('Clear all');
    });

    it('allows changes inside the window and says how long', () => {
      const c = load({ heatbitEndpointsFixed: 0, heatbitEndpointsEditableS: 290 });
      expect(c.endpointsEditable).toBeTrue();
      expect(c.editableMin).toBe(5);
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeFalse();
    });
  });
});
