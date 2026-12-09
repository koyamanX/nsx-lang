-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.5-002 `[SHALL]` 前置形 `++r` と `--r` の式値は更新後の値としなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_2_5_002 (active : Bool) (rPre : Vec4) (w : Nat) :
    (evalIncDec4 .preInc active rPre w).1 =
      Vec4.add (Vec4.resizeUnsigned rPre w) (Vec4.ofNat w 1) w ∧
    (evalIncDec4 .preDec active rPre w).1 =
      Vec4.sub (Vec4.resizeUnsigned rPre w) (Vec4.ofNat w 1) w := by
  exact ⟨rfl, rfl⟩

end NSX.SpecItems
