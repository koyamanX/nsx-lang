-- SPDX-License-Identifier: Apache-2.0
/-!
# レジスタの更新（NSX-3.1-009〜011）

リセットが無効で、各レジスタへの有効な書き込みが高々一つのサイクルを扱う。
右辺は、幅の規則を適用した後の値を返す関数で表す。
`specs/lean` で `lake build` を実行すると3項目と値の交換の証明を検証できる。
-/
namespace NSX.RegisterUpdate

structure Circuit where
  Reg : Type
  Value : Reg → Type
  Inputs : Type
  Wires : Type
  Memory : Type

/-- サイクル N の入力、安定した組合せ信号、更新前のメモリとレジスタの値。 -/
structure Snapshot (c : Circuit) where
  inputs : c.Inputs
  wires : c.Wires
  memory : c.Memory
  registers : (r : c.Reg) → c.Value r

/-- 各レジスタについて、そのサイクルに実行する書き込みの右辺を指定する。 -/
abbrev Writes (c : Circuit) := (r : c.Reg) → Option (Snapshot c → c.Value r)

variable {c : Circuit}

def sample (s : Snapshot c) (writes : Writes c) (r : c.Reg) : Option (c.Value r) :=
  (writes r).map (fun rhs => rhs s)

/-- N の末尾で更新し、N+1 で読み出せるレジスタの値を返す。 -/
def nextRegisters (s : Snapshot c) (writes : Writes c) (r : c.Reg) : c.Value r :=
  (sample s writes r).getD (s.registers r)

end NSX.RegisterUpdate
