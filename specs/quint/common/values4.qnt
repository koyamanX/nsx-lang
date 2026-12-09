// SPDX-License-Identifier: Apache-2.0
// 4状態ビット列・信号演算・選択・連結・幅変換・双方向解決モデル（Unit Q2）
//
// 対応する仕様範囲: 第2.1, 2.2(一部), 2.3, 2.4節, 3.1-017/019, 5.3-036
// Apalache による記号モデル検査と互換性を持たせるため、再帰を使わず
// `range(0, w).foldl(...)` の反復で全演算を構成している。
module values4 {
  // ------------------------------------------------------------
  // 1. 基本型と表現規約（LSB-first: index 0 がビット0）
  // ------------------------------------------------------------

  // NSX の 4 状態論理値（0 / 1 / 不定 X / ハイインピーダンス Z）
  // @req NSX-2.1-004
  // @req NSX-2.1-006
  type Bit4 =
    | B0
    | B1
    | BX
    | BZ

  // ビットベクトル（index 0 が最下位ビット、index W-1 が最上位ビット）
  // @req NSX-2.1-003
  type Vec4 = List[Bit4]

  // 整数変換結果（全ビットが 0/1 なら Known(n)、X/Z を含めば HasXZ）
  type NatDecode =
    | Known(int)
    | HasXZ

  // ------------------------------------------------------------
  // 2. 生成・変換・リテラルサイズ調整
  // ------------------------------------------------------------

  // 指定幅 w を単一ビット b で埋めたベクトルを作る。
  pure def repeatBit(w: int, b: Bit4): Vec4 = {
    range(0, w).foldl([], (acc, _) => acc.append(b))
  }

  pure def allZero(w: int): Vec4 = repeatBit(w, B0)
  pure def allX(w: int): Vec4 = repeatBit(w, BX)
  pure def allZ(w: int): Vec4 = repeatBit(w, BZ)

  // MSB-first のビット列（2進表記と同じ左→右順）を内部の LSB-first Vec4 に変換する。
  // @req NSX-2.1-003
  pure def fromMsb(msbBits: List[Bit4]): Vec4 = {
    msbBits.foldl([], (acc, b) => [b].concat(acc))
  }

  // 内部の LSB-first Vec4 を MSB-first の表記順へ変換する。
  // @req NSX-2.1-003
  pure def toMsb(v: Vec4): List[Bit4] = {
    v.foldl([], (acc, b) => [b].concat(acc))
  }

  // ベクトルに X または Z が含まれるか判定する。
  pure def hasXZ(v: Vec4): bool = {
    v.foldl(false, (acc, b) => acc or (b == BX) or (b == BZ))
  }

  // 非負整数 n を幅 w の 2値 Vec4（LSB-first）に変換する。
  // @req NSX-2.1-003
  pure def fromNat(w: int, n: int): Vec4 = {
    val st = range(0, w).foldl({ rem: n, bits: [] }, (acc, _) => {
      rem: acc.rem / 2,
      bits: acc.bits.append(if (acc.rem % 2 == 1) B1 else B0),
    })
    st.bits
  }

  // 符号なし Vec4 を整数へ変換する（X/Z を含む場合は HasXZ）。
  // @req NSX-2.3-002
  pure def toNat(v: Vec4): NatDecode = {
    if (hasXZ(v)) {
      HasXZ
    } else {
      val st = v.foldl({ mult: 1, sum: 0 }, (acc, b) => {
        mult: acc.mult * 2,
        sum: acc.sum + (if (b == B1) acc.mult else 0),
      })
      Known(st.sum)
    }
  }

  // 明示幅リテラルのサイズ調整（超過時は上位切り捨て、不足時は左端が Z なら Z 埋め、それ以外は 0 埋め）。
  // @req NSX-2.1-020
  // @req NSX-2.1-021
  pure def sizeBasedLiteral(rawBitsLsb: Vec4, leftmostIsZ: bool, targetW: int): Vec4 = {
    val rawLen = rawBitsLsb.length()
    val fillBit = if (leftmostIsZ) BZ else B0
    range(0, targetW).foldl([], (acc, k) =>
      acc.append(if (k < rawLen) rawBitsLsb[k] else fillBit)
    )
  }

  // ------------------------------------------------------------
  // 3. ビット単位の 4状態論理と双方向解決
  // ------------------------------------------------------------

  // 1ビット反転（~Z = X, ~X = X）
  // @req NSX-2.3-007
  // @req NSX-2.3-034
  pure def notBit4(b: Bit4): Bit4 = {
    match b {
      | B0 => B1
      | B1 => B0
      | BX => BX
      | BZ => BX
    }
  }

  // 1ビット 4状態 AND（0 & x == 0, 1 & 1 == 1, それ以外は X）
  // @req NSX-2.3-008
  pure def andBit4(a: Bit4, b: Bit4): Bit4 = {
    if (a == B0 or b == B0) B0
    else if (a == B1 and b == B1) B1
    else BX
  }

  // 1ビット 4状態 OR（1 | x == 1, 0 | 0 == 0, それ以外は X）
  // @req NSX-2.3-008
  pure def orBit4(a: Bit4, b: Bit4): Bit4 = {
    if (a == B1 or b == B1) B1
    else if (a == B0 and b == B0) B0
    else BX
  }

  // 1ビット 4状態 XOR（X/Z を含むと X）
  // @req NSX-2.3-008
  pure def xorBit4(a: Bit4, b: Bit4): Bit4 = {
    if ((a == B0 and b == B0) or (a == B1 and b == B1)) B0
    else if ((a == B0 and b == B1) or (a == B1 and b == B0)) B1
    else BX
  }

  // 同一強さの双方向（inout）1ビット駆動解決
  // Z は能動駆動に数えず（NSX-3.1-017）、競合駆動も継続（NSX-3.1-018）し、0 と 1 の競合は X となる（NSX-3.1-019, NSX-5.3-036）。
  // @req NSX-3.1-016
  // @req NSX-3.1-017
  // @req NSX-3.1-018
  // @req NSX-3.1-019
  // @req NSX-5.3-036
  pure def resolveBit4(d1: Bit4, d2: Bit4): Bit4 = {
    if (d1 == BZ) d2
    else if (d2 == BZ) d1
    else if (d1 == B0 and d2 == B0) B0
    else if (d1 == B1 and d2 == B1) B1
    else BX
  }

  // 明示的幅指定版の双方向端子解決（Apalache 記号検証用: 幅 w を定数で与える）
  // @req NSX-3.1-017
  // @req NSX-3.1-019
  // @req NSX-5.3-036
  pure def resolveVec4W(d1: Vec4, d2: Vec4, w: int): Vec4 = {
    val s1 = d1.length()
    val s2 = d2.length()
    range(0, w).foldl([], (acc, k) =>
      acc.append(resolveBit4(if (k < s1) d1[k] else BZ, if (k < s2) d2[k] else BZ))
    )
  }

  // ベクトル単位の双方向端子解決（両入力は同じ幅を持つ前提）
  // @req NSX-3.1-017
  // @req NSX-3.1-019
  // @req NSX-5.3-036
  pure def resolveVec4(d1: Vec4, d2: Vec4): Vec4 = resolveVec4W(d1, d2, d1.length())

  // ------------------------------------------------------------
  // 4. 幅調整・選択・スライス・連結・明示的幅変換
  // ------------------------------------------------------------

  // 符号なし幅調整（広げる場合は上位を 0 で埋め、狭める場合は下位ビットを残す）。
  // @req NSX-2.2-014
  // @req NSX-2.2-017
  // @req NSX-2.4-014
  // @req NSX-2.4-015
  pure def resizeUnsigned4(v: Vec4, w: int): Vec4 = {
    val srcLen = v.length()
    range(0, w).foldl([], (acc, k) =>
      acc.append(if (k < srcLen) v[k] else B0)
    )
  }

  pure def zeroExt4(v: Vec4, w: int): Vec4 = resizeUnsigned4(v, w)
  pure def trunc4(v: Vec4, w: int): Vec4 = resizeUnsigned4(v, w)

  // 明示的符号付き幅変換 W#(a)（広げる場合は元の MSB を上位に複製、狭める場合は下位 W ビット）。
  // @req NSX-2.3-003
  // @req NSX-2.4-016
  // @req NSX-2.4-017
  pure def resizeSigned4(v: Vec4, w: int): Vec4 = {
    val srcLen = v.length()
    val signBit = if (srcLen > 0) v[srcLen - 1] else BX
    range(0, w).foldl([], (acc, k) =>
      acc.append(if (k < srcLen) v[k] else signBit)
    )
  }

  pure def signExt4(v: Vec4, w: int): Vec4 = resizeSigned4(v, w)

  // 単一ビット選択 a[idx]（範囲外は不定 X を返す）。
  // @req NSX-2.4-002
  // @req NSX-2.4-003
  // @req NSX-2.4-023
  pure def bitSelect4(v: Vec4, idx: int): Vec4 = {
    if (idx >= 0 and idx < v.length()) [v[idx]] else [BX]
  }

  // スライス a[i:j]（幅 abs(i-j)+1、i 番が最上位、j 番が最下位になる順に並べる）。
  // 例: a[0:3] は元のビット 0..3 を逆順（0 が MSB、3 が LSB）で返す。
  // Apalache が range 上限を定数畳み込みできるよう、val を挟まず直接式を書く。
  // @req NSX-2.4-006
  // @req NSX-2.4-007
  pure def slice4(v: Vec4, i: int, j: int): Vec4 = {
    val srcLen = v.length()
    range(0, (if (i >= j) i - j else j - i) + 1).foldl([], (acc, k) => {
      val srcIdx = if (i >= j) (j + k) else (j - k)
      acc.append(if (srcIdx >= 0 and srcIdx < srcLen) v[srcIdx] else BX)
    })
  }

  // ビット連結 {hi, lo}（hi を上位、lo を下位に配置する。LSB-first のため lo ++ hi となる）。
  // @req NSX-2.4-008
  // @req NSX-2.4-009
  pure def concat4(hi: Vec4, lo: Vec4): Vec4 = lo.concat(hi)

  // 単一要素連結 {a}（幅と値は要素 a に等しい）。
  // @req NSX-2.4-024
  pure def concatSingle4(a: Vec4): Vec4 = a

  // 反復連結 N{v}
  // @req NSX-2.4-011
  // @req NSX-2.4-013
  pure def repeatConcat4(n: int, v: Vec4): Vec4 = {
    range(0, n).foldl([], (acc, _) => acc.concat(v))
  }

  // ------------------------------------------------------------
  // 5. ベクトルビット演算・リダクション
  // ------------------------------------------------------------

  // 評価幅 w に揃えて全ビットを反転する。
  // @req NSX-2.3-007
  pure def not4(v: Vec4, w: int): Vec4 = {
    val vw = resizeUnsigned4(v, w)
    range(0, w).foldl([], (acc, k) => acc.append(notBit4(vw[k])))
  }

  // 評価幅 w にゼロ拡張（または下位 w ビット切り出し）してビット単位 AND / OR / XOR を行う。
  // @req NSX-2.3-008
  // @req NSX-2.3-009
  pure def and4(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    range(0, w).foldl([], (acc, k) => acc.append(andBit4(aw[k], bw[k])))
  }

  // @req NSX-2.3-008
  pure def or4(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    range(0, w).foldl([], (acc, k) => acc.append(orBit4(aw[k], bw[k])))
  }

  // @req NSX-2.3-008
  pure def xor4(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    range(0, w).foldl([], (acc, k) => acc.append(xorBit4(aw[k], bw[k])))
  }

  // リダクション演算（1ビット Vec4 を返す）
  // @req NSX-2.3-010
  // @req NSX-2.3-011
  pure def redAnd4(v: Vec4): Vec4 = [v.foldl(B1, (acc, b) => andBit4(acc, b))]

  // @req NSX-2.3-011
  pure def redOr4(v: Vec4): Vec4 = [v.foldl(B0, (acc, b) => orBit4(acc, b))]

  // @req NSX-2.3-011
  pure def redXor4(v: Vec4): Vec4 = [v.foldl(B0, (acc, b) => xorBit4(acc, b))]

  // 否定付きリダクション（~&a, ~|a, ~^a）
  // @req NSX-2.3-012
  // @req NSX-2.3-032
  pure def redNand4(v: Vec4): Vec4 = [notBit4(redAnd4(v)[0])]
  // @req NSX-2.3-012
  // @req NSX-2.3-032
  pure def redNor4(v: Vec4): Vec4 = [notBit4(redOr4(v)[0])]
  // @req NSX-2.3-012
  // @req NSX-2.3-032
  pure def redXnor4(v: Vec4): Vec4 = [notBit4(redXor4(v)[0])]

  // ------------------------------------------------------------
  // 6. 符号なし算術演算・シフト・比較・論理・条件選択
  // ------------------------------------------------------------

  // 全ビット既知（0/1）に対するリップルキャリー加算補助関数（invertB=true, carryIn=true で減算）
  pure def rippleAddKnown(aw: Vec4, bw: Vec4, w: int, invertB: bool, carryIn: bool): Vec4 = {
    val st = range(0, w).foldl({ carry: carryIn, bits: [] }, (acc, k) => {
      val ba = aw[k] == B1
      val bbRaw = bw[k] == B1
      val bb = if (invertB) not(bbRaw) else bbRaw
      val sum = (ba != bb) != acc.carry
      val nextCarry = (ba and bb) or (acc.carry and (ba != bb))
      {
        carry: nextCarry,
        bits: acc.bits.append(if (sum) B1 else B0),
      }
    })
    st.bits
  }

  // 評価幅 w での符号なし加算（評価幅を超える桁上がりは捨てる）
  // @req NSX-2.3-001
  // @req NSX-2.3-004
  // @req NSX-2.3-005
  pure def add4(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    if (hasXZ(aw) or hasXZ(bw)) allX(w) else rippleAddKnown(aw, bw, w, false, false)
  }

  // 評価幅 w での符号なし減算（2の補数加算 a + ~b + 1、評価幅超過は捨てる）
  // @req NSX-2.3-001
  // @req NSX-2.3-004
  // @req NSX-2.3-005
  pure def sub4(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    if (hasXZ(aw) or hasXZ(bw)) allX(w) else rippleAddKnown(aw, bw, w, true, true)
  }

  // 定数シフト補助（shAmount < 0 は不定 X、非負なら評価幅 w で押し出し捨て・0埋め）
  // @req NSX-2.3-013
  // @req NSX-2.3-014
  // @req NSX-2.3-015
  pure def shlNat4(a: Vec4, shAmount: int, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    if (shAmount < 0) {
      allX(w)
    } else {
      range(0, w).foldl([], (acc, k) =>
        acc.append(if (k - shAmount >= 0 and k - shAmount < w) aw[k - shAmount] else B0)
      )
    }
  }

  // 論理右シフト（符号なしとして上位を 0 で埋める）
  // @req NSX-2.3-002
  // @req NSX-2.3-013
  // @req NSX-2.3-014
  // @req NSX-2.3-015
  pure def shrNat4(a: Vec4, shAmount: int, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    if (shAmount < 0) {
      allX(w)
    } else {
      range(0, w).foldl([], (acc, k) =>
        acc.append(if (k + shAmount >= 0 and k + shAmount < w) aw[k + shAmount] else B0)
      )
    }
  }

  // 信号シフト量での左/右シフト
  // @req NSX-2.3-014
  // @req NSX-2.3-015
  pure def shlVec4(a: Vec4, shVec: Vec4, w: int): Vec4 = {
    match toNat(shVec) {
      | Known(n) => shlNat4(a, n, w)
      | HasXZ => allX(w)
    }
  }

  // @req NSX-2.3-002
  // @req NSX-2.3-014
  // @req NSX-2.3-015
  pure def shrVec4(a: Vec4, shVec: Vec4, w: int): Vec4 = {
    match toNat(shVec) {
      | Known(n) => shrNat4(a, n, w)
      | HasXZ => allX(w)
    }
  }

  // 符号なし乗算（シフト加算による厳密な w ビット積）
  // @req NSX-2.3-001
  // @req NSX-2.3-002
  // @req NSX-2.3-006
  pure def mul4(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    if (hasXZ(aw) or hasXZ(bw)) {
      allX(w)
    } else {
      range(0, w).foldl(allZero(w), (acc, k) =>
        if (bw[k] == B1) rippleAddKnown(acc, shlNat4(aw, k, w), w, false, false) else acc
      )
    }
  }

  // 符号なし比較（評価幅 w を指定する Apalache 互換版と自動幅版）
  // @req NSX-2.3-016
  // @req NSX-2.3-017
  pure def eq4W(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    if (hasXZ(aw) or hasXZ(bw)) {
      [BX]
    } else {
      val same = range(0, w).foldl(true, (acc, k) => acc and (aw[k] == bw[k]))
      [if (same) B1 else B0]
    }
  }

  pure def eq4(a: Vec4, b: Vec4): Vec4 = {
    eq4W(a, b, if (a.length() >= b.length()) a.length() else b.length())
  }

  // @req NSX-2.3-016
  // @req NSX-2.3-017
  pure def ne4(a: Vec4, b: Vec4): Vec4 = [notBit4(eq4(a, b)[0])]

  // MSB から降順に比較し、符号なし大小 (a < b) を判定する。
  // @req NSX-2.3-002
  // @req NSX-2.3-016
  // @req NSX-2.3-017
  pure def ult4W(a: Vec4, b: Vec4, w: int): Vec4 = {
    val aw = resizeUnsigned4(a, w)
    val bw = resizeUnsigned4(b, w)
    if (hasXZ(aw) or hasXZ(bw)) {
      [BX]
    } else {
      // st.decided = true となった最上位の差異ビットで大小が確定する
      val st = range(0, w).foldl({ decided: false, lt: false }, (acc, k) => {
        val idx = w - 1 - k
        if (acc.decided) acc
        else if (aw[idx] == B0 and bw[idx] == B1) { decided: true, lt: true }
        else if (aw[idx] == B1 and bw[idx] == B0) { decided: true, lt: false }
        else acc
      })
      [if (st.lt) B1 else B0]
    }
  }

  pure def ult4(a: Vec4, b: Vec4): Vec4 = {
    ult4W(a, b, if (a.length() >= b.length()) a.length() else b.length())
  }

  // @req NSX-2.3-002
  // @req NSX-2.3-016
  // @req NSX-2.3-017
  pure def ule4(a: Vec4, b: Vec4): Vec4 = [orBit4(ult4(a, b)[0], eq4(a, b)[0])]
  // @req NSX-2.3-002
  // @req NSX-2.3-016
  // @req NSX-2.3-017
  pure def ugt4(a: Vec4, b: Vec4): Vec4 = [ult4(b, a)[0]]
  // @req NSX-2.3-002
  // @req NSX-2.3-016
  // @req NSX-2.3-017
  pure def uge4(a: Vec4, b: Vec4): Vec4 = [notBit4(ult4(a, b)[0])]

  // 論理真偽値判定（1ビットでも 1 があれば真、全ビット 0 なら偽、それ以外は X）
  // @req NSX-2.3-018
  pure def truth4(v: Vec4): Bit4 = redOr4(v)[0]

  // @req NSX-2.3-019
  pure def logNot4(v: Vec4): Vec4 = [notBit4(truth4(v))]
  // @req NSX-2.3-019
  // @req NSX-2.3-024
  pure def logAnd4(a: Vec4, b: Vec4): Vec4 = [andBit4(truth4(a), truth4(b))]
  // @req NSX-2.3-019
  // @req NSX-2.3-024
  pure def logOr4(a: Vec4, b: Vec4): Vec4 = [orBit4(truth4(a), truth4(b))]

  // 条件式 if (cond) tVal else fVal の値選択（NSX-2.3-021, 022, 035）
  // @req NSX-2.3-021
  // @req NSX-2.3-022
  // @req NSX-2.3-035
  pure def mux4(cond: Vec4, tVal: Vec4, fVal: Vec4, w: int): Vec4 = {
    val tw = resizeUnsigned4(tVal, w)
    val fw = resizeUnsigned4(fVal, w)
    val c = truth4(cond)
    if (c == B1) tw
    else if (c == B0) fw
    else {
      // Verilog 互換の曖昧条件マージ: 一致する 0/1 ビットは保持、それ以外は X
      range(0, w).foldl([], (acc, k) =>
        acc.append(
          if (tw[k] == fw[k] and (tw[k] == B0 or tw[k] == B1)) tw[k] else BX
        )
      )
    }
  }
}
