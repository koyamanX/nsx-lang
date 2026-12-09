// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_CODEGEN_TRACEGEN_H
#define NSX_CODEGEN_TRACEGEN_H

#include "nsx/Frontend/CoreIR.h"

#include <string>
#include <vector>

namespace nsx::codegen {

std::string generateTraceJson(const nsx::fe::CoreModule &mod,
                              const std::vector<std::string> &sourceFiles,
                              const std::string &svFile,
                              const std::string &svText,
                              const std::vector<std::string> &allReqIds);

} // namespace nsx::codegen

#endif // NSX_CODEGEN_TRACEGEN_H
