// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_EDITION11LOWERING_H
#define NSX_FRONTEND_EDITION11LOWERING_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <string>
#include <vector>

namespace nsx::fe {

/// Validates and lowers an Edition 1.1 SourceUnitAST into a normalized
/// Edition 1.0 / pure NSL-compatible SourceUnitAST while recording requirement
/// traceability IDs (`NSX-8.*-*`, `EBNF-100..108`).
SourceUnitAST lowerEdition11SourceUnit(const SourceUnitAST &unit,
                                       const CompileConfig &config,
                                       DiagnosticEngine &diag,
                                       std::vector<std::string> &reqIds);

} // namespace nsx::fe

#endif // NSX_FRONTEND_EDITION11LOWERING_H
