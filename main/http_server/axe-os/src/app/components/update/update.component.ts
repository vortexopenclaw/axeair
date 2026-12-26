import { Component, ViewChild, ElementRef, OnDestroy } from '@angular/core';
import { Observable, Subscription, map, first, switchMap, exhaustMap, shareReplay, of, catchError, timer } from 'rxjs';
import { HttpErrorResponse, HttpEventType } from '@angular/common/http';
import { getHttpErrorMessage } from 'src/app/utils/error-handler';
import { ToastrService } from 'ngx-toastr';
import { GithubAsset, GithubRelease, GithubUpdateService, UPSTREAM_REPO } from 'src/app/services/github-update.service';
import { SystemApiService } from 'src/app/services/system.service';
import { LiveDataService } from 'src/app/services/live-data.service';
import { LocalStorageService } from 'src/app/local-storage.service';
import { ModalComponent } from '../modal/modal.component';
import { SystemInfo } from 'src/app/generated/models';
import { BitairApiService, BitairOtaStatus, GithubInstallStatus } from 'src/app/bitair/bitair-api.service';
import { BitairInfo, isBitairBoard } from 'src/app/bitair/bitair.models';
import {
  RELEASE_ASSET, SUMS_ASSET, SlotKind, checkImage, parseSha256Sums, prepareReleaseNotes, repoValid, sha256Hex, slotKind,
} from 'src/app/bitair/update-checks';

const IGNORE_RELEASE_CHECK_WARNING = 'IGNORE_RELEASE_CHECK_WARNING';

// A verified image from the browser (Browse), or a release the device
// downloads itself (Install).
export type PendingUpdate =
  | { kind: 'upload'; blob: Blob; sha?: string; version: string }
  | { kind: 'device'; tag: string; version: string };

// Polling of a download on the device (GET /api/bitair/ota/github).
export const INSTALL_POLL_MS = 1000;
export const INSTALL_DEADLINE_MS = 10 * 60 * 1000;
export const INSTALL_FALLBACK = 'You can still install it by hand: download esp-miner.bin and SHA256SUMS from the release and select both under Update Firmware.';

// v2.15.4-air.7, a development build after it (v2.15.4-air.7-1-gf8f453ce), or
// one after an upstream sync without an -air tag yet (v2.16.0-60-gf8f453ce).
// The end can be missing: the firmware cuts its version to 31 characters.
function versionNumbers(version?: string): number[] | undefined {
  return /^v(\d+)\.(\d+)\.(\d+)(?:-air\.(\d+))?(?:-(\d+)-g)?/.exec(version ?? '')
    ?.slice(1).map(n => Number(n ?? 0));
}

// The upload reads text answers, so a refusal arrives as unparsed
// {"message": "..."}. Plain text stays as it is.
function refusalMessage(text: string): string {
  try {
    return JSON.parse(text)?.message || text;
  } catch {
    return text;
  }
}

@Component({
    selector: 'app-update',
    templateUrl: './update.component.html',
    styleUrls: ['./update.component.scss'],
    standalone: false
})
export class UpdateComponent implements OnDestroy {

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
  public bitairStockSlot?: string;
  public repo = UPSTREAM_REPO;
  public projectName = '';
  public verifyStatus = '';
  public verifyBusy = false;
  public manualDownload = false;
  public pending?: PendingUpdate;
  public otaStatus?: BitairOtaStatus;
  // Shown in the progress dialog instead of the upload percentage.
  public progressLabel = '';
  public installState?: GithubInstallStatus;
  private installPoll?: Subscription;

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
      this.bitairStockSlot = b.stockSlot;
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

  // The release is older than the running version. False when either can't be
  // parsed or the release isn't one of ours.
  public isDowngrade(tag: string, version?: string): boolean {
    const to = /-air\.\d+$/.test(tag) ? versionNumbers(tag) : undefined;
    const from = versionNumbers(version);
    if (!to || !from) return false;
    const i = to.findIndex((n, k) => n !== from[k]);
    return i >= 0 && to[i] < from[i];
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
    this.verifyStatus = '';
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

  // One-click install of the latest release. Browsers can't read GitHub
  // release assets (the download redirects to a host without CORS headers),
  // so the device downloads and checks them itself.
  public installFromRelease(release: GithubRelease) {
    const bin = release.assets?.find(a => a.name === RELEASE_ASSET);
    const sums = release.assets?.find(a => a.name === SUMS_ASSET);
    if (!bin || !sums) {
      this.toastrService.error(`This release does not have both ${RELEASE_ASSET} and ${SUMS_ASSET}. Not installed.`);
      return;
    }
    const pending: PendingUpdate = { kind: 'device', tag: release.tag_name, version: release.tag_name };
    this.verifyBusy = true;
    this.manualDownload = false;
    this.verifyStatus = '';
    // Every build finds the Heatbit app link endpoints in the stock firmware
    // on the unit, so an update keeps the link working.
    this.applySlotPolicy(pending);
  }

  private startBitairUpdate(bytes: Uint8Array, sha?: string) {
    const check = checkImage(bytes);
    if (check.kind !== 'ours') {
      this.toastrService.error(check.message + ' Not installed.');
      return;
    }
    const blob = new Blob([bytes as BlobPart], { type: 'application/octet-stream' });
    this.applySlotPolicy({ kind: 'upload', blob, sha, version: check.desc.version });
  }

  // Same slot policy for both ways in: refuse, ask once, or go.
  private applySlotPolicy(pending: PendingUpdate) {
    this.bitairApi.otaStatus().pipe(catchError(() => of(undefined))).subscribe(status => {
      this.otaStatus = status;
      const policy = status?.otaPolicy;
      if (policy === 'only-stock-copy') {
        this.verifyBusy = false;
        this.toastrService.error('The inactive slot holds the only Heatbit stock firmware left. The update is refused to keep a way back to stock.');
        return;
      }
      if (policy === 'replace-stock-ack-required') {
        this.verifyBusy = false;
        this.pending = pending;
        if (this.stockModal) {
          this.stockModal.isVisible = true;
        }
        return;
      }
      this.runUpdate(pending, false);
    });
  }

  private runUpdate(p: PendingUpdate, replaceStock: boolean) {
    if (p.kind === 'upload') {
      this.uploadBitair(p, replaceStock);
    } else {
      this.installOnDevice(p.tag, replaceStock);
    }
  }

  public confirmReplaceStock() {
    const p = this.pending;
    this.pending = undefined;
    if (this.stockModal) {
      this.stockModal.isVisible = false;
    }
    if (p) this.runUpdate(p, true);
  }

  public cancelReplaceStock() {
    this.pending = undefined;
    if (this.stockModal) {
      this.stockModal.isVisible = false;
    }
  }

  private uploadBitair(p: { blob: Blob; sha?: string; version: string }, replaceStock: boolean) {
    this.updateTarget = 'Firmware';
    this.updateStatus = 'progress';
    this.updateMessage = '';
    this.progressLabel = '';
    if (this.progressModal) {
      this.progressModal.isVisible = true;
    }
    this.bitairApi.uploadFirmware(p.blob, { sha256: p.sha, replaceStock }).subscribe({
      next: (event: any) => {
        if (event.type === HttpEventType.UploadProgress) {
          this.firmwareUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
        } else if (event.type === HttpEventType.Response) {
          this.updateStatus = 'success';
          this.updateMessage = this.installedMessage(p.version);
        }
      },
      error: (err) => {
        this.updateStatus = 'error';
        this.updateMessage = refusalMessage(getHttpErrorMessage(err));
      },
      complete: () => {
        this.firmwareUpdateProgress = 0;
      }
    });
  }

  private installedMessage(version: string): string {
    return `Firmware ${version} installed. It runs on trial: it becomes permanent after 10 minutes with Wi-Fi and the web UI up, otherwise the device returns to the previous version. The page reloads when the device is back.`;
  }

  // POST /api/bitair/ota/github, then follow the device's progress.
  private installOnDevice(tag: string, replaceStock: boolean) {
    this.stopInstallPoll();
    this.verifyBusy = true;
    this.updateTarget = 'Firmware';
    this.updateStatus = 'progress';
    this.updateMessage = '';
    this.firmwareUpdateProgress = 0;
    this.progressLabel = 'Starting the download on the miner...';
    this.installState = undefined;
    if (this.progressModal) {
      this.progressModal.isVisible = true;
    }
    this.bitairApi.installFromGithub(tag, replaceStock).subscribe({
      next: () => this.pollInstall(tag),
      // A 409 (on trial, another update running) refuses a manual upload too.
      error: (err) => this.installFailed(getHttpErrorMessage(err), err?.status !== 409),
    });
  }

  private pollInstall(tag: string) {
    const started = Date.now();
    let seenRunning = false;
    let seenVerifying = false;
    this.installPoll = timer(INSTALL_POLL_MS, INSTALL_POLL_MS).pipe(
      // Not switchMap: it would cancel every answer slower than the interval.
      exhaustMap(() => this.bitairApi.githubInstallStatus().pipe(catchError(() => of(null)))),
    ).subscribe(st => {
      if (st) {
        this.installState = st;
      }
      if (Date.now() - started > INSTALL_DEADLINE_MS) {
        this.installFailed('The miner did not finish the download in 10 minutes.');
        return;
      }
      if (!st) {
        return;   // a missed poll, or the device is restarting
      }
      switch (st.state) {
        case 'starting':
        case 'checksums':
          seenRunning = true;
          this.progressLabel = 'The miner is downloading SHA256SUMS...';
          break;
        case 'downloading':
          seenRunning = true;
          this.firmwareUpdateProgress = st.percent >= 0 ? st.percent : 0;
          this.progressLabel = `The miner is downloading ${tag}... ${this.firmwareUpdateProgress}%`;
          break;
        case 'verifying':
          seenRunning = true;
          seenVerifying = true;
          this.firmwareUpdateProgress = 100;
          this.progressLabel = 'Verifying the image and the SHA-256...';
          break;
        case 'rebooting':
          this.stopInstallPoll();
          this.firmwareUpdateProgress = 0;
          this.updateStatus = 'success';
          this.updateMessage = this.installedMessage(tag);
          break;
        case 'failed':
          this.installFailed(st.error || 'The download failed.');
          break;
        case 'idle':
          // The state lives in RAM, so idle after a running install means
          // the miner restarted. After the check passed, that's the restart
          // into the new version (the version change reloads the page).
          // Before, the install didn't finish and the old version still runs.
          if (seenVerifying) {
            this.stopInstallPoll();
            this.firmwareUpdateProgress = 0;
            this.updateStatus = 'success';
            this.updateMessage = this.installedMessage(tag);
          } else if (seenRunning) {
            this.installFailed('The miner restarted before the download finished.');
          }
          break;
      }
    });
  }

  private installFailed(reason: string, manual = true) {
    this.stopInstallPoll();
    this.verifyBusy = false;
    this.firmwareUpdateProgress = 0;
    this.updateStatus = 'error';
    const r = reason.trim().replace(/[.]?$/, '.');
    this.updateMessage = `Not installed: ${r}` + (manual ? ` ${INSTALL_FALLBACK}` : '');
    this.manualDownload = manual;
  }

  private stopInstallPoll() {
    this.installPoll?.unsubscribe();
    this.installPoll = undefined;
  }

  ngOnDestroy(): void {
    this.stopInstallPoll();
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
  // Links are set aside before the other rules run, so a later rule can't
  // match a URL inside a link that was already built.
  public simpleMarkdownParser(markdown: string): string {
    const links: string[] = [];
    const keep = (html: string) => `\u0000${links.push(html) - 1}\u0000`;
    const toHTML = markdown
      .replace(/\r\n?/g, '\n') // GitHub returns LF or CRLF
      .replace(/\[([^\]]*)\]\(([^)\s]+)(?:\s+"[^"]*")?\)/gm, (_, text, href) => keep(`<a href="${href}" class="underline text-white" target="_blank">${text}</a>`)) // Markdown links
      .replace(/https?:\/\/github\.com\/[^\s<>"]*[^\s<>".,;:)]/gim, (url) => keep(`<a href="${url}" target="_blank">${url.includes('/pull/') ? '#' : ''}${url.split('/').pop()}</a>`)) // Regular links
      .replace(/(^|\s)@([\w-]+)/gim, (_, space, user) => space + keep(`<a href="https://github.com/${user}" target="_blank">@${user}</a>`)) // Username links
      .replace(/^#{1,6}\s+(.+)$/gim, '<h4 class="mt-2">$1</h4>') // Headlines
      .replace(/\*\*(.+?)\*\*|__(.+?)__/gim, '<b>$1</b>') // Bold text
      .replace(/\*(.+?)\*|_(.+?)_/gim, '<i>$1</i>') // Italic text
      .replace(/^\s*[-+*]\s?(.+)$/gim, '<li>$1</li>') // Unordered list
      .replace(/`([^`]+)`/gim, '<code class="bg-surface-100 rounded px-1">$1</code>') // Code
      .replace(/\n\n/g, '<br>') // Breaks
      .replace(/\u0000(\d+)\u0000/g, (_, i) => links[+i]);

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

  // Release notes for the modal (see prepareReleaseNotes).
  public releaseNotes(release: { body?: string; name?: string } | null | undefined): string {
    return prepareReleaseNotes(release?.body, release?.name, this.repo);
  }

  // What a slot in Installed Firmware holds (Bitair labels and routing).
  public partitionKind(partition: { label: string; version?: string | null }): SlotKind {
    return slotKind(partition.version, partition.label, this.bitair ? this.bitairStockSlot : undefined);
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
