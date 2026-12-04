import { Component } from '@angular/core';
import { ComponentFixture, TestBed } from '@angular/core/testing';
import { TooltipDirective } from './tooltip.directive';

@Component({
  template: `<span [appTooltip]="tooltipText" tooltipPosition="bottom">Test Work</span>`,
  imports: [TooltipDirective]
})
class TestHostComponent {
  tooltipText = '100 total hashes';
}

@Component({
  template: `<span appTooltip="Info text" [tooltipToggle]="true">i</span><button id="other">x</button>`,
  imports: [TooltipDirective]
})
class ToggleHostComponent {}

describe('TooltipDirective', () => {
  let fixture: ComponentFixture<TestHostComponent>;
  let hostComponent: TestHostComponent;
  let element: HTMLElement;

  beforeEach(async () => {
    await TestBed.configureTestingModule({
      imports: [TestHostComponent, TooltipDirective]
    }).compileComponents();

    fixture = TestBed.createComponent(TestHostComponent);
    hostComponent = fixture.componentInstance;
    fixture.detectChanges();
    element = fixture.nativeElement.querySelector('span');
  });

  afterEach(() => {
    const activeTooltips = document.querySelectorAll('.app-tooltip-text');
    activeTooltips.forEach(el => el.remove());
  });

  it('should update tooltip content when appTooltip binding changes while active', () => {
    // Trigger hover to display tooltip
    element.dispatchEvent(new MouseEvent('mouseenter'));
    fixture.detectChanges();

    let tooltipEl = document.querySelector('.app-tooltip-text') as HTMLElement;
    expect(tooltipEl).toBeTruthy();
    expect(tooltipEl.textContent).toBe('100 total hashes');

    // Update bound tooltip text as new data comes in
    hostComponent.tooltipText = '500 total hashes';
    fixture.detectChanges();

    tooltipEl = document.querySelector('.app-tooltip-text') as HTMLElement;
    expect(tooltipEl).toBeTruthy();
    expect(tooltipEl.textContent).toBe('500 total hashes');
  });

  it('closes on click by default', () => {
    element.dispatchEvent(new MouseEvent('mouseenter'));
    expect(document.querySelector('.app-tooltip-text')).toBeTruthy();
    element.dispatchEvent(new MouseEvent('click'));
    expect(document.querySelector('.app-tooltip-text')).toBeNull();
  });
});

describe('TooltipDirective with tooltipToggle', () => {
  afterEach(() => document.querySelectorAll('.app-tooltip-text').forEach(el => el.remove()));

  it('stays open after a tap and closes on a second click or a click elsewhere', () => {
    TestBed.configureTestingModule({ imports: [ToggleHostComponent] });
    const fixture = TestBed.createComponent(ToggleHostComponent);
    fixture.detectChanges();
    const icon = fixture.nativeElement.querySelector('span') as HTMLElement;
    // A tap: emulated mouseenter, then click right away
    icon.dispatchEvent(new MouseEvent('mouseenter'));
    icon.dispatchEvent(new MouseEvent('click', { bubbles: true }));
    expect(document.querySelector('.app-tooltip-text')?.textContent).toBe('Info text');
    // Click elsewhere closes it
    (fixture.nativeElement.querySelector('#other') as HTMLElement).dispatchEvent(new MouseEvent('click', { bubbles: true }));
    expect(document.querySelector('.app-tooltip-text')).toBeNull();
    // A plain click opens it again
    icon.dispatchEvent(new MouseEvent('click', { bubbles: true }));
    expect(document.querySelector('.app-tooltip-text')).toBeTruthy();
    fixture.destroy();
  });
});
