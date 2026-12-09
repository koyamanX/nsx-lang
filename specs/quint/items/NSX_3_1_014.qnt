// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-3.1-014 `[SHALL]` メモリの同一番地を同じサイクルに読み書きする場合、読み出した値はクロックの立ち上がり直前まで更新前の語の値でなければならない。
// END NSX SPEC

// メモリの初期化・非同期読出・同一番地読み書き・範囲外アクセス・再リセットモデル（Unit Q5）
module NSX_3_1_014 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  var mem: MemState
  var rAddr: int
  var wAddr: int
  var wEn: bool
  var wDataNat: int
  var useNarrow: bool

  action init = {
    nondet w0 = 0.to(15).oneOf()
    nondet w1 = 0.to(15).oneOf()
    nondet w2 = 0.to(15).oneOf()
    nondet ra = 0.to(3).oneOf()
    nondet wa = 0.to(3).oneOf()
    nondet en = Set(true, false).oneOf()
    nondet wd = 0.to(63).oneOf()
    nondet nw = Set(true, false).oneOf()
    all {
      mem' = initMem(3, 4, MemInitVals([fromNat(4, w0), fromNat(4, w1), fromNat(4, w2)])),
      rAddr' = ra,
      wAddr' = wa,
      wEn' = en,
      wDataNat' = wd,
      useNarrow' = nw,
    }
  }

  action step = {
    nondet ra = 0.to(3).oneOf()
    nondet wa = 0.to(3).oneOf()
    nondet en = Set(true, false).oneOf()
    nondet wd = 0.to(63).oneOf()
    nondet nw = Set(true, false).oneOf()
    val wData = if (useNarrow) fromNat(2, wDataNat % 4) else fromNat(6, wDataNat)
    val res = stepMemAtEdge(
      mem, 3, 4,
      [{ en: if (wEn) B1 else B0, addr: fromNat(2, wAddr), data: wData }],
      false
    )
    all {
      mem' = res.nextMem,
      rAddr' = ra,
      wAddr' = wa,
      wEn' = en,
      wDataNat' = wd,
      useNarrow' = nw,
    }
  }

  // @req NSX-1.4-007
  // @req NSX-1.4-009
  // @req NSX-1.4-010
  // @req NSX-1.4-021
  // @req NSX-1.4-022
  // @req NSX-3.1-012
  // @req NSX-3.1-013
  // @req NSX-3.1-014
  // @req NSX-3.1-028
  // @req NSX-3.1-029
  val nsx_3_1_014_inv = {
    val wData = if (useNarrow) fromNat(2, wDataNat % 4) else fromNat(6, wDataNat)
    val rVec = fromNat(2, rAddr)
    val wVec = fromNat(2, wAddr)
    val readBefore = readMemAsync(mem, 3, 4, rVec)
    val regStep = stepRegAtEdge(
      defaultResetConfig, B0, RegNoInit, allZero(4),
      condRegWrite([B1], readBefore, 4), 4
    )
    val memStep = stepMemAtEdge(
      mem, 3, 4,
      [{ en: if (wEn) B1 else B0, addr: wVec, data: wData }],
      false
    )
    // 非同期読出と範囲外チェック
    (mem.length() == 3) and
    ((rAddr == 3) implies (readBefore == allX(4))) and
    ((rAddr < 3) implies (readBefore == mem[rAddr] and regStep.nextVal == mem[rAddr])) and
    // 同一番地への同時読み書き（NSX-3.1-014, 6.4-087..089）および異なる幅の書込整形（NSX-3.1-028, 029）
    ((wEn and rAddr < 3 and wAddr == rAddr) implies (
      (regStep.nextVal == mem[wAddr]) and
      (memStep.nextMem[wAddr] == resizeUnsigned4(wData, 4)) and
      not(memStep.writeHazard) and
      not(memStep.errorStop)
    )) and
    // 有効書込み時に他の番地は保持される
    ((wEn and wAddr < 3) implies (
      ((wAddr != 0) implies (memStep.nextMem[0] == mem[0])) and
      ((wAddr != 1) implies (memStep.nextMem[1] == mem[1])) and
      ((wAddr != 2) implies (memStep.nextMem[2] == mem[2]))
    ))
  }

  // @req NSX-1.4-017
  // @req NSX-1.4-018
  // @req NSX-1.4-019
  // @req NSX-1.4-020
  // @req NSX-6.4-087
  // @req NSX-6.4-088
  // @req NSX-6.4-089
  // @req NSX-6.4-090
  // @req NSX-6.4-091
  // @req NSX-6.4-093
  // @req NSX-6.4-095
  // @req NSX-6.4-096
  run nsx_3_1_014PureTest = {
    // 仕様1.4節の例: mem t[3][2] = {5, 2} -> 01, 10, 00
    val initEx = initMem(3, 2, MemInitVals([fromNat(4, 5), fromNat(4, 2)]))
    // 仕様6.4節: 同一語 m[0]=3 に m[0] := 9; r := m[0]; を起動
    val m0 = initMem(3, 4, MemInitVals([fromNat(4, 3), fromNat(4, 2), fromNat(4, 4)]))
    val preRead = readMemAsync(m0, 3, 4, fromNat(2, 0))
    val rAfter = stepRegAtEdge(defaultResetConfig, B0, RegNoInit, allZero(4), condRegWrite([B1], preRead, 4), 4).nextVal
    val mAfter = stepMemAtEdge(m0, 3, 4, [{ en: B1, addr: fromNat(2, 0), data: fromNat(4, 9) }], false)
    // 範囲外読み出し (addr=3) と範囲外書き込み (addr=3)
    val oobRead = readMemAsync(m0, 3, 4, fromNat(2, 3))
    val oobWrite = stepMemAtEdge(m0, 3, 4, [{ en: B1, addr: fromNat(2, 3), data: fromNat(4, 9) }], false)
    // 再リセット後は全語が不定 X
    val afterReReset = reResetMem(3, 4)
    all {
      assert(initEx == [fromNat(2, 1), fromNat(2, 2), fromNat(2, 0)]),
      assert(preRead == fromNat(4, 3)),
      assert(rAfter == fromNat(4, 3)),
      assert(mAfter.nextMem[0] == fromNat(4, 9)),
      assert(mAfter.nextMem[2] == fromNat(4, 4)),
      assert(readMemAsync(m0, 3, 4, fromNat(2, 2)) == fromNat(4, 4)),
      assert(oobRead == allX(4)),
      assert(oobWrite.nextMem[0] == allX(4)),
      assert(not(oobWrite.errorStop)),
      assert(afterReReset[0] == allX(4)),
      assert(afterReReset[1] == allX(4)),
      assert(afterReReset[2] == allX(4)),
    }
  }

  run nsx_3_1_014TraceTest = {
    init.expect(nsx_3_1_014_inv)
      .then(step).expect(nsx_3_1_014_inv)
  }
}
