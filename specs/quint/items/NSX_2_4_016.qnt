// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.4-016 `[SHALL]` `W#(a)` または `W#a` で幅を広げるときは元の最上位ビットを上位に複製しなければならない。
// END NSX SPEC

// NSX-2.4-016 の形式モデルと証明（Unit Q2）
//
// 明示的符号付き幅変換 `W#(a)` において、幅を広げるときは元の最上位ビットを上位に複製し、
// 幅を狭めるときは下位 W ビットを取り出すこと（NSX-2.4-016, 017）を検証する。
module NSX_2_4_016 {
  import values4.* from "../common/values4"

  var vec: Vec4

  // @req NSX-2.4-016
  action init = {
    nondet b0 = Set(B0, B1, BX, BZ).oneOf()
    nondet b1 = Set(B0, B1, BX, BZ).oneOf()
    nondet b2 = Set(B0, B1, BX, BZ).oneOf()
    nondet b3 = Set(B0, B1, BX, BZ).oneOf()
    all {
      vec' = [b0, b1, b2, b3],
    }
  }

  action step = {
    nondet b0 = Set(B0, B1, BX, BZ).oneOf()
    nondet b1 = Set(B0, B1, BX, BZ).oneOf()
    nondet b2 = Set(B0, B1, BX, BZ).oneOf()
    nondet b3 = Set(B0, B1, BX, BZ).oneOf()
    all {
      vec' = [b0, b1, b2, b3],
    }
  }

  // 全 4状態 4ビットベクトルについて:
  // 1. 8#(vec) の下位 4ビットは vec と一致し、上位 4ビット [4..7] はすべて vec[3]（元の MSB）になる
  // 2. 符号拡張した 8ビットを 4#(ext) で戻すと元の vec に一致する
  // 3. 2#(vec) は下位 2ビット vec[1:0] に一致する（NSX-2.4-017）
  // @req NSX-2.4-016
  val nsx_2_4_016_inv = {
    val ext = resizeSigned4(vec, 8)
    val back = resizeSigned4(ext, 4)
    val narrowed = resizeSigned4(vec, 2)
    ext.length() == 8 and
    ext[0] == vec[0] and ext[1] == vec[1] and ext[2] == vec[2] and ext[3] == vec[3] and
    ext[4] == vec[3] and ext[5] == vec[3] and ext[6] == vec[3] and ext[7] == vec[3] and
    back == vec and
    narrowed == slice4(vec, 1, 0)
  }

  // 仕様 L382〜L386 の具体例（8#(0b1101)=0xfd, 2#(4'd13)=2'b01 等）を検証
  run signExtPureTest = {
    val neg4 = fromMsb([B1, B1, B0, B1]) // 4'd13 (MSB=1)
    val pos4 = fromMsb([B0, B1, B0, B1]) // 4'd5  (MSB=0)
    all {
      assert(resizeSigned4(neg4, 8) == fromNat(8, 0xfd)),
      assert(resizeSigned4(pos4, 8) == fromNat(8, 0x05)),
      assert(resizeSigned4(neg4, 2) == fromMsb([B0, B1])),
    }
  }

  run signExtTraceTest = {
    init.expect(nsx_2_4_016_inv)
      .then(step).expect(nsx_2_4_016_inv)
  }
}
