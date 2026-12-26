import { Component, Input } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormsModule } from '@angular/forms';
import { HttpErrorResponse } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
import { SliderComponent } from '../components/slider/slider.component';
import { CheckboxComponent } from '../components/checkbox/checkbox.component';
import { TooltipDirective } from '../directives/tooltip.directive';
import { BitairApiService } from './bitair-api.service';
import { BitairInfo, frequencyLimitReasonLabel, limiterAlert, limiterLabel } from './bitair.models';

const SPEC_MA = 2000;
const MAX_MA = 2250;
const MIN_MA = 1000;

// Fuse-safe input power limiting (Settings, below the presets). See
// docs/power-safety.md: input fuse F1 is 3 A on the 15 V input.
@Component({
  selector: 'app-power-limits',
  standalone: true,
  imports: [CommonModule, FormsModule, SliderComponent, CheckboxComponent, TooltipDirective],
  template: `
    <h3 class="mt-5">Input Power</h3>
    <div class="card" data-testid="power-limits">
      @if (alert) {
        <div class="alert mb-4" data-testid="power-alert">
          <div class="font-medium mb-1">
            <i class="pi pi-exclamation-triangle text-red-500 mr-2"></i>
            @if (info.powerLimiterState === 'latched') { Mining stopped after repeated input power trips }
            @else if (info.powerLimiterPaused === 1) { Mining paused: input current above {{ info.inputCurrentTrip }} A }
            @else { Input power trip: capped at 525 MHz / 1175 mV }
          </div>
          <p class="text-sm mt-0 mb-2">
            The fan keeps running.
            @if (info.powerLimiterState !== 'latched' && (info.powerLimiterHoldoffS ?? 0) > 0) {
              Normal limits return in about {{ minutes(info.powerLimiterHoldoffS) }} min.
            }
            Check the adapter and settings before clearing.
          </p>
          <button type="button" class="btn btn-danger text-sm" data-testid="power-clear" (click)="clearTrip()">Clear and resume</button>
        </div>
      }
      <div class="flex flex-col md:flex-row md:items-center mb-4 gap-2">
        <label class="w-full md:w-2/12 font-medium">
          <span appTooltip="Estimated from the core regulator. There is no input current sensor." tooltipPosition="top" [tooltipToggle]="true">
            Input (est.) <i class="pi pi-info-circle text-xs text-secondary"></i></span>
        </label>
        <div class="w-full md:w-10/12 flex flex-wrap items-center gap-x-4 gap-y-1">
          <span data-testid="input-current">{{ amps(info.inputCurrentEstimate) }}</span>
          <span class="text-secondary" data-testid="input-power">{{ watts(info.inputPowerEstimate) }}</span>
          <span class="text-secondary" data-testid="effective-frequency">{{ info.frequencyEffective ?? info.frequency }} MHz
            @if ((info.frequencyLimitMhz ?? info.powerLimiterFreqCap ?? 0) > 0) {
              <span class="text-yellow-500">(set {{ info.frequency }}@if (reasonLabel) {, {{ reasonLabel }}})</span>
            }</span>
          <span class="status-pill" data-testid="limiter-state" [ngClass]="pillClass"
                [appTooltip]="'Step-downs ' + (info.powerLimiterStepDowns ?? 0) + ', trips ' + (info.powerLimiterTrips ?? 0) + '. Last event: ' + lastEvent"
                tooltipPosition="top">{{ stateLabel }}</span>
        </div>
      </div>
      <div class="flex flex-col md:flex-row md:items-center mb-4 gap-2">
        <label class="w-full md:w-2/12 font-medium">
          <span [appTooltip]="'Keeps the input below the ' + (info.inputFuseRating ?? 3) + ' A fuse. Above it, frequency drops in 25 MHz steps. Above ' + (info.inputCurrentTrip ?? 2.5) + ' A for 2 s: capped at 525 MHz / 1175 mV, then a mining pause.'"
                tooltipPosition="top" [tooltipToggle]="true">Current Limit <i class="pi pi-info-circle text-xs text-secondary"></i></span>
        </label>
        <div class="w-full md:w-10/12">
          <label class="block mb-1">
            <span data-testid="limit-value">{{ limitA | number:'1.2-2' }} A (≈ {{ limitA * 15 | number:'1.0-0' }} W)</span>
            @if (limitA > 2.0001) {
              <b class="text-orange-500 ml-2 font-medium" data-testid="beyond-warning">Needs an adapter rated {{ limitA * 15 + 5 | number:'1.0-0' }} W or more</b>
            }
          </label>
          <div class="flex items-center gap-3">
            <app-slider class="flex-1" [min]="1" [max]="beyond ? 2.25 : 2" [step]="0.05" [(ngModel)]="limitA" (ngModelChange)="dirty = true" />
            <button type="button" class="btn btn-secondary text-sm" data-testid="save-limit" [disabled]="!dirty" (click)="saveLimit()">Save</button>
          </div>
        </div>
      </div>
      <div class="flex flex-col md:flex-row md:items-center gap-2">
        <label for="inputBeyond" class="w-full md:w-2/12 font-medium cursor-pointer select-none">Allow 2.25 A</label>
        <div class="w-full md:w-10/12 flex items-center gap-2">
          <app-checkbox inputId="inputBeyond" name="inputBeyond" [ngModel]="beyond" (ngModelChange)="setBeyond($event)" />
          <small class="text-secondary">Beyond spec, 75 % of the fuse</small>
        </div>
      </div>
    </div>
  `,
  styles: [`
    .status-pill {
      display: inline-flex; align-items: center; padding: .1rem .6rem; border-radius: 999px; font-size: .8rem;
      border: 1px solid var(--color-border-content);
    }
    .pill-ok { color: #22c55e; border-color: color-mix(in srgb, #22c55e 50%, transparent); }
    .pill-warn { color: #eab308; border-color: color-mix(in srgb, #eab308 50%, transparent); }
    .pill-bad { color: #ef4444; border-color: color-mix(in srgb, #ef4444 50%, transparent); }
    .alert {
      border: 1px solid color-mix(in srgb, #ef4444 50%, transparent);
      background: color-mix(in srgb, #ef4444 8%, transparent);
      border-radius: var(--border-radius, 2px);
      padding: .75rem 1rem;
    }
  `]
})
export class PowerLimitsComponent {
  @Input() set info(v: BitairInfo) {
    this._info = v;
    if (!this.dirty && v.inputCurrentLimit) {
      this.limitA = Math.round(v.inputCurrentLimit * 100) / 100;
      if (this.limitA > SPEC_MA / 1000) this.beyond = true;
    }
  }
  get info(): BitairInfo { return this._info; }
  @Input() uri = '';

  public limitA = 2.0;
  public beyond = false;
  public dirty = false;
  private _info!: BitairInfo;

  constructor(private api: BitairApiService, private toastr: ToastrService) {}

  get alert(): boolean {
    return limiterAlert(this.info);
  }

  get reasonLabel(): string {
    const r = this.info?.frequencyLimitReason;
    return r && r !== 'none' ? frequencyLimitReasonLabel(r) : '';
  }

  get stateLabel(): string {
    return limiterLabel(this.info?.powerLimiterState);
  }

  get pillClass(): string {
    switch (this.info?.powerLimiterState) {
      case 'ok': case 'idle': case 'startup': return 'pill-ok';
      case 'limiting': case 'sensor-fallback': return 'pill-warn';
      default: return 'pill-bad';
    }
  }

  get lastEvent(): string {
    const ev = this.info?.powerLimiterLastEvent;
    if (!ev || ev === 'none') return 'None';
    return `${ev} (${this.info.powerLimiterLastReason}), ${this.ago(this.info.powerLimiterLastEventAgeS)}`;
  }

  amps(v?: number): string {
    return v === undefined || v < 0 ? '--' : `${v.toFixed(2)} A`;
  }

  watts(v?: number): string {
    return v === undefined || v < 0 ? '--' : `${v.toFixed(1)} W`;
  }

  minutes(s?: number): number {
    return Math.max(1, Math.ceil((s ?? 0) / 60));
  }

  ago(s?: number): string {
    if (s === undefined || s < 0) return '';
    if (s < 90) return `${s} s ago`;
    if (s < 5400) return `${Math.round(s / 60)} min ago`;
    return `${Math.round(s / 3600)} h ago`;
  }

  setBeyond(on: boolean): void {
    this.beyond = on;
    if (!on && this.limitA > SPEC_MA / 1000) {
      this.limitA = SPEC_MA / 1000;
      this.dirty = true;
    }
  }

  public limitMa(): number {
    return Math.min(MAX_MA, Math.max(MIN_MA, Math.round(this.limitA * 1000 / 50) * 50));
  }

  saveLimit(): void {
    const sent = this.limitA;
    const ma = this.limitMa();
    const body: Record<string, unknown> = { inputCurrentLimitMa: ma };
    if (ma > SPEC_MA) {
      if (!this.beyond) {
        this.toastr.error('Tick "Allow up to 2.25 A" to go above 2.0 A.');
        return;
      }
      body['inputBeyondSpecAck'] = 1;
    }
    this.api.update(body, this.uri).subscribe({
      next: () => { this.toastr.success(`Input current limit set to ${(ma / 1000).toFixed(2)} A`); this.dirty = this.limitA !== sent; },
      error: (err: HttpErrorResponse) => this.toastr.error(`Could not save (${err.status || 'no response'})`),
    });
  }

  clearTrip(): void {
    this.api.powerClear(this.uri).subscribe({
      next: r => this.toastr.success(r?.message ?? 'Cleared'),
      error: (err: HttpErrorResponse) => this.toastr.error(`Could not clear (${err.status || 'no response'})`),
    });
  }
}
