// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.1-021 `[SHALL]` 明示幅のリテラルで、書かれた値のビット数が指定幅に足りないときは、左端の桁が `z` または `Z` なら上位を `Z` で埋め、それ以外なら0で埋めなければならない。
// END NSX SPEC

// NSX-2.1-021 の形式モデルと証明（Unit Q2）
//
// 明示幅リテラル（4'bz, 4'bz1, 4'b0z, 6'h3, 4'h13 等）のサイズ調整において、
// 書かれたビット数が指定幅に足りない場合、左端の桁が Z なら Z 拡張、それ以外は 0 拡張し、
// 超過時は下位ビットのみを残すこと（NSX-2.1-020, 021）を検証する。
module NSX_2_1_021 {
  import values4.* from "../common/values4"

  var raw2: Vec4
  var leftmostZ: bool
  var padded4: Vec4

  // @req NSX-2.1-021
  action init = {
    nondet b0 = Set(B0, B1, BZ).oneOf()
    nondet b1 = Set(B0, B1, BZ).oneOf()
    val lmZ = (b1 == BZ)
    val raw = [b0, b1]
    all {
      raw2' = raw,
      leftmostZ' = lmZ,
      padded4' = sizeBasedLiteral(raw, lmZ, 4),
    }
  }

  // @req NSX-2.1-021
  action step = {
    nondet b0 = Set(B0, B1, BZ).oneOf()
    nondet b1 = Set(B0, B1, BZ).oneOf()
    val lmZ = (b1 == BZ)
    val raw = [b0, b1]
    all {
      raw2' = raw,
      leftmostZ' = lmZ,
      padded4' = sizeBasedLiteral(raw, lmZ, 4),
    }
  }

  // 任意の 2ビット基底列と左端 Z フラグに対し、下位 2ビットを保ちつつ上位 2ビットが規則通り埋められる
  // @req NSX-2.1-021
  val nsx_2_1_021_inv =
    padded4.length() == 4 and
    padded4[0] == raw2[0] and
    padded4[1] == raw2[1] and
    (leftmostZ implies (padded4[2] == BZ and padded4[3] == BZ)) and
    (not(leftmostZ) implies (padded4[2] == B0 and padded4[3] == B0))

  // 仕様本文（2.1節 L242〜L250）の具体例を検証する単体テスト
  run nsx_2_1_021PureTest = {
    // 4'bz -> 4'bzzzz
    val lit_4bz = sizeBasedLiteral([BZ], true, 4)
    // 4'bz1 -> 4'bzzz1 (左端が Z なので上位も Z)
    val lit_4bz1 = sizeBasedLiteral(fromMsb([BZ, B1]), true, 4)
    // 4'b0z -> 4'b000z (左端が 0 なので上位は 0)
    val lit_4b0z = sizeBasedLiteral(fromMsb([B0, BZ]), false, 4)
    // 6'h3 -> 6'b000011
    val lit_6h3 = sizeBasedLiteral(fromNat(4, 3), false, 6)
    // 4'h13 -> 4'b0011 (指定幅超過時は上位を捨てる: NSX-2.1-020)
    val lit_4h13 = sizeBasedLiteral(fromNat(8, 0x13), false, 4)
    all {
      assert(lit_4bz == fromMsb([BZ, BZ, BZ, BZ])),
      assert(lit_4bz1 == fromMsb([BZ, BZ, BZ, B1])),
      assert(lit_4b0z == fromMsb([B0, B0, B0, BZ])),
      assert(lit_6h3 == fromNat(6, 3)),
      assert(lit_4h13 == fromNat(4, 3)),
    }
  }

  run nsx_2_1_021TraceTest = {
    init.expect(nsx_2_1_021_inv)
      .then(step).expect(nsx_2_1_021_inv)
  }
}
