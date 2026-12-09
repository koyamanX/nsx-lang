// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DRIVER_MANIFEST_H
#define NSX_DRIVER_MANIFEST_H

#include <filesystem>
#include <string>
#include <vector>

namespace nsx::driver {

struct Manifest {
  std::filesystem::path manifestPath;
  std::filesystem::path rootDir;
  std::string packageName;
  std::vector<std::string> sources;
  std::vector<std::string> options;
};

/// Validates allowed circuit options from [build].options in nsx.toml.
bool validateCircuitOptions(const std::vector<std::string> &opts,
                            std::string &errOut);

/// Parses strict nsx.toml subset ([package].name, [build].sources, [build].options).
bool parseManifestToml(const std::string &text, Manifest &out,
                       std::string &errOut);

/// Searches upward from current working directory for nsx.toml and parses it.
bool findAndLoadManifest(Manifest &out, std::string &errOut);

} // namespace nsx::driver

#endif // NSX_DRIVER_MANIFEST_H
