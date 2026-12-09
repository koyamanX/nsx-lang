-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-6.2-012 `[SHALL]` 時間を比較する試験では、シミュレーションの経過時刻と `_time` の値を個別に記録しなければならない。
-- END NSX SPEC

import NSX.ElabSim

namespace NSX.SpecItems

open NSX.ElabSim

theorem nsx_6_2_012 :
    computeEventTimeNs 5 10 3 = 25 ∧
    computeEventTimeNs 5 10 7 = 65 ∧
    nextSimTime 2 = 3 := by
  exact ⟨rfl, rfl, rfl⟩

end NSX.SpecItems
