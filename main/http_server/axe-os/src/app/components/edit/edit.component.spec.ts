import { ComponentFixture, TestBed } from '@angular/core/testing';

import { EditComponent, boardHasDisplay } from './edit.component';
import { provideHttpClient } from '@angular/common/http';
import { provideToastr } from 'ngx-toastr';
import { provideRouter } from '@angular/router';
import { FormControl, FormGroup } from '@angular/forms';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { BehaviorSubject, Observable, of } from 'rxjs';
import { LiveDataService } from 'src/app/services/live-data.service';
import { SystemApiService } from 'src/app/services/system.service';
import { provideNoopAnimations } from '@angular/platform-browser/animations';

describe('EditComponent', () => {
  let component: EditComponent;
  let fixture: ComponentFixture<EditComponent>;

  beforeEach(() => {
    TestBed.configureTestingModule({
      imports: [EditComponent],
      providers: [provideHttpClient(), provideToastr(), provideRouter([])]
    });
    fixture = TestBed.createComponent(EditComponent);
    component = fixture.componentInstance;
    fixture.detectChanges();
  });

  it('should create', () => {
    expect(component).toBeTruthy();
  });

  it('should not offer the fixed ST7789 display as a selectable option', () => {
    expect(component.displays).not.toContain('ST7789 (320x170)');
  });

  it('shows the Display section unless the board is a Bitair (no display connected)', () => {
    expect(component.hasDisplay).toBeTrue();
    expect(boardHasDisplay('601')).toBeTrue();
    expect(boardHasDisplay(undefined)).toBeTrue();
    expect(boardHasDisplay('bitair')).toBeFalse();
  });

  it('should treat a fixed ST7789 display as non-configurable', () => {
    component.form = new FormGroup({
      display: new FormControl('ST7789 (320x170)')
    });

    expect(component.isDisplayConfigurable).toBeFalse();
  });
});

describe('EditComponent on a Bitair', () => {
  const ASIC_SHORT = { defaultFrequency: 600, frequencyOptions: [525, 600], defaultVoltage: 1200, voltageOptions: [1175, 1200] };
  const ASIC_FULL = {
    defaultFrequency: 600, frequencyOptions: [400, 450, 500, 525, 550, 575, 600, 625, 650, 675],
    defaultVoltage: 1200, voltageOptions: [1150, 1175, 1200, 1225, 1250],
  };

  async function load(info: any, opts: { uri?: string; asic?: any; info$?: Observable<any> } = {}):
      Promise<{ fixture: ComponentFixture<EditComponent>; el: HTMLElement }> {
    TestBed.configureTestingModule({
      imports: [EditComponent],
      providers: [
        provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideRouter([]), provideNoopAnimations(),
        { provide: LiveDataService, useValue: { info$: opts.info$ ?? of(info) } },
      ],
    });
    const fixture = TestBed.createComponent(EditComponent);
    if (opts.uri) fixture.componentInstance.uri = opts.uri;
    fixture.detectChanges();
    const http = TestBed.inject(HttpTestingController);
    if (opts.uri) http.expectOne(`${opts.uri}/api/system/info`).flush(info);
    http.expectOne(r => r.url.endsWith('/api/system/asic')).flush(opts.asic ?? ASIC_SHORT);
    await fixture.whenStable();
    fixture.detectChanges();
    return { fixture, el: fixture.nativeElement };
  }

  function pick(fixture: ComponentFixture<EditComponent>, mhz: number, mv: number): void {
    const form = fixture.componentInstance.form;
    form.patchValue({ frequency: mhz, coreVoltage: mv });
    // Like choosing in the dropdowns.
    form.controls['frequency'].markAsDirty();
    form.controls['coreVoltage'].markAsDirty();
    fixture.detectChanges();
  }

  const INFO = {
    boardVersion: 'bitair', frequency: 600, coreVoltage: 1200, autofanspeed: 0, minFanSpeed: 25, manualFanSpeed: 100,
    temptarget: 60, overheat_mode: 0, statsFrequency: 120, display: 'NONE', rotation: 0, invertscreen: 0, displayTimeout: -1,
  };

  it('hides the upstream fan controls and keeps the Temp target setpoint editable', async () => {
    const { fixture, el } = await load(INFO);
    expect(fixture.componentInstance.isBitair).toBeTrue();
    expect(el.textContent).not.toContain('Automatic Fan Control');
    expect(el.textContent).not.toContain('Minimum Fan Speed');
    expect(el.textContent).not.toContain('Could Cause Overheating');
    expect(el.querySelector('[data-testid="bitair-temp-target"]')?.textContent).toContain('Temp target');
    expect(el.querySelector('[data-testid="bitair-temp-target"] a')?.textContent).toContain('Air page');
    // autofanspeed is 0 (as after an upstream overheat): the setpoint is still enabled.
    expect(fixture.componentInstance.form.controls['temptarget'].enabled).toBeTrue();
    expect(el.querySelector('[data-testid="save-covers"]')?.textContent).toContain('Temp target setpoint');
  });

  // Findings C-1: dropdown pairs beyond the chip spec ask first, like Max.
  it('asks before saving a pair beyond the chip spec and then sends ocBeyondSpecAck', async () => {
    const { fixture, el } = await load(INFO, { asic: ASIC_FULL });
    const api = TestBed.inject(SystemApiService);
    const patch = spyOn(api, 'updateSystem').and.returnValue(of({}));
    for (const [mhz, mv] of [[675, 1225], [675, 1250], [650, 1250]]) {
      pick(fixture, mhz, mv);
      expect(el.querySelector('[data-testid="beyond-spec-note"]')?.textContent).toContain('beyond Heatbit');
      fixture.componentInstance.updateSystem();
      fixture.detectChanges();
      expect(patch).not.toHaveBeenCalled();
      expect(el.querySelector('[data-testid="beyond-spec-confirm"]')).not.toBeNull();
      (el.querySelector('[data-testid="beyond-spec-cancel"]') as HTMLButtonElement).click();
      fixture.detectChanges();
      expect(el.querySelector('[data-testid="beyond-spec-confirm"]')).toBeNull();
    }
    pick(fixture, 675, 1250);
    fixture.componentInstance.updateSystem();
    fixture.detectChanges();
    (el.querySelector('[data-testid="beyond-spec-yes"]') as HTMLButtonElement).click();
    expect(patch).toHaveBeenCalledTimes(1);
    const body = patch.calls.mostRecent().args[1];
    expect(body.frequency).toBe(675);
    expect(body.coreVoltage).toBe(1250);
    expect(body.ocBeyondSpecAck).toBe(1);
    // Saved: saving the same pair again doesn't ask twice.
    fixture.componentInstance.form.markAsDirty();
    fixture.componentInstance.updateSystem();
    expect(patch).toHaveBeenCalledTimes(2);
  });

  it('saves pairs within the spec without asking', async () => {
    const { fixture, el } = await load(INFO, { asic: ASIC_FULL });
    const patch = spyOn(TestBed.inject(SystemApiService), 'updateSystem').and.returnValue(of({}));
    pick(fixture, 650, 1225);
    expect(el.querySelector('[data-testid="beyond-spec-note"]')).toBeNull();
    fixture.componentInstance.updateSystem();
    expect(patch).toHaveBeenCalledTimes(1);
    expect(patch.calls.mostRecent().args[1].ocBeyondSpecAck).toBeUndefined();
  });

  it('keeps an already saved beyond-spec pair without asking again', async () => {
    const { fixture } = await load({ ...INFO, frequency: 675, coreVoltage: 1225 }, { asic: ASIC_FULL });
    const patch = spyOn(TestBed.inject(SystemApiService), 'updateSystem').and.returnValue(of({}));
    fixture.componentInstance.form.patchValue({ temptarget: 58 });
    fixture.componentInstance.form.markAsDirty();
    fixture.componentInstance.updateSystem();
    expect(patch).toHaveBeenCalledTimes(1);
    expect(fixture.componentInstance.pendingBeyondSpec).toBeFalse();
  });

  // The unit lowers its own pair while Settings is open (overheat recovery
  // saves 525/1175 as Custom): saving another field must not resend the pair
  // read at load, which the firmware refuses without ocBeyondSpecAck.
  it('leaves the pair out when only other fields changed after the unit lowered it', async () => {
    const info$ = new BehaviorSubject<any>({ ...INFO, frequency: 675, coreVoltage: 1225 });
    const { fixture } = await load(INFO, { asic: ASIC_FULL, info$ });
    expect(fixture.componentInstance.form.controls['frequency'].value).toBe(675);
    info$.next({ ...INFO, frequency: 525, coreVoltage: 1175 });
    const patch = spyOn(TestBed.inject(SystemApiService), 'updateSystem').and.returnValue(of({}));
    const temp = fixture.componentInstance.form.controls['temptarget'];
    temp.setValue(58);
    temp.markAsDirty();
    fixture.componentInstance.updateSystem();
    expect(fixture.componentInstance.pendingBeyondSpec).toBeFalse();
    expect(patch).toHaveBeenCalledTimes(1);
    const body = patch.calls.mostRecent().args[1];
    expect(body.temptarget).toBe(58);
    expect('frequency' in body).toBeFalse();
    expect('coreVoltage' in body).toBeFalse();
    expect(body.ocBeyondSpecAck).toBeUndefined();
  });

  // Findings L8-6: the firmware compares with the lowered pair, so re-picking
  // the pair read at load needs the confirmation too.
  it('asks when the pair read at load is picked again after the unit lowered it', async () => {
    const info$ = new BehaviorSubject<any>({ ...INFO, frequency: 675, coreVoltage: 1225 });
    const { fixture } = await load(INFO, { asic: ASIC_FULL, info$ });
    info$.next({ ...INFO, frequency: 525, coreVoltage: 1175 });
    const patch = spyOn(TestBed.inject(SystemApiService), 'updateSystem').and.returnValue(of({}));
    pick(fixture, 675, 1225);
    fixture.componentInstance.updateSystem();
    expect(patch).not.toHaveBeenCalled();
    expect(fixture.componentInstance.pendingBeyondSpec).toBeTrue();
    fixture.componentInstance.confirmBeyondSpec();
    expect(patch).toHaveBeenCalledTimes(1);
    expect(patch.calls.mostRecent().args[1].ocBeyondSpecAck).toBe(1);
  });

  // Findings C-4: in the Swarm modal the Air page link goes to that unit.
  it('links to the Air page of the unit it edits from Swarm', async () => {
    const { el } = await load(INFO, { uri: 'http://bitair-two.local' });
    const a = el.querySelector('[data-testid="temp-target-hint"] a') as HTMLAnchorElement;
    expect(a.getAttribute('href')).toBe('http://bitair-two.local/#/air');
    expect(a.getAttribute('target')).toBe('_blank');
    expect(a.textContent).toContain('Air page of that unit');
    expect(el.querySelector('[data-testid="save-covers"]')?.textContent).toContain('on that unit');
  });

  it('links to the local Air page on its own Settings page', async () => {
    const { el } = await load(INFO);
    const a = el.querySelector('[data-testid="temp-target-hint"] a') as HTMLAnchorElement;
    expect(a.getAttribute('href')).toBe('/air');
    expect(a.getAttribute('target')).toBeNull();
  });
});
