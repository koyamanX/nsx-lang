// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_SEMA_H
#define NSX_FRONTEND_SEMA_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <string>
#include <vector>

namespace nsx::fe {

class SemanticIndex;
struct StructuredProgram;

CoreProgram elaborateAndCheck(const SourceUnitAST &unit,
                              const CompileConfig &config,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds);

CoreProgram elaborateAndCheck(const SourceUnitAST &unit,
                              const CompileConfig &config,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds,
                              SemanticIndex *indexOut,
                              StructuredProgram *structuredOut = nullptr);

} // namespace nsx::fe

#endif // NSX_FRONTEND_SEMA_H
