-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.4-016 `[SHALL]` `W#(a)` または `W#a` で幅を広げるときは元の最上位ビットを上位に複製しなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_4_016 {a w : Nat} (ha : 0 < a) (x : BitVec a) (i : Nat) (hi : i < w) :
    (BitVec.signExtend w x).getLsbD i = if i < a then x.getLsbD i else x.msb :=
  NSX.CIRCTIR.bitvec_resizeSigned_getLsbD ha x i hi

end NSX.SpecItems
