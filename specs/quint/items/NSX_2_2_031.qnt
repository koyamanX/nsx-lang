// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-2.2-031 `[SHALL]` 連結の `W` は、各要素について合計した `(ΣT, ΣS, ΣS)` でなければならない。
// END NSX SPEC

// NSX-2.2-031 の形式モデルと証明（Unit Q3）
//
// 1. 連結の結合法則 `{ {e1, e2}, e3 } == { e1, {e2, e3} } == { e1, e2, e3 }` と整形式性
// 2. 適合試験 `suite001.nsx` の全 10 式（q0〜q9）に対する S(E) の完全一致
// を検証する。
module NSX_2_2_031 {
  import values4.* from "../common/values4"
  import width.* from "../common/width"

  var e1: WidthTriple
  var e2: WidthTriple
  var e3: WidthTriple

  // @req NSX-2.2-031
  action init = {
    nondet v1 = 1.to(8).oneOf()
    nondet ds1 = 0.to(4).oneOf()
    nondet dt1 = 0.to(4).oneOf()
    nondet v2 = 1.to(8).oneOf()
    nondet ds2 = 0.to(4).oneOf()
    nondet dt2 = 0.to(4).oneOf()
    nondet v3 = 1.to(8).oneOf()
    nondet ds3 = 0.to(4).oneOf()
    nondet dt3 = 0.to(4).oneOf()
    all {
      e1' = { v: v1, s: v1 + ds1, t: v1 + ds1 + dt1 },
      e2' = { v: v2, s: v2 + ds2, t: v2 + ds2 + dt2 },
      e3' = { v: v3, s: v3 + ds3, t: v3 + ds3 + dt3 },
    }
  }

  action step = {
    nondet v1 = 1.to(8).oneOf()
    nondet ds1 = 0.to(4).oneOf()
    nondet dt1 = 0.to(4).oneOf()
    nondet v2 = 1.to(8).oneOf()
    nondet ds2 = 0.to(4).oneOf()
    nondet dt2 = 0.to(4).oneOf()
    nondet v3 = 1.to(8).oneOf()
    nondet ds3 = 0.to(4).oneOf()
    nondet dt3 = 0.to(4).oneOf()
    all {
      e1' = { v: v1, s: v1 + ds1, t: v1 + ds1 + dt1 },
      e2' = { v: v2, s: v2 + ds2, t: v2 + ds2 + dt2 },
      e3' = { v: v3, s: v3 + ds3, t: v3 + ds3 + dt3 },
    }
  }

  // 連結の整形式性・結合性・和の法則
  // @req NSX-2.2-031
  val nsx_2_2_031_inv = {
    val leftAssoc = wConcat2(wConcat2(e1, e2), e3)
    val rightAssoc = wConcat2(e1, wConcat2(e2, e3))
    val flatList = wConcatList([e1, e2, e3])
    validTriple(flatList) and
    (leftAssoc == rightAssoc) and
    (leftAssoc == flatList) and
    (wConcat2(e1, e2).s == e1.s + e2.s) and
    (wConcat2(e1, e2).t == e1.t + e2.t)
  }

  // 適合試験 specs/compliance/cases/expressions/width/combinations/suite001.nsx の全10式（q0〜q9）を検証
  run suite001WidthTest = {
    val a = wAtom(3)
    val b = wAtom(5)
    val c = wAtom(2)
    val d = wAtom(7)
    val e = wAtom(9)
    val n = wAtom(4)

    // q0 = {0b1, ((a - a) | (d ^ a))} -> msb(7)
    val w_q0 = wBitBin(wAddSub(a, a), wBitBin(d, a))

    // q1 = {0b1, ((((n + n) ^ !(n)) >> ((e >> 1) == (b && d))) ^ (((e | b) * b) < ((b >> 1) >> 1))) ^
    //            (if (c) (((a >> n) == (c && c)) & {(d << 1), {e, e}})
    //             else ((if (c) !(e) else (c < n)) << ({a, d} == {b, c})))} -> msb(25)
    val q1_left = wBitBin(
      wDynShift(wBitBin(wAddSub(n, n), wPred), wPred),
      wPred
    )
    val q1_right_t = wBitBin(wPred, wConcat2(wConstShift(d), wConcat2(e, e)))
    val q1_right_f = wDynShift(wCondSignal(wPred, wPred), wPred)
    val w_q1 = wBitBin(q1_left, wCondSignal(q1_right_t, q1_right_f))

    // q2 = {0b1, {e, a}} -> msb(12)
    val w_q2 = wConcat2(e, a)

    // q3 = {0b1, e} -> msb(9)
    val w_q3 = e

    // q4 = {0b1, (if (c) {d, (~(e) << ((if (c) e else a) ^ (n ^ c)))}
    //             else ((~(d) - (a >> e)) | (b ^ (if (c) e else e))) >> 1)} -> msb(16)
    val q4_t = wConcat2(d, wDynShift(wBitNot(e), wBitBin(wCondSignal(e, a), wBitBin(n, c))))
    val q4_f = wConstShift(wBitBin(wAddSub(wBitNot(d), wDynShift(a, e)), wBitBin(b, wCondSignal(e, e))))
    val w_q4 = wCondSignal(q4_t, q4_f)

    // q5 = {0b1, (((a << (d * e)) == ((d - d) ^ !(n))) << (((if (c) a else b) ^ (c & a)) << ((c >> 1) & (b == d))))} -> msb(1)
    val w_q5 = wDynShift(wPred, wDynShift(wBitBin(wCondSignal(a, b), wBitBin(c, a)), wBitBin(wConstShift(c), wPred)))

    // q6 = {0b1, d} -> msb(7)
    val w_q6 = d

    // q7 = {0b1, a} -> msb(3)
    val w_q7 = a

    // q8 = {0b1, {((~(n == d) * (b * (c - b))) << 1),
    //             (if (c) (d << 1) else (((e ^ b) & (if (c) d else a)) == (!(d) == (e == c))))}} -> msb(18)
    val q8_hi = wConstShift(wMul(wBitNot(wPred), wMul(b, wAddSub(c, b))))
    val q8_lo = wCondSignal(wConstShift(d), wPred)
    val w_q8 = wConcat2(q8_hi, q8_lo)

    // q9 = {0b1, (if (c) d else ((({(c << 1), (c & a)} | (n << 1))) >> (!((c < n) == !(n)))))} -> msb(7)
    val q9_f = wDynShift(wBitBin(wConcat2(wConstShift(c), wBitBin(c, a)), wConstShift(n)), wPred)
    val w_q9 = wCondSignal(d, q9_f)

    all {
      assert(w_q0.s == 7),
      assert(w_q1.s == 25),
      assert(w_q2.s == 12),
      assert(w_q3.s == 9),
      assert(w_q4.s == 16),
      assert(w_q5.s == 1),
      assert(w_q6.s == 7),
      assert(w_q7.s == 3),
      assert(w_q8.s == 18),
      assert(w_q9.s == 7),
    }
  }

  run nsx_2_2_031TraceTest = {
    init.expect(nsx_2_2_031_inv)
      .then(step).expect(nsx_2_2_031_inv)
  }
}
