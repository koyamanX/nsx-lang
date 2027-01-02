// SPDX-License-Identifier: Apache-2.0
import type { MonarchGrammarLike } from './nsxMonarch.js';

export const NSX_TOML_MONARCH_LANGUAGE: MonarchGrammarLike = {
  defaultToken: '',
  tokenPostfix: '.nsx-toml',
  manifestKeys: [
    'name',
    'version',
    'edition',
    'sources',
    'top',
    'options',
    'path',
    'git',
    'tag',
    'rev',
  ],
  booleans: ['true', 'false'],

  brackets: [
    { open: '[', close: ']', token: 'delimiter.square' },
    { open: '{', close: '}', token: 'delimiter.curly' },
  ],

  tokenizer: {
    root: [
      [/[ \t\r\n]+/, 'white'],
      [/#.*$/, 'comment'],
      [/^\s*\[[A-Za-z0-9_.-]+\]/, 'tag'],
      [
        /[A-Za-z0-9_-]+(?=\s*=)/,
        {
          cases: {
            '@manifestKeys': 'keyword',
            '@default': 'variable',
          },
        },
      ],
      [
        /\b(?:true|false)\b/,
        {
          cases: {
            '@booleans': 'constant',
            '@default': 'identifier',
          },
        },
      ],
      [/"([^"\\]|\\.)*$/, 'string.invalid'],
      [/"/, { token: 'string.quote', next: '@doubleString' }],
      [/'[^']*'/, 'string'],
      [/\b[0-9]+(?:\.[0-9]+)?\b/, 'number'],
      [/=/, 'operator'],
      [/[[\]{}]/, '@brackets'],
      [/[,]/, 'delimiter'],
    ],

    doubleString: [
      [/[^\\"]+/, 'string'],
      [/\\[ntr"\\]/, 'string.escape'],
      [/\\./, 'string.escape.invalid'],
      [/"/, { token: 'string.quote', next: '@pop' }],
    ],
  },
};
