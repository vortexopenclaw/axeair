import { ComponentFixture, TestBed, fakeAsync, tick } from '@angular/core/testing';

import { UpdateComponent, INSTALL_POLL_MS } from './update.component';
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
      // Testing backend: a real HttpClient sends requests from the test browser to the generated API root.
      providers: [provideHttpClient(), provideHttpClientTesting(), provideToastr()]
    });
    fixture = TestBed.createComponent(UpdateComponent);
    component = fixture.componentInstance;
    fixture.detectChanges();
  });

  it('should create', () => {
    expect(component).toBeTruthy();
  });

  describe('simpleMarkdownParser', () => {
    function render(markdown: string): HTMLElement {
      const div = document.createElement('div');
      div.innerHTML = component.simpleMarkdownParser(markdown);
      return div;
    }

    it('renders a Markdown link to GitHub as one link', () => {
      const div = render('follow [Install](https://github.com/vortexopenclaw/axeair#install) in the README.');
      const links = div.querySelectorAll('a');
      expect(links.length).toBe(1);
      expect(links[0].getAttribute('href')).toBe('https://github.com/vortexopenclaw/axeair#install');
      expect(div.textContent).toBe('follow Install in the README.');
    });

    it('still links bare pull request URLs and usernames', () => {
      const div = render('* Fix by @duckAxe in https://github.com/bitaxeorg/ESP-Miner/pull/1114.');
      const links = Array.from(div.querySelectorAll('a'));
      expect(links.map(a => a.getAttribute('href'))).toEqual(['https://github.com/duckAxe', 'https://github.com/bitaxeorg/ESP-Miner/pull/1114']);
      expect(div.textContent).toBe('Fix by @duckAxe in #1114.');
    });

    // The layout of our release notes. GitHub returns the line endings the
    // notes were made with: LF from the release workflow, CRLF from its web editor.
    const NOTES = [
      'Firmware for the Heatbit Bitair, based on AxeOS (ESP-Miner) v2.15.4.', '',
      'Current version: v2.15.4-air.8.', '',
      "What's new:", '',
      '- This is a bug fix release.',
      '- The full list is in CHANGELOG.md.', '',
      'Files:',
      '- esp-miner.bin: the firmware.',
      '- otadata-select-ota0.bin and otadata-select-ota1.bin: USB installs.', '',
      'How to install:',
      '- First install: https://github.com/vortexopenclaw/axeair/blob/v2.15.4-air.8/readme.md#install . Never write a merged image at 0x0.', '',
      'Provided as is, without support.', '',
    ];

    for (const [name, eol] of [['LF', '\n'], ['CRLF', '\r\n']]) {
      it(`breaks paragraphs and keeps lists and links with ${name}`, () => {
        const div = render(NOTES.join(eol));
        const lines = div.innerHTML.replace(/<a [^>]*>|<\/a>/g, '').split(/<br>|<li>|<\/li>/).map(l => l.trim()).filter(l => l);
        expect(lines).toEqual([
          'Firmware for the Heatbit Bitair, based on AxeOS (ESP-Miner) v2.15.4.',
          'Current version: v2.15.4-air.8.',
          "What's new:",
          'This is a bug fix release.',
          'The full list is in CHANGELOG.md.',
          'Files:',
          'esp-miner.bin: the firmware.',
          'otadata-select-ota0.bin and otadata-select-ota1.bin: USB installs.',
          'How to install:',
          'First install: readme.md#install . Never write a merged image at 0x0.',
          'Provided as is, without support.',
        ]);
        expect(div.querySelectorAll('li').length).toBe(5);
        expect(Array.from(div.querySelectorAll('a')).map(a => a.getAttribute('href')))
          .toEqual(['https://github.com/vortexopenclaw/axeair/blob/v2.15.4-air.8/readme.md#install']);
      });

      it(`shows no active content from the notes with ${name}`, () => {
        component.checkLatestRelease = true;
        component.latestRelease$ = of({
          name: 'x', body: ['a', '', '<img src=x onerror=alert(1)><script>alert(1)</script>', '', '[b](javascript:alert(1))'].join(eol),
        });
        fixture.detectChanges();
        const link = Array.from<HTMLElement>(fixture.nativeElement.querySelectorAll('a')).find(a => a.textContent?.includes('Release Notes'));
        link!.click();
        fixture.detectChanges();
        const notes: HTMLElement = fixture.nativeElement.querySelector('.modal main > div');
        expect(notes.textContent).toContain('b');
        expect(notes.querySelectorAll('br').length).toBe(2);
        expect(notes.querySelector('script, [onerror], a[href^="javascript:"]')).toBeNull();
      });
    }

    it('renders the same HTML for both line endings', () => {
      expect(component.simpleMarkdownParser(NOTES.join('\n'))).toBe(component.simpleMarkdownParser(NOTES.join('\r\n')));
    });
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

    // Findings A-2: counted from each boot, not a hard cutoff 30 minutes after the update starts.
    // bitair_trial_tick rolls back at any moment past 30 minutes of uptime while no healthy
    // stretch is under way (a stretch that started earlier and then broke doesn't count).
    it('states the trial timing the firmware uses', () => {
      fixture.detectChanges();
      const el: HTMLElement = fixture.nativeElement;
      const t = (el.querySelector('[data-testid="trial-rule"]')?.textContent ?? '').replace(/\s+/g, ' ');
      expect(t).toContain('10 minutes in a row with Wi-Fi and the web UI up');
      expect(t).toContain('Once a boot is 30 minutes old, the device returns to the previous version on its own ' +
        'whenever no such stretch is under way. It also returns after 3 crashes.');
      expect(t).not.toContain('30 minutes after it starts');
      expect(t).not.toContain('has started within 30 minutes');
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
    // Findings L8-4: the page showed this only after checking for a release.
    it('says next to Browse whether the image was checked', async () => {
      const bytes = image('esp-miner', 'v2.15.4-air.2');
      const bin = new File([bytes as BlobPart], 'esp-miner.bin');
      const shown = () => {
        fixture.detectChanges();
        return fixture.nativeElement.querySelector('[data-testid="verify-status"]')?.textContent ?? '';
      };
      expect(component.checkLatestRelease).toBeFalse();
      await component.bitairManualUpdate([bin]);
      expect(shown()).toContain('Not checked against SHA256SUMS');
      await component.bitairManualUpdate([bin, new File([`${sha256Hex(bytes)}  esp-miner.bin\n`], 'SHA256SUMS')]);
      expect(shown()).toContain('SHA-256 verified');
    });

    it('drops the result of the last file when the next one is refused', async () => {
      const bytes = image('esp-miner', 'v2.15.4-air.2');
      const bin = new File([bytes as BlobPart], 'esp-miner.bin');
      const good = new File([`${sha256Hex(bytes)}  esp-miner.bin\n`], 'SHA256SUMS');
      const bad = new File([`${'0'.repeat(64)}  esp-miner.bin\n`], 'SHA256SUMS');
      const empty = new File([''], 'SHA256SUMS');
      for (const refused of [[bin, bad], [bin, empty], [good]]) {
        await component.bitairManualUpdate([bin, good]);
        fixture.detectChanges();
        expect(fixture.nativeElement.querySelector('[data-testid="verify-status"]')?.textContent).toContain('SHA-256 verified');
        await component.bitairManualUpdate(refused);
        fixture.detectChanges();
        expect(fixture.nativeElement.querySelector('[data-testid="verify-status"]')).toBeNull();
      }
    });

    // The firmware refuses installs with a 409 while the running version is on trial.
    describe('while the running version is on trial', () => {
      const TRIAL = 'The running version is still on its 10 minute trial and the other slot is its way back. ' +
        'Try again when the trial has finished';
      const CONFLICT = { status: 409, statusText: 'Conflict' };

      function expectTrialMessage() {
        fixture.detectChanges();
        expect(component.updateStatus).toBe('error');
        const text = fixture.nativeElement.textContent;
        expect(text).toContain(TRIAL);
        expect(text).not.toContain('{"');
        expect(component.stockModal?.isVisible).toBeFalse();
        expect(component.pending).toBeUndefined();
      }

      for (const [kind, body] of [['JSON', JSON.stringify({ message: TRIAL })], ['plain text', TRIAL]]) {
        it(`shows the reason for a refused upload (${kind})`, async () => {
          fixture.detectChanges();
          await component.bitairManualUpdate([new File([image('esp-miner', 'v2.15.4-air.2') as BlobPart], 'esp-miner.bin')]);
          http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
          http.expectOne('/api/system/OTA').flush(body, CONFLICT);
          expectTrialMessage();
        });
      }

      it('shows the reason for a refused GitHub install', () => {
        fixture.detectChanges();
        component.installFromRelease({
          tag_name: 'v2.15.4-air.3', assets: [{ name: 'esp-miner.bin' }, { name: 'SHA256SUMS' }],
        } as any);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: TRIAL }, CONFLICT);
        expectTrialMessage();
        // A manual upload gets the same refusal, so the page must not suggest one.
        expect(component.updateMessage).toBe(`Not installed: ${TRIAL}.`);
        expect(component.manualDownload).toBeFalse();
      });
    });

      describe('Install on the device', () => {
      const release: any = {
        tag_name: 'v2.15.4-air.3', name: 'AxeAir v2.15.4-air.3', body: '', html_url: 'https://github.com/o/r/releases/tag/v2.15.4-air.3',
        assets: [
          { name: 'esp-miner.bin', browser_download_url: 'https://github.com/o/r/releases/download/v2.15.4-air.3/esp-miner.bin', url: 'https://api.github.com/repos/o/r/releases/assets/1' },
          { name: 'SHA256SUMS', browser_download_url: 'https://github.com/o/r/releases/download/v2.15.4-air.3/SHA256SUMS', url: 'https://api.github.com/repos/o/r/releases/assets/2' },
        ],
      };
      const status = (state: string, extra: any = {}) => ({
        state, tag: 'v2.15.4-air.3', error: '', received: 0, total: -1, percent: -1, busy: state !== 'failed', ...extra,
      });

      function noBrowserDownloads() {
        http.expectNone(r => r.url.includes('github.com') || r.url.includes('githubusercontent'));
      }

      it('lets the miner download the release and follows its progress', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok', otaTarget: 'ota_1' });
        const post = http.expectOne('/api/bitair/ota/github');
        expect(post.request.method).toBe('POST');
        expect(post.request.body).toEqual({ tag: 'v2.15.4-air.3', replaceStock: false });
        post.flush({ message: 'Downloading' });
        expect(component.progressModal?.isVisible).toBeTrue();
        expect(component.updateStatus).toBe('progress');

        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('checksums'));
        expect(component.progressLabel).toContain('SHA256SUMS');
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('downloading', { received: 840000, total: 2000000, percent: 42 }));
        expect(component.firmwareUpdateProgress).toBe(42);
        expect(component.progressLabel).toContain('42%');
        fixture.detectChanges();
        expect(fixture.nativeElement.querySelector('[data-testid="progress-label"]').textContent).toContain('42%');
        // A missed poll changes nothing.
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').error(new ProgressEvent('error'));
        expect(component.updateStatus).toBe('progress');
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('verifying'));
        expect(component.progressLabel).toContain('Verifying');
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('rebooting'));
        expect(component.updateStatus).toBe('success');
        expect(component.updateMessage).toContain('v2.15.4-air.3 installed');
        // Polling stops after the result.
        tick(INSTALL_POLL_MS * 3);
        http.expectNone('/api/bitair/ota/github');
        noBrowserDownloads();
        expect(component.manualDownload).toBeFalse();
      }));

      it('shows the reason and the manual way when the miner fails', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'ok' });
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('failed', { error: 'SHA-256 does not match the release checksum' }));
        expect(component.updateStatus).toBe('error');
        expect(component.updateMessage).toContain('SHA-256 does not match the release checksum.');
        expect(component.updateMessage).toContain('by hand');
        expect(component.manualDownload).toBeTrue();
        tick(INSTALL_POLL_MS * 3);
        http.expectNone('/api/bitair/ota/github');
        noBrowserDownloads();
      }));

      it('shows a refusal of the start request', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'Another update is running. Wait until it has finished' },
          { status: 409, statusText: 'Conflict' });
        expect(component.updateStatus).toBe('error');
        expect(component.updateMessage).toContain('Another update is running');
        expect(component.updateMessage).not.toContain('by hand');
        expect(component.manualDownload).toBeFalse();
        tick(INSTALL_POLL_MS * 3);
        http.expectNone('/api/bitair/ota/github');
      }));

      it('offers the manual way when the miner cannot start the download', () => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'Out of memory' }, { status: 500, statusText: 'Internal Server Error' });
        expect(component.updateMessage).toContain('Not installed: Out of memory. You can still install it by hand');
        expect(component.manualDownload).toBeTrue();
      });

      it('says so when the miner restarts during the download', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'ok' });
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('downloading', { received: 500, total: 1000, percent: 50 }));
        // Power cut or crash: the miner comes back on the old version, state idle.
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').error(new ProgressEvent('error'));
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('idle', { tag: '', busy: false }));
        expect(component.updateStatus).toBe('error');
        expect(component.updateMessage).toContain('restarted before the download finished');
        expect(component.manualDownload).toBeTrue();
        fixture.detectChanges();
        expect(component.progressModal?.closable).toBeTrue();
        tick(INSTALL_POLL_MS * 3);
        http.expectNone('/api/bitair/ota/github');
      }));

      it('reports the install when the restart after the check was missed', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'ok' });
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('verifying'));
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('idle', { tag: '', busy: false }));
        expect(component.updateStatus).toBe('success');
        expect(component.updateMessage).toContain('v2.15.4-air.3 installed');
        tick(INSTALL_POLL_MS * 3);
        http.expectNone('/api/bitair/ota/github');
      }));

      it('gives up after the deadline', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'ok' });
        for (let i = 0; i < 601; i++) {
          tick(INSTALL_POLL_MS);
          http.match('/api/bitair/ota/github').forEach(r => r.flush(status('downloading', { percent: 1, total: 100, received: 1 })));
        }
        expect(component.updateStatus).toBe('error');
        expect(component.updateMessage).toContain('10 minutes');
        tick(INSTALL_POLL_MS * 3);
        http.expectNone('/api/bitair/ota/github');
      }));

      it('asks before replacing the stock copy, then sends replaceStock', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({
          slots: [], otaTarget: 'ota_1', otaTargetHoldsStock: 1, otaTargetVersion: '0.0.38', otaStockFallback: 'factory',
          otaPolicy: 'replace-stock-ack-required', stockSlot: 'ota_1', stockVersion: '0.0.38',
        });
        http.expectNone('/api/bitair/ota/github');
        expect(component.stockModal?.isVisible).toBeTrue();
        component.confirmReplaceStock();
        const post = http.expectOne('/api/bitair/ota/github');
        expect(post.request.body).toEqual({ tag: 'v2.15.4-air.3', replaceStock: true });
        post.flush({ message: 'ok' });
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('rebooting'));
        expect(component.updateStatus).toBe('success');
      }));

      it('refuses when the inactive slot holds the only stock copy', () => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'only-stock-copy' });
        http.expectNone('/api/bitair/ota/github');
        expect(toastr.error).toHaveBeenCalledWith(jasmine.stringMatching('only Heatbit stock'));
      });

      it('installs right away: no Heatbit endpoint check, the link sets itself up after the update', () => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectNone('/api/bitair/heatbit');
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        const post = http.expectOne('/api/bitair/ota/github');
        expect(post.request.body.tag).toBe('v2.15.4-air.3');
        post.flush({ message: 'ok' });
        expect(fixture.nativeElement.querySelector('[data-testid="private-warning"]')).toBeNull();
        component.ngOnDestroy();
      });

      it('does not offer a release without SHA256SUMS', () => {
        component.installFromRelease({ ...release, assets: [release.assets[0]] });
        http.expectNone(() => true);
        expect(toastr.error).toHaveBeenCalledWith(jasmine.stringMatching('SHA256SUMS'));
      });

      function showRelease(rel: any = release) {
        component.checkLatestRelease = true;
        component.latestRelease$ = of(rel);
        component.latestEspMinerAsset$ = of(rel.assets[0]);
        component.latestSumsAsset$ = of(rel.assets[1]);
        fixture.detectChanges();
        return fixture.nativeElement.querySelector('[data-testid="install-release"]') as HTMLButtonElement;
      }

      // Findings L8-1: a second start gets a 409 and hid the running install.
      it('starts one install for two clicks', fakeAsync(() => {
        const btn = showRelease();
        btn.click();
        fixture.detectChanges();
        expect(btn.disabled).toBeTrue();
        btn.click();
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'ok' });
        tick(INSTALL_POLL_MS);
        http.expectOne('/api/bitair/ota/github').flush(status('failed', { error: 'No Wi-Fi' }));
        fixture.detectChanges();
        expect(btn.disabled).toBeFalse();
      }));

      it('offers Install again after a refusal and after the stock question', () => {
        const btn = showRelease();
        for (const otaPolicy of ['only-stock-copy', 'replace-stock-ack-required']) {
          btn.click();
          fixture.detectChanges();
          expect(btn.disabled).toBeTrue();
          http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy });
          fixture.detectChanges();
          expect(btn.disabled).toBeFalse();
        }
      });

      // Findings L8-3
      it('uses status answers that take longer than the poll interval', fakeAsync(() => {
        fixture.detectChanges();
        component.installFromRelease(release);
        http.expectOne('/api/bitair/ota').flush({ slots: [], otaPolicy: 'ok' });
        http.expectOne('/api/bitair/ota/github').flush({ message: 'ok' });
        tick(INSTALL_POLL_MS);
        const slow = http.expectOne('/api/bitair/ota/github');
        tick(INSTALL_POLL_MS * 1.5);
        expect(slow.cancelled).toBeFalse();
        slow.flush(status('downloading', { received: 840000, total: 2000000, percent: 42 }));
        expect(component.progressLabel).toContain('42%');
        component.ngOnDestroy();
      }));

      // Findings L8-5: the running version is v2.15.4-air.1 unless given.
      it('labels an older release as a downgrade', () => {
        const label = (tag: string, version: string) => {
          component.info$ = of({ version } as any);
          return showRelease({ ...release, tag_name: tag }).textContent?.trim();
        };
        expect(label('v2.15.4-air.9', 'v2.15.4-air.10')).toBe('Downgrade to v2.15.4-air.9');
        expect(fixture.nativeElement.textContent).toContain('This release is older than the version you have.');
        expect(label('v2.15.4-air.10', 'v2.15.4-air.9')).toBe('Install v2.15.4-air.10');
        expect(fixture.nativeElement.textContent).not.toContain('This release is older');
        expect(label('v2.15.4-air.12', 'v2.16.0-air.1')).toBe('Downgrade to v2.15.4-air.12');
        // A development build after air.7 is newer than air.7 and older than air.8.
        expect(label('v2.15.4-air.7', 'v2.15.4-air.7-1-gf8f453ce')).toBe('Downgrade to v2.15.4-air.7');
        expect(label('v2.15.4-air.7', 'v2.15.4-air.7-1-gf8f453ce-dirty')).toBe('Downgrade to v2.15.4-air.7');
        expect(label('v2.15.4-air.8', 'v2.15.4-air.7-1-gf8f453ce')).toBe('Install v2.15.4-air.8');
        // The firmware cuts its version to 31 characters. A build after an upstream sync has no -air tag yet.
        const cut = 'v2.15.4-air.10-43-gabcdef1-dirty'.slice(0, 31);
        expect(label('v2.15.4-air.10', cut)).toBe('Downgrade to v2.15.4-air.10');
        expect(label('v2.15.4-air.11', cut)).toBe('Install v2.15.4-air.11');
        expect(label('v2.15.4-air.9', 'v2.16.0-60-gabcdef1')).toBe('Downgrade to v2.15.4-air.9');
        expect(label('v2.16.0-air.1', 'v2.16.0-60-gabcdef1')).toBe('Install v2.16.0-air.1');
        // Versions that can't be parsed keep the plain Install.
        expect(label('v2.15.4-air.7', 'f8f453ce')).toBe('Install v2.15.4-air.7');
        expect(label('v2.15.4', 'v2.15.4-air.7')).toBe('Install v2.15.4');
      });

      it('keeps the Install button for a newer release and explains it', () => {
        component.checkLatestRelease = true;
        component.latestRelease$ = of(release);
        component.latestEspMinerAsset$ = of(release.assets[0]);
        component.latestSumsAsset$ = of(release.assets[1]);
        fixture.detectChanges();
        const btn = fixture.nativeElement.querySelector('[data-testid="install-release"]');
        expect(btn.textContent).toContain('Install v2.15.4-air.3');
        expect(fixture.nativeElement.textContent).toContain('The miner downloads the release');
      });
    });
  });
