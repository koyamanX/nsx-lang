-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-4.3-007 `[SHALL]` サイクル N に `goto T;` が有効になった場合、サイクル N+1 の現在の状態は `T` でなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_4_3_007 (t : Nat) :
    resolveFsmTransitions [t] = .gotoState t :=
  fsm_single_goto_next_state t

end NSX.SpecItems
