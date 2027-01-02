// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_LECCMD_H
#define NSX_TOOLS_NSX_LECCMD_H

#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/Diagnostic.h"

#include <filesystem>
#include <string>
#include <unordered_map> // IWYU pragma: export
#include <utility>
#include <vector>

namespace nsx::cli {

struct ScopedWorkDir {
  std::filesystem::path prev;
  bool active = false;

  ScopedWorkDir() = default;
  ScopedWorkDir(const ScopedWorkDir &) = delete;
  ScopedWorkDir &operator=(const ScopedWorkDir &) = delete;
  ~ScopedWorkDir();

  bool enter(const std::filesystem::path &target, std::string &errOut);
};

std::string findNsxcExecutable(const char *argv0);
bool parseSignedIntArg(const std::string &s, int &out);
bool applyManifestCircuitOptions(const std::vector<std::string> &manifestOpts,
                                 nsx::driver::FrontendCompileOptions &feOpts,
                                 std::string &errOut);
bool applyManifestPlanEditions(const nsx::driver::Manifest &m,
                               const nsx::driver::ResolvedBuildPlan &plan,
                               nsx::driver::FrontendCompileOptions &feOpts,
                               std::string &errOut);
void appendNsxcEditionArgs(const nsx::driver::FrontendCompileOptions &feOpts,
                           std::vector<std::string> &argsOut);
std::vector<std::pair<std::string, std::string>> collectSortedFileEditionSpecs(
    const std::unordered_map<std::string, nsx::fe::LanguageEdition> &eds);
std::vector<std::pair<std::string, std::string>> collectSortedFilePackageSpecs(
    const std::unordered_map<std::string, std::string> &pkgs);
void emitRichCliDiagnostics(const std::vector<nsx::fe::Diagnostic> &diags);
std::filesystem::path
resolveAgainstCallerCwd(const std::filesystem::path &callerCwd,
                        const std::string &raw);
bool writeCliArtifactFile(const char *cmdLabel,
                          const std::filesystem::path &callerCwd,
                          const std::string &rawDest,
                          const std::string &payload);
int executeProgramCaptured(const std::string &exe,
                           const std::vector<std::string> &ownedArgs,
                           const std::filesystem::path &outLog,
                           const std::filesystem::path &errLog,
                           std::string &execErrOut);
bool allFilesHaveNslExt(const std::vector<std::string> &files);

int cmdLec(const char *argv0, const std::vector<std::string> &args);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_LECCMD_H
