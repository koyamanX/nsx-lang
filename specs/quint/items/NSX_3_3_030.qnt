// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.3-030 `[SHALL]` 第6.5節に示すように、本体が1つの実行ステップからなる `while` は、条件が真の各サイクルに本体を起動し、最初に条件が偽となった次のサイクルに後続動作を有効にしなければならない。
// END NSX SPEC

// while ループの先頭条件判定・単一/複数ステップ本体終了時の遷移タイミング証明（Unit Q6）
module NSX_3_3_030 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var startNow: bool
  var condVal: bool
  var w2: While2State

  action init = {
    nondet s = Set(true, false).oneOf()
    nondet c = Set(true, false).oneOf()
    all {
      startNow' = s,
      condVal' = c,
      w2' = { w0FF: false, w1FF: false, afterFF: false },
    }
  }

  action step = {
    nondet c = Set(true, false).oneOf()
    all {
      startNow' = false,
      condVal' = c,
      w2' = stepWhile2(defaultResetConfig, B0, startNow, condVal, w2),
    }
  }

  // @req NSX-3.3-026
  // @req NSX-3.3-028
  // @req NSX-3.3-029
  val nsx_3_3_030_inv = {
    val outs = while2Outputs(startNow, condVal, w2)
    val nxt = stepWhile2(defaultResetConfig, B0, startNow, condVal, w2)
    // 条件偽での入口判定時は B0 を起動せず、次サイクルで S_after に抜ける
    (((startNow or w2.w0FF) and not(condVal)) implies (not(outs.runB0) and nxt.afterFF)) and
    // 2段本体では B1 と同時に condVal==false なら次サイクルで直ちに S_after へ抜ける
    ((w2.w1FF and not(condVal)) implies nxt.afterFF)
  }

  run nsx_3_3_030PureTest = {
    val st0 = { w0FF: false, w1FF: false, afterFF: false }
    // C1: start=1, cond=1 -> B0 実行
    val o1 = while2Outputs(true, true, st0)
    val st1 = stepWhile2(defaultResetConfig, B0, true, true, st0)
    // C2: w1FF=1, cond=0 -> B1 実行後、次サイクル直ちに afterFF=1（g07-whilemulti パターン）
    val o2 = while2Outputs(false, false, st1)
    val st2 = stepWhile2(defaultResetConfig, B0, false, false, st1)
    val o3 = while2Outputs(false, false, st2)
    all {
      assert(o1.runB0 and not(o1.runB1) and not(o1.runAfter)),
      assert(not(o2.runB0) and o2.runB1 and not(o2.runAfter)),
      assert(not(o3.runB0) and not(o3.runB1) and o3.runAfter),
    }
  }

  run nsx_3_3_030TraceTest = {
    init.expect(nsx_3_3_030_inv)
      .then(step).expect(nsx_3_3_030_inv)
      .then(step).expect(nsx_3_3_030_inv)
  }
}
