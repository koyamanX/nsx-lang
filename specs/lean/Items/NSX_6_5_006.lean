-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-6.5-006 `[SHALL]` E1〜E5 の各立ち上がり直後の `count` は順に `1,2,2,2,2` でなければならない。
-- END NSX SPEC

import NSX.NormativeScenarios

namespace NSX.SpecItems

open NSX.NormativeScenarios

theorem nsx_6_5_006 :
    runWorkedE1ToE5 = ([false, false, false, true, false], [1, 2, 2, 2, 2]) :=
  worked_while_accumulator_trace

end NSX.SpecItems
