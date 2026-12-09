// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/Manifest.h"

#include "nsx/Driver/SourceDriver.h"

#include <cctype>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::driver {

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
      if (!isValidNsxIdentifier(*v)) {
        errOut = "build.options: invalid --clock-name identifier '" + *v + "'";
        return false;
      }
    } else if (opt == "--reset-name") {
      const std::string *v = needVal(opt);
      if (!v)
        return false;
      if (!isValidNsxIdentifier(*v)) {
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

} // namespace nsx::driver
