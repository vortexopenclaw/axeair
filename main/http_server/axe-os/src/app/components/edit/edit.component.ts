import { HttpErrorResponse } from '@angular/common/http';
import { getHttpErrorMessage } from 'src/app/utils/error-handler';
import { Component, Input, OnInit, OnDestroy, OnChanges, SimpleChanges } from '@angular/core';
import { FormBuilder, FormGroup, FormControl, Validators, ReactiveFormsModule } from '@angular/forms';
import { ToastrService } from 'ngx-toastr';
import { forkJoin, startWith, Subject, takeUntil, pairwise, BehaviorSubject, Observable, first } from 'rxjs';
import { LoadingService } from 'src/app/services/loading.service';
import { LiveDataService } from 'src/app/services/live-data.service';
import { SystemApiService } from 'src/app/services/system.service';
import { ActivatedRoute } from '@angular/router';
import { DateAgoPipe } from 'src/app/pipes/date-ago.pipe';
import { DropdownComponent } from '../dropdown/dropdown.component';
import { SelectOption } from '../../models/select-option.model';
import { CommonModule } from '@angular/common';
import { TooltipDirective } from '../../directives/tooltip.directive';
import { CheckboxComponent } from '../checkbox/checkbox.component';
import { SliderComponent } from '../slider/slider.component';
import { RouterModule } from '@angular/router';
import { BITAIR_SPEC_CHIP_W, bitairNominalCoreW, bitairPairBeyondSpec } from 'src/app/bitair/bitair.models';

const DISPLAY_TIMEOUT_STEPS = [0, 1, 2, 5, 15, 30, 60, 60 * 2, 60 * 4, 60* 8, -1];
const STATS_FREQUENCY_STEPS = [0, 1, 2, 5, 10, 30, 60, 60 * 2, 60 * 6, 60 * 14, 60 * 28, 60 * 60];

// Bitair boards have no display connected.
export function boardHasDisplay(boardVersion?: string): boolean {
  return boardVersion !== 'bitair';
}

@Component({
    selector: 'app-edit',
    templateUrl: './edit.component.html',
    standalone: true,
    imports: [
        CommonModule,
        ReactiveFormsModule,
        CheckboxComponent,
        DropdownComponent,
        SliderComponent,
        TooltipDirective,
        RouterModule,
        DateAgoPipe,
    ]
})

export class EditComponent implements OnInit, OnDestroy, OnChanges {
  private formSubject = new BehaviorSubject<FormGroup | null>(null);
  public form$: Observable<FormGroup | null> = this.formSubject.asObservable();

  public form!: FormGroup;

  public savedChanges: boolean = false;
  public settingsUnlocked: boolean = false;

  @Input() uri = '';

  // Store frequency and voltage options from API
  public defaultFrequency: number = 0;
  public frequencyOptions: number[] = [];
  public defaultVoltage: number = 0;
  public voltageOptions: number[] = [];
  public selectFrequencyOptions: SelectOption[] = [];
  public selectVoltageOptions: SelectOption[] = [];

  private destroy$ = new Subject<void>();

  public displays = ["NONE", "SSD1306 (128x32)", "SSD1309 (128x64)", "SH1107 (64x128)", "SH1107 (128x128)"];
  public rotations = [0, 90, 180, 270];
  // Bitair boards have no display connected: the Display section is hidden.
  public hasDisplay = true;
  // Bitair: the upstream fan controls do nothing (the purifier fan has its own
  // modes on the Air page). Only the Temp target setpoint is shown.
  public isBitair = false;
  // Bitair: a frequency/voltage pair beyond the chip spec asks first, like
  // the Max preset (the firmware refuses it without ocBeyondSpecAck).
  public pendingBeyondSpec = false;
  public readonly specChipW = BITAIR_SPEC_CHIP_W;
  private savedFrequency = 0;
  private savedVoltage = 0;
  public displayTimeoutControl: FormControl;
  public statsFrequencyControl: FormControl;
  public statsLimit: number = 720;

  constructor(
    private fb: FormBuilder,
    private systemService: SystemApiService,
    private liveDataService: LiveDataService,
    private toastr: ToastrService,
    private loadingService: LoadingService,
    private route: ActivatedRoute,
  ) {
    // Check URL parameter for settings unlock
    this.route.queryParams.subscribe(params => {
      const urlOcParam = params['oc'] !== undefined;
      if (urlOcParam) {
        // If ?oc is in URL, enable overclock and save to NVS
        this.settingsUnlocked = true;
        this.saveOverclockSetting(1);
        console.log(
          '🎉 The ancient seals have been broken!\n' +
          '⚡ Unlimited power flows through your miner...\n' +
          '🔧 You can now set custom frequency and voltage values.\n' +
          '⚠️ Remember: with great power comes great responsibility!'
        );
      } else {
        // If ?oc is not in URL, check NVS setting (will be loaded in ngOnInit)
        console.log('🔒 Here be dragons! Advanced settings are locked for your protection. \n' +
          'Only the bravest miners dare to venture forth... \n' +
          'If you wish to unlock dangerous overclocking powers, add: %c?oc',
          'color: #ff4400; text-decoration: underline; cursor: pointer; font-weight: bold;',
          'to the current URL'
        );
      }
    });

    this.displayTimeoutControl = new FormControl();
    this.displayTimeoutControl.valueChanges.pipe(pairwise()).subscribe(([prev, next]) => {
      if (prev === next) {
        return;
      }

      this.form.patchValue({ displayTimeout: DISPLAY_TIMEOUT_STEPS[next] });
      this.form.controls['displayTimeout'].markAsDirty();
    });

    this.statsFrequencyControl = new FormControl();
    this.statsFrequencyControl.valueChanges.pipe(pairwise()).subscribe(([prev, next]) => {
      if (prev === next) {
        return;
      }

      this.form.patchValue({ statsFrequency: STATS_FREQUENCY_STEPS[next] });
      this.form.controls['statsFrequency'].markAsDirty();
    });
  }

  private saveOverclockSetting(enabled: number) {
    const deviceUri = this.uri || '';
    this.systemService.updateSystem(deviceUri, { overclockEnabled: enabled })
      .subscribe({
        next: () => {
          console.log(`Overclock setting saved: ${enabled === 1 ? 'enabled' : 'disabled'}`);
        },
        error: (err) => {
          console.error(`Failed to save overclock setting: ${getHttpErrorMessage(err, this.uri)}`);
        }
      });
  }

  ngOnInit(): void {
    this.loadDeviceSettings();
  }

  ngOnChanges(changes: SimpleChanges): void {
    // When URI changes, reload the device settings
    if (changes['uri'] && changes['uri'].currentValue && !changes['uri'].firstChange) {
      this.loadDeviceSettings();
    }
  }

  private loadDeviceSettings(): void {
    const deviceUri = this.uri || '';

    const info$ = deviceUri
      ? this.systemService.getInfo(deviceUri)
      : this.liveDataService.info$.pipe(first());

    // Fetch both system info and ASIC settings in parallel
    forkJoin({
      info: info$,
      asic: this.systemService.getAsicSettings(deviceUri)
    })
    .pipe(
      this.loadingService.lockUIUntilComplete(),
      takeUntil(this.destroy$)
    )
    .subscribe(({ info, asic }) => {
      // Store the frequency and voltage options from the API
      this.defaultFrequency = asic.defaultFrequency;
      this.frequencyOptions = asic.frequencyOptions;
      this.defaultVoltage = asic.defaultVoltage;
      this.voltageOptions = asic.voltageOptions;
      this.statsLimit = info.statsLimit || 720;
      this.hasDisplay = boardHasDisplay((info as { boardVersion?: string }).boardVersion);
      this.isBitair = (info as { boardVersion?: string }).boardVersion === 'bitair';
      this.savedFrequency = Number(info.frequency);
      this.savedVoltage = Number(info.coreVoltage);
      this.pendingBeyondSpec = false;

      // Check if overclock is enabled in NVS
      if (info.overclockEnabled) {
        this.settingsUnlocked = true;
        console.log(
          '🎉 Overclock mode is enabled from NVS settings!\n' +
          '⚡ Custom frequency and voltage values are available.'
        );
      }

        this.form = this.fb.group({
          display: [info.display, [Validators.required]],
          rotation: [info.rotation, [Validators.required]],
          invertscreen: [info.invertscreen == 1],
          displayTimeout: [info.displayTimeout, [
            Validators.required,
            Validators.min(-1),
            Validators.max(this.displayTimeoutMaxValue)
          ]],
          coreVoltage: [info.coreVoltage, [Validators.required]],
          frequency: [info.frequency, [Validators.required]],
          autofanspeed: [info.autofanspeed == 1, [Validators.required]],
          minFanSpeed: [info.minFanSpeed, [Validators.required]],
          manualFanSpeed: [info.manualFanSpeed, [Validators.required]],
          temptarget: [info.temptarget, [Validators.required]],
          overheat_mode: [info.overheat_mode, [Validators.required]],
          statsFrequency: [info.statsFrequency, [
            Validators.required,
            Validators.min(0),
            Validators.max(this.statsFrequencyMaxValue)
          ]]
        });

        this.formSubject.next(this.form);

        this.updateSelectOptions();

        this.form.controls['frequency'].valueChanges.pipe(
          takeUntil(this.destroy$)
        ).subscribe(() => this.updateSelectOptions());

        this.form.controls['coreVoltage'].valueChanges.pipe(
          takeUntil(this.destroy$)
        ).subscribe(() => this.updateSelectOptions());

      this.form.controls['autofanspeed'].valueChanges.pipe(
        startWith(this.form.controls['autofanspeed'].value),
        takeUntil(this.destroy$)
      ).subscribe(autofanspeed => {
        if (this.isBitair) {
          // The setpoint stays editable whatever the upstream flag says (the
          // upstream overheat handler clears it).
          this.form.controls['temptarget'].enable({ emitEvent: false });
          return;
        }
        if (autofanspeed) {
          this.form.controls['manualFanSpeed'].disable();
          this.form.controls['temptarget'].enable();
        } else {
          this.form.controls['manualFanSpeed'].enable();
          this.form.controls['temptarget'].disable();
        }
      });

      // Add custom value to predefined steps
      if (DISPLAY_TIMEOUT_STEPS.filter(x => x === info.displayTimeout).length === 0) {
        DISPLAY_TIMEOUT_STEPS.push(info.displayTimeout);
        DISPLAY_TIMEOUT_STEPS.sort((a, b) => a - b);
        DISPLAY_TIMEOUT_STEPS.push(DISPLAY_TIMEOUT_STEPS.shift() as number);
      }

      this.displayTimeoutControl.setValue(
        DISPLAY_TIMEOUT_STEPS.findIndex(x => x === info.displayTimeout)
      );

      // Add custom value to predefined steps
      if (STATS_FREQUENCY_STEPS.filter(x => x === info.statsFrequency).length === 0) {
        STATS_FREQUENCY_STEPS.push(info.statsFrequency);
        STATS_FREQUENCY_STEPS.sort((a, b) => a - b);
      }

      this.statsFrequencyControl.setValue(
        STATS_FREQUENCY_STEPS.findIndex(x => x === info.statsFrequency)
      );
    });
  }

  ngOnDestroy(): void {
    this.destroy$.next();
    this.destroy$.complete();
  }

  // The selected pair is beyond spec (Bitair only).
  get beyondSpec(): boolean {
    if (!this.isBitair || !this.form) return false;
    return bitairPairBeyondSpec(this.form.controls['frequency'].value, this.form.controls['coreVoltage'].value);
  }

  get selectedCoreW(): number {
    return bitairNominalCoreW(this.form?.controls['frequency'].value, this.form?.controls['coreVoltage'].value);
  }

  // Bitair: the pair is only sent when the user changed it here. The unit may
  // have lowered its own setting since the page opened (overheat recovery),
  // and resending the pair read at load would undo that or be refused.
  get sendsPair(): boolean {
    if (!this.isBitair || !this.form) return true;
    return this.form.controls['frequency'].dirty || this.form.controls['coreVoltage'].dirty;
  }

  // Saving moves to a different pair that is beyond spec: needs the confirmation.
  get needsBeyondSpecAck(): boolean {
    if (!this.beyondSpec || !this.sendsPair) return false;
    const f = Number(this.form.controls['frequency'].value);
    const v = Number(this.form.controls['coreVoltage'].value);
    return Math.abs(f - this.savedFrequency) >= 0.5 || v !== this.savedVoltage;
  }

  // The firmware now holds this pair (a preset tile on Settings saved it):
  // the beyond-spec check compares against it, like the firmware does.
  public markSaved(frequency: number, coreVoltage: number): void {
    this.savedFrequency = Number(frequency);
    this.savedVoltage = Number(coreVoltage);
    this.pendingBeyondSpec = false;
  }

  // Link to the Air page of the unit this form edits (Swarm opens it for another unit).
  get remoteAirUrl(): string {
    return this.uri ? `${this.uri.replace(/\/+$/, '')}/#/air` : '';
  }

  public confirmBeyondSpec() {
    this.pendingBeyondSpec = false;
    this.updateSystem(true);
  }

  public updateSystem(beyondSpecAck = false) {
    const form = this.form.getRawValue();

    if (form.stratumPassword === '*****') {
      delete form.stratumPassword;
    }

    if (!this.sendsPair) {
      delete form.frequency;
      delete form.coreVoltage;
    }

    if (this.needsBeyondSpecAck) {
      if (!beyondSpecAck) {
        this.pendingBeyondSpec = true;
        return;
      }
      form.ocBeyondSpecAck = 1;
    }
    this.pendingBeyondSpec = false;

    const deviceUri = this.uri || '';
    const restartAlreadyPending = this.savedChanges;
    const restartRequired = this.isRestartRequired;

    this.systemService.updateSystem(deviceUri, form)
      .pipe(this.loadingService.lockUIUntilComplete())
      .subscribe({
        next: () => {
          const successMessage = this.uri ? `Saved settings for ${this.uri}` : 'Saved settings';
          if (restartRequired) {
            this.toastr.warning('You must restart this device after saving for changes to take effect.');
          }
          this.toastr.success(successMessage);
          this.form.markAsPristine();
          if (form.frequency !== undefined) {
            this.savedFrequency = Number(form.frequency);
            this.savedVoltage = Number(form.coreVoltage);
          }
          this.savedChanges = restartAlreadyPending || restartRequired;
        },
        error: (err: HttpErrorResponse) => {
          const errorMessage = `Could not save settings. ${getHttpErrorMessage(err, this.uri)}`;
          this.toastr.error(errorMessage);
          this.savedChanges = restartAlreadyPending;
        }
      });
  }

  disableOverheatMode() {
    this.form.patchValue({ overheat_mode: 0 });
    this.updateSystem();
  }

  toggleOverclockMode(enable: boolean) {
    this.settingsUnlocked = enable;
    this.saveOverclockSetting(enable ? 1 : 0);

    if (enable) {
      console.log(
        '🎉 Overclock mode enabled!\n' +
        '⚡ Custom frequency and voltage values are now available.'
      );
    } else {
      console.log('🔒 Overclock mode disabled. Using safe preset values only.');
    }
  }

  public restart() {
    this.systemService.restart(this.uri)
      .pipe(this.loadingService.lockUIUntilComplete())
      .subscribe({
        next: () => {
          const successMessage = this.uri ? `Device at ${this.uri} restarted` : 'Device restarted';
          this.toastr.success(successMessage);
          this.savedChanges = false;
        },
        error: (err: HttpErrorResponse) => {
          const errorMessage = `Failed to restart device. ${getHttpErrorMessage(err, this.uri)}`;
          this.toastr.error(errorMessage);
        }
      });
  }

  private updateSelectOptions() {
    this.selectFrequencyOptions = this.buildSelectOptions('frequency', this.frequencyOptions, this.defaultFrequency);
    this.selectVoltageOptions = this.buildSelectOptions('coreVoltage', this.voltageOptions, this.defaultVoltage);
  }

  get displayOptions(): SelectOption[] {
    return this.displays.map(display => ({ name: display, value: display }));
  }

  get isDisplayConfigurable(): boolean {
    return this.displays.includes(this.form?.controls['display'].value);
  }

  get rotationOptions(): SelectOption[] {
    return this.rotations.map(rotation => ({ name: `${rotation}°`, value: rotation }));
  }

  get displayTimeoutMaxSteps(): number {
    return DISPLAY_TIMEOUT_STEPS.length - 1;
  }

  get displayTimeoutMaxValue(): number {
    return DISPLAY_TIMEOUT_STEPS[this.displayTimeoutMaxSteps - 1];
  }

  get statsFrequencyMaxSteps(): number {
    return STATS_FREQUENCY_STEPS.length - 1;
  }

  get statsFrequencyMaxValue(): number {
    return STATS_FREQUENCY_STEPS[this.statsFrequencyMaxSteps];
  }

  buildSelectOptions(formField: string, apiOptions: number[], defaultValue: number): SelectOption[] {
    if (!apiOptions.length) {
      return [];
    }

    // Convert options from API to select format
    const options = apiOptions.map(option => {
      return {
        name: defaultValue === option ? `${option} (Default)` : `${option}`,
        value: option
      };
    });

    // Get current field value from form
    const currentValue = this.form?.get(formField)?.value;

    // If current field value exists and isn't in the options
    if (currentValue && !options.some(opt => opt.value === currentValue)) {
      options.push({
        name: `${currentValue} (Custom)`,
        value: currentValue
      });
      // Sort options by value
      options.sort((a, b) => a.value - b.value);
    }

    return options;
  }

  get noRestartFields(): string[] {
    return [
      'displayTimeout',
      'coreVoltage',
      'frequency',
      'autofanspeed',
      'minFanSpeed',
      'manualFanSpeed',
      'temptarget',
      'overheat_mode',
      'statsFrequency'
    ];
  }

  get isRestartRequired(): boolean {
    return !! Object.entries(this.form.controls)
      .filter(([field, control]) => control.dirty && !this.noRestartFields.includes(field)).length
  }
}
