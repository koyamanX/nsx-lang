// SPDX-License-Identifier: Apache-2.0
#include "UpdateCmd.h"

#include "nsx/Driver/SourceDriver.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios> // IWYU pragma: keep
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace nsx::cli {

namespace {

#ifdef _WIN32
constexpr const char *kCurlBin = "curl.exe";
constexpr const char *kNsxBinName = "nsx.exe";
constexpr const char *kTarBin = "tar.exe";
#else
constexpr const char *kCurlBin = "curl";
constexpr const char *kNsxBinName = "nsx";
constexpr const char *kTarBin = "tar";
#endif

int currentPid() {
#ifdef _WIN32
  return _getpid();
#else
  return static_cast<int>(::getpid());
#endif
}

bool skipSudoForTests() {
  const char *val = std::getenv("NSX_UPDATE_NO_SUDO");
  return val != nullptr && std::string_view(val) == "1";
}

bool needsSudoPrivilege() {
#ifdef _WIN32
  return false;
#else
  return ::geteuid() != 0 && !skipSudoForTests();
#endif
}

bool isStdinInteractive() {
#ifdef _WIN32
  return false;
#else
  return ::isatty(STDIN_FILENO) != 0;
#endif
}

bool isSupportedUrlScheme(std::string_view url) {
  return url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0 ||
         url.rfind("file://", 0) == 0;
}

int hexNibble(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

std::string percentDecodePath(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '%' && i + 2U < raw.size()) {
      int hi = hexNibble(raw[i + 1U]);
      int lo = hexNibble(raw[i + 2U]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2U;
        continue;
      }
    }
    out.push_back(raw[i]);
  }
  return out;
}

fs::path fileUrlToLocalPath(std::string_view url) {
  std::string_view rest = url.substr(7);
  if (rest.rfind("localhost/", 0) == 0)
    rest = rest.substr(9);
  std::string decoded = percentDecodePath(rest);
#ifdef _WIN32
  if (decoded.size() >= 3U && decoded[0] == '/' &&
      std::isalpha(static_cast<unsigned char>(decoded[1])) != 0 &&
      decoded[2] == ':') {
    decoded.erase(0, 1);
  }
#endif
  return fs::path(decoded);
}

std::string trimAscii(std::string_view sv) {
  size_t b = 0;
  while (b < sv.size() &&
         std::isspace(static_cast<unsigned char>(sv[b])) != 0) {
    ++b;
  }
  size_t e = sv.size();
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1U])) != 0)
    --e;
  return std::string(sv.substr(b, e - b));
}

bool isValidSha256Hex(std::string_view s) {
  return s.size() == 64U &&
         std::all_of(s.begin(), s.end(),
                     [](char c) { return hexNibble(c) >= 0; });
}

std::string toLowerAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool endsWithSuffix(std::string_view text, std::string_view suffix) {
  return text.size() >= suffix.size() &&
         text.substr(text.size() - suffix.size()) == suffix;
}

int runDirectProgram(const std::string &program,
                     const std::vector<std::string> &args,
                     std::string &errOut) {
  llvm::SmallVector<llvm::StringRef> argv;
  argv.reserve(args.size());
  for (const auto &a : args)
    argv.push_back(a);

  std::string execErr;
  int rc =
      llvm::sys::ExecuteAndWait(program, argv, std::nullopt, {}, 0, 0, &execErr);
  if (rc != 0 && !execErr.empty())
    errOut = execErr;
  return rc;
}

bool wrapWithSudoIfNeeded(std::string &prog, std::vector<std::string> &args,
                          std::string &errOut) {
  if (!needsSudoPrivilege())
    return true;
  auto sudoExe = llvm::sys::findProgramByName("sudo");
  if (!sudoExe) {
    errOut = "root privileges are required; re-run with sudo";
    return false;
  }
  std::vector<std::string> wrapped;
  wrapped.push_back(*sudoExe);
  if (!isStdinInteractive())
    wrapped.emplace_back("-n");
  wrapped.push_back(prog);
  for (size_t i = 1U; i < args.size(); ++i)
    wrapped.push_back(args[i]);
  prog = *sudoExe;
  args = std::move(wrapped);
  return true;
}

void relaxTempPermissionsForPkgMgr(const fs::path &dirPath,
                                   const fs::path &pkgPath) {
#ifndef _WIN32
  std::error_code ec;
  fs::permissions(dirPath,
                  fs::perms::owner_all | fs::perms::group_read |
                      fs::perms::group_exec | fs::perms::others_read |
                      fs::perms::others_exec,
                  fs::perm_options::replace, ec);
  fs::permissions(pkgPath,
                  fs::perms::owner_read | fs::perms::owner_write |
                      fs::perms::group_read | fs::perms::others_read,
                  fs::perm_options::replace, ec);
#else
  (void)dirPath;
  (void)pkgPath;
#endif
}

int installDebPackage(const fs::path &workDir, const fs::path &debPath,
                      bool assumeYes, std::string &errOut) {
  (void)assumeYes;
  relaxTempPermissionsForPkgMgr(workDir, debPath);

  std::string prog;
  std::vector<std::string> args;
  if (auto aptExe = llvm::sys::findProgramByName("apt-get")) {
    prog = *aptExe;
    args = {prog, "install", "-y", "--", debPath.string()};
  } else if (auto dpkgExe = llvm::sys::findProgramByName("dpkg")) {
    prog = *dpkgExe;
    args = {prog, "-i", "--", debPath.string()};
  } else {
    errOut = "neither 'apt-get' nor 'dpkg' was found in PATH";
    return 2;
  }

  if (!wrapWithSudoIfNeeded(prog, args, errOut))
    return 1;

  int rc = runDirectProgram(prog, args, errOut);
  if (rc != 0) {
    if (errOut.empty())
      errOut = "Debian package upgrade command failed (exit " +
               std::to_string(rc) + ")";
    return 1;
  }
  return 0;
}

int installRpmPackage(const fs::path &workDir, const fs::path &rpmPath,
                      bool assumeYes, std::string &errOut) {
  (void)assumeYes;
  relaxTempPermissionsForPkgMgr(workDir, rpmPath);

  std::string prog;
  std::vector<std::string> args;
  if (auto dnfExe = llvm::sys::findProgramByName("dnf")) {
    prog = *dnfExe;
    args = {prog, "upgrade", "-y", rpmPath.string()};
  } else if (auto zypExe = llvm::sys::findProgramByName("zypper")) {
    prog = *zypExe;
    args = {prog, "--non-interactive", "install", rpmPath.string()};
  } else if (auto rpmExe = llvm::sys::findProgramByName("rpm")) {
    prog = *rpmExe;
    args = {prog, "-Uvh", rpmPath.string()};
  } else {
    errOut = "none of 'dnf', 'zypper', or 'rpm' was found in PATH";
    return 2;
  }

  if (!wrapWithSudoIfNeeded(prog, args, errOut))
    return 1;

  int rc = runDirectProgram(prog, args, errOut);
  if (rc != 0) {
    if (errOut.empty())
      errOut = "RPM package upgrade command failed (exit " +
               std::to_string(rc) + ")";
    return 1;
  }
  return 0;
}

int extractArchiveToDir(const fs::path &archivePath, const fs::path &destDir,
                        const std::string &assetName,
                        const UpdateTempDir &workDir, std::string &errOut) {
  std::error_code ec;
  fs::create_directories(destDir, ec);
  if (ec) {
    errOut = "failed creating extraction directory: " + ec.message();
    return 2;
  }

  std::string prog;
  std::vector<std::string> args;
  bool isZip = endsWithSuffix(assetName, ".zip");
  if (isZip) {
    if (auto tarExe = llvm::sys::findProgramByName(kTarBin)) {
      prog = *tarExe;
      args = {prog, "-xf", archivePath.string(), "-C", destDir.string()};
    } else if (auto unzipExe = llvm::sys::findProgramByName("unzip")) {
      prog = *unzipExe;
      args = {prog, "-q", archivePath.string(), "-d", destDir.string()};
#ifdef _WIN32
    } else if (auto psExe = llvm::sys::findProgramByName("powershell.exe")) {
      auto quotePs = [](const std::string &p) {
        std::string q = "'";
        for (char c : p) {
          q.push_back(c);
          if (c == '\'')
            q.push_back('\'');
        }
        q.push_back('\'');
        return q;
      };
      prog = *psExe;
      args = {prog, "-NoProfile", "-NonInteractive", "-Command",
              "Expand-Archive -LiteralPath " + quotePs(archivePath.string()) +
                  " -DestinationPath " + quotePs(destDir.string()) + " -Force"};
#endif
    } else {
      errOut = "no archive extraction tool ('tar' or 'unzip') found in PATH";
      return 2;
    }
  } else {
    auto tarExe = llvm::sys::findProgramByName(kTarBin);
    if (!tarExe) {
      errOut = "'tar' executable not found in PATH";
      return 2;
    }
    prog = *tarExe;
    args = {prog, "-xzf", archivePath.string(), "-C", destDir.string()};
  }

  fs::path outLog = workDir.path / "extract.stdout.log";
  fs::path errLog = workDir.path / "extract.stderr.log";
  int rc = runProcessCapture(prog, args, outLog, errLog, errOut);
  if (rc != 0) {
    std::string detail;
    std::string readErr;
    (void)nsx::driver::readTextFile(errLog, detail, readErr);
    if (!detail.empty())
      errOut = "archive extraction failed: " + trimAscii(detail);
    else if (errOut.empty())
      errOut = "archive extraction failed (exit " + std::to_string(rc) + ")";
    return 1;
  }
  return 0;
}

bool locateExtractedPayloadRoot(const fs::path &extractDir, fs::path &rootOut,
                                std::string &errOut) {
  std::error_code ec;
  if (fs::is_regular_file(extractDir / "bin" / kNsxBinName, ec)) {
    rootOut = extractDir;
    return true;
  }

  fs::path singleDir;
  int dirCount = 0;
  for (const auto &entry : fs::directory_iterator(extractDir, ec)) {
    if (entry.is_directory(ec)) {
      singleDir = entry.path();
      ++dirCount;
    }
  }
  if (ec) {
    errOut = "failed scanning extracted archive: " + ec.message();
    return false;
  }
  if (dirCount == 1 &&
      fs::is_regular_file(singleDir / "bin" / kNsxBinName, ec)) {
    rootOut = singleDir;
    return true;
  }
  errOut = "extracted archive does not contain expected 'bin/" +
           std::string(kNsxBinName) + "' layout";
  return false;
}

bool isDirectoryWritable(const fs::path &dir) {
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec)
    return false;
  fs::path probe =
      dir / (".nsx_update_probe_" + std::to_string(currentPid()) + ".tmp");
  {
    std::ofstream out(probe, std::ios::binary | std::ios::trunc);
    if (!out)
      return false;
    out << "ok";
    if (!out.good())
      return false;
  }
  fs::remove(probe, ec);
  return true;
}

bool installSingleFileAtomic(const fs::path &src, const fs::path &dst,
                             bool isBinary, std::string &errOut) {
  std::error_code ec;
  fs::create_directories(dst.parent_path(), ec);
  if (ec) {
    errOut = "failed creating directory '" + dst.parent_path().string() +
             "': " + ec.message();
    return false;
  }

#ifdef _WIN32
  if (isBinary && fs::exists(dst, ec)) {
    fs::path backup = dst;
    backup += ".old";
    fs::remove(backup, ec);
    ec.clear();
    fs::rename(dst, backup, ec);
    if (ec) {
      errOut = "failed staging existing binary '" + dst.string() +
               "': " + ec.message();
      return false;
    }
    fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      std::error_code rbEc;
      fs::rename(backup, dst, rbEc);
      errOut = "failed copying new binary '" + dst.string() +
               "': " + ec.message();
      return false;
    }
    return true;
  }
  fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
  if (ec) {
    errOut = "failed copying '" + dst.string() + "': " + ec.message();
    return false;
  }
  return true;
#else
  (void)isBinary;
  fs::path staged =
      dst.parent_path() /
      ("." + dst.filename().string() + ".nsx-upd-" +
       std::to_string(currentPid()));
  fs::remove(staged, ec);
  ec.clear();
  fs::copy_file(src, staged, fs::copy_options::overwrite_existing, ec);
  if (ec) {
    errOut = "failed staging '" + dst.string() + "': " + ec.message();
    return false;
  }
  auto srcPerms = fs::status(src, ec).permissions();
  if (!ec)
    fs::permissions(staged, srcPerms, fs::perm_options::replace, ec);
  ec.clear();
  fs::rename(staged, dst, ec);
  if (ec) {
    std::error_code rmEc;
    fs::remove(staged, rmEc);
    errOut = "failed replacing '" + dst.string() + "': " + ec.message();
    return false;
  }
  return true;
#endif
}

bool installSymlinkEntry(const fs::path &src, const fs::path &dst,
                         std::string &errOut) {
  std::error_code ec;
  fs::path target = fs::read_symlink(src, ec);
  if (ec) {
    errOut = "failed reading symlink '" + src.string() + "': " + ec.message();
    return false;
  }
  fs::create_directories(dst.parent_path(), ec);
  if (ec) {
    errOut = "failed creating directory for symlink: " + ec.message();
    return false;
  }
  fs::remove(dst, ec);
  ec.clear();
  fs::create_symlink(target, dst, ec);
  if (ec) {
    errOut = "failed creating symlink '" + dst.string() + "': " + ec.message();
    return false;
  }
  return true;
}

bool copyPayloadTreeIntoPrefix(const fs::path &payloadRoot,
                               const fs::path &prefixDir, std::string &errOut) {
  std::error_code ec;
  for (const auto &entry : fs::recursive_directory_iterator(payloadRoot, ec)) {
    fs::path rel = fs::relative(entry.path(), payloadRoot, ec);
    if (ec) {
      errOut = "failed computing relative payload path: " + ec.message();
      return false;
    }
    fs::path dst = prefixDir / rel;
    if (entry.is_symlink(ec)) {
      if (!installSymlinkEntry(entry.path(), dst, errOut))
        return false;
      continue;
    }
    if (entry.is_directory(ec)) {
      fs::create_directories(dst, ec);
      if (ec) {
        errOut = "failed creating directory '" + dst.string() +
                 "': " + ec.message();
        return false;
      }
      continue;
    }
    if (entry.is_regular_file(ec)) {
      bool isBin = !rel.empty() && (*rel.begin() == "bin");
      if (!installSingleFileAtomic(entry.path(), dst, isBin, errOut))
        return false;
    }
  }
  if (ec) {
    errOut = "failed traversing extracted payload: " + ec.message();
    return false;
  }
  return true;
}

int installArchiveWithSudo(const fs::path &archivePath,
                           const fs::path &prefixDir, bool stripTopComponent,
                           std::string &errOut) {
  auto tarExe = llvm::sys::findProgramByName(kTarBin);
  if (!tarExe) {
    errOut = "'tar' executable not found in PATH";
    return 2;
  }
  std::string prog = *tarExe;
  std::vector<std::string> args = {prog, "-xzf", archivePath.string(), "-C",
                                   prefixDir.string()};
  if (stripTopComponent)
    args.emplace_back("--strip-components=1");

  if (!wrapWithSudoIfNeeded(prog, args, errOut))
    return 1;
  int rc = runDirectProgram(prog, args, errOut);
  if (rc != 0) {
    if (errOut.empty())
      errOut = "elevated archive installation failed (exit " +
               std::to_string(rc) + ")";
    return 1;
  }
  return 0;
}

int installArchivePackage(const UpdatePlan &plan, const fs::path &archivePath,
                          const UpdateTempDir &workDir, std::string &errOut) {
  fs::path extractDir = workDir.path / "extracted";
  int exRc =
      extractArchiveToDir(archivePath, extractDir, plan.assetName, workDir, errOut);
  if (exRc != 0)
    return exRc;

  fs::path payloadRoot;
  if (!locateExtractedPayloadRoot(extractDir, payloadRoot, errOut))
    return 1;

  fs::path prefixDir(plan.install.installPath);
  if (isDirectoryWritable(prefixDir / "bin")) {
    return copyPayloadTreeIntoPrefix(payloadRoot, prefixDir, errOut) ? 0 : 1;
  }

  if (needsSudoPrivilege() && !endsWithSuffix(plan.assetName, ".zip")) {
    bool stripTop = (payloadRoot != extractDir);
    return installArchiveWithSudo(archivePath, prefixDir, stripTop, errOut);
  }

  errOut = "installation prefix '" + prefixDir.string() +
           "' is not writable (re-run with appropriate privileges)";
  return 1;
}

} // namespace

bool UpdateTempDir::create(std::string &errOut) {
  llvm::SmallString<128> buf;
  std::error_code ec =
      llvm::sys::fs::createUniqueDirectory("nsx_update_work", buf);
  if (ec) {
    errOut = "failed creating temporary workspace: " + ec.message();
    return false;
  }
  path = fs::path(std::string(buf.str()));
  return true;
}

UpdateTempDir::~UpdateTempDir() {
  if (!path.empty()) {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
}

int runProcessCapture(const std::string &program,
                      const std::vector<std::string> &args,
                      const fs::path &stdoutFile, const fs::path &stderrFile,
                      std::string &errOut) {
  llvm::SmallVector<llvm::StringRef> argv;
  argv.reserve(args.size());
  for (const auto &a : args)
    argv.push_back(a);

  std::string outPath = stdoutFile.string();
  std::string errPath = stderrFile.string();
  std::array<std::optional<llvm::StringRef>, 3> redirects = {
      std::nullopt, llvm::StringRef(outPath), llvm::StringRef(errPath)};

  std::string execErr;
  int rc = llvm::sys::ExecuteAndWait(program, argv, std::nullopt, redirects, 0,
                                     0, &execErr);
  if (rc < 0 && !execErr.empty())
    errOut = execErr;
  return rc;
}

bool fetchUrlToFile(const std::string &url, const fs::path &dest,
                    bool sendGithubHeaders, const UpdateTempDir &workDir,
                    std::string &errOut) {
  if (!isSupportedUrlScheme(url)) {
    errOut = "unsupported URL scheme: '" + url + "'";
    return false;
  }
  if (url.rfind("file://", 0) == 0) {
    fs::path src = fileUrlToLocalPath(url);
    std::error_code ec;
    if (!fs::is_regular_file(src, ec)) {
      errOut = "local release resource not found: '" + src.string() + "'";
      return false;
    }
    fs::copy_file(src, dest, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      errOut = "failed reading '" + src.string() + "': " + ec.message();
      return false;
    }
    return true;
  }

  auto curlExe = llvm::sys::findProgramByName(kCurlBin);
  if (!curlExe) {
    errOut = "'curl' executable not found in PATH";
    return false;
  }

  std::vector<std::string> args = {
      *curlExe, "-fsSL", "--retry", "2", "--connect-timeout", "15"};
  if (sendGithubHeaders) {
    args.emplace_back("-H");
    args.emplace_back("Accept: application/vnd.github+json");
    args.emplace_back("-H");
    args.emplace_back("User-Agent: nsx-cli");
  }
  args.emplace_back("-o");
  args.push_back(dest.string());
  args.emplace_back("--");
  args.push_back(url);

  fs::path outLog = workDir.path / "curl.stdout.log";
  fs::path errLog = workDir.path / "curl.stderr.log";
  int rc = runProcessCapture(*curlExe, args, outLog, errLog, errOut);
  if (rc != 0) {
    std::string detail;
    std::string readErr;
    (void)nsx::driver::readTextFile(errLog, detail, readErr);
    if (!detail.empty())
      errOut = "download failed for '" + url + "': " + trimAscii(detail);
    else if (errOut.empty())
      errOut = "download failed for '" + url + "' (curl exit " +
               std::to_string(rc) + ")";
    return false;
  }
  return true;
}

bool computeFileSha256Hex(const fs::path &filePath, std::string &hexOut,
                          std::string &errOut) {
  std::ifstream in(filePath, std::ios::binary);
  if (!in) {
    errOut = "failed opening file for SHA-256 verification: '" +
             filePath.string() + "'";
    return false;
  }
  llvm::SHA256 hasher;
  std::array<char, 65536> buf{};
  while (in) {
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    std::streamsize count = in.gcount();
    if (count > 0) {
      hasher.update(llvm::ArrayRef<uint8_t>(
          reinterpret_cast<const uint8_t *>(buf.data()),
          static_cast<size_t>(count)));
    }
  }
  if (in.bad()) {
    errOut = "I/O error while computing SHA-256 for '" + filePath.string() + "'";
    return false;
  }

  static constexpr std::string_view kHex = "0123456789abcdef";
  auto digest = hasher.final();
  hexOut.clear();
  hexOut.reserve(64U);
  for (uint8_t b : digest) {
    hexOut.push_back(kHex[(b >> 4U) & 0x0FU]);
    hexOut.push_back(kHex[b & 0x0FU]);
  }
  return true;
}

bool parseChecksumForAsset(const std::string &text,
                           const std::string &assetName, bool singleAssetFile,
                           std::string &hexOut) {
  size_t pos = 0;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    std::string_view rawLine =
        (nl == std::string::npos)
            ? std::string_view(text).substr(pos)
            : std::string_view(text).substr(pos, nl - pos);
    pos = (nl == std::string::npos) ? text.size() : (nl + 1U);

    std::string line = trimAscii(rawLine);
    if (line.empty() || line[0] == '#')
      continue;

    size_t sp = line.find_first_of(" \t");
    std::string hashTok = (sp == std::string::npos) ? line : line.substr(0, sp);
    if (!isValidSha256Hex(hashTok))
      continue;

    std::string fileTok =
        (sp == std::string::npos) ? "" : trimAscii(line.substr(sp));
    if (!fileTok.empty() && fileTok[0] == '*')
      fileTok.erase(0, 1);
    if (fileTok.rfind("./", 0) == 0)
      fileTok.erase(0, 2);

    if ((fileTok.empty() && singleAssetFile) || fileTok == assetName ||
        fs::path(fileTok).filename().string() == assetName) {
      hexOut = toLowerAscii(hashTok);
      return true;
    }
  }
  return false;
}

// @req CLI-1.10-003
// @req CLI-1.10-004
int executeInstallUpgrade(const UpdatePlan &plan, const UpdateTempDir &workDir,
                          bool assumeYes, std::string &verifiedSha256Out,
                          std::string &errOut) {
  if (plan.checksumUrl.empty()) {
    errOut = "release does not provide SHA-256 checksum for '" +
             plan.assetName + "'";
    return 2;
  }

  fs::path checksumFile = workDir.path / "checksum.txt";
  if (!fetchUrlToFile(plan.checksumUrl, checksumFile, false, workDir, errOut))
    return 2;

  std::string checksumText;
  if (!nsx::driver::readTextFile(checksumFile, checksumText, errOut))
    return 2;

  std::string expectedHex;
  bool isSingleFile = (plan.checksumName != "SHA256SUMS");
  if (!parseChecksumForAsset(checksumText, plan.assetName, isSingleFile,
                             expectedHex)) {
    errOut = "could not find SHA-256 entry for '" + plan.assetName + "' in '" +
             plan.checksumName + "'";
    return 2;
  }

  fs::path pkgFile = workDir.path / plan.assetName;
  if (!fetchUrlToFile(plan.assetUrl, pkgFile, false, workDir, errOut))
    return 2;

  std::string actualHex;
  if (!computeFileSha256Hex(pkgFile, actualHex, errOut))
    return 2;

  if (actualHex != expectedHex) {
    errOut = "SHA-256 checksum mismatch for '" + plan.assetName +
             "' (expected " + expectedHex + ", got " + actualHex + ")";
    return 1;
  }
  verifiedSha256Out = actualHex;

  if (plan.install.kind == InstallKind::Deb)
    return installDebPackage(workDir.path, pkgFile, assumeYes, errOut);
  if (plan.install.kind == InstallKind::Rpm)
    return installRpmPackage(workDir.path, pkgFile, assumeYes, errOut);
  if (plan.install.kind == InstallKind::Archive)
    return installArchivePackage(plan, pkgFile, workDir, errOut);

  errOut = "unsupported installation kind for upgrade";
  return 1;
}

} // namespace nsx::cli
