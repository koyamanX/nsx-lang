// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nsx::fe {

namespace {

int resolveRangeEndLine(int startLine, int rawEndLine) {
  return (rawEndLine >= startLine && rawEndLine > 0) ? rawEndLine : startLine;
}

int resolveRangeEndColumn(int startLine, int startCol, int resolvedEndLine,
                          int rawEndCol) {
  if (rawEndCol > 0 && (resolvedEndLine > startLine || rawEndCol >= startCol))
    return rawEndCol;
  return startCol;
}

void writeFixItJson(std::ostringstream &os, const FixItEdit &f) {
  os << "{"
     << "\"file\":\"" << jsonEscape(f.file) << "\","
     << "\"line\":" << f.line << ","
     << "\"column\":" << f.column << ","
     << "\"end_line\":" << f.resolvedEndLine() << ","
     << "\"end_column\":" << f.resolvedEndColumn() << ","
     << "\"replacement\":\"" << jsonEscape(f.replacement) << "\","
     << "\"description\":\"" << jsonEscape(f.description) << "\""
     << "}";
}

void writeDiagnosticJson(std::ostringstream &os, const Diagnostic &d) {
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"severity\":\"" << diagnosticSeverityToString(d.severity) << "\","
     << "\"code\":\"" << jsonEscape(d.code) << "\","
     << "\"stage\":\"" << jsonEscape(d.stage) << "\","
     << "\"req_id\":\"" << jsonEscape(d.reqId) << "\","
     << "\"file\":\"" << jsonEscape(d.loc.file) << "\","
     << "\"line\":" << d.loc.line << ","
     << "\"column\":" << d.loc.column << ","
     << "\"end_line\":" << d.loc.resolvedEndLine() << ","
     << "\"end_column\":" << d.loc.resolvedEndColumn() << ","
     << "\"reason\":\"" << jsonEscape(d.reason) << "\","
     << "\"fixits\":[";
  for (size_t j = 0; j < d.fixits.size(); ++j) {
    if (j > 0)
      os << ",";
    writeFixItJson(os, d.fixits[j]);
  }
  os << "]}";
}

bool extractSourceLine(std::string_view sourceText, int targetLine,
                       std::string &lineOut) {
  if (sourceText.empty() || targetLine < 1)
    return false;
  size_t pos = 0;
  int curLine = 1;
  while (pos < sourceText.size() && curLine < targetLine) {
    char c = sourceText[pos++];
    if (c == '\r') {
      if (pos < sourceText.size() && sourceText[pos] == '\n')
        ++pos;
      ++curLine;
    } else if (c == '\n') {
      ++curLine;
    }
  }
  if (curLine != targetLine || pos >= sourceText.size())
    return false;
  size_t end = pos;
  while (end < sourceText.size() && sourceText[end] != '\n' &&
         sourceText[end] != '\r') {
    ++end;
  }
  lineOut.clear();
  lineOut.reserve(end - pos);
  for (size_t i = pos; i < end; ++i)
    lineOut.push_back(sourceText[i] == '\t' ? ' ' : sourceText[i]);
  return true;
}

int countUtf8Codepoints(std::string_view line) {
  int count = 0;
  for (char ch : line) {
    if ((static_cast<unsigned char>(ch) & 0xC0U) != 0x80U)
      ++count;
  }
  return count;
}

int computeUnderlineSpan(const SourceLoc &loc, int lineCols) {
  int startCol = std::max(1, loc.column);
  int endLine = loc.resolvedEndLine();
  int endCol = loc.resolvedEndColumn();
  if (endLine > loc.line)
    return (lineCols >= startCol) ? ((lineCols - startCol) + 1) : 1;
  return (endCol > startCol) ? (endCol - startCol) : 1;
}

void writeRichHeader(std::ostringstream &os, const Diagnostic &d) {
  os << d.loc.file << ":" << d.loc.line << ":" << d.loc.column << ": "
     << diagnosticSeverityToString(d.severity);
  if (!d.code.empty())
    os << " [" << d.code << "]";
  if (!d.reqId.empty())
    os << " (" << d.reqId << ")";
  os << ": " << d.reason << "\n";
}

void writeRichExcerpt(std::ostringstream &os, const SourceLoc &loc,
                      const std::string &lineNumStr, const std::string &pad,
                      const std::string &displayLine) {
  int startCol = std::max(1, loc.column);
  int spanLen = computeUnderlineSpan(loc, countUtf8Codepoints(displayLine));
  std::string underline(1, '^');
  if (spanLen > 1)
    underline.append(static_cast<size_t>(spanLen - 1), '~');

  os << " " << pad << " |\n"
     << " " << lineNumStr << " | " << displayLine << "\n"
     << " " << pad << " | " << std::string(static_cast<size_t>(startCol - 1), ' ')
     << underline << "\n";
}

void writeRichFixIts(std::ostringstream &os, const Diagnostic &d,
                     const std::string &pad) {
  for (const auto &f : d.fixits) {
    os << " " << pad << " = fix-it: ";
    if (!f.description.empty())
      os << f.description << " ";
    os << "(";
    if (!f.file.empty() && f.file != d.loc.file)
      os << f.file << ":";
    os << f.line << ":" << f.column << "-" << f.resolvedEndLine() << ":"
       << f.resolvedEndColumn() << "): \"" << jsonEscape(f.replacement)
       << "\"\n";
  }
}

Diagnostic buildDiagnostic(DiagnosticSeverity severity, std::string code,
                           std::string stage, SourceLoc loc,
                           std::string reason) {
  Diagnostic d;
  d.code = std::move(code);
  d.stage = std::move(stage);
  d.reason = std::move(reason);
  d.loc = std::move(loc);
  d.severity = severity;
  return d;
}

void attachMetadataAndEmit(DiagnosticEngine &engine, Diagnostic base,
                           std::string reqId, std::vector<FixItEdit> fixits) {
  if (!reqId.empty())
    base.withReqId(std::move(reqId));
  for (auto &f : fixits)
    base.addFixIt(std::move(f));
  engine.emit(std::move(base));
}

} // namespace

const char *diagnosticSeverityToString(DiagnosticSeverity severity) {
  switch (severity) {
  case DiagnosticSeverity::Error:
    return "error";
  case DiagnosticSeverity::Warning:
    return "warning";
  case DiagnosticSeverity::Info:
    return "info";
  case DiagnosticSeverity::Hint:
    return "hint";
  }
  return "error";
}

int SourceLoc::resolvedEndLine() const {
  return resolveRangeEndLine(line, endLine);
}

int SourceLoc::resolvedEndColumn() const {
  return resolveRangeEndColumn(line, column, resolvedEndLine(), endColumn);
}

SourceLoc SourceLoc::normalized() const {
  return SourceLoc{file, line, column, resolvedEndLine(), resolvedEndColumn()};
}

SourceLoc SourceLoc::span(const SourceLoc &start, const SourceLoc &end) {
  if (!start.file.empty() && !end.file.empty() && start.file != end.file)
    return start.normalized();
  int eLine = end.resolvedEndLine();
  int eCol = end.resolvedEndColumn();
  if (eLine < start.line || (eLine == start.line && eCol < start.column))
    return start.normalized();
  return SourceLoc{start.file, start.line, start.column, eLine, eCol};
}

int FixItEdit::resolvedEndLine() const {
  return resolveRangeEndLine(line, endLine);
}

int FixItEdit::resolvedEndColumn() const {
  return resolveRangeEndColumn(line, column, resolvedEndLine(), endColumn);
}

FixItEdit FixItEdit::normalized() const {
  return FixItEdit{file,                line,
                   column,              resolvedEndLine(),
                   resolvedEndColumn(), replacement,
                   description};
}

FixItEdit FixItEdit::replace(const SourceLoc &range,
                             std::string replacementText, std::string desc) {
  SourceLoc norm = range.normalized();
  return FixItEdit{norm.file,       norm.line,
                   norm.column,     norm.endLine,
                   norm.endColumn,  std::move(replacementText),
                   std::move(desc)};
}

FixItEdit FixItEdit::insert(const SourceLoc &point, std::string insertedText,
                            std::string desc) {
  return FixItEdit{point.file,   point.line,
                   point.column, point.line,
                   point.column, std::move(insertedText),
                   std::move(desc)};
}

Diagnostic &Diagnostic::withReqId(std::string id) {
  reqId = std::move(id);
  return *this;
}

Diagnostic &Diagnostic::addFixIt(FixItEdit edit) {
  fixits.push_back(std::move(edit));
  return *this;
}

void DiagnosticEngine::emit(Diagnostic diag) {
  if (diag.severity == DiagnosticSeverity::Error) {
    hasError = true;
    if (errorCount >= maxErrors) {
      errorLimitReached = true;
      return;
    }
    ++errorCount;
  }
  diag.loc = diag.loc.normalized();
  for (auto &edit : diag.fixits)
    edit = edit.normalized();
  diags.push_back(std::move(diag));
}

void DiagnosticEngine::error(std::string code, std::string stage, SourceLoc loc,
                             std::string reason, std::string reqId,
                             std::vector<FixItEdit> fixits) {
  attachMetadataAndEmit(
      *this,
      buildDiagnostic(DiagnosticSeverity::Error, std::move(code),
                      std::move(stage), std::move(loc), std::move(reason)),
      std::move(reqId), std::move(fixits));
}

void DiagnosticEngine::warning(std::string code, std::string stage,
                               SourceLoc loc, std::string reason,
                               std::string reqId,
                               std::vector<FixItEdit> fixits) {
  attachMetadataAndEmit(
      *this,
      buildDiagnostic(DiagnosticSeverity::Warning, std::move(code),
                      std::move(stage), std::move(loc), std::move(reason)),
      std::move(reqId), std::move(fixits));
}

void DiagnosticEngine::info(std::string code, std::string stage, SourceLoc loc,
                            std::string reason, std::string reqId,
                            std::vector<FixItEdit> fixits) {
  attachMetadataAndEmit(
      *this,
      buildDiagnostic(DiagnosticSeverity::Info, std::move(code),
                      std::move(stage), std::move(loc), std::move(reason)),
      std::move(reqId), std::move(fixits));
}

void DiagnosticEngine::hint(std::string code, std::string stage, SourceLoc loc,
                            std::string reason, std::string reqId,
                            std::vector<FixItEdit> fixits) {
  attachMetadataAndEmit(
      *this,
      buildDiagnostic(DiagnosticSeverity::Hint, std::move(code),
                      std::move(stage), std::move(loc), std::move(reason)),
      std::move(reqId), std::move(fixits));
}

std::string jsonEscape(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        std::array<char, 8> buf{};
        std::snprintf(buf.data(), buf.size(), "\\u%04x", c);
        out += buf.data();
      } else {
        out.push_back(static_cast<char>(c));
      }
      break;
    }
  }
  return out;
}

std::string diagnosticsToJson(const std::vector<Diagnostic> &diags) {
  std::ostringstream os;
  os << "[";
  for (size_t i = 0; i < diags.size(); ++i) {
    if (i > 0)
      os << ",";
    writeDiagnosticJson(os, diags[i]);
  }
  os << "]";
  return os.str();
}

std::string formatDiagnosticRich(const Diagnostic &d,
                                 std::string_view sourceText) {
  std::ostringstream os;
  writeRichHeader(os, d);

  std::string lineNumStr = std::to_string(std::max(1, d.loc.line));
  std::string pad(lineNumStr.size(), ' ');
  std::string displayLine;
  if (extractSourceLine(sourceText, d.loc.line, displayLine))
    writeRichExcerpt(os, d.loc, lineNumStr, pad, displayLine);
  if (!d.fixits.empty())
    writeRichFixIts(os, d, pad);
  return os.str();
}

std::string formatDiagnosticsRich(const std::vector<Diagnostic> &diags,
                                  std::string_view sourceText) {
  std::ostringstream os;
  for (const auto &d : diags)
    os << formatDiagnosticRich(d, sourceText);
  return os.str();
}

} // namespace nsx::fe
