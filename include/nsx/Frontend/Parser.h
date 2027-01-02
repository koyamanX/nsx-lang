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
                              CompatMode compatMode = CompatMode::Strict,
                              LanguageEdition edition = LanguageEdition::V1_0);

void tagSourceUnitPackage(SourceUnitAST &unit, const std::string &packageName,
                          bool implicitPubForV10);
void mergeSourceUnitInto(SourceUnitAST &dst, SourceUnitAST &&src);

} // namespace nsx::fe

#endif // NSX_FRONTEND_PARSER_H
