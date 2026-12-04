import { ComponentFixture, TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { provideToastr } from 'ngx-toastr';
import { ReturnToStockComponent } from './return-to-stock.component';

const STATUS = {
  slots: [], projectName: 'AxeAir', updateRepo: 'vortexopenclaw/axeair', otaTarget: 'ota_1', otaTargetHoldsStock: 1,
  otaTargetVersion: '0.0.38', otaStockFallback: 'factory', otaPolicy: 'replace-stock-ack-required', stockSlot: 'ota_1',
  stockVersion: '0.0.38',
};

describe('ReturnToStockComponent', () => {
  let fixture: ComponentFixture<ReturnToStockComponent>;
  let http: HttpTestingController;
  let el: HTMLElement;

  beforeEach(() => {
    TestBed.configureTestingModule({
      imports: [ReturnToStockComponent],
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr()],
    });
    fixture = TestBed.createComponent(ReturnToStockComponent);
    fixture.componentInstance.info = { boardVersion: 'bitair', projectName: 'AxeAir' } as any;
    http = TestBed.inject(HttpTestingController);
    fixture.detectChanges();
    el = fixture.nativeElement;
  });

  afterEach(() => http.verify());

  it('names the stock slot and asks before switching', () => {
    http.expectOne('/api/bitair/ota').flush(STATUS);
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="stock-target"]')?.textContent).toContain('0.0.38');
    expect(el.querySelector('[data-testid="stock-target"]')?.textContent).toContain('ota_1');
    (el.querySelector('[data-testid="rts-start"]') as HTMLButtonElement).click();
    fixture.detectChanges();
    http.expectNone('/api/bitair/return-to-stock');
    expect(el.querySelector('[data-testid="rts-confirm"]')?.textContent).toContain('USB');
    expect(el.querySelector('[data-testid="rts-efuse-warning"]')?.textContent).toContain('eFuse');
    (el.querySelector('[data-testid="rts-yes"]') as HTMLButtonElement).click();
    const req = http.expectOne('/api/bitair/return-to-stock');
    expect(req.request.body).toEqual({ confirm: 'return-to-stock' });
    req.flush({ message: 'Next boot: Heatbit firmware 0.0.38 in ota_1. Restarting.' });
  });

  it('disables the action when no stock image is left', () => {
    http.expectOne('/api/bitair/ota').flush({ ...STATUS, stockSlot: '', stockVersion: '' });
    fixture.detectChanges();
    expect(el.querySelector('[data-testid="no-stock"]')).not.toBeNull();
    expect((el.querySelector('[data-testid="rts-start"]') as HTMLButtonElement).disabled).toBeTrue();
  });
});
