// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-8.4-007 `[SHALL]` `seq` の直下に置いた `match` 文には全体で1つの実行ステップを割り当て、後続の動作を次の実行ステップで有効にしなければならない。
// END NSX SPEC

// seq 直下の match 文への 1 実行ステップ割当と次サイクル後続ステップ進行モデル
module NSX_8_4_007 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var funcTrig: bool
  var armJumpsToStep2: bool
  var pipe: Seq3PipelineState

  action init = {
    nondet ft = Set(true, false).oneOf()
    nondet jp = Set(true, false).oneOf()
    all {
      funcTrig' = ft,
      armJumpsToStep2' = jp,
      pipe' = initSeq3Pipeline,
    }
  }

  action step = {
    nondet ft = Set(true, false).oneOf()
    nondet jp = Set(true, false).oneOf()
    all {
      funcTrig' = ft,
      armJumpsToStep2' = jp,
      pipe' = stepSeq3Pipeline(defaultResetConfig, B0, false, false, funcTrig, armJumpsToStep2, pipe),
    }
  }

  val nsx_8_4_007_inv = {
    val acts = seq3ActiveInCycle(false, funcTrig, pipe)
    val nxt = stepSeq3Pipeline(defaultResetConfig, B0, false, false, funcTrig, armJumpsToStep2, pipe)
    // Step 0 に置いた match 文は 1 ステップを占め、goto なしなら次サイクルで Step 1、goto ありならジャンプ先 Step 2 が有効になる
    (seqStepCost(SeqMatchStmt) == 1) and
    ((acts.act0 and not(armJumpsToStep2)) implies (nxt.step1FF and (nxt.step2FF == acts.act1))) and
    ((acts.act0 and armJumpsToStep2) implies (not(nxt.step1FF) and nxt.step2FF))
  }

  run nsx_8_4_007PureTest = {
    val st0 = initSeq3Pipeline
    // Cycle 1: Step 0 の match 文が起動（goto なし）
    val c1 = seq3ActiveInCycle(false, true, st0)
    val st1 = stepSeq3Pipeline(defaultResetConfig, B0, false, false, true, false, st0)
    // Cycle 2: 後続の Step 1 が次のサイクルで有効になる
    val c2 = seq3ActiveInCycle(false, false, st1)
    all {
      assert(seqStepCost(SeqMatchStmt) == 1),
      assert(c1.act0 and not(c1.act1) and not(c1.act2)),
      assert(not(c2.act0) and c2.act1 and not(c2.act2)),
    }
  }

  run nsx_8_4_007TraceTest = {
    init.expect(nsx_8_4_007_inv)
      .then(step).expect(nsx_8_4_007_inv)
      .then(step).expect(nsx_8_4_007_inv)
  }
}
