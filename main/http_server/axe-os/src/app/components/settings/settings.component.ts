import { Component, ViewChild, AfterViewInit } from '@angular/core';
import { CommonModule } from '@angular/common';
import { FormGroup } from '@angular/forms';
import { Observable } from 'rxjs';
import { EditComponent } from '../edit/edit.component';
import { LiveDataService } from '../../services/live-data.service';
import { BitairInfo, BitairPreset } from '../../bitair/bitair.models';
import { OcPresetsComponent } from '../../bitair/oc-presets.component';
import { HeatbitSettingsComponent } from '../../bitair/heatbit-settings.component';
import { PowerLimitsComponent } from '../../bitair/power-limits.component';
import { ReturnToStockComponent } from '../../bitair/return-to-stock.component';

@Component({
    selector: 'app-settings',
    templateUrl: './settings.component.html',
    standalone: true,
    imports: [CommonModule, EditComponent, OcPresetsComponent, HeatbitSettingsComponent, PowerLimitsComponent, ReturnToStockComponent]
})
export class SettingsComponent implements AfterViewInit {
  form$!: Observable<FormGroup | null>;

  @ViewChild(EditComponent) editComponent!: EditComponent;

  // Bitair boards: presets above and the Heatbit app link section below the form.
  info$: Observable<BitairInfo>;

  constructor(liveData: LiveDataService) {
    this.info$ = liveData.info$ as Observable<BitairInfo>;
  }

  ngAfterViewInit() {
    this.form$ = this.editComponent.form$;
  }

  onPresetApplied(p: BitairPreset) {
    // Keep the manual form in sync so a later Save does not undo the preset.
    this.editComponent.form?.patchValue({ frequency: p.frequency, coreVoltage: p.coreVoltage });
    // The firmware holds the preset's pair now. Other unsaved edits stay dirty.
    this.editComponent.form?.controls['frequency'].markAsPristine();
    this.editComponent.form?.controls['coreVoltage'].markAsPristine();
    this.editComponent.pendingBeyondSpec = false;
  }
}
