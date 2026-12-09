-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.3-005 `[SHALL]` 通常の動作を一つ終えると次のサイクルに次の実行ステップへ進まなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_3_3_005 :
    seqNormalStepNext true false = (true, false) :=
  seqNormalStepNext_advances

end NSX.SpecItems
