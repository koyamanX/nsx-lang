// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DRIVER_SOURCEDRIVER_H
#define NSX_DRIVER_SOURCEDRIVER_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Token.h"

#include <filesystem>
#include <string>
#include <vector>

namespace nsx::driver {

/// Reads an entire text file in binary mode into `out`.
bool readTextFile(const std::filesystem::path &path, std::string &out,
                  std::string &errOut);

/// Writes `content` to `path` in binary mode, truncating any prior file.
bool writeTextFile(const std::filesystem::path &path, const std::string &content,
                   std::string &errOut);

/// Checks NSX/NSL non-reserved identifier validity (no "__").
bool isValidNsxIdentifier(const std::string &s);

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
                            std::vector<std::string> &reqIds);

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

/// Reads and preprocesses multiple input files, concatenating output into `bundleOut`.
bool preprocessFilesToBundle(const std::vector<std::string> &inputFiles,
                             const nsx::fe::PreprocessorOptions &options,
                             nsx::fe::DiagnosticEngine &diag,
                             std::vector<std::string> &reqIds,
                             std::string &bundleOut,
                             std::string &ioErrOut);

} // namespace nsx::driver

#endif // NSX_DRIVER_SOURCEDRIVER_H
