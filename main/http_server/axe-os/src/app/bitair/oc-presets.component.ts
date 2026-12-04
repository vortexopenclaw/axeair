import { Component, EventEmitter, Input, OnInit, Output } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormsModule } from '@angular/forms';
import { HttpErrorResponse } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
import { SliderComponent } from '../components/slider/slider.component';
import { CheckboxComponent } from '../components/checkbox/checkbox.component';
import { BitairApiService } from './bitair-api.service';
import { BitairInfo, BitairPreset, BitairPresets, fanModeLabel } from './bitair.models';

// Overclock presets for Bitair (Settings page). Manual frequency and core
// voltage stay available in the regular AxeOS form below.
@Component({
  selector: 'app-oc-presets',
  standalone: true,
  imports: [CommonModule, FormsModule, SliderComponent, CheckboxComponent],
  template: `
    @if (presets) {
      <div class="card" data-testid="oc-presets">
        <h4 class="font-medium mb-1">Performance presets</h4>
        <p class="text-sm text-secondary mt-0 mb-4">
          Each preset sets frequency, core voltage and a minimum fan mode. Power is the AxeOS power estimate; input is the
          estimated current from the 15 V input, kept at or below {{ presets.presetTargetA ?? 1.8 }} A per preset (the input
          limit is {{ info.inputCurrentLimit ?? presets.inputLimitDefaultA ?? 2 }} A). All numbers are estimates until confirmed on
          hardware. Changing frequency or voltage by hand switches to Custom.
        </p>

        <div class="grid grid-cols-1 sm:grid-cols-2 xl:grid-cols-4 gap-3">
          @for (p of presets.presets; track p.id) {
            <button type="button" class="preset text-left" [class.preset-active]="active === p.id"
                    [class.preset-beyond]="p.beyondSpec" [attr.data-testid]="'preset-' + p.id"
                    [attr.aria-pressed]="active === p.id" (click)="choose(p)">
              <div class="flex items-center justify-between gap-2 mb-1">
                <span class="font-medium">{{ p.label }}</span>
                @if (active === p.id) { <i class="pi pi-check text-primary"></i> }
              </div>
              <div class="text-sm">{{ p.frequency }} MHz · {{ p.coreVoltage }} mV</div>
              <div class="text-sm text-secondary">≈ {{ p.expectedHashrate / 1000 | number:'1.2-2' }} TH/s · ≈ {{ p.expectedPowerW | number:'1.0-1' }} W</div>
              @if (p.expectedInputA) {
                <div class="text-sm text-secondary" [attr.data-testid]="'preset-input-' + p.id">Input ≤ {{ p.expectedInputA | number:'1.2-2' }} A (est.)</div>
              }
              <div class="text-sm text-secondary">Fan at least {{ fanLabel(p.minFanMode) }}</div>
              @if (p.beyondSpec) {
                <div class="beyond-badge mt-2">Beyond Heatbit's {{ presets.specChipW ?? 17 }} W chip spec</div>
              }
            </button>
          }
        </div>
        <div class="text-sm mt-3" data-testid="preset-current">
          <span class="text-secondary">Now:</span>
          {{ active === 'custom' ? 'Custom (' + info.frequency + ' MHz, ' + info.coreVoltage + ' mV)' : activeLabel }}
        </div>

        @if (pendingMax) {
          <div class="confirm mt-4" data-testid="max-confirm">
            <div class="flex items-start gap-3">
              <i class="pi pi-exclamation-triangle text-xl text-orange-500 mt-1"></i>
              <div class="flex-1">
                <div class="font-medium mb-1">{{ pendingMax.label }} runs beyond Heatbit's {{ presets.specChipW ?? 17 }} W chip spec</div>
                <p class="text-sm mt-0 mb-2">
                  About {{ pendingMax.expectedPowerW | number:'1.0-1' }} W in AxeOS (up to {{ pendingMax.expectedInputA | number:'1.2-2' }} A
                  input, estimated), more heat and noise (fan at least {{ fanLabel(pendingMax.minFanMode) }}). The input power
                  limiter still applies. The firmware steps down
                  to the next preset if the chip reaches {{ presets.stepDownChipTemp }} °C, the regulator {{ presets.stepDownVrTemp }} °C,
                  or core power passes the limit below. You use it at your own risk.
                </p>
                <div class="flex gap-2">
                  <button type="button" class="btn btn-danger" (click)="confirmMax()" data-testid="max-confirm-yes">Use {{ pendingMax.label }}</button>
                  <button type="button" class="btn btn-secondary" (click)="pendingMax = undefined">Cancel</button>
                </div>
              </div>
            </div>
          </div>
        }

        <div class="grid grid-cols-1 md:grid-cols-2 gap-4 mt-5">
          <div>
            <label class="flex items-center gap-2 cursor-pointer select-none" for="ocAutoStepDown">
              <app-checkbox inputId="ocAutoStepDown" name="ocAutoStepDown" [ngModel]="info.ocAutoStepDown === 1"
                            (ngModelChange)="save({ ocAutoStepDown: $event ? 1 : 0 }, 'Auto step-down saved')" />
              Automatic step-down
            </label>
            <p class="text-xs text-secondary mt-1 mb-0">
              Drops to the next lower preset when the chip is at {{ presets.stepDownChipTemp }} °C or more, the regulator at
              {{ presets.stepDownVrTemp }} °C or more, or core power is above the limit, for 10 seconds.
            </p>
            @if ((info.ocStepDownAgeS ?? -1) >= 0) {
              <p class="text-sm text-yellow-500 mt-2 mb-0" data-testid="stepdown-status">
                Stepped down from {{ presetLabel(info.ocStepDownFrom) }} ({{ reasonLabel(info.ocStepDownReason) }}), {{ ago(info.ocStepDownAgeS) }}.
              </p>
            }
          </div>
          <div>
            <h6 class="flex justify-between mb-1">Core power limit<span>{{ powerLimit }} W</span></h6>
            <app-slider [min]="15" [max]="presets.powerLimitMax" [step]="1" [(ngModel)]="powerLimit"
                        (ngModelChange)="powerDirty = true" />
            <div class="flex justify-end">
              <button type="button" class="btn btn-secondary text-sm" [disabled]="!powerDirty" (click)="savePowerLimit()">Save limit</button>
            </div>
          </div>
        </div>
      </div>
    }
  `,
  styles: [`
    .preset {
      border: 1px solid var(--color-border-content);
      border-radius: var(--border-radius, 2px);
      padding: .75rem;
      background: transparent;
      color: var(--color-text-main);
      cursor: pointer;
      transition: border-color .15s, background-color .15s;
    }
    .preset:hover { background: var(--color-bg-hover); }
    .preset-active { border-color: var(--color-primary); box-shadow: inset 0 0 0 1px var(--color-primary); }
    .beyond-badge {
      display: inline-block; font-size: .75rem; font-weight: 500; padding: .05rem .5rem; border-radius: 999px;
      color: #f97316; border: 1px solid color-mix(in srgb, #f97316 50%, transparent);
      background: color-mix(in srgb, #f97316 12%, transparent);
    }
    .confirm {
      border: 1px solid color-mix(in srgb, #f97316 50%, transparent);
      background: color-mix(in srgb, #f97316 8%, transparent);
      border-radius: var(--border-radius, 2px);
      padding: 1rem;
    }
  `]
})
export class OcPresetsComponent implements OnInit {
  @Input() set info(v: BitairInfo) {
    this._info = v;
    if (!this.powerDirty && v.ocPowerLimit) this.powerLimit = v.ocPowerLimit;
  }
  get info(): BitairInfo { return this._info; }
  @Input() uri = '';
  @Output() applied = new EventEmitter<BitairPreset>();

  public presets?: BitairPresets;
  public pendingMax?: BitairPreset;
  public powerLimit = 28;
  public powerDirty = false;
  private _info!: BitairInfo;

  constructor(private api: BitairApiService, private toastr: ToastrService) {}

  ngOnInit(): void {
    this.api.presets(this.uri).subscribe({
      next: p => this.presets = p,
      error: () => this.presets = undefined,
    });
  }

  get active(): string {
    return this.info?.ocPresetActive ?? 'custom';
  }

  get activeLabel(): string {
    return this.presetLabel(this.active);
  }

  presetLabel(id?: string): string {
    return this.presets?.presets.find(p => p.id === id)?.label ?? 'Custom';
  }

  fanLabel(mode: string): string {
    return fanModeLabel(mode);
  }

  reasonLabel(r?: string): string {
    switch (r) {
      case 'chip-temp': return 'chip temperature';
      case 'vr-temp': return 'regulator temperature';
      case 'power': return 'power limit';
      default: return r ?? '';
    }
  }

  ago(s?: number): string {
    if (s === undefined || s < 0) return '';
    if (s < 90) return `${s} s ago`;
    if (s < 5400) return `${Math.round(s / 60)} min ago`;
    return `${Math.round(s / 3600)} h ago`;
  }

  choose(p: BitairPreset): void {
    if (p.beyondSpec) {
      this.pendingMax = p;
      return;
    }
    this.pendingMax = undefined;
    this.apply(p, {});
  }

  confirmMax(): void {
    const p = this.pendingMax;
    this.pendingMax = undefined;
    if (p) this.apply(p, { ocBeyondSpecAck: 1 });
  }

  savePowerLimit(): void {
    this.save({ ocPowerLimit: Math.round(this.powerLimit) }, 'Power limit saved', () => this.powerDirty = false);
  }

  private apply(p: BitairPreset, extra: Record<string, unknown>): void {
    this.save({ ocPreset: p.id, ...extra }, `${p.label} preset applied`, () => this.applied.emit(p));
  }

  save(update: Record<string, unknown>, ok: string, done?: () => void): void {
    this.api.update(update, this.uri).subscribe({
      next: () => { this.toastr.success(ok); done?.(); },
      error: (err: HttpErrorResponse) => this.toastr.error(`Could not save (${err.status || 'no response'})`),
    });
  }
}
