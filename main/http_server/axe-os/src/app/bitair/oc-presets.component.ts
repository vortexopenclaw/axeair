import { Component, EventEmitter, Input, OnInit, Output } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormsModule, NgModel } from '@angular/forms';
import { HttpErrorResponse } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
import { SliderComponent } from '../components/slider/slider.component';
import { CheckboxComponent } from '../components/checkbox/checkbox.component';
import { TooltipDirective } from '../directives/tooltip.directive';
import { BitairApiService } from './bitair-api.service';
import { BitairInfo, BitairPreset, BitairPresets, fanModeLabel, frequencyLimitLabel, resetCheckbox } from './bitair.models';

// Overclock presets for Bitair (Settings page), in the AxeOS settings row
// layout with details in tooltips. Manual frequency and core voltage stay
// available in the regular AxeOS form below.
@Component({
  selector: 'app-oc-presets',
  standalone: true,
  imports: [CommonModule, FormsModule, SliderComponent, CheckboxComponent, TooltipDirective],
  template: `
    @if (presets) {
      <h3 class="mt-5">Performance</h3>
      <div class="card" data-testid="oc-presets">
        <div class="flex flex-col md:flex-row md:items-start mb-4 gap-2">
          <label class="w-full md:w-2/12 font-medium md:pt-2">
            <span appTooltip="Sets frequency and core voltage. Stock is Heatbit's 600 MHz with 50 mV more voltage, because Heatbit's 1150 mV gave about 13 % errors. Every preset runs with the fan at Light or higher. Changing frequency or voltage by hand switches to Custom."
                  tooltipPosition="top" [tooltipToggle]="true">Preset <i class="pi pi-info-circle text-xs text-secondary"></i></span>
          </label>
          <div class="w-full md:w-10/12">
            <div class="grid grid-cols-2 xl:grid-cols-4 gap-2">
              @for (p of presets.presets; track p.id) {
                <button type="button" class="preset text-left" [class.preset-active]="active === p.id"
                        [attr.data-testid]="'preset-' + p.id" [attr.aria-pressed]="active === p.id" (click)="choose(p)"
                        [appTooltip]="presetTip(p)" tooltipPosition="top">
                  <div class="flex items-center justify-between gap-2">
                    <span class="font-medium">{{ p.label }}</span>
                    @if (p.beyondSpec) { <span class="beyond-badge">Beyond spec</span> }
                    @else if (active === p.id) { <i class="pi pi-check text-primary"></i> }
                  </div>
                  <div class="text-sm text-secondary">{{ p.frequency }} MHz · {{ p.coreVoltage }} mV</div>
                  <div class="text-sm text-secondary" [attr.data-testid]="'preset-input-' + p.id">
                    <span class="whitespace-nowrap">≈ {{ p.expectedHashrate / 1000 | number:'1.2-2' }} TH/s</span> ·
                    <span class="whitespace-nowrap">≤ {{ p.expectedInputA | number:'1.2-2' }} A</span>
                  </div>
                </button>
              }
            </div>
            @if (active === 'custom') {
              <div class="preset preset-active preset-custom mt-2" data-testid="preset-current">
                <div class="flex items-center justify-between gap-2">
                  <span class="font-medium">Custom</span><i class="pi pi-check text-primary"></i>
                </div>
                <div class="text-sm text-secondary">{{ info.frequency }} MHz · {{ info.coreVoltage }} mV, set by hand below. Pick a preset to leave Custom.</div>
              </div>
            }
            <small class="block mt-2 text-secondary" data-testid="preset-applies-now">A preset applies right away, no Save or restart needed.</small>
            @if (pendingMax) {
              <div class="confirm mt-3" data-testid="max-confirm">
                <div class="font-medium mb-1">{{ pendingMax.label }} runs beyond Heatbit's {{ presets.specChipW ?? 17 }} W chip spec</div>
                <p class="text-sm mt-0 mb-2">More heat and noise, at your own risk. Step-down and the input limit still apply.</p>
                <div class="flex gap-2">
                  <button type="button" class="btn btn-danger" (click)="confirmMax()" data-testid="max-confirm-yes">Use {{ pendingMax.label }}</button>
                  <button type="button" class="btn btn-secondary" (click)="pendingMax = undefined">Cancel</button>
                </div>
              </div>
            }
          </div>
        </div>
        <div class="flex flex-col md:flex-row md:items-center mb-4 gap-2">
          <label class="w-full md:w-2/12 font-medium">
            <span [appTooltip]="stepDownTip" tooltipPosition="top" [tooltipToggle]="true">Auto Step-down <i class="pi pi-info-circle text-xs text-secondary"></i></span>
          </label>
          <div class="w-full md:w-10/12 flex flex-wrap items-center gap-3">
            <app-checkbox inputId="ocAutoStepDown" name="ocAutoStepDown" [ngModel]="info.ocAutoStepDown === 1" #stepDown="ngModel"
                          (ngModelChange)="setStepDown($event, stepDown)" />
            @if (limitLabel) {
              <small class="text-yellow-500" data-testid="stepdown-status">{{ limitLabel }}@if (info.thermalLimitAtFloor === 1) { · at the floor }</small>
            } @else if ((info.thermalLimitSteps ?? 0) > 0 && (info.thermalLimitAgeS ?? -1) >= 0) {
              <small class="text-secondary" data-testid="stepdown-last">Back to the set frequency, last change {{ ago(info.thermalLimitAgeS) }}</small>
            }
          </div>
        </div>
        <div class="flex flex-col md:flex-row md:items-center mb-4 gap-2">
          <label class="w-full md:w-2/12 font-medium">
            <span [appTooltip]="chipLimitTip" tooltipPosition="top" [tooltipToggle]="true">Chip Temp Limit <i class="pi pi-info-circle text-xs text-secondary"></i></span>
          </label>
          <div class="w-full md:w-10/12">
            <label class="block mb-1" data-testid="chip-limit-value">{{ chipLimit }} °C</label>
            <div class="flex items-center gap-3">
              <app-slider class="flex-1" [min]="presets.stepDownChipMin ?? 45" [max]="presets.stepDownChipTemp" [step]="1" [(ngModel)]="chipLimit"
                          (ngModelChange)="chipDirty = true" />
              <button type="button" class="btn btn-secondary text-sm" [disabled]="!chipDirty" (click)="saveChipLimit()"
                      data-testid="chip-limit-save">Save</button>
            </div>
          </div>
        </div>
        <div class="flex flex-col md:flex-row md:items-center gap-2">
          <label class="w-full md:w-2/12 font-medium">
            <span [appTooltip]="powerLimitTip" tooltipPosition="top" [tooltipToggle]="true" data-testid="power-limit-label">Power Limit (AxeOS) <i class="pi pi-info-circle text-xs text-secondary"></i></span>
          </label>
          <div class="w-full md:w-10/12">
            <label class="block mb-1">{{ powerLimit }} W @if ((info.corePowerMeasured ?? -1) >= 0) {<span class="text-secondary text-sm">(about {{ powerLimit - 5 }} W measured core power)</span>}</label>
            <div class="flex items-center gap-3">
              <app-slider class="flex-1" [min]="15" [max]="presets.powerLimitMax" [step]="1" [(ngModel)]="powerLimit"
                          (ngModelChange)="powerDirty = true" />
              <button type="button" class="btn btn-secondary text-sm" [disabled]="!powerDirty" (click)="savePowerLimit()">Save</button>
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
      padding: .5rem .75rem;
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
    if (!this.chipDirty && v.ocChipLimitC) this.chipLimit = v.ocChipLimitC;
  }
  get info(): BitairInfo { return this._info; }
  @Input() uri = '';
  @Output() applied = new EventEmitter<BitairPreset>();

  public presets?: BitairPresets;
  public pendingMax?: BitairPreset;
  public powerLimit = 28;
  public powerDirty = false;
  public chipLimit = 67;
  public chipDirty = false;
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

  presetTip(p: BitairPreset): string {
    const beyond = p.beyondSpec ? `, beyond Heatbit's ${this.presets?.specChipW ?? 17} W chip spec` : '';
    return `≈ ${p.expectedPowerW.toFixed(1)} W, fan at least ${fanModeLabel(p.minFanMode)}${beyond}`;
  }

  fanLabel(mode: string): string {
    return fanModeLabel(mode);
  }

  get limitLabel(): string {
    return frequencyLimitLabel(this.info);
  }

  get stepDownTip(): string {
    const p = this.presets;
    const chip = this.info?.ocChipLimitC ?? p?.stepDownChipTemp ?? 67;
    const margin = p?.stepDownRecoverMarginC ?? 5;
    return `Lowers the frequency ${p?.stepDownMhz ?? 25} MHz when the chip reaches ${chip} °C or the regulator `
      + `${p?.stepDownVrTemp ?? 80} °C, then another ${p?.stepDownMhz ?? 25} MHz each minute while still hot, down to `
      + `${p?.stepDownFloorMhz ?? 400} MHz. Voltage follows. Steps back up one step every 5 min once the chip is below `
      + `${chip - margin} °C and the regulator below ${(p?.stepDownVrTemp ?? 80) - margin} °C. Works for presets and manual settings.`;
  }

  get powerLimitTip(): string {
    return 'Compares AxeOS power (the power field in the API): measured core power plus a 5 W allowance for the rest '
      + 'of the board. Above it, frequency drops in 25 MHz steps. The Current Limit under Input Power protects the '
      + 'fuse. Whichever limit is reached first applies.';
  }

  get chipLimitTip(): string {
    const max = this.presets?.stepDownChipTemp ?? 67;
    return `Chip temperature where Auto Step-down starts. Lower only (${this.presets?.stepDownChipMin ?? 45}-${max} °C). `
      + `Default ${max} °C.`;
  }

  setStepDown(on: boolean, box: NgModel): void {
    this.save({ ocAutoStepDown: on ? 1 : 0 }, 'Auto step-down saved', undefined,
      () => resetCheckbox(box, this.info.ocAutoStepDown === 1));
  }

  saveChipLimit(): void {
    const sent = this.chipLimit;
    this.save({ ocChipLimitC: Math.round(this.chipLimit) }, 'Chip temp limit saved', () => this.chipDirty = this.chipLimit !== sent);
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
    const sent = this.powerLimit;
    this.save({ ocPowerLimit: Math.round(this.powerLimit) }, 'Power limit saved', () => this.powerDirty = this.powerLimit !== sent);
  }

  private apply(p: BitairPreset, extra: Record<string, unknown>): void {
    this.save({ ocPreset: p.id, ...extra }, `${p.label} preset applied`, () => this.applied.emit(p));
  }

  save(update: Record<string, unknown>, ok: string, done?: () => void, failed?: () => void): void {
    this.api.update(update, this.uri).subscribe({
      next: () => { this.toastr.success(ok); done?.(); },
      error: (err: HttpErrorResponse) => {
        failed?.();
        this.toastr.error(`Could not save (${err.status || 'no response'})`);
      },
    });
  }
}
