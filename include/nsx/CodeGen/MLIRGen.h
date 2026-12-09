// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_CODEGEN_MLIRGEN_H
#define NSX_CODEGEN_MLIRGEN_H

#include "nsx/Frontend/CoreIR.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"

#include <string>
#include <vector>

namespace mlir {
class MLIRContext;
} // namespace mlir

namespace nsx::codegen {

mlir::OwningOpRef<mlir::ModuleOp>
generateNSXMLIR(mlir::MLIRContext &ctx, const nsx::fe::CoreProgram &prog,
                std::vector<std::string> *codegenReqs = nullptr);

} // namespace nsx::codegen

#endif // NSX_CODEGEN_MLIRGEN_H
