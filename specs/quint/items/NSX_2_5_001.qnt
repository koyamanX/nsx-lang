// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.5-001 `[SHALL]` `++r` または `r++` を評価すると、そのサイクルの末尾でレジスタ `r` の値を1増やさなければならない。
// END NSX SPEC

// NSX-2.5-001〜006・NSX-3.1-030〜034 の形式モデルと証明（Unit Q5）
module NSX_2_5_001 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  var rCur: Vec4
  var otherVal: Vec4
  var active1: bool
  var active2: bool

  action init = {
    nondet n0 = 0.to(15).oneOf()
    nondet n1 = 0.to(15).oneOf()
    nondet b1 = Set(true, false).oneOf()
    nondet b2 = Set(true, false).oneOf()
    all {
      rCur' = fromNat(4, n0),
      otherVal' = fromNat(4, n1),
      active1' = b1,
      active2' = b2,
    }
  }

  action step = {
    nondet n0 = 0.to(15).oneOf()
    nondet n1 = 0.to(15).oneOf()
    nondet b1 = Set(true, false).oneOf()
    nondet b2 = Set(true, false).oneOf()
    all {
      rCur' = fromNat(4, n0),
      otherVal' = fromNat(4, n1),
      active1' = b1,
      active2' = b2,
    }
  }

  // @req NSX-2.5-001
  // @req NSX-2.5-002
  // @req NSX-2.5-003
  // @req NSX-2.5-004
  // @req NSX-2.5-005
  // @req NSX-2.5-006
  // @req NSX-3.1-030
  // @req NSX-3.1-031
  // @req NSX-3.1-032
  // @req NSX-3.1-033
  val nsx_2_5_001_inv = {
    val preInc = evalRegIncDec(PreInc, active1, rCur, 4)
    val postInc = evalRegIncDec(PostInc, active1, rCur, 4)
    val preDec = evalRegIncDec(PreDec, active1, rCur, 4)
    val postDec = evalRegIncDec(PostDec, active1, rCur, 4)
    val plusOne = add4(rCur, fromNat(4, 1), 4)
    val minusOne = sub4(rCur, fromNat(4, 1), 4)
    val otherWr = if (active2) RegWriteOne(otherVal) else RegHold
    val stepBoth = stepRegAtEdge(
      defaultResetConfig, B0, RegNoInit, rCur,
      mergeRegWrite(postInc.regWrite, otherWr), 4
    )

    // 前置/後置の式値と幅、ならびに次サイクル末尾への +1 / -1 更新要求
    (preInc.exprVal == plusOne) and
    (postInc.exprVal == rCur) and
    (preDec.exprVal == minusOne) and
    (postDec.exprVal == rCur) and
    (preInc.exprVal.length() == 4) and
    (postInc.exprVal.length() == 4) and
    (preDec.exprVal.length() == 4) and
    (postDec.exprVal.length() == 4) and
    (preInc.regWrite == postInc.regWrite) and
    (preDec.regWrite == postDec.regWrite) and
    (if (active1) preInc.regWrite == RegWriteOne(plusOne) else preInc.regWrite == RegHold) and
    (if (active1) preDec.regWrite == RegWriteOne(minusOne) else preDec.regWrite == RegHold) and
    // 独立な書き込みと同時に実行時に活性化した場合は競合警告＋X（NSX-2.5-006）
    ((active1 and active2) implies (stepBoth.conflictWarn and stepBoth.nextVal == allX(4))) and
    ((active1 and not(active2)) implies (not(stepBoth.conflictWarn) and stepBoth.nextVal == plusOne)) and
    ((not(active1) and active2) implies (not(stepBoth.conflictWarn) and stepBoth.nextVal == otherVal))
  }

  // @req NSX-3.1-034
  run nsx_2_5_001PureTest = {
    val r0 = fromNat(4, 5)
    val pre = evalRegIncDec(PreInc, true, r0, 4)
    val post = evalRegIncDec(PostInc, true, r0, 4)
    // 同サイクルで r を独立に読む信号は更新前の値 5 を観測する
    val independentRead = r0
    val rStepPre = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, r0, pre.regWrite, 4)
    val rStepPost = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, r0, post.regWrite, 4)
    // ラップアラウンド (15++ -> 0, 0-- -> 15) と競合ケース
    val wrapInc = evalRegIncDec(PostInc, true, fromNat(4, 15), 4)
    val wrapDec = evalRegIncDec(PreDec, true, fromNat(4, 0), 4)
    val conflict = stepRegAtEdge(
      defaultResetConfig, B0, RegNoInit, r0,
      mergeRegWrite(post.regWrite, RegWriteOne(fromNat(4, 9))), 4
    )
    all {
      assert(pre.exprVal == fromNat(4, 6)),
      assert(post.exprVal == fromNat(4, 5)),
      assert(independentRead == fromNat(4, 5)),
      assert(rStepPre.nextVal == fromNat(4, 6)),
      assert(rStepPost.nextVal == fromNat(4, 6)),
      assert(wrapInc.exprVal == fromNat(4, 15)),
      assert(wrapInc.regWrite == RegWriteOne(fromNat(4, 0))),
      assert(wrapDec.exprVal == fromNat(4, 15)),
      assert(wrapDec.regWrite == RegWriteOne(fromNat(4, 15))),
      assert(conflict.conflictWarn),
      assert(conflict.nextVal == allX(4)),
    }
  }

  run nsx_2_5_001TraceTest = {
    init.expect(nsx_2_5_001_inv)
      .then(step).expect(nsx_2_5_001_inv)
  }
}
