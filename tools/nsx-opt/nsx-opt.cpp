// SPDX-License-Identifier: Apache-2.0
#include "nsx/Conversion/NSXToCIRCT/LowerNSXToCIRCT.h"
#include "nsx/Dialect/NSX/NSXDialect.h"

#include "circt/Dialect/Comb/CombDialect.h"
#include "circt/Dialect/HW/HWDialect.h"
#include "circt/Dialect/Seq/SeqDialect.h"
#include "circt/Dialect/SV/SVDialect.h"

#include "mlir/IR/DialectRegistry.h"
#include "mlir/Tools/mlir-opt/MlirOptMain.h"

int main(int argc, char **argv) {
  mlir::DialectRegistry registry;
  registry.insert<nsx::NSXDialect, circt::hw::HWDialect,
                  circt::comb::CombDialect, circt::seq::SeqDialect,
                  circt::sv::SVDialect>();
  nsx::registerLowerNSXToCIRCTPass();

  return mlir::asMainReturnCode(
      mlir::MlirOptMain(argc, argv, "NSX MLIR optimizer driver\n", registry));
}
