// SPDX-License-Identifier: Apache-2.0
#include "DiagramCmd.h"

#include "LecCmd.h"
#include "SimTestCmd.h"
#include "nsx/Diagram/Diagram.h"
#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"

#include <cstddef>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map> // IWYU pragma: keep
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::cli {

using namespace nsx::diagram;
using namespace nsx::driver;
using namespace nsx::fe;

namespace {

struct DiagramCmdConfig {
  DiagramKind kind = DiagramKind::Block;
  DiagramFormat format = DiagramFormat::Json;
  bool hasFormat = false;
  bool hasCompat = false;
  CompatMode compatMode = CompatMode::Strict;
  bool hasEdition = false;
  LanguageEdition editionMode = LanguageEdition::V1_0;
  std::string topOverride;
  std::string outputPath;
  std::vector<std::string> includeDirs;
  std::vector<std::string> defineSpecs;
  std::vector<std::string> directFiles;
};

bool applyDiagramKindOpt(std::string_view raw, DiagramCmdConfig &cfg) {
  if (!parseDiagramKind(raw, cfg.kind)) {
    // @req CLI-1.7-002
    // @req CLI-1.7-004
    // @req CLI-3.0-002
    std::cerr << "nsx diagram: invalid --kind '" << raw
              << "' (expected 'block', 'fsm', or 'flow')\n";
    return false;
  }
  return true;
}

bool applyDiagramFormatOpt(std::string_view raw, DiagramCmdConfig &cfg) {
  if (!parseDiagramFormat(raw, cfg.format)) {
    // @req CLI-1.7-003
    // @req CLI-1.7-004
    // @req CLI-3.0-002
    std::cerr << "nsx diagram: invalid --format '" << raw
              << "' (expected 'json', 'svg', or 'mermaid')\n";
    return false;
  }
  cfg.hasFormat = true;
  return true;
}

bool applyDiagramCompatOpt(std::string_view raw, DiagramCmdConfig &cfg) {
  if (raw == "strict") {
    cfg.hasCompat = true;
    cfg.compatMode = CompatMode::Strict;
    return true;
  }
  if (raw == "nsl") {
    cfg.hasCompat = true;
    cfg.compatMode = CompatMode::Nsl;
    return true;
  }
  // @req CLI-1.7-004
  // @req CLI-3.0-002
  std::cerr << "nsx diagram: invalid --compat '" << raw
            << "' (expected 'strict' or 'nsl')\n";
  return false;
}

bool applyDiagramEditionOpt(std::string_view raw, DiagramCmdConfig &cfg) {
  if (raw == "1.0" || raw == "1.1") {
    cfg.hasEdition = true;
    cfg.editionMode =
        (raw == "1.1") ? LanguageEdition::V1_1 : LanguageEdition::V1_0;
    return true;
  }
  // @req CLI-1.7-004
  // @req CLI-3.0-002
  std::cerr << "nsx diagram: invalid --edition '" << raw
            << "' (expected '1.0' or '1.1')\n";
  return false;
}

bool applyDiagramTopOpt(const std::string &raw, DiagramCmdConfig &cfg) {
  if (raw.empty()) {
    // @req CLI-1.7-001
    // @req CLI-1.7-004
    // @req CLI-3.0-002
    std::cerr << "nsx diagram: invalid --top module identifier '" << raw
              << "'\n";
    return false;
  }
  cfg.topOverride = raw;
  return true;
}

bool applyDiagramOutputOpt(const std::string &raw, DiagramCmdConfig &cfg) {
  if (raw.empty()) {
    // @req CLI-1.7-004
    // @req CLI-3.0-002
    std::cerr << "nsx diagram: empty --output path\n";
    return false;
  }
  cfg.outputPath = raw;
  return true;
}

bool fetchNextDiagramArg(const std::vector<std::string> &args, size_t &idx,
                         const char *flagName, std::string &outVal) {
  if (idx + 1U >= args.size() || args[idx + 1U].empty()) {
    // @req CLI-1.7-004
    // @req CLI-3.0-002
    std::cerr << "nsx diagram: missing value for '" << flagName << "'\n";
    return false;
  }
  outVal = args[++idx];
  return true;
}

bool tryParseAttachedDiagramOpt(const std::string &arg, DiagramCmdConfig &cfg,
                                bool &handled) {
  handled = true;
  if (arg.rfind("--kind=", 0) == 0)
    return applyDiagramKindOpt(arg.substr(7), cfg);
  if (arg.rfind("--format=", 0) == 0)
    return applyDiagramFormatOpt(arg.substr(9), cfg);
  if (arg.rfind("--compat=", 0) == 0)
    return applyDiagramCompatOpt(arg.substr(9), cfg);
  if (arg.rfind("--edition=", 0) == 0)
    return applyDiagramEditionOpt(arg.substr(10), cfg);
  if (arg.rfind("--top=", 0) == 0)
    return applyDiagramTopOpt(arg.substr(6), cfg);
  if (arg.rfind("--output=", 0) == 0)
    return applyDiagramOutputOpt(arg.substr(9), cfg);
  if (arg.size() > 2U && arg[0] == '-' && arg[1] == 'o')
    return applyDiagramOutputOpt(arg.substr(2), cfg);
  if (arg.size() > 2U && arg[0] == '-' && arg[1] == 'I') {
    cfg.includeDirs.push_back(arg.substr(2));
    return true;
  }
  if (arg.size() > 2U && arg[0] == '-' && arg[1] == 'D') {
    cfg.defineSpecs.push_back(arg.substr(2));
    return true;
  }
  handled = false;
  return true;
}

bool parseSingleDiagramArg(const std::vector<std::string> &args, size_t &idx,
                           DiagramCmdConfig &cfg) {
  const std::string &arg = args[idx];
  bool handled = false;
  if (!tryParseAttachedDiagramOpt(arg, cfg, handled))
    return false;
  if (handled)
    return true;

  std::string val;
  if (arg == "--kind")
    return fetchNextDiagramArg(args, idx, "--kind", val) &&
           applyDiagramKindOpt(val, cfg);
  if (arg == "--format")
    return fetchNextDiagramArg(args, idx, "--format", val) &&
           applyDiagramFormatOpt(val, cfg);
  if (arg == "--compat")
    return fetchNextDiagramArg(args, idx, "--compat", val) &&
           applyDiagramCompatOpt(val, cfg);
  if (arg == "--edition")
    return fetchNextDiagramArg(args, idx, "--edition", val) &&
           applyDiagramEditionOpt(val, cfg);
  if (arg == "--top")
    return fetchNextDiagramArg(args, idx, "--top", val) &&
           applyDiagramTopOpt(val, cfg);
  if (arg == "--output" || arg == "-o")
    return fetchNextDiagramArg(args, idx, arg.c_str(), val) &&
           applyDiagramOutputOpt(val, cfg);
  if (arg == "-I") {
    if (!fetchNextDiagramArg(args, idx, "-I", val))
      return false;
    cfg.includeDirs.push_back(std::move(val));
    return true;
  }
  if (arg == "-D") {
    if (!fetchNextDiagramArg(args, idx, "-D", val))
      return false;
    cfg.defineSpecs.push_back(std::move(val));
    return true;
  }
  if (!arg.empty() && arg[0] == '-') {
    // @req CLI-1.7-004
    // @req CLI-3.0-002
    std::cerr << "nsx diagram: unknown option '" << arg << "'\n";
    return false;
  }
  if (arg.empty()) {
    std::cerr << "nsx diagram: empty input file argument\n";
    return false;
  }
  cfg.directFiles.push_back(arg);
  return true;
}

bool parseDiagramCliArgs(const std::vector<std::string> &args,
                         DiagramCmdConfig &cfg, DiagramFormat &resolvedFmtOut) {
  cfg = DiagramCmdConfig{};
  for (size_t i = 0; i < args.size(); ++i) {
    if (!parseSingleDiagramArg(args, i, cfg))
      return false;
  }
  std::string fmtErr;
  // @req CLI-1.7-003
  if (!resolveDiagramOutputFormat(cfg.hasFormat, cfg.format, cfg.outputPath,
                                  resolvedFmtOut, fmtErr)) {
    // @req CLI-1.7-004
    std::cerr << "nsx diagram: " << fmtErr << "\n";
    return false;
  }
  return true;
}

struct PreparedDiagramInputs {
  fs::path diagBaseDir;
  std::vector<std::string> compileSources;
  std::vector<ArtifactPathEntry> preCompileCandidates;
  FrontendCompileOptions feOpts;
};

void applyCliPreprocessorOverrides(const DiagramCmdConfig &cfg,
                                   const fs::path &callerCwd,
                                   FrontendCompileOptions &feOpts) {
  if (cfg.hasCompat) {
    feOpts.config.compatMode = cfg.compatMode;
    feOpts.ppOpts.compatMode = cfg.compatMode;
    feOpts.usedCompatFlag = true;
  }
  if (cfg.hasEdition) {
    feOpts.config.edition = cfg.editionMode;
    feOpts.ppOpts.edition = cfg.editionMode;
    feOpts.ppOpts.fileEditions.clear();
    feOpts.usedEditionFlag = true;
  }
  for (const auto &inc : cfg.includeDirs) {
    feOpts.ppOpts.includeDirs.push_back(
        resolveAgainstCallerCwd(callerCwd, inc).string());
  }
  for (const auto &defSpec : cfg.defineSpecs)
    addPreprocessorDefineSpec(feOpts.ppOpts, defSpec);
}

bool validateDiagramTopOverride(const DiagramCmdConfig &cfg,
                                CompatMode effectiveCompat) {
  if (cfg.topOverride.empty())
    return true;
  if (!isValidNsxIdentifier(cfg.topOverride, effectiveCompat)) {
    // @req CLI-1.7-001
    // @req CLI-1.7-004
    // @req CLI-3.0-002
    std::cerr << "nsx diagram: invalid --top module identifier '"
              << cfg.topOverride << "'\n";
    return false;
  }
  return true;
}

// @req CLI-1.0-007
// @req CLI-1.7-001
bool prepareDiagramCompilation(const DiagramCmdConfig &cfg,
                               const fs::path &callerCwd,
                               ScopedWorkDir &cwdGuard,
                               PreparedDiagramInputs &prepOut) {
  prepOut.feOpts = FrontendCompileOptions{};
  prepOut.feOpts.checkOnly = true;
  prepOut.feOpts.buildStructuredIR = true;
  prepOut.diagBaseDir = callerCwd;

  if (!cfg.directFiles.empty()) {
    prepOut.feOpts.topName = cfg.topOverride;
    applyCliPreprocessorOverrides(cfg, callerCwd, prepOut.feOpts);
    if (!validateDiagramTopOverride(cfg, prepOut.feOpts.config.compatMode))
      return false;
    prepOut.compileSources = cfg.directFiles;
    for (const auto &src : prepOut.compileSources)
      prepOut.preCompileCandidates.push_back({"input file", src});
    return true;
  }

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx diagram: " << err << "\n";
    return false;
  }
  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err) ||
      !applyManifestPlanEditions(m, plan, prepOut.feOpts, err)) {
    std::cerr << "nsx diagram: " << err << "\n";
    return false;
  }
  prepOut.feOpts.topName = !cfg.topOverride.empty() ? cfg.topOverride : m.top;
  for (const auto &inc : plan.includeDirs)
    prepOut.feOpts.ppOpts.includeDirs.push_back(inc);
  applyCliPreprocessorOverrides(cfg, callerCwd, prepOut.feOpts);
  if (!validateDiagramTopOverride(cfg, prepOut.feOpts.config.compatMode))
    return false;

  if (!cwdGuard.enter(m.rootDir, err)) {
    std::cerr << "nsx diagram: " << err << "\n";
    return false;
  }
  prepOut.diagBaseDir = m.rootDir;
  prepOut.compileSources = std::move(plan.compileSources);
  prepOut.preCompileCandidates.push_back(
      {"manifest file", (m.rootDir / "nsx.toml").string()});
  for (const auto &src : prepOut.compileSources)
    prepOut.preCompileCandidates.push_back({"input file", src});
  return true;
}

bool verifyDiagramOutputDestination(
    const DiagramCmdConfig &cfg, const fs::path &callerCwd,
    const std::vector<ArtifactPathEntry> &candidates) {
  if (cfg.outputPath.empty() || cfg.outputPath == "-")
    return true;
  fs::path outAbs = resolveAgainstCallerCwd(callerCwd, cfg.outputPath);
  std::error_code ec;
  if (fs::is_directory(outAbs, ec)) {
    // @req CLI-1.7-004
    std::cerr << "nsx diagram: output path '" << cfg.outputPath
              << "' is a directory\n";
    return false;
  }
  std::string collErr;
  if (!checkArtifactNoPathCollisions("--output path", outAbs.string(),
                                     candidates, collErr)) {
    // @req CLI-1.7-004
    std::cerr << "nsx diagram: " << collErr << "\n";
    return false;
  }
  return true;
}

bool writeDiagramOutput(const DiagramCmdConfig &cfg, const fs::path &callerCwd,
                        const std::string &payload) {
  // @req CLI-1.7-003
  if (cfg.outputPath.empty() || cfg.outputPath == "-") {
    std::cout << payload;
    std::cout.flush();
    if (!std::cout) {
      std::cerr << "nsx diagram: failed writing diagram to stdout\n";
      return false;
    }
    return true;
  }
  return writeCliArtifactFile("nsx diagram", callerCwd, cfg.outputPath,
                              payload);
}

} // namespace

// @req CLI-1.7-002
// @req CLI-1.7-003
// @req CLI-1.7-004
// @req CLI-3.0-001
// @req CLI-3.0-003
// @req CLI-3.0-004
int cmdDiagram(const std::vector<std::string> &args) {
  DiagramCmdConfig cfg;
  DiagramFormat resolvedFmt = DiagramFormat::Json;
  if (!parseDiagramCliArgs(args, cfg, resolvedFmt))
    return 2;

  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx diagram: " << ec.message() << "\n";
    return 2;
  }

  ScopedWorkDir cwdGuard;
  PreparedDiagramInputs prep;
  if (!prepareDiagramCompilation(cfg, callerCwd, cwdGuard, prep))
    return 2;
  if (!verifyDiagramOutputDestination(cfg, callerCwd,
                                      prep.preCompileCandidates)) {
    return 2;
  }

  FrontendCompileResult feRes;
  std::string ioErr;
  if (!compileFilesToCoreIR(prep.compileSources, prep.feOpts, feRes, ioErr)) {
    std::cerr << "nsx diagram: " << ioErr << "\n";
    return 2;
  }
  if (feRes.hadPreprocessIoError) {
    std::cerr << "nsx diagram: " << feRes.preprocessIoError << "\n";
    return 2;
  }

  std::vector<ArtifactPathEntry> postCands;
  postCands.reserve(feRes.includedFiles.size() + feRes.readMemFiles.size());
  for (const auto &inc : feRes.includedFiles)
    postCands.push_back({"included file", inc});
  for (const auto &rm : feRes.readMemFiles)
    postCands.push_back({"$readmemh/$readmemb file", rm});
  if (!verifyDiagramOutputDestination(cfg, callerCwd, postCands))
    return 2;

  if (!feRes.diag.diags.empty())
    emitRichCliDiagnostics(prep.diagBaseDir, feRes.diag.diags);
  if (feRes.diag.hasError)
    return 1;

  DiagramGraph graph;
  std::string buildErr;
  if (!buildProgramDiagram(feRes.structuredProgram, prep.feOpts.topName,
                           cfg.kind, graph, buildErr)) {
    std::cerr << "nsx diagram: " << buildErr << "\n";
    return 1;
  }

  std::string rendered = renderDiagram(graph, resolvedFmt);
  return writeDiagramOutput(cfg, callerCwd, rendered) ? 0 : 2;
}

} // namespace nsx::cli
