// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-6.2-008 `[SHALL]` クロックの立ち上がりでは、そのサイクルに有効なレジスタとメモリへの同期書き込み、制御状態の遷移を一斉に反映しなければならない。
// END NSX SPEC

// NSX-6.2-008 の形式モデルと証明（Unit Q4）
//
// 第6.2節 `Capture` 回路（`rev = d[0:3]; live = rev; if (load) held := rev; saved = held;`）をモデル化し、
// 1. 立ち上がり直前の組合せ出力 `live` と更新前レジスタ出力 `saved` の観測
// 2. クロックの立ち上がりでの同期取り込みと立ち上がり直後の観測値更新（仕様表 L941〜L945）
// 3. ソース記述順を入れ替えても同じ 1サイクル値を得ること（NSX-6.2-004）
// を記号証明と波形テストで検証する。
module NSX_6_2_008 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"

  var held: Vec4
  var prevHeld: Vec4
  var dIn: Vec4
  var loadIn: Bit4
  var preLive: Vec4
  var preSaved: Vec4
  var postSaved: Vec4
  var hasStepped: bool

  type CaptureObs = {
    live: Vec4,
    savedPre: Vec4,
    savedPost: Vec4,
    heldNext: Vec4,
  }

  // @req NSX-6.2-003
  // @req NSX-6.2-005
  // @req NSX-6.2-006
  // @req NSX-6.2-007
  // @req NSX-6.2-008
  // @req NSX-6.2-009
  pure def evalCaptureCycle(heldCur: Vec4, d: Vec4, load: Bit4): CaptureObs = {
    val rev = slice4(d, 0, 3)
    val live = rev
    val savedPre = heldCur
    val wr = condRegWrite([load], rev, 4)
    val stepRes = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, heldCur, wr, 4)
    {
      live: live,
      savedPre: savedPre,
      savedPost: stepRes.nextVal,
      heldNext: stepRes.nextVal,
    }
  }

  // ソース記述順を変えた場合（`saved = held; live = rev; rev = d[0:3];`）でも
  // 同じサイクルで値が伝播することを照合するための対照評価関数（NSX-6.2-004）
  // @req NSX-6.2-004
  pure def evalCaptureReordered(heldCur: Vec4, d: Vec4, load: Bit4): CaptureObs = {
    val savedPre = heldCur
    val rev = slice4(d, 0, 3)
    val wr = condRegWrite([load], rev, 4)
    val live = rev
    val stepRes = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, heldCur, wr, 4)
    {
      live: live,
      savedPre: savedPre,
      savedPost: stepRes.nextVal,
      heldNext: stepRes.nextVal,
    }
  }

  action init = {
    all {
      held' = allZero(4),
      prevHeld' = allZero(4),
      dIn' = allZero(4),
      loadIn' = B0,
      preLive' = allZero(4),
      preSaved' = allZero(4),
      postSaved' = allZero(4),
      hasStepped' = false,
    }
  }

  action step = {
    nondet dVal = 0.to(15).oneOf()
    nondet lBit = Set(B0, B1).oneOf()
    val dVec = fromNat(4, dVal)
    val obs = evalCaptureCycle(held, dVec, lBit)
    all {
      prevHeld' = held,
      held' = obs.heldNext,
      dIn' = dVec,
      loadIn' = lBit,
      preLive' = obs.live,
      preSaved' = obs.savedPre,
      postSaved' = obs.savedPost,
      hasStepped' = true,
    }
  }

  // 任意の入力系列に対して成立する 1サイクル観測順序不変条件
  // @req NSX-6.2-004
  // @req NSX-6.2-008
  val nsx_6_2_008_inv = hasStepped implies (
    (preLive == slice4(dIn, 0, 3)) and
    (preSaved == prevHeld) and
    (postSaved == held) and
    (held == (if (loadIn == B1) slice4(dIn, 0, 3) else prevHeld)) and
    (evalCaptureCycle(prevHeld, dIn, loadIn) == evalCaptureReordered(prevHeld, dIn, loadIn))
  )

  // 仕様表（第6.2節 L941〜L945）のサイクル 0, 1, 2 波形を完全照合
  run captureWaveformPureTest = {
    val c0 = evalCaptureCycle(allZero(4), fromMsb([B0, B0, B1, B1]), B1)
    val c1 = evalCaptureCycle(c0.heldNext, fromMsb([B0, B1, B0, B0]), B0)
    val c2 = evalCaptureCycle(c1.heldNext, fromMsb([B0, B1, B0, B1]), B1)
    all {
      // サイクル 0: load=1, d=0011 -> pre live=1100, pre saved=0000, post saved=1100
      assert(c0.live == fromMsb([B1, B1, B0, B0])),
      assert(c0.savedPre == fromMsb([B0, B0, B0, B0])),
      assert(c0.savedPost == fromMsb([B1, B1, B0, B0])),
      // サイクル 1: load=0, d=0100 -> pre live=0010, pre saved=1100, post saved=1100
      assert(c1.live == fromMsb([B0, B0, B1, B0])),
      assert(c1.savedPre == fromMsb([B1, B1, B0, B0])),
      assert(c1.savedPost == fromMsb([B1, B1, B0, B0])),
      // サイクル 2: load=1, d=0101 -> pre live=1010, pre saved=1100, post saved=1010
      assert(c2.live == fromMsb([B1, B0, B1, B0])),
      assert(c2.savedPre == fromMsb([B1, B1, B0, B0])),
      assert(c2.savedPost == fromMsb([B1, B0, B1, B0])),
    }
  }

  run nsx_6_2_008TraceTest = {
    init.then(step).expect(nsx_6_2_008_inv)
      .then(step).expect(nsx_6_2_008_inv)
      .then(step).expect(nsx_6_2_008_inv)
  }
}
