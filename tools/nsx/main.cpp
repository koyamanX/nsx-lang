// SPDX-License-Identifier: Apache-2.0
#include "DiagramCmd.h"
#include "LecCmd.h"
#include "McpCmd.h"
#include "PpaCmd.h"
#include "SimTestCmd.h"
#include "UpdateCmd.h"
#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Lint/Lint.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"
#include "nsx/Version.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Program.h"

#include <algorithm>
#include <cstddef> // IWYU pragma: keep
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map> // IWYU pragma: keep
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace nsx::cli;
using namespace nsx::driver;
using namespace nsx::fe;
using namespace nsx::format;

namespace {

void printHelp() {
  std::cout << "Usage: nsx <command> [options]\n\n"
            << "Commands:\n"
            << "  new <NAME>      Create a new NSX project directory\n"
            << "  fmt [options]   Format project files in build.sources and test.sources\n"
            << "                  (--check, --build-only, --lines START:END [FILE])\n"
            << "  lint [options]  Run static quality checks (W5001..W5005) on project sources\n"
            << "                  (--deny-warnings, --diagnostics-json FILE)\n"
            << "  check [options] Run syntax and semantic checks on project sources\n"
            << "                  (-O0, -O1, -O2, --debug)\n"
            << "  verify [opts]   Run implicit safety BMC / k-induction verification\n"
            << "                  (--top NAME, --bound K, --prove, --wave FILE,\n"
            << "                   --emit-smt2 FILE, --json [FILE...])\n"
            << "  sim [options]   Run 4-state cycle simulation on project or files\n"
            << "                  (--top NAME, --max-cycles N, --reset-cycles N,\n"
            << "                   --sim-stim FILE, --wave FILE, --fast, --verilator PATH,\n"
            << "                   --json [FILE...])\n"
            << "  test [options]  Discover and run package simulation testbenches in parallel\n"
            << "                  (--filter PATTERN, --max-cycles N, --reset-cycles N,\n"
            << "                   -j/--jobs N, --coverage, --coverage-json FILE,\n"
            << "                   --fast, --verilator PATH, --json)\n"
            << "  lec [options]   Run circuit equivalence (<lhs> <rhs>) or SV translation\n"
            << "                  validation (--codegen [--backend smt|lean] [FILE...])\n"
            << "  diagram [opts]  Generate block, FSM, or procedural flow diagram\n"
            << "                  (--kind block|fsm|flow, --format json|svg|mermaid,\n"
            << "                   --top NAME, -o/--output FILE [FILE...])\n"
            << "  ppa [options]   Estimate gate area, FF/memory bits, and critical-path depth via Yosys\n"
            << "                  (--top NAME, --yosys PATH, -O0|-O1|-O2|--debug, --keep-dsp,\n"
            << "                   --compat strict|nsl, -I DIR, -D NAME[=VALUE], --json [FILE...])\n"
            << "  mcp             Start Model Context Protocol (MCP) JSON-RPC 2.0 server over stdio\n"
            << "                  (nsx_spec_lookup, nsx_check, nsx_lint, nsx_verify,\n"
            << "                   nsx_test, nsx_diagram, nsx_ppa)\n"
            << "  update [opts]   Check for and install newer nsx releases for the current install type\n"
            << "                  (--check, --yes/-y, --version TAG,\n"
            << "                   --install-type auto|deb|rpm|archive|source, --json)\n"
            << "  build [options] Compile project sources to target/<package.name>.sv\n"
            << "                  (-O0, -O1, -O2, --debug, --emit-debug-map FILE,\n"
            << "                   --emit-nsl [FILE])\n\n"
            << "Options:\n"
            << "  --help, -h      Show this help message\n"
            << "  --version       Show version information\n";
}

struct BuildInvokeOptions {
  bool checkMode = false;
  bool emitDefaultNsl = false;
  std::vector<std::string> extraNsxcFlags;
};

void appendMixedPackageEditionArgs(const Manifest &m,
                                   const ResolvedBuildPlan &plan,
                                   std::vector<std::string> &ownedArgs) {
  if (plan.packages.size() <= 1U)
    return;
  std::string rootEffEd = m.packageEdition;
  for (size_t i = 0; i < m.options.size(); ++i) {
    if (m.options[i] == "--edition" && i + 1U < m.options.size())
      rootEffEd = m.options[++i];
    else if (m.options[i].rfind("--edition=", 0) == 0)
      rootEffEd = m.options[i].substr(10);
  }
  bool anyDiff = false;
  for (const auto &[src, ed] : plan.sourceEditions) {
    if (ed != rootEffEd) {
      anyDiff = true;
      break;
    }
  }
  if (anyDiff) {
    for (const auto &[src, ed] : plan.sourceEditions) {
      ownedArgs.emplace_back("--file-edition");
      std::string spec = src;
      spec.push_back('=');
      spec.append(ed);
      ownedArgs.push_back(std::move(spec));
    }
  }
  for (const auto &[src, pkgNm] : plan.sourcePackages) {
    ownedArgs.emplace_back("--file-package");
    std::string spec = src;
    spec.push_back('=');
    spec.append(pkgNm);
    ownedArgs.push_back(std::move(spec));
  }
}

void buildNsxcInvocationArgs(const std::string &nsxc, const Manifest &m,
                             const ResolvedBuildPlan &plan,
                             const BuildInvokeOptions &invokeOpts,
                             std::vector<std::string> &ownedArgs) {
  ownedArgs.push_back(nsxc);
  // @req CLI-1.1-005
  if (m.packageEdition == "1.1") {
    ownedArgs.emplace_back("--edition");
    ownedArgs.emplace_back("1.1");
  }
  for (const auto &opt : m.options)
    ownedArgs.push_back(opt);
  appendMixedPackageEditionArgs(m, plan, ownedArgs);
  // @req CLI-1.0-005
  // @req CLI-1.0-006
  // @req CLI-1.0-010
  // @req CLI-2.0-012
  if (invokeOpts.emitDefaultNsl) {
    ownedArgs.emplace_back("--emit-nsl");
    ownedArgs.push_back((fs::path("target") / (m.packageName + ".nsl")).string());
  }
  for (const auto &cliOpt : invokeOpts.extraNsxcFlags)
    ownedArgs.push_back(cliOpt);
  // @req CLI-1.1-006
  if (!m.top.empty()) {
    ownedArgs.emplace_back("--top");
    ownedArgs.push_back(m.top);
  }
  for (const auto &incDir : plan.includeDirs) {
    ownedArgs.emplace_back("-I");
    ownedArgs.push_back(incDir);
  }
  std::string relOut = (fs::path("target") / (m.packageName + ".sv")).string();
  if (invokeOpts.checkMode) {
    ownedArgs.emplace_back("--check");
  } else {
    ownedArgs.emplace_back("--output");
    ownedArgs.push_back(relOut);
  }
  // @req CLI-1.1-009
  for (const auto &src : plan.compileSources)
    ownedArgs.push_back(src);
}

int runNsxcWithManifest(const char *argv0, const Manifest &m,
                        const ResolvedBuildPlan &plan,
                        const BuildInvokeOptions &invokeOpts) {
  std::string nsxc = findNsxcExecutable(argv0);
  if (nsxc.empty()) {
    std::cerr << "nsx: could not locate nsxc executable\n";
    return 1;
  }

  std::error_code ec;
  fs::path origCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx: " << ec.message() << "\n";
    return 1;
  }

  fs::path targetDir = m.rootDir / "target";
  bool targetDirExisted = fs::exists(targetDir, ec);
  if (!invokeOpts.checkMode && !targetDirExisted) {
    if (!fs::create_directories(targetDir, ec) && ec) {
      std::cerr << "nsx: cannot create target directory: " << ec.message()
                << "\n";
      return 1;
    }
  }

  // @req CLI-1.0-008
  fs::current_path(m.rootDir, ec);
  if (ec) {
    std::cerr << "nsx: cannot enter project root '" << m.rootDir.string()
              << "': " << ec.message() << "\n";
    return 1;
  }

  std::vector<std::string> ownedArgs;
  buildNsxcInvocationArgs(nsxc, m, plan, invokeOpts, ownedArgs);

  llvm::SmallVector<llvm::StringRef> args;
  args.reserve(ownedArgs.size());
  for (const auto &s : ownedArgs)
    args.push_back(s);

  std::string execErr;
  int rc = llvm::sys::ExecuteAndWait(nsxc, args, std::nullopt, {}, 0, 0, &execErr);
  fs::current_path(origCwd, ec);

  if (rc != 0) {
    if (!execErr.empty())
      std::cerr << "nsx: failed executing nsxc: " << execErr << "\n";
    if (!invokeOpts.checkMode && !targetDirExisted) {
      std::error_code rmEc;
      if (fs::is_empty(targetDir, rmEc))
        fs::remove(targetDir, rmEc);
    }
    return rc < 0 ? 1 : rc;
  }
  return 0;
}

// ============================================================================
// Subcommands
// ============================================================================

// @req CLI-1.0-001
// @req CLI-3.0-003
int cmdNew(const std::vector<std::string> &args) {
  for (const auto &a : args) {
    if (!a.empty() && a[0] == '-') {
      std::cerr << "nsx new: unknown option '" << a << "'\n";
      return 1;
    }
  }
  if (args.size() != 1) {
    std::cerr << "nsx new: expected exactly one project name\n";
    return 1;
  }
  const std::string &name = args[0];
  if (name.empty() || name.find('/') != std::string::npos ||
      name.find('\\') != std::string::npos || name == "." || name == "..") {
    std::cerr << "nsx new: invalid project name '" << name << "'\n";
    return 1;
  }

  std::error_code ec;
  fs::path projDir(name);
  if (fs::exists(projDir, ec)) {
    std::cerr << "nsx new: path already exists: " << name << "\n";
    return 1;
  }
  fs::path srcDir = projDir / "src";
  if (!fs::create_directories(srcDir, ec) && ec) {
    std::cerr << "nsx new: failed creating directory '" << srcDir.string()
              << "': " << ec.message() << "\n";
    return 1;
  }

  std::string toml = "[package]\nname = \"" + name +
                     "\"\nedition = \"1.1\"\n\n[build]\nsources = [\"src/main.nsx\"]\n";
  std::string mainNsx =
      "declare main {\n"
      "    input a[8];\n"
      "    output y[8];\n"
      "}\n\n"
      "module main {\n"
      "    y = a;\n"
      "}\n";

  std::string err;
  if (!writeTextFile(projDir / "nsx.toml", toml, err) ||
      !writeTextFile(srcDir / "main.nsx", mainNsx, err)) {
    std::cerr << "nsx new: " << err << "\n";
    return 1;
  }
  return 0;
}

struct FmtFile {
  std::string relPath;
  fs::path absPath;
  std::string original;
  std::string formatted;
};

struct FmtOptions {
  bool checkOnly = false;
  bool buildOnly = false;
  bool hasLineRange = false;
  bool hasTargetFile = false;
  int startLine = 0;
  int endLine = 0;
  std::string targetFile;
};

bool parseLineRangeSpec(const std::string &spec, int &startOut, int &endOut) {
  size_t colon = spec.find(':');
  if (colon == std::string::npos ||
      spec.find(':', colon + 1) != std::string::npos) {
    return false;
  }
  return parseSignedIntArg(spec.substr(0, colon), startOut) &&
         parseSignedIntArg(spec.substr(colon + 1), endOut);
}

bool applyLinesOption(const std::string &spec, FmtOptions &opts) {
  if (!parseLineRangeSpec(spec, opts.startLine, opts.endLine)) {
    // @req CLI-3.0-002
    std::cerr << "nsx fmt: invalid --lines range '" << spec
              << "' (expected START:END)\n";
    return false;
  }
  opts.hasLineRange = true;
  return true;
}

bool acceptTargetFileArg(const std::string &a, FmtOptions &opts) {
  if (a.empty()) {
    // @req CLI-3.0-002
    std::cerr << "nsx fmt: empty file path argument\n";
    return false;
  }
  if (opts.hasTargetFile) {
    // @req CLI-3.0-002
    std::cerr << "nsx fmt: unexpected extra argument '" << a << "'\n";
    return false;
  }
  opts.hasTargetFile = true;
  opts.targetFile = a;
  return true;
}

bool parseFmtArgs(const std::vector<std::string> &args, FmtOptions &opts) {
  opts = FmtOptions{};
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    if (a == "--check") {
      // @req CLI-1.0-003
      opts.checkOnly = true;
      continue;
    }
    if (a == "--build-only") {
      opts.buildOnly = true;
      continue;
    }
    if (a == "--lines") {
      if (i + 1 >= args.size()) {
        // @req CLI-3.0-002
        std::cerr << "nsx fmt: missing value for '--lines'\n";
        return false;
      }
      if (!applyLinesOption(args[++i], opts))
        return false;
      continue;
    }
    if (a.rfind("--lines=", 0) == 0) {
      if (!applyLinesOption(a.substr(8), opts))
        return false;
      continue;
    }
    if (!a.empty() && a[0] == '-') {
      // @req CLI-3.0-002
      std::cerr << "nsx fmt: unknown option '" << a << "'\n";
      return false;
    }
    if (!acceptTargetFileArg(a, opts))
      return false;
  }
  if (opts.hasTargetFile && !opts.hasLineRange) {
    // @req CLI-3.0-002
    std::cerr << "nsx fmt: unexpected argument '" << opts.targetFile << "'\n";
    return false;
  }
  return true;
}

void printFmtDiagnostics(const DiagnosticEngine &diag,
                         const std::vector<FmtFile> &files) {
  const std::string emptySrc;
  for (const auto &d : diag.diags) {
    const std::string *srcPtr = &emptySrc;
    for (const auto &f : files) {
      if (f.relPath == d.loc.file || f.absPath.string() == d.loc.file) {
        srcPtr = &f.original;
        break;
      }
    }
    std::cerr << formatDiagnosticRich(d, *srcPtr);
  }
}

PreprocessorOptions
buildFmtPreprocessorOptions(const Manifest &m,
                            const std::vector<std::string> &depIncludeDirs) {
  PreprocessorOptions ppOpts;
  ppOpts.edition = (m.packageEdition == "1.1") ? LanguageEdition::V1_1
                                               : LanguageEdition::V1_0;
  ppOpts.includeDirs.push_back(m.rootDir.string());
  for (const auto &incDir : depIncludeDirs)
    ppOpts.includeDirs.push_back(incDir);
  for (size_t i = 0; i < m.options.size(); ++i) {
    if (m.options[i] == "--compat" && i + 1 < m.options.size()) {
      ppOpts.compatMode = (m.options[++i] == "nsl") ? CompatMode::Nsl
                                                    : CompatMode::Strict;
    } else if (m.options[i].rfind("--compat=", 0) == 0) {
      ppOpts.compatMode = (m.options[i].substr(9) == "nsl")
                              ? CompatMode::Nsl
                              : CompatMode::Strict;
    } else if (m.options[i] == "--edition" && i + 1 < m.options.size()) {
      ppOpts.edition = (m.options[++i] == "1.1") ? LanguageEdition::V1_1
                                                 : LanguageEdition::V1_0;
    } else if (m.options[i].rfind("--edition=", 0) == 0) {
      ppOpts.edition = (m.options[i].substr(10) == "1.1")
                           ? LanguageEdition::V1_1
                           : LanguageEdition::V1_0;
    }
  }
  return ppOpts;
}

bool isMissingTestOnlyFmtTarget(const Manifest &m, const std::string &rel,
                                const fs::path &absP) {
  std::error_code ec;
  if (fs::exists(absP, ec))
    return false;
  std::string normKey = absP.lexically_normal().generic_string();
  for (const auto &bs : m.sources) {
    if ((m.rootDir / bs).lexically_normal().generic_string() == normKey)
      return false;
  }
  return std::find(m.testSources.begin(), m.testSources.end(), rel) !=
         m.testSources.end();
}

// @req CLI-1.0-009
// @req CLI-1.2-003
bool loadAndCheckFmtSources(const Manifest &m,
                            const std::vector<std::string> &depIncludeDirs,
                            bool includeTestSources,
                            std::vector<FmtFile> &files) {
  std::vector<std::string> targets =
      collectFormatSources(m, includeTestSources);
  files.reserve(targets.size());

  PreprocessorOptions ppOpts = buildFmtPreprocessorOptions(m, depIncludeDirs);
  DiagnosticEngine diag;
  std::string err;

  // Pass 1: Read & syntax-check ALL own package sources before modifying anything
  for (const auto &rel : targets) {
    fs::path absP = (m.rootDir / rel).lexically_normal();
    std::string orig;
    if (!readTextFile(absP, orig, err)) {
      // @req CLI-1.2-004
      std::cerr << "nsx fmt: " << err << "\n";
      if (includeTestSources && isMissingTestOnlyFmtTarget(m, rel, absP)) {
        std::cerr << "  hint: create '" << rel
                  << "' or pass '--build-only' to format only build.sources\n";
      }
      return false;
    }

    PreprocessorOptions filePpOpts = ppOpts;
    filePpOpts.includeDirs.push_back(absP.parent_path().string());
    std::vector<std::string> reqIds;
    if (diag.hasError) {
      (void)preprocessAndTokenizeSource(rel, orig, filePpOpts, diag, reqIds);
    } else {
      (void)parseSingleSourceSyntax(rel, orig, filePpOpts, diag, reqIds);
    }

    files.push_back(FmtFile{rel, std::move(absP), std::move(orig), ""});
  }

  if (diag.hasError) {
    // @req CLI-1.2-007
    // @req CLI-3.0-001
    // @req CLI-3.0-004
    printFmtDiagnostics(diag, files);
    return false;
  }
  return true;
}

int countSpanLines(const std::string &s) {
  if (s.empty())
    return 0;
  int lines = static_cast<int>(std::count(s.begin(), s.end(), '\n'));
  return (s.back() == '\n') ? lines : (lines + 1);
}

bool resolveRangeTargetIndex(const std::vector<FmtFile> &files,
                             const FmtOptions &opts, size_t &targetIdx) {
  if (!opts.hasTargetFile) {
    if (files.size() != 1) {
      std::cerr << "nsx fmt: --lines requires a target FILE when "
                   "build.sources/test.sources contains multiple files\n";
      return false;
    }
    targetIdx = 0;
    return true;
  }

  std::error_code ec;
  fs::path reqAbs =
      fs::weakly_canonical(fs::absolute(fs::path(opts.targetFile), ec), ec);
  if (!reqAbs.empty()) {
    for (size_t i = 0; i < files.size(); ++i) {
      if (fs::weakly_canonical(files[i].absPath, ec) == reqAbs) {
        targetIdx = i;
        return true;
      }
    }
  }
  for (size_t i = 0; i < files.size(); ++i) {
    if (files[i].relPath == opts.targetFile) {
      targetIdx = i;
      return true;
    }
  }
  std::cerr << "nsx fmt: target file '" << opts.targetFile
            << "' is not listed in "
            << (opts.buildOnly ? "build.sources"
                               : "build.sources or test.sources")
            << "\n";
  return false;
}

bool formatRangeTarget(FmtFile &file, const FmtOptions &opts,
                       bool &changedOut) {
  FormatTextEdit edit =
      computeNsxRangeEdit(file.original, opts.startLine, opts.endLine);
  file.formatted = formatNsxRange(file.original, opts.startLine, opts.endLine);
  changedOut = edit.hasChange;
  if (!edit.hasChange)
    return true;

  int newLines = countSpanLines(edit.replacement);
  if (newLines > 0) {
    int adjEnd = edit.startLine + newLines - 1;
    if (computeNsxRangeEdit(file.formatted, edit.startLine, adjEnd).hasChange) {
      std::cerr << "nsx fmt: internal error: non-idempotent range format on '"
                << file.relPath << "'\n";
      return false;
    }
  }
  return true;
}

// @req CLI-1.2-001
// @req CLI-1.2-002
bool formatAndCollectChanges(std::vector<FmtFile> &files,
                             const FmtOptions &opts,
                             std::vector<size_t> &changedIndices) {
  if (opts.hasLineRange) {
    size_t targetIdx = 0;
    if (!resolveRangeTargetIndex(files, opts, targetIdx))
      return false;
    bool changed = false;
    if (!formatRangeTarget(files[targetIdx], opts, changed))
      return false;
    if (changed)
      changedIndices.push_back(targetIdx);
    return true;
  }

  // Pass 2: Format all sources and verify idempotence
  for (size_t i = 0; i < files.size(); ++i) {
    files[i].formatted = formatNsxSource(files[i].original);
    std::string second = formatNsxSource(files[i].formatted);
    if (second != files[i].formatted) {
      std::cerr << "nsx fmt: internal error: non-idempotent format on '"
                << files[i].relPath << "'\n";
      return false;
    }
    if (files[i].formatted != files[i].original)
      changedIndices.push_back(i);
  }
  return true;
}

int cmdFmt(const std::vector<std::string> &args) {
  FmtOptions opts;
  if (!parseFmtArgs(args, opts))
    return 2;

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx fmt: " << err << "\n";
    return 2;
  }

  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err)) {
    std::cerr << "nsx fmt: " << err << "\n";
    return 2;
  }

  std::vector<FmtFile> files;
  if (!loadAndCheckFmtSources(m, plan.includeDirs, !opts.buildOnly, files))
    return 2;

  std::vector<size_t> changedIndices;
  if (!formatAndCollectChanges(files, opts, changedIndices))
    return 2;

  // Pass 3: Check or selective write-back
  if (opts.checkOnly) {
    // @req CLI-1.0-004
    for (size_t idx : changedIndices)
      std::cout << files[idx].relPath << "\n";
    // @req CLI-1.2-005
    // @req CLI-1.2-006
    return changedIndices.empty() ? 0 : 1;
  }

  // @req CLI-1.0-002
  for (size_t idx : changedIndices) {
    if (!writeTextFile(files[idx].absPath, files[idx].formatted, err)) {
      std::cerr << "nsx fmt: " << err << "\n";
      return 2;
    }
  }
  // @req CLI-3.0-003
  return 0;
}

struct LintCliOptions {
  std::string diagJsonPath;
  bool denyWarnings = false;
};

bool parseLintArgs(const std::vector<std::string> &args, LintCliOptions &opts) {
  opts = LintCliOptions{};
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    if (a == "--deny-warnings") {
      opts.denyWarnings = true;
      continue;
    }
    if (a == "--diagnostics-json") {
      if (i + 1 >= args.size() || args[i + 1].empty()) {
        // @req CLI-1.3-006
        // @req CLI-3.0-002
        std::cerr << "nsx lint: missing value for '--diagnostics-json'\n";
        return false;
      }
      opts.diagJsonPath = args[++i];
      continue;
    }
    if (a.rfind("--diagnostics-json=", 0) == 0) {
      std::string val = a.substr(19);
      if (val.empty()) {
        // @req CLI-1.3-006
        // @req CLI-3.0-002
        std::cerr << "nsx lint: empty value for '--diagnostics-json'\n";
        return false;
      }
      opts.diagJsonPath = std::move(val);
      continue;
    }
    // @req CLI-1.3-006
    // @req CLI-3.0-002
    std::cerr << "nsx lint: unknown option or argument '" << a << "'\n";
    return false;
  }
  return true;
}

bool buildLintFrontendOptions(const Manifest &m, const ResolvedBuildPlan &plan,
                              FrontendCompileOptions &feOpts,
                              std::string &errOut) {
  feOpts = FrontendCompileOptions{};
  feOpts.checkOnly = true;
  feOpts.buildSemanticIndex = true;
  feOpts.ppOpts.includeDirs = plan.includeDirs;
  if (!m.top.empty())
    feOpts.topName = m.top;
  return nsx::cli::applyManifestPlanEditions(m, plan, feOpts, errOut);
}

// @req CLI-1.0-007
// @req CLI-1.3-001
// @req CLI-1.3-002
// @req CLI-1.3-003
// @req CLI-1.3-004
// @req CLI-1.3-005
// @req CLI-1.3-006
int cmdLint(const std::vector<std::string> &args) {
  LintCliOptions cliOpts;
  if (!parseLintArgs(args, cliOpts))
    return 2;

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx lint: " << err << "\n";
    return 2;
  }

  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err)) {
    std::cerr << "nsx lint: " << err << "\n";
    return 2;
  }

  FrontendCompileOptions feOpts;
  if (!buildLintFrontendOptions(m, plan, feOpts, err)) {
    std::cerr << "nsx lint: " << err << "\n";
    return 2;
  }

  std::error_code ec;
  fs::path origCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx lint: " << ec.message() << "\n";
    return 2;
  }
  fs::current_path(m.rootDir, ec);
  if (ec) {
    std::cerr << "nsx lint: cannot enter project root '" << m.rootDir.string()
              << "': " << ec.message() << "\n";
    return 2;
  }

  FrontendCompileResult feRes;
  bool compiledIoOk =
      compileFilesToCoreIR(plan.compileSources, feOpts, feRes, err);
  fs::current_path(origCwd, ec);
  if (!compiledIoOk) {
    std::cerr << "nsx lint: " << err << "\n";
    return 2;
  }
  if (feRes.hadPreprocessIoError) {
    std::cerr << "nsx lint: " << feRes.preprocessIoError << "\n";
    return 2;
  }

  if (!feRes.diag.hasError)
    nsx::lint::runLintChecks(feRes.ast, feRes.index, feRes.program, feRes.diag);

  std::vector<std::string> diagFiles;
  diagFiles.reserve(feRes.diag.diags.size());
  for (const auto &d : feRes.diag.diags)
    diagFiles.push_back(d.loc.file);
  std::vector<bool> ownFlags = nsx::cli::classifyOwnPackageFiles(
      m, plan, diagFiles, /*includeTestSources=*/false);

  std::vector<Diagnostic> emittedDiags;
  emittedDiags.reserve(feRes.diag.diags.size());
  bool hasError = feRes.diag.hasError;
  bool hasWarning = false;
  for (size_t i = 0; i < feRes.diag.diags.size(); ++i) {
    const auto &d = feRes.diag.diags[i];
    if (d.severity != DiagnosticSeverity::Error && !ownFlags[i])
      continue;
    if (d.severity == DiagnosticSeverity::Error)
      hasError = true;
    else if (d.severity == DiagnosticSeverity::Warning)
      hasWarning = true;
    emittedDiags.push_back(d);
  }

  if (!cliOpts.diagJsonPath.empty()) {
    fs::path outJson = fs::path(cliOpts.diagJsonPath).is_absolute()
                           ? fs::path(cliOpts.diagJsonPath)
                           : (origCwd / cliOpts.diagJsonPath);
    if (!writeTextFile(outJson, diagnosticsToJson(emittedDiags) + "\n", err)) {
      std::cerr << "nsx lint: " << err << "\n";
      return 2;
    }
  }

  nsx::cli::emitRichCliDiagnostics(m.rootDir, emittedDiags);
  if (hasError || (cliOpts.denyWarnings && hasWarning))
    return 1;
  return 0;
}

std::string resolveDebugMapArgForNsxc(const fs::path &callerCwd,
                                      const std::string &raw) {
  if (raw == "-")
    return raw;
  fs::path p(raw);
  // Preserve symlink components so '..' resolves via the OS filesystem.
  return p.is_absolute() ? p.string() : (callerCwd / p).string();
}

bool consumeBuildEmitDebugMapArg(const std::vector<std::string> &args,
                                 size_t &i, const fs::path &callerCwd,
                                 BuildInvokeOptions &invokeOut, bool &matched) {
  const std::string &a = args[i];
  if (a == "--emit-debug-map") {
    matched = true;
    if (i + 1U >= args.size() || args[i + 1U].empty()) {
      // @req CLI-3.0-002
      std::cerr << "nsx build: missing value for '--emit-debug-map'\n";
      return false;
    }
    invokeOut.extraNsxcFlags.emplace_back("--emit-debug-map");
    invokeOut.extraNsxcFlags.push_back(
        resolveDebugMapArgForNsxc(callerCwd, args[++i]));
    return true;
  }
  if (a.rfind("--emit-debug-map=", 0) == 0) {
    matched = true;
    std::string val = a.substr(17);
    if (val.empty()) {
      // @req CLI-3.0-002
      std::cerr << "nsx build: empty value for '--emit-debug-map'\n";
      return false;
    }
    invokeOut.extraNsxcFlags.emplace_back("--emit-debug-map");
    invokeOut.extraNsxcFlags.push_back(
        resolveDebugMapArgForNsxc(callerCwd, val));
    return true;
  }
  return true;
}

bool consumeBuildEmitNslArg(const std::vector<std::string> &args, size_t &i,
                            const fs::path &callerCwd,
                            BuildInvokeOptions &invokeOut, bool &matched) {
  const std::string &a = args[i];
  if (a == "--emit-nsl") {
    // @req CLI-1.0-010
    matched = true;
    if (i + 1U < args.size()) {
      const std::string &next = args[i + 1U];
      if (next.empty()) {
        // @req CLI-3.0-002
        std::cerr << "nsx build: empty value for '--emit-nsl'\n";
        return false;
      }
      if (next == "-" || next[0] != '-') {
        ++i;
        invokeOut.emitDefaultNsl = false;
        invokeOut.extraNsxcFlags.emplace_back("--emit-nsl");
        invokeOut.extraNsxcFlags.push_back(
            resolveDebugMapArgForNsxc(callerCwd, next));
        return true;
      }
    }
    invokeOut.emitDefaultNsl = true;
    return true;
  }
  if (a.rfind("--emit-nsl=", 0) == 0) {
    // @req CLI-1.0-010
    matched = true;
    std::string val = a.substr(11);
    if (val.empty()) {
      // @req CLI-3.0-002
      std::cerr << "nsx build: empty value for '--emit-nsl'\n";
      return false;
    }
    invokeOut.emitDefaultNsl = false;
    invokeOut.extraNsxcFlags.emplace_back("--emit-nsl");
    invokeOut.extraNsxcFlags.push_back(
        resolveDebugMapArgForNsxc(callerCwd, val));
    return true;
  }
  return true;
}

bool parseCheckOrBuildArgs(const std::vector<std::string> &args,
                           const fs::path &callerCwd,
                           BuildInvokeOptions &invokeOut) {
  const char *subName = invokeOut.checkMode ? "check" : "build";
  CompileConfig dummyCfg;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    if (applyOptOrDebugFlag(a, dummyCfg)) {
      // @req CLI-1.0-005
      // @req CLI-1.0-006
      // @req CLI-2.0-012
      invokeOut.extraNsxcFlags.push_back(a);
      continue;
    }
    if (!invokeOut.checkMode) {
      bool matched = false;
      if (!consumeBuildEmitDebugMapArg(args, i, callerCwd, invokeOut, matched))
        return false;
      if (matched)
        continue;
      if (!consumeBuildEmitNslArg(args, i, callerCwd, invokeOut, matched))
        return false;
      if (matched)
        continue;
    }
    // @req CLI-3.0-002
    if (isInvalidOptimizationFlag(a)) {
      std::cerr << "nsx " << subName << ": invalid optimization level '" << a
                << "' (expected -O0, -O1, or -O2)\n";
    } else {
      std::cerr << "nsx " << subName << ": unexpected option or argument '" << a
                << "'\n";
    }
    return false;
  }
  return true;
}

int cmdCheckOrBuild(const char *argv0, const std::vector<std::string> &args,
                    bool checkMode) {
  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx: " << ec.message() << "\n";
    return 1;
  }
  BuildInvokeOptions invokeOpts;
  invokeOpts.checkMode = checkMode;
  if (!parseCheckOrBuildArgs(args, callerCwd, invokeOpts))
    return 1;

  Manifest m;
  std::string err;
  if (!findAndLoadManifest(m, err)) {
    // @req CLI-3.0-001
    std::cerr << "nsx: " << err << "\n";
    return 1;
  }
  ResolvedBuildPlan plan;
  if (!resolveBuildPlan(m, plan, err)) {
    // @req CLI-1.1-009
    // @req CLI-3.0-001
    std::cerr << "nsx: " << err << "\n";
    return 1;
  }
  // @req CLI-1.0-005
  // @req CLI-1.0-006
  // @req CLI-3.0-004
  return runNsxcWithManifest(argv0, m, plan, invokeOpts);
}

struct VerifyCmdConfig {
  std::string topOverride;
  unsigned bound = 20;
  bool prove = false;
  bool jsonStdout = false;
  std::string wavePath;
  nsx::verify::WaveformFormat waveFmt = nsx::verify::WaveformFormat::Vcd;
  std::string emitSmt2Path;
  std::vector<std::string> directFiles;
};

bool applyBoundArg(const std::string &raw, unsigned &boundOut) {
  int val = 0;
  if (!parseSignedIntArg(raw, val) || val < 0 || val > 10000) {
    // @req CLI-1.4-006
    // @req CLI-3.0-002
    std::cerr << "nsx verify: invalid --bound '" << raw
              << "' (expected integer 0..10000)\n";
    return false;
  }
  boundOut = static_cast<unsigned>(val);
  return true;
}

bool applyWaveArg(const std::string &raw, VerifyCmdConfig &cfg) {
  if (raw.empty() || !nsx::verify::detectWaveformFormat(raw, cfg.waveFmt)) {
    // @req CLI-1.4-006
    // @req CLI-3.0-002
    std::cerr << "nsx verify: --wave path '" << raw
              << "' must end with .vcd or .json\n";
    return false;
  }
  cfg.wavePath = raw;
  return true;
}

bool takeNextVerifyValue(const std::vector<std::string> &args, size_t &idx,
                         const char *flagName, std::string &valOut) {
  if (idx + 1U >= args.size() || args[idx + 1U].empty()) {
    // @req CLI-1.4-006
    // @req CLI-3.0-002
    std::cerr << "nsx verify: missing value for '" << flagName << "'\n";
    return false;
  }
  valOut = args[++idx];
  return true;
}

bool applyTopArg(const std::string &raw, std::string &topOut) {
  if (raw.empty() || !isValidNsxIdentifier(raw)) {
    // @req CLI-1.4-006
    // @req CLI-3.0-002
    std::cerr << "nsx verify: invalid --top module identifier '" << raw
              << "'\n";
    return false;
  }
  topOut = raw;
  return true;
}

bool parseAttachedVerifyFlag(const std::string &a, VerifyCmdConfig &cfg,
                             bool &matched) {
  matched = true;
  if (a.rfind("--top=", 0) == 0)
    return applyTopArg(a.substr(6), cfg.topOverride);
  if (a.rfind("--bound=", 0) == 0)
    return applyBoundArg(a.substr(8), cfg.bound);
  if (a.rfind("--wave=", 0) == 0)
    return applyWaveArg(a.substr(7), cfg);
  if (a.rfind("--emit-smt2=", 0) == 0) {
    cfg.emitSmt2Path = a.substr(12);
    if (cfg.emitSmt2Path.empty()) {
      std::cerr << "nsx verify: empty --emit-smt2 path\n";
      return false;
    }
    return true;
  }
  matched = false;
  return true;
}

bool parseValuedVerifyFlag(const std::vector<std::string> &args, size_t &idx,
                           VerifyCmdConfig &cfg, bool &matched) {
  const std::string &a = args[idx];
  matched = true;
  std::string val;
  if (a == "--top") {
    return takeNextVerifyValue(args, idx, "--top", val) &&
           applyTopArg(val, cfg.topOverride);
  }
  if (a == "--bound") {
    return takeNextVerifyValue(args, idx, "--bound", val) &&
           applyBoundArg(val, cfg.bound);
  }
  if (a == "--wave") {
    return takeNextVerifyValue(args, idx, "--wave", val) &&
           applyWaveArg(val, cfg);
  }
  if (a == "--emit-smt2")
    return takeNextVerifyValue(args, idx, "--emit-smt2", cfg.emitSmt2Path);
  matched = false;
  return true;
}

bool parseSingleVerifyArg(const std::vector<std::string> &args, size_t &idx,
                          VerifyCmdConfig &cfg) {
  const std::string &a = args[idx];
  if (a == "--prove") {
    cfg.prove = true;
    return true;
  }
  if (a == "--json") {
    cfg.jsonStdout = true;
    return true;
  }
  bool matched = false;
  if (!parseAttachedVerifyFlag(a, cfg, matched))
    return false;
  if (matched)
    return true;
  if (!parseValuedVerifyFlag(args, idx, cfg, matched))
    return false;
  if (matched)
    return true;
  if (!a.empty() && a[0] == '-') {
    // @req CLI-3.0-002
    std::cerr << "nsx verify: unknown option '" << a << "'\n";
    return false;
  }
  cfg.directFiles.push_back(a);
  return true;
}

// @req CLI-1.4-002
// @req CLI-1.4-004
// @req CLI-1.4-006
bool parseVerifyArgs(const std::vector<std::string> &args,
                     VerifyCmdConfig &cfg) {
  cfg = VerifyCmdConfig{};
  for (size_t i = 0; i < args.size(); ++i) {
    if (!parseSingleVerifyArg(args, i, cfg))
      return false;
  }
  if (cfg.jsonStdout && cfg.emitSmt2Path == "-") {
    // @req CLI-1.4-006
    // @req CLI-3.0-002
    std::cerr << "nsx verify: --json cannot be combined with '--emit-smt2 -' "
                 "on stdout\n";
    return false;
  }
  return true;
}

// @req CLI-1.4-001
int loadVerifyInputs(const VerifyCmdConfig &cfg,
                     nsx::cli::ScopedWorkDir &cwdGuard,
                     fs::path &diagBaseDirOut,
                     std::vector<std::string> &sourcesOut,
                     FrontendCompileOptions &feOpts) {
  feOpts.checkOnly = true;
  if (!cfg.directFiles.empty()) {
    feOpts.topName = cfg.topOverride;
    sourcesOut = cfg.directFiles;
    return 0;
  }

  Manifest m;
  std::string err;
  // @req CLI-1.0-007
  if (!findAndLoadManifest(m, err)) {
    std::cerr << "nsx verify: " << err << "\n";
    return 2;
  }
  ResolvedBuildPlan plan;
  // @req CLI-1.1-009
  if (!resolveBuildPlan(m, plan, err) ||
      !nsx::cli::applyManifestPlanEditions(m, plan, feOpts, err)) {
    std::cerr << "nsx verify: " << err << "\n";
    return 2;
  }
  // @req CLI-1.1-006
  feOpts.topName = !cfg.topOverride.empty() ? cfg.topOverride : m.top;
  for (const auto &inc : plan.includeDirs)
    feOpts.ppOpts.includeDirs.push_back(inc);
  if (!cwdGuard.enter(m.rootDir, err)) {
    std::cerr << "nsx verify: " << err << "\n";
    return 2;
  }
  diagBaseDirOut = m.rootDir;
  sourcesOut = std::move(plan.compileSources);
  return 0;
}

bool emitVerifyArtifacts(const fs::path &callerCwd, const VerifyCmdConfig &cfg,
                         const nsx::verify::ModuleVerificationResult &vRes) {
  // @req CLI-1.4-004
  if (!writeCliArtifactFile("nsx verify", callerCwd, cfg.emitSmt2Path,
                            vRes.smt2)) {
    return false;
  }

  // @req CLI-1.4-003
  if (!cfg.wavePath.empty()) {
    std::string waveErr;
    if (vRes.overallStatus == nsx::verify::OverallVerifyStatus::Violated) {
      std::string wavePayload;
      if (!nsx::verify::renderCounterexampleWaveform(vRes, cfg.waveFmt,
                                                     wavePayload, waveErr) ||
          !writeCliArtifactFile("nsx verify", callerCwd, cfg.wavePath,
                                wavePayload)) {
        if (!waveErr.empty())
          std::cerr << "nsx verify: " << waveErr << "\n";
        return false;
      }
    } else if (!nsx::verify::removeStaleWaveformFile(
                   resolveAgainstCallerCwd(callerCwd, cfg.wavePath).string(),
                   waveErr)) {
      std::cerr << "nsx verify: " << waveErr << "\n";
      return false;
    }
  }
  return true;
}

void emitVerifyFinalReport(const VerifyCmdConfig &cfg,
                           const nsx::verify::ModuleVerificationResult &vRes) {
  if (cfg.jsonStdout) {
    std::cout << nsx::verify::verificationResultToJson(vRes);
    return;
  }
  std::ostream &summaryOs = (cfg.emitSmt2Path == "-") ? std::cerr : std::cout;
  summaryOs << nsx::verify::formatVerificationSummaryLine("nsx verify", vRes);
}

// @req CLI-1.4-005
int cmdVerify(const std::vector<std::string> &args) {
  VerifyCmdConfig cfg;
  if (!parseVerifyArgs(args, cfg))
    return 2;

  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    std::cerr << "nsx verify: " << ec.message() << "\n";
    return 2;
  }

  nsx::cli::ScopedWorkDir cwdGuard;
  fs::path diagBaseDir = callerCwd;
  std::vector<std::string> compileSources;
  FrontendCompileOptions feOpts;
  int loadRc =
      loadVerifyInputs(cfg, cwdGuard, diagBaseDir, compileSources, feOpts);
  if (loadRc != 0)
    return loadRc;

  FrontendCompileResult feRes;
  std::string ioErr;
  if (!compileFilesToCoreIR(compileSources, feOpts, feRes, ioErr)) {
    // @req CLI-1.4-006
    std::cerr << "nsx verify: " << ioErr << "\n";
    return 2;
  }
  if (feRes.hadPreprocessIoError) {
    std::cerr << "nsx verify: " << feRes.preprocessIoError << "\n";
    return 2;
  }
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    // @req CLI-1.4-003
    nsx::cli::emitRichCliDiagnostics(diagBaseDir, feRes.diag.diags);
    if (cfg.jsonStdout) {
      std::cout << "{\"schema_version\":\"1.0\",\"passed\":false,"
                << "\"overall_status\":\"COMPILE_ERROR\",\"properties\":[],"
                << "\"diagnostics\":" << diagnosticsToJson(feRes.diag.diags)
                << "}\n";
    }
    return 1;
  }

  nsx::verify::VerifyOptions vOpts;
  vOpts.bound = cfg.bound;
  vOpts.prove = cfg.prove;
  vOpts.emitSmt2 = !cfg.emitSmt2Path.empty();
  auto vRes = nsx::verify::verifyCoreModule(*feRes.selectedModule, vOpts);
  for (const auto &vd : vRes.diagnostics)
    feRes.diag.diags.push_back(vd);
  // @req CLI-1.4-003
  nsx::cli::emitRichCliDiagnostics(diagBaseDir, feRes.diag.diags);

  if (!emitVerifyArtifacts(callerCwd, cfg, vRes))
    return 2;
  emitVerifyFinalReport(cfg, vRes);
  return vRes.passed() ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "nsx: missing subcommand\n";
    printHelp();
    return 1;
  }

  std::string cmd = argv[1];
  if (cmd == "--help" || cmd == "-h") {
    printHelp();
    return 0;
  }
  if (cmd == "--version") {
    std::cout << "nsx " << nsx::getNsxVersionString() << "\n";
    return 0;
  }

  std::vector<std::string> subArgs;
  for (int i = 2; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--help" || a == "-h") {
      printHelp();
      return 0;
    }
    subArgs.push_back(std::move(a));
  }

  if (cmd == "new")
    return cmdNew(subArgs);
  if (cmd == "fmt")
    return cmdFmt(subArgs);
  if (cmd == "lint")
    return cmdLint(subArgs);
  if (cmd == "check")
    return cmdCheckOrBuild(argv[0], subArgs, /*checkMode=*/true);
  if (cmd == "verify")
    return cmdVerify(subArgs);
  if (cmd == "sim")
    return nsx::cli::cmdSim(argv[0], subArgs);
  if (cmd == "test")
    return nsx::cli::cmdTest(argv[0], subArgs);
  if (cmd == "lec")
    return cmdLec(argv[0], subArgs);
  if (cmd == "diagram")
    return cmdDiagram(subArgs);
  if (cmd == "ppa")
    return cmdPpa(argv[0], subArgs);
  if (cmd == "mcp")
    return cmdMcp(argv[0], subArgs);
  if (cmd == "update")
    return cmdUpdate(argv[0], subArgs);
  if (cmd == "build")
    return cmdCheckOrBuild(argv[0], subArgs, /*checkMode=*/false);

  std::cerr << "nsx: unknown subcommand '" << cmd << "'\n";
  return 1;
}
