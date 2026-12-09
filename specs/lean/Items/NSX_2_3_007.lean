-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.3-007 `[SHALL]` `~a` は評価幅にそろえた入力の各ビットを反転しなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_3_007 {w : Nat} (a : BitVec w) :
    ~~~a = a ^^^ BitVec.allOnes w :=
  NSX.CIRCTIR.circt_not_eq_xor_allOnes a

end NSX.SpecItems
