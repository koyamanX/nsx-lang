// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LSP_LSPWORKSPACE_H
#define NSX_LSP_LSPWORKSPACE_H

#include "nsx/Driver/Manifest.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/SemanticIndex.h"
#include "nsx/LSP/Json.h"
#include "nsx/LSP/TextPosition.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nsx::lsp {

struct OpenDocument {
  std::string uri;
  std::string filePath;
  std::string text;
  int version = 0;
};

struct CachedDiagnosticEntry {
  nsx::fe::Diagnostic raw;
  LspRange lspRange;
  JsonValue lspJson;
};

struct AnalysisUnitCache {
  std::string unitKey;
  std::string manifestPath;
  std::vector<std::string> sourcePaths;
  std::unordered_map<std::string, std::vector<std::string>> indexAliasesByKey;
  std::unordered_map<std::string, std::vector<CachedDiagnosticEntry>>
      diagsByKey;
  std::unordered_set<std::string> publishedUris;
  nsx::fe::FrontendAnalysisResult result;
};

class LspWorkspace {
public:
  void addWorkspaceRoot(const std::string &rootPath);

  std::vector<JsonValue> didOpen(std::string_view uri, int version,
                                 std::string text);
  std::vector<JsonValue> didChange(std::string_view uri, int version,
                                   const JsonValue &contentChanges);
  std::vector<JsonValue> didSave(std::string_view uri,
                                 const JsonValue *optionalText);
  std::vector<JsonValue> didClose(std::string_view uri);

  std::string resolveUriForPath(const std::string &filePath) const;
  bool getDocumentText(const std::string &filePath, std::string &textOut) const;

  const AnalysisUnitCache *ensureAnalyzed(const std::string &filePath);
  static std::vector<std::string>
  lookupIndexFileKeys(const AnalysisUnitCache &unit,
                      const std::string &filePath);

private:
  std::vector<std::string> workspaceRoots_;
  std::unordered_map<std::string, OpenDocument> openDocs_;
  std::unordered_map<std::string, std::string> preferredUriByKey_;
  std::unordered_map<std::string, AnalysisUnitCache> units_;
  std::unordered_map<std::string, std::unordered_set<std::string>>
      unitKeysByFileKey_;

  std::string findNearestManifestPath(const std::string &filePath) const;
  bool hasVirtualOrDiskFile(const std::string &filePath) const;
  void populateVirtualFiles(nsx::fe::FrontendAnalysisOptions &feOpts) const;
  void unregisterUnitFileMappings(const std::string &unitKey);
  bool isUriPublishedByOtherUnit(const std::string &uri,
                                 const std::string &ignoreUnitKey) const;
  JsonValue
  collectRemainingUnitsDiagnosticsForUri(const std::string &uri,
                                         const std::string &ignoreUnitKey) const;
  void eraseUnitAndCollectClears(const std::string &unitKey,
                                 std::vector<JsonValue> &notifsOut);
  const AnalysisUnitCache *selectBestCachedUnit(const std::string &normPath,
                                                const std::string &fileKey) const;
  CachedDiagnosticEntry buildCachedDiagnostic(const std::string &diagPath,
                                              const nsx::fe::Diagnostic &d) const;
  void
  populateManifestUnitSources(const nsx::driver::Manifest &rootManifest,
                              const std::string &normTarget,
                              AnalysisUnitCache &unit,
                              nsx::fe::FrontendAnalysisOptions &feOpts) const;
  void runManifestUnitBuffers(AnalysisUnitCache &unit,
                              nsx::fe::FrontendAnalysisOptions &feOpts) const;
  bool tryAnalyzeManifestUnit(const std::string &manifestPath,
                              const std::string &normTarget,
                              std::vector<JsonValue> &notifsOut);
  std::vector<JsonValue> analyzeSingleFileUnit(const std::string &normTarget);
  std::vector<JsonValue>
  analyzePrimaryUnitForFile(const std::string &normTarget,
                            std::string &builtUnitKeyOut);
  std::vector<JsonValue>
  rebuildExistingUnitByKey(const std::string &unitKey);
  std::vector<JsonValue>
  analyzeAndBuildNotifications(const std::string &filePath);
  std::vector<JsonValue>
  finalizeUnitNotifications(AnalysisUnitCache &unit,
                            const std::unordered_set<std::string> &prevUris,
                            const std::vector<std::string> &extraFiles);
};

} // namespace nsx::lsp

#endif // NSX_LSP_LSPWORKSPACE_H
