// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_MLIRGEN_H
#define NSX_FRONTEND_MLIRGEN_H

#include "nsx/Frontend/CoreIR.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"

#include <string>
#include <vector>

namespace mlir {
class MLIRContext;
} // namespace mlir

namespace nsx::fe {

mlir::OwningOpRef<mlir::ModuleOp>
generateNSXMLIR(mlir::MLIRContext &ctx, const CoreProgram &prog,
                std::vector<std::string> *codegenReqs = nullptr);

} // namespace nsx::fe

#endif // NSX_FRONTEND_MLIRGEN_H
