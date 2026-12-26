// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/SourceDriver.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/Parser.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Sema.h"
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
#include <utility>
#include <vector>

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <cerrno>
#include <fcntl.h>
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
  return resolvePathForAliasCheck(raw) == std::filesystem::path("/dev/null");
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

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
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

std::string posixErrnoMessage(int errNum) {
  return std::error_code(errNum, std::generic_category()).message();
}

int openAutoMapParentDirPosix(const std::filesystem::path &mapPath,
                              std::string &errOut) {
  if (mapPath.is_absolute()) {
    std::filesystem::path parent = mapPath.parent_path();
    int fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
      int saved = errno;
      errOut = "cannot open directory for '" + mapPath.string() +
               "': " + posixErrnoMessage(saved);
    }
    return fd;
  }
  ScopedPosixFd cur(::open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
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
                        O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (next < 0) {
      int saved = errno;
      if (isNoFollowSymlinkErrno(saved)) {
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
                                  std::string &errOut) {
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
  return true;
}

bool writeAllToPosixFd(int fd, const std::string &content,
                       const std::filesystem::path &mapPath,
                       std::string &errOut) {
  int fl = ::fcntl(fd, F_GETFL);
  if (fl >= 0 && (fl & O_NONBLOCK) != 0)
    (void)::fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
  if (::ftruncate(fd, 0) != 0) {
    errOut = "failed truncating file: " + mapPath.string();
    return false;
  }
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
#endif

} // namespace

std::filesystem::path resolvePathForAliasCheck(std::filesystem::path p) {
  std::error_code ec;
  for (int depth = 0; depth < 16; ++depth) {
    if (p.is_relative())
      p = std::filesystem::absolute(p, ec);
    std::filesystem::path wc = std::filesystem::weakly_canonical(p, ec);
    if (!ec && !wc.empty())
      p = std::move(wc);
    else
      p = p.lexically_normal();
    if (!std::filesystem::is_symlink(std::filesystem::symlink_status(p, ec)))
      break;
    std::filesystem::path target = std::filesystem::read_symlink(p, ec);
    if (ec)
      break;
    if (target.is_absolute())
      p = std::move(target);
    else
      p = p.parent_path() / target;
  }
  return p.lexically_normal();
}

bool pathsAliasSameFile(const std::filesystem::path &a,
                        const std::filesystem::path &b) {
  if (a.empty() || b.empty())
    return false;
  if (isNullSinkPath(a) || isNullSinkPath(b))
    return false;
  std::error_code ecA;
  std::error_code ecB;
  if (std::filesystem::exists(a, ecA) && std::filesystem::exists(b, ecB)) {
    std::error_code ecEq;
    if (std::filesystem::equivalent(a, b, ecEq) && !ecEq)
      return true;
  }
  return resolvePathForAliasCheck(a) == resolvePathForAliasCheck(b);
}

bool checkDebugMapNoPathCollisions(
    const std::string &debugMapPath,
    const std::vector<ArtifactPathEntry> &candidates, std::string &errOut) {
  if (debugMapPath.empty() || debugMapPath == "-")
    return true;
  const std::filesystem::path mapFsPath(debugMapPath);
  if (isNullSinkPath(mapFsPath))
    return true;
  for (const auto &cand : candidates) {
    if (cand.path.empty())
      continue;
    if (pathsAliasSameFile(mapFsPath, cand.path)) {
      errOut = "debug map path '" + debugMapPath + "' must not alias " +
               cand.label + " '" + cand.path + "'";
      return false;
    }
  }
  return true;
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
  }
  return true;
}

bool writeAutoDerivedDebugMapFile(const std::filesystem::path &mapPath,
                                  const std::string &content,
                                  std::string &errOut) {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
  std::filesystem::path fname = mapPath.filename();
  if (fname.empty() || fname == "." || fname == "..") {
    errOut = "cannot open file for writing: " + mapPath.string();
    return false;
  }
  ScopedPosixFd dirFd(openAutoMapParentDirPosix(mapPath, errOut));
  if (dirFd.fd < 0)
    return false;
  std::string base = fname.string();
  const int openFlags =
      O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
  ScopedPosixFd fileFd(::openat(dirFd.fd, base.c_str(), openFlags, 0666));
  if (fileFd.fd < 0) {
    int saved = errno;
    if (isNoFollowSymlinkErrno(saved))
      errOut = formatAutoMapRefusal("symlink", mapPath, true);
    else if (saved == EISDIR || saved == ENXIO)
      errOut = formatAutoMapRefusal("non-regular file", mapPath, false);
    else
      errOut = "cannot open file for writing: " + mapPath.string();
    return false;
  }
  if (!validateOpenedAutoMapFdPosix(fileFd.fd, mapPath, errOut) ||
      !writeAllToPosixFd(fileFd.fd, content, mapPath, errOut)) {
    return false;
  }
  if (::close(fileFd.release()) != 0) {
    errOut = "failed writing file: " + mapPath.string();
    return false;
  }
  return true;
#else
  if (!checkAutoDerivedDebugMapDestination(mapPath, errOut))
    return false;
  return writeTextFile(mapPath, content, errOut);
#endif
}

bool isValidNsxIdentifier(const std::string &s) {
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
  return s.find("__") == std::string::npos && !isReservedWord271(s);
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

std::vector<Token> preprocessAndTokenizeImpl(const std::string &filename,
                                             const std::string &source,
                                             const PreprocessorOptions &options,
                                             ParseFilesContext &ctx) {
  auto pp = preprocessSource(filename, source, options, ctx.diag, ctx.reqIds);
  if (pp.hadIoError && ctx.ppIoErrOut != nullptr && ctx.ppIoErrOut->empty())
    *ctx.ppIoErrOut = pp.ioErrorMessage;
  if (ctx.includedFilesOut != nullptr) {
    for (auto &inc : pp.includedFiles)
      ctx.includedFilesOut->push_back(std::move(inc));
  }
  size_t prevDiags = ctx.diag.diags.size();
  auto toks = tokenize(filename, pp.used ? pp.text : source, ctx.diag,
                       ctx.reqIds, options.compatMode);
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
  ParseFilesContext ctx{diag, reqIds, ppIoErrOut, nullptr};
  return preprocessAndTokenizeImpl(filename, source, options, ctx);
}

SourceUnitAST
parseSingleSourceSyntax(const std::string &filename, const std::string &source,
                        const PreprocessorOptions &options,
                        DiagnosticEngine &diag,
                        std::vector<std::string> &reqIds) {
  std::vector<std::string> included;
  ParseFilesContext ctx{diag, reqIds, nullptr, &included};
  auto toks = preprocessAndTokenizeImpl(filename, source, options, ctx);
  if (diag.hasError)
    return {};
  SourceUnitAST ast =
      parseSourceUnit(toks, diag, reqIds, options.compatMode);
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
  std::vector<Token> combinedTokens;
  std::vector<std::string> included;
  ctx.includedFilesOut = &included;
  for (const auto &inFile : inputFiles) {
    std::string text;
    if (!readTextFile(inFile, text, ioErrOut))
      return false;
    auto fileToks =
        preprocessAndTokenizeImpl(inFile, text, options, ctx);
    if (!fileToks.empty() && fileToks.back().kind == TokKind::Eof)
      fileToks.pop_back();
    for (auto &tok : fileToks)
      combinedTokens.push_back(std::move(tok));
  }
  combinedTokens.push_back(Token{TokKind::Eof, "", {inputFiles.back(), 1, 1}});
  astOut =
      parseSourceUnit(combinedTokens, ctx.diag, ctx.reqIds, options.compatMode);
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
  return parseSourceFilesImpl(inputFiles, options, {diag, reqIds, nullptr},
                              astOut, ioErrOut);
}

bool preprocessFilesToBundle(const std::vector<std::string> &inputFiles,
                             const PreprocessorOptions &options,
                             DiagnosticEngine &diag,
                             std::vector<std::string> &reqIds,
                             std::string &bundleOut,
                             std::string &ioErrOut) {
  bundleOut.clear();
  for (const auto &inFile : inputFiles) {
    std::string text;
    if (!readTextFile(inFile, text, ioErrOut))
      return false;
    auto pp = preprocessSource(inFile, text, options, diag, reqIds);
    bundleOut += pp.text;
  }
  return true;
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

bool applyModeOrNameSetting(std::string_view key, std::string_view value,
                            FrontendCompileOptions &opts) {
  if (key == "target") {
    if (value == "synth") {
      opts.config.target = CompileTarget::Synth;
      opts.usedTargetFlag = true;
      return true;
    }
    if (value == "sim") {
      opts.config.target = CompileTarget::Sim;
      opts.usedTargetFlag = true;
      return true;
    }
    return false;
  }
  if (key == "compat") {
    if (value == "strict" || value == "nsl") {
      CompatMode mode = (value == "nsl") ? CompatMode::Nsl : CompatMode::Strict;
      opts.config.compatMode = mode;
      opts.ppOpts.compatMode = mode;
      opts.usedCompatFlag = true;
      return true;
    }
    return false;
  }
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
}

FrontendCompileResult
compileSourceToCoreIR(const std::string &filename, const std::string &source,
                      const FrontendCompileOptions &opts) {
  FrontendCompileResult res;
  if (opts.recordCliReqIds)
    recordFrontendCliReqIds(opts, 1, res.reqIds);
  SourceUnitAST ast =
      parseSingleSourceSyntax(filename, source, opts.ppOpts, res.diag,
                              res.reqIds);
  res.includedFiles = ast.includedFiles;
  SemanticIndex *idxPtr = opts.buildSemanticIndex ? &res.index : nullptr;
  if (!hasPreprocOrLexError(res.diag)) {
    res.program =
        elaborateAndCheck(ast, opts.config, res.diag, res.reqIds, idxPtr);
  }
  finalizeFrontendProgram(opts, filename, ast.modules.size(), res);
  if (opts.buildSemanticIndex)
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
                            {out.diag, out.reqIds, &ppIoErr, nullptr}, ast,
                            ioErrOut)) {
    return false;
  }
  out.includedFiles = ast.includedFiles;
  if (!ppIoErr.empty()) {
    out.hadPreprocessIoError = true;
    out.preprocessIoError = std::move(ppIoErr);
  }
  SemanticIndex *idxPtr = opts.buildSemanticIndex ? &out.index : nullptr;
  if (!hasPreprocOrLexError(out.diag)) {
    out.program =
        elaborateAndCheck(ast, opts.config, out.diag, out.reqIds, idxPtr);
  }
  finalizeFrontendProgram(opts, inputFiles.front(), ast.modules.size(), out);
  if (opts.buildSemanticIndex)
    out.ast = std::move(ast);
  return true;
}

} // namespace nsx::driver
