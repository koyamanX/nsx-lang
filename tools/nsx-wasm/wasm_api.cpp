// SPDX-License-Identifier: Apache-2.0
#include "WasmCommon.h"

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Lint/Lint.h"
#include "nsx/Verify/SMTEncoder.h"
#include "nsx/Version.h"

#include <emscripten/bind.h>

#include <string>
#include <utility>

namespace {

using namespace nsx::driver;
using namespace nsx::fe;
using namespace nsx::format;
using namespace nsx::wasm;

std::string wasmVersion() { return nsx::getNsxVersionString(); }

std::string wasmFormatSource(const std::string &source) {
  return formatNsxSource(source);
}

WasmCompileResult runWasmSourceImpl(const std::string &filename,
                                    const std::string &source,
                                    const std::string &optionsJson,
                                    bool enableLint) {
  WasmParsedOptions opts;
  std::string optErr;
  const WasmOptionDomain domain =
      enableLint ? WasmOptionDomain::Lint : WasmOptionDomain::Compile;
  if (!parseWasmOptions(optionsJson, domain, opts, optErr))
    return makeWasmCompileError(std::move(optErr));
  if (enableLint) {
    opts.fe.checkOnly = true;
    opts.fe.buildSemanticIndex = true;
  }
  const std::string name = filename.empty() ? "input.nsx" : filename;
  FrontendCompileResult feRes = compileSourceToCoreIR(name, source, opts.fe);
  if (enableLint && !feRes.diag.hasError) {
    nsx::lint::runLintChecks(feRes.ast, feRes.index, feRes.program, feRes.diag);
    filterLintDiagnostics(opts, feRes.diag.diags);
  }
  return buildWasmCompileResult(feRes);
}

WasmCompileResult wasmCompileSource(const std::string &filename,
                                    const std::string &source,
                                    const std::string &optionsJson) {
  return runWasmSourceImpl(filename, source, optionsJson, /*enableLint=*/false);
}

WasmCompileResult wasmLintSource(const std::string &filename,
                                 const std::string &source,
                                 const std::string &optionsJson) {
  return runWasmSourceImpl(filename, source, optionsJson, /*enableLint=*/true);
}

FrontendCompileResult compileWasmForVerify(const std::string &filename,
                                           const std::string &source,
                                           unsigned bound, bool checkOnly,
                                           const std::string &optionsJson,
                                           std::string &errOut) {
  FrontendCompileResult feRes;
  if (bound > nsx::verify::kMaxSmtUnrollBound) {
    errOut = "bound " + std::to_string(bound) + " exceeds maximum " +
             std::to_string(nsx::verify::kMaxSmtUnrollBound);
    return feRes;
  }
  WasmParsedOptions opts;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Compile, opts, errOut))
    return feRes;
  opts.fe.checkOnly = checkOnly;
  const std::string name = filename.empty() ? "input.nsx" : filename;
  feRes = compileSourceToCoreIR(name, source, opts.fe);
  if (!feRes.diag.hasError && feRes.selectedModule == nullptr)
    errOut = "no top module selected";
  return feRes;
}

WasmSmtResult wasmEmitSmt2Source(const std::string &filename,
                                 const std::string &source, unsigned bound,
                                 const std::string &optionsJson) {
  WasmSmtResult out;
  FrontendCompileResult feRes =
      compileWasmForVerify(filename, source, bound, /*checkOnly=*/false,
                           optionsJson, out.errorMessage);
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  if (!out.errorMessage.empty() || feRes.diag.hasError ||
      feRes.selectedModule == nullptr) {
    return out;
  }
  out.selectedModule = feRes.selectedModule->name;
  nsx::verify::SMTUnrollOptions smtOpts;
  smtOpts.bound = bound;
  out.ok = nsx::verify::encodeModuleToSmtLib2(*feRes.selectedModule, smtOpts,
                                              out.smt2, out.errorMessage);
  return out;
}

WasmVerifyResult wasmVerifySource(const std::string &filename,
                                  const std::string &source, unsigned bound,
                                  bool prove, const std::string &optionsJson) {
  WasmVerifyResult out;
  FrontendCompileResult feRes =
      compileWasmForVerify(filename, source, bound, /*checkOnly=*/true,
                           optionsJson, out.errorMessage);
  if (!out.errorMessage.empty()) {
    out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
    return out;
  }
  return executeVerifyOnCompiled(feRes, bound, prove);
}

WasmSimResult wasmSimulateSource(const std::string &filename,
                                 const std::string &source, unsigned maxCycles,
                                 const std::string &stimulusScript,
                                 const std::string &optionsJson) {
  WasmSimResult out;
  WasmParsedOptions opts;
  if (!prepareSimCompileOptions(maxCycles, stimulusScript, optionsJson, opts,
                                out.errorMessage)) {
    return out;
  }
  const std::string name = filename.empty() ? "input.nsx" : filename;
  FrontendCompileResult feRes = compileSourceToCoreIR(name, source, opts.fe);
  return executeSimulateOnCompiled(feRes, maxCycles, stimulusScript);
}

WasmCompileResult runWasmWorkspaceImpl(const std::string &filesJson,
                                       const std::string &entryFilesJson,
                                       const std::string &optionsJson,
                                       bool enableLint) {
  WasmParsedOptions opts;
  std::string err;
  const WasmOptionDomain domain =
      enableLint ? WasmOptionDomain::Lint : WasmOptionDomain::Compile;
  if (!parseWasmOptions(optionsJson, domain, opts, err))
    return makeWasmCompileError(std::move(err));
  if (enableLint) {
    opts.fe.checkOnly = true;
    opts.fe.buildSemanticIndex = true;
  }

  FrontendCompileResult feRes;
  if (!compileVirtualWorkspace(filesJson, entryFilesJson,
                               /*allowAutoEntryInfer=*/false, opts.fe, feRes,
                               err)) {
    return makeWasmCompileError(std::move(err));
  }
  if (enableLint && !feRes.diag.hasError) {
    nsx::lint::runLintChecks(feRes.ast, feRes.index, feRes.program, feRes.diag);
    filterLintDiagnostics(opts, feRes.diag.diags);
  }
  return buildWasmCompileResult(feRes);
}

WasmCompileResult wasmCompileWorkspace(const std::string &filesJson,
                                       const std::string &entryFilesJson,
                                       const std::string &optionsJson) {
  return runWasmWorkspaceImpl(filesJson, entryFilesJson, optionsJson,
                              /*enableLint=*/false);
}

WasmCompileResult wasmLintWorkspace(const std::string &filesJson,
                                    const std::string &entryFilesJson,
                                    const std::string &optionsJson) {
  return runWasmWorkspaceImpl(filesJson, entryFilesJson, optionsJson,
                              /*enableLint=*/true);
}

} // namespace

EMSCRIPTEN_BINDINGS(nsx_frontend) {
  emscripten::value_object<nsx::wasm::WasmCompileResult>("CompileResult")
      .field("ok", &nsx::wasm::WasmCompileResult::ok)
      .field("selectedModule", &nsx::wasm::WasmCompileResult::selectedModule)
      .field("coreIrJson", &nsx::wasm::WasmCompileResult::coreIrJson)
      .field("programCoreIrJson",
             &nsx::wasm::WasmCompileResult::programCoreIrJson)
      .field("diagnosticsJson", &nsx::wasm::WasmCompileResult::diagnosticsJson)
      .field("requirementsJson",
             &nsx::wasm::WasmCompileResult::requirementsJson)
      .field("errorMessage", &nsx::wasm::WasmCompileResult::errorMessage);

  emscripten::value_object<nsx::wasm::WasmSmtResult>("SmtResult")
      .field("ok", &nsx::wasm::WasmSmtResult::ok)
      .field("selectedModule", &nsx::wasm::WasmSmtResult::selectedModule)
      .field("smt2", &nsx::wasm::WasmSmtResult::smt2)
      .field("diagnosticsJson", &nsx::wasm::WasmSmtResult::diagnosticsJson)
      .field("errorMessage", &nsx::wasm::WasmSmtResult::errorMessage);

  emscripten::value_object<nsx::wasm::WasmVerifyResult>("VerifyResult")
      .field("ok", &nsx::wasm::WasmVerifyResult::ok)
      .field("passed", &nsx::wasm::WasmVerifyResult::passed)
      .field("selectedModule", &nsx::wasm::WasmVerifyResult::selectedModule)
      .field("overallStatus", &nsx::wasm::WasmVerifyResult::overallStatus)
      .field("reportJson", &nsx::wasm::WasmVerifyResult::reportJson)
      .field("vcd", &nsx::wasm::WasmVerifyResult::vcd)
      .field("waveformJson", &nsx::wasm::WasmVerifyResult::waveformJson)
      .field("diagnosticsJson", &nsx::wasm::WasmVerifyResult::diagnosticsJson)
      .field("errorMessage", &nsx::wasm::WasmVerifyResult::errorMessage);

  emscripten::value_object<nsx::wasm::WasmSimResult>("SimResult")
      .field("ok", &nsx::wasm::WasmSimResult::ok)
      .field("passed", &nsx::wasm::WasmSimResult::passed)
      .field("selectedModule", &nsx::wasm::WasmSimResult::selectedModule)
      .field("stopReason", &nsx::wasm::WasmSimResult::stopReason)
      .field("cyclesExecuted", &nsx::wasm::WasmSimResult::cyclesExecuted)
      .field("stdoutText", &nsx::wasm::WasmSimResult::stdoutText)
      .field("reportJson", &nsx::wasm::WasmSimResult::reportJson)
      .field("vcd", &nsx::wasm::WasmSimResult::vcd)
      .field("waveformJson", &nsx::wasm::WasmSimResult::waveformJson)
      .field("diagnosticsJson", &nsx::wasm::WasmSimResult::diagnosticsJson)
      .field("errorMessage", &nsx::wasm::WasmSimResult::errorMessage);

  emscripten::function("version", &wasmVersion);
  emscripten::function("formatSource", &wasmFormatSource);
  emscripten::function("compileSource", &wasmCompileSource);
  emscripten::function("compileWorkspace", &wasmCompileWorkspace);
  emscripten::function("checkSource", &nsx::wasm::wasmCheckSource);
  emscripten::function("checkWorkspace", &nsx::wasm::wasmCheckWorkspace);
  emscripten::function("lintSource", &wasmLintSource);
  emscripten::function("lintWorkspace", &wasmLintWorkspace);
  emscripten::function("analyzeSource", &nsx::wasm::wasmAnalyzeSource);
  emscripten::function("analyzeWorkspace", &nsx::wasm::wasmAnalyzeWorkspace);
  emscripten::function("diagramSource", &nsx::wasm::wasmDiagramSource);
  emscripten::function("diagramWorkspace", &nsx::wasm::wasmDiagramWorkspace);
  emscripten::function("emitDebugSvSource", &nsx::wasm::wasmEmitDebugSvSource);
  emscripten::function("emitDebugSvWorkspace",
                       &nsx::wasm::wasmEmitDebugSvWorkspace);
  emscripten::function("emitSmt2Source", &wasmEmitSmt2Source);
  emscripten::function("verifySource", &wasmVerifySource);
  emscripten::function("verifyWorkspace", &nsx::wasm::wasmVerifyWorkspace);
  emscripten::function("simulateSource", &wasmSimulateSource);
  emscripten::function("simulateWorkspace", &nsx::wasm::wasmSimulateWorkspace);
}
