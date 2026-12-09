-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.3-004 `[SHALL]` ビット幅の異なる信号を加減算するときは、両項を演算の評価幅に合わせなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_3_004 {w1 w2 : Nat} (w : Nat) (a : BitVec w1) (b : BitVec w2) :
    ((BitVec.setWidth w a + BitVec.setWidth w b).toNat =
       ((BitVec.setWidth w a).toNat + (BitVec.setWidth w b).toNat) % 2^w) ∧
    ((BitVec.setWidth w a - BitVec.setWidth w b).toNat =
       (2^w - (BitVec.setWidth w b).toNat + (BitVec.setWidth w a).toNat) % 2^w) :=
  NSX.CIRCTIR.circt_add_sub_mod (BitVec.setWidth w a) (BitVec.setWidth w b)

end NSX.SpecItems
