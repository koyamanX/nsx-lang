// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.3-005 `[SHALL]` 通常の動作を一つ終えると次のサイクルに次の実行ステップへ進まなければならない。
// END NSX SPEC

// seq パイプライン進行・func同サイクル起動 vs proc次サイクル起動・goto 位置ラベル検証（Unit Q6）
module NSX_3_3_005 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var isProc: bool
  var funcTrig: bool
  var procReq: bool
  var jumpToL: bool
  var pipe: Seq3PipelineState

  action init = {
    nondet p = Set(true, false).oneOf()
    nondet ft = Set(true, false).oneOf()
    nondet pr = Set(true, false).oneOf()
    nondet jl = Set(true, false).oneOf()
    all {
      isProc' = p,
      funcTrig' = ft,
      procReq' = pr,
      jumpToL' = jl,
      pipe' = initSeq3Pipeline,
    }
  }

  action step = {
    nondet ft = Set(true, false).oneOf()
    nondet pr = Set(true, false).oneOf()
    nondet jl = Set(true, false).oneOf()
    all {
      isProc' = isProc,
      funcTrig' = ft,
      procReq' = pr,
      jumpToL' = jl,
      pipe' = stepSeq3Pipeline(defaultResetConfig, B0, isProc, pr, ft, jl, pipe),
    }
  }

  // @req NSX-3.3-001
  // @req NSX-3.3-002
  // @req NSX-3.3-005
  // @req NSX-3.3-021
  val nsx_3_3_005_inv = {
    val acts = seq3ActiveInCycle(isProc, funcTrig, pipe)
    val nxt = stepSeq3Pipeline(defaultResetConfig, B0, isProc, procReq, funcTrig, jumpToL, pipe)
    (if (isProc) acts.act0 == pipe.step0FF else acts.act0 == funcTrig) and
    (acts.act1 == pipe.step1FF) and
    (acts.act2 == pipe.step2FF) and
    (nxt.step0FF == (if (isProc) procReq else false)) and
    (nxt.step1FF == (acts.act0 and not(jumpToL))) and
    (nxt.step2FF == ((acts.act0 and jumpToL) or acts.act1))
  }

  // func_in 連続再入および goto 位置ラベルスキップの単体検証
  run nsx_3_3_005PureTest = {
    val st0 = initSeq3Pipeline
    val c1Acts = seq3ActiveInCycle(false, true, st0)
    val st1 = stepSeq3Pipeline(defaultResetConfig, B0, false, false, true, false, st0)
    // 2サイクル目にも再トリガすると act0 と act1 が同時に立つ（main-pipeline パターン）
    val c2Acts = seq3ActiveInCycle(false, true, st1)
    val st2 = stepSeq3Pipeline(defaultResetConfig, B0, false, false, false, true, st1)
    // goto を実行した次のサイクルは act1 がスキップされ act2 のみ有効になる
    val c3Acts = seq3ActiveInCycle(false, false, st2)
    all {
      assert(c1Acts.act0 and not(c1Acts.act1) and not(c1Acts.act2)),
      assert(c2Acts.act0 and c2Acts.act1 and not(c2Acts.act2)),
      assert(not(c3Acts.act0) and not(c3Acts.act1) and c3Acts.act2),
    }
  }

  run nsx_3_3_005TraceTest = {
    init.expect(nsx_3_3_005_inv)
      .then(step).expect(nsx_3_3_005_inv)
      .then(step).expect(nsx_3_3_005_inv)
      .then(step).expect(nsx_3_3_005_inv)
  }
}
