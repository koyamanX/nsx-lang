// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import test from 'node:test';

// dist-test/test -> editors/vscode
const extRoot = resolve(__dirname, '..', '..');
const repoRoot = resolve(extRoot, '..', '..');

interface TmRule {
  name?: string;
  match?: string;
  begin?: string;
  end?: string;
  patterns?: TmRule[];
}

interface TmGrammar {
  scopeName: string;
  patterns: TmRule[];
  repository?: Record<string, TmRule>;
}

function collectRegexStrings(rule: TmRule, acc: string[]): void {
  if (rule.match) acc.push(rule.match);
  if (rule.begin) acc.push(rule.begin);
  if (rule.end) acc.push(rule.end);
  if (rule.patterns) {
    for (const child of rule.patterns) {
      collectRegexStrings(child, acc);
    }
  }
}

function loadReservedWordsCsv(): string[] {
  const csvPath = resolve(repoRoot, 'specs', 'reserved-words.csv');
  const lines = readFileSync(csvPath, 'utf8')
    .split(/\r?\n/)
    .map((ln) => ln.trim())
    .filter(Boolean);
  return lines.slice(1).map((ln) => ln.split(',')[0] ?? '').filter(Boolean);
}

test('NSX and nsx.toml TextMate grammars, language configs, and package schema bounds are valid', () => {
  const nsxGrammar = JSON.parse(
    readFileSync(resolve(extRoot, 'syntaxes', 'nsx.tmLanguage.json'), 'utf8'),
  ) as TmGrammar;
  const tomlGrammar = JSON.parse(
    readFileSync(resolve(extRoot, 'syntaxes', 'nsx-toml.tmLanguage.json'), 'utf8'),
  ) as TmGrammar;
  const langCfg = JSON.parse(
    readFileSync(resolve(extRoot, 'language-configuration.json'), 'utf8'),
  ) as Record<string, unknown>;
  const pkgJson = JSON.parse(
    readFileSync(resolve(extRoot, 'package.json'), 'utf8'),
  ) as Record<string, unknown>;

  assert.equal(nsxGrammar.scopeName, 'source.nsx');
  assert.equal(tomlGrammar.scopeName, 'source.nsx-toml');

  const props = (
    (pkgJson['contributes'] as Record<string, unknown>)['configuration'] as Record<
      string,
      unknown
    >
  )['properties'] as Record<string, Record<string, unknown>>;
  assert.equal(props['nsx.verify.bound']?.['minimum'], 1);
  assert.equal(props['nsx.verify.bound']?.['maximum'], 10000);

  const regexes: string[] = [];
  for (const r of nsxGrammar.patterns) collectRegexStrings(r, regexes);
  for (const r of Object.values(nsxGrammar.repository ?? {})) {
    collectRegexStrings(r, regexes);
  }
  for (const r of tomlGrammar.patterns) collectRegexStrings(r, regexes);

  assert.ok(regexes.length >= 25);
  for (const pattern of regexes) {
    assert.doesNotThrow(() => new RegExp(pattern, 'u'), `Invalid regex: ${pattern}`);
  }

  assert.deepEqual(langCfg['comments'], {
    lineComment: '//',
    blockComment: ['/*', '*/'],
  });
  const wordPattern = langCfg['wordPattern'] as string;
  assert.doesNotThrow(() => new RegExp(wordPattern, 'u'));
});

test('syntaxes/nsx.tmLanguage.json covers 100% of specs/reserved-words.csv (271 words)', () => {
  const reservedWords = loadReservedWordsCsv();
  assert.equal(reservedWords.length, 271);

  const nsxGrammar = JSON.parse(
    readFileSync(resolve(extRoot, 'syntaxes', 'nsx.tmLanguage.json'), 'utf8'),
  ) as TmGrammar;
  const kwRepo = nsxGrammar.repository?.['keywords']?.patterns ?? [];
  const kwRegexes = kwRepo
    .map((p) => (p.match ? new RegExp(`^${p.match}$`) : null))
    .filter((r): r is RegExp => r !== null);

  const missing = reservedWords.filter(
    (word) => !kwRegexes.some((rx) => rx.test(word)),
  );
  assert.deepEqual(
    missing,
    [],
    `Missing reserved words in TextMate grammar: ${missing.join(', ')}`,
  );
});

function compileRuleMatches(rules: readonly TmRule[] | undefined): RegExp[] {
  const out: RegExp[] = [];
  for (const rule of rules ?? []) {
    if (rule.match) {
      out.push(new RegExp(rule.match));
    }
  }
  return out;
}

function matchesEntireToken(patterns: readonly RegExp[], token: string): boolean {
  return patterns.some((rx) => {
    const m = rx.exec(token);
    return m !== null && m.index === 0 && m[0] === token;
  });
}

test('TextMate patterns match complete NSX hardware literals and do not misparse bit literals as single-quoted strings', () => {
  const nsxGrammar = JSON.parse(
    readFileSync(resolve(extRoot, 'syntaxes', 'nsx.tmLanguage.json'), 'utf8'),
  ) as TmGrammar;

  const numPatterns = compileRuleMatches(nsxGrammar.repository?.['numbers']?.patterns);
  const literals = [
    "8'hFF",
    "4'b1010",
    "4'bxz",
    "16'd42",
    "W'h3",
    "'h7F",
    "'0",
    "'z",
    '0x9A',
    '0b0011',
    '3.75',
    "8'",
    '42',
  ];
  for (const lit of literals) {
    assert.ok(
      matchesEntireToken(numPatterns, lit),
      `Expected full literal ${lit} to match NSX number patterns from index 0`,
    );
  }

  for (const rule of nsxGrammar.repository?.['strings']?.patterns ?? []) {
    if (rule.match) {
      assert.equal(new RegExp(rule.match).test("q = '0 | '1;"), false);
    }
    if (rule.begin) {
      assert.equal(new RegExp(rule.begin).test("q = '0 | '1;"), false);
      assert.equal(new RegExp(rule.begin).test('"hello\\n"'), true);
    }
  }

  const builtinPatterns = compileRuleMatches(nsxGrammar.repository?.['builtins']?.patterns);
  for (const fnName of [
    '_display',
    '_finish',
    '_readmemh',
    '$display',
    '$assert',
    'm_clock',
    'p_reset',
  ]) {
    assert.ok(
      matchesEntireToken(builtinPatterns, fnName),
      `Expected builtin/system task ${fnName} to match`,
    );
  }

  const attrBegin = nsxGrammar.repository?.['attributes']?.patterns?.[0]?.begin;
  assert.ok(attrBegin && new RegExp(attrBegin).test('#[top]'));
});
