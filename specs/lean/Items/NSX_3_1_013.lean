-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-013 `[SHALL]` メモリ `m[addr]` の読み出しは非同期でなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_3_1_013 (env : Env4) (nm : String) (w idx : Nat) (addr word : Vec4)
    (hAddr : addr.toNat? = some idx) :
    lookupMem4 (setEnv4 env s!"__mem_{nm}[{idx}]" word) nm w addr =
      Vec4.resizeUnsigned word w := by
  simp [lookupMem4, setEnv4, hAddr]

end NSX.SpecItems
