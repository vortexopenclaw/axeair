import { ComponentFixture, TestBed, fakeAsync, tick } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { ToastrService, provideToastr } from 'ngx-toastr';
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
        providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations()],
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
      fixture.componentInstance.info = { boardVersion: 'bitair', heatbitLink: 1, heatbitMqtt: 1, heatbitPoolSync: 1, uptimeSeconds: 310 } as any;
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

    const click = (id: string) => (fixture.nativeElement.querySelector('#' + id) as HTMLInputElement).click();
    const patch = () => http.expectOne(r => r.method === 'PATCH' && r.url === '/api/system');
    // What the unit reports right after a save can still be the old values.
    const flushStale = () => http.match('/api/bitair/heatbit').forEach(r => r.flush({ ...base, heatbitEndpointsEditableS: 290 }));

    it('never turns MQTT telemetry or pool sync back on with a second save', () => {
      const c = load({ heatbitEndpointsEditableS: 290 });
      click('heatbitMqtt');
      c.save();
      let req = patch();
      expect(req.request.body.heatbitMqtt).toBe(0);
      req.flush(null);
      flushStale();
      c.info = { ...c.info };
      fixture.detectChanges();
      expect(c.form!.value.heatbitMqtt).toBeFalse();
      expect(c.form!.pristine).toBeTrue();

      click('heatbitPoolSync');
      c.save();
      req = patch();
      expect(req.request.body.heatbitPoolSync).toBe(0);
      expect(req.request.body.heatbitMqtt).not.toBe(1);
      req.flush(null);
      flushStale();

      c.form!.get('heatbitMetricsPath')!.setValue('/v2/m/');
      c.form!.get('heatbitMetricsPath')!.markAsDirty();
      c.save();
      req = patch();
      expect(req.request.body.heatbitMetricsPath).toBe('/v2/m/');
      expect(req.request.body.heatbitMqtt).not.toBe(1);
      expect(req.request.body.heatbitPoolSync).not.toBe(1);
      req.flush(null);
      flushStale();
      expect(c.form!.value.heatbitMetricsPath).toBe('/v2/m/');
    });

    it('sends the switches only when they were changed here', () => {
      // The page can open before live data shows that MQTT telemetry was turned off.
      const c = load({ heatbitEndpointsEditableS: 290 });
      c.form!.get('heatbitReportedVersion')!.setValue('1.2.3');
      c.form!.get('heatbitReportedVersion')!.markAsDirty();
      c.save();
      const req = patch();
      expect(req.request.body.heatbitReportedVersion).toBe('1.2.3');
      expect('heatbitMqtt' in req.request.body).toBeFalse();
      expect('heatbitPoolSync' in req.request.body).toBeFalse();
      req.flush(null);
      flushStale();
    });

    it('keeps a change made while a save is running', () => {
      const c = load({ heatbitEndpointsEditableS: 290 });
      click('heatbitMqtt');
      c.save();
      click('heatbitPoolSync');
      patch().flush(null);
      flushStale();
      expect(c.form!.value.heatbitPoolSync).toBeFalse();
      expect(c.form!.dirty).toBeTrue();
      c.save();
      const req = patch();
      expect(req.request.body.heatbitPoolSync).toBe(0);
      req.flush(null);
      flushStale();
    });

    it('keeps unsaved changes when the endpoints are found again', fakeAsync(() => {
      const c = load({ heatbitEndpointsEditableS: 290 });
      click('heatbitMqtt');
      c.detect();
      http.expectOne('/api/bitair/heatbit/detect').flush({ message: 'ok' });
      tick(HeatbitSettingsComponent.DETECT_POLL_MS);
      http.expectOne('/api/bitair/heatbit').flush({
        ...base, heatbitMetricsPath: '/found/', heatbitEndpointsEditableS: 290, heatbitDetectState: 'saved',
      });
      expect(c.form!.value.heatbitMetricsPath).toBe('/found/');
      expect(c.form!.value.heatbitMqtt).toBeFalse();
      expect(c.form!.dirty).toBeTrue();
    }));

    it('shows cleared endpoints as empty after Clear all', () => {
      const c = load({ heatbitEndpointsEditableS: 290 });
      spyOn(window, 'confirm').and.returnValue(true);
      c.clear();
      patch().flush(null);
      flushStale();
      expect(c.form!.value.heatbitApiUrl).toBe('');
      expect(c.form!.pristine).toBeTrue();
    });

    it('opens the endpoints after the unit was plugged in again', () => {
      const c = load({ heatbitEndpointsEditableS: 0 });
      c.info = { ...c.info, uptimeSeconds: 5000 };
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeTrue();
      click('heatbitMqtt');
      c.info = { ...c.info, uptimeSeconds: 8 };
      http.expectOne('/api/bitair/heatbit').flush(null, { status: 503, statusText: 'Starting' });
      c.info = { ...c.info, uptimeSeconds: 9 };
      http.expectOne('/api/bitair/heatbit').flush({ ...base, heatbitEndpointsEditableS: 591 });
      fixture.detectChanges();
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeFalse();
      expect(c.form!.value.heatbitMqtt).toBeFalse();
      expect(fixture.nativeElement.querySelector('[data-testid="heatbit-endpoint-lock"]').textContent).toContain('about 10 more min');
      c.info = { ...c.info, uptimeSeconds: 10 };
      http.expectNone('/api/bitair/heatbit');
    });

    it('counts the edit window down and locks the endpoints at the end', () => {
      const c = load({ heatbitEndpointsEditableS: 290 });
      c.info = { ...c.info, uptimeSeconds: 480 };
      expect(c.editableMin).toBe(2);
      c.form!.get('heatbitApiUrl')!.setValue('https://late.example.invalid');
      c.form!.get('heatbitApiUrl')!.markAsDirty();
      c.info = { ...c.info, uptimeSeconds: 600 };
      fixture.detectChanges();
      expect(c.form!.get('heatbitApiUrl')!.disabled).toBeTrue();
      expect(fixture.nativeElement.querySelector('[data-testid="heatbit-endpoint-lock"]').textContent).toContain('unplug the unit');
      // Other settings can still be saved without the refused address.
      click('heatbitMqtt');
      c.save();
      const req = patch();
      expect(req.request.body).toEqual({ heatbitMqtt: 0 });
      req.flush(null);
      http.match('/api/bitair/heatbit').forEach(r => r.flush({ ...base, heatbitEndpointsEditableS: 0 }));
    });

    it('says so when a save leaves out endpoint edits because the window closed', () => {
      const c = load({ heatbitEndpointsEditableS: 290 });
      const toastr = TestBed.inject(ToastrService);
      const warning = spyOn(toastr, 'warning');
      const success = spyOn(toastr, 'success');
      c.form!.get('heatbitApiUrl')!.setValue('https://late.example.invalid');
      c.form!.get('heatbitApiUrl')!.markAsDirty();
      c.info = { ...c.info, uptimeSeconds: 700 };

      // Only the endpoint was edited: nothing to send.
      c.save();
      http.expectNone(r => r.method === 'PATCH');
      expect(warning).toHaveBeenCalledOnceWith(jasmine.stringMatching('endpoint changes were not saved'));
      expect(success).not.toHaveBeenCalled();

      // With a switch: that one is saved, and the message doesn't claim more.
      click('heatbitMqtt');
      c.save();
      const req = patch();
      expect(req.request.body).toEqual({ heatbitMqtt: 0 });
      req.flush(null);
      http.match('/api/bitair/heatbit').forEach(r => r.flush({ ...base, heatbitEndpointsEditableS: 0 }));
      expect(warning).toHaveBeenCalledTimes(2);
      expect(success).toHaveBeenCalledOnceWith('Other Heatbit app link settings saved');

      // The edit is still there after the unit was plugged in again, and can be saved then.
      c.info = { ...c.info, uptimeSeconds: 8 };
      http.expectOne('/api/bitair/heatbit').flush({ ...base, heatbitEndpointsEditableS: 591 });
      expect(c.form!.dirty).toBeTrue();
      c.save();
      const again = patch();
      expect(again.request.body.heatbitApiUrl).toBe('https://late.example.invalid');
      again.flush(null);
      flushStale();
      expect(warning).toHaveBeenCalledTimes(2);
      expect(success.calls.mostRecent().args[0]).toBe('Heatbit app link settings saved');
    });
  });
});
