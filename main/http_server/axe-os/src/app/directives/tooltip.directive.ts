import { 
  Directive, 
  ElementRef, 
  Input, 
  HostListener, 
  OnChanges,
  OnDestroy, 
  SimpleChanges,
  Component, 
  ComponentRef, 
  ViewContainerRef, 
  EmbeddedViewRef 
} from '@angular/core';

@Component({
  selector: 'app-tooltip-content',
  standalone: true,
  template: `{{ text }}`,
  host: {
    'class': 'fixed z-[99999] bg-[#2b2b2b] text-[#ffffff] app-tooltip-text px-2.5 py-1.5 rounded shadow-xl pointer-events-none border border-neutral-700 max-w-[250px] whitespace-normal text-center'
  }
})
export class TooltipContentComponent {
  @Input() text = '';
}

@Directive({
  selector: '[appTooltip]',
  standalone: true
})
export class TooltipDirective implements OnChanges, OnDestroy {
  @Input('appTooltip') tooltipText = '';
  @Input() tooltipPosition: 'top' | 'bottom' | 'left' | 'right' = 'top';
  // Info icons: a click or tap toggles the tooltip instead of closing it, so
  // it stays readable on touch screens (a tap fires mouseenter, then click).
  @Input() tooltipToggle = false;

  private shownAt = 0;

  private componentRef: ComponentRef<TooltipContentComponent> | null = null;

  ngOnChanges(changes: SimpleChanges) {
    if (changes['tooltipText'] && this.componentRef) {
      this.componentRef.instance.text = this.tooltipText;
      this.componentRef.changeDetectorRef.detectChanges();
      this.positionTooltip();
    }
  }

  constructor(
    private el: ElementRef, 
    private viewContainerRef: ViewContainerRef
  ) {}

  @HostListener('mouseenter')
  @HostListener('focusin')
  onMouseEnter() {
    if (!this.tooltipText) return;
    this.showTooltip();
  }

  @HostListener('mouseleave')
  @HostListener('focusout')
  onMouseLeave() {
    this.hideTooltip();
  }

  @HostListener('click')
  onClick() {
    if (!this.tooltipToggle) {
      this.hideTooltip();
      return;
    }
    if (!this.componentRef) {
      if (this.tooltipText) this.showTooltip();
    } else if (Date.now() - this.shownAt > 400) {
      // Opened earlier: a second click closes it. A tap opens it through
      // the emulated mouseenter right before this click, so keep that one.
      this.hideTooltip();
    }
  }

  @HostListener('document:click', ['$event'])
  onDocumentClick(event: Event) {
    if (this.tooltipToggle && this.componentRef && !this.el.nativeElement.contains(event.target as Node)) {
      this.hideTooltip();
    }
  }

  @HostListener('window:scroll')
  onScroll() {
    if (this.tooltipToggle) this.hideTooltip();
  }

  ngOnDestroy() {
    this.hideTooltip();
  }

  private showTooltip() {
    this.hideTooltip();

    this.componentRef = this.viewContainerRef.createComponent(TooltipContentComponent);
    this.componentRef.instance.text = this.tooltipText;
    
    // Run change detection so template is rendered and DOM node has size
    this.componentRef.changeDetectorRef.detectChanges();

    const domElem = (this.componentRef.hostView as EmbeddedViewRef<any>).rootNodes[0] as HTMLElement;
    document.body.appendChild(domElem);
    this.shownAt = Date.now();

    this.positionTooltip();
  }

  private hideTooltip() {
    if (this.componentRef) {
      this.componentRef.destroy();
      this.componentRef = null;
    }
  }

  private positionTooltip() {
    if (!this.componentRef) return;

    const domElem = (this.componentRef.hostView as EmbeddedViewRef<any>).rootNodes[0] as HTMLElement;
    const hostRect = this.el.nativeElement.getBoundingClientRect();
    const tooltipRect = domElem.getBoundingClientRect();

    let top = 0;
    let left = 0;
    const spacing = 6;

    switch (this.tooltipPosition) {
      case 'top':
        top = hostRect.top - tooltipRect.height - spacing;
        left = hostRect.left + (hostRect.width - tooltipRect.width) / 2;
        break;
      case 'bottom':
        top = hostRect.bottom + spacing;
        left = hostRect.left + (hostRect.width - tooltipRect.width) / 2;
        break;
      case 'left':
        top = hostRect.top + (hostRect.height - tooltipRect.height) / 2;
        left = hostRect.left - tooltipRect.width - spacing;
        break;
      case 'right':
        top = hostRect.top + (hostRect.height - tooltipRect.height) / 2;
        left = hostRect.right + spacing;
        break;
    }

    // Viewport bounds checking
    left = Math.max(spacing, Math.min(left, window.innerWidth - tooltipRect.width - spacing));
    top = Math.max(spacing, Math.min(top, window.innerHeight - tooltipRect.height - spacing));

    domElem.style.top = `${top}px`;
    domElem.style.left = `${left}px`;
  }
}
