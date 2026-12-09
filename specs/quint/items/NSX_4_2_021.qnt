// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-4.2-021 `[SHALL]` 呼ばれた手続き Q が `finish()` を実行するか、別の手続きに移行するサイクルに、呼び出し側は次の実行ステップを実行しなければならない。[第6.4節の試験](#nsx-6.4-085)のように外部から `Q.finish();` で終了させる場合も、その要求と同じサイクルに次の実行ステップを実行しなければならない。
// END NSX SPEC

// func seq による手続き直接呼出し待機と finish 同一サイクル再開の検証（Unit Q6）
module NSX_4_2_021 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var callQ: bool
  var qFinish: bool
  var waitQ: bool

  action init = {
    nondet cq = Set(true, false).oneOf()
    nondet qf = Set(true, false).oneOf()
    all {
      callQ' = cq,
      qFinish' = qf,
      waitQ' = false,
    }
  }

  action step = {
    nondet qf = Set(true, false).oneOf()
    all {
      callQ' = false,
      qFinish' = qf,
      waitQ' = stepFuncWaitFF(defaultResetConfig, B0, callQ, waitQ, qFinish),
    }
  }

  // @req NSX-4.2-020
  // @req NSX-4.2-021
  val nsx_4_2_021_inv = {
    val resumeNow = funcWaitResumeInCycle(waitQ, qFinish)
    val nxtWait = stepFuncWaitFF(defaultResetConfig, B0, callQ, waitQ, qFinish)
    // Q() 呼出し次のサイクル以降、Q.finish が来るまで waitQ=true・resumeNow=false を保ち、
    // qFinish=true と同じサイクルに即座に resumeNow=true かつ次サイクル waitQ=false となる
    ((waitQ and not(qFinish) and not(callQ)) implies (not(resumeNow) and nxtWait)) and
    ((waitQ and qFinish) implies (resumeNow and not(nxtWait and not(callQ))))
  }

  run nsx_4_2_021PureTest = {
    // main-proc-finish.nsx のサイクル列再現:
    // C1: go=1 で Q() 呼出し -> waitQ'=true, qFinish=0
    val w1 = stepFuncWaitFF(defaultResetConfig, B0, true, false, false)
    // C2: Q 実行中 (leave=0) -> resume=false, waitQ'=true
    val r2 = funcWaitResumeInCycle(w1, false)
    val w2 = stepFuncWaitFF(defaultResetConfig, B0, false, w1, false)
    // C3: Q 待機中 (leave=0) -> resume=false, waitQ'=true
    val r3 = funcWaitResumeInCycle(w2, false)
    val w3 = stepFuncWaitFF(defaultResetConfig, B0, false, w2, false)
    // C4: Q.finish() 実行 (leave=1) -> 同サイクルに resume=true, waitQ'=false
    val r4 = funcWaitResumeInCycle(w3, true)
    val w4 = stepFuncWaitFF(defaultResetConfig, B0, false, w3, true)
    all {
      assert(w1 and not(r2) and w2 and not(r3) and w3),
      assert(r4 and not(w4)),
    }
  }

  run nsx_4_2_021TraceTest = {
    init.expect(nsx_4_2_021_inv)
      .then(step).expect(nsx_4_2_021_inv)
      .then(step).expect(nsx_4_2_021_inv)
      .then(step).expect(nsx_4_2_021_inv)
  }
}
