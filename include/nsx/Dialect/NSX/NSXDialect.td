// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DIALECT_NSX_NSXDIALECT_TD
#define NSX_DIALECT_NSX_NSXDIALECT_TD

include "mlir/IR/OpBase.td"

def NSX_Dialect : Dialect {
  let name = "nsx";
  let summary = "NSX hardware description dialect prior to CIRCT lowering.";
  let cppNamespace = "::nsx";
}

#endif // NSX_DIALECT_NSX_NSXDIALECT_TD
