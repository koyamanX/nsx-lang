-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-014 `[SHALL]` メモリの同一番地を同じサイクルに読み書きする場合、読み出した値はクロックの立ち上がり直前まで更新前の語の値でなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_3_1_014 (env : Env4) (words : List Vec4) (nm : String)
    (depth width idx : Nat) (addr preWord newData : Vec4)
    (hAddr : addr.toNat? = some idx) (hLt : idx < depth) :
    lookupMem4 (setEnv4 env s!"__mem_{nm}[{idx}]" preWord) nm width addr =
      Vec4.resizeUnsigned preWord width ∧
    (stepMemWordAtEdge4 words depth width [Bit4.B1] addr newData)[idx]? =
      some (Vec4.resizeUnsigned newData width) := by
  have hTruth : Vec4.truth [Bit4.B1] = Bit4.B1 := rfl
  simp [lookupMem4, setEnv4, stepMemWordAtEdge4, hTruth, hAddr, hLt]

end NSX.SpecItems
