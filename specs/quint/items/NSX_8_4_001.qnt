// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-8.4-001 `[SHALL]` `match (対象) { パターン => 本体, … }` は、値の式位置では選択されたアームの式の値を返す `match` 式として、動作文の位置では選択されたアームの動作を有効にする `match` 文として動作しなければならない。対象式（コンマ区切りのタプル対象を含む）は、`match` が有効なサイクルに高々1回だけ評価しなければならない。
// END NSX SPEC

// match 式・match 文の単一評価保証および選択アーム値・動作有効化モデル
module NSX_8_4_001 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  type MatchOnceResult = {
    evalCount: int,
    selectedValue: int,
    armActive: List[bool],
    wildcardActive: bool,
  }

  // active=true のサイクルに対象式をちょうど1回評価し、3つの非 `_` アームと末尾 `_` で共有する
  pure def evalMatchOnce3(
    active: bool,
    targetVal: int,
    armTargets: List[int],
    armVals: List[int],
    wildVal: int
  ): MatchOnceResult = {
    if (not(active)) {
      {
        evalCount: 0,
        selectedValue: 0,
        armActive: [false, false, false],
        wildcardActive: false,
      }
    } else {
      val c0 = if (targetVal == armTargets[0]) [B1] else [B0]
      val c1 = if (targetVal == armTargets[1]) [B1] else [B0]
      val c2 = if (targetVal == armTargets[2]) [B1] else [B0]
      val sel = evalAltSelect(true, [c0, c1, c2])
      val chosen =
        if (sel.branchActive[0]) armVals[0]
        else if (sel.branchActive[1]) armVals[1]
        else if (sel.branchActive[2]) armVals[2]
        else wildVal
      {
        evalCount: 1,
        selectedValue: chosen,
        armActive: sel.branchActive,
        wildcardActive: sel.elseActive,
      }
    }
  }

  var activeNow: bool
  var targetIn: int

  action init = {
    nondet a = Set(true, false).oneOf()
    nondet t = 0.to(5).oneOf()
    all {
      activeNow' = a,
      targetIn' = t,
    }
  }

  action step = init

  val nsx_8_4_001_inv = {
    val res = evalMatchOnce3(activeNow, targetIn, [1, 2, 3], [10, 20, 30], 99)
    val activeArms =
      (if (res.armActive[0]) 1 else 0) +
      (if (res.armActive[1]) 1 else 0) +
      (if (res.armActive[2]) 1 else 0) +
      (if (res.wildcardActive) 1 else 0)
    (res.evalCount <= 1) and
    (not(activeNow) implies (res.evalCount == 0 and activeArms == 0)) and
    (activeNow implies (
      res.evalCount == 1 and
      activeArms == 1 and
      ((targetIn == 1) implies (res.armActive[0] and res.selectedValue == 10)) and
      ((targetIn == 2) implies (res.armActive[1] and res.selectedValue == 20)) and
      ((targetIn == 3) implies (res.armActive[2] and res.selectedValue == 30)) and
      ((targetIn != 1 and targetIn != 2 and targetIn != 3) implies
        (res.wildcardActive and res.selectedValue == 99))
    ))
  }

  run nsx_8_4_001PureTest = {
    val rHit = evalMatchOnce3(true, 2, [1, 2, 3], [10, 20, 30], 99)
    val rWild = evalMatchOnce3(true, 4, [1, 2, 3], [10, 20, 30], 99)
    val rIdle = evalMatchOnce3(false, 2, [1, 2, 3], [10, 20, 30], 99)
    all {
      assert(rHit.evalCount == 1 and rHit.selectedValue == 20 and rHit.armActive == [false, true, false]),
      assert(rWild.evalCount == 1 and rWild.selectedValue == 99 and rWild.wildcardActive),
      assert(rIdle.evalCount == 0 and not(rIdle.wildcardActive)),
    }
  }

  run nsx_8_4_001TraceTest = {
    init.expect(nsx_8_4_001_inv)
      .then(step).expect(nsx_8_4_001_inv)
      .then(step).expect(nsx_8_4_001_inv)
  }
}
