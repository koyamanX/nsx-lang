// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_SIMTESTCMD_H
#define NSX_TOOLS_NSX_SIMTESTCMD_H

#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/Diagnostic.h"

#include <filesystem>
#include <string>
#include <vector>

namespace nsx::cli {

struct ScopedWorkDir {
  std::filesystem::path prev;
  bool active = false;

  ScopedWorkDir() = default;
  ScopedWorkDir(const ScopedWorkDir &) = delete;
  ScopedWorkDir &operator=(const ScopedWorkDir &) = delete;

  bool enter(const std::filesystem::path &target, std::string &errOut);
  ~ScopedWorkDir();
};

bool applyManifestCircuitOptions(const std::vector<std::string> &manifestOpts,
                                 nsx::driver::FrontendCompileOptions &feOpts,
                                 std::string &errOut);

std::vector<bool>
classifyOwnPackageFiles(const nsx::driver::Manifest &m,
                        const nsx::driver::ResolvedBuildPlan &plan,
                        const std::vector<std::string> &candidateFiles,
                        bool includeTestSources = false);

void emitRichCliDiagnostics(const std::filesystem::path &baseDir,
                            const std::vector<nsx::fe::Diagnostic> &diags);

int cmdSim(const std::vector<std::string> &args);
int cmdTest(const std::vector<std::string> &args);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_SIMTESTCMD_H
