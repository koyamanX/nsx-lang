-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-8.7-004 `[SHALL]` 要素数 `N` の内部配列（`wire arr[N][W]`・`T wire arr[N]`、`reg arr[N][W]`・`T reg arr[N]`、および構造体変数のメンバ配列）に対する実行時信号式 `idx` を用いた読み出し `arr[idx]` は、`idx` を高々1回評価した上で、`0 <= idx < N` のとき第 `idx` 要素の値を返し、`idx >= N` のとき値を不定としなければならない。
-- END NSX SPEC

import NSX.FourState

namespace NSX.SpecItems

open NSX

/-- 内部配列に対する動的信号インデックス読み出しの1サイクル評価結果。 -/
structure DynArrayReadOutcome (σ : Type) where
  idxEvalCount : Nat
  value : Vec4
  nextState : σ
  deriving DecidableEq, Repr

/-- 要素リストから第 `idx` 要素（範囲外は幅 `elemWidth` の全ビット不定 `X`）を返す。 -/
def readArrayElemOrX : List Vec4 → Nat → Nat → Vec4
  | [], _, w => Vec4.allX w
  | x :: _, 0, _ => x
  | _ :: xs, k + 1, w => readArrayElemOrX xs k w

theorem readArrayElemOrX_in_bounds :
    ∀ (elems : List Vec4) (idx w : Nat) (h : idx < elems.length),
      readArrayElemOrX elems idx w = elems[idx]'h
  | [], _, _, h => by simp at h
  | x :: _, 0, _, _ => rfl
  | _ :: xs, k + 1, w, h => by
      have hk : k < xs.length := Nat.lt_of_succ_lt_succ h
      exact readArrayElemOrX_in_bounds xs k w hk

theorem readArrayElemOrX_out_of_bounds :
    ∀ (elems : List Vec4) (idx w : Nat),
      elems.length ≤ idx → readArrayElemOrX elems idx w = Vec4.allX w
  | [], _, _, _ => rfl
  | _ :: _, 0, _, h => by simp at h
  | _ :: xs, k + 1, w, h => by
      have hk : xs.length ≤ k := Nat.le_of_succ_le_succ h
      exact readArrayElemOrX_out_of_bounds xs k w hk

/-- 有効サイクルで `idx` をちょうど1回評価し、範囲内は第 `idx` 要素、範囲外は不定値 `X` を返す。 -/
def evalDynamicArrayRead4 {σ : Type}
    (active : Bool)
    (evalIdx : σ → Nat × σ)
    (s0 : σ)
    (elems : List Vec4)
    (elemWidth : Nat) : DynArrayReadOutcome σ :=
  if !active then
    { idxEvalCount := 0
      value := Vec4.allX elemWidth
      nextState := s0 }
  else
    let p := evalIdx s0
    { idxEvalCount := 1
      value := readArrayElemOrX elems p.1 elemWidth
      nextState := p.2 }

theorem nsx_8_7_004 {σ : Type}
    (active : Bool)
    (evalIdx : σ → Nat × σ)
    (s0 : σ)
    (elems : List Vec4)
    (elemWidth : Nat) :
    let out := evalDynamicArrayRead4 active evalIdx s0 elems elemWidth
    let idx := (evalIdx s0).1
    out.idxEvalCount ≤ 1 ∧
    (active = false → out.idxEvalCount = 0 ∧ out.nextState = s0) ∧
    (active = true →
      out.idxEvalCount = 1 ∧
      out.nextState = (evalIdx s0).2 ∧
      (∀ (h : idx < elems.length), out.value = elems[idx]'h) ∧
      (elems.length ≤ idx → out.value = Vec4.allX elemWidth)) := by
  cases active with
  | false =>
      simp [evalDynamicArrayRead4]
  | true =>
      refine ⟨by simp [evalDynamicArrayRead4], by simp, ?_⟩
      intro _
      refine ⟨rfl, rfl, ?_, ?_⟩
      · intro h
        exact readArrayElemOrX_in_bounds elems (evalIdx s0).1 elemWidth h
      · intro hge
        exact readArrayElemOrX_out_of_bounds elems (evalIdx s0).1 elemWidth hge

end NSX.SpecItems
