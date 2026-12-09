// SPDX-License-Identifier: Apache-2.0
// 1サイクルRTL意味論・リセット・並列競合検出・付録A.3 Acc モデル（Unit Q4）
//
// 対応する仕様範囲: 第3.1節(004〜011), 第3.2節(001〜005, 017〜019),
//                   第6.1節(006〜012, 014), 第6.2節(001〜009), 付録A.3(Acc)
module rtl_cycle {
  import values4.* from "./values4"
  import width.* from "./width"

  // ------------------------------------------------------------
  // 1. リセット設定とレジスタ初期化（NSX-6.1-006〜014）
  // ------------------------------------------------------------

  // 設計全体のリセット設定（正/負論理・非同期/同期）
  // @req NSX-6.1-006
  // @req NSX-6.1-007
  // @req NSX-6.1-008
  // @req NSX-6.1-009
  // @req NSX-6.1-010
  type ResetConfig = {
    activeHigh: bool,
    isAsync: bool,
  }

  // 既定設定: 正論理（p_reset=1 で有効）・非同期リセット（NSX-6.1-002, 007, 009）
  pure val defaultResetConfig: ResetConfig = {
    activeHigh: true,
    isAsync: true,
  }

  // リセット信号の値が有効状態か判定する
  // @req NSX-6.1-007
  // @req NSX-6.1-008
  pure def isResetActive(cfg: ResetConfig, resetBit: Bit4): bool = {
    if (cfg.activeHigh) (resetBit == B1) else (resetBit == B0)
  }

  // レジスタ宣言の初期値有無（NSX-6.1-014: 初期値なしは不定扱い）
  // @req NSX-6.1-014
  type RegInit =
    | RegNoInit
    | RegInitVal(Vec4)

  // 非同期リセットの即時反映（isAsync かつ有効時のみ初期値を即座に返す）
  // 同期リセット時はクロックの立ち上がりまで現在の記憶値を保持する（NSX-6.1-010）。
  // @req NSX-6.1-009
  // @req NSX-6.2-002
  pure def applyAsyncReset(
    cfg: ResetConfig,
    resetBit: Bit4,
    initSpec: RegInit,
    curVal: Vec4,
    w: int
  ): Vec4 = {
    if (cfg.isAsync and isResetActive(cfg, resetBit)) {
      match initSpec {
        | RegInitVal(v) => resizeUnsigned4(v, w)
        | RegNoInit => curVal
      }
    } else {
      curVal
    }
  }

  // ------------------------------------------------------------
  // 2. 組合せ駆動（wire / output）の並列集約（NSX-3.1-004〜007, 3.2-001〜002）
  // ------------------------------------------------------------

  // 通常の組合せ信号への駆動収集状態
  type CombDrive =
    | CombUndriven
    | CombDriven(Vec4)
    | CombConflict

  // 並列動作における組合せ駆動の合成（記述順によらず可換・結合的: NSX-3.2-002）
  // @req NSX-3.2-001
  // @req NSX-3.2-002
  pure def mergeCombDrive(d1: CombDrive, d2: CombDrive): CombDrive = {
    match d1 {
      | CombUndriven => d2
      | CombDriven(_) =>
        match d2 {
          | CombUndriven => d1
          | CombDriven(_) => CombConflict
          | CombConflict => CombConflict
        }
      | CombConflict => CombConflict
    }
  }

  // 条件付き組合せ転送 `if (cond) dst = valVec;` の駆動生成
  // @req NSX-3.2-003
  // @req NSX-3.2-004
  // @req NSX-3.2-005
  pure def condCombDrive(cond: Vec4, valVec: Vec4, w: int): CombDrive = {
    val c = truth4(cond)
    if (c == B1) CombDriven(resizeUnsigned4(valVec, w))
    else if (c == B0) CombUndriven
    else CombDriven(allX(w))
  }

  // 組合せ信号の観測値確定（未駆動または競合時は全ビット不定 X、広い信号は下位ビットを残す）
  // @req NSX-3.1-002
  // @req NSX-3.1-004
  // @req NSX-3.1-005
  // @req NSX-3.1-007
  // @req NSX-3.1-025
  pure def resolveCombSignal(drv: CombDrive, w: int): Vec4 = {
    match drv {
      | CombDriven(v) => resizeUnsigned4(v, w)
      | CombUndriven => allX(w)
      | CombConflict => allX(w)
    }
  }

  // 左辺結合展開 `.{hi, lo} = v;` の分配（符号なし幅合わせ後、上位 hiW ビットと下位 loW ビットへ分配）
  // @req NSX-3.1-035
  pure def unpackCombPair(v: Vec4, hiW: int, loW: int): { hi: Vec4, lo: Vec4 } = {
    val resized = resizeUnsigned4(v, hiW + loW)
    val lo = range(0, loW).foldl([], (acc, k) => acc.append(resized[k]))
    val hi = range(0, hiW).foldl([], (acc, k) => acc.append(resized[loW + k]))
    { hi: hi, lo: lo }
  }

  // 左辺結合展開 `.{hi, lo} = ++r;` 等で右辺の更新評価を1回だけ実行するモデル
  // @req NSX-3.1-036
  pure def evalUnpackOnce(rCur: int, hiW: int, loW: int): { hi: Vec4, lo: Vec4, rNext: int } = {
    val rNext = rCur + 1
    val v = fromNat(hiW + loW, rNext)
    val parts = unpackCombPair(v, hiW, loW)
    { hi: parts.hi, lo: parts.lo, rNext: rNext }
  }

  // ------------------------------------------------------------
  // 3. 並列レジスタ書き込み収集と競合検出（NSX-3.1-008〜011, 3.2-001〜019）
  // ------------------------------------------------------------

  // 1サイクル内の同一レジスタに対する書き込み要求の集約状態
  type RegWriteAcc =
    | RegHold
    | RegWriteOne(Vec4)
    | RegWriteConflict

  // 並列ブロック内のレジスタ書き込みを合成する（記述順非依存・同値でも競合警告: NSX-3.2-002, 018）
  // @req NSX-3.2-001
  // @req NSX-3.2-002
  // @req NSX-3.2-017
  // @req NSX-3.2-018
  // @req NSX-3.2-019
  pure def mergeRegWrite(w1: RegWriteAcc, w2: RegWriteAcc): RegWriteAcc = {
    match w1 {
      | RegHold => w2
      | RegWriteOne(_) =>
        match w2 {
          | RegHold => w1
          | RegWriteOne(_) => RegWriteConflict
          | RegWriteConflict => RegWriteConflict
        }
      | RegWriteConflict => RegWriteConflict
    }
  }

  pure def mergeRegWriteList(ws: List[RegWriteAcc]): RegWriteAcc = {
    ws.foldl(RegHold, (acc, w) => mergeRegWrite(acc, w))
  }

  // 条件付き同期書き込み `if (cond) r := valVec;`
  // @req NSX-3.1-008
  // @req NSX-3.1-009
  // @req NSX-3.2-003
  // @req NSX-3.2-005
  pure def condRegWrite(cond: Vec4, valVec: Vec4, w: int): RegWriteAcc = {
    val c = truth4(cond)
    if (c == B1) RegWriteOne(resizeUnsigned4(valVec, w))
    else if (c == B0) RegHold
    else RegWriteOne(allX(w))
  }

  // 制御端子の起動信号値（条件確定時は 1/0、条件が Z/X 等で不確定なら不定 X）
  // @req NSX-2.1-005
  // @req NSX-2.3-036
  pure def ctrlLaunchSignal(cond: Vec4, thenBranch: bool): Vec4 = {
    val c = truth4(cond)
    if (c == B1) [if (thenBranch) B1 else B0]
    else if (c == B0) [if (thenBranch) B0 else B1]
    else [BX]
  }

  // 排他的条件分岐 `if (cond) tWrite else fWrite`（選ばれた枝の動作のみ有効、非選択の r++ 等は保持）
  // @req NSX-2.3-025
  // @req NSX-2.3-026
  // @req NSX-2.3-027
  // @req NSX-2.3-036
  // @req NSX-3.2-004
  pure def ifElseRegWrite(cond: Vec4, tWrite: RegWriteAcc, fWrite: RegWriteAcc, w: int): RegWriteAcc = {
    val c = truth4(cond)
    if (c == B1) tWrite
    else if (c == B0) fWrite
    else if (tWrite == RegHold and fWrite == RegHold) RegHold
    else RegWriteOne(allX(w))
  }

  // ------------------------------------------------------------
  // 4. クロックエッジ遷移と 1サイクル観測（NSX-6.1-010〜012, NSX-6.2-001〜009）
  // ------------------------------------------------------------

  // クロックエッジでの更新結果（次サイクル値と競合警告フラグ）
  type RegStepResult = {
    nextVal: Vec4,
    conflictWarn: bool,
  }

  // クロックエッジ（既定は立ち上がり）における 1レジスタの遷移
  // - リセット有効時: 同期・非同期ともに（初期値があれば）初期値を取り込む（NSX-6.1-009, 010）
  // - 通常時: 単一書き込みなら更新（NSX-3.1-010, 6.1-011）、なしなら保持（NSX-3.1-011, 6.1-012）、
  //           複数書き込み競合なら全ビット X かつ警告フラグ true（NSX-3.2-018, 019）
  // @req NSX-3.1-001
  // @req NSX-3.1-010
  // @req NSX-3.1-011
  // @req NSX-3.2-018
  // @req NSX-3.2-019
  // @req NSX-6.1-009
  // @req NSX-6.1-010
  // @req NSX-6.1-011
  // @req NSX-6.1-012
  // @req NSX-6.2-006
  // @req NSX-6.2-007
  // @req NSX-6.2-008
  // @req NSX-6.2-009
  pure def stepRegAtEdge(
    cfg: ResetConfig,
    resetBit: Bit4,
    initSpec: RegInit,
    preEdgeVal: Vec4,
    writeAcc: RegWriteAcc,
    w: int
  ): RegStepResult = {
    if (isResetActive(cfg, resetBit)) {
      match initSpec {
        | RegInitVal(v) => { nextVal: resizeUnsigned4(v, w), conflictWarn: false }
        | RegNoInit => { nextVal: preEdgeVal, conflictWarn: false }
      }
    } else {
      match writeAcc {
        | RegHold => { nextVal: preEdgeVal, conflictWarn: false }
        | RegWriteOne(v) => { nextVal: resizeUnsigned4(v, w), conflictWarn: false }
        | RegWriteConflict => { nextVal: allX(w), conflictWarn: true }
      }
    }
  }

  // ------------------------------------------------------------
  // 5. 付録A.3 規範回路 `Acc` のサイクルモデル（NSX-A.3-001, 002）
  // ------------------------------------------------------------
  // declare Acc { input a[4], b[4], en; output word[8]; }
  // module Acc {
  //     reg r[4] = 0; wire x[4];
  //     x = a + b;
  //     if (en) { r := x; }
  //     word = {r, a[0:3]};
  // }

  type AccPreEdgeObs = {
    rEff: Vec4,
    xWire: Vec4,
    wordPre: Vec4,
    writeR: RegWriteAcc,
  }

  type AccEdgeResult = {
    rNext: Vec4,
    wordPre: Vec4,
    wordPost: Vec4,
    conflictWarn: bool,
  }

  // 立ち上がり直前の安定時点での `Acc` の状態評価（NSX-6.2-003〜007, NSX-A.3-001）
  // @req NSX-6.2-001
  // @req NSX-6.2-003
  // @req NSX-6.2-004
  // @req NSX-6.2-005
  // @req NSX-A.3-001
  pure def accPreEdge(
    cfg: ResetConfig,
    resetBit: Bit4,
    rCur: Vec4,
    a: Vec4,
    b: Vec4,
    en: Vec4
  ): AccPreEdgeObs = {
    val rEff = applyAsyncReset(cfg, resetBit, RegInitVal(allZero(4)), rCur, 4)
    val xWire = add4(a, b, 4)
    val wordPre = concat4(rEff, slice4(a, 0, 3))
    val writeR = condRegWrite(en, xWire, 4)
    {
      rEff: rEff,
      xWire: xWire,
      wordPre: wordPre,
      writeR: writeR,
    }
  }

  // クロックの立ち上がりを挟んだ `Acc` の 1サイクル遷移と立ち上がり直後の観測（NSX-A.3-002）
  // @req NSX-6.2-008
  // @req NSX-6.2-009
  // @req NSX-A.3-001
  // @req NSX-A.3-002
  pure def accClockEdge(
    cfg: ResetConfig,
    resetBit: Bit4,
    rCur: Vec4,
    a: Vec4,
    b: Vec4,
    en: Vec4
  ): AccEdgeResult = {
    val pre = accPreEdge(cfg, resetBit, rCur, a, b, en)
    val stepRes = stepRegAtEdge(cfg, resetBit, RegInitVal(allZero(4)), pre.rEff, pre.writeR, 4)
    val wordPost = concat4(stepRes.nextVal, slice4(a, 0, 3))
    {
      rNext: stepRes.nextVal,
      wordPre: pre.wordPre,
      wordPost: wordPost,
      conflictWarn: stepRes.conflictWarn,
    }
  }
}
