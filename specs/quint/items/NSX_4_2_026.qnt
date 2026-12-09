// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-4.2-026 `[SHALL]` サイクルの末尾で `Q.finish();` と `Q(x);` の両方の要求が有効なら、その時点で先の起動を終了しなければならない。
// END NSX SPEC

// 実行中手続きへの再要求（共有引数読出）と Q.finish()＋Q(x) 同時要求（順序不問）の証明（Unit Q6）
module NSX_4_2_026 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var startReq: bool
  var hasArgs: bool
  var finishReq: bool
  var argVal: Vec4
  var procSt: ProcSeqState

  action init = {
    nondet sr = Set(true, false).oneOf()
    nondet ha = Set(true, false).oneOf()
    nondet fr = Set(true, false).oneOf()
    nondet av = 0.to(15).oneOf()
    all {
      startReq' = sr,
      hasArgs' = ha,
      finishReq' = fr,
      argVal' = fromNat(4, av),
      procSt' = initProcSeqState(4),
    }
  }

  action step = {
    nondet sr = Set(true, false).oneOf()
    nondet ha = Set(true, false).oneOf()
    nondet fr = Set(true, false).oneOf()
    nondet av = 0.to(15).oneOf()
    val reqs: ProcCycleReqs = {
      hasStart: startReq,
      hasArgs: hasArgs,
      argVal: argVal,
      hasFinish: finishReq,
    }
    all {
      startReq' = sr,
      hasArgs' = ha,
      finishReq' = fr,
      argVal' = fromNat(4, av),
      procSt' = stepProcSeq(defaultResetConfig, B0, fromNat(4, 0), reqs, procSt, 4),
    }
  }

  // @req NSX-4.2-022
  // @req NSX-4.2-023
  // @req NSX-4.2-024
  // @req NSX-4.2-025
  // @req NSX-4.2-026
  // @req NSX-4.2-027
  // @req NSX-4.2-031
  // @req NSX-4.2-032
  val nsx_4_2_026_inv = {
    val reqs: ProcCycleReqs = {
      hasStart: startReq,
      hasArgs: hasArgs,
      argVal: argVal,
      hasFinish: finishReq,
    }
    val nxt = stepProcSeq(defaultResetConfig, B0, fromNat(4, 0), reqs, procSt, 4)
    // Q.finish() + Q(x) 同時要求: active=true 維持・旧段全停止・step0 のみ有効・順序不問
    ((startReq and finishReq) implies (
      nxt.active and nxt.step0 and not(nxt.step1) and not(nxt.step2) and not(nxt.step3) and
      (if (hasArgs) nxt.argReg == argVal else nxt.argReg == procSt.argReg)
    )) and
    // Q(x) 単独再入: active=true・新 step0 と旧 step0->step1 が並走し、どちらも共有 argReg を読む
    ((procSt.active and procSt.step0 and startReq and not(finishReq)) implies (
      nxt.active and nxt.step0 and nxt.step1 and
      (if (hasArgs) nxt.argReg == argVal else nxt.argReg == procSt.argReg)
    )) and
    // finish のみ: active=false・argReg 保持
    ((not(startReq) and finishReq) implies (not(nxt.active) and nxt.argReg == procSt.argReg))
  }

  run nsx_4_2_026TraceTest = {
    init.expect(nsx_4_2_026_inv)
      .then(step).expect(nsx_4_2_026_inv)
      .then(step).expect(nsx_4_2_026_inv)
  }
}
