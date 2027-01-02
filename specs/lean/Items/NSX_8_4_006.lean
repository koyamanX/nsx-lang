-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-8.4-006 `[SHALL]` `match` の `_` を除く全アームのパターン集合が互いに素である場合、成立したアームの動作または式を並列選択（`any` と `else:` に等価）として有効にしなければならない。アーム間に重なりがある場合は、成立するアームのうち記述順で最初のアームの動作または式を優先選択（`alt` と `else:` に等価）として有効にしなければならない。
-- END NSX SPEC

import NSX.CoreIR

namespace NSX.SpecItems

open NSX NSX.CoreIR

def twoStateGuardVec (b : Bool) : Vec4 :=
  [if b then Bit4.B1 else Bit4.B0]

theorem nsx_8_4_006 (b1 b2 b3 : Bool) :
    ((!(b1 && b2) && !(b1 && b3) && !(b2 && b3)) = true →
      evalAnyGuards [twoStateGuardVec b1, twoStateGuardVec b2, twoStateGuardVec b3] =
        evalAltGuards [twoStateGuardVec b1, twoStateGuardVec b2, twoStateGuardVec b3]) ∧
    (b1 = true → b2 = true →
      evalAltGuards [twoStateGuardVec b1, twoStateGuardVec b2] = ([true, false], false)) := by
  constructor
  · cases b1 <;> cases b2 <;> cases b3 <;> decide
  · intro h1 h2
    subst h1; subst h2
    decide

end NSX.SpecItems
