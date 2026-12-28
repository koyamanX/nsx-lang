// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import test from 'node:test';
import {
  buildNsxCodeLensSpecs,
  parseNsxDeclarations,
} from '../src/codelens/parser.js';

const MULTI_MODULE_NSX = `
// module IgnoredInLineComment {
/* declare IgnoredInBlockComment simulation { } */
struct Packet {
    tag[2];
    payload[6];
};

declare HeaderOnly {
    input a[8];
    output y[8];
}

declare Counter interface {
    input clk;
    output cnt[4];
}
module Counter {
    wire msg_check;
    // Strings with keywords must not confuse the scanner:
    _display("module FakeInString { declare Fake2 simulation {");
    cnt = 4'h0;
}

declare CounterTb simulation {
    output ok;
}
module CounterTb {
    Counter dut;
    ok = 1'b1;
}
`;

test('parseNsxDeclarations extracts top-level declare/module items while ignoring comments and strings', () => {
  const decls = parseNsxDeclarations(MULTI_MODULE_NSX);
  assert.equal(decls.length, 5);

  assert.deepEqual(
    decls.map((d) => ({
      kind: d.kind,
      name: d.name,
      sim: d.isSimulation,
      iface: d.isInterface,
    })),
    [
      { kind: 'declare', name: 'HeaderOnly', sim: false, iface: false },
      { kind: 'declare', name: 'Counter', sim: false, iface: true },
      { kind: 'module', name: 'Counter', sim: false, iface: false },
      { kind: 'declare', name: 'CounterTb', sim: true, iface: false },
      { kind: 'module', name: 'CounterTb', sim: false, iface: false },
    ],
  );
});

test('parseNsxDeclarations skips single-line and multi-line #define replacement bodies while preserving #[...] attributes', () => {
  const src = [
    '#define OPEN {',
    '#define UNUSED module FakeOne { output z; }',
    '#define MULTI_LINE \\',
    '    declare FakeTwo simulation { \\',
    '        output bad; \\',
    '    } \\',
    '    module FakeTwo { \\',
    '        { \\',
    '    }',
    '#[top]',
    'declare Real {',
    '    input a;',
    '    output y;',
    '}',
    '#[inline] module Real {',
    '    y = a;',
    '}',
    '',
  ].join('\n');

  const decls = parseNsxDeclarations(src);
  assert.deepEqual(
    decls.map((d) => `${d.kind}:${d.name}`),
    ['declare:Real', 'module:Real'],
  );

  const lenses = buildNsxCodeLensSpecs(src, '/ws/src/real.nsx');
  assert.equal(lenses.length, 3);
  assert.ok(lenses.every((l) => l.moduleName === 'Real'));
});

test('buildNsxCodeLensSpecs generates Sim, Verify, Test, and Diagram lenses for hardware and simulation modules', () => {
  const lenses = buildNsxCodeLensSpecs(MULTI_MODULE_NSX, '/ws/src/counter.nsx');

  const byModule = new Map<string, string[]>();
  for (const lens of lenses) {
    const list = byModule.get(lens.moduleName) ?? [];
    list.push(`${lens.title} (${lens.command})`);
    byModule.set(lens.moduleName, list);
    assert.deepEqual(lens.arguments, ['/ws/src/counter.nsx', lens.moduleName]);
  }

  assert.deepEqual(byModule.get('HeaderOnly'), [
    '▶ Run Sim (nsx.runSim)',
    '✓ Verify (SMT) (nsx.runVerify)',
    '◈ Show Diagram (nsx.showDiagram)',
  ]);

  assert.deepEqual(byModule.get('Counter'), [
    '▶ Run Sim (nsx.runSim)',
    '✓ Verify (SMT) (nsx.runVerify)',
    '◈ Show Diagram (nsx.showDiagram)',
  ]);

  assert.deepEqual(byModule.get('CounterTb'), [
    '▶ Run Sim (nsx.runSim)',
    '▶ Run Test (nsx.runTest)',
    '◈ Show Diagram (nsx.showDiagram)',
  ]);
});
