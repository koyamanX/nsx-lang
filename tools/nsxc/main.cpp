// SPDX-License-Identifier: Apache-2.0
#include "nsx/CodeGen/MLIRGen.h"
#include "nsx/CodeGen/TraceGen.h"
#include "nsx/Conversion/NSXToCIRCT/LowerNSXToCIRCT.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/DebugSVGen.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/NSLEmit.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Sema.h"
#include "nsx/Frontend/SemanticIndex.h"
#include "nsx/Frontend/StructuredIR.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"
#include "nsx/Verify/EquivCheck.h"
#include "nsx/Verify/SMTEncoder.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"
#include "nsx/Version.h"

#include "mlir/IR/AsmState.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OperationSupport.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/Pass.h" // IWYU pragma: keep
#include "mlir/Pass/PassManager.h"
#include "mlir/Support/LLVM.h" // IWYU pragma: keep
#include "mlir/Support/LogicalResult.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/LogicalResult.h" // IWYU pragma: keep
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm> // IWYU pragma: keep
#include <array>
#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace nsx::codegen;
using namespace nsx::driver;
using namespace nsx::fe;

namespace {

void printHelp() {
  std::cout
      << "Usage: nsxc [OPTIONS] FILE...\n\n"
      << "Options:\n"
      << "  --output FILE                Output SystemVerilog file path\n"
      << "  --check                      Run syntax and semantic checks only\n"
      << "  -E                           Run preprocessor only and emit preprocessed source\n"
      << "  -I DIR                       Add preprocessor include search directory\n"
      << "  -D NAME[=VALUE]              Define preprocessor macro (default VALUE: 1)\n"
      << "  -U NAME                      Undefine preprocessor macro\n"
      << "  --clock-edge rising|falling  Active clock edge (default: rising)\n"
      << "  --reset-polarity active-high|active-low  Reset polarity (default: active-high)\n"
      << "  --reset-mode async|sync      Reset mode (default: async)\n"
      << "  --clock-name NAME            Implicit clock port name (default: m_clock)\n"
      << "  --reset-name NAME            Implicit reset port name (default: p_reset)\n"
      << "  --top NAME                   Top module name for --emit-core-ir/--emit-trace\n"
      << "  --target synth|sim           Compilation target mode (default: synth)\n"
      << "  --compat strict|nsl          Language compatibility mode (default: strict)\n"
      << "  --edition 1.0|1.1            Language edition (default: 1.0)\n"
      << "  --emit-nsl FILE              Emit pure NSL source ('-' stdout)\n"
      << "  -O0, -O1, -O2                Optimization level (default: -O2)\n"
      << "  --debug                      Enable debug mode (sets -O0 and emits .debug.json)\n"
      << "  --emit-debug-map FILE        Emit debug symbol map JSON to FILE\n"
      << "  --emit-structured-ir FILE    Emit unflattened post-Sema StructuredIR JSON ('-' stdout)\n"
      << "  --emit-debug-sv-decl FILE    Emit -O0 1:1 debug SystemVerilog declarations ('-' stdout)\n"
      << "  --emit-debug-sv FILE         Emit -O0 1:1 debug behavioral SystemVerilog ('-' stdout)\n"
      << "  --emit-core-ir FILE          Emit finalized CoreIR JSON\n"
      << "  --emit-mlir FILE             Emit pre-lowering NSX MLIR\n"
      << "  --emit-hw-mlir FILE          Emit lowered CIRCT HW/Comb/Seq MLIR\n"
      << "  --emit-trace FILE            Emit requirement traceability JSON\n"
      << "  --emit-smt2 FILE             Emit QF_ABV SMT-LIB2 transition system\n"
      << "  --verify                     Run implicit safety BMC verification\n"
      << "  --prove                      Run unbounded k-induction proof\n"
      << "  --verify-json FILE           Emit verification report JSON\n"
      << "  --equiv-rhs FILE             Compare LHS against RHS NSX/NSL file (repeatable)\n"
      << "  --equiv-rhs-top NAME         Top module name for RHS equivalence target\n"
      << "  --equiv-rhs-compat strict|nsl  Compatibility mode for RHS target\n"
      << "  --equiv-rhs-edition 1.0|1.1  Language edition for RHS target\n"
      << "  --equiv-json FILE            Emit equivalence check report JSON\n"
      << "  --wave FILE                  Emit counterexample waveform (.vcd or .json)\n"
      << "  --bound K                    Unroll bound K for --emit-smt2/--verify (default: 20)\n"
      << "  --sim                        Run CoreIR 4-state cycle simulator (NSXSim)\n"
      << "  --max-cycles N               Max simulation cycles (default: 100000)\n"
      << "  --reset-cycles N             Initial active reset ticks for auto-sim (default: 1)\n"
      << "  --sim-stim FILE              Execute simulation stimulus script\n"
      << "  --sim-wave FILE              Emit simulation waveform (.vcd or .json)\n"
      << "  --sim-json FILE              Emit simulation report JSON\n"
      << "  --emit-semantic-index FILE   Emit SemanticIndex JSON\n"
      << "  --semantic-query LOC         Query SemanticIndex at FILE:LINE:COL\n"
      << "  --diagnostics-json FILE      Write diagnostics JSON array\n"
      << "  --firtool PATH               Path to firtool executable\n"
      << "  --help                       Show this help message\n"
      << "  --version                    Show version information\n";
}

#ifdef _WIN32
constexpr const char *kFirtoolExeName = "firtool.exe";
#else
constexpr const char *kFirtoolExeName = "firtool";
#endif

std::string findFirtool(const char *argv0, const std::string &overridePath) {
  if (!overridePath.empty())
    return overridePath;
  void *mainAddr = reinterpret_cast<void *>(&findFirtool);
  std::string selfExe = llvm::sys::fs::getMainExecutable(argv0, mainAddr);
  if (!selfExe.empty()) {
    std::filesystem::path sibling =
        std::filesystem::path(selfExe).parent_path() / kFirtoolExeName;
    if (llvm::sys::fs::can_execute(sibling.string()))
      return sibling.string();
  }
  if (selfExe.empty() && argv0) {
    std::filesystem::path argvPath(argv0);
    if (argvPath.has_parent_path()) {
      std::error_code ec;
      std::filesystem::path argvSibling =
          std::filesystem::weakly_canonical(argvPath, ec).parent_path() /
          kFirtoolExeName;
      if (!ec && llvm::sys::fs::can_execute(argvSibling.string()))
        return argvSibling.string();
    }
  }
  if (auto found = llvm::sys::findProgramByName("firtool"))
    return *found;
#ifdef NSX_DEFAULT_FIRTOOL
  if (llvm::sys::fs::exists(NSX_DEFAULT_FIRTOOL))
    return NSX_DEFAULT_FIRTOOL;
#endif
  return "";
}

struct CliOptions {
  CompileConfig config;
  PreprocessorOptions ppOpts;
  std::string outputPath;
  bool hasOutputFlag = false;
  bool checkOnly = false;
  bool preprocessOnly = false;
  bool usedClockResetFlag = false;
  bool usedResetPolarityFlag = false;
  bool usedCustomClkRstNames = false;
  bool usedTargetFlag = false;
  bool usedCompatFlag = false;
  bool usedEditionFlag = false;
  bool usedOptOrDebugFlag = false;
  bool hasExplicitDebugMapFlag = false;
  bool hasAutoDerivedDebugMap = false;
  bool usedTopFlag = false;
  bool usedEmitFlag = false;
  std::string topName;
  std::string emitNSLPath;
  std::string emitStructuredIRPath;
  std::string emitDebugSVDeclPath;
  std::string emitDebugSVPath;
  std::string emitCoreIRPath;
  std::string emitMLIRPath;
  std::string emitHWMLIRPath;
  std::string emitTracePath;
  std::string emitSmt2Path;
  std::string verifyJsonPath;
  std::string wavePath;
  nsx::verify::WaveformFormat waveFmt = nsx::verify::WaveformFormat::Vcd;
  unsigned smtBound = 20;
  bool explicitVerifyFlag = false;
  bool proveMode = false;
  bool hasRhsCompatOverride = false;
  CompatMode rhsCompatOverride = CompatMode::Strict;
  bool hasRhsEditionOverride = false;
  LanguageEdition rhsEditionOverride = LanguageEdition::V1_0;
  std::string equivRhsTop;
  std::string equivJsonPath;
  std::vector<std::string> equivRhsFiles;
  bool simMode = false;
  nsx::sim::SimCliInvocation simInv;
  std::string simStimPath;
  std::string emitSemanticIndexPath;
  std::vector<SemanticCursorQuery> semanticQueries;
  std::string diagJsonPath;
  std::string firtoolOverride;
  std::vector<std::string> inputFiles;

  bool isEquivMode() const { return !equivRhsFiles.empty(); }
  bool hasOrphanEquivFlag() const {
    return equivRhsFiles.empty() &&
           (!equivRhsTop.empty() || !equivJsonPath.empty() ||
            hasRhsCompatOverride || hasRhsEditionOverride);
  }
  bool hasAnyEquivFlag() const {
    return isEquivMode() || hasOrphanEquivFlag();
  }
  bool hasAnyVerifyFlag() const {
    return explicitVerifyFlag || proveMode || !verifyJsonPath.empty() ||
           !wavePath.empty();
  }
  bool isSafetyVerifyMode() const {
    return explicitVerifyFlag ||
           (!isEquivMode() && (proveMode || !wavePath.empty()));
  }
  bool skipsPrimarySvOutput() const {
    return checkOnly ||
           ((isSafetyVerifyMode() || isEquivMode() || simMode ||
             !emitNSLPath.empty()) &&
            !hasOutputFlag);
  }
  bool emitsPrimaryDebugSv() const {
    return config.optLevel == OptLevel::O0 &&
           !config.elaborateSpecializations && !preprocessOnly &&
           !skipsPrimarySvOutput();
  }
  bool hasStructuredArtifactFlag() const {
    return !emitStructuredIRPath.empty() || !emitDebugSVDeclPath.empty() ||
           !emitDebugSVPath.empty();
  }
  bool hasExtraSourceEmitFlag() const {
    return hasStructuredArtifactFlag() || !emitNSLPath.empty();
  }
  bool needsStructuredIR() const {
    return config.elaborateSpecializations || hasStructuredArtifactFlag() ||
           emitsPrimaryDebugSv();
  }
};

enum class ArgAction {
  Unhandled,
  Handled,
  ExitZero,
  ExitError,
};

enum class CliParseStatus {
  Continue,
  ExitSuccess,
  ExitFailure,
};

ArgAction toArgAction(bool ok) {
  return ok ? ArgAction::Handled : ArgAction::ExitError;
}

const char *consumeOptionArg(int argc, char **argv, int &index,
                             const std::string &opt) {
  if (index + 1 >= argc) {
    std::cerr << "nsxc: option '" << opt << "' requires an argument\n";
    return nullptr;
  }
  return argv[++index];
}

bool hasAttachedShortArg(const std::string &arg, const char *prefix2) {
  return arg.rfind(prefix2, 0) == 0 && arg.size() > 2;
}

bool applyClockEdge(const char *v, CompileConfig &config) {
  llvm::StringRef val(v);
  if (val == "rising") {
    config.clockEdge = ClockEdge::Rising;
    return true;
  }
  if (val == "falling") {
    config.clockEdge = ClockEdge::Falling;
    return true;
  }
  std::cerr << "nsxc: invalid --clock-edge '" << v << "'\n";
  return false;
}

bool applyResetPolarity(const char *v, CompileConfig &config) {
  llvm::StringRef val(v);
  if (val == "active-high") {
    config.resetPolarity = ResetPolarity::ActiveHigh;
    return true;
  }
  if (val == "active-low") {
    config.resetPolarity = ResetPolarity::ActiveLow;
    return true;
  }
  std::cerr << "nsxc: invalid --reset-polarity '" << v << "'\n";
  return false;
}

bool applyResetMode(const char *v, CompileConfig &config) {
  llvm::StringRef val(v);
  if (val == "async") {
    config.resetMode = ResetMode::Async;
    return true;
  }
  if (val == "sync") {
    config.resetMode = ResetMode::Sync;
    return true;
  }
  std::cerr << "nsxc: invalid --reset-mode '" << v << "'\n";
  return false;
}

bool applyTargetMode(const char *v, CompileConfig &config) {
  llvm::StringRef val(v);
  if (val == "synth") {
    config.target = CompileTarget::Synth;
    return true;
  }
  if (val == "sim") {
    config.target = CompileTarget::Sim;
    return true;
  }
  std::cerr << "nsxc: invalid --target '" << v << "'\n";
  return false;
}

bool applyCompatMode(llvm::StringRef val, CliOptions &opts) {
  if (val == "strict") {
    opts.config.compatMode = CompatMode::Strict;
    opts.ppOpts.compatMode = CompatMode::Strict;
    return true;
  }
  if (val == "nsl") {
    opts.config.compatMode = CompatMode::Nsl;
    opts.ppOpts.compatMode = CompatMode::Nsl;
    return true;
  }
  std::cerr << "nsxc: invalid --compat '" << val.str() << "'\n";
  return false;
}

bool applyEditionMode(llvm::StringRef val, CliOptions &opts) {
  if (val == "1.0" || val == "1.1") {
    LanguageEdition ed =
        (val == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
    opts.config.edition = ed;
    opts.ppOpts.edition = ed;
    return true;
  }
  std::cerr << "nsxc: invalid --edition '" << val.str()
            << "' (expected '1.0' or '1.1')\n";
  return false;
}

bool applyFileEditionSpec(llvm::StringRef spec, CliOptions &opts) {
  size_t eq = spec.rfind('=');
  if (eq == llvm::StringRef::npos || eq == 0U) {
    std::cerr << "nsxc: invalid --file-edition '" << spec.str()
              << "' (expected PATH=1.0|1.1)\n";
    return false;
  }
  llvm::StringRef pathPart = spec.substr(0, eq);
  llvm::StringRef edPart = spec.substr(eq + 1U);
  if (edPart != "1.0" && edPart != "1.1") {
    std::cerr << "nsxc: invalid --file-edition '" << spec.str()
              << "' (expected PATH=1.0|1.1)\n";
    return false;
  }
  opts.ppOpts.fileEditions[pathPart.str()] =
      (edPart == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
  return true;
}

bool applyFilePackageSpec(llvm::StringRef spec, CliOptions &opts) {
  size_t eq = spec.rfind('=');
  if (eq == llvm::StringRef::npos || eq == 0U || eq + 1U >= spec.size()) {
    std::cerr << "nsxc: invalid --file-package '" << spec.str()
              << "' (expected PATH=PKG)\n";
    return false;
  }
  llvm::StringRef pathPart = spec.substr(0, eq);
  llvm::StringRef pkgPart = spec.substr(eq + 1U);
  opts.ppOpts.filePackages[pathPart.str()] = pkgPart.str();
  return true;
}

bool applyPortIdentifier(const char *v, const char *flagName,
                         std::string &dest) {
  dest = v;
  if (!isValidNsxIdentifier(dest)) {
    std::cerr << "nsxc: invalid " << flagName << " identifier '" << v << "'\n";
    return false;
  }
  return true;
}

ArgAction assignEmitPathOption(int argc, char **argv, int &index,
                               const std::string &arg, CliOptions &opts,
                               std::string &dest) {
  opts.usedEmitFlag = true;
  const char *v = consumeOptionArg(argc, argv, index, arg);
  if (!v)
    return ArgAction::ExitError;
  dest = v;
  return ArgAction::Handled;
}

ArgAction parseGeneralOption(const std::string &arg, int argc, char **argv,
                             int &index, CliOptions &opts) {
  if (arg == "--help") {
    // @req CLI-2.0-010
    // @req CLI-3.0-003
    printHelp();
    return ArgAction::ExitZero;
  }
  if (arg == "--version") {
    // @req CLI-2.0-010
    std::cout << "nsxc " << nsx::getNsxVersionString() << "\n";
    return ArgAction::ExitZero;
  }
  if (arg == "--check") {
    // @req CLI-2.0-003
    opts.checkOnly = true;
    return ArgAction::Handled;
  }
  if (arg == "--output") {
    // @req CLI-2.0-002
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    opts.outputPath = v;
    opts.hasOutputFlag = true;
    return ArgAction::Handled;
  }
  if (arg == "--target") {
    // @req CLI-2.0-007
    opts.usedTargetFlag = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyTargetMode(v, opts.config));
  }
  if (arg == "--compat") {
    // @req CLI-2.0-011
    opts.usedCompatFlag = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyCompatMode(v, opts));
  }
  if (llvm::StringRef(arg).starts_with("--compat=")) {
    // @req CLI-2.0-011
    opts.usedCompatFlag = true;
    return toArgAction(applyCompatMode(llvm::StringRef(arg).substr(9), opts));
  }
  if (arg == "--edition") {
    // @req CLI-2.0-013
    opts.usedEditionFlag = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyEditionMode(v, opts));
  }
  if (llvm::StringRef(arg).starts_with("--edition=")) {
    // @req CLI-2.0-013
    opts.usedEditionFlag = true;
    return toArgAction(applyEditionMode(llvm::StringRef(arg).substr(10), opts));
  }
  if (arg == "--file-edition") {
    // @req CLI-1.1-005
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyFileEditionSpec(v, opts));
  }
  if (llvm::StringRef(arg).starts_with("--file-edition=")) {
    // @req CLI-1.1-005
    return toArgAction(
        applyFileEditionSpec(llvm::StringRef(arg).substr(15), opts));
  }
  if (arg == "--file-package") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyFilePackageSpec(v, opts));
  }
  if (llvm::StringRef(arg).starts_with("--file-package=")) {
    return toArgAction(
        applyFilePackageSpec(llvm::StringRef(arg).substr(15), opts));
  }
  if (arg == "--top") {
    // @req CLI-2.0-006
    opts.usedTopFlag = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    opts.topName = v;
    return ArgAction::Handled;
  }
  if (applyOptOrDebugFlag(arg, opts.config)) {
    // @req CLI-2.0-012
    opts.usedOptOrDebugFlag = true;
    return ArgAction::Handled;
  }
  if (isInvalidOptimizationFlag(arg)) {
    // @req CLI-3.0-002
    std::cerr << "nsxc: invalid optimization level '" << arg
              << "' (expected -O0, -O1, or -O2)\n";
    return ArgAction::ExitError;
  }
  return ArgAction::Unhandled;
}

ArgAction parsePreprocessorOption(const std::string &arg, int argc, char **argv,
                                  int &index, CliOptions &opts) {
  if (arg == "-E") {
    // @req CLI-2.0-004
    opts.preprocessOnly = true;
    return ArgAction::Handled;
  }
  if (arg == "-I") {
    // @req CLI-2.0-005
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    opts.ppOpts.includeDirs.emplace_back(v);
    return ArgAction::Handled;
  }
  if (hasAttachedShortArg(arg, "-I")) {
    opts.ppOpts.includeDirs.emplace_back(arg.substr(2));
    return ArgAction::Handled;
  }
  if (arg == "-D") {
    // @req CLI-2.0-005
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    addPreprocessorDefineSpec(opts.ppOpts, v);
    return ArgAction::Handled;
  }
  if (hasAttachedShortArg(arg, "-D")) {
    addPreprocessorDefineSpec(opts.ppOpts, arg.substr(2));
    return ArgAction::Handled;
  }
  if (arg == "-U") {
    // @req CLI-2.0-005
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    opts.ppOpts.undefs.emplace_back(v);
    return ArgAction::Handled;
  }
  if (hasAttachedShortArg(arg, "-U")) {
    opts.ppOpts.undefs.emplace_back(arg.substr(2));
    return ArgAction::Handled;
  }
  return ArgAction::Unhandled;
}

ArgAction parseClockResetOption(const std::string &arg, int argc, char **argv,
                                int &index, CliOptions &opts) {
  if (arg == "--clock-edge") {
    // @req CLI-2.0-008
    // @req NSX-6.1-013
    opts.usedClockResetFlag = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyClockEdge(v, opts.config));
  }
  if (arg == "--reset-polarity") {
    // @req CLI-2.0-008
    // @req NSX-6.1-006
    opts.usedClockResetFlag = true;
    opts.usedResetPolarityFlag = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyResetPolarity(v, opts.config));
  }
  if (arg == "--reset-mode") {
    // @req CLI-2.0-008
    opts.usedClockResetFlag = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyResetMode(v, opts.config));
  }
  if (arg == "--clock-name") {
    // @req CLI-2.0-008
    // @req NSX-6.1-003
    opts.usedClockResetFlag = true;
    opts.usedCustomClkRstNames = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(
        v && applyPortIdentifier(v, "--clock-name", opts.config.clockName));
  }
  if (arg == "--reset-name") {
    // @req CLI-2.0-008
    opts.usedClockResetFlag = true;
    opts.usedCustomClkRstNames = true;
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(
        v && applyPortIdentifier(v, "--reset-name", opts.config.resetName));
  }
  return ArgAction::Unhandled;
}

bool parseSemanticCursorQuery(const char *raw, SemanticCursorQuery &out) {
  std::string text(raw ? raw : "");
  size_t c2 = text.rfind(':');
  if (c2 == std::string::npos || c2 == 0)
    return false;
  size_t c1 = text.rfind(':', c2 - 1);
  if (c1 == std::string::npos || c1 == 0)
    return false;
  char *endLine = nullptr;
  char *endCol = nullptr;
  std::string lineStr = text.substr(c1 + 1, c2 - c1 - 1);
  std::string colStr = text.substr(c2 + 1);
  long ln = std::strtol(lineStr.c_str(), &endLine, 10);
  long col = std::strtol(colStr.c_str(), &endCol, 10);
  if (!endLine || *endLine != '\0' || !endCol || *endCol != '\0' || ln < 1 ||
      col < 1) {
    return false;
  }
  out.file = text.substr(0, c1);
  out.line = static_cast<int>(ln);
  out.column = static_cast<int>(col);
  return true;
}

std::string &selectNonEmptyEmitDest(llvm::StringRef flagSv, CliOptions &opts) {
  if (flagSv == "--emit-nsl")
    return opts.emitNSLPath;
  if (flagSv == "--emit-debug-map")
    return opts.config.emitDebugMapPath;
  if (flagSv == "--emit-debug-sv-decl")
    return opts.emitDebugSVDeclPath;
  if (flagSv == "--emit-debug-sv")
    return opts.emitDebugSVPath;
  return opts.emitStructuredIRPath;
}

ArgAction parseNonEmptyEmitFlag(const std::string &arg, int argc, char **argv,
                                int &index, const char *flagName,
                                CliOptions &opts) {
  llvm::StringRef flagSv(flagName);
  std::string &dest = selectNonEmptyEmitDest(flagSv, opts);
  auto markDebugIfNeeded = [&]() {
    if (flagSv == "--emit-debug-map") {
      opts.usedOptOrDebugFlag = true;
      opts.hasExplicitDebugMapFlag = true;
    }
  };
  if (arg == flagSv) {
    markDebugIfNeeded();
    ArgAction act = assignEmitPathOption(argc, argv, index, arg, opts, dest);
    if (act == ArgAction::Handled && dest.empty()) {
      std::cerr << "nsxc: option '" << flagName
                << "' requires a non-empty path\n";
      return ArgAction::ExitError;
    }
    return act;
  }
  std::string eqPrefix = std::string(flagName) + "=";
  if (llvm::StringRef(arg).starts_with(eqPrefix)) {
    std::string val = std::string(llvm::StringRef(arg).substr(eqPrefix.size()));
    if (val.empty()) {
      std::cerr << "nsxc: option '" << flagName
                << "' requires a non-empty path\n";
      return ArgAction::ExitError;
    }
    opts.usedEmitFlag = true;
    markDebugIfNeeded();
    dest = std::move(val);
    return ArgAction::Handled;
  }
  return ArgAction::Unhandled;
}

ArgAction parseEmitAndToolOption(const std::string &arg, int argc, char **argv,
                                 int &index, CliOptions &opts) {
  // @req CLI-2.0-009
  // @req CLI-2.0-012
  // @req CLI-2.0-014
  ArgAction act =
      parseNonEmptyEmitFlag(arg, argc, argv, index, "--emit-nsl", opts);
  if (act != ArgAction::Unhandled)
    return act;
  act =
      parseNonEmptyEmitFlag(arg, argc, argv, index, "--emit-debug-map", opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parseNonEmptyEmitFlag(arg, argc, argv, index, "--emit-structured-ir",
                              opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parseNonEmptyEmitFlag(arg, argc, argv, index, "--emit-debug-sv-decl",
                              opts);
  if (act != ArgAction::Unhandled)
    return act;
  act =
      parseNonEmptyEmitFlag(arg, argc, argv, index, "--emit-debug-sv", opts);
  if (act != ArgAction::Unhandled)
    return act;
  if (arg == "--emit-core-ir") {
    // @req CLI-2.0-009
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.emitCoreIRPath);
  }
  if (arg == "--emit-mlir") {
    // @req CLI-2.0-009
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.emitMLIRPath);
  }
  if (arg == "--emit-hw-mlir") {
    // @req CLI-2.0-009
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.emitHWMLIRPath);
  }
  if (arg == "--emit-trace") {
    // @req CLI-2.0-009
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.emitTracePath);
  }
  if (arg == "--emit-smt2") {
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.emitSmt2Path);
  }
  if (arg == "--emit-semantic-index") {
    // @req CLI-2.0-009
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.emitSemanticIndexPath);
  }
  if (arg == "--semantic-query") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    SemanticCursorQuery q;
    if (!parseSemanticCursorQuery(v, q)) {
      std::cerr << "nsxc: invalid --semantic-query '" << v
                << "' (expected FILE:LINE:COL)\n";
      return ArgAction::ExitError;
    }
    opts.semanticQueries.push_back(std::move(q));
    return ArgAction::Handled;
  }
  if (arg == "--diagnostics-json") {
    // @req CLI-2.0-009
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.diagJsonPath);
  }
  if (arg == "--firtool") {
    // @req CLI-2.0-009
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.firtoolOverride);
  }
  return ArgAction::Unhandled;
}

bool applyRhsCompatMode(llvm::StringRef val, CliOptions &opts) {
  if (val == "strict") {
    opts.hasRhsCompatOverride = true;
    opts.rhsCompatOverride = CompatMode::Strict;
    return true;
  }
  if (val == "nsl") {
    opts.hasRhsCompatOverride = true;
    opts.rhsCompatOverride = CompatMode::Nsl;
    return true;
  }
  std::cerr << "nsxc: invalid --equiv-rhs-compat '" << val.str() << "'\n";
  return false;
}

bool applyRhsEditionMode(llvm::StringRef val, CliOptions &opts) {
  if (val == "1.0" || val == "1.1") {
    opts.hasRhsEditionOverride = true;
    opts.rhsEditionOverride =
        (val == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
    return true;
  }
  std::cerr << "nsxc: invalid --equiv-rhs-edition '" << val.str() << "'\n";
  return false;
}

ArgAction parseEquivOption(const std::string &arg, int argc, char **argv,
                           int &index, CliOptions &opts) {
  if (arg == "--equiv-rhs" || arg == "--lec-rhs") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    opts.equivRhsFiles.emplace_back(v);
    return ArgAction::Handled;
  }
  if (arg == "--equiv-rhs-top") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    opts.equivRhsTop = v;
    return ArgAction::Handled;
  }
  if (arg == "--equiv-rhs-compat") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyRhsCompatMode(v, opts));
  }
  if (llvm::StringRef(arg).starts_with("--equiv-rhs-compat=")) {
    return toArgAction(
        applyRhsCompatMode(llvm::StringRef(arg).substr(19), opts));
  }
  if (arg == "--equiv-rhs-edition") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    return toArgAction(v && applyRhsEditionMode(v, opts));
  }
  if (llvm::StringRef(arg).starts_with("--equiv-rhs-edition=")) {
    return toArgAction(
        applyRhsEditionMode(llvm::StringRef(arg).substr(20), opts));
  }
  if (arg == "--equiv-json") {
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.equivJsonPath);
  }
  return ArgAction::Unhandled;
}

ArgAction parseVerifyOption(const std::string &arg, int argc, char **argv,
                            int &index, CliOptions &opts) {
  if (arg == "--verify") {
    opts.explicitVerifyFlag = true;
    return ArgAction::Handled;
  }
  if (arg == "--prove") {
    opts.proveMode = true;
    return ArgAction::Handled;
  }
  if (arg == "--verify-json") {
    opts.explicitVerifyFlag = true;
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.verifyJsonPath);
  }
  if (arg == "--wave") {
    ArgAction act =
        assignEmitPathOption(argc, argv, index, arg, opts, opts.wavePath);
    if (act != ArgAction::Handled)
      return act;
    if (!nsx::verify::detectWaveformFormat(opts.wavePath, opts.waveFmt)) {
      std::cerr << "nsxc: --wave '" << opts.wavePath
                << "' must end with .vcd or .json\n";
      return ArgAction::ExitError;
    }
    return ArgAction::Handled;
  }
  if (arg == "--bound") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    char *endB = nullptr;
    long bVal = std::strtol(v, &endB, 10);
    if (!endB || endB == v || *endB != '\0' || bVal < 0 ||
        bVal > static_cast<long>(nsx::verify::kMaxSmtUnrollBound)) {
      std::cerr << "nsxc: invalid --bound '" << v << "'\n";
      return ArgAction::ExitError;
    }
    opts.smtBound = static_cast<unsigned>(bVal);
    return ArgAction::Handled;
  }
  return ArgAction::Unhandled;
}

ArgAction parseSimOption(const std::string &arg, int argc, char **argv,
                         int &index, CliOptions &opts) {
  if (arg == "--sim") {
    opts.simMode = true;
    return ArgAction::Handled;
  }
  if (arg == "--max-cycles" || arg == "--reset-cycles") {
    const char *v = consumeOptionArg(argc, argv, index, arg);
    if (!v)
      return ArgAction::ExitError;
    uint64_t parsed = 0;
    if (!nsx::sim::parseSimUint64(v, parsed)) {
      std::cerr << "nsxc: invalid " << arg << " '" << v << "'\n";
      return ArgAction::ExitError;
    }
    if (arg == "--max-cycles")
      opts.simInv.maxCycles = parsed;
    else
      opts.simInv.resetCycles = parsed;
    return ArgAction::Handled;
  }
  if (arg == "--sim-stim") {
    opts.simMode = true;
    return assignEmitPathOption(argc, argv, index, arg, opts, opts.simStimPath);
  }
  if (arg == "--sim-wave") {
    opts.simMode = true;
    ArgAction act = assignEmitPathOption(argc, argv, index, arg, opts,
                                         opts.simInv.wavePath);
    if (act != ArgAction::Handled)
      return act;
    if (!nsx::sim::detectSimWaveFormat(opts.simInv.wavePath,
                                       opts.simInv.waveFmt)) {
      std::cerr << "nsxc: --sim-wave '" << opts.simInv.wavePath
                << "' must end with .vcd or .json\n";
      return ArgAction::ExitError;
    }
    return ArgAction::Handled;
  }
  if (arg == "--sim-json") {
    opts.simMode = true;
    return assignEmitPathOption(argc, argv, index, arg, opts,
                                opts.simInv.reportJsonPath);
  }
  return ArgAction::Unhandled;
}

ArgAction parseSingleArg(const std::string &arg, int argc, char **argv,
                         int &index, CliOptions &opts) {
  ArgAction act = parseGeneralOption(arg, argc, argv, index, opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parsePreprocessorOption(arg, argc, argv, index, opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parseClockResetOption(arg, argc, argv, index, opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parseEmitAndToolOption(arg, argc, argv, index, opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parseVerifyOption(arg, argc, argv, index, opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parseEquivOption(arg, argc, argv, index, opts);
  if (act != ArgAction::Unhandled)
    return act;
  act = parseSimOption(arg, argc, argv, index, opts);
  if (act != ArgAction::Unhandled)
    return act;
  if (!arg.empty() && arg[0] == '-') {
    // @req CLI-3.0-002
    std::cerr << "nsxc: unknown option '" << arg << "'\n";
    return ArgAction::ExitError;
  }
  opts.inputFiles.push_back(arg);
  return ArgAction::Handled;
}

bool skipSvSynthesis(const CliOptions &opts) {
  return opts.skipsPrimarySvOutput();
}

bool hasPrimaryArtifactEmission(const CliOptions &opts) {
  return !skipSvSynthesis(opts) || !opts.emitNSLPath.empty() ||
         !opts.emitMLIRPath.empty() || !opts.emitHWMLIRPath.empty() ||
         !opts.emitCoreIRPath.empty();
}

bool nsxcHasOtherStdoutOutput(const CliOptions &opts) {
  if (opts.emitNSLPath == "-" || opts.emitStructuredIRPath == "-" ||
      opts.emitDebugSVDeclPath == "-" || opts.emitDebugSVPath == "-") {
    return true;
  }
  if (opts.preprocessOnly && (!opts.hasOutputFlag || opts.outputPath.empty()))
    return true;
  if (opts.isEquivMode() &&
      (opts.equivJsonPath == "-" || opts.wavePath == "-")) {
    return true;
  }
  if (opts.simMode &&
      (opts.simInv.wavePath == "-" || opts.simInv.reportJsonPath == "-" ||
       opts.emitSmt2Path == "-")) {
    return true;
  }
  return opts.isSafetyVerifyMode() &&
         (opts.verifyJsonPath == "-" || opts.wavePath == "-" ||
          opts.emitSmt2Path == "-");
}

bool checkAutoDerivedDebugMapSafe(const CliOptions &opts) {
  if (!opts.hasAutoDerivedDebugMap || opts.config.emitDebugMapPath.empty())
    return true;
  std::string err;
  if (!checkAutoDerivedDebugMapDestination(opts.config.emitDebugMapPath, err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  return true;
}

std::vector<nsx::verify::OutputDestinationEntry>
collectActiveNsxcOutputs(const CliOptions &opts) {
  using nsx::verify::makeStdoutCapableDestination;
  using nsx::verify::OutputDestinationEntry;
  using nsx::verify::StdoutClaim;
  if (opts.preprocessOnly) {
    OutputDestinationEntry ppDest =
        opts.hasOutputFlag
            ? OutputDestinationEntry{"--output", opts.outputPath,
                                     StdoutClaim::None}
            : OutputDestinationEntry{"-E", std::string(),
                                     StdoutClaim::OnSuccessOnly};
    return {
        std::move(ppDest),
        {"--diagnostics-json", opts.diagJsonPath, StdoutClaim::None},
    };
  }
  OutputDestinationEntry smtDest =
      (opts.isSafetyVerifyMode() || opts.simMode)
          ? makeStdoutCapableDestination("--emit-smt2", opts.emitSmt2Path)
          : OutputDestinationEntry{"--emit-smt2", opts.emitSmt2Path,
                                   StdoutClaim::None};
  return {
      {"--output", skipSvSynthesis(opts) ? std::string() : opts.outputPath,
       StdoutClaim::None},
      makeStdoutCapableDestination("--emit-nsl", opts.emitNSLPath),
      makeStdoutCapableDestination("--emit-structured-ir",
                                   opts.emitStructuredIRPath),
      makeStdoutCapableDestination("--emit-debug-sv-decl",
                                   opts.emitDebugSVDeclPath),
      makeStdoutCapableDestination("--emit-debug-sv", opts.emitDebugSVPath),
      {"--emit-core-ir", opts.emitCoreIRPath, StdoutClaim::None},
      {"--emit-mlir", opts.emitMLIRPath, StdoutClaim::None},
      {"--emit-hw-mlir", opts.emitHWMLIRPath, StdoutClaim::None},
      {"--emit-trace", opts.emitTracePath, StdoutClaim::None},
      std::move(smtDest),
      {"--emit-semantic-index", opts.emitSemanticIndexPath, StdoutClaim::None},
      makeStdoutCapableDestination("--verify-json", opts.verifyJsonPath),
      makeStdoutCapableDestination("--equiv-json", opts.equivJsonPath),
      makeStdoutCapableDestination("--wave", opts.wavePath),
      makeStdoutCapableDestination("--sim-wave", opts.simInv.wavePath),
      makeStdoutCapableDestination("--sim-json", opts.simInv.reportJsonPath),
      {"--diagnostics-json", opts.diagJsonPath, StdoutClaim::None},
  };
}

std::vector<nsx::verify::InputSourceEntry>
collectNsxcInputSources(const CliOptions &opts) {
  std::vector<nsx::verify::InputSourceEntry> inputs;
  inputs.reserve(opts.inputFiles.size() + opts.equivRhsFiles.size() + 1U);
  for (const auto &f : opts.inputFiles)
    inputs.push_back({"input file", f});
  for (const auto &rf : opts.equivRhsFiles)
    inputs.push_back({"--equiv-rhs file", rf});
  if (!opts.simStimPath.empty())
    inputs.push_back({"--sim-stim file", opts.simStimPath});
  return inputs;
}

bool validateModeCombinations(const CliOptions &opts) {
  if (opts.preprocessOnly &&
      (opts.hasAnyEquivFlag() || opts.hasAnyVerifyFlag())) {
    const char *kind = opts.hasAnyEquivFlag() ? "equivalence checking options"
                                              : "verification options";
    std::cerr << "nsxc: -E cannot be combined with " << kind << "\n";
    return false;
  }
  if (opts.hasOrphanEquivFlag()) {
    std::cerr << "nsxc: --equiv-rhs is required for equivalence checking\n";
    return false;
  }
  if (opts.isEquivMode() && opts.explicitVerifyFlag && !opts.wavePath.empty()) {
    std::cerr << "nsxc: --wave cannot be combined with both --equiv-rhs and "
                 "--verify\n";
    return false;
  }
  return true;
}

void addNsxcFileCandidate(std::vector<ArtifactPathEntry> &out,
                          const char *label, const std::string &path) {
  if (!path.empty())
    out.push_back(ArtifactPathEntry{label, path});
}

void addNsxcStdoutAwareCandidate(std::vector<ArtifactPathEntry> &out,
                                 const char *label, const std::string &path) {
  if (!path.empty() && path != "-")
    out.push_back(ArtifactPathEntry{label, path});
}

struct NsxcDebugMapInputs {
  const std::vector<std::string> *incFiles = nullptr;
  const std::vector<std::string> *rhsIncFiles = nullptr;
  const std::vector<std::string> *readMemFiles = nullptr;
  const std::vector<std::string> *rhsReadMemFiles = nullptr;
};

void addNsxcFileCandidateList(const std::vector<std::string> *list,
                              const char *label,
                              std::vector<ArtifactPathEntry> &cands) {
  if (list == nullptr)
    return;
  for (const auto &item : *list)
    addNsxcFileCandidate(cands, label, item);
}

void appendNsxcInputCandidates(const CliOptions &opts,
                               const NsxcDebugMapInputs &extra,
                               std::vector<ArtifactPathEntry> &cands) {
  addNsxcFileCandidateList(&opts.inputFiles, "input file", cands);
  addNsxcFileCandidateList(&opts.equivRhsFiles, "--equiv-rhs file", cands);
  addNsxcFileCandidate(cands, "--sim-stim file", opts.simStimPath);
  addNsxcFileCandidateList(extra.incFiles, "included file", cands);
  addNsxcFileCandidateList(extra.rhsIncFiles, "--equiv-rhs included file",
                           cands);
  addNsxcFileCandidateList(extra.readMemFiles, "$readmemh/$readmemb file",
                           cands);
  addNsxcFileCandidateList(extra.rhsReadMemFiles,
                           "--equiv-rhs $readmemh/$readmemb file", cands);
}

bool checkNsxcDebugMapNoCollisions(const CliOptions &opts,
                                   const NsxcDebugMapInputs &extra = {}) {
  if (opts.config.emitDebugMapPath.empty() ||
      opts.config.emitDebugMapPath == "-") {
    return true;
  }
  std::vector<ArtifactPathEntry> cands;
  appendNsxcInputCandidates(opts, extra, cands);
  if (!skipSvSynthesis(opts) && !opts.preprocessOnly)
    addNsxcFileCandidate(cands, "SystemVerilog output", opts.outputPath);
  addNsxcStdoutAwareCandidate(cands, "--emit-nsl output", opts.emitNSLPath);
  addNsxcFileCandidate(cands, "--emit-core-ir output", opts.emitCoreIRPath);
  addNsxcStdoutAwareCandidate(cands, "--emit-structured-ir output",
                              opts.emitStructuredIRPath);
  addNsxcStdoutAwareCandidate(cands, "--emit-debug-sv-decl output",
                              opts.emitDebugSVDeclPath);
  addNsxcStdoutAwareCandidate(cands, "--emit-debug-sv output",
                              opts.emitDebugSVPath);
  addNsxcFileCandidate(cands, "--emit-mlir output", opts.emitMLIRPath);
  addNsxcFileCandidate(cands, "--emit-hw-mlir output", opts.emitHWMLIRPath);
  addNsxcFileCandidate(cands, "--emit-trace output", opts.emitTracePath);
  if (opts.isSafetyVerifyMode() || opts.simMode)
    addNsxcStdoutAwareCandidate(cands, "--emit-smt2 output", opts.emitSmt2Path);
  else
    addNsxcFileCandidate(cands, "--emit-smt2 output", opts.emitSmt2Path);
  if (opts.isEquivMode()) {
    addNsxcStdoutAwareCandidate(cands, "--equiv-json output",
                                opts.equivJsonPath);
    addNsxcStdoutAwareCandidate(cands, "--wave output", opts.wavePath);
  }
  if (opts.isSafetyVerifyMode()) {
    addNsxcStdoutAwareCandidate(cands, "--verify-json output",
                                opts.verifyJsonPath);
    addNsxcStdoutAwareCandidate(cands, "--wave output", opts.wavePath);
  }
  if (opts.simMode) {
    addNsxcStdoutAwareCandidate(cands, "--sim-wave output",
                                opts.simInv.wavePath);
    addNsxcStdoutAwareCandidate(cands, "--sim-json output",
                                opts.simInv.reportJsonPath);
  }
  addNsxcFileCandidate(cands, "--emit-semantic-index output",
                       opts.emitSemanticIndexPath);
  addNsxcFileCandidate(cands, "--diagnostics-json output", opts.diagJsonPath);
  std::string err;
  if (!checkDebugMapNoPathCollisions(opts.config.emitDebugMapPath, cands,
                                     err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  return true;
}

bool checkSingleNsxcArtifactPath(
    const char *label, const std::string &path,
    const std::vector<ArtifactPathEntry> &cands) {
  if (path.empty() || path == "-")
    return true;
  std::string err;
  if (!checkArtifactNoPathCollisions(label, path, cands, err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  return true;
}

bool checkNsxcStructuredIrNoCollisions(const CliOptions &opts,
                                       const NsxcDebugMapInputs &extra = {}) {
  if (!opts.hasExtraSourceEmitFlag())
    return true;
  std::vector<ArtifactPathEntry> cands;
  appendNsxcInputCandidates(opts, extra, cands);
  return checkSingleNsxcArtifactPath("--emit-nsl path", opts.emitNSLPath,
                                     cands) &&
         checkSingleNsxcArtifactPath("--emit-structured-ir path",
                                     opts.emitStructuredIRPath, cands) &&
         checkSingleNsxcArtifactPath("--emit-debug-sv-decl path",
                                     opts.emitDebugSVDeclPath, cands) &&
         checkSingleNsxcArtifactPath("--emit-debug-sv path",
                                     opts.emitDebugSVPath, cands);
}

bool finalizeSvAndDebugMapPaths(CliOptions &opts) {
  if (skipSvSynthesis(opts) || opts.preprocessOnly)
    return true;
  if (!opts.hasOutputFlag) {
    if (opts.inputFiles.size() > 1) {
      std::cerr << "nsxc: --output is required when compiling multiple files\n";
      return false;
    }
    llvm::SmallString<128> outBuf(opts.inputFiles[0]);
    llvm::sys::path::replace_extension(outBuf, ".sv");
    opts.outputPath = std::string(outBuf);
  }
  if (!opts.hasExplicitDebugMapFlag && opts.config.debugMode) {
    // @req CLI-2.0-012
    opts.config.emitDebugMapPath =
        defaultDebugMapPathForOutput(opts.outputPath);
    opts.hasAutoDerivedDebugMap = true;
  }
  return checkAutoDerivedDebugMapSafe(opts);
}
bool validateNsxcStructuredEmitDistinctness(const CliOptions &opts) {
  if (opts.preprocessOnly && !opts.emitNSLPath.empty()) {
    // @req CLI-2.0-014
    std::cerr << "nsxc: --emit-nsl cannot be combined with -E\n";
    return false;
  }
  if (opts.preprocessOnly && !opts.emitStructuredIRPath.empty()) {
    std::cerr << "nsxc: --emit-structured-ir cannot be combined with -E\n";
    return false;
  }
  if (opts.preprocessOnly && !opts.emitDebugSVDeclPath.empty()) {
    std::cerr << "nsxc: --emit-debug-sv-decl cannot be combined with -E\n";
    return false;
  }
  if (opts.preprocessOnly && !opts.emitDebugSVPath.empty()) {
    std::cerr << "nsxc: --emit-debug-sv cannot be combined with -E\n";
    return false;
  }
  return true;
}

bool validateAndFinalizeOptions(CliOptions &opts) {
  if (!validateModeCombinations(opts))
    return false;
  if (opts.simMode && !opts.usedTargetFlag &&
      !hasPrimaryArtifactEmission(opts)) {
    opts.config.target = CompileTarget::Sim;
  }
  if (opts.inputFiles.empty()) {
    std::cerr << "nsxc: no input files\n";
    return false;
  }
  if (opts.checkOnly && opts.hasOutputFlag) {
    std::cerr << "nsxc: --check cannot be combined with --output\n";
    return false;
  }
  if (opts.preprocessOnly && opts.hasExplicitDebugMapFlag) {
    // @req CLI-3.0-002
    std::cerr << "nsxc: --emit-debug-map cannot be combined with -E\n";
    return false;
  }
  if (!validateNsxcStructuredEmitDistinctness(opts))
    return false;
  if (!finalizeSvAndDebugMapPaths(opts))
    return false;
  if (opts.config.emitDebugMapPath == "-" && nsxcHasOtherStdoutOutput(opts)) {
    // @req CLI-3.0-002
    std::cerr << "nsxc: --emit-debug-map '-' cannot share stdout with another "
                 "'-' output\n";
    return false;
  }
  if (!checkNsxcDebugMapNoCollisions(opts, {}) ||
      !checkNsxcStructuredIrNoCollisions(opts, {}))
    return false;
  auto activeOutputs = collectActiveNsxcOutputs(opts);
  std::string outErr;
  if (!nsx::verify::validateDistinctOutputDestinations(activeOutputs, outErr) ||
      !nsx::verify::validateOutputsDoNotAliasInputs(
          activeOutputs, collectNsxcInputSources(opts), outErr)) {
    std::cerr << "nsxc: " << outErr << "\n";
    return false;
  }
  if (opts.hasExtraSourceEmitFlag()) {
    std::vector<OutputDestinationSpec> specs = {
        {"--emit-nsl", opts.emitNSLPath, true},
        {"--emit-structured-ir", opts.emitStructuredIRPath, true},
        {"--emit-debug-sv-decl", opts.emitDebugSVDeclPath, true},
        {"--emit-debug-sv", opts.emitDebugSVPath, true},
        {"--emit-debug-map", opts.config.emitDebugMapPath, true},
        {"--output", skipSvSynthesis(opts) ? std::string() : opts.outputPath,
         false},
        {"--emit-core-ir", opts.emitCoreIRPath, false},
        {"--emit-mlir", opts.emitMLIRPath, false},
        {"--emit-hw-mlir", opts.emitHWMLIRPath, false},
        {"--emit-trace", opts.emitTracePath, false},
        {"--emit-semantic-index", opts.emitSemanticIndexPath, false},
        {"--diagnostics-json", opts.diagJsonPath, false},
    };
    if (!validateDistinctOutputPaths(specs, outErr)) {
      std::cerr << "nsxc: " << outErr << "\n";
      return false;
    }
  }
  return true;
}

CliParseStatus parseCliArgs(int argc, char **argv, CliOptions &opts) {
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    ArgAction act = parseSingleArg(arg, argc, argv, i, opts);
    if (act == ArgAction::ExitZero)
      return CliParseStatus::ExitSuccess;
    if (act == ArgAction::ExitError)
      return CliParseStatus::ExitFailure;
  }
  if (const char *specEnv = std::getenv("NSX_ELABORATE_SPECIALIZATIONS")) {
    if (specEnv[0] == '1' && specEnv[1] == '\0')
      opts.config.elaborateSpecializations = true;
  }
  return validateAndFinalizeOptions(opts) ? CliParseStatus::Continue
                                          : CliParseStatus::ExitFailure;
}

FrontendCompileOptions makeDriverCompileOptions(const CliOptions &opts) {
  FrontendCompileOptions feOpts;
  feOpts.config = opts.config;
  feOpts.ppOpts = opts.ppOpts;
  feOpts.topName = opts.topName;
  feOpts.checkOnly = opts.checkOnly || !hasPrimaryArtifactEmission(opts);
  feOpts.buildStructuredIR = opts.needsStructuredIR();
  feOpts.recordCliReqIds = true;
  feOpts.usedClockResetFlag = opts.usedClockResetFlag;
  feOpts.usedResetPolarityFlag = opts.usedResetPolarityFlag;
  feOpts.usedCustomClkRstNames = opts.usedCustomClkRstNames;
  feOpts.usedTargetFlag = opts.usedTargetFlag;
  feOpts.usedCompatFlag = opts.usedCompatFlag;
  feOpts.usedEditionFlag = opts.usedEditionFlag;
  feOpts.usedOptOrDebugFlag = opts.usedOptOrDebugFlag;
  feOpts.usedEmitFlag = opts.usedEmitFlag;
  return feOpts;
}

void recordInitialReqIds(const CliOptions &opts,
                         std::vector<std::string> &reqIds) {
  recordFrontendCliReqIds(makeDriverCompileOptions(opts),
                          opts.inputFiles.size(), reqIds);
}

void flushDiagnostics(const DiagnosticEngine &diag,
                      const std::string &diagJsonPath) {
  // Harness compliance compilation & result collation:
  // @req NSX-6.4-001
  // @req NSX-6.4-002
  if (!diagJsonPath.empty()) {
    std::string err;
    if (!writeTextFile(diagJsonPath, diagnosticsToJson(diag.diags) + "\n", err))
      std::cerr << "nsxc: " << err << "\n";
  }
  // @req CLI-3.0-001
  const std::string emptySrc;
  std::unordered_map<std::string, std::string> sourceCache;
  for (const auto &d : diag.diags) {
    const std::string *srcPtr = &emptySrc;
    if (!d.loc.file.empty()) {
      auto it = sourceCache.find(d.loc.file);
      if (it == sourceCache.end()) {
        std::string text;
        std::string readErr;
        if (!readTextFile(d.loc.file, text, readErr))
          text.clear();
        it = sourceCache.emplace(d.loc.file, std::move(text)).first;
      }
      srcPtr = &it->second;
    }
    std::cerr << formatDiagnosticRich(d, *srcPtr);
  }
  if (diag.errorLimitReached) {
    std::cerr << "nsxc: error limit reached (" << diag.maxErrors
              << " errors), additional errors suppressed\n";
  }
}

bool verifyNsxcIncludedHeaders(const CliOptions &opts,
                               const std::vector<std::string> &includedFiles,
                               const char *label) {
  std::string outErr;
  if (!nsx::verify::validateOutputsDoNotAliasIncludedFiles(
          collectActiveNsxcOutputs(opts), includedFiles, label, outErr)) {
    std::cerr << "nsxc: " << outErr << "\n";
    return false;
  }
  return true;
}

int runPreprocessOnly(const CliOptions &opts, DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds) {
  PreprocessBundleOutput ppOut;
  if (!preprocessFilesToBundle(opts.inputFiles, opts.ppOpts, diag, reqIds,
                               ppOut)) {
    std::cerr << "nsxc: " << ppOut.ioError << "\n";
    return 1;
  }
  if (!verifyNsxcIncludedHeaders(opts, ppOut.includedFiles, "included file"))
    return 1;
  if (diag.hasError) {
    flushDiagnostics(diag, opts.diagJsonPath);
    return 1;
  }
  flushDiagnostics(diag, opts.diagJsonPath);
  if (opts.hasOutputFlag) {
    std::string err;
    if (!writeTextFile(opts.outputPath, ppOut.bundle, err)) {
      std::cerr << "nsxc: " << err << "\n";
      return 1;
    }
  } else {
    std::cout << ppOut.bundle;
  }
  return 0;
}

bool emitSemanticIndexIfRequested(const CliOptions &opts,
                                  const SemanticIndex &semIndex) {
  if (opts.emitSemanticIndexPath.empty())
    return true;
  std::string err;
  if (!writeTextFile(opts.emitSemanticIndexPath,
                     semanticIndexToJson(semIndex, opts.semanticQueries),
                     err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  return true;
}
bool emitCoreIRIfRequested(const CliOptions &opts,
                           const CoreModule *selectedMod) {
  if (opts.emitCoreIRPath.empty() || !selectedMod)
    return true;
  std::string err;
  if (!writeTextFile(opts.emitCoreIRPath, coreModuleToJson(*selectedMod),
                     err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  return true;
}

bool emitVerifyOutput(const std::string &dest, const std::string &payload) {
  if (dest.empty())
    return true;
  if (dest == "-") {
    std::cout << payload;
    std::cout.flush();
    return static_cast<bool>(std::cout);
  }
  std::string err;
  if (!writeTextFile(dest, payload, err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  return true;
}

bool emitDebugMapIfRequested(const CliOptions &opts,
                             const CoreModule *selectedMod,
                             const StructuredProgram &structuredProg,
                             const NsxcDebugMapInputs &extra) {
  // @req CLI-2.0-012
  if (opts.config.emitDebugMapPath.empty())
    return true;
  if (!selectedMod) {
    std::cerr << "nsxc: no target module available for --emit-debug-map\n";
    return false;
  }
  if (!checkNsxcDebugMapNoCollisions(opts, extra))
    return false;
  const bool hasDebugSvOutput = !opts.emitDebugSVPath.empty() ||
                                !opts.emitDebugSVDeclPath.empty() ||
                                opts.emitsPrimaryDebugSv();
  const bool includeBehavioralHelpers =
      !opts.emitDebugSVPath.empty() || opts.emitsPrimaryDebugSv();
  std::string payload =
      hasDebugSvOutput
          ? emitDebugSymbolMapJson(structuredProg, selectedMod, opts.config,
                                   includeBehavioralHelpers)
          : coreModuleToDebugMapJson(*selectedMod);
  if (opts.hasAutoDerivedDebugMap) {
    std::string err;
    if (!writeAutoDerivedDebugMapFile(opts.config.emitDebugMapPath, payload,
                                      err)) {
      std::cerr << "nsxc: " << err << "\n";
      return false;
    }
    return true;
  }
  return emitVerifyOutput(opts.config.emitDebugMapPath, payload);
}

nsx::verify::EquivCliRequest makeNsxcEquivRequest(const CliOptions &opts) {
  nsx::verify::EquivCliRequest req;
  req.toolName = "nsxc";
  req.rhsFe = makeDriverCompileOptions(opts);
  req.rhsFe.topName = opts.equivRhsTop;
  if (opts.hasRhsCompatOverride) {
    req.rhsFe.config.compatMode = opts.rhsCompatOverride;
    req.rhsFe.ppOpts.compatMode = opts.rhsCompatOverride;
  }
  if (opts.hasRhsEditionOverride) {
    req.rhsFe.config.edition = opts.rhsEditionOverride;
    req.rhsFe.ppOpts.edition = opts.rhsEditionOverride;
  }
  req.rhsFe.ppOpts.fileEditions.clear();
  req.rhsFe.ppOpts.filePackages.clear();
  req.rhsFe.ppOpts.defaultPackageName.clear();
  req.rhsFiles = opts.equivRhsFiles;
  req.lhsTopFallback = opts.topName;
  req.equivJsonPath = opts.equivJsonPath;
  req.wavePath = opts.wavePath;
  req.waveFmt = opts.waveFmt;
  req.equivOpts = {opts.smtBound, opts.proveMode};
  return req;
}

bool runVerifyStep(const CliOptions &opts, const CoreModule *selectedMod,
                   DiagnosticEngine &diag) {
  if (!selectedMod) {
    std::cerr << "nsxc: no target module available for verification\n";
    return false;
  }
  nsx::verify::VerifyOptions vOpts;
  vOpts.bound = opts.smtBound;
  vOpts.prove = opts.proveMode;
  vOpts.emitSmt2 = !opts.emitSmt2Path.empty();
  auto vRes = nsx::verify::verifyCoreModule(*selectedMod, vOpts);
  for (const auto &vd : vRes.diagnostics)
    diag.diags.push_back(vd);
  if (!opts.emitSmt2Path.empty() &&
      !emitVerifyOutput(opts.emitSmt2Path, vRes.smt2)) {
    return false;
  }
  if (!emitVerifyOutput(opts.verifyJsonPath,
                        nsx::verify::verificationResultToJson(vRes))) {
    return false;
  }
  if (!opts.wavePath.empty()) {
    std::string waveErr;
    if (vRes.overallStatus == nsx::verify::OverallVerifyStatus::Violated) {
      std::string waveText;
      if (!nsx::verify::renderCounterexampleWaveform(vRes, opts.waveFmt,
                                                     waveText, waveErr) ||
          !emitVerifyOutput(opts.wavePath, waveText)) {
        return false;
      }
    } else if (!nsx::verify::removeStaleWaveformFile(opts.wavePath, waveErr)) {
      std::cerr << "nsxc: " << waveErr << "\n";
      return false;
    }
  }
  std::cerr << nsx::verify::formatVerificationSummaryLine("nsxc", vRes);
  return vRes.passed();
}

bool runSimStep(CliOptions &opts, const CoreModule *selectedMod) {
  if (!selectedMod) {
    std::cerr << "nsxc: no target module available for simulation\n";
    return false;
  }
  if (!opts.simStimPath.empty()) {
    std::string readErr;
    if (!readTextFile(opts.simStimPath, opts.simInv.stimulusText, readErr)) {
      std::cerr << "nsxc: " << readErr << "\n";
      return false;
    }
    opts.simInv.hasStimulus = true;
  }
  nsx::sim::SimCliOutputs out;
  std::string err;
  if (!nsx::sim::executeSimSession(*selectedMod, opts.simInv, out, err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  bool hasStdoutPayload =
      (opts.config.emitDebugMapPath == "-" || opts.emitNSLPath == "-" ||
       opts.emitStructuredIRPath == "-" || opts.emitDebugSVDeclPath == "-" ||
       opts.emitDebugSVPath == "-" ||
       opts.simInv.reportJsonPath == "-" || opts.simInv.wavePath == "-" ||
       opts.equivJsonPath == "-" ||
       (opts.isSafetyVerifyMode() &&
        (opts.verifyJsonPath == "-" || opts.wavePath == "-")) ||
       opts.emitSmt2Path == "-");
  if (!hasStdoutPayload && !out.result.stdoutText.empty()) {
    std::cout << out.result.stdoutText;
    std::cout.flush();
    if (!std::cout) {
      std::cerr << "nsxc: failed writing to stdout\n";
      return false;
    }
  }
  for (const auto &warnLine : out.result.warnings)
    std::cerr << warnLine << "\n";
  for (const auto &errLine : out.result.errors)
    std::cerr << errLine << "\n";
  if (!emitVerifyOutput(opts.simInv.wavePath, out.wavePayload) ||
      !emitVerifyOutput(opts.simInv.reportJsonPath, out.reportJsonPayload)) {
    return false;
  }
  return out.result.passed();
}

bool executeRequestedSimulation(CliOptions &opts, const SourceUnitAST &ast,
                                const CoreModule *selectedMod,
                                DiagnosticEngine &diag) {
  if (opts.usedTargetFlag || opts.config.target == CompileTarget::Sim)
    return runSimStep(opts, selectedMod);

  CompileConfig simCfg = opts.config;
  simCfg.target = CompileTarget::Sim;
  DiagnosticEngine simDiag;
  std::vector<std::string> simReqs;
  CoreProgram simProg =
      elaborateAndCheck(ast, simCfg, simDiag, simReqs, nullptr);
  if (simDiag.hasError) {
    if (!diag.hasError) {
      for (const auto &d : simDiag.diags)
        diag.diags.push_back(d);
    }
    diag.hasError = true;
    return false;
  }
  const CoreModule *simMod = selectTargetCoreModule(simProg, opts.topName);
  return runSimStep(opts, simMod);
}

bool emitSmt2IfRequested(const CliOptions &opts,
                         const CoreModule *selectedMod) {
  if (opts.emitSmt2Path.empty())
    return true;
  if (!selectedMod) {
    std::cerr << "nsxc: no target module available for --emit-smt2\n";
    return false;
  }
  nsx::verify::SMTUnrollOptions smtOpts;
  smtOpts.bound = opts.smtBound;
  std::string smt2Text;
  std::string err;
  if (!nsx::verify::encodeModuleToSmtLib2(*selectedMod, smtOpts, smt2Text,
                                          err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  if (opts.isSafetyVerifyMode() || opts.simMode)
    return emitVerifyOutput(opts.emitSmt2Path, smt2Text);
  if (!writeTextFile(opts.emitSmt2Path, smt2Text, err)) {
    std::cerr << "nsxc: " << err << "\n";
    return false;
  }
  return true;
}

bool isCheckOnlyWithoutBackendEmissions(const CliOptions &opts) {
  return skipSvSynthesis(opts) && opts.emitMLIRPath.empty() &&
         opts.emitHWMLIRPath.empty() && opts.emitTracePath.empty();
}

mlir::OwningOpRef<mlir::ModuleOp>
generateAndLowerMLIR(const CliOptions &opts, const CoreProgram &prog,
                     mlir::MLIRContext &ctx,
                     std::vector<std::string> &reqIds) {
  auto modOp = generateNSXMLIR(ctx, prog, &reqIds);
  if (mlir::failed(mlir::verify(*modOp))) {
    std::cerr << "nsxc: internal error: generated NSX MLIR failed verification\n";
    return {};
  }

  if (!opts.emitMLIRPath.empty()) {
    std::string err;
    std::string mlirStr;
    llvm::raw_string_ostream rso(mlirStr);
    modOp->print(rso);
    if (!writeTextFile(opts.emitMLIRPath, rso.str(), err)) {
      std::cerr << "nsxc: " << err << "\n";
      return {};
    }
  }

  // @req NSX-0.1-007
  reqIds.emplace_back("NSX-0.1-007");
  mlir::PassManager pm(&ctx);
  pm.addPass(nsx::createLowerNSXToCIRCTPass());
  if (mlir::failed(pm.run(*modOp))) {
    std::cerr << "nsxc: failed lowering NSX MLIR to CIRCT\n";
    return {};
  }

  std::string hwMlirStr;
  {
    llvm::raw_string_ostream rso(hwMlirStr);
    modOp->print(rso);
  }
  if (!opts.emitHWMLIRPath.empty()) {
    std::string err;
    if (!writeTextFile(opts.emitHWMLIRPath, hwMlirStr, err)) {
      std::cerr << "nsxc: " << err << "\n";
      return {};
    }
  }
  return modOp;
}

void removeTempFileBestEffort(llvm::StringRef path) {
  std::error_code ec = llvm::sys::fs::remove(path);
  (void)ec;
}

bool emitSystemVerilogWithFirtool(const char *argv0, const CliOptions &opts,
                                  mlir::ModuleOp modOp,
                                  std::vector<std::string> &reqIds,
                                  std::string &svText) {
  // @req NSX-0.1-002
  reqIds.emplace_back("CLI-2.0-002");
  reqIds.emplace_back("NSX-0.1-002");
  std::string firtool = findFirtool(argv0, opts.firtoolOverride);
  if (firtool.empty()) {
    std::cerr << "nsxc: could not locate firtool executable\n";
    return false;
  }

  int tmpFd = -1;
  llvm::SmallString<128> tmpHwMlir;
  if (llvm::sys::fs::createTemporaryFile("nsxc_hw", "mlir", tmpFd, tmpHwMlir)) {
    std::cerr << "nsxc: failed creating temporary MLIR file\n";
    return false;
  }
  {
    // CIRCT's printModuleSignatureNew consults a default-constructed
    // OpPrintingFlags() rather than p.getPrinterFlags(), so enable global
    // --mlir-print-debuginfo before serializing HW MLIR for firtool.
    mlir::registerAsmPrinterCLOptions();
    static constexpr std::array<const char *, 2> clArgs = {
        "nsxc", "--mlir-print-debuginfo"};
    llvm::cl::ParseCommandLineOptions(static_cast<int>(clArgs.size()),
                                      clArgs.data(), "", &llvm::nulls());
    llvm::raw_fd_ostream outFd(tmpFd, /*shouldClose=*/true);
    modOp.print(outFd, mlir::OpPrintingFlags().enableDebugInfo());
  }

  int svFd = -1;
  llvm::SmallString<128> tmpSv;
  if (llvm::sys::fs::createTemporaryFile("nsxc_out", "sv", svFd, tmpSv)) {
    removeTempFileBestEffort(tmpHwMlir);
    std::cerr << "nsxc: failed creating temporary SV file\n";
    return false;
  }
  {
    llvm::raw_fd_ostream closeTmp(svFd, /*shouldClose=*/true);
  }

  std::string firErr;
  llvm::SmallVector<llvm::StringRef> args = {
      firtool,
      "--format=mlir",
      "--verilog",
      "--disable-all-randomization",
      "--lowering-options=disallowLocalVariables,disallowPackedArrays",
      tmpHwMlir,
      "-o",
      tmpSv,
  };
  int rc = llvm::sys::ExecuteAndWait(firtool, args, std::nullopt, {}, 0, 0,
                                     &firErr);
  removeTempFileBestEffort(tmpHwMlir);
  if (rc != 0) {
    removeTempFileBestEffort(tmpSv);
    std::cerr << "nsxc: firtool failed (exit " << rc << "): " << firErr
              << "\n";
    return false;
  }

  std::string readErr;
  if (!readTextFile(std::string(tmpSv), svText, readErr)) {
    removeTempFileBestEffort(tmpSv);
    std::cerr << "nsxc: " << readErr << "\n";
    return false;
  }
  removeTempFileBestEffort(tmpSv);
  if (opts.config.compatMode == CompatMode::Nsl)
    unescapeCompatSvKeywords(svText);

  std::string writeErr;
  if (!writeTextFile(opts.outputPath, svText, writeErr)) {
    std::cerr << "nsxc: " << writeErr << "\n";
    return false;
  }
  return true;
}

bool runOptimizedMlirCirctPipeline(const char *argv0, const CliOptions &opts,
                                   const CoreProgram &prog,
                                   std::vector<std::string> &reqIds,
                                   std::string &svText) {
  mlir::MLIRContext ctx;
  auto modOp = generateAndLowerMLIR(opts, prog, ctx, reqIds);
  if (!modOp)
    return false;
  return skipSvSynthesis(opts) ||
         emitSystemVerilogWithFirtool(argv0, opts, *modOp, reqIds, svText);
}

bool runUnoptimizedDebugSvPipeline(const CliOptions &opts,
                                   const CoreProgram &prog,
                                   const StructuredProgram &structuredProg,
                                   std::vector<std::string> &reqIds,
                                   std::string &svText) {
  // @req CLI-2.0-012
  if (!opts.emitMLIRPath.empty() || !opts.emitHWMLIRPath.empty()) {
    mlir::MLIRContext ctx;
    if (!generateAndLowerMLIR(opts, prog, ctx, reqIds))
      return false;
  }
  if (skipSvSynthesis(opts))
    return true;
  // @req NSX-0.1-002
  reqIds.emplace_back("CLI-2.0-002");
  reqIds.emplace_back("NSX-0.1-002");
  DebugSVOptions dbgOpts = makeDebugSVOptions(opts.config);
  dbgOpts.emitExternalStubs = false;
  if (!opts.topName.empty())
    dbgOpts.rootModule = opts.topName;
  svText = emitDebugSV(structuredProg, dbgOpts);
  std::string writeErr;
  if (!writeTextFile(opts.outputPath, svText, writeErr)) {
    std::cerr << "nsxc: " << writeErr << "\n";
    return false;
  }
  return true;
}

bool dispatchBackendCodegen(const char *argv0, const CliOptions &opts,
                            const CoreProgram &prog,
                            const StructuredProgram &structuredProg,
                            std::vector<std::string> &reqIds,
                            std::string &svText) {
  // @req CLI-2.0-012
  if (opts.emitsPrimaryDebugSv()) {
    return runUnoptimizedDebugSvPipeline(opts, prog, structuredProg, reqIds,
                                         svText);
  }
  return runOptimizedMlirCirctPipeline(argv0, opts, prog, reqIds, svText);
}

bool emitFinalTraceIfRequested(const CliOptions &opts,
                               const DiagnosticEngine &diag,
                               const CoreModule *selectedMod,
                               const std::string &svText,
                               std::vector<std::string> &reqIds) {
  if (!opts.diagJsonPath.empty() || !diag.diags.empty())
    reqIds.emplace_back("NSX-5.3-001");
  if (diag.diags.size() > 1) {
    reqIds.emplace_back("NSX-5.3-003");
    reqIds.emplace_back("NSX-5.3-029");
  }

  // Harness compatibility & verification protocol rules (trace / reference tool comparison):
  // Default reset sequence & cycle stimulus rules:
  // @req NSX-6.4-006
  // @req NSX-6.4-007
  // @req NSX-6.4-008
  // @req NSX-6.4-009
  // @req NSX-6.4-108
  // Reference-system comparison & version recording:
  // @req NSX-0.1-006
  // @req NSX-6.4-003
  // @req NSX-7.1-001
  // @req NSX-7.1-002
  // @req NSX-7.1-003
  // @req NSX-7.1-006
  // @req NSX-7.1-007
  // @req NSX-7.1-008
  // @req NSX-7.1-009
  if (!opts.emitTracePath.empty() && selectedMod) {
    // @req NSX-6.4-010
    // @req NSX-7.1-004
    // @req NSX-7.1-005
    reqIds.emplace_back("NSX-6.4-010");
    reqIds.emplace_back("NSX-7.1-004");
    reqIds.emplace_back("NSX-7.1-005");
    std::string err;
    if (!writeTextFile(opts.emitTracePath,
                       generateTraceJson(*selectedMod, opts.inputFiles,
                                         opts.outputPath, svText, reqIds),
                       err)) {
      std::cerr << "nsxc: " << err << "\n";
      return false;
    }
  }
  return true;
}

struct NsxcEquivState {
  nsx::verify::EquivCliRequest req;
  nsx::verify::PreparedEquivCliRhs preparedRhs;
};

struct NsxcPostElabInputs {
  const ParsedSourcesOutput &parsed;
  const CoreModule *selectedMod = nullptr;
  const StructuredProgram &structuredProg;
  const SemanticIndex &semIndex;
  const ReadMemSnapshotCache &readMemCache;
};

bool prepareNsxcEquivIfRequested(const CliOptions &opts,
                                 const NsxcPostElabInputs &in,
                                 NsxcEquivState &equivState,
                                 DiagnosticEngine &diag) {
  if (!opts.isEquivMode())
    return true;
  equivState.req = makeNsxcEquivRequest(opts);
  const bool rhsOk = nsx::verify::prepareEquivCliRhs(
      equivState.req, in.selectedMod, equivState.preparedRhs, diag);
  const auto &rhsInc = equivState.preparedRhs.rhsCompile.includedFiles;
  const auto &rhsMem = equivState.preparedRhs.rhsCompile.readMemFiles;
  auto lhsMem = collectExistingReadMemPaths(in.readMemCache);
  if (!verifyNsxcIncludedHeaders(opts, rhsInc, "--equiv-rhs included file") ||
      !checkNsxcDebugMapNoCollisions(
          opts, {&in.parsed.includedFiles, &rhsInc, &lhsMem, &rhsMem}) ||
      !checkNsxcStructuredIrNoCollisions(
          opts, {&in.parsed.includedFiles, &rhsInc, &lhsMem, &rhsMem})) {
    return false;
  }
  if (!rhsOk) {
    flushDiagnostics(diag, opts.diagJsonPath);
    return false;
  }
  return emitSemanticIndexIfRequested(opts, in.semIndex);
}

bool runFormalSteps(const CliOptions &opts, const CoreModule *selectedMod,
                    const nsx::verify::EquivCliRequest &equivReq,
                    const nsx::verify::PreparedEquivCliRhs &preparedRhs,
                    DiagnosticEngine &diag) {
  bool equivOk = true;
  if (opts.isEquivMode()) {
    auto eqOut = nsx::verify::executePreparedEquivCliFlow(
        equivReq, selectedMod, preparedRhs, diag);
    if (eqOut.hadFatalError) {
      flushDiagnostics(diag, opts.diagJsonPath);
      return false;
    }
    equivOk = eqOut.ok;
  }
  bool verifyOk = true;
  if (opts.isSafetyVerifyMode()) {
    verifyOk = runVerifyStep(opts, selectedMod, diag);
  } else if (equivOk && !emitSmt2IfRequested(opts, selectedMod)) {
    return false;
  }
  if (!equivOk || !verifyOk) {
    flushDiagnostics(diag, opts.diagJsonPath);
    return false;
  }
  return true;
}

bool verifyRhsIncludesBeforeEarlyFailure(
    const CliOptions &opts, const std::vector<std::string> &lhsIncFiles,
    const std::vector<std::string> &lhsReadMem) {
  if (!opts.isEquivMode())
    return true;
  auto rhsInc =
      nsx::verify::discoverEquivRhsIncludedFiles(makeNsxcEquivRequest(opts));
  return verifyNsxcIncludedHeaders(opts, rhsInc, "--equiv-rhs included file") &&
         checkNsxcDebugMapNoCollisions(
             opts, {&lhsIncFiles, &rhsInc, &lhsReadMem, nullptr}) &&
         checkNsxcStructuredIrNoCollisions(
             opts, {&lhsIncFiles, &rhsInc, &lhsReadMem, nullptr});
}

int handleNsxcLhsError(const CliOptions &opts,
                       const std::vector<std::string> &lhsIncFiles,
                       const std::vector<std::string> &lhsReadMem,
                       const SemanticIndex &semIndex,
                       const DiagnosticEngine &diag) {
  if (!verifyRhsIncludesBeforeEarlyFailure(opts, lhsIncFiles, lhsReadMem))
    return 1;
  if (opts.isEquivMode() && !emitSemanticIndexIfRequested(opts, semIndex))
    return 1;
  flushDiagnostics(diag, opts.diagJsonPath);
  return 1;
}

bool executeNsxcSimAndFormalSteps(CliOptions &opts,
                                  const NsxcPostElabInputs &in,
                                  NsxcEquivState &equivState,
                                  DiagnosticEngine &diag) {
  if (!opts.config.emitDebugMapPath.empty() && !in.selectedMod) {
    auto lhsMem = collectExistingReadMemPaths(in.readMemCache);
    if (!verifyRhsIncludesBeforeEarlyFailure(opts, in.parsed.includedFiles,
                                             lhsMem)) {
      return false;
    }
    std::cerr << "nsxc: no target module available for --emit-debug-map\n";
    flushDiagnostics(diag, opts.diagJsonPath);
    return false;
  }
  if (!prepareNsxcEquivIfRequested(opts, in, equivState, diag))
    return false;
  if (!opts.emitStructuredIRPath.empty() &&
      !emitVerifyOutput(opts.emitStructuredIRPath,
                        structuredProgramToJson(in.structuredProg))) {
    return false;
  }
  if (!emitCoreIRIfRequested(opts, in.selectedMod))
    return false;
  if (opts.simMode && !executeRequestedSimulation(opts, in.parsed.ast,
                                                  in.selectedMod, diag)) {
    flushDiagnostics(diag, opts.diagJsonPath);
    return false;
  }
  return runFormalSteps(opts, in.selectedMod, equivState.req,
                        equivState.preparedRhs, diag);
}

bool emitPostCodegenDebugArtifacts(const CliOptions &opts,
                                   const CoreModule *selectedMod,
                                   const StructuredProgram &structuredProg,
                                   const NsxcDebugMapInputs &extra) {
  // @req CLI-3.0-004
  if (!opts.emitDebugSVDeclPath.empty()) {
    if (!checkNsxcStructuredIrNoCollisions(opts, extra) ||
        !emitVerifyOutput(
            opts.emitDebugSVDeclPath,
            emitDebugSVDeclarations(structuredProg,
                                    makeDebugSVOptions(opts.config)))) {
      return false;
    }
  }
  if (!opts.emitDebugSVPath.empty()) {
    if (!checkNsxcStructuredIrNoCollisions(opts, extra) ||
        !emitVerifyOutput(
            opts.emitDebugSVPath,
            emitDebugSV(structuredProg, makeDebugSVOptions(opts.config)))) {
      return false;
    }
  }
  return emitDebugMapIfRequested(opts, selectedMod, structuredProg, extra);
}

bool checkNsxcArtifactCollisions(const CliOptions &opts,
                                 const NsxcDebugMapInputs &extra = {}) {
  return checkNsxcDebugMapNoCollisions(opts, extra) &&
         checkNsxcStructuredIrNoCollisions(opts, extra);
}

bool emitPureNslArtifactIfRequested(const SourceUnitAST &ast,
                                    const CliOptions &opts,
                                    const NsxcDebugMapInputs &mapInputs,
                                    DiagnosticEngine &diag,
                                    std::vector<std::string> &reqIds) {
  if (opts.emitNSLPath.empty())
    return true;
  // @req CLI-2.0-014
  reqIds.emplace_back("CLI-2.0-014");
  if (!checkNsxcStructuredIrNoCollisions(opts, mapInputs))
    return false;
  std::string nslText = lowerAndEmitPureNSL(ast, opts.config, diag, reqIds);
  if (diag.hasError) {
    flushDiagnostics(diag, opts.diagJsonPath);
    return false;
  }
  return emitVerifyOutput(opts.emitNSLPath, nslText);
}

} // namespace

int main(int argc, char **argv) {
  CliOptions opts;
  CliParseStatus parseStatus = parseCliArgs(argc, argv, opts);
  if (parseStatus == CliParseStatus::ExitSuccess)
    return 0;
  if (parseStatus == CliParseStatus::ExitFailure)
    return 1;

  DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  recordInitialReqIds(opts, reqIds);

  if (opts.preprocessOnly)
    return runPreprocessOnly(opts, diag, reqIds);

  ParsedSourcesOutput parsed;
  if (!parseSourceFiles(opts.inputFiles, opts.ppOpts, diag, reqIds, parsed)) {
    std::cerr << "nsxc: " << parsed.ioError << "\n";
    return 1;
  }
  if (!verifyNsxcIncludedHeaders(opts, parsed.includedFiles, "included file") ||
      !checkNsxcArtifactCollisions(
          opts, {&parsed.includedFiles, nullptr, nullptr, nullptr})) {
    return 1;
  }
  const SourceUnitAST &ast = parsed.ast;

  ReadMemSnapshotCache readMemCache;
  opts.config.readMemCache = &readMemCache;

  SemanticIndex semIndex;
  SemanticIndex *indexPtr =
      opts.emitSemanticIndexPath.empty() ? nullptr : &semIndex;
  FrontendCompileResult feRes;
  feRes.diag = std::move(diag);
  feRes.reqIds = std::move(reqIds);
  StructuredProgram *structPtr = nullptr;
  if (opts.needsStructuredIR()) {
    feRes.structuredProgram.topModule = opts.topName;
    structPtr = &feRes.structuredProgram;
  }
  if (!hasPreprocOrLexError(feRes.diag) || indexPtr != nullptr) {
    feRes.program = elaborateAndCheck(ast, opts.config, feRes.diag,
                                      feRes.reqIds, indexPtr, structPtr);
  }
  auto initialReadMem = collectExistingReadMemPaths(readMemCache);
  if (!checkNsxcArtifactCollisions(
          opts, {&parsed.includedFiles, nullptr, &initialReadMem, nullptr})) {
    return 1;
  }
  if (!opts.isEquivMode() && !emitSemanticIndexIfRequested(opts, semIndex))
    return 1;

  FrontendCompileOptions feOpts = makeDriverCompileOptions(opts);
  finalizeFrontendProgram(feOpts, opts.inputFiles.front(), ast.modules.size(),
                          feRes);
  diag = std::move(feRes.diag);
  reqIds = std::move(feRes.reqIds);
  CoreProgram prog = std::move(feRes.program);

  // @req CLI-3.0-004
  if (diag.hasError) {
    return handleNsxcLhsError(opts, parsed.includedFiles, initialReadMem,
                              semIndex, diag);
  }

  const CoreModule *selectedMod = selectTargetCoreModule(prog, opts.topName);
  if (opts.usedTopFlag || selectedMod)
    reqIds.emplace_back("CLI-2.0-006");

  NsxcEquivState equivState;
  const NsxcPostElabInputs postIn{parsed, selectedMod, feRes.structuredProgram,
                                  semIndex, readMemCache};
  if (!executeNsxcSimAndFormalSteps(opts, postIn, equivState, diag))
    return 1;

  const auto finalReadMem = collectExistingReadMemPaths(readMemCache);
  const auto &rhsComp = equivState.preparedRhs.rhsCompile;
  const NsxcDebugMapInputs mapInputs{
      &parsed.includedFiles, &rhsComp.includedFiles, &finalReadMem,
      &rhsComp.readMemFiles};
  if (!emitPureNslArtifactIfRequested(ast, opts, mapInputs, diag, reqIds))
    return 1;
  if (opts.checkOnly)
    reqIds.emplace_back("CLI-2.0-003");
  if (isCheckOnlyWithoutBackendEmissions(opts)) {
    const bool debugOk = emitPostCodegenDebugArtifacts(
        opts, selectedMod, feRes.structuredProgram, mapInputs);
    flushDiagnostics(diag, opts.diagJsonPath);
    return debugOk ? 0 : 1;
  }

  std::string svText;
  if (!dispatchBackendCodegen(argv[0], opts, prog, feRes.structuredProgram,
                              reqIds, svText)) {
    return 1;
  }
  const bool debugOk = emitPostCodegenDebugArtifacts(
      opts, selectedMod, feRes.structuredProgram, mapInputs);
  const bool traceOk =
      emitFinalTraceIfRequested(opts, diag, selectedMod, svText, reqIds);

  flushDiagnostics(diag, opts.diagJsonPath);
  return (debugOk && traceOk) ? 0 : 1;
}
