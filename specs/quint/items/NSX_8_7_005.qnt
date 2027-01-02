// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-8.7-005 `[SHALL]` 要素数 `N` の内部配列に対する実行時信号式 `idx` を用いた組合せ転送 `arr[idx] = 式;` または同期書き込み `arr[idx] := 式;`（メンバへの書き込み `arr[idx].m := 式;` を含む）は、`idx` および右辺の式を高々1回評価した上で、`0 <= idx < N` のとき第 `idx` 要素のみを対象として駆動または更新しなければならない。 `[SHALL NOT]` `idx >= N` のときはどの要素も駆動・更新してはならない。 `[SHALL]` `seq` の直下に置いた動的添字書き込みには全体で1つの実行ステップを割り当てなければならない。
// END NSX SPEC

// 内部配列に対する動的添字書き込みの単一評価・範囲外更新抑止・seq 1ステップ割当モデル
module NSX_8_7_005 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  type DynWriteResult = {
    idxEvalCount: int,
    rhsEvalCount: int,
    nextElems: List[int],
  }

  pure def evalDynArrayWrite3(active: bool, idx: int, rhsVal: int, curElems: List[int]): DynWriteResult = {
    if (not(active)) {
      { idxEvalCount: 0, rhsEvalCount: 0, nextElems: curElems }
    } else {
      val e0 = if (idx == 0) rhsVal else curElems[0]
      val e1 = if (idx == 1) rhsVal else curElems[1]
      val e2 = if (idx == 2) rhsVal else curElems[2]
      { idxEvalCount: 1, rhsEvalCount: 1, nextElems: [e0, e1, e2] }
    }
  }

  var activeNow: bool
  var idxIn: int
  var rhsIn: int

  action init = {
    nondet a = Set(true, false).oneOf()
    nondet i = 0.to(4).oneOf()
    nondet v = Set(50, 99).oneOf()
    all {
      activeNow' = a,
      idxIn' = i,
      rhsIn' = v,
    }
  }

  action step = init

  val baseElems: List[int] = [10, 20, 30]

  val nsx_8_7_005_inv = {
    val res = evalDynArrayWrite3(activeNow, idxIn, rhsIn, baseElems)
    (res.idxEvalCount <= 1) and
    (res.rhsEvalCount <= 1) and
    (seqStepCost(SeqDynArrayWrite) == 1) and
    (not(activeNow) implies (res.nextElems == baseElems)) and
    (activeNow implies (
      ((0 <= idxIn and idxIn < 3) implies (
        res.nextElems[idxIn] == rhsIn and
        Set(0, 1, 2).forall(j => (j != idxIn) implies (res.nextElems[j] == baseElems[j]))
      )) and
      ((idxIn >= 3) implies (res.nextElems == baseElems))
    ))
  }

  run nsx_8_7_005PureTest = {
    val rHit = evalDynArrayWrite3(true, 1, 77, baseElems)
    val rOob = evalDynArrayWrite3(true, 3, 77, baseElems)
    val st0 = initSeq3Pipeline
    val st1 = stepSeq3Pipeline(defaultResetConfig, B0, false, false, true, false, st0)
    val c2 = seq3ActiveInCycle(false, false, st1)
    all {
      assert(seqStepCost(SeqDynArrayWrite) == 1),
      assert(rHit.nextElems == [10, 77, 30]),
      assert(rOob.nextElems == [10, 20, 30]),
      assert(not(c2.act0) and c2.act1),
    }
  }

  run nsx_8_7_005TraceTest = {
    init.expect(nsx_8_7_005_inv)
      .then(step).expect(nsx_8_7_005_inv)
      .then(step).expect(nsx_8_7_005_inv)
  }
}
