// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Preprocessor.h"

#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios> // IWYU pragma: keep
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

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

struct ParsedDirective {
  std::string keyword;
  std::string rest;
};

bool isIdentStartCh(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentContCh(unsigned char c) {
  return isIdentStartCh(c) || (c >= '0' && c <= '9');
}

bool isHorizSpace(char c) { return c == ' ' || c == '\t'; }

bool isAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

void skipHorizWs(const std::string &s, size_t &i) {
  while (i < s.size() && isHorizSpace(s[i]))
    ++i;
}

void trimTrailingHorizWs(std::string &s) {
  while (!s.empty() && isHorizSpace(s.back()))
    s.pop_back();
}

std::string trimHoriz(const std::string &s) {
  size_t b = 0;
  while (b < s.size() && isHorizSpace(s[b]))
    ++b;
  size_t e = s.size();
  while (e > b && isHorizSpace(s[e - 1]))
    --e;
  return s.substr(b, e - b);
}

std::string trimAsciiWs(const std::string &s) {
  size_t b = 0;
  while (b < s.size() && isAsciiSpace(s[b]))
    ++b;
  size_t e = s.size();
  while (e > b && isAsciiSpace(s[e - 1]))
    --e;
  return s.substr(b, e - b);
}

size_t scanIdentEnd(const std::string &s, size_t start) {
  size_t j = start + 1;
  while (j < s.size() && isIdentContCh(static_cast<unsigned char>(s[j])))
    ++j;
  return j;
}

std::string extractLeadingIdentCont(const std::string &s) {
  size_t ni = 0;
  while (ni < s.size() && isIdentContCh(static_cast<unsigned char>(s[ni])))
    ++ni;
  return s.substr(0, ni);
}

bool isLineCommentAt(const std::string &s, size_t i) {
  return i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/';
}

bool isBlockCommentStartAt(const std::string &s, size_t i) {
  return i + 1 < s.size() && s[i] == '/' && s[i + 1] == '*';
}

bool isBlockCommentEndAt(const std::string &s, size_t i) {
  return i + 1 < s.size() && s[i] == '*' && s[i + 1] == '/';
}

bool isTokenPasteAt(const std::string &s, size_t i) {
  return i + 1 < s.size() && s[i] == '#' && s[i + 1] == '#';
}

bool consumeBlockCommentBody(const std::string &s, size_t &i) {
  while (i < s.size()) {
    if (isBlockCommentEndAt(s, i)) {
      i += 2;
      return true;
    }
    ++i;
  }
  return false;
}

void appendRawStringLiteral(const std::string &s, size_t &i, std::string &out) {
  out.push_back(s[i++]);
  while (i < s.size()) {
    char c = s[i++];
    out.push_back(c);
    if (c == '\\' && i < s.size()) {
      out.push_back(s[i++]);
    } else if (c == '"') {
      break;
    }
  }
}

void skipRawStringLiteral(const std::string &s, size_t &i) {
  ++i;
  while (i < s.size()) {
    char c = s[i++];
    if (c == '\\' && i < s.size()) {
      ++i;
    } else if (c == '"') {
      break;
    }
  }
}

void skipLineComment(const std::string &s, size_t &i) {
  while (i < s.size() && s[i] != '\n')
    ++i;
  if (i < s.size())
    ++i;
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
  size_t i = 0;
  if (inBlockComment) {
    if (!consumeBlockCommentBody(s, i))
      return out;
    inBlockComment = false;
    out.push_back(' ');
  }
  while (i < s.size()) {
    if (isLineCommentAt(s, i))
      break;
    if (isBlockCommentStartAt(s, i)) {
      i += 2;
      if (!consumeBlockCommentBody(s, i)) {
        inBlockComment = true;
        break;
      }
      out.push_back(' ');
      continue;
    }
    if (s[i] == '"') {
      appendRawStringLiteral(s, i, out);
      continue;
    }
    out.push_back(s[i++]);
  }
  return out;
}

void advanceCommentStateOverCodeLine(const std::string &s,
                                     bool &inBlockComment) {
  size_t i = 0;
  if (inBlockComment) {
    if (!consumeBlockCommentBody(s, i))
      return;
    inBlockComment = false;
  }
  while (i < s.size()) {
    if (isLineCommentAt(s, i))
      break;
    if (isBlockCommentStartAt(s, i)) {
      i += 2;
      if (!consumeBlockCommentBody(s, i)) {
        inBlockComment = true;
        break;
      }
      continue;
    }
    if (s[i] == '"') {
      skipRawStringLiteral(s, i);
      continue;
    }
    ++i;
  }
}

bool lineStartsWithLeadingAttrHash(const std::string &s, bool inBlockComment) {
  if (inBlockComment)
    return false;
  size_t i = 0;
  while (i < s.size()) {
    skipHorizWs(s, i);
    if (isBlockCommentStartAt(s, i)) {
      i += 2;
      if (!consumeBlockCommentBody(s, i))
        return false;
      continue;
    }
    break;
  }
  return i + 1 < s.size() && s[i] == '#' && s[i + 1] == '[';
}

// @req NSX-8.1-003
bool lineStartsWithHash(const std::string &s, bool inBlockComment,
                        LanguageEdition edition = LanguageEdition::V1_0) {
  if (inBlockComment)
    return false;
  if (edition == LanguageEdition::V1_1 &&
      lineStartsWithLeadingAttrHash(s, inBlockComment))
    return false;
  size_t i = 0;
  skipHorizWs(s, i);
  return i < s.size() && s[i] == '#';
}

bool hasAnyPreprocessorSyntax(const std::string &source,
                              LanguageEdition edition,
                              bool &sawLeadingAttrOut) {
  sawLeadingAttrOut = false;
  bool foundDirective =
      (source.find("__FILE__") != std::string::npos ||
       source.find("__LINE__") != std::string::npos);
  auto lines = splitLogicalLines(source, /*stripBom=*/true);
  bool inBlock = false;
  for (const auto &ll : lines) {
    if (edition == LanguageEdition::V1_1 &&
        lineStartsWithLeadingAttrHash(ll.text, inBlock)) {
      sawLeadingAttrOut = true;
    } else if (lineStartsWithHash(ll.text, inBlock, edition)) {
      foundDirective = true;
    }
    advanceCommentStateOverCodeLine(ll.text, inBlock);
  }
  return foundDirective;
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

std::string virtualLookupKey(const std::string &path) {
  std::string key = canonicalFileKey(path);
#ifdef _WIN32
  for (char &ch : key) {
    if (ch == '\\')
      ch = '/';
    else
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
#endif
  return key;
}

unsigned hexDigitVal(char c) {
  auto uc = static_cast<unsigned char>(c);
  if (std::isdigit(uc))
    return static_cast<unsigned>(c - '0');
  return static_cast<unsigned>((std::tolower(uc) - 'a') + 10);
}

int64_t arithmeticShiftRight(int64_t v, int64_t sh) {
  if (sh < 0 || sh >= 64)
    return 0;
  const auto amount = static_cast<unsigned>(sh);
  const auto uv = static_cast<uint64_t>(v);
  if (v >= 0)
    return static_cast<int64_t>(uv >> amount);
  return -static_cast<int64_t>((~uv) >> amount) - 1;
}

// Recursive-descent integer expression parser for `#if` / `#elif`.
struct IfExprParser {
  const std::string &s;
  size_t p = 0;
  DiagnosticEngine &diag;
  const SourceLoc &loc;

  void skipWs() { skipHorizWs(s, p); }

  bool consume(const char *op) {
    skipWs();
    size_t n = std::char_traits<char>::length(op);
    if (s.compare(p, n, op) == 0) {
      if (n == 1 &&
          (op[0] == '<' || op[0] == '>' || op[0] == '=' || op[0] == '!' ||
           op[0] == '&' || op[0] == '|') &&
          p + 1 < s.size() && (s[p + 1] == op[0] || s[p + 1] == '='))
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
        v = (sh >= 0 && sh < 64)
                ? static_cast<int64_t>(static_cast<uint64_t>(v) << sh)
                : 0;
      } else if (consume(">>")) {
        int64_t sh = parseAdd();
        v = arithmeticShiftRight(v, sh);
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
      if (consume("*")) {
        v *= parseUnary();
      } else if (consume("/")) {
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

  int64_t parseHexNumber() {
    p += 2;
    uint64_t acc = 0;
    while (p < s.size() &&
           (std::isxdigit(static_cast<unsigned char>(s[p])) || s[p] == '_')) {
      if (s[p] != '_')
        acc = (acc << 4) | hexDigitVal(s[p]);
      ++p;
    }
    return static_cast<int64_t>(acc);
  }

  int64_t parseBinNumber() {
    p += 2;
    uint64_t acc = 0;
    while (p < s.size() && (s[p] == '0' || s[p] == '1' || s[p] == '_')) {
      if (s[p] != '_')
        acc = (acc << 1) | static_cast<uint64_t>(s[p] - '0');
      ++p;
    }
    return static_cast<int64_t>(acc);
  }

  int64_t parseNumber() {
    if (s[p] == '0' && p + 1 < s.size() &&
        (s[p + 1] == 'x' || s[p + 1] == 'X'))
      return parseHexNumber();
    if (s[p] == '0' && p + 1 < s.size() &&
        (s[p + 1] == 'b' || s[p + 1] == 'B'))
      return parseBinNumber();
    uint64_t acc = 0;
    while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p])))
      acc = (acc * 10) + static_cast<uint64_t>(s[p++] - '0');
    return static_cast<int64_t>(acc);
  }

  int64_t parsePrimary() {
    skipWs();
    if (p < s.size() && s[p] == '(') {
      ++p;
      int64_t v = parseExpr();
      consume(")");
      return v;
    }
    if (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p])))
      return parseNumber();
    if (p < s.size() && isIdentStartCh(static_cast<unsigned char>(s[p]))) {
      p = scanIdentEnd(s, p);
      return 0; // Unresolved identifier in #if evaluates to 0.
    }
    diag.error("E1012", "preprocess", loc, "invalid token in '#if' expression");
    if (p < s.size())
      ++p;
    return 0;
  }
};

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
    for (const auto &vf : opts_.virtualFiles)
      virtualByKey_[virtualLookupKey(vf.first)] = &vf.second;
  }

  PreprocessResult run(const std::string &filename, const std::string &source) {
    PreprocessResult res;
    bool sawLeadingAttr = false;
    bool hasSyntax =
        hasAnyPreprocessorSyntax(source, opts_.edition, sawLeadingAttr);
    if (sawLeadingAttr)
      reqIds_.emplace_back("NSX-8.1-003");
    if (opts_.defines.empty() && opts_.undefs.empty() && !hasSyntax) {
      res.used = false;
      res.text = source;
      return res;
    }

    // @req NSX-1.1-021
    reqIds_.emplace_back("NSX-1.1-021");
    res.used = true;
    processBuffer(filename, source, /*depth=*/0, /*stripBom=*/true,
                  SourceLoc{filename, 1, 1}, res);
    return res;
  }

private:
  struct MacroPiece {
    std::string text;
    bool isPasteMarker = false;
    bool preSubstituted = false;
  };

  struct MacroArgMaps {
    std::unordered_map<std::string, std::string> raw;
    std::unordered_map<std::string, std::string> expanded;
  };

  struct MacroExpandEnv {
    std::set<std::string> &expanding;
    unsigned depth;
    const std::string &curFile;
    int line;

    MacroExpandEnv(std::set<std::string> &expandingSet, unsigned expandDepth,
                   const std::string &file, int curLine)
        : expanding(expandingSet), depth(expandDepth), curFile(file),
          line(curLine) {}

    MacroExpandEnv nested(int atLine) const {
      return MacroExpandEnv(expanding, depth + 1, curFile, atLine);
    }
  };

  struct MacroScanState {
    const std::string &text;
    size_t i = 0;
    int curLine;
    std::string out;

    MacroScanState(const std::string &src, int startLine)
        : text(src), curLine(startLine) {
      out.reserve(src.size());
    }
  };

  struct BufferProcessState {
    const std::string &filename;
    unsigned depth;
    PreprocessResult &out;
    std::vector<CondFrame> condStack;
    bool inBlockComment = false;

    BufferProcessState(const std::string &file, unsigned incDepth,
                       PreprocessResult &result)
        : filename(file), depth(incDepth), out(result) {}
  };

  const PreprocessorOptions &opts_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
  std::unordered_map<std::string, MacroDef> macros_;
  std::unordered_map<std::string, const std::string *> virtualByKey_;
  std::set<std::string> pragmaOnceSet_;

  const std::string *findVirtualFile(const std::string &path) const {
    if (virtualByKey_.empty())
      return nullptr;
    auto it = virtualByKey_.find(virtualLookupKey(path));
    return (it != virtualByKey_.end()) ? it->second : nullptr;
  }

  void addReq(const char *id) { reqIds_.emplace_back(id); }

  static bool isCondActive(const std::vector<CondFrame> &stack) {
    return stack.empty() ? true : stack.back().currentActive;
  }

  static void appendEscapedStringChar(std::string &out, char c) {
    if (c == '\\')
      out += "\\\\";
    else if (c == '"')
      out += "\\\"";
    else
      out.push_back(c);
  }

  static std::string escapeStringLiteral(const std::string &s) {
    std::string out = "\"";
    for (char c : s)
      appendEscapedStringChar(out, c);
    out.push_back('"');
    return out;
  }

  static void appendStringifiedQuotedToken(const std::string &s, size_t &i,
                                           std::string &out) {
    out += "\\\"";
    ++i;
    while (i < s.size()) {
      char c = s[i++];
      appendEscapedStringChar(out, c);
      if (c == '\\' && i < s.size()) {
        appendEscapedStringChar(out, s[i++]);
      } else if (c == '"') {
        break;
      }
    }
  }

  static std::string stringifyMacroArg(const std::string &raw) {
    std::string trimmed = trimAsciiWs(raw);
    std::string out = "\"";
    bool pendingWs = false;
    for (size_t i = 0; i < trimmed.size();) {
      char c = trimmed[i];
      if (isAsciiSpace(c)) {
        pendingWs = true;
        ++i;
        continue;
      }
      if (pendingWs) {
        out.push_back(' ');
        pendingWs = false;
      }
      if (c == '"') {
        appendStringifiedQuotedToken(trimmed, i, out);
        continue;
      }
      appendEscapedStringChar(out, c);
      ++i;
    }
    out.push_back('"');
    return out;
  }

  std::string pasteObjectMacroBody(const std::string &body) {
    if (body.find("##") == std::string::npos)
      return body;
    std::string out;
    bool pasted = false;
    for (size_t i = 0; i < body.size();) {
      if (body[i] == '"') {
        appendRawStringLiteral(body, i, out);
        continue;
      }
      if (isTokenPasteAt(body, i)) {
        trimTrailingHorizWs(out);
        i += 2;
        skipHorizWs(body, i);
        pasted = true;
        continue;
      }
      out.push_back(body[i++]);
    }
    if (pasted)
      addReq("NSX-1.1-027");
    return out;
  }

  static void appendBlockCommentTrackingLines(MacroScanState &scan) {
    scan.out.append("/*");
    scan.i += 2;
    while (scan.i < scan.text.size()) {
      if (isBlockCommentEndAt(scan.text, scan.i)) {
        scan.out.append("*/");
        scan.i += 2;
        return;
      }
      if (scan.text[scan.i] == '\n')
        ++scan.curLine;
      scan.out.push_back(scan.text[scan.i++]);
    }
  }

  static void appendStringLiteralTrackingLines(MacroScanState &scan) {
    scan.out.push_back(scan.text[scan.i++]);
    while (scan.i < scan.text.size()) {
      char c = scan.text[scan.i++];
      if (c == '\n')
        ++scan.curLine;
      scan.out.push_back(c);
      if (c == '\\' && scan.i < scan.text.size()) {
        char next = scan.text[scan.i++];
        if (next == '\n')
          ++scan.curLine;
        scan.out.push_back(next);
      } else if (c == '"') {
        return;
      }
    }
  }

  static int countNewlinesInRange(const std::string &text, size_t begin,
                                  size_t end) {
    int count = 0;
    for (size_t k = begin; k < end; ++k) {
      if (text[k] == '\n')
        ++count;
    }
    return count;
  }

  static bool normalizeMacroCallArgs(const MacroDef &def,
                                     std::vector<std::string> &rawArgs) {
    if (def.params.empty() && rawArgs.size() == 1 &&
        trimHoriz(rawArgs[0]).empty()) {
      rawArgs.clear();
    }
    return def.isVariadic && rawArgs.size() <= def.params.size();
  }

  bool validateMacroArgCount(const std::string &ident, const MacroDef &def,
                             size_t actualCount, const std::string &curFile,
                             int callLine) {
    if (!def.isVariadic && actualCount != def.params.size()) {
      diag_.error("E1012", "preprocess", SourceLoc{curFile, callLine, 1},
                  "macro '" + ident + "' expects " +
                      std::to_string(def.params.size()) +
                      " argument(s), got " + std::to_string(actualCount));
      return false;
    }
    if (def.isVariadic && actualCount < def.params.size()) {
      diag_.error("E1012", "preprocess", SourceLoc{curFile, callLine, 1},
                  "variadic macro '" + ident + "' expects at least " +
                      std::to_string(def.params.size()) + " argument(s)");
      return false;
    }
    return true;
  }

  bool tryExpandPercentMacro(MacroScanState &scan, const MacroExpandEnv &env) {
    // Token concatenation `%MACRO_NAME%`
    // @req NSX-1.1-025
    const std::string &text = scan.text;
    if (text[scan.i] != '%' || scan.i + 2 >= text.size() ||
        !isIdentStartCh(static_cast<unsigned char>(text[scan.i + 1])))
      return false;
    size_t j = scanIdentEnd(text, scan.i + 1);
    if (j >= text.size() || text[j] != '%')
      return false;
    std::string mname = text.substr(scan.i + 1, j - (scan.i + 1));
    auto it = macros_.find(mname);
    if (it == macros_.end() || it->second.isFunctionLike ||
        env.expanding.count(mname))
      return false;
    addReq("NSX-1.1-025");
    env.expanding.insert(mname);
    std::string bodyReady = pasteObjectMacroBody(it->second.body);
    std::string rep = trimHoriz(expandCode(bodyReady, env.nested(scan.curLine)));
    env.expanding.erase(mname);
    scan.out += rep;
    scan.i = j + 1;
    return true;
  }

  void expandFunctionMacroCall(const std::string &ident, const MacroDef &def,
                               size_t identEnd, MacroScanState &scan,
                               const MacroExpandEnv &env) {
    // Function-like macro invocation: allow whitespace before `(`.
    const std::string &text = scan.text;
    int callLine = scan.curLine;
    size_t p = identEnd;
    while (p < text.size() &&
           (text[p] == ' ' || text[p] == '\t' || text[p] == '\n'))
      ++p;
    if (p >= text.size() || text[p] != '(') {
      scan.out += ident;
      scan.i = identEnd;
      return;
    }

    std::vector<std::string> rawArgs;
    size_t closePos = 0;
    if (!parseMacroCallArgs(text, p, rawArgs, closePos)) {
      scan.out += ident;
      scan.i = identEnd;
      return;
    }

    bool vaEmpty = normalizeMacroCallArgs(def, rawArgs);
    if (!validateMacroArgCount(ident, def, rawArgs.size(), env.curFile,
                               callLine)) {
      scan.out += text.substr(scan.i, closePos + 1 - scan.i);
      scan.curLine += countNewlinesInRange(text, scan.i, closePos + 1);
      scan.i = closePos + 1;
      return;
    }

    addReq("NSX-1.1-023");
    if (def.isVariadic) {
      // @req NSX-1.1-028
      addReq("NSX-1.1-028");
    }
    MacroExpandEnv callEnv = env.nested(callLine);
    std::string sub = substituteFunctionMacro(def, rawArgs, vaEmpty, callEnv);
    env.expanding.insert(ident);
    scan.out += expandCode(sub, callEnv);
    env.expanding.erase(ident);
    scan.curLine += countNewlinesInRange(text, scan.i, closePos + 1);
    scan.i = closePos + 1;
  }

  void expandIdentifierOrMacro(MacroScanState &scan,
                               const MacroExpandEnv &env) {
    size_t j = scanIdentEnd(scan.text, scan.i);
    std::string ident = scan.text.substr(scan.i, j - scan.i);
    auto it = macros_.find(ident);
    if (it == macros_.end()) {
      if (ident == "__FILE__") {
        // @req NSX-1.1-029
        addReq("NSX-1.1-029");
        scan.out += escapeStringLiteral(env.curFile);
      } else if (ident == "__LINE__") {
        // @req NSX-1.1-029
        addReq("NSX-1.1-029");
        scan.out += std::to_string(scan.curLine);
      } else {
        scan.out += ident;
      }
      scan.i = j;
      return;
    }
    if (env.expanding.count(ident)) {
      scan.out += ident;
      scan.i = j;
      return;
    }
    if (!it->second.isFunctionLike) {
      // @req NSX-1.1-023
      addReq("NSX-1.1-023");
      env.expanding.insert(ident);
      std::string bodyReady = pasteObjectMacroBody(it->second.body);
      scan.out += expandCode(bodyReady, env.nested(scan.curLine));
      env.expanding.erase(ident);
      scan.i = j;
      return;
    }
    expandFunctionMacroCall(ident, it->second, j, scan, env);
  }

  std::string expandCode(const std::string &text, const MacroExpandEnv &env) {
    if (env.depth > kMaxExpandDepth)
      return text;
    MacroScanState scan(text, env.line);

    while (scan.i < text.size()) {
      if (isLineCommentAt(text, scan.i)) {
        scan.out.append(text, scan.i, std::string::npos);
        break;
      }
      if (isBlockCommentStartAt(text, scan.i)) {
        appendBlockCommentTrackingLines(scan);
        continue;
      }
      if (text[scan.i] == '"') {
        appendStringLiteralTrackingLines(scan);
        continue;
      }
      if (tryExpandPercentMacro(scan, env)) {
        continue;
      }
      if (isIdentStartCh(static_cast<unsigned char>(text[scan.i]))) {
        expandIdentifierOrMacro(scan, env);
        continue;
      }
      if (text[scan.i] == '\n')
        ++scan.curLine;
      scan.out.push_back(text[scan.i++]);
    }
    return scan.out;
  }

  std::string expandRootCode(const std::string &text,
                             const std::string &curFile, int startLine) {
    std::set<std::string> exp;
    return expandCode(text, MacroExpandEnv(exp, 0, curFile, startLine));
  }

  static bool parseMacroCallArgs(const std::string &text, size_t lparenPos,
                                 std::vector<std::string> &argsOut,
                                 size_t &rparenOut) {
    argsOut.clear();
    int parenDepth = 0;
    size_t argStart = lparenPos + 1;
    for (size_t i = lparenPos; i < text.size();) {
      if (isBlockCommentStartAt(text, i)) {
        i += 2;
        if (!consumeBlockCommentBody(text, i))
          return false;
        continue;
      }
      if (isLineCommentAt(text, i)) {
        skipLineComment(text, i);
        continue;
      }
      if (text[i] == '"') {
        skipRawStringLiteral(text, i);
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
      ++i;
    }
    return false;
  }

  MacroArgMaps buildMacroArgMaps(const MacroDef &def,
                                 const std::vector<std::string> &rawArgs,
                                 const MacroExpandEnv &env) {
    MacroArgMaps maps;
    for (size_t idx = 0; idx < def.params.size(); ++idx) {
      std::string rv = (idx < rawArgs.size()) ? trimHoriz(rawArgs[idx]) : "";
      maps.raw[def.params[idx]] = rv;
      maps.expanded[def.params[idx]] = expandCode(rv, env);
    }
    if (!def.isVariadic)
      return maps;
    std::string vaRaw;
    std::string vaExp;
    for (size_t idx = def.params.size(); idx < rawArgs.size(); ++idx) {
      std::string rv = trimHoriz(rawArgs[idx]);
      if (idx > def.params.size()) {
        vaRaw += ", ";
        vaExp += ", ";
      }
      vaRaw += rv;
      vaExp += expandCode(rv, env);
    }
    maps.raw["__VA_ARGS__"] = std::move(vaRaw);
    maps.expanded["__VA_ARGS__"] = std::move(vaExp);
    return maps;
  }

  static bool tryElideVariadicComma(const MacroDef &def, bool vaEmpty,
                                    const std::string &b, size_t &i,
                                    std::vector<MacroPiece> &pieces) {
    if (!def.isVariadic || !vaEmpty || pieces.empty() ||
        pieces.back().isPasteMarker || pieces.back().text != ",")
      return false;
    if (i >= b.size() || !isIdentStartCh(static_cast<unsigned char>(b[i])))
      return false;
    size_t e = scanIdentEnd(b, i);
    if (b.substr(i, e - i) != "__VA_ARGS__")
      return false;
    pieces.pop_back();
    i = e;
    return true;
  }

  void handleMacroBodyPaste(const MacroDef &def, bool vaEmpty,
                            const std::string &b, size_t &i,
                            std::vector<MacroPiece> &pieces) {
    // @req NSX-1.1-027
    addReq("NSX-1.1-027");
    while (!pieces.empty() && !pieces.back().isPasteMarker &&
           trimHoriz(pieces.back().text).empty()) {
      pieces.pop_back();
    }
    i += 2;
    skipHorizWs(b, i);
    if (tryElideVariadicComma(def, vaEmpty, b, i, pieces))
      return;
    if (!pieces.empty())
      pieces.push_back({"##MARKER##", true, false});
  }

  bool tryStringifyMacroParam(
      const std::string &b, size_t &i,
      const std::unordered_map<std::string, std::string> &rawMap,
      std::vector<MacroPiece> &pieces) {
    size_t p = i + 1;
    skipHorizWs(b, p);
    if (p >= b.size() || !isIdentStartCh(static_cast<unsigned char>(b[p])))
      return false;
    size_t e = scanIdentEnd(b, p);
    std::string pname = b.substr(p, e - p);
    auto rit = rawMap.find(pname);
    if (rit == rawMap.end())
      return false;
    // @req NSX-1.1-026
    addReq("NSX-1.1-026");
    pieces.push_back({stringifyMacroArg(rit->second), false, true});
    i = e;
    return true;
  }

  // Tokenize macro body, handling `#param` stringification, `##` token pasting
  // (including `, ## __VA_ARGS__` comma elision), and `#` NSX signed width
  // casts (`W#(expr)`).
  std::vector<MacroPiece> tokenizeMacroBody(const MacroDef &def, bool vaEmpty,
                                            const MacroArgMaps &maps) {
    const std::string &b = def.body;
    std::vector<MacroPiece> pieces;
    for (size_t i = 0; i < b.size();) {
      if (b[i] == '"') {
        std::string s;
        appendRawStringLiteral(b, i, s);
        pieces.push_back({std::move(s), false, true});
        continue;
      }
      if (isTokenPasteAt(b, i)) {
        handleMacroBodyPaste(def, vaEmpty, b, i, pieces);
        continue;
      }
      if (b[i] == '#' && tryStringifyMacroParam(b, i, maps.raw, pieces))
        continue;
      if (isIdentStartCh(static_cast<unsigned char>(b[i]))) {
        size_t j = scanIdentEnd(b, i);
        pieces.push_back({b.substr(i, j - i), false, false});
        i = j;
        continue;
      }
      size_t j = i + 1;
      if (isHorizSpace(b[i]))
        skipHorizWs(b, j);
      pieces.push_back({b.substr(i, j - i), false, false});
      i = j;
    }
    return pieces;
  }

  static std::string assembleMacroPieces(const std::vector<MacroPiece> &pieces,
                                         const MacroArgMaps &maps) {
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
      auto rit = maps.raw.find(pieces[i].text);
      if (rit != maps.raw.end()) {
        auto eit = maps.expanded.find(pieces[i].text);
        out += adjacentToPaste ? rit->second : eit->second;
      } else {
        out += pieces[i].text;
      }
    }
    return out;
  }

  std::string substituteFunctionMacro(const MacroDef &def,
                                      const std::vector<std::string> &rawArgs,
                                      bool vaEmpty,
                                      const MacroExpandEnv &env) {
    MacroArgMaps maps = buildMacroArgMaps(def, rawArgs, env);
    std::vector<MacroPiece> pieces = tokenizeMacroBody(def, vaEmpty, maps);
    return assembleMacroPieces(pieces, maps);
  }

  std::string consumeDefinedOperator(const std::string &rawExpr, size_t &i,
                                     size_t afterKw) const {
    size_t p = afterKw;
    skipHorizWs(rawExpr, p);
    bool hasParen = false;
    if (p < rawExpr.size() && rawExpr[p] == '(') {
      hasParen = true;
      ++p;
      skipHorizWs(rawExpr, p);
    }
    size_t nStart = p;
    while (p < rawExpr.size() &&
           isIdentContCh(static_cast<unsigned char>(rawExpr[p])))
      ++p;
    std::string target = rawExpr.substr(nStart, p - nStart);
    if (hasParen) {
      skipHorizWs(rawExpr, p);
      if (p < rawExpr.size() && rawExpr[p] == ')')
        ++p;
    }
    i = p;
    return macros_.count(target) ? "1" : "0";
  }

  std::string replaceDefinedOperators(const std::string &rawExpr) const {
    std::string pre;
    for (size_t i = 0; i < rawExpr.size();) {
      if (rawExpr[i] == '"') {
        appendRawStringLiteral(rawExpr, i, pre);
        continue;
      }
      if (isIdentStartCh(static_cast<unsigned char>(rawExpr[i]))) {
        size_t j = scanIdentEnd(rawExpr, i);
        std::string id = rawExpr.substr(i, j - i);
        if (id == "defined") {
          pre += consumeDefinedOperator(rawExpr, i, j);
        } else {
          pre += id;
          i = j;
        }
        continue;
      }
      pre.push_back(rawExpr[i++]);
    }
    return pre;
  }

  // Evaluate `#if` / `#elif` constant integer expressions.
  int64_t evalIfExpr(const std::string &rawExpr, const SourceLoc &loc) {
    // 1. Replace `defined(NAME)` and `defined NAME` before macro expansion.
    std::string pre = replaceDefinedOperators(rawExpr);

    std::string expanded = expandRootCode(pre, loc.file, loc.line);

    // 2. Recursive-descent integer expression parser.
    IfExprParser ep{expanded, 0, diag_, loc};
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
      std::string candStr = cand.string();
      if (findVirtualFile(candStr) != nullptr ||
          std::filesystem::is_regular_file(cand, ec))
        return candStr;
      return "";
    };

    std::error_code ec;
    std::filesystem::path incPath(incName);
    if (incPath.is_absolute()) {
      if (findVirtualFile(incName) != nullptr ||
          std::filesystem::is_regular_file(incPath, ec))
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

  static ParsedDirective parseDirectiveLine(const std::string &rawLine,
                                            bool &inBlockComment) {
    std::string cleaned = stripDirectiveComments(rawLine, inBlockComment);
    size_t pos = 0;
    skipHorizWs(cleaned, pos);
    if (pos < cleaned.size() && cleaned[pos] == '#')
      ++pos;
    skipHorizWs(cleaned, pos);
    size_t kwStart = pos;
    while (pos < cleaned.size() &&
           isIdentContCh(static_cast<unsigned char>(cleaned[pos])))
      ++pos;
    std::string dir = cleaned.substr(kwStart, pos - kwStart);
    skipHorizWs(cleaned, pos);
    return ParsedDirective{std::move(dir), cleaned.substr(pos)};
  }

  void handleIfdefDirective(const std::string &dir, const std::string &rest,
                            const SourceLoc &curLoc,
                            std::vector<CondFrame> &condStack) {
    // @req NSX-1.1-024
    addReq("NSX-1.1-024");
    bool active = isCondActive(condStack);
    std::string name = extractLeadingIdentCont(trimHoriz(rest));
    bool cond = !name.empty() && macros_.count(name) > 0;
    if (dir == "ifndef")
      cond = !cond;
    CondFrame cf;
    cf.parentActive = active;
    cf.anyTaken = active && cond;
    cf.currentActive = active && cond;
    cf.openLoc = curLoc;
    condStack.push_back(std::move(cf));
  }

  void handleIfDirective(const std::string &rest, const SourceLoc &curLoc,
                         std::vector<CondFrame> &condStack) {
    // @req NSX-1.1-024
    addReq("NSX-1.1-024");
    bool active = isCondActive(condStack);
    bool cond = active && (evalIfExpr(rest, curLoc) != 0);
    CondFrame cf;
    cf.parentActive = active;
    cf.anyTaken = active && cond;
    cf.currentActive = active && cond;
    cf.openLoc = curLoc;
    condStack.push_back(std::move(cf));
  }

  void handleElifDirective(const std::string &rest, const SourceLoc &curLoc,
                           std::vector<CondFrame> &condStack) {
    addReq("NSX-1.1-024");
    if (condStack.empty() || condStack.back().seenElse) {
      diag_.error("E1012", "preprocess", curLoc,
                  "unexpected '#elif' directive");
      return;
    }
    CondFrame &cf = condStack.back();
    if (cf.parentActive && !cf.anyTaken) {
      bool cond = (evalIfExpr(rest, curLoc) != 0);
      cf.anyTaken = cond;
      cf.currentActive = cond;
    } else {
      cf.currentActive = false;
    }
  }

  void handleElseDirective(const SourceLoc &curLoc,
                           std::vector<CondFrame> &condStack) {
    addReq("NSX-1.1-024");
    if (condStack.empty() || condStack.back().seenElse) {
      diag_.error("E1012", "preprocess", curLoc,
                  "unexpected '#else' directive");
      return;
    }
    CondFrame &cf = condStack.back();
    cf.seenElse = true;
    cf.currentActive = cf.parentActive && !cf.anyTaken;
    cf.anyTaken = true;
  }

  void handleEndifDirective(const SourceLoc &curLoc,
                            std::vector<CondFrame> &condStack) {
    addReq("NSX-1.1-024");
    if (condStack.empty()) {
      diag_.error("E1012", "preprocess", curLoc,
                  "unexpected '#endif' directive");
      return;
    }
    condStack.pop_back();
  }

  bool tryHandleConditionalDirective(const std::string &dir,
                                     const std::string &rest,
                                     const SourceLoc &curLoc,
                                     std::vector<CondFrame> &condStack) {
    if (dir == "ifdef" || dir == "ifndef") {
      handleIfdefDirective(dir, rest, curLoc, condStack);
      return true;
    }
    if (dir == "if") {
      handleIfDirective(rest, curLoc, condStack);
      return true;
    }
    if (dir == "elif") {
      handleElifDirective(rest, curLoc, condStack);
      return true;
    }
    if (dir == "else") {
      handleElseDirective(curLoc, condStack);
      return true;
    }
    if (dir == "endif") {
      handleEndifDirective(curLoc, condStack);
      return true;
    }
    return false;
  }

  bool parseFunctionMacroParams(const std::string &plist,
                                const SourceLoc &curLoc, MacroDef &md) {
    std::vector<std::string> rawP;
    std::stringstream ss(plist);
    std::string item;
    while (std::getline(ss, item, ',')) {
      std::string pt = trimHoriz(item);
      if (!pt.empty())
        rawP.push_back(std::move(pt));
    }
    for (size_t pi = 0; pi < rawP.size(); ++pi) {
      if (rawP[pi] == "...") {
        if (pi + 1 != rawP.size()) {
          diag_.error("E1012", "preprocess", curLoc,
                      "'...' must be the last macro parameter");
          return false;
        }
        md.isVariadic = true;
      } else {
        md.params.push_back(rawP[pi]);
      }
    }
    return true;
  }

  void handleDefineDirective(const std::string &rest, const SourceLoc &curLoc) {
    // @req NSX-1.1-023
    addReq("NSX-1.1-023");
    size_t di = 0;
    while (di < rest.size() &&
           isIdentContCh(static_cast<unsigned char>(rest[di])))
      ++di;
    if (di == 0 || !isIdentStartCh(static_cast<unsigned char>(rest[0]))) {
      diag_.error("E1012", "preprocess", curLoc,
                  "expected macro identifier after '#define'");
      return;
    }
    std::string mname = rest.substr(0, di);
    MacroDef md;
    if (di < rest.size() && rest[di] == '(') {
      md.isFunctionLike = true;
      size_t closeP = rest.find(')', di + 1);
      if (closeP == std::string::npos) {
        diag_.error("E1012", "preprocess", curLoc,
                    "unterminated macro parameter list");
        return;
      }
      std::string plist = rest.substr(di + 1, closeP - (di + 1));
      if (!parseFunctionMacroParams(plist, curLoc, md))
        return;
      md.body = trimHoriz(rest.substr(closeP + 1));
    } else {
      md.body = trimHoriz(rest.substr(di));
    }
    macros_[mname] = std::move(md);
  }

  static bool isValidIncludeHeaderSpec(const std::string &r) {
    if (r.size() < 2)
      return false;
    if (r.front() == '"')
      return r.find('"', 1) != std::string::npos;
    if (r.front() == '<')
      return r.find('>', 1) != std::string::npos;
    return false;
  }

  void handleIncludeDirective(int physLine, const std::string &rest,
                              const SourceLoc &curLoc,
                              BufferProcessState &state) {
    // @req NSX-1.1-022
    addReq("NSX-1.1-022");
    std::string r = trimHoriz(rest);
    if (r.size() < 2 || (r.front() != '"' && r.front() != '<')) {
      r = trimHoriz(expandRootCode(r, state.filename, physLine));
    }
    if (!isValidIncludeHeaderSpec(r)) {
      diag_.error("E1011", "preprocess", curLoc,
                  "expected \"filename\" or <filename> after '#include'");
      return;
    }
    bool isSys = (r.front() == '<');
    char closeCh = isSys ? '>' : '"';
    size_t endQ = r.find(closeCh, 1);
    std::string incTarget = r.substr(1, endQ - 1);
    std::string resolved = resolveIncludePath(state.filename, incTarget, isSys);
    if (resolved.empty()) {
      diag_.error("E1011", "preprocess", curLoc,
                  "cannot find included file '" + incTarget + "'");
      return;
    }
    if (std::find(state.out.includedFiles.begin(),
                  state.out.includedFiles.end(),
                  resolved) == state.out.includedFiles.end()) {
      state.out.includedFiles.push_back(resolved);
    }
    std::string key = canonicalFileKey(resolved);
    if (pragmaOnceSet_.count(key))
      return;
    if (const std::string *virtText = findVirtualFile(resolved)) {
      processBuffer(resolved, *virtText, state.depth + 1, /*stripBom=*/true,
                    curLoc, state.out);
      return;
    }
    std::ifstream ifs(resolved, std::ios::binary);
    if (!ifs) {
      std::string msg = "cannot open included file '" + resolved + "'";
      if (!state.out.hadIoError) {
        state.out.hadIoError = true;
        state.out.ioErrorMessage = msg;
      }
      diag_.error("E1011", "preprocess", curLoc, msg);
      return;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    processBuffer(resolved, ss.str(), state.depth + 1, /*stripBom=*/true,
                  curLoc, state.out);
  }

  void handlePragmaDirective(const LogicalLine &ll, const std::string &rest,
                             const SourceLoc &curLoc,
                             const std::string &filename) {
    std::string trimmed = trimHoriz(rest);
    if (trimmed == "once") {
      pragmaOnceSet_.insert(canonicalFileKey(filename));
      return;
    }
    if (trimmed.rfind("nsx ", 0) != 0 && trimmed.rfind("nsx\t", 0) != 0)
      return;
    std::string body = trimHoriz(trimmed.substr(3));
    std::string level = extractLeadingIdentCont(body);
    std::string msg = trimHoriz(body.substr(level.size()));
    if (msg.empty())
      msg = "diagnostic pragma";

    size_t startIdx = 0;
    skipHorizWs(ll.text, startIdx);
    int startCol = static_cast<int>(startIdx) + 1;
    int endCol = static_cast<int>(ll.text.size()) + 1;
    SourceLoc span{curLoc.file, curLoc.line, startCol, curLoc.line, endCol};

    if (level == "warning")
      diag_.warning("W1010", "preprocess", span, msg);
    else if (level == "info")
      diag_.info("I1010", "preprocess", span, msg);
    else if (level == "hint")
      diag_.hint("H1010", "preprocess", span, msg);
  }

  void handleDirectiveLine(const LogicalLine &ll, const SourceLoc &curLoc,
                           BufferProcessState &state) {
    ParsedDirective pd = parseDirectiveLine(ll.text, state.inBlockComment);
    if (pd.keyword.empty())
      return;
    if (tryHandleConditionalDirective(pd.keyword, pd.rest, curLoc,
                                      state.condStack))
      return;
    if (!isCondActive(state.condStack))
      return;
    if (pd.keyword == "define") {
      handleDefineDirective(pd.rest, curLoc);
      return;
    }
    if (pd.keyword == "undef") {
      macros_.erase(extractLeadingIdentCont(trimHoriz(pd.rest)));
      return;
    }
    if (pd.keyword == "pragma") {
      handlePragmaDirective(ll, pd.rest, curLoc, state.filename);
      return;
    }
    if (pd.keyword == "include") {
      handleIncludeDirective(ll.physLine, pd.rest, curLoc, state);
      return;
    }
    diag_.error("E1012", "preprocess", curLoc,
                "unknown preprocessor directive '#" + pd.keyword + "'");
  }

  void updateMacroParenState(char ch, const std::string &lastIdent,
                             int &parenDepth,
                             bool &awaitingCloseForMacro) const {
    if (ch == '(') {
      if (parenDepth > 0) {
        ++parenDepth;
        return;
      }
      auto mit = macros_.find(lastIdent);
      if (mit != macros_.end() && mit->second.isFunctionLike) {
        awaitingCloseForMacro = true;
        parenDepth = 1;
      }
      return;
    }
    if (ch == ')' && parenDepth > 0) {
      --parenDepth;
      if (parenDepth == 0)
        awaitingCloseForMacro = false;
    }
  }

  bool hasUnclosedMacroCall(const std::string &buf) const {
    int parenDepth = 0;
    std::string lastIdent;
    bool awaitingCloseForMacro = false;
    for (size_t k = 0; k < buf.size();) {
      if (isLineCommentAt(buf, k))
        break;
      if (isBlockCommentStartAt(buf, k)) {
        k += 2;
        if (!consumeBlockCommentBody(buf, k))
          break;
        continue;
      }
      if (buf[k] == '"') {
        lastIdent.clear();
        skipRawStringLiteral(buf, k);
        continue;
      }
      if (isIdentStartCh(static_cast<unsigned char>(buf[k]))) {
        size_t e = scanIdentEnd(buf, k);
        lastIdent = buf.substr(k, e - k);
        k = e;
        continue;
      }
      if (buf[k] == ' ' || buf[k] == '\t' || buf[k] == '\n') {
        ++k;
        continue;
      }
      updateMacroParenState(buf[k], lastIdent, parenDepth,
                            awaitingCloseForMacro);
      lastIdent.clear();
      ++k;
    }
    return awaitingCloseForMacro && parenDepth > 0;
  }

  static void appendExpandedLines(const std::string &expanded,
                                  const std::string &filename, int startPhys,
                                  PreprocessResult &out) {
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

  // Active non-directive line. If this line opens an unclosed function-like
  // macro call across lines (inside active code), join lines cleanly.
  void handleActiveCodeLine(const std::vector<LogicalLine> &lines, size_t &li,
                            BufferProcessState &state) {
    std::string chunk = lines[li].text;
    int startPhys = lines[li].physLine;
    advanceCommentStateOverCodeLine(chunk, state.inBlockComment);
    if (!state.inBlockComment && !macros_.empty()) {
      while (li + 1 < lines.size() &&
             !lineStartsWithHash(lines[li + 1].text, state.inBlockComment,
                                 opts_.edition) &&
             hasUnclosedMacroCall(chunk)) {
        ++li;
        chunk.push_back('\n');
        chunk += lines[li].text;
        advanceCommentStateOverCodeLine(lines[li].text, state.inBlockComment);
      }
    }

    std::string expanded = expandRootCode(chunk, state.filename, startPhys);
    appendExpandedLines(expanded, state.filename, startPhys, state.out);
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
    BufferProcessState state(filename, depth, out);

    for (size_t li = 0; li < lines.size(); ++li) {
      const LogicalLine &ll = lines[li];
      SourceLoc curLoc{filename, ll.physLine, 1};

      if (opts_.edition == LanguageEdition::V1_1 &&
          lineStartsWithLeadingAttrHash(ll.text, state.inBlockComment)) {
        addReq("NSX-8.1-003");
      }
      if (lineStartsWithHash(ll.text, state.inBlockComment, opts_.edition)) {
        handleDirectiveLine(ll, curLoc, state);
        continue;
      }

      if (!isCondActive(state.condStack)) {
        advanceCommentStateOverCodeLine(ll.text, state.inBlockComment);
        continue;
      }

      handleActiveCodeLine(lines, li, state);
    }

    for (auto it = state.condStack.rbegin(); it != state.condStack.rend();
         ++it) {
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

PreprocessorOptions::PreprocessorOptions() = default;
PreprocessorOptions::~PreprocessorOptions() = default;
PreprocessorOptions::PreprocessorOptions(const PreprocessorOptions &) = default;
PreprocessorOptions &
PreprocessorOptions::operator=(const PreprocessorOptions &) = default;
PreprocessorOptions::PreprocessorOptions(PreprocessorOptions &&) noexcept =
    default;
PreprocessorOptions &
PreprocessorOptions::operator=(PreprocessorOptions &&) noexcept = default;

LanguageEdition resolveFileEditionInOpts(const std::string &filename,
                                         const PreprocessorOptions &options) {
  if (options.fileEditions.empty())
    return options.edition;
  auto it = options.fileEditions.find(filename);
  if (it != options.fileEditions.end())
    return it->second;
  const std::string norm =
      std::filesystem::path(filename).lexically_normal().generic_string();
  for (const auto &kv : options.fileEditions) {
    if (std::filesystem::path(kv.first).lexically_normal().generic_string() ==
        norm) {
      return kv.second;
    }
  }
  return options.edition;
}

std::string resolveFilePackageInOpts(const std::string &filename,
                                     const PreprocessorOptions &options) {
  if (options.filePackages.empty())
    return options.defaultPackageName;
  auto it = options.filePackages.find(filename);
  if (it != options.filePackages.end())
    return it->second;
  const std::string norm =
      std::filesystem::path(filename).lexically_normal().generic_string();
  for (const auto &kv : options.filePackages) {
    if (std::filesystem::path(kv.first).lexically_normal().generic_string() ==
        norm) {
      return kv.second;
    }
  }
  return options.defaultPackageName;
}

} // namespace nsx::fe
