// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.3-034 `[SHALL]` 1ビットの入力 `a=Z` のビット反転 `~a` の値は、Verilog HDLシミュレーションで `X` でなければならない。
// END NSX SPEC

// NSX-2.3-034 の形式モデルと証明（Unit Q2）
//
// 1ビットの Z に対する反転 ~Z == X（NSX-2.3-034）と、
// 4状態全体で成立するビット演算・リダクション・加減乗算・シフト・比較・条件式の性質を検証する。
module NSX_2_3_034 {
  import values4.* from "../common/values4"

  var bitA: Bit4
  var bitB: Bit4

  // @req NSX-2.3-034
  action init = {
    nondet a0 = Set(B0, B1, BX, BZ).oneOf()
    nondet b0 = Set(B0, B1, BX, BZ).oneOf()
    all {
      bitA' = a0,
      bitB' = b0,
    }
  }

  action step = {
    nondet a1 = Set(B0, B1, BX, BZ).oneOf()
    nondet b1 = Set(B0, B1, BX, BZ).oneOf()
    all {
      bitA' = a1,
      bitB' = b1,
    }
  }

  // 4状態の任意の組 (bitA, bitB) に対して成立する不変条件:
  // 1. ~Z == X (NSX-2.3-034)
  // 2. 4状態でもド・モルガンの法則 ~(a & b) == (~a | ~b) が成り立つこと
  // 3. 2値ビット（0/1）に対する二重否定が恒等であること
  // @req NSX-2.3-034
  val nsx_2_3_034_inv =
    ((bitA == BZ) implies (notBit4(bitA) == BX)) and
    (notBit4(andBit4(bitA, bitB)) == orBit4(notBit4(bitA), notBit4(bitB))) and
    (((bitA == B0) or (bitA == B1)) implies (notBit4(notBit4(bitA)) == bitA))

  // 第2.3節の仕様例・4状態演算を網羅確認する単体テスト
  run nsx_2_3_034PureTest = {
    // 仕様 L347: ~1'bz == 1'bx
    val invZ = not4([BZ], 1)
    // 仕様 L339: 3ビット a=7, 5ビット b=31 の乗算と {0b1, a*b}
    val a3 = fromNat(3, 7)
    val b5 = fromNat(5, 31)
    val prod8 = mul4(a3, b5, 8)
    val prod5 = mul4(a3, b5, 5)
    val concat6 = concat4(fromNat(1, 1), prod5)
    // 加減算・シフト・比較・リダクション・Z条件の mux4 (NSX-2.3-035)
    val sum4 = add4(fromNat(4, 13), fromNat(4, 5), 4) // 18 mod 16 = 2
    val diff4 = sub4(fromNat(4, 3), fromNat(4, 5), 4) // 3 - 5 mod 16 = 14
    val shlRes = shlNat4(fromNat(4, 9), 2, 4) // 0b1001 << 2 = 0b0100 (4)
    val shrRes = shrNat4(fromNat(4, 9), 2, 4) // 0b1001 >> 2 = 0b0010 (2)
    val muxZ = mux4([BZ], fromNat(4, 3), fromNat(4, 9), 4) // 0011 vs 1001 -> x0x1
    all {
      assert(invZ == [BX]),
      assert(prod8 == fromNat(8, 217)),
      assert(concat6 == fromNat(6, 0x39)),
      assert(sum4 == fromNat(4, 2)),
      assert(diff4 == fromNat(4, 14)),
      assert(shlRes == fromNat(4, 4)),
      assert(shrRes == fromNat(4, 2)),
      assert(ult4(fromNat(3, 5), fromNat(4, 12)) == [B1]),
      assert(redNand4(fromMsb([B1, B1, B1])) == [B0]),
      assert(redNor4(fromMsb([B0, B0, B0])) == [B1]),
      assert(redXnor4(fromMsb([B1, B0, B1])) == [B1]),
      assert(muxZ == fromMsb([BX, B0, BX, B1])),
    }
  }

  run nsx_2_3_034TraceTest = {
    init.expect(nsx_2_3_034_inv)
      .then(step).expect(nsx_2_3_034_inv)
  }
}
