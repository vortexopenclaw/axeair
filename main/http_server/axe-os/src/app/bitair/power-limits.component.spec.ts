import { ComponentFixture, TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { provideToastr } from 'ngx-toastr';
import { PowerLimitsComponent } from './power-limits.component';

const BASE = {
  boardVersion: 'bitair', frequency: 700, coreVoltage: 1250, inputCurrentLimit: 2.0, inputCurrentTrip: 2.5,
  inputFuseRating: 3, inputCurrentEstimate: 1.96, inputPowerEstimate: 29.4, inputEstimateVbus: 15.0,
  corePowerMeasured: 20.1, frequencyEffective: 675, powerLimiterFreqCap: 675, powerLimiterState: 'limiting',
  powerLimiterStepDowns: 1, powerLimiterTrips: 0, powerLimiterLastEvent: 'step-down', powerLimiterLastReason: 'input-current',
  powerLimiterLastEventAgeS: 12,
};

describe('PowerLimitsComponent', () => {
  let fixture: ComponentFixture<PowerLimitsComponent>;
  let http: HttpTestingController;
  let el: HTMLElement;

  function setup(extra: any = {}) {
    TestBed.configureTestingModule({
      imports: [PowerLimitsComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations()],
    });
    fixture = TestBed.createComponent(PowerLimitsComponent);
    fixture.componentInstance.info = { ...BASE, ...extra } as any;
    http = TestBed.inject(HttpTestingController);
    fixture.detectChanges();
    el = fixture.nativeElement;
  }

  afterEach(() => http.verify());

  it('shows the estimate, the limit and that it is limiting', () => {
    setup();
    expect(el.querySelector('[data-testid="input-current"]')?.textContent).toContain('1.96 A');
    expect(el.querySelector('[data-testid="limiter-state"]')?.textContent).toContain('Limiting');
    expect(el.querySelector('[data-testid="effective-frequency"]')?.textContent).toContain('675 MHz');
    expect(el.querySelector('[data-testid="effective-frequency"]')?.textContent).toContain('set 700');
    expect(el.querySelector('[data-testid="power-alert"]')).toBeNull();
  });

  it('names the reason when the thermal step-down limits the frequency', () => {
    setup({ frequency: 675, frequencyEffective: 625, powerLimiterFreqCap: 0, powerLimiterState: 'ok',
            frequencyLimitMhz: 625, frequencyLimitReason: 'chip-temp' });
    const t = el.querySelector('[data-testid="effective-frequency"]')?.textContent ?? '';
    expect(t).toContain('625 MHz');
    expect(t).toContain('set 675');
    expect(t).toContain('chip temp');
  });

  it('saves a lower limit without acknowledgement', () => {
    setup();
    fixture.componentInstance.limitA = 1.5;
    fixture.componentInstance.dirty = true;
    fixture.componentInstance.saveLimit();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ inputCurrentLimitMa: 1500 });
    req.flush(null);
  });

  it('needs the beyond-spec box above 2.0 A and sends the acknowledgement', () => {
    setup();
    fixture.componentInstance.limitA = 2.2;
    fixture.componentInstance.saveLimit();
    http.expectNone(r => r.method === 'PATCH');
    fixture.componentInstance.setBeyond(true);
    fixture.componentInstance.limitA = 2.4;            // clamped to the hard ceiling
    fixture.componentInstance.saveLimit();
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ inputCurrentLimitMa: 2250, inputBeyondSpecAck: 1 });
    req.flush(null);
    fixture.componentInstance.setBeyond(false);
    expect(fixture.componentInstance.limitA).toBe(2.0);
  });

  it('shows the trip alert and clears a latch', () => {
    setup({ powerLimiterState: 'latched', powerLimiterPaused: 1, powerLimiterTrips: 3 });
    expect(el.querySelector('[data-testid="power-alert"]')?.textContent).toContain('repeated');
    (el.querySelector('[data-testid="power-clear"]') as HTMLButtonElement).click();
    const req = http.expectOne('/api/bitair/power-clear');
    expect(req.request.method).toBe('POST');
    req.flush({ message: 'Power trip cleared' });
  });

  it('keeps an edit made while a save is running', () => {
    setup();
    const c = fixture.componentInstance;
    c.limitA = 1.5;
    c.dirty = true;
    c.saveLimit();
    c.limitA = 1.2;
    http.expectOne(r => r.method === 'PATCH').flush(null);
    c.info = { ...BASE, inputCurrentLimit: 1.5 } as any;
    expect(c.limitA).toBe(1.2);
    expect(c.dirty).toBeTrue();
    c.saveLimit();
    http.expectOne(r => r.method === 'PATCH' && r.body.inputCurrentLimitMa === 1200).flush(null);
    expect(c.dirty).toBeFalse();
  });
});
