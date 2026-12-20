// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_DIAGNOSTIC_H
#define NSX_FRONTEND_DIAGNOSTIC_H

#include <string>
#include <utility>
#include <vector>

namespace nsx::fe {

enum class CompatMode { Strict, Nsl };

struct SourceLoc {
  std::string file;
  int line = 1;
  int column = 1;
};

// @req NSX-5.3-001
struct Diagnostic {
  std::string code;   // e.g. "E4020", "E4021", "E4030", "E4031", "E4032", "E1001", "E2001", "E3001"
  std::string stage;  // "lex", "parse", "sema", "codegen"
  std::string reason;
  SourceLoc loc;
};

struct DiagnosticEngine {
  // @req NSX-5.3-003
  std::vector<Diagnostic> diags;
  bool hasError = false;

  // @req NSX-5.3-029
  void error(std::string code, std::string stage, SourceLoc loc,
             std::string reason) {
    hasError = true;
    diags.push_back(Diagnostic{std::move(code), std::move(stage),
                               std::move(reason), std::move(loc)});
  }
};

std::string jsonEscape(const std::string &s);
std::string diagnosticsToJson(const std::vector<Diagnostic> &diags);

} // namespace nsx::fe

#endif // NSX_FRONTEND_DIAGNOSTIC_H
