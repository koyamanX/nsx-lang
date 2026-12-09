-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-A.3-001 `[SHALL]` 上の回路の `word` はクロックの立ち上がり直前に `0x0C` でなければならない。
-- END NSX SPEC

import NSX.CoreIR
import Std.Tactic.BVDecide

namespace NSX.SpecItems

/-- 付録A.3 `Acc` 回路の立ち上がり直前 `word` 値: `{r, a[0:3]}`。 -/
def accWord (r a : BitVec 4) : BitVec 8 :=
  r ++ ((BitVec.extractLsb' 0 1 a) ++ (BitVec.extractLsb' 1 1 a) ++
        (BitVec.extractLsb' 2 1 a) ++ (BitVec.extractLsb' 3 1 a))

theorem nsx_A_3_001 : accWord (0#4) (3#4) = 0x0C#8 := by
  decide

theorem nsx_A_3_001_vec4 :
    NSX.Vec4.concat (NSX.Vec4.allZero 4) (NSX.Vec4.slice (NSX.Vec4.ofNat 4 3) 0 3) =
      NSX.Vec4.ofNat 8 0x0C := by
  decide

end NSX.SpecItems
