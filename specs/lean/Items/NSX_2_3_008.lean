-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-2.3-008 `[SHALL]` ビット幅の異なる信号に二項演算子 `&`・`^`・`|` を使うときは、ゼロ拡張でビットの位をそろえ、対応するビットにそれぞれ AND・XOR・OR を施さなければならない。
-- END NSX SPEC

import NSX.CIRCTIR

namespace NSX.SpecItems

theorem nsx_2_3_008 {w1 w2 : Nat} (a : BitVec w1) (b : BitVec w2)
    (i : Nat) (hi : i < Nat.max w1 w2) :
    let w := Nat.max w1 w2
    ((BitVec.setWidth w a &&& BitVec.setWidth w b).getLsbD i =
       ((if i < w1 then a.getLsbD i else false) && (if i < w2 then b.getLsbD i else false))) ∧
    ((BitVec.setWidth w a ||| BitVec.setWidth w b).getLsbD i =
       ((if i < w1 then a.getLsbD i else false) || (if i < w2 then b.getLsbD i else false))) ∧
    ((BitVec.setWidth w a ^^^ BitVec.setWidth w b).getLsbD i =
       ((if i < w1 then a.getLsbD i else false) != (if i < w2 then b.getLsbD i else false))) :=
  NSX.CIRCTIR.circt_bitwise_zeroExt_sound a b i hi

end NSX.SpecItems
