-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.3-035 `[SHALL]` `f()` と `g()` がそれぞれ4ビットの戻り値3と9を返すとする。条件式 `if (a) f() else g()` で1ビットの条件 `a` が `Z` のとき、式の値は出力先の Verilog HDL の規定に従わなければならない。
-- END NSX SPEC

import NSX.FourState

namespace NSX.SpecItems

open NSX

theorem nsx_2_3_035_example :
    Vec4.mux [Bit4.BZ] (Vec4.ofNat 4 3) (Vec4.ofNat 4 9) 4 =
      [Bit4.B1, Bit4.BX, Bit4.B0, Bit4.BX] := by
  decide

theorem nsx_2_3_035_same_bit (cond tVal fVal : Vec4) (w k : Nat) (hk : k < w)
    (hB1 : Vec4.truth cond ≠ Bit4.B1) (hB0 : Vec4.truth cond ≠ Bit4.B0)
    (hEq : (Vec4.resizeUnsigned tVal w)[k]? = (Vec4.resizeUnsigned fVal w)[k]?) :
    (Vec4.mux cond tVal fVal w)[k]? = (Vec4.resizeUnsigned tVal w)[k]? := by
  unfold Vec4.mux
  have htLen : (Vec4.resizeUnsigned tVal w).length = w := Vec4.length_resizeUnsigned tVal w
  have hfLen : (Vec4.resizeUnsigned fVal w).length = w := Vec4.length_resizeUnsigned fVal w
  have hkT : k < (Vec4.resizeUnsigned tVal w).length := by omega
  have hkF : k < (Vec4.resizeUnsigned fVal w).length := by omega
  have hElemEq : (Vec4.resizeUnsigned tVal w)[k] = (Vec4.resizeUnsigned fVal w)[k] := by
    have h1 := List.getElem?_eq_getElem hkT
    have h2 := List.getElem?_eq_getElem hkF
    rw [h1, h2] at hEq
    exact Option.some.inj hEq
  cases hT : Vec4.truth cond with
  | B1 => exact absurd hT hB1
  | B0 => exact absurd hT hB0
  | BX =>
    simp [List.getElem?_zipWith, hkT, hkF, hElemEq]
  | BZ =>
    simp [List.getElem?_zipWith, hkT, hkF, hElemEq]

end NSX.SpecItems
