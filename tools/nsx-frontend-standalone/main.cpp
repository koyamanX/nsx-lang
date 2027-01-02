// SPDX-License-Identifier: Apache-2.0
#include "nsx/Diagram/Diagram.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/DebugSVGen.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/NSLEmit.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/StructuredIR.h"
#include "nsx/Lint/Lint.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"
#include "nsx/Verify/EquivCheck.h"
#include "nsx/Verify/SMTEncoder.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"
#include "nsx/Version.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem> // IWYU pragma: keep
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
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
  std::string nslOutPath;
  std::string coreIrOutPath;
  std::string programIrOutPath;
  std::string structuredIrOutPath;
  std::string debugSvDeclOutPath;
  std::string debugSvOutPath;
  std::string diagramOutPath;
  nsx::diagram::DiagramKind diagramKind = nsx::diagram::DiagramKind::Block;
  nsx::diagram::DiagramFormat diagramFormat = nsx::diagram::DiagramFormat::Json;
  bool hasExplicitDiagramFormat = false;
  bool usedDiagramSettingFlag = false;
  std::string smt2OutPath;
  std::string verifyJsonOutPath;
  std::string waveOutPath;
  nsx::verify::WaveformFormat waveFmt = nsx::verify::WaveformFormat::Vcd;
  unsigned smtBound = 20;
  bool explicitVerifyFlag = false;
  bool proveMode = false;
  bool hasRhsCompatOverride = false;
  CompatMode rhsCompatOverride = CompatMode::Strict;
  bool hasRhsEditionOverride = false;
  LanguageEdition rhsEditionOverride = LanguageEdition::V1_0;
  std::string equivRhsTop;
  std::string equivJsonOutPath;
  std::vector<std::string> equivRhsFiles;
  bool simMode = false;
  nsx::sim::SimCliInvocation simInv;
  std::string simStimPath;
  std::string diagJsonOutPath;
  std::vector<std::string> files;

  bool isEquivMode() const { return !equivRhsFiles.empty(); }
  bool hasOrphanEquivFlag() const {
    return equivRhsFiles.empty() &&
           (!equivRhsTop.empty() || !equivJsonOutPath.empty() ||
            hasRhsCompatOverride || hasRhsEditionOverride);
  }
  bool hasAnyEquivFlag() const {
    return isEquivMode() || hasOrphanEquivFlag();
  }
  bool hasAnyVerifyFlag() const {
    return explicitVerifyFlag || proveMode || !verifyJsonOutPath.empty() ||
           !waveOutPath.empty();
  }
  bool isSafetyVerifyMode() const {
    return explicitVerifyFlag ||
           (!isEquivMode() && (proveMode || !waveOutPath.empty()));
  }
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
      << "  --edition 1.0|1.1            Language edition (default: 1.0)\n"
      << "  --emit-nsl FILE              Write pure NSL source ('-' stdout)\n"
      << "  --emit-debug-map FILE        Write selected module debug map JSON ('-' stdout)\n"
      << "  --emit-structured-ir FILE    Write unflattened StructuredIR JSON ('-' stdout)\n"
      << "  --emit-debug-sv-decl FILE    Write -O0 1:1 debug SystemVerilog declarations ('-' stdout)\n"
      << "  --emit-debug-sv FILE         Write -O0 1:1 debug behavioral SystemVerilog ('-' stdout)\n"
      << "  --diagram-kind KIND          Diagram view: block (default), fsm, or flow\n"
      << "  --diagram-format FMT         Diagram format: json, svg, or mermaid\n"
      << "  --emit-diagram FILE          Write target module diagram ('-' stdout)\n"
      << "  --emit-core-ir FILE          Write selected module CoreIR JSON ('-' stdout)\n"
      << "  --emit-program-core-ir FILE  Write whole-program CoreIR JSON ('-' stdout)\n"
      << "  --emit-smt2 FILE             Write selected module QF_ABV SMT-LIB2 ('-' stdout)\n"
      << "  --verify                     Run implicit safety BMC verification\n"
      << "  --prove                      Run unbounded k-induction proof\n"
      << "  --verify-json FILE           Write verification report JSON ('-' stdout)\n"
      << "  --equiv-rhs FILE             Compare LHS against RHS NSX/NSL file (repeatable)\n"
      << "  --equiv-rhs-top NAME         Top module name for RHS equivalence target\n"
      << "  --equiv-rhs-compat MODE      Compatibility mode (strict|nsl) for RHS target\n"
      << "  --equiv-json FILE            Write equivalence report JSON ('-' stdout)\n"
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
         key == "target" || key == "compat" || key == "edition" ||
         key == "top" || key == "opt-level";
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

bool applyStandaloneRhsCompat(std::string_view val, StandaloneAppConfig &app) {
  if (val == "strict") {
    app.hasRhsCompatOverride = true;
    app.rhsCompatOverride = CompatMode::Strict;
    return true;
  }
  if (val == "nsl") {
    app.hasRhsCompatOverride = true;
    app.rhsCompatOverride = CompatMode::Nsl;
    return true;
  }
  std::cerr << "nsx-frontend-standalone: invalid --equiv-rhs-compat '" << val
            << "'\n";
  return false;
}

bool applyStandaloneRhsEdition(std::string_view val, StandaloneAppConfig &app) {
  if (val == "1.0" || val == "1.1") {
    app.hasRhsEditionOverride = true;
    app.rhsEditionOverride =
        (val == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
    return true;
  }
  std::cerr << "nsx-frontend-standalone: invalid --equiv-rhs-edition '" << val
            << "'\n";
  return false;
}

bool applyStandaloneFileEdition(std::string_view spec,
                                StandaloneAppConfig &app) {
  size_t eq = spec.rfind('=');
  if (eq == std::string_view::npos || eq == 0U) {
    std::cerr << "nsx-frontend-standalone: invalid --file-edition '" << spec
              << "' (expected PATH=1.0|1.1)\n";
    return false;
  }
  std::string_view pathPart = spec.substr(0, eq);
  std::string_view edPart = spec.substr(eq + 1U);
  if (edPart != "1.0" && edPart != "1.1") {
    std::cerr << "nsx-frontend-standalone: invalid --file-edition '" << spec
              << "' (expected PATH=1.0|1.1)\n";
    return false;
  }
  app.fe.ppOpts.fileEditions[std::string(pathPart)] =
      (edPart == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
  return true;
}

bool applyStandaloneFilePackage(std::string_view spec,
                                StandaloneAppConfig &app) {
  size_t eq = spec.rfind('=');
  if (eq == std::string_view::npos || eq == 0U || eq + 1U >= spec.size()) {
    std::cerr << "nsx-frontend-standalone: invalid --file-package '" << spec
              << "' (expected PATH=PKG)\n";
    return false;
  }
  std::string_view pathPart = spec.substr(0, eq);
  std::string_view pkgPart = spec.substr(eq + 1U);
  app.fe.ppOpts.filePackages[std::string(pathPart)] = std::string(pkgPart);
  return true;
}

bool handleEquivValuedFlag(const std::string &arg, const std::string &val,
                           StandaloneAppConfig &app) {
  if (arg == "--equiv-rhs" || arg == "--lec-rhs") {
    app.fe.checkOnly = true;
    app.equivRhsFiles.push_back(val);
    return true;
  }
  if (arg == "--equiv-rhs-top") {
    app.equivRhsTop = val;
    return true;
  }
  if (arg == "--equiv-json") {
    app.fe.usedEmitFlag = true;
    app.fe.checkOnly = true;
    app.equivJsonOutPath = val;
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
    app.explicitVerifyFlag = true;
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

ValuedFlagResult handleDiagramValuedFlag(const std::string &arg,
                                         const std::string &val,
                                         StandaloneAppConfig &app) {
  if (arg == "--diagram-kind") {
    if (!nsx::diagram::parseDiagramKind(val, app.diagramKind)) {
      std::cerr << "nsx-frontend-standalone: invalid --diagram-kind '" << val
                << "' (expected 'block', 'fsm', or 'flow')\n";
      return ValuedFlagResult::Error;
    }
    app.usedDiagramSettingFlag = true;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--diagram-format") {
    if (!nsx::diagram::parseDiagramFormat(val, app.diagramFormat)) {
      std::cerr << "nsx-frontend-standalone: invalid --diagram-format '" << val
                << "' (expected 'json', 'svg', or 'mermaid')\n";
      return ValuedFlagResult::Error;
    }
    app.hasExplicitDiagramFormat = true;
    app.usedDiagramSettingFlag = true;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--emit-diagram") {
    if (val.empty()) {
      std::cerr << "nsx-frontend-standalone: empty --emit-diagram path\n";
      return ValuedFlagResult::Error;
    }
    app.fe.usedEmitFlag = true;
    app.fe.buildStructuredIR = true;
    app.fe.checkOnly = true;
    app.diagramOutPath = val;
    return ValuedFlagResult::Handled;
  }
  return ValuedFlagResult::Unhandled;
}

ValuedFlagResult handleEmitValuedFlag(const std::string &arg,
                                      const std::string &val,
                                      StandaloneAppConfig &app) {
  if (arg == "--emit-nsl") {
    if (val.empty()) {
      std::cerr << "nsx-frontend-standalone: empty --emit-nsl path\n";
      return ValuedFlagResult::Error;
    }
    app.fe.usedEmitFlag = true;
    app.nslOutPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--emit-debug-map") {
    if (val.empty()) {
      std::cerr << "nsx-frontend-standalone: empty --emit-debug-map path\n";
      return ValuedFlagResult::Error;
    }
    app.fe.usedEmitFlag = true;
    app.fe.usedOptOrDebugFlag = true;
    app.fe.config.emitDebugMapPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--emit-structured-ir" || arg == "--emit-debug-sv-decl" ||
      arg == "--emit-debug-sv") {
    if (val.empty()) {
      std::cerr << "nsx-frontend-standalone: empty " << arg << " path\n";
      return ValuedFlagResult::Error;
    }
    app.fe.usedEmitFlag = true;
    app.fe.buildStructuredIR = true;
    if (arg == "--emit-structured-ir")
      app.structuredIrOutPath = val;
    else if (arg == "--emit-debug-sv-decl")
      app.debugSvDeclOutPath = val;
    else
      app.debugSvOutPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--emit-core-ir") {
    app.fe.usedEmitFlag = true;
    app.coreIrOutPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--emit-program-core-ir") {
    app.fe.usedEmitFlag = true;
    app.programIrOutPath = val;
    return ValuedFlagResult::Handled;
  }
  if (arg == "--diagnostics-json") {
    app.fe.usedEmitFlag = true;
    app.diagJsonOutPath = val;
    return ValuedFlagResult::Handled;
  }
  return ValuedFlagResult::Unhandled;
}

bool handleValuedFlag(const std::string &arg, const std::string &val,
                      StandaloneAppConfig &app) {
  ValuedFlagResult dRes = handleDiagramValuedFlag(arg, val, app);
  if (dRes != ValuedFlagResult::Unhandled)
    return dRes == ValuedFlagResult::Handled;
  if (handleEquivValuedFlag(arg, val, app))
    return true;
  if (arg == "--equiv-rhs-compat")
    return applyStandaloneRhsCompat(val, app);
  if (arg == "--equiv-rhs-edition")
    return applyStandaloneRhsEdition(val, app);
  if (arg == "--file-edition")
    return applyStandaloneFileEdition(val, app);
  if (arg == "--file-package")
    return applyStandaloneFilePackage(val, app);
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
  ValuedFlagResult eRes = handleEmitValuedFlag(arg, val, app);
  if (eRes != ValuedFlagResult::Unhandled)
    return eRes == ValuedFlagResult::Handled;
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
      arg == "--emit-nsl" || arg == "--file-edition" ||
      arg == "--file-package" ||
      arg == "--emit-debug-map" || arg == "--emit-structured-ir" ||
      arg == "--emit-debug-sv-decl" || arg == "--emit-debug-sv" ||
      arg == "--diagram-kind" ||
      arg == "--diagram-format" || arg == "--emit-diagram" ||
      arg == "--emit-core-ir" ||
      arg == "--emit-program-core-ir" || arg == "--emit-smt2" ||
      arg == "--verify-json" || arg == "--wave" || arg == "--bound" ||
      arg == "--max-cycles" || arg == "--reset-cycles" ||
      arg == "--sim-stim" || arg == "--sim-wave" || arg == "--sim-json" ||
      arg == "--diagnostics-json" || arg == "--equiv-rhs" ||
      arg == "--lec-rhs" || arg == "--equiv-rhs-top" ||
      arg == "--equiv-rhs-compat" || arg == "--equiv-rhs-edition" ||
      arg == "--equiv-json") {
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
    app.explicitVerifyFlag = true;
    app.fe.checkOnly = true;
    return true;
  }
  if (arg == "--prove") {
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

bool tryParseAttachedStandaloneOption(const std::string &arg,
                                      StandaloneAppConfig &app, bool &matched) {
  matched = true;
  if (arg.rfind("--equiv-rhs-compat=", 0) == 0)
    return applyStandaloneRhsCompat(arg.substr(19), app);
  if (arg.rfind("--equiv-rhs-edition=", 0) == 0)
    return applyStandaloneRhsEdition(arg.substr(20), app);
  if (arg.rfind("--file-edition=", 0) == 0)
    return applyStandaloneFileEdition(arg.substr(15), app);
  if (arg.rfind("--file-package=", 0) == 0)
    return applyStandaloneFilePackage(arg.substr(15), app);
  if (arg.rfind("--compat=", 0) == 0 || arg.rfind("--edition=", 0) == 0) {
    bool isCompat = (arg.rfind("--compat=", 0) == 0);
    std::string err;
    if (!applyFrontendSetting(isCompat ? "compat" : "edition",
                              arg.substr(isCompat ? 9 : 10), app.fe, err)) {
      std::cerr << "nsx-frontend-standalone: " << err << "\n";
      return false;
    }
    return true;
  }
  size_t eq = arg.find('=');
  if (eq != std::string::npos) {
    std::string key = arg.substr(0, eq);
    if (key == "--emit-nsl" || key == "--emit-debug-map" ||
        key == "--emit-structured-ir" || key == "--emit-debug-sv-decl" ||
        key == "--emit-debug-sv" || key == "--diagram-kind" ||
        key == "--diagram-format" || key == "--emit-diagram") {
      return handleValuedFlag(key, arg.substr(eq + 1U), app);
    }
  }
  matched = false;
  return true;
}

bool parseOneStandaloneArg(int argc, char **argv, int &index,
                           StandaloneAppConfig &app) {
  std::string arg = argv[index];
  if (handleFlagToggle(arg, app) || handleAttachedPreprocessorFlag(arg, app))
    return true;
  bool attachedMatched = false;
  if (!tryParseAttachedStandaloneOption(arg, app, attachedMatched))
    return false;
  if (attachedMatched)
    return true;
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
  return app.nslOutPath == "-" || app.coreIrOutPath == "-" ||
         app.programIrOutPath == "-" ||
         app.structuredIrOutPath == "-" || app.debugSvDeclOutPath == "-" ||
         app.debugSvOutPath == "-" ||
         app.diagramOutPath == "-" ||
         app.smt2OutPath == "-" ||
         (app.isEquivMode() &&
          (app.equivJsonOutPath == "-" || app.waveOutPath == "-")) ||
         (app.isSafetyVerifyMode() &&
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

struct StandaloneDebugMapInputs {
  const std::vector<std::string> *incFiles = nullptr;
  const std::vector<std::string> *rhsIncFiles = nullptr;
  const std::vector<std::string> *readMemFiles = nullptr;
  const std::vector<std::string> *rhsReadMemFiles = nullptr;
};

void appendCandidatePathList(const std::vector<std::string> *list,
                             const char *label,
                             std::vector<ArtifactPathEntry> &cands) {
  if (list == nullptr)
    return;
  for (const auto &item : *list) {
    if (!item.empty())
      cands.push_back(ArtifactPathEntry{label, item});
  }
}

void appendStandaloneInputCandidates(const StandaloneAppConfig &app,
                                     const StandaloneDebugMapInputs &extra,
                                     std::vector<ArtifactPathEntry> &cands) {
  appendCandidatePathList(&app.files, "input file", cands);
  appendCandidatePathList(&app.equivRhsFiles, "--equiv-rhs file", cands);
  if (!app.simStimPath.empty())
    cands.push_back(ArtifactPathEntry{"--sim-stim file", app.simStimPath});
  appendCandidatePathList(extra.incFiles, "included file", cands);
  appendCandidatePathList(extra.rhsIncFiles, "--equiv-rhs included file",
                          cands);
  appendCandidatePathList(extra.readMemFiles, "$readmemh/$readmemb file",
                          cands);
  appendCandidatePathList(extra.rhsReadMemFiles,
                          "--equiv-rhs $readmemh/$readmemb file", cands);
}

bool checkStandaloneDebugMapCollisions(
    const StandaloneAppConfig &app,
    const StandaloneDebugMapInputs &extra = {}) {
  const std::string &mapPath = app.fe.config.emitDebugMapPath;
  if (mapPath.empty() || mapPath == "-")
    return true;
  std::vector<ArtifactPathEntry> cands;
  appendStandaloneInputCandidates(app, extra, cands);
  addStandaloneFileOutput(cands, "--emit-nsl output", app.nslOutPath);
  addStandaloneFileOutput(cands, "--emit-core-ir output", app.coreIrOutPath);
  addStandaloneFileOutput(cands, "--emit-program-core-ir output",
                          app.programIrOutPath);
  addStandaloneFileOutput(cands, "--emit-structured-ir output",
                          app.structuredIrOutPath);
  addStandaloneFileOutput(cands, "--emit-debug-sv-decl output",
                          app.debugSvDeclOutPath);
  addStandaloneFileOutput(cands, "--emit-debug-sv output", app.debugSvOutPath);
  addStandaloneFileOutput(cands, "--emit-diagram output", app.diagramOutPath);
  addStandaloneFileOutput(cands, "--emit-smt2 output", app.smt2OutPath);
  if (app.isEquivMode()) {
    addStandaloneFileOutput(cands, "--equiv-json output", app.equivJsonOutPath);
    addStandaloneFileOutput(cands, "--wave output", app.waveOutPath);
  }
  if (app.isSafetyVerifyMode()) {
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

bool checkStandaloneArtifactPath(const char *label, const std::string &path,
                                 const std::vector<ArtifactPathEntry> &cands) {
  if (path.empty() || path == "-")
    return true;
  std::string err;
  if (!checkArtifactNoPathCollisions(label, path, cands, err)) {
    std::cerr << "nsx-frontend-standalone: " << err << "\n";
    return false;
  }
  return true;
}

bool checkStandaloneStructuredIrCollisions(
    const StandaloneAppConfig &app,
    const StandaloneDebugMapInputs &extra = {}) {
  if (app.nslOutPath.empty() && app.structuredIrOutPath.empty() &&
      app.debugSvDeclOutPath.empty() && app.debugSvOutPath.empty() &&
      app.diagramOutPath.empty()) {
    return true;
  }
  std::vector<ArtifactPathEntry> cands;
  appendStandaloneInputCandidates(app, extra, cands);
  return checkStandaloneArtifactPath("--emit-nsl path", app.nslOutPath,
                                     cands) &&
         checkStandaloneArtifactPath("--emit-structured-ir path",
                                     app.structuredIrOutPath, cands) &&
         checkStandaloneArtifactPath("--emit-debug-sv-decl path",
                                     app.debugSvDeclOutPath, cands) &&
         checkStandaloneArtifactPath("--emit-debug-sv path",
                                     app.debugSvOutPath, cands) &&
         checkStandaloneArtifactPath("--emit-diagram path", app.diagramOutPath,
                                     cands);
}

nsx::verify::OutputDestinationEntry
makeStandaloneDest(const char *label, const std::string &dest,
                   bool forbidSharedStdout) {
  if (dest == "-" && !forbidSharedStdout) {
    return {label, std::string(), nsx::verify::StdoutClaim::None,
            nsx::verify::StdoutClaim::None};
  }
  return nsx::verify::makeStdoutCapableDestination(label, dest);
}

std::vector<nsx::verify::OutputDestinationEntry>
collectActiveStandaloneOutputs(const StandaloneAppConfig &app) {
  using nsx::verify::makeStdoutCapableDestination;
  using nsx::verify::StdoutClaim;
  if (app.formatMode)
    return {};
  if (app.preprocessMode) {
    const std::string ppDest = app.outputPath.empty() ? "-" : app.outputPath;
    const std::string ppLabel = app.outputPath.empty() ? "-E" : "--output";
    return {
        makeStdoutCapableDestination(ppLabel, ppDest,
                                     StdoutClaim::OnSuccessOnly),
        makeStdoutCapableDestination("--diagnostics-json", app.diagJsonOutPath,
                                     StdoutClaim::OnErrorOnly),
    };
  }
  const bool forbidStdout =
      app.simMode || app.isSafetyVerifyMode() || app.isEquivMode() ||
      app.nslOutPath == "-" || app.structuredIrOutPath == "-" ||
      app.debugSvDeclOutPath == "-" ||
      app.debugSvOutPath == "-" || app.diagramOutPath == "-";
  return {
      makeStdoutCapableDestination("--emit-nsl", app.nslOutPath),
      makeStandaloneDest("--emit-core-ir", app.coreIrOutPath, forbidStdout),
      makeStandaloneDest("--emit-program-core-ir", app.programIrOutPath,
                         forbidStdout),
      makeStdoutCapableDestination("--emit-structured-ir",
                                   app.structuredIrOutPath),
      makeStdoutCapableDestination("--emit-debug-sv-decl",
                                   app.debugSvDeclOutPath),
      makeStdoutCapableDestination("--emit-debug-sv", app.debugSvOutPath),
      makeStdoutCapableDestination("--emit-diagram", app.diagramOutPath),
      makeStandaloneDest("--emit-smt2", app.smt2OutPath, forbidStdout),
      makeStandaloneDest("--verify-json", app.verifyJsonOutPath, forbidStdout),
      makeStandaloneDest("--equiv-json", app.equivJsonOutPath, forbidStdout),
      makeStandaloneDest("--wave", app.waveOutPath, forbidStdout),
      makeStandaloneDest("--sim-wave", app.simInv.wavePath, forbidStdout),
      makeStandaloneDest("--sim-json", app.simInv.reportJsonPath, forbidStdout),
      makeStandaloneDest("--diagnostics-json", app.diagJsonOutPath,
                         forbidStdout),
  };
}

std::vector<nsx::verify::InputSourceEntry>
collectStandaloneInputSources(const StandaloneAppConfig &app) {
  if (app.formatMode)
    return {};
  std::vector<nsx::verify::InputSourceEntry> inputs;
  inputs.reserve(app.files.size() + app.equivRhsFiles.size() + 1U);
  for (const auto &f : app.files)
    inputs.push_back({"input file", f});
  for (const auto &rf : app.equivRhsFiles)
    inputs.push_back({"--equiv-rhs file", rf});
  if (!app.simStimPath.empty())
    inputs.push_back({"--sim-stim file", app.simStimPath});
  return inputs;
}

bool validateStandaloneModeFlags(const StandaloneAppConfig &app,
                                 std::string &errOut) {
  if (app.formatMode && app.preprocessMode) {
    errOut = "--format cannot be combined with -E";
    return false;
  }
  if ((app.formatMode || app.preprocessMode) &&
      (app.hasAnyEquivFlag() || app.hasAnyVerifyFlag())) {
    const std::string mode = app.formatMode ? "--format" : "-E";
    const char *kind = app.hasAnyEquivFlag() ? "equivalence checking options"
                                             : "verification options";
    errOut = mode + " cannot be combined with " + kind;
    return false;
  }
  if (app.hasOrphanEquivFlag()) {
    errOut = "--equiv-rhs is required for equivalence checking";
    return false;
  }
  if (app.isEquivMode() && app.explicitVerifyFlag && !app.waveOutPath.empty()) {
    errOut = "--wave cannot be combined with both --equiv-rhs and --verify";
    return false;
  }
  return true;
}

bool validateStandaloneDistinctOutputs(const StandaloneAppConfig &app) {
  auto activeOutputs = collectActiveStandaloneOutputs(app);
  std::string outErr;
  if (!nsx::verify::validateDistinctOutputDestinations(activeOutputs, outErr)) {
    std::cerr << "nsx-frontend-standalone: " << outErr << "\n";
    return false;
  }
  if (!app.preprocessMode &&
      !nsx::verify::validateOutputsDoNotAliasInputs(
          activeOutputs, collectStandaloneInputSources(app), outErr)) {
    std::cerr << "nsx-frontend-standalone: " << outErr << "\n";
    return false;
  }
  if (!app.nslOutPath.empty() || !app.structuredIrOutPath.empty() ||
      !app.debugSvDeclOutPath.empty() ||
      !app.debugSvOutPath.empty() || !app.diagramOutPath.empty()) {
    std::vector<OutputDestinationSpec> specs = {
        {"--emit-nsl", app.nslOutPath, true},
        {"--emit-structured-ir", app.structuredIrOutPath, true},
        {"--emit-debug-sv-decl", app.debugSvDeclOutPath, true},
        {"--emit-debug-sv", app.debugSvOutPath, true},
        {"--emit-diagram", app.diagramOutPath, true},
        {"--emit-debug-map", app.fe.config.emitDebugMapPath, true},
        {"--emit-core-ir", app.coreIrOutPath, true},
        {"--emit-program-core-ir", app.programIrOutPath, true},
        {"--emit-smt2", app.smt2OutPath, true},
        {"--diagnostics-json", app.diagJsonOutPath, true},
    };
    if (!validateDistinctOutputPaths(specs, outErr)) {
      std::cerr << "nsx-frontend-standalone: " << outErr << "\n";
      return false;
    }
  }
  return true;
}

bool validateStandaloneDiagramCli(const StandaloneAppConfig &app) {
  if (app.usedDiagramSettingFlag && app.diagramOutPath.empty()) {
    std::cerr << "nsx-frontend-standalone: --diagram-kind/--diagram-format "
                 "requires --emit-diagram\n";
    return false;
  }
  if (app.diagramOutPath.empty())
    return true;
  if (app.preprocessMode || app.formatMode) {
    std::cerr << "nsx-frontend-standalone: --emit-diagram cannot be combined "
                 "with "
              << (app.preprocessMode ? "-E" : "--format") << "\n";
    return false;
  }
  nsx::diagram::DiagramFormat resolvedFmt = nsx::diagram::DiagramFormat::Json;
  std::string fmtErr;
  if (!nsx::diagram::resolveDiagramOutputFormat(
          app.hasExplicitDiagramFormat, app.diagramFormat, app.diagramOutPath,
          resolvedFmt, fmtErr, "--diagram-format")) {
    std::cerr << "nsx-frontend-standalone: " << fmtErr << "\n";
    return false;
  }
  if (app.diagramOutPath != "-") {
    std::error_code ec;
    if (std::filesystem::is_directory(app.diagramOutPath, ec)) {
      std::cerr << "nsx-frontend-standalone: --emit-diagram path '"
                << app.diagramOutPath << "' is a directory\n";
      return false;
    }
  }
  return true;
}

bool validateStandaloneCli(const StandaloneAppConfig &app) {
  std::string modeErr;
  if (!validateStandaloneModeFlags(app, modeErr)) {
    std::cerr << "nsx-frontend-standalone: " << modeErr << "\n";
    return false;
  }
  if (!validateStandaloneDiagramCli(app))
    return false;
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
  if ((app.preprocessMode || app.formatMode) &&
      (!app.nslOutPath.empty() || !app.structuredIrOutPath.empty() ||
       !app.debugSvDeclOutPath.empty() || !app.debugSvOutPath.empty())) {
    const char *badFlag = "--emit-debug-sv";
    if (!app.nslOutPath.empty())
      badFlag = "--emit-nsl";
    else if (!app.structuredIrOutPath.empty())
      badFlag = "--emit-structured-ir";
    else if (!app.debugSvDeclOutPath.empty())
      badFlag = "--emit-debug-sv-decl";
    std::cerr << "nsx-frontend-standalone: " << badFlag
              << " cannot be combined with "
              << (app.preprocessMode ? "-E" : "--format") << "\n";
    return false;
  }
  if (app.fe.config.emitDebugMapPath == "-" &&
      standaloneHasOtherStdoutOutput(app)) {
    std::cerr << "nsx-frontend-standalone: --emit-debug-map '-' cannot share "
                 "stdout with another '-' output\n";
    return false;
  }
  if (!checkStandaloneDebugMapCollisions(app, {}) ||
      !checkStandaloneStructuredIrCollisions(app, {}))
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

bool verifyStandaloneIncludedHeaders(
    const StandaloneAppConfig &app,
    const std::vector<std::string> &includedFiles, const char *label) {
  std::string outErr;
  if (!nsx::verify::validateOutputsDoNotAliasIncludedFiles(
          collectActiveStandaloneOutputs(app), includedFiles, label, outErr)) {
    std::cerr << "nsx-frontend-standalone: " << outErr << "\n";
    return false;
  }
  return true;
}

nsx::verify::OutputDestinationEntry
selectStandalonePreprocessWriter(const StandaloneAppConfig &app,
                                 bool hasError) {
  if (hasError) {
    return nsx::verify::makeStdoutCapableDestination("--diagnostics-json",
                                                     app.diagJsonOutPath);
  }
  const std::string dest = app.outputPath.empty() ? "-" : app.outputPath;
  const char *label = app.outputPath.empty() ? "-E" : "--output";
  return nsx::verify::makeStdoutCapableDestination(label, dest);
}

int executePreprocessMode(const StandaloneAppConfig &app) {
  DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  PreprocessBundleOutput ppOut;
  if (!preprocessFilesToBundle(app.files, app.fe.ppOpts, diag, reqIds,
                               ppOut)) {
    std::cerr << "nsx-frontend-standalone: " << ppOut.ioError << "\n";
    return 1;
  }
  std::vector<nsx::verify::OutputDestinationEntry> selectedOutputs = {
      selectStandalonePreprocessWriter(app, diag.hasError),
  };
  std::string outErr;
  if (!nsx::verify::validateOutputsDoNotAliasInputs(
          selectedOutputs, collectStandaloneInputSources(app), outErr) ||
      !nsx::verify::validateOutputsDoNotAliasIncludedFiles(
          selectedOutputs, ppOut.includedFiles, "included file", outErr)) {
    std::cerr << "nsx-frontend-standalone: " << outErr << "\n";
    return 1;
  }
  if (diag.hasError) {
    (void)reportDiagnostics(diag, app.diagJsonOutPath);
    return 1;
  }
  std::string dest = app.outputPath.empty() ? "-" : app.outputPath;
  return emitDestination(dest, ppOut.bundle) ? 0 : 1;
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
  const bool hasDebugSvOutput =
      !app.debugSvOutPath.empty() || !app.debugSvDeclOutPath.empty();
  std::string payload =
      hasDebugSvOutput
          ? emitDebugSymbolMapJson(res.structuredProgram, res.selectedModule,
                                   app.fe.config, !app.debugSvOutPath.empty())
          : coreModuleToDebugMapJson(*res.selectedModule);
  return emitDestination(app.fe.config.emitDebugMapPath, payload);
}

nsx::verify::EquivCliRequest
makeStandaloneEquivRequest(const StandaloneAppConfig &app) {
  nsx::verify::EquivCliRequest req;
  req.toolName = "nsx-frontend-standalone";
  req.rhsFe = app.fe;
  req.rhsFe.topName = app.equivRhsTop;
  if (app.hasRhsCompatOverride) {
    req.rhsFe.config.compatMode = app.rhsCompatOverride;
    req.rhsFe.ppOpts.compatMode = app.rhsCompatOverride;
  }
  if (app.hasRhsEditionOverride) {
    req.rhsFe.config.edition = app.rhsEditionOverride;
    req.rhsFe.ppOpts.edition = app.rhsEditionOverride;
  }
  req.rhsFe.ppOpts.fileEditions.clear();
  req.rhsFe.ppOpts.filePackages.clear();
  req.rhsFe.ppOpts.defaultPackageName.clear();
  req.rhsFiles = app.equivRhsFiles;
  req.lhsTopFallback = app.fe.topName;
  req.equivJsonPath = app.equivJsonOutPath;
  req.wavePath = app.waveOutPath;
  req.waveFmt = app.waveFmt;
  req.equivOpts = {app.smtBound, app.proveMode};
  return req;
}

struct StandaloneEquivState {
  nsx::verify::EquivCliRequest req;
  nsx::verify::PreparedEquivCliRhs preparedRhs;
};

bool prepareStandaloneEquivIfRequested(const StandaloneAppConfig &app,
                                       FrontendCompileResult &res,
                                       StandaloneEquivState &equivState) {
  if (!app.isEquivMode())
    return true;
  equivState.req = makeStandaloneEquivRequest(app);
  const bool rhsOk = nsx::verify::prepareEquivCliRhs(
      equivState.req, res.selectedModule, equivState.preparedRhs, res.diag);
  if (!verifyStandaloneIncludedHeaders(
          app, equivState.preparedRhs.rhsCompile.includedFiles,
          "--equiv-rhs included file") ||
      !checkStandaloneDebugMapCollisions(
          app,
          {&res.includedFiles, &equivState.preparedRhs.rhsCompile.includedFiles,
           &res.readMemFiles,
           &equivState.preparedRhs.rhsCompile.readMemFiles}) ||
      !checkStandaloneStructuredIrCollisions(
          app,
          {&res.includedFiles, &equivState.preparedRhs.rhsCompile.includedFiles,
           &res.readMemFiles,
           &equivState.preparedRhs.rhsCompile.readMemFiles})) {
    return false;
  }
  if (!rhsOk) {
    (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
    return false;
  }
  return true;
}

bool hasStandaloneStdoutPayload(const StandaloneAppConfig &app) {
  return app.fe.config.emitDebugMapPath == "-" || app.nslOutPath == "-" ||
         app.structuredIrOutPath == "-" || app.debugSvDeclOutPath == "-" ||
         app.debugSvOutPath == "-" ||
         app.diagramOutPath == "-" ||
         app.coreIrOutPath == "-" || app.programIrOutPath == "-" ||
         app.smt2OutPath == "-" || app.verifyJsonOutPath == "-" ||
         app.equivJsonOutPath == "-" || app.waveOutPath == "-" ||
         app.simInv.wavePath == "-" || app.simInv.reportJsonPath == "-" ||
         app.diagJsonOutPath == "-";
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

int runStandaloneSimAndFormal(StandaloneAppConfig &app,
                              FrontendCompileResult &res,
                              const StandaloneEquivState &equivState,
                              bool debugMapOk) {
  if (app.simMode && !runStandaloneSim(app, res)) {
    (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
    return 1;
  }
  bool equivOk = true;
  if (app.isEquivMode()) {
    auto eqOut = nsx::verify::executePreparedEquivCliFlow(
        equivState.req, res.selectedModule, equivState.preparedRhs, res.diag);
    if (eqOut.hadFatalError) {
      (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
      return 1;
    }
    equivOk = eqOut.ok;
  }
  if (app.isSafetyVerifyMode()) {
    const int vRc = executeStandaloneVerify(app, res);
    return (vRc == 0 && equivOk && debugMapOk) ? 0 : 1;
  }
  if (!equivOk) {
    (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
    return 1;
  }
  const bool smtOk = emitStandaloneSmt2(app, res.selectedModule);
  const bool diagOk = reportDiagnostics(res.diag, app.diagJsonOutPath);
  if (!debugMapOk || !smtOk || !diagOk)
    return 1;
  return (app.denyWarnings && hasWarningDiag(res.diag)) ? 1 : 0;
}

bool handleStandaloneLhsError(const StandaloneAppConfig &app,
                              const FrontendCompileResult &res) {
  if (app.isEquivMode()) {
    auto rhsInc = nsx::verify::discoverEquivRhsIncludedFiles(
        makeStandaloneEquivRequest(app));
    if (!verifyStandaloneIncludedHeaders(app, rhsInc,
                                         "--equiv-rhs included file") ||
        !checkStandaloneDebugMapCollisions(
            app, {&res.includedFiles, &rhsInc, &res.readMemFiles, nullptr}) ||
        !checkStandaloneStructuredIrCollisions(
            app, {&res.includedFiles, &rhsInc, &res.readMemFiles, nullptr})) {
      return false;
    }
  }
  (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
  return true;
}

bool emitStandaloneDiagram(const StandaloneAppConfig &app,
                           const FrontendCompileResult &res) {
  if (app.diagramOutPath.empty())
    return true;
  nsx::diagram::DiagramFormat fmt = nsx::diagram::DiagramFormat::Json;
  std::string err;
  if (!nsx::diagram::resolveDiagramOutputFormat(
          app.hasExplicitDiagramFormat, app.diagramFormat, app.diagramOutPath,
          fmt, err, "--diagram-format")) {
    std::cerr << "nsx-frontend-standalone: " << err << "\n";
    return false;
  }
  nsx::diagram::DiagramGraph graph;
  if (!nsx::diagram::buildProgramDiagram(
          res.structuredProgram, app.fe.topName, app.diagramKind, graph, err)) {
    std::cerr << "nsx-frontend-standalone: " << err << "\n";
    return false;
  }
  return emitDestination(app.diagramOutPath,
                         nsx::diagram::renderDiagram(graph, fmt));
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
  if (!verifyStandaloneIncludedHeaders(app, res.includedFiles,
                                       "included file") ||
      !checkStandaloneDebugMapCollisions(
          app, {&res.includedFiles, nullptr, &res.readMemFiles, nullptr}) ||
      !checkStandaloneStructuredIrCollisions(
          app, {&res.includedFiles, nullptr, &res.readMemFiles, nullptr})) {
    return 1;
  }
  if (res.diag.hasError) {
    (void)handleStandaloneLhsError(app, res);
    return 1;
  }
  StandaloneEquivState equivState;
  if (!prepareStandaloneEquivIfRequested(app, res, equivState))
    return 1;
  if (app.lintMode)
    nsx::lint::runLintChecks(res.ast, res.index, res.program, res.diag);
  if (!app.nslOutPath.empty()) {
    std::string nslText =
        lowerAndEmitPureNSL(res.ast, app.fe.config, res.diag, res.reqIds);
    if (res.diag.hasError) {
      (void)reportDiagnostics(res.diag, app.diagJsonOutPath);
      return 1;
    }
    if (!emitDestination(app.nslOutPath, nslText))
      return 1;
  }
  const bool debugMapOk = emitStandaloneDebugMap(app, res);
  if (!app.structuredIrOutPath.empty() &&
      !emitDestination(app.structuredIrOutPath,
                       structuredProgramToJson(res.structuredProgram))) {
    return 1;
  }
  if (!app.debugSvDeclOutPath.empty() &&
      !emitDestination(
          app.debugSvDeclOutPath,
          emitDebugSVDeclarations(res.structuredProgram,
                                  makeDebugSVOptions(app.fe.config)))) {
    return 1;
  }
  if (!app.debugSvOutPath.empty() &&
      !emitDestination(app.debugSvOutPath,
                       emitDebugSV(res.structuredProgram,
                                   makeDebugSVOptions(app.fe.config)))) {
    return 1;
  }
  if (!emitStandaloneDiagram(app, res))
    return 1;
  if (res.selectedModule != nullptr &&
      !emitDestination(app.coreIrOutPath,
                       coreModuleToJson(*res.selectedModule))) {
    return 1;
  }
  if (!emitDestination(app.programIrOutPath, coreProgramToJson(res.program)))
    return 1;
  return runStandaloneSimAndFormal(app, res, equivState, debugMapOk);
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
    std::cout << "nsx-frontend-standalone " << nsx::getNsxVersionString()
              << "\n";
    return 0;
  }
  if (app.formatMode)
    return executeFormatMode(app);
  if (app.preprocessMode)
    return executePreprocessMode(app);
  return executeCompileMode(app);
}
