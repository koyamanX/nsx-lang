// SPDX-License-Identifier: Apache-2.0
import type { SourceLocation } from '../types.js';

export function escapeXml(text: string): string {
  let out = '';
  for (let i = 0; i < text.length; i += 1) {
    const code = text.charCodeAt(i);
    const ch = text[i]!;
    switch (ch) {
      case '&':
        out += '&amp;';
        break;
      case '<':
        out += '&lt;';
        break;
      case '>':
        out += '&gt;';
        break;
      case '"':
        out += '&quot;';
        break;
      case "'":
        out += '&apos;';
        break;
      default:
        if (code >= 0x20 || ch === '\t' || ch === '\n') {
          out += ch;
        }
        break;
    }
  }
  return out;
}

export function fmtSvgNum(val: number): string {
  if (!Number.isFinite(val)) {
    return '0';
  }
  const rounded = Math.round(val * 10) / 10;
  if (Math.abs(rounded) < 1e-6) {
    return '0';
  }
  if (Math.abs(rounded - Math.round(rounded)) < 1e-6) {
    return String(Math.round(rounded));
  }
  return rounded.toFixed(1);
}

export function fmtSvgScale(val: number): string {
  if (!Number.isFinite(val)) {
    return '1';
  }
  const rounded = Math.round(val * 1e6) / 1e6;
  if (Math.abs(rounded) < 1e-9) {
    return '0';
  }
  return rounded.toFixed(6).replace(/(\.\d*?[1-9])0+$|\.0+$/, '$1');
}

export function formatSvgViewportTransform(panX: number, panY: number, zoom: number): string {
  return `translate(${fmtSvgNum(panX)} ${fmtSvgNum(panY)}) scale(${fmtSvgScale(zoom)})`;
}

export function getOwnRecordValue<T>(
  record: Record<string, T> | null | undefined,
  key: string,
): T | undefined {
  if (!record || !Object.prototype.hasOwnProperty.call(record, key)) {
    return undefined;
  }
  return record[key];
}

export function renderSourceDataAttrs(loc?: SourceLocation | null): string {
  if (!loc || !loc.file || loc.line <= 0) {
    return '';
  }
  const col = loc.column > 0 ? loc.column : 1;
  return (
    ` data-source-file="${escapeXml(loc.file)}"` +
    ` data-source-line="${Math.trunc(loc.line)}"` +
    ` data-source-col="${Math.trunc(col)}"`
  );
}

export function truncateSvgText(text: string, maxChars: number): string {
  if (maxChars <= 1 || text.length <= maxChars) {
    return text;
  }
  return `${text.slice(0, maxChars - 1)}…`;
}
