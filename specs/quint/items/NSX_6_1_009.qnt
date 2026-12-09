// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-6.1-009 `[SHALL]` 非同期リセットでは、初期値を持つレジスタはリセットが有効になった時点で宣言時の初期値を取らなければならない。
// END NSX SPEC

// NSX-6.1-009 の形式モデルと証明（Unit Q4）
//
// 非同期リセット（isAsync = true）では、正論理（active-high）でも負論理（active-low）でも、
// リセット信号が有効になった時点で（クロックの立ち上がりを待たずに）レジスタが即座に初期値を取ること、
// また有効中のクロックエッジでも書き込みよりリセットが優先されることを検証する。
module NSX_6_1_009 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"

  var activeHigh: bool
  var resetBit: Bit4
  var heldVal: Vec4
  var writeEn: bool
  var writeData: Vec4

  pure val initVal5: Vec4 = fromNat(5, 3)

  // @req NSX-6.1-009
  action init = {
    nondet ah = Set(false, true).oneOf()
    nondet rst = Set(B0, B1).oneOf()
    nondet cur = 0.to(31).oneOf()
    nondet en = Set(false, true).oneOf()
    nondet d = 0.to(31).oneOf()
    all {
      activeHigh' = ah,
      resetBit' = rst,
      heldVal' = fromNat(5, cur),
      writeEn' = en,
      writeData' = fromNat(5, d),
    }
  }

  action step = {
    nondet ah = Set(false, true).oneOf()
    nondet rst = Set(B0, B1).oneOf()
    nondet cur = 0.to(31).oneOf()
    nondet en = Set(false, true).oneOf()
    nondet d = 0.to(31).oneOf()
    all {
      activeHigh' = ah,
      resetBit' = rst,
      heldVal' = fromNat(5, cur),
      writeEn' = en,
      writeData' = fromNat(5, d),
    }
  }

  // @req NSX-6.1-007
  // @req NSX-6.1-008
  // @req NSX-6.1-009
  val nsx_6_1_009_inv = {
    val cfg = { activeHigh: activeHigh, isAsync: true }
    val preEdge = applyAsyncReset(cfg, resetBit, RegInitVal(initVal5), heldVal, 5)
    val wr = if (writeEn) RegWriteOne(writeData) else RegHold
    val edgeRes = stepRegAtEdge(cfg, resetBit, RegInitVal(initVal5), preEdge, wr, 5)
    val active = isResetActive(cfg, resetBit)
    // 1. リセット有効化時点で即座に初期値 3 に戻る（エッジ前観測でも 3）
    (active implies (preEdge == initVal5 and edgeRes.nextVal == initVal5 and not(edgeRes.conflictWarn))) and
    // 2. リセット無効時は保持値を保ち、エッジで書き込みがあれば更新する
    (not(active) implies (preEdge == heldVal and
      edgeRes.nextVal == (if (writeEn) writeData else heldVal)))
  }

  // 仕様 L898（保持値 20・初期値 3 の子レジスタへの非同期リセット）を検証
  run nsx_6_1_009PureTest = {
    val cfgHigh = { activeHigh: true, isAsync: true }
    val cfgLow = { activeHigh: false, isAsync: true }
    val held20 = fromNat(5, 20)
    all {
      // 正論理: p_reset=1 で直ちに 3、p_reset=0 なら 20 のまま
      assert(applyAsyncReset(cfgHigh, B1, RegInitVal(initVal5), held20, 5) == initVal5),
      assert(applyAsyncReset(cfgHigh, B0, RegInitVal(initVal5), held20, 5) == held20),
      // 負論理: p_reset=0 で直ちに 3、p_reset=1 なら 20 のまま
      assert(applyAsyncReset(cfgLow, B0, RegInitVal(initVal5), held20, 5) == initVal5),
      assert(applyAsyncReset(cfgLow, B1, RegInitVal(initVal5), held20, 5) == held20),
    }
  }

  run nsx_6_1_009TraceTest = {
    init.expect(nsx_6_1_009_inv)
      .then(step).expect(nsx_6_1_009_inv)
  }
}
