// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DRIVER_MANIFEST_H
#define NSX_DRIVER_MANIFEST_H

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace nsx::driver {

struct DependencySpec {
  std::string name;
  std::string path;
  std::string git;
  std::string tag;
  std::string rev;
};

struct Manifest {
  std::filesystem::path manifestPath;
  std::filesystem::path rootDir;
  std::string packageName;
  std::string packageVersion = "0.1.0";
  std::string packageEdition = "1.0";
  std::string top;
  std::vector<std::string> sources;
  std::vector<std::string> options;
  std::vector<std::string> testSources;
  std::vector<DependencySpec> dependencies;
};

struct ResolvedBuildPlan {
  std::vector<Manifest> packages;
  std::vector<std::string> compileSources;
  std::vector<std::pair<std::string, std::string>> sourceEditions;
  std::vector<std::pair<std::string, std::string>> sourcePackages;
  std::vector<std::string> includeDirs;
};

/// Validates allowed circuit options from [build].options in nsx.toml.
bool validateCircuitOptions(const std::vector<std::string> &opts,
                            std::string &errOut);

/// Parses strict nsx.toml 1.0 manifest.
bool parseManifestToml(const std::string &text, Manifest &out,
                       std::string &errOut);

/// Loads and parses an nsx.toml file from a specific path.
bool loadManifestFromFile(const std::filesystem::path &manifestFile,
                          Manifest &out, std::string &errOut);

/// Searches upward from current working directory for nsx.toml and parses it.
bool findAndLoadManifest(Manifest &out, std::string &errOut);

/// Collects deduplicated own-package sources (build.sources + optional test.sources) for `nsx fmt`.
std::vector<std::string> collectFormatSources(const Manifest &m,
                                              bool includeTestSources = true);

/// Resolves [dependencies] recursively in topological order, detecting cycles and errors.
bool resolveBuildPlan(const Manifest &rootManifest, ResolvedBuildPlan &planOut,
                      std::string &errOut);

} // namespace nsx::driver

#endif // NSX_DRIVER_MANIFEST_H
