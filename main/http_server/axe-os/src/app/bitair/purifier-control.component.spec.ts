import { ComponentFixture, TestBed, fakeAsync, tick } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideRouter } from '@angular/router';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { provideToastr } from 'ngx-toastr';
import { PurifierControlComponent } from './purifier-control.component';

describe('PurifierControlComponent', () => {
  let fixture: ComponentFixture<PurifierControlComponent>;
  let http: HttpTestingController;
  let el: HTMLElement;

  beforeEach(() => {
    TestBed.configureTestingModule({
      imports: [PurifierControlComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr(), provideNoopAnimations(), provideRouter([])],
    });
    fixture = TestBed.createComponent(PurifierControlComponent);
    fixture.componentInstance.info = {
      boardVersion: 'bitair', temptarget: 60, purifierFanMode: 'manual', purifierManualFanPercent: 40, ledBrightness: 80, nightMode: 0,
    } as any;
    http = TestBed.inject(HttpTestingController);
    fixture.detectChanges();
    el = fixture.nativeElement;
  });

  afterEach(() => http.verify());

  function moveSlider(v: number): void {
    const slider = el.querySelector('[data-testid="manual-speed"] input[type="range"]') as HTMLInputElement;
    slider.value = String(v);
    slider.dispatchEvent(new Event('input'));
    fixture.detectChanges();
  }

  it('drops a pending manual speed when another mode is picked', fakeAsync(() => {
    tick();
    moveSlider(55);
    tick(300);
    (el.querySelector('[data-testid="fan-mode-off"]') as HTMLButtonElement).click();
    tick(1000);
    const sent = http.match(r => r.method === 'PATCH');
    expect(sent.map(r => r.request.body)).toEqual([{ purifierFanMode: 'off' }]);
    sent.forEach(r => r.flush(null));
    // The slider follows the unit again.
    fixture.componentInstance.info = { ...fixture.componentInstance.info, purifierManualFanPercent: 40 };
    expect(fixture.componentInstance.manual).toBe(40);
  }));

  it('still saves the manual speed after the slider rests', fakeAsync(() => {
    tick();
    moveSlider(55);
    tick(600);
    const req = http.expectOne(r => r.method === 'PATCH');
    expect(req.request.body).toEqual({ purifierFanMode: 'manual', purifierManualFanPercent: 55 });
    req.flush(null);
  }));

  it('puts Night mode back to the unit setting when the save fails', async () => {
    const box = el.querySelector('#bitairNightMode') as HTMLInputElement;
    await settle();
    box.click();
    fixture.detectChanges();
    http.expectOne(r => r.method === 'PATCH').flush(null, { status: 500, statusText: 'Server Error' });
    fixture.componentInstance.info = { ...fixture.componentInstance.info };
    await settle();
    expect(box.checked).toBeFalse();
  });

  async function settle(): Promise<void> {
    fixture.detectChanges();
    await new Promise(r => setTimeout(r));
    fixture.detectChanges();
  }
});
