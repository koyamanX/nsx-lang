// SPDX-License-Identifier: Apache-2.0
#include "WasmCommon.h"

#include "nsx/Diagram/Diagram.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/SemanticIndex.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::wasm {

using namespace nsx::driver;
using namespace nsx::fe;

void MiniJsonCursor::skipWs() {
  while (pos < src.size() &&
         std::isspace(static_cast<unsigned char>(src[pos])) != 0) {
    ++pos;
  }
}

bool MiniJsonCursor::consumeChar(char expected) {
  skipWs();
  if (pos < src.size() && src[pos] == expected) {
    ++pos;
    return true;
  }
  return false;
}

bool MiniJsonCursor::peekChar(char &out) {
  skipWs();
  if (pos >= src.size())
    return false;
  out = src[pos];
  return true;
}

bool MiniJsonCursor::parseHex4(uint32_t &cpOut) {
  if ((pos + 4U) > src.size())
    return false;
  uint32_t v = 0;
  for (size_t i = 0; i < 4U; ++i) {
    char c = src[pos++];
    v <<= 4U;
    if (c >= '0' && c <= '9')
      v |= static_cast<uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f')
      v |= static_cast<uint32_t>(c - 'a') + 10U;
    else if (c >= 'A' && c <= 'F')
      v |= static_cast<uint32_t>(c - 'A') + 10U;
    else
      return false;
  }
  cpOut = v;
  return true;
}

bool MiniJsonCursor::atDocumentEnd() {
  skipWs();
  return pos == src.size();
}

void MiniJsonCursor::appendUtf8(uint32_t cp, std::string &out) {
  if (cp <= 0x7FU) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFU) {
    out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp <= 0xFFFFU) {
    out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  }
}

bool MiniJsonCursor::parseUnicodeEscape(std::string &out) {
  uint32_t cp = 0;
  if (!parseHex4(cp))
    return false;
  if (cp >= 0xD800U && cp <= 0xDBFFU) {
    if ((pos + 2U) > src.size() || src[pos] != '\\' || src[pos + 1U] != 'u')
      return false;
    pos += 2U;
    uint32_t lo = 0;
    if (!parseHex4(lo) || lo < 0xDC00U || lo > 0xDFFFU)
      return false;
    cp = 0x10000U + (((cp - 0xD800U) << 10U) | (lo - 0xDC00U));
  } else if (cp >= 0xDC00U && cp <= 0xDFFFU) {
    return false;
  }
  appendUtf8(cp, out);
  return true;
}

bool MiniJsonCursor::parseEscape(std::string &out) {
  if (pos >= src.size())
    return false;
  char esc = src[pos++];
  switch (esc) {
  case '"':
  case '\\':
  case '/':
    out.push_back(esc);
    return true;
  case 'b':
    out.push_back('\b');
    return true;
  case 'f':
    out.push_back('\f');
    return true;
  case 'n':
    out.push_back('\n');
    return true;
  case 'r':
    out.push_back('\r');
    return true;
  case 't':
    out.push_back('\t');
    return true;
  case 'u':
    return parseUnicodeEscape(out);
  default:
    return false;
  }
}

bool MiniJsonCursor::parseString(std::string &out) {
  skipWs();
  if (pos >= src.size() || src[pos] != '"')
    return false;
  ++pos;
  out.clear();
  while (pos < src.size()) {
    char c = src[pos++];
    if (c == '"')
      return true;
    if (c == '\\') {
      if (!parseEscape(out))
        return false;
    } else {
      out.push_back(c);
    }
  }
  return false;
}

bool MiniJsonCursor::parseBool(bool &out) {
  skipWs();
  if (src.compare(pos, 4U, "true") == 0) {
    pos += 4U;
    out = true;
    return true;
  }
  if (src.compare(pos, 5U, "false") == 0) {
    pos += 5U;
    out = false;
    return true;
  }
  return false;
}

bool MiniJsonCursor::parseInt(int &out) {
  skipWs();
  if (pos >= src.size())
    return false;
  bool neg = false;
  size_t cur = pos;
  if (src[cur] == '-') {
    neg = true;
    ++cur;
  }
  if (cur >= src.size() ||
      std::isdigit(static_cast<unsigned char>(src[cur])) == 0) {
    return false;
  }
  int64_t acc = 0;
  while (cur < src.size() &&
         std::isdigit(static_cast<unsigned char>(src[cur])) != 0) {
    acc = (acc * 10) + static_cast<int64_t>(src[cur] - '0');
    if (acc > static_cast<int64_t>(std::numeric_limits<int>::max()))
      return false;
    ++cur;
  }
  pos = cur;
  out = neg ? static_cast<int>(-acc) : static_cast<int>(acc);
  return true;
}

bool parseJsonStringArray(MiniJsonCursor &cur, std::vector<std::string> &out) {
  if (!cur.consumeChar('['))
    return false;
  out.clear();
  if (cur.consumeChar(']'))
    return true;
  while (true) {
    std::string item;
    if (!cur.parseString(item))
      return false;
    out.push_back(std::move(item));
    if (cur.consumeChar(','))
      continue;
    return cur.consumeChar(']');
  }
}

bool parseJsonStringMap(MiniJsonCursor &cur,
                        std::vector<std::pair<std::string, std::string>> &out) {
  if (!cur.consumeChar('{'))
    return false;
  out.clear();
  if (cur.consumeChar('}'))
    return true;
  while (true) {
    std::string key;
    std::string val;
    if (!cur.parseString(key) || !cur.consumeChar(':') || !cur.parseString(val))
      return false;
    out.emplace_back(std::move(key), std::move(val));
    if (cur.consumeChar(','))
      continue;
    return cur.consumeChar('}');
  }
}

namespace {

bool parseStringSetOption(MiniJsonCursor &cur, const std::string &key,
                          std::unordered_set<std::string> &dest,
                          std::string &errOut) {
  std::vector<std::string> items;
  if (!parseJsonStringArray(cur, items)) {
    errOut = "option '" + key + "' expects a JSON string array";
    return false;
  }
  for (auto &it : items)
    dest.insert(std::move(it));
  return true;
}

struct CursorQueryParseState {
  SemanticCursorQuery query;
  bool hasLine = false;
  bool hasCol = false;
};

bool applyCursorQueryField(MiniJsonCursor &cur, const std::string &key,
                           CursorQueryParseState &st, std::string &errOut) {
  if (key == "file") {
    if (!cur.parseString(st.query.file)) {
      errOut = "query.file expects a string";
      return false;
    }
    return true;
  }
  if (key == "line" || key == "column") {
    int &dest = (key == "line") ? st.query.line : st.query.column;
    if (!cur.parseInt(dest) || dest < 1) {
      errOut = "query." + key + " expects a positive integer";
      return false;
    }
    if (key == "line")
      st.hasLine = true;
    else
      st.hasCol = true;
    return true;
  }
  errOut = "unknown cursor query field '" + key + "'";
  return false;
}

bool parseCursorQueryObject(MiniJsonCursor &cur, SemanticCursorQuery &qOut,
                            std::string &errOut) {
  if (!cur.consumeChar('{')) {
    errOut = "cursor query must be a JSON object";
    return false;
  }
  CursorQueryParseState st;
  if (!cur.consumeChar('}')) {
    while (true) {
      std::string k;
      if (!cur.parseString(k) || !cur.consumeChar(':')) {
        errOut = "malformed key in cursor query";
        return false;
      }
      if (!applyCursorQueryField(cur, k, st, errOut))
        return false;
      if (cur.consumeChar(','))
        continue;
      if (cur.consumeChar('}'))
        break;
      errOut = "expected ',' or '}' in cursor query";
      return false;
    }
  }
  if (!st.hasLine || !st.hasCol) {
    errOut = "cursor query requires 'line' and 'column'";
    return false;
  }
  qOut = std::move(st.query);
  return true;
}

bool parseCursorQueryArray(MiniJsonCursor &cur,
                           std::vector<SemanticCursorQuery> &out,
                           std::string &errOut) {
  if (!cur.consumeChar('[')) {
    errOut = "option 'queries' expects a JSON array";
    return false;
  }
  out.clear();
  if (cur.consumeChar(']'))
    return true;
  while (true) {
    SemanticCursorQuery q;
    if (!parseCursorQueryObject(cur, q, errOut))
      return false;
    out.push_back(std::move(q));
    if (cur.consumeChar(','))
      continue;
    if (cur.consumeChar(']'))
      return true;
    errOut = "expected ',' or ']' in queries array";
    return false;
  }
}

bool parseLintDomainOption(MiniJsonCursor &cur, const std::string &key,
                           WasmParsedOptions &out, bool &handled,
                           std::string &errOut) {
  handled = true;
  if (key == "rules")
    return parseStringSetOption(cur, key, out.lintAllowedRules, errOut);
  if (key == "disabledRules" || key == "disabled_rules")
    return parseStringSetOption(cur, key, out.lintDisabledRules, errOut);
  if (key == "allowedFiles" || key == "allowed_files")
    return parseStringSetOption(cur, key, out.lintAllowedFiles, errOut);
  handled = false;
  return true;
}

bool parseAnalyzeDomainOption(MiniJsonCursor &cur, const std::string &key,
                              WasmParsedOptions &out, bool &handled,
                              std::string &errOut) {
  if (!parseLintDomainOption(cur, key, out, handled, errOut))
    return false;
  if (handled)
    return true;
  handled = true;
  if (key == "lint") {
    if (!cur.parseBool(out.enableLintInAnalyze)) {
      errOut = "option 'lint' expects a boolean";
      return false;
    }
    return true;
  }
  if (key == "query") {
    if (!parseCursorQueryObject(cur, out.singleQuery, errOut))
      return false;
    out.hasSingleQuery = true;
    return true;
  }
  if (key == "queries")
    return parseCursorQueryArray(cur, out.queries, errOut);
  handled = false;
  return true;
}

bool parseDiagramDomainOption(MiniJsonCursor &cur, const std::string &key,
                              WasmParsedOptions &out, bool &handled,
                              std::string &errOut) {
  handled = true;
  if (key == "kind") {
    std::string val;
    if (!cur.parseString(val) ||
        !nsx::diagram::parseDiagramKind(val, out.diagramKind)) {
      errOut = "invalid diagram kind (expected 'block', 'fsm', or 'flow')";
      return false;
    }
    return true;
  }
  if (key == "format") {
    std::string val;
    if (!cur.parseString(val) ||
        !nsx::diagram::parseDiagramFormat(val, out.diagramFormat)) {
      errOut = "invalid diagram format (expected 'json', 'svg', or 'mermaid')";
      return false;
    }
    return true;
  }
  handled = false;
  return true;
}

bool parseDebugSvBoolField(MiniJsonCursor &cur, const std::string &key,
                           bool &hasFlag, bool &flagOut, std::string &errOut) {
  if (!cur.parseBool(flagOut)) {
    errOut = "option '" + key + "' expects a boolean";
    return false;
  }
  hasFlag = true;
  return true;
}

bool parseDebugSvDomainOption(MiniJsonCursor &cur, const std::string &key,
                              WasmParsedOptions &out, bool &handled,
                              std::string &errOut) {
  handled = true;
  if (key == "declarationsOnly" || key == "declarations_only") {
    if (!cur.parseBool(out.declarationsOnly)) {
      errOut = "option '" + key + "' expects a boolean";
      return false;
    }
    return true;
  }
  if (key == "emitHeaderComment" || key == "emit_header_comment") {
    return parseDebugSvBoolField(cur, key, out.hasEmitHeaderComment,
                                 out.emitHeaderComment, errOut);
  }
  if (key == "emitInitComments" || key == "emit_init_comments") {
    return parseDebugSvBoolField(cur, key, out.hasEmitInitComments,
                                 out.emitInitComments, errOut);
  }
  if (key == "emitSourceLocComments" || key == "emit_source_loc_comments") {
    return parseDebugSvBoolField(cur, key, out.hasEmitSourceLocComments,
                                 out.emitSourceLocComments, errOut);
  }
  handled = false;
  return true;
}

bool parseDomainSpecificOption(MiniJsonCursor &cur, const std::string &key,
                               WasmOptionDomain domain, WasmParsedOptions &out,
                               bool &handled, std::string &errOut) {
  handled = false;
  switch (domain) {
  case WasmOptionDomain::Compile:
    return true;
  case WasmOptionDomain::Lint:
    return parseLintDomainOption(cur, key, out, handled, errOut);
  case WasmOptionDomain::Analyze:
    return parseAnalyzeDomainOption(cur, key, out, handled, errOut);
  case WasmOptionDomain::Diagram:
    return parseDiagramDomainOption(cur, key, out, handled, errOut);
  case WasmOptionDomain::DebugSv:
    return parseDebugSvDomainOption(cur, key, out, handled, errOut);
  }
  return true;
}

bool tryParseCommonMapOrArrayOption(MiniJsonCursor &cur, const std::string &key,
                                    FrontendCompileOptions &opts, bool &handled,
                                    std::string &errOut) {
  handled = true;
  if (key == "defines") {
    std::vector<std::pair<std::string, std::string>> defs;
    if (!parseJsonStringMap(cur, defs)) {
      errOut = "option 'defines' expects a JSON string object";
      return false;
    }
    for (auto &kv : defs)
      opts.ppOpts.defines.push_back(std::move(kv));
    return true;
  }
  if (key == "undefs" || key == "includeDirs") {
    std::vector<std::string> items;
    if (!parseJsonStringArray(cur, items)) {
      errOut = "option '" + key + "' expects a JSON string array";
      return false;
    }
    auto &dest =
        (key == "undefs") ? opts.ppOpts.undefs : opts.ppOpts.includeDirs;
    for (auto &it : items)
      dest.push_back(std::move(it));
    return true;
  }
  handled = false;
  return true;
}

bool isCheckOnlyOptionKey(const std::string &key) {
  return key == "checkOnly" || key == "check_only" || key == "check";
}

bool tryParseBooleanFrontendOption(MiniJsonCursor &cur, const std::string &key,
                                   FrontendCompileOptions &opts, bool &handled,
                                   std::string &errOut) {
  handled = false;
  if (isCheckOnlyOptionKey(key)) {
    handled = true;
    if (!cur.parseBool(opts.checkOnly)) {
      errOut = "option '" + key + "' expects a boolean";
      return false;
    }
    return true;
  }
  if (key == "debug") {
    char nextCh = '\0';
    if (cur.peekChar(nextCh) && (nextCh == 't' || nextCh == 'f')) {
      handled = true;
      bool dbg = false;
      if (!cur.parseBool(dbg)) {
        errOut = "option 'debug' expects a boolean or string";
        return false;
      }
      return applyFrontendSetting("debug", dbg ? "true" : "false", opts,
                                  errOut);
    }
  }
  return true;
}

bool parseCommonFrontendOption(MiniJsonCursor &cur, const std::string &key,
                               FrontendCompileOptions &opts,
                               std::string &errOut) {
  bool handled = false;
  if (!tryParseBooleanFrontendOption(cur, key, opts, handled, errOut))
    return false;
  if (handled)
    return true;
  if (!tryParseCommonMapOrArrayOption(cur, key, opts, handled, errOut))
    return false;
  if (handled)
    return true;
  std::string val;
  if (!cur.parseString(val)) {
    errOut = "option '" + key + "' expects a string value";
    return false;
  }
  if (key == "compat" && val == "nsx")
    val = "strict";
  return applyFrontendSetting(key, val, opts, errOut);
}

bool parseVirtualFileObject(MiniJsonCursor &cur,
                            std::pair<std::string, std::string> &out,
                            std::string &errOut) {
  if (!cur.consumeChar('{')) {
    errOut = "virtual file entry must be a JSON object";
    return false;
  }
  bool hasPath = false;
  bool hasContent = false;
  if (!cur.consumeChar('}')) {
    while (true) {
      std::string k;
      std::string v;
      if (!cur.parseString(k) || !cur.consumeChar(':') || !cur.parseString(v)) {
        errOut = "virtual file entry expects string 'path' and 'content'";
        return false;
      }
      if (k == "path") {
        out.first = std::move(v);
        hasPath = true;
      } else if (k == "content") {
        out.second = std::move(v);
        hasContent = true;
      } else {
        errOut = "unknown virtual file key '" + k + "'";
        return false;
      }
      if (cur.consumeChar(','))
        continue;
      if (cur.consumeChar('}'))
        break;
      errOut = "expected ',' or '}' in virtual file object";
      return false;
    }
  }
  if (!hasPath || !hasContent) {
    errOut = "virtual file object requires 'path' and 'content'";
    return false;
  }
  return true;
}

bool parseVirtualFilesArray(
    MiniJsonCursor &cur, std::vector<std::pair<std::string, std::string>> &out,
    std::string &errOut) {
  if (!cur.consumeChar('['))
    return false;
  out.clear();
  if (cur.consumeChar(']'))
    return true;
  while (true) {
    std::pair<std::string, std::string> item;
    if (!parseVirtualFileObject(cur, item, errOut))
      return false;
    out.push_back(std::move(item));
    if (cur.consumeChar(','))
      continue;
    if (cur.consumeChar(']'))
      return true;
    errOut = "expected ',' or ']' in virtual files array";
    return false;
  }
}

bool hasNsxSourceSuffix(std::string_view p) {
  return (p.size() >= 4U && p.substr(p.size() - 4U) == ".nsx") ||
         (p.size() >= 4U && p.substr(p.size() - 4U) == ".nsl");
}

bool parseWorkspaceFilesDoc(
    const std::string &filesJson,
    std::vector<std::pair<std::string, std::string>> &vfilesOut,
    std::string &errOut) {
  MiniJsonCursor filesCur{filesJson, 0};
  char first = '\0';
  if (!filesCur.peekChar(first)) {
    errOut = "filesJson must not be empty";
    return false;
  }
  if (first == '[') {
    if (!parseVirtualFilesArray(filesCur, vfilesOut, errOut) ||
        !filesCur.atDocumentEnd()) {
      if (errOut.empty())
        errOut = "filesJson array has trailing characters";
      return false;
    }
    return true;
  }
  if (!parseJsonStringMap(filesCur, vfilesOut) || !filesCur.atDocumentEnd()) {
    errOut = "filesJson must be a JSON string map or [{path, content}] array";
    return false;
  }
  return true;
}

bool parseWorkspaceEntriesDoc(
    const std::string &entryFilesJson,
    const std::vector<std::pair<std::string, std::string>> &vfiles,
    bool allowAutoEntryInfer, std::vector<std::string> &entryRelOut,
    std::string &errOut) {
  entryRelOut.clear();
  MiniJsonCursor entryCur{entryFilesJson, 0};
  entryCur.skipWs();
  if (entryCur.pos < entryFilesJson.size()) {
    if (!parseJsonStringArray(entryCur, entryRelOut) ||
        !entryCur.atDocumentEnd()) {
      errOut = "entryFilesJson must be a non-empty JSON string array";
      return false;
    }
  }
  if (entryRelOut.empty() && allowAutoEntryInfer) {
    for (const auto &kv : vfiles) {
      if (hasNsxSourceSuffix(kv.first))
        entryRelOut.push_back(kv.first);
    }
  }
  if (entryRelOut.empty()) {
    errOut = "entryFilesJson must be a non-empty JSON string array";
    return false;
  }
  return true;
}

} // namespace

bool parseWasmOptions(const std::string &optionsJson, WasmOptionDomain domain,
                      WasmParsedOptions &out, std::string &errOut) {
  MiniJsonCursor cur{optionsJson, 0};
  cur.skipWs();
  if (cur.pos >= optionsJson.size())
    return true;
  if (!cur.consumeChar('{')) {
    errOut = "optionsJson must be a JSON object";
    return false;
  }
  if (!cur.consumeChar('}')) {
    while (true) {
      std::string key;
      if (!cur.parseString(key) || !cur.consumeChar(':')) {
        errOut = "malformed key in optionsJson";
        return false;
      }
      bool handled = false;
      if (!parseDomainSpecificOption(cur, key, domain, out, handled, errOut))
        return false;
      if (!handled && !parseCommonFrontendOption(cur, key, out.fe, errOut))
        return false;
      if (cur.consumeChar(','))
        continue;
      if (cur.consumeChar('}'))
        break;
      errOut = "expected ',' or '}' in optionsJson";
      return false;
    }
  }
  if (!cur.atDocumentEnd()) {
    errOut = "unexpected trailing characters after optionsJson";
    return false;
  }
  return true;
}

bool parseWorkspaceInputs(
    const std::string &filesJson, const std::string &entryFilesJson,
    bool allowAutoEntryInfer,
    std::vector<std::pair<std::string, std::string>> &vfilesOut,
    std::vector<std::string> &entryRelOut, std::string &errOut) {
  return parseWorkspaceFilesDoc(filesJson, vfilesOut, errOut) &&
         parseWorkspaceEntriesDoc(entryFilesJson, vfilesOut,
                                  allowAutoEntryInfer, entryRelOut, errOut);
}

ScopedVirtualWorkspace::ScopedVirtualWorkspace() {
  static uint64_t nextSeq = 1;
  dir = fs::path("/tmp") / ("nsx_wasm_ws_" + std::to_string(nextSeq++));
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
}

ScopedVirtualWorkspace::~ScopedVirtualWorkspace() {
  std::error_code ec;
  if (enteredCwd && !prevCwd.empty())
    fs::current_path(prevCwd, ec);
  fs::remove_all(dir, ec);
}

bool ScopedVirtualWorkspace::materializeAndEnter(
    const std::vector<std::pair<std::string, std::string>> &files,
    std::string &errOut) {
  std::error_code ec;
  for (const auto &kv : files) {
    fs::path rel = fs::path(kv.first).lexically_normal();
    if (rel.empty() || rel == "." || rel.is_absolute() ||
        rel.string().rfind("..", 0) == 0) {
      errOut = "invalid virtual file path '" + kv.first + "'";
      return false;
    }
    fs::path dst = dir / rel;
    if (dst.has_parent_path())
      fs::create_directories(dst.parent_path(), ec);
    if (!writeTextFile(dst, kv.second, errOut))
      return false;
  }
  prevCwd = fs::current_path(ec);
  fs::current_path(dir, ec);
  if (ec) {
    errOut = "failed entering virtual workspace directory";
    return false;
  }
  enteredCwd = true;
  return true;
}

std::string stripLeadingDotSlash(const std::string &path) {
  if (path.size() >= 2U && path[0] == '.' && path[1] == '/')
    return path.substr(2U);
  return path;
}

namespace {

bool isValidStdlibPkgIdent(const std::string &pkg) {
  if (pkg.empty() || pkg[0] < 'a' || pkg[0] > 'z')
    return false;
  return std::all_of(pkg.begin() + 1, pkg.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

} // namespace

void applyInferredStdlibPackageSettings(
    const std::vector<std::string> &normEntries, bool usedEditionFlag,
    PreprocessorOptions &ppOpts, CompileConfig &cfg) {
  bool hasStdlib = false;
  for (const auto &rel : normEntries) {
    if (rel.rfind("stdlib/", 0) != 0)
      continue;
    const size_t slash = rel.find('/', 7U);
    if (slash == std::string::npos || slash == 7U)
      continue;
    const std::string pkg = rel.substr(7U, slash - 7U);
    if (isValidStdlibPkgIdent(pkg)) {
      ppOpts.filePackages[rel] = "nsx_std_" + pkg;
      ppOpts.fileEditions[rel] = LanguageEdition::V1_1;
      hasStdlib = true;
    }
  }
  if (hasStdlib && !usedEditionFlag) {
    cfg.edition = LanguageEdition::V1_1;
    ppOpts.edition = LanguageEdition::V1_1;
    if (ppOpts.defaultPackageName.empty())
      ppOpts.defaultPackageName = "studio_project";
  }
}

void filterLintDiagnostics(const WasmParsedOptions &opts,
                           std::vector<Diagnostic> &diags) {
  if (opts.lintAllowedRules.empty() && opts.lintDisabledRules.empty() &&
      opts.lintAllowedFiles.empty()) {
    return;
  }
  diags.erase(
      std::remove_if(diags.begin(), diags.end(),
                     [&](const Diagnostic &d) {
                       if (d.stage != "lint")
                         return false;
                       if (!opts.lintAllowedRules.empty() &&
                           opts.lintAllowedRules.count(d.code) == 0U) {
                         return true;
                       }
                       if (opts.lintDisabledRules.count(d.code) > 0U)
                         return true;
                       const std::string cleanFile =
                           stripLeadingDotSlash(d.loc.file);
                       return !opts.lintAllowedFiles.empty() &&
                              opts.lintAllowedFiles.count(cleanFile) == 0U &&
                              opts.lintAllowedFiles.count(d.loc.file) == 0U;
                     }),
      diags.end());
}

bool compileVirtualWorkspace(const std::string &filesJson,
                             const std::string &entryFilesJson,
                             bool allowAutoEntryInfer,
                             FrontendCompileOptions feOpts,
                             FrontendCompileResult &feResOut,
                             std::string &errOut) {
  std::vector<std::pair<std::string, std::string>> vfiles;
  std::vector<std::string> entryRel;
  if (!parseWorkspaceInputs(filesJson, entryFilesJson, allowAutoEntryInfer,
                            vfiles, entryRel, errOut)) {
    return false;
  }
  ScopedVirtualWorkspace ws;
  if (!ws.materializeAndEnter(vfiles, errOut))
    return false;

  feOpts.ppOpts.includeDirs.insert(feOpts.ppOpts.includeDirs.begin(), ".");
  std::vector<std::string> normEntries;
  normEntries.reserve(entryRel.size());
  for (const auto &rel : entryRel) {
    fs::path p = fs::path(rel).lexically_normal();
    if (p.empty() || p == "." || p.is_absolute() ||
        p.string().rfind("..", 0) == 0) {
      errOut = "invalid entry file path '" + rel + "'";
      return false;
    }
    normEntries.push_back(stripLeadingDotSlash(p.string()));
  }
  applyInferredStdlibPackageSettings(normEntries, feOpts.usedEditionFlag,
                                     feOpts.ppOpts, feOpts.config);
  if (!compileFilesToCoreIR(normEntries, feOpts, feResOut, errOut))
    return false;
  for (auto &d : feResOut.diag.diags) {
    d.loc.file = stripLeadingDotSlash(d.loc.file);
    for (auto &fx : d.fixits)
      fx.file = stripLeadingDotSlash(fx.file);
  }
  return true;
}

WasmCompileResult buildWasmCompileResult(const FrontendCompileResult &feRes) {
  WasmCompileResult out;
  out.ok = !feRes.diag.hasError;
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  std::ostringstream reqOs;
  writeJsonStrList(reqOs, feRes.reqIds);
  out.requirementsJson = reqOs.str();
  if (out.ok) {
    out.programCoreIrJson = coreProgramToJson(feRes.program);
    if (feRes.selectedModule != nullptr) {
      out.selectedModule = feRes.selectedModule->name;
      out.coreIrJson = coreModuleToJson(*feRes.selectedModule);
    }
  }
  return out;
}

WasmCompileResult makeWasmCompileError(std::string message) {
  WasmCompileResult out;
  out.ok = false;
  out.errorMessage = std::move(message);
  return out;
}

WasmVerifyResult executeVerifyOnCompiled(FrontendCompileResult &feRes,
                                         unsigned bound, bool prove) {
  WasmVerifyResult out;
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    if (!feRes.diag.hasError)
      out.errorMessage = "no top module selected";
    out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
    return out;
  }
  out.ok = true;
  out.selectedModule = feRes.selectedModule->name;
  nsx::verify::VerifyOptions vOpts;
  vOpts.bound = bound;
  vOpts.prove = prove;
  auto vRes = nsx::verify::verifyCoreModule(*feRes.selectedModule, vOpts);
  for (const auto &vd : vRes.diagnostics)
    feRes.diag.diags.push_back(vd);
  out.passed = vRes.passed();
  out.overallStatus =
      nsx::verify::overallVerifyStatusToString(vRes.overallStatus);
  out.reportJson = nsx::verify::verificationResultToJson(vRes);
  if (vRes.overallStatus == nsx::verify::OverallVerifyStatus::Violated) {
    out.vcd = nsx::verify::renderCounterexampleVcd(vRes);
    out.waveformJson = nsx::verify::renderCounterexampleJson(vRes);
  }
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  return out;
}

bool prepareSimCompileOptions(unsigned maxCycles,
                              const std::string &stimulusScript,
                              const std::string &optionsJson,
                              WasmParsedOptions &optsOut, std::string &errOut) {
  if (maxCycles > kMaxWasmSimCycles) {
    errOut = "maxCycles " + std::to_string(maxCycles) + " exceeds maximum " +
             std::to_string(kMaxWasmSimCycles);
    return false;
  }
  if (stimulusScript.size() > kMaxWasmSimStimulusBytes) {
    errOut = "stimulusScript size exceeds maximum " +
             std::to_string(kMaxWasmSimStimulusBytes) + " bytes";
    return false;
  }
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Compile, optsOut,
                        errOut)) {
    return false;
  }
  if (!optsOut.fe.usedTargetFlag)
    optsOut.fe.config.target = CompileTarget::Sim;
  optsOut.fe.checkOnly = true;
  return true;
}

WasmSimResult executeSimulateOnCompiled(const FrontendCompileResult &feRes,
                                        unsigned maxCycles,
                                        const std::string &stimulusScript) {
  WasmSimResult out;
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    if (!feRes.diag.hasError)
      out.errorMessage = "no top module selected";
    return out;
  }
  nsx::sim::SimCliInvocation inv;
  inv.maxCycles = maxCycles;
  inv.hasStimulus = !stimulusScript.empty();
  inv.stimulusText = stimulusScript;
  inv.wavePath = "trace.vcd";
  inv.waveFmt = nsx::sim::SimWaveFormat::Vcd;
  inv.reportJsonPath = "report.json";
  nsx::sim::SimCliOutputs simOut;
  if (!nsx::sim::executeSimSession(*feRes.selectedModule, inv, simOut,
                                   out.errorMessage)) {
    return out;
  }
  out.ok = true;
  out.passed = simOut.result.passed();
  out.selectedModule = feRes.selectedModule->name;
  out.stopReason = nsx::sim::simStopReasonToString(simOut.result.stopReason);
  out.cyclesExecuted = static_cast<unsigned>(simOut.result.cyclesExecuted);
  out.stdoutText = simOut.result.stdoutText;
  out.reportJson = simOut.reportJsonPayload;
  out.vcd = simOut.wavePayload;
  out.waveformJson =
      nsx::sim::renderSimWaveformJson(*feRes.selectedModule, simOut.result);
  return out;
}

} // namespace nsx::wasm
