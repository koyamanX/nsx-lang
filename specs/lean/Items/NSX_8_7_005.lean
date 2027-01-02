-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-8.7-005 `[SHALL]` 要素数 `N` の内部配列に対する実行時信号式 `idx` を用いた組合せ転送 `arr[idx] = 式;` または同期書き込み `arr[idx] := 式;`（メンバへの書き込み `arr[idx].m := 式;` を含む）は、`idx` および右辺の式を高々1回評価した上で、`0 <= idx < N` のとき第 `idx` 要素のみを対象として駆動または更新しなければならない。 `[SHALL NOT]` `idx >= N` のときはどの要素も駆動・更新してはならない。 `[SHALL]` `seq` の直下に置いた動的添字書き込みには全体で1つの実行ステップを割り当てなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX NSX.ControlAutomata

/-- 動的添字書き込みの1サイクル評価結果。 -/
structure DynArrayWriteOutcome (α σ : Type) where
  idxEvalCount : Nat
  rhsEvalCount : Nat
  elems : List α
  nextState : σ
  deriving DecidableEq, Repr

/-- `idx < elems.length` のとき第 `idx` 要素のみを `val` に置き換え、範囲外では全要素を保持する。 -/
def writeArrayAtIfInBounds {α : Type} : List α → Nat → α → List α
  | [], _, _ => []
  | _ :: xs, 0, v => v :: xs
  | x :: xs, k + 1, v => x :: writeArrayAtIfInBounds xs k v

theorem writeArrayAtIfInBounds_out_of_bounds {α : Type} :
    ∀ (elems : List α) (idx : Nat) (v : α),
      elems.length ≤ idx → writeArrayAtIfInBounds elems idx v = elems
  | [], _, _, _ => rfl
  | _ :: _, 0, _, h => by simp at h
  | x :: xs, k + 1, v, h => by
      have hk : xs.length ≤ k := Nat.le_of_succ_le_succ h
      simp [writeArrayAtIfInBounds, writeArrayAtIfInBounds_out_of_bounds xs k v hk]

theorem writeArrayAtIfInBounds_hit {α : Type} :
    ∀ (elems : List α) (idx : Nat) (v : α),
      idx < elems.length → (writeArrayAtIfInBounds elems idx v)[idx]? = some v
  | [], _, _, h => by simp at h
  | _ :: _, 0, _, _ => rfl
  | _ :: xs, k + 1, v, h => by
      have hk : k < xs.length := Nat.lt_of_succ_lt_succ h
      exact writeArrayAtIfInBounds_hit xs k v hk

theorem writeArrayAtIfInBounds_preserve_other {α : Type} :
    ∀ (elems : List α) (idx j : Nat) (v : α),
      j ≠ idx → (writeArrayAtIfInBounds elems idx v)[j]? = elems[j]?
  | [], _, _, _, _ => rfl
  | _ :: _, 0, 0, _, hne => absurd rfl hne
  | _ :: _, 0, _ + 1, _, _ => rfl
  | _ :: _, _ + 1, 0, _, _ => rfl
  | _ :: xs, k + 1, m + 1, v, hne => by
      have hkm : m ≠ k := fun h => hne (congrArg Nat.succ h)
      exact writeArrayAtIfInBounds_preserve_other xs k m v hkm

/-- 有効サイクルで `idx` と右辺を高々1回評価し、範囲内では第 `idx` 要素のみを更新する。 -/
def evalDynamicArrayWrite {α σ : Type}
    (active : Bool)
    (evalIdx : σ → Nat × σ)
    (evalRhs : σ → α × σ)
    (s0 : σ)
    (elems : List α) : DynArrayWriteOutcome α σ :=
  if !active then
    { idxEvalCount := 0
      rhsEvalCount := 0
      elems := elems
      nextState := s0 }
  else
    let pIdx := evalIdx s0
    let pRhs := evalRhs pIdx.2
    { idxEvalCount := 1
      rhsEvalCount := 1
      elems := writeArrayAtIfInBounds elems pIdx.1 pRhs.1
      nextState := pRhs.2 }

theorem nsx_8_7_005 {α σ : Type}
    (active : Bool)
    (evalIdx : σ → Nat × σ)
    (evalRhs : σ → α × σ)
    (s0 : σ)
    (elems : List α) :
    let out := evalDynamicArrayWrite active evalIdx evalRhs s0 elems
    let idx := (evalIdx s0).1
    let rhsVal := (evalRhs (evalIdx s0).2).1
    out.idxEvalCount ≤ 1 ∧
    out.rhsEvalCount ≤ 1 ∧
    seqStepCost .dynArrayWrite = 1 ∧
    (active = true →
      (idx < elems.length →
        out.elems[idx]? = some rhsVal ∧
        ∀ j, j ≠ idx → out.elems[j]? = elems[j]?) ∧
      (elems.length ≤ idx → out.elems = elems)) := by
  cases active with
  | false =>
      simp [evalDynamicArrayWrite, seqStepCost]
  | true =>
      refine ⟨by simp [evalDynamicArrayWrite], by simp [evalDynamicArrayWrite], rfl, ?_⟩
      intro _
      refine ⟨?_, ?_⟩
      · intro hlt
        exact ⟨writeArrayAtIfInBounds_hit elems (evalIdx s0).1 _ hlt,
               fun j hne => writeArrayAtIfInBounds_preserve_other elems (evalIdx s0).1 j _ hne⟩
      · intro hge
        exact writeArrayAtIfInBounds_out_of_bounds elems (evalIdx s0).1 _ hge

end NSX.SpecItems
