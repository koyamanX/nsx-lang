// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.2-007 `[SHALL]` `any` は、成立した各条件に対応する動作を同時に実行しなければならない。
// END NSX SPEC

// any の複数枝同時実行・同値宛先レジスタ競合警告・メモリ書込ハザード停止モデル（Unit Q5）
module NSX_3_2_007 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  var c1: Vec4
  var c2: Vec4
  var rCur: Vec4
  var v1: Vec4
  var v2: Vec4
  var vElse: Vec4
  var mCur: MemState
  var idx1: int
  var idx2: int

  action init = {
    nondet n1 = 0.to(3).oneOf()
    nondet n2 = 0.to(3).oneOf()
    nondet r0 = 0.to(15).oneOf()
    nondet x1 = 0.to(15).oneOf()
    nondet x2 = 0.to(15).oneOf()
    nondet xe = 0.to(15).oneOf()
    nondet m0 = 0.to(15).oneOf()
    nondet m1 = 0.to(15).oneOf()
    nondet a1 = 0.to(1).oneOf()
    nondet a2 = 0.to(1).oneOf()
    all {
      c1' = fromNat(2, n1),
      c2' = fromNat(2, n2),
      rCur' = fromNat(4, r0),
      v1' = fromNat(4, x1),
      v2' = fromNat(4, x2),
      vElse' = fromNat(4, xe),
      mCur' = initMem(2, 4, MemInitVals([fromNat(4, m0), fromNat(4, m1)])),
      idx1' = a1,
      idx2' = a2,
    }
  }

  action step = init

  // @req NSX-3.2-007
  // @req NSX-3.2-010
  // @req NSX-3.2-014
  // @req NSX-5.3-021
  val nsx_3_2_007_inv = {
    val ev = evalAnySelect(true, [c1, c2])
    val sb1 = selectCondBit4(c1)
    val sb2 = selectCondBit4(c2)
    val sameWr = anyRegWrite(
      true,
      [{ cond: c1, wr: RegWriteOne(v1) }, { cond: c2, wr: RegWriteOne(v2) }],
      RegWriteOne(vElse),
      4
    )
    val sameStep = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, rCur, sameWr, 4)
    val memStep = stepMemAtEdge(
      mCur, 2, 4,
      [
        { en: sb1, addr: fromNat(1, idx1), data: v1 },
        { en: sb2, addr: fromNat(1, idx2), data: v2 },
      ],
      false
    )

    // 成立した全ての枝が同時に発火し、全偽の時のみ else が有効
    (ev.branchActive[0] == (sb1 == B1)) and
    (ev.branchActive[1] == (sb2 == B1)) and
    (ev.elseActive == (sb1 == B0 and sb2 == B0)) and
    // 同じレジスタへ2枝が同時書込み -> 競合警告 + X（NSX-3.2-014, 5.3-021）
    ((sb1 == B1 and sb2 == B1) implies (sameStep.conflictWarn and sameStep.nextVal == allX(4))) and
    ((not(sb1 == B1 and sb2 == B1)) implies not(sameStep.conflictWarn)) and
    // 同じメモリ語へ2枝が同時書込み -> 書込みハザード + エラー停止、異番地なら両方更新
    ((sb1 == B1 and sb2 == B1 and idx1 == idx2) == (memStep.writeHazard and memStep.errorStop)) and
    ((sb1 == B1 and sb2 == B1 and idx1 != idx2) implies (
      not(memStep.writeHazard) and
      memStep.nextMem[idx1] == v1 and
      memStep.nextMem[idx2] == v2
    ))
  }

  run nsx_3_2_007PureTest = {
    val evBoth = evalAnySelect(true, [[B1], [B1]])
    val evNone = evalAnySelect(true, [[B0], [B0]])
    all {
      assert(evBoth.branchActive == [true, true]),
      assert(not(evBoth.elseActive)),
      assert(evNone.branchActive == [false, false]),
      assert(evNone.elseActive),
    }
  }

  run nsx_3_2_007TraceTest = {
    init.expect(nsx_3_2_007_inv)
      .then(step).expect(nsx_3_2_007_inv)
  }
}
