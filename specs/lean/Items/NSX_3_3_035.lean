-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.3-035 `[SHALL]` `for` の最後の実行ステップに脱出のための `goto` がなければ更新欄をそのサイクルの末尾で実行し、最後の実行ステップの条件付き `goto` が不成立なら次のサイクルの末尾で実行しなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_3_3_035 :
    scheduleForUpdate false false = .endOfLastStep ∧
    scheduleForUpdate true false = .dedicatedUpdateNextCycle ∧
    scheduleForUpdate true true = .skippedByGoto :=
  for_update_placement_semantics

end NSX.SpecItems
