// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.2-008 `[SHALL NOT]` 左項の信号幅からの推定が必要な二項演算では、整数を左項、信号を右項に書いてはならない。
// END NSX SPEC

// NSX-2.2-008 の形式モデルと証明（Unit Q3）
//
// `1 + a` や `1 - a` のように「左項が幅なし整数・右項が信号」の二項演算は
// 左項の信号幅から右項を推定する規則と逆向きになるため禁止される（InvalidWidth）。
// 一方、`a + 17` のような「左項が信号・右項が整数」は許可され、有効な幅を得ることを検証する。
module NSX_2_2_008 {
  import values4.* from "../common/values4"
  import width.* from "../common/width"

  var wl: WidthTriple
  var kind: BinWidthKind

  // @req NSX-2.2-008
  action init = {
    nondet v0 = 1.to(8).oneOf()
    nondet ds0 = 0.to(4).oneOf()
    nondet dt0 = 0.to(4).oneOf()
    nondet k0 = Set(OpAddSub, OpBitwise, OpMul).oneOf()
    all {
      wl' = { v: v0, s: v0 + ds0, t: v0 + ds0 + dt0 },
      kind' = k0,
    }
  }

  action step = {
    nondet v1 = 1.to(8).oneOf()
    nondet ds1 = 0.to(4).oneOf()
    nondet dt1 = 0.to(4).oneOf()
    nondet k1 = Set(OpAddSub, OpBitwise, OpMul).oneOf()
    all {
      wl' = { v: v1, s: v1 + ds1, t: v1 + ds1 + dt1 },
      kind' = k1,
    }
  }

  // 任意の整形式信号幅 wl と二項演算種別 kind に対し:
  // 1. 左項が幅なし整数・右項が信号なら必ず InvalidWidth（拒否）
  // 2. 左項が信号・右項が幅なし整数なら必ず有効な幅3つ組になる（受理）
  // @req NSX-2.2-008
  val nsx_2_2_008_inv =
    (wBinExpr(kind, UnsizedInt, SizedSig(wl)) == InvalidWidth) and
    (match wBinExpr(kind, SizedSig(wl), UnsizedInt) {
      | SizedSig(res) => validTriple(res)
      | _ => false
    })

  // 適合試験（g04-deccontext, g04-padd_mark, g04-pintadd, g04-rsub, g04-intAfter4, g04-intarg8_4）の検証
  run nsx_2_2_008PureTest = {
    val a4 = SizedSig(wAtom(4))
    // g04-pintadd / g04-rsub: 1 + a, 1 - a はエラー
    val badAdd = wBinExpr(OpAddSub, UnsizedInt, a4)
    val badSub = wBinExpr(OpAddSub, UnsizedInt, a4)
    // g04-padd_mark: {1'b1, (a+1)} で a=13(4bit) -> a+1 は 4bit の 14 -> {1, 14} = 30
    val markAddW = wBinExpr(OpAddSub, a4, UnsizedInt)
    val markVal = concat4(fromNat(1, 1), add4(fromNat(4, 13), fromNat(4, 1), 4))
    // g04-deccontext: q[20] = a[4] + 17 で a=13 -> 直接転送先幅 20 で計算して 30
    val directVal = evalDirectAddInt(20, fromNat(4, 13), 17)
    // g04-intAfter4: q[4] = (15+1)/2 -> 整数計算後に 4bit 化して 8
    val intAfter4 = evalDirectInt(4, (15 + 1) / 2)
    // g04-intarg8_4: 実引数 26 を 4bit 仮引数へ渡すと下位 4bit の 10
    val intArg8to4 = evalDirectInt(4, 26)
    all {
      assert(badAdd == InvalidWidth),
      assert(badSub == InvalidWidth),
      assert(markAddW == SizedSig(wAtom(4))),
      assert(markVal == fromNat(5, 30)),
      assert(directVal == fromNat(20, 30)),
      assert(intAfter4 == fromNat(4, 8)),
      assert(intArg8to4 == fromNat(4, 10)),
    }
  }

  run nsx_2_2_008TraceTest = {
    init.expect(nsx_2_2_008_inv)
      .then(step).expect(nsx_2_2_008_inv)
  }
}
