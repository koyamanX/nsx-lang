-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-011 `[SHALL]` 書き込みのないサイクルでは、レジスタは値を保持しなければならない。
-- END NSX SPEC

import common.RegisterUpdate

namespace NSX.RegisterUpdate

variable {c : Circuit}

theorem nsx_3_1_011 (s : Snapshot c) (writes : Writes c) (r : c.Reg)
    (h : writes r = none) : nextRegisters s writes r = s.registers r := by
  rw [nextRegisters, sample, h]
  rfl

end NSX.RegisterUpdate
