// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.2-002 `[SHALL NOT]` コンパイラは、並列ブロック内の記述順によって上書きの優先順位を決めてはならない。
// END NSX SPEC

// NSX-3.2-002 の形式モデルと証明（Unit Q4）
//
// 並列ブロック `{ A; B; }` の記述順を変えて `{ B; A; }` としても、
// 1. 組合せ信号駆動の合成結果（CombDrive）
// 2. レジスタ書き込みの合成結果（RegWriteAcc）およびクロックエッジ遷移（nextVal, conflictWarn）
// が完全に一致すること、また同時成立時に同値書き込みであっても競合警告と X 出力になること
// （NSX-3.2-018, 019）を Apalache で記号証明する。
module NSX_3_2_002 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"

  var c1: Bit4
  var c2: Bit4
  var c3: Bit4
  var rCur: Vec4
  var v1: Vec4
  var v2: Vec4
  var v3: Vec4

  // @req NSX-3.2-002
  action init = {
    nondet k1 = Set(B0, B1, BX, BZ).oneOf()
    nondet k2 = Set(B0, B1, BX, BZ).oneOf()
    nondet k3 = Set(B0, B1, BX, BZ).oneOf()
    nondet n0 = 0.to(15).oneOf()
    nondet n1 = 0.to(15).oneOf()
    nondet n2 = 0.to(15).oneOf()
    nondet n3 = 0.to(15).oneOf()
    all {
      c1' = k1,
      c2' = k2,
      c3' = k3,
      rCur' = fromNat(4, n0),
      v1' = fromNat(4, n1),
      v2' = fromNat(4, n2),
      v3' = fromNat(4, n3),
    }
  }

  action step = {
    nondet k1 = Set(B0, B1, BX, BZ).oneOf()
    nondet k2 = Set(B0, B1, BX, BZ).oneOf()
    nondet k3 = Set(B0, B1, BX, BZ).oneOf()
    nondet n0 = 0.to(15).oneOf()
    nondet n1 = 0.to(15).oneOf()
    nondet n2 = 0.to(15).oneOf()
    nondet n3 = 0.to(15).oneOf()
    all {
      c1' = k1,
      c2' = k2,
      c3' = k3,
      rCur' = fromNat(4, n0),
      v1' = fromNat(4, n1),
      v2' = fromNat(4, n2),
      v3' = fromNat(4, n3),
    }
  }

  // @req NSX-3.2-002
  // @req NSX-3.2-018
  // @req NSX-3.2-019
  val nsx_3_2_002_inv = {
    val w1 = condRegWrite([c1], v1, 4)
    val w2 = condRegWrite([c2], v2, 4)
    val w3 = condRegWrite([c3], v3, 4)
    val order12 = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, rCur, mergeRegWrite(w1, w2), 4)
    val order21 = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, rCur, mergeRegWrite(w2, w1), 4)

    val d1 = condCombDrive([c1], v1, 4)
    val d2 = condCombDrive([c2], v2, 4)
    val d3 = condCombDrive([c3], v3, 4)

    // 1. 並列ブロックの記述順非依存性（レジスタ更新・組合せ駆動の可換性・結合性）
    (order12 == order21) and
    (mergeRegWrite(mergeRegWrite(w1, w2), w3) == mergeRegWrite(w1, mergeRegWrite(w2, w3))) and
    (mergeCombDrive(d1, d2) == mergeCombDrive(d2, d1)) and
    (mergeCombDrive(mergeCombDrive(d1, d2), d3) == mergeCombDrive(d1, mergeCombDrive(d2, d3))) and
    // 2. 両条件が真なら、同じ値でも書き込み競合となり警告と全ビット X を出力（NSX-3.2-018, 019）
    (((c1 == B1) and (c2 == B1)) implies (order12.conflictWarn and order12.nextVal == allX(4))) and
    // 3. 排他的 if-else 分岐では 2値条件（0/1）下で絶対に競合警告が起きない（NSX-6.4-039）
    (((c1 == B0) or (c1 == B1)) implies
      not(stepRegAtEdge(defaultResetConfig, B0, RegNoInit, rCur, ifElseRegWrite([c1], w2, w3, 4), 4).conflictWarn))
  }

  run nsx_3_2_002PureTest = {
    val r0 = fromNat(4, 7)
    val sameVal = fromNat(4, 5)
    // 同値書き込みでも並列条件の両方が真なら競合警告かつ X（NSX-3.2-018, 019）
    val sameConflict = stepRegAtEdge(
      defaultResetConfig, B0, RegNoInit, r0,
      mergeRegWrite(condRegWrite([B1], sameVal, 4), condRegWrite([B1], sameVal, 4)),
      4
    )
    // if (c) r := 1; else r := 2; は競合しない（NSX-6.4-039）
    val ifElseSafe = stepRegAtEdge(
      defaultResetConfig, B0, RegNoInit, r0,
      ifElseRegWrite([B1], RegWriteOne(fromNat(4, 1)), RegWriteOne(fromNat(4, 2)), 4),
      4
    )
    all {
      assert(sameConflict.conflictWarn),
      assert(sameConflict.nextVal == allX(4)),
      assert(not(ifElseSafe.conflictWarn)),
      assert(ifElseSafe.nextVal == fromNat(4, 1)),
    }
  }

  run nsx_3_2_002TraceTest = {
    init.expect(nsx_3_2_002_inv)
      .then(step).expect(nsx_3_2_002_inv)
  }
}
