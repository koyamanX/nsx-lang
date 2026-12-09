// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_TRACEGEN_H
#define NSX_FRONTEND_TRACEGEN_H

#include "nsx/Frontend/CoreIR.h"

#include <string>
#include <vector>

namespace nsx::fe {

std::string generateTraceJson(const CoreModule &mod,
                              const std::vector<std::string> &sourceFiles,
                              const std::string &svFile,
                              const std::string &svText,
                              const std::vector<std::string> &allReqIds);

} // namespace nsx::fe

#endif // NSX_FRONTEND_TRACEGEN_H
