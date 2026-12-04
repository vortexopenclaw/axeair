import { Component, Input, OnInit } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormBuilder, FormGroup, ReactiveFormsModule, Validators } from '@angular/forms';
import { HttpErrorResponse } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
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
    <div class="card" data-testid="heatbit-settings">
      <button type="button" class="flex items-center justify-between w-full text-left bg-transparent cursor-pointer"
              (click)="open = !open" [attr.aria-expanded]="open" data-testid="heatbit-settings-toggle">
        <span class="text-xl font-medium">Advanced: Heatbit app link</span>
        <span class="flex items-center gap-3">
          <span class="text-sm" [class.text-green-500]="configured" [class.text-secondary]="!configured" data-testid="heatbit-configured">
            {{ configured ? 'Endpoints set' : 'Not set up' }}
          </span>
          <i class="pi" [class.pi-chevron-down]="!open" [class.pi-chevron-up]="open"></i>
        </span>
      </button>

      @if (open && form) {
        <p class="text-sm text-secondary mt-4">
          Optional. Lets the official Heatbit phone app see and control this unit, using the identity the stock firmware
          stored on the device. It is off by default and stays off until all four required fields are set.
          This firmware has no address list built in: copy the values from your own stock firmware backup
          (see <span class="font-mono">tools/extract_heatbit_endpoints.py</span> and docs/heatbit-app-link.md).
          Heatbit firmware updates are always blocked.
        </p>
        <form [formGroup]="form" (ngSubmit)="save()">
          @for (f of fields; track f.key) {
            <div class="flex flex-col md:flex-row md:items-center mb-3 gap-2">
              <label class="w-full md:w-3/12 font-medium" [for]="f.key">{{ f.label }}@if (f.required) {<span class="text-primary"> *</span>}</label>
              <div class="w-full md:w-9/12">
                <input class="input-text font-mono" [id]="f.key" [formControlName]="f.key" [type]="f.type ?? 'text'"
                       [placeholder]="f.placeholder" autocomplete="off" spellcheck="false" />
                @if (form.get(f.key)?.invalid && form.get(f.key)?.dirty) {
                  <small class="text-red-500">{{ f.error }}</small>
                }
              </div>
            </div>
          }
          <div class="flex flex-col md:flex-row md:items-center mb-3 gap-2">
            <label class="w-full md:w-3/12 font-medium" for="heatbitReportedVersion">Reported version</label>
            <div class="w-full md:w-9/12">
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
export class HeatbitSettingsComponent implements OnInit {
  @Input() info!: BitairInfo;
  @Input() uri = '';

  public open = false;
  public form?: FormGroup;
  public endpoints?: HeatbitEndpoints;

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

  ngOnInit(): void {
    this.api.heatbitEndpoints(this.uri).subscribe({
      next: e => { this.endpoints = e; this.buildForm(e); },
      error: () => this.toastr.error('Could not load the Heatbit app link settings'),
    });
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

  clear(): void {
    if (!this.form) return;
    if (!window.confirm('Clear all Heatbit endpoints? This also turns the app link off.')) return;
    const body = {
      heatbitLink: 0, heatbitApiUrl: '', heatbitMetricsPath: '', heatbitPoolConfigPath: '', heatbitWsUrl: '',
      heatbitMqttHost: '', heatbitMqttPort: 0, heatbitMqttTelemetryTopic: '', heatbitMqttCommandsTopic: '',
    };
    this.send(body, 'Heatbit endpoints cleared');
  }

  save(): void {
    if (!this.form || this.form.invalid) return;
    const v = this.form.getRawValue();
    const body: Record<string, unknown> = {
      heatbitApiUrl: (v.heatbitApiUrl ?? '').trim(),
      heatbitMetricsPath: (v.heatbitMetricsPath ?? '').trim(),
      heatbitPoolConfigPath: (v.heatbitPoolConfigPath ?? '').trim(),
      heatbitWsUrl: (v.heatbitWsUrl ?? '').trim(),
      heatbitMqttHost: (v.heatbitMqttHost ?? '').trim(),
      heatbitMqttPort: Number(v.heatbitMqttPort) || 0,
      heatbitMqttTelemetryTopic: (v.heatbitMqttTelemetryTopic ?? '').trim(),
      heatbitMqttCommandsTopic: (v.heatbitMqttCommandsTopic ?? '').trim(),
      heatbitReportedVersion: (v.heatbitReportedVersion ?? '').trim(),
      heatbitMqtt: v.heatbitMqtt ? 1 : 0,
      heatbitPoolSync: v.heatbitPoolSync ? 1 : 0,
    };
    this.send(body, 'Heatbit app link settings saved');
  }

  private send(body: Record<string, unknown>, ok: string): void {
    this.api.update(body, this.uri).subscribe({
      next: () => {
        this.toastr.success(ok);
        this.ngOnInit();
      },
      error: (err: HttpErrorResponse) =>
        this.toastr.error(`Could not save (${err.status || 'no response'}). The device refuses malformed or firmware-update addresses.`),
    });
  }
}
