// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DIALECT_NSX_NSXOPS_H
#define NSX_DIALECT_NSX_NSXOPS_H

#include "mlir/Bytecode/BytecodeOpInterface.h" // IWYU pragma: keep
#include "mlir/IR/BuiltinAttributes.h"         // IWYU pragma: keep
#include "mlir/IR/BuiltinOps.h"                // IWYU pragma: keep
#include "mlir/IR/BuiltinTypes.h"              // IWYU pragma: keep
#include "mlir/IR/OpDefinition.h"              // IWYU pragma: keep
#include "mlir/IR/OpImplementation.h"          // IWYU pragma: keep
#include "mlir/Interfaces/InferTypeOpInterface.h" // IWYU pragma: keep
#include "mlir/Interfaces/SideEffectInterfaces.h" // IWYU pragma: keep
#include "nsx/Dialect/NSX/NSXDialect.h"           // IWYU pragma: keep

#define GET_OP_CLASSES
#include "nsx/Dialect/NSX/NSX.h.inc" // IWYU pragma: export

#endif // NSX_DIALECT_NSX_NSXOPS_H
