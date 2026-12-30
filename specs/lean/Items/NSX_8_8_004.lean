-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-8.8-004 `[SHALL]` `const func` の呼び出しは、すべての実引数が展開時に確定する定数である場合は展開時に評価して定数値を返し、実行時信号を含む場合はクロックサイクルを消費しない同一サイクルの組合せ論理として実引数を各々高々1回評価し、最初に到達する `return 式;` の値を返さなければならない。
-- END NSX SPEC

namespace NSX.SpecItems

/-- 到達順の `(成立条件, 戻り値)` 列と末尾フォールバック戻り値から最初に成立する `return` の値を返す。 -/
def firstReachedReturn {α β : Type} (argTuple : α) (fallback : β) :
    List ((α → Bool) × (α → β)) → β
  | [] => fallback
  | (guardFn, valFn) :: rest =>
      if guardFn argTuple then valFn argTuple
      else firstReachedReturn argTuple fallback rest

/-- `const func` 呼び出し評価結果（消費クロックサイクル数、実引数ごとの評価回数、算出値、更新後状態）。 -/
structure ConstFuncCallOutcome (β σ : Type) where
  cycleCost : Nat
  argEvalCount : Nat
  isFoldedConst : Bool
  returnValue : β
  nextState : σ
  deriving DecidableEq, Repr

/-- 定数実引数時は展開時に定数畳み込みし、実行時信号を含む場合は0サイクル組合せ論理として実引数を高々1回評価する。 -/
def evalConstFuncCall {α β σ : Type}
    (active : Bool)
    (constArg? : Option α)
    (evalRuntimeArg : σ → α × σ)
    (s0 : σ)
    (paths : List ((α → Bool) × (α → β)))
    (fallback : α → β) : ConstFuncCallOutcome β σ :=
  match constArg? with
  | some cArg =>
      { cycleCost := 0
        argEvalCount := 0
        isFoldedConst := true
        returnValue := firstReachedReturn cArg (fallback cArg) paths
        nextState := s0 }
  | none =>
      if !active then
        let dummy := (evalRuntimeArg s0).1
        { cycleCost := 0
          argEvalCount := 0
          isFoldedConst := false
          returnValue := fallback dummy
          nextState := s0 }
      else
        let p := evalRuntimeArg s0
        { cycleCost := 0
          argEvalCount := 1
          isFoldedConst := false
          returnValue := firstReachedReturn p.1 (fallback p.1) paths
          nextState := p.2 }

theorem nsx_8_8_004 {α β σ : Type}
    (active : Bool)
    (constArg? : Option α)
    (evalRuntimeArg : σ → α × σ)
    (s0 : σ)
    (paths : List ((α → Bool) × (α → β)))
    (fallback : α → β) :
    let out := evalConstFuncCall active constArg? evalRuntimeArg s0 paths fallback
    out.cycleCost = 0 ∧
    out.argEvalCount ≤ 1 ∧
    (∀ cArg, constArg? = some cArg →
      out.isFoldedConst = true ∧
      out.returnValue = firstReachedReturn cArg (fallback cArg) paths) ∧
    (constArg? = none → active = true →
      out.argEvalCount = 1 ∧
      out.nextState = (evalRuntimeArg s0).2 ∧
      out.returnValue =
        firstReachedReturn (evalRuntimeArg s0).1 (fallback (evalRuntimeArg s0).1) paths) := by
  cases constArg? with
  | some cArg =>
      simp [evalConstFuncCall]
  | none =>
      cases active <;> simp [evalConstFuncCall]

end NSX.SpecItems
