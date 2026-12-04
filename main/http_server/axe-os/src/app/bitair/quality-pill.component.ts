import { Component, Input } from '@angular/core';
import { AirQuality, QUALITY_LABEL } from './bitair.models';
import { QUALITY_COLOR } from './rating-bar.component';

@Component({
  selector: 'app-quality-pill',
  standalone: true,
  template: `
    <span class="pill" data-testid="quality-pill" [style.color]="color"
          [style.background]="'color-mix(in srgb, ' + color + ' 16%, transparent)'"
          [style.border-color]="'color-mix(in srgb, ' + color + ' 45%, transparent)'">
      <span class="dot" [style.background]="color"></span>{{ label || QUALITY_LABEL[quality] }}
    </span>
  `,
  styles: [`
    .pill {
      display: inline-flex; align-items: center; gap: .4rem;
      padding: .1rem .6rem; border: 1px solid; border-radius: 999px;
      font-size: .8rem; font-weight: 500; white-space: nowrap;
    }
    .dot { width: .5rem; height: .5rem; border-radius: 999px; }
  `]
})
export class QualityPillComponent {
  @Input() quality: AirQuality = 'unknown';
  @Input() label = '';
  public readonly QUALITY_LABEL = QUALITY_LABEL;

  get color(): string {
    return QUALITY_COLOR[this.quality];
  }
}
