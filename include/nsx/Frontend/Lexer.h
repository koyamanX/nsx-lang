// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_LEXER_H
#define NSX_FRONTEND_LEXER_H

#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Token.h"

#include <string>
#include <vector>

namespace nsx::fe {

bool isReservedWord271(const std::string &word);
bool isNslReservedWord40(const std::string &word);
bool isNonNslReservedWord231(const std::string &word);

std::vector<Token> tokenize(const std::string &filename,
                            const std::string &source,
                            DiagnosticEngine &diag,
                            std::vector<std::string> &reqIds,
                            CompatMode compatMode = CompatMode::Strict,
                            LanguageEdition edition = LanguageEdition::V1_0);

} // namespace nsx::fe

#endif // NSX_FRONTEND_LEXER_H
