// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.2-021 `[SHALL]` 連結要素の条件式 `if (c) t else f` では、`t` が幅を持つ場合は `t` を、`t` だけが幅なし整数の場合は `f` を幅の基準としなければならない。`t` と `f` がともに信号式の場合は[2.2-030](#nsx-2.2-030)に従わなければならない。
// END NSX SPEC

// NSX-2.2-021 の形式モデルと証明（Unit Q3）
//
// 連結要素の条件式 `if (c) t else f` の幅規則（t が信号なら t、t のみ整数なら f、
// 両方信号なら W(A) の T(A) を基準、else 省略と整数のみの連結要素はエラー）を検証する。
module NSX_2_2_021 {
  import values4.* from "../common/values4"
  import width.* from "../common/width"

  var wt: WidthTriple
  var wf: WidthTriple

  // @req NSX-2.2-021
  action init = {
    nondet vt = 1.to(8).oneOf()
    nondet dst = 0.to(4).oneOf()
    nondet dtt = 0.to(4).oneOf()
    nondet vf = 1.to(8).oneOf()
    nondet dsf = 0.to(4).oneOf()
    nondet dtf = 0.to(4).oneOf()
    all {
      wt' = { v: vt, s: vt + dst, t: vt + dst + dtt },
      wf' = { v: vf, s: vf + dsf, t: vf + dsf + dtf },
    }
  }

  action step = {
    nondet vt = 1.to(8).oneOf()
    nondet dst = 0.to(4).oneOf()
    nondet dtt = 0.to(4).oneOf()
    nondet vf = 1.to(8).oneOf()
    nondet dsf = 0.to(4).oneOf()
    nondet dtf = 0.to(4).oneOf()
    all {
      wt' = { v: vt, s: vt + dst, t: vt + dst + dtt },
      wf' = { v: vf, s: vf + dsf, t: vf + dsf + dtf },
    }
  }

  // 任意の整形式な分岐幅 (wt, wf) に対する条件式幅規則の証明
  // @req NSX-2.2-021
  val nsx_2_2_021_inv =
    // 1. else 省略の条件式は不正（NSX-2.2-013）
    (wCondExpr(false, SizedSig(wt), SizedSig(wf)) == InvalidWidth) and
    // 2. t が信号・f が整数なら T(wt) を基準とする
    (wCondExpr(true, SizedSig(wt), UnsizedInt) == SizedSig({ t: wt.t, v: wt.t, s: wt.t })) and
    // 3. t が整数・f が信号なら T(wf) を基準とする（NSX-2.2-021）
    (wCondExpr(true, UnsizedInt, SizedSig(wf)) == SizedSig({ t: wf.t, v: wf.t, s: wf.t })) and
    // 4. 両枝とも信号なら T(wt) を基準とする（NSX-2.2-030）
    (wCondExpr(true, SizedSig(wt), SizedSig(wf)) == SizedSig({ t: wt.t, v: wt.t, s: wt.t })) and
    // 5. 両枝とも整数の条件式は連結要素には使えない
    (wConcatElemCheck(wCondExpr(true, UnsizedInt, UnsizedInt)) == InvalidWidth)

  // 適合試験（conditional-literal-true-width, g04-condAB_mark, g04-condBA_mark, g04-ccDirect, g04-ccMark）検証
  run nsx_2_2_021PureTest = {
    // 1. conditional-literal-true-width: {1'b1, (if (flag) 17 else v[3])}
    val litTrueW = wCondExpr(true, UnsizedInt, SizedSig(wAtom(3)))
    val flag0Val = concat4(fromNat(1, 1), evalCondWithWidth(3, [B0], evalDirectInt(3, 17), fromNat(3, 6)))
    val flag1Val = concat4(fromNat(1, 1), evalCondWithWidth(3, [B1], evalDirectInt(3, 17), fromNat(3, 6)))
    // 2. g04-condAB_mark: {1'b1, (if (c) a[4] else b[8])} -> 基準幅 4
    val abW = wCondExpr(true, SizedSig(wAtom(4)), SizedSig(wAtom(8)))
    val abC0 = concat4(fromNat(1, 1), evalCondWithWidth(4, [B0], fromNat(4, 13), fromNat(8, 166)))
    val abC1 = concat4(fromNat(1, 1), evalCondWithWidth(4, [B1], fromNat(4, 13), fromNat(8, 166)))
    // 3. g04-condBA_mark: {1'b1, (if (c) b[8] else a[4])} -> 基準幅 8
    val baW = wCondExpr(true, SizedSig(wAtom(8)), SizedSig(wAtom(4)))
    val baC0 = concat4(fromNat(1, 1), evalCondWithWidth(8, [B0], fromNat(8, 166), fromNat(4, 13)))
    val baC1 = concat4(fromNat(1, 1), evalCondWithWidth(8, [B1], fromNat(8, 166), fromNat(4, 13)))
    // 4. g04-ccMark vs g04-ccDirect: (a[4] + 4'd7) を連結内では 4bit(4)、直接代入先 q[20] では 20bit(20)
    val ccMarkC1 = concat4(fromNat(1, 1), evalCondWithWidth(4, [B1], add4(fromNat(4, 13), fromNat(4, 7), 4), fromNat(4, 15)))
    val ccMarkC0 = concat4(fromNat(1, 1), evalCondWithWidth(4, [B0], add4(fromNat(4, 13), fromNat(4, 7), 4), fromNat(4, 15)))
    val ccDirectC1 = evalCondWithWidth(20, [B1], add4(fromNat(4, 13), fromNat(4, 7), 20), fromNat(4, 15))
    all {
      assert(litTrueW == SizedSig(wAtom(3))),
      assert(flag0Val == fromNat(4, 14)),
      assert(flag1Val == fromNat(4, 9)),
      assert(abW == SizedSig(wAtom(4))),
      assert(abC0 == fromNat(5, 22)),
      assert(abC1 == fromNat(5, 29)),
      assert(baW == SizedSig(wAtom(8))),
      assert(baC0 == fromNat(9, 269)),
      assert(baC1 == fromNat(9, 422)),
      assert(ccMarkC1 == fromNat(5, 20)),
      assert(ccMarkC0 == fromNat(5, 31)),
      assert(ccDirectC1 == fromNat(20, 20)),
    }
  }

  run nsx_2_2_021TraceTest = {
    init.expect(nsx_2_2_021_inv)
      .then(step).expect(nsx_2_2_021_inv)
  }
}
