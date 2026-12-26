import { Component, Input, OnDestroy } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormsModule, NgModel } from '@angular/forms';
import { RouterModule } from '@angular/router';
import { HttpErrorResponse } from '@angular/common/http';
import { Subject, Subscription, debounceTime, filter } from 'rxjs';
import { ToastrService } from 'ngx-toastr';
import { SliderComponent } from '../components/slider/slider.component';
import { CheckboxComponent } from '../components/checkbox/checkbox.component';
import { SegmentedComponent, SegmentOption } from './segmented.component';
import { BitairApiService } from './bitair-api.service';
import { BitairInfo, FAN_MODES, MANUAL_FAN_MAX, fanModeLabel, fanOverrideLabel, purifierOffDetail, purifierOffLabel, resetCheckbox } from './bitair.models';

// Fan mode, manual speed, purifier status tiles and the display LED.
// compact: dashboard strip (fan mode only).
@Component({
  selector: 'app-purifier-control',
  standalone: true,
  imports: [CommonModule, FormsModule, RouterModule, SliderComponent, CheckboxComponent, SegmentedComponent],
  template: `
    <app-segmented [options]="modeOptions" [value]="info.purifierFanMode" ariaLabel="Fan mode"
                   (valueChange)="setMode($event)" data-testid="fan-mode" />

    @if (compact && pendingOff) {
      <div class="flex flex-wrap items-center gap-2 mt-2 text-sm" data-testid="compact-off-confirm">
        <span class="text-yellow-500">Off pauses mining.</span>
        <button type="button" class="btn btn-secondary text-sm py-1" (click)="confirmOff()" data-testid="compact-off-yes">Turn off</button>
        <button type="button" class="btn btn-secondary text-sm py-1" (click)="pendingOff = false">Cancel</button>
      </div>
    }

    @if (!compact) {
      @if (info.purifierFanMode === 'manual') {
        <div class="mt-3" data-testid="manual-speed">
          <h6 class="flex justify-between mb-1">Manual speed<span>{{ manual }} %</span></h6>
          <app-slider [min]="0" [max]="manualMax" [step]="1" [(ngModel)]="manual" (ngModelChange)="manualDirty = true; manual$.next($event)" />
        </div>
      }
      @if (info.purifierFanMode === 'autotemp') {
        <p class="text-sm text-secondary mt-2 mb-0" data-testid="autotemp-note">
          Follows the ASIC temperature: Light at {{ info.temptarget - 10 }} °C, Turbo at {{ info.temptarget }} °C.
          Change the target in <a routerLink="/settings" class="text-primary">Settings</a> (Temp target setpoint).
        </p>
      }
      @if (offLabel) {
        <p class="text-sm mt-2 mb-0" data-testid="purifier-off-status">
          <i class="pi pi-pause-circle text-yellow-500 mr-1"></i><span class="text-yellow-500">{{ offLabel }}</span>
          <span class="text-secondary"> · {{ offDetail }}. Pick a fan mode to resume.</span>
        </p>
      } @else if (info.purifierFanMode === 'off') {
        <p class="text-sm text-secondary mt-2 mb-0">Off pauses mining. The fan runs at Light until the chip has cooled, then stops.</p>
      }

      <div class="grid grid-cols-2 md:grid-cols-4 gap-2 mt-4" data-testid="purifier-tiles">
        <div class="tile">
          <span class="tile-label">Fan output</span>
          <span class="tile-value">{{ info.fanPercent ?? 0 | number:'1.0-0' }} %</span>
        </div>
        <div class="tile">
          <span class="tile-label">Front panel request</span>
          <span class="tile-value" data-testid="front-panel-request">{{ requestedLabel }}</span>
        </div>
        <div class="tile">
          <span class="tile-label">Override</span>
          <span class="tile-value" [class.text-yellow-500]="hasOverride">{{ overrideLabel }}</span>
        </div>
        <div class="tile">
          <span class="tile-label">VBUS</span>
          <span class="tile-value">{{ (info.inputVoltageVbus ?? -1) >= 0 ? (info.inputVoltageVbus | number:'1.1-1') + ' V' : '--' }}</span>
        </div>
      </div>
      <p class="text-xs text-secondary mt-2 mb-0" data-testid="front-panel-note">
        Front panel request is what the purifier's own buttons last asked for. AxeAir follows a button press when it
        happens, so the fan mode above can differ after you pick a mode here or in the Heatbit app.
      </p>

      <div class="mt-4">
        <h6 class="flex justify-between mb-1">Display LED<span>{{ info.nightMode === 1 ? 'Off (night mode)' : led + ' %' }}</span></h6>
        <app-slider [min]="0" [max]="100" [step]="5" [(ngModel)]="led" (ngModelChange)="ledDirty = true; led$.next($event)"
                    [disabled]="info.nightMode === 1" />
        <label class="flex items-center gap-2 cursor-pointer select-none" for="bitairNightMode">
          <app-checkbox inputId="bitairNightMode" name="bitairNightMode" [ngModel]="info.nightMode === 1" #night="ngModel"
                        (ngModelChange)="setNight($event, night)" />
          Night mode (LED off)
        </label>
      </div>
    }
  `,
  styles: [`
    .tile {
      display: flex; flex-direction: column; gap: .1rem;
      border: 1px solid var(--color-border-content);
      border-radius: var(--border-radius, 2px);
      padding: .4rem .6rem;
    }
    .tile-label { font-size: .75rem; color: var(--color-text-secondary); }
    .tile-value { font-weight: 500; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  `]
})
export class PurifierControlComponent implements OnDestroy {
  @Input() set info(v: BitairInfo) {
    this._info = v;
    if (!this.manualDirty) this.manual = v.purifierManualFanPercent ?? 56;
    if (!this.ledDirty) this.led = v.ledBrightness ?? 100;
  }
  get info(): BitairInfo { return this._info; }
  @Input() compact = false;
  @Input() uri = '';

  public readonly manualMax = MANUAL_FAN_MAX;
  public manual = 56;
  public led = 100;
  // null drops a speed that hasn't been sent yet.
  public manual$ = new Subject<number | null>();
  public led$ = new Subject<number>();
  private _info!: BitairInfo;
  public manualDirty = false;
  public ledDirty = false;
  // Dashboard strip: Off pauses mining, so it asks once before sending.
  public pendingOff = false;
  private subs: Subscription[] = [];

  constructor(private api: BitairApiService, private toastr: ToastrService) {
    this.subs.push(this.manual$.pipe(debounceTime(600), filter(v => v !== null)).subscribe(v => {
      this.save({ purifierFanMode: 'manual', purifierManualFanPercent: Math.round(v) }, 'Fan speed', () => this.manualDirty = false);
    }));
    this.subs.push(this.led$.pipe(debounceTime(600)).subscribe(v => {
      this.save({ ledBrightness: Math.round(v) }, 'LED brightness', () => this.ledDirty = false);
    }));
  }

  get modeOptions(): SegmentOption[] {
    return FAN_MODES
      .filter(m => !this.compact || ['off', 'silent', 'auto', 'turbo'].includes(m.value) || m.value === this.info?.purifierFanMode)
      .map(m => ({
        value: m.value, label: m.label, testId: 'fan-mode-' + m.value,
        hint: m.value === 'off' ? 'Off pauses mining' : undefined,
      }));
  }

  get requestedLabel(): string {
    const label = fanModeLabel(this.info.purifierInputMode);
    const duty = this.info.purifierInputDuty ?? -1;
    return duty >= 0 ? `${label} (${duty.toFixed(0)} %)` : label;
  }

  get offLabel(): string {
    return purifierOffLabel(this.info);
  }

  get offDetail(): string {
    return purifierOffDetail(this.info);
  }

  get hasOverride(): boolean {
    return !!this.info.fanOverride && this.info.fanOverride !== 'none';
  }

  get overrideLabel(): string {
    return fanOverrideLabel(this.info.fanOverride);
  }

  setMode(mode: string): void {
    if (this.compact && mode === 'off') {
      this.pendingOff = true;
      return;
    }
    this.pendingOff = false;
    this.manual$.next(null);
    this.manualDirty = false;
    this.save({ purifierFanMode: mode }, 'Fan mode');
  }

  confirmOff(): void {
    this.pendingOff = false;
    this.save({ purifierFanMode: 'off' }, 'Fan mode');
  }

  setNight(on: boolean, box: NgModel): void {
    this.save({ nightMode: on ? 1 : 0 }, 'Night mode', undefined, () => resetCheckbox(box, this.info.nightMode === 1));
  }

  private save(update: Record<string, unknown>, what: string, done?: () => void, failed?: () => void): void {
    this.api.update(update, this.uri).subscribe({
      next: () => { done?.(); },
      error: (err: HttpErrorResponse) => {
        done?.();
        failed?.();
        this.toastr.error(`Could not save ${what.toLowerCase()} (${err.status || 'no response'})`);
      }
    });
  }

  ngOnDestroy(): void {
    this.subs.forEach(s => s.unsubscribe());
  }
}
