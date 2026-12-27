// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import test from 'node:test';

import {
  WaveformViewportController,
  buildPresentedWaveform,
  formatWaveformValue,
  parseVcdWaveform,
  parseWaveform,
  renderWaveformSvg,
  type SimWaveformJson,
  type VerifyWaveformJson,
} from '../src/index.js';
import { findAllXmlNodes, parseStrictSvg } from './helpers/xml_dom.js';

const SIM_WAVE_JSON: SimWaveformJson = {
  schema_version: '1.0',
  module: 'PacketEngine',
  passed: true,
  stop_reason: 'max_cycles',
  cycles_executed: 4,
  num_samples: 4,
  clock: { name: 'm_clock', edge: 'rising' },
  reset: { name: 'p_reset', polarity: 'active-high' },
  signals: [
    { name: 'm_clock', display_name: 'm_clock', kind: 'clock', width: 1, values_bin: ['1', '1', '1', '1'] },
    { name: 'p_reset', display_name: 'p_reset', kind: 'reset', width: 1, values_bin: ['1', '0', '0', '0'] },
    { name: 'tri_bus', display_name: 'tri_bus', kind: 'inout', width: 8, values_bin: ['zzzzzzzz', '10100101', 'xxxxxxxx', '11111111'] },
    { name: '__out_tri_bus', display_name: '__out_tri_bus', kind: 'wire', width: 8, values_bin: ['zzzzzzzz', '10100101', 'xxxxxxxx', '11111111'] },
    { name: 'pkt__m__valid', display_name: 'pkt.valid', local_name: 'pkt.valid', scope: ['PacketEngine'], kind: 'reg', width: 1, values_bin: ['0', '1', '1', '0'] },
    { name: 'pkt__m__len', display_name: 'pkt.len', local_name: 'pkt.len', scope: ['PacketEngine'], kind: 'reg', width: 8, values_bin: ['00000000', '00000100', '11111111', '00001000'] },
    { name: 'pkt__m__payload', display_name: 'pkt.payload', local_name: 'pkt.payload', scope: ['PacketEngine'], kind: 'reg', width: 16, values_bin: ['0000000000000000', '0001001000110100', '1010101111001101', 'xxxxxxxxxxxxxxxx'] },
    {
      name: '__nsx_ctl_0_r',
      display_name: '__fsm_0',
      local_name: '__nsx_ctl_0_r',
      scope: ['PacketEngine'],
      kind: 'fsm',
      width: 2,
      fsm_enum: ['IDLE', 'EXEC', 'DONE'],
      values_bin: ['00', '01', '01', '10'],
      state_names: ['IDLE', 'EXEC', 'EXEC', 'DONE'],
    },
    {
      name: '__nsx_ctl_1_r',
      display_name: '__proc_p_send_active',
      local_name: '__nsx_ctl_1_r',
      scope: ['PacketEngine'],
      kind: 'control',
      width: 1,
      is_control: true,
      control_kind: 'proc_state',
      values_bin: ['0', '1', '1', '0'],
      fired_cycles: [1, 2],
    },
    {
      name: '__nsx_ctl_2_w',
      display_name: '__seq_while_act0',
      local_name: '__nsx_ctl_2_w',
      scope: ['PacketEngine'],
      kind: 'control',
      width: 1,
      is_control: true,
      control_kind: 'seq_proc_ctrl',
      values_bin: ['0', '0', '1', '0'],
    },
    {
      name: 'packed_hdr',
      display_name: 'packed_hdr',
      kind: 'wire',
      width: 12,
      values_bin: ['000000000000', '101011110011', '111100001111', '000100100011'],
    },
  ],
};

test('formatWaveformValue supports all 5 radices (bin, udec, sdec, hex, enum), 64-bit+ BigInt buses, and 4-state X/Z', () => {
  assert.equal(formatWaveformValue('10100101', 8, 'hex'), '0xA5');
  assert.equal(formatWaveformValue('10100101', 8, 'udec'), '165');
  assert.equal(formatWaveformValue('10100101', 8, 'sdec'), '-91');
  assert.equal(formatWaveformValue('11111111', 8, 'sdec'), '-1');
  assert.equal(formatWaveformValue('10100101', 8, 'bin'), '0b10100101');
  assert.equal(formatWaveformValue('01', 2, 'enum', { enumLabels: ['IDLE', 'EXEC', 'DONE'] }), 'EXEC');

  // 4-state X & Z handling
  assert.equal(formatWaveformValue('xxxxxxxx', 8, 'hex'), 'X');
  assert.equal(formatWaveformValue('1010xxxx', 8, 'hex'), '0xAX');
  assert.equal(formatWaveformValue('1010xxxx', 8, 'udec'), 'X');
  assert.equal(formatWaveformValue('zzzzzzzz', 8, 'hex'), 'Z');
  assert.equal(formatWaveformValue('1010zzzz', 8, 'sdec'), 'Z');
  assert.equal(formatWaveformValue('xx', 2, 'enum', { enumLabels: ['IDLE', 'EXEC'] }), 'X');

  // 64-bit BigInt accuracy
  const wide64 = '1'.repeat(64);
  assert.equal(formatWaveformValue(wide64, 64, 'udec'), '18446744073709551615');
  assert.equal(formatWaveformValue(wide64, 64, 'sdec'), '-1');
});

test('NSX sim waveform presentation demangles shadow wires, expands lowered & slice structs, decodes FSM states, and renders 4-state SVG with dual cursors', () => {
  const parsed = parseWaveform(SIM_WAVE_JSON);
  const model = buildPresentedWaveform(parsed, {
    structs: [
      {
        signal: 'packed_hdr',
        members: [
          { name: 'tag', msb: 11, lsb: 8 },
          { name: 'offset', msb: 7, lsb: 0, signed: true },
        ],
      },
    ],
  });

  const logicalNames = model.rows.map((r) => r.logicalName);
  // Shadow `__out_tri_bus` deduplicated and low-level `__seq_while_act0` hidden from user signal rows
  assert.ok(logicalNames.includes('tri_bus'));
  assert.equal(logicalNames.filter((n) => n === 'tri_bus').length, 1);
  assert.ok(!logicalNames.some((n) => n.includes('__seq_while_act0')));
  assert.equal(model.hiddenControlRows.length, 1);

  // Lowered NSX `__m__` struct grouped under collapsible `pkt` parent row
  const pktParent = model.rowsById['struct:pkt'];
  assert.ok(pktParent);
  assert.equal(pktParent.kind, 'struct');
  assert.equal(pktParent.isCollapsible, true);
  assert.equal(pktParent.width, 25);
  assert.deepEqual(pktParent.childRowIds, ['sig:pkt.valid', 'sig:pkt.len', 'sig:pkt.payload']);

  // Packed vector `StructDescriptor` sliced into `.tag` and `.offset`
  const hdrTag = model.rowsById['sig:packed_hdr.tag']!;
  const hdrOffset = model.rowsById['sig:packed_hdr.offset']!;
  assert.equal(hdrTag.cycleBinValues[1], '1010');
  assert.equal(formatWaveformValue(hdrOffset.cycleBinValues[1]!, 8, 'sdec'), '-13');

  // FSM & proc_name presentation
  const fsmRow = model.rows.find((r) => r.kind === 'fsm')!;
  assert.equal(fsmRow.defaultRadix, 'enum');
  const procRow = model.rows.find((r) => r.kind === 'proc')!;
  assert.equal(procRow.procName, 'p_send');
  assert.deepEqual(procRow.activeCycles, [1, 2]);

  // Dual cursors, delta measurement, radix toggle, struct collapse, and strict SVG verification
  const ctrl = new WaveformViewportController({ initialCycle: 1, secondaryCycle: 3 });
  assert.deepEqual(ctrl.getCursorDelta(), { cycleA: 1, cycleB: 3, delta: 2 });

  const svgExpanded = renderWaveformSvg(model, ctrl);
  const rootExpanded = parseStrictSvg(svgExpanded);
  assert.equal(rootExpanded.attrs['data-waveform-format'], 'nsx-sim-json');

  const xNodes = findAllXmlNodes(rootExpanded, (n) => n.attrs['data-state'] === 'x');
  const zNodes = findAllXmlNodes(rootExpanded, (n) => n.attrs['data-state'] === 'z');
  const procActiveRects = findAllXmlNodes(rootExpanded, (n) => n.attrs['data-proc-active'] === 'true');
  assert.ok(xNodes.length >= 2, 'Expected 4-state X polygons/boxes');
  assert.ok(zNodes.length >= 1, 'Expected 4-state Z mid-rail line');
  assert.ok(procActiveRects.length >= 1, 'Expected active proc_name timeline pulse');
  assert.ok(svgExpanded.includes('IDLE'));
  assert.ok(svgExpanded.includes('EXEC'));
  assert.ok(svgExpanded.includes('DONE'));
  assert.ok(svgExpanded.includes('Δ = 2'));

  // Collapse `pkt` struct and toggle FSM radix from `enum` -> `hex`
  ctrl.toggleRowExpanded('struct:pkt');
  assert.equal(ctrl.getVisibleRows(model).some((r) => r.id === 'sig:pkt.payload'), false);
  const nextRadix = ctrl.cycleRowRadix(fsmRow);
  assert.equal(nextRadix, 'hex');
  const svgCollapsed = renderWaveformSvg(model, ctrl);
  parseStrictSvg(svgCollapsed);
  assert.ok(!svgCollapsed.includes('id="sig:pkt.payload"'));
});

test('NSX verify counterexample JSON loads post-edge conflict X states and memory write ports cleanly', () => {
  const verifyCex: VerifyWaveformJson = {
    schema_version: '1.0',
    module: 'HazardMod',
    overall_status: 'violated',
    violation_cycle: 1,
    violated_property: {
      kind: 'fsm_transition_conflict',
      req_id: 'NSX-4.3-015',
      code: 'E5002',
      target: 'FSM',
      description: 'simultaneous conflicting goto transitions',
      violation_cycle: 1,
      primary_loc: { file: 'hazard.nsx', line: 18, column: 9 },
    },
    num_cycles: 2,
    clock: { name: 'm_clock', edge: 'rising' },
    reset: { name: 'p_reset', polarity: 'active-high' },
    signals: [
      { name: 'm_clock', display_name: 'm_clock', kind: 'clock', width: 1, values_bin: ['1', '1'] },
      {
        name: '__nsx_ctl_0_r',
        display_name: 'FSM',
        kind: 'fsm',
        width: 2,
        values_bin: ['00', '01'],
        state_names: ['IDLE', 'EXEC'],
        post_edge_bin: 'xx',
        post_edge_state: 'X',
      },
    ],
    memory_writes: [
      {
        cycle: 1,
        write_index: 0,
        memory: 'ram',
        addr_width: 4,
        data_width: 8,
        addr_bin: '0011',
        data_bin: '10101010',
      },
    ],
  };

  const parsed = parseWaveform(verifyCex);
  assert.equal(parsed.format, 'nsx-verify-json');
  assert.equal(parsed.numCycles, 3, 'Post-edge conflict observation adds cycle 2');
  const model = buildPresentedWaveform(parsed);
  const fsmRow = model.rows.find((r) => r.kind === 'fsm')!;
  assert.equal(fsmRow.cycleBinValues[2], 'xx');
  assert.equal(fsmRow.cycleStateNames[2], 'X');

  const svg = renderWaveformSvg(model, new WaveformViewportController({ initialCycle: 2 }));
  const root = parseStrictSvg(svg);
  const violationMarkers = findAllXmlNodes(root, (n) => n.attrs['data-violation-cycle'] === '1');
  assert.equal(violationMarkers.length, 1);
});

test('IEEE 1364 VCD parser handles nested scopes, _state string tracks, left-extension (bx/bz/b1), and half-cycle clock falls', () => {
  const vcdText = `
$date
   NSX 4-State Cycle Simulation
$end
$version
   NSXSim 1.0
$end
$timescale 1ns $end
$scope module VcdTop $end
$var wire 1 ! m_clock $end
$var wire 8 " bus_a [7:0] $end
$var reg 2 # __nsx_ctl_0_r [1:0] $end
$var string 1 $ __nsx_ctl_0_r_state $end
$scope module u0 $end
$var wire 4 % sub_q [3:0] $end
$upscope $end
$upscope $end
$enddefinitions $end
#0
$dumpvars
1!
bz "
b0 #
sIDLE $
b1 %
$end
#5
0!
#10
1!
b10100101 "
b1 #
sEXEC $
bx %
#15
0!
#20
`;

  const parsed = parseVcdWaveform(vcdText);
  assert.equal(parsed.format, 'vcd');
  assert.equal(parsed.moduleName, 'VcdTop');
  assert.equal(parsed.numCycles, 2, 'Half-cycle #5/#15 clock falls and empty trailing #20 collapsed cleanly');
  assert.deepEqual(parsed.timestamps, [0, 10]);

  const model = buildPresentedWaveform(parsed);
  const busA = model.rowsById['sig:bus_a']!;
  assert.equal(busA.cycleBinValues[0], 'zzzzzzzz');
  assert.equal(busA.cycleBinValues[1], '10100101');

  const subQ = model.rowsById['sig:u0.sub_q']!;
  assert.equal(subQ.cycleBinValues[0], '0001');
  assert.equal(subQ.cycleBinValues[1], 'xxxx');

  const fsmRow = model.rows.find((r) => r.kind === 'fsm')!;
  assert.ok(fsmRow);
  assert.deepEqual(fsmRow.cycleStateNames, ['IDLE', 'EXEC']);
});

test('Waveform edge cases: 1-cycle scroll bound, falling-edge VCD clock collapsing, uncollapsed VCD clock geometry, shadow order deduplication, scoped localName isolation, and ParsedWaveform JSON validation', () => {
  // 1. One-cycle scroll bound clamps to 0
  const oneCycleCtrl = new WaveformViewportController();
  assert.equal(oneCycleCtrl.setScrollCycleOffset(4, 1), 0);
  assert.equal(oneCycleCtrl.getScrollCycleOffset(), 0);

  // 2. Falling-edge VCD clock: active value is 0 (timestamps 0, 10, 20), idle value is 1 (timestamps 5, 15)
  const fallingClockVcd = `
$timescale 1ns $end
$scope module NegClkTop $end
$var wire 1 ! m_clock $end
$var wire 4 " count [3:0] $end
$upscope $end
$enddefinitions $end
#0
$dumpvars
0!
b0001 "
$end
#5
1!
#10
0!
b0010 "
#15
1!
#20
0!
#25
1!
`;
  const collapsedFalling = parseVcdWaveform(fallingClockVcd);
  assert.equal(collapsedFalling.clockRisingEdge, false);
  assert.equal(collapsedFalling.numCycles, 3, 'Active falling-edge steps at #0, #10, and data-unchanged #20 must all be preserved while idle #5/#15/#25 collapse');
  assert.deepEqual(collapsedFalling.timestamps, [0, 10, 20]);
  const fallingModel = buildPresentedWaveform(collapsedFalling);
  assert.deepEqual(fallingModel.rowsById['sig:count']!.cycleBinValues, ['0001', '0010', '0010']);

  // 3. Uncollapsed VCD clock renders recorded one-bit transitions instead of 1 full period per sample
  const uncollapsed = parseVcdWaveform(
    `
$timescale 1ns $end
$scope module RawVcd $end
$var wire 1 ! clk $end
$upscope $end
$enddefinitions $end
#0
$dumpvars
1!
$end
#5
0!
#10
1!
#15
0!
`,
    { collapseHalfCycleClock: false },
  );
  assert.equal(uncollapsed.samplingMode, 'edge');
  assert.equal(uncollapsed.numCycles, 4);
  const uncollapsedModel = buildPresentedWaveform(uncollapsed);
  const uncollapsedSvgAtC1 = renderWaveformSvg(
    uncollapsedModel,
    new WaveformViewportController({ initialCycle: 1 }),
  );
  const uncollapsedRoot = parseStrictSvg(uncollapsedSvgAtC1);
  // Recorded 1-bit high fill rects appear only on the 2 high samples (C0 and C2), not synthesized periods
  const highFillRects = findAllXmlNodes(
    uncollapsedRoot,
    (n) => n.tag === 'rect' && n.attrs['class'] === 'nsx-wave-step-high-fill',
  );
  assert.equal(highFillRects.length, 2);
  const cursorReadout = findAllXmlNodes(
    uncollapsedRoot,
    (n) => n.attrs['data-cursor-value'] !== undefined,
  )[0]!;
  assert.equal(cursorReadout.attrs['data-cursor-value'], '0');

  // 4. Shadow `__out_tri_bus` declared BEFORE canonical `tri_bus`, plus scoped `u0.q` vs top-level `q` in debugMap
  const shadowFirstVcd = `
$timescale 1ns $end
$scope module ScopeMod $end
$var wire 8 ! __out_tri_bus [7:0] $end
$var wire 8 " tri_bus [7:0] $end
$var wire 4 # q [3:0] $end
$scope module u0 $end
$var wire 4 $ q [3:0] $end
$upscope $end
$upscope $end
$enddefinitions $end
#0
$dumpvars
b10100101 !
b10100101 "
b0011 #
b1100 $
$end
`;
  const shadowModel = buildPresentedWaveform(parseVcdWaveform(shadowFirstVcd), {
    debugMap: {
      module: 'ScopeMod',
      ports: [
        { name: 'tri_bus', sv_name: 'tri_bus', dir: 'inout', width: 8 },
        {
          name: 'q',
          sv_name: 'q',
          dir: 'output',
          width: 4,
          loc: { file: '/rtl/scope_mod.nsx', line: 9, column: 3 },
        },
      ],
    },
  });
  assert.equal(
    shadowModel.rows.filter((r) => r.logicalName === 'tri_bus').length,
    1,
    '__out_tri_bus declared before tri_bus must still deduplicate to a single row',
  );
  assert.equal(shadowModel.rowsById['sig:tri_bus']!.kind, 'inout');
  assert.ok(shadowModel.rowsById['sig:q']);
  assert.ok(shadowModel.rowsById['sig:u0.q']);
  assert.equal(shadowModel.rowsById['sig:q']!.loc?.line, 9);
  assert.equal(shadowModel.rowsById['sig:u0.q']!.loc, undefined);
  parseStrictSvg(renderWaveformSvg(shadowModel));

  // 5. Crafted ParsedWaveform JSON with non-numeric numCycles or timestamps must be rejected
  assert.throws(
    () =>
      parseWaveform(
        JSON.stringify({
          format: 'vcd',
          moduleName: 'Evil',
          numCycles: '1" onload="alert(1)',
          timestamps: [0],
          timescale: '1ns',
          tracks: [],
        }),
      ),
    /numCycles/,
  );
  assert.throws(
    () =>
      parseWaveform(
        JSON.stringify({
          format: 'vcd',
          moduleName: 'Evil',
          numCycles: 1,
          timestamps: ['0</text><script>alert(1)</script>'],
          timescale: '1ns',
          tracks: [],
        }),
      ),
    /timestamps/,
  );

  // Valid serialized ParsedWaveform round-trips cleanly
  const roundTripped = parseWaveform(JSON.stringify(collapsedFalling));
  assert.equal(roundTripped.numCycles, 3);
  assert.deepEqual(roundTripped.timestamps, [0, 10, 20]);
});
