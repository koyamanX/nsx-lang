-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-A.3-004 `[SHALL]` この変更後の回路でコンパイラが報告するエラーの位置は、レジスタ `r` に対して組合せ転送演算子 `=` を指定した位置でなければならない。
-- END NSX SPEC

import Items.NSX_A_3_003

namespace NSX.SpecItems

structure OpDiag where
  code : String
  line : Nat
  column : Nat
  deriving DecidableEq, Repr

def checkAssignWithLoc (lhs : LhsKind) (op : AssignOp) (opLine opCol : Nat) :
    Option OpDiag :=
  if checkAssignTarget lhs op then none
  else some { code := "E4012", line := opLine, column := opCol }

theorem nsx_A_3_004 (opLine opCol : Nat) :
    checkAssignWithLoc .reg .combEq opLine opCol =
      some { code := "E4012", line := opLine, column := opCol } := by
  rfl

end NSX.SpecItems
