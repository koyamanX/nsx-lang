// SPDX-License-Identifier: Apache-2.0
#include "McpTools.h"

#include "LecCmd.h"
#include "McpSpecLookup.h"
#include "McpWorkspace.h"
#include "PpaCmd.h"
#include "SimTestCmd.h"
#include "nsx/Diagram/Diagram.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Lint/Lint.h"
#include "nsx/Sim/SimCoverage.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"

#include "llvm/ADT/DenseMap.h" // IWYU pragma: keep
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map> // IWYU pragma: keep
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::cli {

using namespace nsx::driver;
using namespace nsx::fe;

namespace {

struct ScopedStdioCapture {
  std::ostringstream outStream;
  std::ostringstream errStream;
  std::streambuf *savedCout = nullptr;
  std::streambuf *savedCerr = nullptr;

  ScopedStdioCapture()
      : savedCout(std::cout.rdbuf(outStream.rdbuf())),
        savedCerr(std::cerr.rdbuf(errStream.rdbuf())) {}

  ScopedStdioCapture(const ScopedStdioCapture &) = delete;
  ScopedStdioCapture &operator=(const ScopedStdioCapture &) = delete;

  ~ScopedStdioCapture() {
    std::cout.rdbuf(savedCout);
    std::cerr.rdbuf(savedCerr);
  }
};

McpToolOutcome makeInvalidParams(std::string msg) {
  McpToolOutcome out;
  out.invalidParams = true;
  out.rpcErrorMessage = std::move(msg);
  return out;
}

McpToolOutcome makeToolRuntimeError(std::string msg,
                                    llvm::json::Array diags = {}) {
  McpToolOutcome out;
  out.isToolError = true;
  out.structuredContent = llvm::json::Object{
      {"schema_version", "1.0"},
      {"passed", false},
      {"error", std::move(msg)},
      {"diagnostics", std::move(diags)},
  };
  return out;
}

llvm::json::Object parseJsonObjectOrEmpty(std::string_view rawJson) {
  auto parsed = llvm::json::parse(rawJson);
  if (!parsed) {
    llvm::consumeError(parsed.takeError());
    return llvm::json::Object{};
  }
  if (llvm::json::Object *obj = parsed->getAsObject())
    return std::move(*obj);
  return llvm::json::Object{};
}

bool readOptionalBoolArg(const llvm::json::Object &args, std::string_view key,
                         bool &out, std::string &errOut) {
  const llvm::json::Value *v = args.get(key);
  if (v == nullptr || v->kind() == llvm::json::Value::Null)
    return true;
  if (auto b = v->getAsBoolean()) {
    out = *b;
    return true;
  }
  errOut = "parameter '" + std::string(key) + "' must be a boolean";
  return false;
}

bool readOptionalBoundedInt(const llvm::json::Object &args,
                            std::string_view key, int64_t minV, int64_t maxV,
                            int64_t &out, std::string &errOut) {
  const llvm::json::Value *v = args.get(key);
  if (v == nullptr || v->kind() == llvm::json::Value::Null)
    return true;
  auto iv = v->getAsInteger();
  if (!iv || *iv < minV || *iv > maxV) {
    errOut = "parameter '" + std::string(key) + "' must be an integer in [" +
             std::to_string(minV) + ", " + std::to_string(maxV) + "]";
    return false;
  }
  out = *iv;
  return true;
}

void countDiagSeverities(const std::vector<Diagnostic> &diags, int64_t &errsOut,
                         int64_t &warnsOut) {
  errsOut = 0;
  warnsOut = 0;
  for (const auto &d : diags) {
    if (d.severity == DiagnosticSeverity::Error)
      ++errsOut;
    else if (d.severity == DiagnosticSeverity::Warning)
      ++warnsOut;
  }
}

McpToolOutcome runCheckTool(const llvm::json::Object &args) {
  static const std::unordered_set<std::string_view> kKeys = {
      "source", "filename", "files", "path", "manifest_dir", "top", "compat"};
  std::string err;
  McpCommonInputs inputs;
  if (!checkAllowedArgKeys(args, kKeys, "nsx_check", err) ||
      !parseCommonMcpInputs(args, inputs, err)) {
    return makeInvalidParams(std::move(err));
  }

  McpTempDir tempDir;
  PreparedMcpUnit prep;
  prep.feOpts.checkOnly = true;
  prep.feOpts.buildSemanticIndex = true;
  FrontendCompileResult feRes;
  if (!prepareAndCompileMcpUnit(inputs, {false, false}, tempDir, prep, feRes,
                                err)) {
    return makeToolRuntimeError(std::move(err));
  }

  int64_t errCount = 0;
  int64_t warnCount = 0;
  countDiagSeverities(feRes.diag.diags, errCount, warnCount);
  llvm::json::Array modNames;
  for (const auto &m : feRes.program.modules)
    modNames.push_back(m.name);

  McpToolOutcome out;
  out.structuredContent = llvm::json::Object{
      {"schema_version", "1.0"},
      {"passed", !feRes.diag.hasError},
      {"error_count", errCount},
      {"warning_count", warnCount},
      {"top_module",
       feRes.selectedModule != nullptr ? feRes.selectedModule->name : ""},
      {"modules", std::move(modNames)},
      {"diagnostics", diagnosticsToMcpJsonArray(feRes.diag.diags, &inputs)},
  };
  return out;
}

bool parseLintRuleFilter(const llvm::json::Object &args,
                         std::unordered_set<std::string> &rulesOut,
                         std::string &errOut) {
  const llvm::json::Value *rVal = args.get("rules");
  if (rVal == nullptr || rVal->kind() == llvm::json::Value::Null)
    return true;
  const llvm::json::Array *arr = rVal->getAsArray();
  if (arr == nullptr) {
    errOut = "parameter 'rules' must be an array of rule codes (W5001..W5005)";
    return false;
  }
  static const std::unordered_set<std::string_view> kValid = {
      "W5001", "W5002", "W5003", "W5004", "W5005"};
  for (const auto &item : *arr) {
    auto sOpt = item.getAsString();
    if (!sOpt || kValid.count(*sOpt) == 0U) {
      errOut = "invalid lint rule in 'rules' (expected W5001..W5005)";
      return false;
    }
    rulesOut.emplace(*sOpt);
  }
  return true;
}

std::vector<Diagnostic>
filterLintDiagnostics(const PreparedMcpUnit &prep,
                      const FrontendCompileResult &feRes,
                      const std::unordered_set<std::string> &ruleFilter) {
  std::vector<bool> ownFlags(feRes.diag.diags.size(), true);
  if (prep.usedManifest) {
    std::vector<std::string> files;
    files.reserve(feRes.diag.diags.size());
    for (const auto &d : feRes.diag.diags)
      files.push_back(d.loc.file);
    ownFlags = classifyOwnPackageFiles(prep.manifest, prep.plan, files, false);
  }
  std::vector<Diagnostic> kept;
  for (size_t i = 0; i < feRes.diag.diags.size(); ++i) {
    const Diagnostic &d = feRes.diag.diags[i];
    if (d.severity != DiagnosticSeverity::Error && !ownFlags[i])
      continue;
    if (d.stage == "lint" && !ruleFilter.empty() &&
        ruleFilter.count(d.code) == 0U) {
      continue;
    }
    kept.push_back(d);
  }
  return kept;
}

McpToolOutcome runLintTool(const llvm::json::Object &args) {
  static const std::unordered_set<std::string_view> kKeys = {
      "source",        "filename", "files", "path",  "manifest_dir",
      "top",           "compat",   "rules", "deny_warnings"};
  std::string err;
  McpCommonInputs inputs;
  bool denyWarnings = false;
  std::unordered_set<std::string> ruleFilter;
  if (!checkAllowedArgKeys(args, kKeys, "nsx_lint", err) ||
      !parseCommonMcpInputs(args, inputs, err) ||
      !readOptionalBoolArg(args, "deny_warnings", denyWarnings, err) ||
      !parseLintRuleFilter(args, ruleFilter, err)) {
    return makeInvalidParams(std::move(err));
  }

  McpTempDir tempDir;
  PreparedMcpUnit prep;
  prep.feOpts.checkOnly = true;
  prep.feOpts.buildSemanticIndex = true;
  FrontendCompileResult feRes;
  if (!prepareAndCompileMcpUnit(inputs, {false, false}, tempDir, prep, feRes,
                                err)) {
    return makeToolRuntimeError(std::move(err));
  }

  if (!feRes.diag.hasError)
    nsx::lint::runLintChecks(feRes.ast, feRes.index, feRes.program, feRes.diag);

  std::vector<Diagnostic> filtered =
      filterLintDiagnostics(prep, feRes, ruleFilter);
  int64_t errCount = 0;
  int64_t warnCount = 0;
  countDiagSeverities(filtered, errCount, warnCount);
  bool passed = !feRes.diag.hasError && (!denyWarnings || warnCount == 0);

  McpToolOutcome out;
  out.structuredContent = llvm::json::Object{
      {"schema_version", "1.0"},
      {"passed", passed},
      {"error_count", errCount},
      {"warning_count", warnCount},
      {"diagnostics", diagnosticsToMcpJsonArray(filtered, &inputs)},
  };
  return out;
}

bool normalizeVerifyCheckCode(std::string_view raw, std::string &codeOut) {
  std::string low(raw);
  for (char &c : low)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  static constexpr std::array<std::pair<std::string_view, const char *>, 15>
      kAliases = {{
          {"v6001", "V6001"},
          {"nsx-3.2-018", "V6001"},
          {"reg_write_conflict", "V6001"},
          {"v6002", "V6002"},
          {"nsx-4.3-015", "V6002"},
          {"fsm_transition_conflict", "V6002"},
          {"v6003", "V6003"},
          {"nsx-5.3-031", "V6003"},
          {"mem_write_hazard", "V6003"},
          {"v6004", "V6004"},
          {"nsx-1.4-021", "V6004"},
          {"mem_out_of_bounds", "V6004"},
          {"v6005", "V6005"},
          {"nsx-5.3-017", "V6005"},
          {"multi_driver_conflict", "V6005"},
      }};
  for (const auto &[alias, canonical] : kAliases) {
    if (low == alias) {
      codeOut = canonical;
      return true;
    }
  }
  return false;
}

bool parseVerifyChecksArg(const llvm::json::Object &args,
                          std::unordered_set<std::string> &codesOut,
                          std::string &errOut) {
  const llvm::json::Value *cVal = args.get("checks");
  if (cVal == nullptr || cVal->kind() == llvm::json::Value::Null)
    return true;
  const llvm::json::Array *arr = cVal->getAsArray();
  if (arr == nullptr) {
    errOut = "parameter 'checks' must be an array of safety check names/codes";
    return false;
  }
  for (const auto &item : *arr) {
    auto sOpt = item.getAsString();
    std::string code;
    if (!sOpt || !normalizeVerifyCheckCode(*sOpt, code)) {
      errOut = "unknown safety check in 'checks' (expected V6001..V6005 or "
               "property kind)";
      return false;
    }
    codesOut.insert(std::move(code));
  }
  return true;
}

void applyVerifyCheckFilter(nsx::verify::ModuleVerificationResult &vRes,
                            const std::unordered_set<std::string> &codes) {
  if (codes.empty())
    return;
  std::vector<nsx::verify::PropertyVerificationResult> keptProps;
  bool anyViolated = false;
  bool anyInconclusive = false;
  for (auto &p : vRes.properties) {
    if (codes.count(p.diagCode) == 0U)
      continue;
    if (p.status == nsx::verify::PropertyStatus::Violated)
      anyViolated = true;
    else if (p.status == nsx::verify::PropertyStatus::Inconclusive)
      anyInconclusive = true;
    keptProps.push_back(std::move(p));
  }
  vRes.properties = std::move(keptProps);
  std::vector<Diagnostic> keptDiags;
  for (auto &d : vRes.diagnostics) {
    if (codes.count(d.code) > 0U)
      keptDiags.push_back(std::move(d));
  }
  vRes.diagnostics = std::move(keptDiags);
  if (anyViolated) {
    vRes.overallStatus = nsx::verify::OverallVerifyStatus::Violated;
  } else if (anyInconclusive) {
    vRes.overallStatus = nsx::verify::OverallVerifyStatus::Inconclusive;
  } else {
    vRes.overallStatus = vRes.proveMode
                             ? nsx::verify::OverallVerifyStatus::Proved
                             : nsx::verify::OverallVerifyStatus::SafeBounded;
  }
}

llvm::json::Object
buildShortestCexSummary(const nsx::verify::ModuleVerificationResult &vRes) {
  const auto *viol = nsx::verify::selectShortestViolatedProperty(vRes);
  if (viol == nullptr)
    return llvm::json::Object{};
  llvm::json::Object signalsObj;
  for (const auto &sig : viol->cex.signals) {
    llvm::json::Array vals;
    const auto &srcVals =
        !sig.fsmStateNames.empty() ? sig.fsmStateNames : sig.cycleHexValues;
    for (const auto &v : srcVals)
      vals.push_back(v);
    signalsObj[sig.displayName.empty() ? sig.name : sig.displayName] =
        std::move(vals);
  }
  return llvm::json::Object{
      {"code", viol->diagCode},
      {"spec_id", viol->reqId},
      {"kind", nsx::verify::safetyPropertyKindToString(viol->kind)},
      {"target", viol->targetName},
      {"violation_cycle", static_cast<int64_t>(viol->violationCycle)},
      {"num_cycles", static_cast<int64_t>(viol->cex.numCycles)},
      {"signals", std::move(signalsObj)},
  };
}

McpToolOutcome runVerifyTool(const llvm::json::Object &args) {
  static const std::unordered_set<std::string_view> kKeys = {
      "source", "filename", "files", "path",   "manifest_dir",
      "top",    "compat",   "bound", "prove",  "checks",
      "include_wave"};
  std::string err;
  McpCommonInputs inputs;
  int64_t bound = 20;
  bool prove = false;
  bool includeWave = false;
  std::unordered_set<std::string> checkCodes;
  if (!checkAllowedArgKeys(args, kKeys, "nsx_verify", err) ||
      !parseCommonMcpInputs(args, inputs, err) ||
      !readOptionalBoundedInt(args, "bound", 0, 10000, bound, err) ||
      !readOptionalBoolArg(args, "prove", prove, err) ||
      !readOptionalBoolArg(args, "include_wave", includeWave, err) ||
      !parseVerifyChecksArg(args, checkCodes, err)) {
    return makeInvalidParams(std::move(err));
  }

  McpTempDir tempDir;
  PreparedMcpUnit prep;
  prep.feOpts.checkOnly = true;
  FrontendCompileResult feRes;
  if (!prepareAndCompileMcpUnit(inputs, {false, false}, tempDir, prep, feRes,
                                err)) {
    return makeToolRuntimeError(std::move(err));
  }
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    McpToolOutcome out;
    out.structuredContent = llvm::json::Object{
        {"schema_version", "1.0"},
        {"passed", false},
        {"overall_status", "COMPILE_ERROR"},
        {"properties", llvm::json::Array{}},
        {"diagnostics", diagnosticsToMcpJsonArray(feRes.diag.diags, &inputs)},
    };
    return out;
  }

  nsx::verify::VerifyOptions vOpts;
  vOpts.bound = static_cast<unsigned>(bound);
  vOpts.prove = prove;
  auto vRes = nsx::verify::verifyCoreModule(*feRes.selectedModule, vOpts);
  applyVerifyCheckFilter(vRes, checkCodes);
  for (const auto &vd : vRes.diagnostics)
    feRes.diag.diags.push_back(vd);

  McpToolOutcome out;
  out.structuredContent =
      parseJsonObjectOrEmpty(nsx::verify::verificationResultToJson(vRes));
  out.structuredContent["diagnostics"] =
      diagnosticsToMcpJsonArray(feRes.diag.diags, &inputs);
  if (vRes.overallStatus == nsx::verify::OverallVerifyStatus::Violated) {
    out.structuredContent["counterexample"] = buildShortestCexSummary(vRes);
    if (includeWave) {
      out.structuredContent["wave"] =
          parseJsonObjectOrEmpty(nsx::verify::renderCounterexampleJson(vRes));
    }
  }
  return out;
}

nsx::sim::SimResolvedSourceLoc
resolveAllSimLocsThunk(const void * /*ctx*/, const SourceLoc &loc) {
  std::string f = loc.file.empty() ? "inline.nsx" : loc.file;
  return {true, f, f, ""};
}

struct McpTestToolOptions {
  McpCommonInputs inputs;
  int64_t maxCycles = 100000;
  int64_t resetCycles = 1;
  bool includeWave = false;
  bool includeCoverage = true;
  std::string filterStr;
};

llvm::json::Object
executeSingleSimModule(const CoreModule &mod, const McpTestToolOptions &opts,
                       nsx::sim::SimCoverageAggregator &agg, bool &passedOut) {
  if (!mod.externalInstances.empty()) {
    passedOut = false;
    std::string extErr = "cannot simulate module '" + mod.name +
                         "' containing external interface instance '" +
                         mod.externalInstances.front().instName +
                         "' without simulation model";
    return llvm::json::Object{
        {"module", mod.name},
        {"is_simulation", mod.isSimulation},
        {"passed", false},
        {"stop_reason", "runtime_error"},
        {"cycles_executed", int64_t{0}},
        {"stdout", ""},
        {"assertion_failure_count", int64_t{1}},
        {"assertion_failures", llvm::json::Array{std::move(extErr)}},
    };
  }

  nsx::sim::SimConfig simCfg;
  simCfg.maxCycles = static_cast<uint64_t>(opts.maxCycles);
  simCfg.resetCycles = static_cast<uint64_t>(opts.resetCycles);
  simCfg.recordWaveform = opts.includeWave;
  simCfg.collectCoverage = opts.includeCoverage;
  nsx::sim::SimEngine engine(mod, simCfg);
  nsx::sim::SimRunResult simRes = engine.runAuto();

  if (opts.includeCoverage) {
    nsx::sim::SimLocResolver resolver{nullptr, &resolveAllSimLocsThunk};
    agg.addModuleCoverage(simRes.coverage, resolver);
  }

  passedOut = mod.isSimulation
                  ? (simRes.errors.empty() &&
                     simRes.stopReason == nsx::sim::SimStopReason::Finish)
                  : simRes.passed();

  llvm::json::Array failures;
  for (const auto &e : simRes.errors)
    failures.push_back(e);
  for (const auto &ev : simRes.events) {
    if (ev.kind == "stop" || ev.kind == "error")
      failures.push_back(ev.text.empty() ? ev.kind : ev.text);
  }
  if (mod.isSimulation &&
      simRes.stopReason == nsx::sim::SimStopReason::MaxCycles) {
    failures.push_back("simulation timed out at max_cycles without _finish");
  }

  llvm::json::Object item{
      {"module", mod.name},
      {"is_simulation", mod.isSimulation},
      {"passed", passedOut},
      {"stop_reason", nsx::sim::simStopReasonToString(simRes.stopReason)},
      {"cycles_executed", static_cast<int64_t>(simRes.cyclesExecuted)},
      {"stdout", simRes.stdoutText},
      {"assertion_failure_count", static_cast<int64_t>(failures.size())},
      {"assertion_failures", std::move(failures)},
  };
  if (opts.includeWave) {
    item["wave"] =
        parseJsonObjectOrEmpty(nsx::sim::renderSimWaveformJson(mod, simRes));
  }
  return item;
}

std::vector<const CoreModule *>
selectModulesForTest(const PreparedMcpUnit &prep,
                     const FrontendCompileResult &feRes,
                     const std::string &topOverride,
                     const std::string &filterSubstr) {
  const CoreProgram &prog = feRes.program;
  std::vector<const CoreModule *> targets;
  if (!topOverride.empty()) {
    if (const CoreModule *m = selectTargetCoreModule(prog, topOverride))
      targets.push_back(m);
    return targets;
  }

  std::unordered_map<std::string, bool> isOwnModule;
  if (prep.usedManifest) {
    std::vector<std::string> candidateFiles;
    candidateFiles.reserve(feRes.ast.modules.size());
    for (const auto &astMod : feRes.ast.modules)
      candidateFiles.push_back(astMod.loc.file);
    std::vector<bool> ownFlags = classifyOwnPackageFiles(
        prep.manifest, prep.plan, candidateFiles, /*includeTestSources=*/true);
    for (size_t i = 0; i < feRes.ast.modules.size(); ++i)
      isOwnModule[feRes.ast.modules[i].name] = ownFlags[i];
  }

  for (const auto &m : prog.modules) {
    if (!m.isSimulation)
      continue;
    if (prep.usedManifest) {
      auto it = isOwnModule.find(m.name);
      if (it != isOwnModule.end() && !it->second)
        continue;
    }
    if (!filterSubstr.empty() &&
        m.name.find(filterSubstr) == std::string::npos) {
      continue;
    }
    targets.push_back(&m);
  }
  return targets;
}

bool parseTestToolOptions(const llvm::json::Object &args,
                          McpTestToolOptions &opts, std::string &errOut) {
  static const std::unordered_set<std::string_view> kKeys = {
      "source",         "filename",     "files",        "path",
      "manifest_dir",   "top",          "compat",       "filter",
      "max_cycles",     "reset_cycles", "include_wave", "include_coverage"};
  if (!checkAllowedArgKeys(args, kKeys, "nsx_test", errOut) ||
      !parseCommonMcpInputs(args, opts.inputs, errOut) ||
      !readOptionalBoundedInt(args, "max_cycles", 0, 10000000, opts.maxCycles,
                              errOut) ||
      !readOptionalBoundedInt(args, "reset_cycles", 0, 10000, opts.resetCycles,
                              errOut) ||
      !readOptionalBoolArg(args, "include_wave", opts.includeWave, errOut) ||
      !readOptionalBoolArg(args, "include_coverage", opts.includeCoverage,
                           errOut)) {
    return false;
  }
  const llvm::json::Value *fv = args.get("filter");
  if (fv == nullptr || fv->kind() == llvm::json::Value::Null)
    return true;
  auto fsOpt = fv->getAsString();
  if (!fsOpt) {
    errOut = "parameter 'filter' must be a string";
    return false;
  }
  opts.filterStr = std::string(*fsOpt);
  return true;
}

llvm::json::Object
runSelectedSimModules(const CoreProgram &prog,
                      const std::vector<const CoreModule *> &targets,
                      const McpTestToolOptions &opts,
                      llvm::json::Array diagArr) {
  nsx::sim::SimCoverageAggregator covAgg;
  if (opts.includeCoverage) {
    nsx::sim::SimLocResolver resolver{nullptr, &resolveAllSimLocsThunk};
    for (const auto &m : prog.modules) {
      if (!m.isSimulation)
        covAgg.seedBaselineModule(m, resolver);
    }
  }

  llvm::json::Array testResults;
  std::string combinedStdout;
  int64_t passedCount = 0;
  int64_t failedCount = 0;
  for (const CoreModule *mod : targets) {
    bool ok = false;
    llvm::json::Object item = executeSingleSimModule(*mod, opts, covAgg, ok);
    if (auto s = item.getString("stdout"))
      combinedStdout.append(s->data(), s->size());
    if (ok)
      ++passedCount;
    else
      ++failedCount;
    testResults.push_back(std::move(item));
  }

  llvm::json::Object res{
      {"schema_version", "1.0"},
      {"passed", failedCount == 0},
      {"total_tests", static_cast<int64_t>(targets.size())},
      {"passed_tests", passedCount},
      {"failed_tests", failedCount},
      {"stdout", std::move(combinedStdout)},
      {"tests", std::move(testResults)},
      {"diagnostics", std::move(diagArr)},
  };
  if (opts.includeCoverage) {
    res["coverage"] = parseJsonObjectOrEmpty(
        nsx::sim::renderSimCoverageJson(covAgg.finalize()));
  }
  return res;
}

McpToolOutcome runTestTool(const llvm::json::Object &args) {
  McpTestToolOptions opts;
  std::string err;
  if (!parseTestToolOptions(args, opts, err))
    return makeInvalidParams(std::move(err));

  McpTempDir tempDir;
  PreparedMcpUnit prep;
  prep.feOpts.checkOnly = true;
  prep.feOpts.buildSemanticIndex = true;
  prep.feOpts.config.target = CompileTarget::Sim;
  FrontendCompileResult feRes;
  if (!prepareAndCompileMcpUnit(opts.inputs, {true, false, true}, tempDir, prep,
                                feRes, err)) {
    return makeToolRuntimeError(std::move(err));
  }
  llvm::json::Array diagArr =
      diagnosticsToMcpJsonArray(feRes.diag.diags, &opts.inputs);
  if (feRes.diag.hasError) {
    McpToolOutcome out;
    out.structuredContent = llvm::json::Object{
        {"schema_version", "1.0"},
        {"passed", false},
        {"status", "COMPILE_ERROR"},
        {"tests", llvm::json::Array{}},
        {"diagnostics", std::move(diagArr)},
    };
    return out;
  }

  if (!opts.inputs.topOverride.empty() &&
      selectTargetCoreModule(feRes.program, opts.inputs.topOverride) ==
          nullptr) {
    return makeToolRuntimeError("top module '" + opts.inputs.topOverride +
                                "' not found");
  }

  std::vector<const CoreModule *> targets = selectModulesForTest(
      prep, feRes, opts.inputs.topOverride, opts.filterStr);
  McpToolOutcome out;
  out.structuredContent =
      runSelectedSimModules(feRes.program, targets, opts, std::move(diagArr));
  return out;
}

McpToolOutcome runDiagramTool(const llvm::json::Object &args) {
  static const std::unordered_set<std::string_view> kKeys = {
      "source",       "filename", "files", "path",
      "manifest_dir", "top",      "compat", "kind",
      "format"};
  std::string err;
  McpCommonInputs inputs;
  if (!checkAllowedArgKeys(args, kKeys, "nsx_diagram", err) ||
      !parseCommonMcpInputs(args, inputs, err)) {
    return makeInvalidParams(std::move(err));
  }

  nsx::diagram::DiagramKind kind = nsx::diagram::DiagramKind::Block;
  if (const llvm::json::Value *kv = args.get("kind")) {
    if (kv->kind() != llvm::json::Value::Null) {
      auto ks = kv->getAsString();
      if (!ks || !nsx::diagram::parseDiagramKind(*ks, kind)) {
        return makeInvalidParams(
            "parameter 'kind' must be 'block', 'fsm', or 'flow'");
      }
    }
  }
  nsx::diagram::DiagramFormat fmt = nsx::diagram::DiagramFormat::Json;
  if (const llvm::json::Value *fv = args.get("format")) {
    if (fv->kind() != llvm::json::Value::Null) {
      auto fsOpt = fv->getAsString();
      if (!fsOpt || !nsx::diagram::parseDiagramFormat(*fsOpt, fmt)) {
        return makeInvalidParams(
            "parameter 'format' must be 'json', 'mermaid', or 'svg'");
      }
    }
  }

  McpTempDir tempDir;
  PreparedMcpUnit prep;
  prep.feOpts.checkOnly = true;
  prep.feOpts.buildStructuredIR = true;
  FrontendCompileResult feRes;
  if (!prepareAndCompileMcpUnit(inputs, {false, false}, tempDir, prep, feRes,
                                err)) {
    return makeToolRuntimeError(std::move(err));
  }
  if (feRes.diag.hasError) {
    return makeToolRuntimeError(
        "cannot build diagram due to NSX compilation errors",
        diagnosticsToMcpJsonArray(feRes.diag.diags, &inputs));
  }

  nsx::diagram::DiagramGraph graph;
  std::string buildErr;
  if (!nsx::diagram::buildProgramDiagram(feRes.structuredProgram,
                                         prep.feOpts.topName, kind, graph,
                                         buildErr)) {
    return makeToolRuntimeError(
        std::move(buildErr),
        diagnosticsToMcpJsonArray(feRes.diag.diags, &inputs));
  }

  McpToolOutcome out;
  out.structuredContent = llvm::json::Object{
      {"schema_version", "1.0"},
      {"passed", true},
      {"module", graph.moduleName},
      {"kind", nsx::diagram::diagramKindToString(kind)},
      {"format", nsx::diagram::diagramFormatToString(fmt)},
      {"node_count", static_cast<int64_t>(graph.nodes.size())},
      {"edge_count", static_cast<int64_t>(graph.edges.size())},
      {"graph", parseJsonObjectOrEmpty(nsx::diagram::renderDiagramJson(graph))},
      {"diagram", nsx::diagram::renderDiagram(graph, fmt)},
      {"diagnostics", diagnosticsToMcpJsonArray(feRes.diag.diags, &inputs)},
  };
  return out;
}

bool parsePpaOptLevelArg(const llvm::json::Object &args, std::string &flagOut,
                         std::string &errOut) {
  flagOut = "-O2";
  const llvm::json::Value *ov = args.get("opt_level");
  if (ov == nullptr || ov->kind() == llvm::json::Value::Null)
    return true;
  auto osOpt = ov->getAsString();
  if (!osOpt) {
    errOut = "parameter 'opt_level' must be a string";
    return false;
  }
  std::string_view v = *osOpt;
  if (v == "O0" || v == "-O0")
    flagOut = "-O0";
  else if (v == "O1" || v == "-O1")
    flagOut = "-O1";
  else if (v == "O2" || v == "-O2")
    flagOut = "-O2";
  else if (v == "debug" || v == "--debug")
    flagOut = "--debug";
  else {
    errOut = "invalid 'opt_level' '" + std::string(v) +
             "' (expected 'O0', 'O1', 'O2', or 'debug')";
    return false;
  }
  return true;
}

std::vector<std::string>
buildPpaSubcommandArgs(const McpCommonInputs &inputs,
                       const PreparedMcpUnit &prep, const std::string &optFlag,
                       const std::string &yosysOverride, bool keepDsp) {
  std::vector<std::string> ppaArgv = {"--json", optFlag};
  if (keepDsp)
    ppaArgv.emplace_back("--keep-dsp");
  if (!prep.feOpts.topName.empty()) {
    ppaArgv.emplace_back("--top");
    ppaArgv.push_back(prep.feOpts.topName);
  }
  if (inputs.hasCompat) {
    ppaArgv.emplace_back("--compat");
    ppaArgv.emplace_back(inputs.compatMode == CompatMode::Nsl ? "nsl"
                                                              : "strict");
  }
  if (!yosysOverride.empty()) {
    ppaArgv.emplace_back("--yosys");
    ppaArgv.push_back(yosysOverride);
  }
  if (!prep.usedManifest) {
    for (const auto &src : prep.compileSources)
      ppaArgv.push_back(src);
  }
  return ppaArgv;
}

int invokeCapturedPpa(const char *argv0, const fs::path &baseDir,
                      const std::vector<std::string> &ppaArgv,
                      std::string &outJson, std::string &errText) {
  ScopedWorkDir wdGuard;
  if (!wdGuard.enter(baseDir, errText))
    return 2;
  ScopedStdioCapture cap;
  int rc = cmdPpa(argv0, ppaArgv);
  outJson = cap.outStream.str();
  errText = cap.errStream.str();
  return rc;
}

McpToolOutcome runPpaTool(const char *argv0, const llvm::json::Object &args) {
  static const std::unordered_set<std::string_view> kKeys = {
      "source", "filename",  "files",    "path", "manifest_dir",
      "top",    "compat",    "opt_level", "yosys", "keep_dsp"};
  std::string err;
  McpCommonInputs inputs;
  std::string optFlag;
  std::string yosysOverride;
  bool keepDsp = false;
  if (!checkAllowedArgKeys(args, kKeys, "nsx_ppa", err) ||
      !parseCommonMcpInputs(args, inputs, err) ||
      !parsePpaOptLevelArg(args, optFlag, err) ||
      !readOptionalBoolArg(args, "keep_dsp", keepDsp, err)) {
    return makeInvalidParams(std::move(err));
  }
  if (const llvm::json::Value *yv = args.get("yosys")) {
    if (yv->kind() != llvm::json::Value::Null) {
      auto ys = yv->getAsString();
      if (!ys || ys->empty())
        return makeInvalidParams("parameter 'yosys' must be a non-empty path");
      yosysOverride = std::string(*ys);
    }
  }

  McpTempDir tempDir;
  PreparedMcpUnit prep;
  prep.feOpts.checkOnly = true;
  prep.feOpts.config.target = CompileTarget::Synth;
  FrontendCompileResult feRes;
  if (!prepareAndCompileMcpUnit(inputs, {false, true}, tempDir, prep, feRes,
                                err)) {
    return makeToolRuntimeError(std::move(err));
  }
  llvm::json::Array diagArr =
      diagnosticsToMcpJsonArray(feRes.diag.diags, &inputs);
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    return makeToolRuntimeError("NSX compilation failed prior to PPA synthesis",
                                std::move(diagArr));
  }

  auto ppaArgv =
      buildPpaSubcommandArgs(inputs, prep, optFlag, yosysOverride, keepDsp);
  std::string capturedOut;
  std::string capturedErr;
  if (invokeCapturedPpa(argv0, prep.baseDir, ppaArgv, capturedOut,
                        capturedErr) != 0) {
    return makeToolRuntimeError(
        capturedErr.empty() ? "PPA synthesis failed" : std::move(capturedErr),
        std::move(diagArr));
  }

  McpToolOutcome out;
  out.structuredContent = parseJsonObjectOrEmpty(capturedOut);
  out.structuredContent["passed"] = true;
  if (llvm::json::Object *sum = out.structuredContent.getObject("summary")) {
    int64_t gates = sum->getInteger("gate_cells").value_or(0);
    int64_t memBits = sum->getInteger("memory_bits").value_or(0);
    (*sum)["area_score"] = gates + memBits;
  }
  out.structuredContent["diagnostics"] = std::move(diagArr);
  return out;
}

llvm::json::Object makeHardwareToolSchema(std::string_view name,
                                          std::string_view description,
                                          llvm::json::Object extraProps) {
  llvm::json::Object props;
  addCommonSourceProperties(props);
  for (auto &kv : extraProps)
    props[kv.first] = std::move(kv.second);
  return llvm::json::Object{
      {"name", std::string(name)},
      {"description", std::string(description)},
      {"inputSchema",
       llvm::json::Object{
           {"type", "object"},
           {"properties", std::move(props)},
           {"additionalProperties", false},
       }},
  };
}

void appendStaticCheckToolSchemas(llvm::json::Array &tools) {
  tools.push_back(makeHardwareToolSchema(
      "nsx_check",
      "Run NSX/NSL syntax and semantic typechecking with error recovery, "
      "returning structured diagnostics with specification IDs (spec_id) and "
      "Fix-it edits.",
      llvm::json::Object{}));

  tools.push_back(makeHardwareToolSchema(
      "nsx_lint",
      "Run NSX static quality checks (W5001..W5005) and return structured "
      "findings with spec_id and Fix-it edits.",
      llvm::json::Object{
          {"rules",
           llvm::json::Object{
               {"type", "array"},
               {"items", llvm::json::Object{{"type", "string"}}},
               {"description",
                "Optional filter of lint rule codes W5001..W5005."},
           }},
          {"deny_warnings",
           llvm::json::Object{
               {"type", "boolean"},
               {"default", false},
               {"description",
                "Fail 'passed' when any lint warning is emitted."},
           }},
      }));
}

void appendVerifyAndTestToolSchemas(llvm::json::Array &tools) {
  tools.push_back(makeHardwareToolSchema(
      "nsx_verify",
      "Run in-process Bitwuzla SMT bounded model checking (BMC) or unbounded "
      "k-induction safety verification (register write conflicts, FSM "
      "transition conflicts, memory hazards/OOB, multi-driver conflicts).",
      llvm::json::Object{
          {"bound",
           llvm::json::Object{{"type", "integer"},
                              {"minimum", 0},
                              {"maximum", 10000},
                              {"default", 20}}},
          {"prove",
           llvm::json::Object{{"type", "boolean"}, {"default", false}}},
          {"checks",
           llvm::json::Object{
               {"type", "array"},
               {"items", llvm::json::Object{{"type", "string"}}},
           }},
          {"include_wave",
           llvm::json::Object{{"type", "boolean"}, {"default", false}}},
      }));

  tools.push_back(makeHardwareToolSchema(
      "nsx_test",
      "Run in-process 4-state cycle simulation on NSX simulation testbenches, "
      "capturing _display output, assertion/_stop failures, coverage metrics, "
      "and optional waveform JSON without requiring Verilator.",
      llvm::json::Object{
          {"filter", llvm::json::Object{{"type", "string"}}},
          {"max_cycles",
           llvm::json::Object{{"type", "integer"},
                              {"minimum", 0},
                              {"maximum", 10000000},
                              {"default", 100000}}},
          {"reset_cycles",
           llvm::json::Object{{"type", "integer"},
                              {"minimum", 0},
                              {"maximum", 10000},
                              {"default", 1}}},
          {"include_wave",
           llvm::json::Object{{"type", "boolean"}, {"default", false}}},
          {"include_coverage",
           llvm::json::Object{{"type", "boolean"}, {"default", true}}},
      }));
}

void appendDiagramAndPpaToolSchemas(llvm::json::Array &tools) {
  tools.push_back(makeHardwareToolSchema(
      "nsx_diagram",
      "Generate hierarchical block, FSM state transition, or procedural flow "
      "diagrams for an NSX module in JSON, Mermaid, or SVG format.",
      llvm::json::Object{
          {"kind",
           llvm::json::Object{
               {"type", "string"},
               {"enum", llvm::json::Array{"block", "fsm", "flow"}},
               {"default", "block"},
           }},
          {"format",
           llvm::json::Object{
               {"type", "string"},
               {"enum", llvm::json::Array{"json", "mermaid", "svg"}},
               {"default", "json"},
           }},
      }));

  tools.push_back(makeHardwareToolSchema(
      "nsx_ppa",
      "Estimate early PPA (gate cells, combinational cells, optional FPGA DSP "
      "multiplier blocks, flip-flop bits, memory bits, area score, and "
      "critical-path logic depth back-annotated to NSX signal names) via Yosys "
      "synthesis.",
      llvm::json::Object{
          {"opt_level",
           llvm::json::Object{
               {"type", "string"},
               {"enum", llvm::json::Array{"O0", "O1", "O2", "debug"}},
               {"default", "O2"},
           }},
          {"keep_dsp",
           llvm::json::Object{
               {"type", "boolean"},
               {"default", false},
               {"description",
                "Preserve multipliers ($mul) as 1-level FPGA DSP blackbox "
                "blocks instead of expanding them into gate cells."},
           }},
          {"yosys", llvm::json::Object{{"type", "string"}}},
      }));
}

} // namespace

// @req CLI-1.9-002
// @req CLI-1.9-003
llvm::json::Array buildAllMcpToolDefinitions() {
  llvm::json::Array tools;
  tools.push_back(buildSpecLookupToolSchema());
  appendStaticCheckToolSchemas(tools);
  appendVerifyAndTestToolSchemas(tools);
  appendDiagramAndPpaToolSchemas(tools);
  return tools;
}

// @req CLI-1.9-002
// @req CLI-1.9-003
// @req CLI-1.9-004
McpToolOutcome dispatchMcpToolCall(const char *argv0, std::string_view toolName,
                                   const llvm::json::Object &args) {
  if (toolName == "nsx_spec_lookup") {
    McpToolOutcome out;
    if (!runSpecLookupTool(args, out.structuredContent, out.rpcErrorMessage))
      out.invalidParams = true;
    return out;
  }
  if (toolName == "nsx_check")
    return runCheckTool(args);
  if (toolName == "nsx_lint")
    return runLintTool(args);
  if (toolName == "nsx_verify")
    return runVerifyTool(args);
  if (toolName == "nsx_test")
    return runTestTool(args);
  if (toolName == "nsx_diagram")
    return runDiagramTool(args);
  if (toolName == "nsx_ppa")
    return runPpaTool(argv0, args);

  McpToolOutcome unknown;
  unknown.unknownTool = true;
  unknown.rpcErrorMessage = "unknown MCP tool '" + std::string(toolName) + "'";
  return unknown;
}

} // namespace nsx::cli
