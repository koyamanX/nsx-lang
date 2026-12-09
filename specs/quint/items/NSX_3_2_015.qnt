// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.2-015 `[SHALL]` 既知の多ビット値を `alt`・`any` の条件に直接指定した場合は、最下位ビットが1のときにその条件を真と判定しなければならない。
// END NSX SPEC

// alt/any 多ビット条件の LSB 判定規則および条件内副作用 r++ の無条件実行（Unit Q5）
module NSX_3_2_015 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  var aNat: int
  var bNat: int
  var go: bool
  var a1: Bit4
  var rCur: Vec4

  action init = {
    nondet na = 0.to(3).oneOf()
    nondet nb = 0.to(3).oneOf()
    nondet g = Set(true, false).oneOf()
    nondet b = Set(B0, B1).oneOf()
    nondet r0 = 0.to(7).oneOf()
    all {
      aNat' = na,
      bNat' = nb,
      go' = g,
      a1' = b,
      rCur' = fromNat(3, r0),
    }
  }

  action step = {
    nondet na = 0.to(3).oneOf()
    nondet nb = 0.to(3).oneOf()
    nondet g = Set(true, false).oneOf()
    nondet b = Set(B0, B1).oneOf()
    val inc = evalRegIncDec(PostInc, go, rCur, 3)
    val rStep = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, rCur, inc.regWrite, 3)
    all {
      aNat' = na,
      bNat' = nb,
      go' = g,
      a1' = b,
      rCur' = rStep.nextVal,
    }
  }

  // @req NSX-3.2-015
  // @req NSX-3.2-016
  val nsx_3_2_015_inv = {
    val aVec = fromNat(2, aNat)
    val bVec = fromNat(2, bNat)
    val altEv = evalAltSelect(true, [aVec, bVec])
    val anyEv = evalAnySelect(true, [aVec, bVec])
    // 仕様例: 2'b10 は if (a) では真だが alt/any の直接条件では LSB=0 のため偽（g06-alt-full, g06-any-full）
    val aOdd = (aNat % 2 == 1)
    val bOdd = (bNat % 2 == 1)

    // g06-alt-side0.nsx モデル: func go { alt { a1: aa(); (r++ != 0): bb(); else: cc(); } }
    val incEval = evalRegIncDec(PostInc, go, rCur, 3)
    val cond2 = [notBit4(eq4W(incEval.exprVal, allZero(3), 3)[0])]
    val sideEv = evalAltSelect(go, [[a1], cond2])
    val rStep = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, rCur, incEval.regWrite, 3)

    (selectCondBit4(fromNat(2, 2)) == B0) and
    (truth4(fromNat(2, 2)) == B1) and
    (altEv.branchActive[0] == aOdd) and
    (altEv.branchActive[1] == (not(aOdd) and bOdd)) and
    (altEv.elseActive == (not(aOdd) and not(bOdd))) and
    (anyEv.branchActive[0] == aOdd) and
    (anyEv.branchActive[1] == bOdd) and
    (anyEv.elseActive == (not(aOdd) and not(bOdd))) and
    // 先行枝が成立して第2条件の枝が選ばれない場合も、選択文自体が有効なら r++ は更新される（NSX-3.2-016）
    ((go and a1 == B1) implies (
      sideEv.branchActive[0] and
      not(sideEv.branchActive[1]) and
      rStep.nextVal == add4(rCur, fromNat(3, 1), 3)
    )) and
    (not(go) implies (
      not(sideEv.branchActive[0]) and
      not(sideEv.branchActive[1]) and
      not(sideEv.elseActive) and
      rStep.nextVal == rCur
    ))
  }

  // g06-alt-side0.nsx のサイクル列をそのまま再生
  run nsx_3_2_015PureTest = {
    val r0 = fromNat(3, 0)
    // cycle 1: go=0, a=1 -> 不発, r は 0 のまま
    val i1 = evalRegIncDec(PostInc, false, r0, 3)
    val s1 = evalAltSelect(false, [[B1], ne4(i1.exprVal, fromNat(3, 0))])
    val r1 = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, r0, i1.regWrite, 3).nextVal
    // cycle 2: go=1, a=1 -> aa だけ発火、r++ により r1->1
    val i2 = evalRegIncDec(PostInc, true, r1, 3)
    val s2 = evalAltSelect(true, [[B1], ne4(i2.exprVal, fromNat(3, 0))])
    val r2 = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, r1, i2.regWrite, 3).nextVal
    // cycle 3: go=1, a=0 -> r++(式値 1 != 0) で bb 発火、r->2
    val i3 = evalRegIncDec(PostInc, true, r2, 3)
    val s3 = evalAltSelect(true, [[B0], ne4(i3.exprVal, fromNat(3, 0))])
    val r3 = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, r2, i3.regWrite, 3).nextVal
    all {
      assert(s1.branchActive == [false, false] and not(s1.elseActive) and r1 == fromNat(3, 0)),
      assert(s2.branchActive == [true, false] and not(s2.elseActive) and r2 == fromNat(3, 1)),
      assert(s3.branchActive == [false, true] and not(s3.elseActive) and r3 == fromNat(3, 2)),
    }
  }

  run nsx_3_2_015TraceTest = {
    init.expect(nsx_3_2_015_inv)
      .then(step).expect(nsx_3_2_015_inv)
  }
}
