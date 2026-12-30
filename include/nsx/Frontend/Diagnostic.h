// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_DIAGNOSTIC_H
#define NSX_FRONTEND_DIAGNOSTIC_H

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nsx::fe {

enum class CompatMode { Strict, Nsl };
enum class LanguageEdition { V1_0, V1_1 };

enum class DiagnosticSeverity {
  Error,
  Warning,
  Info,
  Hint,
};

const char *diagnosticSeverityToString(DiagnosticSeverity severity);

/// 1-based source location and half-open range `[line:column, endLine:endColumn)`.
/// When `endLine <= 0` or `endColumn <= 0`, `resolvedEndLine()` and
/// `resolvedEndColumn()` fall back cleanly to `line` and `column`.
struct SourceLoc {
  std::string file;
  int line = 1;
  int column = 1;
  int endLine = 0;
  int endColumn = 0;

  int resolvedEndLine() const;
  int resolvedEndColumn() const;
  SourceLoc normalized() const;

  static SourceLoc span(const SourceLoc &start, const SourceLoc &end);
};

/// 1-based half-open text replacement `[line:column, endLine:endColumn)`.
/// Pure insertions have `line == endLine && column == endColumn`.
struct FixItEdit {
  std::string file;
  int line = 1;
  int column = 1;
  int endLine = 0;
  int endColumn = 0;
  std::string replacement;
  std::string description;

  int resolvedEndLine() const;
  int resolvedEndColumn() const;
  FixItEdit normalized() const;

  static FixItEdit replace(const SourceLoc &range, std::string replacementText,
                           std::string desc = "");
  static FixItEdit insert(const SourceLoc &point, std::string insertedText,
                          std::string desc = "");
};

// @req NSX-5.3-001
struct Diagnostic {
  std::string code;   // e.g. "E4020", "E4021", "E4030", "E4031", "E4032", "E1001", "E2001", "E3001"
  std::string stage;  // "lex", "parse", "sema", "codegen"
  std::string reason;
  SourceLoc loc;
  DiagnosticSeverity severity = DiagnosticSeverity::Error;
  std::string reqId;
  std::vector<FixItEdit> fixits;

  Diagnostic &withReqId(std::string id);
  Diagnostic &addFixIt(FixItEdit edit);
};

struct DiagnosticEngine {
  static constexpr size_t kDefaultMaxErrors = 100;

  // @req NSX-5.3-003
  std::vector<Diagnostic> diags;
  size_t maxErrors = kDefaultMaxErrors;
  size_t errorCount = 0;
  bool hasError = false;
  bool errorLimitReached = false;

  void emit(Diagnostic diag);

  // @req NSX-5.3-029
  void error(std::string code, std::string stage, SourceLoc loc,
             std::string reason, std::string reqId = "",
             std::vector<FixItEdit> fixits = {});

  void warning(std::string code, std::string stage, SourceLoc loc,
               std::string reason, std::string reqId = "",
               std::vector<FixItEdit> fixits = {});

  void info(std::string code, std::string stage, SourceLoc loc,
            std::string reason, std::string reqId = "",
            std::vector<FixItEdit> fixits = {});

  void hint(std::string code, std::string stage, SourceLoc loc,
            std::string reason, std::string reqId = "",
            std::vector<FixItEdit> fixits = {});
};

std::string jsonEscape(const std::string &s);
std::string diagnosticsToJson(const std::vector<Diagnostic> &diags);
std::string formatDiagnosticRich(const Diagnostic &d,
                                 std::string_view sourceText = "");
std::string formatDiagnosticsRich(const std::vector<Diagnostic> &diags,
                                  std::string_view sourceText = "");

} // namespace nsx::fe

#endif // NSX_FRONTEND_DIAGNOSTIC_H
