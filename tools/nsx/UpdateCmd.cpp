// SPDX-License-Identifier: Apache-2.0
#include "UpdateCmd.h"

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Version.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cctype>
#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional> // IWYU pragma: keep
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::cli {

namespace {

constexpr const char *kDefaultReleasesApiUrl =
    "https://api.github.com/repos/nsx-lang/nsx-lang/releases";

struct UpdateCliOptions {
  bool checkOnly = false;
  bool assumeYes = false;
  bool jsonOutput = false;
  std::string versionTag;
  InstallKind installTypeOverride = InstallKind::Auto;
};

struct SemVer {
  uint64_t major = 0;
  uint64_t minor = 0;
  uint64_t patch = 0;
  std::vector<std::string> prerelease;
};

struct ReleaseInfo {
  std::string tagName;
  std::string cleanVersion;
  SemVer version;
  std::vector<ReleaseAsset> assets;
};

std::string_view installKindToString(InstallKind k) {
  switch (k) {
  case InstallKind::Deb:
    return "deb";
  case InstallKind::Rpm:
    return "rpm";
  case InstallKind::Archive:
    return "archive";
  case InstallKind::Source:
    return "source";
  case InstallKind::Auto:
    return "auto";
  }
  return "archive";
}

bool parseInstallKindFlag(std::string_view raw, InstallKind &out) {
  if (raw == "auto") {
    out = InstallKind::Auto;
    return true;
  }
  if (raw == "deb") {
    out = InstallKind::Deb;
    return true;
  }
  if (raw == "rpm") {
    out = InstallKind::Rpm;
    return true;
  }
  if (raw == "archive") {
    out = InstallKind::Archive;
    return true;
  }
  if (raw == "source") {
    out = InstallKind::Source;
    return true;
  }
  return false;
}

bool parseDecimalUint(std::string_view s, uint64_t &valOut) {
  if (s.empty())
    return false;
  uint64_t acc = 0;
  for (char c : s) {
    if (c < '0' || c > '9')
      return false;
    auto digit = static_cast<uint64_t>(c - '0');
    if (acc > (UINT64_MAX - digit) / 10U)
      return false;
    acc = acc * 10U + digit;
  }
  valOut = acc;
  return true;
}

bool isValidPrereleaseId(std::string_view id) {
  return !id.empty() && std::all_of(id.begin(), id.end(), [](char c) {
    auto uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '-';
  });
}

bool splitPrerelease(std::string_view pre, std::vector<std::string> &idsOut) {
  idsOut.clear();
  size_t pos = 0;
  while (pos <= pre.size()) {
    size_t dot = pre.find('.', pos);
    std::string_view part = (dot == std::string_view::npos)
                                ? pre.substr(pos)
                                : pre.substr(pos, dot - pos);
    if (!isValidPrereleaseId(part))
      return false;
    idsOut.emplace_back(part);
    if (dot == std::string_view::npos)
      break;
    pos = dot + 1U;
  }
  return !idsOut.empty();
}

// @req CLI-1.10-001
bool parseSemVer(std::string_view raw, SemVer &out, std::string &cleanOut) {
  if (raw.empty())
    return false;
  if (raw[0] == 'v' || raw[0] == 'V')
    raw.remove_prefix(1);
  if (raw.empty())
    return false;

  size_t plus = raw.find('+');
  std::string_view noMeta =
      (plus == std::string_view::npos) ? raw : raw.substr(0, plus);
  size_t dash = noMeta.find('-');
  std::string_view core =
      (dash == std::string_view::npos) ? noMeta : noMeta.substr(0, dash);
  std::string_view pre =
      (dash == std::string_view::npos) ? std::string_view{}
                                       : noMeta.substr(dash + 1U);

  size_t d1 = core.find('.');
  if (d1 == std::string_view::npos)
    return false;
  size_t d2 = core.find('.', d1 + 1U);
  if (d2 == std::string_view::npos || core.find('.', d2 + 1U) != std::string_view::npos)
    return false;

  SemVer sv;
  if (!parseDecimalUint(core.substr(0, d1), sv.major) ||
      !parseDecimalUint(core.substr(d1 + 1U, d2 - d1 - 1U), sv.minor) ||
      !parseDecimalUint(core.substr(d2 + 1U), sv.patch)) {
    return false;
  }
  if (dash != std::string_view::npos && !splitPrerelease(pre, sv.prerelease))
    return false;

  out = std::move(sv);
  cleanOut.assign(raw.data(), raw.size());
  return true;
}

int comparePrereleaseIdent(std::string_view a, std::string_view b) {
  uint64_t na = 0;
  uint64_t nb = 0;
  bool aNum = parseDecimalUint(a, na);
  bool bNum = parseDecimalUint(b, nb);
  if (aNum && bNum) {
    if (na < nb)
      return -1;
    return (na > nb) ? 1 : 0;
  }
  if (aNum != bNum)
    return aNum ? -1 : 1;
  int cmp = a.compare(b);
  if (cmp < 0)
    return -1;
  return (cmp > 0) ? 1 : 0;
}

int compareSemVer(const SemVer &a, const SemVer &b) {
  if (a.major != b.major)
    return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor)
    return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch)
    return a.patch < b.patch ? -1 : 1;
  if (a.prerelease.empty() && b.prerelease.empty())
    return 0;
  if (a.prerelease.empty())
    return 1;
  if (b.prerelease.empty())
    return -1;

  size_t count = std::min(a.prerelease.size(), b.prerelease.size());
  for (size_t i = 0; i < count; ++i) {
    int c = comparePrereleaseIdent(a.prerelease[i], b.prerelease[i]);
    if (c != 0)
      return c;
  }
  if (a.prerelease.size() != b.prerelease.size())
    return a.prerelease.size() < b.prerelease.size() ? -1 : 1;
  return 0;
}

bool setVersionOption(std::string_view raw, UpdateCliOptions &opts) {
  SemVer parsed;
  std::string clean;
  if (!parseSemVer(raw, parsed, clean)) {
    // @req CLI-1.10-004
    // @req CLI-3.0-002
    std::cerr << "nsx update: invalid --version '" << raw
              << "' (expected [v]MAJOR.MINOR.PATCH[-PRERELEASE])\n";
    return false;
  }
  opts.versionTag = "v" + clean;
  return true;
}

bool setInstallTypeOption(std::string_view raw, UpdateCliOptions &opts) {
  if (!parseInstallKindFlag(raw, opts.installTypeOverride)) {
    // @req CLI-1.10-004
    // @req CLI-3.0-002
    std::cerr << "nsx update: invalid --install-type '" << raw
              << "' (expected auto, deb, rpm, archive, or source)\n";
    return false;
  }
  return true;
}

bool parseNextOptionValue(const std::vector<std::string> &args, size_t &idx,
                          const char *flag, std::string &valOut) {
  if (idx + 1U >= args.size() || args[idx + 1U].empty()) {
    // @req CLI-1.10-004
    // @req CLI-3.0-002
    std::cerr << "nsx update: missing value for '" << flag << "'\n";
    return false;
  }
  valOut = args[++idx];
  return true;
}

bool parseSingleUpdateArg(const std::vector<std::string> &args, size_t &idx,
                          UpdateCliOptions &opts) {
  const std::string &a = args[idx];
  if (a == "--check") {
    opts.checkOnly = true;
    return true;
  }
  if (a == "--yes" || a == "-y") {
    opts.assumeYes = true;
    return true;
  }
  if (a == "--json") {
    opts.jsonOutput = true;
    return true;
  }
  if (a == "--version") {
    std::string val;
    return parseNextOptionValue(args, idx, "--version", val) &&
           setVersionOption(val, opts);
  }
  if (a.rfind("--version=", 0) == 0)
    return setVersionOption(a.substr(10), opts);
  if (a == "--install-type") {
    std::string val;
    return parseNextOptionValue(args, idx, "--install-type", val) &&
           setInstallTypeOption(val, opts);
  }
  if (a.rfind("--install-type=", 0) == 0)
    return setInstallTypeOption(a.substr(15), opts);

  // @req CLI-1.10-004
  // @req CLI-3.0-002
  std::cerr << "nsx update: unknown option or argument '" << a << "'\n";
  return false;
}

bool parseUpdateArgs(const std::vector<std::string> &args,
                     UpdateCliOptions &opts) {
  opts = UpdateCliOptions{};
  for (size_t i = 0; i < args.size(); ++i) {
    if (!parseSingleUpdateArg(args, i, opts))
      return false;
  }
  return true;
}

bool detectHostPlatform(UpdatePlatform &platOut, std::string &errOut) {
  const char *overrideEnv = std::getenv("NSX_UPDATE_PLATFORM");
  if (overrideEnv != nullptr && overrideEnv[0] != '\0') {
    std::string_view spec(overrideEnv);
    size_t dash = spec.find('-');
    if (dash == std::string_view::npos) {
      errOut = "invalid NSX_UPDATE_PLATFORM value '" + std::string(spec) + "'";
      return false;
    }
    std::string os(spec.substr(0, dash));
    std::string arch(spec.substr(dash + 1U));
    bool osOk = (os == "linux" || os == "macos" || os == "windows");
    bool archOk = (arch == "x86_64" || arch == "arm64");
    if (!osOk || !archOk) {
      errOut = "unsupported NSX_UPDATE_PLATFORM '" + std::string(spec) + "'";
      return false;
    }
    platOut = UpdatePlatform{std::move(os), std::move(arch)};
    return true;
  }

#if defined(__linux__)
  platOut.os = "linux";
#elif defined(__APPLE__)
  platOut.os = "macos";
#elif defined(_WIN32)
  platOut.os = "windows";
#else
  errOut = "unsupported operating system for nsx update";
  return false;
#endif

#if defined(__x86_64__) || defined(_M_X64)
  platOut.arch = "x86_64";
#elif defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
  platOut.arch = "arm64";
#else
  errOut = "unsupported CPU architecture for nsx update";
  return false;
#endif
  return true;
}

bool isBinDirName(const fs::path &dir) {
  std::string name = dir.filename().string();
#ifdef _WIN32
  for (char &c : name)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
  return name == "bin";
}

bool isSourceBuildDir(const fs::path &exeDir) {
  std::error_code ec;
  if (fs::is_regular_file(exeDir / "CMakeCache.txt", ec))
    return true;
  fs::path parent = exeDir.parent_path();
  if (!parent.empty() && fs::is_regular_file(parent / "CMakeCache.txt", ec))
    return true;
  fs::path grand = parent.parent_path();
  return !grand.empty() && fs::is_regular_file(grand / "CMakeCache.txt", ec);
}

bool isOwnedByDpkg(const fs::path &exePath, const UpdateTempDir &workDir) {
  auto dpkgExe = llvm::sys::findProgramByName("dpkg");
  if (!dpkgExe)
    return false;
  fs::path outFile = workDir.path / "dpkg.stdout.log";
  fs::path errFile = workDir.path / "dpkg.stderr.log";
  std::string err;
  int rc = runProcessCapture(*dpkgExe, {*dpkgExe, "-S", exePath.string()},
                             outFile, errFile, err);
  if (rc != 0)
    return false;
  std::string text;
  if (!nsx::driver::readTextFile(outFile, text, err))
    return false;
  return text.rfind("nsx-lang:", 0) == 0 || text.rfind("nsx-lang,", 0) == 0;
}

bool isOwnedByRpm(const fs::path &exePath, const UpdateTempDir &workDir) {
  auto rpmExe = llvm::sys::findProgramByName("rpm");
  if (!rpmExe)
    return false;
  fs::path outFile = workDir.path / "rpm.stdout.log";
  fs::path errFile = workDir.path / "rpm.stderr.log";
  std::string err;
  int rc = runProcessCapture(
      *rpmExe, {*rpmExe, "-qf", "--qf", "%{NAME}\n", exePath.string()}, outFile,
      errFile, err);
  if (rc != 0)
    return false;
  std::string text;
  if (!nsx::driver::readTextFile(outFile, text, err))
    return false;
  size_t nl = text.find('\n');
  std::string firstLine = (nl == std::string::npos) ? text : text.substr(0, nl);
  if (!firstLine.empty() && firstLine.back() == '\r')
    firstLine.pop_back();
  return firstLine == "nsx-lang";
}

void populateArchiveInstallPath(const fs::path &exePath, InstallInfo &info) {
  fs::path exeDir = exePath.parent_path();
  fs::path prefix = exeDir.parent_path();
  if (isBinDirName(exeDir) && !prefix.empty() && prefix != prefix.root_path()) {
    info.installPath = prefix.string();
    info.archivePrefixValid = true;
    return;
  }
  info.installPath = exePath.string();
  info.archivePrefixValid = false;
}

// @req CLI-1.10-001
InstallInfo detectInstallInfo(const char *argv0, InstallKind overrideKind,
                              const UpdateTempDir &workDir) {
  void *mainAddr = reinterpret_cast<void *>(&cmdUpdate);
  std::string selfRaw = llvm::sys::fs::getMainExecutable(argv0, mainAddr);
  std::error_code ec;
  fs::path exePath = fs::weakly_canonical(fs::path(selfRaw), ec);
  if (ec || exePath.empty())
    exePath = fs::path(selfRaw);

  InstallInfo info;
  info.exePath = exePath;
  fs::path exeDir = exePath.parent_path();

  if (overrideKind != InstallKind::Auto) {
    info.kind = overrideKind;
    if (overrideKind == InstallKind::Source)
      info.installPath = exeDir.string();
    else if (overrideKind == InstallKind::Archive)
      populateArchiveInstallPath(exePath, info);
    else
      info.installPath = exePath.string();
    return info;
  }

  if (isSourceBuildDir(exeDir)) {
    info.kind = InstallKind::Source;
    info.installPath = exeDir.string();
    return info;
  }
  if (isOwnedByDpkg(exePath, workDir)) {
    info.kind = InstallKind::Deb;
    info.installPath = exePath.string();
    return info;
  }
  if (isOwnedByRpm(exePath, workDir)) {
    info.kind = InstallKind::Rpm;
    info.installPath = exePath.string();
    return info;
  }

  info.kind = InstallKind::Archive;
  populateArchiveInstallPath(exePath, info);
  return info;
}

bool parseReleaseJson(const std::string &rawJson, ReleaseInfo &relOut,
                      std::string &errOut) {
  auto parsed = llvm::json::parse(rawJson);
  if (!parsed) {
    errOut = "failed parsing release metadata JSON: " +
             llvm::toString(parsed.takeError());
    return false;
  }
  const auto *obj = parsed->getAsObject();
  if (obj == nullptr) {
    errOut = "release metadata JSON root is not an object";
    return false;
  }
  auto tagOpt = obj->getString("tag_name");
  if (!tagOpt || tagOpt->empty()) {
    errOut = "release metadata JSON is missing 'tag_name'";
    return false;
  }

  relOut.tagName = tagOpt->str();
  if (!parseSemVer(relOut.tagName, relOut.version, relOut.cleanVersion)) {
    errOut = "release tag '" + relOut.tagName + "' is not a valid SemVer tag";
    return false;
  }

  if (const auto *assetsArr = obj->getArray("assets")) {
    for (const auto &entry : *assetsArr) {
      const auto *aObj = entry.getAsObject();
      if (aObj == nullptr)
        continue;
      auto nameOpt = aObj->getString("name");
      auto urlOpt = aObj->getString("browser_download_url");
      if (nameOpt && urlOpt && !nameOpt->empty() && !urlOpt->empty()) {
        relOut.assets.push_back(ReleaseAsset{nameOpt->str(), urlOpt->str()});
      }
    }
  }
  return true;
}

const ReleaseAsset *findAssetExact(const std::vector<ReleaseAsset> &assets,
                                   const std::string &name) {
  for (const auto &a : assets) {
    if (a.name == name)
      return &a;
  }
  return nullptr;
}

const ReleaseAsset *findAssetPrefixSuffix(
    const std::vector<ReleaseAsset> &assets, std::string_view prefix,
    std::string_view suffix) {
  for (const auto &a : assets) {
    if (a.name.size() >= prefix.size() + suffix.size() &&
        a.name.rfind(prefix, 0) == 0 &&
        a.name.compare(a.name.size() - suffix.size(), suffix.size(), suffix) ==
            0) {
      return &a;
    }
  }
  return nullptr;
}

const ReleaseAsset *matchPackageAsset(const ReleaseInfo &rel,
                                      InstallKind installKind,
                                      const UpdatePlatform &plat,
                                      std::string &expectedDescOut) {
  const std::string &ver = rel.cleanVersion;
  if (installKind == InstallKind::Archive) {
    std::string ext = (plat.os == "windows") ? ".zip" : ".tar.gz";
    expectedDescOut = "nsx-" + ver + "-" + plat.os + "-" + plat.arch + ext;
    return findAssetExact(rel.assets, expectedDescOut);
  }
  if (installKind == InstallKind::Deb) {
    std::string debArch = (plat.arch == "arm64") ? "arm64" : "amd64";
    expectedDescOut = "nsx-lang_" + ver + "_" + debArch + ".deb";
    if (const auto *a = findAssetExact(rel.assets, expectedDescOut))
      return a;
    return findAssetExact(rel.assets, "nsx-" + ver + "-linux-" + plat.arch + ".deb");
  }
  if (installKind == InstallKind::Rpm) {
    std::string rpmArch = (plat.arch == "arm64") ? "aarch64" : "x86_64";
    expectedDescOut = "nsx-lang-" + ver + "-1." + rpmArch + ".rpm";
    if (const auto *a = findAssetExact(rel.assets, expectedDescOut))
      return a;
    if (const auto *a = findAssetExact(
            rel.assets, "nsx-" + ver + "-linux-" + plat.arch + ".rpm")) {
      return a;
    }
    return findAssetPrefixSuffix(rel.assets, "nsx-lang-" + ver + "-",
                                 "." + rpmArch + ".rpm");
  }
  return nullptr;
}

bool resolvePlanAssets(const ReleaseInfo &rel, UpdatePlan &plan,
                       std::string &errOut) {
  if (plan.install.kind == InstallKind::Source)
    return true;

  if ((plan.install.kind == InstallKind::Deb ||
       plan.install.kind == InstallKind::Rpm) &&
      plan.platform.os != "linux") {
    errOut = "install type '" +
             std::string(installKindToString(plan.install.kind)) +
             "' is only supported on Linux";
    return false;
  }

  std::string expectedName;
  const ReleaseAsset *pkg =
      matchPackageAsset(rel, plan.install.kind, plan.platform, expectedName);
  if (pkg == nullptr) {
    errOut = "release '" + rel.tagName + "' has no matching asset '" +
             expectedName + "'";
    return false;
  }
  plan.assetName = pkg->name;
  plan.assetUrl = pkg->downloadUrl;

  if (const auto *perFile = findAssetExact(rel.assets, pkg->name + ".sha256")) {
    plan.checksumName = perFile->name;
    plan.checksumUrl = perFile->downloadUrl;
  } else if (const auto *sums = findAssetExact(rel.assets, "SHA256SUMS")) {
    plan.checksumName = sums->name;
    plan.checksumUrl = sums->downloadUrl;
  }
  return true;
}

// @req CLI-1.10-002
void emitUpdateJsonReport(const UpdatePlan &plan, std::string_view status,
                          bool checkOnly, bool updated,
                          const std::string &assetSha256) {
  llvm::json::Object obj;
  obj["schema_version"] = "1.0";
  obj["status"] = std::string(status);
  obj["check_only"] = checkOnly;
  obj["update_available"] = plan.updateAvailable;
  obj["updated"] = updated;
  obj["install_type"] = std::string(installKindToString(plan.install.kind));
  obj["os"] = plan.platform.os;
  obj["arch"] = plan.platform.arch;
  obj["current_version"] = plan.currentVersion;
  obj["target_version"] = plan.targetVersion;
  obj["release_tag"] = plan.releaseTag;
  obj["install_path"] = plan.install.installPath;
  obj["asset_name"] = plan.assetName;
  obj["asset_sha256"] = assetSha256;

  std::string serialized;
  llvm::raw_string_ostream os(serialized);
  os << llvm::json::Value(std::move(obj));
  std::cout << serialized << "\n";
}

void emitUpdateTextSummary(const UpdatePlan &plan, std::string_view status,
                           bool checkOnly) {
  std::cout << "nsx update: install_type="
            << installKindToString(plan.install.kind)
            << " current=" << plan.currentVersion
            << " target=" << plan.targetVersion
            << " (" << plan.releaseTag << ")";
  if (!plan.assetName.empty())
    std::cout << " asset=" << plan.assetName;
  std::cout << "\n";

  if (status == "up_to_date") {
    std::cout << "nsx update: already up to date (" << plan.currentVersion
              << ")\n";
  } else if (status == "update_available") {
    if (checkOnly && plan.install.kind == InstallKind::Source) {
      std::cout << "nsx update: newer release available (" << plan.releaseTag
                << "); update your source checkout with 'git pull' and "
                   "rebuild\n";
    } else {
      std::cout << "nsx update: update available (" << plan.currentVersion
                << " -> " << plan.targetVersion << ")\n";
    }
  } else if (status == "updated") {
    std::cout << "nsx update: updated successfully (" << plan.currentVersion
              << " -> " << plan.targetVersion << ")\n";
  }
}

std::string buildReleaseRequestUrl(const UpdateCliOptions &opts) {
  const char *envBase = std::getenv("NSX_UPDATE_API_URL");
  std::string base = (envBase != nullptr && envBase[0] != '\0')
                         ? std::string(envBase)
                         : std::string(kDefaultReleasesApiUrl);
  while (base.size() > 1U && base.back() == '/')
    base.pop_back();
  if (!opts.versionTag.empty())
    return base + "/tags/" + opts.versionTag;
  return base + "/latest";
}

int prepareUpdatePlan(const char *argv0, const UpdateCliOptions &opts,
                      const UpdateTempDir &workDir, UpdatePlan &planOut,
                      std::string &errOut) {
  if (!detectHostPlatform(planOut.platform, errOut))
    return 2;

  SemVer currentSv;
  std::string currentClean;
  if (!parseSemVer(nsx::getNsxVersionString(), currentSv, currentClean)) {
    errOut = "current nsx version '" + std::string(nsx::getNsxVersionString()) +
             "' is not valid SemVer";
    return 2;
  }
  planOut.currentVersion = currentClean;
  planOut.install =
      detectInstallInfo(argv0, opts.installTypeOverride, workDir);
  planOut.explicitVersion = !opts.versionTag.empty();

  std::string reqUrl = buildReleaseRequestUrl(opts);
  fs::path relJsonPath = workDir.path / "release.json";
  if (!fetchUrlToFile(reqUrl, relJsonPath, true, workDir, errOut))
    return 2;

  std::string rawJson;
  if (!nsx::driver::readTextFile(relJsonPath, rawJson, errOut))
    return 2;

  ReleaseInfo rel;
  if (!parseReleaseJson(rawJson, rel, errOut))
    return 2;

  planOut.targetVersion = rel.cleanVersion;
  planOut.releaseTag = rel.tagName;
  int verCmp = compareSemVer(rel.version, currentSv);
  planOut.updateAvailable =
      planOut.explicitVersion ? (verCmp != 0) : (verCmp > 0);

  if (!resolvePlanAssets(rel, planOut, errOut))
    return 2;
  return 0;
}

void emitUpdateOutcome(const UpdatePlan &plan, std::string_view status,
                       bool checkOnly, bool updated, bool jsonOutput,
                       const std::string &assetSha256) {
  if (jsonOutput)
    emitUpdateJsonReport(plan, status, checkOnly, updated, assetSha256);
  else
    emitUpdateTextSummary(plan, status, checkOnly);
}

int executeNonCheckUpgrade(const UpdatePlan &plan, const UpdateTempDir &workDir,
                           const UpdateCliOptions &opts) {
  if (plan.install.kind == InstallKind::Source) {
    std::cerr << "nsx update: cannot self-update a CMake source build "
                 "directory '"
              << plan.install.installPath
              << "'; pull the latest source and rebuild instead\n";
    if (opts.jsonOutput)
      emitUpdateJsonReport(plan, "unsupported_source_build", false, false, "");
    return 1;
  }

  if (!plan.updateAvailable) {
    emitUpdateOutcome(plan, "up_to_date", false, false, opts.jsonOutput, "");
    return 0;
  }

  if (plan.install.kind == InstallKind::Archive &&
      !plan.install.archivePrefixValid) {
    std::cerr << "nsx update: cannot determine archive installation prefix for "
                 "'"
              << plan.install.exePath.string()
              << "' (expected '<prefix>/bin/nsx')\n";
    if (opts.jsonOutput)
      emitUpdateJsonReport(plan, "failed", false, false, "");
    return 1;
  }

  std::string verifiedSha256;
  std::string err;
  int instRc =
      executeInstallUpgrade(plan, workDir, opts.assumeYes, verifiedSha256, err);
  if (instRc != 0) {
    std::cerr << "nsx update: " << err << "\n";
    if (opts.jsonOutput && instRc == 1)
      emitUpdateJsonReport(plan, "failed", false, false, "");
    return instRc;
  }

  emitUpdateOutcome(plan, "updated", false, true, opts.jsonOutput,
                    verifiedSha256);
  return 0;
}

} // namespace

// @req CLI-1.10-001
// @req CLI-1.10-002
// @req CLI-1.10-003
// @req CLI-1.10-004
// @req CLI-3.0-001
// @req CLI-3.0-002
// @req CLI-3.0-003
// @req CLI-3.0-004
int cmdUpdate(const char *argv0, const std::vector<std::string> &args) {
  UpdateCliOptions opts;
  if (!parseUpdateArgs(args, opts))
    return 2;

  UpdateTempDir workDir;
  std::string err;
  if (!workDir.create(err)) {
    std::cerr << "nsx update: " << err << "\n";
    return 2;
  }

  UpdatePlan plan;
  int prepRc = prepareUpdatePlan(argv0, opts, workDir, plan, err);
  if (prepRc != 0) {
    std::cerr << "nsx update: " << err << "\n";
    return prepRc;
  }

  if (opts.checkOnly) {
    std::string_view status =
        plan.updateAvailable ? "update_available" : "up_to_date";
    emitUpdateOutcome(plan, status, true, false, opts.jsonOutput, "");
    return 0;
  }

  return executeNonCheckUpgrade(plan, workDir, opts);
}

} // namespace nsx::cli
