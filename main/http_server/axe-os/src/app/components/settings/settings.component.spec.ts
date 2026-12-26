import { ComponentFixture, TestBed, discardPeriodicTasks, fakeAsync, flush } from '@angular/core/testing';

import { SettingsComponent } from './settings.component';
import { EditComponent } from '../edit/edit.component';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideToastr } from 'ngx-toastr';
import { provideRouter } from '@angular/router';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { of } from 'rxjs';
import { LiveDataService } from '../../services/live-data.service';
import { SystemApiService } from '../../services/system.service';
import { BitairPreset } from '../../bitair/bitair.models';

describe('SettingsComponent', () => {
  let component: SettingsComponent;
  let fixture: ComponentFixture<SettingsComponent>;

  beforeEach(() => {
    TestBed.configureTestingModule({
      imports: [SettingsComponent, EditComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideRouter([])]
    });
    fixture = TestBed.createComponent(SettingsComponent);
    component = fixture.componentInstance;
    fixture.detectChanges();
  });

  it('should create', () => {
    expect(component).toBeTruthy();
  });
});

// Findings FX-2: a preset tile changes the pair the firmware holds. The form's
// beyond-spec prompt has to compare against that pair, like the firmware does.
describe('SettingsComponent on a Bitair after a preset tile', () => {
  const ASIC = {
    defaultFrequency: 600, frequencyOptions: [400, 450, 500, 525, 550, 575, 600, 625, 650, 675],
    defaultVoltage: 1200, voltageOptions: [1150, 1175, 1200, 1225, 1250],
  };
  const INFO = {
    boardVersion: 'bitair', frequency: 600, coreVoltage: 1200, autofanspeed: 0, minFanSpeed: 25, manualFanSpeed: 100,
    temptarget: 60, overheat_mode: 0, statsFrequency: 120, display: 'NONE', rotation: 0, invertscreen: 0, displayTimeout: -1,
  };
  const STOCK = { id: 'stock', label: 'Stock', frequency: 600, coreVoltage: 1200 } as BitairPreset;
  const MAX = { id: 'max', label: 'Max', frequency: 675, coreVoltage: 1225 } as BitairPreset;

  function load(info: any): { fixture: ComponentFixture<SettingsComponent>; edit: EditComponent } {
    TestBed.configureTestingModule({
      imports: [SettingsComponent, EditComponent],
      providers: [
        provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideRouter([]), provideNoopAnimations(),
        { provide: LiveDataService, useValue: { info$: of(info) } },
      ],
    });
    const fixture = TestBed.createComponent(SettingsComponent);
    fixture.detectChanges();
    const http = TestBed.inject(HttpTestingController);
    http.expectOne(r => r.url.endsWith('/api/system/asic')).flush(ASIC);
    // fakeAsync: the other Bitair sections keep requests open (no
    // whenStable), and no real timer turn lets another spec's traffic in.
    flush();
    fixture.detectChanges();
    const edit = fixture.componentInstance.editComponent;
    expect(edit.isBitair).toBeTrue();
    return { fixture, edit };
  }

  it('saves other settings after the Max tile without asking for Max again', fakeAsync(() => {
    const { fixture, edit } = load(INFO);
    const patch = spyOn(TestBed.inject(SystemApiService), 'updateSystem').and.returnValue(of({}));
    fixture.componentInstance.onPresetApplied(MAX);   // the firmware holds 675/1225 now
    edit.form.patchValue({ temptarget: 58 });
    edit.form.markAsDirty();
    edit.updateSystem();
    expect(edit.pendingBeyondSpec).toBeFalse();
    expect(patch).toHaveBeenCalledTimes(1);
    const body = patch.calls.mostRecent().args[1];
    // The pair wasn't touched in the form: it stays out, the firmware keeps 675/1225.
    expect('frequency' in body).toBeFalse();
    expect('coreVoltage' in body).toBeFalse();
    expect(body.temptarget).toBe(58);
    expect(body.ocBeyondSpecAck).toBeUndefined();
    discardPeriodicTasks();
  }));

  // Findings L8-2
  it('keeps other unsaved edits when a preset tile is applied', fakeAsync(() => {
    const { fixture, edit } = load(INFO);
    const patch = spyOn(TestBed.inject(SystemApiService), 'updateSystem').and.returnValue(of({}));
    edit.form.controls['temptarget'].setValue(50);
    edit.form.controls['temptarget'].markAsDirty();
    edit.form.controls['frequency'].markAsDirty();
    fixture.componentInstance.onPresetApplied(MAX);
    expect(edit.form.dirty).toBeTrue();
    expect(edit.sendsPair).toBeFalse();
    edit.updateSystem();
    expect(patch).toHaveBeenCalledTimes(1);
    const body = patch.calls.mostRecent().args[1];
    expect(body.temptarget).toBe(50);
    expect('frequency' in body).toBeFalse();
    discardPeriodicTasks();
  }));

  it('asks and sends ocBeyondSpecAck when going back to 675/1225 by hand after the Stock tile', fakeAsync(() => {
    const { fixture, edit } = load({ ...INFO, frequency: 675, coreVoltage: 1225 });
    const patch = spyOn(TestBed.inject(SystemApiService), 'updateSystem').and.returnValue(of({}));
    fixture.componentInstance.onPresetApplied(STOCK);   // the firmware holds 600/1200 now
    edit.form.patchValue({ frequency: 675, coreVoltage: 1225 });
    edit.form.controls['frequency'].markAsDirty();   // like choosing in the dropdowns
    edit.form.controls['coreVoltage'].markAsDirty();
    edit.updateSystem();
    expect(edit.pendingBeyondSpec).toBeTrue();
    expect(patch).not.toHaveBeenCalled();
    edit.confirmBeyondSpec();
    expect(patch).toHaveBeenCalledTimes(1);
    const body = patch.calls.mostRecent().args[1];
    expect(body.frequency).toBe(675);
    expect(body.coreVoltage).toBe(1225);
    expect(body.ocBeyondSpecAck).toBe(1);
    discardPeriodicTasks();
  }));
});
