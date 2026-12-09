-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.1-012 `[SHALL]` `m[addr] := e;` は N の `addr` が指すメモリの1語を N の末尾で更新しなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

theorem nsx_3_1_012 (words : List Vec4) (depth width : Nat) (addr data : Vec4) (idx : Nat)
    (hAddr : addr.toNat? = some idx) (hLt : idx < depth) :
    (stepMemWordAtEdge4 words depth width [Bit4.B1] addr data)[idx]? =
      some (Vec4.resizeUnsigned data width) ∧
    ∀ k, k < depth → k ≠ idx →
      (stepMemWordAtEdge4 words depth width [Bit4.B1] addr data)[k]? =
        some (words.getD k (Vec4.allX width)) := by
  have hTruth : Vec4.truth [Bit4.B1] = Bit4.B1 := rfl
  constructor
  · simp [stepMemWordAtEdge4, hTruth, hAddr, hLt]
  · intro k hk hne
    simp [stepMemWordAtEdge4, hTruth, hAddr, hLt, hk, hne]

end NSX.SpecItems
