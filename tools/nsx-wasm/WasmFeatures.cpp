// SPDX-License-Identifier: Apache-2.0
#include "WasmCommon.h"

#include "nsx/Diagram/Diagram.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/DebugSVGen.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/SemanticIndex.h"
#include "nsx/Lint/Lint.h"
#include "nsx/Verify/SMTEncoder.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::wasm {

using namespace nsx::diagram;
using namespace nsx::driver;
using namespace nsx::fe;

namespace {

const char *lookupSymbolSpecId(SemanticSymbolKind kind) {
  static constexpr std::array<std::pair<SemanticSymbolKind, const char *>, 15>
      kTable = {{
          {SemanticSymbolKind::Input, "NSX-1.3-001"},
          {SemanticSymbolKind::Output, "NSX-1.3-001"},
          {SemanticSymbolKind::Inout, "NSX-1.3-001"},
          {SemanticSymbolKind::Wire, "NSX-1.4-001"},
          {SemanticSymbolKind::Reg, "NSX-1.4-001"},
          {SemanticSymbolKind::Mem, "NSX-1.4-001"},
          {SemanticSymbolKind::Variable, "NSX-1.4-001"},
          {SemanticSymbolKind::Integer, "NSX-1.4-001"},
          {SemanticSymbolKind::FuncIn, "NSX-4.1-001"},
          {SemanticSymbolKind::FuncOut, "NSX-4.1-001"},
          {SemanticSymbolKind::FuncSelf, "NSX-4.2-001"},
          {SemanticSymbolKind::ProcName, "NSX-4.2-001"},
          {SemanticSymbolKind::StateName, "NSX-4.3-001"},
          {SemanticSymbolKind::LabelName, "NSX-4.3-001"},
          {SemanticSymbolKind::Struct, "NSX-1.5-001"},
      }};
  for (const auto &entry : kTable) {
    if (entry.first == kind)
      return entry.second;
  }
  if (kind == SemanticSymbolKind::StructMember ||
      kind == SemanticSymbolKind::StructVar ||
      kind == SemanticSymbolKind::Submodule ||
      kind == SemanticSymbolKind::ParamInt ||
      kind == SemanticSymbolKind::ParamStr) {
    return "NSX-1.5-001";
  }
  return "NSX-1.2-001";
}

void writeAnalyzeSpanJson(std::ostringstream &os, const SymbolSpan &sp) {
  const std::string cleanFile = stripLeadingDotSlash(sp.file);
  os << "{\"file\":\"" << jsonEscape(cleanFile) << "\",\"line\":" << sp.line
     << ",\"column\":" << sp.column << ",\"end_line\":" << sp.endLine
     << ",\"end_column\":" << sp.endColumn << ",\"endLine\":" << sp.endLine
     << ",\"endColumn\":" << sp.endColumn << "}";
}

void writeAnalyzeFixItJson(std::ostringstream &os, const FixItEdit &fx) {
  const std::string cleanFile = stripLeadingDotSlash(fx.file);
  const int endLine = fx.resolvedEndLine();
  const int endCol = fx.resolvedEndColumn();
  os << "{\"file\":\"" << jsonEscape(cleanFile) << "\",\"line\":" << fx.line
     << ",\"column\":" << fx.column << ",\"end_line\":" << endLine
     << ",\"end_column\":" << endCol << ",\"range\":{\"file\":\""
     << jsonEscape(cleanFile) << "\",\"line\":" << fx.line
     << ",\"column\":" << fx.column << ",\"end_line\":" << endLine
     << ",\"end_column\":" << endCol << "},\"replacement\":\""
     << jsonEscape(fx.replacement) << "\",\"message\":\""
     << jsonEscape(fx.description) << "\",\"description\":\""
     << jsonEscape(fx.description) << "\"}";
}

void writeAnalyzeDiagnosticsJson(std::ostringstream &os,
                                 const std::vector<Diagnostic> &diags) {
  os << "[";
  for (size_t i = 0; i < diags.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &d = diags[i];
    const std::string cleanFile = stripLeadingDotSlash(d.loc.file);
    os << "{\"schema_version\":\"1.0\",\"severity\":\""
       << diagnosticSeverityToString(d.severity) << "\",\"code\":\""
       << jsonEscape(d.code) << "\",\"stage\":\"" << jsonEscape(d.stage)
       << "\",\"spec_id\":\"" << jsonEscape(d.reqId) << "\",\"req_id\":\""
       << jsonEscape(d.reqId) << "\",\"file\":\"" << jsonEscape(cleanFile)
       << "\",\"line\":" << d.loc.line << ",\"column\":" << d.loc.column
       << ",\"end_line\":" << d.loc.resolvedEndLine()
       << ",\"end_column\":" << d.loc.resolvedEndColumn() << ",\"message\":\""
       << jsonEscape(d.reason) << "\",\"reason\":\"" << jsonEscape(d.reason)
       << "\",\"fixits\":[";
    for (size_t j = 0; j < d.fixits.size(); ++j) {
      if (j > 0U)
        os << ",";
      writeAnalyzeFixItJson(os, d.fixits[j]);
    }
    os << "]}";
  }
  os << "]";
}

void writeAnalyzeSymbolJson(std::ostringstream &os, const SemanticIndex &idx,
                            const SemanticSymbol &sym) {
  os << "{\"id\":" << sym.id << ",\"name\":\"" << jsonEscape(sym.name)
     << "\",\"kind\":\"" << semanticSymbolKindName(sym.kind)
     << "\",\"spec_id\":\"" << lookupSymbolSpecId(sym.kind)
     << "\",\"module\":\"" << jsonEscape(sym.moduleName) << "\",\"scope\":\""
     << jsonEscape(sym.scopeName) << "\",\"type_name\":\""
     << jsonEscape(sym.typeName) << "\",\"decl_span\":";
  writeAnalyzeSpanJson(os, sym.declSpan);
  os << ",\"bit_width\":" << sym.width.t << ",\"width\":{\"t\":" << sym.width.t
     << ",\"v\":" << sym.width.v << ",\"s\":" << sym.width.s
     << "},\"is_signed\":" << (sym.isSigned ? "true" : "false")
     << ",\"width_resolved\":" << (sym.widthResolved ? "true" : "false")
     << ",\"mem_depth\":" << sym.memDepth
     << ",\"is_implicit\":" << (sym.isImplicit ? "true" : "false")
     << ",\"reference_count\":" << idx.findReferences(sym.id).size() << "}";
}

void writeAnalyzeReferenceJson(std::ostringstream &os,
                               const SemanticIndex &idx,
                               const SemanticReference &ref) {
  const SemanticSymbol *target = idx.getSymbol(ref.targetId);
  os << "{\"ref_span\":";
  writeAnalyzeSpanJson(os, ref.refSpan);
  os << ",\"module\":\"" << jsonEscape(ref.moduleName)
     << "\",\"target_id\":" << ref.targetId << ",\"target_name\":\""
     << (target != nullptr ? jsonEscape(target->name) : "")
     << "\",\"target_kind\":\""
     << (target != nullptr ? semanticSymbolKindName(target->kind) : "")
     << "\",\"bit_width\":" << ref.resolvedWidth.t
     << ",\"is_signed\":" << (ref.isSigned ? "true" : "false")
     << ",\"width_resolved\":" << (ref.widthResolved ? "true" : "false")
     << ",\"is_write\":" << (ref.isWrite ? "true" : "false") << "}";
}

struct ModuleSummaryMeta {
  std::string name;
  SourceLoc loc;
  bool isInterface = false;
  bool isSimulation = false;
  bool hasParseError = false;
};

bool isModulePortKind(SemanticSymbolKind kind) {
  return kind == SemanticSymbolKind::Input ||
         kind == SemanticSymbolKind::Output ||
         kind == SemanticSymbolKind::Inout ||
         kind == SemanticSymbolKind::FuncIn ||
         kind == SemanticSymbolKind::FuncOut;
}

void writeModuleSummaryEntry(std::ostringstream &os,
                             const ModuleSummaryMeta &meta,
                             const SemanticIndex &idx) {
  std::vector<std::string> ports;
  std::vector<std::string> states;
  for (const SemanticSymbol *sym : idx.symbolsInModule(meta.name)) {
    if (sym->isImplicit)
      continue;
    if (isModulePortKind(sym->kind))
      ports.push_back(sym->name);
    else if (sym->kind == SemanticSymbolKind::StateName)
      states.push_back(sym->name);
  }
  os << "{\"name\":\"" << jsonEscape(meta.name) << "\",\"file\":\""
     << jsonEscape(stripLeadingDotSlash(meta.loc.file))
     << "\",\"line\":" << meta.loc.line << ",\"column\":" << meta.loc.column
     << ",\"is_interface\":" << (meta.isInterface ? "true" : "false")
     << ",\"is_simulation\":" << (meta.isSimulation ? "true" : "false")
     << ",\"has_parse_error\":" << (meta.hasParseError ? "true" : "false")
     << ",\"ports\":";
  writeJsonStrList(os, ports);
  os << ",\"states\":";
  writeJsonStrList(os, states);
  os << "}";
}

void writeAnalyzeModulesJson(std::ostringstream &os, const SourceUnitAST &ast,
                             const SemanticIndex &idx) {
  os << "[";
  std::unordered_set<std::string> emitted;
  bool first = true;
  for (const auto &m : ast.modules) {
    if (m.name.empty() || !emitted.insert(m.name).second)
      continue;
    ModuleSummaryMeta meta{m.name, m.loc, false, false, m.hasParseError};
    for (const auto &d : ast.declares) {
      if (d.name == m.name) {
        meta.isInterface = d.isInterface;
        meta.isSimulation = d.isSimulation;
        meta.hasParseError = meta.hasParseError || d.hasParseError;
        break;
      }
    }
    if (!first)
      os << ",";
    first = false;
    writeModuleSummaryEntry(os, meta, idx);
  }
  for (const auto &d : ast.declares) {
    if (d.name.empty() || !emitted.insert(d.name).second)
      continue;
    if (!first)
      os << ",";
    first = false;
    writeModuleSummaryEntry(
        os, {d.name, d.loc, d.isInterface, d.isSimulation, d.hasParseError},
        idx);
  }
  os << "]";
}

std::string buildCompactSignature(const SemanticSymbol &sym) {
  std::string sig =
      std::string(semanticSymbolKindName(sym.kind)) + " " + sym.name;
  if (sym.kind == SemanticSymbolKind::Mem) {
    sig += "[" + std::to_string(sym.memDepth) + "][" +
           std::to_string(sym.width.t) + "]";
  } else if (sym.widthResolved && sym.width.t > 0U &&
             sym.kind != SemanticSymbolKind::Module &&
             sym.kind != SemanticSymbolKind::Declare &&
             sym.kind != SemanticSymbolKind::StateName &&
             sym.kind != SemanticSymbolKind::LabelName) {
    sig += "[" + std::to_string(sym.width.t) + "]";
  }
  return sig;
}

std::string buildHoverMarkdown(const SemanticSymbol &sym) {
  const std::string sig = buildCompactSignature(sym);
  std::ostringstream md;
  md << "```nsx\n" << sig << "\n```\n";
  if (!sym.moduleName.empty())
    md << "- Module: `" << sym.moduleName << "`\n";
  if (sym.widthResolved && sym.width.t > 0U) {
    md << "- Width: `" << sym.width.t << "`-bit "
       << (sym.isSigned ? "`signed`" : "`unsigned`") << "\n";
  }
  md << "- Spec: `" << lookupSymbolSpecId(sym.kind) << "`";
  return md.str();
}

struct QueryHit {
  const SemanticSymbol *sym = nullptr;
  const SemanticReference *ref = nullptr;
  const SemanticSymbol *decl = nullptr;
  const SemanticExprInfo *expr = nullptr;
};

QueryHit lookupAtCursor(const SemanticIndex &idx,
                        const SemanticCursorQuery &q) {
  const std::string clean = stripLeadingDotSlash(q.file);
  const std::vector<std::string> keys = {clean, "./" + clean};
  QueryHit hit;
  for (const auto &fKey : keys) {
    if (hit.ref == nullptr)
      hit.ref = idx.findReferenceAt(fKey, q.line, q.column);
    if (hit.decl == nullptr)
      hit.decl = idx.findDeclarationAt(fKey, q.line, q.column);
    if (hit.sym == nullptr)
      hit.sym = idx.findSymbolAt(fKey, q.line, q.column);
    if (hit.expr == nullptr)
      hit.expr = idx.findExprAt(fKey, q.line, q.column);
  }
  return hit;
}

void writeHoverJson(std::ostringstream &os, const QueryHit &hit) {
  if (hit.sym != nullptr) {
    const std::string sig = buildCompactSignature(*hit.sym);
    const std::string md = buildHoverMarkdown(*hit.sym);
    const SymbolSpan &rng =
        (hit.ref != nullptr) ? hit.ref->refSpan : hit.sym->declSpan;
    os << "{\"contents\":\"" << jsonEscape(md) << "\",\"signature\":\""
       << jsonEscape(sig) << "\",\"symbol_name\":\""
       << jsonEscape(hit.sym->name) << "\",\"kind\":\""
       << semanticSymbolKindName(hit.sym->kind) << "\",\"spec_id\":\""
       << lookupSymbolSpecId(hit.sym->kind) << "\",\"module\":\""
       << jsonEscape(hit.sym->moduleName)
       << "\",\"bit_width\":" << hit.sym->width.t
       << ",\"is_signed\":" << (hit.sym->isSigned ? "true" : "false")
       << ",\"range\":";
    writeAnalyzeSpanJson(os, rng);
    os << "}";
    return;
  }
  if (hit.expr != nullptr && hit.expr->widthResolved) {
    std::string md = "Expression (`" + std::to_string(hit.expr->width.t) +
                     "`-bit " + (hit.expr->isSigned ? "signed" : "unsigned") +
                     ")";
    os << "{\"contents\":\"" << jsonEscape(md) << "\",\"signature\":\""
       << jsonEscape(md) << "\",\"symbol_name\":\"\",\"kind\":\"expression\","
       << "\"spec_id\":\"NSX-2.1-001\",\"module\":\""
       << jsonEscape(hit.expr->moduleName)
       << "\",\"bit_width\":" << hit.expr->width.t
       << ",\"is_signed\":" << (hit.expr->isSigned ? "true" : "false")
       << ",\"range\":null}";
    return;
  }
  os << "null";
}

void writeDefinitionJson(std::ostringstream &os, const QueryHit &hit) {
  if (hit.sym == nullptr || hit.sym->isImplicit ||
      hit.sym->declSpan.file.empty()) {
    os << "null";
    return;
  }
  const SymbolSpan &sp = hit.sym->declSpan;
  os << "{\"file\":\"" << jsonEscape(stripLeadingDotSlash(sp.file))
     << "\",\"line\":" << sp.line << ",\"column\":" << sp.column
     << ",\"end_line\":" << sp.endLine << ",\"end_column\":" << sp.endColumn
     << ",\"symbol_name\":\"" << jsonEscape(hit.sym->name) << "\",\"kind\":\""
     << semanticSymbolKindName(hit.sym->kind) << "\"}";
}

void writeQueryResultEntry(std::ostringstream &os, const SemanticIndex &idx,
                           const SemanticCursorQuery &rawQuery,
                           const std::string &defaultFile) {
  SemanticCursorQuery q = rawQuery;
  if (q.file.empty())
    q.file = defaultFile;
  const QueryHit hit = lookupAtCursor(idx, q);
  os << "{\"file\":\"" << jsonEscape(stripLeadingDotSlash(q.file))
     << "\",\"line\":" << q.line << ",\"column\":" << q.column
     << ",\"is_reference\":" << (hit.ref != nullptr ? "true" : "false")
     << ",\"is_declaration\":" << (hit.decl != nullptr ? "true" : "false")
     << ",\"hover\":";
  writeHoverJson(os, hit);
  os << ",\"definition\":";
  writeDefinitionJson(os, hit);
  os << "}";
}

std::string makeAnalyzeErrorJson(const std::string &err) {
  return std::string("{\"ok\":false,\"error_message\":\"") + jsonEscape(err) +
         "\",\"diagnostics\":[],\"symbols\":[],\"references\":[],"
         "\"modules\":[],\"hover\":null,\"definition\":null,"
         "\"query_results\":[]}";
}

std::string serializeAnalysisOutput(FrontendAnalysisResult &analyzed,
                                    const WasmParsedOptions &opts,
                                    const std::string &defaultFile) {
  if (opts.enableLintInAnalyze && !analyzed.diag.hasError) {
    nsx::lint::runLintChecks(analyzed.ast, analyzed.index, analyzed.core,
                             analyzed.diag);
    filterLintDiagnostics(opts, analyzed.diag.diags);
  }
  std::ostringstream os;
  os << "{\"ok\":" << (!analyzed.diag.hasError ? "true" : "false")
     << ",\"error_message\":\"\",\"diagnostics\":";
  writeAnalyzeDiagnosticsJson(os, analyzed.diag.diags);
  os << ",\"symbols\":[";
  const auto &syms = analyzed.index.symbols();
  for (size_t i = 0; i < syms.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeAnalyzeSymbolJson(os, analyzed.index, syms[i]);
  }
  os << "],\"references\":[";
  const auto &refs = analyzed.index.references();
  for (size_t i = 0; i < refs.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeAnalyzeReferenceJson(os, analyzed.index, refs[i]);
  }
  os << "],\"modules\":";
  writeAnalyzeModulesJson(os, analyzed.ast, analyzed.index);

  QueryHit primaryHit;
  if (opts.hasSingleQuery) {
    SemanticCursorQuery q = opts.singleQuery;
    if (q.file.empty())
      q.file = defaultFile;
    primaryHit = lookupAtCursor(analyzed.index, q);
  } else if (!opts.queries.empty()) {
    SemanticCursorQuery q = opts.queries.front();
    if (q.file.empty())
      q.file = defaultFile;
    primaryHit = lookupAtCursor(analyzed.index, q);
  }
  os << ",\"hover\":";
  writeHoverJson(os, primaryHit);
  os << ",\"definition\":";
  writeDefinitionJson(os, primaryHit);
  os << ",\"query_results\":[";
  std::vector<SemanticCursorQuery> allQueries = opts.queries;
  if (opts.hasSingleQuery)
    allQueries.insert(allQueries.begin(), opts.singleQuery);
  for (size_t i = 0; i < allQueries.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeQueryResultEntry(os, analyzed.index, allQueries[i], defaultFile);
  }
  os << "]}";
  return os.str();
}

struct DiagramResponsePayload {
  bool ok = false;
  DiagramKind kind = DiagramKind::Block;
  DiagramFormat format = DiagramFormat::Json;
  std::string topModule;
  std::string rendered;
  std::string errMsg;
};

std::string makeDiagramResponseJson(const DiagramResponsePayload &resp,
                                    const std::vector<Diagnostic> &diags) {
  std::ostringstream os;
  os << "{\"ok\":" << (resp.ok ? "true" : "false") << ",\"kind\":\""
     << diagramKindToString(resp.kind) << "\",\"format\":\""
     << diagramFormatToString(resp.format) << "\",\"top_module\":\""
     << jsonEscape(resp.topModule) << "\",\"output\":\""
     << jsonEscape(resp.rendered) << "\",\"graph\":";
  if (resp.ok && resp.format == DiagramFormat::Json && !resp.rendered.empty())
    os << resp.rendered;
  else
    os << "null";
  os << ",\"diagnostics\":";
  writeAnalyzeDiagnosticsJson(os, diags);
  os << ",\"error_message\":\"" << jsonEscape(resp.errMsg) << "\"}";
  return os.str();
}

std::string finalizeDiagramFromCompiled(const FrontendCompileResult &feRes,
                                        const WasmParsedOptions &opts) {
  if (feRes.diag.hasError) {
    return makeDiagramResponseJson(
        {false, opts.diagramKind, opts.diagramFormat, "", "", ""},
        feRes.diag.diags);
  }
  DiagramGraph graph;
  std::string buildErr;
  if (!buildProgramDiagram(feRes.structuredProgram, opts.fe.topName,
                           opts.diagramKind, graph, buildErr)) {
    return makeDiagramResponseJson(
        {false, opts.diagramKind, opts.diagramFormat, "", "", buildErr},
        feRes.diag.diags);
  }
  const std::string rendered = renderDiagram(graph, opts.diagramFormat);
  return makeDiagramResponseJson({true, opts.diagramKind, opts.diagramFormat,
                                  graph.moduleName, rendered, ""},
                                 feRes.diag.diags);
}

DebugSVOptions buildWasmDebugSvOptions(const WasmParsedOptions &opts) {
  DebugSVOptions svOpts = makeDebugSVOptions(opts.fe.config);
  if (opts.hasEmitHeaderComment)
    svOpts.emitHeaderComment = opts.emitHeaderComment;
  if (opts.hasEmitInitComments)
    svOpts.emitInitComments = opts.emitInitComments;
  if (opts.hasEmitSourceLocComments)
    svOpts.emitSourceLocComments = opts.emitSourceLocComments;
  return svOpts;
}

void configureDebugSvFrontendOpts(WasmParsedOptions &opts) {
  opts.fe.buildStructuredIR = true;
  if (!opts.fe.usedOptOrDebugFlag) {
    opts.fe.config.optLevel = OptLevel::O0;
    opts.fe.config.debugMode = true;
  }
}

bool isOnlySimExclusionError(const FrontendCompileResult &feRes) {
  return feRes.diag.diags.size() == 1U && feRes.diag.diags[0].code == "E5001";
}

std::string makeDebugSvResponseJson(bool ok, const std::string &topModule,
                                    const std::string &svText,
                                    const std::string &debugMapRaw,
                                    const std::vector<Diagnostic> &diags,
                                    const std::string &errMsg) {
  std::ostringstream os;
  os << "{\"ok\":" << (ok ? "true" : "false") << ",\"top_module\":\""
     << jsonEscape(topModule) << "\",\"sv\":\"" << jsonEscape(svText)
     << "\",\"debug_map\":";
  if (ok && !debugMapRaw.empty())
    os << debugMapRaw;
  else
    os << "null";
  os << ",\"diagnostics\":";
  writeAnalyzeDiagnosticsJson(os, diags);
  os << ",\"error_message\":\"" << jsonEscape(errMsg) << "\"}";
  return os.str();
}

std::string finalizeDebugSvFromCompiled(const FrontendCompileResult &feRes,
                                        const WasmParsedOptions &opts) {
  if (feRes.diag.hasError || feRes.selectedModule == nullptr) {
    const std::string err =
        feRes.diag.hasError ? "" : "no top module selected";
    return makeDebugSvResponseJson(false, "", "", "", feRes.diag.diags, err);
  }
  const DebugSVOptions svOpts = buildWasmDebugSvOptions(opts);
  const std::string svText =
      opts.declarationsOnly
          ? emitDebugSVDeclarations(feRes.structuredProgram, svOpts)
          : emitDebugSV(feRes.structuredProgram, svOpts);
  const std::string debugMapRaw =
      coreModuleToDebugMapJson(*feRes.selectedModule);
  return makeDebugSvResponseJson(true, feRes.selectedModule->name, svText,
                                 debugMapRaw, feRes.diag.diags, "");
}

} // namespace

WasmCompileResult wasmCheckSource(const std::string &filename,
                                  const std::string &source,
                                  const std::string &optionsJson) {
  WasmParsedOptions opts;
  opts.fe.checkOnly = true;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Compile, opts, err))
    return makeWasmCompileError(std::move(err));
  const std::string name = filename.empty() ? "input.nsx" : filename;
  return buildWasmCompileResult(compileSourceToCoreIR(name, source, opts.fe));
}

WasmCompileResult wasmCheckWorkspace(const std::string &filesJson,
                                     const std::string &entryFilesJson,
                                     const std::string &optionsJson) {
  WasmParsedOptions opts;
  opts.fe.checkOnly = true;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Compile, opts, err))
    return makeWasmCompileError(std::move(err));
  FrontendCompileResult feRes;
  if (!compileVirtualWorkspace(filesJson, entryFilesJson,
                               /*allowAutoEntryInfer=*/true, opts.fe, feRes,
                               err)) {
    return makeWasmCompileError(std::move(err));
  }
  return buildWasmCompileResult(feRes);
}

std::string wasmAnalyzeSource(const std::string &filename,
                              const std::string &source,
                              const std::string &optionsJson) {
  WasmParsedOptions opts;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Analyze, opts, err))
    return makeAnalyzeErrorJson(err);
  if (!opts.fe.usedTargetFlag)
    opts.fe.config.target = CompileTarget::Sim;
  const std::string name = filename.empty() ? "input.nsx" : filename;
  FrontendAnalysisOptions analysisOpts;
  analysisOpts.preprocessor = opts.fe.ppOpts;
  analysisOpts.compile = opts.fe.config;
  FrontendAnalysisResult analyzed =
      analyzeSourceBuffer(name, source, analysisOpts);
  return serializeAnalysisOutput(analyzed, opts, name);
}

std::string wasmAnalyzeWorkspace(const std::string &filesJson,
                                 const std::string &entryFilesJson,
                                 const std::string &optionsJson) {
  WasmParsedOptions opts;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Analyze, opts, err))
    return makeAnalyzeErrorJson(err);
  if (!opts.fe.usedTargetFlag)
    opts.fe.config.target = CompileTarget::Sim;

  std::vector<std::pair<std::string, std::string>> vfiles;
  std::vector<std::string> entryRel;
  if (!parseWorkspaceInputs(filesJson, entryFilesJson,
                            /*allowAutoEntryInfer=*/true, vfiles, entryRel,
                            err)) {
    return makeAnalyzeErrorJson(err);
  }
  ScopedVirtualWorkspace ws;
  if (!ws.materializeAndEnter(vfiles, err))
    return makeAnalyzeErrorJson(err);

  FrontendAnalysisOptions analysisOpts;
  analysisOpts.preprocessor = opts.fe.ppOpts;
  analysisOpts.preprocessor.includeDirs.insert(
      analysisOpts.preprocessor.includeDirs.begin(), ".");
  for (const auto &kv : vfiles) {
    const std::string norm =
        stripLeadingDotSlash(fs::path(kv.first).lexically_normal().string());
    analysisOpts.preprocessor.virtualFiles[norm] = kv.second;
  }
  analysisOpts.compile = opts.fe.config;

  std::vector<std::pair<std::string, std::string>> sources;
  std::vector<std::string> normEntries;
  sources.reserve(entryRel.size());
  normEntries.reserve(entryRel.size());
  for (const auto &rel : entryRel) {
    const std::string norm =
        stripLeadingDotSlash(fs::path(rel).lexically_normal().string());
    normEntries.push_back(norm);
    std::string text;
    auto vfIt = analysisOpts.preprocessor.virtualFiles.find(norm);
    if (vfIt != analysisOpts.preprocessor.virtualFiles.end()) {
      text = vfIt->second;
    } else if (!readTextFile(norm, text, err)) {
      return makeAnalyzeErrorJson(err);
    }
    sources.emplace_back(norm, std::move(text));
  }
  applyInferredStdlibPackageSettings(normEntries, opts.fe.usedEditionFlag,
                                     analysisOpts.preprocessor,
                                     analysisOpts.compile);

  FrontendAnalysisResult analyzed = analyzeSourceBuffers(sources, analysisOpts);
  return serializeAnalysisOutput(analyzed, opts, sources.front().first);
}

std::string wasmDiagramSource(const std::string &filename,
                              const std::string &source,
                              const std::string &optionsJson) {
  WasmParsedOptions opts;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Diagram, opts, err)) {
    return makeDiagramResponseJson(
        {false, opts.diagramKind, opts.diagramFormat, "", "", err}, {});
  }
  opts.fe.checkOnly = true;
  opts.fe.buildStructuredIR = true;
  const std::string name = filename.empty() ? "input.nsx" : filename;
  FrontendCompileResult feRes = compileSourceToCoreIR(name, source, opts.fe);
  return finalizeDiagramFromCompiled(feRes, opts);
}

std::string wasmDiagramWorkspace(const std::string &filesJson,
                                 const std::string &entryFilesJson,
                                 const std::string &optionsJson) {
  WasmParsedOptions opts;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Diagram, opts, err)) {
    return makeDiagramResponseJson(
        {false, opts.diagramKind, opts.diagramFormat, "", "", err}, {});
  }
  opts.fe.checkOnly = true;
  opts.fe.buildStructuredIR = true;
  FrontendCompileResult feRes;
  if (!compileVirtualWorkspace(filesJson, entryFilesJson,
                               /*allowAutoEntryInfer=*/true, opts.fe, feRes,
                               err)) {
    return makeDiagramResponseJson(
        {false, opts.diagramKind, opts.diagramFormat, "", "", err}, {});
  }
  return finalizeDiagramFromCompiled(feRes, opts);
}

std::string wasmEmitDebugSvSource(const std::string &filename,
                                  const std::string &source,
                                  const std::string &optionsJson) {
  WasmParsedOptions opts;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::DebugSv, opts, err))
    return makeDebugSvResponseJson(false, "", "", "", {}, err);
  configureDebugSvFrontendOpts(opts);
  const std::string name = filename.empty() ? "input.nsx" : filename;
  FrontendCompileResult feRes = compileSourceToCoreIR(name, source, opts.fe);
  if (!opts.fe.usedTargetFlag && isOnlySimExclusionError(feRes)) {
    opts.fe.config.target = CompileTarget::Sim;
    feRes = compileSourceToCoreIR(name, source, opts.fe);
  }
  return finalizeDebugSvFromCompiled(feRes, opts);
}

std::string wasmEmitDebugSvWorkspace(const std::string &filesJson,
                                     const std::string &entryFilesJson,
                                     const std::string &optionsJson) {
  WasmParsedOptions opts;
  std::string err;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::DebugSv, opts, err))
    return makeDebugSvResponseJson(false, "", "", "", {}, err);
  configureDebugSvFrontendOpts(opts);
  FrontendCompileResult feRes;
  if (!compileVirtualWorkspace(filesJson, entryFilesJson,
                               /*allowAutoEntryInfer=*/true, opts.fe, feRes,
                               err)) {
    return makeDebugSvResponseJson(false, "", "", "", {}, err);
  }
  if (!opts.fe.usedTargetFlag && isOnlySimExclusionError(feRes)) {
    opts.fe.config.target = CompileTarget::Sim;
    if (!compileVirtualWorkspace(filesJson, entryFilesJson,
                                 /*allowAutoEntryInfer=*/true, opts.fe, feRes,
                                 err)) {
      return makeDebugSvResponseJson(false, "", "", "", {}, err);
    }
  }
  return finalizeDebugSvFromCompiled(feRes, opts);
}

WasmVerifyResult wasmVerifyWorkspace(const std::string &filesJson,
                                     const std::string &entryFilesJson,
                                     unsigned bound, bool prove,
                                     const std::string &optionsJson) {
  WasmVerifyResult out;
  if (bound > nsx::verify::kMaxSmtUnrollBound) {
    out.errorMessage = "bound " + std::to_string(bound) + " exceeds maximum " +
                       std::to_string(nsx::verify::kMaxSmtUnrollBound);
    return out;
  }
  WasmParsedOptions opts;
  if (!parseWasmOptions(optionsJson, WasmOptionDomain::Compile, opts,
                        out.errorMessage)) {
    return out;
  }
  opts.fe.checkOnly = true;
  FrontendCompileResult feRes;
  if (!compileVirtualWorkspace(filesJson, entryFilesJson,
                               /*allowAutoEntryInfer=*/true, opts.fe, feRes,
                               out.errorMessage)) {
    return out;
  }
  return executeVerifyOnCompiled(feRes, bound, prove);
}

WasmSimResult wasmSimulateWorkspace(const std::string &filesJson,
                                    const std::string &entryFilesJson,
                                    unsigned maxCycles,
                                    const std::string &stimulusScript,
                                    const std::string &optionsJson) {
  WasmSimResult out;
  WasmParsedOptions opts;
  if (!prepareSimCompileOptions(maxCycles, stimulusScript, optionsJson, opts,
                                out.errorMessage)) {
    return out;
  }
  FrontendCompileResult feRes;
  if (!compileVirtualWorkspace(filesJson, entryFilesJson,
                               /*allowAutoEntryInfer=*/true, opts.fe, feRes,
                               out.errorMessage)) {
    return out;
  }
  return executeSimulateOnCompiled(feRes, maxCycles, stimulusScript);
}

} // namespace nsx::wasm
