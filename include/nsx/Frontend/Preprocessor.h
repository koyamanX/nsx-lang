// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_PREPROCESSOR_H
#define NSX_FRONTEND_PREPROCESSOR_H

#include "nsx/Frontend/Diagnostic.h"

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::fe {

struct PreprocessorOptions {
  PreprocessorOptions();
  ~PreprocessorOptions();
  PreprocessorOptions(const PreprocessorOptions &);
  PreprocessorOptions &operator=(const PreprocessorOptions &);
  PreprocessorOptions(PreprocessorOptions &&) noexcept;
  PreprocessorOptions &operator=(PreprocessorOptions &&) noexcept;

  std::vector<std::string> includeDirs;
  std::vector<std::pair<std::string, std::string>> defines;
  std::vector<std::string> undefs;
  std::unordered_map<std::string, std::string> virtualFiles;
  std::unordered_map<std::string, LanguageEdition> fileEditions;
  std::unordered_map<std::string, std::string> filePackages;
  std::string defaultPackageName;
  CompatMode compatMode = CompatMode::Strict;
  LanguageEdition edition = LanguageEdition::V1_0;
};

LanguageEdition resolveFileEditionInOpts(const std::string &filename,
                                         const PreprocessorOptions &options);
std::string resolveFilePackageInOpts(const std::string &filename,
                                     const PreprocessorOptions &options);

struct SourceLineOrigin {
  std::string file;
  int line = 1;
};

struct PreprocessResult {
  std::string text;
  std::string ioErrorMessage;
  std::vector<SourceLineOrigin> lineOrigins;
  std::vector<std::string> includedFiles;
  bool used = false;
  bool hadIoError = false;
};

PreprocessResult preprocessSource(const std::string &filename,
                                  const std::string &source,
                                  const PreprocessorOptions &options,
                                  DiagnosticEngine &diag,
                                  std::vector<std::string> &reqIds);

} // namespace nsx::fe

#endif // NSX_FRONTEND_PREPROCESSOR_H
