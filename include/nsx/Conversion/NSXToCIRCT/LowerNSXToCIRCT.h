// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_CONVERSION_NSXTOCIRCT_LOWERNSXTOCIRCT_H
#define NSX_CONVERSION_NSXTOCIRCT_LOWERNSXTOCIRCT_H

#include <memory>

namespace mlir {
class Pass;
class PassRegistry;
} // namespace mlir

namespace nsx {

std::unique_ptr<mlir::Pass> createLowerNSXToCIRCTPass();
void registerLowerNSXToCIRCTPass();

} // namespace nsx

#endif // NSX_CONVERSION_NSXTOCIRCT_LOWERNSXTOCIRCT_H
