// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Preprocessor.h"

#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

namespace nsx::fe {

namespace {

constexpr unsigned kMaxIncludeDepth = 64;
constexpr unsigned kMaxExpandDepth = 64;

struct LogicalLine {
  std::string text;
  int physLine = 1;
};

struct MacroDef {
  bool isFunctionLike = false;
  bool isVariadic = false;
  std::vector<std::string> params;
  std::string body;
};

struct CondFrame {
  bool parentActive = true;
  bool anyTaken = false;
  bool currentActive = true;
  bool seenElse = false;
  SourceLoc openLoc;
};

bool isIdentStartCh(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentContCh(unsigned char c) {
  return isIdentStartCh(c) || (c >= '0' && c <= '9');
}

std::string trimHoriz(const std::string &s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t'))
    ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t'))
    --e;
  return s.substr(b, e - b);
}

std::vector<LogicalLine> splitLogicalLines(const std::string &raw,
                                           bool stripBom) {
  std::string norm;
  norm.reserve(raw.size());
  size_t start = 0;
  if (stripBom && raw.size() >= 3 &&
      static_cast<unsigned char>(raw[0]) == 0xEF &&
      static_cast<unsigned char>(raw[1]) == 0xBB &&
      static_cast<unsigned char>(raw[2]) == 0xBF) {
    start = 3;
  }
  for (size_t i = start; i < raw.size(); ++i) {
    if (raw[i] == '\r') {
      if (i + 1 < raw.size() && raw[i + 1] == '\n')
        ++i;
      norm.push_back('\n');
    } else {
      norm.push_back(raw[i]);
    }
  }

  std::vector<std::string> phys;
  size_t pos = 0;
  while (pos < norm.size()) {
    size_t nl = norm.find('\n', pos);
    if (nl == std::string::npos) {
      phys.push_back(norm.substr(pos));
      break;
    }
    phys.push_back(norm.substr(pos, nl - pos));
    pos = nl + 1;
    if (pos == norm.size())
      break;
  }

  std::vector<LogicalLine> out;
  size_t idx = 0;
  while (idx < phys.size()) {
    int startLine = static_cast<int>(idx) + 1;
    std::string combined = phys[idx];
    while (!combined.empty() && combined.back() == '\\' &&
           idx + 1 < phys.size()) {
      combined.pop_back();
      ++idx;
      combined += phys[idx];
    }
    out.push_back(LogicalLine{std::move(combined), startLine});
    ++idx;
  }
  return out;
}

// Strip comments from a directive line while updating persistent block-comment
// state. Note: `'...'` in NSX denotes bit-width/radix literals (e.g. `4'b01`),
// NOT character literals, so only double quotes start string literals.
std::string stripDirectiveComments(const std::string &s, bool &inBlockComment) {
  std::string out;
  out.reserve(s.size());
  bool inString = false;
  for (size_t i = 0; i < s.size();) {
    if (inBlockComment) {
      if (i + 1 < s.size() && s[i] == '*' && s[i + 1] == '/') {
        inBlockComment = false;
        i += 2;
        out.push_back(' ');
      } else {
        ++i;
      }
      continue;
    }
    if (inString) {
      out.push_back(s[i]);
      if (s[i] == '\\' && i + 1 < s.size()) {
        out.push_back(s[i + 1]);
        i += 2;
      } else {
        if (s[i] == '"')
          inString = false;
        ++i;
      }
      continue;
    }
    if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/')
      break;
    if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '*') {
      inBlockComment = true;
      i += 2;
      continue;
    }
    if (s[i] == '"')
      inString = true;
    out.push_back(s[i]);
    ++i;
  }
  return out;
}

void advanceCommentStateOverCodeLine(const std::string &s, bool &inBlockComment) {
  bool inString = false;
  for (size_t i = 0; i < s.size();) {
    if (inBlockComment) {
      if (i + 1 < s.size() && s[i] == '*' && s[i + 1] == '/') {
        inBlockComment = false;
        i += 2;
      } else {
        ++i;
      }
      continue;
    }
    if (inString) {
      if (s[i] == '\\' && i + 1 < s.size()) {
        i += 2;
      } else {
        if (s[i] == '"')
          inString = false;
        ++i;
      }
      continue;
    }
    if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/')
      break;
    if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '*') {
      inBlockComment = true;
      i += 2;
      continue;
    }
    if (s[i] == '"')
      inString = true;
    ++i;
  }
}

bool lineStartsWithHash(const std::string &s, bool inBlockComment) {
  if (inBlockComment)
    return false;
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
    ++i;
  return i < s.size() && s[i] == '#';
}

bool hasAnyPreprocessorSyntax(const std::string &source) {
  if (source.find("__FILE__") != std::string::npos ||
      source.find("__LINE__") != std::string::npos)
    return true;
  auto lines = splitLogicalLines(source, /*stripBom=*/true);
  bool inBlock = false;
  for (const auto &ll : lines) {
    if (lineStartsWithHash(ll.text, inBlock))
      return true;
    advanceCommentStateOverCodeLine(ll.text, inBlock);
  }
  return false;
}

std::string canonicalFileKey(const std::string &path) {
  std::error_code ec;
  auto canP = std::filesystem::canonical(path, ec);
  if (!ec)
    return canP.string();
  auto weakP = std::filesystem::weakly_canonical(path, ec);
  if (!ec)
    return weakP.string();
  return std::filesystem::path(path).lexically_normal().string();
}

class PreprocessorEngine {
public:
  PreprocessorEngine(const PreprocessorOptions &opts, DiagnosticEngine &diag,
                     std::vector<std::string> &reqIds)
      : opts_(opts), diag_(diag), reqIds_(reqIds) {
    // @req NSX-1.1-023
    for (const auto &kv : opts_.defines) {
      MacroDef md;
      md.isFunctionLike = false;
      md.body = kv.second.empty() ? "1" : kv.second;
      macros_[kv.first] = std::move(md);
    }
    for (const auto &u : opts_.undefs)
      macros_.erase(u);
  }

  PreprocessResult run(const std::string &filename, const std::string &source) {
    PreprocessResult res;
    if (opts_.defines.empty() && opts_.undefs.empty() &&
        !hasAnyPreprocessorSyntax(source)) {
      res.used = false;
      res.text = source;
      return res;
    }

    // @req NSX-1.1-021
    reqIds_.push_back("NSX-1.1-021");
    res.used = true;
    processBuffer(filename, source, /*depth=*/0, /*stripBom=*/true,
                  SourceLoc{filename, 1, 1}, res);
    return res;
  }

private:
  const PreprocessorOptions &opts_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
  std::unordered_map<std::string, MacroDef> macros_;
  std::set<std::string> pragmaOnceSet_;

  void addReq(const char *id) { reqIds_.emplace_back(id); }

  bool isCondActive(const std::vector<CondFrame> &stack) const {
    return stack.empty() ? true : stack.back().currentActive;
  }

  static std::string escapeStringLiteral(const std::string &s) {
    std::string out = "\"";
    for (char c : s) {
      if (c == '\\')
        out += "\\\\";
      else if (c == '"')
        out += "\\\"";
      else
        out.push_back(c);
    }
    out.push_back('"');
    return out;
  }

  static std::string stringifyMacroArg(const std::string &raw) {
    size_t b = 0;
    while (b < raw.size() &&
           (raw[b] == ' ' || raw[b] == '\t' || raw[b] == '\n' || raw[b] == '\r'))
      ++b;
    size_t e = raw.size();
    while (e > b &&
           (raw[e - 1] == ' ' || raw[e - 1] == '\t' ||
            raw[e - 1] == '\n' || raw[e - 1] == '\r'))
      --e;
    std::string trimmed = raw.substr(b, e - b);
    std::string out = "\"";
    bool inStr = false;
    bool pendingWs = false;
    for (size_t i = 0; i < trimmed.size(); ++i) {
      char c = trimmed[i];
      if (inStr) {
        if (c == '\\')
          out += "\\\\";
        else if (c == '"')
          out += "\\\"";
        else
          out.push_back(c);
        if (c == '\\' && i + 1 < trimmed.size()) {
          ++i;
          char nch = trimmed[i];
          if (nch == '\\')
            out += "\\\\";
          else if (nch == '"')
            out += "\\\"";
          else
            out.push_back(nch);
        } else if (c == '"') {
          inStr = false;
        }
        continue;
      }
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        pendingWs = true;
        continue;
      }
      if (pendingWs) {
        out.push_back(' ');
        pendingWs = false;
      }
      if (c == '"') {
        inStr = true;
        out += "\\\"";
      } else if (c == '\\') {
        out += "\\\\";
      } else {
        out.push_back(c);
      }
    }
    out.push_back('"');
    return out;
  }

  std::string pasteObjectMacroBody(const std::string &body) {
    if (body.find("##") == std::string::npos)
      return body;
    std::string out;
    bool inStr = false;
    bool pasted = false;
    for (size_t i = 0; i < body.size();) {
      if (inStr) {
        out.push_back(body[i]);
        if (body[i] == '\\' && i + 1 < body.size()) {
          out.push_back(body[i + 1]);
          i += 2;
        } else {
          if (body[i] == '"')
            inStr = false;
          ++i;
        }
        continue;
      }
      if (body[i] == '"') {
        inStr = true;
        out.push_back(body[i++]);
        continue;
      }
      if (i + 1 < body.size() && body[i] == '#' && body[i + 1] == '#') {
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t'))
          out.pop_back();
        i += 2;
        while (i < body.size() && (body[i] == ' ' || body[i] == '\t'))
          ++i;
        pasted = true;
        continue;
      }
      out.push_back(body[i++]);
    }
    if (pasted)
      addReq("NSX-1.1-027");
    return out;
  }

  std::string expandCode(const std::string &text,
                         std::set<std::string> &expanding,
                         unsigned depth,
                         const std::string &curFile,
                         int startLine) {
    if (depth > kMaxExpandDepth)
      return text;
    std::string out;
    out.reserve(text.size());
    bool inBlock = false;
    bool inString = false;
    int curLine = startLine;

    for (size_t i = 0; i < text.size();) {
      if (inBlock) {
        if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '/') {
          out.append("*/");
          inBlock = false;
          i += 2;
        } else {
          if (text[i] == '\n')
            ++curLine;
          out.push_back(text[i++]);
        }
        continue;
      }
      if (inString) {
        if (text[i] == '\n')
          ++curLine;
        out.push_back(text[i]);
        if (text[i] == '\\' && i + 1 < text.size()) {
          if (text[i + 1] == '\n')
            ++curLine;
          out.push_back(text[i + 1]);
          i += 2;
        } else {
          if (text[i] == '"')
            inString = false;
          ++i;
        }
        continue;
      }
      if (i + 1 < text.size() && text[i] == '/' && text[i + 1] == '/') {
        out.append(text, i, std::string::npos);
        break;
      }
      if (i + 1 < text.size() && text[i] == '/' && text[i + 1] == '*') {
        out.append("/*");
        inBlock = true;
        i += 2;
        continue;
      }
      if (text[i] == '"') {
        out.push_back('"');
        inString = true;
        ++i;
        continue;
      }

      // Token concatenation `%MACRO_NAME%`
      // @req NSX-1.1-025
      if (text[i] == '%' && i + 2 < text.size() &&
          isIdentStartCh(static_cast<unsigned char>(text[i + 1]))) {
        size_t j = i + 1;
        while (j < text.size() &&
               isIdentContCh(static_cast<unsigned char>(text[j])))
          ++j;
        if (j < text.size() && text[j] == '%') {
          std::string mname = text.substr(i + 1, j - (i + 1));
          auto it = macros_.find(mname);
          if (it != macros_.end() && !it->second.isFunctionLike &&
              !expanding.count(mname)) {
            addReq("NSX-1.1-025");
            expanding.insert(mname);
            std::string bodyReady = pasteObjectMacroBody(it->second.body);
            std::string rep = trimHoriz(
                expandCode(bodyReady, expanding, depth + 1, curFile, curLine));
            expanding.erase(mname);
            out += rep;
            i = j + 1;
            continue;
          }
        }
      }

      if (isIdentStartCh(static_cast<unsigned char>(text[i]))) {
        size_t j = i + 1;
        while (j < text.size() &&
               isIdentContCh(static_cast<unsigned char>(text[j])))
          ++j;
        std::string ident = text.substr(i, j - i);
        auto it = macros_.find(ident);
        if (it == macros_.end()) {
          if (ident == "__FILE__") {
            // @req NSX-1.1-029
            addReq("NSX-1.1-029");
            out += escapeStringLiteral(curFile);
            i = j;
            continue;
          }
          if (ident == "__LINE__") {
            // @req NSX-1.1-029
            addReq("NSX-1.1-029");
            out += std::to_string(curLine);
            i = j;
            continue;
          }
          out += ident;
          i = j;
          continue;
        }
        if (expanding.count(ident)) {
          out += ident;
          i = j;
          continue;
        }
        if (!it->second.isFunctionLike) {
          // @req NSX-1.1-023
          addReq("NSX-1.1-023");
          expanding.insert(ident);
          std::string bodyReady = pasteObjectMacroBody(it->second.body);
          std::string rep =
              expandCode(bodyReady, expanding, depth + 1, curFile, curLine);
          expanding.erase(ident);
          out += rep;
          i = j;
          continue;
        }

        // Function-like macro invocation: allow whitespace before `(`.
        int callLine = curLine;
        size_t p = j;
        while (p < text.size() &&
               (text[p] == ' ' || text[p] == '\t' || text[p] == '\n'))
          ++p;
        if (p >= text.size() || text[p] != '(') {
          out += ident;
          i = j;
          continue;
        }

        std::vector<std::string> rawArgs;
        size_t closePos = 0;
        if (!parseMacroCallArgs(text, p, rawArgs, closePos)) {
          out += ident;
          i = j;
          continue;
        }
        // Handle 0-argument invocation `F()` cleanly.
        bool vaEmpty = it->second.isVariadic &&
                       (rawArgs.size() <= it->second.params.size() ||
                        (it->second.params.empty() && rawArgs.size() == 1 &&
                         trimHoriz(rawArgs[0]).empty()));
        if (it->second.params.empty() && rawArgs.size() == 1 &&
            trimHoriz(rawArgs[0]).empty()) {
          rawArgs.clear();
        }
        if (!it->second.isVariadic && rawArgs.size() != it->second.params.size()) {
          diag_.error("E1012", "preprocess", SourceLoc{curFile, callLine, 1},
                      "macro '" + ident + "' expects " +
                          std::to_string(it->second.params.size()) +
                          " argument(s), got " + std::to_string(rawArgs.size()));
          out += text.substr(i, closePos + 1 - i);
          for (size_t k = i; k <= closePos; ++k)
            if (text[k] == '\n') ++curLine;
          i = closePos + 1;
          continue;
        }
        if (it->second.isVariadic && rawArgs.size() < it->second.params.size()) {
          diag_.error("E1012", "preprocess", SourceLoc{curFile, callLine, 1},
                      "variadic macro '" + ident + "' expects at least " +
                          std::to_string(it->second.params.size()) +
                          " argument(s)");
          out += text.substr(i, closePos + 1 - i);
          for (size_t k = i; k <= closePos; ++k)
            if (text[k] == '\n') ++curLine;
          i = closePos + 1;
          continue;
        }
        addReq("NSX-1.1-023");
        if (it->second.isVariadic) {
          // @req NSX-1.1-028
          addReq("NSX-1.1-028");
        }
        std::string sub = substituteFunctionMacro(
            it->second, rawArgs, vaEmpty, expanding, depth + 1, curFile, callLine);
        expanding.insert(ident);
        std::string rep =
            expandCode(sub, expanding, depth + 1, curFile, callLine);
        expanding.erase(ident);
        out += rep;
        for (size_t k = i; k <= closePos; ++k)
          if (text[k] == '\n')
            ++curLine;
        i = closePos + 1;
        continue;
      }

      if (text[i] == '\n')
        ++curLine;
      out.push_back(text[i++]);
    }
    return out;
  }

  bool parseMacroCallArgs(const std::string &text, size_t lparenPos,
                          std::vector<std::string> &argsOut,
                          size_t &rparenOut) {
    argsOut.clear();
    int parenDepth = 0;
    bool inStr = false;
    bool inBlk = false;
    size_t argStart = lparenPos + 1;
    for (size_t i = lparenPos; i < text.size(); ++i) {
      if (inBlk) {
        if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '/') {
          inBlk = false;
          ++i;
        }
        continue;
      }
      if (inStr) {
        if (text[i] == '\\' && i + 1 < text.size())
          ++i;
        else if (text[i] == '"')
          inStr = false;
        continue;
      }
      if (i + 1 < text.size() && text[i] == '/' && text[i + 1] == '*') {
        inBlk = true;
        ++i;
        continue;
      }
      if (i + 1 < text.size() && text[i] == '/' && text[i + 1] == '/') {
        while (i < text.size() && text[i] != '\n')
          ++i;
        continue;
      }
      if (text[i] == '"') {
        inStr = true;
        continue;
      }
      if (text[i] == '(') {
        ++parenDepth;
      } else if (text[i] == ')') {
        --parenDepth;
        if (parenDepth == 0) {
          argsOut.push_back(text.substr(argStart, i - argStart));
          rparenOut = i;
          return true;
        }
      } else if (text[i] == ',' && parenDepth == 1) {
        argsOut.push_back(text.substr(argStart, i - argStart));
        argStart = i + 1;
      }
    }
    return false;
  }

  std::string substituteFunctionMacro(const MacroDef &def,
                                      const std::vector<std::string> &rawArgs,
                                      bool vaEmpty,
                                      std::set<std::string> &expanding,
                                      unsigned depth,
                                      const std::string &curFile,
                                      int callLine) {
    std::unordered_map<std::string, std::string> rawMap;
    std::unordered_map<std::string, std::string> expMap;
    for (size_t idx = 0; idx < def.params.size(); ++idx) {
      std::string rv = (idx < rawArgs.size()) ? trimHoriz(rawArgs[idx]) : "";
      rawMap[def.params[idx]] = rv;
      expMap[def.params[idx]] = expandCode(rv, expanding, depth, curFile, callLine);
    }
    if (def.isVariadic) {
      std::string vaRaw;
      std::string vaExp;
      for (size_t idx = def.params.size(); idx < rawArgs.size(); ++idx) {
        std::string rv = trimHoriz(rawArgs[idx]);
        if (idx > def.params.size()) {
          vaRaw += ", ";
          vaExp += ", ";
        }
        vaRaw += rv;
        vaExp += expandCode(rv, expanding, depth, curFile, callLine);
      }
      rawMap["__VA_ARGS__"] = std::move(vaRaw);
      expMap["__VA_ARGS__"] = std::move(vaExp);
    }

    // Substitute identifiers in body, handling `#param` stringification,
    // `##` token pasting (including `, ## __VA_ARGS__` comma elision),
    // and `#` NSX signed width casts (`W#(expr)`).
    struct MacroPiece {
      std::string text;
      bool isPasteMarker = false;
      bool preSubstituted = false;
    };
    const std::string &b = def.body;
    std::vector<MacroPiece> pieces;
    bool inStr = false;
    for (size_t i = 0; i < b.size();) {
      if (inStr) {
        std::string s;
        s.push_back(b[i++]);
        while (i < b.size()) {
          s.push_back(b[i]);
          if (b[i] == '\\' && i + 1 < b.size()) {
            ++i;
            s.push_back(b[i++]);
          } else if (b[i] == '"') {
            ++i;
            break;
          } else {
            ++i;
          }
        }
        inStr = false;
        pieces.push_back({std::move(s), false, true});
        continue;
      }
      if (b[i] == '"') {
        inStr = true;
        continue;
      }
      if (i + 1 < b.size() && b[i] == '#' && b[i + 1] == '#') {
        // @req NSX-1.1-027
        addReq("NSX-1.1-027");
        while (!pieces.empty() && !pieces.back().isPasteMarker &&
               trimHoriz(pieces.back().text).empty()) {
          pieces.pop_back();
        }
        i += 2;
        while (i < b.size() && (b[i] == ' ' || b[i] == '\t'))
          ++i;
        if (def.isVariadic && vaEmpty && !pieces.empty() &&
            !pieces.back().isPasteMarker && pieces.back().text == "," &&
            i < b.size() && isIdentStartCh(static_cast<unsigned char>(b[i]))) {
          size_t e = i + 1;
          while (e < b.size() && isIdentContCh(static_cast<unsigned char>(b[e])))
            ++e;
          if (b.substr(i, e - i) == "__VA_ARGS__") {
            pieces.pop_back();
            i = e;
            continue;
          }
        }
        if (!pieces.empty())
          pieces.push_back({"##MARKER##", true, false});
        continue;
      }
      if (b[i] == '#') {
        size_t p = i + 1;
        while (p < b.size() && (b[p] == ' ' || b[p] == '\t'))
          ++p;
        if (p < b.size() && isIdentStartCh(static_cast<unsigned char>(b[p]))) {
          size_t e = p + 1;
          while (e < b.size() && isIdentContCh(static_cast<unsigned char>(b[e])))
            ++e;
          std::string pname = b.substr(p, e - p);
          auto rit = rawMap.find(pname);
          if (rit != rawMap.end()) {
            // @req NSX-1.1-026
            addReq("NSX-1.1-026");
            pieces.push_back({stringifyMacroArg(rit->second), false, true});
            i = e;
            continue;
          }
        }
      }
      if (isIdentStartCh(static_cast<unsigned char>(b[i]))) {
        size_t j = i + 1;
        while (j < b.size() &&
               isIdentContCh(static_cast<unsigned char>(b[j])))
          ++j;
        pieces.push_back({b.substr(i, j - i), false, false});
        i = j;
        continue;
      }
      size_t j = i + 1;
      if (b[i] == ' ' || b[i] == '\t') {
        while (j < b.size() && (b[j] == ' ' || b[j] == '\t'))
          ++j;
      }
      pieces.push_back({b.substr(i, j - i), false, false});
      i = j;
    }

    std::string out;
    for (size_t i = 0; i < pieces.size(); ++i) {
      if (pieces[i].isPasteMarker)
        continue;
      if (pieces[i].preSubstituted) {
        out += pieces[i].text;
        continue;
      }
      bool adjacentToPaste =
          (i > 0 && pieces[i - 1].isPasteMarker) ||
          (i + 1 < pieces.size() && pieces[i + 1].isPasteMarker);
      auto rit = rawMap.find(pieces[i].text);
      if (rit != rawMap.end()) {
        out += adjacentToPaste ? rit->second : expMap[pieces[i].text];
      } else {
        out += pieces[i].text;
      }
    }
    return out;
  }

  // Evaluate `#if` / `#elif` constant integer expressions.
  int64_t evalIfExpr(const std::string &rawExpr, const SourceLoc &loc) {
    // 1. Replace `defined(NAME)` and `defined NAME` before macro expansion.
    std::string pre;
    bool inStr = false;
    for (size_t i = 0; i < rawExpr.size();) {
      if (inStr) {
        pre.push_back(rawExpr[i]);
        if (rawExpr[i] == '\\' && i + 1 < rawExpr.size()) {
          pre.push_back(rawExpr[i + 1]);
          i += 2;
        } else {
          if (rawExpr[i] == '"')
            inStr = false;
          ++i;
        }
        continue;
      }
      if (rawExpr[i] == '"') {
        inStr = true;
        pre.push_back(rawExpr[i++]);
        continue;
      }
      if (isIdentStartCh(static_cast<unsigned char>(rawExpr[i]))) {
        size_t j = i + 1;
        while (j < rawExpr.size() &&
               isIdentContCh(static_cast<unsigned char>(rawExpr[j])))
          ++j;
        std::string id = rawExpr.substr(i, j - i);
        if (id == "defined") {
          size_t p = j;
          while (p < rawExpr.size() && (rawExpr[p] == ' ' || rawExpr[p] == '\t'))
            ++p;
          bool hasParen = false;
          if (p < rawExpr.size() && rawExpr[p] == '(') {
            hasParen = true;
            ++p;
            while (p < rawExpr.size() &&
                   (rawExpr[p] == ' ' || rawExpr[p] == '\t'))
              ++p;
          }
          size_t nStart = p;
          while (p < rawExpr.size() &&
                 isIdentContCh(static_cast<unsigned char>(rawExpr[p])))
            ++p;
          std::string target = rawExpr.substr(nStart, p - nStart);
          if (hasParen) {
            while (p < rawExpr.size() &&
                   (rawExpr[p] == ' ' || rawExpr[p] == '\t'))
              ++p;
            if (p < rawExpr.size() && rawExpr[p] == ')')
              ++p;
          }
          pre += macros_.count(target) ? "1" : "0";
          i = p;
          continue;
        }
        pre += id;
        i = j;
        continue;
      }
      pre.push_back(rawExpr[i++]);
    }

    std::set<std::string> exp;
    std::string expanded = expandCode(pre, exp, 0, loc.file, loc.line);

    // 2. Recursive-descent integer expression parser.
    struct EvalParser {
      const std::string &s;
      size_t p = 0;
      DiagnosticEngine &diag;
      SourceLoc loc;

      void skipWs() {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t'))
          ++p;
      }
      bool consume(const char *op) {
        skipWs();
        size_t n = std::char_traits<char>::length(op);
        if (s.compare(p, n, op) == 0) {
          if (n == 1 && (op[0] == '<' || op[0] == '>' || op[0] == '=' ||
                         op[0] == '!' || op[0] == '&' || op[0] == '|') &&
              p + 1 < s.size() &&
              (s[p + 1] == op[0] || s[p + 1] == '='))
            return false;
          p += n;
          return true;
        }
        return false;
      }
      int64_t parseExpr() { return parseTernary(); }
      int64_t parseTernary() {
        int64_t c = parseLogOr();
        if (consume("?")) {
          int64_t t = parseExpr();
          consume(":");
          int64_t f = parseTernary();
          return c ? t : f;
        }
        return c;
      }
      int64_t parseLogOr() {
        int64_t v = parseLogAnd();
        while (consume("||")) {
          int64_t r = parseLogAnd();
          v = (v || r) ? 1 : 0;
        }
        return v;
      }
      int64_t parseLogAnd() {
        int64_t v = parseBitOr();
        while (consume("&&")) {
          int64_t r = parseBitOr();
          v = (v && r) ? 1 : 0;
        }
        return v;
      }
      int64_t parseBitOr() {
        int64_t v = parseBitXor();
        while (consume("|"))
          v |= parseBitXor();
        return v;
      }
      int64_t parseBitXor() {
        int64_t v = parseBitAnd();
        while (consume("^"))
          v ^= parseBitAnd();
        return v;
      }
      int64_t parseBitAnd() {
        int64_t v = parseEq();
        while (consume("&"))
          v &= parseEq();
        return v;
      }
      int64_t parseEq() {
        int64_t v = parseRel();
        for (;;) {
          if (consume("=="))
            v = (v == parseRel()) ? 1 : 0;
          else if (consume("!="))
            v = (v != parseRel()) ? 1 : 0;
          else
            break;
        }
        return v;
      }
      int64_t parseRel() {
        int64_t v = parseShift();
        for (;;) {
          if (consume("<="))
            v = (v <= parseShift()) ? 1 : 0;
          else if (consume(">="))
            v = (v >= parseShift()) ? 1 : 0;
          else if (consume("<"))
            v = (v < parseShift()) ? 1 : 0;
          else if (consume(">"))
            v = (v > parseShift()) ? 1 : 0;
          else
            break;
        }
        return v;
      }
      int64_t parseShift() {
        int64_t v = parseAdd();
        for (;;) {
          if (consume("<<")) {
            int64_t sh = parseAdd();
            v = (sh >= 0 && sh < 64) ? static_cast<int64_t>(static_cast<uint64_t>(v) << sh) : 0;
          } else if (consume(">>")) {
            int64_t sh = parseAdd();
            v = (sh >= 0 && sh < 64) ? (v >> sh) : 0;
          } else {
            break;
          }
        }
        return v;
      }
      int64_t parseAdd() {
        int64_t v = parseMul();
        for (;;) {
          if (consume("+"))
            v += parseMul();
          else if (consume("-"))
            v -= parseMul();
          else
            break;
        }
        return v;
      }
      int64_t parseMul() {
        int64_t v = parseUnary();
        for (;;) {
          if (consume("*"))
            v *= parseUnary();
          else if (consume("/")) {
            int64_t r = parseUnary();
            if (r == 0) {
              diag.error("E1012", "preprocess", loc,
                         "division by zero in '#if' expression");
              v = 0;
            } else {
              v /= r;
            }
          } else if (consume("%")) {
            int64_t r = parseUnary();
            if (r == 0) {
              diag.error("E1012", "preprocess", loc,
                         "modulo by zero in '#if' expression");
              v = 0;
            } else {
              v %= r;
            }
          } else {
            break;
          }
        }
        return v;
      }
      int64_t parseUnary() {
        skipWs();
        if (consume("!"))
          return parseUnary() ? 0 : 1;
        if (consume("~"))
          return ~parseUnary();
        if (consume("-"))
          return -parseUnary();
        if (consume("+"))
          return parseUnary();
        return parsePrimary();
      }
      int64_t parsePrimary() {
        skipWs();
        if (p < s.size() && s[p] == '(') {
          ++p;
          int64_t v = parseExpr();
          consume(")");
          return v;
        }
        if (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) {
          if (s[p] == '0' && p + 1 < s.size() &&
              (s[p + 1] == 'x' || s[p + 1] == 'X')) {
            p += 2;
            uint64_t acc = 0;
            while (p < s.size() &&
                   (std::isxdigit(static_cast<unsigned char>(s[p])) ||
                    s[p] == '_')) {
              if (s[p] != '_') {
                unsigned d = std::isdigit(static_cast<unsigned char>(s[p]))
                                 ? (s[p] - '0')
                                 : (std::tolower(static_cast<unsigned char>(s[p])) - 'a' + 10);
                acc = (acc << 4) | d;
              }
              ++p;
            }
            return static_cast<int64_t>(acc);
          }
          if (s[p] == '0' && p + 1 < s.size() &&
              (s[p + 1] == 'b' || s[p + 1] == 'B')) {
            p += 2;
            uint64_t acc = 0;
            while (p < s.size() && (s[p] == '0' || s[p] == '1' || s[p] == '_')) {
              if (s[p] != '_')
                acc = (acc << 1) | static_cast<uint64_t>(s[p] - '0');
              ++p;
            }
            return static_cast<int64_t>(acc);
          }
          uint64_t acc = 0;
          while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p])))
            acc = acc * 10 + static_cast<uint64_t>(s[p++] - '0');
          return static_cast<int64_t>(acc);
        }
        if (p < s.size() && isIdentStartCh(static_cast<unsigned char>(s[p]))) {
          while (p < s.size() && isIdentContCh(static_cast<unsigned char>(s[p])))
            ++p;
          return 0; // Unresolved identifier in #if evaluates to 0.
        }
        diag.error("E1012", "preprocess", loc, "invalid token in '#if' expression");
        if (p < s.size())
          ++p;
        return 0;
      }
    } ep{expanded, 0, diag_, loc};

    int64_t val = ep.parseExpr();
    ep.skipWs();
    if (ep.p < expanded.size() && !diag_.hasError)
      diag_.error("E1012", "preprocess", loc,
                  "unexpected trailing tokens in '#if' expression");
    return val;
  }

  std::string resolveIncludePath(const std::string &currentFile,
                                 const std::string &incName, bool isSystem) {
    std::filesystem::path curDir =
        std::filesystem::path(currentFile).parent_path();
    auto tryDir = [&](const std::filesystem::path &dir) -> std::string {
      std::error_code ec;
      std::filesystem::path cand = dir / incName;
      if (std::filesystem::is_regular_file(cand, ec))
        return cand.string();
      return "";
    };

    std::error_code ec;
    std::filesystem::path incPath(incName);
    if (incPath.is_absolute()) {
      if (std::filesystem::is_regular_file(incPath, ec))
        return incName;
      return "";
    }
    if (!isSystem) {
      if (auto hit =
              tryDir(curDir.empty() ? std::filesystem::path(".") : curDir);
          !hit.empty())
        return hit;
    }
    for (const auto &d : opts_.includeDirs) {
      if (auto hit = tryDir(d); !hit.empty())
        return hit;
    }
    if (isSystem) {
      if (auto hit =
              tryDir(curDir.empty() ? std::filesystem::path(".") : curDir);
          !hit.empty())
        return hit;
    }
    return "";
  }

  void processBuffer(const std::string &filename, const std::string &source,
                     unsigned depth, bool stripBom, const SourceLoc &incLoc,
                     PreprocessResult &out) {
    if (depth > kMaxIncludeDepth) {
      diag_.error("E1011", "preprocess", incLoc,
                  "include nesting depth exceeds maximum (" +
                      std::to_string(kMaxIncludeDepth) + ")");
      return;
    }

    auto lines = splitLogicalLines(source, stripBom);
    std::vector<CondFrame> condStack;
    bool inBlockComment = false;

    for (size_t li = 0; li < lines.size(); ++li) {
      const LogicalLine &ll = lines[li];
      SourceLoc curLoc{filename, ll.physLine, 1};

      if (lineStartsWithHash(ll.text, inBlockComment)) {
        std::string cleaned = stripDirectiveComments(ll.text, inBlockComment);
        size_t pos = 0;
        while (pos < cleaned.size() &&
               (cleaned[pos] == ' ' || cleaned[pos] == '\t'))
          ++pos;
        if (pos < cleaned.size() && cleaned[pos] == '#')
          ++pos;
        while (pos < cleaned.size() &&
               (cleaned[pos] == ' ' || cleaned[pos] == '\t'))
          ++pos;
        size_t kwStart = pos;
        while (pos < cleaned.size() &&
               isIdentContCh(static_cast<unsigned char>(cleaned[pos])))
          ++pos;
        std::string dir = cleaned.substr(kwStart, pos - kwStart);
        while (pos < cleaned.size() &&
               (cleaned[pos] == ' ' || cleaned[pos] == '\t'))
          ++pos;
        std::string rest = cleaned.substr(pos);
        bool active = isCondActive(condStack);

        if (dir.empty())
          continue;

        if (dir == "ifdef" || dir == "ifndef") {
          // @req NSX-1.1-024
          addReq("NSX-1.1-024");
          std::string name = trimHoriz(rest);
          size_t ni = 0;
          while (ni < name.size() &&
                 isIdentContCh(static_cast<unsigned char>(name[ni])))
            ++ni;
          name = name.substr(0, ni);
          bool cond = !name.empty() && macros_.count(name) > 0;
          if (dir == "ifndef")
            cond = !cond;
          CondFrame cf;
          cf.parentActive = active;
          cf.anyTaken = active && cond;
          cf.currentActive = active && cond;
          cf.openLoc = curLoc;
          condStack.push_back(cf);
          continue;
        }
        if (dir == "if") {
          // @req NSX-1.1-024
          addReq("NSX-1.1-024");
          bool cond = active ? (evalIfExpr(rest, curLoc) != 0) : false;
          CondFrame cf;
          cf.parentActive = active;
          cf.anyTaken = active && cond;
          cf.currentActive = active && cond;
          cf.openLoc = curLoc;
          condStack.push_back(cf);
          continue;
        }
        if (dir == "elif") {
          addReq("NSX-1.1-024");
          if (condStack.empty() || condStack.back().seenElse) {
            diag_.error("E1012", "preprocess", curLoc,
                        "unexpected '#elif' directive");
            continue;
          }
          CondFrame &cf = condStack.back();
          if (cf.parentActive && !cf.anyTaken) {
            bool cond = (evalIfExpr(rest, curLoc) != 0);
            cf.anyTaken = cond;
            cf.currentActive = cond;
          } else {
            cf.currentActive = false;
          }
          continue;
        }
        if (dir == "else") {
          addReq("NSX-1.1-024");
          if (condStack.empty() || condStack.back().seenElse) {
            diag_.error("E1012", "preprocess", curLoc,
                        "unexpected '#else' directive");
            continue;
          }
          CondFrame &cf = condStack.back();
          cf.seenElse = true;
          cf.currentActive = cf.parentActive && !cf.anyTaken;
          cf.anyTaken = true;
          continue;
        }
        if (dir == "endif") {
          addReq("NSX-1.1-024");
          if (condStack.empty()) {
            diag_.error("E1012", "preprocess", curLoc,
                        "unexpected '#endif' directive");
            continue;
          }
          condStack.pop_back();
          continue;
        }

        if (!active)
          continue;

        if (dir == "define") {
          // @req NSX-1.1-023
          addReq("NSX-1.1-023");
          size_t di = 0;
          while (di < rest.size() &&
                 isIdentContCh(static_cast<unsigned char>(rest[di])))
            ++di;
          if (di == 0 || !isIdentStartCh(static_cast<unsigned char>(rest[0]))) {
            diag_.error("E1012", "preprocess", curLoc,
                        "expected macro identifier after '#define'");
            continue;
          }
          std::string mname = rest.substr(0, di);
          MacroDef md;
          if (di < rest.size() && rest[di] == '(') {
            md.isFunctionLike = true;
            size_t closeP = rest.find(')', di + 1);
            if (closeP == std::string::npos) {
              diag_.error("E1012", "preprocess", curLoc,
                          "unterminated macro parameter list");
              continue;
            }
            std::string plist = rest.substr(di + 1, closeP - (di + 1));
            std::vector<std::string> rawP;
            std::stringstream ss(plist);
            std::string item;
            while (std::getline(ss, item, ',')) {
              std::string pt = trimHoriz(item);
              if (!pt.empty())
                rawP.push_back(std::move(pt));
            }
            bool badParam = false;
            for (size_t pi = 0; pi < rawP.size(); ++pi) {
              if (rawP[pi] == "...") {
                if (pi + 1 != rawP.size()) {
                  diag_.error("E1012", "preprocess", curLoc,
                              "'...' must be the last macro parameter");
                  badParam = true;
                  break;
                }
                md.isVariadic = true;
              } else {
                md.params.push_back(rawP[pi]);
              }
            }
            if (badParam)
              continue;
            md.body = trimHoriz(rest.substr(closeP + 1));
          } else {
            md.body = trimHoriz(rest.substr(di));
          }
          macros_[mname] = std::move(md);
          continue;
        }
        if (dir == "undef") {
          std::string mname = trimHoriz(rest);
          size_t ni = 0;
          while (ni < mname.size() &&
                 isIdentContCh(static_cast<unsigned char>(mname[ni])))
            ++ni;
          macros_.erase(mname.substr(0, ni));
          continue;
        }
        if (dir == "pragma") {
          std::string pArg = trimHoriz(rest);
          if (pArg == "once")
            pragmaOnceSet_.insert(canonicalFileKey(filename));
          continue;
        }
        if (dir == "include") {
          // @req NSX-1.1-022
          addReq("NSX-1.1-022");
          std::string r = trimHoriz(rest);
          if (r.size() < 2 || (r.front() != '"' && r.front() != '<')) {
            std::set<std::string> exp;
            r = trimHoriz(expandCode(r, exp, 0, filename, ll.physLine));
          }
          if (r.size() < 2 ||
              !((r.front() == '"' && r.find('"', 1) != std::string::npos) ||
                (r.front() == '<' && r.find('>', 1) != std::string::npos))) {
            diag_.error("E1011", "preprocess", curLoc,
                        "expected \"filename\" or <filename> after '#include'");
            continue;
          }
          bool isSys = (r.front() == '<');
          char closeCh = isSys ? '>' : '"';
          size_t endQ = r.find(closeCh, 1);
          std::string incTarget = r.substr(1, endQ - 1);
          std::string resolved = resolveIncludePath(filename, incTarget, isSys);
          if (resolved.empty()) {
            diag_.error("E1011", "preprocess", curLoc,
                        "cannot find included file '" + incTarget + "'");
            continue;
          }
          std::string key = canonicalFileKey(resolved);
          if (pragmaOnceSet_.count(key))
            continue;
          std::ifstream ifs(resolved, std::ios::binary);
          if (!ifs) {
            diag_.error("E1011", "preprocess", curLoc,
                        "cannot open included file '" + resolved + "'");
            continue;
          }
          std::ostringstream ss;
          ss << ifs.rdbuf();
          processBuffer(resolved, ss.str(), depth + 1, /*stripBom=*/true,
                        curLoc, out);
          continue;
        }

        diag_.error("E1012", "preprocess", curLoc,
                    "unknown preprocessor directive '#" + dir + "'");
        continue;
      }

      if (!isCondActive(condStack)) {
        advanceCommentStateOverCodeLine(ll.text, inBlockComment);
        continue;
      }

      // Active non-directive line. If this line opens an unclosed function-like
      // macro call across lines (inside active code), join lines cleanly.
      std::string chunk = ll.text;
      int startPhys = ll.physLine;
      advanceCommentStateOverCodeLine(chunk, inBlockComment);
      if (!inBlockComment && !macros_.empty()) {
        auto needsMoreLines = [&](const std::string &buf) -> bool {
          bool blk = false, str = false;
          int parenDepth = 0;
          std::string lastIdent;
          bool awaitingCloseForMacro = false;
          for (size_t k = 0; k < buf.size();) {
            if (blk) {
              if (k + 1 < buf.size() && buf[k] == '*' && buf[k + 1] == '/') {
                blk = false;
                k += 2;
              } else {
                ++k;
              }
              continue;
            }
            if (str) {
              if (buf[k] == '\\' && k + 1 < buf.size())
                k += 2;
              else if (buf[k] == '"') {
                str = false;
                ++k;
              } else {
                ++k;
              }
              continue;
            }
            if (k + 1 < buf.size() && buf[k] == '/' && buf[k + 1] == '/')
              break;
            if (k + 1 < buf.size() && buf[k] == '/' && buf[k + 1] == '*') {
              blk = true;
              k += 2;
              continue;
            }
            if (buf[k] == '"') {
              str = true;
              lastIdent.clear();
              ++k;
              continue;
            }
            if (isIdentStartCh(static_cast<unsigned char>(buf[k]))) {
              size_t e = k + 1;
              while (e < buf.size() &&
                     isIdentContCh(static_cast<unsigned char>(buf[e])))
                ++e;
              lastIdent = buf.substr(k, e - k);
              k = e;
              continue;
            }
            if (buf[k] == ' ' || buf[k] == '\t' || buf[k] == '\n') {
              ++k;
              continue;
            }
            if (buf[k] == '(') {
              if (parenDepth == 0) {
                auto mit = macros_.find(lastIdent);
                if (mit != macros_.end() && mit->second.isFunctionLike) {
                  awaitingCloseForMacro = true;
                  parenDepth = 1;
                }
              } else {
                ++parenDepth;
              }
              lastIdent.clear();
              ++k;
              continue;
            }
            if (buf[k] == ')' && parenDepth > 0) {
              --parenDepth;
              if (parenDepth == 0)
                awaitingCloseForMacro = false;
              lastIdent.clear();
              ++k;
              continue;
            }
            lastIdent.clear();
            ++k;
          }
          return awaitingCloseForMacro && parenDepth > 0;
        };

        while (li + 1 < lines.size() &&
               !lineStartsWithHash(lines[li + 1].text, inBlockComment) &&
               needsMoreLines(chunk)) {
          ++li;
          chunk.push_back('\n');
          chunk += lines[li].text;
          advanceCommentStateOverCodeLine(lines[li].text, inBlockComment);
        }
      }

      std::set<std::string> exp;
      std::string expanded = expandCode(chunk, exp, 0, filename, startPhys);
      size_t pos = 0;
      while (true) {
        size_t nl = expanded.find('\n', pos);
        std::string piece = (nl == std::string::npos)
                                ? expanded.substr(pos)
                                : expanded.substr(pos, nl - pos);
        out.text += piece;
        out.text.push_back('\n');
        out.lineOrigins.push_back(SourceLineOrigin{filename, startPhys});
        if (nl == std::string::npos)
          break;
        pos = nl + 1;
      }
    }

    for (auto it = condStack.rbegin(); it != condStack.rend(); ++it) {
      addReq("NSX-1.1-024");
      diag_.error("E1012", "preprocess", it->openLoc,
                  "unterminated conditional directive");
    }
  }
};

} // namespace

PreprocessResult preprocessSource(const std::string &filename,
                                  const std::string &source,
                                  const PreprocessorOptions &options,
                                  DiagnosticEngine &diag,
                                  std::vector<std::string> &reqIds) {
  PreprocessorEngine engine(options, diag, reqIds);
  return engine.run(filename, source);
}

} // namespace nsx::fe
