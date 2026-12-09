// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.1-009 `[SHALL]` `r := e;` では、サイクル N の入力、組合せ信号、更新前の記憶値から `e` を求めなければならない。
// END NSX SPEC

// NSX-3.1-009 の形式モデルと証明（Unit Q1）
//
// 同じサイクル N に `if (writeA) a := a + inputs;` と `b := a;` を並列実行する回路を考える。
// 同一サイクル中に a が書き込まれる場合でも、b := a は「更新前」の regs.a と
// サイクル N の入力・組合せ信号から右辺を評価しなければならないことを検証する。
module NSX_3_1_009 {
  import register_update.* from "../common/register_update"

  // 現在のレジスタ値（サイクル N+1 の先頭で読み出される値）
  var regs: RegPair
  // 直前サイクル N の評価時点でのスナップショット（証明観測用のゴースト変数）
  var prevSnap: Snapshot
  // 直前サイクル N で右辺をサンプルした結果
  var lastSampled: SampledPair
  // 直前サイクル N に a への書き込みが有効だったか
  var lastWriteA: bool
  // 1サイクル以上遷移したか
  var hasStepped: bool

  pure def circuitWrites(writeA: bool): WritePairSpec = {
    a: if (writeA) WriteExpr(AddRegAInput) else SkipWrite,
    b: WriteExpr(ReadRegA),
  }

  // @req NSX-3.1-009
  action init = {
    nondet a0 = 0.to(15).oneOf()
    nondet b0 = 0.to(15).oneOf()
    all {
      regs' = { a: a0, b: b0 },
      prevSnap' = { inputs: 0, wires: 0, memory: 0, regs: { a: a0, b: b0 } },
      lastSampled' = { a: NoWrite, b: NoWrite },
      lastWriteA' = false,
      hasStepped' = false,
    }
  }

  // @req NSX-3.1-009
  action stepWith(inp: int, wireVal: int, writeA: bool): bool = {
    val s = { inputs: inp, wires: wireVal, memory: 0, regs: regs }
    val writes = circuitWrites(writeA)
    val sampled = samplePair(s, writes)
    all {
      regs' = applySampled(regs, sampled),
      prevSnap' = s,
      lastSampled' = sampled,
      lastWriteA' = writeA,
      hasStepped' = true,
    }
  }

  action step = {
    nondet inp = 0.to(15).oneOf()
    nondet wireVal = 0.to(15).oneOf()
    nondet writeA = Set(false, true).oneOf()
    stepWith(inp, wireVal, writeA)
  }

  // 検証する不変条件（Apalache で任意の初期値・任意入力列について証明）
  // @req NSX-3.1-009
  val nsx_3_1_009_inv = hasStepped implies (
    lastSampled.b == WriteVal(prevSnap.regs.a) and
    regs.b == prevSnap.regs.a and
    (lastWriteA implies lastSampled.a == WriteVal(prevSnap.regs.a + prevSnap.inputs)) and
    (not(lastWriteA) implies lastSampled.a == NoWrite)
  )

  // 具体例による純粋評価テスト（quint test）
  run nsx_3_1_009PureTest = {
    // a=5, b=1 から開始し、inputs=3 で a := a + inputs, b := a を同時実行
    val s0 = { inputs: 3, wires: 9, memory: 0, regs: { a: 5, b: 1 } }
    val sampled0 = samplePair(s0, circuitWrites(true))
    val next0 = applySampled(s0.regs, sampled0)
    // 組合せ信号 ReadWire もサイクル N の wires から読まれること
    val wireSampled = sampleOne(s0, WriteExpr(ReadWire))
    all {
      assert(sampled0.a == WriteVal(8)),
      assert(sampled0.b == WriteVal(5)), // 更新後の 8 ではなく更新前の 5 を読む
      assert(next0 == { a: 8, b: 5 }),
      assert(wireSampled == WriteVal(9)),
    }
  }

  // 状態遷移としてのシミュレーションテスト（quint test）
  run nsx_3_1_009TraceTest = {
    init
      .then(stepWith(3, 9, true))
      .expect(nsx_3_1_009_inv)
      .then(stepWith(4, 2, false))
      .expect(nsx_3_1_009_inv)
  }
}
