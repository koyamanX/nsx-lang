-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-009 `[SHALL]` `r := e;` では、サイクル N の入力、組合せ信号、更新前の記憶値から `e` を求めなければならない。
-- END NSX SPEC

import common.RegisterUpdate

namespace NSX.RegisterUpdate

variable {c : Circuit}

theorem nsx_3_1_009 (s : Snapshot c) (writes : Writes c) (r : c.Reg)
    (rhs : Snapshot c → c.Value r) (h : writes r = some rhs) :
    sample s writes r = some (rhs s) := by
  rw [sample, h]
  rfl

end NSX.RegisterUpdate
