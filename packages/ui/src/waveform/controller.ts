// SPDX-License-Identifier: Apache-2.0
import type {
  CursorDeltaMeasurement,
  PresentedSignalRow,
  PresentedWaveformModel,
  WaveformRadix,
} from '../types.js';

export interface WaveformControllerOptions {
  initialCycle?: number;
  secondaryCycle?: number | null;
  pixelsPerCycle?: number;
  minPixelsPerCycle?: number;
  maxPixelsPerCycle?: number;
  defaultExpandStructs?: boolean;
  onChange?: () => void;
}

const NUMERIC_RADIX_ORDER: readonly WaveformRadix[] = ['bin', 'hex', 'udec', 'sdec'];
const ENUM_RADIX_ORDER: readonly WaveformRadix[] = ['enum', 'hex', 'bin', 'udec', 'sdec'];

export class WaveformViewportController {
  private primaryCursor: number;
  private secondaryCursor: number | null;
  private pixelsPerCycle: number;
  private readonly minPixelsPerCycle: number;
  private readonly maxPixelsPerCycle: number;
  private scrollCycleOffset = 0;
  private readonly defaultExpandStructs: boolean;
  private readonly radixOverrides = new Map<string, WaveformRadix>();
  private readonly explicitExpanded = new Map<string, boolean>();
  private readonly onChange?: () => void;

  public constructor(options: WaveformControllerOptions = {}) {
    this.primaryCursor = Math.max(0, Math.trunc(options.initialCycle ?? 0));
    this.secondaryCursor =
      options.secondaryCycle !== undefined && options.secondaryCycle !== null
        ? Math.max(0, Math.trunc(options.secondaryCycle))
        : null;
    this.minPixelsPerCycle = options.minPixelsPerCycle ?? 24;
    this.maxPixelsPerCycle = options.maxPixelsPerCycle ?? 220;
    this.pixelsPerCycle = this.clampPixels(options.pixelsPerCycle ?? 64);
    this.defaultExpandStructs = options.defaultExpandStructs ?? true;
    this.onChange = options.onChange;
  }

  public getPrimaryCursor(): number {
    return this.primaryCursor;
  }

  public setPrimaryCursor(cycle: number, maxCycles?: number): number {
    this.primaryCursor = this.clampCycle(cycle, maxCycles);
    this.onChange?.();
    return this.primaryCursor;
  }

  public getSecondaryCursor(): number | null {
    return this.secondaryCursor;
  }

  public setSecondaryCursor(cycle: number | null, maxCycles?: number): number | null {
    this.secondaryCursor = cycle === null ? null : this.clampCycle(cycle, maxCycles);
    this.onChange?.();
    return this.secondaryCursor;
  }

  public getCursorDelta(): CursorDeltaMeasurement | null {
    if (this.secondaryCursor === null) {
      return null;
    }
    return {
      cycleA: this.primaryCursor,
      cycleB: this.secondaryCursor,
      delta: Math.abs(this.secondaryCursor - this.primaryCursor),
    };
  }

  public getPixelsPerCycle(): number {
    return this.pixelsPerCycle;
  }

  public setPixelsPerCycle(px: number): number {
    this.pixelsPerCycle = this.clampPixels(px);
    this.onChange?.();
    return this.pixelsPerCycle;
  }

  public zoomTimeIn(factor = 1.25): number {
    return this.setPixelsPerCycle(this.pixelsPerCycle * factor);
  }

  public zoomTimeOut(factor = 1.25): number {
    return this.setPixelsPerCycle(this.pixelsPerCycle / factor);
  }

  public getScrollCycleOffset(): number {
    return this.scrollCycleOffset;
  }

  public setScrollCycleOffset(offsetCycles: number, maxCycles?: number): number {
    const safeOffset = Number.isFinite(offsetCycles) ? offsetCycles : 0;
    const upper =
      maxCycles !== undefined && maxCycles > 0 ? maxCycles - 1 : Number.MAX_SAFE_INTEGER;
    this.scrollCycleOffset = Math.max(0, Math.min(upper, safeOffset));
    this.onChange?.();
    return this.scrollCycleOffset;
  }

  public panTimeBy(deltaCycles: number, maxCycles?: number): number {
    return this.setScrollCycleOffset(this.scrollCycleOffset + deltaCycles, maxCycles);
  }

  public getRowRadix(row: PresentedSignalRow): WaveformRadix {
    return this.radixOverrides.get(row.id) ?? row.defaultRadix;
  }

  public setRowRadix(rowId: string, radix: WaveformRadix): void {
    this.radixOverrides.set(rowId, radix);
    this.onChange?.();
  }

  public cycleRowRadix(row: PresentedSignalRow): WaveformRadix {
    const hasEnum = row.kind === 'fsm' || row.enumLabels.length > 0 || row.cycleStateNames.length > 0;
    const order = hasEnum ? ENUM_RADIX_ORDER : NUMERIC_RADIX_ORDER;
    const current = this.getRowRadix(row);
    const idx = order.indexOf(current);
    const next = order[(idx + 1) % order.length]!;
    this.setRowRadix(row.id, next);
    return next;
  }

  public isRowExpanded(rowId: string): boolean {
    const explicit = this.explicitExpanded.get(rowId);
    return explicit !== undefined ? explicit : this.defaultExpandStructs;
  }

  public setRowExpanded(rowId: string, expanded: boolean): void {
    this.explicitExpanded.set(rowId, expanded);
    this.onChange?.();
  }

  public toggleRowExpanded(rowId: string): boolean {
    const next = !this.isRowExpanded(rowId);
    this.setRowExpanded(rowId, next);
    return next;
  }

  public getVisibleRows(model: PresentedWaveformModel): PresentedSignalRow[] {
    return model.rows.filter((row) => {
      if (!row.parentRowId) {
        return true;
      }
      return this.isRowExpanded(row.parentRowId);
    });
  }

  private clampCycle(cycle: number, maxCycles?: number): number {
    const c = Math.max(0, Math.trunc(cycle));
    if (maxCycles !== undefined && maxCycles > 0) {
      return Math.min(maxCycles - 1, c);
    }
    return c;
  }

  private clampPixels(px: number): number {
    if (!Number.isFinite(px)) return 64;
    return Math.min(this.maxPixelsPerCycle, Math.max(this.minPixelsPerCycle, px));
  }
}
