// SPDX-License-Identifier: Apache-2.0
export {
  WaveformViewportController,
  type WaveformControllerOptions,
} from './controller.js';
export {
  classifyFourState,
  defaultRadixForSignal,
  formatFourStateHexDigits,
  formatWaveformValue,
  normalizeFourStateBits,
  sliceFourStateBits,
  type FormatWaveformValueOptions,
} from './format.js';
export {
  parseSimWaveformJson,
  parseVcdWaveform,
  parseVerifyWaveformJson,
  parseWaveform,
  type ParseWaveformOptions,
} from './parse.js';
export {
  buildPresentedWaveform,
  type WaveformPresentationOptions,
} from './presentation.js';
export {
  renderWaveformSvg,
  type RenderWaveformSvgOptions,
} from './render.js';
