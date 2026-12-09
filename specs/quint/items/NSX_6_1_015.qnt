// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-6.1-015 `[SHALL]` 実行中の手続きは、非同期リセットではリセットの有効化時に、同期リセットではリセット中のクロックの立ち上がりで停止しなければならない。
// END NSX SPEC
module NSX_6_1_015 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  run itemTest = {
    val st0 = { active: true, argReg: [B1], step0: false, step1: true, step2: false, step3: false }
    val reqs = { hasStart: true, hasArgs: false, argVal: [B0], hasFinish: false }
    val stRst = stepProcSeq(defaultResetConfig, B1, [B0], reqs, st0, 1)
    assert(not(stRst.active) and not(stRst.step0) and not(stRst.step1))
  }
}
