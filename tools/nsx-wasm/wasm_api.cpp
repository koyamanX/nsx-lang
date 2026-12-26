// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Lint/Lint.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"
#include "nsx/Verify/SMTEncoder.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"
#include "nsx/Version.h"

#include <emscripten/bind.h>

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace nsx::driver;
using namespace nsx::fe;
using namespace nsx::format;

namespace {

struct WasmCompileResult {
  bool ok = false;
  std::string selectedModule;
  std::string coreIrJson;
  std::string programCoreIrJson;
  std::string diagnosticsJson = "[]";
  std::string requirementsJson = "[]";
  std::string errorMessage;
};

struct WasmSmtResult {
  bool ok = false;
  std::string selectedModule;
  std::string smt2;
  std::string diagnosticsJson = "[]";
  std::string errorMessage;
};

struct WasmVerifyResult {
  bool ok = false;
  bool passed = false;
  std::string selectedModule;
  std::string overallStatus;
  std::string reportJson;
  std::string vcd;
  std::string waveformJson;
  std::string diagnosticsJson = "[]";
  std::string errorMessage;
};

struct WasmSimResult {
  bool ok = false;
  bool passed = false;
  std::string selectedModule;
  std::string stopReason;
  unsigned cyclesExecuted = 0;
  std::string stdoutText;
  std::string reportJson;
  std::string vcd;
  std::string waveformJson;
  std::string diagnosticsJson = "[]";
  std::string errorMessage;
};

struct MiniJsonCursor {
  const std::string &src;
  size_t pos = 0;

  void skipWs() {
    while (pos < src.size() &&
           std::isspace(static_cast<unsigned char>(src[pos])) != 0) {
      ++pos;
    }
  }

  bool consumeChar(char expected) {
    skipWs();
    if (pos < src.size() && src[pos] == expected) {
      ++pos;
      return true;
    }
    return false;
  }

  bool parseHex4(uint32_t &cpOut) {
    if (pos + 4 > src.size())
      return false;
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) {
      char c = src[pos++];
      v <<= 4U;
      if (c >= '0' && c <= '9')
        v |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        v |= static_cast<uint32_t>(c - 'a') + 10U;
      else if (c >= 'A' && c <= 'F')
        v |= static_cast<uint32_t>(c - 'A') + 10U;
      else
        return false;
    }
    cpOut = v;
    return true;
  }

  bool atDocumentEnd() {
    skipWs();
    return pos == src.size();
  }

  static void appendUtf8(uint32_t cp, std::string &out) {
    if (cp <= 0x7FU) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
      out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
      out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
      out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
      out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
      out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
      out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
      out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
      out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
      out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
  }

  bool parseUnicodeEscape(std::string &out) {
    uint32_t cp = 0;
    if (!parseHex4(cp))
      return false;
    if (cp >= 0xD800U && cp <= 0xDBFFU) {
      if (pos + 2 > src.size() || src[pos] != '\\' || src[pos + 1] != 'u')
        return false;
      pos += 2;
      uint32_t lo = 0;
      if (!parseHex4(lo) || lo < 0xDC00U || lo > 0xDFFFU)
        return false;
      cp = 0x10000U + (((cp - 0xD800U) << 10U) | (lo - 0xDC00U));
    } else if (cp >= 0xDC00U && cp <= 0xDFFFU) {
      return false;
    }
    appendUtf8(cp, out);
    return true;
  }

  bool parseEscape(std::string &out) {
    if (pos >= src.size())
      return false;
    char esc = src[pos++];
    switch (esc) {
    case '"':
    case '\\':
    case '/':
      out.push_back(esc);
      return true;
    case 'b':
      out.push_back('\b');
      return true;
    case 'f':
      out.push_back('\f');
      return true;
    case 'n':
      out.push_back('\n');
      return true;
    case 'r':
      out.push_back('\r');
      return true;
    case 't':
      out.push_back('\t');
      return true;
    case 'u':
      return parseUnicodeEscape(out);
    default:
      return false;
    }
  }

  bool parseString(std::string &out) {
    skipWs();
    if (pos >= src.size() || src[pos] != '"')
      return false;
    ++pos;
    out.clear();
    while (pos < src.size()) {
      char c = src[pos++];
      if (c == '"')
        return true;
      if (c == '\\') {
        if (!parseEscape(out))
          return false;
      } else {
        out.push_back(c);
      }
    }
    return false;
  }

  bool parseBool(bool &out) {
    skipWs();
    if (src.compare(pos, 4, "true") == 0) {
      pos += 4;
      out = true;
      return true;
    }
    if (src.compare(pos, 5, "false") == 0) {
      pos += 5;
      out = false;
      return true;
    }
    return false;
  }
};

bool parseJsonStringArray(MiniJsonCursor &cur, std::vector<std::string> &out) {
  if (!cur.consumeChar('['))
    return false;
  out.clear();
  if (cur.consumeChar(']'))
    return true;
  while (true) {
    std::string item;
    if (!cur.parseString(item))
      return false;
    out.push_back(std::move(item));
    if (cur.consumeChar(','))
      continue;
    return cur.consumeChar(']');
  }
}

bool parseJsonStringMap(MiniJsonCursor &cur,
                        std::vector<std::pair<std::string, std::string>> &out) {
  if (!cur.consumeChar('{'))
    return false;
  out.clear();
  if (cur.consumeChar('}'))
    return true;
  while (true) {
    std::string key;
    std::string val;
    if (!cur.parseString(key) || !cur.consumeChar(':') || !cur.parseString(val))
      return false;
    out.emplace_back(std::move(key), std::move(val));
    if (cur.consumeChar(','))
      continue;
    return cur.consumeChar('}');
  }
}

bool parseSingleWasmOptionEntry(MiniJsonCursor &cur, const std::string &key,
                                FrontendCompileOptions &opts,
                                std::string &errOut) {
  if (key == "checkOnly" || key == "check_only" || key == "check") {
    bool b = false;
    if (!cur.parseBool(b)) {
      errOut = "option '" + key + "' expects a boolean";
      return false;
    }
    opts.checkOnly = b;
    return true;
  }
  if (key == "defines") {
    std::vector<std::pair<std::string, std::string>> defs;
    if (!parseJsonStringMap(cur, defs)) {
      errOut = "option 'defines' expects a JSON string object";
      return false;
    }
    for (auto &kv : defs)
      opts.ppOpts.defines.push_back(std::move(kv));
    return true;
  }
  if (key == "undefs" || key == "includeDirs") {
    std::vector<std::string> items;
    if (!parseJsonStringArray(cur, items)) {
      errOut = "option '" + key + "' expects a JSON string array";
      return false;
    }
    auto &dest =
        (key == "undefs") ? opts.ppOpts.undefs : opts.ppOpts.includeDirs;
    for (auto &it : items)
      dest.push_back(std::move(it));
    return true;
  }
  std::string val;
  if (!cur.parseString(val)) {
    errOut = "option '" + key + "' expects a string value";
    return false;
  }
  return applyFrontendSetting(key, val, opts, errOut);
}

bool parseWasmCompileOptions(const std::string &optionsJson,
                             FrontendCompileOptions &opts,
                             std::string &errOut) {
  MiniJsonCursor cur{optionsJson, 0};
  cur.skipWs();
  if (cur.pos >= optionsJson.size())
    return true;
  if (!cur.consumeChar('{')) {
    errOut = "optionsJson must be a JSON object";
    return false;
  }
  if (cur.consumeChar('}')) {
    if (!cur.atDocumentEnd()) {
      errOut = "unexpected trailing characters after optionsJson";
      return false;
    }
    return true;
  }
  while (true) {
    std::string key;
    if (!cur.parseString(key) || !cur.consumeChar(':')) {
      errOut = "malformed key in optionsJson";
      return false;
    }
    if (!parseSingleWasmOptionEntry(cur, key, opts, errOut))
      return false;
    if (cur.consumeChar(','))
      continue;
    if (cur.consumeChar('}'))
      break;
    errOut = "expected ',' or '}' in optionsJson";
    return false;
  }
  if (!cur.atDocumentEnd()) {
    errOut = "unexpected trailing characters after optionsJson";
    return false;
  }
  return true;
}

WasmCompileResult buildWasmResult(const FrontendCompileResult &feRes) {
  WasmCompileResult out;
  out.ok = !feRes.diag.hasError;
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  std::ostringstream reqOs;
  writeJsonStrList(reqOs, feRes.reqIds);
  out.requirementsJson = reqOs.str();
  if (out.ok) {
    out.programCoreIrJson = coreProgramToJson(feRes.program);
    if (feRes.selectedModule != nullptr) {
      out.selectedModule = feRes.selectedModule->name;
      out.coreIrJson = coreModuleToJson(*feRes.selectedModule);
    }
  }
  return out;
}

WasmCompileResult makeErrorResult(std::string message) {
  WasmCompileResult out;
  out.ok = false;
  out.errorMessage = std::move(message);
  return out;
}

struct ScopedVirtualDir {
  fs::path dir;
  explicit ScopedVirtualDir(uint64_t seq)
      : dir(fs::path("/tmp") / ("nsx_wasm_ws_" + std::to_string(seq))) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
  }
  ~ScopedVirtualDir() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

std::string wasmVersion() { return nsx::getNsxVersionString(); }

std::string wasmFormatSource(const std::string &source) {
  return formatNsxSource(source);
}

WasmCompileResult runWasmSourceImpl(const std::string &filename,
                                    const std::string &source,
                                    const std::string &optionsJson,
                                    bool enableLint) {
  FrontendCompileOptions opts;
  std::string optErr;
  if (!parseWasmCompileOptions(optionsJson, opts, optErr))
    return makeErrorResult(std::move(optErr));
  if (enableLint) {
    opts.checkOnly = true;
    opts.buildSemanticIndex = true;
  }
  std::string name = filename.empty() ? "input.nsx" : filename;
  FrontendCompileResult feRes = compileSourceToCoreIR(name, source, opts);
  if (enableLint && !feRes.diag.hasError)
    nsx::lint::runLintChecks(feRes.ast, feRes.index, feRes.program, feRes.diag);
  return buildWasmResult(feRes);
}

WasmCompileResult wasmCompileSource(const std::string &filename,
                                    const std::string &source,
                                    const std::string &optionsJson) {
  return runWasmSourceImpl(filename, source, optionsJson, /*enableLint=*/false);
}

WasmCompileResult wasmLintSource(const std::string &filename,
                                 const std::string &source,
                                 const std::string &optionsJson) {
  return runWasmSourceImpl(filename, source, optionsJson, /*enableLint=*/true);
}

FrontendCompileResult compileWasmForVerify(const std::string &filename,
                                           const std::string &source,
                                           unsigned bound, bool checkOnly,
                                           const std::string &optionsJson,
                                           std::string &errOut) {
  FrontendCompileResult feRes;
  if (bound > nsx::verify::kMaxSmtUnrollBound) {
    errOut = "bound " + std::to_string(bound) + " exceeds maximum " +
             std::to_string(nsx::verify::kMaxSmtUnrollBound);
    return feRes;
  }
  FrontendCompileOptions opts;
  if (!parseWasmCompileOptions(optionsJson, opts, errOut))
    return feRes;
  opts.checkOnly = checkOnly;
  const std::string name = filename.empty() ? "input.nsx" : filename;
  feRes = compileSourceToCoreIR(name, source, opts);
  if (!feRes.diag.hasError && feRes.selectedModule == nullptr)
    errOut = "no top module selected";
  return feRes;
}

WasmSmtResult wasmEmitSmt2Source(const std::string &filename,
                                 const std::string &source, unsigned bound,
                                 const std::string &optionsJson) {
  WasmSmtResult out;
  FrontendCompileResult feRes =
      compileWasmForVerify(filename, source, bound, /*checkOnly=*/false,
                           optionsJson, out.errorMessage);
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  if (!out.errorMessage.empty() || feRes.diag.hasError ||
      feRes.selectedModule == nullptr)
    return out;
  out.selectedModule = feRes.selectedModule->name;
  nsx::verify::SMTUnrollOptions smtOpts;
  smtOpts.bound = bound;
  out.ok = nsx::verify::encodeModuleToSmtLib2(*feRes.selectedModule, smtOpts,
                                              out.smt2, out.errorMessage);
  return out;
}

WasmVerifyResult wasmVerifySource(const std::string &filename,
                                  const std::string &source, unsigned bound,
                                  bool prove,
                                  const std::string &optionsJson) {
  WasmVerifyResult out;
  FrontendCompileResult feRes =
      compileWasmForVerify(filename, source, bound, /*checkOnly=*/true,
                           optionsJson, out.errorMessage);
  if (!out.errorMessage.empty() || feRes.diag.hasError ||
      feRes.selectedModule == nullptr) {
    out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
    return out;
  }
  out.ok = true;
  out.selectedModule = feRes.selectedModule->name;
  nsx::verify::VerifyOptions vOpts;
  vOpts.bound = bound;
  vOpts.prove = prove;
  auto vRes = nsx::verify::verifyCoreModule(*feRes.selectedModule, vOpts);
  for (const auto &vd : vRes.diagnostics)
    feRes.diag.diags.push_back(vd);
  out.passed = vRes.passed();
  out.overallStatus =
      nsx::verify::overallVerifyStatusToString(vRes.overallStatus);
  out.reportJson = nsx::verify::verificationResultToJson(vRes);
  if (vRes.overallStatus == nsx::verify::OverallVerifyStatus::Violated) {
    out.vcd = nsx::verify::renderCounterexampleVcd(vRes);
    out.waveformJson = nsx::verify::renderCounterexampleJson(vRes);
  }
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  return out;
}

constexpr unsigned kMaxWasmSimCycles = 100000U;
constexpr size_t kMaxWasmSimStimulusBytes = 1024U * 1024U;

WasmSimResult wasmSimulateSource(const std::string &filename,
                                 const std::string &source, unsigned maxCycles,
                                 const std::string &stimulusScript,
                                 const std::string &optionsJson) {
  WasmSimResult out;
  if (maxCycles > kMaxWasmSimCycles) {
    out.errorMessage = "maxCycles " + std::to_string(maxCycles) +
                       " exceeds maximum " + std::to_string(kMaxWasmSimCycles);
    return out;
  }
  if (stimulusScript.size() > kMaxWasmSimStimulusBytes) {
    out.errorMessage = "stimulusScript size exceeds maximum " +
                       std::to_string(kMaxWasmSimStimulusBytes) + " bytes";
    return out;
  }
  FrontendCompileOptions opts;
  if (!parseWasmCompileOptions(optionsJson, opts, out.errorMessage))
    return out;
  if (!opts.usedTargetFlag)
    opts.config.target = CompileTarget::Sim;
  opts.checkOnly = true;
  const std::string name = filename.empty() ? "input.nsx" : filename;
  FrontendCompileResult feRes = compileSourceToCoreIR(name, source, opts);
  out.diagnosticsJson = diagnosticsToJson(feRes.diag.diags);
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    if (!feRes.diag.hasError)
      out.errorMessage = "no top module selected";
    return out;
  }

  nsx::sim::SimCliInvocation inv;
  inv.maxCycles = maxCycles;
  inv.hasStimulus = !stimulusScript.empty();
  inv.stimulusText = stimulusScript;
  inv.wavePath = "trace.vcd";
  inv.waveFmt = nsx::sim::SimWaveFormat::Vcd;
  inv.reportJsonPath = "report.json";
  nsx::sim::SimCliOutputs simOut;
  if (!nsx::sim::executeSimSession(*feRes.selectedModule, inv, simOut,
                                   out.errorMessage)) {
    return out;
  }

  out.ok = true;
  out.passed = simOut.result.passed();
  out.selectedModule = feRes.selectedModule->name;
  out.stopReason = nsx::sim::simStopReasonToString(simOut.result.stopReason);
  out.cyclesExecuted = static_cast<unsigned>(simOut.result.cyclesExecuted);
  out.stdoutText = simOut.result.stdoutText;
  out.reportJson = simOut.reportJsonPayload;
  out.vcd = simOut.wavePayload;
  out.waveformJson =
      nsx::sim::renderSimWaveformJson(*feRes.selectedModule, simOut.result);
  return out;
}

bool materializeVirtualFiles(
    const fs::path &root,
    const std::vector<std::pair<std::string, std::string>> &files,
    std::string &errOut) {
  std::error_code ec;
  for (const auto &kv : files) {
    fs::path rel = fs::path(kv.first).lexically_normal();
    if (rel.empty() || rel.is_absolute() ||
        rel.string().rfind("..", 0) == 0) {
      errOut = "invalid virtual file path '" + kv.first + "'";
      return false;
    }
    fs::path dst = root / rel;
    if (dst.has_parent_path())
      fs::create_directories(dst.parent_path(), ec);
    if (!writeTextFile(dst, kv.second, errOut))
      return false;
  }
  return true;
}

WasmCompileResult runWasmWorkspaceImpl(const std::string &filesJson,
                                       const std::string &entryFilesJson,
                                       const std::string &optionsJson,
                                       bool enableLint) {
  FrontendCompileOptions opts;
  std::string err;
  if (!parseWasmCompileOptions(optionsJson, opts, err))
    return makeErrorResult(std::move(err));
  if (enableLint) {
    opts.checkOnly = true;
    opts.buildSemanticIndex = true;
  }

  std::vector<std::pair<std::string, std::string>> vfiles;
  MiniJsonCursor filesCur{filesJson, 0};
  if (!parseJsonStringMap(filesCur, vfiles) || !filesCur.atDocumentEnd())
    return makeErrorResult("filesJson must be a JSON string map");

  std::vector<std::string> entryRel;
  MiniJsonCursor entryCur{entryFilesJson, 0};
  if (!parseJsonStringArray(entryCur, entryRel) || !entryCur.atDocumentEnd() ||
      entryRel.empty()) {
    return makeErrorResult("entryFilesJson must be a non-empty JSON string array");
  }

  static uint64_t nextSeq = 1;
  ScopedVirtualDir ws(nextSeq++);
  if (!materializeVirtualFiles(ws.dir, vfiles, err))
    return makeErrorResult(std::move(err));

  opts.ppOpts.includeDirs.insert(opts.ppOpts.includeDirs.begin(),
                                 ws.dir.string());
  std::vector<std::string> entryAbs;
  entryAbs.reserve(entryRel.size());
  for (const auto &rel : entryRel)
    entryAbs.push_back((ws.dir / rel).lexically_normal().string());

  FrontendCompileResult feRes;
  if (!compileFilesToCoreIR(entryAbs, opts, feRes, err))
    return makeErrorResult(std::move(err));
  if (enableLint && !feRes.diag.hasError)
    nsx::lint::runLintChecks(feRes.ast, feRes.index, feRes.program, feRes.diag);
  return buildWasmResult(feRes);
}

WasmCompileResult wasmCompileWorkspace(const std::string &filesJson,
                                       const std::string &entryFilesJson,
                                       const std::string &optionsJson) {
  return runWasmWorkspaceImpl(filesJson, entryFilesJson, optionsJson,
                              /*enableLint=*/false);
}

WasmCompileResult wasmLintWorkspace(const std::string &filesJson,
                                    const std::string &entryFilesJson,
                                    const std::string &optionsJson) {
  return runWasmWorkspaceImpl(filesJson, entryFilesJson, optionsJson,
                              /*enableLint=*/true);
}

} // namespace

EMSCRIPTEN_BINDINGS(nsx_frontend) {
  emscripten::value_object<WasmCompileResult>("CompileResult")
      .field("ok", &WasmCompileResult::ok)
      .field("selectedModule", &WasmCompileResult::selectedModule)
      .field("coreIrJson", &WasmCompileResult::coreIrJson)
      .field("programCoreIrJson", &WasmCompileResult::programCoreIrJson)
      .field("diagnosticsJson", &WasmCompileResult::diagnosticsJson)
      .field("requirementsJson", &WasmCompileResult::requirementsJson)
      .field("errorMessage", &WasmCompileResult::errorMessage);

  emscripten::value_object<WasmSmtResult>("SmtResult")
      .field("ok", &WasmSmtResult::ok)
      .field("selectedModule", &WasmSmtResult::selectedModule)
      .field("smt2", &WasmSmtResult::smt2)
      .field("diagnosticsJson", &WasmSmtResult::diagnosticsJson)
      .field("errorMessage", &WasmSmtResult::errorMessage);

  emscripten::value_object<WasmVerifyResult>("VerifyResult")
      .field("ok", &WasmVerifyResult::ok)
      .field("passed", &WasmVerifyResult::passed)
      .field("selectedModule", &WasmVerifyResult::selectedModule)
      .field("overallStatus", &WasmVerifyResult::overallStatus)
      .field("reportJson", &WasmVerifyResult::reportJson)
      .field("vcd", &WasmVerifyResult::vcd)
      .field("waveformJson", &WasmVerifyResult::waveformJson)
      .field("diagnosticsJson", &WasmVerifyResult::diagnosticsJson)
      .field("errorMessage", &WasmVerifyResult::errorMessage);

  emscripten::value_object<WasmSimResult>("SimResult")
      .field("ok", &WasmSimResult::ok)
      .field("passed", &WasmSimResult::passed)
      .field("selectedModule", &WasmSimResult::selectedModule)
      .field("stopReason", &WasmSimResult::stopReason)
      .field("cyclesExecuted", &WasmSimResult::cyclesExecuted)
      .field("stdoutText", &WasmSimResult::stdoutText)
      .field("reportJson", &WasmSimResult::reportJson)
      .field("vcd", &WasmSimResult::vcd)
      .field("waveformJson", &WasmSimResult::waveformJson)
      .field("diagnosticsJson", &WasmSimResult::diagnosticsJson)
      .field("errorMessage", &WasmSimResult::errorMessage);

  emscripten::function("version", &wasmVersion);
  emscripten::function("formatSource", &wasmFormatSource);
  emscripten::function("compileSource", &wasmCompileSource);
  emscripten::function("compileWorkspace", &wasmCompileWorkspace);
  emscripten::function("lintSource", &wasmLintSource);
  emscripten::function("lintWorkspace", &wasmLintWorkspace);
  emscripten::function("emitSmt2Source", &wasmEmitSmt2Source);
  emscripten::function("verifySource", &wasmVerifySource);
  emscripten::function("simulateSource", &wasmSimulateSource);
}
