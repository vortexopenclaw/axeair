import { Component, Input, OnInit } from '@angular/core';
import { CommonModule } from '@angular/common';
import { HttpErrorResponse } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
import { BitairApiService, BitairOtaStatus } from './bitair-api.service';
import { BitairInfo } from './bitair.models';

// Settings > danger zone: boot the Heatbit stock firmware again
// (docs/updates.md). Prefers the stock copy in an OTA slot (the newer one),
// else factory (otadata erased so the bootloader falls back to factory).
@Component({
  selector: 'app-return-to-stock',
  standalone: true,
  imports: [CommonModule],
  template: `
    <div class="card danger" data-testid="return-to-stock">
      <h4 class="font-medium mb-1 text-red-500">Danger zone</h4>
      <h6 class="mb-1">Return to Heatbit firmware</h6>
      @if (status) {
        @if (status.stockSlot) {
          <p class="text-sm mt-0 mb-3" data-testid="stock-target">
            Boots Heatbit stock firmware <strong>{{ status.stockVersion }}</strong> from <strong>{{ status.stockSlot }}</strong>.
            Your settings (NVS) are kept and {{ name }} stays installed in its slot.
          </p>
        } @else {
          <p class="text-sm mt-0 mb-3 text-orange-500" data-testid="no-stock">No verified Heatbit stock firmware was found.</p>
        }
      } @else {
        <p class="text-sm mt-0 mb-3 text-secondary">{{ loading ? 'Checking the firmware slots...' : 'Could not read the firmware slots.' }}</p>
      }

      @if (!confirming) {
        <button type="button" class="btn btn-danger" data-testid="rts-start" [disabled]="!status?.stockSlot || busy"
                (click)="confirming = true">Return to Heatbit firmware</button>
      } @else {
        <div class="confirm" data-testid="rts-confirm">
          <p class="text-sm mt-0">
            The device restarts into the Heatbit firmware and is then managed by the Heatbit app again. That firmware has no
            local web page, so this page goes away. Coming back to {{ name }} needs a USB connection (see the README).
          </p>
          <div class="flex gap-2">
            <button type="button" class="btn btn-danger" data-testid="rts-yes" [disabled]="busy" (click)="go()">Restart into Heatbit firmware</button>
            <button type="button" class="btn btn-secondary" (click)="confirming = false">Cancel</button>
          </div>
        </div>
      }
    </div>
  `,
  styles: [`
    .danger { border: 1px solid color-mix(in srgb, #ef4444 45%, transparent); }
    .confirm {
      border: 1px solid color-mix(in srgb, #ef4444 50%, transparent);
      background: color-mix(in srgb, #ef4444 8%, transparent);
      border-radius: var(--border-radius, 2px);
      padding: 1rem;
    }
  `]
})
export class ReturnToStockComponent implements OnInit {
  @Input() info?: BitairInfo;
  @Input() uri = '';

  public status?: BitairOtaStatus;
  public loading = true;
  public confirming = false;
  public busy = false;

  constructor(private api: BitairApiService, private toastr: ToastrService) {}

  get name(): string {
    return this.info?.projectName || this.status?.projectName || 'this firmware';
  }

  ngOnInit(): void {
    this.api.otaStatus(this.uri).subscribe({
      next: s => { this.status = s; this.loading = false; },
      error: () => { this.status = undefined; this.loading = false; },
    });
  }

  go(): void {
    this.busy = true;
    this.api.returnToStock(this.uri).subscribe({
      next: r => { this.toastr.success(r?.message ?? 'Restarting into the Heatbit firmware'); this.confirming = false; },
      error: (err: HttpErrorResponse) => {
        this.busy = false;
        this.toastr.error(err.error?.message || `Could not switch (${err.status || 'no response'})`);
      },
    });
  }
}
