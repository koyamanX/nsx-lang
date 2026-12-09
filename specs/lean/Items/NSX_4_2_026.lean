-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-4.2-026 `[SHALL]` サイクルの末尾で `Q.finish();` と `Q(x);` の両方の要求が有効なら、その時点で先の起動を終了しなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_4_2_026 (cur : ProcRuntime) :
    stepProcNext false true true cur = { active := true, step0 := true, stepsRestActive := false } :=
  proc_finish_and_start_same_cycle cur

end NSX.SpecItems
