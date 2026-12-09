-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-019 `[SHALL]` Verilog HDL の双方向端子で同じ強さの0と1が同時に駆動されると、競合したビットの読み出し値は X でなければならない。
-- END NSX SPEC

import NSX.FourState

namespace NSX.SpecItems

open NSX

theorem nsx_3_1_019 (a b : Vec4) (w k : Nat) (hk : k < w)
    (ha : a[k]? = some Bit4.B0) (hb : b[k]? = some Bit4.B1) :
    Bit4.resolve Bit4.B0 Bit4.B1 = Bit4.BX ∧
    Bit4.resolve Bit4.B1 Bit4.B0 = Bit4.BX ∧
    (Vec4.resolve a b w)[k]? = some Bit4.BX := by
  refine ⟨rfl, rfl, ?_⟩
  simp [Vec4.resolve, hk, List.getD, ha, hb]
  rfl

end NSX.SpecItems
