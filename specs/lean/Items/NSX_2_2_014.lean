-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.2-014 `[SHALL]` 幅 A の入力を幅 W（W > A）のレジスタ・配線・出力端子に直接転送するときは、下位 A ビットに入力値を置き、上位 W−A ビットを0で埋めなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_2_014 {a w : Nat} (_h : a < w) (x : BitVec a) (i : Nat) (hi : i < w) :
    (BitVec.zeroExtend w x).getLsbD i =
      if i < a then x.getLsbD i else false :=
  NSX.CIRCTIR.bitvec_resizeUnsigned_getLsbD x i hi

end NSX.SpecItems
