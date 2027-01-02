// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LSP_LSPFEATURES_H
#define NSX_LSP_LSPFEATURES_H

#include "nsx/LSP/Json.h"
#include "nsx/LSP/LspWorkspace.h"

#include <string>

namespace nsx::lsp {

JsonValue handleHover(LspWorkspace &ws, const JsonValue &params);
JsonValue handleDefinition(LspWorkspace &ws, const JsonValue &params);
JsonValue handleReferences(LspWorkspace &ws, const JsonValue &params);
JsonValue handlePrepareRename(LspWorkspace &ws, const JsonValue &params);
JsonValue handleRename(LspWorkspace &ws, const JsonValue &params,
                       int &errCodeOut, std::string &errMsgOut);
JsonValue handleDocumentSymbol(LspWorkspace &ws, const JsonValue &params);
JsonValue handleCompletion(LspWorkspace &ws, const JsonValue &params);
JsonValue handleCodeAction(LspWorkspace &ws, const JsonValue &params);
JsonValue handleFormatting(const LspWorkspace &ws, const JsonValue &params);
JsonValue handleRangeFormatting(const LspWorkspace &ws,
                                const JsonValue &params);

} // namespace nsx::lsp

#endif // NSX_LSP_LSPFEATURES_H
