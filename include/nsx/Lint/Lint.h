// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LINT_LINT_H
#define NSX_LINT_LINT_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h" // IWYU pragma: keep
#include "nsx/Frontend/SemanticIndex.h"

#include <string>
#include <unordered_map> // IWYU pragma: keep
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::lint {

struct LintOptions {
  /// Optional allow-list of source file paths. When non-empty, only warnings
  /// whose `SourceLoc::file` matches an entry in `allowedFiles` are emitted.
  std::unordered_set<std::string> allowedFiles;
};

/// Runs static quality checks (`W5001`..`W5005`) over an analyzed compilation
/// unit (`SourceUnitAST`, `SemanticIndex`, and `CoreProgram`) and emits
/// warnings (`DiagnosticSeverity::Warning`, `stage = "lint"`) into `diag`.
void runLintChecks(const nsx::fe::SourceUnitAST &ast,
                   const nsx::fe::SemanticIndex &index,
                   const nsx::fe::CoreProgram &core,
                   nsx::fe::DiagnosticEngine &diag,
                   const LintOptions &options = {});

/// Analyzes an in-memory NSX/NSL source buffer with `NSXFrontend` and runs
/// `runLintChecks` when no compile errors are present.
nsx::fe::FrontendAnalysisResult
lintSourceBuffer(const std::string &filename, const std::string &source,
                 const nsx::fe::FrontendAnalysisOptions &feOptions = {},
                 const LintOptions &lintOptions = {});

/// Analyzes multiple in-memory NSX/NSL source buffers as one compilation unit
/// with `NSXFrontend` and runs `runLintChecks` when no compile errors occur.
nsx::fe::FrontendAnalysisResult lintSourceBuffers(
    const std::vector<std::pair<std::string, std::string>> &sources,
    const nsx::fe::FrontendAnalysisOptions &feOptions = {},
    const LintOptions &lintOptions = {});

} // namespace nsx::lint

#endif // NSX_LINT_LINT_H
