// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DRIVER_SOURCEDRIVER_H
#define NSX_DRIVER_SOURCEDRIVER_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/SemanticIndex.h"
#include "nsx/Frontend/StructuredIR.h"
#include "nsx/Frontend/Token.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace nsx::driver {

struct FrontendCompileOptions {
  nsx::fe::CompileConfig config;
  nsx::fe::PreprocessorOptions ppOpts;
  std::string topName;
  bool checkOnly = false;
  bool buildSemanticIndex = false;
  bool buildStructuredIR = false;
  bool recordCliReqIds = false;
  bool usedClockResetFlag = false;
  bool usedResetPolarityFlag = false;
  bool usedCustomClkRstNames = false;
  bool usedTargetFlag = false;
  bool usedCompatFlag = false;
  bool usedEditionFlag = false;
  bool usedOptOrDebugFlag = false;
  bool usedEmitFlag = false;
};

struct FrontendCompileResult {
  nsx::fe::SourceUnitAST ast;
  nsx::fe::CoreProgram program;
  nsx::fe::StructuredProgram structuredProgram;
  nsx::fe::SemanticIndex index;
  const nsx::fe::CoreModule *selectedModule = nullptr;
  nsx::fe::DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  std::vector<std::string> includedFiles;
  std::vector<std::string> readMemFiles;
  std::string preprocessIoError;
  bool hadPreprocessIoError = false;
};

struct ArtifactPathEntry {
  std::string label;
  std::string path;
};

struct ParsedSourcesOutput {
  nsx::fe::SourceUnitAST ast;
  std::vector<std::string> includedFiles;
  std::string ioError;
};

struct PreprocessBundleOutput {
  std::string bundle;
  std::vector<std::string> includedFiles;
  std::string ioError;
};

/// Reads an entire text file in binary mode into `out`.
bool readTextFile(const std::filesystem::path &path, std::string &out,
                  std::string &errOut);

/// Writes `content` to `path` in binary mode, truncating any prior file.
bool writeTextFile(const std::filesystem::path &path, const std::string &content,
                   std::string &errOut);

/// Resolves `p` for file-alias checks without requiring `p` to exist on disk.
/// Sets `resolvedOk` to false if symlink expansion exceeds the hop bound or
/// encounters an OS error.
std::filesystem::path resolvePathForAliasCheck(std::filesystem::path p,
                                               bool &resolvedOk);
std::filesystem::path resolvePathForAliasCheck(std::filesystem::path p);

/// Returns true when `a` and `b` refer to the same non-null-sink file path.
bool pathsAliasSameFile(const std::filesystem::path &a,
                        const std::filesystem::path &b);

/// Verifies that `outputPath` (when non-empty and not stdout `"-"`) is
/// resolvable and does not alias any input or active destination in `candidates`.
bool checkArtifactNoPathCollisions(
    std::string_view artifactLabel, const std::string &outputPath,
    const std::vector<ArtifactPathEntry> &candidates, std::string &errOut);

/// Verifies that `debugMapPath` (when non-empty and not stdout `"-"`) is
/// resolvable and does not alias any input or active destination in `candidates`.
bool checkDebugMapNoPathCollisions(
    const std::string &debugMapPath,
    const std::vector<ArtifactPathEntry> &candidates, std::string &errOut);

/// Validates an auto-derived `<output>.debug.json` path before codegen,
/// refusing symlinks, non-regular files, multi-linked files, and pre-existing
/// files that do not carry an NSX debug-map JSON header.
bool checkAutoDerivedDebugMapDestination(const std::filesystem::path &mapPath,
                                         std::string &errOut);

/// Publishes `content` to an auto-derived `<output>.debug.json` path via an
/// exclusively created sibling temporary file, refusing symlinks, non-regular
/// files, multi-linked files, and pre-existing non-debug-map files. Uses
/// no-replace publication when the destination was absent and atomic
/// replacement for validated maps. Non-map identity validation targets
/// single-writer / non-concurrent invocations and does not synchronize against
/// concurrent external writers replacing the destination between validation
/// and publication.
bool writeAutoDerivedDebugMapFile(const std::filesystem::path &mapPath,
                                  const std::string &content,
                                  std::string &errOut);

/// Collects resolved filesystem paths of existing `$readmemh`/`$readmemb`
/// files recorded in `cache`.
std::vector<std::string>
collectExistingReadMemPaths(const nsx::fe::ReadMemSnapshotCache &cache);

/// Checks NSX/NSL non-reserved identifier validity (no "__").
bool isValidNsxIdentifier(const std::string &s);
bool isValidNsxIdentifier(const std::string &s,
                          nsx::fe::CompatMode compatMode);

/// Replaces internal __nsx_svkw_<ident> placeholders with IEEE 1800 `\ident ` escaped identifiers.
void unescapeCompatSvKeywords(std::string &svText);

/// Remaps a preprocessed SourceLoc back to its original file and line if available.
void remapPreprocessedLoc(const nsx::fe::PreprocessResult &pp,
                          nsx::fe::SourceLoc &loc);

/// Runs preprocessing and lexing on an in-memory source buffer and remaps locations.
std::vector<nsx::fe::Token>
preprocessAndTokenizeSource(const std::string &filename,
                            const std::string &source,
                            const nsx::fe::PreprocessorOptions &options,
                            nsx::fe::DiagnosticEngine &diag,
                            std::vector<std::string> &reqIds,
                            std::string *ppIoErrOut = nullptr);

/// Preprocesses, tokenizes, and syntax-parses a single in-memory source buffer.
nsx::fe::SourceUnitAST
parseSingleSourceSyntax(const std::string &filename, const std::string &source,
                        const nsx::fe::PreprocessorOptions &options,
                        nsx::fe::DiagnosticEngine &diag,
                        std::vector<std::string> &reqIds);

/// Reads, preprocesses, tokenizes, and parses multiple input files as one unit.
bool parseSourceFiles(const std::vector<std::string> &inputFiles,
                      const nsx::fe::PreprocessorOptions &options,
                      nsx::fe::DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds,
                      nsx::fe::SourceUnitAST &astOut,
                      std::string &ioErrOut);

/// Reads, preprocesses, tokenizes, and parses multiple input files, recording
/// resolved `#include` header paths in `out.includedFiles`.
bool parseSourceFiles(const std::vector<std::string> &inputFiles,
                      const nsx::fe::PreprocessorOptions &options,
                      nsx::fe::DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds,
                      ParsedSourcesOutput &out);

/// Reads and preprocesses multiple input files, concatenating output into `bundleOut`.
bool preprocessFilesToBundle(const std::vector<std::string> &inputFiles,
                             const nsx::fe::PreprocessorOptions &options,
                             nsx::fe::DiagnosticEngine &diag,
                             std::vector<std::string> &reqIds,
                             std::string &bundleOut,
                             std::string &ioErrOut);

/// Reads and preprocesses multiple input files, recording resolved `#include`
/// header paths in `out.includedFiles`.
bool preprocessFilesToBundle(const std::vector<std::string> &inputFiles,
                             const nsx::fe::PreprocessorOptions &options,
                             nsx::fe::DiagnosticEngine &diag,
                             std::vector<std::string> &reqIds,
                             PreprocessBundleOutput &out);

/// Preprocesses readable `inputFiles` with a scratch diagnostic engine to
/// collect all resolved `#include` header paths into `includedFilesOut`.
void collectIncludedFilesBestEffort(
    const std::vector<std::string> &inputFiles,
    const nsx::fe::PreprocessorOptions &options,
    std::vector<std::string> &includedFilesOut);

/// Applies a standalone `-O0` / `-O1` / `-O2` / `--debug` CLI flag with last-flag-wins semantics.
bool applyOptOrDebugFlag(std::string_view arg, nsx::fe::CompileConfig &cfg);

/// Returns true if `arg` begins with `-O` (`-O`, `-O3`, `-Os`, etc.) and is not `-O0`/`-O1`/`-O2`.
bool isInvalidOptimizationFlag(std::string_view arg);

/// Computes the default `.debug.json` companion path for a SystemVerilog output path.
std::string defaultDebugMapPathForOutput(const std::string &outputPath);

/// Applies a single frontend configuration key/value pair to `opts`.
bool applyFrontendSetting(std::string_view key, std::string_view value,
                          FrontendCompileOptions &opts, std::string &errOut);

/// Records initial CLI/session requirement IDs into `reqIds` prior to elaboration.
void recordFrontendCliReqIds(const FrontendCompileOptions &opts,
                             size_t inputFileCount,
                             std::vector<std::string> &reqIds);

/// Adds a `NAME` or `NAME=VALUE` preprocessor macro definition to `ppOpts`.
void addPreprocessorDefineSpec(nsx::fe::PreprocessorOptions &ppOpts,
                               const std::string &spec);

/// Returns true if `diag` contains any preprocessor or lexer error.
bool hasPreprocOrLexError(const nsx::fe::DiagnosticEngine &diag);

/// Selects the target module matching `topName`, or the last module when empty.
const nsx::fe::CoreModule *
selectTargetCoreModule(const nsx::fe::CoreProgram &prog,
                       const std::string &topName);

/// Applies synth-target simulation filtering, top-module validation, and selection.
void finalizeFrontendProgram(const FrontendCompileOptions &opts,
                             const std::string &primaryFile,
                             size_t astModuleCount,
                             FrontendCompileResult &res);

/// Compiles a single in-memory NSX/NSL source buffer to finalized CoreIR.
FrontendCompileResult
compileSourceToCoreIR(const std::string &filename, const std::string &source,
                      const FrontendCompileOptions &opts);

struct OutputDestinationSpec {
  const char *flagName = "";
  std::string path;
  bool dashIsStdout = false;
};

/// Rejects colliding file or stdout ('-') destinations across distinct CLI flags.
bool validateDistinctOutputPaths(
    const std::vector<OutputDestinationSpec> &specs, std::string &errOut);

/// Compiles one or more on-disk NSX/NSL files to finalized CoreIR.
bool compileFilesToCoreIR(const std::vector<std::string> &inputFiles,
                          const FrontendCompileOptions &opts,
                          FrontendCompileResult &out, std::string &ioErrOut);

} // namespace nsx::driver

#endif // NSX_DRIVER_SOURCEDRIVER_H
