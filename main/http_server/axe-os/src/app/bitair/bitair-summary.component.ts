import { Component, Input } from '@angular/core';
import { CommonModule } from '@angular/common';
import { RouterModule } from '@angular/router';
import { PurifierControlComponent } from './purifier-control.component';
import { QualityPillComponent } from './quality-pill.component';
import { BitairInfo, airQuality } from './bitair.models';

// Compact Air strip above the dashboard grid (Bitair only). Full controls
// live on the Air page.
@Component({
  selector: 'app-bitair-summary',
  standalone: true,
  imports: [CommonModule, RouterModule, PurifierControlComponent, QualityPillComponent],
  template: `
    <div class="card mb-3 bitair-summary" data-testid="purifier-card">
      <div class="flex flex-col lg:flex-row lg:items-center gap-3 lg:gap-6">
        <div class="flex items-center gap-3 shrink-0">
          <span class="text-lg font-medium">Air</span>
          <app-quality-pill [quality]="quality" />
        </div>
        <div class="flex flex-wrap gap-x-5 gap-y-1 text-sm shrink-0">
          <span><span class="text-secondary">CO₂</span> {{ (info.airCO2 ?? -1) >= 0 ? info.airCO2 + ' ppm' : '--' }}</span>
          <span><span class="text-secondary">TVOC</span> {{ (info.airTVOC ?? -1) >= 0 ? (info.airTVOC | number:'1.2-2') + ' mg/m³' : '--' }}</span>
          <span><span class="text-secondary">Room</span> {{ (info.roomTemp ?? -1) > -1 ? (info.roomTemp | number:'1.1-1') + ' °C' : '--' }}
            · {{ (info.roomHumidity ?? -1) >= 0 ? (info.roomHumidity | number:'1.0-0') + ' %' : '--' }}</span>
        </div>
        <div class="flex-1 min-w-0 lg:max-w-md lg:ml-auto">
          <app-purifier-control [info]="info" [compact]="true" />
        </div>
        <a routerLink="/air" class="btn btn-secondary text-sm shrink-0" data-testid="air-page-link">
          Air page <i class="pi pi-chevron-right text-xs ml-2"></i>
        </a>
      </div>
    </div>
  `,
})
export class BitairSummaryComponent {
  @Input() info!: BitairInfo;

  get quality() {
    return this.info.airQuality ?? airQuality(this.info.airTVOC, this.info.airCO2);
  }
}
