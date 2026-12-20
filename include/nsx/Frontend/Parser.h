// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_PARSER_H
#define NSX_FRONTEND_PARSER_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Token.h"

#include <string>
#include <vector>

namespace nsx::fe {

SourceUnitAST parseSourceUnit(const std::vector<Token> &tokens,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds,
                              CompatMode compatMode = CompatMode::Strict);

} // namespace nsx::fe

#endif // NSX_FRONTEND_PARSER_H
