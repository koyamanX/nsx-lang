// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.2-006 `[SHALL]` `alt` は、成立する条件のうち、記述順で最初の条件に対応する動作を実行しなければならない。
// END NSX SPEC

// alt の記述順優先選択・else 排他性・同値宛先競合なし証明（Unit Q5）
module NSX_3_2_006 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  var c1: Vec4
  var c2: Vec4
  var c3: Vec4
  var rCur: Vec4
  var v1: Vec4
  var v2: Vec4
  var v3: Vec4
  var vElse: Vec4

  action init = {
    nondet n1 = 0.to(3).oneOf()
    nondet n2 = 0.to(3).oneOf()
    nondet n3 = 0.to(3).oneOf()
    nondet r0 = 0.to(15).oneOf()
    nondet x1 = 0.to(15).oneOf()
    nondet x2 = 0.to(15).oneOf()
    nondet x3 = 0.to(15).oneOf()
    nondet xe = 0.to(15).oneOf()
    all {
      c1' = fromNat(2, n1),
      c2' = fromNat(2, n2),
      c3' = fromNat(2, n3),
      rCur' = fromNat(4, r0),
      v1' = fromNat(4, x1),
      v2' = fromNat(4, x2),
      v3' = fromNat(4, x3),
      vElse' = fromNat(4, xe),
    }
  }

  action step = init

  // @req NSX-3.2-006
  // @req NSX-3.2-010
  // @req NSX-3.2-013
  // @req NSX-5.3-020
  val nsx_3_2_006_inv = {
    val ev = evalAltSelect(true, [c1, c2, c3])
    val b0 = selectCondBit4(c1)
    val b1 = selectCondBit4(c2)
    val b2 = selectCondBit4(c3)
    val wr = altRegWrite(
      true,
      [
        { cond: c1, wr: RegWriteOne(v1) },
        { cond: c2, wr: RegWriteOne(v2) },
        { cond: c3, wr: RegWriteOne(v3) },
      ],
      RegWriteOne(vElse),
      4
    )
    val stepRes = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, rCur, wr, 4)
    val activeCnt =
      (if (ev.branchActive[0]) 1 else 0) +
      (if (ev.branchActive[1]) 1 else 0) +
      (if (ev.branchActive[2]) 1 else 0) +
      (if (ev.elseActive) 1 else 0)

    // 2値条件下では alt の枝＋else のうち必ず1つだけが選ばれ、同一レジスタ書込みでも競合しない
    (activeCnt == 1) and
    not(stepRes.conflictWarn) and
    ((b0 == B1) implies (ev.branchActive[0] and stepRes.nextVal == v1)) and
    ((b0 == B0 and b1 == B1) implies (ev.branchActive[1] and stepRes.nextVal == v2)) and
    ((b0 == B0 and b1 == B0 and b2 == B1) implies (ev.branchActive[2] and stepRes.nextVal == v3)) and
    ((b0 == B0 and b1 == B0 and b2 == B0) implies (ev.elseActive and stepRes.nextVal == vElse))
  }

  run nsx_3_2_006PureTest = {
    val evBoth = evalAltSelect(true, [[B1], [B1], [B0]])
    val evNone = evalAltSelect(true, [[B0], [B0], [B0]])
    all {
      assert(evBoth.branchActive == [true, false, false]),
      assert(not(evBoth.elseActive)),
      assert(evNone.branchActive == [false, false, false]),
      assert(evNone.elseActive),
    }
  }

  run nsx_3_2_006TraceTest = {
    init.expect(nsx_3_2_006_inv)
      .then(step).expect(nsx_3_2_006_inv)
  }
}
