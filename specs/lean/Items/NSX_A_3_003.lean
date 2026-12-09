-- SPDX-License-Identifier: Apache-2.0
-- BEGIN NSX SPEC
-- NSX-A.3-003 `[SHALL]` `r := x;` を `r = x;` に替えた回路のコンパイルはエラーにならなければならない。
-- END NSX SPEC

namespace NSX.SpecItems

inductive LhsKind where | input | output | wire | reg deriving DecidableEq, Repr
inductive AssignOp where | combEq | syncEq deriving DecidableEq, Repr

def checkAssignTarget (lhs : LhsKind) (op : AssignOp) : Bool :=
  match lhs, op with
  | .output, .combEq => true
  | .wire, .combEq => true
  | .reg, .syncEq => true
  | _, _ => false

theorem nsx_A_3_003 : checkAssignTarget .reg .combEq = false := by
  rfl

end NSX.SpecItems
