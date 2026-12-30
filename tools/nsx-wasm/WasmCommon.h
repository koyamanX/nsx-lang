// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_WASM_COMMON_H
#define NSX_WASM_COMMON_H

#include "nsx/Diagram/Diagram.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/SemanticIndex.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::wasm {

struct WasmCompileResult {
  bool ok = false;
  std::string selectedModule;
  std::string coreIrJson;
  std::string programCoreIrJson;
  std::string diagnosticsJson = "[]";
  std::string requirementsJson = "[]";
  std::string errorMessage;
};

struct WasmSmtResult {
  bool ok = false;
  std::string selectedModule;
  std::string smt2;
  std::string diagnosticsJson = "[]";
  std::string errorMessage;
};

struct WasmVerifyResult {
  bool ok = false;
  bool passed = false;
  std::string selectedModule;
  std::string overallStatus;
  std::string reportJson;
  std::string vcd;
  std::string waveformJson;
  std::string diagnosticsJson = "[]";
  std::string errorMessage;
};

struct WasmSimResult {
  bool ok = false;
  bool passed = false;
  std::string selectedModule;
  std::string stopReason;
  unsigned cyclesExecuted = 0;
  std::string stdoutText;
  std::string reportJson;
  std::string vcd;
  std::string waveformJson;
  std::string diagnosticsJson = "[]";
  std::string errorMessage;
};

constexpr unsigned kMaxWasmSimCycles = 100000U;
constexpr size_t kMaxWasmSimStimulusBytes = size_t{1024} * size_t{1024};

enum class WasmOptionDomain {
  Compile,
  Lint,
  Analyze,
  Diagram,
  DebugSv,
};

struct WasmParsedOptions {
  nsx::driver::FrontendCompileOptions fe;
  std::unordered_set<std::string> lintAllowedRules;
  std::unordered_set<std::string> lintDisabledRules;
  std::unordered_set<std::string> lintAllowedFiles;
  bool enableLintInAnalyze = false;
  bool hasSingleQuery = false;
  nsx::fe::SemanticCursorQuery singleQuery;
  std::vector<nsx::fe::SemanticCursorQuery> queries;
  nsx::diagram::DiagramKind diagramKind = nsx::diagram::DiagramKind::Block;
  nsx::diagram::DiagramFormat diagramFormat = nsx::diagram::DiagramFormat::Json;
  bool declarationsOnly = false;
  bool hasEmitHeaderComment = false;
  bool emitHeaderComment = true;
  bool hasEmitInitComments = false;
  bool emitInitComments = true;
  bool hasEmitSourceLocComments = false;
  bool emitSourceLocComments = true;
};

struct MiniJsonCursor {
  const std::string &src;
  size_t pos = 0;

  void skipWs();
  bool consumeChar(char expected);
  bool peekChar(char &out);
  bool parseHex4(uint32_t &cpOut);
  bool atDocumentEnd();
  bool parseUnicodeEscape(std::string &out);
  bool parseEscape(std::string &out);
  bool parseString(std::string &out);
  bool parseBool(bool &out);
  bool parseInt(int &out);
  static void appendUtf8(uint32_t cp, std::string &out);
};

bool parseJsonStringArray(MiniJsonCursor &cur, std::vector<std::string> &out);
bool parseJsonStringMap(MiniJsonCursor &cur,
                        std::vector<std::pair<std::string, std::string>> &out);

bool parseWasmOptions(const std::string &optionsJson, WasmOptionDomain domain,
                      WasmParsedOptions &out, std::string &errOut);

bool parseWorkspaceInputs(
    const std::string &filesJson, const std::string &entryFilesJson,
    bool allowAutoEntryInfer,
    std::vector<std::pair<std::string, std::string>> &vfilesOut,
    std::vector<std::string> &entryRelOut, std::string &errOut);

struct ScopedVirtualWorkspace {
  std::filesystem::path dir;
  std::filesystem::path prevCwd;
  bool enteredCwd = false;

  ScopedVirtualWorkspace();
  ScopedVirtualWorkspace(const ScopedVirtualWorkspace &) = delete;
  ScopedVirtualWorkspace &operator=(const ScopedVirtualWorkspace &) = delete;
  ~ScopedVirtualWorkspace();

  bool materializeAndEnter(
      const std::vector<std::pair<std::string, std::string>> &files,
      std::string &errOut);
};

std::string stripLeadingDotSlash(const std::string &path);

void applyInferredStdlibPackageSettings(
    const std::vector<std::string> &normEntries, bool usedEditionFlag,
    nsx::fe::PreprocessorOptions &ppOpts, nsx::fe::CompileConfig &cfg);

void filterLintDiagnostics(const WasmParsedOptions &opts,
                           std::vector<nsx::fe::Diagnostic> &diags);

bool compileVirtualWorkspace(const std::string &filesJson,
                             const std::string &entryFilesJson,
                             bool allowAutoEntryInfer,
                             nsx::driver::FrontendCompileOptions feOpts,
                             nsx::driver::FrontendCompileResult &feResOut,
                             std::string &errOut);

WasmCompileResult
buildWasmCompileResult(const nsx::driver::FrontendCompileResult &feRes);
WasmCompileResult makeWasmCompileError(std::string message);

WasmVerifyResult
executeVerifyOnCompiled(nsx::driver::FrontendCompileResult &feRes,
                        unsigned bound, bool prove);

bool prepareSimCompileOptions(unsigned maxCycles,
                              const std::string &stimulusScript,
                              const std::string &optionsJson,
                              WasmParsedOptions &optsOut, std::string &errOut);

WasmSimResult
executeSimulateOnCompiled(const nsx::driver::FrontendCompileResult &feRes,
                          unsigned maxCycles,
                          const std::string &stimulusScript);

// Extended Wasm features (#175)
WasmCompileResult wasmCheckSource(const std::string &filename,
                                  const std::string &source,
                                  const std::string &optionsJson);
WasmCompileResult wasmCheckWorkspace(const std::string &filesJson,
                                     const std::string &entryFilesJson,
                                     const std::string &optionsJson);

std::string wasmAnalyzeSource(const std::string &filename,
                              const std::string &source,
                              const std::string &optionsJson);
std::string wasmAnalyzeWorkspace(const std::string &filesJson,
                                 const std::string &entryFilesJson,
                                 const std::string &optionsJson);

std::string wasmDiagramSource(const std::string &filename,
                              const std::string &source,
                              const std::string &optionsJson);
std::string wasmDiagramWorkspace(const std::string &filesJson,
                                 const std::string &entryFilesJson,
                                 const std::string &optionsJson);

std::string wasmEmitDebugSvSource(const std::string &filename,
                                  const std::string &source,
                                  const std::string &optionsJson);
std::string wasmEmitDebugSvWorkspace(const std::string &filesJson,
                                     const std::string &entryFilesJson,
                                     const std::string &optionsJson);

WasmVerifyResult wasmVerifyWorkspace(const std::string &filesJson,
                                     const std::string &entryFilesJson,
                                     unsigned bound, bool prove,
                                     const std::string &optionsJson);

WasmSimResult wasmSimulateWorkspace(const std::string &filesJson,
                                    const std::string &entryFilesJson,
                                    unsigned maxCycles,
                                    const std::string &stimulusScript,
                                    const std::string &optionsJson);

} // namespace nsx::wasm

#endif // NSX_WASM_COMMON_H
