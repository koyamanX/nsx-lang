// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/Manifest.h"

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"

#include <algorithm> // IWYU pragma: keep
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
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
#include <process.h>
#include <windows.h>
#else
#ifndef __EMSCRIPTEN__
#include <cerrno>
#include <fcntl.h>
#include <poll.h>     // IWYU pragma: keep
#include <signal.h>   // NOLINT(modernize-deprecated-headers)
#include <sys/poll.h> // IWYU pragma: keep
#include <sys/types.h> // IWYU pragma: keep
#include <sys/wait.h>
#include <unistd.h>
#endif
#endif

namespace fs = std::filesystem;

namespace nsx::driver {

namespace {

struct CircuitOptionRule {
  std::string_view flag;
  std::string_view allowed1;
  std::string_view allowed2;
  bool isIdentifier;
};

constexpr std::array<CircuitOptionRule, 8> kCircuitOptionRules = {{
    {"--clock-edge", "rising", "falling", false},
    {"--reset-polarity", "active-high", "active-low", false},
    {"--reset-mode", "async", "sync", false},
    {"--clock-name", "", "", true},
    {"--reset-name", "", "", true},
    {"--target", "synth", "sim", false},
    {"--compat", "strict", "nsl", false},
    {"--edition", "1.0", "1.1", false},
}};

const CircuitOptionRule *findCircuitOptionRule(std::string_view opt) {
  for (const auto &rule : kCircuitOptionRules) {
    if (rule.flag == opt)
      return &rule;
  }
  return nullptr;
}

bool checkCircuitOptionValue(const CircuitOptionRule &rule,
                             const std::string &val, std::string &errOut) {
  if (rule.isIdentifier) {
    if (isValidNsxIdentifier(val))
      return true;
    errOut = "build.options: invalid ";
    errOut += rule.flag;
    errOut += " identifier '";
    errOut += val;
    errOut += "'";
    return false;
  }
  if (val == rule.allowed1 || val == rule.allowed2)
    return true;
  errOut = "build.options: invalid ";
  errOut += rule.flag;
  errOut += " '";
  errOut += val;
  errOut += "'";
  return false;
}

bool isTomlKeyChar(char ch) {
  return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' ||
         ch == '-';
}

bool isValidPackageName(const std::string &name) {
  return !name.empty() && name != "." && name != ".." &&
         name.find('/') == std::string::npos &&
         name.find('\\') == std::string::npos;
}

bool hasEmptyEntry(const std::vector<std::string> &items) {
  return std::any_of(items.begin(), items.end(),
                     [](const std::string &s) { return s.empty(); });
}

struct DepFieldFlags {
  bool seenPath = false;
  bool seenGit = false;
  bool seenTag = false;
  bool seenRev = false;
};

struct ManifestTomlParser {
  const std::string &text;
  Manifest &out;
  std::string &errOut;
  size_t pos = 0;
  int line = 1;
  std::string section;
  bool seenPackage = false;
  bool seenBuild = false;
  bool seenTest = false;
  bool seenDependencies = false;
  bool seenName = false;
  bool seenVersion = false;
  bool seenEdition = false;
  bool seenSources = false;
  bool seenTop = false;
  bool seenOptions = false;
  bool seenTestSources = false;
  std::unordered_set<std::string> seenDepNames;

  ManifestTomlParser(const std::string &srcText, Manifest &manifestOut,
                     std::string &errorOut)
      : text(srcText), out(manifestOut), errOut(errorOut) {}

  bool failAtLine(std::string_view msg) const {
    errOut = "nsx.toml:";
    errOut += std::to_string(line);
    errOut += ": ";
    errOut += msg;
    return false;
  }

  void skipHws() {
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t'))
      ++pos;
  }

  void skipCommentToNewline() {
    while (pos < text.size() && text[pos] != '\n')
      ++pos;
  }

  void skipWsAndComments() {
    while (pos < text.size()) {
      char c = text[pos];
      if (c == ' ' || c == '\t' || c == '\r') {
        ++pos;
      } else if (c == '\n') {
        ++pos;
        ++line;
      } else if (c == '#') {
        skipCommentToNewline();
      } else {
        break;
      }
    }
  }

  std::string readIdentifier() {
    size_t start = pos;
    while (pos < text.size() && isTomlKeyChar(text[pos]))
      ++pos;
    return text.substr(start, pos - start);
  }

  bool parseEscapeChar(std::string &sOut) {
    if (pos >= text.size())
      return failAtLine("unterminated escape");
    char esc = text[pos++];
    switch (esc) {
    case '\\':
      sOut.push_back('\\');
      return true;
    case '"':
      sOut.push_back('"');
      return true;
    case 'n':
      sOut.push_back('\n');
      return true;
    case 'r':
      sOut.push_back('\r');
      return true;
    case 't':
      sOut.push_back('\t');
      return true;
    default:
      return failAtLine("unsupported string escape '\\" +
                        std::string(1, esc) + "'");
    }
  }

  bool parseString(std::string &sOut) {
    skipHws();
    if (pos >= text.size() || (text[pos] != '"' && text[pos] != '\''))
      return failAtLine("expected string literal");
    char q = text[pos++];
    sOut.clear();
    while (pos < text.size()) {
      char c = text[pos++];
      if (c == '\n' || c == '\r')
        return failAtLine("unterminated string");
      if (c == q)
        return true;
      if (q == '"' && c == '\\') {
        if (!parseEscapeChar(sOut))
          return false;
      } else {
        sOut.push_back(c);
      }
    }
    return failAtLine("unterminated string");
  }

  bool parseStringArray(std::vector<std::string> &arrOut) {
    skipHws();
    if (pos >= text.size() || text[pos] != '[')
      return failAtLine("expected '[' array");
    ++pos;
    arrOut.clear();
    while (true) {
      skipWsAndComments();
      if (pos >= text.size())
        return failAtLine("unterminated array");
      if (text[pos] == ']') {
        ++pos;
        return true;
      }
      std::string elem;
      if (!parseString(elem))
        return false;
      arrOut.push_back(std::move(elem));
      skipWsAndComments();
      if (pos < text.size() && text[pos] == ',') {
        ++pos;
        continue;
      }
      if (pos < text.size() && text[pos] == ']') {
        ++pos;
        return true;
      }
      return failAtLine("expected ',' or ']' in array");
    }
  }

  bool expectEndOfLine() {
    skipHws();
    if (pos < text.size() && text[pos] == '#')
      skipCommentToNewline();
    if (pos < text.size() && text[pos] == '\r')
      ++pos;
    if (pos == text.size())
      return true;
    if (text[pos] == '\n') {
      ++pos;
      ++line;
      return true;
    }
    return failAtLine("unexpected trailing tokens");
  }

  bool registerSection(const std::string &secName) {
    if (secName == "package") {
      if (seenPackage)
        return failAtLine("duplicate [package] table");
      seenPackage = true;
      return true;
    }
    if (secName == "build") {
      if (seenBuild)
        return failAtLine("duplicate [build] table");
      seenBuild = true;
      return true;
    }
    if (secName == "test") {
      if (seenTest)
        return failAtLine("duplicate [test] table");
      seenTest = true;
      return true;
    }
    if (secName == "dependencies") {
      if (seenDependencies)
        return failAtLine("duplicate [dependencies] table");
      seenDependencies = true;
      return true;
    }
    return failAtLine("unknown table [" + secName + "]");
  }

  bool parseTableHeader() {
    ++pos;
    skipHws();
    std::string secName = readIdentifier();
    skipHws();
    if (pos >= text.size() || text[pos] != ']' || secName.empty())
      return failAtLine("malformed table header");
    ++pos;
    if (!expectEndOfLine() || !registerSection(secName))
      return false;
    section = std::move(secName);
    return true;
  }

  // @req CLI-1.1-001
  // @req CLI-1.1-004
  // @req CLI-1.1-005
  bool parsePackageEntry(const std::string &key) {
    if (key == "name") {
      if (seenName)
        return failAtLine("duplicate key 'name'");
      seenName = true;
      return parseString(out.packageName);
    }
    if (key == "version") {
      if (seenVersion)
        return failAtLine("duplicate key 'version'");
      seenVersion = true;
      return parseString(out.packageVersion);
    }
    if (key == "edition") {
      if (seenEdition)
        return failAtLine("duplicate key 'edition'");
      seenEdition = true;
      return parseString(out.packageEdition);
    }
    return failAtLine("unknown key '" + key + "' in [package]");
  }

  // @req CLI-1.1-002
  // @req CLI-1.1-003
  // @req CLI-1.1-006
  bool parseBuildEntry(const std::string &key) {
    if (key == "sources") {
      if (seenSources)
        return failAtLine("duplicate key 'sources'");
      seenSources = true;
      return parseStringArray(out.sources);
    }
    if (key == "top") {
      if (seenTop)
        return failAtLine("duplicate key 'top'");
      seenTop = true;
      return parseString(out.top);
    }
    if (key == "options") {
      if (seenOptions)
        return failAtLine("duplicate key 'options'");
      seenOptions = true;
      return parseStringArray(out.options);
    }
    return failAtLine("unknown key '" + key + "' in [build]");
  }

  // @req CLI-1.1-007
  bool parseTestEntry(const std::string &key) {
    if (key == "sources") {
      if (seenTestSources)
        return failAtLine("duplicate key 'sources'");
      seenTestSources = true;
      return parseStringArray(out.testSources);
    }
    return failAtLine("unknown key '" + key + "' in [test]");
  }

  bool assignDepField(const std::string &fKey, std::string &&fVal,
                      DependencySpec &dep, DepFieldFlags &flags) const {
    if (fVal.empty())
      return failAtLine("empty '" + fKey + "' in dependency '" + dep.name + "'");
    if (fKey == "path") {
      if (flags.seenPath)
        return failAtLine("duplicate key 'path' in dependency '" + dep.name +
                          "'");
      flags.seenPath = true;
      dep.path = std::move(fVal);
      return true;
    }
    if (fKey == "git") {
      if (flags.seenGit)
        return failAtLine("duplicate key 'git' in dependency '" + dep.name +
                          "'");
      flags.seenGit = true;
      dep.git = std::move(fVal);
      return true;
    }
    if (fKey == "tag") {
      if (flags.seenTag)
        return failAtLine("duplicate key 'tag' in dependency '" + dep.name +
                          "'");
      flags.seenTag = true;
      dep.tag = std::move(fVal);
      return true;
    }
    if (fKey == "rev") {
      if (flags.seenRev)
        return failAtLine("duplicate key 'rev' in dependency '" + dep.name +
                          "'");
      flags.seenRev = true;
      dep.rev = std::move(fVal);
      return true;
    }
    return failAtLine("unknown key '" + fKey + "' in dependency '" + dep.name +
                      "'");
  }

  bool validateDepCombination(const DependencySpec &dep,
                              const DepFieldFlags &flags) const {
    if (flags.seenPath && flags.seenGit) {
      return failAtLine("dependency '" + dep.name +
                        "' cannot specify both 'path' and 'git'");
    }
    if (!flags.seenPath && !flags.seenGit) {
      return failAtLine("dependency '" + dep.name +
                        "' must specify either 'path' or 'git'");
    }
    if (flags.seenPath && (flags.seenTag || flags.seenRev)) {
      return failAtLine("dependency '" + dep.name +
                        "' with 'path' cannot specify 'tag' or 'rev'");
    }
    if (flags.seenGit && flags.seenTag && flags.seenRev) {
      return failAtLine("dependency '" + dep.name +
                        "' cannot specify both 'tag' and 'rev'");
    }
    if (flags.seenGit && !flags.seenTag && !flags.seenRev) {
      return failAtLine("dependency '" + dep.name +
                        "' with 'git' must specify 'tag' or 'rev'");
    }
    return true;
  }

  bool parseSingleDepField(DependencySpec &dep, DepFieldFlags &flags) {
    std::string fKey = readIdentifier();
    if (fKey.empty())
      return failAtLine("expected key in dependency '" + dep.name + "'");
    skipHws();
    if (pos >= text.size() || text[pos] != '=')
      return failAtLine("expected '=' in dependency '" + dep.name + "'");
    ++pos;
    std::string fVal;
    if (!parseString(fVal))
      return false;
    return assignDepField(fKey, std::move(fVal), dep, flags);
  }

  // @req CLI-1.1-008
  bool parseDependencyEntry(const std::string &key) {
    if (!seenDepNames.insert(key).second)
      return failAtLine("duplicate dependency '" + key + "'");
    skipHws();
    if (pos >= text.size() || text[pos] != '{') {
      return failAtLine("expected inline table '{ ... }' for dependency '" +
                        key + "'");
    }
    ++pos;
    DependencySpec dep;
    dep.name = key;
    DepFieldFlags flags;
    while (true) {
      skipWsAndComments();
      if (pos >= text.size())
        return failAtLine("unterminated inline table");
      if (text[pos] == '}') {
        ++pos;
        break;
      }
      if (!parseSingleDepField(dep, flags))
        return false;
      skipWsAndComments();
      if (pos < text.size() && text[pos] == ',') {
        ++pos;
        continue;
      }
      if (pos < text.size() && text[pos] == '}') {
        ++pos;
        break;
      }
      return failAtLine("expected ',' or '}' in inline table");
    }
    if (!validateDepCombination(dep, flags))
      return false;
    out.dependencies.push_back(std::move(dep));
    return true;
  }

  bool dispatchSectionKey(const std::string &key) {
    if (section == "package")
      return parsePackageEntry(key);
    if (section == "build")
      return parseBuildEntry(key);
    if (section == "test")
      return parseTestEntry(key);
    if (section == "dependencies")
      return parseDependencyEntry(key);
    return failAtLine("key outside table section");
  }

  bool parseKeyValue() {
    std::string key = readIdentifier();
    if (key.empty())
      return failAtLine("expected key or table header");
    skipHws();
    if (pos >= text.size() || text[pos] != '=')
      return failAtLine("expected '=' after key");
    ++pos;
    if (!dispatchSectionKey(key))
      return false;
    return expectEndOfLine();
  }

  bool validatePackageAndBuild() const {
    if (!seenPackage || !seenName || !isValidPackageName(out.packageName)) {
      errOut = "nsx.toml: missing or invalid [package].name";
      return false;
    }
    if (seenVersion && out.packageVersion.empty()) {
      errOut = "nsx.toml: [package].version must not be empty";
      return false;
    }
    if (out.packageEdition != "1.0" && out.packageEdition != "1.1") {
      errOut = "nsx.toml: unsupported [package].edition '" +
               out.packageEdition + "' (expected '1.0' or '1.1')";
      return false;
    }
    if (!seenBuild || !seenSources || out.sources.empty()) {
      errOut = "nsx.toml: missing or empty [build].sources";
      return false;
    }
    if (hasEmptyEntry(out.sources)) {
      errOut = "nsx.toml: [build].sources entries must not be empty";
      return false;
    }
    if (seenTop && !isValidNsxIdentifier(out.top)) {
      errOut = "nsx.toml: invalid [build].top identifier '" + out.top + "'";
      return false;
    }
    return true;
  }

  bool validateParsedManifest() const {
    if (!validatePackageAndBuild())
      return false;
    if (seenTestSources) {
      if (out.testSources.empty()) {
        errOut = "nsx.toml: [test].sources must not be empty";
        return false;
      }
      if (hasEmptyEntry(out.testSources)) {
        errOut = "nsx.toml: [test].sources entries must not be empty";
        return false;
      }
    }
    return validateCircuitOptions(out.options, errOut);
  }

  bool parse() {
    while (true) {
      skipWsAndComments();
      if (pos >= text.size())
        break;
      bool ok = (text[pos] == '[') ? parseTableHeader() : parseKeyValue();
      if (!ok)
        return false;
    }
    return validateParsedManifest();
  }
};

std::string trimTrailingWs(std::string s) {
  while (!s.empty() &&
         (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' ||
          s.back() == '\t')) {
    s.pop_back();
  }
  return s;
}

std::string fnv1a64Hex(std::string_view data) {
  uint64_t hash = 14695981039346656037ULL;
  for (unsigned char ch : data) {
    hash ^= ch;
    hash *= 1099511628211ULL;
  }
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string out(16, '0');
  for (int i = 15; i >= 0; --i) {
    out[static_cast<size_t>(i)] = kHex[hash & 0xFU];
    hash >>= 4U;
  }
  return out;
}

std::string canonicalizePathKey(const fs::path &p) {
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(p, ec);
  if (!ec && !canon.empty())
    return canon.string();
  return p.lexically_normal().string();
}

uint64_t currentProcessTag() {
#ifdef _WIN32
  return static_cast<uint64_t>(::_getpid());
#else
#ifdef __EMSCRIPTEN__
  return 0;
#else
  return static_cast<uint64_t>(::getpid());
#endif
#endif
}

bool createUniqueDirectory(const fs::path &prefixPath, fs::path &dirOut,
                           std::error_code &ecOut) {
  static std::atomic<uint64_t> seqCounter{0};
  const uint64_t pidTag = currentProcessTag();
  const auto timeTag = static_cast<uint64_t>(std::time(nullptr));
  const std::string base = prefixPath.string() + "-" + std::to_string(pidTag) +
                           "-" + std::to_string(timeTag) + "-";
  for (unsigned attempt = 0; attempt < 64; ++attempt) {
    uint64_t seq = seqCounter.fetch_add(1, std::memory_order_relaxed);
    fs::path candidate(base + std::to_string(seq));
    ecOut.clear();
    if (fs::create_directory(candidate, ecOut)) {
      dirOut = std::move(candidate);
      return true;
    }
    if (ecOut && ecOut != std::errc::file_exists)
      return false;
  }
  if (!ecOut)
    ecOut = std::make_error_code(std::errc::file_exists);
  return false;
}

std::string findGitExecutable() {
#ifdef __EMSCRIPTEN__
  return {};
#else
  const char *pathEnv = std::getenv("PATH");
  if (!pathEnv)
    return {};
#ifdef _WIN32
  constexpr char kPathSep = ';';
  const std::array<const char *, 3> kNames = {{"git.exe", "git.cmd", "git"}};
#else
  constexpr char kPathSep = ':';
  const std::array<const char *, 1> kNames = {{"git"}};
#endif
  std::string_view rem(pathEnv);
  while (true) {
    size_t sep = rem.find(kPathSep);
    std::string_view entry =
        (sep == std::string_view::npos) ? rem : rem.substr(0, sep);
    if (!entry.empty()) {
      fs::path dir{std::string(entry)};
      for (const char *name : kNames) {
        fs::path cand = dir / name;
        std::error_code ec;
        if (!fs::is_regular_file(cand, ec))
          continue;
#ifndef _WIN32
        if (::access(cand.c_str(), X_OK) != 0)
          continue;
#endif
        return cand.string();
      }
    }
    if (sep == std::string_view::npos)
      break;
    rem.remove_prefix(sep + 1);
  }
  return {};
#endif
}

void removeDirTreeWritable(const fs::path &dir) {
  std::error_code ec;
  fs::file_status rootSt = fs::symlink_status(dir, ec);
  if (ec || rootSt.type() == fs::file_type::not_found)
    return;
  if (fs::is_symlink(rootSt)) {
    fs::remove(dir, ec);
    return;
  }
  for (const auto &entry : fs::recursive_directory_iterator(
           dir, fs::directory_options::skip_permission_denied, ec)) {
    std::error_code symEc;
    if (entry.is_symlink(symEc) || symEc)
      continue;
    std::error_code permEc;
    fs::permissions(entry.path(), fs::perms::owner_write, fs::perm_options::add,
                    permEc);
  }
  fs::permissions(dir, fs::perms::owner_write, fs::perm_options::add, ec);
  fs::remove_all(dir, ec);
}

constexpr unsigned kGitCommandTimeoutSeconds = 600;

#ifdef _WIN32
std::wstring utf8ToWide(const std::string &str) {
  if (str.empty())
    return {};
  int needed = ::MultiByteToWideChar(CP_UTF8, 0, str.data(),
                                     static_cast<int>(str.size()), nullptr, 0);
  if (needed <= 0)
    return {};
  std::wstring out(static_cast<size_t>(needed), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()),
                        out.data(), needed);
  return out;
}

void appendWin32QuotedArg(std::wstring &cmdLine, const std::wstring &arg) {
  if (!cmdLine.empty())
    cmdLine.push_back(L' ');
  if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) {
    cmdLine.append(arg);
    return;
  }
  cmdLine.push_back(L'"');
  size_t backslashes = 0;
  for (wchar_t ch : arg) {
    if (ch == L'\\') {
      ++backslashes;
      continue;
    }
    if (ch == L'"')
      cmdLine.append((backslashes * 2U) + 1U, L'\\');
    else if (backslashes > 0)
      cmdLine.append(backslashes, L'\\');
    backslashes = 0;
    cmdLine.push_back(ch);
  }
  if (backslashes > 0)
    cmdLine.append(backslashes * 2U, L'\\');
  cmdLine.push_back(L'"');
}

int runProcessRedirected(const std::string &exe,
                         const std::vector<std::string> &argv,
                         const fs::path &outFile, const fs::path &errFile,
                         std::string &execErr) {
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hIn = ::CreateFileW(L"NUL", GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  HANDLE hOut = ::CreateFileW(outFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                              &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
  HANDLE hErr = ::CreateFileW(errFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                              &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
  if (hIn == INVALID_HANDLE_VALUE || hOut == INVALID_HANDLE_VALUE ||
      hErr == INVALID_HANDLE_VALUE) {
    if (hIn != INVALID_HANDLE_VALUE)
      ::CloseHandle(hIn);
    if (hOut != INVALID_HANDLE_VALUE)
      ::CloseHandle(hOut);
    if (hErr != INVALID_HANDLE_VALUE)
      ::CloseHandle(hErr);
    execErr = "failed opening redirected process handles";
    return -1;
  }

  std::wstring exeW = utf8ToWide(exe);
  std::wstring cmdLine;
  for (const auto &a : argv)
    appendWin32QuotedArg(cmdLine, utf8ToWide(a));

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = hIn;
  si.hStdOutput = hOut;
  si.hStdError = hErr;
  PROCESS_INFORMATION pi{};
  BOOL started = ::CreateProcessW(exeW.c_str(), cmdLine.data(), nullptr,
                                  nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                  nullptr, &si, &pi);
  ::CloseHandle(hIn);
  ::CloseHandle(hOut);
  ::CloseHandle(hErr);
  if (!started) {
    execErr = "CreateProcessW failed";
    return -1;
  }

  DWORD waitRes =
      ::WaitForSingleObject(pi.hProcess, kGitCommandTimeoutSeconds * 1000U);
  if (waitRes == WAIT_TIMEOUT) {
    ::TerminateProcess(pi.hProcess, 124);
    ::WaitForSingleObject(pi.hProcess, INFINITE);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    execErr = "git command timed out";
    return -2;
  }
  DWORD code = 1;
  ::GetExitCodeProcess(pi.hProcess, &code);
  ::CloseHandle(pi.hThread);
  ::CloseHandle(pi.hProcess);
  return static_cast<int>(code);
}
#else
#ifdef __EMSCRIPTEN__
int runProcessRedirected(const std::string & /*exe*/,
                         const std::vector<std::string> & /*argv*/,
                         const fs::path & /*outFile*/,
                         const fs::path & /*errFile*/, std::string &execErr) {
  (void)kGitCommandTimeoutSeconds;
  execErr = "git subprocess execution is unsupported in Wasm";
  return -1;
}
#else
[[noreturn]] void execChildProcess(const std::string &exe,
                                   const std::vector<std::string> &argv,
                                   int inFd, int outFd, int errFd) {
  (void)::dup2(inFd, STDIN_FILENO);
  (void)::dup2(outFd, STDOUT_FILENO);
  (void)::dup2(errFd, STDERR_FILENO);
  ::close(inFd);
  ::close(outFd);
  ::close(errFd);
  std::vector<char *> rawArgv;
  rawArgv.reserve(argv.size() + 1);
  for (const auto &a : argv)
    rawArgv.push_back(const_cast<char *>(a.c_str()));
  rawArgv.push_back(nullptr);
  ::execv(exe.c_str(), rawArgv.data());
  ::_exit(127);
}

int waitChildOnLifetimePipe(pid_t pid, int lifeReadFd, std::string &execErr) {
  const auto deadline =
      std::time(nullptr) + static_cast<std::time_t>(kGitCommandTimeoutSeconds);
  bool timedOut = false;
  while (true) {
    std::time_t now = std::time(nullptr);
    if (now >= deadline) {
      timedOut = true;
      break;
    }
    int remainMs = static_cast<int>((deadline - now) * 1000);
    struct pollfd pfd {};
    pfd.fd = lifeReadFd;
    pfd.events = POLLIN;
    int prc = ::poll(&pfd, 1, remainMs);
    if (prc > 0)
      break;
    if (prc == 0) {
      timedOut = true;
      break;
    }
    if (errno != EINTR)
      break;
  }
  ::close(lifeReadFd);
  if (timedOut)
    (void)::kill(pid, SIGKILL);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      execErr = "waitpid failed";
      return -1;
    }
  }
  if (timedOut) {
    execErr = "git command timed out";
    return -2;
  }
  return (status == 0) ? 0 : 1;
}

int runProcessRedirected(const std::string &exe,
                         const std::vector<std::string> &argv,
                         const fs::path &outFile, const fs::path &errFile,
                         std::string &execErr) {
  int inFd = ::open("/dev/null", O_RDONLY);
  int outFd = ::open(outFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  int errFd = ::open(errFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  std::array<int, 2> lifePipe = {{-1, -1}};
  if (inFd < 0 || outFd < 0 || errFd < 0 || ::pipe(lifePipe.data()) != 0) {
    if (inFd >= 0)
      ::close(inFd);
    if (outFd >= 0)
      ::close(outFd);
    if (errFd >= 0)
      ::close(errFd);
    execErr = "failed opening redirected output files";
    return -1;
  }
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(inFd);
    ::close(outFd);
    ::close(errFd);
    ::close(lifePipe[0]);
    ::close(lifePipe[1]);
    execErr = "fork failed";
    return -1;
  }
  if (pid == 0) {
    ::close(lifePipe[0]);
    execChildProcess(exe, argv, inFd, outFd, errFd);
  }
  ::close(inFd);
  ::close(outFd);
  ::close(errFd);
  ::close(lifePipe[1]);
  return waitChildOnLifetimePipe(pid, lifePipe[0], execErr);
}
#endif
#endif

bool runGitCapture(const std::string &gitExe,
                   const std::vector<std::string> &gitArgs,
                   std::string &capturedOut, std::string &capturedDiag) {
  std::error_code ec;
  fs::path tempBase = fs::temp_directory_path(ec);
  if (ec) {
    capturedDiag = "failed locating temporary directory: " + ec.message();
    return false;
  }
  fs::path ioDir;
  if (!createUniqueDirectory(tempBase / "nsx_git_io", ioDir, ec)) {
    capturedDiag = "failed creating temporary capture directory: " + ec.message();
    return false;
  }
  const fs::path outTmp = ioDir / "stdout.log";
  const fs::path errTmp = ioDir / "stderr.log";

  std::vector<std::string> ownedArgs = {
      gitExe, "-c", "protocol.file.allow=always",
      "-c",   "advice.detachedHead=false",
      "-c",   "core.fsmonitor=false",
      "-c",   "gc.auto=0"};
  ownedArgs.insert(ownedArgs.end(), gitArgs.begin(), gitArgs.end());

  std::string execErr;
  int rc = runProcessRedirected(gitExe, ownedArgs, outTmp, errTmp, execErr);
  std::string unusedIoMsg;
  (void)readTextFile(outTmp, capturedOut, unusedIoMsg);
  (void)readTextFile(errTmp, capturedDiag, unusedIoMsg);
  fs::remove_all(ioDir, ec);

  if (rc != 0 && capturedDiag.empty() && !execErr.empty())
    capturedDiag = execErr;
  return rc == 0;
}

bool isWindowsDriveSpec(const std::string &spec) {
  return spec.size() >= 2 &&
         std::isalpha(static_cast<unsigned char>(spec[0])) != 0 &&
         spec[1] == ':' &&
         (spec.size() == 2 || spec[2] == '/' || spec[2] == '\\');
}

bool isRemoteOrScpGitSpec(const std::string &gitSpec) {
  if (gitSpec.find("://") != std::string::npos)
    return true;
  if (isWindowsDriveSpec(gitSpec))
    return false;
  size_t colonPos = gitSpec.find(':');
  if (colonPos == std::string::npos || colonPos == 0)
    return false;
  size_t slashPos = gitSpec.find_first_of("/\\");
  return slashPos == std::string::npos || colonPos < slashPos;
}

std::string resolveGitUrlOrLocalPath(const fs::path &declaringRoot,
                                     const std::string &gitSpec) {
  if (isRemoteOrScpGitSpec(gitSpec))
    return gitSpec;
  fs::path p(gitSpec);
  fs::path resolved =
      p.is_relative() ? (declaringRoot / p).lexically_normal() : p;
  std::error_code ec;
  if (fs::exists(resolved, ec))
    return canonicalizePathKey(resolved);
  return resolved.string();
}

bool populateGitStagingDir(const std::string &gitExe, const DependencySpec &dep,
                           const std::string &gitSource,
                           const fs::path &stageDir, std::string &errOut) {
  std::string outStr;
  std::string errStr;
  if (!runGitCapture(gitExe,
                     {"clone", "--quiet", "--", gitSource, stageDir.string()},
                     outStr, errStr)) {
    errOut = "dependency '" + dep.name + "': failed to clone '" + dep.git +
             "': " + trimTrailingWs(errStr);
    return false;
  }

  std::string refExpr = !dep.tag.empty()
                            ? ("refs/tags/" + dep.tag + "^{commit}")
                            : (dep.rev + "^{commit}");
  if (!runGitCapture(gitExe,
                     {"-C", stageDir.string(), "rev-parse", "--verify",
                      "--quiet", refExpr},
                     outStr, errStr)) {
    if (!dep.tag.empty()) {
      errOut = "dependency '" + dep.name + "': git tag '" + dep.tag +
               "' not found in '" + dep.git + "'";
    } else {
      errOut = "dependency '" + dep.name + "': git revision '" + dep.rev +
               "' not found in '" + dep.git + "'";
    }
    return false;
  }

  std::string commitSha = trimTrailingWs(outStr);
  if (!runGitCapture(gitExe,
                     {"-C", stageDir.string(), "checkout", "--quiet",
                      "--detach", commitSha},
                     outStr, errStr)) {
    errOut = "dependency '" + dep.name +
             "': git checkout failed: " + trimTrailingWs(errStr);
    return false;
  }

  std::string writeErr;
  if (!writeTextFile(stageDir / ".git" / "nsx_checkout_ok", commitSha + "\n",
                     writeErr)) {
    errOut = "dependency '" + dep.name + "': " + writeErr;
    return false;
  }
  return true;
}

bool publishGitStagingDir(const DependencySpec &dep, const fs::path &stageDir,
                          const fs::path &cacheDir, std::string &errOut) {
  std::error_code ec;
  fs::rename(stageDir, cacheDir, ec);
  if (!ec)
    return true;

  fs::path okMarker = cacheDir / ".git" / "nsx_checkout_ok";
  std::error_code markerEc;
  if (fs::is_regular_file(okMarker, markerEc)) {
    removeDirTreeWritable(stageDir);
    return true;
  }

  // Clean up any stale incomplete remnant without okMarker and retry publish.
  removeDirTreeWritable(cacheDir);
  ec.clear();
  fs::rename(stageDir, cacheDir, ec);
  if (!ec)
    return true;

  if (fs::is_regular_file(okMarker, markerEc)) {
    removeDirTreeWritable(stageDir);
    return true;
  }

  removeDirTreeWritable(stageDir);
  errOut = "dependency '" + dep.name +
           "': cannot publish cache directory: " + ec.message();
  return false;
}

bool checkoutGitDependency(const DependencySpec &dep,
                           const std::string &gitSource,
                           const fs::path &cacheDir, std::string &errOut) {
  std::error_code ec;
  fs::path okMarker = cacheDir / ".git" / "nsx_checkout_ok";
  if (fs::is_regular_file(okMarker, ec))
    return true;

  std::string gitProg = findGitExecutable();
  if (gitProg.empty()) {
    errOut = "dependency '" + dep.name + "': git executable not found";
    return false;
  }

  if (!fs::create_directories(cacheDir.parent_path(), ec) && ec) {
    errOut = "dependency '" + dep.name +
             "': cannot create cache directory: " + ec.message();
    return false;
  }

  fs::path stagePrefix =
      cacheDir.parent_path() / (cacheDir.filename().string() + ".tmp");
  fs::path stageDir;
  std::error_code uec;
  if (!createUniqueDirectory(stagePrefix, stageDir, uec)) {
    errOut = "dependency '" + dep.name +
             "': cannot create staging directory: " + uec.message();
    return false;
  }

  if (!populateGitStagingDir(gitProg, dep, gitSource, stageDir, errOut)) {
    removeDirTreeWritable(stageDir);
    return false;
  }
  return publishGitStagingDir(dep, stageDir, cacheDir, errOut);
}

enum class VisitState {
  Visiting,
  Visited,
};

struct DependencyGraphResolver {
  const Manifest &root;
  fs::path gitCacheBase;
  std::unordered_map<std::string, VisitState> stateByManifest;
  std::unordered_map<std::string, std::string> pkgNameByManifest;
  std::unordered_map<std::string, std::string> manifestByPkgName;
  std::vector<std::string> activeChain;
  std::vector<Manifest> orderedPackages;
  std::string &errOut;

  DependencyGraphResolver(const Manifest &rootManifest, fs::path cacheBase,
                          std::string &errorOut)
      : root(rootManifest), gitCacheBase(std::move(cacheBase)),
        errOut(errorOut) {}

  std::string formatCycle(const std::string &targetPkg) const {
    size_t startIdx = 0;
    for (size_t i = 0; i < activeChain.size(); ++i) {
      if (activeChain[i] == targetPkg) {
        startIdx = i;
        break;
      }
    }
    std::string chain = "dependency cycle detected: ";
    for (size_t i = startIdx; i < activeChain.size(); ++i) {
      chain += activeChain[i];
      chain += " -> ";
    }
    chain += targetPkg;
    return chain;
  }

  bool locateDepManifestPath(const Manifest &parent, const DependencySpec &dep,
                             fs::path &depTomlOut) {
    std::error_code ec;
    if (!dep.path.empty()) {
      depTomlOut = (parent.rootDir / dep.path / "nsx.toml").lexically_normal();
    } else {
      std::string gitSrc = resolveGitUrlOrLocalPath(parent.rootDir, dep.git);
      std::string key = gitSrc + "\n" +
                        (!dep.tag.empty() ? ("tag:" + dep.tag)
                                          : ("rev:" + dep.rev));
      fs::path cacheDir = gitCacheBase / (dep.name + "-" + fnv1a64Hex(key));
      if (!checkoutGitDependency(dep, gitSrc, cacheDir, errOut))
        return false;
      depTomlOut = cacheDir / "nsx.toml";
    }
    if (!fs::exists(depTomlOut, ec) || !fs::is_regular_file(depTomlOut, ec)) {
      errOut = "dependency '" + dep.name + "': manifest not found at '" +
               depTomlOut.string() + "'";
      return false;
    }
    return true;
  }

  bool checkExistingVisit(const std::string &canonToml,
                          const DependencySpec &dep, bool &alreadyVisited) {
    alreadyVisited = false;
    auto stIt = stateByManifest.find(canonToml);
    if (stIt == stateByManifest.end())
      return true;
    if (stIt->second == VisitState::Visiting) {
      const std::string &cycTarget = pkgNameByManifest[canonToml];
      errOut = formatCycle(cycTarget.empty() ? dep.name : cycTarget);
      return false;
    }
    if (pkgNameByManifest[canonToml] != dep.name) {
      errOut = "dependency '" + dep.name + "': package.name mismatch in '" +
               canonToml + "' (found '" + pkgNameByManifest[canonToml] + "')";
      return false;
    }
    alreadyVisited = true;
    return true;
  }

  bool registerAndVisitDep(const fs::path &depToml,
                           const std::string &canonToml,
                           const DependencySpec &dep) {
    Manifest depManifest;
    std::string loadErr;
    if (!loadManifestFromFile(depToml, depManifest, loadErr)) {
      errOut = "in dependency '" + dep.name + "' (" + depToml.string() +
               "): " + loadErr;
      return false;
    }
    if (depManifest.packageName != dep.name) {
      errOut = "dependency '" + dep.name + "': package.name mismatch in '" +
               depToml.string() + "' (found '" + depManifest.packageName +
               "')";
      return false;
    }
    auto pkgIt = manifestByPkgName.find(depManifest.packageName);
    if (pkgIt != manifestByPkgName.end() && pkgIt->second != canonToml) {
      if (stateByManifest[pkgIt->second] == VisitState::Visiting) {
        errOut = formatCycle(depManifest.packageName);
      } else {
        errOut = "conflicting dependency definitions for package '" +
                 depManifest.packageName + "'";
      }
      return false;
    }

    stateByManifest[canonToml] = VisitState::Visiting;
    pkgNameByManifest[canonToml] = depManifest.packageName;
    manifestByPkgName[depManifest.packageName] = canonToml;
    activeChain.push_back(depManifest.packageName);

    for (const auto &child : depManifest.dependencies) {
      if (!resolveEdge(depManifest, child))
        return false;
    }

    activeChain.pop_back();
    stateByManifest[canonToml] = VisitState::Visited;
    orderedPackages.push_back(std::move(depManifest));
    return true;
  }

  bool resolveEdge(const Manifest &parent, const DependencySpec &dep) {
    fs::path depToml;
    if (!locateDepManifestPath(parent, dep, depToml))
      return false;
    std::string canonToml = canonicalizePathKey(depToml);
    bool alreadyVisited = false;
    if (!checkExistingVisit(canonToml, dep, alreadyVisited))
      return false;
    if (alreadyVisited)
      return true;
    return registerAndVisitDep(depToml, canonToml, dep);
  }

  bool resolveRoot() {
    fs::path rootToml = root.manifestPath.empty()
                            ? (root.rootDir / "nsx.toml")
                            : root.manifestPath;
    std::string canonRoot = canonicalizePathKey(rootToml);
    stateByManifest[canonRoot] = VisitState::Visiting;
    pkgNameByManifest[canonRoot] = root.packageName;
    manifestByPkgName[root.packageName] = canonRoot;
    activeChain.push_back(root.packageName);

    for (const auto &dep : root.dependencies) {
      if (!resolveEdge(root, dep))
        return false;
    }

    activeChain.pop_back();
    stateByManifest[canonRoot] = VisitState::Visited;
    orderedPackages.push_back(root);
    return true;
  }
};

void appendUniqueIncludeDir(const fs::path &dir,
                            std::unordered_set<std::string> &seenDirs,
                            std::vector<std::string> &outDirs) {
  std::string key = canonicalizePathKey(dir);
  if (seenDirs.insert(key).second)
    outDirs.push_back(dir.lexically_normal().string());
}

std::string effectivePackageEdition(const Manifest &pkg) {
  std::string ed = pkg.packageEdition;
  for (size_t i = 0; i < pkg.options.size(); ++i) {
    const std::string &opt = pkg.options[i];
    if (opt == "--edition" && i + 1U < pkg.options.size()) {
      ed = pkg.options[++i];
    } else if (opt.rfind("--edition=", 0) == 0) {
      ed = opt.substr(10);
    }
  }
  return ed;
}

void populateBuildPlanOutputs(std::vector<Manifest> &&orderedPackages,
                              ResolvedBuildPlan &planOut) {
  planOut.packages = std::move(orderedPackages);
  planOut.compileSources.clear();
  planOut.sourceEditions.clear();
  planOut.sourcePackages.clear();
  planOut.includeDirs.clear();

  if (planOut.packages.size() == 1) {
    const auto &pkg = planOut.packages.front();
    const std::string pkgEd = effectivePackageEdition(pkg);
    planOut.compileSources = pkg.sources;
    for (const auto &src : pkg.sources) {
      planOut.sourceEditions.emplace_back(src, pkgEd);
      planOut.sourcePackages.emplace_back(src, pkg.packageName);
    }
    return;
  }

  std::unordered_set<std::string> seenSources;
  std::unordered_set<std::string> seenIncludeDirs;
  std::error_code ec;

  for (size_t i = 0; i < planOut.packages.size(); ++i) {
    const Manifest &pkg = planOut.packages[i];
    const std::string pkgEd = effectivePackageEdition(pkg);
    const bool isRoot = (i + 1 == planOut.packages.size());
    if (!isRoot) {
      appendUniqueIncludeDir(pkg.rootDir, seenIncludeDirs, planOut.includeDirs);
      fs::path incSubdir = pkg.rootDir / "include";
      if (fs::is_directory(incSubdir, ec))
        appendUniqueIncludeDir(incSubdir, seenIncludeDirs, planOut.includeDirs);
    }
    for (const auto &src : pkg.sources) {
      fs::path absSrc = (pkg.rootDir / src).lexically_normal();
      std::string canonSrc = canonicalizePathKey(absSrc);
      if (seenSources.insert(canonSrc).second) {
        std::string entry = isRoot ? src : absSrc.string();
        planOut.sourceEditions.emplace_back(entry, pkgEd);
        planOut.sourcePackages.emplace_back(entry, pkg.packageName);
        planOut.compileSources.push_back(std::move(entry));
      }
    }
  }
}

} // namespace

// @req CLI-1.1-003
// @req CLI-2.0-012
// @req CLI-3.0-002
bool validateCircuitOptions(const std::vector<std::string> &opts,
                            std::string &errOut) {
  nsx::fe::CompileConfig tmpCfg;
  for (size_t i = 0; i < opts.size(); ++i) {
    const std::string &opt = opts[i];
    if (applyOptOrDebugFlag(opt, tmpCfg))
      continue;
    if (opt.rfind("--compat=", 0) == 0) {
      const CircuitOptionRule *rule = findCircuitOptionRule("--compat");
      if (!checkCircuitOptionValue(*rule, opt.substr(9), errOut))
        return false;
      continue;
    }
    if (opt.rfind("--edition=", 0) == 0) {
      const CircuitOptionRule *rule = findCircuitOptionRule("--edition");
      if (!checkCircuitOptionValue(*rule, opt.substr(10), errOut))
        return false;
      continue;
    }
    const CircuitOptionRule *rule = findCircuitOptionRule(opt);
    if (!rule) {
      errOut = "build.options: disallowed or unknown option '" + opt + "'";
      return false;
    }
    if (i + 1 >= opts.size()) {
      errOut = "build.options: option '" + opt + "' requires a value";
      return false;
    }
    if (!checkCircuitOptionValue(*rule, opts[++i], errOut))
      return false;
  }
  return true;
}

// @req CLI-1.1-001
// @req CLI-1.1-002
// @req CLI-1.1-003
// @req CLI-1.1-004
// @req CLI-1.1-005
// @req CLI-1.1-006
// @req CLI-1.1-007
// @req CLI-1.1-008
bool parseManifestToml(const std::string &text, Manifest &out,
                       std::string &errOut) {
  out.packageName.clear();
  out.packageVersion = "0.1.0";
  out.packageEdition = "1.0";
  out.top.clear();
  out.sources.clear();
  out.options.clear();
  out.testSources.clear();
  out.dependencies.clear();
  ManifestTomlParser parser(text, out, errOut);
  return parser.parse();
}

bool loadManifestFromFile(const std::filesystem::path &manifestFile,
                          Manifest &out, std::string &errOut) {
  std::string text;
  if (!readTextFile(manifestFile, text, errOut))
    return false;
  std::error_code ec;
  out.manifestPath = fs::weakly_canonical(manifestFile, ec);
  if (ec || out.manifestPath.empty())
    out.manifestPath = manifestFile.lexically_normal();
  out.rootDir = out.manifestPath.parent_path();
  return parseManifestToml(text, out, errOut);
}

// @req CLI-1.0-007
// @req CLI-1.0-008
bool findAndLoadManifest(Manifest &out, std::string &errOut) {
  std::error_code ec;
  fs::path cur = fs::current_path(ec);
  if (ec) {
    errOut = "cannot determine current working directory: " + ec.message();
    return false;
  }
  while (true) {
    fs::path candidate = cur / "nsx.toml";
    if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec))
      return loadManifestFromFile(candidate, out, errOut);
    fs::path parent = cur.parent_path();
    if (parent == cur || parent.empty()) {
      errOut =
          "could not find nsx.toml in current directory or any parent directory";
      return false;
    }
    cur = parent;
  }
}

// @req CLI-1.0-002
// @req CLI-1.0-009
// @req CLI-1.1-007
std::vector<std::string> collectFormatSources(const Manifest &m,
                                              bool includeTestSources) {
  std::vector<std::string> result;
  result.reserve(m.sources.size() +
                 (includeTestSources ? m.testSources.size() : 0U));
  std::unordered_set<std::string> seen;
  auto addList = [&](const std::vector<std::string> &list) {
    for (const auto &rel : list) {
      std::string key =
          (m.rootDir.empty() ? fs::path(rel) : (m.rootDir / rel))
              .lexically_normal()
              .generic_string();
      if (seen.insert(key).second)
        result.push_back(rel);
    }
  };
  addList(m.sources);
  if (includeTestSources)
    addList(m.testSources);
  return result;
}

// @req CLI-1.0-008
// @req CLI-1.1-009
bool resolveBuildPlan(const Manifest &rootManifest, ResolvedBuildPlan &planOut,
                      std::string &errOut) {
  if (rootManifest.dependencies.empty()) {
    populateBuildPlanOutputs({rootManifest}, planOut);
    return true;
  }
  DependencyGraphResolver resolver(
      rootManifest,
      (rootManifest.rootDir / "target" / ".deps").lexically_normal(), errOut);
  if (!resolver.resolveRoot())
    return false;
  populateBuildPlanOutputs(std::move(resolver.orderedPackages), planOut);
  return true;
}

} // namespace nsx::driver
