-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-6.1-015 `[SHALL]` 実行中の手続きは、非同期リセットではリセットの有効化時に、同期リセットではリセット中のクロックの立ち上がりで停止しなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_6_1_015 (startReq finishReq : Bool) (cur : ProcRuntime) :
    stepProcNext true startReq finishReq cur =
      { active := false, step0 := false, stepsRestActive := false } :=
  proc_reset_clears startReq finishReq cur

end NSX.SpecItems
