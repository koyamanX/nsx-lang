// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_MCPCMD_H
#define NSX_TOOLS_NSX_MCPCMD_H

#include <string>
#include <vector>

namespace nsx::cli {

int cmdMcp(const char *argv0, const std::vector<std::string> &args);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_MCPCMD_H
