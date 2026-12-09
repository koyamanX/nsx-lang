// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.3-035 `[SHALL]` `for` の最後の実行ステップに脱出のための `goto` がなければ更新欄をそのサイクルの末尾で実行し、最後の実行ステップの条件付き `goto` が不成立なら次のサイクルの末尾で実行しなければならない。
// END NSX SPEC

// for 反復の初期化・更新配置・++/--高速脱出・goto 脱出時更新抑止の形式モデル検証（Unit Q6）
module NSX_3_3_035 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var startInit: bool
  var hasCond: bool
  var condVal: bool
  var condAfterInc: bool
  var hasGoto: bool
  var gotoTaken: bool
  var fSt: For2State

  action init = {
    nondet s = Set(true, false).oneOf()
    nondet hc = Set(true, false).oneOf()
    nondet c = Set(true, false).oneOf()
    nondet cn = Set(true, false).oneOf()
    nondet hg = Set(true, false).oneOf()
    nondet gt = Set(true, false).oneOf()
    all {
      startInit' = s,
      hasCond' = hc,
      condVal' = c,
      condAfterInc' = cn,
      hasGoto' = hg,
      gotoTaken' = gt,
      fSt' = initFor2State,
    }
  }

  action step = {
    nondet c = Set(true, false).oneOf()
    nondet cn = Set(true, false).oneOf()
    nondet gt = Set(true, false).oneOf()
    all {
      startInit' = false,
      hasCond' = hasCond,
      condVal' = c,
      condAfterInc' = cn,
      hasGoto' = hasGoto,
      gotoTaken' = gt,
      fSt' = stepFor2(
        defaultResetConfig, B0, startInit, hasCond, condVal, condAfterInc,
        false, hasGoto, gotoTaken, ForIncDecFast, fSt
      ),
    }
  }

  // @req NSX-3.3-035
  // @req NSX-3.3-037
  // @req NSX-3.3-044
  val nsx_3_3_035_inv = {
    val outs = for2Outputs(startInit, hasCond, condVal, false, hasGoto, gotoTaken, fSt)
    val nxt = stepFor2(
      defaultResetConfig, B0, startInit, hasCond, condVal, condAfterInc,
      false, hasGoto, gotoTaken, ForIncDecFast, fSt
    )
    // 脱出 goto が最後ステップで成立したとき更新せず直ちに after へ抜ける（NSX-3.3-044）
    ((fSt.step1FF and hasGoto and gotoTaken) implies (not(outs.runUpdate) and not(nxt.updFF) and nxt.afterFF)) and
    // 条件付き goto が不成立のときは次サイクルを S_update として更新のみ実行する（NSX-3.3-035）
    ((fSt.step1FF and hasGoto and not(gotoTaken)) implies (not(outs.runUpdate) and nxt.updFF)) and
    // goto なし・条件あり・++ 更新で次の condAfterInc が偽なら空白サイクルなしで afterFF へ進む（NSX-3.3-037）
    ((fSt.step1FF and not(hasGoto) and hasCond and not(condAfterInc)) implies nxt.afterFF)
  }

  run nsx_3_3_035PureTest = {
    // 1) g07-forjump-mark パターン（B1 で goto 不成立 -> 次サイクルが独立した S_update）
    val s0 = initFor2State
    val s1 = stepFor2(defaultResetConfig, B0, true, true, true, true, false, true, false, ForIncDecFast, s0)
    val s2 = stepFor2(defaultResetConfig, B0, false, true, true, true, false, true, false, ForIncDecFast, s1)
    val o2 = for2Outputs(false, true, true, false, true, false, s2)
    val s3 = stepFor2(defaultResetConfig, B0, false, true, true, false, false, true, false, ForIncDecFast, s2)
    val o3 = for2Outputs(false, true, true, false, true, false, s3)
    val s4 = stepFor2(defaultResetConfig, B0, false, true, true, false, false, true, false, ForIncDecFast, s3)
    val o4 = for2Outputs(false, true, true, false, true, false, s4)
    all {
      assert(o2.runB1 and not(o2.runUpdate)),
      assert(not(o3.runB0) and not(o3.runB1) and o3.runUpdate),
      assert(o4.runAfter),
    }
  }

  run nsx_3_3_035TraceTest = {
    init.expect(nsx_3_3_035_inv)
      .then(step).expect(nsx_3_3_035_inv)
      .then(step).expect(nsx_3_3_035_inv)
  }
}
