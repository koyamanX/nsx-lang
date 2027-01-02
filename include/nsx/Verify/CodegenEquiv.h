// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_VERIFY_CODEGENEQUIV_H
#define NSX_VERIFY_CODEGENEQUIV_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nsx::verify {

enum class CodegenEquivStatus {
  Proved,
  NotEquivalent,
  Inconclusive,
  ParseError,
};

struct CodegenMismatchEntry {
  std::string kind;
  std::string name;
  unsigned width = 1;
  std::string coreBin;
  std::string coreHex;
  std::string svBin;
  std::string svHex;
  std::vector<std::pair<std::string, std::string>> witnessHex;
};

struct CodegenEquivResult {
  std::string moduleName;
  std::string backend = "smt";
  CodegenEquivStatus status = CodegenEquivStatus::Proved;
  unsigned checkedOutputs = 0;
  unsigned checkedRegisters = 0;
  unsigned checkedMemories = 0;
  std::string errorMessage;
  std::vector<CodegenMismatchEntry> mismatches;
  std::vector<nsx::fe::Diagnostic> diagnostics;

  bool passed() const { return status == CodegenEquivStatus::Proved; }
};

const char *codegenEquivStatusToString(CodegenEquivStatus status);

CodegenEquivResult checkCodegenEquivalence(const nsx::fe::CoreModule &coreMod,
                                           std::string_view svText);

std::string renderCodegenEquivResultJson(const CodegenEquivResult &res);
std::string formatCodegenEquivSummaryLine(const char *toolPrefix,
                                          const CodegenEquivResult &res);

} // namespace nsx::verify

#endif // NSX_VERIFY_CODEGENEQUIV_H
