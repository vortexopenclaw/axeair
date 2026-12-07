import { ComponentFixture, TestBed } from '@angular/core/testing';

import { EditComponent, boardHasDisplay } from './edit.component';
import { provideHttpClient } from '@angular/common/http';
import { provideToastr } from 'ngx-toastr';
import { provideRouter } from '@angular/router';
import { FormControl, FormGroup } from '@angular/forms';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { of } from 'rxjs';
import { LiveDataService } from 'src/app/services/live-data.service';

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
  async function load(info: any): Promise<{ fixture: ComponentFixture<EditComponent>; el: HTMLElement }> {
    TestBed.configureTestingModule({
      imports: [EditComponent],
      providers: [
        provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideRouter([]),
        { provide: LiveDataService, useValue: { info$: of(info) } },
      ],
    });
    const fixture = TestBed.createComponent(EditComponent);
    fixture.detectChanges();
    const http = TestBed.inject(HttpTestingController);
    http.expectOne(r => r.url.endsWith('/api/system/asic')).flush({
      defaultFrequency: 600, frequencyOptions: [525, 600], defaultVoltage: 1200, voltageOptions: [1175, 1200],
    });
    await fixture.whenStable();
    fixture.detectChanges();
    return { fixture, el: fixture.nativeElement };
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
});
