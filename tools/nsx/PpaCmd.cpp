// SPDX-License-Identifier: Apache-2.0
#include "PpaCmd.h"

#include "LecCmd.h"
#include "PpaAnalysis.h"
#include "SimTestCmd.h"
#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"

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
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map> // IWYU pragma: keep
#include <utility>
#include <vector>

#ifndef _WIN32
#include <stdlib.h> // IWYU pragma: keep // NOLINT(modernize-deprecated-headers)
#endif

namespace fs = std::filesystem;

namespace nsx::cli {

using namespace nsx::driver;
using namespace nsx::fe;

namespace {

#ifdef _WIN32
constexpr const char *kYosysExeName = "yosys.exe";
#else
constexpr const char *kYosysExeName = "yosys";
#endif

struct PpaTempWorkspace {
  fs::path path;

  PpaTempWorkspace() = default;
  PpaTempWorkspace(const PpaTempWorkspace &) = delete;
  PpaTempWorkspace &operator=(const PpaTempWorkspace &) = delete;

  bool init(std::string &errOut) {
    llvm::SmallString<128> buf;
    std::error_code ec =
        llvm::sys::fs::createUniqueDirectory("nsx_ppa_work", buf);
    if (ec) {
      errOut = "failed creating temporary workspace: " + ec.message();
      return false;
    }
    path = fs::path(std::string(buf.str()));
    return true;
  }

  ~PpaTempWorkspace() {
    if (!path.empty()) {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  }
};

struct ScopedEnvVar {
  const char *name;

  ScopedEnvVar(const char *varName, const char *val) : name(varName) {
#ifdef _WIN32
    (void)_putenv_s(name, val);
#else
    (void)::setenv(name, val, 1);
#endif
  }

  ~ScopedEnvVar() {
#ifdef _WIN32
    (void)_putenv_s(name, "");
#else
    (void)::unsetenv(name);
#endif
  }

  ScopedEnvVar(const ScopedEnvVar &) = delete;
  ScopedEnvVar &operator=(const ScopedEnvVar &) = delete;
};

struct PpaCliOptions {
  bool jsonOutput = false;
  bool keepDsp = false;
  bool hasCompatOverride = false;
  CompatMode compatOverride = CompatMode::Strict;
  bool hasEditionOverride = false;
  LanguageEdition editionOverride = LanguageEdition::V1_0;
  std::string topOverride;
  std::string yosysOverride;
  std::string firtoolOverride;
  std::vector<std::string> optOrDebugFlags;
  std::vector<std::string> includeDirs;
  std::vector<std::string> macroDefines;
  std::vector<std::string> sourceArgs;
};

bool endsWithNsl(std::string_view p) {
  if (p.size() < 4U)
    return false;
  std::string_view ext = p.substr(p.size() - 4U);
  return ext[0] == '.' &&
         std::tolower(static_cast<unsigned char>(ext[1])) == 'n' &&
         std::tolower(static_cast<unsigned char>(ext[2])) == 's' &&
         std::tolower(static_cast<unsigned char>(ext[3])) == 'l';
}

bool setPpaCompatFlag(std::string_view val, PpaCliOptions &opts) {
  if (val == "strict") {
    opts.hasCompatOverride = true;
    opts.compatOverride = CompatMode::Strict;
    return true;
  }
  if (val == "nsl") {
    opts.hasCompatOverride = true;
    opts.compatOverride = CompatMode::Nsl;
    return true;
  }
  // @req CLI-1.8-004
  // @req CLI-3.0-002
  std::cerr << "nsx ppa: invalid --compat '" << val
            << "' (expected 'strict' or 'nsl')\n";
  return false;
}

bool setPpaEditionFlag(std::string_view val, PpaCliOptions &opts) {
  if (val == "1.0" || val == "1.1") {
    opts.hasEditionOverride = true;
    opts.editionOverride =
        (val == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
    return true;
  }
  // @req CLI-1.8-004
  // @req CLI-3.0-002
  std::cerr << "nsx ppa: invalid --edition '" << val
            << "' (expected '1.0' or '1.1')\n";
  return false;
}

bool setNonEmptyPpaFlag(const char *flagName, std::string_view val,
                        std::string &dest) {
  if (val.empty()) {
    // @req CLI-1.8-004
    // @req CLI-3.0-002
    std::cerr << "nsx ppa: empty value for '" << flagName << "'\n";
    return false;
  }
  dest.assign(val.data(), val.size());
  return true;
}

bool consumeNextPpaValue(const std::vector<std::string> &args, size_t &idx,
                         const char *flagName, std::string &out) {
  if (idx + 1U >= args.size() || args[idx + 1U].empty()) {
    // @req CLI-1.8-004
    // @req CLI-3.0-002
    std::cerr << "nsx ppa: missing value for '" << flagName << "'\n";
    return false;
  }
  out = args[++idx];
  return true;
}

bool parseAttachedPpaOption(const std::string &arg, PpaCliOptions &opts,
                            bool &matched) {
  matched = true;
  if (arg.rfind("--top=", 0) == 0)
    return setNonEmptyPpaFlag("--top", arg.substr(6), opts.topOverride);
  if (arg.rfind("--yosys=", 0) == 0)
    return setNonEmptyPpaFlag("--yosys", arg.substr(8), opts.yosysOverride);
  if (arg.rfind("--firtool=", 0) == 0)
    return setNonEmptyPpaFlag("--firtool", arg.substr(10),
                              opts.firtoolOverride);
  if (arg.rfind("--compat=", 0) == 0)
    return setPpaCompatFlag(arg.substr(9), opts);
  if (arg.rfind("--edition=", 0) == 0)
    return setPpaEditionFlag(arg.substr(10), opts);
  if (arg.size() > 2U && arg[0] == '-' && arg[1] == 'I') {
    opts.includeDirs.push_back(arg.substr(2));
    return true;
  }
  if (arg.size() > 2U && arg[0] == '-' && arg[1] == 'D') {
    opts.macroDefines.push_back(arg.substr(2));
    return true;
  }
  matched = false;
  return true;
}

bool parseSpacedPpaOption(const std::vector<std::string> &args, size_t &idx,
                          PpaCliOptions &opts, bool &matched) {
  const std::string &arg = args[idx];
  matched = true;
  std::string val;
  if (arg == "--top") {
    return consumeNextPpaValue(args, idx, "--top", val) &&
           setNonEmptyPpaFlag("--top", val, opts.topOverride);
  }
  if (arg == "--yosys") {
    return consumeNextPpaValue(args, idx, "--yosys", val) &&
           setNonEmptyPpaFlag("--yosys", val, opts.yosysOverride);
  }
  if (arg == "--firtool") {
    return consumeNextPpaValue(args, idx, "--firtool", val) &&
           setNonEmptyPpaFlag("--firtool", val, opts.firtoolOverride);
  }
  if (arg == "--compat") {
    return consumeNextPpaValue(args, idx, "--compat", val) &&
           setPpaCompatFlag(val, opts);
  }
  if (arg == "--edition") {
    return consumeNextPpaValue(args, idx, "--edition", val) &&
           setPpaEditionFlag(val, opts);
  }
  if (arg == "-I") {
    if (!consumeNextPpaValue(args, idx, "-I", val))
      return false;
    opts.includeDirs.push_back(std::move(val));
    return true;
  }
  if (arg == "-D") {
    if (!consumeNextPpaValue(args, idx, "-D", val))
      return false;
    opts.macroDefines.push_back(std::move(val));
    return true;
  }
  matched = false;
  return true;
}

bool parsePpaCliArgs(const std::vector<std::string> &args, PpaCliOptions &out) {
  out = PpaCliOptions{};
  CompileConfig probeCfg;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &arg = args[i];
    if (arg == "--json") {
      out.jsonOutput = true;
      continue;
    }
    if (arg == "--keep-dsp") {
      out.keepDsp = true;
      continue;
    }
    if (applyOptOrDebugFlag(arg, probeCfg)) {
      out.optOrDebugFlags.push_back(arg);
      continue;
    }
    if (isInvalidOptimizationFlag(arg)) {
      // @req CLI-1.8-004
      // @req CLI-3.0-002
      std::cerr << "nsx ppa: invalid optimization level '" << arg
                << "' (expected -O0, -O1, or -O2)\n";
      return false;
    }
    bool matched = false;
    if (!parseAttachedPpaOption(arg, out, matched))
      return false;
    if (matched)
      continue;
    if (!parseSpacedPpaOption(args, i, out, matched))
      return false;
    if (matched)
      continue;
    if (!arg.empty() && arg[0] == '-') {
      // @req CLI-1.8-004
      // @req CLI-3.0-002
      std::cerr << "nsx ppa: unknown option '" << arg << "'\n";
      return false;
    }
    if (arg.empty()) {
      std::cerr << "nsx ppa: empty file argument\n";
      return false;
    }
    out.sourceArgs.push_back(arg);
  }
  return true;
}

void emitMissingYosysGuidance(std::string_view detail) {
  // @req CLI-1.8-004
  // @req CLI-3.0-001
  std::cerr
      << "nsx ppa: " << detail << "\n"
      << "  hint: install Yosys (e.g. 'sudo apt-get install yosys' on "
         "Ubuntu/Debian, 'brew install yosys' on macOS, or OSS CAD Suite) "
         "or specify '--yosys PATH' / the 'YOSYS' environment variable\n";
}

bool hasPathSeparator(std::string_view spec) {
  return spec.find('/') != std::string_view::npos ||
         spec.find('\\') != std::string_view::npos;
}

bool resolveExplicitToolSpec(const fs::path &callerCwd,
                             const std::string &rawSpec, std::string &resolved) {
  if (hasPathSeparator(rawSpec)) {
    fs::path candidate = resolveAgainstCallerCwd(callerCwd, rawSpec);
    if (llvm::sys::fs::can_execute(candidate.string())) {
      resolved = candidate.string();
      return true;
    }
    return false;
  }
  fs::path relCand = resolveAgainstCallerCwd(callerCwd, rawSpec);
  if (llvm::sys::fs::can_execute(relCand.string())) {
    resolved = relCand.string();
    return true;
  }
  if (auto inPath = llvm::sys::findProgramByName(rawSpec)) {
    resolved = *inPath;
    return true;
  }
  return false;
}

bool checkExplicitYosysOverride(const fs::path &callerCwd,
                                const PpaCliOptions &opts,
                                std::string &yosysExeOut) {
  if (!opts.yosysOverride.empty()) {
    if (resolveExplicitToolSpec(callerCwd, opts.yosysOverride, yosysExeOut))
      return true;
    emitMissingYosysGuidance(
        "specified --yosys executable not found or not executable: '" +
        opts.yosysOverride + "'");
    return false;
  }
  if (const char *envYosys = std::getenv("YOSYS")) {
    if (envYosys[0] != '\0') {
      if (resolveExplicitToolSpec(callerCwd, envYosys, yosysExeOut))
        return true;
      emitMissingYosysGuidance(
          std::string("YOSYS executable not found or not executable: '") +
          envYosys + "'");
      return false;
    }
  }
  return true;
}

bool locateYosysExecutable(const char *argv0, const fs::path &callerCwd,
                           const PpaCliOptions &opts,
                           std::string &yosysExeOut) {
  if (!yosysExeOut.empty())
    return true;
  if (!checkExplicitYosysOverride(callerCwd, opts, yosysExeOut))
    return false;
  if (!yosysExeOut.empty())
    return true;

  void *fnAddr = reinterpret_cast<void *>(&locateYosysExecutable);
  std::string selfExe = llvm::sys::fs::getMainExecutable(argv0, fnAddr);
  if (!selfExe.empty()) {
    fs::path sibling = fs::path(selfExe).parent_path() / kYosysExeName;
    if (llvm::sys::fs::can_execute(sibling.string())) {
      yosysExeOut = sibling.string();
      return true;
    }
  }
  if (auto onPath = llvm::sys::findProgramByName("yosys")) {
    yosysExeOut = *onPath;
    return true;
  }
  emitMissingYosysGuidance("could not locate 'yosys' synthesis executable");
  return false;
}

void applyPpaCliOverrides(const PpaCliOptions &opts, const fs::path &callerCwd,
                          FrontendCompileOptions &feOpts) {
  for (const auto &flg : opts.optOrDebugFlags) {
    (void)applyOptOrDebugFlag(flg, feOpts.config);
    feOpts.usedOptOrDebugFlag = true;
  }
  if (opts.hasCompatOverride) {
    feOpts.config.compatMode = opts.compatOverride;
    feOpts.ppOpts.compatMode = opts.compatOverride;
    feOpts.usedCompatFlag = true;
  }
  if (opts.hasEditionOverride) {
    feOpts.config.edition = opts.editionOverride;
    feOpts.ppOpts.edition = opts.editionOverride;
    feOpts.ppOpts.fileEditions.clear();
    feOpts.usedEditionFlag = true;
  }
  for (const auto &inc : opts.includeDirs) {
    feOpts.ppOpts.includeDirs.push_back(
        resolveAgainstCallerCwd(callerCwd, inc).string());
  }
  for (const auto &def : opts.macroDefines)
    addPreprocessorDefineSpec(feOpts.ppOpts, def);
}

bool checkPpaTopNameValid(const PpaCliOptions &opts, CompatMode compat) {
  if (opts.topOverride.empty())
    return true;
  if (!isValidNsxIdentifier(opts.topOverride, compat)) {
    // @req CLI-1.8-004
    // @req CLI-3.0-002
    std::cerr << "nsx ppa: invalid --top module identifier '"
              << opts.topOverride << "'\n";
    return false;
  }
  return true;
}

struct PreparedPpaSession {
  fs::path diagBaseDir;
  std::vector<std::string> compileSources;
  FrontendCompileOptions feOpts;
};

// @req CLI-1.0-007
// @req CLI-1.8-001
bool preparePpaSession(const PpaCliOptions &opts, const fs::path &callerCwd,
                       ScopedWorkDir &cwdGuard, PreparedPpaSession &out) {
  out.feOpts = FrontendCompileOptions{};
  out.feOpts.checkOnly = false;
  out.feOpts.buildStructuredIR = true;
  out.feOpts.config.target = CompileTarget::Synth;
  out.feOpts.config.elaborateSpecializations = true;
  out.diagBaseDir = callerCwd;

  if (!opts.sourceArgs.empty()) {
    out.feOpts.topName = opts.topOverride;
    const bool allNsl = std::all_of(
        opts.sourceArgs.begin(), opts.sourceArgs.end(),
        [](const std::string &f) { return endsWithNsl(f); });
    if (allNsl && !opts.hasCompatOverride) {
      out.feOpts.config.compatMode = CompatMode::Nsl;
      out.feOpts.ppOpts.compatMode = CompatMode::Nsl;
    }
    applyPpaCliOverrides(opts, callerCwd, out.feOpts);
    if (!checkPpaTopNameValid(opts, out.feOpts.config.compatMode))
      return false;
    out.compileSources = opts.sourceArgs;
    return true;
  }

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx ppa: " << err << "\n";
    return false;
  }
  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err) ||
      !applyManifestPlanEditions(m, plan, out.feOpts, err)) {
    std::cerr << "nsx ppa: " << err << "\n";
    return false;
  }
  out.feOpts.config.target = CompileTarget::Synth;
  out.feOpts.config.elaborateSpecializations = true;
  out.feOpts.topName = !opts.topOverride.empty() ? opts.topOverride : m.top;
  for (const auto &inc : plan.includeDirs)
    out.feOpts.ppOpts.includeDirs.push_back(inc);
  applyPpaCliOverrides(opts, callerCwd, out.feOpts);
  if (!checkPpaTopNameValid(opts, out.feOpts.config.compatMode))
    return false;

  if (!cwdGuard.enter(m.rootDir, err)) {
    std::cerr << "nsx ppa: " << err << "\n";
    return false;
  }
  out.diagBaseDir = m.rootDir;
  out.compileSources = std::move(plan.compileSources);
  return true;
}

int runSubprocessToLogs(const std::string &exe,
                        const std::vector<std::string> &argv,
                        const fs::path &stdoutLog, const fs::path &stderrLog,
                        std::string &osErrOut) {
  llvm::SmallVector<llvm::StringRef> refs;
  refs.reserve(argv.size());
  for (const auto &s : argv)
    refs.push_back(s);

  std::string outPath = stdoutLog.string();
  std::string errPath = stderrLog.string();
  std::array<std::optional<llvm::StringRef>, 3> redirs = {
      std::nullopt, llvm::StringRef(outPath), llvm::StringRef(errPath)};
  return llvm::sys::ExecuteAndWait(exe, refs, std::nullopt, redirs, 0, 0,
                                   &osErrOut);
}

void buildNsxcSvArgs(const std::string &nsxcExe, const fs::path &callerCwd,
                     const PpaCliOptions &cliOpts,
                     const PreparedPpaSession &sess, const fs::path &svOutPath,
                     std::vector<std::string> &argvOut) {
  const auto &cfg = sess.feOpts.config;
  argvOut = {
      nsxcExe,
      "--clock-edge",
      cfg.clockEdge == ClockEdge::Rising ? "rising" : "falling",
      "--reset-polarity",
      cfg.resetPolarity == ResetPolarity::ActiveHigh ? "active-high"
                                                     : "active-low",
      "--reset-mode",
      cfg.resetMode == ResetMode::Async ? "async" : "sync",
      "--clock-name",
      cfg.clockName,
      "--reset-name",
      cfg.resetName,
      "--target",
      "synth",
      "--compat",
      cfg.compatMode == CompatMode::Nsl ? "nsl" : "strict",
  };
  appendNsxcEditionArgs(sess.feOpts, argvOut);
  if (cfg.debugMode)
    argvOut.emplace_back("--debug");
  argvOut.push_back(std::string("-") + optLevelToString(cfg.optLevel));
  if (!sess.feOpts.topName.empty()) {
    argvOut.emplace_back("--top");
    argvOut.push_back(sess.feOpts.topName);
  }
  for (const auto &inc : sess.feOpts.ppOpts.includeDirs) {
    argvOut.emplace_back("-I");
    argvOut.push_back(inc);
  }
  for (const auto &def : cliOpts.macroDefines) {
    argvOut.emplace_back("-D");
    argvOut.push_back(def);
  }
  std::string firtool = cliOpts.firtoolOverride;
  if (firtool.empty()) {
    if (const char *envFt = std::getenv("NSX_FIRTOOL")) {
      if (envFt[0] != '\0')
        firtool = envFt;
    }
  }
  if (!firtool.empty()) {
    argvOut.emplace_back("--firtool");
    argvOut.push_back(resolveAgainstCallerCwd(callerCwd, firtool).string());
  }
  argvOut.emplace_back("--output");
  argvOut.push_back(svOutPath.string());
  for (const auto &src : sess.compileSources)
    argvOut.push_back(src);
}

int classifyNsxcFailureExitCode(int rc, std::string_view errText) {
  if (rc < 0)
    return 2;
  if (errText.find("error[E") != std::string_view::npos)
    return 1;
  return 2;
}

int emitSvViaNsxc(const std::string &nsxcExe, const fs::path &callerCwd,
                  const PpaCliOptions &cliOpts, const PreparedPpaSession &sess,
                  const fs::path &workDir) {
  std::vector<std::string> nsxcArgv;
  buildNsxcSvArgs(nsxcExe, callerCwd, cliOpts, sess, workDir / "mod.sv",
                  nsxcArgv);
  fs::path outLog = workDir / "nsxc_out.log";
  fs::path errLog = workDir / "nsxc_err.log";
  std::string osErr;
  int rc = 0;
  {
    ScopedEnvVar specGuard("NSX_ELABORATE_SPECIALIZATIONS", "1");
    rc = runSubprocessToLogs(nsxcExe, nsxcArgv, outLog, errLog, osErr);
  }
  if (rc == 0)
    return 0;

  std::string errText;
  std::string ignored;
  (void)readTextFile(errLog, errText, ignored);
  if (!errText.empty())
    std::cerr << errText;
  else
    std::cerr << "nsx ppa: failed executing nsxc: " << osErr << "\n";
  return classifyNsxcFailureExitCode(rc, errText);
}

int executeYosysBatch(const std::string &yosysExe,
                      const std::vector<PpaTargetModule> &targetModules,
                      const fs::path &workDir, bool keepDsp) {
  std::string ysScript = buildYosysPpaScript(targetModules, keepDsp);
  std::string ioErr;
  if (keepDsp &&
      !writeTextFile(workDir / "dsp_bb.sv", buildYosysDspBlackboxSv(), ioErr)) {
    std::cerr << "nsx ppa: " << ioErr << "\n";
    return 2;
  }
  if (!writeTextFile(workDir / "ppa.ys", ysScript, ioErr)) {
    std::cerr << "nsx ppa: " << ioErr << "\n";
    return 2;
  }

  ScopedWorkDir tmpCwdGuard;
  if (!tmpCwdGuard.enter(workDir, ioErr)) {
    std::cerr << "nsx ppa: " << ioErr << "\n";
    return 2;
  }

  std::vector<std::string> yArgv = {yosysExe, "-Q", "-s", "ppa.ys"};
  std::string osErr;
  int rc =
      runSubprocessToLogs(yosysExe, yArgv, "yosys_out.log", "yosys_err.log",
                          osErr);
  if (rc == 0)
    return 0;
  if (rc < 0) {
    std::cerr << "nsx ppa: failed executing yosys: " << osErr << "\n";
    return 2;
  }

  std::string yErr;
  std::string yOut;
  std::string ignored;
  (void)readTextFile("yosys_err.log", yErr, ignored);
  (void)readTextFile("yosys_out.log", yOut, ignored);
  if (!yErr.empty())
    std::cerr << yErr;
  else if (!yOut.empty())
    std::cerr << yOut;
  else
    std::cerr << "nsx ppa: yosys synthesis failed with exit code " << rc
              << "\n";
  return 1;
}

std::string formatEndpointHuman(const PpaEndpointInfo &ep) {
  if (ep.nsxName.empty())
    return "(none)";
  std::ostringstream os;
  os << ep.nsxName << " (" << ep.kind;
  if (!ep.file.empty() && ep.line > 0)
    os << ", " << ep.file << ":" << ep.line;
  os << ")";
  return os.str();
}

// @req CLI-1.8-003
std::string renderPpaHumanTable(const PpaReport &rep) {
  size_t modColW = std::string("Module").size();
  modColW = std::max(modColW, std::string("Total").size());
  for (const auto &m : rep.modules)
    modColW = std::max(modColW, m.moduleName.size());

  std::ostringstream os;
  os << "NSX Early PPA Report - Top Module: " << rep.topModule << " ("
     << rep.yosysVersion << ")\n\n";

  auto writeRow = [&](const std::string &name, const PpaModuleMetrics &m) {
    os << std::left << std::setw(static_cast<int>(modColW)) << name << "  "
       << std::right << std::setw(10) << m.gateCells << "  " << std::setw(10)
       << m.combCells << "  ";
    if (rep.keepDsp)
      os << std::setw(9) << m.dspCells << "  ";
    os << std::setw(8) << m.ffBits << "  " << std::setw(11) << m.memoryBits
       << "  " << std::setw(9) << m.maxLogicDepth << "\n";
  };
  auto writeRule = [&]() {
    os << std::string(modColW, '-') << "  ----------  ----------  ";
    if (rep.keepDsp)
      os << "---------  ";
    os << "--------  -----------  ---------\n";
  };

  os << std::left << std::setw(static_cast<int>(modColW)) << "Module" << "  "
     << std::right << std::setw(10) << "Gate Cells" << "  " << std::setw(10)
     << "Comb Cells" << "  ";
  if (rep.keepDsp)
    os << std::setw(9) << "DSP Cells" << "  ";
  os << std::setw(8) << "FF Bits" << "  " << std::setw(11) << "Memory Bits"
     << "  " << std::setw(9) << "Max Depth\n";
  writeRule();
  for (const auto &m : rep.modules)
    writeRow(m.moduleName, m);
  writeRule();
  writeRow("Total", rep.summary);

  os << "\nCritical Path:\n"
     << "  Max Logic Depth: " << rep.criticalPath.logicDepth << " levels\n"
     << "  Startpoint:      " << formatEndpointHuman(rep.criticalPath.startpoint)
     << "\n"
     << "  Endpoint:        " << formatEndpointHuman(rep.criticalPath.endpoint)
     << "\n";
  return os.str();
}

void writeEndpointJson(std::ostringstream &os, const PpaEndpointInfo &ep) {
  os << "{\"nsx_name\":\"" << jsonEscape(ep.nsxName) << "\","
     << "\"sv_name\":\"" << jsonEscape(ep.svName) << "\","
     << "\"bit\":" << ep.bit << ","
     << "\"kind\":\"" << jsonEscape(ep.kind) << "\","
     << "\"file\":\"" << jsonEscape(ep.file) << "\","
     << "\"line\":" << ep.line << "}";
}

// @req CLI-1.8-003
std::string renderPpaJsonReport(const PpaReport &rep) {
  std::ostringstream os;
  os << "{\"schema_version\":\"1.0\","
     << "\"top_module\":\"" << jsonEscape(rep.topModule) << "\","
     << "\"yosys_version\":\"" << jsonEscape(rep.yosysVersion) << "\",";
  if (rep.keepDsp)
    os << "\"keep_dsp\":true,";
  os << "\"summary\":{"
     << "\"gate_cells\":" << rep.summary.gateCells << ","
     << "\"comb_cells\":" << rep.summary.combCells << ",";
  if (rep.keepDsp)
    os << "\"dsp_cells\":" << rep.summary.dspCells << ",";
  os << "\"ff_bits\":" << rep.summary.ffBits << ","
     << "\"memory_bits\":" << rep.summary.memoryBits << ","
     << "\"max_logic_depth\":" << rep.summary.maxLogicDepth << "},"
     << "\"critical_path\":{"
     << "\"logic_depth\":" << rep.criticalPath.logicDepth << ","
     << "\"startpoint\":";
  writeEndpointJson(os, rep.criticalPath.startpoint);
  os << ",\"endpoint\":";
  writeEndpointJson(os, rep.criticalPath.endpoint);
  os << "},\"modules\":[";
  for (size_t i = 0; i < rep.modules.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &m = rep.modules[i];
    os << "{\"module\":\"" << jsonEscape(m.moduleName) << "\","
       << "\"gate_cells\":" << m.gateCells << ","
       << "\"comb_cells\":" << m.combCells << ",";
    if (rep.keepDsp)
      os << "\"dsp_cells\":" << m.dspCells << ",";
    os << "\"ff_bits\":" << m.ffBits << ","
       << "\"memory_bits\":" << m.memoryBits << ","
       << "\"max_logic_depth\":" << m.maxLogicDepth << "}";
  }
  os << "]}\n";
  return os.str();
}

struct PpaBackendContext {
  std::string nsxcExe;
  std::string yosysExe;
  const fs::path &callerCwd;
  const PpaCliOptions &cliOpts;
  PreparedPpaSession &sess;
};

int runPpaSynthesisBackend(const PpaBackendContext &ctx,
                           const FrontendCompileResult &feRes) {
  const CoreModule &topMod = *feRes.selectedModule;
  ctx.sess.feOpts.topName = topMod.name;

  PpaTempWorkspace tmpWork;
  std::string tmpErr;
  if (!tmpWork.init(tmpErr)) {
    std::cerr << "nsx ppa: " << tmpErr << "\n";
    return 2;
  }

  int nsxcRc = emitSvViaNsxc(ctx.nsxcExe, ctx.callerCwd, ctx.cliOpts, ctx.sess,
                             tmpWork.path);
  if (nsxcRc != 0)
    return nsxcRc;

  auto targetModules = collectReachablePpaModules(
      feRes.program, feRes.structuredProgram, topMod);
  int yosysRc = executeYosysBatch(ctx.yosysExe, targetModules, tmpWork.path,
                                  ctx.cliOpts.keepDsp);
  if (yosysRc != 0)
    return yosysRc;

  PpaReport report;
  report.keepDsp = ctx.cliOpts.keepDsp;
  std::string extractErr;
  if (!extractYosysPpaReport(tmpWork.path, targetModules,
                             feRes.structuredProgram, topMod, report,
                             extractErr)) {
    std::cerr << "nsx ppa: " << extractErr << "\n";
    return 2;
  }

  std::cout << (ctx.cliOpts.jsonOutput ? renderPpaJsonReport(report)
                                       : renderPpaHumanTable(report));
  std::cout.flush();
  if (!std::cout) {
    std::cerr << "nsx ppa: failed writing PPA report to stdout\n";
    return 2;
  }
  return 0;
}

bool resolvePpaBackendTools(const char *argv0, const fs::path &callerCwd,
                            const PpaCliOptions &cliOpts,
                            const std::string &preLocatedNsxc,
                            std::pair<std::string, std::string> &toolsOut) {
  if (!locateYosysExecutable(argv0, callerCwd, cliOpts, toolsOut.second))
    return false;
  toolsOut.second = resolveAgainstCallerCwd(callerCwd, toolsOut.second).string();

  std::string nsxcExe =
      !preLocatedNsxc.empty() ? preLocatedNsxc : findNsxcExecutable(argv0);
  if (nsxcExe.empty()) {
    std::cerr << "nsx ppa: could not locate 'nsxc' compiler executable "
                 "(set NSXC or build nsxc alongside nsx)\n";
    return false;
  }
  toolsOut.first = resolveAgainstCallerCwd(callerCwd, nsxcExe).string();
  return true;
}

} // namespace

// @req CLI-1.8-001
// @req CLI-1.8-002
// @req CLI-1.8-003
// @req CLI-1.8-004
// @req CLI-3.0-001
// @req CLI-3.0-003
int cmdPpa(const char *argv0, const std::vector<std::string> &args) {
  PpaCliOptions cliOpts;
  if (!parsePpaCliArgs(args, cliOpts))
    return 2;

  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx ppa: " << ec.message() << "\n";
    return 2;
  }

  std::pair<std::string, std::string> tools;
  if (!checkExplicitYosysOverride(callerCwd, cliOpts, tools.second))
    return 2;
  std::string preLocatedNsxc = findNsxcExecutable(argv0);
  if (!preLocatedNsxc.empty())
    preLocatedNsxc = resolveAgainstCallerCwd(callerCwd, preLocatedNsxc).string();

  ScopedWorkDir cwdGuard;
  PreparedPpaSession sess;
  if (!preparePpaSession(cliOpts, callerCwd, cwdGuard, sess))
    return 2;

  FrontendCompileResult feRes;
  std::string ioErr;
  if (!compileFilesToCoreIR(sess.compileSources, sess.feOpts, feRes, ioErr)) {
    std::cerr << "nsx ppa: " << ioErr << "\n";
    return 2;
  }
  if (feRes.hadPreprocessIoError) {
    std::cerr << "nsx ppa: " << feRes.preprocessIoError << "\n";
    return 2;
  }
  if (!feRes.diag.diags.empty())
    emitRichCliDiagnostics(sess.diagBaseDir, feRes.diag.diags);
  if (feRes.diag.hasError || feRes.selectedModule == nullptr)
    return 1;

  if (!resolvePpaBackendTools(argv0, callerCwd, cliOpts, preLocatedNsxc, tools))
    return 2;

  PpaBackendContext backendCtx{std::move(tools.first), std::move(tools.second),
                               callerCwd, cliOpts, sess};
  return runPpaSynthesisBackend(backendCtx, feRes);
}

} // namespace nsx::cli
