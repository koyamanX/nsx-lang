// SPDX-License-Identifier: Apache-2.0
#include "McpWorkspace.h"

#include "LecCmd.h"
#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"

#include "llvm/ADT/DenseMap.h" // IWYU pragma: keep
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::cli {

using namespace nsx::driver;
using namespace nsx::fe;

McpTempDir::~McpTempDir() {
  if (!path.empty()) {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
}

bool McpTempDir::init(std::string &errOut) {
  if (!path.empty())
    return true;
  llvm::SmallString<128> buf;
  std::error_code ec =
      llvm::sys::fs::createUniqueDirectory("nsx_mcp_work", buf);
  if (ec) {
    errOut = "failed creating temporary workspace: " + ec.message();
    return false;
  }
  path = fs::path(std::string(buf.str()));
  return true;
}

namespace {

bool isSafeRelativeVirtualPath(std::string_view raw) {
  if (raw.empty() || raw.find('\0') != std::string_view::npos)
    return false;
  fs::path p{std::string(raw)};
  if (p.is_absolute() || p.has_root_name() || p.has_root_directory())
    return false;
  for (const auto &part : p) {
    if (part == ".." || part.empty())
      return false;
  }
  return p.filename() != "." && !p.filename().empty();
}

bool hasNsxOrNslExt(std::string_view pathStr) {
  fs::path p{std::string(pathStr)};
  std::string ext = p.extension().string();
  for (char &c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext == ".nsx" || ext == ".nsl";
}

bool parseVirtualFilesArg(const llvm::json::Value &val,
                          McpCommonInputs &out, std::string &errOut) {
  const llvm::json::Array *arr = val.getAsArray();
  if (arr == nullptr || arr->empty()) {
    errOut = "parameter 'files' must be a non-empty array of {path, content}";
    return false;
  }
  size_t compilableCount = 0;
  for (const auto &elem : *arr) {
    const llvm::json::Object *obj = elem.getAsObject();
    if (obj == nullptr) {
      errOut = "each element of 'files' must be an object with 'path' and "
               "'content'";
      return false;
    }
    auto pOpt = obj->getString("path");
    auto cOpt = obj->getString("content");
    if (!pOpt || !cOpt) {
      errOut = "each element of 'files' requires string 'path' and 'content'";
      return false;
    }
    std::string rel(*pOpt);
    if (!isSafeRelativeVirtualPath(rel)) {
      errOut = "virtual file path '" + rel +
               "' must be a clean relative path without '..'";
      return false;
    }
    if (hasNsxOrNslExt(rel))
      ++compilableCount;
    std::string content(*cOpt);
    out.sourceTexts[rel] = content;
    out.virtualFiles.emplace_back(std::move(rel), std::move(content));
  }
  if (compilableCount == 0U) {
    errOut = "'files' must contain at least one .nsx or .nsl source file";
    return false;
  }
  return true;
}

bool parseDiskPathArg(const llvm::json::Value &val, McpCommonInputs &out,
                      std::string &errOut) {
  if (auto single = val.getAsString()) {
    if (single->empty()) {
      errOut = "parameter 'path' must not be empty";
      return false;
    }
    out.diskPaths.emplace_back(*single);
    return true;
  }
  const llvm::json::Array *arr = val.getAsArray();
  if (arr == nullptr || arr->empty()) {
    errOut = "parameter 'path' must be a non-empty string or array of strings";
    return false;
  }
  for (const auto &item : *arr) {
    auto sOpt = item.getAsString();
    if (!sOpt || sOpt->empty()) {
      errOut = "every element of 'path' array must be a non-empty string";
      return false;
    }
    out.diskPaths.emplace_back(*sOpt);
  }
  return true;
}

bool parseCompatAndTopArgs(const llvm::json::Object &args, McpCommonInputs &out,
                           std::string &errOut) {
  if (const llvm::json::Value *cVal = args.get("compat")) {
    if (cVal->kind() != llvm::json::Value::Null) {
      auto cStr = cVal->getAsString();
      if (!cStr || (*cStr != "strict" && *cStr != "nsl")) {
        errOut = "parameter 'compat' must be 'strict' or 'nsl'";
        return false;
      }
      out.hasCompat = true;
      out.compatMode = (*cStr == "nsl") ? CompatMode::Nsl : CompatMode::Strict;
    }
  }
  if (const llvm::json::Value *tVal = args.get("top")) {
    if (tVal->kind() != llvm::json::Value::Null) {
      auto tStr = tVal->getAsString();
      if (!tStr || tStr->empty() ||
          !isValidNsxIdentifier(std::string(*tStr), CompatMode::Nsl)) {
        errOut = "parameter 'top' must be a valid NSX module identifier";
        return false;
      }
      out.topOverride = std::string(*tStr);
    }
  }
  return true;
}

bool materializeVirtualWorkspace(
    const std::vector<std::pair<std::string, std::string>> &vFiles,
    bool alwaysIncludeAll, McpTempDir &tempDir,
    std::vector<std::string> &sourcesOut, std::string &errOut) {
  if (!tempDir.init(errOut))
    return false;
  for (const auto &[rel, content] : vFiles) {
    fs::path dest = tempDir.path / fs::path(rel);
    std::error_code ec;
    if (dest.has_parent_path())
      fs::create_directories(dest.parent_path(), ec);
    if (!writeTextFile(dest, content, errOut))
      return false;
    if (alwaysIncludeAll || hasNsxOrNslExt(rel))
      sourcesOut.push_back(rel);
  }
  return true;
}

std::vector<std::string>
combineManifestSources(const Manifest &m, const ResolvedBuildPlan &plan,
                       bool includeTestSources) {
  if (!includeTestSources)
    return plan.compileSources;
  std::vector<std::string> combined = plan.compileSources;
  std::set<std::string> seen(combined.begin(), combined.end());
  for (const auto &ts : m.testSources) {
    if (seen.insert(ts).second)
      combined.push_back(ts);
  }
  return combined;
}

// @req CLI-1.0-007
bool loadManifestForMcp(const fs::path &searchStartDir,
                        const McpCommonInputs &inputs, bool includeTestSources,
                        PreparedMcpUnit &prepOut, std::string &errOut) {
  ScopedWorkDir searchGuard;
  if (!searchGuard.enter(searchStartDir, errOut))
    return false;
  if (!findAndLoadManifest(prepOut.manifest, errOut))
    return false;
  if (!resolveBuildPlan(prepOut.manifest, prepOut.plan, errOut) ||
      !applyManifestPlanEditions(prepOut.manifest, prepOut.plan, prepOut.feOpts,
                                 errOut)) {
    return false;
  }
  prepOut.usedManifest = true;
  prepOut.baseDir = prepOut.manifest.rootDir;
  prepOut.feOpts.topName =
      !inputs.topOverride.empty() ? inputs.topOverride : prepOut.manifest.top;
  for (const auto &inc : prepOut.plan.includeDirs)
    prepOut.feOpts.ppOpts.includeDirs.push_back(inc);
  prepOut.compileSources =
      combineManifestSources(prepOut.manifest, prepOut.plan, includeTestSources);
  return true;
}

void applyCompatOverrides(const McpCommonInputs &inputs,
                          const std::vector<std::string> &sources,
                          FrontendCompileOptions &feOpts) {
  if (inputs.hasCompat) {
    feOpts.config.compatMode = inputs.compatMode;
    feOpts.ppOpts.compatMode = inputs.compatMode;
    feOpts.usedCompatFlag = true;
    return;
  }
  if (!feOpts.usedCompatFlag && !sources.empty() && allFilesHaveNslExt(sources)) {
    feOpts.config.compatMode = CompatMode::Nsl;
    feOpts.ppOpts.compatMode = CompatMode::Nsl;
  }
}

std::string resolveSpecIdForDiag(const Diagnostic &d) {
  if (!d.reqId.empty())
    return d.reqId;
  if (d.code == "W5003")
    return "NSX-2.4-015";
  if (d.code == "W5004")
    return "NSX-4.3-001";
  if (d.code == "W5005")
    return "NSX-5.3-029";
  if (d.code == "W5001" || d.code == "W5002")
    return "CLI-1.3-001";
  return "";
}

bool extractSingleLineSpan(std::string_view srcText, const SourceLoc &loc,
                           std::string &exprOut) {
  int endLine = loc.resolvedEndLine();
  int endCol = loc.resolvedEndColumn();
  if (loc.line < 1 || endLine != loc.line || endCol <= loc.column)
    return false;
  size_t pos = 0;
  int curLine = 1;
  while (pos < srcText.size() && curLine < loc.line) {
    if (srcText[pos++] == '\n')
      ++curLine;
  }
  if (curLine != loc.line)
    return false;
  size_t lineEnd = srcText.find('\n', pos);
  if (lineEnd == std::string_view::npos)
    lineEnd = srcText.size();
  if (lineEnd > pos && srcText[lineEnd - 1U] == '\r')
    --lineEnd;
  auto startOff = static_cast<size_t>(loc.column - 1);
  auto endOff = static_cast<size_t>(endCol - 1);
  if ((pos + endOff) > lineEnd || startOff >= endOff)
    return false;
  exprOut = std::string(srcText.substr(pos + startOff, endOff - startOff));
  return !exprOut.empty();
}

void maybeSynthesizeTruncationFixIt(const Diagnostic &d,
                                    const McpCommonInputs *inputs,
                                    std::vector<FixItEdit> &fixitsOut) {
  if (!fixitsOut.empty() || d.code != "W5003" || inputs == nullptr)
    return;
  auto it = inputs->sourceTexts.find(d.loc.file);
  if (it == inputs->sourceTexts.end())
    return;
  static constexpr std::string_view kToPrefix = " to ";
  static constexpr std::string_view kBitsSuffix = " bits";
  size_t toPos = d.reason.rfind(kToPrefix);
  size_t bitsPos = d.reason.find(kBitsSuffix,
                                 toPos == std::string::npos ? 0U : toPos);
  if (toPos == std::string::npos || bitsPos == std::string::npos)
    return;
  std::string widthStr =
      d.reason.substr(toPos + kToPrefix.size(),
                      bitsPos - (toPos + kToPrefix.size()));
  int targetWidth = 0;
  if (!parseSignedIntArg(widthStr, targetWidth) || targetWidth <= 0)
    return;
  std::string exprText;
  if (!extractSingleLineSpan(it->second, d.loc, exprText))
    return;
  fixitsOut.push_back(FixItEdit::replace(
      d.loc, std::to_string(targetWidth) + "'(" + exprText + ")",
      "add explicit NSX width conversion"));
}

llvm::json::Object fixItToJson(const FixItEdit &f) {
  return llvm::json::Object{
      {"file", f.file},
      {"line", f.line},
      {"column", f.column},
      {"end_line", f.resolvedEndLine()},
      {"end_column", f.resolvedEndColumn()},
      {"replacement", f.replacement},
      {"description", f.description},
  };
}

bool parseInlineSourceFields(const llvm::json::Object &args,
                             McpCommonInputs &out, int &modeCount,
                             std::string &errOut) {
  if (const llvm::json::Value *sVal = args.get("source")) {
    if (sVal->kind() != llvm::json::Value::Null) {
      auto sOpt = sVal->getAsString();
      if (!sOpt) {
        errOut = "parameter 'source' must be a string";
        return false;
      }
      out.hasInlineSingle = true;
      out.inlineSource = std::string(*sOpt);
      ++modeCount;
    }
  }
  if (const llvm::json::Value *fnVal = args.get("filename")) {
    if (fnVal->kind() != llvm::json::Value::Null) {
      auto fnOpt = fnVal->getAsString();
      if (!fnOpt || !isSafeRelativeVirtualPath(*fnOpt)) {
        errOut = "parameter 'filename' must be a clean relative filename";
        return false;
      }
      out.inlineFilename = std::string(*fnOpt);
    }
  }
  if (out.hasInlineSingle)
    out.sourceTexts[out.inlineFilename] = out.inlineSource;
  return true;
}

bool stageDiskOrManifestInputs(const fs::path &callerCwd,
                               const McpCommonInputs &inputs,
                               bool includeTestSources,
                               PreparedMcpUnit &prepOut, std::string &errOut) {
  std::error_code ec;
  if (!inputs.diskPaths.empty()) {
    fs::path first = resolveAgainstCallerCwd(callerCwd, inputs.diskPaths[0]);
    if (inputs.diskPaths.size() == 1U &&
        (fs::is_directory(first, ec) || first.filename() == "nsx.toml")) {
      fs::path dirTarget =
          fs::is_directory(first, ec) ? first : first.parent_path();
      if (!loadManifestForMcp(dirTarget, inputs, includeTestSources, prepOut,
                              errOut)) {
        return false;
      }
    } else {
      for (const auto &rawP : inputs.diskPaths) {
        prepOut.compileSources.push_back(
            resolveAgainstCallerCwd(callerCwd, rawP).string());
      }
    }
    applyCompatOverrides(inputs, prepOut.compileSources, prepOut.feOpts);
    return true;
  }

  fs::path startDir =
      inputs.manifestDir.empty()
          ? callerCwd
          : resolveAgainstCallerCwd(callerCwd, inputs.manifestDir);
  if (!loadManifestForMcp(startDir, inputs, includeTestSources, prepOut,
                          errOut)) {
    return false;
  }
  applyCompatOverrides(inputs, prepOut.compileSources, prepOut.feOpts);
  return true;
}

} // namespace

void addCommonSourceProperties(llvm::json::Object &props) {
  props["source"] = llvm::json::Object{
      {"type", "string"},
      {"description", "Inline NSX/NSL source code string."},
  };
  props["filename"] = llvm::json::Object{
      {"type", "string"},
      {"description",
       "Optional virtual filename for inline 'source' (default: 'inline.nsx')."},
  };
  props["files"] = llvm::json::Object{
      {"type", "array"},
      {"description",
       "Multi-file virtual NSX/NSL workspace [{path, content}, ...]."},
      {"items",
       llvm::json::Object{
           {"type", "object"},
           {"properties",
            llvm::json::Object{
                {"path", llvm::json::Object{{"type", "string"}}},
                {"content", llvm::json::Object{{"type", "string"}}},
            }},
           {"required", llvm::json::Array{"path", "content"}},
           {"additionalProperties", false},
       }},
  };
  props["path"] = llvm::json::Object{
      {"description",
       "Workspace .nsx/.nsl file path (or array of file paths, or project "
       "directory containing nsx.toml)."},
      {"oneOf",
       llvm::json::Array{
           llvm::json::Object{{"type", "string"}},
           llvm::json::Object{
               {"type", "array"},
               {"items", llvm::json::Object{{"type", "string"}}},
           },
       }},
  };
  props["manifest_dir"] = llvm::json::Object{
      {"type", "string"},
      {"description",
       "Directory from which to locate nsx.toml upward (CLI-1.0-007)."},
  };
  props["top"] = llvm::json::Object{
      {"type", "string"},
      {"description", "Optional target top module identifier."},
  };
  props["compat"] = llvm::json::Object{
      {"type", "string"},
      {"enum", llvm::json::Array{"strict", "nsl"}},
      {"description", "Language compatibility mode ('strict' or 'nsl')."},
  };
}

bool checkAllowedArgKeys(
    const llvm::json::Object &args,
    const std::unordered_set<std::string_view> &allowedKeys,
    std::string_view toolName, std::string &errOut) {
  for (const auto &kv : args) {
    std::string k = kv.first.str();
    if (allowedKeys.count(k) == 0U) {
      errOut = "unknown parameter '" + k + "' for " + std::string(toolName);
      return false;
    }
  }
  return true;
}

// @req CLI-1.9-003
// @req CLI-1.9-004
bool parseCommonMcpInputs(const llvm::json::Object &args, McpCommonInputs &out,
                          std::string &invalidParamsErrOut) {
  out = McpCommonInputs{};
  int modeCount = 0;
  if (!parseInlineSourceFields(args, out, modeCount, invalidParamsErrOut))
    return false;

  if (const llvm::json::Value *fVal = args.get("files")) {
    if (fVal->kind() != llvm::json::Value::Null) {
      if (!parseVirtualFilesArg(*fVal, out, invalidParamsErrOut))
        return false;
      ++modeCount;
    }
  }
  if (const llvm::json::Value *pVal = args.get("path")) {
    if (pVal->kind() != llvm::json::Value::Null) {
      if (!parseDiskPathArg(*pVal, out, invalidParamsErrOut))
        return false;
      ++modeCount;
    }
  }
  if (const llvm::json::Value *mVal = args.get("manifest_dir")) {
    if (mVal->kind() != llvm::json::Value::Null) {
      auto mOpt = mVal->getAsString();
      if (!mOpt || mOpt->empty()) {
        invalidParamsErrOut =
            "parameter 'manifest_dir' must be a non-empty string";
        return false;
      }
      out.manifestDir = std::string(*mOpt);
      ++modeCount;
    }
  }
  if (modeCount > 1) {
    invalidParamsErrOut =
        "'source', 'files', 'path', and 'manifest_dir' are mutually exclusive";
    return false;
  }
  return parseCompatAndTopArgs(args, out, invalidParamsErrOut);
}

// @req CLI-1.0-007
// @req CLI-1.9-003
bool prepareAndCompileMcpUnit(const McpCommonInputs &inputs,
                              const McpCompileConfig &compileCfg,
                              McpTempDir &tempDir, PreparedMcpUnit &prepOut,
                              FrontendCompileResult &feResOut,
                              std::string &runtimeErrOut) {
  std::error_code ec;
  fs::path callerCwd = fs::current_path(ec);
  if (ec) {
    runtimeErrOut = ec.message();
    return false;
  }
  prepOut.baseDir = callerCwd;
  prepOut.feOpts.topName = inputs.topOverride;

  if (inputs.hasInlineSingle && !compileCfg.materializeOnDisk) {
    prepOut.feOpts.ppOpts.includeDirs.push_back(callerCwd.string());
    applyCompatOverrides(inputs, {inputs.inlineFilename}, prepOut.feOpts);
    if (compileCfg.forceSimTarget)
      prepOut.feOpts.config.target = CompileTarget::Sim;
    feResOut = compileSourceToCoreIR(inputs.inlineFilename, inputs.inlineSource,
                                     prepOut.feOpts);
    if (feResOut.hadPreprocessIoError)
      runtimeErrOut = feResOut.preprocessIoError;
    return !feResOut.hadPreprocessIoError;
  }

  if (inputs.hasInlineSingle || !inputs.virtualFiles.empty()) {
    auto vList = inputs.virtualFiles;
    if (inputs.hasInlineSingle)
      vList.emplace_back(inputs.inlineFilename, inputs.inlineSource);
    if (!materializeVirtualWorkspace(vList, inputs.hasInlineSingle, tempDir,
                                     prepOut.compileSources, runtimeErrOut)) {
      return false;
    }
    prepOut.baseDir = tempDir.path;
    applyCompatOverrides(inputs, prepOut.compileSources, prepOut.feOpts);
  } else if (!stageDiskOrManifestInputs(callerCwd, inputs,
                                        compileCfg.includeTestSources, prepOut,
                                        runtimeErrOut)) {
    return false;
  }
  if (compileCfg.forceSimTarget) {
    prepOut.feOpts.config.target = CompileTarget::Sim;
    if (inputs.topOverride.empty())
      prepOut.feOpts.topName.clear();
  }

  ScopedWorkDir compileGuard;
  if (!compileGuard.enter(prepOut.baseDir, runtimeErrOut) ||
      !compileFilesToCoreIR(prepOut.compileSources, prepOut.feOpts, feResOut,
                            runtimeErrOut)) {
    return false;
  }
  if (feResOut.hadPreprocessIoError)
    runtimeErrOut = feResOut.preprocessIoError;
  return !feResOut.hadPreprocessIoError;
}

llvm::json::Array
diagnosticsToMcpJsonArray(const std::vector<Diagnostic> &diags,
                          const McpCommonInputs *inputs) {
  llvm::json::Array arr;
  arr.reserve(diags.size());
  for (const auto &d : diags) {
    std::string specId = resolveSpecIdForDiag(d);
    std::vector<FixItEdit> fixits = d.fixits;
    maybeSynthesizeTruncationFixIt(d, inputs, fixits);

    llvm::json::Array fxArr;
    fxArr.reserve(fixits.size());
    for (const auto &fx : fixits)
      fxArr.push_back(fixItToJson(fx));

    arr.push_back(llvm::json::Object{
        {"code", d.code},
        {"spec_id", specId},
        {"req_id", d.reqId},
        {"severity", diagnosticSeverityToString(d.severity)},
        {"stage", d.stage},
        {"file", d.loc.file},
        {"line", d.loc.line},
        {"column", d.loc.column},
        {"end_line", d.loc.resolvedEndLine()},
        {"end_column", d.loc.resolvedEndColumn()},
        {"message", d.reason},
        {"reason", d.reason},
        {"fixits", std::move(fxArr)},
    });
  }
  return arr;
}

std::string serializeJsonCompact(const llvm::json::Value &val) {
  std::string out;
  llvm::raw_string_ostream os(out);
  os << val;
  return out;
}

} // namespace nsx::cli
