// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_FRONTENDLOWERING_H
#define NSX_FRONTEND_FRONTENDLOWERING_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <string>
#include <vector>

namespace nsx::fe {

/// Validates and lowers an extended SourceUnitAST (e.g., Edition 1.1) into a
/// normalized core / pure NSL-compatible SourceUnitAST while recording
/// requirement traceability IDs (`NSX-8.*-*`, `EBNF-100..113`).
SourceUnitAST lowerFrontendSourceUnit(const SourceUnitAST &unit,
                                      const CompileConfig &config,
                                      DiagnosticEngine &diag,
                                      std::vector<std::string> &reqIds);

} // namespace nsx::fe

#endif // NSX_FRONTEND_FRONTENDLOWERING_H
