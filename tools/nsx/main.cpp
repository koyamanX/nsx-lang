// SPDX-License-Identifier: Apache-2.0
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
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Program.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <functional> // IWYU pragma: keep
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace nsx::driver;
using namespace nsx::fe;
using namespace nsx::format;

namespace {

void printHelp() {
  std::cout << "Usage: nsx <command> [options]\n\n"
            << "Commands:\n"
            << "  new <NAME>      Create a new NSX project directory\n"
            << "  fmt [options]   Format project files in build.sources and test.sources\n"
            << "                  (--check, --lines START:END [FILE])\n"
            << "  lint [options]  Run static quality checks (W5001..W5005) on project sources\n"
            << "                  (--deny-warnings, --diagnostics-json FILE)\n"
            << "  check [options] Run syntax and semantic checks on project sources\n"
            << "                  (-O0, -O1, -O2, --debug)\n"
            << "  verify [opts]   Run implicit safety BMC / k-induction verification\n"
            << "                  (--top NAME, --bound K, --prove, --wave FILE,\n"
            << "                   --emit-smt2 FILE, --json [FILE...])\n"
            << "  build [options] Compile project sources to target/<package.name>.sv\n"
            << "                  (-O0, -O1, -O2, --debug, --emit-debug-map FILE)\n\n"
            << "Options:\n"
            << "  --help, -h      Show this help message\n"
            << "  --version       Show version information\n";
}

#ifdef _WIN32
constexpr const char *kNsxcExeName = "nsxc.exe";
#else
constexpr const char *kNsxcExeName = "nsxc";
#endif

std::string findNsxc(const char *argv0) {
  if (const char *envPath = std::getenv("NSXC")) {
    if (envPath[0] != '\0' && llvm::sys::fs::can_execute(envPath))
      return envPath;
  }
  void *mainAddr = reinterpret_cast<void *>(&findNsxc);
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

struct BuildInvokeOptions {
  bool checkMode = false;
  std::vector<std::string> extraNsxcFlags;
};

void buildNsxcInvocationArgs(const std::string &nsxc, const Manifest &m,
                             const ResolvedBuildPlan &plan,
                             const BuildInvokeOptions &invokeOpts,
                             std::vector<std::string> &ownedArgs) {
  ownedArgs.push_back(nsxc);
  for (const auto &opt : m.options)
    ownedArgs.push_back(opt);
  // @req CLI-1.0-005
  // @req CLI-1.0-006
  // @req CLI-2.0-012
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
  std::string nsxc = findNsxc(argv0);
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
                     "\"\n\n[build]\nsources = [\"src/main.nsx\"]\n";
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
  bool hasLineRange = false;
  bool hasTargetFile = false;
  int startLine = 0;
  int endLine = 0;
  std::string targetFile;
};

bool parseSignedInt(const std::string &s, int &out) {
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

bool parseLineRangeSpec(const std::string &spec, int &startOut, int &endOut) {
  size_t colon = spec.find(':');
  if (colon == std::string::npos ||
      spec.find(':', colon + 1) != std::string::npos) {
    return false;
  }
  return parseSignedInt(spec.substr(0, colon), startOut) &&
         parseSignedInt(spec.substr(colon + 1), endOut);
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
    }
  }
  return ppOpts;
}

// @req CLI-1.0-009
// @req CLI-1.2-003
bool loadAndCheckFmtSources(const Manifest &m,
                            const std::vector<std::string> &depIncludeDirs,
                            std::vector<FmtFile> &files) {
  std::vector<std::string> targets = collectFormatSources(m);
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
            << "' is not listed in build.sources or test.sources\n";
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
  if (!loadAndCheckFmtSources(m, plan.includeDirs, files))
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
    if (tok.rfind("--", 0) != 0 || i + 1U >= manifestOpts.size()) {
      errOut = "invalid build.options entry '" + tok + "'";
      return false;
    }
    if (!applyFrontendSetting(tok.substr(2), manifestOpts[++i], feOpts, errOut))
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
  return applyManifestCircuitOptions(m.options, feOpts, errOut);
}

bool isPathWithinDir(const fs::path &candidate, const fs::path &dir) {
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

unsigned matchedDirDepth(const fs::path &candidate, const fs::path &dir) {
  if (!isPathWithinDir(candidate, dir))
    return 0U;
  unsigned depth = 0U;
  for (const auto &part : dir) {
    (void)part;
    ++depth;
  }
  return depth;
}

fs::path canonicalizeAgainstRoot(const fs::path &rootDir,
                                 const std::string &rawPath) {
  if (rawPath.empty())
    return {};
  fs::path p(rawPath);
  if (!p.is_absolute())
    p = rootDir / p;
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(p, ec);
  if (ec || canon.empty())
    return p.lexically_normal();
  return canon;
}

struct OwnPackageFilter {
  fs::path ownRoot;
  fs::path depsCacheDir;
  std::unordered_set<std::string> ownExplicitFiles;
  std::unordered_set<std::string> depExplicitFiles;
  std::vector<fs::path> externalDepRoots;

  bool isOwnFile(const Manifest &m, const std::string &diagFile) const {
    if (diagFile.empty())
      return true;
    fs::path canon = canonicalizeAgainstRoot(m.rootDir, diagFile);
    if (ownExplicitFiles.count(canon.string()) > 0)
      return true;
    if (depExplicitFiles.count(canon.string()) > 0)
      return false;
    if (isPathWithinDir(canon, depsCacheDir))
      return false;
    unsigned ownDepth = matchedDirDepth(canon, ownRoot);
    if (ownDepth == 0U)
      return false;
    unsigned maxDepDepth = 0U;
    for (const auto &depRoot : externalDepRoots)
      maxDepDepth = std::max(maxDepDepth, matchedDirDepth(canon, depRoot));
    return ownDepth > maxDepDepth;
  }
};

OwnPackageFilter buildOwnPackageFilter(const Manifest &m,
                                       const ResolvedBuildPlan &plan) {
  OwnPackageFilter filter;
  std::error_code ec;
  filter.ownRoot = fs::weakly_canonical(m.rootDir, ec);
  if (ec || filter.ownRoot.empty())
    filter.ownRoot = m.rootDir.lexically_normal();
  filter.depsCacheDir =
      canonicalizeAgainstRoot(m.rootDir, (fs::path("target") / ".deps").string());

  for (const auto &src : m.sources) {
    filter.ownExplicitFiles.insert(
        canonicalizeAgainstRoot(m.rootDir, src).string());
  }
  for (size_t i = 0; i + 1 < plan.packages.size(); ++i) {
    const Manifest &depPkg = plan.packages[i];
    for (const auto &depSrc : depPkg.sources) {
      filter.depExplicitFiles.insert(
          canonicalizeAgainstRoot(depPkg.rootDir, depSrc).string());
    }
    fs::path depRoot = fs::weakly_canonical(depPkg.rootDir, ec);
    if (ec || depRoot.empty())
      depRoot = depPkg.rootDir.lexically_normal();
    if (depRoot != filter.ownRoot)
      filter.externalDepRoots.push_back(std::move(depRoot));
  }
  return filter;
}

void printRichLintDiagnostics(const Manifest &m,
                              const std::vector<Diagnostic> &diags) {
  std::unordered_map<std::string, std::string> sourceCache;
  for (const auto &d : diags) {
    std::string_view srcView;
    if (!d.loc.file.empty()) {
      auto it = sourceCache.find(d.loc.file);
      if (it == sourceCache.end()) {
        std::string loaded;
        std::string ioErr;
        fs::path p = fs::path(d.loc.file).is_absolute()
                         ? fs::path(d.loc.file)
                         : (m.rootDir / d.loc.file);
        (void)readTextFile(p, loaded, ioErr);
        it = sourceCache.emplace(d.loc.file, std::move(loaded)).first;
      }
      srcView = it->second;
    }
    // @req CLI-3.0-001
    std::cerr << formatDiagnosticRich(d, srcView);
  }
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

  OwnPackageFilter ownFilter = buildOwnPackageFilter(m, plan);
  std::vector<Diagnostic> emittedDiags;
  emittedDiags.reserve(feRes.diag.diags.size());
  bool hasError = feRes.diag.hasError;
  bool hasWarning = false;
  for (const auto &d : feRes.diag.diags) {
    if (d.severity != DiagnosticSeverity::Error &&
        !ownFilter.isOwnFile(m, d.loc.file)) {
      continue;
    }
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

  printRichLintDiagnostics(m, emittedDiags);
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
    if (!invokeOut.checkMode && a == "--emit-debug-map") {
      if (i + 1U >= args.size() || args[i + 1U].empty()) {
        // @req CLI-3.0-002
        std::cerr << "nsx build: missing value for '--emit-debug-map'\n";
        return false;
      }
      invokeOut.extraNsxcFlags.emplace_back("--emit-debug-map");
      invokeOut.extraNsxcFlags.push_back(
          resolveDebugMapArgForNsxc(callerCwd, args[++i]));
      continue;
    }
    if (!invokeOut.checkMode && a.rfind("--emit-debug-map=", 0) == 0) {
      std::string val = a.substr(17);
      if (val.empty()) {
        // @req CLI-3.0-002
        std::cerr << "nsx build: empty value for '--emit-debug-map'\n";
        return false;
      }
      invokeOut.extraNsxcFlags.emplace_back("--emit-debug-map");
      invokeOut.extraNsxcFlags.push_back(
          resolveDebugMapArgForNsxc(callerCwd, val));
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

struct ScopedWorkDir {
  fs::path prev;
  bool active = false;

  bool enter(const fs::path &target, std::string &errOut) {
    std::error_code ec;
    prev = fs::current_path(ec);
    if (ec) {
      errOut = ec.message();
      return false;
    }
    fs::current_path(target, ec);
    if (ec) {
      errOut = "cannot enter directory '" + target.string() +
               "': " + ec.message();
      return false;
    }
    active = true;
    return true;
  }

  ~ScopedWorkDir() {
    if (active) {
      std::error_code ec;
      fs::current_path(prev, ec);
    }
  }
};

bool applyBoundArg(const std::string &raw, unsigned &boundOut) {
  int val = 0;
  if (!parseSignedInt(raw, val) || val < 0 || val > 10000) {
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

void emitRichVerifyDiagnostics(const std::vector<Diagnostic> &diags) {
  // @req CLI-1.4-003
  // @req CLI-3.0-001
  std::map<std::string, std::string> cachedFiles;
  const std::string blank;
  for (const auto &d : diags) {
    const std::string *textPtr = &blank;
    if (!d.loc.file.empty()) {
      auto it = cachedFiles.find(d.loc.file);
      if (it == cachedFiles.end()) {
        std::string content;
        std::string err;
        if (!readTextFile(d.loc.file, content, err))
          content.clear();
        it = cachedFiles.emplace(d.loc.file, std::move(content)).first;
      }
      textPtr = &it->second;
    }
    std::cerr << formatDiagnosticRich(d, *textPtr);
  }
}

fs::path resolveCallerPath(const fs::path &callerCwd, const std::string &raw) {
  fs::path p(raw);
  return p.is_absolute() ? p : (callerCwd / p).lexically_normal();
}

bool writeVerifyArtifact(const fs::path &callerCwd, const std::string &rawDest,
                         const std::string &payload) {
  if (rawDest.empty())
    return true;
  if (rawDest == "-") {
    std::cout << payload;
    std::cout.flush();
    return static_cast<bool>(std::cout);
  }
  fs::path dst = resolveCallerPath(callerCwd, rawDest);
  if (dst.has_parent_path()) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
  }
  std::string err;
  if (!writeTextFile(dst, payload, err)) {
    std::cerr << "nsx verify: " << err << "\n";
    return false;
  }
  return true;
}

// @req CLI-1.4-001
int loadVerifyInputs(const VerifyCmdConfig &cfg, ScopedWorkDir &cwdGuard,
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
      !applyManifestCircuitOptions(m.options, feOpts, err)) {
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
  sourcesOut = std::move(plan.compileSources);
  return 0;
}

bool emitVerifyArtifacts(const fs::path &callerCwd, const VerifyCmdConfig &cfg,
                         const nsx::verify::ModuleVerificationResult &vRes) {
  // @req CLI-1.4-004
  if (!writeVerifyArtifact(callerCwd, cfg.emitSmt2Path, vRes.smt2))
    return false;

  // @req CLI-1.4-003
  if (!cfg.wavePath.empty()) {
    std::string waveErr;
    if (vRes.overallStatus == nsx::verify::OverallVerifyStatus::Violated) {
      std::string wavePayload;
      if (!nsx::verify::renderCounterexampleWaveform(vRes, cfg.waveFmt,
                                                     wavePayload, waveErr) ||
          !writeVerifyArtifact(callerCwd, cfg.wavePath, wavePayload)) {
        if (!waveErr.empty())
          std::cerr << "nsx verify: " << waveErr << "\n";
        return false;
      }
    } else if (!nsx::verify::removeStaleWaveformFile(
                   resolveCallerPath(callerCwd, cfg.wavePath).string(),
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

  ScopedWorkDir cwdGuard;
  std::vector<std::string> compileSources;
  FrontendCompileOptions feOpts;
  int loadRc = loadVerifyInputs(cfg, cwdGuard, compileSources, feOpts);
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
    emitRichVerifyDiagnostics(feRes.diag.diags);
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
  emitRichVerifyDiagnostics(feRes.diag.diags);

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
  if (cmd == "build")
    return cmdCheckOrBuild(argv[0], subArgs, /*checkMode=*/false);

  std::cerr << "nsx: unknown subcommand '" << cmd << "'\n";
  return 1;
}
