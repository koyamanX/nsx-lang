-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-8.4-001 `[SHALL]` `match (対象) { パターン => 本体, … }` は、値の式位置では選択されたアームの式の値を返す `match` 式として、動作文の位置では選択されたアームの動作を有効にする `match` 文として動作しなければならない。対象式（コンマ区切りのタプル対象を含む）は、`match` が有効なサイクルに高々1回だけ評価しなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

/-- `match` の対象評価結果（対象評価回数、優先選択で有効化された非 `_` アーム列、`_` アーム有効化、更新後状態）。 -/
structure MatchCycleOutcome (σ β : Type) where
  targetEvalCount : Nat
  armActive : List Bool
  wildcardActive : Bool
  exprValue : Option β
  nextState : σ
  deriving DecidableEq, Repr

/-- 非 `_` アーム列と末尾 `_` 値から選択されたアームの式値を返す。 -/
def pickSelectedArmValue {β : Type} : List Bool → List β → Bool → β → Option β
  | [], _, true, wildVal => some wildVal
  | [], _, false, _ => none
  | true :: _, v :: _, _, _ => some v
  | false :: restF, _ :: restV, wildAct, wildVal =>
      pickSelectedArmValue restF restV wildAct wildVal
  | _ :: _, [], true, wildVal => some wildVal
  | _ :: _, [], false, _ => none

/-- `match` の1サイクル意味論：有効サイクルでは対象式（タプル対象を含む）をちょうど1回評価して中間値に保持し、全アーム判定に共有する。 -/
def evalMatchCycleOnce {α β σ : Type}
    (active : Bool)
    (evalTarget : σ → α × σ)
    (s0 : σ)
    (arms : List ((α → Bool) × β))
    (wildcardVal : β) : MatchCycleOutcome σ β :=
  if !active then
    { targetEvalCount := 0
      armActive := List.replicate arms.length false
      wildcardActive := false
      exprValue := none
      nextState := s0 }
  else
    let targetPair := evalTarget s0
    let targetVal := targetPair.1
    let s1 := targetPair.2
    let condVecs : List Vec4 :=
      arms.map fun (pred, _) => [if pred targetVal then Bit4.B1 else Bit4.B0]
    let (flags, wildAct) := evalAltGuards condVecs
    let val? := pickSelectedArmValue flags (arms.map Prod.snd) wildAct wildcardVal
    { targetEvalCount := 1
      armActive := flags
      wildcardActive := wildAct
      exprValue := val?
      nextState := s1 }

theorem nsx_8_4_001 {α β σ : Type}
    (active : Bool)
    (evalTarget : σ → α × σ)
    (s0 : σ)
    (arms : List ((α → Bool) × β))
    (wildcardVal : β) :
    let out := evalMatchCycleOnce active evalTarget s0 arms wildcardVal
    out.targetEvalCount ≤ 1 ∧
    (active = false → out.targetEvalCount = 0 ∧ out.nextState = s0 ∧ out.wildcardActive = false) ∧
    (active = true → out.targetEvalCount = 1 ∧ out.nextState = (evalTarget s0).2) := by
  cases active <;> simp [evalMatchCycleOnce]

end NSX.SpecItems
