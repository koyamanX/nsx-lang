// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_SIMTESTCMD_H
#define NSX_TOOLS_NSX_SIMTESTCMD_H

#include "nsx/Driver/Manifest.h"
#include "nsx/Frontend/Diagnostic.h"

#include <filesystem>
#include <string>
#include <vector>

namespace nsx::cli {

std::vector<bool>
classifyOwnPackageFiles(const nsx::driver::Manifest &m,
                        const nsx::driver::ResolvedBuildPlan &plan,
                        const std::vector<std::string> &candidateFiles,
                        bool includeTestSources = false);

void emitRichCliDiagnostics(const std::filesystem::path &baseDir,
                            const std::vector<nsx::fe::Diagnostic> &diags);

int cmdSim(const char *argv0, const std::vector<std::string> &args);
int cmdTest(const char *argv0, const std::vector<std::string> &args);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_SIMTESTCMD_H
