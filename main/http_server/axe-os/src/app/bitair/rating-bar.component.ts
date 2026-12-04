import { Component, Input } from '@angular/core';
import { AirQuality, RatingScale } from './bitair.models';

export const QUALITY_COLOR: Record<AirQuality, string> = {
  good: '#22c55e',
  moderate: '#eab308',
  fair: '#f97316',
  poor: '#ef4444',
  unknown: '#71717a',
};

// Colored scale (good / moderate / fair / poor) with a marker at the value.
@Component({
  selector: 'app-rating-bar',
  standalone: true,
  template: `
    <div class="relative w-full pt-1">
      <div class="flex w-full h-[6px] rounded-sm overflow-hidden gap-[2px]">
        @for (s of segments; track $index) {
          <div class="h-full" [style.width.%]="s.width" [style.background]="s.color"
               [style.opacity]="value === undefined || value < 0 ? 0.35 : 0.85"></div>
        }
      </div>
      @if (value !== undefined && value >= 0) {
        <div class="rating-marker" [style.left.%]="markerPercent"></div>
      }
    </div>
  `,
  styles: [`
    .rating-marker {
      position: absolute;
      top: -2px;
      width: 3px;
      height: 14px;
      margin-left: -1.5px;
      border-radius: 2px;
      background: var(--color-text-main);
      box-shadow: 0 0 0 1px var(--color-bg-card);
    }
  `]
})
export class RatingBarComponent {
  @Input() scale!: RatingScale;
  @Input() value?: number;

  get segments(): { width: number; color: string }[] {
    let prev = 0;
    return this.scale.segments.map(s => {
      const w = ((s.upTo - prev) / this.scale.max) * 100;
      prev = s.upTo;
      return { width: w, color: QUALITY_COLOR[s.quality] };
    });
  }

  get markerPercent(): number {
    const v = this.value ?? 0;
    return Math.max(0, Math.min(100, (v / this.scale.max) * 100));
  }
}
