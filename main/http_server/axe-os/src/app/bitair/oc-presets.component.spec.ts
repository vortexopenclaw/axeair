import { ComponentFixture, TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { provideToastr } from 'ngx-toastr';
import { OcPresetsComponent } from './oc-presets.component';
import { MOCK_PRESETS } from './bitair-api.service';

const PRESETS = {
  presets: [
    { id: 'stock', label: 'Stock', frequency: 600, coreVoltage: 1200, minFanMode: 'silent', expectedPowerW: 20.0, expectedHashrate: 1224, beyondSpec: false },
    { id: 'performance', label: 'Performance', frequency: 650, coreVoltage: 1200, minFanMode: 'silent', expectedPowerW: 21.3, expectedHashrate: 1326, beyondSpec: false },
    { id: 'max', label: 'Max', frequency: 675, coreVoltage: 1225, minFanMode: 'silent', expectedPowerW: 22.6, expectedHashrate: 1377, beyondSpec: true, expectedCoreW: 19.4, expectedInputA: 1.79 },
  ],
  specPowerW: 25, specChipW: 17, stepDownChipTemp: 67, stepDownVrTemp: 80, powerLimitMax: 30, presetTargetA: 1.8,
};

describe('OcPresetsComponent', () => {
  let fixture: ComponentFixture<OcPresetsComponent>;
  let http: HttpTestingController;
  let el: HTMLElement;

  beforeEach(() => {
    TestBed.configureTestingModule({
      imports: [OcPresetsComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations()],
    });
    fixture = TestBed.createComponent(OcPresetsComponent);
    fixture.componentInstance.info = { boardVersion: 'bitair', ocPreset: 'stock', ocPresetActive: 'stock', ocPowerLimit: 28, ocAutoStepDown: 1, frequency: 600, coreVoltage: 1200 } as any;
    http = TestBed.inject(HttpTestingController);
    fixture.detectChanges();
    http.expectOne('/api/bitair/presets').flush(PRESETS);
    fixture.detectChanges();
    el = fixture.nativeElement;
  });

  afterEach(() => http.verify());

  it('marks the active preset and the one beyond spec', () => {
    expect(el.querySelector('[data-testid="preset-stock"]')?.getAttribute('aria-pressed')).toBe('true');
    expect(el.querySelector('[data-testid="preset-max"]')?.textContent).toContain('Beyond spec');
    expect(el.querySelector('[data-testid="preset-performance"]')?.textContent).not.toContain('Beyond');
    expect(el.querySelector('[data-testid="preset-input-max"]')?.textContent).toContain('1.79 A');
  });

  it('applies a normal preset right away', () => {
    (el.querySelector('[data-testid="preset-performance"]') as HTMLButtonElement).click();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ ocPreset: 'performance' });
    req.flush(null);
  });

  it('asks for confirmation before Max and sends the acknowledgement', () => {
    (el.querySelector('[data-testid="preset-max"]') as HTMLButtonElement).click();
    fixture.detectChanges();
    http.expectNone(r => r.method === 'PATCH');
    expect(el.querySelector('[data-testid="max-confirm"]')).not.toBeNull();
    (el.querySelector('[data-testid="max-confirm-yes"]') as HTMLButtonElement).click();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ ocPreset: 'max', ocBeyondSpecAck: 1 });
    req.flush(null);
  });

  it('shows the thermal step-down limit and saves a lower chip limit', () => {
    fixture.componentInstance.info = { boardVersion: 'bitair', ocPreset: 'custom', ocPresetActive: 'custom', ocPowerLimit: 28,
      ocAutoStepDown: 1, ocChipLimitC: 67, frequency: 675, coreVoltage: 1225, frequencyLimitMhz: 625,
      frequencyLimitReason: 'chip-temp', thermalLimitMhz: 625, thermalLimitReason: 'chip-temp', thermalLimitSteps: 2 } as any;
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="stepdown-status"]')?.textContent).toContain('Limited to 625 MHz (chip temp)');
    expect(el.querySelector('[data-testid="chip-limit-value"]')?.textContent).toContain('67');
    fixture.componentInstance.chipLimit = 55.4;
    fixture.componentInstance.chipDirty = true;
    fixture.componentInstance.saveChipLimit();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ ocChipLimitC: 55 });
    req.flush(null);
  });

  it('shows nothing when the frequency is not limited', () => {
    fixture.componentInstance.info = { boardVersion: 'bitair', ocPreset: 'stock', ocPresetActive: 'stock', ocPowerLimit: 28,
      ocAutoStepDown: 1, frequency: 600, coreVoltage: 1200, frequencyLimitMhz: 0, frequencyLimitReason: 'none' } as any;
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="stepdown-status"]')).toBeNull();
  });

  it('shows the air.7 Stock point and a Light minimum fan', () => {
    expect(el.querySelector('[data-testid="preset-stock"]')?.textContent).toContain('600 MHz · 1200 mV');
    expect(el.querySelector('[data-testid="preset-performance"]')?.textContent).toContain('650 MHz · 1200 mV');
    expect(fixture.componentInstance.presetTip(PRESETS.presets[2] as any)).toContain('fan at least Light');
  });

  it('has no Quiet tile, also with the fallback table', () => {
    expect(el.querySelector('[data-testid="preset-quiet"]')).toBeNull();
    expect(el.querySelectorAll('button.preset').length).toBe(PRESETS.presets.length);
    expect(MOCK_PRESETS.presets.some(p => (p.id as string) === 'quiet')).toBeFalse();
  });

  it('keeps the fallback preset table in step with the firmware', () => {
    const pts = MOCK_PRESETS.presets.map(p => `${p.id} ${p.frequency}/${p.coreVoltage} ${p.minFanMode}`);
    expect(pts).toEqual(['stock 600/1200 silent', 'performance 650/1200 silent', 'max 675/1225 silent']);
    expect(MOCK_PRESETS.presets.map(p => p.expectedInputA)).toEqual([1.54, 1.66, 1.79]);
    expect(MOCK_PRESETS.presets.every(p => (p.expectedInputA ?? 9) <= 1.8)).toBeTrue();
  });

  it('puts Auto Step-down back to the unit setting when the save fails', async () => {
    const settle = async () => {
      fixture.detectChanges();
      await new Promise(r => setTimeout(r));
      fixture.detectChanges();
    };
    const c = fixture.componentInstance;
    const box = el.querySelector('#ocAutoStepDown') as HTMLInputElement;
    await settle();
    expect(box.checked).toBeTrue();
    box.click();
    fixture.detectChanges();
    http.expectOne(r => r.method === 'PATCH').flush(null, { status: 500, statusText: 'Server Error' });
    c.info = { ...c.info };
    await settle();
    expect(box.checked).toBeTrue();
    // Later changes on the unit still show, and the box can be used again.
    c.info = { ...c.info, ocAutoStepDown: 0 };
    await settle();
    expect(box.checked).toBeFalse();
    box.click();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ ocAutoStepDown: 1 });
    req.flush(null);
  });

  it('keeps chip and power limit edits made while a save is running', () => {
    const c = fixture.componentInstance;
    c.chipLimit = 60;
    c.chipDirty = true;
    c.saveChipLimit();
    c.chipLimit = 55;
    http.expectOne(r => r.method === 'PATCH').flush(null);
    c.powerLimit = 25;
    c.powerDirty = true;
    c.savePowerLimit();
    c.powerLimit = 20;
    http.expectOne(r => r.method === 'PATCH').flush(null);
    c.info = { ...c.info, ocChipLimitC: 60, ocPowerLimit: 25 };
    expect(c.chipLimit).toBe(55);
    expect(c.powerLimit).toBe(20);
    c.saveChipLimit();
    c.savePowerLimit();
    http.match(r => r.method === 'PATCH').forEach(r => r.flush(null));
    expect(c.chipDirty).toBeFalse();
    expect(c.powerDirty).toBeFalse();
  });
});
