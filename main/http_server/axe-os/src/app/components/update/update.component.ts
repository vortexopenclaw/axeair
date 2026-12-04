import { Component, ViewChild, ElementRef } from '@angular/core';
import { Observable, map, first, switchMap, shareReplay, of, catchError, forkJoin } from 'rxjs';
import { HttpErrorResponse, HttpEventType } from '@angular/common/http';
import { getHttpErrorMessage } from 'src/app/utils/error-handler';
import { ToastrService } from 'ngx-toastr';
import { GithubAsset, GithubRelease, GithubUpdateService, UPSTREAM_REPO } from 'src/app/services/github-update.service';
import { SystemApiService } from 'src/app/services/system.service';
import { LiveDataService } from 'src/app/services/live-data.service';
import { LocalStorageService } from 'src/app/local-storage.service';
import { ModalComponent } from '../modal/modal.component';
import { SystemInfo } from 'src/app/generated/models';
import { BitairApiService, BitairOtaStatus } from 'src/app/bitair/bitair-api.service';
import { BitairInfo, isBitairBoard } from 'src/app/bitair/bitair.models';
import {
  RELEASE_ASSET, SUMS_ASSET, checkImage, parseSha256Sums, repoValid, sha256Hex,
} from 'src/app/bitair/update-checks';

const IGNORE_RELEASE_CHECK_WARNING = 'IGNORE_RELEASE_CHECK_WARNING';

interface PendingUpload {
  blob: Blob;
  sha?: string;
  version: string;
}

@Component({
    selector: 'app-update',
    templateUrl: './update.component.html',
    styleUrls: ['./update.component.scss'],
    standalone: false
})
export class UpdateComponent {

  public firmwareUpdateProgress: number = 0;
  public websiteUpdateProgress: number = 0;

  public checkLatestRelease: boolean = false;
  public latestRelease$: Observable<any>;
  public latestEspMinerAsset$: Observable<any>;
  public latestSumsAsset$: Observable<GithubAsset | undefined>;

  public info$: Observable<SystemInfo>;

  @ViewChild('firmwareUpload') firmwareUpload!: ElementRef<HTMLInputElement>;
  @ViewChild('websiteUpload') websiteUpload!: ElementRef<HTMLInputElement>;

  @ViewChild('privacyModal') privacyModal?: ModalComponent;
  @ViewChild('progressModal') progressModal?: ModalComponent;
  @ViewChild('stockModal') stockModal?: ModalComponent;

  public updateTarget: string = '';
  public updateStatus: 'progress' | 'success' | 'error' = 'progress';
  public updateMessage: string = '';

  // Bitair builds (docs/updates.md)
  public bitair = false;
  public repo = UPSTREAM_REPO;
  public projectName = '';
  public verifyStatus = '';
  public verifyBusy = false;
  public manualDownload = false;
  public pending?: PendingUpload;
  public otaStatus?: BitairOtaStatus;

  private currentVersion: string | undefined = undefined;

  constructor(
    private systemService: SystemApiService,
    private liveDataService: LiveDataService,
    private toastrService: ToastrService,
    private githubUpdateService: GithubUpdateService,
    private localStorageService: LocalStorageService,
    private bitairApi: BitairApiService,
  ) {
    this.latestRelease$ = this.liveDataService.info$.pipe(
      first(),
      map(info => this.repoFor(info as BitairInfo)),
      switchMap(repo => this.githubUpdateService.getReleases(repo)),
      map(releases => (releases as any)[0]),
      shareReplay(1),
    );

    this.latestEspMinerAsset$ = this.latestRelease$.pipe(
      map((release: any) => release?.assets?.find((asset: any) => asset.name === RELEASE_ASSET))
    );
    this.latestSumsAsset$ = this.latestRelease$.pipe(
      map((release: any) => release?.assets?.find((asset: any) => asset.name === SUMS_ASSET))
    );

    this.info$ = this.liveDataService.info$;

    // Reload page if firmware version changes
    this.liveDataService.info$.subscribe(info => {
      const b = info as BitairInfo;
      this.bitair = isBitairBoard(b);
      this.repo = this.repoFor(b);
      this.projectName = b.projectName ?? '';
      if (this.currentVersion === undefined) {
        this.currentVersion = info.version;
      } else if (info.version !== this.currentVersion) {
        window.location.reload();
      }
    });

    // Reload page when device comes back online after a successful update
    this.liveDataService.connected$.subscribe(connected => {
      if (connected && this.updateStatus === 'success') {
        window.location.reload();
      }
    });
  }

  // Our builds report the update repository; anything else keeps upstream's.
  public repoFor(info?: Partial<BitairInfo> | null): string {
    const r = info?.updateRepo;
    return r && repoValid(r) ? r : UPSTREAM_REPO;
  }

  onFileSelected(event: Event, target: 'websiteUpload' | 'firmwareUpload') {
    const input = event.target as HTMLInputElement;
    if (input.files && input.files.length > 0) {
      if (target === 'websiteUpload') {
        this.otaWWWUpdate(input.files[0]);
      } else if (this.bitair) {
        this.bitairManualUpdate(Array.from(input.files));
      } else {
        this.otaUpdate(input.files[0]);
      }
    }
  }

  // ---------------------------------------------------------------------------
  // Bitair: verified updates from the fork's releases
  // ---------------------------------------------------------------------------
  private async readBytes(blob: Blob): Promise<Uint8Array> {
    return new Uint8Array(await blob.arrayBuffer());
  }

  // Manual upload: esp-miner.bin, optionally together with SHA256SUMS.
  public async bitairManualUpdate(files: File[]) {
    if (this.firmwareUpload) {
      this.firmwareUpload.nativeElement.value = '';
    }
    const bin = files.find(f => f.name === RELEASE_ASSET);
    const sums = files.find(f => f.name === SUMS_ASSET);
    if (!bin) {
      this.toastrService.error(`Incorrect file, looking for ${RELEASE_ASSET} (and optionally ${SUMS_ASSET}).`);
      return;
    }
    const bytes = await this.readBytes(bin);
    let sha: string | undefined;
    if (sums) {
      const want = parseSha256Sums(await sums.text()).get(RELEASE_ASSET);
      sha = sha256Hex(bytes);
      if (!want) {
        this.toastrService.error(`${SUMS_ASSET} has no entry for ${RELEASE_ASSET}.`);
        return;
      }
      if (want !== sha) {
        this.toastrService.error(`Checksum mismatch: ${RELEASE_ASSET} does not match ${SUMS_ASSET}. Not installed.`);
        return;
      }
      this.verifyStatus = `SHA-256 verified against ${SUMS_ASSET}.`;
    } else {
      this.verifyStatus = `Not checked against ${SUMS_ASSET} (select both files to verify).`;
    }
    this.startBitairUpdate(bytes, sha);
  }

  // One-click install of the latest release: downloads esp-miner.bin and
  // SHA256SUMS through the GitHub API and verifies them in the browser.
  public installFromRelease(release: GithubRelease) {
    const bin = release.assets?.find(a => a.name === RELEASE_ASSET);
    const sums = release.assets?.find(a => a.name === SUMS_ASSET);
    if (!bin || !sums) {
      this.toastrService.error(`This release does not have both ${RELEASE_ASSET} and ${SUMS_ASSET}. Not installed.`);
      return;
    }
    this.verifyBusy = true;
    this.manualDownload = false;
    this.verifyStatus = 'Downloading and verifying...';
    forkJoin({
      sums: this.githubUpdateService.downloadText(sums),
      bin: this.githubUpdateService.downloadAsset(bin),
    }).subscribe({
      next: ({ sums: text, bin: buf }) => {
        this.verifyBusy = false;
        const bytes = new Uint8Array(buf);
        const want = parseSha256Sums(text).get(RELEASE_ASSET);
        const got = sha256Hex(bytes);
        if (!want || want !== got) {
          this.verifyStatus = 'Checksum mismatch. Not installed.';
          this.toastrService.error(`${RELEASE_ASSET} does not match ${SUMS_ASSET}. Not installed.`);
          return;
        }
        this.verifyStatus = `SHA-256 verified against ${SUMS_ASSET} (${got.slice(0, 12)}...).`;
        this.startBitairUpdate(bytes, got);
      },
      error: () => {
        // Most browsers block the cross-origin redirect of release downloads.
        this.verifyBusy = false;
        this.manualDownload = true;
        this.verifyStatus = '';
      },
    });
  }

  private startBitairUpdate(bytes: Uint8Array, sha?: string) {
    const check = checkImage(bytes);
    if (check.kind !== 'ours') {
      this.toastrService.error(check.message + ' Not installed.');
      return;
    }
    const blob = new Blob([bytes as BlobPart], { type: 'application/octet-stream' });
    const pending: PendingUpload = { blob, sha, version: check.desc.version };
    this.bitairApi.otaStatus().pipe(catchError(() => of(undefined))).subscribe(status => {
      this.otaStatus = status;
      const policy = status?.otaPolicy;
      if (policy === 'only-stock-copy') {
        this.toastrService.error('The inactive slot holds the only Heatbit stock firmware left. The update is refused to keep a way back to stock.');
        return;
      }
      if (policy === 'replace-stock-ack-required') {
        this.pending = pending;
        if (this.stockModal) {
          this.stockModal.isVisible = true;
        }
        return;
      }
      this.uploadBitair(pending, false);
    });
  }

  public confirmReplaceStock() {
    const p = this.pending;
    this.pending = undefined;
    if (this.stockModal) {
      this.stockModal.isVisible = false;
    }
    if (p) this.uploadBitair(p, true);
  }

  public cancelReplaceStock() {
    this.pending = undefined;
    if (this.stockModal) {
      this.stockModal.isVisible = false;
    }
  }

  private uploadBitair(p: PendingUpload, replaceStock: boolean) {
    this.updateTarget = 'Firmware';
    this.updateStatus = 'progress';
    this.updateMessage = '';
    if (this.progressModal) {
      this.progressModal.isVisible = true;
    }
    this.bitairApi.uploadFirmware(p.blob, { sha256: p.sha, replaceStock }).subscribe({
      next: (event: any) => {
        if (event.type === HttpEventType.UploadProgress) {
          this.firmwareUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
        } else if (event.type === HttpEventType.Response) {
          this.updateStatus = 'success';
          this.updateMessage = `Firmware ${p.version} installed. It runs on trial: it becomes permanent after 10 minutes with Wi-Fi and the web UI up, otherwise the device returns to the previous version. The page reloads when the device is back.`;
        }
      },
      error: (err) => {
        this.updateStatus = 'error';
        this.updateMessage = getHttpErrorMessage(err);
      },
      complete: () => {
        this.firmwareUpdateProgress = 0;
      }
    });
  }

  public trialMinutesLeft(info: BitairInfo): number {
    const hold = info.otaTrialHoldS ?? 600;
    const healthy = info.otaTrialHealthyS ?? 0;
    return Math.max(0, Math.ceil((hold - healthy) / 60));
  }

  otaUpdate(file: File) {
    if (this.firmwareUpload) {
      this.firmwareUpload.nativeElement.value = '';
    }

    if (file.name != 'esp-miner.bin') {
      this.toastrService.error('Incorrect file, looking for esp-miner.bin.');
      return;
    }

    this.updateTarget = 'Firmware';
    this.updateStatus = 'progress';
    this.updateMessage = '';
    if (this.progressModal) {
      this.progressModal.isVisible = true;
    }

    this.systemService.performOTAUpdate(file)
      .subscribe({
        next: (event: any) => {
          if (event.type === HttpEventType.UploadProgress) {
            this.firmwareUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
          } else if (event.type === HttpEventType.Response) {
            if (event.ok) {
              this.updateStatus = 'success';
              this.updateMessage = 'Firmware updated. The page will reload when the device comes back online.';
            } else {
              this.updateStatus = 'error';
              this.updateMessage = event.statusText || 'An unknown error occurred.';
            }
          }
          else if (event instanceof HttpErrorResponse)
          {
            this.updateStatus = 'error';
            this.updateMessage = getHttpErrorMessage(event);
          }
        },
        error: (err) => {
          this.updateStatus = 'error';
          this.updateMessage = getHttpErrorMessage(err);
        },
        complete: () => {
          this.firmwareUpdateProgress = 0;
        }
      });
  }

  otaWWWUpdate(file: File) {
    if (this.websiteUpload) {
      this.websiteUpload.nativeElement.value = '';
    }

    if (file.name != 'www.bin') {
      this.toastrService.error('Incorrect file, looking for www.bin.');
      return;
    }

    this.updateTarget = 'AxeOS';
    this.updateStatus = 'progress';
    this.updateMessage = '';
    if (this.progressModal) {
      this.progressModal.isVisible = true;
    }

    this.systemService.performWWWOTAUpdate(file)
      .subscribe({
        next: (event: any) => {
          if (event.type === HttpEventType.UploadProgress) {
            this.websiteUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
          } else if (event.type === HttpEventType.Response) {
            if (event.ok) {
              this.updateStatus = 'success';
              this.updateMessage = 'AxeOS updated. The page will reload when the device comes back online.';
            } else {
              this.updateStatus = 'error';
              this.updateMessage = event.statusText || 'An unknown error occurred.';
            }
          }
          else if (event instanceof HttpErrorResponse)
          {
            this.updateStatus = 'error';
            this.updateMessage = getHttpErrorMessage(event);
          }
        },
        error: (err) => {
          this.updateStatus = 'error';
          this.updateMessage = getHttpErrorMessage(err);
        },
        complete: () => {
          this.websiteUpdateProgress = 0;
        }
      });
  }

  // https://gist.github.com/elfefe/ef08e583e276e7617cd316ba2382fc40
  public simpleMarkdownParser(markdown: string): string {
    const toHTML = markdown
      .replace(/^#{1,6}\s+(.+)$/gim, '<h4 class="mt-2">$1</h4>') // Headlines
      .replace(/\*\*(.+?)\*\*|__(.+?)__/gim, '<b>$1</b>') // Bold text
      .replace(/\*(.+?)\*|_(.+?)_/gim, '<i>$1</i>') // Italic text
      .replace(/\[(.*?)\]\((.*?)\s?(?:"(.*?)")?\)/gm, '<a href="$2" class="underline text-white" target="_blank">$1</a>') // Markdown links
      .replace(/(https?:\/\/github\.com\/.+\/(.+[^\s])+)/gim, (match, p1, p2) => `<a href="${p1}" target="_blank">${match.includes('/pull/') ? '#' : ''}${p2}</a>`) // Regular links
      .replace(/@([^\s]+)/gim, ' <a href="https://github.com/$1" target="_blank">@$1</a> ') // Username links
      .replace(/^\s*[-+*]\s?(.+)$/gim, '<li>$1</li>') // Unordered list
      .replace(/`([^`]+)`/gim, '<code class="bg-surface-100 rounded px-1">$1</code>') // Code
      .replace(/\r\n\r\n/gim, '<br>'); // Breaks

    return toHTML.trim();
  }

  public handleReleaseCheck(): void {
    if (this.localStorageService.getBool(IGNORE_RELEASE_CHECK_WARNING)) {
      this.checkLatestRelease = true;
    } else {
      if (this.privacyModal) {
        this.privacyModal.isVisible = true;
      }
    }
  }

  public continueReleaseCheck(skipWarning: boolean): void {
    this.checkLatestRelease = true;
    if (this.privacyModal) {
      this.privacyModal.isVisible = false;
    }

    if (!skipWarning) {
      return;
    }

    this.localStorageService.setBool(IGNORE_RELEASE_CHECK_WARNING, true);
  }

  public switchPartition(label: string): void {
    if (confirm(`Set ${label} as the next boot partition? The device will restart to apply this change.`)) {
      this.systemService.switchBootPartition(label).subscribe({
        next: (resp) => {
          this.toastrService.success(resp.message);
        },
        error: (err) => {
          this.toastrService.error(err.error?.message || err.message || 'Failed to switch partition');
        }
      });
    }
  }

  public restart(): void {
    if (confirm('Are you sure you want to restart the device?')) {
      this.systemService.restart().subscribe({
        next: () => {
          this.toastrService.success('Restart command sent.');
        },
        error: (err) => {
          this.toastrService.error(err.error?.message || err.message || 'Failed to restart device');
        }
      });
    }
  }

  public toggleCustomWWW(checked: boolean): void {
    const value = checked ? 1 : 0;
    this.systemService.updateSystem('', { useCustomWWW: value }).subscribe({
      next: () => {
        this.toastrService.success(
          `Web UI source changed to ${checked ? 'Custom' : 'Embedded'}. A device restart is required to apply the change.`,
          'Setting Saved',
          { timeOut: 8000 }
        );
      },
      error: (err) => {
        this.toastrService.error(`Failed to change Web UI source. ${getHttpErrorMessage(err)}`);
      }
    });
  }
}
