// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-6.2-012 `[SHALL]` 時間を比較する試験では、シミュレーションの経過時刻と `_time` の値を個別に記録しなければならない。
// END NSX SPEC
module NSX_6_2_012 {
  import elab_sim.* from "../common/elab_sim"

  run itemTest = {
    val t3 = computeEventTimeNs(5, 10, 3)
    val t7 = computeEventTimeNs(5, 10, 7)
    assert(t3 == 25 and t7 == 65 and nextSimTime(2) == 3)
  }
}
