// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_MCPWORKSPACE_H
#define NSX_TOOLS_NSX_MCPWORKSPACE_H

#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/Diagnostic.h"

#include "llvm/Support/JSON.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::cli {

struct McpTempDir {
  std::filesystem::path path;

  McpTempDir() = default;
  McpTempDir(const McpTempDir &) = delete;
  McpTempDir &operator=(const McpTempDir &) = delete;
  ~McpTempDir();

  bool init(std::string &errOut);
};

struct McpCommonInputs {
  bool hasInlineSingle = false;
  std::string inlineFilename = "inline.nsx";
  std::string inlineSource;
  std::vector<std::pair<std::string, std::string>> virtualFiles;
  std::vector<std::string> diskPaths;
  std::string manifestDir;
  std::string topOverride;
  bool hasCompat = false;
  nsx::fe::CompatMode compatMode = nsx::fe::CompatMode::Strict;
  std::unordered_map<std::string, std::string> sourceTexts;
};

struct PreparedMcpUnit {
  bool usedManifest = false;
  nsx::driver::Manifest manifest;
  nsx::driver::ResolvedBuildPlan plan;
  std::filesystem::path baseDir;
  std::vector<std::string> compileSources;
  nsx::driver::FrontendCompileOptions feOpts;
};

void addCommonSourceProperties(llvm::json::Object &props);

bool checkAllowedArgKeys(
    const llvm::json::Object &args,
    const std::unordered_set<std::string_view> &allowedKeys,
    std::string_view toolName, std::string &errOut);

bool parseCommonMcpInputs(const llvm::json::Object &args, McpCommonInputs &out,
                          std::string &invalidParamsErrOut);

struct McpCompileConfig {
  bool includeTestSources = false;
  bool materializeOnDisk = false;
  bool forceSimTarget = false;
};

bool prepareAndCompileMcpUnit(const McpCommonInputs &inputs,
                              const McpCompileConfig &compileCfg,
                              McpTempDir &tempDir, PreparedMcpUnit &prepOut,
                              nsx::driver::FrontendCompileResult &feResOut,
                              std::string &runtimeErrOut);

llvm::json::Array
diagnosticsToMcpJsonArray(const std::vector<nsx::fe::Diagnostic> &diags,
                          const McpCommonInputs *inputs = nullptr);

std::string serializeJsonCompact(const llvm::json::Value &val);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_MCPWORKSPACE_H
