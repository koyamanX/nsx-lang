// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.4-007 `[SHALL]` `a[i:j]` の結果は元の i 番を最上位とし、j 番を最下位とする順に1ビットずつ並べなければならない。
// END NSX SPEC

// NSX-2.4-007 の形式モデルと証明（Unit Q2）
//
// `a[i:j]` スライスは i 番を最上位、j 番を最下位として並べる。
// 特にビット逆順スライス `a[0:3]` の対合性（2回適用で元に戻る）および
// 第2.4節 Format 回路・付録A.3 Acc 回路の具体的なビット並びを検証する。
module NSX_2_4_007 {
  import values4.* from "../common/values4"

  var vec: Vec4

  // @req NSX-2.4-007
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

  // 全 256 通りの 4状態 4ビットベクトルに対し成立するスライス規則:
  // 1. 正順全幅スライス v[3:0] は恒等変換
  // 2. 逆順スライス v[0:3] は MSB が v[0], LSB が v[3] になる
  // 3. 逆順スライスを 2回適用すると元のベクトルに戻る（対合性）
  // @req NSX-2.4-007
  val nsx_2_4_007_inv =
    (slice4(vec, 3, 0) == vec) and
    (slice4(vec, 0, 3) == [vec[3], vec[2], vec[1], vec[0]]) and
    (slice4(slice4(vec, 0, 3), 0, 3) == vec)

  // 第2.4節 Format 回路例（L386〜L398）と付録A.3 Acc のビット逆順連結を検証
  run formatCircuitTest = {
    val bits = fromMsb([B1, B1, B0, B1]) // 4'b1101
    val reversed = slice4(bits, 0, 3)    // 4'b1011
    val padded = resizeUnsigned4(bits, 8) // 8'h0d
    val extended = resizeSigned4(bits, 8) // 8'hfd
    // Acc: r = 8 (a+b = 3+5), a = 3 -> word = {r, a[0:3]} = 0x8C = 140
    val accWord = concat4(fromNat(4, 8), slice4(fromNat(4, 3), 0, 3))
    all {
      assert(reversed == fromMsb([B1, B0, B1, B1])),
      assert(padded == fromNat(8, 0x0d)),
      assert(extended == fromNat(8, 0xfd)),
      assert(accWord == fromNat(8, 140)),
    }
  }

  run nsx_2_4_007TraceTest = {
    init.expect(nsx_2_4_007_inv)
      .then(step).expect(nsx_2_4_007_inv)
  }
}
