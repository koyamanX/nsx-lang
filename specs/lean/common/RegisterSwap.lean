-- SPDX-License-Identifier: Apache-2.0
import Items.NSX_3_1_010
import Items.NSX_3_1_011

namespace NSX.RegisterUpdate
namespace Swap

inductive Reg | a | b

def circuit (Word : Type) : Circuit where
  Reg := Reg
  Value := fun _ => Word
  Inputs := Unit
  Wires := Unit
  Memory := Unit

/-- 同じサイクルに `a := b;` と `b := a;` を実行する。 -/
def writes (Word : Type) : Writes (circuit Word)
  | .a => some (fun s => s.registers .b)
  | .b => some (fun s => s.registers .a)

variable {Word : Type}

def step (s : Snapshot (circuit Word)) : Snapshot (circuit Word) :=
  { s with registers := nextRegisters s (writes Word) }

theorem swap_once (s : Snapshot (circuit Word)) :
    (step s).registers .a = s.registers .b ∧ (step s).registers .b = s.registers .a :=
  ⟨rfl, rfl⟩

theorem swap_twice (s : Snapshot (circuit Word)) (r : Reg) :
    (step (step s)).registers r = s.registers r := by
  cases r <;> rfl

end Swap
end NSX.RegisterUpdate
