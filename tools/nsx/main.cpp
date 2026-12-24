// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Program.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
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
            << "  check           Run syntax and semantic checks on project sources\n"
            << "  build           Compile project sources to target/<package.name>.sv\n\n"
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

void buildNsxcInvocationArgs(const std::string &nsxc, const Manifest &m,
                             const ResolvedBuildPlan &plan, bool checkMode,
                             std::vector<std::string> &ownedArgs) {
  ownedArgs.push_back(nsxc);
  for (const auto &opt : m.options)
    ownedArgs.push_back(opt);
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
  if (checkMode) {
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
                        const ResolvedBuildPlan &plan, bool checkMode) {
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
  if (!checkMode && !targetDirExisted) {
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
  buildNsxcInvocationArgs(nsxc, m, plan, checkMode, ownedArgs);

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
    if (!checkMode && !targetDirExisted) {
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

int cmdCheckOrBuild(const char *argv0, const std::vector<std::string> &args,
                    bool checkMode) {
  if (!args.empty()) {
    // @req CLI-3.0-002
    std::cerr << "nsx " << (checkMode ? "check" : "build")
              << ": unexpected argument '" << args.front() << "'\n";
    return 1;
  }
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
  return runNsxcWithManifest(argv0, m, plan, checkMode);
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
    std::cout << "nsx 0.1.0\n";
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
  if (cmd == "check")
    return cmdCheckOrBuild(argv[0], subArgs, /*checkMode=*/true);
  if (cmd == "build")
    return cmdCheckOrBuild(argv[0], subArgs, /*checkMode=*/false);

  std::cerr << "nsx: unknown subcommand '" << cmd << "'\n";
  return 1;
}
