-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.2-006 `[SHALL]` `alt` は、成立する条件のうち、記述順で最初の条件に対応する動作を実行しなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_3_2_006 (c1 c2 : Vec4) :
    (selectCondBit4 c1 = Bit4.B1 → evalAltGuards [c1, c2] = ([true, false], false)) ∧
    (selectCondBit4 c1 = Bit4.B0 → selectCondBit4 c2 = Bit4.B1 →
      evalAltGuards [c1, c2] = ([false, true], false)) ∧
    (selectCondBit4 c1 = Bit4.B0 → selectCondBit4 c2 = Bit4.B0 →
      evalAltGuards [c1, c2] = ([false, false], true)) := by
  refine ⟨?_, ?_, ?_⟩
  · intro h1
    simp [evalAltGuards, evalAltGuards.go, h1]
  · intro h1 h2
    simp [evalAltGuards, evalAltGuards.go, h1, h2]
  · intro h1 h2
    simp [evalAltGuards, evalAltGuards.go, h1, h2]

end NSX.SpecItems
