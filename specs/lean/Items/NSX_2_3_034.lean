-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.3-034 `[SHALL]` 1ビットの入力 `a=Z` のビット反転 `~a` の値は、Verilog HDLシミュレーションで `X` でなければならない。
-- END NSX SPEC

import NSX.FourState

namespace NSX.SpecItems

open NSX

theorem nsx_2_3_034 :
    Bit4.not Bit4.BZ = Bit4.BX ∧ Vec4.bitNot [Bit4.BZ] = [Bit4.BX] := by
  exact ⟨rfl, rfl⟩

theorem nsx_2_3_034_elem (v : Vec4) (k : Nat) :
    (Vec4.bitNot v)[k]? = (v[k]?).map Bit4.not := by
  simp [Vec4.bitNot]

end NSX.SpecItems
