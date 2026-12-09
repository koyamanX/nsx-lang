// SPDX-License-Identifier: Apache-2.0
// 幅決定・幅3つ組 W(E) = (T, V, S)・文脈幅・整数式規則モデル（Unit Q3）
//
// 対応する仕様範囲: 第2.2節（NSX-2.2-001〜031）
// 連結や複合演算の中で外部から結果幅が与えられない式 E に対し、
//   T(E): 周囲の演算へ伝播させ得る潜在幅
//   V(E): 乗算・ビット演算・動的シフト等から決まる下位評価幅
//   S(E): 連結要素や自己完結位置で実際に割り当てる幅
// の3つ組 W(E) = (T, V, S) と、転送先コンテキストの規則をモデル化する。
module width {
  import values4.* from "./values4"

  // ------------------------------------------------------------
  // 1. 幅3つ組 W(E) = (T, V, S) と基本結合子（NSX-2.2-023〜031）
  // ------------------------------------------------------------

  // 連結内複合式の中間幅情報
  // @req NSX-2.2-023
  type WidthTriple = {
    t: int,
    v: int,
    s: int,
  }

  pure def maxInt(a: int, b: int): int = if (a >= b) a else b

  // 幅3つ組の整形式条件（すべての有効な信号式で 1 <= V <= S <= T が保たれる）
  pure def validTriple(w: WidthTriple): bool = {
    (1 <= w.v) and (w.v <= w.s) and (w.s <= w.t)
  }

  // 宣言済み信号・幅付きリテラル・選択結果・明示幅変換の W = (w, w, w)
  // @req NSX-2.2-002
  // @req NSX-2.2-003
  // @req NSX-2.2-023
  pure def wAtom(w: int): WidthTriple = { t: w, v: w, s: w }

  // 信号同士の加減算: W = (max(Tl, Tr), max(Vl, Vr), max(Tl, Tr))
  // @req NSX-2.2-024
  pure def wAddSub(l: WidthTriple, r: WidthTriple): WidthTriple = {
    t: maxInt(l.t, r.t),
    v: maxInt(l.v, r.v),
    s: maxInt(l.t, r.t),
  }

  // 信号同士の乗算: W = (Tl + Tr, max(Vl, Vr), max(Vl, Vr))
  // @req NSX-2.2-025
  pure def wMul(l: WidthTriple, r: WidthTriple): WidthTriple = {
    t: l.t + r.t,
    v: maxInt(l.v, r.v),
    s: maxInt(l.v, r.v),
  }

  // 二項ビット演算（&, ^, |）: W = (max(Tl, Tr), max(Vl, Vr), max(Vl, Vr))
  // @req NSX-2.2-026
  pure def wBitBin(l: WidthTriple, r: WidthTriple): WidthTriple = {
    t: maxInt(l.t, r.t),
    v: maxInt(l.v, r.v),
    s: maxInt(l.v, r.v),
  }

  // ビット反転（~L）: W = (T(L), V(L), V(L))
  // @req NSX-2.2-027
  pure def wBitNot(l: WidthTriple): WidthTriple = {
    t: l.t,
    v: l.v,
    s: l.v,
  }

  // 実行時信号によるシフト（L << r, L >> r）: W = (T(L), V(L), V(L))
  // @req NSX-2.2-027
  pure def wDynShift(l: WidthTriple, _r: WidthTriple): WidthTriple = {
    t: l.t,
    v: l.v,
    s: l.v,
  }

  // 非負の定数量によるシフト（L << c, L >> c）: W = (T(L), T(L), T(L))
  // @req NSX-2.2-028
  pure def wConstShift(l: WidthTriple): WidthTriple = {
    t: l.t,
    v: l.t,
    s: l.t,
  }

  // 比較・論理演算・リダクション: W = (1, 1, 1)
  // @req NSX-2.2-029
  pure val wPred: WidthTriple = { t: 1, v: 1, s: 1 }

  // 信号式同士の条件式 if (c) A else B: W = (T(A), T(A), T(A))
  // @req NSX-2.2-020
  // @req NSX-2.2-030
  pure def wCondSignal(a: WidthTriple, _b: WidthTriple): WidthTriple = {
    t: a.t,
    v: a.t,
    s: a.t,
  }

  // 2要素の連結 {hi, lo}: W = (Thi + Tlo, Shi + Slo, Shi + Slo)
  // @req NSX-2.2-031
  pure def wConcat2(hi: WidthTriple, lo: WidthTriple): WidthTriple = {
    t: hi.t + lo.t,
    v: hi.s + lo.s,
    s: hi.s + lo.s,
  }

  // 多要素の連結 {e_1, ..., e_n}: W = (ΣT, ΣS, ΣS)
  // @req NSX-2.2-031
  pure def wConcatList(elems: List[WidthTriple]): WidthTriple = {
    elems.foldl({ t: 0, v: 0, s: 0 }, (acc, e) => {
      t: acc.t + e.t,
      v: acc.v + e.s,
      s: acc.s + e.s,
    })
  }

  // ------------------------------------------------------------
  // 2. 幅なし整数と信号式の区別・二項/条件式・文脈幅決定（NSX-2.2-001〜022）
  // ------------------------------------------------------------

  // 式の静的幅種別
  type ExprWidth =
    | UnsizedInt
    | SizedSig(WidthTriple)
    | InvalidWidth

  // 幅の推定方向に関わる二項演算の分類
  type BinWidthKind =
    | OpAddSub
    | OpBitwise
    | OpMul

  // 二項演算の幅規則（左項が整数・右項が信号の形を拒否し、右項の整数には左項の幅を与える）
  // @req NSX-2.2-007
  // @req NSX-2.2-008
  // @req NSX-2.2-009
  pure def wBinExpr(kind: BinWidthKind, lhs: ExprWidth, rhs: ExprWidth): ExprWidth = {
    match lhs {
      | InvalidWidth => InvalidWidth
      | UnsizedInt =>
        match rhs {
          | UnsizedInt => UnsizedInt
          // 左項が整数・右項が信号の二項演算はコンパイルエラー（NSX-2.2-008）
          | SizedSig(_) => InvalidWidth
          | InvalidWidth => InvalidWidth
        }
      | SizedSig(wl) =>
        match rhs {
          | InvalidWidth => InvalidWidth
          // 右項の整数には演算の評価幅を与える（NSX-2.2-007）
          | UnsizedInt =>
            match kind {
              | OpAddSub => SizedSig(wAddSub(wl, wAtom(wl.s)))
              | OpBitwise => SizedSig(wBitBin(wl, wAtom(wl.v)))
              | OpMul => SizedSig(wMul(wl, wAtom(wl.v)))
            }
          | SizedSig(wr) =>
            match kind {
              | OpAddSub => SizedSig(wAddSub(wl, wr))
              | OpBitwise => SizedSig(wBitBin(wl, wr))
              | OpMul => SizedSig(wMul(wl, wr))
            }
        }
    }
  }

  // 条件式 if (c) tBr else fBr の幅規則（else 省略禁止、片側のみ整数の場合は他方の信号幅を採用）
  // @req NSX-2.2-012
  // @req NSX-2.2-013
  // @req NSX-2.2-020
  // @req NSX-2.2-021
  // @req NSX-2.2-030
  pure def wCondExpr(hasElse: bool, tBr: ExprWidth, fBr: ExprWidth): ExprWidth = {
    if (not(hasElse)) {
      InvalidWidth
    } else {
      match tBr {
        | InvalidWidth => InvalidWidth
        | UnsizedInt =>
          match fBr {
            | InvalidWidth => InvalidWidth
            | UnsizedInt => UnsizedInt
            // 真側のみ整数なら偽側の信号幅を基準とする（NSX-2.2-021）
            | SizedSig(wf) => SizedSig({ t: wf.t, v: wf.t, s: wf.t })
          }
        | SizedSig(wt) =>
          match fBr {
            | InvalidWidth => InvalidWidth
            // 真側が信号なら真側を基準とする（NSX-2.2-021, 030）
            | UnsizedInt => SizedSig({ t: wt.t, v: wt.t, s: wt.t })
            | SizedSig(wf) => SizedSig(wCondSignal(wt, wf))
          }
      }
    }
  }

  // 連結要素として配置できるか検査する（幅なし整数だけの式は不許可: EBNF-049）
  // @req NSX-2.2-001
  pure def wConcatElemCheck(elem: ExprWidth): ExprWidth = {
    match elem {
      | SizedSig(w) => SizedSig(w)
      | UnsizedInt => InvalidWidth
      | InvalidWidth => InvalidWidth
    }
  }

  // 直接代入・仮引数渡しで用いる評価幅（直接の受け側幅 targetW と式の S(E) の大きい方）
  // 整数のみの式（UnsizedInt）は整数計算終了後に targetW を適用する（NSX-2.2-004〜006, 010, 011）。
  // @req NSX-2.2-001
  // @req NSX-2.2-004
  // @req NSX-2.2-005
  // @req NSX-2.2-006
  // @req NSX-2.2-010
  // @req NSX-2.2-011
  // @req NSX-2.2-015
  // @req NSX-2.2-016
  // @req NSX-2.2-018
  // @req NSX-2.2-022
  pure def directEvalWidth(targetW: int, rhs: ExprWidth): int = {
    match rhs {
      | UnsizedInt => targetW
      | SizedSig(w) => maxInt(targetW, w.s)
      | InvalidWidth => 0
    }
  }

  // ------------------------------------------------------------
  // 3. 幅規則と 4状態値計算を結合した評価ヘルパ
  // ------------------------------------------------------------

  // 信号と幅なし整数（int）の直接転送評価（レジスタ/出力/実引数の幅 targetW へ合わせる）
  // @req NSX-2.2-004
  // @req NSX-2.2-005
  // @req NSX-2.2-014
  // @req NSX-2.2-017
  pure def evalDirectInt(targetW: int, valInt: int): Vec4 = {
    fromNat(targetW, valInt)
  }

  // 信号 a + 定数 k を、直接転送先幅 targetW の文脈で評価する（例: q[20] = a[4] + 17）
  // @req NSX-2.2-007
  // @req NSX-2.2-014
  // @req NSX-2.2-016
  pure def evalDirectAddInt(targetW: int, a: Vec4, k: int): Vec4 = {
    val ctxW = maxInt(targetW, a.length())
    resizeUnsigned4(add4(a, fromNat(ctxW, k), ctxW), targetW)
  }

  // 条件式 if (c) t else f を幅 targetW の文脈で評価する（狭い方は 0 拡張、広い方は下位残し）
  // @req NSX-2.2-011
  // @req NSX-2.2-022
  pure def evalCondWithWidth(targetW: int, c: Vec4, tVal: Vec4, fVal: Vec4): Vec4 = {
    mux4(c, tVal, fVal, targetW)
  }
}
