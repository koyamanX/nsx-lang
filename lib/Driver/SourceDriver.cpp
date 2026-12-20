// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/SourceDriver.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/Parser.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Token.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios> // IWYU pragma: keep
#include <sstream>
#include <string>
#include <utility>
#include <vector>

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

bool writeTextFile(const std::filesystem::path &path, const std::string &content,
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

void remapPreprocessedLoc(const PreprocessResult &pp, SourceLoc &loc) {
  if (!pp.used || pp.lineOrigins.empty())
    return;
  if (loc.line >= 1 && static_cast<size_t>(loc.line) <= pp.lineOrigins.size()) {
    const auto &orig = pp.lineOrigins[static_cast<size_t>(loc.line) - 1];
    loc.file = orig.file;
    loc.line = orig.line;
  }
}

std::vector<Token>
preprocessAndTokenizeSource(const std::string &filename,
                            const std::string &source,
                            const PreprocessorOptions &options,
                            DiagnosticEngine &diag,
                            std::vector<std::string> &reqIds) {
  auto pp = preprocessSource(filename, source, options, diag, reqIds);
  size_t prevDiags = diag.diags.size();
  auto toks = tokenize(filename, pp.used ? pp.text : source, diag, reqIds);
  for (size_t di = prevDiags; di < diag.diags.size(); ++di)
    remapPreprocessedLoc(pp, diag.diags[di].loc);
  for (auto &tok : toks)
    remapPreprocessedLoc(pp, tok.loc);
  return toks;
}

SourceUnitAST
parseSingleSourceSyntax(const std::string &filename, const std::string &source,
                        const PreprocessorOptions &options,
                        DiagnosticEngine &diag,
                        std::vector<std::string> &reqIds) {
  auto toks =
      preprocessAndTokenizeSource(filename, source, options, diag, reqIds);
  if (diag.hasError)
    return {};
  return parseSourceUnit(toks, diag, reqIds);
}

bool parseSourceFiles(const std::vector<std::string> &inputFiles,
                      const PreprocessorOptions &options,
                      DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds,
                      SourceUnitAST &astOut,
                      std::string &ioErrOut) {
  if (inputFiles.empty()) {
    ioErrOut = "no input files";
    return false;
  }
  std::vector<Token> combinedTokens;
  for (const auto &inFile : inputFiles) {
    std::string text;
    if (!readTextFile(inFile, text, ioErrOut))
      return false;
    auto fileToks =
        preprocessAndTokenizeSource(inFile, text, options, diag, reqIds);
    if (!fileToks.empty() && fileToks.back().kind == TokKind::Eof)
      fileToks.pop_back();
    for (auto &tok : fileToks)
      combinedTokens.push_back(std::move(tok));
  }
  combinedTokens.push_back(Token{TokKind::Eof, "", {inputFiles.back(), 1, 1}});
  astOut = parseSourceUnit(combinedTokens, diag, reqIds);
  return true;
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

} // namespace nsx::driver
