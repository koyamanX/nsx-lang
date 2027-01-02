// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/LspWorkspace.h"

#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/SemanticIndex.h"
#include "nsx/LSP/Json.h"
#include "nsx/LSP/JsonRpc.h"
#include "nsx/LSP/TextPosition.h"
#include "nsx/LSP/Uri.h"
#include "nsx/Lint/Lint.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::lsp {

namespace {

std::string lowerExtension(const std::string &filePath) {
  std::string ext = fs::path(filePath).extension().string();
  for (char &ch : ext)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return ext;
}

bool isNsxSourceExtension(const std::string &filePath) {
  std::string ext = lowerExtension(filePath);
  return ext == ".nsx" || ext == ".nsl";
}

bool isNslExtension(const std::string &filePath) {
  return lowerExtension(filePath) == ".nsl";
}

int diagnosticSeverityToLsp(nsx::fe::DiagnosticSeverity sev) {
  switch (sev) {
  case nsx::fe::DiagnosticSeverity::Error:
    return 1;
  case nsx::fe::DiagnosticSeverity::Warning:
    return 2;
  case nsx::fe::DiagnosticSeverity::Info:
    return 3;
  case nsx::fe::DiagnosticSeverity::Hint:
    return 4;
  }
  return 1;
}

std::string formatLspDiagnosticMessage(const nsx::fe::Diagnostic &d) {
  std::string msg = d.reason;
  if (!d.fixits.empty() && !d.fixits.front().description.empty()) {
    msg += " (help: ";
    msg += d.fixits.front().description;
    msg.push_back(')');
  }
  if (!d.reqId.empty()) {
    msg += " [";
    msg += d.reqId;
    msg.push_back(']');
  }
  return msg;
}

void applyIncrementalChange(std::string &docText, const JsonValue &changeObj) {
  const JsonValue *textVal = changeObj.find("text");
  if (!textVal || !textVal->isString())
    return;
  const JsonValue *rangeVal = changeObj.find("range");
  if (!rangeVal || rangeVal->isNull()) {
    docText = textVal->strVal();
    return;
  }
  LspRange editRange;
  if (!parseLspRange(*rangeVal, editRange))
    return;
  size_t startOff = lspPositionToByteOffset(docText, editRange.start);
  size_t endOff =
      std::max(lspPositionToByteOffset(docText, editRange.end), startOff);
  docText.replace(startOff, endOff - startOff, textVal->strVal());
}

void appendUniqueNormalizedPath(const fs::path &baseDir,
                                const std::string &rawRelOrAbs,
                                std::unordered_set<std::string> &seenKeys,
                                std::vector<std::string> &outPaths) {
  fs::path p(rawRelOrAbs);
  if (p.is_relative() && !baseDir.empty())
    p = baseDir / p;
  std::string norm = normalizeFilePath(p.string());
  std::string key = canonicalPathKey(norm);
  if (!norm.empty() && seenKeys.insert(key).second)
    outPaths.push_back(std::move(norm));
}

void appendUniqueDir(const fs::path &dir,
                     std::unordered_set<std::string> &seenKeys,
                     std::vector<std::string> &outDirs) {
  std::string norm = normalizeFilePath(dir.string());
  std::string key = canonicalPathKey(norm);
  if (!norm.empty() && seenKeys.insert(key).second)
    outDirs.push_back(std::move(norm));
}

void applyManifestOptionsToFrontend(const std::vector<std::string> &manifestOpts,
                                    bool hasTestSources,
                                    nsx::fe::FrontendAnalysisOptions &feOpts) {
  nsx::driver::FrontendCompileOptions drvOpts;
  std::string errDummy;
  for (size_t i = 0; i < manifestOpts.size(); ++i) {
    const std::string &opt = manifestOpts[i];
    if (nsx::driver::applyOptOrDebugFlag(opt, drvOpts.config))
      continue;
    if (opt.rfind("--compat=", 0) == 0) {
      nsx::driver::applyFrontendSetting("compat", opt.substr(9), drvOpts,
                                        errDummy);
      continue;
    }
    if (opt.rfind("--", 0) == 0 && i + 1 < manifestOpts.size()) {
      nsx::driver::applyFrontendSetting(opt.substr(2), manifestOpts[++i],
                                        drvOpts, errDummy);
      continue;
    }
    if (opt == "-compat" && i + 1 < manifestOpts.size()) {
      nsx::driver::applyFrontendSetting("compat", manifestOpts[++i], drvOpts,
                                        errDummy);
    }
  }
  feOpts.compile = drvOpts.config;
  feOpts.preprocessor.compatMode = drvOpts.ppOpts.compatMode;
  if (!drvOpts.usedTargetFlag || hasTestSources)
    feOpts.compile.target = nsx::fe::CompileTarget::Sim;
}

int extractManifestErrorLine(std::string_view errText) {
  static constexpr std::string_view kPrefix = "nsx.toml:";
  size_t pos = errText.find(kPrefix);
  if (pos == std::string_view::npos)
    return 1;
  pos += kPrefix.size();
  int acc = 0;
  bool anyDigit = false;
  while (pos < errText.size() && errText[pos] >= '0' && errText[pos] <= '9') {
    anyDigit = true;
    acc = (acc * 10) + static_cast<int>(errText[pos++] - '0');
  }
  return (anyDigit && acc >= 1) ? acc : 1;
}

void recordIndexFileAlias(
    const std::string &rawFile,
    std::unordered_map<std::string, std::vector<std::string>> &aliasesByKey) {
  if (rawFile.empty())
    return;
  std::string key = canonicalPathKey(rawFile);
  auto &vec = aliasesByKey[key];
  if (std::find(vec.begin(), vec.end(), rawFile) == vec.end())
    vec.push_back(rawFile);
}

void populateIndexAliases(AnalysisUnitCache &unit) {
  unit.indexAliasesByKey.clear();
  for (const auto &inc : unit.result.includedFiles)
    recordIndexFileAlias(inc, unit.indexAliasesByKey);
  for (const auto &sym : unit.result.index.symbols())
    recordIndexFileAlias(sym.declSpan.file, unit.indexAliasesByKey);
  for (const auto &ref : unit.result.index.references())
    recordIndexFileAlias(ref.refSpan.file, unit.indexAliasesByKey);
  for (const auto &expr : unit.result.index.expressions())
    recordIndexFileAlias(expr.loc.file, unit.indexAliasesByKey);
}

std::vector<std::string> collectUnitExtraFiles(const AnalysisUnitCache &unit,
                                               const std::string &normTarget) {
  std::vector<std::string> extraFiles = {normTarget};
  for (const auto &inc : unit.result.includedFiles)
    extraFiles.push_back(inc);
  for (const auto &kv : unit.indexAliasesByKey) {
    if (!kv.second.empty())
      extraFiles.push_back(kv.second.front());
  }
  return extraFiles;
}

void mergeNotificationsByUri(std::vector<JsonValue> &accum,
                             std::vector<JsonValue> &&batch) {
  for (auto &notif : batch) {
    const JsonValue *p = notif.find("params");
    const JsonValue *u = p ? p->find("uri") : nullptr;
    if (!u || !u->isString()) {
      accum.push_back(std::move(notif));
      continue;
    }
    std::string_view uri = u->asString();
    auto existingIt =
        std::find_if(accum.begin(), accum.end(), [&](const JsonValue &cur) {
          const JsonValue *cp = cur.find("params");
          const JsonValue *cu = cp ? cp->find("uri") : nullptr;
          return cu && cu->asString() == uri;
        });
    if (existingIt == accum.end()) {
      accum.push_back(std::move(notif));
    } else {
      const JsonValue *oldD = existingIt->find("params")->find("diagnostics");
      const JsonValue *newD = p->find("diagnostics");
      const bool oldEmpty = !oldD || oldD->asArray().empty();
      const bool newEmpty = !newD || newD->asArray().empty();
      if (oldEmpty || !newEmpty)
        *existingIt = std::move(notif);
    }
  }
}

bool notifListMentionsUri(const std::vector<JsonValue> &notifs,
                          std::string_view targetUri) {
  return std::any_of(notifs.begin(), notifs.end(), [&](const JsonValue &n) {
    const JsonValue *p = n.find("params");
    const JsonValue *u = p ? p->find("uri") : nullptr;
    return u && u->asString() == targetUri;
  });
}

std::vector<JsonValue> emitSortedDiagnosticsMap(
    std::unordered_map<std::string, JsonValue> &diagsArrayByUri) {
  std::vector<std::string> sortedUris;
  sortedUris.reserve(diagsArrayByUri.size());
  for (const auto &kv : diagsArrayByUri)
    sortedUris.push_back(kv.first);
  std::sort(sortedUris.begin(), sortedUris.end());

  std::vector<JsonValue> notifications;
  notifications.reserve(sortedUris.size());
  for (const auto &uri : sortedUris) {
    notifications.push_back(makeRpcNotification(
        "textDocument/publishDiagnostics",
        JsonValue::object({
            {"uri", uri},
            {"diagnostics", std::move(diagsArrayByUri[uri])},
        })));
  }
  return notifications;
}

JsonValue makeEmptyDiagnosticsNotif(const std::string &uri) {
  return makeRpcNotification("textDocument/publishDiagnostics",
                             JsonValue::object({
                                 {"uri", uri},
                                 {"diagnostics", JsonValue::array()},
                             }));
}

} // namespace

void LspWorkspace::addWorkspaceRoot(const std::string &rootPath) {
  std::string norm = normalizeFilePath(rootPath);
  if (norm.empty())
    return;
  std::string key = canonicalPathKey(norm);
  for (const auto &existing : workspaceRoots_) {
    if (canonicalPathKey(existing) == key)
      return;
  }
  workspaceRoots_.push_back(std::move(norm));
}

bool LspWorkspace::hasVirtualOrDiskFile(const std::string &filePath) const {
  std::string key = canonicalPathKey(filePath);
  if (openDocs_.find(key) != openDocs_.end())
    return true;
  std::error_code ec;
  return fs::is_regular_file(filePath, ec);
}

void LspWorkspace::populateVirtualFiles(
    nsx::fe::FrontendAnalysisOptions &feOpts) const {
  for (const auto &kv : openDocs_)
    feOpts.preprocessor.virtualFiles[kv.second.filePath] = kv.second.text;
}

std::string LspWorkspace::resolveUriForPath(const std::string &filePath) const {
  std::string key = canonicalPathKey(filePath);
  auto it = preferredUriByKey_.find(key);
  if (it != preferredUriByKey_.end())
    return it->second;
  return filePathToUri(filePath);
}

bool LspWorkspace::getDocumentText(const std::string &filePath,
                                   std::string &textOut) const {
  std::string key = canonicalPathKey(filePath);
  auto openIt = openDocs_.find(key);
  if (openIt != openDocs_.end()) {
    textOut = openIt->second.text;
    return true;
  }
  std::string ioErr;
  return nsx::driver::readTextFile(fs::path(filePath), textOut, ioErr);
}

void LspWorkspace::unregisterUnitFileMappings(const std::string &unitKey) {
  for (auto it = unitKeysByFileKey_.begin(); it != unitKeysByFileKey_.end();) {
    it->second.erase(unitKey);
    if (it->second.empty())
      it = unitKeysByFileKey_.erase(it);
    else
      ++it;
  }
}

bool LspWorkspace::isUriPublishedByOtherUnit(
    const std::string &uri, const std::string &ignoreUnitKey) const {
  return std::any_of(units_.begin(), units_.end(), [&](const auto &kv) {
    return kv.first != ignoreUnitKey &&
           kv.second.publishedUris.count(uri) > 0U;
  });
}

JsonValue LspWorkspace::collectRemainingUnitsDiagnosticsForUri(
    const std::string &uri, const std::string &ignoreUnitKey) const {
  JsonValue combined = JsonValue::array();
  std::string fileKey = canonicalPathKey(uriToFilePath(uri));
  if (fileKey.empty())
    return combined;
  std::unordered_set<std::string> seenPayloads;
  for (const auto &kv : units_) {
    if (kv.first == ignoreUnitKey ||
        kv.second.publishedUris.count(uri) == 0U) {
      continue;
    }
    auto dIt = kv.second.diagsByKey.find(fileKey);
    if (dIt == kv.second.diagsByKey.end())
      continue;
    for (const auto &entry : dIt->second) {
      std::string serialized = serializeJson(entry.lspJson);
      if (seenPayloads.insert(std::move(serialized)).second)
        combined.push(entry.lspJson);
    }
  }
  return combined;
}

void LspWorkspace::eraseUnitAndCollectClears(
    const std::string &unitKey, std::vector<JsonValue> &notifsOut) {
  auto it = units_.find(unitKey);
  if (it == units_.end())
    return;
  std::vector<std::string> orphaned(it->second.publishedUris.begin(),
                                    it->second.publishedUris.end());
  std::sort(orphaned.begin(), orphaned.end());
  unregisterUnitFileMappings(unitKey);
  units_.erase(it);
  for (const auto &u : orphaned) {
    if (!notifListMentionsUri(notifsOut, u)) {
      notifsOut.push_back(makeRpcNotification(
          "textDocument/publishDiagnostics",
          JsonValue::object({
              {"uri", u},
              {"diagnostics", collectRemainingUnitsDiagnosticsForUri(u, "")},
          })));
    }
  }
}

std::string
LspWorkspace::findNearestManifestPath(const std::string &filePath) const {
  if (filePath.empty())
    return {};
  fs::path cur = fs::path(filePath).parent_path();
  while (!cur.empty()) {
    std::string cand = normalizeFilePath((cur / "nsx.toml").string());
    if (hasVirtualOrDiskFile(cand))
      return cand;
    fs::path parent = cur.parent_path();
    if (parent == cur)
      break;
    cur = std::move(parent);
  }
  return {};
}

std::vector<JsonValue> LspWorkspace::didOpen(std::string_view uri, int version,
                                             std::string text) {
  std::string filePath = uriToFilePath(uri);
  if (filePath.empty())
    return {};
  std::string key = canonicalPathKey(filePath);
  preferredUriByKey_[key] = std::string(uri);
  openDocs_[key] =
      OpenDocument{std::string(uri), filePath, std::move(text), version};
  return analyzeAndBuildNotifications(filePath);
}

std::vector<JsonValue> LspWorkspace::didChange(std::string_view uri,
                                               int version,
                                               const JsonValue &contentChanges) {
  std::string filePath = uriToFilePath(uri);
  if (filePath.empty())
    return {};
  std::string key = canonicalPathKey(filePath);
  preferredUriByKey_[key] = std::string(uri);

  auto it = openDocs_.find(key);
  if (it == openDocs_.end()) {
    std::string diskText;
    getDocumentText(filePath, diskText);
    it = openDocs_
             .emplace(key, OpenDocument{std::string(uri), filePath,
                                        std::move(diskText), version})
             .first;
  }
  it->second.version = version;
  if (contentChanges.isArray()) {
    for (const auto &change : contentChanges.asArray()) {
      if (change.isObject())
        applyIncrementalChange(it->second.text, change);
    }
  }
  return analyzeAndBuildNotifications(filePath);
}

std::vector<JsonValue> LspWorkspace::didSave(std::string_view uri,
                                             const JsonValue *optionalText) {
  std::string filePath = uriToFilePath(uri);
  if (filePath.empty())
    return {};
  std::string key = canonicalPathKey(filePath);
  if (optionalText && optionalText->isString()) {
    auto it = openDocs_.find(key);
    if (it != openDocs_.end())
      it->second.text = optionalText->strVal();
  }
  return analyzeAndBuildNotifications(filePath);
}

std::vector<JsonValue> LspWorkspace::didClose(std::string_view uri) {
  std::string filePath = uriToFilePath(uri);
  if (filePath.empty())
    return {};
  std::string key = canonicalPathKey(filePath);
  std::string clientUri = resolveUriForPath(filePath);
  openDocs_.erase(key);

  std::error_code ec;
  if (fs::is_regular_file(filePath, ec) ||
      !findNearestManifestPath(filePath).empty()) {
    auto notifs = analyzeAndBuildNotifications(filePath);
    if (!notifListMentionsUri(notifs, clientUri))
      notifs.push_back(makeEmptyDiagnosticsNotif(clientUri));
    return notifs;
  }

  std::vector<std::string> affected;
  if (auto mapIt = unitKeysByFileKey_.find(key);
      mapIt != unitKeysByFileKey_.end()) {
    affected.assign(mapIt->second.begin(), mapIt->second.end());
    std::sort(affected.begin(), affected.end());
  }

  std::vector<JsonValue> notifs;
  const std::string selfSingleKey = "single:" + key;
  eraseUnitAndCollectClears(selfSingleKey, notifs);
  for (const auto &uKey : affected) {
    if (uKey == selfSingleKey)
      continue;
    mergeNotificationsByUri(notifs, rebuildExistingUnitByKey(uKey));
  }
  if (!notifListMentionsUri(notifs, clientUri) &&
      !isUriPublishedByOtherUnit(clientUri, "")) {
    notifs.push_back(makeEmptyDiagnosticsNotif(clientUri));
  }
  return notifs;
}

CachedDiagnosticEntry
LspWorkspace::buildCachedDiagnostic(const std::string &diagPath,
                                    const nsx::fe::Diagnostic &d) const {
  std::string docText;
  getDocumentText(diagPath, docText);
  LspRange range =
      nsxSpanToLspRange(docText, d.loc.line, d.loc.column,
                        d.loc.resolvedEndLine(), d.loc.resolvedEndColumn());

  JsonValue lspDiag = JsonValue::object({
      {"range", lspRangeToJson(range)},
      {"severity", diagnosticSeverityToLsp(d.severity)},
      {"source", "nsx"},
      {"message", formatLspDiagnosticMessage(d)},
  });
  if (!d.code.empty())
    lspDiag.set("code", d.code);

  if (d.fixits.size() > 1) {
    JsonValue related = JsonValue::array();
    for (size_t i = 1; i < d.fixits.size(); ++i) {
      const auto &fx = d.fixits[i];
      if (fx.description.empty())
        continue;
      std::string fxPath =
          normalizeFilePath(fx.file.empty() ? diagPath : fx.file);
      std::string fxText;
      getDocumentText(fxPath, fxText);
      LspRange fxRange = nsxSpanToLspRange(
          fxText, fx.line, fx.column, fx.resolvedEndLine(), fx.resolvedEndColumn());
      related.push(JsonValue::object({
          {"location", lspLocationToJson(resolveUriForPath(fxPath), fxRange)},
          {"message", fx.description},
      }));
    }
    if (!related.asArray().empty())
      lspDiag.set("relatedInformation", std::move(related));
  }
  return CachedDiagnosticEntry{d, range, std::move(lspDiag)};
}

std::vector<JsonValue> LspWorkspace::finalizeUnitNotifications(
    AnalysisUnitCache &unit, const std::unordered_set<std::string> &prevUris,
    const std::vector<std::string> &extraFiles) {
  unit.diagsByKey.clear();
  unit.publishedUris.clear();
  unregisterUnitFileMappings(unit.unitKey);

  std::unordered_map<std::string, std::string> pathByKey;
  auto registerPath = [&](const std::string &rawPath) {
    if (rawPath.empty())
      return;
    std::string norm = normalizeFilePath(rawPath);
    std::string k = canonicalPathKey(norm);
    if (!k.empty()) {
      pathByKey[k] = norm;
      unitKeysByFileKey_[k].insert(unit.unitKey);
    }
  };

  for (const auto &sp : unit.sourcePaths)
    registerPath(sp);
  for (const auto &ef : extraFiles)
    registerPath(ef);
  if (!unit.manifestPath.empty())
    registerPath(unit.manifestPath);

  std::string fallbackFile =
      !unit.sourcePaths.empty() ? unit.sourcePaths.front() : unit.manifestPath;

  for (const auto &d : unit.result.diag.diags) {
    std::string diagPath =
        normalizeFilePath(d.loc.file.empty() ? fallbackFile : d.loc.file);
    if (diagPath.empty())
      continue;
    registerPath(diagPath);
    unit.diagsByKey[canonicalPathKey(diagPath)].push_back(
        buildCachedDiagnostic(diagPath, d));
  }

  std::unordered_map<std::string, JsonValue> diagsArrayByUri;
  for (const auto &kv : pathByKey) {
    std::string uri = resolveUriForPath(kv.second);
    if (uri.empty())
      continue;
    JsonValue arr = JsonValue::array();
    auto dIt = unit.diagsByKey.find(kv.first);
    if (dIt != unit.diagsByKey.end()) {
      for (const auto &entry : dIt->second)
        arr.push(entry.lspJson);
    }
    diagsArrayByUri[uri] = std::move(arr);
    unit.publishedUris.insert(uri);
  }

  for (const auto &oldUri : prevUris) {
    if (diagsArrayByUri.count(oldUri) > 0U)
      continue;
    diagsArrayByUri.try_emplace(
        oldUri, collectRemainingUnitsDiagnosticsForUri(oldUri, unit.unitKey));
  }
  return emitSortedDiagnosticsMap(diagsArrayByUri);
}

void LspWorkspace::populateManifestUnitSources(
    const nsx::driver::Manifest &rootManifest, const std::string &normTarget,
    AnalysisUnitCache &unit, nsx::fe::FrontendAnalysisOptions &feOpts) const {
  nsx::driver::ResolvedBuildPlan plan;
  std::string planErr;
  if (!nsx::driver::resolveBuildPlan(rootManifest, plan, planErr)) {
    unit.result.diag.error("E1000", "manifest",
                           nsx::fe::SourceLoc{unit.manifestPath, 1, 1}, planErr);
    plan.compileSources = rootManifest.sources;
  }

  std::unordered_set<std::string> seenSrcs;
  for (const auto &s : plan.compileSources)
    appendUniqueNormalizedPath(rootManifest.rootDir, s, seenSrcs,
                               unit.sourcePaths);
  for (const auto &ts : rootManifest.testSources)
    appendUniqueNormalizedPath(rootManifest.rootDir, ts, seenSrcs,
                               unit.sourcePaths);
  const std::string manifestKey = canonicalPathKey(unit.manifestPath);
  if (canonicalPathKey(normTarget) != manifestKey &&
      isNsxSourceExtension(normTarget) &&
      canonicalPathKey(findNearestManifestPath(normTarget)) == manifestKey) {
    appendUniqueNormalizedPath({}, normTarget, seenSrcs, unit.sourcePaths);
  }
  for (const auto &kv : openDocs_) {
    if (isNsxSourceExtension(kv.second.filePath) &&
        canonicalPathKey(findNearestManifestPath(kv.second.filePath)) ==
            manifestKey) {
      appendUniqueNormalizedPath({}, kv.second.filePath, seenSrcs,
                                 unit.sourcePaths);
    }
  }

  nsx::fe::LanguageEdition rootEd = (rootManifest.packageEdition == "1.1")
                                        ? nsx::fe::LanguageEdition::V1_1
                                        : nsx::fe::LanguageEdition::V1_0;
  feOpts.compile.edition = rootEd;
  feOpts.preprocessor.edition = rootEd;
  feOpts.preprocessor.defaultPackageName = rootManifest.packageName;
  applyManifestOptionsToFrontend(rootManifest.options,
                                 !rootManifest.testSources.empty(), feOpts);
  if (plan.packages.size() > 1U) {
    for (const auto &[src, edStr] : plan.sourceEditions) {
      fs::path absP = (rootManifest.rootDir / src).lexically_normal();
      feOpts.preprocessor.fileEditions[absP.string()] =
          (edStr == "1.1") ? nsx::fe::LanguageEdition::V1_1
                           : nsx::fe::LanguageEdition::V1_0;
    }
    for (const auto &[src, pkgNm] : plan.sourcePackages) {
      fs::path absP = (rootManifest.rootDir / src).lexically_normal();
      feOpts.preprocessor.filePackages[absP.string()] = pkgNm;
    }
  }
  std::unordered_set<std::string> seenInc;
  for (const auto &inc : plan.includeDirs)
    appendUniqueDir(fs::path(inc), seenInc, feOpts.preprocessor.includeDirs);
  appendUniqueDir(rootManifest.rootDir, seenInc,
                  feOpts.preprocessor.includeDirs);
  appendUniqueDir(rootManifest.rootDir / "include", seenInc,
                  feOpts.preprocessor.includeDirs);
}

void LspWorkspace::runManifestUnitBuffers(
    AnalysisUnitCache &unit, nsx::fe::FrontendAnalysisOptions &feOpts) const {
  std::vector<std::pair<std::string, std::string>> buffers;
  bool anyNsl = false;
  for (const auto &sp : unit.sourcePaths) {
    if (isNslExtension(sp))
      anyNsl = true;
    std::string srcText;
    if (getDocumentText(sp, srcText)) {
      buffers.emplace_back(sp, std::move(srcText));
    } else {
      unit.result.diag.error(
          "E1000", "io", nsx::fe::SourceLoc{unit.manifestPath, 1, 1},
          "cannot read source file '" + sp + "'");
    }
  }
  if (anyNsl) {
    feOpts.compile.compatMode = nsx::fe::CompatMode::Nsl;
    feOpts.preprocessor.compatMode = nsx::fe::CompatMode::Nsl;
  }
  if (buffers.empty())
    return;

  nsx::fe::FrontendAnalysisResult analyzed =
      nsx::fe::analyzeSourceBuffers(buffers, feOpts);
  nsx::lint::runLintChecks(analyzed.ast, analyzed.index, analyzed.core,
                           analyzed.diag);
  for (auto &d : unit.result.diag.diags)
    analyzed.diag.emit(std::move(d));
  unit.result = std::move(analyzed);
}

bool LspWorkspace::tryAnalyzeManifestUnit(const std::string &manifestPath,
                                          const std::string &normTarget,
                                          std::vector<JsonValue> &notifsOut) {
  std::string unitKey = "manifest:" + canonicalPathKey(manifestPath);
  std::unordered_set<std::string> prevUris;
  if (auto oldIt = units_.find(unitKey); oldIt != units_.end())
    prevUris = oldIt->second.publishedUris;

  std::string tomlText;
  getDocumentText(manifestPath, tomlText);
  nsx::driver::Manifest rootManifest;
  rootManifest.manifestPath = fs::path(manifestPath);
  rootManifest.rootDir = rootManifest.manifestPath.parent_path();

  std::string manifestErr;
  if (!nsx::driver::parseManifestToml(tomlText, rootManifest, manifestErr)) {
    if (canonicalPathKey(normTarget) != canonicalPathKey(manifestPath))
      return false;
    AnalysisUnitCache unit;
    unit.unitKey = unitKey;
    unit.manifestPath = manifestPath;
    int errLine = extractManifestErrorLine(manifestErr);
    unit.result.diag.error("E1000", "manifest",
                           nsx::fe::SourceLoc{manifestPath, errLine, 1},
                           manifestErr);
    notifsOut = finalizeUnitNotifications(unit, prevUris, {normTarget});
    units_[unitKey] = std::move(unit);
    return true;
  }

  AnalysisUnitCache unit;
  unit.unitKey = unitKey;
  unit.manifestPath = manifestPath;

  nsx::fe::FrontendAnalysisOptions feOpts;
  populateVirtualFiles(feOpts);
  populateManifestUnitSources(rootManifest, normTarget, unit, feOpts);
  runManifestUnitBuffers(unit, feOpts);
  populateIndexAliases(unit);

  notifsOut = finalizeUnitNotifications(
      unit, prevUris, collectUnitExtraFiles(unit, normTarget));
  units_[unitKey] = std::move(unit);
  return true;
}

std::vector<JsonValue>
LspWorkspace::analyzeSingleFileUnit(const std::string &normTarget) {
  std::string targetKey = canonicalPathKey(normTarget);
  std::string primaryFile = normTarget;
  if (!isNsxSourceExtension(normTarget)) {
    auto ownersIt = unitKeysByFileKey_.find(targetKey);
    if (ownersIt != unitKeysByFileKey_.end()) {
      for (const auto &uKey : ownersIt->second) {
        auto unitIt = units_.find(uKey);
        if (unitIt != units_.end() && unitIt->second.manifestPath.empty() &&
            !unitIt->second.sourcePaths.empty()) {
          primaryFile = unitIt->second.sourcePaths.front();
          break;
        }
      }
    }
  }

  std::string primaryKey = canonicalPathKey(primaryFile);
  std::string unitKey = "single:" + primaryKey;
  std::unordered_set<std::string> prevUris;
  if (auto oldIt = units_.find(unitKey); oldIt != units_.end())
    prevUris = oldIt->second.publishedUris;

  AnalysisUnitCache unit;
  unit.unitKey = unitKey;
  unit.sourcePaths.push_back(primaryFile);

  nsx::fe::FrontendAnalysisOptions feOpts;
  populateVirtualFiles(feOpts);
  feOpts.compile.target = nsx::fe::CompileTarget::Sim;
  if (isNslExtension(primaryFile)) {
    feOpts.compile.compatMode = nsx::fe::CompatMode::Nsl;
    feOpts.preprocessor.compatMode = nsx::fe::CompatMode::Nsl;
  }

  fs::path parentDir = fs::path(primaryFile).parent_path();
  if (!parentDir.empty()) {
    std::unordered_set<std::string> seenInc;
    appendUniqueDir(parentDir, seenInc, feOpts.preprocessor.includeDirs);
    appendUniqueDir(parentDir / "include", seenInc,
                    feOpts.preprocessor.includeDirs);
  }

  std::string srcText;
  if (getDocumentText(primaryFile, srcText)) {
    unit.result = nsx::fe::analyzeSourceBuffer(primaryFile, srcText, feOpts);
    nsx::lint::runLintChecks(unit.result.ast, unit.result.index,
                             unit.result.core, unit.result.diag);
  }
  populateIndexAliases(unit);

  auto notifs = finalizeUnitNotifications(
      unit, prevUris, collectUnitExtraFiles(unit, normTarget));
  units_[unitKey] = std::move(unit);
  return notifs;
}

std::vector<JsonValue>
LspWorkspace::analyzePrimaryUnitForFile(const std::string &normTarget,
                                        std::string &builtUnitKeyOut) {
  builtUnitKeyOut.clear();
  std::string manifestPath = findNearestManifestPath(normTarget);
  if (!manifestPath.empty()) {
    std::vector<JsonValue> notifs;
    if (tryAnalyzeManifestUnit(manifestPath, normTarget, notifs)) {
      builtUnitKeyOut = "manifest:" + canonicalPathKey(manifestPath);
      return notifs;
    }
  }
  if (!isNsxSourceExtension(normTarget)) {
    std::string targetKey = canonicalPathKey(normTarget);
    auto ownersIt = unitKeysByFileKey_.find(targetKey);
    if (ownersIt != unitKeysByFileKey_.end() && !ownersIt->second.empty())
      return {};
  }
  auto notifs = analyzeSingleFileUnit(normTarget);
  builtUnitKeyOut = "single:" + canonicalPathKey(normTarget);
  return notifs;
}

std::vector<JsonValue>
LspWorkspace::rebuildExistingUnitByKey(const std::string &unitKey) {
  auto it = units_.find(unitKey);
  if (it == units_.end())
    return {};
  if (!it->second.manifestPath.empty()) {
    const std::string mPath = it->second.manifestPath;
    if (!hasVirtualOrDiskFile(mPath)) {
      std::vector<JsonValue> cleared;
      eraseUnitAndCollectClears(unitKey, cleared);
      return cleared;
    }
    std::vector<JsonValue> notifs;
    if (tryAnalyzeManifestUnit(mPath, mPath, notifs))
      return notifs;
    return {};
  }
  if (!it->second.sourcePaths.empty()) {
    const std::string srcPath = it->second.sourcePaths.front();
    if (!hasVirtualOrDiskFile(srcPath)) {
      std::vector<JsonValue> cleared;
      eraseUnitAndCollectClears(unitKey, cleared);
      return cleared;
    }
    return analyzeSingleFileUnit(srcPath);
  }
  return {};
}

std::vector<JsonValue>
LspWorkspace::analyzeAndBuildNotifications(const std::string &filePath) {
  std::string normTarget = normalizeFilePath(filePath);
  if (normTarget.empty())
    return {};

  std::string targetKey = canonicalPathKey(normTarget);
  std::vector<std::string> previouslyAffected;
  if (auto mapIt = unitKeysByFileKey_.find(targetKey);
      mapIt != unitKeysByFileKey_.end()) {
    previouslyAffected.assign(mapIt->second.begin(), mapIt->second.end());
    std::sort(previouslyAffected.begin(), previouslyAffected.end());
  }

  std::string primaryBuiltKey;
  std::vector<JsonValue> notifs =
      analyzePrimaryUnitForFile(normTarget, primaryBuiltKey);

  for (const auto &uKey : previouslyAffected) {
    if (uKey == primaryBuiltKey)
      continue;
    mergeNotificationsByUri(notifs, rebuildExistingUnitByKey(uKey));
  }
  return notifs;
}

const AnalysisUnitCache *
LspWorkspace::selectBestCachedUnit(const std::string &normPath,
                                   const std::string &fileKey) const {
  auto mapIt = unitKeysByFileKey_.find(fileKey);
  if (mapIt == unitKeysByFileKey_.end() || mapIt->second.empty())
    return nullptr;

  std::string nearestManifest = findNearestManifestPath(normPath);
  std::string preferredKey =
      !nearestManifest.empty()
          ? ("manifest:" + canonicalPathKey(nearestManifest))
          : ("single:" + fileKey);

  const AnalysisUnitCache *best = nullptr;
  for (const auto &uKey : mapIt->second) {
    auto uIt = units_.find(uKey);
    if (uIt == units_.end())
      continue;
    const AnalysisUnitCache &cand = uIt->second;
    if (!best) {
      best = &cand;
      continue;
    }
    const bool candIsManifest = !cand.manifestPath.empty();
    const bool bestIsManifest = !best->manifestPath.empty();
    if (candIsManifest != bestIsManifest) {
      if (candIsManifest)
        best = &cand;
      continue;
    }
    if (cand.sourcePaths.size() != best->sourcePaths.size()) {
      if (cand.sourcePaths.size() > best->sourcePaths.size())
        best = &cand;
      continue;
    }
    if (cand.unitKey == preferredKey ||
        (best->unitKey != preferredKey && cand.unitKey < best->unitKey)) {
      best = &cand;
    }
  }
  return best;
}

const AnalysisUnitCache *
LspWorkspace::ensureAnalyzed(const std::string &filePath) {
  std::string norm = normalizeFilePath(filePath);
  if (norm.empty())
    return nullptr;
  std::string key = canonicalPathKey(norm);
  if (const AnalysisUnitCache *cached = selectBestCachedUnit(norm, key))
    return cached;
  (void)analyzeAndBuildNotifications(norm);
  return selectBestCachedUnit(norm, key);
}

std::vector<std::string>
LspWorkspace::lookupIndexFileKeys(const AnalysisUnitCache &unit,
                                  const std::string &filePath) {
  std::string norm = normalizeFilePath(filePath);
  std::string key = canonicalPathKey(norm);
  std::vector<std::string> out;
  if (!norm.empty())
    out.push_back(norm);
  auto it = unit.indexAliasesByKey.find(key);
  if (it != unit.indexAliasesByKey.end()) {
    for (const auto &alias : it->second) {
      if (std::find(out.begin(), out.end(), alias) == out.end())
        out.push_back(alias);
    }
  }
  return out;
}

} // namespace nsx::lsp
