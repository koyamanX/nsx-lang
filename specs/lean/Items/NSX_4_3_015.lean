-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-4.3-015 `[SHALL]` 独立した入力条件による異なる遷移要求がサイクルの末尾でともに有効なら、シミュレータは競合を警告し、クロックの立ち上がり直後の状態値を不定として扱わなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_4_3_015 (t1 t2 : Nat) (hne : t1 ≠ t2) :
    resolveFsmTransitions [t1, t2] = .conflictHazard :=
  fsm_distinct_transitions_hazard t1 t2 hne

end NSX.SpecItems
