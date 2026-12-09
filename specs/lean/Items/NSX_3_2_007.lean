-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.2-007 `[SHALL]` `any` は、成立した各条件に対応する動作を同時に実行しなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_3_2_007 (conds : List Vec4) :
    (evalAnyGuards conds).1 = conds.map (fun c => selectCondBit4 c == Bit4.B1) ∧
    (evalAnyGuards conds).2 = conds.all (fun c => selectCondBit4 c == Bit4.B0) := by
  exact ⟨rfl, rfl⟩

end NSX.SpecItems
