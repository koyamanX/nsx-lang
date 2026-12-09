-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.3-005 `[SHALL]` 加減算は評価幅を超えた上位の桁を捨てなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_3_005 {w : Nat} (a b : BitVec w) :
    (a + b).toNat = (a.toNat + b.toNat) % 2^w ∧
    (a - b).toNat = (2^w - b.toNat + a.toNat) % 2^w :=
  NSX.CIRCTIR.circt_add_sub_mod a b

end NSX.SpecItems
