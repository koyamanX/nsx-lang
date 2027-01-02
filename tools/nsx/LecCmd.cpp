// SPDX-License-Identifier: Apache-2.0
#include "LecCmd.h"
#include "SimTestCmd.h"

#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Verify/CodegenEquiv.h"
#include "nsx/Verify/EquivCheck.h"
#include "nsx/Verify/Waveform.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Program.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef> // IWYU pragma: keep
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map> // IWYU pragma: keep
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace nsx::driver;
using namespace nsx::fe;

namespace nsx::cli {

namespace {

#ifdef _WIN32
constexpr const char *kNsxcExeName = "nsxc.exe";
constexpr const char *kNsxTvExeName = "nsx-tv.exe";
constexpr const char *kLakeExeName = "lake.exe";
constexpr char kPathListSep = ';';
#else
#include <stdlib.h> // NOLINT(modernize-deprecated-headers) // IWYU pragma: keep
constexpr const char *kNsxcExeName = "nsxc";
constexpr const char *kNsxTvExeName = "nsx-tv";
constexpr const char *kLakeExeName = "lake";
constexpr char kPathListSep = ':';
#endif

void setProcessEnvVar(const char *name, const std::string &val) {
#ifdef _WIN32
  (void)_putenv_s(name, val.c_str());
#else
  (void)::setenv(name, val.c_str(), 1);
#endif
}

struct ScopedTempDir {
  fs::path dir;

  ScopedTempDir() = default;
  ScopedTempDir(const ScopedTempDir &) = delete;
  ScopedTempDir &operator=(const ScopedTempDir &) = delete;

  bool create(std::string &errOut) {
    llvm::SmallString<128> created;
    std::error_code ec =
        llvm::sys::fs::createUniqueDirectory("nsx_lec_codegen", created);
    if (ec) {
      errOut = "failed creating temporary directory: " + ec.message();
      return false;
    }
    dir = fs::path(std::string(created.str()));
    return true;
  }

  ~ScopedTempDir() {
    if (!dir.empty()) {
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  }
};

struct ScopedPathPrepend {
  std::string origPath;
  bool active = false;

  ScopedPathPrepend() = default;
  ScopedPathPrepend(const ScopedPathPrepend &) = delete;
  ScopedPathPrepend &operator=(const ScopedPathPrepend &) = delete;

  void prepend(const fs::path &extraDir) {
    const char *cur = std::getenv("PATH");
    origPath = cur ? cur : "";
    std::string updated = extraDir.string();
    if (!origPath.empty()) {
      updated.push_back(kPathListSep);
      updated.append(origPath);
    }
    setProcessEnvVar("PATH", updated);
    active = true;
  }

  ~ScopedPathPrepend() {
    if (active)
      setProcessEnvVar("PATH", origPath);
  }
};

struct LecCmdConfig {
  bool codegenMode = false;
  bool jsonStdout = false;
  bool prove = false;
  bool usedProveFlag = false;
  bool usedBoundFlag = false;
  unsigned bound = 20;

  std::string topOverride;
  std::string rhsTopOverride;

  bool hasCompat = false;
  CompatMode compatMode = CompatMode::Strict;
  bool hasRhsCompat = false;
  CompatMode rhsCompatMode = CompatMode::Strict;
  bool hasEdition = false;
  LanguageEdition editionMode = LanguageEdition::V1_0;
  bool hasRhsEdition = false;
  LanguageEdition rhsEditionMode = LanguageEdition::V1_0;

  std::string wavePath;
  nsx::verify::WaveformFormat waveFmt = nsx::verify::WaveformFormat::Vcd;

  bool usedBackendFlag = false;
  std::string backend = "smt";
  std::string nsxTvOverride;
  std::string firtoolOverride;

  std::vector<std::string> optDebugFlags;
  std::vector<std::pair<std::string, std::string>> circuitFlags;
  std::vector<std::string> includeDirs;
  std::vector<std::string> defineSpecs;
  std::vector<std::string> positionalArgs;
};

bool hasNslExtension(std::string_view p) {
  if (p.size() < 4U)
    return false;
  std::string_view tail = p.substr(p.size() - 4U);
  return tail[0] == '.' &&
         std::tolower(static_cast<unsigned char>(tail[1])) == 'n' &&
         std::tolower(static_cast<unsigned char>(tail[2])) == 's' &&
         std::tolower(static_cast<unsigned char>(tail[3])) == 'l';
}

bool expandSourceBundleArg(const std::string &raw,
                           std::vector<std::string> &out) {
  if (raw.empty())
    return false;
  std::error_code ec;
  if (raw.find(',') == std::string::npos || fs::exists(fs::path(raw), ec)) {
    out.push_back(raw);
    return true;
  }
  size_t start = 0;
  while (start <= raw.size()) {
    size_t comma = raw.find(',', start);
    std::string part = (comma == std::string::npos)
                           ? raw.substr(start)
                           : raw.substr(start, comma - start);
    if (part.empty())
      return false;
    out.push_back(std::move(part));
    if (comma == std::string::npos)
      break;
    start = comma + 1U;
  }
  return true;
}

bool takeNextLecValue(const std::vector<std::string> &args, size_t &idx,
                      const char *flagName, std::string &valOut) {
  if (idx + 1U >= args.size() || args[idx + 1U].empty()) {
    // @req CLI-1.6-007
    // @req CLI-3.0-002
    std::cerr << "nsx lec: missing value for '" << flagName << "'\n";
    return false;
  }
  valOut = args[++idx];
  return true;
}

bool applyLecCompatValue(const std::string &val, const char *flagName,
                         CompatMode &modeOut) {
  if (val == "strict") {
    modeOut = CompatMode::Strict;
    return true;
  }
  if (val == "nsl") {
    modeOut = CompatMode::Nsl;
    return true;
  }
  // @req CLI-1.6-007
  // @req CLI-3.0-002
  std::cerr << "nsx lec: invalid " << flagName << " '" << val
            << "' (expected 'strict' or 'nsl')\n";
  return false;
}

bool applyLecEditionValue(const std::string &val, const char *flagName,
                          LanguageEdition &edOut) {
  if (val == "1.0" || val == "1.1") {
    edOut = (val == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
    return true;
  }
  // @req CLI-1.6-007
  // @req CLI-3.0-002
  std::cerr << "nsx lec: invalid " << flagName << " '" << val
            << "' (expected '1.0' or '1.1')\n";
  return false;
}

bool applyLecTopValue(const std::string &val, const char *flagName,
                      std::string &dest) {
  if (val.empty() || !isValidNsxIdentifier(val)) {
    // @req CLI-1.6-007
    // @req CLI-3.0-002
    std::cerr << "nsx lec: invalid " << flagName << " module identifier '"
              << val << "'\n";
    return false;
  }
  dest = val;
  return true;
}

bool applyLecBoundValue(const std::string &raw, LecCmdConfig &cfg) {
  int val = 0;
  if (!parseSignedIntArg(raw, val) || val < 0 || val > 10000) {
    // @req CLI-1.6-007
    // @req CLI-3.0-002
    std::cerr << "nsx lec: invalid --bound '" << raw
              << "' (expected integer 0..10000)\n";
    return false;
  }
  cfg.usedBoundFlag = true;
  cfg.bound = static_cast<unsigned>(val);
  return true;
}

bool applyLecWaveValue(const std::string &raw, LecCmdConfig &cfg) {
  if (raw.empty() || !nsx::verify::detectWaveformFormat(raw, cfg.waveFmt)) {
    // @req CLI-1.6-007
    // @req CLI-3.0-002
    std::cerr << "nsx lec: --wave path '" << raw
              << "' must end with .vcd or .json\n";
    return false;
  }
  cfg.wavePath = raw;
  return true;
}

bool applyLecBackendValue(const std::string &raw, LecCmdConfig &cfg) {
  if (raw != "smt" && raw != "lean") {
    // @req CLI-1.6-007
    // @req CLI-3.0-002
    std::cerr << "nsx lec: invalid --backend '" << raw
              << "' (expected 'smt' or 'lean')\n";
    return false;
  }
  cfg.usedBackendFlag = true;
  cfg.backend = raw;
  return true;
}

bool applyAttachedLecOption(const std::string &a, LecCmdConfig &cfg,
                            bool &matched) {
  matched = true;
  if (a.rfind("--top=", 0) == 0)
    return applyLecTopValue(a.substr(6), "--top", cfg.topOverride);
  if (a.rfind("--rhs-top=", 0) == 0)
    return applyLecTopValue(a.substr(10), "--rhs-top", cfg.rhsTopOverride);
  if (a.rfind("--compat=", 0) == 0) {
    cfg.hasCompat = true;
    return applyLecCompatValue(a.substr(9), "--compat", cfg.compatMode);
  }
  if (a.rfind("--rhs-compat=", 0) == 0) {
    cfg.hasRhsCompat = true;
    return applyLecCompatValue(a.substr(13), "--rhs-compat", cfg.rhsCompatMode);
  }
  if (a.rfind("--edition=", 0) == 0) {
    cfg.hasEdition = true;
    return applyLecEditionValue(a.substr(10), "--edition", cfg.editionMode);
  }
  if (a.rfind("--rhs-edition=", 0) == 0) {
    cfg.hasRhsEdition = true;
    return applyLecEditionValue(a.substr(14), "--rhs-edition",
                                cfg.rhsEditionMode);
  }
  if (a.rfind("--bound=", 0) == 0)
    return applyLecBoundValue(a.substr(8), cfg);
  if (a.rfind("--wave=", 0) == 0)
    return applyLecWaveValue(a.substr(7), cfg);
  if (a.rfind("--backend=", 0) == 0)
    return applyLecBackendValue(a.substr(10), cfg);
  if (a.rfind("--nsx-tv=", 0) == 0) {
    cfg.nsxTvOverride = a.substr(9);
    if (cfg.nsxTvOverride.empty()) {
      std::cerr << "nsx lec: empty --nsx-tv path\n";
      return false;
    }
    return true;
  }
  if (a.rfind("--firtool=", 0) == 0) {
    cfg.firtoolOverride = a.substr(10);
    return !cfg.firtoolOverride.empty();
  }
  if (a.rfind("-I", 0) == 0 && a.size() > 2U) {
    cfg.includeDirs.push_back(a.substr(2));
    return true;
  }
  if (a.rfind("-D", 0) == 0 && a.size() > 2U) {
    cfg.defineSpecs.push_back(a.substr(2));
    return true;
  }
  matched = false;
  return true;
}

bool isCircuitSettingFlag(const std::string &a) {
  return a == "--clock-edge" || a == "--reset-polarity" ||
         a == "--reset-mode" || a == "--clock-name" || a == "--reset-name";
}

bool applyValuedCodegenOrPpOption(const std::vector<std::string> &args,
                                  size_t &idx, LecCmdConfig &cfg,
                                  bool &matched) {
  const std::string &a = args[idx];
  matched = true;
  std::string val;
  if (a == "--backend") {
    return takeNextLecValue(args, idx, "--backend", val) &&
           applyLecBackendValue(val, cfg);
  }
  if (a == "--nsx-tv")
    return takeNextLecValue(args, idx, "--nsx-tv", cfg.nsxTvOverride);
  if (a == "--firtool")
    return takeNextLecValue(args, idx, "--firtool", cfg.firtoolOverride);
  if (a == "-I") {
    if (!takeNextLecValue(args, idx, "-I", val))
      return false;
    cfg.includeDirs.push_back(std::move(val));
    return true;
  }
  if (a == "-D") {
    if (!takeNextLecValue(args, idx, "-D", val))
      return false;
    cfg.defineSpecs.push_back(std::move(val));
    return true;
  }
  if (isCircuitSettingFlag(a)) {
    if (!takeNextLecValue(args, idx, a.c_str(), val))
      return false;
    FrontendCompileOptions probe;
    std::string err;
    if (!applyFrontendSetting(a.substr(2), val, probe, err)) {
      std::cerr << "nsx lec: " << err << "\n";
      return false;
    }
    cfg.circuitFlags.emplace_back(a.substr(2), std::move(val));
    return true;
  }
  matched = false;
  return true;
}

bool applyValuedLecOption(const std::vector<std::string> &args, size_t &idx,
                          LecCmdConfig &cfg, bool &matched) {
  const std::string &a = args[idx];
  matched = true;
  std::string val;
  if (a == "--top")
    return takeNextLecValue(args, idx, "--top", val) &&
           applyLecTopValue(val, "--top", cfg.topOverride);
  if (a == "--rhs-top")
    return takeNextLecValue(args, idx, "--rhs-top", val) &&
           applyLecTopValue(val, "--rhs-top", cfg.rhsTopOverride);
  if (a == "--compat") {
    cfg.hasCompat = true;
    return takeNextLecValue(args, idx, "--compat", val) &&
           applyLecCompatValue(val, "--compat", cfg.compatMode);
  }
  if (a == "--rhs-compat") {
    cfg.hasRhsCompat = true;
    return takeNextLecValue(args, idx, "--rhs-compat", val) &&
           applyLecCompatValue(val, "--rhs-compat", cfg.rhsCompatMode);
  }
  if (a == "--edition") {
    cfg.hasEdition = true;
    return takeNextLecValue(args, idx, "--edition", val) &&
           applyLecEditionValue(val, "--edition", cfg.editionMode);
  }
  if (a == "--rhs-edition") {
    cfg.hasRhsEdition = true;
    return takeNextLecValue(args, idx, "--rhs-edition", val) &&
           applyLecEditionValue(val, "--rhs-edition", cfg.rhsEditionMode);
  }
  if (a == "--bound")
    return takeNextLecValue(args, idx, "--bound", val) &&
           applyLecBoundValue(val, cfg);
  if (a == "--wave")
    return takeNextLecValue(args, idx, "--wave", val) &&
           applyLecWaveValue(val, cfg);
  return applyValuedCodegenOrPpOption(args, idx, cfg, matched);
}

bool parseSingleLecArg(const std::vector<std::string> &args, size_t &idx,
                       LecCmdConfig &cfg) {
  const std::string &a = args[idx];
  if (a == "--codegen") {
    cfg.codegenMode = true;
    return true;
  }
  if (a == "--prove") {
    cfg.prove = true;
    cfg.usedProveFlag = true;
    return true;
  }
  if (a == "--json") {
    cfg.jsonStdout = true;
    return true;
  }
  CompileConfig dummyCfg;
  if (applyOptOrDebugFlag(a, dummyCfg)) {
    cfg.optDebugFlags.push_back(a);
    return true;
  }
  if (isInvalidOptimizationFlag(a)) {
    // @req CLI-1.6-007
    // @req CLI-3.0-002
    std::cerr << "nsx lec: invalid optimization level '" << a
              << "' (expected -O0, -O1, or -O2)\n";
    return false;
  }
  bool matched = false;
  if (!applyAttachedLecOption(a, cfg, matched))
    return false;
  if (matched)
    return true;
  if (!applyValuedLecOption(args, idx, cfg, matched))
    return false;
  if (matched)
    return true;
  if (!a.empty() && a[0] == '-') {
    // @req CLI-1.6-007
    // @req CLI-3.0-002
    std::cerr << "nsx lec: unknown option '" << a << "'\n";
    return false;
  }
  cfg.positionalArgs.push_back(a);
  return true;
}

bool validateLecModeCombinations(const LecCmdConfig &cfg) {
  if (cfg.codegenMode) {
    if (!cfg.rhsTopOverride.empty() || cfg.hasRhsCompat || cfg.hasRhsEdition ||
        cfg.usedBoundFlag || cfg.usedProveFlag || !cfg.wavePath.empty()) {
      // @req CLI-1.6-007
      std::cerr << "nsx lec: --rhs-top, --rhs-compat, --rhs-edition, --bound, "
                   "--prove, and --wave cannot be combined with --codegen\n";
      return false;
    }
    if (!cfg.nsxTvOverride.empty() && cfg.backend != "lean") {
      // @req CLI-1.6-007
      std::cerr << "nsx lec: --nsx-tv requires '--backend lean'\n";
      return false;
    }
    return true;
  }

  if (cfg.usedBackendFlag || !cfg.nsxTvOverride.empty() ||
      !cfg.optDebugFlags.empty() || !cfg.firtoolOverride.empty()) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: --backend, --nsx-tv, -O0/-O1/-O2/--debug, and "
                 "--firtool require --codegen\n";
    return false;
  }
  if (cfg.positionalArgs.size() != 2U) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: expected <lhs> and <rhs> source arguments "
                 "(or pass --codegen)\n";
    return false;
  }
  if (cfg.jsonStdout && cfg.wavePath == "-") {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: --json cannot be combined with '--wave -' on "
                 "stdout\n";
    return false;
  }
  return true;
}

bool parseLecArgs(const std::vector<std::string> &args, LecCmdConfig &cfg) {
  cfg = LecCmdConfig{};
  for (size_t i = 0; i < args.size(); ++i) {
    if (!parseSingleLecArg(args, i, cfg))
      return false;
  }
  return validateLecModeCombinations(cfg);
}

void applyCommonCliSettings(const fs::path &callerCwd, const LecCmdConfig &cfg,
                            FrontendCompileOptions &feOpts) {
  for (const auto &[k, v] : cfg.circuitFlags) {
    std::string dummyErr;
    (void)applyFrontendSetting(k, v, feOpts, dummyErr);
  }
  for (const auto &inc : cfg.includeDirs)
    feOpts.ppOpts.includeDirs.push_back(
        resolveAgainstCallerCwd(callerCwd, inc).string());
  for (const auto &defSpec : cfg.defineSpecs)
    addPreprocessorDefineSpec(feOpts.ppOpts, defSpec);
}

const CoreModule *selectRhsModule(const LecCmdConfig &cfg,
                                  const CoreModule &lhsMod,
                                  const FrontendCompileResult &rhsRes) {
  if (!cfg.rhsTopOverride.empty())
    return rhsRes.selectedModule;
  if (!cfg.topOverride.empty()) {
    if (const CoreModule *byTop =
            selectTargetCoreModule(rhsRes.program, cfg.topOverride)) {
      return byTop;
    }
  }
  if (!lhsMod.name.empty()) {
    if (const CoreModule *byLhs =
            selectTargetCoreModule(rhsRes.program, lhsMod.name)) {
      return byLhs;
    }
  }
  return selectTargetCoreModule(rhsRes.program, "");
}

bool checkWaveNoInputCollisions(
    const fs::path &callerCwd, const LecCmdConfig &cfg,
    const std::vector<std::string> &lhsFiles,
    const std::vector<std::string> &rhsFiles) {
  if (cfg.wavePath.empty())
    return true;
  std::string waveDest =
      (cfg.wavePath == "-")
          ? std::string("-")
          : resolveAgainstCallerCwd(callerCwd, cfg.wavePath).string();
  std::vector<nsx::verify::OutputDestinationEntry> outputs = {
      nsx::verify::makeStdoutCapableDestination(
          "--wave", waveDest, nsx::verify::StdoutClaim::OnErrorOnly)};
  std::vector<nsx::verify::InputSourceEntry> inputs;
  inputs.reserve(lhsFiles.size() + rhsFiles.size());
  for (const auto &lf : lhsFiles) {
    inputs.push_back(
        {"<lhs>", resolveAgainstCallerCwd(callerCwd, lf).string()});
  }
  for (const auto &rf : rhsFiles) {
    inputs.push_back(
        {"<rhs>", resolveAgainstCallerCwd(callerCwd, rf).string()});
  }
  std::string err;
  if (!nsx::verify::validateOutputsDoNotAliasInputs(outputs, inputs, err)) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: " << err << "\n";
    return false;
  }
  return true;
}

bool checkWaveNoIncludeOrMemCollisions(
    const fs::path &callerCwd, const LecCmdConfig &cfg,
    const FrontendCompileResult &lhsRes, const FrontendCompileResult &rhsRes) {
  if (cfg.wavePath.empty() || cfg.wavePath == "-")
    return true;
  std::vector<nsx::verify::OutputDestinationEntry> outputs = {
      nsx::verify::makeStdoutCapableDestination(
          "--wave", resolveAgainstCallerCwd(callerCwd, cfg.wavePath).string(),
          nsx::verify::StdoutClaim::OnErrorOnly)};
  std::string err;
  if (!nsx::verify::validateOutputsDoNotAliasIncludedFiles(
          outputs, lhsRes.includedFiles, "<lhs> included file", err) ||
      !nsx::verify::validateOutputsDoNotAliasIncludedFiles(
          outputs, rhsRes.includedFiles, "<rhs> included file", err) ||
      !nsx::verify::validateOutputsDoNotAliasIncludedFiles(
          outputs, lhsRes.readMemFiles, "<lhs> memory file", err) ||
      !nsx::verify::validateOutputsDoNotAliasIncludedFiles(
          outputs, rhsRes.readMemFiles, "<rhs> memory file", err)) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: " << err << "\n";
    return false;
  }
  return true;
}

void emitCircuitCompileErrorReport(bool jsonStdout,
                                   const std::vector<Diagnostic> &diags) {
  emitRichCliDiagnostics(diags);
  if (jsonStdout) {
    std::cout << "{\"schema_version\":\"1.0\",\"passed\":false,"
              << "\"status\":\"COMPILE_ERROR\",\"diverged_outputs\":[],"
              << "\"diagnostics\":" << diagnosticsToJson(diags) << "}\n";
  }
}

bool emitEquivWaveIfRequested(const fs::path &callerCwd,
                              const LecCmdConfig &cfg,
                              const nsx::verify::EquivCheckResult &eqRes) {
  if (cfg.wavePath.empty())
    return true;
  std::string err;
  if (eqRes.status == nsx::verify::EquivStatus::NotEquivalent) {
    // @req CLI-1.6-005
    std::string payload;
    if (!nsx::verify::renderEquivWaveform(eqRes, cfg.waveFmt, payload, err)) {
      std::cerr << "nsx lec: " << err << "\n";
      return false;
    }
    return writeCliArtifactFile("nsx lec", callerCwd, cfg.wavePath, payload);
  }
  if (cfg.wavePath != "-" &&
      !nsx::verify::removeStaleWaveformFile(
          resolveAgainstCallerCwd(callerCwd, cfg.wavePath).string(), err)) {
    std::cerr << "nsx lec: " << err << "\n";
    return false;
  }
  return true;
}

// @req CLI-1.6-001
// @req CLI-1.6-002
// @req CLI-1.6-005
// @req CLI-1.6-006
int runCircuitVsCircuitLec(const fs::path &callerCwd, const LecCmdConfig &cfg) {
  std::vector<std::string> lhsFiles;
  std::vector<std::string> rhsFiles;
  if (!expandSourceBundleArg(cfg.positionalArgs[0], lhsFiles) ||
      !expandSourceBundleArg(cfg.positionalArgs[1], rhsFiles)) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: invalid empty file segment in source path\n";
    return 2;
  }
  if (!checkWaveNoInputCollisions(callerCwd, cfg, lhsFiles, rhsFiles))
    return 2;

  FrontendCompileOptions lhsOpts;
  lhsOpts.checkOnly = true;
  lhsOpts.topName = cfg.topOverride;
  applyCommonCliSettings(callerCwd, cfg, lhsOpts);
  CompatMode lhsCompat =
      allFilesHaveNslExt(lhsFiles) ? CompatMode::Nsl : CompatMode::Strict;
  if (cfg.hasCompat)
    lhsCompat = cfg.compatMode;
  lhsOpts.config.compatMode = lhsCompat;
  lhsOpts.ppOpts.compatMode = lhsCompat;
  if (cfg.hasEdition) {
    lhsOpts.config.edition = cfg.editionMode;
    lhsOpts.ppOpts.edition = cfg.editionMode;
  }

  FrontendCompileOptions rhsOpts = lhsOpts;
  rhsOpts.topName = cfg.rhsTopOverride;
  CompatMode rhsCompat =
      allFilesHaveNslExt(rhsFiles) ? CompatMode::Nsl : CompatMode::Strict;
  if (cfg.hasRhsCompat)
    rhsCompat = cfg.rhsCompatMode;
  rhsOpts.config.compatMode = rhsCompat;
  rhsOpts.ppOpts.compatMode = rhsCompat;
  if (cfg.hasRhsEdition) {
    rhsOpts.config.edition = cfg.rhsEditionMode;
    rhsOpts.ppOpts.edition = cfg.rhsEditionMode;
  }

  FrontendCompileResult lhsRes;
  FrontendCompileResult rhsRes;
  std::string ioErr;
  if (!compileFilesToCoreIR(lhsFiles, lhsOpts, lhsRes, ioErr) ||
      !compileFilesToCoreIR(rhsFiles, rhsOpts, rhsRes, ioErr)) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: " << ioErr << "\n";
    return 2;
  }
  if (lhsRes.hadPreprocessIoError || rhsRes.hadPreprocessIoError) {
    const std::string &ppErr = lhsRes.hadPreprocessIoError
                                   ? lhsRes.preprocessIoError
                                   : rhsRes.preprocessIoError;
    std::cerr << "nsx lec: " << ppErr << "\n";
    return 2;
  }
  if (!checkWaveNoIncludeOrMemCollisions(callerCwd, cfg, lhsRes, rhsRes))
    return 2;

  std::vector<Diagnostic> combinedDiags = lhsRes.diag.diags;
  combinedDiags.insert(combinedDiags.end(), rhsRes.diag.diags.begin(),
                       rhsRes.diag.diags.end());
  if (lhsRes.diag.hasError || rhsRes.diag.hasError ||
      lhsRes.selectedModule == nullptr) {
    emitCircuitCompileErrorReport(cfg.jsonStdout, combinedDiags);
    return 1;
  }

  const CoreModule *rhsMod =
      selectRhsModule(cfg, *lhsRes.selectedModule, rhsRes);
  if (rhsMod == nullptr) {
    emitCircuitCompileErrorReport(cfg.jsonStdout, combinedDiags);
    return 1;
  }

  auto eqRes = nsx::verify::checkCoreModuleEquivalence(
      *lhsRes.selectedModule, *rhsMod, {cfg.bound, cfg.prove});
  combinedDiags.insert(combinedDiags.end(), eqRes.diagnostics.begin(),
                       eqRes.diagnostics.end());
  emitRichCliDiagnostics(combinedDiags);

  if (!emitEquivWaveIfRequested(callerCwd, cfg, eqRes))
    return 2;

  if (cfg.jsonStdout) {
    std::cout << nsx::verify::renderEquivResultJson(eqRes);
  } else {
    std::ostream &outOs = (cfg.wavePath == "-") ? std::cerr : std::cout;
    outOs << nsx::verify::formatEquivSummaryLine("nsx lec", eqRes);
  }
  return eqRes.passed() ? 0 : 1;
}

void emitCodegenJsonError(const LecCmdConfig &cfg, const std::string &modName,
                          const char *status, const std::string &errMsg,
                          const std::vector<Diagnostic> &diags = {}) {
  if (!cfg.jsonStdout)
    return;
  std::cout << "{\"schema_version\":\"1.0\",\"mode\":\"codegen\","
            << "\"backend\":\"" << jsonEscape(cfg.backend) << "\","
            << "\"module\":\"" << jsonEscape(modName) << "\","
            << "\"passed\":false,\"status\":\"" << status << "\","
            << "\"checked_outputs\":0,\"checked_registers\":0,"
            << "\"checked_memories\":0,"
            << "\"error\":\"" << jsonEscape(errMsg) << "\","
            << "\"mismatches\":[],"
            << "\"diagnostics\":" << diagnosticsToJson(diags) << "}\n";
}

// @req CLI-1.0-007
// @req CLI-1.6-003
int prepareCodegenInputs(const fs::path &callerCwd, const LecCmdConfig &cfg,
                         ScopedWorkDir &cwdGuard,
                         std::vector<std::string> &sourcesOut,
                         FrontendCompileOptions &feOpts) {
  feOpts = FrontendCompileOptions{};
  feOpts.checkOnly = true;
  if (!cfg.positionalArgs.empty()) {
    for (const auto &raw : cfg.positionalArgs) {
      if (!expandSourceBundleArg(raw, sourcesOut)) {
        std::string msg = "invalid empty file segment in source path";
        std::cerr << "nsx lec: " << msg << "\n";
        emitCodegenJsonError(cfg, cfg.topOverride, "CLI_ERROR", msg);
        return 2;
      }
    }
    feOpts.topName = cfg.topOverride;
    applyCommonCliSettings(callerCwd, cfg, feOpts);
    for (const auto &opt : cfg.optDebugFlags)
      (void)applyOptOrDebugFlag(opt, feOpts.config);
    CompatMode effCompat =
        allFilesHaveNslExt(sourcesOut) ? CompatMode::Nsl : CompatMode::Strict;
    if (cfg.hasCompat)
      effCompat = cfg.compatMode;
    feOpts.config.compatMode = effCompat;
    feOpts.ppOpts.compatMode = effCompat;
    if (cfg.hasEdition) {
      feOpts.config.edition = cfg.editionMode;
      feOpts.ppOpts.edition = cfg.editionMode;
    }
    return 0;
  }

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx lec: " << err << "\n";
    emitCodegenJsonError(cfg, cfg.topOverride, "MANIFEST_ERROR", err);
    return 2;
  }
  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err) ||
      !applyManifestPlanEditions(m, plan, feOpts, err)) {
    std::cerr << "nsx lec: " << err << "\n";
    emitCodegenJsonError(cfg, cfg.topOverride, "MANIFEST_ERROR", err);
    return 2;
  }
  feOpts.topName = !cfg.topOverride.empty() ? cfg.topOverride : m.top;
  for (const auto &inc : plan.includeDirs)
    feOpts.ppOpts.includeDirs.push_back(inc);
  applyCommonCliSettings(callerCwd, cfg, feOpts);
  for (const auto &opt : cfg.optDebugFlags)
    (void)applyOptOrDebugFlag(opt, feOpts.config);
  if (cfg.hasCompat) {
    feOpts.config.compatMode = cfg.compatMode;
    feOpts.ppOpts.compatMode = cfg.compatMode;
  }
  if (cfg.hasEdition) {
    feOpts.config.edition = cfg.editionMode;
    feOpts.ppOpts.edition = cfg.editionMode;
    feOpts.ppOpts.fileEditions.clear();
  }
  if (!cwdGuard.enter(m.rootDir, err)) {
    std::cerr << "nsx lec: " << err << "\n";
    emitCodegenJsonError(cfg, feOpts.topName, "IO_ERROR", err);
    return 2;
  }
  sourcesOut = std::move(plan.compileSources);
  return 0;
}

struct CodegenArtifactPaths {
  fs::path svPath;
  fs::path coreJsonPath;
  fs::path traceJsonPath;
  fs::path debugMapPath;
};

struct NsxcCodegenRequest {
  std::string nsxcExe;
  const fs::path &callerCwd;
  const LecCmdConfig &cfg;
  const FrontendCompileOptions &feOpts;
  const std::vector<std::string> &sources;
  CodegenArtifactPaths paths;
};

void buildNsxcCodegenArgs(const NsxcCodegenRequest &req,
                          std::vector<std::string> &argsOut) {
  const auto &feOpts = req.feOpts;
  argsOut.push_back(req.nsxcExe);
  argsOut.emplace_back("--clock-edge");
  argsOut.emplace_back(feOpts.config.clockEdge == ClockEdge::Rising ? "rising"
                                                                    : "falling");
  argsOut.emplace_back("--reset-polarity");
  argsOut.emplace_back(feOpts.config.resetPolarity == ResetPolarity::ActiveHigh
                           ? "active-high"
                           : "active-low");
  argsOut.emplace_back("--reset-mode");
  argsOut.emplace_back(feOpts.config.resetMode == ResetMode::Async ? "async"
                                                                   : "sync");
  argsOut.emplace_back("--clock-name");
  argsOut.push_back(feOpts.config.clockName);
  argsOut.emplace_back("--reset-name");
  argsOut.push_back(feOpts.config.resetName);
  argsOut.emplace_back("--target");
  argsOut.emplace_back(feOpts.config.target == CompileTarget::Synth ? "synth"
                                                                    : "sim");
  argsOut.emplace_back("--compat");
  argsOut.emplace_back(feOpts.config.compatMode == CompatMode::Nsl ? "nsl"
                                                                   : "strict");
  appendNsxcEditionArgs(feOpts, argsOut);
  if (feOpts.config.debugMode) {
    argsOut.emplace_back("--debug");
    argsOut.emplace_back("--emit-debug-map");
    argsOut.push_back(req.paths.debugMapPath.string());
  }
  argsOut.push_back(std::string("-") + optLevelToString(feOpts.config.optLevel));
  if (!feOpts.topName.empty()) {
    argsOut.emplace_back("--top");
    argsOut.push_back(feOpts.topName);
  }
  for (const auto &inc : feOpts.ppOpts.includeDirs) {
    argsOut.emplace_back("-I");
    argsOut.push_back(inc);
  }
  for (const auto &defSpec : req.cfg.defineSpecs) {
    argsOut.emplace_back("-D");
    argsOut.push_back(defSpec);
  }
  std::string firtool = req.cfg.firtoolOverride;
  if (firtool.empty()) {
    if (const char *envFt = std::getenv("NSX_FIRTOOL")) {
      if (envFt[0] != '\0')
        firtool = envFt;
    }
  }
  if (!firtool.empty()) {
    argsOut.emplace_back("--firtool");
    argsOut.push_back(resolveAgainstCallerCwd(req.callerCwd, firtool).string());
  }
  argsOut.emplace_back("--emit-core-ir");
  argsOut.push_back(req.paths.coreJsonPath.string());
  argsOut.emplace_back("--emit-trace");
  argsOut.push_back(req.paths.traceJsonPath.string());
  argsOut.emplace_back("--output");
  argsOut.push_back(req.paths.svPath.string());
  for (const auto &src : req.sources)
    argsOut.push_back(src);
}

std::string findSelfExePath(const char *argv0) {
  void *addr = reinterpret_cast<void *>(&findSelfExePath);
  return llvm::sys::fs::getMainExecutable(argv0, addr);
}

std::string searchAncestorsForTv(const fs::path &startDir) {
  fs::path cur = startDir;
  for (unsigned depth = 0; depth < 6U && !cur.empty(); ++depth) {
    fs::path cand =
        cur / "specs" / "lean" / ".lake" / "build" / "bin" / kNsxTvExeName;
    if (llvm::sys::fs::can_execute(cand.string()))
      return cand.string();
    fs::path parent = cur.parent_path();
    if (parent == cur)
      break;
    cur = std::move(parent);
  }
  return "";
}

bool locateNsxTvExecutable(const char *argv0, const fs::path &callerCwd,
                           const std::string &cliOverride, std::string &tvOut,
                           std::string &errOut) {
  if (!cliOverride.empty()) {
    fs::path p = resolveAgainstCallerCwd(callerCwd, cliOverride);
    if (llvm::sys::fs::can_execute(p.string())) {
      tvOut = p.string();
      return true;
    }
    errOut = "specified --nsx-tv executable not found or not executable: '" +
             cliOverride + "'";
    return false;
  }
  if (const char *envTv = std::getenv("NSX_TV")) {
    if (envTv[0] != '\0') {
      fs::path ep = resolveAgainstCallerCwd(callerCwd, envTv);
      if (llvm::sys::fs::can_execute(ep.string())) {
        tvOut = ep.string();
        return true;
      }
      errOut = std::string("NSX_TV executable not found or not executable: '") +
               envTv + "'";
      return false;
    }
  }
  std::string selfExe = findSelfExePath(argv0);
  if (!selfExe.empty()) {
    fs::path exeDir = fs::path(selfExe).parent_path();
    fs::path sibling = exeDir / kNsxTvExeName;
    if (llvm::sys::fs::can_execute(sibling.string())) {
      tvOut = sibling.string();
      return true;
    }
    std::string ancTv = searchAncestorsForTv(exeDir);
    if (!ancTv.empty()) {
      tvOut = std::move(ancTv);
      return true;
    }
  }
  std::string cwdTv = searchAncestorsForTv(callerCwd);
  if (!cwdTv.empty()) {
    tvOut = std::move(cwdTv);
    return true;
  }
  if (auto onPath = llvm::sys::findProgramByName("nsx-tv")) {
    tvOut = *onPath;
    return true;
  }
  errOut = "could not locate 'nsx-tv' executable for --backend lean "
           "(pass --nsx-tv PATH or build specs/lean)";
  return false;
}

fs::path locateLeanProjectDir(const fs::path &tvPath,
                              const fs::path &callerCwd) {
  std::error_code ec;
  fs::path cur = tvPath.parent_path();
  for (unsigned depth = 0; depth < 6U && !cur.empty(); ++depth) {
    if (fs::exists(cur / "lakefile.toml", ec) ||
        fs::exists(cur / "lakefile.lean", ec)) {
      return cur;
    }
    fs::path parent = cur.parent_path();
    if (parent == cur)
      break;
    cur = std::move(parent);
  }
  cur = callerCwd;
  for (unsigned depth = 0; depth < 6U && !cur.empty(); ++depth) {
    fs::path cand = cur / "specs" / "lean";
    if (fs::exists(cand / "lakefile.toml", ec) ||
        fs::exists(cand / "lakefile.lean", ec)) {
      return cand;
    }
    fs::path parent = cur.parent_path();
    if (parent == cur)
      break;
    cur = std::move(parent);
  }
  return {};
}

bool ensureLakeToolchainAvailable(ScopedPathPrepend &pathGuard,
                                  std::string &errOut) {
  if (llvm::sys::findProgramByName("lake"))
    return true;
  const char *home = std::getenv("HOME");
#ifdef _WIN32
  if (!home || home[0] == '\0')
    home = std::getenv("USERPROFILE");
#endif
  if (home && home[0] != '\0') {
    fs::path elanBin = fs::path(home) / ".elan" / "bin";
    if (llvm::sys::fs::can_execute((elanBin / kLakeExeName).string())) {
      pathGuard.prepend(elanBin);
      return true;
    }
  }
  errOut = "Lean 4 'lake' toolchain executable not found on PATH";
  return false;
}

std::string readCapturedTvDiag(const fs::path &tvOutLog,
                               const fs::path &tvErrLog) {
  std::string stderrText;
  std::string stdoutText;
  std::string ioErrIgnored;
  (void)readTextFile(tvErrLog, stderrText, ioErrIgnored);
  (void)readTextFile(tvOutLog, stdoutText, ioErrIgnored);
  return !stderrText.empty() ? stderrText : stdoutText;
}

// @req CLI-1.6-004
int runLeanCodegenBackend(const char *argv0, const fs::path &callerCwd,
                          const LecCmdConfig &cfg, const CoreModule &targetMod,
                          const CodegenArtifactPaths &paths,
                          const fs::path &tmpDir) {
  std::string tvExe;
  std::string locErr;
  if (!locateNsxTvExecutable(argv0, callerCwd, cfg.nsxTvOverride, tvExe,
                             locErr)) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: " << locErr << "\n";
    emitCodegenJsonError(cfg, targetMod.name, "TOOL_UNAVAILABLE", locErr);
    return 2;
  }

  ScopedPathPrepend lakePathGuard;
  if (!ensureLakeToolchainAvailable(lakePathGuard, locErr)) {
    // @req CLI-1.6-007
    std::cerr << "nsx lec: " << locErr << "\n";
    emitCodegenJsonError(cfg, targetMod.name, "TOOL_UNAVAILABLE", locErr);
    return 2;
  }

  fs::path outLean = tmpDir / ("TV_" + targetMod.name + ".lean");
  std::vector<std::string> tvArgs = {
      tvExe,
      "--prove",
      paths.coreJsonPath.string(),
      paths.svPath.string(),
      paths.traceJsonPath.string(),
      "--out-lean",
      outLean.string(),
  };
  fs::path leanDir = locateLeanProjectDir(fs::path(tvExe), callerCwd);
  if (!leanDir.empty()) {
    tvArgs.emplace_back("--lean-dir");
    tvArgs.push_back(leanDir.string());
  }

  fs::path tvOutLog = tmpDir / "nsx_tv_out.log";
  fs::path tvErrLog = tmpDir / "nsx_tv_err.log";
  std::string execErr;
  int rc = executeProgramCaptured(tvExe, tvArgs, tvOutLog, tvErrLog, execErr);
  if (rc < 0 || rc == 2) {
    // @req CLI-1.6-007
    std::string tvDiag =
        (rc < 0) ? ("failed executing nsx-tv: " + execErr)
                 : readCapturedTvDiag(tvOutLog, tvErrLog);
    if (tvDiag.empty())
      tvDiag = "Lean 4 execution environment unavailable";
    std::cerr << (rc < 0 ? ("nsx lec: " + tvDiag + "\n") : tvDiag);
    emitCodegenJsonError(cfg, targetMod.name, "TOOL_UNAVAILABLE", tvDiag);
    return 2;
  }

  nsx::verify::CodegenEquivResult cgRes;
  cgRes.moduleName = targetMod.name;
  cgRes.backend = "lean";
  cgRes.checkedOutputs =
      static_cast<unsigned>(targetMod.outputs.size() + targetMod.inouts.size());
  cgRes.checkedRegisters = static_cast<unsigned>(targetMod.registers.size());
  cgRes.checkedMemories = static_cast<unsigned>(targetMod.memories.size());

  if (rc != 0) {
    std::string tvDiag = readCapturedTvDiag(tvOutLog, tvErrLog);
    if (!tvDiag.empty())
      std::cerr << tvDiag;
    cgRes.status = nsx::verify::CodegenEquivStatus::NotEquivalent;
    cgRes.errorMessage = "nsx-tv proof check failed";
  } else {
    cgRes.status = nsx::verify::CodegenEquivStatus::Proved;
  }

  if (cfg.jsonStdout)
    std::cout << nsx::verify::renderCodegenEquivResultJson(cgRes);
  else
    std::cout << nsx::verify::formatCodegenEquivSummaryLine("nsx lec", cgRes);
  return cgRes.passed() ? 0 : 1;
}

bool invokeNsxcCodegenArtifacts(const NsxcCodegenRequest &req,
                                const fs::path &tmpDir,
                                const std::string &modName) {
  std::vector<std::string> nsxcArgs;
  buildNsxcCodegenArgs(req, nsxcArgs);

  fs::path nsxcOutLog = tmpDir / "nsxc_out.log";
  fs::path nsxcErrLog = tmpDir / "nsxc_err.log";
  std::string execErr;
  int nsxcRc = executeProgramCaptured(req.nsxcExe, nsxcArgs, nsxcOutLog,
                                      nsxcErrLog, execErr);
  if (nsxcRc == 0)
    return true;

  std::string capturedErr;
  std::string dummy;
  (void)readTextFile(nsxcErrLog, capturedErr, dummy);
  if (!capturedErr.empty())
    std::cerr << capturedErr;
  else if (!execErr.empty())
    std::cerr << "nsx lec: failed executing nsxc: " << execErr << "\n";
  emitCodegenJsonError(req.cfg, modName, "CODEGEN_ERROR",
                       capturedErr.empty() ? "nsxc code generation failed"
                                           : capturedErr);
  return false;
}

int runSmtCodegenBackend(const LecCmdConfig &cfg, const CoreModule &targetMod,
                         const fs::path &svPath,
                         std::vector<Diagnostic> &diags) {
  std::string svText;
  std::string ioErr;
  if (!readTextFile(svPath, svText, ioErr)) {
    std::cerr << "nsx lec: " << ioErr << "\n";
    emitCodegenJsonError(cfg, targetMod.name, "IO_ERROR", ioErr);
    return 2;
  }

  auto cgRes = nsx::verify::checkCodegenEquivalence(targetMod, svText);
  if (cgRes.status == nsx::verify::CodegenEquivStatus::ParseError) {
    std::cerr << "nsx lec: SV parse error: " << cgRes.errorMessage << "\n";
    if (cfg.jsonStdout)
      std::cout << nsx::verify::renderCodegenEquivResultJson(cgRes);
    return 2;
  }

  for (const auto &d : cgRes.diagnostics)
    diags.push_back(d);
  emitRichCliDiagnostics(diags);

  if (cfg.jsonStdout)
    std::cout << nsx::verify::renderCodegenEquivResultJson(cgRes);
  else
    std::cout << nsx::verify::formatCodegenEquivSummaryLine("nsx lec", cgRes);
  return cgRes.passed() ? 0 : 1;
}

// @req CLI-1.6-003
// @req CLI-1.6-004
// @req CLI-1.6-006
// @req CLI-1.6-007
int runCodegenLec(const char *argv0, const fs::path &callerCwd,
                  const LecCmdConfig &cfg) {
  std::string nsxcExe = findNsxcExecutable(argv0);
  if (nsxcExe.empty()) {
    std::string msg = "could not locate nsxc executable";
    std::cerr << "nsx lec: " << msg << "\n";
    emitCodegenJsonError(cfg, cfg.topOverride, "TOOL_UNAVAILABLE", msg);
    return 2;
  }
  nsxcExe = resolveAgainstCallerCwd(callerCwd, nsxcExe).string();

  ScopedWorkDir cwdGuard;
  std::vector<std::string> compileSources;
  FrontendCompileOptions feOpts;
  int prepRc =
      prepareCodegenInputs(callerCwd, cfg, cwdGuard, compileSources, feOpts);
  if (prepRc != 0)
    return prepRc;

  FrontendCompileResult feRes;
  std::string ioErr;
  if (!compileFilesToCoreIR(compileSources, feOpts, feRes, ioErr)) {
    std::cerr << "nsx lec: " << ioErr << "\n";
    emitCodegenJsonError(cfg, feOpts.topName, "IO_ERROR", ioErr);
    return 2;
  }
  if (feRes.hadPreprocessIoError) {
    std::cerr << "nsx lec: " << feRes.preprocessIoError << "\n";
    emitCodegenJsonError(cfg, feOpts.topName, "IO_ERROR",
                         feRes.preprocessIoError);
    return 2;
  }
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    emitRichCliDiagnostics(feRes.diag.diags);
    emitCodegenJsonError(cfg, feOpts.topName, "COMPILE_ERROR",
                         "NSX compilation failed", feRes.diag.diags);
    return 1;
  }

  const CoreModule &targetMod = *feRes.selectedModule;
  feOpts.topName = targetMod.name;

  ScopedTempDir tmpGuard;
  std::string tmpErr;
  if (!tmpGuard.create(tmpErr)) {
    std::cerr << "nsx lec: " << tmpErr << "\n";
    emitCodegenJsonError(cfg, targetMod.name, "IO_ERROR", tmpErr);
    return 2;
  }

  CodegenArtifactPaths paths{
      tmpGuard.dir / "mod.sv",
      tmpGuard.dir / "mod.core.json",
      tmpGuard.dir / "mod.trace.json",
      tmpGuard.dir / "mod.debug.json",
  };
  NsxcCodegenRequest cgReq{nsxcExe, callerCwd,      cfg,  feOpts,
                           compileSources, paths};
  if (!invokeNsxcCodegenArtifacts(cgReq, tmpGuard.dir, targetMod.name))
    return 2;

  if (cfg.backend == "lean") {
    return runLeanCodegenBackend(argv0, callerCwd, cfg, targetMod, paths,
                                 tmpGuard.dir);
  }
  return runSmtCodegenBackend(cfg, targetMod, paths.svPath, feRes.diag.diags);
}

} // namespace

// ============================================================================
// Shared CLI Utilities & Entry Point
// ============================================================================

bool ScopedWorkDir::enter(const fs::path &target, std::string &errOut) {
  std::error_code ec;
  prev = fs::current_path(ec);
  if (ec) {
    errOut = ec.message();
    return false;
  }
  fs::current_path(target, ec);
  if (ec) {
    errOut =
        "cannot enter directory '" + target.string() + "': " + ec.message();
    return false;
  }
  active = true;
  return true;
}

ScopedWorkDir::~ScopedWorkDir() {
  if (active) {
    std::error_code ec;
    fs::current_path(prev, ec);
  }
}

std::string findNsxcExecutable(const char *argv0) {
  if (const char *envPath = std::getenv("NSXC")) {
    if (envPath[0] != '\0' && llvm::sys::fs::can_execute(envPath))
      return envPath;
  }
  void *mainAddr = reinterpret_cast<void *>(&findNsxcExecutable);
  std::string selfExe = llvm::sys::fs::getMainExecutable(argv0, mainAddr);
  if (!selfExe.empty()) {
    fs::path sibling = fs::path(selfExe).parent_path() / kNsxcExeName;
    if (llvm::sys::fs::can_execute(sibling.string()))
      return sibling.string();
  }
  if (selfExe.empty() && argv0) {
    fs::path argvPath(argv0);
    if (argvPath.has_parent_path()) {
      std::error_code ec;
      fs::path argvSibling =
          fs::weakly_canonical(argvPath, ec).parent_path() / kNsxcExeName;
      if (!ec && llvm::sys::fs::can_execute(argvSibling.string()))
        return argvSibling.string();
    }
  }
  if (auto found = llvm::sys::findProgramByName("nsxc"))
    return *found;
  return "";
}

bool parseSignedIntArg(const std::string &s, int &out) {
  if (s.empty())
    return false;
  size_t idx = 0;
  bool neg = false;
  if (s[idx] == '-' || s[idx] == '+') {
    neg = (s[idx] == '-');
    ++idx;
  }
  if (idx >= s.size())
    return false;
  long long acc = 0;
  for (; idx < s.size(); ++idx) {
    if (s[idx] < '0' || s[idx] > '9')
      return false;
    acc = (acc * 10) + (s[idx] - '0');
    if (acc > 100000000LL)
      return false;
  }
  out = static_cast<int>(neg ? -acc : acc);
  return true;
}

bool applyManifestCircuitOptions(const std::vector<std::string> &manifestOpts,
                                 FrontendCompileOptions &feOpts,
                                 std::string &errOut) {
  for (size_t i = 0; i < manifestOpts.size(); ++i) {
    const std::string &tok = manifestOpts[i];
    if (applyOptOrDebugFlag(tok, feOpts.config)) {
      feOpts.usedOptOrDebugFlag = true;
      continue;
    }
    if (tok.rfind("--compat=", 0) == 0) {
      if (!applyFrontendSetting("compat", tok.substr(9), feOpts, errOut))
        return false;
      continue;
    }
    if (tok.rfind("--edition=", 0) == 0) {
      if (!applyFrontendSetting("edition", tok.substr(10), feOpts, errOut))
        return false;
      continue;
    }
    if (tok.rfind("--", 0) != 0 || i + 1U >= manifestOpts.size()) {
      errOut = "invalid build.options entry '" + tok + "'";
      return false;
    }
    if (!applyFrontendSetting(tok.substr(2), manifestOpts[++i], feOpts, errOut))
      return false;
  }
  return true;
}

bool applyManifestPlanEditions(const Manifest &m, const ResolvedBuildPlan &plan,
                               FrontendCompileOptions &feOpts,
                               std::string &errOut) {
  // @req CLI-1.1-005
  LanguageEdition rootEd = (m.packageEdition == "1.1") ? LanguageEdition::V1_1
                                                       : LanguageEdition::V1_0;
  feOpts.config.edition = rootEd;
  feOpts.ppOpts.edition = rootEd;
  if (!applyManifestCircuitOptions(m.options, feOpts, errOut))
    return false;
  feOpts.ppOpts.fileEditions.clear();
  feOpts.ppOpts.filePackages.clear();
  feOpts.ppOpts.defaultPackageName.clear();
  if (plan.packages.size() > 1U) {
    feOpts.ppOpts.defaultPackageName = m.packageName;
    for (const auto &[src, pkgNm] : plan.sourcePackages)
      feOpts.ppOpts.filePackages[src] = pkgNm;
    bool anyDiff = false;
    for (const auto &[src, edStr] : plan.sourceEditions) {
      LanguageEdition ed =
          (edStr == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
      if (ed != feOpts.ppOpts.edition)
        anyDiff = true;
    }
    if (anyDiff) {
      for (const auto &[src, edStr] : plan.sourceEditions) {
        feOpts.ppOpts.fileEditions[src] =
            (edStr == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
      }
    }
  }
  return true;
}

std::vector<std::pair<std::string, std::string>> collectSortedFileEditionSpecs(
    const std::unordered_map<std::string, LanguageEdition> &eds) {
  std::vector<std::pair<std::string, std::string>> out;
  out.reserve(eds.size());
  for (const auto &[src, ed] : eds)
    out.emplace_back(src, ed == LanguageEdition::V1_1 ? "1.1" : "1.0");
  std::sort(out.begin(), out.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  return out;
}

std::vector<std::pair<std::string, std::string>> collectSortedFilePackageSpecs(
    const std::unordered_map<std::string, std::string> &pkgs) {
  std::vector<std::pair<std::string, std::string>> out(pkgs.begin(),
                                                       pkgs.end());
  std::sort(out.begin(), out.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  return out;
}

void appendNsxcEditionArgs(const FrontendCompileOptions &feOpts,
                           std::vector<std::string> &argsOut) {
  if (feOpts.config.edition == LanguageEdition::V1_1 ||
      feOpts.usedEditionFlag) {
    argsOut.emplace_back("--edition");
    argsOut.emplace_back(
        feOpts.config.edition == LanguageEdition::V1_1 ? "1.1" : "1.0");
  }
  auto pushSpecFlag = [&argsOut](const char *flag, const std::string &lhs,
                                 const std::string &rhs) {
    argsOut.emplace_back(flag);
    std::string spec;
    spec.reserve(lhs.size() + 1U + rhs.size());
    spec.append(lhs);
    spec.push_back('=');
    spec.append(rhs);
    argsOut.push_back(std::move(spec));
  };
  for (const auto &[src, edStr] :
       collectSortedFileEditionSpecs(feOpts.ppOpts.fileEditions)) {
    pushSpecFlag("--file-edition", src, edStr);
  }
  for (const auto &[src, pkgNm] :
       collectSortedFilePackageSpecs(feOpts.ppOpts.filePackages)) {
    pushSpecFlag("--file-package", src, pkgNm);
  }
}

void emitRichCliDiagnostics(const std::vector<Diagnostic> &diags) {
  // @req CLI-3.0-001
  emitRichCliDiagnostics({}, diags);
}

fs::path resolveAgainstCallerCwd(const fs::path &callerCwd,
                                 const std::string &raw) {
  fs::path p(raw);
  // Preserve symlink components so '..' resolves via the OS filesystem.
  return p.is_absolute() ? p : (callerCwd / p);
}

bool writeCliArtifactFile(const char *cmdLabel, const fs::path &callerCwd,
                          const std::string &rawDest,
                          const std::string &payload) {
  if (rawDest.empty())
    return true;
  if (rawDest == "-") {
    std::cout << payload;
    std::cout.flush();
    return static_cast<bool>(std::cout);
  }
  fs::path dst = resolveAgainstCallerCwd(callerCwd, rawDest);
  if (dst.has_parent_path()) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
  }
  std::string err;
  if (!writeTextFile(dst, payload, err)) {
    std::cerr << cmdLabel << ": " << err << "\n";
    return false;
  }
  return true;
}

int executeProgramCaptured(const std::string &exe,
                           const std::vector<std::string> &ownedArgs,
                           const fs::path &outLog, const fs::path &errLog,
                           std::string &execErrOut) {
  llvm::SmallVector<llvm::StringRef> refArgs;
  refArgs.reserve(ownedArgs.size());
  for (const auto &s : ownedArgs)
    refArgs.push_back(s);

  std::string outStr = outLog.string();
  std::string errStr = errLog.string();
  std::array<std::optional<llvm::StringRef>, 3> redirects = {
      std::nullopt, llvm::StringRef(outStr), llvm::StringRef(errStr)};
  return llvm::sys::ExecuteAndWait(exe, refArgs, std::nullopt, redirects, 0, 0,
                                   &execErrOut);
}

bool allFilesHaveNslExt(const std::vector<std::string> &files) {
  return !files.empty() &&
         std::all_of(files.begin(), files.end(),
                     [](const std::string &f) { return hasNslExtension(f); });
}

int cmdLec(const char *argv0, const std::vector<std::string> &args) {
  LecCmdConfig cfg;
  if (!parseLecArgs(args, cfg))
    return 2;

  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx lec: " << ec.message() << "\n";
    return 2;
  }

  if (cfg.codegenMode)
    return runCodegenLec(argv0, callerCwd, cfg);
  return runCircuitVsCircuitLec(callerCwd, cfg);
}

} // namespace nsx::cli
