-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-005 `[SHALL]` `dst = e;` は、組合せ回路を通じて `e` の値を同じサイクルの読み手に伝えなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_3_1_005 (m : CoreIR.Module) (st : SimState4)
    (outDecl : OutputDecl) (hMem : m.outputs = [outDecl])
    (rhs : Expr) (hDrive : outDecl.drives = [{ guard := .const 1 "1" "0" false, value := rhs }]) :
    sampleOutputs4 m st = [(outDecl.name, evalExpr4 (buildWireEnv4 m st) rhs)] := by
  simp [sampleOutputs4, hMem, hDrive, evalGuarded4]

end NSX.SpecItems
