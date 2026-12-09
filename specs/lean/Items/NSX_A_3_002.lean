-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-A.3-002 `[SHALL]` 上の回路の `word` はクロックの立ち上がり直後に `0x8C` でなければならない。
-- END NSX SPEC

import Items.NSX_A_3_001

namespace NSX.SpecItems

/-- 付録A.3 `Acc` 回路の立ち上がり後の次状態レジスタ値: `if en = 1 then a + b else r`。 -/
def accNextR (a b r : BitVec 4) (en : BitVec 1) : BitVec 4 :=
  if en == 1#1 then a + b else r

theorem nsx_A_3_002 :
    accWord (accNextR (3#4) (5#4) (0#4) (1#1)) (3#4) = 0x8C#8 := by
  decide

theorem nsx_A_3_002_vec4 :
    let rNext := NSX.Vec4.add (NSX.Vec4.ofNat 4 3) (NSX.Vec4.ofNat 4 5) 4
    NSX.Vec4.concat rNext (NSX.Vec4.slice (NSX.Vec4.ofNat 4 3) 0 3) =
      NSX.Vec4.ofNat 8 0x8C := by
  decide

end NSX.SpecItems
