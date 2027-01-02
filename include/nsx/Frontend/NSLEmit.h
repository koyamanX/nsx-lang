// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_NSLEMIT_H
#define NSX_FRONTEND_NSLEMIT_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <string>
#include <vector>

namespace nsx::fe {

/// Emits a normalized/lowered SourceUnitAST as pure NSL source text satisfying
/// NSX-8.5-001 (no leading '_', no '__', no NSL 40 reserved word identifiers).
std::string emitPureNSL(const SourceUnitAST &loweredUnit);

/// Lowers an Edition 1.0 or Edition 1.1 SourceUnitAST (if needed) and emits
/// pure NSL source text. Returns empty string if `diag.hasError` is true.
std::string lowerAndEmitPureNSL(const SourceUnitAST &unit,
                                const CompileConfig &config,
                                DiagnosticEngine &diag,
                                std::vector<std::string> &reqIds);

} // namespace nsx::fe

#endif // NSX_FRONTEND_NSLEMIT_H
