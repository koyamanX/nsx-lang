// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Lint/Lint.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"
#include "nsx/Verify/SMTEncoder.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem> // IWYU pragma: keep
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace nsx::driver;
using namespace nsx::fe;
using namespace nsx::format;

namespace {

struct StandaloneAppConfig {
  FrontendCompileOptions fe;
  bool preprocessMode = false;
  bool formatMode = false;
  bool lintMode = false;
  bool denyWarnings = false;
  bool showHelp = false;
  bool showVersion = false;
  std::string outputPath;
  std::string coreIrOutPath;
  std::string programIrOutPath;
  std::string smt2OutPath;
  std::string verifyJsonOutPath;
  std::string waveOutPath;
  nsx::verify::WaveformFormat waveFmt = nsx::verify::WaveformFormat::Vcd;
  unsigned smtBound = 20;
  bool verifyMode = false;
  bool proveMode = false;
  bool simMode = false;
  nsx::sim::SimCliInvocation simInv;
  std::string simStimPath;
  std::string diagJsonOutPath;
  std::vector<std::string> files;
};

void showStandaloneUsage() {
  std::cout
      << "Usage: nsx-frontend-standalone [OPTIONS] FILE...\n"
      << "LLVMSupport-free standalone NSX frontend & formatter runner.\n\n"
      << "  --check                      Run syntax & semantic analysis\n"
      << "  --lint                       Run syntax, semantic, and W5001..W5005 lint checks\n"
      << "  --deny-warnings              Treat warnings as non-zero exit (with --lint/--check)\n"
      << "  --format                     Format input source via NSXFormat\n"
      << "  -E                           Emit preprocessed source\n"
      << "  -I DIR / -D NAME[=V] / -U N  Preprocessor search/macro flags\n"
      << "  -O0 / -O1 / -O2              Optimization level (default: -O2)\n"
      << "  --debug                      Enable debug mode (implies -O0)\n"
      << "  --emit-debug-map FILE        Write selected module debug map JSON ('-' stdout)\n"
      << "  --emit-core-ir FILE          Write selected module CoreIR JSON ('-' stdout)\n"
      << "  --emit-program-core-ir FILE  Write whole-program CoreIR JSON ('-' stdout)\n"
      << "  --emit-smt2 FILE             Write selected module QF_ABV SMT-LIB2 ('-' stdout)\n"
      << "  --verify                     Run implicit safety BMC verification\n"
      << "  --prove                      Run unbounded k-induction safety proof (implies --verify)\n"
      << "  --verify-json FILE           Write verification report JSON ('-' stdout)\n"
      << "  --wave FILE                  Write counterexample waveform (.vcd or .json)\n"
      << "  --bound K                    Unroll bound K for SMT/BMC/k-induction (default: 20)\n"
      << "  --sim                        Run CoreIR 4-state cycle simulator (NSXSim)\n"
      << "  --max-cycles N               Max simulation cycles (default: 100000)\n"
      << "  --reset-cycles N             Initial active reset ticks for auto-sim (default: 1)\n"
      << "  --sim-stim FILE              Execute simulation stimulus script\n"
      << "  --sim-wave FILE              Write simulation waveform (.vcd or .json)\n"
      << "  --sim-json FILE              Write simulation summary report JSON ('-' stdout)\n"
      << "  --diagnostics-json FILE      Write diagnostics JSON ('-' stdout)\n"
      << "  --output FILE                Destination path for --format or -E\n"
      << "  --top / --target / --compat / --clock-edge / --reset-polarity /\n"
      << "  --reset-mode / --clock-name / --reset-name\n";
}

bool emitDestination(const std::string &dest, const std::string &payload) {
  if (dest.empty())
    return true;
  if (dest == "-") {
    std::cout << payload;
    std::cout.flush();
    if (!std::cout) {
      std::cerr << "nsx-frontend-standalone: failed writing to stdout\n";
      return false;
    }
    return true;
  }
  std::string err;
  if (!writeTextFile(dest, payload, err)) {
    std::cerr << "nsx-frontend-standalone: " << err << "\n";
    return false;
  }
  return true;
}

bool reportDiagnostics(const DiagnosticEngine &diag,
                       const std::string &diagPath) {
  bool wroteOk = true;
  if (!diagPath.empty())
    wroteOk = emitDestination(diagPath, diagnosticsToJson(diag.diags) + "\n");
  for (const auto &d : diag.diags) {
    std::cerr << d.loc.file << ":" << d.loc.line << ":" << d.loc.column << ": "
              << diagnosticSeverityToString(d.severity) << " [" << d.code
              << "]: " << d.reason << "\n";
  }
  return wroteOk;
}

bool isSettingKeyFlag(std::string_view key) {
  return key == "clock-edge" || key == "reset-polarity" ||
         key == "reset-mode" || key == "clock-name" || key == "reset-name" ||
         key == "target" || key == "compat" || key == "top" ||
         key == "opt-level";
}

bool handleAttachedPreprocessorFlag(const std::string &arg,
                                    StandaloneAppConfig &app) {
  if (arg.size() <= 2 || arg[0] != '-')
    return false;
  if (arg[1] == 'I') {
    app.fe.ppOpts.includeDirs.push_back(arg.substr(2));
    return true;
  }
  if (arg[1] == 'D') {
    addPreprocessorDefineSpec(app.fe.ppOpts, arg.substr(2));
    return true;
  }
  if (arg[1] == 'U') {
    app.fe.ppOpts.undefs.push_back(arg.substr(2));
    return true;
  }
  return false;
}

enum class ValuedFlagResult { Unhandled, Handled, Error };

ValuedFlagResult handleSimValuedFlag(const std::string &arg,
                                     const std::string &val,
                                     StandaloneAppConfig &app) {
  if (arg == "--max-cycles" || arg == "--reset-cycles") {
    uint64_t n = 0;
    if (!nsx::sim::parseSimUint64(val, n)) {
      std::cerr << "nsx-frontend-standalone: invalid " << arg << " '" << val
                << "'\n";
      return ValuedFlagResult::Error;
    }
    if (arg == "--max-cycles")
      app.simInv.maxCycles = n;
    else
      app.simInv.resetCycles = n;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--sim-stim") {
    app.simMode = true;
    app.fe.checkOnly = true;
    app.simStimPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--sim-wave") {
    if (!nsx::sim::detectSimWaveFormat(val, app.simInv.waveFmt)) {
      std::cerr << "nsx-frontend-standalone: --sim-wave '" << val
                << "' must end with .vcd or .json\n";
      return ValuedFlagResult::Error;
    }
    app.simMode = true;
    app.fe.checkOnly = true;
    app.simInv.wavePath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--sim-json") {
    app.simMode = true;
    app.fe.checkOnly = true;
    app.simInv.reportJsonPath = val;
    return ValuedFlagResult::Handled;
  }
  return ValuedFlagResult::Unhandled;
}

ValuedFlagResult handleVerifyValuedFlag(const std::string &arg,
                                        const std::string &val,
                                        StandaloneAppConfig &app) {
  if (arg == "--emit-smt2") {
    app.fe.usedEmitFlag = true;
    app.smt2OutPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--verify-json") {
    app.fe.usedEmitFlag = true;
    app.verifyMode = true;
    app.fe.checkOnly = true;
    app.verifyJsonOutPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--wave") {
    if (!nsx::verify::detectWaveformFormat(val, app.waveFmt)) {
      std::cerr << "nsx-frontend-standalone: --wave '" << val
                << "' must end with .vcd or .json\n";
      return ValuedFlagResult::Error;
    }
    app.fe.usedEmitFlag = true;
    app.verifyMode = true;
    app.fe.checkOnly = true;
    app.waveOutPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--bound") {
    char *endPtr = nullptr;
    long parsed = std::strtol(val.c_str(), &endPtr, 10);
    if (!endPtr || endPtr == val.c_str() || *endPtr != '\0' || parsed < 0 ||
        parsed > static_cast<long>(nsx::verify::kMaxSmtUnrollBound)) {
      std::cerr << "nsx-frontend-standalone: invalid --bound '" << val << "'\n";
      return ValuedFlagResult::Error;
    }
    app.smtBound = static_cast<unsigned>(parsed);
    return ValuedFlagResult::Handled;
  }
  return ValuedFlagResult::Unhandled;
}

bool handleValuedFlag(const std::string &arg, const std::string &val,
                      StandaloneAppConfig &app) {
  if (arg == "-I") {
    app.fe.ppOpts.includeDirs.push_back(val);
    return true;
  }
  if (arg == "-D") {
    addPreprocessorDefineSpec(app.fe.ppOpts, val);
    return true;
  }
  if (arg == "-U") {
    app.fe.ppOpts.undefs.push_back(val);
    return true;
  }
  if (arg == "--output") {
    app.outputPath = val;
    return true;
  }
  if (arg == "--emit-debug-map") {
    if (val.empty()) {
      std::cerr << "nsx-frontend-standalone: empty --emit-debug-map path\n";
      return false;
    }
    app.fe.usedEmitFlag = true;
    app.fe.usedOptOrDebugFlag = true;
    app.fe.config.emitDebugMapPath = val;
    return true;
  }
  if (arg == "--emit-core-ir") {
    app.fe.usedEmitFlag = true;
    app.coreIrOutPath = val;
    return true;
  }
  if (arg == "--emit-program-core-ir") {
    app.fe.usedEmitFlag = true;
    app.programIrOutPath = val;
    return true;
  }
  if (arg == "--diagnostics-json") {
    app.fe.usedEmitFlag = true;
    app.diagJsonOutPath = val;
    return true;
  }
  ValuedFlagResult vRes = handleVerifyValuedFlag(arg, val, app);
  if (vRes != ValuedFlagResult::Unhandled)
    return vRes == ValuedFlagResult::Handled;
  ValuedFlagResult sRes = handleSimValuedFlag(arg, val, app);
  if (sRes != ValuedFlagResult::Unhandled)
    return sRes == ValuedFlagResult::Handled;
  if (arg.rfind("--", 0) == 0 && isSettingKeyFlag(arg.substr(2))) {
    std::string err;
    if (!applyFrontendSetting(arg.substr(2), val, app.fe, err)) {
      std::cerr << "nsx-frontend-standalone: " << err << "\n";
      return false;
    }
    return true;
  }
  return false;
}

bool requiresNextArg(const std::string &arg) {
  if (arg == "-I" || arg == "-D" || arg == "-U" || arg == "--output" ||
      arg == "--emit-debug-map" || arg == "--emit-core-ir" ||
      arg == "--emit-program-core-ir" || arg == "--emit-smt2" ||
      arg == "--verify-json" || arg == "--wave" || arg == "--bound" ||
      arg == "--max-cycles" || arg == "--reset-cycles" ||
      arg == "--sim-stim" || arg == "--sim-wave" || arg == "--sim-json" ||
      arg == "--diagnostics-json") {
    return true;
  }
  return arg.rfind("--", 0) == 0 && isSettingKeyFlag(arg.substr(2));
}

bool handleFlagToggle(const std::string &arg, StandaloneAppConfig &app) {
  if (applyOptOrDebugFlag(arg, app.fe.config)) {
    app.fe.usedOptOrDebugFlag = true;
    return true;
  }
  if (arg == "--check") {
    app.fe.checkOnly = true;
    return true;
  }
  if (arg == "--lint") {
    app.lintMode = true;
    app.fe.checkOnly = true;
    app.fe.buildSemanticIndex = true;
    return true;
  }
  if (arg == "--deny-warnings") {
    app.denyWarnings = true;
    return true;
  }
  if (arg == "--format") {
    app.formatMode = true;
    return true;
  }
  if (arg == "-E") {
    app.preprocessMode = true;
    return true;
  }
  if (arg == "--verify") {
    app.verifyMode = true;
    app.fe.checkOnly = true;
    return true;
  }
  if (arg == "--prove") {
    app.verifyMode = true;
    app.proveMode = true;
    app.fe.checkOnly = true;
    return true;
  }
  if (arg == "--sim") {
    app.simMode = true;
    app.fe.checkOnly = true;
    return true;
  }
  return false;
}

bool parseOneStandaloneArg(int argc, char **argv, int &index,
                           StandaloneAppConfig &app) {
  std::string arg = argv[index];
  if (handleFlagToggle(arg, app) || handleAttachedPreprocessorFlag(arg, app))
    return true;
  if (arg.rfind("--compat=", 0) == 0) {
    std::string err;
    if (!applyFrontendSetting("compat", arg.substr(9), app.fe, err)) {
      std::cerr << "nsx-frontend-standalone: " << err << "\n";
      return false;
    }
    return true;
  }
  if (arg.rfind("--emit-debug-map=", 0) == 0)
    return handleValuedFlag("--emit-debug-map", arg.substr(17), app);
  if (isInvalidOptimizationFlag(arg)) {
    std::cerr << "nsx-frontend-standalone: invalid optimization level '" << arg
              << "' (expected -O0, -O1, or -O2)\n";
    return false;
  }
  if (requiresNextArg(arg)) {
    if (index + 1 >= argc) {
      std::cerr << "nsx-frontend-standalone: missing value for '" << arg
                << "'\n";
      return false;
    }
    return handleValuedFlag(arg, argv[++index], app);
  }
  if (!arg.empty() && arg[0] == '-') {
    std::cerr << "nsx-frontend-standalone: unknown flag '" << arg << "'\n";
    return false;
  }
  app.files.push_back(std::move(arg));
  return true;
}

bool standaloneHasOtherStdoutOutput(const StandaloneAppConfig &app) {
  return app.coreIrOutPath == "-" || app.programIrOutPath == "-" ||
         app.smt2OutPath == "-" ||
         (app.verifyMode &&
          (app.verifyJsonOutPath == "-" || app.waveOutPath == "-")) ||
         (app.simMode &&
          (app.simInv.wavePath == "-" || app.simInv.reportJsonPath == "-")) ||
         app.diagJsonOutPath == "-";
}

void addStandaloneFileOutput(std::vector<ArtifactPathEntry> &out,
                             const char *label, const std::string &path) {
  if (!path.empty() && path != "-")
    out.push_back(ArtifactPathEntry{label, path});
}

bool checkStandaloneDebugMapCollisions(
    const StandaloneAppConfig &app,
    const std::vector<std::string> &includedFiles) {
  const std::string &mapPath = app.fe.config.emitDebugMapPath;
  if (mapPath.empty() || mapPath == "-")
    return true;
  std::vector<ArtifactPathEntry> cands;
  for (const auto &inFile : app.files) {
    if (!inFile.empty())
      cands.push_back(ArtifactPathEntry{"input file", inFile});
  }
  for (const auto &incFile : includedFiles) {
    if (!incFile.empty())
      cands.push_back(ArtifactPathEntry{"included file", incFile});
  }
  addStandaloneFileOutput(cands, "--emit-core-ir output", app.coreIrOutPath);
  addStandaloneFileOutput(cands, "--emit-program-core-ir output",
                          app.programIrOutPath);
  addStandaloneFileOutput(cands, "--emit-smt2 output", app.smt2OutPath);
  if (app.verifyMode) {
    addStandaloneFileOutput(cands, "--verify-json output",
                            app.verifyJsonOutPath);
    addStandaloneFileOutput(cands, "--wave output", app.waveOutPath);
  }
  if (app.simMode) {
    addStandaloneFileOutput(cands, "--sim-wave output", app.simInv.wavePath);
    addStandaloneFileOutput(cands, "--sim-json output",
                            app.simInv.reportJsonPath);
  }
  addStandaloneFileOutput(cands, "--diagnostics-json output",
                          app.diagJsonOutPath);
  std::string err;
  if (!checkDebugMapNoPathCollisions(mapPath, cands, err)) {
    std::cerr << "nsx-frontend-standalone: " << err << "\n";
    return false;
  }
  return true;
}

bool validateStandaloneDistinctOutputs(const StandaloneAppConfig &app) {
  if (app.formatMode || app.preprocessMode)
    return true;
  const bool forbidSharedStdout = app.simMode || app.verifyMode;
  auto checkedDest = [forbidSharedStdout](const std::string &p) {
    return (!forbidSharedStdout && p == "-") ? std::string() : p;
  };
  std::string outConflictErr;
  std::vector<OutputDestinationSpec> outSpecs = {
      {"--emit-core-ir", checkedDest(app.coreIrOutPath), true},
      {"--emit-program-core-ir", checkedDest(app.programIrOutPath), true},
      {"--emit-smt2", checkedDest(app.smt2OutPath), true},
      {"--verify-json", checkedDest(app.verifyJsonOutPath), true},
      {"--wave", checkedDest(app.waveOutPath), true},
      {"--sim-wave", checkedDest(app.simInv.wavePath), true},
      {"--sim-json", checkedDest(app.simInv.reportJsonPath), true},
      {"--diagnostics-json", checkedDest(app.diagJsonOutPath), true},
  };
  if (!validateDistinctOutputPaths(outSpecs, outConflictErr)) {
    std::cerr << "nsx-frontend-standalone: " << outConflictErr << "\n";
    return false;
  }
  return true;
}

bool validateStandaloneCli(const StandaloneAppConfig &app) {
  if (app.files.empty()) {
    std::cerr << "nsx-frontend-standalone: expected at least one input file\n";
    return false;
  }
  if (app.preprocessMode && !app.fe.config.emitDebugMapPath.empty()) {
    std::cerr << "nsx-frontend-standalone: --emit-debug-map cannot be "
                 "combined with -E\n";
    return false;
  }
  if (app.formatMode && !app.fe.config.emitDebugMapPath.empty()) {
    std::cerr << "nsx-frontend-standalone: --emit-debug-map cannot be "
                 "combined with --format\n";
    return false;
  }
  if (app.fe.config.emitDebugMapPath == "-" &&
      standaloneHasOtherStdoutOutput(app)) {
    std::cerr << "nsx-frontend-standalone: --emit-debug-map '-' cannot share "
                 "stdout with another '-' output\n";
    return false;
  }
  if (!checkStandaloneDebugMapCollisions(app, {}))
    return false;
  return validateStandaloneDistinctOutputs(app);
}

bool parseStandaloneCli(int argc, char **argv, StandaloneAppConfig &app) {
  for (int i = 1; i < argc; ++i) {
    std::string_view sv = argv[i];
    if (sv == "--help" || sv == "-h") {
      app.showHelp = true;
      return true;
    }
    if (sv == "--version") {
      app.showVersion = true;
      return true;
    }
    if (!parseOneStandaloneArg(argc, argv, i, app))
      return false;
  }
  return validateStandaloneCli(app);
}

int executeFormatMode(const StandaloneAppConfig &app) {
  if (app.files.size() != 1) {
    std::cerr << "nsx-frontend-standalone: --format accepts a single file\n";
    return 1;
  }
  std::string raw;
  std::string err;
  if (!readTextFile(app.files.front(), raw, err)) {
    std::cerr << "nsx-frontend-standalone: " << err << "\n";
    return 1;
  }
  std::string formatted = formatNsxSource(raw);
  std::string dest = app.outputPath.empty() ? "-" : app.outputPath;
  return emitDestination(dest, formatted) ? 0 : 1;
}

int executePreprocessMode(const StandaloneAppConfig &app) {
  DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  std::string bundle;
  std::string ioErr;
  if (!preprocessFilesToBundle(app.files, app.fe.ppOpts, diag, reqIds, bundle,
                               ioErr)) {
    std::cerr << "nsx-frontend-standalone: " << ioErr << "\n";
    return 1;
  }
  if (diag.hasError) {
    (void)reportDiagnostics(diag, app.diagJsonOutPath);
    return 1;
  }
  std::string dest = app.outputPath.empty() ? "-" : app.outputPath;
  return emitDestination(dest, bundle) ? 0 : 1;
}

bool hasWarningDiag(const DiagnosticEngine &diag) {
  return std::any_of(diag.diags.begin(), diag.diags.end(),
                     [](const Diagnostic &d) {
                       return d.severity == DiagnosticSeverity::Warning;
                     });
}

int executeStandaloneVerify(const StandaloneAppConfig &app,
                            FrontendCompileResult &res) {
  if (res.selectedModule == nullptr) {
    std::cerr << "nsx-frontend-standalone: no target module available for "
                 "verification\n";
    (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
    return 1;
  }
  nsx::verify::VerifyOptions vOpts;
  vOpts.bound = app.smtBound;
  vOpts.prove = app.proveMode;
  vOpts.emitSmt2 = !app.smt2OutPath.empty();
  auto vRes = nsx::verify::verifyCoreModule(*res.selectedModule, vOpts);
  for (const auto &vd : vRes.diagnostics)
    res.diag.diags.push_back(vd);
  bool diagOk = reportDiagnostics(res.diag, app.diagJsonOutPath);
  if (!app.smt2OutPath.empty() && !emitDestination(app.smt2OutPath, vRes.smt2))
    return 1;
  if (!emitDestination(app.verifyJsonOutPath,
                       nsx::verify::verificationResultToJson(vRes))) {
    return 1;
  }
  if (!app.waveOutPath.empty()) {
    std::string waveErr;
    if (vRes.overallStatus == nsx::verify::OverallVerifyStatus::Violated) {
      std::string waveText;
      if (!nsx::verify::renderCounterexampleWaveform(vRes, app.waveFmt,
                                                     waveText, waveErr) ||
          !emitDestination(app.waveOutPath, waveText)) {
        return 1;
      }
    } else if (!nsx::verify::removeStaleWaveformFile(app.waveOutPath,
                                                     waveErr)) {
      std::cerr << "nsx-frontend-standalone: " << waveErr << "\n";
      return 1;
    }
  }
  std::cerr << nsx::verify::formatVerificationSummaryLine(
      "nsx-frontend-standalone", vRes);
  if (!diagOk || !vRes.passed())
    return 1;
  return (app.denyWarnings && hasWarningDiag(res.diag)) ? 1 : 0;
}

bool emitStandaloneSmt2(const StandaloneAppConfig &app,
                        const CoreModule *selectedMod) {
  if (app.smt2OutPath.empty())
    return true;
  if (selectedMod == nullptr) {
    std::cerr << "nsx-frontend-standalone: no target module available for "
                 "--emit-smt2\n";
    return false;
  }
  nsx::verify::SMTUnrollOptions smtOpts;
  smtOpts.bound = app.smtBound;
  std::string smt2Text;
  std::string smtErr;
  if (!nsx::verify::encodeModuleToSmtLib2(*selectedMod, smtOpts, smt2Text,
                                          smtErr)) {
    std::cerr << "nsx-frontend-standalone: " << smtErr << "\n";
    return false;
  }
  return emitDestination(app.smt2OutPath, smt2Text);
}

bool emitStandaloneDebugMap(const StandaloneAppConfig &app,
                            const FrontendCompileResult &res) {
  if (app.fe.config.emitDebugMapPath.empty())
    return true;
  if (res.selectedModule == nullptr) {
    std::cerr << "nsx-frontend-standalone: no target module available for "
                 "--emit-debug-map\n";
    return false;
  }
  return emitDestination(app.fe.config.emitDebugMapPath,
                         coreModuleToDebugMapJson(*res.selectedModule));
}

bool hasStandaloneStdoutPayload(const StandaloneAppConfig &app) {
  return app.fe.config.emitDebugMapPath == "-" ||
         app.coreIrOutPath == "-" || app.programIrOutPath == "-" ||
         app.smt2OutPath == "-" || app.verifyJsonOutPath == "-" ||
         app.waveOutPath == "-" || app.simInv.wavePath == "-" ||
         app.simInv.reportJsonPath == "-" || app.diagJsonOutPath == "-";
}

bool runStandaloneSim(StandaloneAppConfig &app,
                      const FrontendCompileResult &res) {
  if (res.selectedModule == nullptr) {
    std::cerr << "nsx-frontend-standalone: no target module for --sim\n";
    return false;
  }
  if (!app.simStimPath.empty()) {
    std::string ioErr;
    if (!readTextFile(app.simStimPath, app.simInv.stimulusText, ioErr)) {
      std::cerr << "nsx-frontend-standalone: " << ioErr << "\n";
      return false;
    }
    app.simInv.hasStimulus = true;
  }
  nsx::sim::SimCliOutputs simOut;
  std::string simErr;
  if (!nsx::sim::executeSimSession(*res.selectedModule, app.simInv, simOut,
                                   simErr)) {
    std::cerr << "nsx-frontend-standalone: " << simErr << "\n";
    return false;
  }
  if (!hasStandaloneStdoutPayload(app) && !simOut.result.stdoutText.empty()) {
    std::cout << simOut.result.stdoutText;
    std::cout.flush();
    if (!std::cout) {
      std::cerr << "nsx-frontend-standalone: failed writing to stdout\n";
      return false;
    }
  }
  for (const auto &w : simOut.result.warnings)
    std::cerr << w << "\n";
  for (const auto &e : simOut.result.errors)
    std::cerr << e << "\n";
  if (!emitDestination(app.simInv.wavePath, simOut.wavePayload) ||
      !emitDestination(app.simInv.reportJsonPath, simOut.reportJsonPayload)) {
    return false;
  }
  return simOut.result.passed();
}

int executeCompileMode(StandaloneAppConfig &app) {
  if (app.simMode && !app.fe.usedTargetFlag)
    app.fe.config.target = CompileTarget::Sim;
  FrontendCompileResult res;
  std::string ioErr;
  if (!compileFilesToCoreIR(app.files, app.fe, res, ioErr)) {
    std::cerr << "nsx-frontend-standalone: " << ioErr << "\n";
    return 1;
  }
  if (!checkStandaloneDebugMapCollisions(app, res.includedFiles))
    return 1;
  if (res.diag.hasError) {
    (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
    return 1;
  }
  if (app.lintMode)
    nsx::lint::runLintChecks(res.ast, res.index, res.program, res.diag);
  const bool debugMapOk = emitStandaloneDebugMap(app, res);
  if (res.selectedModule != nullptr &&
      !emitDestination(app.coreIrOutPath,
                       coreModuleToJson(*res.selectedModule))) {
    return 1;
  }
  if (!emitDestination(app.programIrOutPath, coreProgramToJson(res.program)))
    return 1;
  if (app.simMode && !runStandaloneSim(app, res)) {
    (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
    return 1;
  }
  if (app.verifyMode) {
    const int verifyRc = executeStandaloneVerify(app, res);
    return debugMapOk ? verifyRc : 1;
  }
  const bool smtOk = emitStandaloneSmt2(app, res.selectedModule);
  const bool diagOk = reportDiagnostics(res.diag, app.diagJsonOutPath);
  if (!debugMapOk || !smtOk || !diagOk)
    return 1;
  return (app.denyWarnings && hasWarningDiag(res.diag)) ? 1 : 0;
}

} // namespace

int main(int argc, char **argv) {
  StandaloneAppConfig app;
  app.fe.recordCliReqIds = true;
  if (!parseStandaloneCli(argc, argv, app))
    return 1;
  if (app.showHelp) {
    showStandaloneUsage();
    return 0;
  }
  if (app.showVersion) {
    std::cout << "nsx-frontend-standalone 0.1.0\n";
    return 0;
  }
  if (app.formatMode)
    return executeFormatMode(app);
  if (app.preprocessMode)
    return executePreprocessMode(app);
  return executeCompileMode(app);
}
