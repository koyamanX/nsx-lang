// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.1-011 `[SHALL]` 書き込みのないサイクルでは、レジスタは値を保持しなければならない。
// END NSX SPEC

// NSX-3.1-011 の形式モデルと証明（Unit Q1）
//
// `if (en) a := inputs;` を持ち、レジスタ b には書き込みを行わない回路を考える。
// inputs や wires が毎サイクル変化しても、書き込みが無効（NoWrite）なサイクルの
// 末尾では、レジスタが更新前の値を保持し続けることを記号モデル検査で証明する。
module NSX_3_1_011 {
  import register_update.* from "../common/register_update"

  var regs: RegPair
  var prevSnap: Snapshot
  var lastSampled: SampledPair
  var hasStepped: bool

  pure def conditionalWrites(enA: bool): WritePairSpec = {
    a: if (enA) WriteExpr(ReadInput) else SkipWrite,
    b: SkipWrite,
  }

  // @req NSX-3.1-011
  action init = {
    nondet a0 = 0.to(15).oneOf()
    nondet b0 = 0.to(15).oneOf()
    all {
      regs' = { a: a0, b: b0 },
      prevSnap' = { inputs: 0, wires: 0, memory: 0, regs: { a: a0, b: b0 } },
      lastSampled' = { a: NoWrite, b: NoWrite },
      hasStepped' = false,
    }
  }

  // @req NSX-3.1-011
  action stepWith(inp: int, wireVal: int, enA: bool): bool = {
    val s = { inputs: inp, wires: wireVal, memory: 0, regs: regs }
    val writes = conditionalWrites(enA)
    val sampled = samplePair(s, writes)
    all {
      regs' = applySampled(regs, sampled),
      prevSnap' = s,
      lastSampled' = sampled,
      hasStepped' = true,
    }
  }

  action step = {
    nondet inp = 0.to(15).oneOf()
    nondet wireVal = 0.to(15).oneOf()
    nondet enA = Set(false, true).oneOf()
    stepWith(inp, wireVal, enA)
  }

  // 検証する不変条件: 書き込みなしのレジスタは必ず前の値を保持する
  // @req NSX-3.1-011
  val nsx_3_1_011_hold_inv = hasStepped implies (
    regs.b == prevSnap.regs.b and
    (match lastSampled.a {
      | NoWrite => regs.a == prevSnap.regs.a
      | WriteVal(v) => regs.a == v
    })
  )

  // 具体例での純粋関数テスト（quint test）
  run holdPureTest = {
    val s0 = { inputs: 7, wires: 1, memory: 0, regs: { a: 4, b: 9 } }
    // enA = false なら inputs が 7 でも a=4, b=9 のまま保持
    val holdRegs = nextRegisters(s0, conditionalWrites(false))
    // enA = true なら a だけ 7 に更新し b=9 を保持
    val writeRegs = nextRegisters(s0, conditionalWrites(true))
    all {
      assert(holdRegs == { a: 4, b: 9 }),
      assert(writeRegs == { a: 7, b: 9 }),
    }
  }

  // 状態遷移としての保持シミュレーションテスト（quint test）
  run holdTraceTest = {
    init
      .then(stepWith(10, 5, false))
      .expect(nsx_3_1_011_hold_inv)
      .then(stepWith(11, 2, true))
      .expect(nsx_3_1_011_hold_inv and regs.a == 11)
      .then(stepWith(15, 8, false))
      .expect(nsx_3_1_011_hold_inv and regs.a == 11)
  }
}
