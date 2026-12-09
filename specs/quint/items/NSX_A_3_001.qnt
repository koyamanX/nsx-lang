// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-A.3-001 `[SHALL]` 上の回路の `word` はクロックの立ち上がり直前に `0x0C` でなければならない。
// END NSX SPEC

// NSX-A.3-001 の形式モデルと証明（Unit Q4）
//
// 付録A.3 `Acc` 回路において、クロックの立ち上がり直前に観測される `word` は
// 更新前のレジスタ値 `r` と `a[0:3]` の連結 `{r, a[0:3]}` であり、
// 試験条件（r=0, a=3, b=5, en=1）では立ち上がり直前に `0x0C` (12) になることを検証する。
module NSX_A_3_001 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"

  var rCur: Vec4
  var aIn: Vec4
  var bIn: Vec4
  var enIn: Bit4

  // @req NSX-A.3-001
  action init = {
    nondet r0 = 0.to(15).oneOf()
    nondet a0 = 0.to(15).oneOf()
    nondet b0 = 0.to(15).oneOf()
    nondet en0 = Set(B0, B1).oneOf()
    all {
      rCur' = fromNat(4, r0),
      aIn' = fromNat(4, a0),
      bIn' = fromNat(4, b0),
      enIn' = en0,
    }
  }

  action step = {
    nondet r1 = 0.to(15).oneOf()
    nondet a1 = 0.to(15).oneOf()
    nondet b1 = 0.to(15).oneOf()
    nondet en1 = Set(B0, B1).oneOf()
    all {
      rCur' = fromNat(4, r1),
      aIn' = fromNat(4, a1),
      bIn' = fromNat(4, b1),
      enIn' = en1,
    }
  }

  // 立ち上がり直前の `word` 観測は、b や en の値によらず {rCur, aIn[0:3]} になる
  // @req NSX-A.3-001
  val nsx_a_3_001_inv = {
    val obs = accPreEdge(defaultResetConfig, B0, rCur, aIn, bIn, [enIn])
    (obs.rEff == rCur) and
    (obs.xWire == add4(aIn, bIn, 4)) and
    (obs.wordPre == concat4(rCur, slice4(aIn, 0, 3)))
  }

  // 付録A.3 試験条件: r=0, a=3, b=5, en=1 の立ち上がり直前は 0x0C (12)
  run accPreEdgePureTest = {
    val obs = accPreEdge(defaultResetConfig, B0, allZero(4), fromNat(4, 3), fromNat(4, 5), [B1])
    all {
      assert(obs.xWire == fromNat(4, 8)),
      assert(obs.wordPre == fromNat(8, 0x0c)),
    }
  }

  run nsx_a_3_001TraceTest = {
    init.expect(nsx_a_3_001_inv)
      .then(step).expect(nsx_a_3_001_inv)
  }
}
