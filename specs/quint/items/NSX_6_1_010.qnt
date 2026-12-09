// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-6.1-010 `[SHALL]` 同期リセットでは、初期値を持つレジスタはリセットが有効な間、クロックの立ち上がりで宣言時の初期値を取らなければならない。
// END NSX SPEC

// NSX-6.1-010 の形式モデルと証明（Unit Q4）
//
// 同期リセット（isAsync = false）では、リセットが有効になっても
// クロックの立ち上がり直前までは現在の値（例: 20）を保持し、
// リセットが有効な間のクロックの立ち上がりで宣言時の初期値（例: 3）を取り込むことを検証する。
module NSX_6_1_010 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"

  var activeHigh: bool
  var resetBit: Bit4
  var heldVal: Vec4
  var writeEn: bool
  var writeData: Vec4

  pure val initVal5: Vec4 = fromNat(5, 3)

  // @req NSX-6.1-010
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

  // @req NSX-6.1-010
  // @req NSX-6.1-011
  // @req NSX-6.1-012
  val nsx_6_1_010_inv = {
    val cfg = { activeHigh: activeHigh, isAsync: false }
    val preEdge = applyAsyncReset(cfg, resetBit, RegInitVal(initVal5), heldVal, 5)
    val wr = if (writeEn) RegWriteOne(writeData) else RegHold
    val edgeRes = stepRegAtEdge(cfg, resetBit, RegInitVal(initVal5), preEdge, wr, 5)
    val active = isResetActive(cfg, resetBit)
    // 1. 同期リセットでは、クロック立ち上がり直前まで必ず保持値 heldVal のまま
    (preEdge == heldVal) and
    // 2. リセット有効中のクロック立ち上がりでのみ初期値 3 へ遷移（書き込みがあってもリセット優先）
    (active implies (edgeRes.nextVal == initVal5 and not(edgeRes.conflictWarn))) and
    // 3. リセット無効時は書き込みがあれば更新、なければ保持
    (not(active) implies (edgeRes.nextVal == (if (writeEn) writeData else heldVal)))
  }

  // 仕様 L898（保持値 20・初期値 3 の同期リセット試験）のステップ確認
  run nsx_6_1_010PureTest = {
    val cfg = { activeHigh: true, isAsync: false }
    val held20 = fromNat(5, 20)
    // リセット有効化直後（クロック立ち上がり前）は 20 を保持
    val preEdge = applyAsyncReset(cfg, B1, RegInitVal(initVal5), held20, 5)
    // 子のクロック立ち上がりで初期値 3 に戻る（同時書き込み 25 があってもリセット優先）
    val atEdge = stepRegAtEdge(cfg, B1, RegInitVal(initVal5), preEdge, RegWriteOne(fromNat(5, 25)), 5)
    all {
      assert(preEdge == held20),
      assert(atEdge.nextVal == initVal5),
      assert(not(atEdge.conflictWarn)),
    }
  }

  run nsx_6_1_010TraceTest = {
    init.expect(nsx_6_1_010_inv)
      .then(step).expect(nsx_6_1_010_inv)
  }
}
