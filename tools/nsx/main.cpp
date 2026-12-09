// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/Parser.h"
#include "nsx/Frontend/Preprocessor.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace nsx::fe;

namespace {

void printHelp() {
  std::cout << "Usage: nsx <command> [options]\n\n"
            << "Commands:\n"
            << "  new <NAME>      Create a new NSX project directory\n"
            << "  fmt [--check]   Format files listed in build.sources\n"
            << "  check           Run syntax and semantic checks on project sources\n"
            << "  build           Compile project sources to target/<package.name>.sv\n\n"
            << "Options:\n"
            << "  --help, -h      Show this help message\n"
            << "  --version       Show version information\n";
}

bool readTextFile(const fs::path &path, std::string &out, std::string &errOut) {
  std::ifstream is(path, std::ios::binary);
  if (!is) {
    errOut = "cannot open file for reading: " + path.string();
    return false;
  }
  std::ostringstream ss;
  ss << is.rdbuf();
  out = ss.str();
  return true;
}

bool writeTextFile(const fs::path &path, const std::string &content,
                   std::string &errOut) {
  std::ofstream os(path, std::ios::binary | std::ios::trunc);
  if (!os) {
    errOut = "cannot open file for writing: " + path.string();
    return false;
  }
  os.write(content.data(), static_cast<std::streamsize>(content.size()));
  if (!os) {
    errOut = "failed writing file: " + path.string();
    return false;
  }
  return true;
}

bool isValidIdentifier(const std::string &s) {
  if (s.empty())
    return false;
  unsigned char c0 = static_cast<unsigned char>(s[0]);
  if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z')))
    return false;
  for (size_t i = 1; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_'))
      return false;
  }
  return s.find("__") == std::string::npos && !isReservedWord271(s);
}

struct Manifest {
  fs::path manifestPath;
  fs::path rootDir;
  std::string packageName;
  std::vector<std::string> sources;
  std::vector<std::string> options;
};

// @req CLI-1.1-003
// @req CLI-3.0-002
bool validateCircuitOptions(const std::vector<std::string> &opts,
                            std::string &errOut) {
  for (size_t i = 0; i < opts.size(); ++i) {
    const std::string &opt = opts[i];
    auto needVal = [&](const std::string &flag) -> const std::string * {
      if (i + 1 >= opts.size()) {
        errOut = "build.options: option '" + flag + "' requires a value";
        return nullptr;
      }
      return &opts[++i];
    };
    if (opt == "--clock-edge") {
      const std::string *v = needVal(opt);
      if (!v)
        return false;
      if (*v != "rising" && *v != "falling") {
        errOut = "build.options: invalid --clock-edge '" + *v + "'";
        return false;
      }
    } else if (opt == "--reset-polarity") {
      const std::string *v = needVal(opt);
      if (!v)
        return false;
      if (*v != "active-high" && *v != "active-low") {
        errOut = "build.options: invalid --reset-polarity '" + *v + "'";
        return false;
      }
    } else if (opt == "--reset-mode") {
      const std::string *v = needVal(opt);
      if (!v)
        return false;
      if (*v != "async" && *v != "sync") {
        errOut = "build.options: invalid --reset-mode '" + *v + "'";
        return false;
      }
    } else if (opt == "--clock-name") {
      const std::string *v = needVal(opt);
      if (!v)
        return false;
      if (!isValidIdentifier(*v)) {
        errOut = "build.options: invalid --clock-name identifier '" + *v + "'";
        return false;
      }
    } else if (opt == "--reset-name") {
      const std::string *v = needVal(opt);
      if (!v)
        return false;
      if (!isValidIdentifier(*v)) {
        errOut = "build.options: invalid --reset-name identifier '" + *v + "'";
        return false;
      }
    } else if (opt == "--target") {
      const std::string *v = needVal(opt);
      if (!v)
        return false;
      if (*v != "synth" && *v != "sim") {
        errOut = "build.options: invalid --target '" + *v + "'";
        return false;
      }
    } else {
      errOut = "build.options: disallowed or unknown option '" + opt + "'";
      return false;
    }
  }
  return true;
}

// Strict TOML subset parser for nsx.toml ([package].name, [build].sources,
// optional [build].options).
// @req CLI-1.1-001
// @req CLI-1.1-002
// @req CLI-1.1-003
bool parseManifestToml(const std::string &text, Manifest &out,
                       std::string &errOut) {
  size_t pos = 0;
  int line = 1;
  std::string section;
  bool seenPackage = false;
  bool seenBuild = false;
  bool seenName = false;
  bool seenSources = false;
  bool seenOptions = false;

  auto skipWsAndComments = [&]() {
    while (pos < text.size()) {
      char c = text[pos];
      if (c == ' ' || c == '\t' || c == '\r') {
        ++pos;
      } else if (c == '\n') {
        ++pos;
        ++line;
      } else if (c == '#') {
        while (pos < text.size() && text[pos] != '\n')
          ++pos;
      } else {
        break;
      }
    }
  };

  auto skipHws = [&]() {
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t'))
      ++pos;
  };

  auto parseString = [&](std::string &sOut) -> bool {
    skipHws();
    if (pos >= text.size()) {
      errOut = "nsx.toml:" + std::to_string(line) + ": expected string literal";
      return false;
    }
    char q = text[pos];
    if (q != '"' && q != '\'') {
      errOut = "nsx.toml:" + std::to_string(line) + ": expected string literal";
      return false;
    }
    ++pos;
    sOut.clear();
    while (pos < text.size()) {
      char c = text[pos++];
      if (c == '\n' || c == '\r') {
        errOut = "nsx.toml:" + std::to_string(line) + ": unterminated string";
        return false;
      }
      if (c == q)
        return true;
      if (q == '"' && c == '\\') {
        if (pos >= text.size()) {
          errOut = "nsx.toml:" + std::to_string(line) + ": unterminated escape";
          return false;
        }
        char esc = text[pos++];
        switch (esc) {
        case '\\':
          sOut.push_back('\\');
          break;
        case '"':
          sOut.push_back('"');
          break;
        case 'n':
          sOut.push_back('\n');
          break;
        case 'r':
          sOut.push_back('\r');
          break;
        case 't':
          sOut.push_back('\t');
          break;
        default:
          errOut = "nsx.toml:" + std::to_string(line) +
                   ": unsupported string escape '\\" + std::string(1, esc) + "'";
          return false;
        }
      } else {
        sOut.push_back(c);
      }
    }
    errOut = "nsx.toml:" + std::to_string(line) + ": unterminated string";
    return false;
  };

  auto parseStringArray = [&](std::vector<std::string> &arrOut) -> bool {
    skipHws();
    if (pos >= text.size() || text[pos] != '[') {
      errOut = "nsx.toml:" + std::to_string(line) + ": expected '[' array";
      return false;
    }
    ++pos;
    arrOut.clear();
    while (true) {
      skipWsAndComments();
      if (pos >= text.size()) {
        errOut = "nsx.toml:" + std::to_string(line) + ": unterminated array";
        return false;
      }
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
      errOut =
          "nsx.toml:" + std::to_string(line) + ": expected ',' or ']' in array";
      return false;
    }
  };

  auto expectEndOfLine = [&]() -> bool {
    skipHws();
    if (pos < text.size() && text[pos] == '#') {
      while (pos < text.size() && text[pos] != '\n')
        ++pos;
    }
    if (pos < text.size() && text[pos] == '\r')
      ++pos;
    if (pos == text.size())
      return true;
    if (text[pos] == '\n') {
      ++pos;
      ++line;
      return true;
    }
    errOut = "nsx.toml:" + std::to_string(line) + ": unexpected trailing tokens";
    return false;
  };

  while (true) {
    skipWsAndComments();
    if (pos >= text.size())
      break;
    if (text[pos] == '[') {
      ++pos;
      skipHws();
      size_t start = pos;
      while (pos < text.size() &&
             (std::isalnum(static_cast<unsigned char>(text[pos])) ||
              text[pos] == '_' || text[pos] == '-')) {
        ++pos;
      }
      std::string secName = text.substr(start, pos - start);
      skipHws();
      if (pos >= text.size() || text[pos] != ']' || secName.empty()) {
        errOut =
            "nsx.toml:" + std::to_string(line) + ": malformed table header";
        return false;
      }
      ++pos;
      if (!expectEndOfLine())
        return false;
      if (secName == "package") {
        if (seenPackage) {
          errOut = "nsx.toml:" + std::to_string(line) +
                   ": duplicate [package] table";
          return false;
        }
        seenPackage = true;
      } else if (secName == "build") {
        if (seenBuild) {
          errOut =
              "nsx.toml:" + std::to_string(line) + ": duplicate [build] table";
          return false;
        }
        seenBuild = true;
      } else {
        errOut = "nsx.toml:" + std::to_string(line) + ": unknown table [" +
                 secName + "]";
        return false;
      }
      section = secName;
      continue;
    }

    size_t kStart = pos;
    while (pos < text.size() &&
           (std::isalnum(static_cast<unsigned char>(text[pos])) ||
            text[pos] == '_' || text[pos] == '-')) {
      ++pos;
    }
    std::string key = text.substr(kStart, pos - kStart);
    if (key.empty()) {
      errOut =
          "nsx.toml:" + std::to_string(line) + ": expected key or table header";
      return false;
    }
    skipHws();
    if (pos >= text.size() || text[pos] != '=') {
      errOut = "nsx.toml:" + std::to_string(line) + ": expected '=' after key";
      return false;
    }
    ++pos;

    if (section == "package") {
      if (key == "name") {
        if (seenName) {
          errOut = "nsx.toml:" + std::to_string(line) + ": duplicate key 'name'";
          return false;
        }
        seenName = true;
        if (!parseString(out.packageName))
          return false;
      } else {
        errOut = "nsx.toml:" + std::to_string(line) +
                 ": unknown key '" + key + "' in [package]";
        return false;
      }
    } else if (section == "build") {
      if (key == "sources") {
        if (seenSources) {
          errOut =
              "nsx.toml:" + std::to_string(line) + ": duplicate key 'sources'";
          return false;
        }
        seenSources = true;
        if (!parseStringArray(out.sources))
          return false;
      } else if (key == "options") {
        if (seenOptions) {
          errOut =
              "nsx.toml:" + std::to_string(line) + ": duplicate key 'options'";
          return false;
        }
        seenOptions = true;
        if (!parseStringArray(out.options))
          return false;
      } else {
        errOut = "nsx.toml:" + std::to_string(line) +
                 ": unknown key '" + key + "' in [build]";
        return false;
      }
    } else {
      errOut = "nsx.toml:" + std::to_string(line) +
               ": key outside [package] or [build] table";
      return false;
    }

    if (!expectEndOfLine())
      return false;
  }

  if (!seenPackage || !seenName || out.packageName.empty() ||
      out.packageName.find('/') != std::string::npos ||
      out.packageName.find('\\') != std::string::npos) {
    errOut = "nsx.toml: missing or invalid [package].name";
    return false;
  }
  if (!seenBuild || !seenSources || out.sources.empty()) {
    errOut = "nsx.toml: missing or empty [build].sources";
    return false;
  }
  for (const auto &s : out.sources) {
    if (s.empty()) {
      errOut = "nsx.toml: [build].sources entries must not be empty";
      return false;
    }
  }
  return validateCircuitOptions(out.options, errOut);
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
    if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
      std::string text;
      if (!readTextFile(candidate, text, errOut))
        return false;
      out.manifestPath = fs::weakly_canonical(candidate, ec);
      if (ec)
        out.manifestPath = candidate;
      out.rootDir = out.manifestPath.parent_path();
      return parseManifestToml(text, out, errOut);
    }
    fs::path parent = cur.parent_path();
    if (parent == cur || parent.empty()) {
      errOut = "could not find nsx.toml in current directory or any parent directory";
      return false;
    }
    cur = parent;
  }
}

std::string findNsxc(const char *argv0) {
  if (const char *envPath = std::getenv("NSXC")) {
    if (envPath[0] != '\0' && llvm::sys::fs::can_execute(envPath))
      return envPath;
  }
  void *mainAddr = reinterpret_cast<void *>(&findNsxc);
  std::string selfExe = llvm::sys::fs::getMainExecutable(argv0, mainAddr);
  if (!selfExe.empty()) {
    fs::path sibling = fs::path(selfExe).parent_path() / "nsxc";
    if (llvm::sys::fs::can_execute(sibling.string()))
      return sibling.string();
  }
  std::error_code ec;
  fs::path argvSibling = fs::weakly_canonical(fs::path(argv0), ec).parent_path() / "nsxc";
  if (!ec && llvm::sys::fs::can_execute(argvSibling.string()))
    return argvSibling.string();
  if (auto found = llvm::sys::findProgramByName("nsxc"))
    return *found;
  return "";
}

int runNsxcWithManifest(const char *argv0, const Manifest &m, bool checkMode) {
  std::string nsxc = findNsxc(argv0);
  if (nsxc.empty()) {
    std::cerr << "nsx: could not locate nsxc executable\n";
    return 1;
  }

  std::error_code ec;
  fs::path origCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx: " << ec.message() << "\n";
    return 1;
  }

  fs::path targetDir = m.rootDir / "target";
  bool targetDirExisted = fs::exists(targetDir, ec);
  if (!checkMode && !targetDirExisted) {
    if (!fs::create_directories(targetDir, ec) && ec) {
      std::cerr << "nsx: cannot create target directory: " << ec.message()
                << "\n";
      return 1;
    }
  }

  // @req CLI-1.0-008
  fs::current_path(m.rootDir, ec);
  if (ec) {
    std::cerr << "nsx: cannot enter project root '" << m.rootDir.string()
              << "': " << ec.message() << "\n";
    return 1;
  }

  std::vector<std::string> ownedArgs;
  ownedArgs.push_back(nsxc);
  for (const auto &opt : m.options)
    ownedArgs.push_back(opt);
  std::string relOut = (fs::path("target") / (m.packageName + ".sv")).string();
  if (checkMode) {
    ownedArgs.push_back("--check");
  } else {
    ownedArgs.push_back("--output");
    ownedArgs.push_back(relOut);
  }
  for (const auto &src : m.sources)
    ownedArgs.push_back(src);

  llvm::SmallVector<llvm::StringRef> args;
  args.reserve(ownedArgs.size());
  for (const auto &s : ownedArgs)
    args.push_back(s);

  std::string execErr;
  int rc = llvm::sys::ExecuteAndWait(nsxc, args, std::nullopt, {}, 0, 0, &execErr);
  fs::current_path(origCwd, ec);

  if (rc != 0) {
    if (!execErr.empty())
      std::cerr << "nsx: failed executing nsxc: " << execErr << "\n";
    if (!checkMode && !targetDirExisted) {
      std::error_code rmEc;
      if (fs::is_empty(targetDir, rmEc))
        fs::remove(targetDir, rmEc);
    }
    return rc < 0 ? 1 : rc;
  }
  return 0;
}

// ============================================================================
// Source-preserving, idempotent NSL/NSX formatter (Step 1.2 / CLI-1.2-001..002)
// ============================================================================

struct FmtTok {
  enum class Kind {
    Newline,
    Directive,
    LineComment,
    BlockComment,
    StringLit,
    PercentMacro,
    Word,
    Punct,
  };
  Kind kind = Kind::Word;
  std::string text;
  bool spaceBefore = false; // only used for BlockComment exact adjacency
  bool spaceAfter = false;  // only used for BlockComment exact adjacency
};

bool isIdentStart(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentCont(unsigned char c) {
  return isIdentStart(c) || (c >= '0' && c <= '9');
}

bool isWordTokChar(unsigned char c) {
  return isIdentCont(c) || c == '$';
}

std::vector<FmtTok> lexForFormat(const std::string &srcNorm) {
  std::vector<FmtTok> toks;
  size_t n = srcNorm.size();
  size_t i = 0;
  bool atLineStart = true;

  auto pushWithCommentSpaces = [&](FmtTok::Kind k, std::string txt) {
    toks.push_back(FmtTok{k, std::move(txt), false, false});
    atLineStart = false;
  };

  while (i < n) {
    unsigned char c = static_cast<unsigned char>(srcNorm[i]);
    if (c == '\n') {
      toks.push_back(FmtTok{FmtTok::Kind::Newline, "\n", false, false});
      ++i;
      atLineStart = true;
      continue;
    }
    if (c == ' ' || c == '\t') {
      if (!toks.empty() && toks.back().kind == FmtTok::Kind::BlockComment)
        toks.back().spaceAfter = true;
      ++i;
      continue;
    }

    // Preprocessor directive at start of logical line
    if (atLineStart && c == '#') {
      size_t start = i;
      while (i < n) {
        if (srcNorm[i] == '\\' && i + 1 < n && srcNorm[i + 1] == '\n') {
          i += 2;
          continue;
        }
        if (srcNorm[i] == '\n')
          break;
        ++i;
      }
      std::string dir = srcNorm.substr(start, i - start);
      while (!dir.empty() && (dir.back() == ' ' || dir.back() == '\t'))
        dir.pop_back();
      pushWithCommentSpaces(FmtTok::Kind::Directive, std::move(dir));
      continue;
    }

    // Line comment
    if (c == '/' && i + 1 < n && srcNorm[i + 1] == '/') {
      size_t start = i;
      i += 2;
      while (i < n && srcNorm[i] != '\n')
        ++i;
      std::string lc = srcNorm.substr(start, i - start);
      while (!lc.empty() && (lc.back() == ' ' || lc.back() == '\t'))
        lc.pop_back();
      pushWithCommentSpaces(FmtTok::Kind::LineComment, std::move(lc));
      continue;
    }

    // Block comment
    if (c == '/' && i + 1 < n && srcNorm[i + 1] == '*') {
      bool spBefore = (i > 0 && (srcNorm[i - 1] == ' ' || srcNorm[i - 1] == '\t' ||
                                 srcNorm[i - 1] == '\n'));
      size_t start = i;
      i += 2;
      while (i + 1 < n && !(srcNorm[i] == '*' && srcNorm[i + 1] == '/'))
        ++i;
      if (i + 1 < n)
        i += 2;
      else
        i = n;
      bool spAfter = (i < n && (srcNorm[i] == ' ' || srcNorm[i] == '\t' ||
                                srcNorm[i] == '\n'));
      toks.push_back(FmtTok{FmtTok::Kind::BlockComment,
                            srcNorm.substr(start, i - start), spBefore, spAfter});
      atLineStart = false;
      continue;
    }

    // String literal
    if (c == '"') {
      size_t start = i++;
      while (i < n) {
        if (srcNorm[i] == '\\' && i + 1 < n) {
          i += 2;
          continue;
        }
        if (srcNorm[i] == '"' || srcNorm[i] == '\n') {
          if (srcNorm[i] == '"')
            ++i;
          break;
        }
        ++i;
      }
      pushWithCommentSpaces(FmtTok::Kind::StringLit,
                            srcNorm.substr(start, i - start));
      continue;
    }

    // %MACRO% expansion placeholder if closed on same line with identifier chars
    if (c == '%' && i + 1 < n && isIdentStart(static_cast<unsigned char>(srcNorm[i + 1]))) {
      size_t j = i + 2;
      while (j < n && isIdentCont(static_cast<unsigned char>(srcNorm[j])))
        ++j;
      if (j < n && srcNorm[j] == '%') {
        pushWithCommentSpaces(FmtTok::Kind::PercentMacro,
                              srcNorm.substr(i, j - i + 1));
        i = j + 1;
        continue;
      }
    }

    // Based/numeric/identifier literal (preserve 8'hA_5, W'h3, 1.5e-3, 0x1f intact)
    if (std::isdigit(c)) {
      size_t start = i;
      while (i < n && isWordTokChar(static_cast<unsigned char>(srcNorm[i])))
        ++i;
      if (i < n && srcNorm[i] == '.' && i + 1 < n &&
          std::isdigit(static_cast<unsigned char>(srcNorm[i + 1]))) {
        ++i;
        while (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i])))
          ++i;
        if (i < n && (srcNorm[i] == 'e' || srcNorm[i] == 'E')) {
          size_t ePos = i++;
          if (i < n && (srcNorm[i] == '+' || srcNorm[i] == '-'))
            ++i;
          if (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i]))) {
            while (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i])))
              ++i;
          } else {
            i = ePos;
          }
        }
      } else if (i < n && srcNorm[i] == '\'' && i + 1 < n &&
                 srcNorm[i + 1] != '(' && srcNorm[i + 1] != '{') {
        size_t qPos = i + 1;
        if (srcNorm[qPos] == 's' || srcNorm[qPos] == 'S')
          ++qPos;
        if (qPos < n &&
            (srcNorm[qPos] == 'b' || srcNorm[qPos] == 'B' ||
             srcNorm[qPos] == 'o' || srcNorm[qPos] == 'O' ||
             srcNorm[qPos] == 'd' || srcNorm[qPos] == 'D' ||
             srcNorm[qPos] == 'h' || srcNorm[qPos] == 'H')) {
          i = qPos + 1;
          while (i < n && (isWordTokChar(static_cast<unsigned char>(srcNorm[i])) ||
                           srcNorm[i] == '?'))
            ++i;
        }
      }
      pushWithCommentSpaces(FmtTok::Kind::Word, srcNorm.substr(start, i - start));
      continue;
    }

    if (isIdentStart(c) || c == '$') {
      size_t start = i++;
      while (i < n && isWordTokChar(static_cast<unsigned char>(srcNorm[i])))
        ++i;
      // Named width based literal e.g. W'h3
      if (i < n && srcNorm[i] == '\'' && i + 1 < n &&
          srcNorm[i + 1] != '(' && srcNorm[i + 1] != '{') {
        size_t qPos = i + 1;
        if (srcNorm[qPos] == 's' || srcNorm[qPos] == 'S')
          ++qPos;
        if (qPos < n &&
            (srcNorm[qPos] == 'b' || srcNorm[qPos] == 'B' ||
             srcNorm[qPos] == 'o' || srcNorm[qPos] == 'O' ||
             srcNorm[qPos] == 'd' || srcNorm[qPos] == 'D' ||
             srcNorm[qPos] == 'h' || srcNorm[qPos] == 'H')) {
          i = qPos + 1;
          while (i < n && (isWordTokChar(static_cast<unsigned char>(srcNorm[i])) ||
                           srcNorm[i] == '?'))
            ++i;
        }
      }
      pushWithCommentSpaces(FmtTok::Kind::Word, srcNorm.substr(start, i - start));
      continue;
    }

    // Multi-char operators
    auto match2 = [&](const char *op) {
      if (i + 1 < n && srcNorm[i] == op[0] && srcNorm[i + 1] == op[1]) {
        pushWithCommentSpaces(FmtTok::Kind::Punct, op);
        i += 2;
        return true;
      }
      return false;
    };
    if (match2(":=") || match2("++") || match2("--") || match2("==") ||
        match2("!=") || match2("<=") || match2(">=") || match2("<<") ||
        match2(">>") || match2("&&") || match2("||") || match2("~&") ||
        match2("~|") || match2("~^"))
      continue;

    pushWithCommentSpaces(FmtTok::Kind::Punct, std::string(1, srcNorm[i++]));
  }
  return toks;
}

bool isBinaryOrAssignOp(const std::string &p) {
  return p == "=" || p == ":=" || p == "+" || p == "-" || p == "*" ||
         p == "/" || p == "%" || p == "&" || p == "|" || p == "^" ||
         p == "<<" || p == ">>" || p == "<" || p == "<=" || p == ">" ||
         p == ">=" || p == "==" || p == "!=" || p == "&&" || p == "||" ||
         p == "~&" || p == "~|" || p == "~^" || p == "?";
}

bool isUnaryOp(const std::string &p) {
  return p == "~" || p == "!" || p == "~&" || p == "~|" || p == "~^";
}

bool isValueEndToken(const FmtTok &t) {
  if (t.kind == FmtTok::Kind::Word || t.kind == FmtTok::Kind::StringLit ||
      t.kind == FmtTok::Kind::PercentMacro)
    return true;
  if (t.kind == FmtTok::Kind::Punct &&
      (t.text == ")" || t.text == "]" || t.text == "}" ||
       t.text == "++" || t.text == "--"))
    return true;
  return false;
}

bool isKeywordNeedingParenSpace(const std::string &w) {
  return w == "if" || w == "for" || w == "while" || w == "generate";
}

bool isBlockHeaderKeyword(const std::string &w) {
  return w == "declare" || w == "module" || w == "struct" || w == "func" ||
         w == "proc" || w == "state" || w == "seq" || w == "_init" ||
         w == "alt" || w == "any" || w == "else" || w == "if" || w == "for" ||
         w == "while" || w == "generate";
}

bool needsSpaceBetween(const FmtTok &prev, const FmtTok &cur,
                       const FmtTok *prevPrev, bool colonIsLabelOrPortOrBranch,
                       bool unarySign) {
  if (cur.kind == FmtTok::Kind::LineComment)
    return true;
  if (cur.kind == FmtTok::Kind::BlockComment)
    return cur.spaceBefore;
  if (prev.kind == FmtTok::Kind::BlockComment)
    return prev.spaceAfter;
  if (prev.kind == FmtTok::Kind::Directive || cur.kind == FmtTok::Kind::Directive)
    return true;

  auto prevIsWordLike =
      (prev.kind == FmtTok::Kind::Word || prev.kind == FmtTok::Kind::StringLit ||
       prev.kind == FmtTok::Kind::PercentMacro);
  auto curIsWordLike =
      (cur.kind == FmtTok::Kind::Word || cur.kind == FmtTok::Kind::StringLit ||
       cur.kind == FmtTok::Kind::PercentMacro);

  if (prevIsWordLike && curIsWordLike)
    return true;

  // Cast prefixes: 4'(x), 4#(x)
  if (prev.kind == FmtTok::Kind::Word && cur.kind == FmtTok::Kind::Punct &&
      (cur.text == "'" || cur.text == "#"))
    return false;
  if (prev.kind == FmtTok::Kind::Punct &&
      (prev.text == "'" || prev.text == "#") && cur.kind == FmtTok::Kind::Punct &&
      cur.text == "(")
    return false;

  // Concat replication: N{x} when prev is digits and cur is '{' (inline)
  if (prev.kind == FmtTok::Kind::Word && !prev.text.empty() &&
      std::isdigit(static_cast<unsigned char>(prev.text[0])) &&
      cur.kind == FmtTok::Kind::Punct && cur.text == "{")
    return false;

  if (prev.kind == FmtTok::Kind::Punct && prev.text == ".")
    return false;
  if (cur.kind == FmtTok::Kind::Punct && cur.text == ".")
    return false;

  if (prev.kind == FmtTok::Kind::Punct &&
      (prev.text == "(" || prev.text == "["))
    return false;
  if (cur.kind == FmtTok::Kind::Punct &&
      (cur.text == ")" || cur.text == "]" || cur.text == ";" ||
       cur.text == "," || cur.text == "++" || cur.text == "--"))
    return false;

  if (cur.kind == FmtTok::Kind::Punct && cur.text == "(")
    return prev.kind == FmtTok::Kind::Word &&
           (isKeywordNeedingParenSpace(prev.text) || prev.text == "return");
  if (cur.kind == FmtTok::Kind::Punct && cur.text == "[")
    return false;

  if (prev.kind == FmtTok::Kind::Punct && prev.text == ",")
    return true;
  if (prev.kind == FmtTok::Kind::Punct && prev.text == ";")
    return true;

  if (prev.kind == FmtTok::Kind::Punct && prev.text == ":")
    return colonIsLabelOrPortOrBranch || isValueEndToken(*prevPrev) ||
           (prevPrev && prevPrev->kind == FmtTok::Kind::Punct);

  if (cur.kind == FmtTok::Kind::Punct && cur.text == ":") {
    // Label `lbl:` stays attached to `lbl`; ternary `? a : b` and `func_in f(x) : y` have space
    return !colonIsLabelOrPortOrBranch;
  }

  if (cur.kind == FmtTok::Kind::Punct && isBinaryOrAssignOp(cur.text)) {
    if ((cur.text == "+" || cur.text == "-") && unarySign)
      return !(prev.kind == FmtTok::Kind::Punct &&
               (prev.text == "(" || prev.text == "[" || prev.text == "{"));
    return true;
  }
  if (prev.kind == FmtTok::Kind::Punct && isBinaryOrAssignOp(prev.text)) {
    if ((prev.text == "+" || prev.text == "-") && unarySign)
      return false;
    return true;
  }

  if (prev.kind == FmtTok::Kind::Punct && isUnaryOp(prev.text))
    return false;
  if (cur.kind == FmtTok::Kind::Punct && isUnaryOp(cur.text))
    return prevIsWordLike ||
           (prev.kind == FmtTok::Kind::Punct && prev.text == "=");

  if (cur.kind == FmtTok::Kind::Punct && cur.text == "{") {
    if (prev.kind == FmtTok::Kind::Punct && prev.text == "{")
      return true;
    return true;
  }
  if (cur.kind == FmtTok::Kind::Punct && cur.text == "}") {
    if (prev.kind == FmtTok::Kind::Punct && prev.text == "{")
      return false;
    return true;
  }
  if (prev.kind == FmtTok::Kind::Punct && prev.text == "{")
    return true;
  if (prev.kind == FmtTok::Kind::Punct && prev.text == "}")
    return cur.kind == FmtTok::Kind::Punct && cur.text == ";" ? false : true;

  return true;
}

// @req CLI-1.2-001
// @req CLI-1.2-002
std::string formatNsxSource(const std::string &rawInput) {
  std::string norm;
  norm.reserve(rawInput.size());
  for (size_t i = 0; i < rawInput.size(); ++i) {
    if (rawInput[i] == '\r') {
      if (i + 1 < rawInput.size() && rawInput[i + 1] == '\n')
        ++i;
      norm.push_back('\n');
    } else {
      norm.push_back(rawInput[i]);
    }
  }

  std::vector<FmtTok> toks = lexForFormat(norm);

  // Strip trailing EOF blank lines first for clean boundary normalization.
  while (!toks.empty() && toks.back().kind == FmtTok::Kind::Newline)
    toks.pop_back();
  size_t firstNonNl = 0;
  while (firstNonNl < toks.size() && toks[firstNonNl].kind == FmtTok::Kind::Newline)
    ++firstNonNl;
  if (firstNonNl > 0)
    toks.erase(toks.begin(), toks.begin() + static_cast<std::ptrdiff_t>(firstNonNl));
  if (toks.empty())
    return "";

  enum class BraceKind { NormalBlock, StructBlock, SelectionBlock, Inline };
  enum class ParenOwner { None, Header };
  struct BraceEntry {
    BraceKind kind = BraceKind::NormalBlock;
    int savedParenDepth = 0;
    int savedBracketDepth = 0;
    int savedTernaryDepth = 0;
    bool savedInExpr = false;
  };

  std::vector<BraceEntry> braceStack;
  std::vector<ParenOwner> parenStack;
  int bracketDepth = 0;
  int inlineBraceDepth = 0;
  int ternaryDepth = 0;
  bool inExpr = false;
  std::string stmtHeadWord;
  std::string prevCodeWord;

  std::string out;
  out.reserve(norm.size() + 64);

  auto indentStr = [&](int depth) {
    return std::string(static_cast<size_t>(std::max(0, depth) * 4), ' ');
  };
  auto currentBlockDepth = [&]() -> int {
    int d = 0;
    for (const auto &b : braceStack) {
      if (b.kind != BraceKind::Inline)
        ++d;
    }
    return d;
  };

  bool atLineStart = true;
  bool pendingNewline = false;
  int consecutiveBlankLines = 0;
  const FmtTok *lastCodeTok = nullptr;
  const FmtTok *prevLastCodeTok = nullptr;
  const FmtTok *lastLineTok = nullptr;

  auto flushLineBreak = [&](bool blank) {
    if (!out.empty() && out.back() != '\n')
      out.push_back('\n');
    if (blank) {
      if (consecutiveBlankLines < 1 && !out.empty()) {
        out.push_back('\n');
        ++consecutiveBlankLines;
      }
    } else {
      consecutiveBlankLines = 0;
    }
    atLineStart = true;
    lastLineTok = nullptr;
  };

  auto nextCodeIndex = [&](size_t from) -> size_t {
    for (size_t k = from; k < toks.size(); ++k) {
      if (toks[k].kind != FmtTok::Kind::Newline &&
          toks[k].kind != FmtTok::Kind::LineComment &&
          toks[k].kind != FmtTok::Kind::BlockComment &&
          toks[k].kind != FmtTok::Kind::Directive)
        return k;
    }
    return toks.size();
  };

  auto findMatchingRBrace = [&](size_t lbraceIdx) -> size_t {
    int depth = 1;
    for (size_t k = lbraceIdx + 1; k < toks.size(); ++k) {
      if (toks[k].kind == FmtTok::Kind::Punct) {
        if (toks[k].text == "{")
          ++depth;
        else if (toks[k].text == "}") {
          --depth;
          if (depth == 0)
            return k;
        }
      }
    }
    return toks.size();
  };

  auto classifyLBrace = [&](size_t idx) -> BraceKind {
    if (!parenStack.empty() || bracketDepth > 0 || inlineBraceDepth > 0 || inExpr)
      return BraceKind::Inline;
    if (lastCodeTok && lastCodeTok->kind == FmtTok::Kind::Punct &&
        lastCodeTok->text == ".")
      return BraceKind::Inline;
    if (stmtHeadWord == "struct")
      return BraceKind::StructBlock;
    if (stmtHeadWord == "alt" || stmtHeadWord == "any")
      return BraceKind::SelectionBlock;
    if (!stmtHeadWord.empty() && isBlockHeaderKeyword(stmtHeadWord))
      return BraceKind::NormalBlock;
    // At statement start inside a block: { a, b } = expr; vs { stmt1; stmt2; }
    size_t ridx = findMatchingRBrace(idx);
    size_t after = nextCodeIndex(ridx + 1);
    if (after < toks.size() && toks[after].kind == FmtTok::Kind::Punct &&
        (toks[after].text == "=" || toks[after].text == ":=")) {
      return BraceKind::Inline;
    }
    return BraceKind::NormalBlock;
  };

  for (size_t idx = 0; idx < toks.size(); ++idx) {
    const FmtTok &tok = toks[idx];

    if (tok.kind == FmtTok::Kind::Newline) {
      if (pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      } else if (!atLineStart) {
        flushLineBreak(false);
      } else {
        // Explicit blank line present in input: preserve up to 1 blank line.
        if (!out.empty() && consecutiveBlankLines < 1) {
          out.push_back('\n');
          ++consecutiveBlankLines;
        }
      }
      continue;
    }

    if (tok.kind == FmtTok::Kind::Directive) {
      if (!atLineStart || pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      }
      out += tok.text;
      atLineStart = false;
      pendingNewline = true;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;
      continue;
    }

    if (tok.kind == FmtTok::Kind::LineComment) {
      if (atLineStart) {
        // Check if this standalone comment precedes '}' and should match '}' indent
        size_t nxt = nextCodeIndex(idx + 1);
        int ind = currentBlockDepth();
        if (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Punct &&
            toks[nxt].text == "}" && !braceStack.empty() &&
            braceStack.back().kind != BraceKind::Inline) {
          // If the first non-newline token after this comment is '}' check:
          bool directlyBeforeClose = false;
          for (size_t k = idx + 1; k < toks.size(); ++k) {
            if (toks[k].kind == FmtTok::Kind::Newline ||
                toks[k].kind == FmtTok::Kind::LineComment ||
                toks[k].kind == FmtTok::Kind::BlockComment)
              continue;
            directlyBeforeClose =
                (toks[k].kind == FmtTok::Kind::Punct && toks[k].text == "}");
            break;
          }
          if (directlyBeforeClose && ind > 0 && idx == nxt - 1)
            --ind;
        }
        out += indentStr(ind);
        out += tok.text;
      } else {
        out += " ";
        out += tok.text;
      }
      atLineStart = false;
      pendingNewline = true;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;
      continue;
    }

    if (tok.kind == FmtTok::Kind::BlockComment) {
      if (pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      }
      if (atLineStart) {
        out += indentStr(currentBlockDepth());
        out += tok.text;
      } else {
        if (lastLineTok && tok.spaceBefore)
          out += " ";
        out += tok.text;
      }
      atLineStart = false;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;
      continue;
    }

    // Handle code token
    if (tok.kind == FmtTok::Kind::Punct && tok.text == "{") {
      BraceKind bk = classifyLBrace(idx);
      if (pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      }
      if (atLineStart)
        out += indentStr(currentBlockDepth());
      else if (lastLineTok &&
               needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok, false, false))
        out += " ";
      out += "{";
      atLineStart = false;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;

      braceStack.push_back(BraceEntry{bk, static_cast<int>(parenStack.size()),
                                      bracketDepth, ternaryDepth, inExpr});
      if (bk == BraceKind::Inline) {
        ++inlineBraceDepth;
      } else {
        inExpr = false;
        stmtHeadWord.clear();
        // Check if empty block `{}` immediately closed by `}`
        size_t nxt = nextCodeIndex(idx + 1);
        if (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Punct &&
            toks[nxt].text == "}") {
          // Allow `{}` or `{ ... }` to collapse cleanly only if empty
          bool hasCommentsBetween = false;
          for (size_t k = idx + 1; k < nxt; ++k) {
            if (toks[k].kind != FmtTok::Kind::Newline) {
              hasCommentsBetween = true;
              break;
            }
          }
          if (!hasCommentsBetween)
            pendingNewline = false;
          else
            pendingNewline = true;
        } else {
          pendingNewline = true;
        }
      }
      prevLastCodeTok = lastCodeTok;
      lastCodeTok = &tok;
      continue;
    }

    if (tok.kind == FmtTok::Kind::Punct && tok.text == "}") {
      BraceEntry entry;
      if (!braceStack.empty()) {
        entry = braceStack.back();
        braceStack.pop_back();
      } else {
        entry.kind = BraceKind::NormalBlock;
      }

      if (entry.kind == BraceKind::Inline) {
        inlineBraceDepth = std::max(0, inlineBraceDepth - 1);
        if (pendingNewline) {
          flushLineBreak(false);
          pendingNewline = false;
        }
        if (atLineStart)
          out += indentStr(currentBlockDepth());
        else if (lastLineTok &&
                 needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok, false,
                                   false))
          out += " ";
        out += "}";
        atLineStart = false;
        lastLineTok = &tok;
        consecutiveBlankLines = 0;
        prevLastCodeTok = lastCodeTok;
        lastCodeTok = &tok;
        continue;
      }

      // Closing a block brace: check if directly paired `{}` on same line
      bool immediateEmpty =
          (lastLineTok && lastLineTok->kind == FmtTok::Kind::Punct &&
           lastLineTok->text == "{");
      if (!immediateEmpty && (!atLineStart || pendingNewline)) {
        flushLineBreak(false);
        pendingNewline = false;
      }
      if (atLineStart)
        out += indentStr(currentBlockDepth());
      out += "}";
      atLineStart = false;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;
      inExpr = false;
      stmtHeadWord.clear();

      // Struct closing `};` stays together; `else` after `}` stays on next/same check
      size_t nxt = nextCodeIndex(idx + 1);
      bool keepSemicolonTogether =
          (entry.kind == BraceKind::StructBlock && nxt < toks.size() &&
           toks[nxt].kind == FmtTok::Kind::Punct && toks[nxt].text == ";");
      bool nextIsElse =
          (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Word &&
           toks[nxt].text == "else");
      if (!keepSemicolonTogether && !nextIsElse)
        pendingNewline = true;

      prevLastCodeTok = lastCodeTok;
      lastCodeTok = &tok;
      continue;
    }

    if (pendingNewline) {
      flushLineBreak(false);
      pendingNewline = false;
    }

    // Track punctuation state for colon & unary operators
    bool isUnarySign = false;
    if (tok.kind == FmtTok::Kind::Punct &&
        (tok.text == "+" || tok.text == "-")) {
      isUnarySign = (!lastCodeTok) ||
                    (lastCodeTok->kind == FmtTok::Kind::Punct &&
                     !isValueEndToken(*lastCodeTok)) ||
                    (lastCodeTok->kind == FmtTok::Kind::Word &&
                     lastCodeTok->text == "return");
    }

    bool colonSpecial = false;
    if ((tok.kind == FmtTok::Kind::Punct && tok.text == ":") ||
        (lastLineTok && lastLineTok->kind == FmtTok::Kind::Punct &&
         lastLineTok->text == ":")) {
      if (ternaryDepth == 0 && parenStack.empty() && bracketDepth == 0 &&
          inlineBraceDepth == 0) {
        colonSpecial = true; // label `lbl:` or alt/any branch `c:`
      }
    }

    // Continuation indent inside multi-line statements (e.g. `q =\n // note\n a;`)
    int lineIndent = currentBlockDepth();
    if (atLineStart && (inExpr || !parenStack.empty() || bracketDepth > 0) &&
        !(tok.kind == FmtTok::Kind::Punct && tok.text == ";")) {
      lineIndent += 1;
    }
    if (atLineStart)
      out += indentStr(lineIndent);
    else if (lastLineTok &&
             needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok, colonSpecial,
                               isUnarySign))
      out += " ";

    out += tok.text;
    atLineStart = false;
    lastLineTok = &tok;
    consecutiveBlankLines = 0;

    // Update syntax state machine after emitting `tok`
    if (tok.kind == FmtTok::Kind::Word) {
      if (stmtHeadWord.empty() && parenStack.empty() && bracketDepth == 0 &&
          inlineBraceDepth == 0 && !inExpr) {
        stmtHeadWord = tok.text;
      }
      if (tok.text == "return")
        inExpr = true;
      else if (tok.text == "else") {
        inExpr = false;
        stmtHeadWord = "else";
      }
      prevCodeWord = tok.text;
    } else if (tok.kind == FmtTok::Kind::Punct) {
      if (tok.text == "(") {
        bool hdr = parenStack.empty() && !prevCodeWord.empty() &&
                   isKeywordNeedingParenSpace(prevCodeWord) &&
                   (!inExpr || stmtHeadWord == "if" || stmtHeadWord == "for" ||
                    stmtHeadWord == "while" || stmtHeadWord == "generate");
        parenStack.push_back(hdr ? ParenOwner::Header : ParenOwner::None);
      } else if (tok.text == ")") {
        ParenOwner owner = ParenOwner::None;
        if (!parenStack.empty()) {
          owner = parenStack.back();
          parenStack.pop_back();
        }
        if (owner == ParenOwner::Header && parenStack.empty()) {
          inExpr = false;
        }
      } else if (tok.text == "[") {
        ++bracketDepth;
      } else if (tok.text == "]") {
        bracketDepth = std::max(0, bracketDepth - 1);
      } else if (tok.text == "=" || tok.text == ":=") {
        inExpr = true;
      } else if (tok.text == "?") {
        ++ternaryDepth;
      } else if (tok.text == ":") {
        if (ternaryDepth > 0) {
          --ternaryDepth;
        } else if (parenStack.empty() && bracketDepth == 0 &&
                   inlineBraceDepth == 0) {
          inExpr = false;
          stmtHeadWord.clear();
          if (!braceStack.empty() &&
              braceStack.back().kind == BraceKind::SelectionBlock) {
            // Keep `cond: stmt;` on same line unless next is comment/newline/{
            size_t nxt = nextCodeIndex(idx + 1);
            if (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Punct &&
                toks[nxt].text == "{") {
              // block branch will open on this line or indented lines
            }
          }
        }
      } else if (tok.text == ";" && parenStack.empty() && bracketDepth == 0 &&
                 inlineBraceDepth == 0) {
        inExpr = false;
        ternaryDepth = 0;
        stmtHeadWord.clear();
        prevCodeWord.clear();
        pendingNewline = true;
      }
    }

    prevLastCodeTok = lastCodeTok;
    lastCodeTok = &tok;
  }

  if (!out.empty() && out.back() != '\n')
    out.push_back('\n');
  // Strip trailing blank lines at EOF while keeping final newline
  while (out.size() >= 2 && out[out.size() - 1] == '\n' &&
         out[out.size() - 2] == '\n') {
    out.pop_back();
  }
  return out;
}

// ============================================================================
// Subcommands
// ============================================================================

// @req CLI-1.0-001
// @req CLI-3.0-003
int cmdNew(const std::vector<std::string> &args) {
  for (const auto &a : args) {
    if (!a.empty() && a[0] == '-') {
      std::cerr << "nsx new: unknown option '" << a << "'\n";
      return 1;
    }
  }
  if (args.size() != 1) {
    std::cerr << "nsx new: expected exactly one project name\n";
    return 1;
  }
  const std::string &name = args[0];
  if (name.empty() || name.find('/') != std::string::npos ||
      name.find('\\') != std::string::npos || name == "." || name == "..") {
    std::cerr << "nsx new: invalid project name '" << name << "'\n";
    return 1;
  }

  std::error_code ec;
  fs::path projDir(name);
  if (fs::exists(projDir, ec)) {
    std::cerr << "nsx new: path already exists: " << name << "\n";
    return 1;
  }
  fs::path srcDir = projDir / "src";
  if (!fs::create_directories(srcDir, ec) && ec) {
    std::cerr << "nsx new: failed creating directory '" << srcDir.string()
              << "': " << ec.message() << "\n";
    return 1;
  }

  std::string toml = "[package]\nname = \"" + name +
                     "\"\n\n[build]\nsources = [\"src/main.nsl\"]\n";
  std::string mainNsl =
      "declare main {\n"
      "    input a[8];\n"
      "    output y[8];\n"
      "}\n\n"
      "module main {\n"
      "    y = a;\n"
      "}\n";

  std::string err;
  if (!writeTextFile(projDir / "nsx.toml", toml, err) ||
      !writeTextFile(srcDir / "main.nsl", mainNsl, err)) {
    std::cerr << "nsx new: " << err << "\n";
    return 1;
  }
  return 0;
}

int cmdFmt(const std::vector<std::string> &args) {
  bool checkOnly = false;
  for (const auto &a : args) {
    if (a == "--check") {
      // @req CLI-1.0-003
      checkOnly = true;
    } else {
      // @req CLI-3.0-002
      std::cerr << "nsx fmt: unknown option '" << a << "'\n";
      return checkOnly || a.rfind("--", 0) == 0 ? 2 : 2;
    }
  }

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx fmt: " << err << "\n";
    return 2;
  }

  struct FmtFile {
    std::string relPath;
    fs::path absPath;
    std::string original;
    std::string formatted;
  };
  std::vector<FmtFile> files;
  files.reserve(m.sources.size());

  PreprocessorOptions ppOpts;
  ppOpts.includeDirs.push_back(m.rootDir.string());
  DiagnosticEngine diag;

  // @req CLI-1.2-003
  // Pass 1: Read & syntax-check ALL sources before modifying anything
  for (const auto &rel : m.sources) {
    fs::path absP = (m.rootDir / rel).lexically_normal();
    std::string orig;
    if (!readTextFile(absP, orig, err)) {
      // @req CLI-1.2-004
      std::cerr << "nsx fmt: " << err << "\n";
      return 2;
    }

    PreprocessorOptions filePpOpts = ppOpts;
    filePpOpts.includeDirs.push_back(absP.parent_path().string());
    std::vector<std::string> reqIds;
    auto pp = preprocessSource(rel, orig, filePpOpts, diag, reqIds);
    size_t prevDiags = diag.diags.size();
    auto toks = tokenize(rel, pp.used ? pp.text : orig, diag, reqIds);
    auto remapLoc = [&](SourceLoc &loc) {
      if (!pp.used || pp.lineOrigins.empty())
        return;
      if (loc.line >= 1 &&
          static_cast<size_t>(loc.line) <= pp.lineOrigins.size()) {
        const auto &origLoc = pp.lineOrigins[static_cast<size_t>(loc.line) - 1];
        loc.file = origLoc.file;
        loc.line = origLoc.line;
      }
    };
    for (size_t di = prevDiags; di < diag.diags.size(); ++di)
      remapLoc(diag.diags[di].loc);
    for (auto &t : toks)
      remapLoc(t.loc);
    if (!diag.hasError) {
      (void)parseSourceUnit(toks, diag, reqIds);
    }

    files.push_back(FmtFile{rel, std::move(absP), std::move(orig), ""});
  }

  if (diag.hasError) {
    // @req CLI-1.2-007
    // @req CLI-3.0-001
    // @req CLI-3.0-004
    for (const auto &d : diag.diags) {
      std::cerr << d.loc.file << ":" << d.loc.line << ":" << d.loc.column
                << ": error [" << d.code << "]: " << d.reason << "\n";
    }
    return 2;
  }

  // @req CLI-1.2-001
  // @req CLI-1.2-002
  // Pass 2: Format and verify idempotence
  std::vector<size_t> changedIndices;
  for (size_t i = 0; i < files.size(); ++i) {
    files[i].formatted = formatNsxSource(files[i].original);
    std::string second = formatNsxSource(files[i].formatted);
    if (second != files[i].formatted) {
      // Fall back carefully or report internal non-idempotence bug
      std::cerr << "nsx fmt: internal error: non-idempotent format on '"
                << files[i].relPath << "'\n";
      return 2;
    }
    if (files[i].formatted != files[i].original)
      changedIndices.push_back(i);
  }

  // Pass 3: Check or selective write-back
  if (checkOnly) {
    // @req CLI-1.0-004
    for (size_t idx : changedIndices)
      std::cout << files[idx].relPath << "\n";
    // @req CLI-1.2-005
    // @req CLI-1.2-006
    return changedIndices.empty() ? 0 : 1;
  }

  // @req CLI-1.0-002
  for (size_t idx : changedIndices) {
    if (!writeTextFile(files[idx].absPath, files[idx].formatted, err)) {
      std::cerr << "nsx fmt: " << err << "\n";
      return 2;
    }
  }
  // @req CLI-3.0-003
  return 0;
}

int cmdCheckOrBuild(const char *argv0, const std::vector<std::string> &args,
                    bool checkMode) {
  if (!args.empty()) {
    // @req CLI-3.0-002
    std::cerr << "nsx " << (checkMode ? "check" : "build")
              << ": unexpected argument '" << args.front() << "'\n";
    return 1;
  }
  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    // @req CLI-3.0-001
    std::cerr << "nsx: " << err << "\n";
    return 1;
  }
  // @req CLI-1.0-005
  // @req CLI-1.0-006
  // @req CLI-3.0-004
  return runNsxcWithManifest(argv0, m, checkMode);
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "nsx: missing subcommand\n";
    printHelp();
    return 1;
  }

  std::string cmd = argv[1];
  if (cmd == "--help" || cmd == "-h") {
    printHelp();
    return 0;
  }
  if (cmd == "--version") {
    std::cout << "nsx 0.1.0\n";
    return 0;
  }

  std::vector<std::string> subArgs;
  for (int i = 2; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--help" || a == "-h") {
      printHelp();
      return 0;
    }
    subArgs.push_back(std::move(a));
  }

  if (cmd == "new")
    return cmdNew(subArgs);
  if (cmd == "fmt")
    return cmdFmt(subArgs);
  if (cmd == "check")
    return cmdCheckOrBuild(argv[0], subArgs, /*checkMode=*/true);
  if (cmd == "build")
    return cmdCheckOrBuild(argv[0], subArgs, /*checkMode=*/false);

  std::cerr << "nsx: unknown subcommand '" << cmd << "'\n";
  return 1;
}
