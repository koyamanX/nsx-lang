// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-6.5-006 `[SHALL]` E1〜E5 の各立ち上がり直後の `count` は順に `1,2,2,2,2` でなければならない。
// END NSX SPEC
module NSX_6_5_006 {
  import normative_scenarios.* from "../common/normative_scenarios"

  run itemTest = {
    val w = runWorkedE1ToE5
    assert(w._1 == [false, false, false, true, false] and w._2 == [1, 2, 2, 2, 2])
  }
}
