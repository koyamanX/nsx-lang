-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.4-017 `[SHALL]` `W#(a)` または `W#a` で幅を狭めるときは下位 W ビットを取り出さなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_4_017 {a w : Nat} (ha : 0 < a) (hw : w ≤ a) (x : BitVec a) (i : Nat) (hi : i < w) :
    (BitVec.signExtend w x).getLsbD i = x.getLsbD i := by
  rw [NSX.CIRCTIR.bitvec_resizeSigned_getLsbD ha x i hi]
  simp [Nat.lt_of_lt_of_le hi hw]

end NSX.SpecItems
