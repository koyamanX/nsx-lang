-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.5-003 `[SHALL]` 後置形 `r++` と `r--` の式値は更新前の値としなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_2_5_003 (active : Bool) (rPre : Vec4) (w : Nat) :
    (evalIncDec4 .postInc active rPre w).1 = Vec4.resizeUnsigned rPre w ∧
    (evalIncDec4 .postDec active rPre w).1 = Vec4.resizeUnsigned rPre w ∧
    (evalIncDec4 .postInc true rPre w).2 =
      some (Vec4.add (Vec4.resizeUnsigned rPre w) (Vec4.ofNat w 1) w) := by
  exact ⟨rfl, rfl, rfl⟩

end NSX.SpecItems
