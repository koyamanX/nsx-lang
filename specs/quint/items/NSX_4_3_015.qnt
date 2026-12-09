// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-4.3-015 `[SHALL]` 独立した入力条件による異なる遷移要求がサイクルの末尾でともに有効なら、シミュレータは競合を警告し、クロックの立ち上がり直後の状態値を不定として扱わなければならない。
// END NSX SPEC

// 独立した条件による異なる状態遷移の実行時競合警告・不定状態の証明（Unit Q6）
module NSX_4_3_015 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var cond1: bool
  var cond2: bool
  var fsmState: int

  action init = {
    nondet c1 = Set(true, false).oneOf()
    nondet c2 = Set(true, false).oneOf()
    all {
      cond1' = c1,
      cond2' = c2,
      fsmState' = 0,
    }
  }

  action step = {
    nondet c1 = Set(true, false).oneOf()
    nondet c2 = Set(true, false).oneOf()
    val res = stepFsmState(
      defaultResetConfig, B0, 0, fsmState,
      { active: cond1, targetIdx: 1 },
      { active: cond2, targetIdx: 2 }
    )
    all {
      cond1' = c1,
      cond2' = c2,
      fsmState' = res.nextState,
    }
  }

  // @req NSX-4.3-014
  // @req NSX-4.3-015
  val nsx_4_3_015_inv = {
    val res = stepFsmState(
      defaultResetConfig, B0, 0, fsmState,
      { active: cond1, targetIdx: 1 },
      { active: cond2, targetIdx: 2 }
    )
    ((cond1 and cond2) implies (res.hazardWarn and res.nextState == -1)) and
    ((cond1 and not(cond2)) implies (not(res.hazardWarn) and res.nextState == 1)) and
    ((not(cond1) and cond2) implies (not(res.hazardWarn) and res.nextState == 2)) and
    ((not(cond1) and not(cond2)) implies (not(res.hazardWarn) and res.nextState == fsmState))
  }

  run nsx_4_3_015TraceTest = {
    init.expect(nsx_4_3_015_inv)
      .then(step).expect(nsx_4_3_015_inv)
  }
}
