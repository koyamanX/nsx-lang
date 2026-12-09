-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-4.2-014 `[SHALL]` P の本体で `Q(x);` が有効になった場合、N の末尾で P を終了しなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_4_2_014 :
    callerProcHandoffFinish true false = true ∧
    callerProcHandoffFinish true true = false :=
  proc_handoff_stops_caller

end NSX.SpecItems
