// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_MCPSPECLOOKUP_H
#define NSX_TOOLS_NSX_MCPSPECLOOKUP_H

#include "llvm/Support/JSON.h"

#include <cstddef>
#include <string>

namespace nsx::cli {

size_t getEmbeddedSpecCatalogCount();

llvm::json::Object buildSpecLookupToolSchema();

bool runSpecLookupTool(const llvm::json::Object &args,
                       llvm::json::Object &resultOut,
                       std::string &invalidParamsErrOut);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_MCPSPECLOOKUP_H
