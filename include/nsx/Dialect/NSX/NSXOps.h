// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DIALECT_NSX_NSXOPS_H
#define NSX_DIALECT_NSX_NSXOPS_H

#include "mlir/Bytecode/BytecodeOpInterface.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/OpDefinition.h"
#include "mlir/IR/OpImplementation.h"
#include "mlir/Interfaces/InferTypeOpInterface.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "nsx/Dialect/NSX/NSXDialect.h"

#define GET_OP_CLASSES
#include "nsx/Dialect/NSX/NSX.h.inc"

#endif // NSX_DIALECT_NSX_NSXOPS_H
