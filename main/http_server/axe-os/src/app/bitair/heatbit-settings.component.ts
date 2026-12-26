import { Component, Input, OnDestroy, OnInit } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormBuilder, FormGroup, ReactiveFormsModule, Validators } from '@angular/forms';
import { HttpErrorResponse } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
import { Subscription, filter, switchMap, take, timer } from 'rxjs';
import { CheckboxComponent } from '../components/checkbox/checkbox.component';
import { BitairApiService } from './bitair-api.service';
import { BitairInfo, HeatbitEndpoints } from './bitair.models';

// Client-side checks that mirror the firmware (main/heatbit_cloud/hb_protocol.c).
// The firmware validates again and refuses OTA-like addresses.
const HOST = '[A-Za-z0-9](?:[A-Za-z0-9.-]{0,93}[A-Za-z0-9])?';
const PATH = '/[A-Za-z0-9/_.~-]{0,94}';
export const HEATBIT_PATTERNS = {
  apiUrl: new RegExp(`^https://${HOST}(?::\\d{1,5})?$`),
  wsUrl: new RegExp(`^wss://${HOST}(?::\\d{1,5})?${PATH}$`),
  path: new RegExp(`^${PATH}$`),
  host: new RegExp(`^${HOST}$`),
  topic: /^[A-Za-z0-9/_.~-]*%s[A-Za-z0-9/_.~-]*$/,
  version: /^[0-9A-Za-z._+-]{0,31}$/,
};
const OTA_LIKE = /(\/download|\/version|ota|firmware|\/fw|fw\.|\.bin|\.\.)/i;

export function otaLike(v: string): boolean {
  return !!v && OTA_LIKE.test(v);
}

@Component({
  selector: 'app-heatbit-settings',
  standalone: true,
  imports: [CommonModule, ReactiveFormsModule, CheckboxComponent],
  template: `
    <h3 class="mt-5">Advanced</h3>
    <div class="card" data-testid="heatbit-settings">
      <button type="button" class="flex items-center justify-between w-full text-left bg-transparent cursor-pointer"
              (click)="open = !open" [attr.aria-expanded]="open" data-testid="heatbit-settings-toggle">
        <span class="font-medium">Heatbit App Link</span>
        <span class="flex items-center gap-3">
          <span class="text-sm" [class.text-green-500]="configured" [class.text-secondary]="!configured" data-testid="heatbit-configured">
            {{ configured ? 'Endpoints set' : 'Not set up' }}
          </span>
          <i class="pi" [class.pi-chevron-down]="!open" [class.pi-chevron-up]="open"></i>
        </span>
      </button>

      @if (open && form) {
        <p class="text-sm text-secondary mt-3 mb-4">
          Optional. Lets the Heatbit app control this unit. The unit finds these settings by itself in the Heatbit firmware
          copy it keeps, so you normally don't need to enter anything. Heatbit firmware updates stay blocked.
        </p>
        <p class="text-sm mb-4" data-testid="heatbit-detect-state">{{ detectText }}</p>
        <p class="text-sm mb-4" data-testid="heatbit-endpoint-lock">
          @if (editableMin > 0) {
            You can change the endpoints for about {{ editableMin }} more min, because the unit was just plugged in.
          } @else if (!endpointsEditable) {
            To enter the endpoints by hand, unplug the unit, plug it back in, and save within 10 minutes. This keeps other
            devices on your network from sending the unit's identity somewhere else. Clearing them and finding them again
            in the Heatbit firmware work any time.
          }
        </p>
        <form [formGroup]="form" (ngSubmit)="save()">
          @for (f of fields; track f.key) {
            <div class="flex flex-col md:flex-row md:items-center mb-3 gap-2">
              <label class="w-full md:w-2/12 font-medium" [for]="f.key">{{ f.label }}@if (f.required) {<span class="text-primary"> *</span>}</label>
              <div class="w-full md:w-10/12">
                <input class="input-text font-mono" [id]="f.key" [formControlName]="f.key" [type]="f.type ?? 'text'"
                       [placeholder]="f.placeholder" autocomplete="off" spellcheck="false" />
                @if (form.get(f.key)?.invalid && form.get(f.key)?.dirty) {
                  <small class="text-red-500">{{ f.error }}</small>
                }
              </div>
            </div>
          }
          <div class="flex flex-col md:flex-row md:items-center mb-3 gap-2">
            <label class="w-full md:w-2/12 font-medium" for="heatbitReportedVersion">Reported version</label>
            <div class="w-full md:w-10/12">
              <input class="input-text font-mono" id="heatbitReportedVersion" formControlName="heatbitReportedVersion"
                     placeholder="Empty: report this firmware's version" />
            </div>
          </div>
          <div class="flex flex-wrap gap-6 mb-4">
            <label class="flex items-center gap-2 cursor-pointer select-none" for="heatbitMqtt">
              <app-checkbox inputId="heatbitMqtt" name="heatbitMqtt" formControlName="heatbitMqtt" /> MQTT telemetry
            </label>
            <label class="flex items-center gap-2 cursor-pointer select-none" for="heatbitPoolSync">
              <app-checkbox inputId="heatbitPoolSync" name="heatbitPoolSync" formControlName="heatbitPoolSync" /> Use the pool chosen in the app
            </label>
          </div>
          <div class="flex flex-wrap gap-2 items-center">
            <button type="submit" class="btn" [disabled]="form.invalid || form.pristine" data-testid="heatbit-save">Save</button>
            <button type="button" class="btn btn-secondary" (click)="detect()" [disabled]="detecting"
                    data-testid="heatbit-detect">{{ detecting ? 'Looking...' : 'Detect from stock firmware' }}</button>
            <button type="button" class="btn btn-secondary" (click)="clear()">Clear all</button>
            @if (info.heatbitLink === 1) {
              <span class="text-sm text-secondary">The link reconnects within a few seconds after a change.</span>
            }
          </div>
        </form>
      }
    </div>
  `,
})
export class HeatbitSettingsComponent implements OnInit, OnDestroy {
  @Input() set info(v: BitairInfo) {
    if ((v?.uptimeSeconds ?? 0) < (this._info?.uptimeSeconds ?? 0)) this.rebooted = true;
    this._info = v;
    if (this.rebooted) this.reloadAfterReboot();
    this.updateLock();
  }
  get info(): BitairInfo { return this._info; }
  @Input() uri = '';

  public open = false;
  public form?: FormGroup;
  public endpoints?: HeatbitEndpoints;
  public detecting = false;
  private detectSub?: Subscription;
  private _info!: BitairInfo;
  private loadedUptime = 0;     // uptime when the endpoints were read
  private rebooted = false;     // the unit restarted, endpoints not read again yet
  private rebootSub?: Subscription;

  // Polling for the result of a detect request.
  public static readonly DETECT_POLL_MS = 1000;
  public static readonly DETECT_MAX_POLLS = 60;

  public readonly fields: { key: string; label: string; placeholder: string; error: string; required?: boolean; type?: string }[] = [
    { key: 'heatbitApiUrl', label: 'API base URL', placeholder: 'https://host', error: 'https:// and a host, no path', required: true },
    { key: 'heatbitMetricsPath', label: 'Metrics path', placeholder: '/path/', error: 'A path starting with /', required: true },
    { key: 'heatbitPoolConfigPath', label: 'Pool config path', placeholder: '/path/', error: 'A path starting with /', required: true },
    { key: 'heatbitWsUrl', label: 'WebSocket URL', placeholder: 'wss://host:port/path', error: 'wss://, a host and a path', required: true },
    { key: 'heatbitMqttHost', label: 'MQTT broker host', placeholder: 'host or IPv4 address', error: 'A host name or address' },
    { key: 'heatbitMqttPort', label: 'MQTT port', placeholder: '1883', error: '1 to 65535', type: 'number' },
    { key: 'heatbitMqttTelemetryTopic', label: 'MQTT telemetry topic', placeholder: 'prefix/%s/suffix', error: 'Exactly one %s (the device ID)' },
    { key: 'heatbitMqttCommandsTopic', label: 'MQTT commands topic', placeholder: 'prefix/%s/suffix', error: 'Exactly one %s (the device ID)' },
  ];

  constructor(private fb: FormBuilder, private api: BitairApiService, private toastr: ToastrService) {}

  get configured(): boolean {
    return (this.endpoints?.heatbitConfigured ?? this.info?.heatbitConfigured) === 1;
  }

  // Where the endpoints came from, in plain words.
  get detectText(): string {
    const e = this.endpoints;
    const state = e?.heatbitDetectState;
    const src = e?.heatbitDetectSource ? ` (${e.heatbitDetectSource})` : '';
    switch (state) {
      case 'running': return 'Looking for the settings in the Heatbit firmware on the unit...';
      case 'saved': return `Found in the Heatbit firmware on the unit${src} and saved.`;
      case 'kept': return `Found in the Heatbit firmware on the unit${src}. Your own values were kept.`;
      case 'not found': return `The Heatbit firmware on the unit${src} doesn't have them. Enter them by hand (docs/heatbit-app-link.md).`;
      case 'no stock image': return 'There is no Heatbit firmware copy on the unit. Enter the settings by hand (docs/heatbit-app-link.md).';
      case 'scanned before': return 'The Heatbit firmware on the unit was checked before. Use Detect from stock firmware to look again.';
      case 'not needed': return this.info?.heatbitLink === 1
        ? 'Already saved on the unit.'
        : 'Already saved on the unit. Turn on Link on the Air page to use the app.';
      case undefined: case '': return '';
      default: return `Couldn't look yet: ${state}.`;
    }
  }

  // Minutes left to change the endpoints (0 when closed or not reported).
  get editableMin(): number {
    return Math.ceil((this.editableS ?? 0) / 60);
  }

  // Seconds left, counted down with the unit's uptime since the last read.
  private get editableS(): number | undefined {
    const s = this.endpoints?.heatbitEndpointsEditableS;
    if (s === undefined) return undefined;
    return Math.max(0, s - Math.max(0, (this.info?.uptimeSeconds ?? 0) - this.loadedUptime));
  }

  // Older firmware doesn't report the lock fields: no limit there.
  get endpointsEditable(): boolean {
    return this.editableS === undefined || this.editableS > 0;
  }

  private static readonly ENDPOINT_KEYS = [
    'heatbitApiUrl', 'heatbitMetricsPath', 'heatbitPoolConfigPath', 'heatbitWsUrl', 'heatbitMqttHost', 'heatbitMqttPort',
    'heatbitMqttTelemetryTopic', 'heatbitMqttCommandsTopic',
  ];

  ngOnInit(): void {
    this.load(true);
  }

  private load(fill: boolean): void {
    this.api.heatbitEndpoints(this.uri).subscribe({
      next: e => this.show(e, fill),
      error: () => this.toastr.error('Could not load the Heatbit app link settings'),
    });
  }

  // Unplugging the unit opens the edit window. Tried again with the next live
  // data if the unit isn't ready yet.
  private reloadAfterReboot(): void {
    if (this.rebootSub && !this.rebootSub.closed) return;
    this.rebootSub = this.api.heatbitEndpoints(this.uri).subscribe({
      next: e => { this.rebooted = false; this.show(e, true); },
      error: () => {},
    });
  }

  private show(e: HeatbitEndpoints, fill: boolean): void {
    this.endpoints = e;
    this.loadedUptime = this.info?.uptimeSeconds ?? 0;
    if (!this.form) this.buildForm(e);
    else if (fill) this.fillEndpoints(e);
    this.updateLock();
  }

  // Fields with unsaved edits keep them.
  private fillEndpoints(e: Partial<HeatbitEndpoints>): void {
    for (const k of HeatbitSettingsComponent.ENDPOINT_KEYS) {
      const c = this.form?.get(k);
      const v = e[k as keyof HeatbitEndpoints];
      if (c?.pristine) c.reset(k === 'heatbitMqttPort' ? v || null : v);
    }
  }

  // Outside the window the device refuses changes: show the values read-only.
  private updateLock(): void {
    const editable = this.endpointsEditable;
    for (const k of HeatbitSettingsComponent.ENDPOINT_KEYS) {
      const c = this.form?.get(k);
      if (c && c.enabled !== editable) {
        if (editable) c.enable();
        else c.disable();
      }
    }
  }

  private noOta = (c: { value: string }) => (otaLike(String(c.value ?? '')) ? { ota: true } : null);

  private buildForm(e: HeatbitEndpoints): void {
    const opt = (re: RegExp) => [Validators.pattern(re), this.noOta];
    this.form = this.fb.group({
      heatbitApiUrl: [e.heatbitApiUrl, opt(HEATBIT_PATTERNS.apiUrl)],
      heatbitMetricsPath: [e.heatbitMetricsPath, opt(HEATBIT_PATTERNS.path)],
      heatbitPoolConfigPath: [e.heatbitPoolConfigPath, opt(HEATBIT_PATTERNS.path)],
      heatbitWsUrl: [e.heatbitWsUrl, opt(HEATBIT_PATTERNS.wsUrl)],
      heatbitMqttHost: [e.heatbitMqttHost, opt(HEATBIT_PATTERNS.host)],
      heatbitMqttPort: [e.heatbitMqttPort || null, [Validators.min(1), Validators.max(65535)]],
      heatbitMqttTelemetryTopic: [e.heatbitMqttTelemetryTopic, [Validators.pattern(HEATBIT_PATTERNS.topic)]],
      heatbitMqttCommandsTopic: [e.heatbitMqttCommandsTopic, [Validators.pattern(HEATBIT_PATTERNS.topic)]],
      heatbitReportedVersion: [this.info?.heatbitReportedVersion ?? '', [Validators.pattern(HEATBIT_PATTERNS.version)]],
      heatbitMqtt: [this.info?.heatbitMqtt !== 0],
      heatbitPoolSync: [this.info?.heatbitPoolSync !== 0],
    });
  }

  ngOnDestroy(): void {
    this.detectSub?.unsubscribe();
    this.rebootSub?.unsubscribe();
  }

  // Asks the unit to find the endpoints in its stock firmware again, then
  // waits for the result.
  detect(): void {
    if (this.detecting) return;
    this.detecting = true;
    this.api.heatbitDetect(this.uri).subscribe({
      next: () => {
        this.detectSub?.unsubscribe();
        this.detectSub = timer(HeatbitSettingsComponent.DETECT_POLL_MS, HeatbitSettingsComponent.DETECT_POLL_MS).pipe(
          take(HeatbitSettingsComponent.DETECT_MAX_POLLS),
          switchMap(() => this.api.heatbitEndpoints(this.uri)),
          filter(e => e.heatbitDetectState !== 'running'),
          take(1),
        ).subscribe({
          next: e => {
            this.detecting = false;
            this.show(e, true);
            if (e.heatbitDetectState === 'saved' || e.heatbitDetectState === 'kept') {
              this.toastr.success('Heatbit endpoints found in the stock firmware');
            } else {
              this.toastr.warning(this.detectText);
            }
          },
          error: () => {
            this.detecting = false;
            this.toastr.error('Could not read the result');
          },
          complete: () => { this.detecting = false; },
        });
      },
      error: (err: HttpErrorResponse) => {
        this.detecting = false;
        this.toastr.error(`Could not start (${err.status || 'no response'})`);
      },
    });
  }

  clear(): void {
    if (!this.form) return;
    if (!window.confirm('Clear all Heatbit endpoints? This also turns the app link off. They come back only when you use Detect from stock firmware or enter them again.')) return;
    const body = {
      heatbitLink: 0, heatbitApiUrl: '', heatbitMetricsPath: '', heatbitPoolConfigPath: '', heatbitWsUrl: '',
      heatbitMqttHost: '', heatbitMqttPort: 0, heatbitMqttTelemetryTopic: '', heatbitMqttCommandsTopic: '',
    };
    this.send(body, 'Heatbit endpoints cleared', () => {
      for (const k of HeatbitSettingsComponent.ENDPOINT_KEYS) this.form?.get(k)?.markAsPristine();
      this.fillEndpoints(body);
    });
  }

  save(): void {
    if (!this.form || this.form.invalid) return;
    const form = this.form;
    const v = form.getRawValue();
    const body: Record<string, unknown> = this.endpointsEditable ? {
      heatbitApiUrl: (v.heatbitApiUrl ?? '').trim(),
      heatbitMetricsPath: (v.heatbitMetricsPath ?? '').trim(),
      heatbitPoolConfigPath: (v.heatbitPoolConfigPath ?? '').trim(),
      heatbitWsUrl: (v.heatbitWsUrl ?? '').trim(),
      heatbitMqttHost: (v.heatbitMqttHost ?? '').trim(),
      heatbitMqttPort: Number(v.heatbitMqttPort) || 0,
      heatbitMqttTelemetryTopic: (v.heatbitMqttTelemetryTopic ?? '').trim(),
      heatbitMqttCommandsTopic: (v.heatbitMqttCommandsTopic ?? '').trim(),
    } : {};
    // The form can be older than the unit's settings, so send these only when
    // they were changed here. Otherwise a save could turn a switch back on.
    if (form.get('heatbitReportedVersion')?.dirty) body['heatbitReportedVersion'] = (v.heatbitReportedVersion ?? '').trim();
    if (form.get('heatbitMqtt')?.dirty) body['heatbitMqtt'] = v.heatbitMqtt ? 1 : 0;
    if (form.get('heatbitPoolSync')?.dirty) body['heatbitPoolSync'] = v.heatbitPoolSync ? 1 : 0;
    // The edit window closed with unsaved endpoint edits. They stay in the form.
    const leftOut = !this.endpointsEditable && HeatbitSettingsComponent.ENDPOINT_KEYS.some(k => form.get(k)?.dirty);
    if (leftOut) {
      this.toastr.warning('The endpoint changes were not saved. Unplug the unit, plug it back in, and save within 10 minutes.');
      if (!Object.keys(body).length) return;
    }
    const sent = Object.keys(form.controls).filter(k => form.get(k)?.enabled);
    this.send(body, leftOut ? 'Other Heatbit app link settings saved' : 'Heatbit app link settings saved', () => {
      // Keep the saved values: the unit can still report the old ones for a moment.
      for (const k of sent) {
        if (form.get(k)?.value === v[k]) form.get(k)?.markAsPristine();
      }
    });
  }

  private send(body: Record<string, unknown>, ok: string, saved: () => void): void {
    this.api.update(body, this.uri).subscribe({
      next: () => {
        this.toastr.success(ok);
        saved();
        this.load(false);
      },
      error: (err: HttpErrorResponse) =>
        this.toastr.error(`Could not save (${err.status || 'no response'}). The device refuses malformed or firmware-update addresses.`),
    });
  }
}
