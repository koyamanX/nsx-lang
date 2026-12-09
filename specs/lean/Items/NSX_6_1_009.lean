-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-6.1-009 `[SHALL]` 非同期リセットでは、初期値を持つレジスタはリセットが有効になった時点で宣言時の初期値を取らなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_6_1_009 (m : CoreIR.Module) (st : SimState4) (r : RegDecl)
    (hAsync : m.config.resetMode = .async)
    (hRst : isResetActive4 m.config ((lookupEnv4 st.inputs m.config.resetName 1).headD Bit4.BX) = true)
    (hReg : m.registers = [r]) (hInit : r.hasInit = true) :
    (applyAsyncReset4 m st).regs = [(r.name, regInitVec r)] := by
  simp [applyAsyncReset4, List.headD] at *
  simp [hAsync, hRst, hReg, hInit]

end NSX.SpecItems
