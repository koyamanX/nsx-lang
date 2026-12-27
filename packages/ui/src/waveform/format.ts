// SPDX-License-Identifier: Apache-2.0
import type { FourStateKind, SignalRowKind, WaveformRadix } from '../types.js';

export interface FormatWaveformValueOptions {
  enumLabels?: string[];
  explicitStateName?: string;
  isSigned?: boolean;
}

function normalizeBitChar(ch: string): '0' | '1' | 'x' | 'z' {
  if (ch === '1') return '1';
  if (ch === 'x' || ch === 'X') return 'x';
  if (ch === 'z' || ch === 'Z' || ch === '?') return 'z';
  return '0';
}

export function normalizeFourStateBits(rawBin: string, width: number): string {
  const safeW = Math.max(1, Math.trunc(width));
  const cleaned = rawBin.replace(/[_\s]/g, '');
  if (cleaned.length === 0) {
    return '0'.repeat(safeW);
  }
  let bits = '';
  for (let i = 0; i < cleaned.length; i += 1) {
    bits += normalizeBitChar(cleaned[i]!);
  }
  if (bits.length === safeW) {
    return bits;
  }
  if (bits.length > safeW) {
    return bits.slice(bits.length - safeW);
  }
  const lead = bits[0]!;
  const padChar = lead === 'x' ? 'x' : lead === 'z' ? 'z' : '0';
  return padChar.repeat(safeW - bits.length) + bits;
}

export function sliceFourStateBits(
  rawBin: string,
  totalWidth: number,
  msb: number,
  lsb: number,
): string {
  const norm = normalizeFourStateBits(rawBin, totalWidth);
  const hi = Math.max(msb, lsb);
  const lo = Math.min(msb, lsb);
  const clampedHi = Math.min(norm.length - 1, Math.max(0, hi));
  const clampedLo = Math.min(norm.length - 1, Math.max(0, lo));
  const startIdx = norm.length - 1 - clampedHi;
  const endIdx = norm.length - clampedLo;
  return norm.slice(startIdx, endIdx);
}

export function classifyFourState(rawBin: string): FourStateKind {
  let hasOne = false;
  let hasZ = false;
  const cleaned = rawBin.replace(/[_\s]/g, '');
  if (cleaned.length === 0) {
    return 'zero';
  }
  for (let i = 0; i < cleaned.length; i += 1) {
    const b = normalizeBitChar(cleaned[i]!);
    if (b === 'x') {
      return 'x';
    }
    if (b === 'z') {
      hasZ = true;
    } else if (b === '1') {
      hasOne = true;
    }
  }
  if (hasZ) {
    return 'z';
  }
  if (cleaned.length === 1) {
    return hasOne ? 'one' : 'zero';
  }
  return hasOne ? 'bus' : 'zero';
}

export function formatFourStateHexDigits(normalizedBits: string): string {
  const rem = normalizedBits.length % 4;
  let padded = normalizedBits;
  if (rem !== 0) {
    const topChunk = normalizedBits.slice(0, rem);
    const allX = [...topChunk].every((c) => c === 'x');
    const allZ = [...topChunk].every((c) => c === 'z');
    const padChar = allX ? 'x' : allZ ? 'z' : '0';
    padded = padChar.repeat(4 - rem) + normalizedBits;
  }

  let out = '';
  for (let i = 0; i < padded.length; i += 4) {
    const nib = padded.slice(i, i + 4);
    if (nib.includes('x')) {
      out += 'X';
    } else if (nib.includes('z')) {
      out += 'Z';
    } else {
      const val = parseInt(nib, 2);
      out += val.toString(16).toUpperCase();
    }
  }
  return out || '0';
}

export function defaultRadixForSignal(
  kind: SignalRowKind,
  width: number,
  hasEnum: boolean,
): WaveformRadix {
  if (kind === 'fsm' || hasEnum) {
    return 'enum';
  }
  if (width <= 1) {
    return 'bin';
  }
  return 'hex';
}

export function formatWaveformValue(
  rawBin: string,
  width: number,
  radix: WaveformRadix,
  options: FormatWaveformValueOptions = {},
): string {
  const safeW = Math.max(1, Math.trunc(width));
  const bits = normalizeFourStateBits(rawBin, safeW);
  const hasX = bits.includes('x');
  const hasZ = bits.includes('z');
  const allX = [...bits].every((c) => c === 'x');
  const allZ = [...bits].every((c) => c === 'z');

  if (radix === 'bin') {
    const upper = bits.toUpperCase();
    return safeW === 1 ? upper : `0b${upper}`;
  }

  if (radix === 'hex') {
    if (allX) return 'X';
    if (allZ) return 'Z';
    return `0x${formatFourStateHexDigits(bits)}`;
  }

  if (radix === 'udec') {
    if (hasX) return 'X';
    if (hasZ) return 'Z';
    return BigInt(`0b${bits}`).toString(10);
  }

  if (radix === 'sdec') {
    if (hasX) return 'X';
    if (hasZ) return 'Z';
    const unsignedVal = BigInt(`0b${bits}`);
    if (safeW === 1) {
      return unsignedVal === 1n ? '-1' : '0';
    }
    const signBit = 1n << BigInt(safeW - 1);
    const fullRange = 1n << BigInt(safeW);
    const signedVal = unsignedVal >= signBit ? unsignedVal - fullRange : unsignedVal;
    return signedVal.toString(10);
  }

  // 'enum' radix
  if (hasX || options.explicitStateName === 'X') {
    return 'X';
  }
  if (hasZ) {
    return 'Z';
  }
  if (options.explicitStateName && options.explicitStateName.length > 0) {
    return options.explicitStateName;
  }
  const idxBig = BigInt(`0b${bits}`);
  if (options.enumLabels && idxBig >= 0n && idxBig < BigInt(options.enumLabels.length)) {
    const label = options.enumLabels[Number(idxBig)];
    if (label) {
      return label;
    }
  }
  return `0x${formatFourStateHexDigits(bits)}`;
}
