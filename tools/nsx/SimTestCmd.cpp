// SPDX-License-Identifier: Apache-2.0
#include "SimTestCmd.h"
#include "LecCmd.h"

#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimCoverage.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map> // IWYU pragma: keep
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h> // IWYU pragma: keep
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace nsx::cli {

using namespace nsx::driver;
using namespace nsx::fe;

namespace {

bool isPathWithinDirectory(const fs::path &candidate, const fs::path &dir) {
  if (candidate.empty() || dir.empty())
    return false;
  auto cIt = candidate.begin();
  auto dIt = dir.begin();
  for (; dIt != dir.end(); ++dIt, ++cIt) {
    if (cIt == candidate.end() || *cIt != *dIt)
      return false;
  }
  return true;
}

unsigned countMatchedDirDepth(const fs::path &candidate, const fs::path &dir) {
  if (!isPathWithinDirectory(candidate, dir))
    return 0U;
  unsigned depth = 0U;
  for (const auto &part : dir) {
    (void)part;
    ++depth;
  }
  return depth;
}

fs::path canonicalizeAgainstBase(const fs::path &baseDir,
                                 const std::string &rawPath) {
  if (rawPath.empty())
    return {};
  fs::path p(rawPath);
  if (!p.is_absolute() && !baseDir.empty())
    p = baseDir / p;
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(p, ec);
  if (ec || canon.empty())
    return p.lexically_normal();
  return canon;
}

struct PackageOwnershipIndex {
  fs::path ownRoot;
  fs::path depsCacheDir;
  std::set<std::string> ownExplicitFiles;
  std::set<std::string> depExplicitFiles;
  std::vector<fs::path> externalDepRoots;

  bool isOwnSource(const fs::path &rootDir, const std::string &rawFile) const {
    if (rawFile.empty())
      return true;
    fs::path canon = canonicalizeAgainstBase(rootDir, rawFile);
    if (depExplicitFiles.count(canon.string()) > 0U)
      return false;
    if (ownExplicitFiles.count(canon.string()) > 0U)
      return true;
    if (isPathWithinDirectory(canon, depsCacheDir))
      return false;
    unsigned ownDepth = countMatchedDirDepth(canon, ownRoot);
    if (ownDepth == 0U)
      return false;
    unsigned maxDepDepth = 0U;
    for (const auto &depRoot : externalDepRoots)
      maxDepDepth = std::max(maxDepDepth, countMatchedDirDepth(canon, depRoot));
    return ownDepth > maxDepDepth;
  }
};

PackageOwnershipIndex buildOwnershipIndex(const Manifest &m,
                                          const ResolvedBuildPlan &plan,
                                          bool includeTestSources) {
  PackageOwnershipIndex idx;
  std::error_code ec;
  idx.ownRoot = fs::weakly_canonical(m.rootDir, ec);
  if (ec || idx.ownRoot.empty())
    idx.ownRoot = m.rootDir.lexically_normal();
  idx.depsCacheDir =
      canonicalizeAgainstBase(m.rootDir, (fs::path("target") / ".deps").string());

  for (const auto &src : m.sources)
    idx.ownExplicitFiles.insert(
        canonicalizeAgainstBase(m.rootDir, src).string());
  if (includeTestSources) {
    for (const auto &tSrc : m.testSources)
      idx.ownExplicitFiles.insert(
          canonicalizeAgainstBase(m.rootDir, tSrc).string());
  }

  for (size_t i = 0; i + 1U < plan.packages.size(); ++i) {
    const Manifest &depPkg = plan.packages[i];
    for (const auto &depSrc : depPkg.sources) {
      idx.depExplicitFiles.insert(
          canonicalizeAgainstBase(depPkg.rootDir, depSrc).string());
    }
    fs::path depRoot = fs::weakly_canonical(depPkg.rootDir, ec);
    if (ec || depRoot.empty())
      depRoot = depPkg.rootDir.lexically_normal();
    if (depRoot != idx.ownRoot)
      idx.externalDepRoots.push_back(std::move(depRoot));
  }
  return idx;
}

fs::path resolveRelativeTo(const fs::path &baseDir, const std::string &raw) {
  fs::path p(raw);
  return p.is_absolute() ? p : (baseDir / p);
}

std::vector<std::string>
collectSimAndTestCompileSources(const Manifest &m,
                                const ResolvedBuildPlan &plan) {
  std::vector<std::string> combined;
  combined.reserve(plan.compileSources.size() + m.testSources.size());
  std::set<std::string> seen;
  for (const auto &src : plan.compileSources) {
    std::string key = canonicalizeAgainstBase(m.rootDir, src).generic_string();
    if (seen.insert(key).second)
      combined.push_back(src);
  }
  for (const auto &tSrc : m.testSources) {
    std::string key = canonicalizeAgainstBase(m.rootDir, tSrc).generic_string();
    if (seen.insert(key).second)
      combined.push_back(tSrc);
  }
  return combined;
}

bool consumeNextCliValue(const std::vector<std::string> &args, size_t &idx,
                         const char *cmdPrefix, const char *flagName,
                         std::string &valOut) {
  if (idx + 1U >= args.size() || args[idx + 1U].empty()) {
    // @req CLI-3.0-002
    std::cerr << cmdPrefix << ": missing value for '" << flagName << "'\n";
    return false;
  }
  valOut = args[++idx];
  return true;
}

bool parseCycleCountFlag(const char *cmdPrefix, const char *flagName,
                         const std::string &raw, uint64_t &out) {
  if (!nsx::sim::parseSimUint64(raw, out)) {
    // @req CLI-3.0-002
    std::cerr << cmdPrefix << ": invalid " << flagName << " '" << raw
              << "' (expected non-negative integer)\n";
    return false;
  }
  return true;
}

// ============================================================================
// `nsx sim` implementation
// ============================================================================

struct SimCmdConfig {
  std::string topOverride;
  uint64_t maxCycles = 100000;
  uint64_t resetCycles = 1;
  bool hasExplicitResetCycles = false;
  std::string stimPath;
  std::string wavePath;
  nsx::sim::SimWaveFormat waveFmt = nsx::sim::SimWaveFormat::Vcd;
  bool jsonStdout = false;
  std::vector<std::string> directFiles;
};

bool applySimTopValue(const std::string &raw, std::string &topOut) {
  if (raw.empty() || !isValidNsxIdentifier(raw)) {
    // @req CLI-1.5-003
    // @req CLI-3.0-002
    std::cerr << "nsx sim: invalid --top module identifier '" << raw << "'\n";
    return false;
  }
  topOut = raw;
  return true;
}

bool applySimWaveValue(const std::string &raw, SimCmdConfig &cfg) {
  if (raw.empty() || !nsx::sim::detectSimWaveFormat(raw, cfg.waveFmt)) {
    // @req CLI-1.5-002
    // @req CLI-1.5-003
    // @req CLI-3.0-002
    std::cerr << "nsx sim: --wave path '" << raw
              << "' must end with .vcd or .json\n";
    return false;
  }
  cfg.wavePath = raw;
  return true;
}

bool applySimStimValue(const std::string &raw, std::string &stimOut) {
  if (raw.empty()) {
    // @req CLI-1.5-003
    // @req CLI-3.0-002
    std::cerr << "nsx sim: empty --sim-stim path\n";
    return false;
  }
  stimOut = raw;
  return true;
}

bool tryParseAttachedSimFlag(const std::string &a, SimCmdConfig &cfg,
                             bool &handled) {
  handled = true;
  if (a.rfind("--top=", 0) == 0)
    return applySimTopValue(a.substr(6), cfg.topOverride);
  if (a.rfind("--max-cycles=", 0) == 0) {
    return parseCycleCountFlag("nsx sim", "--max-cycles", a.substr(13),
                               cfg.maxCycles);
  }
  if (a.rfind("--reset-cycles=", 0) == 0) {
    cfg.hasExplicitResetCycles = true;
    return parseCycleCountFlag("nsx sim", "--reset-cycles", a.substr(15),
                               cfg.resetCycles);
  }
  if (a.rfind("--sim-stim=", 0) == 0)
    return applySimStimValue(a.substr(11), cfg.stimPath);
  if (a.rfind("--wave=", 0) == 0)
    return applySimWaveValue(a.substr(7), cfg);
  handled = false;
  return true;
}

bool tryParseSpacedSimFlag(const std::vector<std::string> &args, size_t &idx,
                           SimCmdConfig &cfg, bool &handled) {
  const std::string &a = args[idx];
  handled = true;
  std::string val;
  if (a == "--top") {
    return consumeNextCliValue(args, idx, "nsx sim", "--top", val) &&
           applySimTopValue(val, cfg.topOverride);
  }
  if (a == "--max-cycles") {
    return consumeNextCliValue(args, idx, "nsx sim", "--max-cycles", val) &&
           parseCycleCountFlag("nsx sim", "--max-cycles", val, cfg.maxCycles);
  }
  if (a == "--reset-cycles") {
    cfg.hasExplicitResetCycles = true;
    return consumeNextCliValue(args, idx, "nsx sim", "--reset-cycles", val) &&
           parseCycleCountFlag("nsx sim", "--reset-cycles", val,
                               cfg.resetCycles);
  }
  if (a == "--sim-stim") {
    return consumeNextCliValue(args, idx, "nsx sim", "--sim-stim", val) &&
           applySimStimValue(val, cfg.stimPath);
  }
  if (a == "--wave") {
    return consumeNextCliValue(args, idx, "nsx sim", "--wave", val) &&
           applySimWaveValue(val, cfg);
  }
  handled = false;
  return true;
}

// @req CLI-1.5-002
// @req CLI-1.5-003
bool parseSimArgs(const std::vector<std::string> &args, SimCmdConfig &cfg) {
  cfg = SimCmdConfig{};
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    if (a == "--json") {
      cfg.jsonStdout = true;
      continue;
    }
    bool handled = false;
    if (!tryParseAttachedSimFlag(a, cfg, handled))
      return false;
    if (handled)
      continue;
    if (!tryParseSpacedSimFlag(args, i, cfg, handled))
      return false;
    if (handled)
      continue;
    if (!a.empty() && a[0] == '-') {
      // @req CLI-3.0-002
      std::cerr << "nsx sim: unknown option '" << a << "'\n";
      return false;
    }
    if (a.empty()) {
      std::cerr << "nsx sim: empty file path argument\n";
      return false;
    }
    cfg.directFiles.push_back(a);
  }
  if (cfg.hasExplicitResetCycles && !cfg.stimPath.empty()) {
    // @req CLI-1.5-002
    // @req CLI-1.5-003
    // @req CLI-3.0-002
    std::cerr << "nsx sim: --reset-cycles cannot be combined with --sim-stim "
                 "(control reset in the stimulus script via "
                 "reset_on/reset_off)\n";
    return false;
  }
  return true;
}

struct OutputAliasTarget {
  const char *cmdPrefix = "";
  const char *flagLabel = "";
  const fs::path &outAbsPath;
  const std::string &rawOutArg;
};

bool checkOutputNotAliasingPath(const OutputAliasTarget &outTarget,
                                const fs::path &candidatePath,
                                const char *candidateLabel) {
  if (outTarget.outAbsPath.empty() || candidatePath.empty())
    return true;
  if (pathsAliasSameFile(outTarget.outAbsPath, candidatePath)) {
    // @req CLI-1.5-003
    // @req CLI-1.5-007
    std::cerr << outTarget.cmdPrefix << ": " << outTarget.flagLabel
              << " output '" << outTarget.rawOutArg << "' must not alias "
              << candidateLabel << " '" << candidatePath.string() << "'\n";
    return false;
  }
  return true;
}

bool checkOutputNotAliasingList(const OutputAliasTarget &outTarget,
                                const fs::path &baseDir,
                                const std::vector<std::string> &paths,
                                const char *label) {
  if (outTarget.outAbsPath.empty())
    return true;
  return std::all_of(paths.begin(), paths.end(), [&](const std::string &item) {
    return checkOutputNotAliasingPath(outTarget,
                                      resolveRelativeTo(baseDir, item), label);
  });
}

bool checkWaveNotAliasingPath(const fs::path &waveAbsPath,
                              const std::string &rawWaveArg,
                              const fs::path &candidatePath,
                              const char *candidateLabel) {
  return checkOutputNotAliasingPath(
      {"nsx sim", "--wave", waveAbsPath, rawWaveArg}, candidatePath,
      candidateLabel);
}

bool checkWaveNotAliasingList(const fs::path &waveAbsPath,
                              const std::string &rawWaveArg,
                              const fs::path &baseDir,
                              const std::vector<std::string> &paths,
                              const char *label) {
  return checkOutputNotAliasingList(
      {"nsx sim", "--wave", waveAbsPath, rawWaveArg}, baseDir, paths, label);
}

struct SimCompileSetup {
  fs::path compileBaseDir;
  std::string manifestFallbackTop;
  std::vector<std::string> compileSources;
  FrontendCompileOptions feOpts;
};

// @req CLI-1.0-007
// @req CLI-1.5-001
int prepareSimCompileSetup(const SimCmdConfig &cfg, const fs::path &callerCwd,
                           const fs::path &waveAbsPath,
                           SimCompileSetup &setup) {
  setup = SimCompileSetup{};
  if (!cfg.directFiles.empty()) {
    setup.compileBaseDir = callerCwd;
    setup.compileSources = cfg.directFiles;
    setup.feOpts.config.target = CompileTarget::Sim;
    setup.feOpts.topName = cfg.topOverride;
    return checkWaveNotAliasingList(waveAbsPath, cfg.wavePath, callerCwd,
                                    setup.compileSources, "input file")
               ? 0
               : 2;
  }

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx sim: " << err << "\n";
    return 2;
  }
  if (!checkWaveNotAliasingPath(waveAbsPath, cfg.wavePath, m.manifestPath,
                                "manifest file")) {
    return 2;
  }
  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err) ||
      !applyManifestCircuitOptions(m.options, setup.feOpts, err)) {
    std::cerr << "nsx sim: " << err << "\n";
    return 2;
  }
  setup.compileBaseDir = m.rootDir;
  setup.manifestFallbackTop = m.top;
  setup.feOpts.config.target = CompileTarget::Sim;
  setup.feOpts.topName = cfg.topOverride;
  setup.feOpts.ppOpts.includeDirs = plan.includeDirs;
  setup.compileSources = collectSimAndTestCompileSources(m, plan);
  if (!checkWaveNotAliasingList(waveAbsPath, cfg.wavePath, m.rootDir,
                                setup.compileSources, "input file")) {
    return 2;
  }
  return 0;
}

// @req CLI-1.5-001
const CoreModule *resolveSimTargetModule(const SimCmdConfig &cfg,
                                         const SimCompileSetup &setup,
                                         FrontendCompileResult &feRes) {
  if (feRes.diag.hasError)
    return nullptr;
  if (!cfg.topOverride.empty())
    return feRes.selectedModule;

  const CoreModule *uniqueSimMod = nullptr;
  size_t simCount = 0;
  for (const auto &mod : feRes.program.modules) {
    if (mod.isSimulation) {
      uniqueSimMod = &mod;
      ++simCount;
    }
  }
  if (simCount == 1U)
    return uniqueSimMod;

  if (!setup.manifestFallbackTop.empty()) {
    const CoreModule *byManifestTop =
        selectTargetCoreModule(feRes.program, setup.manifestFallbackTop);
    if (byManifestTop == nullptr && !setup.compileSources.empty()) {
      feRes.diag.error("E4021", "sema", {setup.compileSources.front(), 1, 1},
                       "top module '" + setup.manifestFallbackTop +
                           "' not found");
    }
    return byManifestTop;
  }
  return selectTargetCoreModule(feRes.program, "");
}

void emitSimCompileErrorJson(const std::vector<Diagnostic> &diags) {
  std::cout << "{\"schema_version\":\"1.0\",\"module\":\"\","
            << "\"passed\":false,\"stop_reason\":\"COMPILE_ERROR\","
            << "\"cycles_executed\":0,\"stdout\":\"\","
            << "\"warnings\":[],\"errors\":[],"
            << "\"diagnostics\":" << diagnosticsToJson(diags) << "}\n";
}

void emitSimRuntimePrecheckJson(const std::string &modName,
                                const std::string &errMsg) {
  std::cout << "{\"schema_version\":\"1.0\",\"module\":\""
            << jsonEscape(modName)
            << "\",\"passed\":false,\"stop_reason\":\"runtime_error\","
            << "\"cycles_executed\":0,\"stdout\":\"\",\"warnings\":[],"
            << "\"errors\":[\"" << jsonEscape(errMsg)
            << "\"],\"final_samples\":{},\"scripted_samples\":[],"
            << "\"events\":[]}\n";
}

int executeCompiledSimModule(const SimCmdConfig &cfg,
                             const CoreModule &selectedMod,
                             std::string stimText,
                             const fs::path &waveAbsPath) {
  if (!selectedMod.externalInstances.empty()) {
    std::string errMsg =
        "cannot simulate module '" + selectedMod.name +
        "' containing external interface instance '" +
        selectedMod.externalInstances.front().instName +
        "' without simulation model";
    std::cerr << "nsx sim: " << errMsg << "\n";
    if (cfg.jsonStdout)
      emitSimRuntimePrecheckJson(selectedMod.name, errMsg);
    return 1;
  }

  nsx::sim::SimCliInvocation inv;
  inv.maxCycles = cfg.maxCycles;
  inv.resetCycles = cfg.resetCycles;
  inv.hasStimulus = !cfg.stimPath.empty();
  inv.stimulusText = std::move(stimText);
  inv.wavePath = cfg.wavePath;
  inv.waveFmt = cfg.waveFmt;

  nsx::sim::SimCliOutputs out;
  std::string simErr;
  if (!nsx::sim::executeSimSession(selectedMod, inv, out, simErr)) {
    // @req CLI-1.5-003
    std::cerr << "nsx sim: " << simErr << "\n";
    return 2;
  }

  if (!cfg.wavePath.empty()) {
    std::string writeErr;
    if (!writeTextFile(waveAbsPath, out.wavePayload, writeErr)) {
      std::cerr << "nsx sim: " << writeErr << "\n";
      return 2;
    }
  }

  for (const auto &w : out.result.warnings)
    std::cerr << w << "\n";
  for (const auto &e : out.result.errors)
    std::cerr << e << "\n";
  if (out.result.stopReason == nsx::sim::SimStopReason::Stop) {
    // @req CLI-3.0-001
    std::cerr << "nsx sim: module '" << selectedMod.name
              << "' stopped via _stop at cycle " << out.result.cyclesExecuted
              << "\n";
  }

  // @req CLI-1.5-002
  if (cfg.jsonStdout) {
    std::cout << nsx::sim::renderSimReportJson(out.result);
  } else if (!out.result.stdoutText.empty()) {
    std::cout << out.result.stdoutText;
  }
  // @req CLI-1.5-003
  // @req CLI-3.0-003
  return out.result.passed() ? 0 : 1;
}

// ============================================================================
// `nsx test` implementation
// ============================================================================

struct TestCmdConfig {
  std::string filterPattern;
  bool hasFilter = false;
  uint64_t maxCycles = 100000;
  uint64_t resetCycles = 1;
  unsigned explicitJobs = 0;
  bool jsonStdout = false;
  bool showCoverageTerminal = false;
  std::string coverageJsonPath;

  bool collectCoverage() const {
    return showCoverageTerminal || !coverageJsonPath.empty();
  }
};

bool applyTestCoverageJsonValue(const std::string &raw, TestCmdConfig &cfg) {
  if (raw.empty()) {
    // @req CLI-1.5-007
    // @req CLI-1.5-008
    // @req CLI-3.0-002
    std::cerr << "nsx test: empty --coverage-json file path\n";
    return false;
  }
  cfg.coverageJsonPath = raw;
  return true;
}

bool applyTestJobsValue(const std::string &raw, unsigned &jobsOut) {
  uint64_t parsed = 0;
  if (!nsx::sim::parseSimUint64(raw, parsed) || parsed == 0ULL ||
      parsed > 4096ULL) {
    // @req CLI-1.5-006
    // @req CLI-1.5-007
    // @req CLI-3.0-002
    std::cerr << "nsx test: invalid jobs count '" << raw
              << "' (expected integer 1..4096)\n";
    return false;
  }
  jobsOut = static_cast<unsigned>(parsed);
  return true;
}

bool applyTestFilterValue(const std::string &raw, TestCmdConfig &cfg) {
  if (raw.empty()) {
    // @req CLI-1.5-007
    // @req CLI-3.0-002
    std::cerr << "nsx test: empty --filter pattern\n";
    return false;
  }
  cfg.hasFilter = true;
  cfg.filterPattern = raw;
  return true;
}

bool tryParseAttachedTestFlag(const std::string &a, TestCmdConfig &cfg,
                              bool &handled) {
  handled = true;
  if (a.rfind("--filter=", 0) == 0)
    return applyTestFilterValue(a.substr(9), cfg);
  if (a.rfind("--max-cycles=", 0) == 0) {
    return parseCycleCountFlag("nsx test", "--max-cycles", a.substr(13),
                               cfg.maxCycles);
  }
  if (a.rfind("--reset-cycles=", 0) == 0) {
    return parseCycleCountFlag("nsx test", "--reset-cycles", a.substr(15),
                               cfg.resetCycles);
  }
  if (a.rfind("--jobs=", 0) == 0)
    return applyTestJobsValue(a.substr(7), cfg.explicitJobs);
  if (a.rfind("-j", 0) == 0 && a.size() > 2U)
    return applyTestJobsValue(a.substr(2), cfg.explicitJobs);
  if (a.rfind("--coverage-json=", 0) == 0)
    return applyTestCoverageJsonValue(a.substr(16), cfg);
  handled = false;
  return true;
}

bool tryParseSpacedTestFlag(const std::vector<std::string> &args, size_t &idx,
                            TestCmdConfig &cfg, bool &handled) {
  const std::string &a = args[idx];
  handled = true;
  std::string val;
  if (a == "--filter") {
    return consumeNextCliValue(args, idx, "nsx test", "--filter", val) &&
           applyTestFilterValue(val, cfg);
  }
  if (a == "--max-cycles") {
    return consumeNextCliValue(args, idx, "nsx test", "--max-cycles", val) &&
           parseCycleCountFlag("nsx test", "--max-cycles", val, cfg.maxCycles);
  }
  if (a == "--reset-cycles") {
    return consumeNextCliValue(args, idx, "nsx test", "--reset-cycles", val) &&
           parseCycleCountFlag("nsx test", "--reset-cycles", val,
                               cfg.resetCycles);
  }
  if (a == "-j" || a == "--jobs") {
    return consumeNextCliValue(args, idx, "nsx test", a.c_str(), val) &&
           applyTestJobsValue(val, cfg.explicitJobs);
  }
  if (a == "--coverage-json") {
    return consumeNextCliValue(args, idx, "nsx test", "--coverage-json", val) &&
           applyTestCoverageJsonValue(val, cfg);
  }
  handled = false;
  return true;
}

// @req CLI-1.5-004
// @req CLI-1.5-006
// @req CLI-1.5-007
// @req CLI-1.5-008
bool parseTestArgs(const std::vector<std::string> &args, TestCmdConfig &cfg) {
  cfg = TestCmdConfig{};
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    if (a == "--json") {
      cfg.jsonStdout = true;
      continue;
    }
    if (a == "--coverage") {
      cfg.showCoverageTerminal = true;
      continue;
    }
    bool handled = false;
    if (!tryParseAttachedTestFlag(a, cfg, handled))
      return false;
    if (handled)
      continue;
    if (!tryParseSpacedTestFlag(args, i, cfg, handled))
      return false;
    if (handled)
      continue;
    // @req CLI-3.0-002
    std::cerr << "nsx test: unknown option or argument '" << a << "'\n";
    return false;
  }
  return true;
}

struct TestModuleOutcome {
  std::string moduleName;
  bool passed = false;
  std::string stopReason;
  std::string failureLabel;
  uint64_t cyclesExecuted = 0;
  uint64_t durationMs = 0;
  std::string stdoutText;
  std::vector<std::string> warnings;
  std::vector<std::string> errors;
  nsx::sim::SimModuleCoverage coverage;
};

std::string classifyTestFailureLabel(nsx::sim::SimStopReason reason) {
  switch (reason) {
  case nsx::sim::SimStopReason::Stop:
    return "STOP";
  case nsx::sim::SimStopReason::MaxCycles:
    return "TIMEOUT (MAX_CYCLES)";
  case nsx::sim::SimStopReason::MemHazard:
    return "MEM_HAZARD";
  default:
    return "RUNTIME_ERROR";
  }
}

// @req CLI-1.5-005
// @req CLI-1.5-008
TestModuleOutcome runOneSimulationTest(const CoreModule &mod,
                                       uint64_t maxCycles,
                                       uint64_t resetCycles,
                                       bool collectCoverage) {
  const auto t0 = std::chrono::steady_clock::now();
  TestModuleOutcome out;
  out.moduleName = mod.name;

  if (!mod.externalInstances.empty()) {
    out.passed = false;
    out.stopReason = "runtime_error";
    out.failureLabel = "RUNTIME_ERROR";
    out.errors.push_back("cannot simulate module '" + mod.name +
                         "' containing external interface instance '" +
                         mod.externalInstances.front().instName +
                         "' without simulation model");
  } else {
    nsx::sim::SimConfig simCfg;
    simCfg.maxCycles = maxCycles;
    simCfg.resetCycles = resetCycles;
    simCfg.recordWaveform = false;
    simCfg.enableRuntimeChecks = true;
    simCfg.executeSimTasks = true;
    simCfg.collectCoverage = collectCoverage;

    nsx::sim::SimEngine engine(mod, simCfg);
    nsx::sim::SimRunResult res = engine.runAuto();
    out.passed =
        res.errors.empty() && (res.stopReason == nsx::sim::SimStopReason::Finish);
    out.stopReason = nsx::sim::simStopReasonToString(res.stopReason);
    out.failureLabel =
        out.passed ? "PASS" : classifyTestFailureLabel(res.stopReason);
    out.cyclesExecuted = res.cyclesExecuted;
    out.stdoutText = std::move(res.stdoutText);
    out.warnings = std::move(res.warnings);
    out.errors = std::move(res.errors);
    out.coverage = std::move(res.coverage);
  }

  const auto elapsed = std::chrono::steady_clock::now() - t0;
  out.durationMs = static_cast<uint64_t>(
      std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(
                               elapsed)
                               .count()));
  return out;
}

// @req CLI-1.5-004
std::vector<const CoreModule *>
discoverSelectedTestModules(const Manifest &m, const ResolvedBuildPlan &plan,
                            const FrontendCompileResult &feRes,
                            const TestCmdConfig &cfg) {
  std::map<std::string, std::string> modFileMap;
  for (const auto &astMod : feRes.ast.modules)
    modFileMap[astMod.name] = astMod.loc.file;

  PackageOwnershipIndex ownIdx =
      buildOwnershipIndex(m, plan, /*includeTestSources=*/true);
  std::vector<const CoreModule *> selected;
  for (const auto &cm : feRes.program.modules) {
    if (!cm.isSimulation)
      continue;
    auto it = modFileMap.find(cm.name);
    const std::string defFile = (it != modFileMap.end()) ? it->second : "";
    if (!ownIdx.isOwnSource(m.rootDir, defFile))
      continue;
    if (cfg.hasFilter &&
        cm.name.find(cfg.filterPattern) == std::string::npos) {
      continue;
    }
    selected.push_back(&cm);
  }
  return selected;
}

struct ScopedWorkerThreads {
  std::vector<std::thread> threads;
  void joinAll() {
    for (auto &th : threads) {
      if (th.joinable())
        th.join();
    }
  }
  ~ScopedWorkerThreads() { joinAll(); }
};

// @req CLI-1.5-006
std::vector<TestModuleOutcome>
executeTestsInThreadPool(const std::vector<const CoreModule *> &modules,
                         const TestCmdConfig &cfg, unsigned workerCount) {
  std::vector<TestModuleOutcome> outcomes(modules.size());
  if (modules.empty())
    return outcomes;

  const bool collectCov = cfg.collectCoverage();
  std::atomic<size_t> nextIndex{0};
  auto workerFn = [&]() {
    for (;;) {
      size_t idx = nextIndex.fetch_add(1U, std::memory_order_relaxed);
      if (idx >= modules.size())
        break;
      outcomes[idx] = runOneSimulationTest(*modules[idx], cfg.maxCycles,
                                           cfg.resetCycles, collectCov);
    }
  };

  ScopedWorkerThreads workers;
  if (workerCount > 1U) {
    workers.threads.reserve(workerCount - 1U);
    for (unsigned w = 1U; w < workerCount; ++w) {
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
      try {
        workers.threads.emplace_back(workerFn);
      } catch (const std::system_error &) {
        break;
      }
#else
      workers.threads.emplace_back(workerFn);
#endif
    }
  }
  workerFn();
  workers.joinAll();
  return outcomes;
}

void printIndentedCapturedStdout(std::string_view text) {
  size_t pos = 0;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? text.substr(pos)
                                : text.substr(pos, nl - pos);
    std::cout << "        | " << line << "\n";
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1U;
  }
}

struct TestSuiteSummary {
  size_t passedCount = 0;
  size_t failedCount = 0;
  unsigned workerCount = 1;
  uint64_t suiteDurationMs = 0;
};

// @req CLI-1.5-006
// @req CLI-1.5-008
void renderTestSuiteJson(
    const TestCmdConfig &cfg, const TestSuiteSummary &sum,
    const std::vector<TestModuleOutcome> &outcomes,
    const std::optional<nsx::sim::SimCoverageReport> &covRep) {
  const bool allPassed = (sum.failedCount == 0U);
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"passed\":" << (allPassed ? "true" : "false") << ","
     << "\"total\":" << outcomes.size() << ","
     << "\"passed_count\":" << sum.passedCount << ","
     << "\"failed_count\":" << sum.failedCount << ","
     << "\"max_cycles\":" << cfg.maxCycles << ","
     << "\"reset_cycles\":" << cfg.resetCycles << ","
     << "\"jobs\":" << sum.workerCount << ","
     << "\"duration_ms\":" << sum.suiteDurationMs << ","
     << "\"tests\":[";
  for (size_t i = 0; i < outcomes.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &t = outcomes[i];
    os << "{"
       << "\"module\":\"" << jsonEscape(t.moduleName) << "\","
       << "\"passed\":" << (t.passed ? "true" : "false") << ","
       << "\"status\":\"" << (t.passed ? "PASS" : "FAIL") << "\","
       << "\"stop_reason\":\"" << jsonEscape(t.stopReason) << "\","
       << "\"cycles_executed\":" << t.cyclesExecuted << ","
       << "\"duration_ms\":" << t.durationMs << ","
       << "\"stdout\":\"" << nsx::sim::jsonEscapeSimText(t.stdoutText) << "\","
       << "\"warnings\":";
    writeJsonStrList(os, t.warnings);
    os << ",\"errors\":";
    writeJsonStrList(os, t.errors);
    os << "}";
  }
  os << "]";
  if (covRep.has_value()) {
    os << ",\"coverage\":";
    nsx::sim::writeSimCoverageObjectJson(os, *covRep);
  }
  os << "}\n";
  std::cout << os.str();
}

void emitTestSuiteOutputs(
    const TestCmdConfig &cfg, const TestSuiteSummary &sum,
    const std::vector<TestModuleOutcome> &outcomes,
    const std::optional<nsx::sim::SimCoverageReport> &covRep) {
  for (const auto &t : outcomes) {
    for (const auto &w : t.warnings)
      std::cerr << w << "\n";
    for (const auto &e : t.errors)
      std::cerr << e << "\n";
    if (!t.passed) {
      // @req CLI-3.0-001
      std::cerr << "nsx test: FAIL " << t.moduleName << " [" << t.failureLabel
                << "] (" << t.cyclesExecuted << " cycles)\n";
    }
  }

  if (cfg.jsonStdout) {
    renderTestSuiteJson(cfg, sum, outcomes, covRep);
    return;
  }

  for (const auto &t : outcomes) {
    if (t.passed) {
      std::cout << "  PASS  " << t.moduleName << " (" << t.cyclesExecuted
                << " cycles, " << t.durationMs << " ms)\n";
    } else {
      std::cout << "  FAIL  " << t.moduleName << " [" << t.failureLabel << "] ("
                << t.cyclesExecuted << " cycles, " << t.durationMs << " ms)\n";
      if (!t.stdoutText.empty())
        printIndentedCapturedStdout(t.stdoutText);
    }
  }
  std::cout << "nsx test: " << sum.passedCount << " passed, "
            << sum.failedCount << " failed, " << outcomes.size() << " total ("
            << sum.suiteDurationMs << " ms)\n";
  if (cfg.showCoverageTerminal && covRep.has_value())
    std::cout << "\n" << nsx::sim::renderSimCoverageText(*covRep);
}

struct AstModuleSpanEntry {
  std::string name;
  int startLine = 1;
  int endLine = 1;
  bool isSimulation = false;
};

struct TestCoverageResolverCtx {
  fs::path rootDir;
  PackageOwnershipIndex ownIdx;
  std::set<std::string> testOnlyCanonFiles;
  std::set<std::string> retainedTestSourceDuts;
  std::map<std::string, std::vector<AstModuleSpanEntry>> spansByFile;
  bool allowSimulationScopes = false;

  nsx::sim::SimResolvedSourceLoc resolve(const SourceLoc &loc) const {
    nsx::sim::SimResolvedSourceLoc out;
    if (loc.file.empty() || loc.line <= 0)
      return out;
    if (!ownIdx.isOwnSource(rootDir, loc.file))
      return out;

    fs::path canon = canonicalizeAgainstBase(rootDir, loc.file);
    out.canonicalFileKey = canon.generic_string();

    std::error_code ec;
    fs::path rel = fs::relative(canon, ownIdx.ownRoot, ec);
    std::string relStr = ec ? "" : rel.generic_string();
    if (!relStr.empty() && relStr.rfind("..", 0) != 0)
      out.displayFile = std::move(relStr);
    else
      out.displayFile = out.canonicalFileKey;

    bool inSimMod = false;
    auto sIt = spansByFile.find(out.canonicalFileKey);
    if (sIt != spansByFile.end()) {
      for (const auto &sp : sIt->second) {
        if (loc.line >= sp.startLine && loc.line <= sp.endLine) {
          out.owningModule = sp.name;
          inSimMod = sp.isSimulation;
          break;
        }
      }
    }

    const bool isTestOnlyFile =
        testOnlyCanonFiles.count(out.canonicalFileKey) > 0U;
    const bool isRetainedTestDut =
        !out.owningModule.empty() &&
        retainedTestSourceDuts.count(out.owningModule) > 0U;
    if (!allowSimulationScopes &&
        (inSimMod || (isTestOnlyFile && !isRetainedTestDut))) {
      return out;
    }
    out.include = true;
    return out;
  }
};

nsx::sim::SimResolvedSourceLoc
resolveTestCoverageLocThunk(const void *ctx, const SourceLoc &loc) {
  return static_cast<const TestCoverageResolverCtx *>(ctx)->resolve(loc);
}

bool exprUsesSimTimeBuiltin(const nsx::fe::ExprAST *e) {
  if (e == nullptr)
    return false;
  if ((e->kind == nsx::fe::ExprAST::Kind::Ident ||
       e->kind == nsx::fe::ExprAST::Kind::Call) &&
      e->name == "_time") {
    return true;
  }
  if (exprUsesSimTimeBuiltin(e->callee.get()))
    return true;
  const bool argUses =
      std::any_of(e->callArgs.begin(), e->callArgs.end(), [](const auto &ca) {
        return exprUsesSimTimeBuiltin(ca.expr.get());
      });
  if (argUses)
    return true;
  return std::any_of(
      e->children.begin(), e->children.end(),
      [](const auto &ch) { return exprUsesSimTimeBuiltin(ch.get()); });
}

struct AstModuleTraitSummary {
  bool isOwn = false;
  bool isTestOnlyFile = false;
  bool isSimulation = false;
  bool hasDirectSimOnlyFeature = false;
  std::set<std::string> childModules;
};

void scanStmtForCoverageTraits(const nsx::fe::StmtAST *st,
                               AstModuleTraitSummary &tr) {
  if (st == nullptr)
    return;
  using SK = nsx::fe::StmtAST::Kind;
  if (st->kind == SK::SimInit || st->kind == SK::SimDelay ||
      st->kind == SK::SimTask) {
    tr.hasDirectSimOnlyFeature = true;
  }
  if (st->kind == SK::Decl &&
      st->declItem.kind == nsx::fe::DeclItemAST::Kind::Submodule &&
      !st->declItem.submodule.moduleName.empty()) {
    tr.childModules.insert(st->declItem.submodule.moduleName);
  }
  if (exprUsesSimTimeBuiltin(st->rhs.get()) ||
      exprUsesSimTimeBuiltin(st->cond.get()) ||
      exprUsesSimTimeBuiltin(st->callExpr.get())) {
    tr.hasDirectSimOnlyFeature = true;
  }
  scanStmtForCoverageTraits(st->thenBranch.get(), tr);
  scanStmtForCoverageTraits(st->elseBranch.get(), tr);
  scanStmtForCoverageTraits(st->forUpdateStmt.get(), tr);
  for (const auto &br : st->branches) {
    if (exprUsesSimTimeBuiltin(br.cond.get()))
      tr.hasDirectSimOnlyFeature = true;
    scanStmtForCoverageTraits(br.body.get(), tr);
  }
  for (const auto &sub : st->stmts)
    scanStmtForCoverageTraits(sub.get(), tr);
}

void collectReachableOwnModules(
    const std::string &rootMod,
    const std::map<std::string, AstModuleTraitSummary> &traits,
    std::set<std::string> &visitedOut) {
  auto it = traits.find(rootMod);
  if (it == traits.end())
    return;
  for (const auto &ch : it->second.childModules) {
    auto cIt = traits.find(ch);
    if (cIt == traits.end() || !cIt->second.isOwn)
      continue;
    if (visitedOut.insert(ch).second)
      collectReachableOwnModules(ch, traits, visitedOut);
  }
}

std::map<std::string, AstModuleTraitSummary>
buildAstModuleTraitMap(const FrontendCompileResult &feRes,
                       const std::map<std::string, bool> &simDeclByName,
                       const TestCoverageResolverCtx &ctx) {
  std::map<std::string, AstModuleTraitSummary> traits;
  for (const auto &cm : feRes.program.modules) {
    if (!cm.simTasks.empty())
      traits[cm.name].hasDirectSimOnlyFeature = true;
  }
  for (const auto &astMod : feRes.ast.modules) {
    if (astMod.loc.file.empty())
      continue;
    auto &tr = traits[astMod.name];
    tr.isOwn = ctx.ownIdx.isOwnSource(ctx.rootDir, astMod.loc.file);
    std::string fk =
        canonicalizeAgainstBase(ctx.rootDir, astMod.loc.file).generic_string();
    tr.isTestOnlyFile = ctx.testOnlyCanonFiles.count(fk) > 0U;
    auto dIt = simDeclByName.find(astMod.name);
    tr.isSimulation = (dIt != simDeclByName.end()) && dIt->second;
    for (const auto &di : astMod.decls) {
      if (di.kind == nsx::fe::DeclItemAST::Kind::Submodule &&
          !di.submodule.moduleName.empty()) {
        tr.childModules.insert(di.submodule.moduleName);
      }
    }
    for (const auto &st : astMod.stmts)
      scanStmtForCoverageTraits(st.get(), tr);
  }
  return traits;
}

bool moduleSubtreeUsesSimOnly(
    const std::string &cand,
    const std::map<std::string, AstModuleTraitSummary> &traits,
    const std::set<std::string> &simOnlyMods) {
  if (simOnlyMods.count(cand) > 0U)
    return true;
  std::set<std::string> subReach;
  collectReachableOwnModules(cand, traits, subReach);
  return std::any_of(
      subReach.begin(), subReach.end(),
      [&](const std::string &s) { return simOnlyMods.count(s) > 0U; });
}

void collectTestBenchDedicatedDuts(
    const std::string &tbName,
    const std::map<std::string, AstModuleTraitSummary> &traits,
    const std::set<std::string> &buildDesignMods,
    const std::set<std::string> &simOnlyMods, std::set<std::string> &outDuts) {
  std::set<std::string> reach;
  collectReachableOwnModules(tbName, traits, reach);
  const bool touchesBuild = std::any_of(
      reach.begin(), reach.end(), [&](const std::string &mName) {
        return buildDesignMods.count(mName) > 0U;
      });
  if (touchesBuild)
    return;
  for (const auto &cand : reach) {
    if (traits.at(cand).isTestOnlyFile &&
        !moduleSubtreeUsesSimOnly(cand, traits, simOnlyMods)) {
      outDuts.insert(cand);
    }
  }
}

void populateRetainedTestSourceDuts(
    const FrontendCompileResult &feRes,
    const std::map<std::string, bool> &simDeclByName,
    TestCoverageResolverCtx &ctx) {
  const auto traits = buildAstModuleTraitMap(feRes, simDeclByName, ctx);
  std::set<std::string> buildDesignMods;
  std::set<std::string> simOnlyMods;
  for (const auto &[name, tr] : traits) {
    if (!tr.isOwn)
      continue;
    if (tr.isSimulation || tr.hasDirectSimOnlyFeature)
      simOnlyMods.insert(name);
    else if (!tr.isTestOnlyFile)
      buildDesignMods.insert(name);
  }

  bool anySimBench = false;
  for (const auto &[name, tr] : traits) {
    if (!tr.isOwn || !tr.isSimulation)
      continue;
    anySimBench = true;
    collectTestBenchDedicatedDuts(name, traits, buildDesignMods, simOnlyMods,
                                  ctx.retainedTestSourceDuts);
  }

  if (!anySimBench && buildDesignMods.empty()) {
    for (const auto &[name, tr] : traits) {
      if (tr.isOwn && tr.isTestOnlyFile &&
          !moduleSubtreeUsesSimOnly(name, traits, simOnlyMods)) {
        ctx.retainedTestSourceDuts.insert(name);
      }
    }
  }
}

TestCoverageResolverCtx
buildTestCoverageResolverCtx(const Manifest &m, const ResolvedBuildPlan &plan,
                             const FrontendCompileResult &feRes) {
  TestCoverageResolverCtx ctx;
  ctx.rootDir = m.rootDir;
  ctx.ownIdx = buildOwnershipIndex(m, plan, /*includeTestSources=*/true);

  std::set<std::string> buildCanonFiles;
  for (const auto &bSrc : m.sources) {
    buildCanonFiles.insert(
        canonicalizeAgainstBase(m.rootDir, bSrc).generic_string());
  }
  for (const auto &tSrc : m.testSources) {
    std::string tc = canonicalizeAgainstBase(m.rootDir, tSrc).generic_string();
    if (buildCanonFiles.count(tc) == 0U)
      ctx.testOnlyCanonFiles.insert(std::move(tc));
  }

  std::map<std::string, bool> simDeclByName;
  for (const auto &decl : feRes.ast.declares)
    simDeclByName[decl.name] = decl.isSimulation;
  for (const auto &cm : feRes.program.modules)
    simDeclByName[cm.name] = cm.isSimulation;

  for (const auto &astMod : feRes.ast.modules) {
    if (astMod.loc.file.empty())
      continue;
    std::string fileKey =
        canonicalizeAgainstBase(m.rootDir, astMod.loc.file).generic_string();
    int endLn =
        (astMod.endLoc.line >= astMod.loc.line) ? astMod.endLoc.line : 2147483647;
    auto dIt = simDeclByName.find(astMod.name);
    bool isSim = (dIt != simDeclByName.end()) && dIt->second;
    ctx.spansByFile[fileKey].push_back(
        AstModuleSpanEntry{astMod.name, astMod.loc.line, endLn, isSim});
  }
  populateRetainedTestSourceDuts(feRes, simDeclByName, ctx);
  return ctx;
}

// @req CLI-1.5-008
nsx::sim::SimCoverageReport
aggregatePackageTestCoverage(const Manifest &m, const ResolvedBuildPlan &plan,
                             const FrontendCompileResult &feRes,
                             const std::vector<TestModuleOutcome> &outcomes) {
  TestCoverageResolverCtx ctx = buildTestCoverageResolverCtx(m, plan, feRes);
  auto runPass = [&](bool allowSimScopes) {
    ctx.allowSimulationScopes = allowSimScopes;
    nsx::sim::SimLocResolver resolver{&ctx, &resolveTestCoverageLocThunk};
    nsx::sim::SimCoverageAggregator agg;
    for (const auto &cm : feRes.program.modules) {
      if (!cm.isSimulation || allowSimScopes)
        agg.seedBaselineModule(cm, resolver);
    }
    for (const auto &out : outcomes)
      agg.addModuleCoverage(out.coverage, resolver);
    return agg;
  };

  nsx::sim::SimCoverageAggregator designAgg = runPass(/*allowSimScopes=*/false);
  if (designAgg.hasAnyItems())
    return designAgg.finalize();
  return runPass(/*allowSimScopes=*/true).finalize();
}

bool validateCoverageJsonPreCompile(const TestCmdConfig &cfg,
                                    const fs::path &covAbsPath,
                                    const Manifest &m,
                                    const ResolvedBuildPlan &plan) {
  if (covAbsPath.empty())
    return true;
  std::error_code ec;
  const std::string &raw = cfg.coverageJsonPath;
  if (raw.back() == '/' || raw.back() == '\\' ||
      fs::is_directory(covAbsPath, ec)) {
    // @req CLI-1.5-007
    std::cerr << "nsx test: --coverage-json path '" << raw
              << "' must not be a directory\n";
    return false;
  }
  const OutputAliasTarget outTarget{"nsx test", "--coverage-json", covAbsPath,
                                    raw};
  if (!checkOutputNotAliasingPath(outTarget, m.manifestPath, "manifest file"))
    return false;
  for (const auto &pkg : plan.packages) {
    if (!checkOutputNotAliasingPath(outTarget, pkg.manifestPath,
                                    "manifest file")) {
      return false;
    }
  }
  std::vector<std::string> allSources = collectSimAndTestCompileSources(m, plan);
  return checkOutputNotAliasingList(outTarget, m.rootDir, allSources,
                                    "input file");
}

bool validateCoverageJsonPostCompile(const TestCmdConfig &cfg,
                                     const fs::path &covAbsPath,
                                     const fs::path &baseDir,
                                     const FrontendCompileResult &feRes) {
  if (covAbsPath.empty())
    return true;
  const OutputAliasTarget outTarget{"nsx test", "--coverage-json", covAbsPath,
                                    cfg.coverageJsonPath};
  return checkOutputNotAliasingList(outTarget, baseDir, feRes.includedFiles,
                                    "included file") &&
         checkOutputNotAliasingList(outTarget, baseDir, feRes.readMemFiles,
                                    "$readmemh/$readmemb file");
}

std::vector<fs::path>
collectProtectedCoveragePaths(const Manifest &m, const ResolvedBuildPlan &plan,
                              const FrontendCompileResult &feRes) {
  std::vector<fs::path> out;
  if (!m.manifestPath.empty())
    out.push_back(m.manifestPath);
  for (const auto &pkg : plan.packages) {
    if (!pkg.manifestPath.empty())
      out.push_back(pkg.manifestPath);
  }
  const auto appendList = [&](const std::vector<std::string> &items) {
    for (const auto &item : items) {
      fs::path p = resolveRelativeTo(m.rootDir, item);
      if (!p.empty())
        out.push_back(std::move(p));
    }
  };
  appendList(collectSimAndTestCompileSources(m, plan));
  appendList(feRes.includedFiles);
  appendList(feRes.readMemFiles);
  return out;
}

bool hasCoverageDirectoryRawForm(const std::string &rawPath) {
  if (rawPath.empty() || rawPath.back() == '/' || rawPath.back() == '\\')
    return true;
  size_t sep = rawPath.find_last_of("/\\");
  std::string_view leaf = (sep == std::string::npos)
                              ? std::string_view(rawPath)
                              : std::string_view(rawPath).substr(sep + 1U);
  return leaf.empty() || leaf == "." || leaf == "..";
}

#ifdef _WIN32
std::string win32ErrorMessage(DWORD errCode) {
  return std::error_code(static_cast<int>(errCode), std::system_category())
      .message();
}

struct OwnedWinHandle {
  HANDLE h = INVALID_HANDLE_VALUE;
  OwnedWinHandle() = default;
  explicit OwnedWinHandle(HANDLE init) : h(init) {}
  OwnedWinHandle(const OwnedWinHandle &) = delete;
  OwnedWinHandle &operator=(const OwnedWinHandle &) = delete;
  ~OwnedWinHandle() { reset(); }
  bool valid() const { return h != INVALID_HANDLE_VALUE && h != nullptr; }
  void reset(HANDLE next = INVALID_HANDLE_VALUE) {
    if (valid())
      (void)::CloseHandle(h);
    h = next;
  }
  bool closeChecked(const std::string &rawPath, std::string &errOut) {
    if (!valid())
      return true;
    HANDLE toClose = h;
    h = INVALID_HANDLE_VALUE;
    if (!::CloseHandle(toClose)) {
      errOut = "failed closing '" + rawPath +
               "': " + win32ErrorMessage(::GetLastError());
      return false;
    }
    return true;
  }
};

struct WinFileIdKey {
  DWORD volumeSerial = 0;
  DWORD indexHigh = 0;
  DWORD indexLow = 0;

  bool operator<(const WinFileIdKey &o) const {
    if (volumeSerial != o.volumeSerial)
      return volumeSerial < o.volumeSerial;
    if (indexHigh != o.indexHigh)
      return indexHigh < o.indexHigh;
    return indexLow < o.indexLow;
  }
};

std::set<WinFileIdKey>
collectForbiddenCoverageWinFileIds(const Manifest &m,
                                   const ResolvedBuildPlan &plan,
                                   const FrontendCompileResult &feRes) {
  std::set<WinFileIdKey> out;
  for (const auto &p : collectProtectedCoveragePaths(m, plan, feRes)) {
    std::wstring wp = p.wstring();
    OwnedWinHandle fh(::CreateFileW(
        wp.c_str(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!fh.valid())
      continue;
    BY_HANDLE_FILE_INFORMATION info{};
    if (::GetFileInformationByHandle(fh.h, &info)) {
      out.insert(WinFileIdKey{info.dwVolumeSerialNumber, info.nFileIndexHigh,
                              info.nFileIndexLow});
    }
  }
  return out;
}

bool checkSingleWinCoverageDirStep(const fs::path &dirPath,
                                   const std::string &rawPath,
                                   std::string &errOut) {
  std::wstring wDir = dirPath.wstring();
  OwnedWinHandle dh(::CreateFileW(
      wDir.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!dh.valid()) {
    errOut = "cannot open parent directory for --coverage-json '" + rawPath +
             "': " + win32ErrorMessage(::GetLastError());
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(dh.h, &info)) {
    errOut = "cannot inspect parent directory for --coverage-json '" + rawPath +
             "': " + win32ErrorMessage(::GetLastError());
    return false;
  }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0U ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
    errOut = "parent path for --coverage-json '" + rawPath +
             "' must be a real non-reparse directory";
    return false;
  }
  return true;
}

bool verifyWinCoverageParentChain(const std::string &rawPath,
                                  const fs::path &covAbsPath,
                                  fs::path &targetOut, std::string &errOut) {
  if (hasCoverageDirectoryRawForm(rawPath) || rawPath.back() == ':') {
    errOut = "--coverage-json path '" + rawPath + "' must not be a directory";
    return false;
  }
  fs::path rel = covAbsPath.relative_path();
  std::vector<fs::path> comps;
  for (const auto &part : rel) {
    if (!part.empty())
      comps.push_back(part);
  }
  if (comps.empty() || comps.back() == "." || comps.back() == "..") {
    errOut = "--coverage-json path '" + rawPath + "' must not be a directory";
    return false;
  }
  fs::path cur = covAbsPath.root_path();
  for (size_t i = 0; i + 1U < comps.size(); ++i) {
    if (comps[i] == ".")
      continue;
    cur /= comps[i];
    if (!checkSingleWinCoverageDirStep(cur, rawPath, errOut))
      return false;
  }
  targetOut = cur / comps.back();
  return true;
}

bool verifyAndTruncateCoverageHandleWin(
    HANDLE h, const std::string &rawPath,
    const std::set<WinFileIdKey> &forbidden, std::string &errOut) {
  if (::GetFileType(h) != FILE_TYPE_DISK) {
    errOut = "--coverage-json output '" + rawPath + "' must be a regular file";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h, &info)) {
    errOut = "cannot stat --coverage-json output '" + rawPath +
             "': " + win32ErrorMessage(::GetLastError());
    return false;
  }
  if ((info.dwFileAttributes &
       (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0U) {
    errOut = "--coverage-json output '" + rawPath + "' must be a regular file";
    return false;
  }
  WinFileIdKey id{info.dwVolumeSerialNumber, info.nFileIndexHigh,
                  info.nFileIndexLow};
  if (forbidden.count(id) > 0U) {
    errOut = "--coverage-json output '" + rawPath +
             "' must not alias an input, manifest, included, or readmem file";
    return false;
  }
  LARGE_INTEGER zero{};
  if (!::SetFilePointerEx(h, zero, nullptr, FILE_BEGIN) ||
      !::SetEndOfFile(h)) {
    errOut = "failed truncating '" + rawPath +
             "': " + win32ErrorMessage(::GetLastError());
    return false;
  }
  return true;
}

bool writeAllPayloadWin(HANDLE h, const std::string &payload,
                        const std::string &rawPath, std::string &errOut) {
  size_t written = 0;
  while (written < payload.size()) {
    const size_t rem = payload.size() - written;
    const auto chunk = static_cast<DWORD>(
        std::min<size_t>(rem, static_cast<size_t>(0x40000000U)));
    DWORD actual = 0;
    if (!::WriteFile(h, payload.data() + written, chunk, &actual, nullptr) ||
        actual == 0U) {
      errOut = "failed writing '" + rawPath +
               "': " + win32ErrorMessage(::GetLastError());
      return false;
    }
    written += static_cast<size_t>(actual);
  }
  return true;
}
#else
struct OwnedCoverageFd {
  int fd = -1;
  explicit OwnedCoverageFd(int raw = -1) : fd(raw) {}
  OwnedCoverageFd(const OwnedCoverageFd &) = delete;
  OwnedCoverageFd &operator=(const OwnedCoverageFd &) = delete;
  ~OwnedCoverageFd() {
    if (fd >= 0)
      (void)::close(fd);
  }
  void reset(int next = -1) {
    if (fd >= 0)
      (void)::close(fd);
    fd = next;
  }
  bool closeChecked(const std::string &rawPath, std::string &errOut) {
    if (fd < 0)
      return true;
    int toClose = fd;
    fd = -1;
    if (::close(toClose) != 0 && errno != EINTR) {
      errOut = "failed closing '" + rawPath + "': " +
               std::error_code(errno, std::generic_category()).message();
      return false;
    }
    return true;
  }
};

using PosixInodeKey = std::pair<dev_t, ino_t>;

std::set<PosixInodeKey>
collectForbiddenCoverageInodes(const Manifest &m, const ResolvedBuildPlan &plan,
                               const FrontendCompileResult &feRes) {
  std::set<PosixInodeKey> out;
  for (const auto &p : collectProtectedCoveragePaths(m, plan, feRes)) {
    struct stat st {};
    if (::stat(p.c_str(), &st) == 0)
      out.emplace(st.st_dev, st.st_ino);
  }
  return out;
}

struct PosixCoveragePathParts {
  bool isAbs = false;
  std::vector<std::string> dirComps;
  std::string baseName;
};

bool splitPosixCoveragePath(const std::string &rawPath,
                            PosixCoveragePathParts &partsOut,
                            std::string &errOut) {
  if (hasCoverageDirectoryRawForm(rawPath)) {
    errOut = "--coverage-json path '" + rawPath + "' must not be a directory";
    return false;
  }
  partsOut.isAbs = (rawPath.front() == '/');
  std::vector<std::string> segs;
  size_t pos = 0;
  while (pos < rawPath.size()) {
    size_t slash = rawPath.find('/', pos);
    std::string part = (slash == std::string::npos)
                           ? rawPath.substr(pos)
                           : rawPath.substr(pos, slash - pos);
    if (!part.empty())
      segs.push_back(std::move(part));
    if (slash == std::string::npos)
      break;
    pos = slash + 1U;
  }
  if (segs.empty() || segs.back() == "." || segs.back() == "..") {
    errOut = "--coverage-json path '" + rawPath + "' must not be a directory";
    return false;
  }
  partsOut.baseName = std::move(segs.back());
  segs.pop_back();
  partsOut.dirComps.clear();
  for (auto &comp : segs) {
    if (comp != ".")
      partsOut.dirComps.push_back(std::move(comp));
  }
  return true;
}

bool isTrustedSystemSymlinkStepPosix(int dirFd, const std::string &comp) {
  if (dirFd < 0)
    return false;
  struct stat dirSt {};
  if (::fstat(dirFd, &dirSt) != 0 || dirSt.st_uid != 0 ||
      (dirSt.st_mode & 0022) != 0) {
    return false;
  }
  struct stat linkSt {};
  if (::fstatat(dirFd, comp.c_str(), &linkSt, AT_SYMLINK_NOFOLLOW) != 0)
    return false;
  return S_ISLNK(linkSt.st_mode) && linkSt.st_uid == 0;
}

int openSingleCoverageDirStepPosix(int curDirFd, const std::string &comp,
                                   bool allowRootSystemSymlink) {
  int nextFd = ::openat(curDirFd, comp.c_str(),
                        O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (nextFd >= 0)
    return nextFd;
  const int savedErr = errno;
  if (allowRootSystemSymlink &&
      isTrustedSystemSymlinkStepPosix(curDirFd, comp)) {
    return ::openat(curDirFd, comp.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  }
  errno = savedErr;
  return -1;
}

bool openCoverageParentChainPosix(const std::string &rawPath,
                                  const PosixCoveragePathParts &parts,
                                  OwnedCoverageFd &ownedDir, int &dirFdOut,
                                  std::string &errOut) {
  ownedDir.reset(-1);
  if (parts.isAbs) {
    int rootFd = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rootFd < 0) {
      errOut = "cannot open root directory for '" + rawPath + "': " +
               std::error_code(errno, std::generic_category()).message();
      return false;
    }
    ownedDir.reset(rootFd);
    dirFdOut = ownedDir.fd;
  } else {
    dirFdOut = AT_FDCWD;
  }
  for (size_t stepIdx = 0; stepIdx < parts.dirComps.size(); ++stepIdx) {
    const bool allowRootSystemSymlink = (parts.isAbs && stepIdx == 0U);
    int nextFd = openSingleCoverageDirStepPosix(
        dirFdOut, parts.dirComps[stepIdx], allowRootSystemSymlink);
    if (nextFd < 0) {
      errOut = "cannot open parent directory for --coverage-json '" + rawPath +
               "': " +
               std::error_code(errno, std::generic_category()).message();
      return false;
    }
    ownedDir.reset(nextFd);
    dirFdOut = ownedDir.fd;
  }
  return true;
}

bool verifyAndTruncateCoverageFdPosix(
    int fd, const std::string &rawPath,
    const std::set<PosixInodeKey> &forbidden, std::string &errOut) {
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    errOut = "cannot stat --coverage-json output '" + rawPath + "': " +
             std::error_code(errno, std::generic_category()).message();
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    errOut = "--coverage-json output '" + rawPath + "' must be a regular file";
    return false;
  }
  if (forbidden.count({st.st_dev, st.st_ino}) > 0U) {
    errOut = "--coverage-json output '" + rawPath +
             "' must not alias an input, manifest, included, or readmem file";
    return false;
  }
  if (::ftruncate(fd, 0) != 0) {
    errOut = "failed truncating '" + rawPath + "': " +
             std::error_code(errno, std::generic_category()).message();
    return false;
  }
  return true;
}

bool writeAllPayloadPosix(int fd, const std::string &payload,
                          const std::string &rawPath, std::string &errOut) {
  size_t written = 0;
  while (written < payload.size()) {
    ssize_t n =
        ::write(fd, payload.data() + written, payload.size() - written);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      errOut = "failed writing '" + rawPath + "': " +
               std::error_code(errno, std::generic_category()).message();
      return false;
    }
    written += static_cast<size_t>(n);
  }
  return true;
}
#endif

struct SafeCoverageWriteRequest {
  const std::string &rawPath;
  const fs::path &covAbsPath;
  const std::string &payload;
  const Manifest &manifest;
  const ResolvedBuildPlan &plan;
  const FrontendCompileResult &feRes;
};

bool writeCoverageJsonSafely(const SafeCoverageWriteRequest &req,
                             std::string &errOut) {
#ifdef _WIN32
  const std::set<WinFileIdKey> forbidden = collectForbiddenCoverageWinFileIds(
      req.manifest, req.plan, req.feRes);
  fs::path verifiedTarget;
  if (!verifyWinCoverageParentChain(req.rawPath, req.covAbsPath, verifiedTarget,
                                    errOut)) {
    return false;
  }
  std::wstring wTarget = verifiedTarget.wstring();
  OwnedWinHandle outH(::CreateFileW(
      wTarget.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
      nullptr, OPEN_ALWAYS,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!outH.valid()) {
    errOut = "cannot open --coverage-json output '" + req.rawPath +
             "': " + win32ErrorMessage(::GetLastError());
    return false;
  }
  if (!verifyAndTruncateCoverageHandleWin(outH.h, req.rawPath, forbidden,
                                          errOut)) {
    return false;
  }
  if (!writeAllPayloadWin(outH.h, req.payload, req.rawPath, errOut))
    return false;
  return outH.closeChecked(req.rawPath, errOut);
#else
  const std::set<PosixInodeKey> forbidden =
      collectForbiddenCoverageInodes(req.manifest, req.plan, req.feRes);
  PosixCoveragePathParts parts;
  if (!splitPosixCoveragePath(req.rawPath, parts, errOut))
    return false;

  OwnedCoverageFd ownedDir;
  int dirFd = AT_FDCWD;
  if (!openCoverageParentChainPosix(req.rawPath, parts, ownedDir, dirFd,
                                    errOut)) {
    return false;
  }

  OwnedCoverageFd outFd(::openat(
      dirFd, parts.baseName.c_str(),
      O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0666));
  if (outFd.fd < 0) {
    errOut = "cannot open --coverage-json output '" + req.rawPath + "': " +
             std::error_code(errno, std::generic_category()).message();
    return false;
  }
  if (!verifyAndTruncateCoverageFdPosix(outFd.fd, req.rawPath, forbidden,
                                        errOut)) {
    return false;
  }
  if (!writeAllPayloadPosix(outFd.fd, req.payload, req.rawPath, errOut))
    return false;
  return outFd.closeChecked(req.rawPath, errOut);
#endif
}

int compileSimSources(const SimCmdConfig &cfg, const SimCompileSetup &setup,
                      const fs::path &waveAbsPath,
                      FrontendCompileResult &feRes) {
  {
    std::string ioErr;
    ScopedWorkDir cwdGuard;
    if (cfg.directFiles.empty() &&
        !cwdGuard.enter(setup.compileBaseDir, ioErr)) {
      std::cerr << "nsx sim: " << ioErr << "\n";
      return 2;
    }
    if (!compileFilesToCoreIR(setup.compileSources, setup.feOpts, feRes,
                              ioErr)) {
      std::cerr << "nsx sim: " << ioErr << "\n";
      return 2;
    }
  }
  if (feRes.hadPreprocessIoError) {
    std::cerr << "nsx sim: " << feRes.preprocessIoError << "\n";
    return 2;
  }
  if (!checkWaveNotAliasingList(waveAbsPath, cfg.wavePath, setup.compileBaseDir,
                                feRes.includedFiles, "included file") ||
      !checkWaveNotAliasingList(waveAbsPath, cfg.wavePath, setup.compileBaseDir,
                                feRes.readMemFiles,
                                "$readmemh/$readmemb file")) {
    return 2;
  }
  return 0;
}

int compileTestProject(const Manifest &m, const ResolvedBuildPlan &plan,
                       FrontendCompileResult &feRes) {
  std::string err;
  FrontendCompileOptions feOpts;
  feOpts.buildSemanticIndex = true;
  feOpts.ppOpts.includeDirs = plan.includeDirs;
  if (!applyManifestCircuitOptions(m.options, feOpts, err)) {
    std::cerr << "nsx test: " << err << "\n";
    return 2;
  }
  feOpts.config.target = CompileTarget::Sim;
  feOpts.topName.clear();

  std::vector<std::string> compileSources =
      collectSimAndTestCompileSources(m, plan);
  {
    ScopedWorkDir cwdGuard;
    if (!cwdGuard.enter(m.rootDir, err) ||
        !compileFilesToCoreIR(compileSources, feOpts, feRes, err)) {
      std::cerr << "nsx test: " << err << "\n";
      return 2;
    }
  }
  if (feRes.hadPreprocessIoError) {
    std::cerr << "nsx test: " << feRes.preprocessIoError << "\n";
    return 2;
  }
  return 0;
}

std::vector<Diagnostic>
filterAndEmitTestCompileDiags(const Manifest &m, const ResolvedBuildPlan &plan,
                              const std::vector<Diagnostic> &allDiags) {
  std::vector<std::string> diagFiles;
  diagFiles.reserve(allDiags.size());
  for (const auto &d : allDiags)
    diagFiles.push_back(d.loc.file);
  std::vector<bool> ownDiagFlags =
      classifyOwnPackageFiles(m, plan, diagFiles, /*includeTestSources=*/true);

  std::vector<Diagnostic> emittedDiags;
  for (size_t i = 0; i < allDiags.size(); ++i) {
    const auto &d = allDiags[i];
    if (d.severity == DiagnosticSeverity::Error || ownDiagFlags[i])
      emittedDiags.push_back(d);
  }
  emitRichCliDiagnostics(m.rootDir, emittedDiags);
  return emittedDiags;
}

unsigned computeTestWorkerCount(size_t selectedCount, unsigned explicitJobs) {
  if (selectedCount == 0U)
    return 1U;
  unsigned hwThreads = std::thread::hardware_concurrency();
  if (hwThreads == 0U)
    hwThreads = 1U;
  const unsigned requested = (explicitJobs > 0U) ? explicitJobs : hwThreads;
  return std::max(
      1U, std::min<unsigned>(static_cast<unsigned>(selectedCount), requested));
}

} // namespace

// ============================================================================
// Shared CLI Utilities
// ============================================================================

std::vector<bool>
classifyOwnPackageFiles(const Manifest &m, const ResolvedBuildPlan &plan,
                        const std::vector<std::string> &candidateFiles,
                        bool includeTestSources) {
  PackageOwnershipIndex ownIdx =
      buildOwnershipIndex(m, plan, includeTestSources);
  std::vector<bool> flags;
  flags.reserve(candidateFiles.size());
  for (const auto &f : candidateFiles)
    flags.push_back(ownIdx.isOwnSource(m.rootDir, f));
  return flags;
}

void emitRichCliDiagnostics(const fs::path &baseDir,
                            const std::vector<Diagnostic> &diags) {
  // @req CLI-3.0-001
  std::map<std::string, std::string> sourceCache;
  const std::string emptyText;
  for (const auto &d : diags) {
    const std::string *textPtr = &emptyText;
    if (!d.loc.file.empty()) {
      auto it = sourceCache.find(d.loc.file);
      if (it == sourceCache.end()) {
        std::string loaded;
        std::string ioErr;
        fs::path filePath = resolveRelativeTo(baseDir, d.loc.file);
        if (!readTextFile(filePath, loaded, ioErr))
          loaded.clear();
        it = sourceCache.emplace(d.loc.file, std::move(loaded)).first;
      }
      textPtr = &it->second;
    }
    std::cerr << formatDiagnosticRich(d, *textPtr);
  }
}

// ============================================================================
// Public Subcommand Entry Points
// ============================================================================

// @req CLI-1.5-001
// @req CLI-1.5-002
// @req CLI-1.5-003
int cmdSim(const std::vector<std::string> &args) {
  SimCmdConfig cfg;
  if (!parseSimArgs(args, cfg))
    return 2;

  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx sim: " << ec.message() << "\n";
    return 2;
  }

  fs::path waveAbsPath =
      cfg.wavePath.empty() ? fs::path{} : resolveRelativeTo(callerCwd, cfg.wavePath);
  fs::path stimAbsPath =
      cfg.stimPath.empty() ? fs::path{} : resolveRelativeTo(callerCwd, cfg.stimPath);
  if (!checkWaveNotAliasingPath(waveAbsPath, cfg.wavePath, stimAbsPath,
                                "--sim-stim file")) {
    return 2;
  }

  std::string stimText;
  if (!cfg.stimPath.empty()) {
    std::string stimIoErr;
    if (!readTextFile(stimAbsPath, stimText, stimIoErr)) {
      std::cerr << "nsx sim: " << stimIoErr << "\n";
      return 2;
    }
  }

  SimCompileSetup setup;
  int prepRc = prepareSimCompileSetup(cfg, callerCwd, waveAbsPath, setup);
  if (prepRc != 0)
    return prepRc;

  FrontendCompileResult feRes;
  int compRc = compileSimSources(cfg, setup, waveAbsPath, feRes);
  if (compRc != 0)
    return compRc;

  const CoreModule *selectedMod = resolveSimTargetModule(cfg, setup, feRes);
  emitRichCliDiagnostics(setup.compileBaseDir, feRes.diag.diags);
  if (feRes.diag.hasError || selectedMod == nullptr) {
    if (selectedMod == nullptr && !feRes.diag.hasError)
      std::cerr << "nsx sim: no simulatable module found\n";
    if (cfg.jsonStdout)
      emitSimCompileErrorJson(feRes.diag.diags);
    return 1;
  }

  return executeCompiledSimModule(cfg, *selectedMod, std::move(stimText),
                                  waveAbsPath);
}

// @req CLI-1.0-007
// @req CLI-1.5-004
// @req CLI-1.5-005
// @req CLI-1.5-006
// @req CLI-1.5-007
// @req CLI-1.5-008
int cmdTest(const std::vector<std::string> &args) {
  const auto suiteStart = std::chrono::steady_clock::now();
  TestCmdConfig cfg;
  if (!parseTestArgs(args, cfg))
    return 2;

  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx test: " << ec.message() << "\n";
    return 2;
  }
  fs::path covAbsPath =
      cfg.coverageJsonPath.empty()
          ? fs::path{}
          : resolveRelativeTo(callerCwd, cfg.coverageJsonPath);

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx test: " << err << "\n";
    return 2;
  }
  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err)) {
    std::cerr << "nsx test: " << err << "\n";
    return 2;
  }
  if (!validateCoverageJsonPreCompile(cfg, covAbsPath, m, plan))
    return 2;

  FrontendCompileResult feRes;
  int compRc = compileTestProject(m, plan, feRes);
  if (compRc != 0)
    return compRc;
  if (!validateCoverageJsonPostCompile(cfg, covAbsPath, m.rootDir, feRes))
    return 2;

  std::vector<Diagnostic> emittedDiags =
      filterAndEmitTestCompileDiags(m, plan, feRes.diag.diags);

  if (feRes.diag.hasError) {
    if (cfg.jsonStdout) {
      std::cout << "{\"schema_version\":\"1.0\",\"passed\":false,"
                << "\"status\":\"COMPILE_ERROR\",\"total\":0,"
                << "\"passed_count\":0,\"failed_count\":0,"
                << "\"max_cycles\":" << cfg.maxCycles << ","
                << "\"reset_cycles\":" << cfg.resetCycles << ","
                << "\"tests\":[],"
                << "\"diagnostics\":" << diagnosticsToJson(emittedDiags)
                << "}\n";
    }
    return 1;
  }

  std::vector<const CoreModule *> selected =
      discoverSelectedTestModules(m, plan, feRes, cfg);
  const unsigned workerCount =
      computeTestWorkerCount(selected.size(), cfg.explicitJobs);

  std::vector<TestModuleOutcome> outcomes =
      executeTestsInThreadPool(selected, cfg, workerCount);

  std::optional<nsx::sim::SimCoverageReport> covRep;
  if (cfg.collectCoverage())
    covRep = aggregatePackageTestCoverage(m, plan, feRes, outcomes);

  if (!covAbsPath.empty() && covRep.has_value()) {
    std::string writeErr;
    const std::string covJson = nsx::sim::renderSimCoverageJson(*covRep);
    const SafeCoverageWriteRequest writeReq{cfg.coverageJsonPath, covAbsPath,
                                            covJson,              m,
                                            plan,                 feRes};
    if (!writeCoverageJsonSafely(writeReq, writeErr)) {
      // @req CLI-1.5-007
      std::cerr << "nsx test: " << writeErr << "\n";
      return 2;
    }
  }

  TestSuiteSummary sum;
  sum.workerCount = workerCount;
  for (const auto &t : outcomes) {
    if (t.passed)
      ++sum.passedCount;
    else
      ++sum.failedCount;
  }
  sum.suiteDurationMs = static_cast<uint64_t>(std::max<int64_t>(
      0, std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - suiteStart)
             .count()));

  emitTestSuiteOutputs(cfg, sum, outcomes, covRep);
  // @req CLI-1.5-007
  // @req CLI-3.0-003
  return (sum.failedCount == 0U) ? 0 : 1;
}

} // namespace nsx::cli
