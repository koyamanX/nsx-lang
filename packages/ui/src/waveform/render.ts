// SPDX-License-Identifier: Apache-2.0
import type {
  FourStateKind,
  PresentedSignalRow,
  PresentedWaveformModel,
  WaveformRadix,
} from '../types.js';
import { escapeXml, fmtSvgNum, renderSourceDataAttrs, truncateSvgText } from '../utils/xml.js';
import { WaveformViewportController } from './controller.js';
import { classifyFourState, formatWaveformValue, normalizeFourStateBits } from './format.js';

export interface RenderWaveformSvgOptions {
  highlightedSignalIds?: Iterable<string>;
  labelColumnWidth?: number;
  rowHeight?: number;
}

const HEADER_HEIGHT = 44;

function renderWaveformDefs(): string {
  return [
    '  <defs>',
    '    <pattern id="nsx-wave-hatch-x" width="8" height="8" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">',
    '      <rect width="8" height="8" fill="#fee2e2"/>',
    '      <line x1="0" y1="0" x2="0" y2="8" stroke="#dc2626" stroke-width="2.2"/>',
    '    </pattern>',
    '    <style><![CDATA[',
    '      .nsx-wave-bg { fill: #ffffff; }',
    '      .nsx-wave-header-bg { fill: #f1f5f9; stroke: #cbd5e1; stroke-width: 1; }',
    '      .nsx-wave-title { font-family: monospace, sans-serif; font-size: 12px; font-weight: bold; fill: #0f172a; }',
    '      .nsx-wave-ruler-tick { stroke: #94a3b8; stroke-width: 1; }',
    '      .nsx-wave-grid-line { stroke: #f1f5f9; stroke-width: 1; }',
    '      .nsx-wave-ruler-text { font-family: monospace, sans-serif; font-size: 10px; fill: #475569; }',
    '      .nsx-wave-row-even { fill: #ffffff; }',
    '      .nsx-wave-row-odd { fill: #f8fafc; }',
    '      .nsx-wave-row.nsx-highlighted .nsx-wave-row-bg { fill: #fef3c7; stroke: #f59e0b; stroke-width: 1.5; }',
    '      .nsx-wave-sig-name { font-family: monospace, sans-serif; font-size: 11px; fill: #0f172a; cursor: pointer; }',
    '      .nsx-wave-sig-scope { font-family: monospace, sans-serif; font-size: 9.5px; fill: #64748b; }',
    '      .nsx-wave-sig-val { font-family: monospace, sans-serif; font-size: 10.5px; font-weight: bold; fill: #0f172a; }',
    '      .nsx-wave-sig-val-x { fill: #dc2626; }',
    '      .nsx-wave-sig-val-z { fill: #d97706; }',
    '      .nsx-wave-radix-pill { fill: #e2e8f0; stroke: #94a3b8; stroke-width: 0.8; cursor: pointer; }',
    '      .nsx-wave-radix-text { font-family: monospace, sans-serif; font-size: 9px; font-weight: bold; fill: #334155; cursor: pointer; }',
    '      .nsx-wave-toggle { font-family: monospace, sans-serif; font-size: 11px; font-weight: bold; fill: #2563eb; cursor: pointer; }',
    '      .nsx-wave-step { fill: none; stroke: #0284c7; stroke-width: 2; }',
    '      .nsx-wave-step-high-fill { fill: #e0f2fe; fill-opacity: 0.45; }',
    '      .nsx-wave-x-box { fill: url(#nsx-wave-hatch-x); stroke: #dc2626; stroke-width: 1.5; }',
    '      .nsx-wave-z-line { fill: none; stroke: #d97706; stroke-width: 2.2; stroke-dasharray: 5,3; }',
    '      .nsx-wave-z-box { fill: #fffbeb; stroke: #d97706; stroke-width: 1.4; stroke-dasharray: 4,2; }',
    '      .nsx-wave-bus { fill: #f0f9ff; stroke: #0369a1; stroke-width: 1.5; }',
    '      .nsx-wave-bus-fsm { fill: #ecfdf5; stroke: #047857; stroke-width: 1.6; }',
    '      .nsx-wave-bus-struct { fill: #eef2ff; stroke: #4338ca; stroke-width: 1.5; }',
    '      .nsx-wave-bus-x { fill: url(#nsx-wave-hatch-x); stroke: #dc2626; stroke-width: 1.6; }',
    '      .nsx-wave-bus-text { font-family: monospace, sans-serif; font-size: 10px; fill: #0f172a; }',
    '      .nsx-wave-bus-text-x { font-family: monospace, sans-serif; font-size: 10px; font-weight: bold; fill: #b91c1c; }',
    '      .nsx-wave-bus-text-z { font-family: monospace, sans-serif; font-size: 10px; font-weight: bold; fill: #b45309; }',
    '      .nsx-wave-proc-idle { stroke: #94a3b8; stroke-width: 1.4; stroke-dasharray: 3,3; }',
    '      .nsx-wave-proc-active { fill: #d1fae5; stroke: #059669; stroke-width: 1.8; }',
    '      .nsx-wave-proc-text { font-family: monospace, sans-serif; font-size: 9.5px; font-weight: bold; fill: #065f46; }',
    '      .nsx-wave-cursor-primary-line { stroke: #2563eb; stroke-width: 2; }',
    '      .nsx-wave-cursor-secondary-line { stroke: #9333ea; stroke-width: 2; stroke-dasharray: 5,3; }',
    '      .nsx-wave-cursor-span { fill: #ede9fe; fill-opacity: 0.35; }',
    '      .nsx-wave-violation-line { stroke: #dc2626; stroke-width: 1.6; stroke-dasharray: 3,3; }',
    '      .nsx-wave-hit-col { fill: transparent; cursor: crosshair; }',
    '    ]]></style>',
    '  </defs>',
  ].join('\n');
}

function renderOneBitTrack(
  row: PresentedSignalRow,
  startCycle: number,
  endCycle: number,
  timelineX: number,
  rowTop: number,
  rowHeight: number,
  pxPerCycle: number,
  clockRisingEdge: boolean,
  synthesizeClockPeriods: boolean,
  activeCycleSet: ReadonlySet<number>,
): string {
  const highY = rowTop + 7;
  const midY = rowTop + rowHeight * 0.5;
  const lowY = rowTop + rowHeight - 7;
  const parts: string[] = [];

  if (row.kind === 'clock' && synthesizeClockPeriods) {
    let d = '';
    for (let c = startCycle; c < endCycle; c += 1) {
      const x0 = timelineX + (c - startCycle) * pxPerCycle;
      const xMid = x0 + pxPerCycle * 0.5;
      const x1 = x0 + pxPerCycle;
      const activeY = clockRisingEdge ? highY : lowY;
      const idleY = clockRisingEdge ? lowY : highY;
      d += c === startCycle ? `M ${fmtSvgNum(x0)} ${fmtSvgNum(idleY)}` : '';
      d += ` L ${fmtSvgNum(x0)} ${fmtSvgNum(activeY)} L ${fmtSvgNum(xMid)} ${fmtSvgNum(activeY)} L ${fmtSvgNum(xMid)} ${fmtSvgNum(idleY)} L ${fmtSvgNum(x1)} ${fmtSvgNum(idleY)}`;
    }
    if (d) {
      parts.push(`        <path class="nsx-wave-step" d="${d}"/>`);
    }
    return parts.join('\n');
  }

  if (row.kind === 'proc') {
    let c = startCycle;
    while (c < endCycle) {
      const raw = normalizeFourStateBits(row.cycleBinValues[c] ?? '0', 1);
      const isActive = activeCycleSet.has(c) || raw === '1';
      let runEnd = c + 1;
      while (runEnd < endCycle) {
        const nextRaw = normalizeFourStateBits(row.cycleBinValues[runEnd] ?? '0', 1);
        const nextActive = activeCycleSet.has(runEnd) || nextRaw === '1';
        if (nextActive !== isActive) break;
        runEnd += 1;
      }
      const x0 = timelineX + (c - startCycle) * pxPerCycle;
      const spanW = (runEnd - c) * pxPerCycle;
      if (isActive) {
        parts.push(
          `        <rect class="nsx-wave-proc-active" data-proc-active="true" x="${fmtSvgNum(x0 + 1)}" y="${fmtSvgNum(highY)}" width="${fmtSvgNum(Math.max(4, spanW - 2))}" height="${fmtSvgNum(lowY - highY)}" rx="4" ry="4"/>`,
        );
        if (spanW >= 38) {
          const lbl = truncateSvgText(row.procName ?? 'ACTIVE', Math.floor(spanW / 6.5));
          parts.push(
            `        <text x="${fmtSvgNum(x0 + spanW * 0.5)}" y="${fmtSvgNum(midY + 3.5)}" text-anchor="middle" class="nsx-wave-proc-text">${escapeXml(lbl)}</text>`,
          );
        }
      } else {
        parts.push(
          `        <line class="nsx-wave-proc-idle" x1="${fmtSvgNum(x0)}" y1="${fmtSvgNum(lowY)}" x2="${fmtSvgNum(x0 + spanW)}" y2="${fmtSvgNum(lowY)}"/>`,
        );
      }
      c = runEnd;
    }
    return parts.join('\n');
  }

  let prevBit: '0' | '1' | null = null;
  let stepPath = '';

  for (let c = startCycle; c < endCycle; c += 1) {
    const bit = normalizeFourStateBits(row.cycleBinValues[c] ?? '0', 1);
    const x0 = timelineX + (c - startCycle) * pxPerCycle;
    const x1 = x0 + pxPerCycle;

    if (bit === 'x') {
      if (stepPath) {
        parts.push(`        <path class="nsx-wave-step" d="${stepPath}"/>`);
        stepPath = '';
      }
      prevBit = null;
      parts.push(
        `        <rect class="nsx-wave-x-box" data-state="x" x="${fmtSvgNum(x0)}" y="${fmtSvgNum(highY)}" width="${fmtSvgNum(pxPerCycle)}" height="${fmtSvgNum(lowY - highY)}"/>`,
      );
      continue;
    }

    if (bit === 'z') {
      if (stepPath) {
        parts.push(`        <path class="nsx-wave-step" d="${stepPath}"/>`);
        stepPath = '';
      }
      prevBit = null;
      parts.push(
        `        <line class="nsx-wave-z-line" data-state="z" x1="${fmtSvgNum(x0)}" y1="${fmtSvgNum(midY)}" x2="${fmtSvgNum(x1)}" y2="${fmtSvgNum(midY)}"/>`,
      );
      continue;
    }

    const binaryBit: '0' | '1' = bit === '1' ? '1' : '0';
    const y = binaryBit === '1' ? highY : lowY;
    if (binaryBit === '1') {
      parts.push(
        `        <rect class="nsx-wave-step-high-fill" x="${fmtSvgNum(x0)}" y="${fmtSvgNum(highY)}" width="${fmtSvgNum(pxPerCycle)}" height="${fmtSvgNum(lowY - highY)}"/>`,
      );
    }
    if (prevBit === null) {
      stepPath = `M ${fmtSvgNum(x0)} ${fmtSvgNum(y)} L ${fmtSvgNum(x1)} ${fmtSvgNum(y)}`;
    } else if (prevBit !== binaryBit) {
      stepPath += ` L ${fmtSvgNum(x0)} ${fmtSvgNum(y)} L ${fmtSvgNum(x1)} ${fmtSvgNum(y)}`;
    } else {
      stepPath += ` L ${fmtSvgNum(x1)} ${fmtSvgNum(y)}`;
    }
    prevBit = binaryBit;
  }

  if (stepPath) {
    parts.push(`        <path class="nsx-wave-step" d="${stepPath}"/>`);
  }
  return parts.join('\n');
}

function busEnvelopePolygonPoints(
  x0: number,
  x1: number,
  topY: number,
  midY: number,
  botY: number,
  chamferLeft: boolean,
  chamferRight: boolean,
): string {
  const cL = chamferLeft ? Math.min(5, (x1 - x0) * 0.25) : 0;
  const cR = chamferRight ? Math.min(5, (x1 - x0) * 0.25) : 0;
  const pts: Array<[number, number]> = [];
  if (cL > 0) {
    pts.push([x0, midY], [x0 + cL, topY]);
  } else {
    pts.push([x0, topY]);
  }
  if (cR > 0) {
    pts.push([x1 - cR, topY], [x1, midY], [x1 - cR, botY]);
  } else {
    pts.push([x1, topY], [x1, botY]);
  }
  if (cL > 0) {
    pts.push([x0 + cL, botY]);
  } else {
    pts.push([x0, botY]);
  }
  return pts.map(([px, py]) => `${fmtSvgNum(px)},${fmtSvgNum(py)}`).join(' ');
}

function renderBusTrack(
  row: PresentedSignalRow,
  radix: WaveformRadix,
  startCycle: number,
  endCycle: number,
  timelineX: number,
  rowTop: number,
  rowHeight: number,
  pxPerCycle: number,
): string {
  const topY = rowTop + 6;
  const midY = rowTop + rowHeight * 0.5;
  const botY = rowTop + rowHeight - 6;
  const parts: string[] = [];

  let c = startCycle;
  while (c < endCycle) {
    const rawBits = normalizeFourStateBits(row.cycleBinValues[c] ?? '0', row.width);
    const stateKind: FourStateKind = classifyFourState(rawBits);
    const formatted = formatWaveformValue(rawBits, row.width, radix, {
      enumLabels: row.enumLabels,
      explicitStateName: row.cycleStateNames[c],
      isSigned: row.isSigned,
    });

    let runEnd = c + 1;
    while (runEnd < endCycle) {
      const nextBits = normalizeFourStateBits(row.cycleBinValues[runEnd] ?? '0', row.width);
      const nextFormatted = formatWaveformValue(nextBits, row.width, radix, {
        enumLabels: row.enumLabels,
        explicitStateName: row.cycleStateNames[runEnd],
        isSigned: row.isSigned,
      });
      if (nextBits !== rawBits || nextFormatted !== formatted) {
        break;
      }
      runEnd += 1;
    }

    const x0 = timelineX + (c - startCycle) * pxPerCycle;
    const x1 = timelineX + (runEnd - startCycle) * pxPerCycle;
    const spanW = x1 - x0;

    if (stateKind === 'z' && formatted === 'Z') {
      parts.push(
        `        <line class="nsx-wave-z-line" data-state="z" x1="${fmtSvgNum(x0)}" y1="${fmtSvgNum(midY)}" x2="${fmtSvgNum(x1)}" y2="${fmtSvgNum(midY)}"/>`,
      );
      if (spanW >= 20) {
        parts.push(
          `        <text x="${fmtSvgNum((x0 + x1) * 0.5)}" y="${fmtSvgNum(midY - 4)}" text-anchor="middle" class="nsx-wave-bus-text-z">Z</text>`,
        );
      }
    } else {
      const polyClass =
        stateKind === 'x'
          ? 'nsx-wave-bus-x'
          : stateKind === 'z'
            ? 'nsx-wave-z-box'
            : row.kind === 'fsm'
              ? 'nsx-wave-bus-fsm'
              : row.kind === 'struct'
                ? 'nsx-wave-bus-struct'
                : 'nsx-wave-bus';
      const stateAttr = stateKind === 'x' ? ' data-state="x"' : stateKind === 'z' ? ' data-state="z"' : '';
      const pts = busEnvelopePolygonPoints(
        x0,
        x1,
        topY,
        midY,
        botY,
        c > startCycle,
        runEnd < endCycle,
      );
      parts.push(`        <polygon class="${polyClass}"${stateAttr} points="${pts}"/>`);

      const maxChars = Math.floor((spanW - 10) / 6.2);
      if (maxChars >= 1) {
        const textClass =
          stateKind === 'x'
            ? 'nsx-wave-bus-text-x'
            : stateKind === 'z'
              ? 'nsx-wave-bus-text-z'
              : 'nsx-wave-bus-text';
        parts.push(
          `        <text x="${fmtSvgNum((x0 + x1) * 0.5)}" y="${fmtSvgNum(midY + 3.5)}" text-anchor="middle" class="${textClass}">${escapeXml(truncateSvgText(formatted, maxChars))}</text>`,
        );
      }
    }

    c = runEnd;
  }

  return parts.join('\n');
}

export function renderWaveformSvg(
  model: PresentedWaveformModel,
  controller = new WaveformViewportController(),
  options: RenderWaveformSvgOptions = {},
): string {
  const wf = model.waveform;
  const visibleRows = controller.getVisibleRows(model);
  const highlighted = new Set(options.highlightedSignalIds ?? []);
  const labelW = options.labelColumnWidth ?? 272;
  const rowH = options.rowHeight ?? 30;
  const pxPerCycle = controller.getPixelsPerCycle();

  const safeNumCycles =
    typeof wf.numCycles === 'number' && Number.isFinite(wf.numCycles)
      ? Math.max(0, Math.trunc(wf.numCycles))
      : 0;
  const synthesizeClockPeriods = wf.samplingMode !== 'edge';
  const totalCycles = Math.max(1, safeNumCycles);
  const startCycle = Math.min(totalCycles - 1, Math.max(0, Math.floor(controller.getScrollCycleOffset())));
  const endCycle = totalCycles;
  const renderedCycles = Math.max(1, endCycle - startCycle);

  const canvasW = labelW + renderedCycles * pxPerCycle + 20;
  const canvasH = HEADER_HEIGHT + Math.max(1, visibleRows.length) * rowH + 16;
  const primaryCursor = Math.min(totalCycles - 1, Math.max(0, controller.getPrimaryCursor()));
  const secondaryCursor = controller.getSecondaryCursor();
  const delta = controller.getCursorDelta();

  const lines: string[] = [
    `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${fmtSvgNum(canvasW)} ${fmtSvgNum(canvasH)}" width="${fmtSvgNum(canvasW)}" height="${fmtSvgNum(canvasH)}" data-waveform-format="${escapeXml(String(wf.format))}" data-module="${escapeXml(String(wf.moduleName))}" data-num-cycles="${escapeXml(String(safeNumCycles))}">`,
    renderWaveformDefs(),
    `  <rect class="nsx-wave-bg" x="0" y="0" width="${fmtSvgNum(canvasW)}" height="${fmtSvgNum(canvasH)}"/>`,
    `  <rect class="nsx-wave-header-bg" x="0" y="0" width="${fmtSvgNum(canvasW)}" height="${HEADER_HEIGHT}"/>`,
  ];

  // Header summary & dual-cursor delta readout
  const deltaText = delta
    ? `C1:${delta.cycleA} | C2:${delta.cycleB} | Δ:${delta.delta}c`
    : `Cursor: C${primaryCursor}`;
  lines.push(
    `  <g class="nsx-wave-header" data-primary-cursor="${escapeXml(String(primaryCursor))}"${delta ? ` data-cursor-delta="${escapeXml(String(delta.delta))}"` : ''}>`,
    `    <text x="10" y="18" class="nsx-wave-title">${escapeXml(String(wf.moduleName))} (${escapeXml(String(safeNumCycles))} cycles)</text>`,
    `    <text x="10" y="34" class="nsx-wave-ruler-text">${escapeXml(deltaText)}</text>`,
    '  </g>',
  );

  // Cycle ruler & vertical grid
  lines.push('  <g class="nsx-wave-ruler">');
  for (let c = startCycle; c < endCycle; c += 1) {
    const x = labelW + (c - startCycle) * pxPerCycle;
    const rawTs = Array.isArray(wf.timestamps) ? wf.timestamps[c] : undefined;
    const ts = typeof rawTs === 'number' && Number.isFinite(rawTs) ? rawTs : c * 10;
    lines.push(
      `    <line class="nsx-wave-grid-line" x1="${fmtSvgNum(x)}" y1="${HEADER_HEIGHT}" x2="${fmtSvgNum(x)}" y2="${fmtSvgNum(canvasH)}"/>`,
      `    <line class="nsx-wave-ruler-tick" x1="${fmtSvgNum(x)}" y1="${HEADER_HEIGHT - 10}" x2="${fmtSvgNum(x)}" y2="${HEADER_HEIGHT}"/>`,
      `    <text x="${fmtSvgNum(x + 4)}" y="17" class="nsx-wave-ruler-text">C${c}</text>`,
      `    <text x="${fmtSvgNum(x + 4)}" y="33" class="nsx-wave-sig-scope">${escapeXml(String(ts))}${escapeXml(String(wf.timescale ?? ''))}</text>`,
    );
  }
  lines.push('  </g>');

  // Dual-cursor shaded measurement span
  if (
    delta &&
    secondaryCursor !== null &&
    primaryCursor >= startCycle &&
    secondaryCursor >= startCycle &&
    primaryCursor < endCycle &&
    secondaryCursor < endCycle
  ) {
    const xA = labelW + (primaryCursor - startCycle + 0.5) * pxPerCycle;
    const xB = labelW + (secondaryCursor - startCycle + 0.5) * pxPerCycle;
    const spanX = Math.min(xA, xB);
    const spanW = Math.abs(xB - xA);
    lines.push(
      `  <g class="nsx-wave-cursor-measurement" data-cycle-a="${escapeXml(String(delta.cycleA))}" data-cycle-b="${escapeXml(String(delta.cycleB))}" data-delta-cycles="${escapeXml(String(delta.delta))}">`,
      `    <rect class="nsx-wave-cursor-span" x="${fmtSvgNum(spanX)}" y="${HEADER_HEIGHT}" width="${fmtSvgNum(spanW)}" height="${fmtSvgNum(canvasH - HEADER_HEIGHT)}"/>`,
      `    <text x="${fmtSvgNum(spanX + spanW * 0.5)}" y="${HEADER_HEIGHT + 11}" text-anchor="middle" class="nsx-wave-title">Δ = ${escapeXml(String(delta.delta))}</text>`,
      '  </g>',
    );
  }

  // Signal rows
  lines.push('  <g class="nsx-wave-rows">');
  visibleRows.forEach((row, idx) => {
    const rowTop = HEADER_HEIGHT + idx * rowH;
    const radix = controller.getRowRadix(row);
    const isRowHighlighted = highlighted.has(row.id);
    const rowClasses = ['nsx-wave-row', isRowHighlighted ? 'nsx-highlighted' : ''].filter(Boolean).join(' ');
    const bgClass = idx % 2 === 0 ? 'nsx-wave-row-bg nsx-wave-row-even' : 'nsx-wave-row-bg nsx-wave-row-odd';
    const activeCycleSet = new Set(row.activeCycles);

    const curRaw = row.cycleBinValues[primaryCursor] ?? '0';
    const curState = classifyFourState(curRaw);
    const curValStr =
      row.kind === 'proc'
        ? activeCycleSet.has(primaryCursor) || curRaw === '1'
          ? 'ACTIVE'
          : 'idle'
        : formatWaveformValue(curRaw, row.width, radix, {
            enumLabels: row.enumLabels,
            explicitStateName: row.cycleStateNames[primaryCursor],
            isSigned: row.isSigned,
          });

    const valClass = [
      'nsx-wave-sig-val',
      curState === 'x' ? 'nsx-wave-sig-val-x' : curState === 'z' ? 'nsx-wave-sig-val-z' : '',
    ]
      .filter(Boolean)
      .join(' ');

    const indentX = 10 + row.depth * 14;
    const widthSuffix = row.width > 1 && row.kind !== 'proc' ? `[${row.width}]` : '';
    const subScopePrefix =
      row.depth === 0 && row.scopePath.length > 1 ? `${row.scopePath.slice(1).join('.')}.` : '';
    const fullLabel = `${subScopePrefix}${row.shortLabel}${widthSuffix}`;

    lines.push(
      `    <g id="${escapeXml(row.id)}" class="${rowClasses}" data-signal-id="${escapeXml(row.id)}" data-signal-name="${escapeXml(row.logicalName)}" data-signal-kind="${escapeXml(row.kind)}" data-radix="${escapeXml(String(radix))}"${renderSourceDataAttrs(row.loc)}>`,
      `      <rect class="${bgClass}" x="0" y="${fmtSvgNum(rowTop)}" width="${fmtSvgNum(canvasW)}" height="${rowH}"/>`,
    );

    if (row.isCollapsible) {
      const expanded = controller.isRowExpanded(row.id);
      const caret = expanded ? '▾' : '▸';
      lines.push(
        `      <text x="${indentX}" y="${fmtSvgNum(rowTop + 19)}" class="nsx-wave-toggle" data-action="toggle-struct" data-signal-id="${escapeXml(row.id)}" data-expanded="${expanded ? 'true' : 'false'}">${caret}</text>`,
      );
    }

    const labelX = row.isCollapsible ? indentX + 13 : indentX;
    lines.push(
      `      <text x="${labelX}" y="${fmtSvgNum(rowTop + 19)}" class="nsx-wave-sig-name" data-action="select-signal" data-signal-id="${escapeXml(row.id)}">${escapeXml(truncateSvgText(fullLabel, 22))}</text>`,
    );

    // Radix toggle pill (for data, reg, bus, fsm, struct_member)
    if (row.kind !== 'clock' && row.kind !== 'proc') {
      const pillX = labelW - 116;
      const pillY = rowTop + 7;
      lines.push(
        `      <g class="nsx-wave-radix-control" data-action="cycle-radix" data-signal-id="${escapeXml(row.id)}">`,
        `        <rect class="nsx-wave-radix-pill" x="${pillX}" y="${fmtSvgNum(pillY)}" width="34" height="16" rx="3" ry="3"/>`,
        `        <text x="${pillX + 17}" y="${fmtSvgNum(pillY + 11.5)}" text-anchor="middle" class="nsx-wave-radix-text">${escapeXml(radix.toUpperCase())}</text>`,
        '      </g>',
      );
    }

    // Current cursor value readout
    lines.push(
      `      <text x="${labelW - 8}" y="${fmtSvgNum(rowTop + 19)}" text-anchor="end" class="${valClass}" data-cursor-value="${escapeXml(curValStr)}">${escapeXml(truncateSvgText(curValStr, 11))}</text>`,
    );

    // Track waveform geometry
    if (safeNumCycles > 0) {
      const isOneBitWave =
        row.kind === 'clock' ||
        row.kind === 'proc' ||
        (row.width === 1 && row.kind !== 'fsm' && row.kind !== 'struct');
      const trackSvg = isOneBitWave
        ? renderOneBitTrack(
            row,
            startCycle,
            endCycle,
            labelW,
            rowTop,
            rowH,
            pxPerCycle,
            wf.clockRisingEdge,
            synthesizeClockPeriods,
            activeCycleSet,
          )
        : renderBusTrack(row, radix, startCycle, endCycle, labelW, rowTop, rowH, pxPerCycle);
      lines.push(trackSvg);
    }

    lines.push('    </g>');
  });
  lines.push('  </g>');

  // Formal verification violation marker
  if (
    typeof wf.violationCycle === 'number' &&
    Number.isFinite(wf.violationCycle) &&
    wf.violationCycle >= startCycle &&
    wf.violationCycle < endCycle
  ) {
    const safeViolationCycle = Math.trunc(wf.violationCycle);
    const vx = labelW + (safeViolationCycle - startCycle + 0.5) * pxPerCycle;
    lines.push(
      `  <g class="nsx-wave-violation-marker" data-violation-cycle="${escapeXml(String(safeViolationCycle))}">`,
      `    <line class="nsx-wave-violation-line" x1="${fmtSvgNum(vx)}" y1="${HEADER_HEIGHT}" x2="${fmtSvgNum(vx)}" y2="${fmtSvgNum(canvasH)}"/>`,
      '  </g>',
    );
  }

  // Primary and secondary cursor lines
  if (primaryCursor >= startCycle && primaryCursor < endCycle) {
    const cx = labelW + (primaryCursor - startCycle + 0.5) * pxPerCycle;
    lines.push(
      `  <g class="nsx-wave-cursor-primary" data-cycle="${primaryCursor}">`,
      `    <line class="nsx-wave-cursor-primary-line" x1="${fmtSvgNum(cx)}" y1="${HEADER_HEIGHT - 6}" x2="${fmtSvgNum(cx)}" y2="${fmtSvgNum(canvasH)}"/>`,
      '  </g>',
    );
  }

  if (secondaryCursor !== null && secondaryCursor >= startCycle && secondaryCursor < endCycle) {
    const sx = labelW + (secondaryCursor - startCycle + 0.5) * pxPerCycle;
    lines.push(
      `  <g class="nsx-wave-cursor-secondary" data-cycle="${secondaryCursor}">`,
      `    <line class="nsx-wave-cursor-secondary-line" x1="${fmtSvgNum(sx)}" y1="${HEADER_HEIGHT - 6}" x2="${fmtSvgNum(sx)}" y2="${fmtSvgNum(canvasH)}"/>`,
      '  </g>',
    );
  }

  // Interactive cycle hit columns for cursor placement
  lines.push('  <g class="nsx-wave-cycle-hitboxes">');
  for (let c = startCycle; c < endCycle; c += 1) {
    const hx = labelW + (c - startCycle) * pxPerCycle;
    lines.push(
      `    <rect class="nsx-wave-hit-col" data-action="select-cycle" data-cycle="${c}" x="${fmtSvgNum(hx)}" y="${HEADER_HEIGHT}" width="${fmtSvgNum(pxPerCycle)}" height="${fmtSvgNum(canvasH - HEADER_HEIGHT)}"/>`,
    );
  }
  lines.push('  </g>', '</svg>');

  return `${lines.join('\n')}\n`;
}
