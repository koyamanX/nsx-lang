-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.4-007 `[SHALL]` `a[i:j]` の結果は元の i 番を最上位とし、j 番を最下位とする順に1ビットずつ並べなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_4_007 (v : NSX.Vec4) (msb lsb k : Nat)
    (hk : k < (if msb ≥ lsb then msb - lsb + 1 else lsb - msb + 1)) :
    (NSX.Vec4.slice v msb lsb)[k]? =
      some (v.getD (if msb ≥ lsb then lsb + k else lsb - k) NSX.Bit4.BX) :=
  NSX.CIRCTIR.vec4_slice_spec v msb lsb k hk

end NSX.SpecItems
