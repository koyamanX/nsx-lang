// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-5.3-036 `[SHALL]` Verilog HDL の双方向端子で駆動の強さが同じ場合、読み出し値は、各ビットについて全駆動元が解放していれば Z、駆動中の値がすべて一致すればその値、0と1が競合すれば X でなければならない。
// END NSX SPEC

// NSX-5.3-036 の形式モデルと証明（Unit Q2）
//
// 双方向（inout）端子に複数の同強度の駆動元が接続された場合、
// 全駆動元が Z なら Z、駆動値が一致すればその値、0 と 1 が競合すれば X になること
// （単位元 Z・可換性・結合性を含む）を記号モデル検査で証明する。
module NSX_5_3_036 {
  import values4.* from "../common/values4"

  var drv1: Vec4
  var drv2: Vec4
  var drv3: Vec4

  // @req NSX-5.3-036
  action init = {
    nondet d1_0 = Set(B0, B1, BX, BZ).oneOf()
    nondet d1_1 = Set(B0, B1, BX, BZ).oneOf()
    nondet d2_0 = Set(B0, B1, BX, BZ).oneOf()
    nondet d2_1 = Set(B0, B1, BX, BZ).oneOf()
    nondet d3_0 = Set(B0, B1, BX, BZ).oneOf()
    nondet d3_1 = Set(B0, B1, BX, BZ).oneOf()
    all {
      drv1' = [d1_0, d1_1],
      drv2' = [d2_0, d2_1],
      drv3' = [d3_0, d3_1],
    }
  }

  action step = {
    nondet d1_0 = Set(B0, B1, BX, BZ).oneOf()
    nondet d1_1 = Set(B0, B1, BX, BZ).oneOf()
    nondet d2_0 = Set(B0, B1, BX, BZ).oneOf()
    nondet d2_1 = Set(B0, B1, BX, BZ).oneOf()
    nondet d3_0 = Set(B0, B1, BX, BZ).oneOf()
    nondet d3_1 = Set(B0, B1, BX, BZ).oneOf()
    all {
      drv1' = [d1_0, d1_1],
      drv2' = [d2_0, d2_1],
      drv3' = [d3_0, d3_1],
    }
  }

  // 双方向バス解決関数の代数的性質と競合規則（全 4^6 = 4096 通りの駆動組合せに対して検証）
  // @req NSX-5.3-036
  val nsx_5_3_036_inv =
    // 1. Z は恒等元（解放している駆動元は他方を妨げない: NSX-3.1-017）
    (resolveVec4W(allZ(2), drv1, 2) == drv1) and
    // 2. 可換性（記述順・接続順に依存しない）
    (resolveVec4W(drv1, drv2, 2) == resolveVec4W(drv2, drv1, 2)) and
    // 3. 結合性（3本以上の駆動元の合成が順序に依存しない）
    (resolveVec4W(resolveVec4W(drv1, drv2, 2), drv3, 2) == resolveVec4W(drv1, resolveVec4W(drv2, drv3, 2), 2)) and
    // 4. 0 と 1 の競合ビットは必ず X になる
    (((drv1[0] == B0 and drv2[0] == B1) or (drv1[0] == B1 and drv2[0] == B0))
      implies (resolveVec4W(drv1, drv2, 2)[0] == BX))

  // 具体的な多駆動パターンを検証する単体テスト
  run inoutPureTest = {
    val busA = fromMsb([BZ, B1, B0, BZ])
    val busB = fromMsb([BZ, B1, B1, B0])
    // MSB→LSB: (Z+Z=Z), (1+1=1), (0+1=X), (Z+0=0)
    all {
      assert(resolveVec4(busA, busB) == fromMsb([BZ, B1, BX, B0])),
      assert(resolveVec4(allZ(4), allZ(4)) == allZ(4)),
    }
  }

  run inoutTraceTest = {
    init.expect(nsx_5_3_036_inv)
      .then(step).expect(nsx_5_3_036_inv)
  }
}
