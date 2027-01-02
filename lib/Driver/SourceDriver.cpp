// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/SourceDriver.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/Parser.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Sema.h"
#include "nsx/Frontend/StructuredIR.h"
#include "nsx/Frontend/Token.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios> // IWYU pragma: keep
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map> // IWYU pragma: keep
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <stdio.h> // NOLINT(modernize-deprecated-headers)
#include <sys/stat.h>
#include <sys/types.h> // IWYU pragma: keep
#include <unistd.h>
#endif

namespace nsx::driver {

using namespace nsx::fe;

namespace {

constexpr bool isAsciiAlpha(unsigned char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

constexpr bool isAsciiIdentContinue(unsigned char ch) {
  return isAsciiAlpha(ch) || (ch >= '0' && ch <= '9') || ch == '_';
}

} // namespace

bool readTextFile(const std::filesystem::path &path, std::string &out,
                  std::string &errOut) {
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) {
    errOut = "cannot read directory as file: " + path.string();
    return false;
  }
  std::ifstream is(path, std::ios::binary);
  if (!is) {
    errOut = "cannot open file for reading: " + path.string();
    return false;
  }
  out.clear();
  std::array<char, 4096> buf{};
  while (is.read(buf.data(), static_cast<std::streamsize>(buf.size())) ||
         is.gcount() > 0) {
    out.append(buf.data(), static_cast<size_t>(is.gcount()));
  }
  if (is.bad() || (is.fail() && !is.eof())) {
    errOut = "failed reading file: " + path.string();
    return false;
  }
  return true;
}

bool writeTextFile(const std::filesystem::path &path, const std::string &content,
                   std::string &errOut) {
  std::ofstream os(path, std::ios::binary | std::ios::trunc);
  if (!os) {
    errOut = "cannot open file for writing: " + path.string();
    return false;
  }
  os.write(content.data(), static_cast<std::streamsize>(content.size()));
  os.flush();
  os.close();
  if (!os) {
    errOut = "failed writing file: " + path.string();
    return false;
  }
  return true;
}

namespace {

constexpr int kMaxAliasSymlinkHops = 40;

bool isNullSinkPath(const std::filesystem::path &raw) {
  if (raw.empty())
    return false;
#ifdef _WIN32
  std::string name = raw.filename().string();
  if (name.size() != 3)
    return false;
  const bool isNulName = (name[0] == 'n' || name[0] == 'N') &&
                         (name[1] == 'u' || name[1] == 'U') &&
                         (name[2] == 'l' || name[2] == 'L');
  if (!isNulName)
    return false;
  std::string parent = raw.parent_path().string();
  return parent.empty() || parent == R"(\\.\)" || parent == "//./";
#else
  if (raw == "/dev/null")
    return true;
  struct stat stP {};
  struct stat stNull {};
  if (::stat(raw.c_str(), &stP) == 0 && ::stat("/dev/null", &stNull) == 0)
    return stP.st_dev == stNull.st_dev && stP.st_ino == stNull.st_ino;
  return false;
#endif
}

bool sameExistingDiskObject(const std::filesystem::path &a,
                            const std::filesystem::path &b) {
#ifndef _WIN32
  struct stat stA {};
  struct stat stB {};
  if (::stat(a.c_str(), &stA) == 0 && ::stat(b.c_str(), &stB) == 0)
    return stA.st_dev == stB.st_dev && stA.st_ino == stB.st_ino;
  return false;
#else
  std::error_code ecA;
  std::error_code ecB;
  if (!std::filesystem::exists(a, ecA) || !std::filesystem::exists(b, ecB))
    return false;
  std::error_code ecEq;
  return std::filesystem::equivalent(a, b, ecEq) && !ecEq;
#endif
}

std::string formatAutoMapRefusal(std::string_view reason,
                                 const std::filesystem::path &mapPath,
                                 bool suggestExplicitFlag) {
  std::string msg = "refusing to overwrite ";
  msg += reason;
  msg += " '";
  msg += mapPath.string();
  msg += "' with auto-derived debug map";
  if (suggestExplicitFlag)
    msg += " (pass --emit-debug-map explicitly to write there)";
  return msg;
}

bool consumeViewPrefix(std::string_view &sv, std::string_view prefix) {
  if (sv.size() < prefix.size() || sv.substr(0, prefix.size()) != prefix)
    return false;
  sv.remove_prefix(prefix.size());
  return true;
}

bool hasNsxDebugMapHeaderTail(std::string_view tail) {
  if (!consumeViewPrefix(tail, ",\"opt_level\":\"O") || tail.empty())
    return false;
  const char level = tail.front();
  if (level != '0' && level != '1' && level != '2')
    return false;
  tail.remove_prefix(1);
  if (!consumeViewPrefix(tail, "\",\"debug\":"))
    return false;
  if (!consumeViewPrefix(tail, "true") && !consumeViewPrefix(tail, "false"))
    return false;
  return consumeViewPrefix(tail, ",\"instances\":[");
}

class DebugMapHeaderScanner {
public:
  bool done() const {
    return state_ == State::Accepted || state_ == State::Rejected;
  }

  void feed(std::string_view chunk) {
    for (char ch : chunk) {
      if (done())
        return;
      step(ch);
    }
  }

  bool finish() {
    if (state_ == State::Tail && hasNsxDebugMapHeaderTail(tail_))
      state_ = State::Accepted;
    return state_ == State::Accepted;
  }

private:
  enum class State { Prefix, ModuleString, Tail, Accepted, Rejected };
  static constexpr std::string_view kPrefix =
      "{\"schema_version\":\"1.0\",\"module\":\"";
  static constexpr size_t kMaxTailBytes = 45U;

  void step(char ch) {
    if (state_ == State::Prefix) {
      if (ch != kPrefix[prefixPos_]) {
        state_ = State::Rejected;
        return;
      }
      if (++prefixPos_ == kPrefix.size())
        state_ = State::ModuleString;
      return;
    }
    if (state_ == State::ModuleString) {
      stepModuleChar(ch);
      return;
    }
    tail_.push_back(ch);
    if (tail_.size() >= kMaxTailBytes) {
      state_ = hasNsxDebugMapHeaderTail(tail_) ? State::Accepted
                                               : State::Rejected;
    }
  }

  void stepModuleChar(char ch) {
    if (escaped_) {
      escaped_ = false;
      if (static_cast<unsigned char>(ch) < 0x20U)
        state_ = State::Rejected;
      return;
    }
    if (ch == '\\') {
      escaped_ = true;
      return;
    }
    if (ch == '"') {
      state_ = State::Tail;
      return;
    }
    if (static_cast<unsigned char>(ch) < 0x20U)
      state_ = State::Rejected;
  }

  State state_ = State::Prefix;
  size_t prefixPos_ = 0;
  bool escaped_ = false;
  std::string tail_;
};

bool hasRelativeParentSymlink(const std::filesystem::path &mapPath) {
  if (!mapPath.is_relative())
    return false;
  std::filesystem::path acc;
  std::error_code ec;
  for (const auto &part : mapPath.parent_path()) {
    if (part.empty() || part == ".")
      continue;
    acc /= part;
    if (part != ".." &&
        std::filesystem::is_symlink(std::filesystem::symlink_status(acc, ec))) {
      return true;
    }
  }
  return false;
}

bool isInvalidAutoMapFilename(const std::filesystem::path &fname) {
  return fname.empty() || fname == "." || fname == "..";
}

#ifdef _WIN32
struct ScopedWinHandle {
  HANDLE h = INVALID_HANDLE_VALUE;
  explicit ScopedWinHandle(HANDLE raw = INVALID_HANDLE_VALUE) : h(raw) {}
  ScopedWinHandle(const ScopedWinHandle &) = delete;
  ScopedWinHandle &operator=(const ScopedWinHandle &) = delete;
  ScopedWinHandle(ScopedWinHandle &&other) noexcept : h(other.h) {
    other.h = INVALID_HANDLE_VALUE;
  }
  ScopedWinHandle &operator=(ScopedWinHandle &&other) noexcept {
    if (this != &other) {
      if (h != INVALID_HANDLE_VALUE)
        (void)::CloseHandle(h);
      h = other.h;
      other.h = INVALID_HANDLE_VALUE;
    }
    return *this;
  }
  ~ScopedWinHandle() {
    if (h != INVALID_HANDLE_VALUE)
      (void)::CloseHandle(h);
  }
};

bool pinRelativeParentDirsWin32(const std::filesystem::path &mapPath,
                                std::vector<ScopedWinHandle> &pinnedOut,
                                std::string &errOut) {
  if (!mapPath.is_relative())
    return true;
  std::filesystem::path acc;
  for (const auto &part : mapPath.parent_path()) {
    if (part.empty() || part == ".")
      continue;
    acc /= part;
    ScopedWinHandle dirH(::CreateFileW(
        acc.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (dirH.h == INVALID_HANDLE_VALUE) {
      errOut = "cannot open directory for '" + mapPath.string() + "'";
      return false;
    }
    BY_HANDLE_FILE_INFORMATION dInfo{};
    if (!::GetFileInformationByHandle(dirH.h, &dInfo)) {
      errOut = "cannot inspect directory for '" + mapPath.string() + "'";
      return false;
    }
    if (part != ".." &&
        (dInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      errOut = formatAutoMapRefusal("symlink", mapPath, true);
      return false;
    }
    if ((dInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      errOut = "cannot open directory for '" + mapPath.string() + "'";
      return false;
    }
    pinnedOut.push_back(std::move(dirH));
  }
  return true;
}

bool validateOpenedAutoMapHandleWin32(HANDLE h,
                                      const std::filesystem::path &mapPath,
                                      std::string &errOut) {
  if (::GetFileType(h) != FILE_TYPE_DISK) {
    errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h, &info)) {
    errOut = "cannot stat file '" + mapPath.string() + "'";
    return false;
  }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    errOut = formatAutoMapRefusal("symlink", mapPath, true);
    return false;
  }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    return false;
  }
  if (info.nNumberOfLinks > 1) {
    errOut = formatAutoMapRefusal("multi-linked file", mapPath, true);
    return false;
  }
  if (info.nNumberOfLinks < 1) {
    errOut = "refusing to write unlinked file '" + mapPath.string() + "'";
    return false;
  }
  return true;
}

bool verifyExistingAutoMapSignatureWin32(HANDLE h,
                                         const std::filesystem::path &mapPath,
                                         std::string &errOut) {
  std::array<char, 4096> buf{};
  DebugMapHeaderScanner scanner;
  while (!scanner.done()) {
    DWORD got = 0;
    if (!::ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got,
                    nullptr)) {
      errOut = "failed reading existing file: " + mapPath.string();
      return false;
    }
    if (got == 0)
      break;
    scanner.feed(std::string_view(buf.data(), static_cast<size_t>(got)));
  }
  if (!scanner.finish()) {
    errOut = formatAutoMapRefusal("existing non-debug-map file", mapPath, true);
    return false;
  }
  return true;
}

bool checkExistingAutoMapFile(const std::filesystem::path &mapPath,
                              std::string &errOut) {
  if (isInvalidAutoMapFilename(mapPath.filename())) {
    errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    return false;
  }
  std::vector<ScopedWinHandle> pinnedDirs;
  if (!pinRelativeParentDirsWin32(mapPath, pinnedDirs, errOut))
    return false;
  ScopedWinHandle fileH(::CreateFileW(
      mapPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
      nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (fileH.h == INVALID_HANDLE_VALUE) {
    DWORD attrs = ::GetFileAttributesW(mapPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      errOut = formatAutoMapRefusal("symlink", mapPath, true);
    } else {
      errOut =
          formatAutoMapRefusal("existing non-debug-map file", mapPath, true);
    }
    return false;
  }
  if (!validateOpenedAutoMapHandleWin32(fileH.h, mapPath, errOut))
    return false;
  return verifyExistingAutoMapSignatureWin32(fileH.h, mapPath, errOut);
}

bool writeNewWin32HandleContent(HANDLE h, const std::string &content,
                                const std::filesystem::path &mapPath,
                                std::string &errOut) {
  size_t offset = 0;
  constexpr size_t kMaxChunk = 1U << 20;
  while (offset < content.size()) {
    const size_t rem = content.size() - offset;
    const auto chunk = static_cast<DWORD>(std::min(rem, kMaxChunk));
    DWORD wrote = 0;
    if (!::WriteFile(h, content.data() + offset, chunk, &wrote, nullptr)) {
      errOut = "failed writing file: " + mapPath.string();
      return false;
    }
    offset += static_cast<size_t>(wrote);
  }
  return true;
}

bool inspectDestinationBeforeStageWin32(const std::filesystem::path &mapPath,
                                        bool &existedOut,
                                        std::string &errOut) {
  existedOut = false;
  ::SetLastError(0);
  ScopedWinHandle existH(::CreateFileW(
      mapPath.c_str(), GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
      nullptr));
  const DWORD openErr = ::GetLastError();
  if (existH.h == INVALID_HANDLE_VALUE) {
    DWORD attrs = ::GetFileAttributesW(mapPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      errOut = formatAutoMapRefusal("symlink", mapPath, true);
      return false;
    }
    if (openErr == ERROR_FILE_NOT_FOUND)
      return true;
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    } else {
      errOut = "cannot open file for writing: " + mapPath.string();
    }
    return false;
  }
  existedOut = true;
  if (!validateOpenedAutoMapHandleWin32(existH.h, mapPath, errOut))
    return false;
  return verifyExistingAutoMapSignatureWin32(existH.h, mapPath, errOut);
}

bool stageNewTempFileWin32(const std::filesystem::path &mapPath,
                           const std::string &content,
                           std::filesystem::path &tmpPathOut,
                           std::string &errOut) {
  const std::filesystem::path dir = mapPath.parent_path();
  const auto pid = static_cast<unsigned long>(::GetCurrentProcessId());
  for (unsigned attempt = 0; attempt < 64U; ++attempt) {
    std::filesystem::path cand =
        dir / (".nsx_dbgmap_tmp." + std::to_string(pid) + "." +
               std::to_string(attempt));
    ::SetLastError(0);
    HANDLE rawH = ::CreateFileW(
        cand.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (rawH == INVALID_HANDLE_VALUE) {
      if (::GetLastError() == ERROR_FILE_EXISTS)
        continue;
      errOut = "cannot open file for writing: " + mapPath.string();
      return false;
    }
    ScopedWinHandle tmpH(rawH);
    if (!writeNewWin32HandleContent(tmpH.h, content, mapPath, errOut)) {
      tmpH = ScopedWinHandle();
      (void)::DeleteFileW(cand.c_str());
      return false;
    }
    HANDLE toClose = tmpH.h;
    tmpH.h = INVALID_HANDLE_VALUE;
    if (!::CloseHandle(toClose)) {
      (void)::DeleteFileW(cand.c_str());
      errOut = "failed closing temporary file: " + mapPath.string();
      return false;
    }
    tmpPathOut = std::move(cand);
    return true;
  }
  errOut = "cannot create temporary file for: " + mapPath.string();
  return false;
}

bool writeAutoDerivedDebugMapFileImpl(const std::filesystem::path &mapPath,
                                      const std::string &content,
                                      std::string &errOut) {
  if (isInvalidAutoMapFilename(mapPath.filename())) {
    errOut = "cannot open file for writing: " + mapPath.string();
    return false;
  }
  std::vector<ScopedWinHandle> pinnedDirs;
  if (!pinRelativeParentDirsWin32(mapPath, pinnedDirs, errOut))
    return false;
  bool existed = false;
  if (!inspectDestinationBeforeStageWin32(mapPath, existed, errOut))
    return false;
  std::filesystem::path tmpPath;
  if (!stageNewTempFileWin32(mapPath, content, tmpPath, errOut))
    return false;
  DWORD attrs = ::GetFileAttributesW(mapPath.c_str());
  if (attrs != INVALID_FILE_ATTRIBUTES &&
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    (void)::DeleteFileW(tmpPath.c_str());
    errOut = formatAutoMapRefusal("symlink", mapPath, true);
    return false;
  }
  // Destination identity and header checks guard non-concurrent single-writer
  // builds; Windows MoveFileExW(MOVEFILE_REPLACE_EXISTING) does not provide
  // kernel-conditional replacement by prior handle identity.
  const DWORD moveFlags = existed ? MOVEFILE_REPLACE_EXISTING : 0;
  if (!::MoveFileExW(tmpPath.c_str(), mapPath.c_str(), moveFlags)) {
    (void)::DeleteFileW(tmpPath.c_str());
    errOut = "failed replacing file: " + mapPath.string();
    return false;
  }
  return true;
}
#else
#ifdef O_PATH
constexpr int kDirTraverseAccessFlag = O_PATH;
#elif defined(O_SEARCH)
constexpr int kDirTraverseAccessFlag = O_SEARCH;
#else
constexpr int kDirTraverseAccessFlag = O_RDONLY;
#endif

struct ScopedPosixFd {
  int fd = -1;
  explicit ScopedPosixFd(int rawFd = -1) : fd(rawFd) {}
  ScopedPosixFd(const ScopedPosixFd &) = delete;
  ScopedPosixFd &operator=(const ScopedPosixFd &) = delete;
  ~ScopedPosixFd() {
    if (fd >= 0)
      (void)::close(fd);
  }
  int release() {
    int out = fd;
    fd = -1;
    return out;
  }
};

bool isNoFollowSymlinkErrno(int errNum) {
#ifdef EFTYPE
  if (errNum == EFTYPE)
    return true;
#endif
  return errNum == ELOOP || errNum == EMLINK;
}

bool isNonRegularOpenErrno(int errNum) {
#ifdef EOPNOTSUPP
  if (errNum == EOPNOTSUPP)
    return true;
#endif
  return errNum == EISDIR || errNum == ENXIO;
}

bool isPosixSymlinkAt(int dirFd, const char *name) {
  struct stat st {};
  return ::fstatat(dirFd, name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
         S_ISLNK(st.st_mode);
}

std::string posixErrnoMessage(int errNum) {
  return std::error_code(errNum, std::generic_category()).message();
}

int openAutoMapParentDirPosix(const std::filesystem::path &mapPath,
                              std::string &errOut) {
  if (mapPath.is_absolute()) {
    std::filesystem::path parent = mapPath.parent_path();
    int fd =
        ::open(parent.c_str(), kDirTraverseAccessFlag | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
      int saved = errno;
      errOut = "cannot open directory for '" + mapPath.string() +
               "': " + posixErrnoMessage(saved);
    }
    return fd;
  }
  ScopedPosixFd cur(
      ::open(".", kDirTraverseAccessFlag | O_DIRECTORY | O_CLOEXEC));
  if (cur.fd < 0) {
    int saved = errno;
    errOut = "cannot open working directory for '" + mapPath.string() +
             "': " + posixErrnoMessage(saved);
    return -1;
  }
  for (const auto &part : mapPath.parent_path()) {
    std::string comp = part.string();
    if (comp.empty() || comp == ".")
      continue;
    int next = ::openat(cur.fd, comp.c_str(),
                        kDirTraverseAccessFlag | O_DIRECTORY | O_NOFOLLOW |
                            O_CLOEXEC);
    if (next < 0) {
      int saved = errno;
      if (isNoFollowSymlinkErrno(saved) ||
          (saved == ENOTDIR && isPosixSymlinkAt(cur.fd, comp.c_str()))) {
        errOut = formatAutoMapRefusal("symlink", mapPath, true);
      } else {
        errOut = "cannot open directory for '" + mapPath.string() +
                 "': " + posixErrnoMessage(saved);
      }
      return -1;
    }
    (void)::close(cur.release());
    cur.fd = next;
  }
  return cur.release();
}

bool validateOpenedAutoMapFdPosix(int fd, const std::filesystem::path &mapPath,
                                  struct stat *statOut, std::string &errOut) {
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    int saved = errno;
    errOut = "cannot stat file '" + mapPath.string() +
             "': " + posixErrnoMessage(saved);
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    return false;
  }
  if (st.st_nlink > 1) {
    errOut = formatAutoMapRefusal("multi-linked file", mapPath, true);
    return false;
  }
  if (st.st_nlink < 1) {
    errOut = "refusing to write unlinked file '" + mapPath.string() + "'";
    return false;
  }
  if (statOut != nullptr)
    *statOut = st;
  return true;
}

void clearPosixNonBlock(int fd) {
  int fl = ::fcntl(fd, F_GETFL);
  if (fl >= 0 && (fl & O_NONBLOCK) != 0)
    (void)::fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
}

bool verifyExistingAutoMapSignaturePosix(int fd,
                                         const std::filesystem::path &mapPath,
                                         std::string &errOut) {
  std::array<char, 4096> buf{};
  DebugMapHeaderScanner scanner;
  while (!scanner.done()) {
    ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR)
        continue;
      errOut = "failed reading existing file: " + mapPath.string();
      return false;
    }
    if (n == 0)
      break;
    scanner.feed(std::string_view(buf.data(), static_cast<size_t>(n)));
  }
  if (!scanner.finish()) {
    errOut = formatAutoMapRefusal("existing non-debug-map file", mapPath, true);
    return false;
  }
  return true;
}

bool checkExistingAutoMapFile(const std::filesystem::path &mapPath,
                              std::string &errOut) {
  std::filesystem::path fname = mapPath.filename();
  if (isInvalidAutoMapFilename(fname)) {
    errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    return false;
  }
  ScopedPosixFd dirFd(openAutoMapParentDirPosix(mapPath, errOut));
  if (dirFd.fd < 0)
    return false;
  std::string base = fname.string();
  const int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
  ScopedPosixFd fd(::openat(dirFd.fd, base.c_str(), flags));
  if (fd.fd < 0) {
    int saved = errno;
    if (isNoFollowSymlinkErrno(saved)) {
      errOut = formatAutoMapRefusal("symlink", mapPath, true);
    } else {
      errOut =
          formatAutoMapRefusal("existing non-debug-map file", mapPath, true);
    }
    return false;
  }
  if (!validateOpenedAutoMapFdPosix(fd.fd, mapPath, nullptr, errOut))
    return false;
  clearPosixNonBlock(fd.fd);
  return verifyExistingAutoMapSignaturePosix(fd.fd, mapPath, errOut);
}

bool inspectDestinationBeforeStagePosix(int dirFd, const char *base,
                                        const std::filesystem::path &mapPath,
                                        bool &existedOut,
                                        struct stat &origStatOut,
                                        std::string &errOut) {
  existedOut = false;
  const int existFlags = O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
  ScopedPosixFd existFd(::openat(dirFd, base, existFlags));
  if (existFd.fd < 0) {
    int saved = errno;
    if (saved == ENOENT)
      return true;
    if (isNoFollowSymlinkErrno(saved))
      errOut = formatAutoMapRefusal("symlink", mapPath, true);
    else if (isNonRegularOpenErrno(saved))
      errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    else
      errOut = "cannot open file for writing: " + mapPath.string();
    return false;
  }
  existedOut = true;
  if (!validateOpenedAutoMapFdPosix(existFd.fd, mapPath, &origStatOut, errOut))
    return false;
  clearPosixNonBlock(existFd.fd);
  return verifyExistingAutoMapSignaturePosix(existFd.fd, mapPath, errOut);
}

bool writeNewPosixFdContent(int fd, const std::string &content,
                            const std::filesystem::path &mapPath,
                            std::string &errOut) {
  size_t offset = 0;
  while (offset < content.size()) {
    ssize_t n =
        ::write(fd, content.data() + offset, content.size() - offset);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      errOut = "failed writing file: " + mapPath.string();
      return false;
    }
    offset += static_cast<size_t>(n);
  }
  return true;
}

bool stageNewTempFilePosix(int dirFd, mode_t modeBits,
                           const std::string &content,
                           const std::filesystem::path &mapPath,
                           std::string &tmpNameOut, std::string &errOut) {
  const auto pid = static_cast<unsigned long>(::getpid());
  const int createFlags =
      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
  for (unsigned attempt = 0; attempt < 64U; ++attempt) {
    std::string cand = ".nsx_dbgmap_tmp." + std::to_string(pid) + "." +
                       std::to_string(attempt);
    int rawFd = ::openat(dirFd, cand.c_str(), createFlags, modeBits);
    if (rawFd < 0) {
      if (errno == EEXIST)
        continue;
      errOut = "cannot open file for writing: " + mapPath.string();
      return false;
    }
    ScopedPosixFd tmpFd(rawFd);
    if (!writeNewPosixFdContent(tmpFd.fd, content, mapPath, errOut)) {
      (void)::close(tmpFd.release());
      (void)::unlinkat(dirFd, cand.c_str(), 0);
      return false;
    }
    if (::close(tmpFd.release()) != 0) {
      (void)::unlinkat(dirFd, cand.c_str(), 0);
      errOut = "failed closing temporary file: " + mapPath.string();
      return false;
    }
    tmpNameOut = std::move(cand);
    return true;
  }
  errOut = "cannot create temporary file for: " + mapPath.string();
  return false;
}

bool verifyExistingInodeUnchangedPosix(int dirFd, const std::string &base,
                                       const struct stat &origStat,
                                       const std::filesystem::path &mapPath,
                                       std::string &errOut) {
  struct stat curSt {};
  if (::fstatat(dirFd, base.c_str(), &curSt, AT_SYMLINK_NOFOLLOW) != 0) {
    errOut = "failed inspecting destination before replacement: " +
             mapPath.string();
    return false;
  }
  if (S_ISLNK(curSt.st_mode)) {
    errOut = formatAutoMapRefusal("symlink", mapPath, true);
    return false;
  }
  if (!S_ISREG(curSt.st_mode)) {
    errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    return false;
  }
  if (curSt.st_nlink > 1) {
    errOut = formatAutoMapRefusal("multi-linked file", mapPath, true);
    return false;
  }
  if (curSt.st_dev != origStat.st_dev || curSt.st_ino != origStat.st_ino) {
    errOut = formatAutoMapRefusal("existing non-debug-map file", mapPath, true);
    return false;
  }
  return true;
}

bool commitAbsentDestinationPosix(int dirFd, const std::string &tmpName,
                                  const std::string &base,
                                  const std::filesystem::path &mapPath,
                                  std::string &errOut) {
  if (::linkat(dirFd, tmpName.c_str(), dirFd, base.c_str(), 0) == 0) {
    (void)::unlinkat(dirFd, tmpName.c_str(), 0);
    return true;
  }
  const int linkErr = errno;
  if (linkErr == EEXIST) {
    struct stat raceSt {};
    if (::fstatat(dirFd, base.c_str(), &raceSt, AT_SYMLINK_NOFOLLOW) == 0) {
      if (S_ISLNK(raceSt.st_mode))
        errOut = formatAutoMapRefusal("symlink", mapPath, true);
      else if (!S_ISREG(raceSt.st_mode))
        errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
      else
        errOut =
            formatAutoMapRefusal("existing non-debug-map file", mapPath, true);
    } else {
      errOut = "failed publishing file: " + mapPath.string();
    }
    return false;
  }
  struct stat chk {};
  if (::fstatat(dirFd, base.c_str(), &chk, AT_SYMLINK_NOFOLLOW) == 0 ||
      errno != ENOENT) {
    errOut = "failed publishing file: " + mapPath.string();
    return false;
  }
  if (::renameat(dirFd, tmpName.c_str(), dirFd, base.c_str()) != 0) {
    errOut = "failed publishing file: " + mapPath.string();
    return false;
  }
  return true;
}

bool writeAutoDerivedDebugMapFileImpl(const std::filesystem::path &mapPath,
                                      const std::string &content,
                                      std::string &errOut) {
  std::filesystem::path fname = mapPath.filename();
  if (isInvalidAutoMapFilename(fname)) {
    errOut = "cannot open file for writing: " + mapPath.string();
    return false;
  }
  ScopedPosixFd dirFd(openAutoMapParentDirPosix(mapPath, errOut));
  if (dirFd.fd < 0)
    return false;
  std::string base = fname.string();
  bool existed = false;
  struct stat origStat {};
  if (!inspectDestinationBeforeStagePosix(dirFd.fd, base.c_str(), mapPath,
                                          existed, origStat, errOut)) {
    return false;
  }
  const mode_t modeBits = existed ? (origStat.st_mode & 0777) : 0666;
  std::string tmpName;
  if (!stageNewTempFilePosix(dirFd.fd, modeBits, content, mapPath, tmpName,
                             errOut)) {
    return false;
  }
  if (!existed) {
    if (!commitAbsentDestinationPosix(dirFd.fd, tmpName, base, mapPath,
                                      errOut)) {
      (void)::unlinkat(dirFd.fd, tmpName.c_str(), 0);
      return false;
    }
    return true;
  }
  // Re-verify the validated inode before atomic renameat; note POSIX renameat
  // is not kernel-conditional on target inode, so non-map protection applies
  // to non-concurrent writers rather than racing external processes.
  if (!verifyExistingInodeUnchangedPosix(dirFd.fd, base, origStat, mapPath,
                                         errOut) ||
      ::renameat(dirFd.fd, tmpName.c_str(), dirFd.fd, base.c_str()) != 0) {
    if (errOut.empty())
      errOut = "failed replacing file: " + mapPath.string();
    (void)::unlinkat(dirFd.fd, tmpName.c_str(), 0);
    return false;
  }
  return true;
}
#endif

} // namespace

std::filesystem::path resolvePathForAliasCheck(std::filesystem::path p,
                                               bool &resolvedOk) {
  resolvedOk = false;
  if (p.empty())
    return {};
  std::error_code ec;
  for (int depth = 0; depth <= kMaxAliasSymlinkHops; ++depth) {
    if (p.is_relative()) {
      p = std::filesystem::absolute(p, ec);
      if (ec)
        return {};
    }
    std::filesystem::path wc = std::filesystem::weakly_canonical(p, ec);
    if (ec)
      return {};
    if (!wc.empty())
      p = std::move(wc);
    else
      p = p.lexically_normal();

    std::filesystem::file_status st = std::filesystem::symlink_status(p, ec);
    if (ec && st.type() != std::filesystem::file_type::not_found)
      return {};
    if (!std::filesystem::is_symlink(st)) {
      resolvedOk = true;
      return p.lexically_normal();
    }
    if (depth == kMaxAliasSymlinkHops)
      return {};
    std::filesystem::path target = std::filesystem::read_symlink(p, ec);
    if (ec)
      return {};
    if (target.is_absolute())
      p = std::move(target);
    else
      p = p.parent_path() / target;
  }
  return {};
}

std::filesystem::path resolvePathForAliasCheck(std::filesystem::path p) {
  bool ok = false;
  return resolvePathForAliasCheck(std::move(p), ok);
}

bool pathsAliasSameFile(const std::filesystem::path &a,
                        const std::filesystem::path &b) {
  if (a.empty() || b.empty())
    return false;
  if (isNullSinkPath(a) || isNullSinkPath(b))
    return false;
  if (sameExistingDiskObject(a, b))
    return true;
  bool okA = false;
  bool okB = false;
  std::filesystem::path ra = resolvePathForAliasCheck(a, okA);
  std::filesystem::path rb = resolvePathForAliasCheck(b, okB);
  if (!okA || !okB)
    return true;
  return ra == rb;
}

static std::string formatArtifactCollisionMsg(std::string_view prefix,
                                       std::string_view artifactLabel,
                                       std::string_view outputPath,
                                       std::string_view mid,
                                       std::string_view candLabel,
                                       std::string_view candPath) {
  std::string msg;
  msg.reserve(prefix.size() + artifactLabel.size() + outputPath.size() +
              mid.size() + candLabel.size() + candPath.size() + 8U);
  msg.append(prefix);
  msg.append(artifactLabel);
  msg.append(" '");
  msg.append(outputPath);
  msg.append(mid);
  if (!candLabel.empty()) {
    msg.append(candLabel);
    msg.append(" '");
    msg.append(candPath);
    msg.push_back('\'');
  }
  return msg;
}

bool checkArtifactNoPathCollisions(
    std::string_view artifactLabel, const std::string &outputPath,
    const std::vector<ArtifactPathEntry> &candidates, std::string &errOut) {
  if (outputPath.empty() || outputPath == "-")
    return true;
  const std::filesystem::path outFsPath(outputPath);
  if (isNullSinkPath(outFsPath))
    return true;
  bool outResolved = false;
  const std::filesystem::path resolvedOut =
      resolvePathForAliasCheck(outFsPath, outResolved);
  if (!outResolved) {
    errOut = formatArtifactCollisionMsg(
        "cannot resolve ", artifactLabel, outputPath,
        "' (symlink chain too deep or unresolvable)", "", "");
    return false;
  }
  for (const auto &cand : candidates) {
    if (cand.path.empty())
      continue;
    const std::filesystem::path candFsPath(cand.path);
    if (isNullSinkPath(candFsPath))
      continue;
    if (sameExistingDiskObject(outFsPath, candFsPath)) {
      errOut = formatArtifactCollisionMsg("", artifactLabel, outputPath,
                                          "' must not alias ", cand.label,
                                          cand.path);
      return false;
    }
    bool candResolved = false;
    const std::filesystem::path resolvedCand =
        resolvePathForAliasCheck(candFsPath, candResolved);
    if (!candResolved) {
      errOut = formatArtifactCollisionMsg(
          "cannot verify ", artifactLabel, outputPath,
          "' against unresolvable ", cand.label, cand.path);
      return false;
    }
    if (resolvedOut == resolvedCand) {
      errOut = formatArtifactCollisionMsg("", artifactLabel, outputPath,
                                          "' must not alias ", cand.label,
                                          cand.path);
      return false;
    }
  }
  return true;
}

bool checkDebugMapNoPathCollisions(
    const std::string &debugMapPath,
    const std::vector<ArtifactPathEntry> &candidates, std::string &errOut) {
  return checkArtifactNoPathCollisions("debug map path", debugMapPath,
                                       candidates, errOut);
}

bool checkAutoDerivedDebugMapDestination(const std::filesystem::path &mapPath,
                                         std::string &errOut) {
  if (mapPath.empty())
    return true;
  if (hasRelativeParentSymlink(mapPath)) {
    errOut = formatAutoMapRefusal("symlink", mapPath, true);
    return false;
  }
  std::error_code ec;
  std::filesystem::file_status st =
      std::filesystem::symlink_status(mapPath, ec);
  if (std::filesystem::is_symlink(st)) {
    errOut = formatAutoMapRefusal("symlink", mapPath, true);
    return false;
  }
  if (!ec && st.type() != std::filesystem::file_type::not_found) {
    if (!std::filesystem::is_regular_file(st)) {
      errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
      return false;
    }
    auto nlink = std::filesystem::hard_link_count(mapPath, ec);
    if (ec || nlink > 1) {
      errOut = formatAutoMapRefusal("multi-linked file", mapPath, true);
      return false;
    }
    return checkExistingAutoMapFile(mapPath, errOut);
  }
  return true;
}

bool writeAutoDerivedDebugMapFile(const std::filesystem::path &mapPath,
                                  const std::string &content,
                                  std::string &errOut) {
  return writeAutoDerivedDebugMapFileImpl(mapPath, content, errOut);
}

std::vector<std::string>
collectExistingReadMemPaths(const ReadMemSnapshotCache &cache) {
  std::vector<std::string> paths;
  for (const auto &kv : cache) {
    if (!kv.second.exists)
      continue;
    size_t nulPos = kv.first.find('\0');
    if (nulPos == std::string::npos)
      continue;
    std::string sourceFile = kv.first.substr(0, nulPos);
    std::string fname = kv.first.substr(nulPos + 1U);
    if (fname.empty())
      continue;
    std::filesystem::path p(fname);
    std::error_code ec;
    if (p.is_relative() && !sourceFile.empty()) {
      std::filesystem::path cand =
          std::filesystem::path(sourceFile).parent_path() / p;
      if (std::filesystem::exists(cand, ec) && !ec)
        p = std::move(cand);
    }
    std::string resolved = p.string();
    if (std::find(paths.begin(), paths.end(), resolved) == paths.end())
      paths.push_back(std::move(resolved));
  }
  std::sort(paths.begin(), paths.end());
  return paths;
}

bool isValidNsxIdentifier(const std::string &s, CompatMode compatMode) {
  if (s.empty())
    return false;
  auto c0 = static_cast<unsigned char>(s[0]);
  if (!isAsciiAlpha(c0))
    return false;
  for (size_t i = 1; i < s.size(); ++i) {
    auto c = static_cast<unsigned char>(s[i]);
    if (!isAsciiIdentContinue(c))
      return false;
  }
  if (s.find("__") != std::string::npos)
    return false;
  return (compatMode == CompatMode::Nsl) ? !isNslReservedWord40(s)
                                         : !isReservedWord271(s);
}

bool isValidNsxIdentifier(const std::string &s) {
  return isValidNsxIdentifier(s, CompatMode::Strict);
}

void unescapeCompatSvKeywords(std::string &svText) {
  static constexpr std::string_view kPrefix = "__nsx_svkw_";
  if (svText.find(kPrefix) == std::string::npos)
    return;
  std::string out;
  out.reserve(svText.size() + 32);
  size_t pos = 0;
  while (pos < svText.size()) {
    size_t hit = svText.find(kPrefix, pos);
    if (hit == std::string::npos) {
      out.append(svText, pos, std::string::npos);
      break;
    }
    const bool boundaryBefore =
        (hit == 0) ||
        !isAsciiIdentContinue(static_cast<unsigned char>(svText[hit - 1]));
    size_t idStart = hit + kPrefix.size();
    size_t idEnd = idStart;
    while (idEnd < svText.size() &&
           isAsciiIdentContinue(static_cast<unsigned char>(svText[idEnd]))) {
      ++idEnd;
    }
    if (!boundaryBefore || idEnd == idStart) {
      out.append(svText, pos, idStart - pos);
      pos = idStart;
      continue;
    }
    out.append(svText, pos, hit - pos);
    out.push_back('\\');
    out.append(svText, idStart, idEnd - idStart);
    const bool nextIsWs =
        idEnd < svText.size() &&
        (svText[idEnd] == ' ' || svText[idEnd] == '\t' ||
         svText[idEnd] == '\r' || svText[idEnd] == '\n');
    if (!nextIsWs)
      out.push_back(' ');
    pos = idEnd;
  }
  svText = std::move(out);
}

void remapPreprocessedLoc(const PreprocessResult &pp, SourceLoc &loc) {
  if (!pp.used || pp.lineOrigins.empty())
    return;
  const int preStartLine = loc.line;
  const int preEndLine = loc.endLine;
  if (preStartLine < 1 ||
      static_cast<size_t>(preStartLine) > pp.lineOrigins.size()) {
    return;
  }
  const auto &orig = pp.lineOrigins[static_cast<size_t>(preStartLine) - 1];
  if (preEndLine > 0) {
    loc.endLine = orig.line;
    if (preEndLine != preStartLine &&
        static_cast<size_t>(preEndLine) <= pp.lineOrigins.size()) {
      const auto &endOrig = pp.lineOrigins[static_cast<size_t>(preEndLine) - 1];
      if (endOrig.file == orig.file && endOrig.line >= orig.line)
        loc.endLine = endOrig.line;
    }
  }
  loc.file = orig.file;
  loc.line = orig.line;
}

namespace {

struct ParseFilesContext {
  DiagnosticEngine &diag;
  std::vector<std::string> &reqIds;
  std::string *ppIoErrOut = nullptr;
  std::vector<std::string> *includedFilesOut = nullptr;
};

void remapPreprocessedFixIt(const PreprocessResult &pp, FixItEdit &edit) {
  SourceLoc range{edit.file, edit.line, edit.column, edit.endLine,
                  edit.endColumn};
  remapPreprocessedLoc(pp, range);
  edit.file = std::move(range.file);
  edit.line = range.line;
  edit.endLine = range.endLine;
}

void appendUniqueIncludedFiles(const std::vector<std::string> &from,
                               std::vector<std::string> *dest) {
  if (dest == nullptr)
    return;
  for (const auto &inc : from) {
    if (std::find(dest->begin(), dest->end(), inc) == dest->end())
      dest->push_back(inc);
  }
}

std::vector<Token>
preprocessAndTokenizeWithContext(const std::string &filename,
                                 const std::string &source,
                                 const PreprocessorOptions &options,
                                 ParseFilesContext ctx) {
  PreprocessorOptions fileOpts = options;
  fileOpts.edition = resolveFileEditionInOpts(filename, options);
  auto pp = preprocessSource(filename, source, fileOpts, ctx.diag, ctx.reqIds);
  appendUniqueIncludedFiles(pp.includedFiles, ctx.includedFilesOut);
  if (pp.hadIoError && ctx.ppIoErrOut != nullptr && ctx.ppIoErrOut->empty())
    *ctx.ppIoErrOut = pp.ioErrorMessage;
  size_t prevDiags = ctx.diag.diags.size();
  auto toks = tokenize(filename, pp.used ? pp.text : source, ctx.diag,
                       ctx.reqIds, fileOpts.compatMode, fileOpts.edition);
  for (size_t di = prevDiags; di < ctx.diag.diags.size(); ++di) {
    remapPreprocessedLoc(pp, ctx.diag.diags[di].loc);
    for (auto &fx : ctx.diag.diags[di].fixits)
      remapPreprocessedFixIt(pp, fx);
  }
  for (auto &tok : toks)
    remapPreprocessedLoc(pp, tok.loc);
  return toks;
}

} // namespace

std::vector<Token>
preprocessAndTokenizeSource(const std::string &filename,
                            const std::string &source,
                            const PreprocessorOptions &options,
                            DiagnosticEngine &diag,
                            std::vector<std::string> &reqIds,
                            std::string *ppIoErrOut) {
  return preprocessAndTokenizeWithContext(
      filename, source, options, {diag, reqIds, ppIoErrOut, nullptr});
}

SourceUnitAST
parseSingleSourceSyntax(const std::string &filename, const std::string &source,
                        const PreprocessorOptions &options,
                        DiagnosticEngine &diag,
                        std::vector<std::string> &reqIds) {
  std::vector<std::string> included;
  auto toks = preprocessAndTokenizeWithContext(
      filename, source, options, {diag, reqIds, nullptr, &included});
  if (diag.hasError)
    return {};
  SourceUnitAST ast = parseSourceUnit(
      toks, diag, reqIds, options.compatMode,
      resolveFileEditionInOpts(filename, options));
  std::string filePkg = resolveFilePackageInOpts(filename, options);
  if (!filePkg.empty())
    tagSourceUnitPackage(ast, filePkg, /*implicitPubForV10=*/true);
  ast.includedFiles = std::move(included);
  return ast;
}

namespace {

bool parseSourceFilesImpl(const std::vector<std::string> &inputFiles,
                          const PreprocessorOptions &options,
                          ParseFilesContext ctx, SourceUnitAST &astOut,
                          std::string &ioErrOut) {
  if (inputFiles.empty()) {
    ioErrOut = "no input files";
    return false;
  }
  std::vector<std::string> included;
  std::vector<std::string> *externalInc = ctx.includedFilesOut;
  ctx.includedFilesOut = &included;

  struct TokenRun {
    LanguageEdition edition = LanguageEdition::V1_0;
    std::string pkg;
    std::string lastFile;
    std::vector<Token> tokens;
  };
  std::vector<TokenRun> runs;
  bool hasPackages =
      !options.filePackages.empty() || !options.defaultPackageName.empty();
  for (const auto &inFile : inputFiles) {
    std::string text;
    if (!readTextFile(inFile, text, ioErrOut))
      return false;
    LanguageEdition fileEd = resolveFileEditionInOpts(inFile, options);
    std::string filePkg = resolveFilePackageInOpts(inFile, options);
    auto fileToks = preprocessAndTokenizeWithContext(inFile, text, options, ctx);
    if (!fileToks.empty() && fileToks.back().kind == TokKind::Eof)
      fileToks.pop_back();
    bool separateRun = runs.empty() || runs.back().edition != fileEd ||
                       runs.back().pkg != filePkg ||
                       (hasPackages && fileEd == LanguageEdition::V1_1);
    if (separateRun)
      runs.push_back(TokenRun{fileEd, filePkg, inFile, {}});
    runs.back().lastFile = inFile;
    for (auto &tok : fileToks)
      runs.back().tokens.push_back(std::move(tok));
  }
  if (runs.size() == 1U) {
    runs[0].tokens.push_back(
        Token{TokKind::Eof, "", {runs[0].lastFile, 1, 1}});
    astOut = parseSourceUnit(runs[0].tokens, ctx.diag, ctx.reqIds,
                             options.compatMode, runs[0].edition);
    if (!runs[0].pkg.empty())
      tagSourceUnitPackage(astOut, runs[0].pkg, /*implicitPubForV10=*/true);
  } else {
    // @req CLI-1.1-005
    astOut = SourceUnitAST{};
    astOut.edition = LanguageEdition::V1_0;
    for (auto &run : runs) {
      run.tokens.push_back(Token{TokKind::Eof, "", {run.lastFile, 1, 1}});
      SourceUnitAST part = parseSourceUnit(run.tokens, ctx.diag, ctx.reqIds,
                                           options.compatMode, run.edition);
      tagSourceUnitPackage(part, run.pkg, /*implicitPubForV10=*/true);
      mergeSourceUnitInto(astOut, std::move(part));
    }
  }
  appendUniqueIncludedFiles(included, externalInc);
  astOut.includedFiles = std::move(included);
  return true;
}

} // namespace

bool parseSourceFiles(const std::vector<std::string> &inputFiles,
                      const PreprocessorOptions &options,
                      DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds,
                      SourceUnitAST &astOut,
                      std::string &ioErrOut) {
  return parseSourceFilesImpl(inputFiles, options,
                              {diag, reqIds, nullptr, nullptr}, astOut,
                              ioErrOut);
}

bool parseSourceFiles(const std::vector<std::string> &inputFiles,
                      const PreprocessorOptions &options,
                      DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds,
                      ParsedSourcesOutput &out) {
  out = ParsedSourcesOutput{};
  return parseSourceFilesImpl(inputFiles, options,
                              {diag, reqIds, nullptr, &out.includedFiles},
                              out.ast, out.ioError);
}

bool preprocessFilesToBundle(const std::vector<std::string> &inputFiles,
                             const PreprocessorOptions &options,
                             DiagnosticEngine &diag,
                             std::vector<std::string> &reqIds,
                             PreprocessBundleOutput &out) {
  out = PreprocessBundleOutput{};
  for (const auto &inFile : inputFiles) {
    std::string text;
    if (!readTextFile(inFile, text, out.ioError))
      return false;
    auto pp = preprocessSource(inFile, text, options, diag, reqIds);
    appendUniqueIncludedFiles(pp.includedFiles, &out.includedFiles);
    out.bundle += pp.text;
  }
  return true;
}

bool preprocessFilesToBundle(const std::vector<std::string> &inputFiles,
                             const PreprocessorOptions &options,
                             DiagnosticEngine &diag,
                             std::vector<std::string> &reqIds,
                             std::string &bundleOut,
                             std::string &ioErrOut) {
  PreprocessBundleOutput out;
  bool ok = preprocessFilesToBundle(inputFiles, options, diag, reqIds, out);
  bundleOut = std::move(out.bundle);
  ioErrOut = std::move(out.ioError);
  return ok;
}

void collectIncludedFilesBestEffort(
    const std::vector<std::string> &inputFiles,
    const PreprocessorOptions &options,
    std::vector<std::string> &includedFilesOut) {
  for (const auto &inFile : inputFiles) {
    std::string text;
    std::string ignoredErr;
    if (!readTextFile(inFile, text, ignoredErr))
      continue;
    DiagnosticEngine scratchDiag;
    std::vector<std::string> scratchReqs;
    auto pp =
        preprocessSource(inFile, text, options, scratchDiag, scratchReqs);
    appendUniqueIncludedFiles(pp.includedFiles, &includedFilesOut);
  }
}

namespace {

bool applyEnumOrIdentSetting(std::string_view key, std::string_view value,
                             FrontendCompileOptions &opts) {
  if (key == "clock-edge" || key == "clock_edge" || key == "clockEdge") {
    if (value == "rising") {
      opts.config.clockEdge = ClockEdge::Rising;
      opts.usedClockResetFlag = true;
      return true;
    }
    if (value == "falling") {
      opts.config.clockEdge = ClockEdge::Falling;
      opts.usedClockResetFlag = true;
      return true;
    }
    return false;
  }
  if (key == "reset-polarity" || key == "reset_polarity" ||
      key == "resetPolarity") {
    if (value == "active-high") {
      opts.config.resetPolarity = ResetPolarity::ActiveHigh;
      opts.usedClockResetFlag = true;
      opts.usedResetPolarityFlag = true;
      return true;
    }
    if (value == "active-low") {
      opts.config.resetPolarity = ResetPolarity::ActiveLow;
      opts.usedClockResetFlag = true;
      opts.usedResetPolarityFlag = true;
      return true;
    }
    return false;
  }
  if (key == "reset-mode" || key == "reset_mode" || key == "resetMode") {
    if (value == "async") {
      opts.config.resetMode = ResetMode::Async;
      opts.usedClockResetFlag = true;
      return true;
    }
    if (value == "sync") {
      opts.config.resetMode = ResetMode::Sync;
      opts.usedClockResetFlag = true;
      return true;
    }
    return false;
  }
  return false;
}

bool applyEditionOrCompatSetting(std::string_view key, std::string_view value,
                                 FrontendCompileOptions &opts) {
  if (key == "compat" && (value == "strict" || value == "nsl")) {
    CompatMode mode = (value == "nsl") ? CompatMode::Nsl : CompatMode::Strict;
    opts.config.compatMode = mode;
    opts.ppOpts.compatMode = mode;
    opts.usedCompatFlag = true;
    return true;
  }
  if (key == "edition" && (value == "1.0" || value == "1.1")) {
    LanguageEdition ed =
        (value == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
    opts.config.edition = ed;
    opts.ppOpts.edition = ed;
    opts.usedEditionFlag = true;
    return true;
  }
  return false;
}

bool applyModeOrNameSetting(std::string_view key, std::string_view value,
                            FrontendCompileOptions &opts) {
  if (key == "target") {
    if (value != "synth" && value != "sim")
      return false;
    opts.config.target =
        (value == "synth") ? CompileTarget::Synth : CompileTarget::Sim;
    opts.usedTargetFlag = true;
    return true;
  }
  if (key == "compat" || key == "edition")
    return applyEditionOrCompatSetting(key, value, opts);
  if (key == "clock-name" || key == "clock_name" || key == "clockName") {
    std::string nm(value);
    if (!isValidNsxIdentifier(nm))
      return false;
    opts.config.clockName = std::move(nm);
    opts.usedClockResetFlag = true;
    opts.usedCustomClkRstNames = true;
    return true;
  }
  if (key == "reset-name" || key == "reset_name" || key == "resetName") {
    std::string nm(value);
    if (!isValidNsxIdentifier(nm))
      return false;
    opts.config.resetName = std::move(nm);
    opts.usedClockResetFlag = true;
    opts.usedCustomClkRstNames = true;
    return true;
  }
  if (key == "top") {
    opts.topName = std::string(value);
    return true;
  }
  return false;
}

bool applyOptOrDebugSetting(std::string_view key, std::string_view value,
                            FrontendCompileOptions &opts) {
  if (key == "opt-level" || key == "opt_level" || key == "optLevel" ||
      key == "O") {
    if (value == "0" || value == "O0") {
      opts.config.optLevel = OptLevel::O0;
      opts.usedOptOrDebugFlag = true;
      return true;
    }
    if (value == "1" || value == "O1") {
      opts.config.optLevel = OptLevel::O1;
      opts.usedOptOrDebugFlag = true;
      return true;
    }
    if (value == "2" || value == "O2") {
      opts.config.optLevel = OptLevel::O2;
      opts.usedOptOrDebugFlag = true;
      return true;
    }
    return false;
  }
  if (key == "debug") {
    if (value == "true" || value == "1") {
      opts.config.debugMode = true;
      opts.config.optLevel = OptLevel::O0;
      opts.usedOptOrDebugFlag = true;
      return true;
    }
    if (value == "false" || value == "0") {
      opts.config.debugMode = false;
      opts.usedOptOrDebugFlag = true;
      return true;
    }
    return false;
  }
  return false;
}

} // namespace

// @req CLI-2.0-012
bool applyOptOrDebugFlag(std::string_view arg, CompileConfig &cfg) {
  if (arg == "-O0") {
    cfg.optLevel = OptLevel::O0;
    return true;
  }
  if (arg == "-O1") {
    cfg.optLevel = OptLevel::O1;
    return true;
  }
  if (arg == "-O2") {
    cfg.optLevel = OptLevel::O2;
    return true;
  }
  if (arg == "--debug") {
    cfg.optLevel = OptLevel::O0;
    cfg.debugMode = true;
    return true;
  }
  return false;
}

// @req CLI-3.0-002
bool isInvalidOptimizationFlag(std::string_view arg) {
  return arg.size() >= 2 && arg[0] == '-' && arg[1] == 'O' && arg != "-O0" &&
         arg != "-O1" && arg != "-O2";
}

// @req CLI-2.0-012
std::string defaultDebugMapPathForOutput(const std::string &outputPath) {
  if (outputPath.empty())
    return {};
  std::filesystem::path p(outputPath);
  p.replace_extension(".debug.json");
  return p.string();
}

bool applyFrontendSetting(std::string_view key, std::string_view value,
                          FrontendCompileOptions &opts, std::string &errOut) {
  if (applyEnumOrIdentSetting(key, value, opts) ||
      applyModeOrNameSetting(key, value, opts) ||
      applyOptOrDebugSetting(key, value, opts)) {
    return true;
  }
  errOut = "invalid frontend option '";
  errOut += key;
  errOut += "' value '";
  errOut += value;
  errOut += "'";
  return false;
}

void recordFrontendCliReqIds(const FrontendCompileOptions &opts,
                             size_t inputFileCount,
                             std::vector<std::string> &reqIds) {
  // @req CLI-2.0-001
  // @req NSX-0.1-001
  // @req NSX-1.2-024
  reqIds.emplace_back("NSX-0.1-001");
  reqIds.emplace_back("CLI-2.0-001");
  if (!opts.ppOpts.includeDirs.empty() || !opts.ppOpts.defines.empty() ||
      !opts.ppOpts.undefs.empty())
    reqIds.emplace_back("CLI-2.0-005");
  if (opts.usedTargetFlag || opts.config.target == CompileTarget::Synth)
    reqIds.emplace_back("CLI-2.0-007");
  // @req CLI-2.0-011
  if (opts.usedCompatFlag || opts.config.compatMode == CompatMode::Strict)
    reqIds.emplace_back("CLI-2.0-011");
  // @req CLI-2.0-013
  if (opts.usedEditionFlag || opts.config.edition == LanguageEdition::V1_1 ||
      !opts.ppOpts.fileEditions.empty()) {
    reqIds.emplace_back("CLI-2.0-013");
  }
  // @req CLI-1.1-005
  if (!opts.ppOpts.fileEditions.empty())
    reqIds.emplace_back("CLI-1.1-005");
  if (opts.usedClockResetFlag) {
    reqIds.emplace_back("CLI-2.0-008");
    reqIds.emplace_back("NSX-6.1-013");
  }
  if (opts.usedResetPolarityFlag)
    reqIds.emplace_back("NSX-6.1-006");
  if (opts.usedCustomClkRstNames)
    reqIds.emplace_back("NSX-6.1-003");
  // @req NSX-6.4-004
  if (opts.config.clockEdge == ClockEdge::Rising)
    reqIds.emplace_back("NSX-6.4-004");
  // @req NSX-6.4-005
  if (opts.config.resetPolarity == ResetPolarity::ActiveHigh)
    reqIds.emplace_back("NSX-6.4-005");
  if (opts.usedEmitFlag)
    reqIds.emplace_back("CLI-2.0-009");
  // @req CLI-2.0-012
  if (opts.usedOptOrDebugFlag || !opts.config.emitDebugMapPath.empty())
    reqIds.emplace_back("CLI-2.0-012");
  if (inputFileCount > 1)
    reqIds.emplace_back("NSX-1.2-024");
}

void addPreprocessorDefineSpec(PreprocessorOptions &ppOpts,
                               const std::string &spec) {
  size_t eq = spec.find('=');
  if (eq == std::string::npos)
    ppOpts.defines.emplace_back(spec, "1");
  else
    ppOpts.defines.emplace_back(spec.substr(0, eq), spec.substr(eq + 1));
}

bool hasPreprocOrLexError(const DiagnosticEngine &diag) {
  return std::any_of(diag.diags.begin(), diag.diags.end(),
                     [](const Diagnostic &d) {
                       return d.severity == DiagnosticSeverity::Error &&
                              (d.stage == "preprocess" || d.stage == "lex");
                     });
}

const CoreModule *selectTargetCoreModule(const CoreProgram &prog,
                                         const std::string &topName) {
  if (prog.modules.empty())
    return nullptr;
  if (topName.empty())
    return &prog.modules.back();
  const CoreModule *selected = nullptr;
  for (const auto &m : prog.modules) {
    if (m.name == topName)
      selected = &m;
  }
  return selected;
}

namespace {

void markReachableStructuredModules(
    const std::string &name,
    const std::unordered_map<std::string, const StructuredModule *> &byName,
    std::unordered_set<std::string> &keep) {
  if (!keep.insert(name).second)
    return;
  auto it = byName.find(name);
  if (it == byName.end())
    return;
  for (const auto &inst : it->second->instances)
    markReachableStructuredModules(inst.targetModuleName, byName, keep);
}

void filterSynthStructuredModules(StructuredProgram &sp) {
  std::unordered_map<std::string, const StructuredModule *> byName;
  std::unordered_set<std::string> instantiatedBySynth;
  for (const auto &m : sp.modules) {
    byName[m.specializedName] = &m;
    if (!m.isSimulation) {
      for (const auto &inst : m.instances)
        instantiatedBySynth.insert(inst.targetModuleName);
    }
  }
  std::unordered_set<std::string> keep;
  for (const auto &m : sp.modules) {
    if (!m.isSimulation && instantiatedBySynth.count(m.specializedName) == 0)
      markReachableStructuredModules(m.specializedName, byName, keep);
  }
  std::vector<StructuredModule> filtered;
  filtered.reserve(sp.modules.size());
  for (auto &m : sp.modules) {
    if (keep.count(m.specializedName) > 0)
      filtered.push_back(std::move(m));
  }
  sp.modules = std::move(filtered);
}

void finalizeStructuredProgramResult(const FrontendCompileOptions &opts,
                                     FrontendCompileResult &res) {
  auto &sp = res.structuredProgram;
  if (res.diag.hasError || sp.modules.empty()) {
    if (res.diag.hasError)
      sp = StructuredProgram{};
    return;
  }
  if (!opts.checkOnly && opts.config.target == CompileTarget::Synth)
    filterSynthStructuredModules(sp);

  std::string targetTop = sp.topModule;
  if (!opts.topName.empty())
    targetTop = opts.topName;
  else if (res.selectedModule != nullptr)
    targetTop = res.selectedModule->name;

  std::string chosenTop;
  for (const auto &m : sp.modules) {
    if (m.specializedName == targetTop || m.baseModuleName == targetTop)
      chosenTop = m.specializedName;
  }
  if (chosenTop.empty() && !sp.modules.empty())
    chosenTop = sp.modules.back().specializedName;
  sp.topModule = std::move(chosenTop);
  for (auto &m : sp.modules)
    m.isTop = (m.specializedName == sp.topModule);
}

} // namespace

void finalizeFrontendProgram(const FrontendCompileOptions &opts,
                             const std::string &primaryFile,
                             size_t astModuleCount,
                             FrontendCompileResult &res) {
  if (!res.diag.hasError && !opts.checkOnly &&
      opts.config.target == CompileTarget::Synth) {
    // @req NSX-1.2-022
    // @req NSX-6.3-001
    // @req NSX-6.3-003
    bool topWasSim = false;
    bool filteredAnySim = false;
    std::vector<CoreModule> kept;
    kept.reserve(res.program.modules.size());
    for (auto &m : res.program.modules) {
      if (m.isSimulation) {
        filteredAnySim = true;
        if (!opts.topName.empty() && m.name == opts.topName)
          topWasSim = true;
        continue;
      }
      kept.push_back(std::move(m));
    }
    if (filteredAnySim) {
      res.reqIds.emplace_back("NSX-1.2-022");
      res.reqIds.emplace_back("NSX-6.3-001");
      res.reqIds.emplace_back("NSX-6.3-003");
    }
    res.program.modules = std::move(kept);
    if (!opts.topName.empty() && topWasSim) {
      res.diag.error("E5001", "sema", {primaryFile, 1, 1},
                     "top module '" + opts.topName +
                         "' is declared 'simulation' and excluded under "
                         "'--target synth' (use '--target sim')");
    } else if (res.program.modules.empty() && astModuleCount > 0) {
      res.diag.error(
          "E5001", "sema", {primaryFile, 1, 1},
          "no synthesizable modules to emit under '--target synth' (use "
          "'--target sim')");
    }
  }
  if (!res.diag.hasError && !opts.topName.empty() &&
      selectTargetCoreModule(res.program, opts.topName) == nullptr) {
    res.diag.error("E4021", "sema", {primaryFile, 1, 1},
                   "top module '" + opts.topName + "' not found");
  }
  if (!res.diag.hasError)
    res.selectedModule = selectTargetCoreModule(res.program, opts.topName);
  if (opts.buildStructuredIR)
    finalizeStructuredProgramResult(opts, res);
}

FrontendCompileResult
compileSourceToCoreIR(const std::string &filename, const std::string &source,
                      const FrontendCompileOptions &opts) {
  FrontendCompileResult res;
  if (opts.recordCliReqIds)
    recordFrontendCliReqIds(opts, 1, res.reqIds);
  auto toks = preprocessAndTokenizeWithContext(
      filename, source, opts.ppOpts,
      {res.diag, res.reqIds, nullptr, &res.includedFiles});
  SourceUnitAST ast =
      res.diag.hasError
          ? SourceUnitAST{}
          : parseSourceUnit(toks, res.diag, res.reqIds, opts.ppOpts.compatMode,
                            opts.ppOpts.edition);
  ast.includedFiles = res.includedFiles;
  ReadMemSnapshotCache localReadMemCache;
  CompileConfig elabCfg = opts.config;
  if (elabCfg.readMemCache == nullptr)
    elabCfg.readMemCache = &localReadMemCache;
  SemanticIndex *idxPtr = opts.buildSemanticIndex ? &res.index : nullptr;
  StructuredProgram *structPtr = nullptr;
  if (opts.buildStructuredIR) {
    res.structuredProgram.topModule = opts.topName;
    structPtr = &res.structuredProgram;
  }
  if (!hasPreprocOrLexError(res.diag)) {
    res.program = elaborateAndCheck(ast, elabCfg, res.diag, res.reqIds, idxPtr,
                                    structPtr);
  }
  res.readMemFiles = collectExistingReadMemPaths(*elabCfg.readMemCache);
  finalizeFrontendProgram(opts, filename, ast.modules.size(), res);
  res.ast = std::move(ast);
  return res;
}

bool compileFilesToCoreIR(const std::vector<std::string> &inputFiles,
                          const FrontendCompileOptions &opts,
                          FrontendCompileResult &out, std::string &ioErrOut) {
  out = FrontendCompileResult{};
  if (opts.recordCliReqIds)
    recordFrontendCliReqIds(opts, inputFiles.size(), out.reqIds);
  SourceUnitAST ast;
  std::string ppIoErr;
  if (!parseSourceFilesImpl(inputFiles, opts.ppOpts,
                            {out.diag, out.reqIds, &ppIoErr,
                             &out.includedFiles},
                            ast, ioErrOut)) {
    return false;
  }
  out.includedFiles = ast.includedFiles;
  if (!ppIoErr.empty()) {
    out.hadPreprocessIoError = true;
    out.preprocessIoError = std::move(ppIoErr);
  }
  ReadMemSnapshotCache localReadMemCache;
  CompileConfig elabCfg = opts.config;
  if (elabCfg.readMemCache == nullptr)
    elabCfg.readMemCache = &localReadMemCache;
  SemanticIndex *idxPtr = opts.buildSemanticIndex ? &out.index : nullptr;
  StructuredProgram *structPtr = nullptr;
  if (opts.buildStructuredIR) {
    out.structuredProgram.topModule = opts.topName;
    structPtr = &out.structuredProgram;
  }
  if (!hasPreprocOrLexError(out.diag)) {
    out.program = elaborateAndCheck(ast, elabCfg, out.diag, out.reqIds, idxPtr,
                                    structPtr);
  }
  out.readMemFiles = collectExistingReadMemPaths(*elabCfg.readMemCache);
  finalizeFrontendProgram(opts, inputFiles.front(), ast.modules.size(), out);
  out.ast = std::move(ast);
  return true;
}

namespace {

bool tryExpandSymlinkStep(const std::filesystem::path &cand,
                          std::filesystem::path &cur,
                          std::vector<std::filesystem::path> &stack,
                          unsigned &hops) {
  if (hops >= 40U)
    return false;
  std::error_code ec;
  auto st = std::filesystem::symlink_status(cand, ec);
  if (ec || !std::filesystem::is_symlink(st))
    return false;
  auto target = std::filesystem::read_symlink(cand, ec);
  if (ec)
    return false;
  ++hops;
  if (target.is_absolute())
    cur.clear();
  std::vector<std::filesystem::path> parts(target.begin(), target.end());
  for (auto it = parts.rbegin(); it != parts.rend(); ++it)
    stack.push_back(*it);
  return true;
}

std::filesystem::path resolveOutputTargetPath(const std::filesystem::path &p) {
  std::error_code ec;
  std::filesystem::path absPath = std::filesystem::absolute(p, ec);
  if (ec)
    absPath = p;
  std::vector<std::filesystem::path> initParts(absPath.begin(), absPath.end());
  std::vector<std::filesystem::path> stack(initParts.rbegin(),
                                           initParts.rend());
  std::filesystem::path cur;
  unsigned hops = 0;
  while (!stack.empty()) {
    std::filesystem::path comp = std::move(stack.back());
    stack.pop_back();
    if (comp.empty() || comp == ".")
      continue;
    if (comp == comp.root_name() || comp == comp.root_directory()) {
      cur /= comp;
      continue;
    }
    if (comp == "..") {
      if (cur.has_relative_path())
        cur = cur.parent_path();
      continue;
    }
    std::filesystem::path cand = cur / comp;
    if (!tryExpandSymlinkStep(cand, cur, stack, hops))
      cur = std::move(cand);
  }
  return cur.lexically_normal();
}

#ifdef _WIN32
bool equalsAsciiCaseInsensitive(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] + 32) : a[i];
    char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] + 32) : b[i];
    if (ca != cb)
      return false;
  }
  return true;
}
#endif

bool isDiscardDevicePath(const std::string &rawPath,
                         const std::filesystem::path &resolved) {
#ifdef _WIN32
  (void)resolved;
  return equalsAsciiCaseInsensitive(rawPath, "nul") ||
         equalsAsciiCaseInsensitive(rawPath, "\\\\.\\nul") ||
         equalsAsciiCaseInsensitive(rawPath, "//./nul");
#else
  if (rawPath == "/dev/null" || resolved == std::filesystem::path("/dev/null"))
    return true;
  std::error_code ec;
  if (std::filesystem::exists(rawPath, ec) && !ec) {
    std::error_code eqEc;
    if (std::filesystem::equivalent(rawPath, "/dev/null", eqEc) && !eqEc)
      return true;
  }
  return false;
#endif
}

bool outputPathsCollide(const OutputDestinationSpec &a,
                        const OutputDestinationSpec &b) {
  bool aStdout = (a.path == "-" && a.dashIsStdout);
  bool bStdout = (b.path == "-" && b.dashIsStdout);
  if (aStdout || bStdout)
    return aStdout && bStdout;

  std::filesystem::path pa(a.path);
  std::filesystem::path pb(b.path);
  std::filesystem::path resolvedA = resolveOutputTargetPath(pa);
  std::filesystem::path resolvedB = resolveOutputTargetPath(pb);
  if (isDiscardDevicePath(a.path, resolvedA) ||
      isDiscardDevicePath(b.path, resolvedB)) {
    return false;
  }
  std::error_code ecA;
  std::error_code ecB;
  if (std::filesystem::exists(pa, ecA) && !ecA &&
      std::filesystem::exists(pb, ecB) && !ecB) {
    std::error_code eqEc;
    if (std::filesystem::equivalent(pa, pb, eqEc) && !eqEc)
      return true;
  }
  return resolvedA == resolvedB;
}

} // namespace

bool validateDistinctOutputPaths(
    const std::vector<OutputDestinationSpec> &specs, std::string &errOut) {
  for (size_t i = 0; i < specs.size(); ++i) {
    if (specs[i].path.empty())
      continue;
    for (size_t j = i + 1U; j < specs.size(); ++j) {
      if (specs[j].path.empty())
        continue;
      if (outputPathsCollide(specs[i], specs[j])) {
        errOut = std::string("conflicting output destination '") +
                 specs[i].path + "' between " + specs[i].flagName + " and " +
                 specs[j].flagName;
        return false;
      }
    }
  }
  return true;
}

} // namespace nsx::driver
