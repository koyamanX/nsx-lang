// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.2-025 `[SHALL]` 信号同士の乗算の `W` は `(Tₗ+Tᵣ, max(Vₗ,Vᵣ), max(Vₗ,Vᵣ))` でなければならない。
// END NSX SPEC

// NSX-2.2-025 の形式モデルと証明（Unit Q3）
//
// 1. 全9種類の幅3つ組結合子（加減算・乗算・ビット二項・反転・動的/定数シフト・述語・条件・連結）が
//    整形式不変条件 `1 <= V <= S <= T` を帰納的に保存すること
// 2. 乗算が T を増やして V/S を据え置き、後続の加算や定数シフトで T が S へ昇格すること
//    （仕様 L282, L300 の `a*b`, `a*b+a`, `(a*b)*a` の一般法則）
// を Apalache で全幅組合せについて記号証明する。
module NSX_2_2_025 {
  import values4.* from "../common/values4"
  import width.* from "../common/width"

  var wl: WidthTriple
  var wr: WidthTriple
  var wa: int
  var wb: int

  // @req NSX-2.2-025
  action init = {
    nondet v1 = 1.to(8).oneOf()
    nondet ds1 = 0.to(4).oneOf()
    nondet dt1 = 0.to(4).oneOf()
    nondet v2 = 1.to(8).oneOf()
    nondet ds2 = 0.to(4).oneOf()
    nondet dt2 = 0.to(4).oneOf()
    nondet a0 = 1.to(8).oneOf()
    nondet b0 = 1.to(8).oneOf()
    all {
      wl' = { v: v1, s: v1 + ds1, t: v1 + ds1 + dt1 },
      wr' = { v: v2, s: v2 + ds2, t: v2 + ds2 + dt2 },
      wa' = a0,
      wb' = b0,
    }
  }

  action step = {
    nondet v1 = 1.to(8).oneOf()
    nondet ds1 = 0.to(4).oneOf()
    nondet dt1 = 0.to(4).oneOf()
    nondet v2 = 1.to(8).oneOf()
    nondet ds2 = 0.to(4).oneOf()
    nondet dt2 = 0.to(4).oneOf()
    nondet a1 = 1.to(8).oneOf()
    nondet b1 = 1.to(8).oneOf()
    all {
      wl' = { v: v1, s: v1 + ds1, t: v1 + ds1 + dt1 },
      wr' = { v: v2, s: v2 + ds2, t: v2 + ds2 + dt2 },
      wa' = a1,
      wb' = b1,
    }
  }

  // 任意の整形式幅3つ組 (wl, wr) および任意幅 (wa, wb) に対する不変条件
  // @req NSX-2.2-024
  // @req NSX-2.2-025
  // @req NSX-2.2-026
  // @req NSX-2.2-027
  // @req NSX-2.2-028
  // @req NSX-2.2-029
  // @req NSX-2.2-030
  // @req NSX-2.2-031
  val nsx_2_2_025_inv = {
    val prodAB = wMul(wAtom(wa), wAtom(wb))
    // 1. すべての幅結合子における束不変条件 1 <= V <= S <= T の保存
    validTriple(wAddSub(wl, wr)) and
    validTriple(wMul(wl, wr)) and
    validTriple(wBitBin(wl, wr)) and
    validTriple(wBitNot(wl)) and
    validTriple(wDynShift(wl, wr)) and
    validTriple(wConstShift(wl)) and
    validTriple(wPred) and
    validTriple(wCondSignal(wl, wr)) and
    validTriple(wConcat2(wl, wr)) and
    // 2. 乗算の T 拡大と V/S 保持、および加算・シフトによる昇格法則
    (prodAB == { t: wa + wb, v: maxInt(wa, wb), s: maxInt(wa, wb) }) and
    (wAddSub(prodAB, wAtom(wa)).s == wa + wb) and
    (wMul(prodAB, wAtom(wa)).s == maxInt(wa, wb)) and
    (wConstShift(prodAB).s == wa + wb) and
    (wDynShift(prodAB, wAtom(4)).s == maxInt(wa, wb))
  }

  // 仕様 L282, L300 と direct-shift-versus-self-width.nsx の具体値検証
  run nsx_2_2_025PureTest = {
    val a = wAtom(3)
    val b = wAtom(5)
    val n = wAtom(4)
    val ab = wMul(a, b)
    // direct-shift-versus-self-width: a=9 (4bit), bits=2 (3bit)
    val shiftW = wDynShift(wAtom(4), wAtom(3))
    val wideEvalW = directEvalWidth(8, SizedSig(shiftW))
    val wideOut = shlNat4(fromNat(4, 9), 2, wideEvalW)
    val markedOut = concat4(fromNat(1, 1), shlNat4(fromNat(4, 9), 2, shiftW.s))
    all {
      assert(ab == { t: 8, v: 5, s: 5 }),
      assert(wAddSub(ab, a) == { t: 8, v: 5, s: 8 }),
      assert(wMul(ab, a) == { t: 11, v: 5, s: 5 }),
      assert(wConstShift(ab) == { t: 8, v: 8, s: 8 }),
      assert(wDynShift(ab, n) == { t: 8, v: 5, s: 5 }),
      assert(shiftW == { t: 4, v: 4, s: 4 }),
      assert(wideEvalW == 8),
      assert(wideOut == fromNat(8, 36)),
      assert(markedOut == fromNat(5, 20)),
    }
  }

  run nsx_2_2_025TraceTest = {
    init.expect(nsx_2_2_025_inv)
      .then(step).expect(nsx_2_2_025_inv)
  }
}
