-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.2-017 `[SHALL]` 広い通常信号を狭い信号へ直接転送するときは転送先の幅に収まる下位ビットを残さなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_2_017 {a w : Nat} (h : w ≤ a) (x : BitVec a) (i : Nat) (hi : i < w) :
    (BitVec.setWidth w x).getLsbD i = x.getLsbD i := by
  rw [NSX.CIRCTIR.bitvec_resizeUnsigned_getLsbD x i hi]
  simp [Nat.lt_of_lt_of_le hi h]

end NSX.SpecItems
