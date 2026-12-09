-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-3.3-030 `[SHALL]` 第6.5節に示すように、本体が1つの実行ステップからなる `while` は、条件が真の各サイクルに本体を起動し、最初に条件が偽となった次のサイクルに後続動作を有効にしなければならない。
-- END NSX SPEC

import NSX.ControlAutomata

namespace NSX.SpecItems

open NSX.ControlAutomata

theorem nsx_3_3_030 (cond : Bool) :
    (cond = true → evalWhileSingleStep true cond = { runBodyNext := true, exitAfterLoopNext := false }) ∧
    (cond = false → evalWhileSingleStep true cond = { runBodyNext := false, exitAfterLoopNext := true }) :=
  while_single_step_semantics cond

end NSX.SpecItems
