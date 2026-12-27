// SPDX-License-Identifier: Apache-2.0
import type {
  DiagramPoint,
  DiagramViewportTransform,
  NormalizedDiagramNode,
} from '../types.js';
import { formatSvgViewportTransform } from '../utils/xml.js';

export interface DiagramViewportOptions {
  minZoom?: number;
  maxZoom?: number;
  viewportWidth?: number;
  viewportHeight?: number;
  initialZoom?: number;
  initialPanX?: number;
  initialPanY?: number;
  onChange?: (transform: DiagramViewportTransform) => void;
}

export class DiagramViewportController {
  private zoom: number;
  private panX: number;
  private panY: number;
  private readonly minZoom: number;
  private readonly maxZoom: number;
  private viewportWidth: number;
  private viewportHeight: number;
  private readonly onChange?: (transform: DiagramViewportTransform) => void;

  public constructor(options: DiagramViewportOptions = {}) {
    this.minZoom = options.minZoom ?? 0.2;
    this.maxZoom = options.maxZoom ?? 5.0;
    this.viewportWidth = options.viewportWidth ?? 800;
    this.viewportHeight = options.viewportHeight ?? 500;
    this.zoom = this.clampZoom(options.initialZoom ?? 1.0);
    this.panX = options.initialPanX ?? 0;
    this.panY = options.initialPanY ?? 0;
    this.onChange = options.onChange;
  }

  public getTransform(): DiagramViewportTransform {
    return {
      zoom: this.zoom,
      panX: this.panX,
      panY: this.panY,
    };
  }

  public getViewportSize(): { width: number; height: number } {
    return {
      width: this.viewportWidth,
      height: this.viewportHeight,
    };
  }

  public setViewportSize(width: number, height: number): void {
    if (width > 0 && Number.isFinite(width)) {
      this.viewportWidth = width;
    }
    if (height > 0 && Number.isFinite(height)) {
      this.viewportHeight = height;
    }
  }

  public setTransform(next: Partial<DiagramViewportTransform>): DiagramViewportTransform {
    if (typeof next.zoom === 'number' && Number.isFinite(next.zoom)) {
      this.zoom = this.clampZoom(next.zoom);
    }
    if (typeof next.panX === 'number' && Number.isFinite(next.panX)) {
      this.panX = next.panX;
    }
    if (typeof next.panY === 'number' && Number.isFinite(next.panY)) {
      this.panY = next.panY;
    }
    return this.emit();
  }

  public reset(): DiagramViewportTransform {
    this.zoom = 1.0;
    this.panX = 0;
    this.panY = 0;
    return this.emit();
  }

  public panBy(dx: number, dy: number): DiagramViewportTransform {
    if (Number.isFinite(dx)) {
      this.panX += dx;
    }
    if (Number.isFinite(dy)) {
      this.panY += dy;
    }
    return this.emit();
  }

  public zoomAt(factor: number, focalX?: number, focalY?: number): DiagramViewportTransform {
    if (!Number.isFinite(factor) || factor <= 0) {
      return this.getTransform();
    }
    const cx = focalX ?? this.viewportWidth * 0.5;
    const cy = focalY ?? this.viewportHeight * 0.5;
    const prevZoom = this.zoom;
    const nextZoom = this.clampZoom(prevZoom * factor);
    const ratio = nextZoom / prevZoom;
    this.panX = cx - (cx - this.panX) * ratio;
    this.panY = cy - (cy - this.panY) * ratio;
    this.zoom = nextZoom;
    return this.emit();
  }

  public zoomIn(stepFactor = 1.25): DiagramViewportTransform {
    return this.zoomAt(stepFactor);
  }

  public zoomOut(stepFactor = 1.25): DiagramViewportTransform {
    return this.zoomAt(1 / stepFactor);
  }

  public fitToView(graphWidth: number, graphHeight: number, padding = 20): DiagramViewportTransform {
    const safeW = Math.max(1, graphWidth);
    const safeH = Math.max(1, graphHeight);
    const availW = Math.max(40, this.viewportWidth - padding * 2);
    const availH = Math.max(40, this.viewportHeight - padding * 2);
    const fitScale = this.clampZoom(Math.min(availW / safeW, availH / safeH));
    this.zoom = fitScale;
    this.panX = (this.viewportWidth - safeW * fitScale) * 0.5;
    this.panY = (this.viewportHeight - safeH * fitScale) * 0.5;
    return this.emit();
  }

  public zoomToNode(node: NormalizedDiagramNode, padding = 48): DiagramViewportTransform {
    const boxW = Math.max(24, node.width + padding * 2);
    const boxH = Math.max(24, node.height + padding * 2);
    const targetScale = this.clampZoom(
      Math.min(this.viewportWidth / boxW, this.viewportHeight / boxH, 2.5),
    );
    const centerX = node.x + node.width * 0.5;
    const centerY = node.y + node.height * 0.5;
    this.zoom = targetScale;
    this.panX = this.viewportWidth * 0.5 - centerX * targetScale;
    this.panY = this.viewportHeight * 0.5 - centerY * targetScale;
    return this.emit();
  }

  public clientToDiagramPoint(clientX: number, clientY: number): DiagramPoint {
    return {
      x: (clientX - this.panX) / this.zoom,
      y: (clientY - this.panY) / this.zoom,
    };
  }

  public toSvgTransformAttr(): string {
    return formatSvgViewportTransform(this.panX, this.panY, this.zoom);
  }

  private clampZoom(val: number): number {
    return Math.min(this.maxZoom, Math.max(this.minZoom, val));
  }

  private emit(): DiagramViewportTransform {
    const snap = this.getTransform();
    this.onChange?.(snap);
    return snap;
  }
}
