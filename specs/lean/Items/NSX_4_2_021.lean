-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-4.2-021 `[SHALL]` 呼ばれた手続き Q が `finish()` を実行するか、別の手続きに移行するサイクルに、呼び出し側は次の実行ステップを実行しなければならない。[第6.4節の試験](#nsx-6.4-085)のように外部から `Q.finish();` で終了させる場合も、その要求と同じサイクルに次の実行ステップを実行しなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_4_2_021 :
    seqCallerResumesSameCycle true true = true :=
  proc_wait_resumes_same_cycle

end NSX.SpecItems
