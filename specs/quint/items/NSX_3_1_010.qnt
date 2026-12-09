// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.1-010 `[SHALL]` `r := e;` では、レジスタは N の末尾で `e` を取り込み、N+1 からの読み出しに新しい値を返さなければならない。
// END NSX SPEC

// NSX-3.1-010 の形式モデルと証明（Unit Q1）
//
// Lean 側の RegisterSwap (specs/lean/common/RegisterSwap.lean) と対応し、
// 同じサイクルに `a := b;` と `b := a;` を並列実行する交換回路を用いて、
// (1) サンプルされた値がサイクル N の末尾で取り込まれ N+1 で読み出せること
// (2) 1回交換で (b0, a0)、2回交換で (a0, b0) に戻ることを記号モデル検査で証明する。
module NSX_3_1_010 {
  import register_update.* from "../common/register_update"

  var regs: RegPair
  var initialRegs: RegPair
  var prevSnap: Snapshot
  var lastSampled: SampledPair
  var stepCount: int
  var hasStepped: bool

  pure val swapWrites: WritePairSpec = {
    a: WriteExpr(ReadRegB),
    b: WriteExpr(ReadRegA),
  }

  // @req NSX-3.1-010
  action init = {
    nondet a0 = 0.to(15).oneOf()
    nondet b0 = 0.to(15).oneOf()
    all {
      regs' = { a: a0, b: b0 },
      initialRegs' = { a: a0, b: b0 },
      prevSnap' = { inputs: 0, wires: 0, memory: 0, regs: { a: a0, b: b0 } },
      lastSampled' = { a: NoWrite, b: NoWrite },
      stepCount' = 0,
      hasStepped' = false,
    }
  }

  // @req NSX-3.1-010
  action stepWith(inp: int): bool = {
    val s = { inputs: inp, wires: 0, memory: 0, regs: regs }
    val sampled = samplePair(s, swapWrites)
    all {
      regs' = applySampled(regs, sampled),
      initialRegs' = initialRegs,
      prevSnap' = s,
      lastSampled' = sampled,
      stepCount' = stepCount + 1,
      hasStepped' = true,
    }
  }

  action step = {
    nondet inp = 0.to(15).oneOf()
    stepWith(inp)
  }

  // 性質1: サイクル N でサンプルした右辺の値が、サイクル N+1 の regs として読めること
  // @req NSX-3.1-010
  val nsx_3_1_010_inv = hasStepped implies (
    (match lastSampled.a {
      | WriteVal(v) => regs.a == v
      | NoWrite => true
    }) and
    (match lastSampled.b {
      | WriteVal(v) => regs.b == v
      | NoWrite => true
    })
  )

  // 性質2: 並列交換 `a := b; b := a;` が奇数回で反転し、偶数回で元に戻ること
  // @req NSX-3.1-010
  val swapOnceAndTwiceInv =
    ((stepCount % 2 == 1) implies (regs.a == initialRegs.b and regs.b == initialRegs.a)) and
    ((stepCount % 2 == 0) implies (regs.a == initialRegs.a and regs.b == initialRegs.b))

  // 具体値での純粋関数テスト（quint test）
  run swapPureTest = {
    val s0 = { inputs: 0, wires: 0, memory: 0, regs: { a: 3, b: 12 } }
    val s1 = { inputs: 0, wires: 0, memory: 0, regs: nextRegisters(s0, swapWrites) }
    val s2 = { inputs: 0, wires: 0, memory: 0, regs: nextRegisters(s1, swapWrites) }
    all {
      assert(s1.regs == { a: 12, b: 3 }),
      assert(s2.regs == { a: 3, b: 12 }),
    }
  }

  // 状態遷移としての交換シミュレーションテスト（quint test）
  run swapTraceTest = {
    init
      .then(stepWith(1))
      .expect(nsx_3_1_010_inv and swapOnceAndTwiceInv)
      .then(stepWith(2))
      .expect(nsx_3_1_010_inv and swapOnceAndTwiceInv)
  }
}
