// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-A.3-002 `[SHALL]` 上の回路の `word` はクロックの立ち上がり直後に `0x8C` でなければならない。
// END NSX SPEC

// NSX-A.3-002 の形式モデルと証明（Unit Q4）
//
// 付録A.3 `Acc` 回路および適合試験 `main-book-Acc.nsx` の全遷移をモデル化し、
// 1. 試験手順どおりに `0x0C` (12) → クロック立ち上がり → `0x8C` (140) となること
// 2. 任意の入力列（a, b, en, p_reset）の下でリセット優先・条件付き加算更新・出力観測が保たれること
// を記号証明するとともに、Lean の `nsx-itf-check` と突き合わせる ITF トレースを出力する。
module NSX_A_3_002 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"

  var r: Vec4
  var prevR: Vec4
  var a: Vec4
  var b: Vec4
  var en: Bit4
  var p_reset: Bit4
  var word: Vec4
  var lastWordPre: Vec4
  var hasTicked: bool

  // @req NSX-A.3-001
  // @req NSX-A.3-002
  pure def computeWord(cfg: ResetConfig, rst: Bit4, rVal: Vec4, aVal: Vec4): Vec4 = {
    val rEff = applyAsyncReset(cfg, rst, RegInitVal(allZero(4)), rVal, 4)
    concat4(rEff, slice4(aVal, 0, 3))
  }

  // `quint verify` 用の初期状態と任意入力ステップ
  action init = {
    all {
      r' = allZero(4),
      prevR' = allZero(4),
      a' = allZero(4),
      b' = allZero(4),
      en' = B0,
      p_reset' = B1,
      word' = allZero(8),
      lastWordPre' = allZero(8),
      hasTicked' = false,
    }
  }

  // DRIVE 操作に対応（組合せ出力 word を即座に再計算）
  action driveAct(aVal: int, bVal: int, enVal: int): bool = {
    val aNext = fromNat(4, aVal)
    val bNext = fromNat(4, bVal)
    val enNext = if (enVal == 0) B0 else B1
    all {
      r' = r,
      prevR' = prevR,
      a' = aNext,
      b' = bNext,
      en' = enNext,
      p_reset' = p_reset,
      word' = computeWord(defaultResetConfig, p_reset, r, aNext),
      lastWordPre' = lastWordPre,
      hasTicked' = hasTicked,
    }
  }

  // RESET-ON / RESET-OFF 操作に対応
  action resetAct(active: bool): bool = {
    val rstNext = if (active) B1 else B0
    val rEff = applyAsyncReset(defaultResetConfig, rstNext, RegInitVal(allZero(4)), r, 4)
    all {
      r' = rEff,
      prevR' = prevR,
      a' = a,
      b' = b,
      en' = en,
      p_reset' = rstNext,
      word' = computeWord(defaultResetConfig, rstNext, rEff, a),
      lastWordPre' = lastWordPre,
      hasTicked' = hasTicked,
    }
  }

  // TICK 操作に対応（立ち上がりエッジで Acc を 1サイクル進める）
  action tickAct: bool = {
    val res = accClockEdge(defaultResetConfig, p_reset, r, a, b, [en])
    all {
      prevR' = r,
      r' = res.rNext,
      a' = a,
      b' = b,
      en' = en,
      p_reset' = p_reset,
      word' = res.wordPost,
      lastWordPre' = res.wordPre,
      hasTicked' = true,
    }
  }

  // 記号モデル検査用の汎用 1サイクル遷移（入力・リセットを非決定的に選択）
  action step = {
    nondet aVal = 0.to(15).oneOf()
    nondet bVal = 0.to(15).oneOf()
    nondet enBit = Set(B0, B1).oneOf()
    nondet rstBit = Set(B0, B1).oneOf()
    val aVec = fromNat(4, aVal)
    val bVec = fromNat(4, bVal)
    val res = accClockEdge(defaultResetConfig, rstBit, r, aVec, bVec, [enBit])
    all {
      prevR' = r,
      r' = res.rNext,
      a' = aVec,
      b' = bVec,
      en' = enBit,
      p_reset' = rstBit,
      word' = res.wordPost,
      lastWordPre' = res.wordPre,
      hasTicked' = true,
    }
  }

  // 任意の入力・リセット列で常に保たれる Acc 仕様不変条件
  // @req NSX-A.3-001
  // @req NSX-A.3-002
  val nsx_a_3_002_inv = hasTicked implies (
    (p_reset == B1 implies (
      r == allZero(4) and
      lastWordPre == concat4(allZero(4), slice4(a, 0, 3)) and
      word == concat4(allZero(4), slice4(a, 0, 3))
    )) and
    (p_reset == B0 implies (
      lastWordPre == concat4(prevR, slice4(a, 0, 3)) and
      r == (if (en == B1) add4(a, b, 4) else prevR) and
      word == concat4(r, slice4(a, 0, 3))
    ))
  )

  // 付録A.3 試験条件（L1683〜1686）の純粋評価検証
  run accEdgePureTest = {
    val edge = accClockEdge(defaultResetConfig, B0, allZero(4), fromNat(4, 3), fromNat(4, 5), [B1])
    all {
      assert(edge.wordPre == fromNat(8, 0x0c)),
      assert(edge.rNext == fromNat(4, 8)),
      assert(edge.wordPost == fromNat(8, 0x8c)),
      assert(not(edge.conflictWarn)),
    }
  }

  // 適合試験 main-book-Acc.nsx の全操作列（DRIVE/RESET-ON/TICK/RESET-OFF/DRIVE/SAMPLE/TICK/SAMPLE）
  // このテストから ITF トレース `build/Acc_*.itf.json` を生成して Lean と突合する。
  run accComplianceTraceTest = {
    init
      .then(driveAct(0, 0, 0))
      .then(resetAct(true))
      .then(tickAct)
      .then(resetAct(false))
      .then(driveAct(3, 5, 1))
      .expect(word == fromNat(8, 12))   // 0x0C (NSX-A.3-001)
      .then(tickAct)
      .expect(word == fromNat(8, 140))  // 0x8C (NSX-A.3-002)
      .expect(nsx_a_3_002_inv)
  }
}
