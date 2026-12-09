// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-4.3-007 `[SHALL]` サイクル N に `goto T;` が有効になった場合、サイクル N+1 の現在の状態は `T` でなければならない。
// END NSX SPEC

// state_name / first_state / goto 遷移と proc 再開時状態保持・func 状態離脱後 seq 継続の検証（Unit Q6）
module NSX_4_3_007 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var rstActive: bool
  var hasFirst: bool
  var firstIdx: int
  var gotoReq: bool
  var gotoTarget: int
  var fsmState: int

  action init = {
    nondet hf = Set(true, false).oneOf()
    nondet fi = 0.to(2).oneOf()
    nondet gr = Set(true, false).oneOf()
    nondet gt = 0.to(2).oneOf()
    val rstBit = B0
    all {
      rstActive' = false,
      hasFirst' = hf,
      firstIdx' = fi,
      gotoReq' = gr,
      gotoTarget' = gt,
      fsmState' = resolveInitialStateIdx(hf, fi),
    }
  }

  action step = {
    nondet ra = Set(true, false).oneOf()
    nondet gr = Set(true, false).oneOf()
    nondet gt = 0.to(2).oneOf()
    val rstBit = if (ra) B1 else B0
    val res = stepFsmState(
      defaultResetConfig, rstBit, resolveInitialStateIdx(hasFirst, firstIdx),
      fsmState,
      { active: gr, targetIdx: gt },
      { active: false, targetIdx: 0 }
    )
    all {
      rstActive' = ra,
      hasFirst' = hasFirst,
      firstIdx' = firstIdx,
      gotoReq' = gr,
      gotoTarget' = gt,
      fsmState' = res.nextState,
    }
  }

  // @req NSX-4.3-005
  // @req NSX-4.3-007
  // @req NSX-4.3-008
  // @req NSX-4.3-010
  // @req NSX-4.3-012
  // @req NSX-4.3-017
  // @req NSX-4.3-018
  // @req NSX-4.3-019
  val nsx_4_3_007_inv = {
    val initIdx = resolveInitialStateIdx(hasFirst, firstIdx)
    val res = stepFsmState(
      defaultResetConfig, B0, initIdx, fsmState,
      { active: gotoReq, targetIdx: gotoTarget },
      { active: false, targetIdx: 0 }
    )
    (initIdx == (if (hasFirst) firstIdx else 0)) and
    not(res.hazardWarn) and
    (if (gotoReq) res.nextState == gotoTarget else res.nextState == fsmState)
  }

  run nsx_4_3_007PureTest = {
    // func 状態 S (idx=1) で連続起動した seq が状態 T (idx=2) に移った後も排出継続（g09-func-seq-hold-exit）
    val p0 = initSeq3Pipeline
    val o1 = funcStateSeqCycle(true, 1, 1, p0)
    val p1 = stepSeq3Pipeline(defaultResetConfig, B0, false, false, true, false, p0)
    // 2サイクル目も S のまま再起動
    val o2 = funcStateSeqCycle(true, 1, 1, p1)
    val p2 = stepSeq3Pipeline(defaultResetConfig, B0, false, false, true, false, p1)
    // 3サイクル目は状態 T (curState=2) へ遷移 -> Step 0 は 0 だが既存の Step 1, Step 2 は継続
    val o3 = funcStateSeqCycle(true, 2, 1, p2)
    all {
      assert(o1.act0 and not(o1.act1) and not(o1.act2)),
      assert(o2.act0 and o2.act1 and not(o2.act2)),
      assert(not(o3.act0) and o3.act1 and o3.act2),
    }
  }

  run nsx_4_3_007TraceTest = {
    init.expect(nsx_4_3_007_inv)
      .then(step).expect(nsx_4_3_007_inv)
      .then(step).expect(nsx_4_3_007_inv)
  }
}
