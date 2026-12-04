import { ComponentFixture, TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideToastr } from 'ngx-toastr';
import { OcPresetsComponent } from './oc-presets.component';

const PRESETS = {
  presets: [
    { id: 'quiet', label: 'Quiet', frequency: 525, coreVoltage: 1150, minFanMode: 'silent', expectedPowerW: 15, expectedHashrate: 1071, beyondSpec: false },
    { id: 'stock', label: 'Stock', frequency: 600, coreVoltage: 1150, minFanMode: 'silent', expectedPowerW: 18.8, expectedHashrate: 1224, beyondSpec: false },
    { id: 'max', label: 'Max', frequency: 675, coreVoltage: 1225, minFanMode: 'turbo', expectedPowerW: 22.6, expectedHashrate: 1377, beyondSpec: true, expectedCoreW: 19.4, expectedInputA: 1.79 },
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
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr()],
    });
    fixture = TestBed.createComponent(OcPresetsComponent);
    fixture.componentInstance.info = { boardVersion: 'bitair', ocPreset: 'stock', ocPresetActive: 'stock', ocPowerLimit: 28, ocAutoStepDown: 1, frequency: 600, coreVoltage: 1150 } as any;
    http = TestBed.inject(HttpTestingController);
    fixture.detectChanges();
    http.expectOne('/api/bitair/presets').flush(PRESETS);
    fixture.detectChanges();
    el = fixture.nativeElement;
  });

  afterEach(() => http.verify());

  it('marks the active preset and the one beyond spec', () => {
    expect(el.querySelector('[data-testid="preset-stock"]')?.getAttribute('aria-pressed')).toBe('true');
    expect(el.querySelector('[data-testid="preset-max"]')?.textContent).toContain('Beyond Heatbit');
    expect(el.querySelector('[data-testid="preset-quiet"]')?.textContent).not.toContain('Beyond');
    expect(el.querySelector('[data-testid="preset-input-max"]')?.textContent).toContain('1.79 A');
  });

  it('applies a normal preset right away', () => {
    (el.querySelector('[data-testid="preset-quiet"]') as HTMLButtonElement).click();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ ocPreset: 'quiet' });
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
});
