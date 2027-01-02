// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-8.4-006 `[SHALL]` `match` の `_` を除く全アームのパターン集合が互いに素である場合、成立したアームの動作または式を並列選択（`any` と `else:` に等価）として有効にしなければならない。アーム間に重なりがある場合は、成立するアームのうち記述順で最初のアームの動作または式を優先選択（`alt` と `else:` に等価）として有効にしなければならない。
// END NSX SPEC

// match の互いに素なアーム（any/else 等価）と重なりアーム（alt/else 記述順優先）モデル
module NSX_8_4_006 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  pure def boolGuard(b: bool): Vec4 = if (b) [B1] else [B0]

  var b1: bool
  var b2: bool
  var b3: bool

  action init = {
    nondet x1 = Set(true, false).oneOf()
    nondet x2 = Set(true, false).oneOf()
    nondet x3 = Set(true, false).oneOf()
    all {
      b1' = x1,
      b2' = x2,
      b3' = x3,
    }
  }

  action step = init

  val nsx_8_4_006_inv = {
    val conds = [boolGuard(b1), boolGuard(b2), boolGuard(b3)]
    val anySel = evalAnySelect(true, conds)
    val altSel = evalAltSelect(true, conds)
    val disjoint = not(b1 and b2) and not(b1 and b3) and not(b2 and b3)
    // 互いに素な場合は any+else と alt+else の有効化結果が完全に一致する
    (disjoint implies (
      anySel.branchActive == altSel.branchActive and
      anySel.elseActive == altSel.elseActive
    )) and
    // 重なりがある場合は記述順で最初に成立するアームのみが有効になる
    ((b1 and b2) implies (altSel.branchActive == [true, false, false] and not(altSel.elseActive))) and
    ((not(b1) and b2 and b3) implies (altSel.branchActive == [false, true, false] and not(altSel.elseActive)))
  }

  run nsx_8_4_006PureTest = {
    val disjConds = [boolGuard(false), boolGuard(true), boolGuard(false)]
    val overConds = [boolGuard(true), boolGuard(true), boolGuard(false)]
    val noneConds = [boolGuard(false), boolGuard(false), boolGuard(false)]
    all {
      assert(evalAnySelect(true, disjConds) == evalAltSelect(true, disjConds)),
      assert(evalAltSelect(true, overConds).branchActive == [true, false, false]),
      assert(evalAnySelect(true, noneConds).elseActive and evalAltSelect(true, noneConds).elseActive),
    }
  }

  run nsx_8_4_006TraceTest = {
    init.expect(nsx_8_4_006_inv)
      .then(step).expect(nsx_8_4_006_inv)
      .then(step).expect(nsx_8_4_006_inv)
  }
}
