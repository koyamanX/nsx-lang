// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_MCPTOOLS_H
#define NSX_TOOLS_NSX_MCPTOOLS_H

#include "llvm/Support/JSON.h"

#include <string>
#include <string_view>

namespace nsx::cli {

struct McpToolOutcome {
  bool invalidParams = false;
  bool unknownTool = false;
  bool isToolError = false;
  std::string rpcErrorMessage;
  llvm::json::Object structuredContent;
};

llvm::json::Array buildAllMcpToolDefinitions();

McpToolOutcome dispatchMcpToolCall(const char *argv0, std::string_view toolName,
                                   const llvm::json::Object &args);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_MCPTOOLS_H
