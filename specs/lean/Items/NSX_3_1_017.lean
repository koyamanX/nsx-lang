-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-017 `[SHALL NOT]` ハイインピーダンスの信号を能動的な駆動元に数えてはならない。
-- END NSX SPEC

import NSX.FourState

namespace NSX.SpecItems

open NSX

theorem nsx_3_1_017 (v : Vec4) (w : Nat) (hv : v.length = w) :
    Vec4.resolve v (Vec4.allZ w) w = v ∧
    Vec4.resolve (Vec4.allZ w) v w = v := by
  have helper (a : Vec4) (ha : a.length = w) :
      Vec4.resolve a (Vec4.allZ w) w = a ∧
      Vec4.resolve (Vec4.allZ w) a w = a := by
    have hzLen : (Vec4.allZ w).length = w := Vec4.length_allZ w
    constructor <;> apply List.ext_getElem
    · simp [Vec4.length_resolve, ha]
    · intro k hk1 hk2
      have hkW : k < w := by simpa [ha] using hk2
      have hzK : (Vec4.allZ w)[k]?.getD Bit4.BZ = Bit4.BZ := by
        simp [Vec4.allZ, hkW]
      have haK : a[k]?.getD Bit4.BZ = a[k] := by
        simp [List.getElem?_eq_getElem hk2]
      unfold Vec4.resolve
      simp [List.getD, hzK, haK]
    · simp [Vec4.length_resolve, ha]
    · intro k hk1 hk2
      have hkW : k < w := by simpa [ha] using hk2
      have hzK : (Vec4.allZ w)[k]?.getD Bit4.BZ = Bit4.BZ := by
        simp [Vec4.allZ, hkW]
      have haK : a[k]?.getD Bit4.BZ = a[k] := by
        simp [List.getElem?_eq_getElem hk2]
      unfold Vec4.resolve
      simp [List.getD, hzK, haK]
  exact helper v hv

end NSX.SpecItems
