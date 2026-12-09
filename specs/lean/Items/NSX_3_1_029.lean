-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-029 `[SHALL]` 符号なし信号をメモリ語に転送するとき、信号のビット幅が語幅より広ければ上位ビットを切り捨て、狭ければ上位を `0` で埋めなければならない。
-- END NSX SPEC

import NSX.FourState

namespace NSX.SpecItems

open NSX

theorem nsx_3_1_029 (v : Vec4) (w : Nat) :
    (Vec4.resizeUnsigned v w).length = w ∧
    (w ≤ v.length → Vec4.resizeUnsigned v w = v.take w) ∧
    (v.length < w → Vec4.resizeUnsigned v w = v ++ Vec4.allZero (w - v.length)) := by
  refine ⟨Vec4.length_resizeUnsigned v w, ?_, ?_⟩
  · intro h
    simp [Vec4.resizeUnsigned, h]
  · intro h
    have hnot : ¬ (w ≤ v.length) := Nat.not_le_of_gt h
    simp [Vec4.resizeUnsigned, hnot]

end NSX.SpecItems
