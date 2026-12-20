// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/Manifest.h"

#include "nsx/Driver/SourceDriver.h"

#include <array>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::driver {

namespace {

struct CircuitOptionRule {
  std::string_view flag;
  std::string_view allowed1;
  std::string_view allowed2;
  bool isIdentifier;
};

constexpr std::array<CircuitOptionRule, 7> kCircuitOptionRules = {{
    {"--clock-edge", "rising", "falling", false},
    {"--reset-polarity", "active-high", "active-low", false},
    {"--reset-mode", "async", "sync", false},
    {"--clock-name", "", "", true},
    {"--reset-name", "", "", true},
    {"--target", "synth", "sim", false},
    {"--compat", "strict", "nsl", false},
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

struct ManifestTomlParser {
  const std::string &text;
  Manifest &out;
  std::string &errOut;
  size_t pos = 0;
  int line = 1;
  std::string section;
  bool seenPackage = false;
  bool seenBuild = false;
  bool seenName = false;
  bool seenSources = false;
  bool seenOptions = false;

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

  bool parseTableHeader() {
    ++pos;
    skipHws();
    std::string secName = readIdentifier();
    skipHws();
    if (pos >= text.size() || text[pos] != ']' || secName.empty())
      return failAtLine("malformed table header");
    ++pos;
    if (!expectEndOfLine())
      return false;
    if (secName == "package") {
      if (seenPackage)
        return failAtLine("duplicate [package] table");
      seenPackage = true;
    } else if (secName == "build") {
      if (seenBuild)
        return failAtLine("duplicate [build] table");
      seenBuild = true;
    } else {
      return failAtLine("unknown table [" + secName + "]");
    }
    section = std::move(secName);
    return true;
  }

  bool parsePackageEntry(const std::string &key) {
    if (key != "name")
      return failAtLine("unknown key '" + key + "' in [package]");
    if (seenName)
      return failAtLine("duplicate key 'name'");
    seenName = true;
    return parseString(out.packageName);
  }

  bool parseBuildEntry(const std::string &key) {
    if (key == "sources") {
      if (seenSources)
        return failAtLine("duplicate key 'sources'");
      seenSources = true;
      return parseStringArray(out.sources);
    }
    if (key == "options") {
      if (seenOptions)
        return failAtLine("duplicate key 'options'");
      seenOptions = true;
      return parseStringArray(out.options);
    }
    return failAtLine("unknown key '" + key + "' in [build]");
  }

  bool parseKeyValue() {
    std::string key = readIdentifier();
    if (key.empty())
      return failAtLine("expected key or table header");
    skipHws();
    if (pos >= text.size() || text[pos] != '=')
      return failAtLine("expected '=' after key");
    ++pos;

    bool ok = false;
    if (section == "package") {
      ok = parsePackageEntry(key);
    } else if (section == "build") {
      ok = parseBuildEntry(key);
    } else {
      return failAtLine("key outside [package] or [build] table");
    }
    if (!ok)
      return false;
    return expectEndOfLine();
  }

  bool validateParsedManifest() const {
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

} // namespace

// @req CLI-1.1-003
// @req CLI-3.0-002
bool validateCircuitOptions(const std::vector<std::string> &opts,
                            std::string &errOut) {
  for (size_t i = 0; i < opts.size(); ++i) {
    const std::string &opt = opts[i];
    if (opt.rfind("--compat=", 0) == 0) {
      const CircuitOptionRule *rule = findCircuitOptionRule("--compat");
      if (!checkCircuitOptionValue(*rule, opt.substr(9), errOut))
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

// Strict TOML subset parser for nsx.toml ([package].name, [build].sources,
// optional [build].options).
// @req CLI-1.1-001
// @req CLI-1.1-002
// @req CLI-1.1-003
bool parseManifestToml(const std::string &text, Manifest &out,
                       std::string &errOut) {
  ManifestTomlParser parser{text, out, errOut};
  return parser.parse();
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
      errOut =
          "could not find nsx.toml in current directory or any parent directory";
      return false;
    }
    cur = parent;
  }
}

} // namespace nsx::driver
