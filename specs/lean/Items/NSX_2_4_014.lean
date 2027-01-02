-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.4-014 `[SHALL]` `W'(a)` または `W'a` で幅を広げるときは上位を0で埋めなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_4_014 {a w : Nat} (x : BitVec a) (i : Nat) (ha : a ≤ w) (hi : i < w) :
    (BitVec.setWidth w x).getLsbD i = if i < a then x.getLsbD i else false := by
  have _ := ha
  exact NSX.CIRCTIR.bitvec_resizeUnsigned_getLsbD x i hi

end NSX.SpecItems
