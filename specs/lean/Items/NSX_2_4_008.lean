-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.4-008 `[SHALL]` 連結 `{a,b}` では、a を上位、b を下位に配置しなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_4_008 (hi lo : NSX.Vec4) (k : Nat) :
    (NSX.Vec4.concat hi lo).getD k NSX.Bit4.BX =
      if k < lo.length then lo.getD k NSX.Bit4.BX else hi.getD (k - lo.length) NSX.Bit4.BX :=
  NSX.CIRCTIR.vec4_concat_bits hi lo k

end NSX.SpecItems
