// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-4.2-014 `[SHALL]` P の本体で `Q(x);` が有効になった場合、N の末尾で P を終了しなければならない。
// END NSX SPEC

// 手続き P から Q への直接移行 Q(x) と並行起動 Q.invoke(x) およびサイクル N 転送コミット証明（Unit Q6）
module NSX_4_2_014 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import control_automata.* from "../common/control_automata"

  var directCallQ: bool
  var invokeQ: bool
  var pWriteActive: bool
  var pWriteVal: Vec4
  var qArgVal: Vec4
  var tp: TwoProcState

  action init = {
    nondet dc = Set(true, false).oneOf()
    nondet iv = Set(true, false).oneOf()
    nondet pw = Set(true, false).oneOf()
    nondet pv = 0.to(15).oneOf()
    nondet qv = 0.to(15).oneOf()
    all {
      directCallQ' = dc,
      invokeQ' = iv,
      pWriteActive' = pw,
      pWriteVal' = fromNat(4, pv),
      qArgVal' = fromNat(4, qv),
      tp' = { pActive: true, qActive: false, pData: fromNat(4, 0), qArg: fromNat(4, 0) },
    }
  }

  action step = {
    nondet dc = Set(true, false).oneOf()
    nondet iv = Set(true, false).oneOf()
    nondet pw = Set(true, false).oneOf()
    nondet pv = 0.to(15).oneOf()
    nondet qv = 0.to(15).oneOf()
    all {
      directCallQ' = dc,
      invokeQ' = iv,
      pWriteActive' = pw,
      pWriteVal' = fromNat(4, pv),
      qArgVal' = fromNat(4, qv),
      tp' = stepTwoProcCallOrInvoke(directCallQ, invokeQ, pWriteActive, pWriteVal, qArgVal, tp, 4),
    }
  }

  // @req NSX-4.2-014
  // @req NSX-4.2-015
  // @req NSX-4.2-016
  // @req NSX-4.2-017
  // @req NSX-4.2-019
  val nsx_4_2_014_inv = {
    val nxt = stepTwoProcCallOrInvoke(directCallQ, invokeQ, pWriteActive, pWriteVal, qArgVal, tp, 4)
    // P が停止するときもサイクル N の P の転送は反映される（NSX-4.2-019）
    ((tp.pActive and pWriteActive) implies (nxt.pData == pWriteVal)) and
    // Q(x) なら N の末尾で P は終了し N+1 から Q が起動する（NSX-4.2-014, 015）
    ((tp.pActive and directCallQ) implies (not(nxt.pActive) and nxt.qActive and nxt.qArg == qArgVal)) and
    // Q.invoke(x) のみなら P は起動状態を保ちつつ Q も起動する（NSX-4.2-016, 017）
    ((tp.pActive and not(directCallQ) and invokeQ) implies (nxt.pActive and nxt.qActive and nxt.qArg == qArgVal))
  }

  run nsx_4_2_014TraceTest = {
    init.expect(nsx_4_2_014_inv)
      .then(step).expect(nsx_4_2_014_inv)
      .then(step).expect(nsx_4_2_014_inv)
  }
}
