// SPDX-License-Identifier: Apache-2.0
// 増減演算・alt/any 選択制御・メモリ（非同期読出/同期書込/動的ハザード停止）モデル（Unit Q5）
//
// 対応する仕様範囲: 第1.4節(007〜010, 017〜023), 第2.5節(001〜006),
//                   第3.1節(012〜014, 020〜021, 028〜034),
//                   第3.2節(006〜016), 第5.3節(019〜022, 031〜034),
//                   第6.4節(087〜101)
module mem_select {
  import values4.* from "./values4"
  import rtl_cycle.* from "./rtl_cycle"

  // ------------------------------------------------------------
  // 1. レジスタ増減式 ++r / r++ / --r / r--（NSX-2.5-001〜006, 3.1-030〜034）
  // ------------------------------------------------------------

  // 増減演算子の種別
  // @req NSX-2.5-001
  // @req NSX-2.5-005
  type IncDecOp =
    | PreInc
    | PostInc
    | PreDec
    | PostDec

  // 増減式の評価結果（同サイクル式値 + サイクル末尾へのレジスタ書込要求）
  type IncDecEval = {
    exprVal: Vec4,
    regWrite: RegWriteAcc,
  }

  // active=true のときのみレジスタ更新（++r/--r は更新後、r++/r-- は更新前）を返す。
  // 式値の幅は常にレジスタ幅 w と一致する（NSX-2.5-004）。
  // 他の書込と同サイクルで active になった場合は mergeRegWrite で競合検出される（NSX-2.5-006）。
  // 独立して同じサイクルに r を読む側は更新前の rPre を観測する（NSX-3.1-034）。
  // @req NSX-2.5-001
  // @req NSX-2.5-002
  // @req NSX-2.5-003
  // @req NSX-2.5-004
  // @req NSX-2.5-005
  // @req NSX-2.5-006
  // @req NSX-3.1-030
  // @req NSX-3.1-031
  // @req NSX-3.1-032
  // @req NSX-3.1-033
  // @req NSX-3.1-034
  pure def evalRegIncDec(op: IncDecOp, active: bool, rPre: Vec4, w: int): IncDecEval = {
    val rNorm = resizeUnsigned4(rPre, w)
    val one = fromNat(w, 1)
    val nextVal = match op {
      | PreInc => add4(rNorm, one, w)
      | PostInc => add4(rNorm, one, w)
      | PreDec => sub4(rNorm, one, w)
      | PostDec => sub4(rNorm, one, w)
    }
    val exprVal = match op {
      | PreInc => nextVal
      | PreDec => nextVal
      | PostInc => rNorm
      | PostDec => rNorm
    }
    val wr = if (active) RegWriteOne(nextVal) else RegHold
    { exprVal: exprVal, regWrite: wr }
  }

  // ------------------------------------------------------------
  // 2. alt / any 選択文と条件最下位ビット判定（NSX-3.2-006〜016, 5.3-020〜021）
  // ------------------------------------------------------------

  // alt / any の各条件は、多ビット式を直接指定した場合に最下位ビット(bit 0)が 1 のとき真となる
  // （`if (cond)` が「非ゼロなら真」とする NSX-3.2-003 とは異なる点に注意）。
  // @req NSX-3.2-015
  pure def selectCondBit4(cond: Vec4): Bit4 = {
    if (cond.length() == 0) BX
    else if (cond[0] == B1) B1
    else if (cond[0] == B0) B0
    else BX
  }

  // alt / any 選択の評価結果
  // condSideEffectsActive: 条件部にある r++ 等は、他条件成立で枝本体が不採用でも
  // 選択文自体が有効なら更新を要求する（NSX-3.2-016）。
  type SelectEval = {
    branchActive: List[bool],
    elseActive: bool,
    hasUnknownCond: bool,
    condSideEffectsActive: bool,
  }

  // alt: 記述順で最初に selectCondBit4 == B1 となる条件の枝のみを有効化する（NSX-3.2-006, 010, 016）。
  // @req NSX-3.2-006
  // @req NSX-3.2-008
  // @req NSX-3.2-009
  // @req NSX-3.2-010
  // @req NSX-3.2-011
  // @req NSX-3.2-015
  // @req NSX-3.2-016
  pure def evalAltSelect(enclosingActive: bool, conds: List[Vec4]): SelectEval = {
    val emptyBools: List[bool] = []
    val st = conds.foldl({ matched: false, unknown: false, flags: emptyBools }, (acc, c) => {
      val cb = selectCondBit4(c)
      if (acc.matched) {
        { matched: true, unknown: acc.unknown, flags: acc.flags.append(false) }
      } else if (cb == B1) {
        {
          matched: true,
          unknown: acc.unknown,
          flags: acc.flags.append(enclosingActive and not(acc.unknown)),
        }
      } else if (cb == B0) {
        { matched: false, unknown: acc.unknown, flags: acc.flags.append(false) }
      } else {
        { matched: false, unknown: true, flags: acc.flags.append(false) }
      }
    })
    {
      branchActive: st.flags,
      elseActive: enclosingActive and not(st.matched) and not(st.unknown),
      hasUnknownCond: st.unknown,
      condSideEffectsActive: enclosingActive,
    }
  }

  // any: 成立した全条件の枝を同時に有効化し、全条件が偽のときのみ else を有効化する（NSX-3.2-007, 010, 016）。
  // @req NSX-3.2-007
  // @req NSX-3.2-008
  // @req NSX-3.2-009
  // @req NSX-3.2-010
  // @req NSX-3.2-011
  // @req NSX-3.2-015
  // @req NSX-3.2-016
  pure def evalAnySelect(enclosingActive: bool, conds: List[Vec4]): SelectEval = {
    val emptyBools: List[bool] = []
    val st = conds.foldl({ anyTrue: false, unknown: false, flags: emptyBools }, (acc, c) => {
      val cb = selectCondBit4(c)
      val fire = enclosingActive and (cb == B1)
      {
        anyTrue: acc.anyTrue or (cb == B1),
        unknown: acc.unknown or (cb == BX or cb == BZ),
        flags: acc.flags.append(fire),
      }
    })
    {
      branchActive: st.flags,
      elseActive: enclosingActive and not(st.anyTrue) and not(st.unknown),
      hasUnknownCond: st.unknown,
      condSideEffectsActive: enclosingActive,
    }
  }

  // 選択枝とレジスタ書込の組
  type CondRegWrite = {
    cond: Vec4,
    wr: RegWriteAcc,
  }

  // alt による同一レジスタへの条件付き書込集約
  // 2値条件のもとでは高々1つの枝（または else）しか選ばれないため、競合を起こさない（NSX-3.2-013, 5.3-020）。
  // @req NSX-3.2-006
  // @req NSX-3.2-010
  // @req NSX-3.2-013
  // @req NSX-5.3-020
  pure def altRegWrite(
    enclosingActive: bool,
    branches: List[CondRegWrite],
    elseWr: RegWriteAcc,
    w: int
  ): RegWriteAcc = {
    if (not(enclosingActive)) {
      RegHold
    } else {
      val st = branches.foldl({ done: false, unknown: false, acc: RegHold }, (acc, b) => {
        if (acc.done) {
          acc
        } else {
          val cb = selectCondBit4(b.cond)
          if (cb == B1) {
            if (acc.unknown) {
              val merged = if (acc.acc == RegHold and b.wr == RegHold) RegHold else RegWriteOne(allX(w))
              { done: true, unknown: true, acc: merged }
            } else {
              { done: true, unknown: false, acc: b.wr }
            }
          } else if (cb == B0) {
            acc
          } else {
            val merged = if (acc.acc == RegHold and b.wr == RegHold) RegHold else RegWriteOne(allX(w))
            { done: false, unknown: true, acc: merged }
          }
        }
      })
      if (st.done) {
        st.acc
      } else if (st.unknown) {
        if (st.acc == RegHold and elseWr == RegHold) RegHold else RegWriteOne(allX(w))
      } else {
        elseWr
      }
    }
  }

  // any による同一レジスタへの条件付き書込集約
  // 複数枝が同時に成立し同じレジスタへ書き込む場合は mergeRegWrite により競合警告と X を生じる（NSX-3.2-014, 5.3-021）。
  // @req NSX-3.2-007
  // @req NSX-3.2-010
  // @req NSX-3.2-012
  // @req NSX-3.2-014
  // @req NSX-5.3-021
  pure def anyRegWrite(
    enclosingActive: bool,
    branches: List[CondRegWrite],
    elseWr: RegWriteAcc,
    w: int
  ): RegWriteAcc = {
    if (not(enclosingActive)) {
      RegHold
    } else {
      val st = branches.foldl({ anyTrue: false, unknown: false, acc: RegHold }, (acc, b) => {
        val cb = selectCondBit4(b.cond)
        if (cb == B1) {
          { anyTrue: true, unknown: acc.unknown, acc: mergeRegWrite(acc.acc, b.wr) }
        } else if (cb == B0) {
          acc
        } else {
          val xWr = if (b.wr == RegHold) RegHold else RegWriteOne(allX(w))
          { anyTrue: acc.anyTrue, unknown: true, acc: mergeRegWrite(acc.acc, xWr) }
        }
      })
      if (st.anyTrue) {
        st.acc
      } else if (st.unknown) {
        val xElse = if (elseWr == RegHold) RegHold else RegWriteOne(allX(w))
        mergeRegWrite(st.acc, xElse)
      } else {
        elseWr
      }
    }
  }

  // ------------------------------------------------------------
  // 3. メモリ（非同期読出し・同期書込み・初期化/再リセット・動的書込ハザード）
  // ------------------------------------------------------------

  // メモリ状態（アドレス 0 .. depth-1 の Vec4 リスト、語幅 wordW）
  // @req NSX-1.4-007
  // @req NSX-1.4-008
  type MemState = List[Vec4]

  // メモリ初期化指定（初期値省略時は全語 X、指定時は残余語を 0 埋めし各語を下位 wordW ビットに切り揃える）
  type MemInit =
    | MemNoInit
    | MemInitVals(List[Vec4])

  // メモリ初期状態の構築
  // @req NSX-1.4-017
  // @req NSX-1.4-018
  // @req NSX-1.4-019
  pure def initMem(depth: int, wordW: int, initSpec: MemInit): MemState = {
    val emptyMem: MemState = []
    match initSpec {
      | MemNoInit =>
        range(0, depth).foldl(emptyMem, (acc, _) => acc.append(allX(wordW)))
      | MemInitVals(vs) =>
        range(0, depth).foldl(emptyMem, (acc, k) =>
          acc.append(if (k < vs.length()) resizeUnsigned4(vs[k], wordW) else allZero(wordW))
        )
    }
  }

  // 動作中の再リセット解除後：初期値列の有無に関わらずメモリ内容は不定となる（NSX-1.4-020, 6.4-096）
  // @req NSX-1.4-020
  // @req NSX-6.4-095
  // @req NSX-6.4-096
  pure def reResetMem(depth: int, wordW: int): MemState = {
    val emptyMem: MemState = []
    range(0, depth).foldl(emptyMem, (acc, _) => acc.append(allX(wordW)))
  }

  // 非同期メモリ読出し（範囲外アドレスおよび X/Z を含むアドレスでは不定 allX(wordW) を返す）
  // クロック立ち上がり前に呼ぶことで、同一番地読み書き時にも更新前の語を返す（NSX-3.1-013, 014）。
  // @req NSX-1.4-009
  // @req NSX-1.4-021
  // @req NSX-1.4-022
  // @req NSX-1.4-023
  // @req NSX-3.1-013
  // @req NSX-3.1-014
  // @req NSX-6.4-087
  // @req NSX-6.4-089
  // @req NSX-6.4-090
  // @req NSX-6.4-091
  pure def readMemAsync(mem: MemState, depth: int, wordW: int, addrVec: Vec4): Vec4 = {
    match toNat(addrVec) {
      | Known(idx) => if (idx >= 0 and idx < depth) mem[idx] else allX(wordW)
      | HasXZ => allX(wordW)
    }
  }

  // メモリ1語への同期書込み要求（書込データ data の幅調整は NSX-3.1-028, 029 に従う）
  // @req NSX-1.4-010
  // @req NSX-3.1-020
  // @req NSX-3.1-021
  // @req NSX-3.1-028
  // @req NSX-3.1-029
  type MemWriteReq = {
    en: Bit4,
    addr: Vec4,
    data: Vec4,
  }

  // クロックエッジでのメモリ遷移結果（ハザード時は writeHazard=true かつ errorStop=true）
  type MemStepResult = {
    nextMem: MemState,
    writeHazard: bool,
    errorStop: bool,
  }

  pure def countActiveWritesAt(writes: List[MemWriteReq], idx: int): int = {
    writes.foldl(0, (cnt, wr) =>
      if (wr.en == B1 and toNat(wr.addr) == Known(idx)) cnt + 1 else cnt
    )
  }

  pure def selectWriteDataAt(writes: List[MemWriteReq], idx: int, wordW: int, fallback: Vec4): Vec4 = {
    writes.foldl(fallback, (acc, wr) =>
      if (wr.en == B1 and toNat(wr.addr) == Known(idx)) resizeUnsigned4(wr.data, wordW) else acc
    )
  }

  // クロックエッジでのメモリ更新と動的アドレス書込ハザード検査
  // - 異なる有効アドレスへの同時書込みは全語を更新する（NSX-5.3-022, 034）
  // - 同一有効アドレスへの2件以上の有効書込みは書き込みハザードを報告してエラー停止（NSX-5.3-031..033, 6.4-097..101）
  // - 有効アドレス範囲外の書込み、またはイネーブル/アドレス不定の書込みはメモリ内容を不定にする（NSX-1.4-022, 6.4-093）
  // @req NSX-1.4-022
  // @req NSX-3.1-012
  // @req NSX-3.1-028
  // @req NSX-3.1-029
  // @req NSX-5.3-019
  // @req NSX-5.3-022
  // @req NSX-5.3-031
  // @req NSX-5.3-032
  // @req NSX-5.3-033
  // @req NSX-5.3-034
  // @req NSX-6.4-088
  // @req NSX-6.4-093
  // @req NSX-6.4-097
  // @req NSX-6.4-098
  // @req NSX-6.4-099
  // @req NSX-6.4-100
  // @req NSX-6.4-101
  pure def stepMemAtEdge(
    mem: MemState,
    depth: int,
    wordW: int,
    writes: List[MemWriteReq],
    alreadyStopped: bool
  ): MemStepResult = {
    val emptyMem: MemState = []
    if (alreadyStopped) {
      { nextMem: mem, writeHazard: false, errorStop: true }
    } else {
      val hazard = range(0, depth).foldl(false, (h, idx) =>
        h or (countActiveWritesAt(writes, idx) >= 2)
      )
      val hasInvalidActiveWrite = writes.foldl(false, (inv, wr) =>
        if (wr.en == B0) {
          inv
        } else if (wr.en != B1) {
          true
        } else {
          match toNat(wr.addr) {
            | Known(idx) => inv or (idx < 0) or (idx >= depth)
            | HasXZ => true
          }
        }
      )
      if (hazard) {
        {
          nextMem: range(0, depth).foldl(emptyMem, (acc, _) => acc.append(allX(wordW))),
          writeHazard: true,
          errorStop: true,
        }
      } else if (hasInvalidActiveWrite) {
        {
          nextMem: range(0, depth).foldl(emptyMem, (acc, _) => acc.append(allX(wordW))),
          writeHazard: false,
          errorStop: false,
        }
      } else {
        val nextMem = range(0, depth).foldl(emptyMem, (acc, idx) => {
          val cnt = countActiveWritesAt(writes, idx)
          val wordVal = if (cnt == 1) selectWriteDataAt(writes, idx, wordW, mem[idx]) else mem[idx]
          acc.append(wordVal)
        })
        { nextMem: nextMem, writeHazard: false, errorStop: false }
      }
    }
  }
}
