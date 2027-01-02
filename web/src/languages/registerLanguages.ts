// SPDX-License-Identifier: Apache-2.0
import type * as Monaco from 'monaco-editor';
import { NSX_MONARCH_LANGUAGE } from './nsxMonarch.js';
import { SYSTEMVERILOG_MONARCH_LANGUAGE } from './svMonarch.js';
import { NSX_TOML_MONARCH_LANGUAGE } from './tomlMonarch.js';

let registered = false;

export function detectLanguageForPath(filePath: string): string {
  const lower = filePath.toLowerCase();
  if (lower.endsWith('nsx.toml') || lower.endsWith('.toml')) {
    return 'nsx-toml';
  }
  if (lower.endsWith('.sv') || lower.endsWith('.v')) {
    return 'systemverilog';
  }
  return 'nsx';
}

export function registerStudioLanguages(monacoApi: typeof Monaco): void {
  if (registered) {
    return;
  }
  registered = true;

  monacoApi.languages.register({
    id: 'nsx',
    extensions: ['.nsx', '.nsxh', '.nsl'],
    aliases: ['NSX', 'nsx', 'NSL'],
  });
  monacoApi.languages.setLanguageConfiguration('nsx', {
    comments: { lineComment: '//', blockComment: ['/*', '*/'] },
    brackets: [
      ['{', '}'],
      ['[', ']'],
      ['(', ')'],
    ],
    autoClosingPairs: [
      { open: '{', close: '}' },
      { open: '[', close: ']' },
      { open: '(', close: ')' },
      { open: '"', close: '"', notIn: ['string'] },
    ],
    surroundingPairs: [
      { open: '{', close: '}' },
      { open: '[', close: ']' },
      { open: '(', close: ')' },
      { open: '"', close: '"' },
    ],
  });
  monacoApi.languages.setMonarchTokensProvider(
    'nsx',
    NSX_MONARCH_LANGUAGE as unknown as Monaco.languages.IMonarchLanguage,
  );

  monacoApi.languages.register({
    id: 'nsx-toml',
    filenames: ['nsx.toml'],
    extensions: ['.toml'],
    aliases: ['NSX Manifest (nsx.toml)'],
  });
  monacoApi.languages.setLanguageConfiguration('nsx-toml', {
    comments: { lineComment: '#' },
    brackets: [
      ['[', ']'],
      ['{', '}'],
    ],
    autoClosingPairs: [
      { open: '[', close: ']' },
      { open: '{', close: '}' },
      { open: '"', close: '"', notIn: ['string'] },
      { open: "'", close: "'", notIn: ['string'] },
    ],
  });
  monacoApi.languages.setMonarchTokensProvider(
    'nsx-toml',
    NSX_TOML_MONARCH_LANGUAGE as unknown as Monaco.languages.IMonarchLanguage,
  );

  monacoApi.languages.register({
    id: 'systemverilog',
    extensions: ['.sv', '.v'],
    aliases: ['SystemVerilog'],
  });
  monacoApi.languages.setLanguageConfiguration('systemverilog', {
    comments: { lineComment: '//', blockComment: ['/*', '*/'] },
    brackets: [
      ['{', '}'],
      ['[', ']'],
      ['(', ')'],
    ],
  });
  monacoApi.languages.setMonarchTokensProvider(
    'systemverilog',
    SYSTEMVERILOG_MONARCH_LANGUAGE as unknown as Monaco.languages.IMonarchLanguage,
  );
}
