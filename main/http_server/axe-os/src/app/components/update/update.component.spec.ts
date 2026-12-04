import { ComponentFixture, TestBed } from '@angular/core/testing';

import { UpdateComponent } from './update.component';
import { ModalComponent } from '../modal/modal.component';
import { CheckboxComponent } from '../checkbox/checkbox.component';
import { FormsModule } from '@angular/forms';
import { ProgressbarComponent } from '../progressbar/progressbar.component';
import { provideHttpClient, HttpErrorResponse } from '@angular/common/http';
import { provideToastr } from 'ngx-toastr';
import { getHttpErrorMessage } from 'src/app/utils/error-handler';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { IMAGE_MARKER, sha256Hex } from 'src/app/bitair/update-checks';
import { LiveDataService } from 'src/app/services/live-data.service';
import { ToastrService } from 'ngx-toastr';
import { of } from 'rxjs';

describe('UpdateComponent', () => {
  let component: UpdateComponent;
  let fixture: ComponentFixture<UpdateComponent>;

  beforeEach(() => {
    TestBed.configureTestingModule({
      declarations: [UpdateComponent, ModalComponent],
      imports: [CheckboxComponent, ProgressbarComponent, FormsModule],
      providers: [provideHttpClient(), provideToastr()]
    });
    fixture = TestBed.createComponent(UpdateComponent);
    component = fixture.componentInstance;
    fixture.detectChanges();
  });

  it('should create', () => {
    expect(component).toBeTruthy();
  });

  describe('getHttpErrorMessage', () => {
    it('should format HttpErrorResponse with status 0 as network error', () => {
      const err = new HttpErrorResponse({ status: 0, statusText: 'Unknown Error' });
      const msg = getHttpErrorMessage(err);
      expect(msg).toBe('Network error or connection lost. The device may have restarted or disconnected.');
    });

    it('should format HttpErrorResponse with string error body', () => {
      const err = new HttpErrorResponse({ status: 500, error: 'Write Error' });
      const msg = getHttpErrorMessage(err);
      expect(msg).toBe('Write Error');
    });

    it('should format HttpErrorResponse with JSON error body containing message', () => {
      const err = new HttpErrorResponse({ status: 500, error: { message: 'Out of flash memory' } });
      const msg = getHttpErrorMessage(err);
      expect(msg).toBe('Out of flash memory');
    });

    it('should format HttpErrorResponse with ProgressEvent error body', () => {
      const progressEvent = new ProgressEvent('error');
      const err = new HttpErrorResponse({ status: 500, error: progressEvent, statusText: 'Server Error' });
      const msg = getHttpErrorMessage(err);
      expect(msg).toBe('Upload failed: network error or connection closed.');
    });

    it('should format generic Error object message', () => {
      const err = new Error('Disk full');
      const msg = getHttpErrorMessage(err);
      expect(msg).toBe('Disk full');
    });

    it('should return string directly', () => {
      const msg = getHttpErrorMessage('Custom direct string error');
      expect(msg).toBe('Custom direct string error');
    });

    it('should return fallback message for null/undefined/other types', () => {
      expect(getHttpErrorMessage(null)).toBe('An unknown error occurred.');
      expect(getHttpErrorMessage(undefined)).toBe('An unknown error occurred.');
      expect(getHttpErrorMessage(123)).toBe('An unknown error occurred.');
    });

    it('should append device URI if provided', () => {
      const err = new HttpErrorResponse({ status: 500, error: 'Write Error' });
      const msg = getHttpErrorMessage(err, '192.168.1.10');
      expect(msg).toBe('Write Error (Device: 192.168.1.10)');
    });
  });
});

describe('UpdateComponent on Bitair builds', () => {
    let component: UpdateComponent;
    let fixture: ComponentFixture<UpdateComponent>;
    let http: HttpTestingController;

    function image(project: string, version: string, marker = true): Uint8Array {
      const b = new Uint8Array(2048);
      b[0] = 0xe9; b[12] = 9;
      b.set([0x32, 0x54, 0xcd, 0xab], 32);
      b.set(new TextEncoder().encode(version), 48);
      b.set(new TextEncoder().encode(project), 80);
      if (marker) b.set(new TextEncoder().encode(IMAGE_MARKER), 1500);
      return b;
    }

    let toastr: jasmine.SpyObj<ToastrService>;

    beforeEach(() => {
      toastr = jasmine.createSpyObj('ToastrService', ['success', 'error']);
      const info = { boardVersion: 'bitair', purifierFanMode: 'auto', version: 'v2.15.4-air.1', updateRepo: 'vortexopenclaw/axeair', projectName: 'AxeAir' };
      TestBed.configureTestingModule({
        declarations: [UpdateComponent, ModalComponent],
        imports: [CheckboxComponent, ProgressbarComponent, FormsModule],
        providers: [
          provideHttpClient(), provideHttpClientTesting(),
          { provide: ToastrService, useValue: toastr },
          { provide: LiveDataService, useValue: { info$: of(info), connected$: of(false) } },
        ]
      });
      fixture = TestBed.createComponent(UpdateComponent);
      component = fixture.componentInstance;
      component.bitair = true;
      http = TestBed.inject(HttpTestingController);
    });

    it('uses the repository the firmware reports, upstream otherwise', () => {
      expect(component.repoFor({ updateRepo: 'vortexopenclaw/axeair' } as any)).toBe('vortexopenclaw/axeair');
      expect(component.repoFor({ updateRepo: 'not a repo' } as any)).toBe('bitaxeorg/esp-miner');
      expect(component.repoFor({} as any)).toBe('bitaxeorg/esp-miner');
    });

    it('refuses a SHA256SUMS mismatch before any upload', async () => {
      const bin = new File([image('esp-miner', 'v2.15.4-air.2') as BlobPart], 'esp-miner.bin');
      const sums = new File([`${'0'.repeat(64)}  esp-miner.bin\n`], 'SHA256SUMS');
      await component.bitairManualUpdate([bin, sums]);
      http.expectNone(() => true);
      expect(toastr.error).toHaveBeenCalledWith(jasmine.stringMatching('Checksum mismatch'));
    });

    it('refuses Heatbit stock and upstream images', async () => {
      await component.bitairManualUpdate([new File([image('bitair-miner', '0.0.38', false) as BlobPart], 'esp-miner.bin')]);
      await component.bitairManualUpdate([new File([image('esp-miner', 'v2.15.4', false) as BlobPart], 'esp-miner.bin')]);
      http.expectNone(() => true);
      expect(toastr.error.calls.count()).toBe(2);
      expect(toastr.error.calls.argsFor(0)[0]).toContain('Return to Heatbit');
      expect(toastr.error.calls.argsFor(1)[0]).toContain('upstream');
    });

    it('asks once before replacing the stock copy, then uploads with the checksum', async () => {
      const bytes = image('esp-miner', 'v2.15.4-air.2');
      const sha = sha256Hex(bytes);
      const bin = new File([bytes as BlobPart], 'esp-miner.bin');
      const sums = new File([`${sha}  esp-miner.bin\n`], 'SHA256SUMS');
      fixture.detectChanges();
      await component.bitairManualUpdate([bin, sums]);
      http.expectOne('/api/bitair/ota').flush({
        slots: [], otaTarget: 'ota_1', otaTargetHoldsStock: 1, otaTargetVersion: '0.0.38', otaStockFallback: 'factory',
        otaPolicy: 'replace-stock-ack-required', stockSlot: 'ota_1', stockVersion: '0.0.38',
      });
      http.expectNone(r => r.url.startsWith('/api/system/OTA'));
      expect(component.pending).toBeTruthy();
      component.confirmReplaceStock();
      const req = http.expectOne('/api/system/OTA?replaceStock=1');
      expect(req.request.headers.get('X-Image-SHA256')).toBe(sha);
      req.flush('ok');
    });

    it('refuses when the target holds the only stock copy', async () => {
      await component.bitairManualUpdate([new File([image('esp-miner', 'v2.15.4-air.2') as BlobPart], 'esp-miner.bin')]);
      http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'only-stock-copy' });
      http.expectNone(r => r.url.startsWith('/api/system/OTA'));
      expect(toastr.error).toHaveBeenCalledWith(jasmine.stringMatching('only Heatbit stock'));
    });

    it('uploads directly when no stock copy is affected', async () => {
      await component.bitairManualUpdate([new File([image('esp-miner', 'v2.15.4-air.2') as BlobPart], 'esp-miner.bin')]);
      http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
      const req = http.expectOne('/api/system/OTA');
      expect(req.request.headers.has('X-Image-SHA256')).toBeFalse();
      req.flush('ok');
    });
  });
