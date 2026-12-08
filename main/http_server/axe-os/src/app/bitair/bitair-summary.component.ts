import { Component, Input } from '@angular/core';
import { CommonModule } from '@angular/common';
import { RouterModule } from '@angular/router';
import { PurifierControlComponent } from './purifier-control.component';
import { QualityPillComponent } from './quality-pill.component';
import { BitairInfo, airQuality, chipLocked, formatRoomTemp, frequencyLimitLabel, limiterAlert, purifierOffDetail, purifierOffLabel } from './bitair.models';

// Compact Air strip above the dashboard grid (Bitair only). Full controls
// live on the Air page.
@Component({
  selector: 'app-bitair-summary',
  standalone: true,
  imports: [CommonModule, RouterModule, PurifierControlComponent, QualityPillComponent],
  template: `
    @if (locked) {
      <div class="card mb-3 power-alert" data-testid="summary-chip-locked">
        <i class="pi pi-lock text-red-500 mr-2"></i>
        <span class="font-medium">Chip locked.</span>
        {{ info.chipLockMessage || 'Mining and the Heatbit app link are off on this unit.' }}
        <a routerLink="/air" class="text-primary ml-1">Details</a>
      </div>
    }
    @if (alert) {
      <div class="card mb-3 power-alert" data-testid="summary-power-alert">
        <i class="pi pi-exclamation-triangle text-red-500 mr-2"></i>
        <span class="font-medium">Input power trip.</span>
        {{ info.powerLimiterPaused === 1 ? 'Mining is paused' : 'Capped at 525 MHz / 1175 mV' }}, the fan keeps running.
        <a routerLink="/settings" class="text-primary ml-1">Details</a>
      </div>
    }
    <div class="card mb-3 bitair-summary" data-testid="purifier-card">
      <div class="flex flex-col lg:flex-row lg:items-center gap-3 lg:gap-6">
        <div class="flex items-center gap-3 shrink-0">
          <span class="text-lg font-medium">Air</span>
          <app-quality-pill [quality]="quality" />
        </div>
        @if (offLabel) {
          <div class="flex items-center gap-2 text-sm text-yellow-500 shrink-0" data-testid="summary-purifier-off">
            <i class="pi pi-pause-circle"></i>
            <span>{{ offLabel }}</span>
            <span class="text-secondary">· {{ offDetail }}</span>
          </div>
        }
        @if (limitLabel) {
          <a routerLink="/settings" class="flex items-center gap-2 text-sm text-yellow-500 shrink-0 no-underline" data-testid="summary-freq-limit">
            <i class="pi pi-arrow-down"></i><span>{{ limitLabel }}</span>
          </a>
        }
        <!-- One line at every width: no wrapping, text that scales with a phone's width (see .air-stats), and
             fixed-width digits so changing values don't shift the row. -->
        <div class="flex flex-nowrap items-baseline justify-between lg:justify-start gap-x-2 sm:gap-x-3 lg:gap-x-5 air-stats sm:text-sm whitespace-nowrap tabular-nums min-w-0 shrink-0" data-testid="summary-air-stats">
          <span title="Estimated CO₂ (eCO₂), not a true CO₂ sensor"><span class="text-secondary">eCO₂</span> {{ (info.airCO2 ?? -1) >= 0 ? info.airCO2 + ' ppm' : '--' }}</span>
          <span><span class="text-secondary">TVOC</span> {{ (info.airTVOC ?? -1) >= 0 ? (info.airTVOC | number:'1.2-2') + ' mg/m³' : '--' }}</span>
          <span data-testid="summary-room" title="Sensor inside the unit: it reads warmer and drier than the room"><span class="text-secondary">Sensor</span> {{ roomTemp }}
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
  styles: [`.power-alert { border: 1px solid color-mix(in srgb, #ef4444 50%, transparent); }`,
    // Below the sm breakpoint the row spans the card (viewport minus about 72 px of padding) and the widest
    // values ("eCO2 1999 ppm", "TVOC 9.99 mg/m³", "Sensor 104.5 °F · 100 %") take about 25.2 em plus two gaps.
    `.air-stats { display: flex; flex-wrap: nowrap; white-space: nowrap; font-variant-numeric: tabular-nums;
      font-size: clamp(8px, calc((100vw - 88px) / 25.5), 0.875rem); }`,
    `@media (min-width: 640px) { .air-stats { font-size: 0.875rem; } }`],
})
export class BitairSummaryComponent {
  @Input() info!: BitairInfo;

  get locked(): boolean {
    return chipLocked(this.info);
  }

  get alert(): boolean {
    return limiterAlert(this.info);
  }

  get roomTemp(): string {
    return formatRoomTemp(this.info);
  }

  get limitLabel(): string {
    return frequencyLimitLabel(this.info);
  }

  get offLabel(): string {
    return purifierOffLabel(this.info);
  }

  get offDetail(): string {
    return purifierOffDetail(this.info);
  }

  get quality() {
    return this.info.airQuality ?? airQuality(this.info.airTVOC, this.info.airCO2);
  }
}
