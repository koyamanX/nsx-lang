-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-010 `[SHALL]` `r := e;` では、レジスタは N の末尾で `e` を取り込み、N+1 からの読み出しに新しい値を返さなければならない。
-- END NSX SPEC

import Items.NSX_3_1_009

namespace NSX.RegisterUpdate

variable {c : Circuit}

theorem nsx_3_1_010 (s : Snapshot c) (writes : Writes c) (r : c.Reg)
    (rhs : Snapshot c → c.Value r) (h : writes r = some rhs) :
    nextRegisters s writes r = rhs s := by
  rw [nextRegisters, nsx_3_1_009 s writes r rhs h]
  rfl

end NSX.RegisterUpdate
