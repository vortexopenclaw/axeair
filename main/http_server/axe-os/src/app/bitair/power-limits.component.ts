import { Component, Input } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormsModule } from '@angular/forms';
import { HttpErrorResponse } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
import { SliderComponent } from '../components/slider/slider.component';
import { CheckboxComponent } from '../components/checkbox/checkbox.component';
import { BitairApiService } from './bitair-api.service';
import { BitairInfo, limiterAlert, limiterLabel } from './bitair.models';

const SPEC_MA = 2000;
const MAX_MA = 2250;
const MIN_MA = 1000;

// Fuse-safe input power limiting (Settings, below the presets). See
// docs/power-safety.md: input fuse F1 is 3 A on the 15 V input.
@Component({
  selector: 'app-power-limits',
  standalone: true,
  imports: [CommonModule, FormsModule, SliderComponent, CheckboxComponent],
  template: `
    <div class="card" data-testid="power-limits">
      <div class="flex flex-wrap items-center gap-3 mb-1">
        <h4 class="font-medium m-0 mr-auto">Input power limit</h4>
        <span class="status-pill" data-testid="limiter-state" [ngClass]="pillClass">{{ stateLabel }}</span>
      </div>
      <p class="text-sm text-secondary mt-0 mb-4">
        Keeps the input well below the {{ info.inputFuseRating ?? 3 }} A input fuse. Applies to presets and to manual
        frequency and voltage: above the limit the firmware lowers the frequency in 25 MHz steps. The input current is an
        estimate from the core regulator (there is no input current sensor).
      </p>

      @if (alert) {
        <div class="alert mb-4" data-testid="power-alert">
          <div class="flex items-start gap-3">
            <i class="pi pi-exclamation-triangle text-xl text-red-500 mt-1"></i>
            <div class="flex-1">
              <div class="font-medium mb-1">
                @if (info.powerLimiterState === 'latched') { Mining stopped after repeated input power trips }
                @else if (info.powerLimiterPaused === 1) { Mining paused: input current above {{ info.inputCurrentTrip }} A }
                @else { Input power trip: running at the Quiet preset }
              </div>
              <p class="text-sm mt-0 mb-2">
                The estimated input current went above {{ info.inputCurrentTrip }} A for more than 2 seconds. The fan keeps running.
                @if (info.powerLimiterState !== 'latched' && (info.powerLimiterHoldoffS ?? 0) > 0) {
                  Normal limits return in about {{ minutes(info.powerLimiterHoldoffS) }} min.
                }
                Check the power adapter and the settings before clearing.
              </p>
              <button type="button" class="btn btn-danger text-sm" data-testid="power-clear" (click)="clearTrip()">Clear and resume</button>
            </div>
          </div>
        </div>
      }

      <div class="grid grid-cols-1 md:grid-cols-2 xl:grid-cols-4 gap-x-6 gap-y-2 text-sm mb-4">
        <div class="flex justify-between gap-2"><span class="text-secondary">Input current (est.)</span>
          <span data-testid="input-current">{{ amps(info.inputCurrentEstimate) }}</span></div>
        <div class="flex justify-between gap-2"><span class="text-secondary">Input power (est.)</span>
          <span data-testid="input-power">{{ watts(info.inputPowerEstimate) }}</span></div>
        <div class="flex justify-between gap-2"><span class="text-secondary">Input voltage</span>
          <span>{{ (info.inputEstimateVbus ?? 0) > 0 ? (info.inputEstimateVbus | number:'1.1-1') + ' V' : '--' }}{{ info.inputEstimateVbusAssumed === 1 ? ' (assumed)' : '' }}</span></div>
        <div class="flex justify-between gap-2"><span class="text-secondary">Core power (VR out)</span>
          <span>{{ watts(info.corePowerMeasured) }}</span></div>
        <div class="flex justify-between gap-2"><span class="text-secondary">Frequency</span>
          <span data-testid="effective-frequency">{{ info.frequencyEffective ?? info.frequency }} MHz
            @if ((info.powerLimiterFreqCap ?? 0) > 0) { <span class="text-yellow-500">(set {{ info.frequency }})</span> }</span></div>
        <div class="flex justify-between gap-2"><span class="text-secondary">Step-downs / trips</span>
          <span>{{ info.powerLimiterStepDowns ?? 0 }} / {{ info.powerLimiterTrips ?? 0 }}</span></div>
        <div class="flex justify-between gap-2 xl:col-span-2"><span class="text-secondary">Last event</span>
          <span>{{ lastEvent }}</span></div>
      </div>

      <div class="grid grid-cols-1 md:grid-cols-2 gap-4">
        <div>
          <h6 class="flex justify-between mb-1">Sustained input current limit<span data-testid="limit-value">{{ limitA | number:'1.2-2' }} A
            (≈ {{ limitA * 15 | number:'1.0-0' }} W)</span></h6>
          <app-slider [min]="1" [max]="beyond ? 2.25 : 2" [step]="0.05" [(ngModel)]="limitA" (ngModelChange)="dirty = true" />
          <label class="flex items-center gap-2 cursor-pointer select-none text-sm mt-2" for="inputBeyond">
            <app-checkbox inputId="inputBeyond" name="inputBeyond" [ngModel]="beyond" (ngModelChange)="setBeyond($event)" />
            Allow up to 2.25 A (beyond spec, 75 % of the fuse)
          </label>
          @if (limitA > 2.0001) {
            <p class="text-xs text-orange-500 mt-1 mb-0" data-testid="beyond-warning">
              Above 2.0 A the unit may draw more than the adapter that came with it can deliver. Use it only with an adapter
              you know is rated for at least {{ limitA * 15 + 5 | number:'1.0-0' }} W.
            </p>
          }
          <div class="flex justify-end mt-2">
            <button type="button" class="btn btn-secondary text-sm" data-testid="save-limit" [disabled]="!dirty" (click)="saveLimit()">Save limit</button>
          </div>
        </div>
        <div class="text-xs text-secondary">
          <div class="mb-1">Hard trip: above {{ info.inputCurrentTrip ?? 2.5 }} A for 2 s drops to the Quiet preset at once; if the
            current stays high, mining pauses (the fan keeps running). Three trips within an hour stop mining until cleared.</div>
          <div class="mb-1">If the regulator readings fail, the limiter falls back to the Stock preset's frequency and voltage.</div>
          <div>Estimate: core power ÷ 0.85 (regulator) ÷ 0.90 (5 V buck) + 1.5 W, divided by the measured input voltage.
            The purifier fan is powered on the purifier side and is not included. Numbers are estimates until measured on hardware.</div>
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
      padding: 1rem;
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
      next: () => { this.toastr.success(`Input current limit set to ${(ma / 1000).toFixed(2)} A`); this.dirty = false; },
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
