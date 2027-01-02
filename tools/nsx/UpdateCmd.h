// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_UPDATECMD_H
#define NSX_TOOLS_NSX_UPDATECMD_H

#include <filesystem>
#include <string>
#include <vector>

namespace nsx::cli {

enum class InstallKind { Auto, Deb, Rpm, Archive, Source };

struct UpdateTempDir {
  std::filesystem::path path;

  UpdateTempDir() = default;
  UpdateTempDir(const UpdateTempDir &) = delete;
  UpdateTempDir &operator=(const UpdateTempDir &) = delete;

  bool create(std::string &errOut);
  ~UpdateTempDir();
};

struct ReleaseAsset {
  std::string name;
  std::string downloadUrl;
};

struct UpdatePlatform {
  std::string os;
  std::string arch;
};

struct InstallInfo {
  InstallKind kind = InstallKind::Archive;
  std::string installPath;
  std::filesystem::path exePath;
  bool archivePrefixValid = false;
};

struct UpdatePlan {
  InstallInfo install;
  UpdatePlatform platform;
  std::string currentVersion;
  std::string targetVersion;
  std::string releaseTag;
  std::string assetName;
  std::string assetUrl;
  std::string checksumName;
  std::string checksumUrl;
  bool updateAvailable = false;
  bool explicitVersion = false;
};

bool fetchUrlToFile(const std::string &url, const std::filesystem::path &dest,
                    bool sendGithubHeaders, const UpdateTempDir &workDir,
                    std::string &errOut);

bool computeFileSha256Hex(const std::filesystem::path &filePath,
                          std::string &hexOut, std::string &errOut);

bool parseChecksumForAsset(const std::string &text,
                           const std::string &assetName, bool singleAssetFile,
                           std::string &hexOut);

int runProcessCapture(const std::string &program,
                      const std::vector<std::string> &args,
                      const std::filesystem::path &stdoutFile,
                      const std::filesystem::path &stderrFile,
                      std::string &errOut);

int executeInstallUpgrade(const UpdatePlan &plan, const UpdateTempDir &workDir,
                          bool assumeYes, std::string &verifiedSha256Out,
                          std::string &errOut);

int cmdUpdate(const char *argv0, const std::vector<std::string> &args);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_UPDATECMD_H
