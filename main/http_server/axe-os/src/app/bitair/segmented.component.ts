import { Component, EventEmitter, Input, Output } from '@angular/core';

export interface SegmentOption {
  value: string;
  label: string;
  hint?: string;
  testId?: string;
}

// Segmented control built from the AxeOS button colors (primary when active).
@Component({
  selector: 'app-segmented',
  standalone: true,
  template: `
    <div class="segmented inline-flex flex-wrap w-full" role="tablist" [attr.aria-label]="ariaLabel"
         [class.segmented-six]="options.length === 6">
      @for (o of options; track o.value) {
        <button type="button" role="tab"
          class="segment flex-1 whitespace-nowrap px-3 py-1.5 text-sm font-medium transition-colors"
          [class.segment-active]="o.value === value"
          [attr.aria-selected]="o.value === value"
          [attr.title]="o.hint ?? null"
          [attr.data-testid]="o.testId ?? null"
          [disabled]="disabled"
          (click)="select(o.value)">{{ o.label }}</button>
      }
    </div>
  `,
  styles: [`
    :host { display: block; }
    .segmented {
      border: 1px solid var(--color-border-content);
      border-radius: var(--border-radius, 2px);
      overflow: hidden;
    }
    .segment {
      color: var(--color-text-main);
      background: transparent;
      cursor: pointer;
      border-right: 1px solid var(--color-border-content);
      min-width: 4.5rem;
    }
    .segment:last-child { border-right: 0; }
    .segment:hover:not(:disabled):not(.segment-active) { background: var(--color-bg-hover); }
    .segment:disabled { opacity: .5; cursor: not-allowed; }
    .segment-active {
      background: var(--color-primary);
      color: var(--color-primary-text, #fff);
    }
    /* Six options on a phone: a 3 x 2 grid instead of 5 + 1. */
    @media (max-width: 639px) {
      .segmented-six { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); }
      .segmented-six .segment { min-width: 0; border-bottom: 1px solid var(--color-border-content); }
      .segmented-six .segment:nth-child(3n) { border-right: 0; }
      .segmented-six .segment:nth-child(n + 4) { border-bottom: 0; }
    }
  `]
})
export class SegmentedComponent {
  @Input() options: SegmentOption[] = [];
  @Input() value?: string;
  @Input() disabled = false;
  @Input() ariaLabel = '';
  @Output() valueChange = new EventEmitter<string>();

  select(v: string): void {
    if (v !== this.value) {
      this.valueChange.emit(v);
    }
  }
}
