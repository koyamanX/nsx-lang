#!/usr/bin/env node
// SPDX-License-Identifier: Apache-2.0
import assert from "node:assert/strict";
import fs from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const repoRoot = path.resolve(__dirname, "..", "..");

const wasmJsArg =
  process.argv[2] ?? path.join(repoRoot, "build-wasm", "nsx_frontend.js");
const wasmJsPath = path.resolve(wasmJsArg);
assert.ok(fs.existsSync(wasmJsPath), `Missing Wasm JS loader: ${wasmJsPath}`);

const require = createRequire(import.meta.url);
const loadedFactory = require(wasmJsPath);
const createNsxFrontendModule = loadedFactory.default ?? loadedFactory;
const nsx = await createNsxFrontendModule();

const defaultRepoVersion = fs
  .readFileSync(path.join(repoRoot, "VERSION"), "utf8")
  .split(/\r?\n/)[0]
  .trim();
const expectedWasmVersion =
  (process.env.NSX_EXPECTED_VERSION ?? "").trim() || defaultRepoVersion;
assert.equal(nsx.version(), expectedWasmVersion);

// 1. In-memory parse, width inference (>64-bit literals, parameter overrides,
//    FSM synthesis, IEEE-754 real constant folding), and CoreIR JSON output.
const complexDesign = `
struct Fp64 { sign[1]; exp[11]; frac[52]; };
declare Child {
    param_int W = 64;
    input din[W];
    output dout[W];
}
module Child {
    dout = din ^ 128'hFEDCBA98765432100123456789ABCDEF;
}
declare Top {
    input go;
    input x[128];
    output y[128];
    output fpBits[64];
}
module Top {
    Child u(W=128);
    Fp64 reg rFp = (-1.5 * 2.0);
    reg acc[128] = 128'd0;
    state_name IDLE, RUN;
    first_state IDLE;
    u.din = x;
    y = acc;
    fpBits = rFp;
    state IDLE {
        if (go) {
            acc := u.dout;
            goto RUN;
        }
    }
    state RUN {
        acc := acc + 128'd1;
        goto IDLE;
    }
}
`;

const okRes = nsx.compileSource(
  "complex.nsx",
  complexDesign,
  JSON.stringify({ top: "Top", target: "synth" }),
);
assert.equal(okRes.ok, true, `Expected compile success: ${okRes.diagnosticsJson}`);
assert.equal(okRes.selectedModule, "Top");
assert.deepEqual(JSON.parse(okRes.diagnosticsJson), []);

const coreIr = JSON.parse(okRes.coreIrJson);
assert.equal(coreIr.schema_version, "1.0");
assert.equal(coreIr.module, "Top");
const portMap = new Map(coreIr.ports.map((p) => [p.name, p]));
assert.deepEqual(
  { dir: portMap.get("x").dir, width: portMap.get("x").width },
  { dir: "input", width: 128 },
);
assert.deepEqual(
  { dir: portMap.get("y").dir, width: portMap.get("y").width },
  { dir: "output", width: 128 },
);
const regMap = new Map(coreIr.registers.map((r) => [r.name, r]));
assert.equal(regMap.get("rFp__m__sign").init_hex, "1");
assert.equal(regMap.get("rFp__m__exp").init_hex, "400");
assert.equal(regMap.get("rFp__m__frac").init_hex, "8000000000000");

const progIr = JSON.parse(okRes.programCoreIrJson);
assert.equal(progIr.modules.length, 2);

// 2. Multi-file virtual workspace with #include and _readmemh in MEMFS.
const wsFiles = {
  "defs.h": "#define DATA_W 16\n",
  "rom.mem": "1234 ABCD 00FF 8001\n",
  "leaf.nsx":
    '#include "defs.h"\ndeclare Leaf { input a[DATA_W]; output b[DATA_W]; }\nmodule Leaf { b = a + 16\'h0001; }\n',
  "top.nsx":
    '#include "defs.h"\ndeclare WsTop simulation { input idx[2]; output out[DATA_W]; }\nmodule WsTop {\n  mem rom[4][DATA_W];\n  Leaf u;\n  _init { _readmemh("rom.mem", rom); }\n  u.a = rom[idx];\n  out = u.b;\n}\n',
};
// Inject explicit UTF-16 surrogate pair escape (\ud83d\ude00) in JSON text to
// verify 4-byte UTF-8 surrogate decoding in the Wasm JSON cursor.
const wsFilesJson = JSON.stringify(wsFiles).replace(
  '#define DATA_W 16\\n',
  '// \\ud83d\\ude00 emoji comment\\n#define DATA_W 16\\n',
);
const wsRes = nsx.compileWorkspace(
  wsFilesJson,
  JSON.stringify(["leaf.nsx", "top.nsx"]),
  JSON.stringify({ top: "WsTop", target: "sim", defines: { EXTRA_TAG: "1" } }),
);
assert.equal(wsRes.ok, true, `Workspace compile failed: ${wsRes.errorMessage} ${wsRes.diagnosticsJson}`);
const wsCore = JSON.parse(wsRes.coreIrJson);
assert.equal(wsCore.module, "WsTop");
assert.equal(wsCore.memories.length, 1);
assert.deepEqual(wsCore.memories[0].init_hex, ["1234", "ABCD", "FF", "8001"]);

// Trailing characters after top-level JSON documents must be rejected.
assert.equal(nsx.compileSource("x.nsx", complexDesign, "{} trailing").ok, false);
assert.equal(
  nsx.compileWorkspace('{"a.nsx":""} trailing', '["a.nsx"]', "{}").ok,
  false,
);
assert.equal(
  nsx.compileWorkspace('{"a.nsx":""}', '["a.nsx"] trailing', "{}").ok,
  false,
);

// 3. Diagnostics JSON verification (lex + sema errors with accurate locations).
const badLoopSrc =
  "declare Loop { output y[8]; }\n" +
  "module Loop {\n" +
  "  wire a[8], b[8];\n" +
  "  a = b;\n" +
  "  b = a;\n" +
  "  y = a;\n" +
  "}\n";
const errRes = nsx.compileSource("loop.nsx", badLoopSrc, "{}");
assert.equal(errRes.ok, false);
assert.equal(errRes.coreIrJson, "");
const diags = JSON.parse(errRes.diagnosticsJson);
assert.ok(diags.length >= 1);
assert.ok(diags.some((d) => d.code === "E4030" && d.stage === "sema" && d.file === "loop.nsx"));

// 4. NSL compatibility mode (--compat=nsl allows non-NSL SystemVerilog keywords like 'do').
const nslCompatSrc =
  "declare Compat { input do[4]; output y[4]; }\nmodule Compat { y = do; }\n";
const strictReject = nsx.compileSource("compat.nsl", nslCompatSrc, JSON.stringify({ compat: "strict" }));
assert.equal(strictReject.ok, false);
const nslAccept = nsx.compileSource("compat.nsl", nslCompatSrc, JSON.stringify({ compat: "nsl" }));
assert.equal(nslAccept.ok, true);

// 5. Formatter preservation and idempotence in Wasm.
const messy =
  '#include "defs.h"\n// header comment\ndeclare F{input a[8],b[4];output y[8];}\nmodule F{y=8\'{b,4\'hA}+a;}\n';
const fmtOnce = nsx.formatSource(messy);
const fmtTwice = nsx.formatSource(fmtOnce);
assert.ok(fmtOnce.length > 0);
assert.equal(fmtOnce, fmtTwice);
assert.ok(fmtOnce.includes('#include "defs.h"'));
assert.ok(fmtOnce.includes("// header comment"));
assert.ok(fmtOnce.includes("8'{ b, 4'hA }"));

// 6. Static linter (NSXLint W5001..W5005) in Wasm via lintSource & lintWorkspace.
const cleanLintDesign = `
declare CleanFsm {
  input go, din[8];
  output dout[8];
}
module CleanFsm {
  reg acc[8] = 8'd0;
  state_name IDLE, RUN;
  first_state IDLE;
  dout = acc;
  state IDLE {
    if (go) {
      acc := din;
      goto RUN;
    }
  }
  state RUN {
    acc := acc + 8'd1;
    goto IDLE;
  }
}
`;
const cleanLintRes = nsx.lintSource("clean_fsm.nsx", cleanLintDesign, "{}");
assert.equal(cleanLintRes.ok, true);
assert.deepEqual(JSON.parse(cleanLintRes.diagnosticsJson), []);

const warnLintSrc = `
declare CombCell interface { input a[4]; output y[4]; }
declare LintWasm {
  input x[8], go;
  output y[4], open_y;
}
module LintWasm {
  CombCell c1, c2;
  wire unused_w;
  state_name IDLE, DONE, ORPHAN;
  c1.a = c2.y;
  c2.a = c1.y;
  y = x + { 4'd0, c1.y };
  state IDLE { if (go) goto DONE; }
  state DONE {}
  state ORPHAN { goto IDLE; }
}
`;
const warnLintRes = nsx.lintSource("lint_wasm.nsx", warnLintSrc, "{}");
assert.equal(warnLintRes.ok, true);
const lintDiags = JSON.parse(warnLintRes.diagnosticsJson);
const lintCodes = new Set(lintDiags.map((d) => d.code));
for (const code of ["W5001", "W5002", "W5003", "W5004", "W5005"]) {
  assert.ok(lintCodes.has(code), `Expected ${code} in Wasm lintSource diagnostics: ${warnLintRes.diagnosticsJson}`);
}
assert.ok(lintDiags.every((d) => d.stage === "lint" && d.severity === "warning"));

// 7. Smoke check real compliance cases from specs/compliance/cases.
const accCasePath = path.join(
  repoRoot,
  "specs/compliance/cases/syntax/statements/main-book-Acc.nsx",
);
if (fs.existsSync(accCasePath)) {
  const accSrc = fs.readFileSync(accCasePath, "utf8");
  const accRes = nsx.compileSource("main-book-Acc.nsx", accSrc, JSON.stringify({ checkOnly: true }));
  assert.equal(accRes.ok, true);
  const accCore = JSON.parse(accRes.coreIrJson);
  assert.equal(accCore.module, "Acc");
}

// 7. Bitwuzla C++ static link + CoreIR -> QF_ABV SMT-LIB2 encoder in Wasm.
const smtRes = nsx.emitSmt2Source(
  "complex.nsx",
  complexDesign,
  3,
  JSON.stringify({ top: "Top", target: "synth" }),
);
assert.equal(smtRes.ok, true, `Wasm SMT encode failed: ${smtRes.errorMessage}`);
assert.equal(smtRes.selectedModule, "Top");
assert.ok(smtRes.smt2.includes("(set-logic QF_ABV)"));
assert.ok(smtRes.smt2.includes("(_ BitVec 128)"));
assert.ok(smtRes.smt2.includes("c3_reg_acc"));
const badWasmBound = nsx.emitSmt2Source("complex.nsx", complexDesign, 20000, "{}");
assert.equal(badWasmBound.ok, false);
assert.ok(badWasmBound.errorMessage.includes("exceeds maximum"));

// 8. Implicit safety BMC + k-induction (--prove) verification in Wasm.
const provedRes = nsx.verifySource(
  "complex.nsx",
  complexDesign,
  5,
  true,
  JSON.stringify({ top: "Top", target: "synth" }),
);
assert.equal(provedRes.ok, true);
assert.equal(provedRes.passed, true);
assert.equal(provedRes.overallStatus, "PROVED");

const conflictSrc = `
declare BadReg {
    input c1, c2;
    output y[4];
}
module BadReg {
    reg r[4] = 4'd0;
    if (c1) r := 4'd1;
    if (c2) r := 4'd2;
    y = r;
}
`;
const badVerifyRes = nsx.verifySource("bad_reg.nsx", conflictSrc, 5, false, "{}");
assert.equal(badVerifyRes.ok, true);
assert.equal(badVerifyRes.passed, false);
assert.equal(badVerifyRes.overallStatus, "VIOLATED");
const badReport = JSON.parse(badVerifyRes.reportJson);
assert.ok(
  badReport.properties.some(
    (p) => p.req_id === "NSX-3.2-018" && p.status === "SAT" && p.violation_cycle === 0,
  ),
);
const expectedVcdBlock = `$version\n   NSX Verify ${expectedWasmVersion}\n$end\n`;
assert.ok(badVerifyRes.vcd.includes(expectedVcdBlock));
assert.ok(badVerifyRes.vcd.includes("$timescale 1ns $end"));
assert.ok(badVerifyRes.vcd.includes("$dumpvars"));
assert.ok(badVerifyRes.vcd.includes("bxxxx "));
const badWave = JSON.parse(badVerifyRes.waveformJson);
assert.equal(badWave.schema_version, "1.0");
assert.equal(badWave.violation_cycle, 0);
assert.equal(badWave.violated_property.req_id, "NSX-3.2-018");

// 9. Extended Wasm verifySource matrix: V6002..V6005, INCONCLUSIVE (V6000),
//    optionsJson (compat + active-low + falling), and compile-error handling.
const wasmViolationCases = [
  [
    "bad_fsm.nsx",
    "declare F { input a, b; output y[2]; }\n" +
      "module F { state_name S0, S1, S2; first_state S0; y = 2'd0;\n" +
      "  state S0 { any { a: goto S1; b: goto S2; } }\n" +
      "  state S1 { goto S0; }\n  state S2 { goto S0; }\n}\n",
    "V6002",
    "NSX-4.3-015",
    "sX ",
  ],
  [
    "bad_mem_wr.nsx",
    "declare M { input w1, w2, a[2], d[4]; output y[4]; }\n" +
      "module M { mem m[4][4]; if (w1) m[a] := d; if (w2) m[a] := d; y = m[2'd0]; }\n",
    "V6003",
    "NSX-5.3-031",
    "bxxxx ",
  ],
  [
    "bad_oob.nsx",
    "declare O { input idx[3]; output y[4]; }\n" +
      "module O { mem rom[5][4]; y = rom[idx]; }\n",
    "V6004",
    "NSX-1.4-021",
    "_oob_read",
  ],
  [
    "bad_drv.nsx",
    "declare D { input c1, c2, a[4], b[4]; output y[4]; }\n" +
      "module D { if (c1) y = a; if (c2) y = b; }\n",
    "V6005",
    "NSX-5.3-017",
    "bxxxx ",
  ],
];

for (const [fname, src, code, reqId, vcdToken] of wasmViolationCases) {
  const vr = nsx.verifySource(fname, src, 3, false, "{}");
  assert.equal(vr.ok, true, `Expected verifySource ok for ${fname}: ${vr.errorMessage}`);
  assert.equal(vr.passed, false);
  assert.equal(vr.overallStatus, "VIOLATED");
  const rep = JSON.parse(vr.reportJson);
  assert.ok(rep.properties.some((p) => p.code === code && p.req_id === reqId && p.status === "SAT"));
  assert.ok(JSON.parse(vr.diagnosticsJson).some((d) => d.code === code));
  assert.ok(vr.vcd.includes(vcdToken), `Expected '${vcdToken}' in VCD for ${code}`);
}

const pipe4Src =
  "declare Pipe4 { input din[3]; output y[4]; }\n" +
  "module Pipe4 {\n" +
  "  mem tbl[5][4];\n" +
  "  reg s0[3] = 3'd0, s1[3] = 3'd0, s2[3] = 3'd0, s3[3] = 3'd0;\n" +
  "  s0 := if (din < 3'd5) din else 3'd0;\n" +
  "  s1 := s0; s2 := s1; s3 := s2;\n" +
  "  y = tbl[s3];\n" +
  "}\n";
const incRes = nsx.verifySource("pipe4.nsx", pipe4Src, 3, true, "{}");
assert.equal(incRes.ok, true);
assert.equal(incRes.passed, false);
assert.equal(incRes.overallStatus, "INCONCLUSIVE");
assert.equal(incRes.vcd, "");
assert.ok(JSON.parse(incRes.diagnosticsJson).some((d) => d.code === "V6000" && d.severity === "warning"));

const pipeProved = nsx.verifySource("pipe4.nsx", pipe4Src, 4, true, "{}");
assert.equal(pipeProved.ok, true);
assert.equal(pipeProved.passed, true);
assert.equal(pipeProved.overallStatus, "PROVED");

const compatOptSrc =
  "declare CompatVerify { input do, x[8]; output y[8]; }\n" +
  "module CompatVerify {\n" +
  "  reg a[4] = 4'd0, b[4] = 4'd0;\n" +
  "  if (do) { .{a, b} := x; }\n" +
  "  y = {a, b};\n" +
  "}\n";
const compatProved = nsx.verifySource(
  "compat_verify.nsl",
  compatOptSrc,
  3,
  true,
  JSON.stringify({ compat: "nsl", resetPolarity: "active-low", clockEdge: "falling" }),
);
assert.equal(compatProved.ok, true, compatProved.diagnosticsJson);
assert.equal(compatProved.passed, true);
assert.equal(compatProved.overallStatus, "PROVED");

const compileFailVerify = nsx.verifySource(
  "broken.nsx",
  "declare B { output y[4]; }\nmodule B { y = missing_sig; }\n",
  2,
  false,
  "{}",
);
assert.equal(compileFailVerify.ok, false);
assert.equal(compileFailVerify.passed, false);
assert.ok(JSON.parse(compileFailVerify.diagnosticsJson).length >= 1);

// 10. CoreIR-native 4-state cycle simulator (NSXSim) in Wasm.
const wasmSimSrc = `
declare WasmSimTb simulation {
  output q[4];
}
module WasmSimTb {
  reg cnt[4] = 4'd2;
  q = cnt;
  _init {
    seq {
      { cnt := cnt + 4'd3; _display("c0=%0d", cnt); }
      { _display("c1=%0d", cnt); _finish("WASM_SIM_OK"); }
    }
  }
}
`;
const simWasmRes = nsx.simulateSource("sim_tb.nsx", wasmSimSrc, 20, "", "{}");
assert.equal(simWasmRes.ok, true, simWasmRes.errorMessage);
assert.equal(simWasmRes.passed, true);
assert.equal(simWasmRes.stopReason, "finish");
assert.ok(simWasmRes.stdoutText.includes("c0=2"));
assert.ok(simWasmRes.stdoutText.includes("c1=5"));
assert.ok(simWasmRes.stdoutText.includes("WASM_SIM_OK"));
assert.ok(simWasmRes.vcd.includes("$scope module WasmSimTb $end"));
assert.equal(JSON.parse(simWasmRes.waveformJson).schema_version, "1.0");
const badWasmSimCycles = nsx.simulateSource("sim_tb.nsx", wasmSimSrc, 200000, "", "{}");
assert.equal(badWasmSimCycles.ok, false);
assert.ok(badWasmSimCycles.errorMessage.includes("exceeds maximum"));

const wasmRound2Src = `
declare WasmRound2 {
  input en;
  input a[4];
  input sh[2];
  input v[16];
  output q_reg[4], q_shl[4], q_shr[4];
}
module WasmRound2 {
  reg r[4];
  if (en) r := a;
  q_reg = r;
  q_shl = a << sh;
  q_shr = a >> sh;
  _monitor("mc=%c", v);
}
`;
const wasmRound2Stim = [
  "drive en=0 a=4'b00x1 sh=2'd1 v=16'h0041",
  "drive m_clock=0",
  "drive m_clock=1",
  "sample q_reg q_shl",
  "drive a=4'b0z10 v=16'h0141",
  "sample q_shr",
  "reset_on",
  "drive en=1 a=4'd9 m_clock=0",
  "drive m_clock=1",
  "sample q_reg",
  "drive m_clock=0",
  "drive m_clock=1",
].join("\n");
const wasmRound2Res = nsx.simulateSource(
  "round2.nsx",
  wasmRound2Src,
  2,
  wasmRound2Stim,
  JSON.stringify({ resetMode: "sync" }),
);
assert.equal(wasmRound2Res.ok, true, wasmRound2Res.errorMessage);
assert.equal(wasmRound2Res.stopReason, "max_cycles");
assert.equal(wasmRound2Res.cyclesExecuted, 2);
assert.equal(wasmRound2Res.stdoutText, "mc=A\nmc=A\n");
const wasmR2Rep = JSON.parse(wasmRound2Res.reportJson);
assert.equal(wasmR2Rep.scripted_samples[0].q_reg.bin, "xxxx");
assert.equal(wasmR2Rep.scripted_samples[0].q_shl.bin, "0x10");
assert.equal(wasmR2Rep.scripted_samples[1].q_shr.bin, "00z1");
assert.equal(wasmR2Rep.scripted_samples[2].q_reg.uint, 9);

// 11. Error-recovery & SemanticIndex analysis (analyzeSource / analyzeWorkspace).
const brokenAnalyzeSrc = [
  "declare BrokenIde {",
  "  input din[8];",
  "  output dout[8];",
  "}",
  "module BrokenIde {",
  "  reg acc[8] = 8'd0;",
  "  acc := din",
  "  dout = acc;",
  "}",
  "",
].join("\n");
const analyzeRaw = nsx.analyzeSource(
  "broken_ide.nsx",
  brokenAnalyzeSrc,
  JSON.stringify({ query: { file: "broken_ide.nsx", line: 8, column: 10 } }),
);
const analyzeObj = JSON.parse(analyzeRaw);
assert.equal(analyzeObj.ok, false);
assert.ok(analyzeObj.diagnostics.some((d) => d.code === "E2001" && d.fixits.length >= 1));
assert.ok(analyzeObj.symbols.some((s) => s.name === "acc" && s.kind === "reg" && s.bit_width === 8));
assert.ok(analyzeObj.modules.some((m) => m.name === "BrokenIde"));
assert.ok(analyzeObj.hover !== null && analyzeObj.hover.symbol_name === "acc");
assert.deepEqual(
  {
    file: analyzeObj.definition.file,
    line: analyzeObj.definition.line,
    symbol: analyzeObj.definition.symbol_name,
  },
  { file: "broken_ide.nsx", line: 6, symbol: "acc" },
);

// 12. Diagram generation (block, fsm, flow in json, svg, mermaid).
for (const kind of ["block", "fsm", "flow"]) {
  const diagJsonRes = JSON.parse(
    nsx.diagramSource(
      "complex.nsx",
      complexDesign,
      JSON.stringify({ kind, format: "json", top: "Top", compat: "nsx" }),
    ),
  );
  assert.equal(diagJsonRes.ok, true, `Diagram JSON failed for ${kind}: ${diagJsonRes.error_message}`);
  assert.equal(diagJsonRes.kind, kind);
  assert.equal(diagJsonRes.format, "json");
  assert.equal(diagJsonRes.top_module, "Top");
  assert.equal(diagJsonRes.graph.schema_version, "1.0");

  const diagSvgRes = JSON.parse(
    nsx.diagramSource(
      "complex.nsx",
      complexDesign,
      JSON.stringify({ kind, format: "svg", top: "Top" }),
    ),
  );
  assert.equal(diagSvgRes.ok, true);
  assert.ok(diagSvgRes.output.includes("<svg"));
}

// 13. CIRCT-free 1:1 lightweight SystemVerilog preview + .debug.json map.
const debugSvRes = JSON.parse(
  nsx.emitDebugSvSource(
    "complex.nsx",
    complexDesign,
    JSON.stringify({ top: "Top" }),
  ),
);
assert.equal(debugSvRes.ok, true, debugSvRes.error_message);
assert.equal(debugSvRes.top_module, "Top");
assert.ok(debugSvRes.sv.includes("module Top"));
assert.ok(debugSvRes.sv.includes("always_comb") || debugSvRes.sv.includes("always_ff"));
assert.equal(debugSvRes.debug_map.schema_version, "1.0");
assert.equal(debugSvRes.debug_map.module, "Top");

// 14. Multi-file workspace verifyWorkspace & simulateWorkspace ([{path, content}]).
const multiVerifyFiles = [
  { path: "cfg.h", content: "#define W 4\n" },
  {
    path: "sub.nsx",
    content: '#include "cfg.h"\ndeclare Sub { input a[W]; output y[W]; }\nmodule Sub { y = a + 4\'d1; }\n',
  },
  {
    path: "top_v.nsx",
    content:
      '#include "cfg.h"\ndeclare TopV { input c1, c2, x[W]; output y[W]; }\n' +
      "module TopV { Sub u; reg r[W] = 4'd0; u.a = x; if (c1) r := u.y; if (c2) r := 4'd7; y = r; }\n",
  },
];
const wsVerify = nsx.verifyWorkspace(
  JSON.stringify(multiVerifyFiles),
  "[]",
  4,
  false,
  JSON.stringify({ top: "TopV" }),
);
assert.equal(wsVerify.ok, true, wsVerify.errorMessage);
assert.equal(wsVerify.passed, false);
assert.equal(wsVerify.overallStatus, "VIOLATED");
assert.equal(JSON.parse(wsVerify.waveformJson).schema_version, "1.0");

const multiSimFiles = [
  { path: "cfg.h", content: "#define STEP 4'd3\n" },
  {
    path: "tb.nsx",
    content:
      '#include "cfg.h"\ndeclare WsSimTb simulation { output q[4]; }\n' +
      'module WsSimTb { reg r[4] = 4\'d1; q = r; _init { seq { { r := r + STEP; } { _display("ws_q=%0d", q); _finish(); } } } }\n',
  },
];
const wsSim = nsx.simulateWorkspace(
  JSON.stringify(multiSimFiles),
  "[]",
  10,
  "",
  "{}",
);
assert.equal(wsSim.ok, true, wsSim.errorMessage);
assert.equal(wsSim.passed, true);
assert.ok(wsSim.stdoutText.includes("ws_q=4"));
assert.equal(JSON.parse(wsSim.waveformJson).schema_version, "1.0");

console.log("nsx-wasm Node.js smoke tests: all checks passed");
