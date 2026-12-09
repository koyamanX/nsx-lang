-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-6.1-010 `[SHALL]` 同期リセットでは、初期値を持つレジスタはリセットが有効な間、クロックの立ち上がりで宣言時の初期値を取らなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_6_1_010 (m : CoreIR.Module) (st : SimState4) (r : RegDecl)
    (hSync : m.config.resetMode = .sync)
    (hRst : isResetActive4 m.config ((lookupEnv4 st.inputs m.config.resetName 1).headD Bit4.BX) = true)
    (hReg : m.registers = [r]) (hInit : r.hasInit = true) :
    applyAsyncReset4 m st = st ∧
    (stepTick4 m st).1.regs = [(r.name, regInitVec r)] := by
  constructor
  · simp [applyAsyncReset4, hSync]
  · cases h : lookupEnv4 st.inputs m.config.resetName 1 <;>
      simp_all [stepTick4, applyAsyncReset4, buildWireEnv4, List.headD]

end NSX.SpecItems
