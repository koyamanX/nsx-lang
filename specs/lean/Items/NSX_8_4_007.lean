-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-8.4-007 `[SHALL]` `seq` の直下に置いた `match` 文には全体で1つの実行ステップを割り当て、後続の動作を次の実行ステップで有効にしなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_8_4_007 :
    seqStepCost .matchStmt = 1 ∧
    seqNormalStepNext (seqStepCost .matchStmt == 1) false = (true, false) ∧
    seqNormalStepNext (seqStepCost .matchStmt == 1) true = (false, true) := by
  refine ⟨rfl, rfl, rfl⟩

end NSX.SpecItems
