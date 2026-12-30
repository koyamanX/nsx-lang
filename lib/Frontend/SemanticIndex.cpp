// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/SemanticIndex.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/Parser.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Sema.h"
#include "nsx/Frontend/Token.h"

#include <cstddef>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe {

namespace {

void applyOriginTable(const std::vector<SourceLineOrigin> &origins,
                      SourceLoc &targetLoc) {
  if (targetLoc.line <= 0)
    return;
  const auto zeroBased = static_cast<size_t>(targetLoc.line - 1);
  if (zeroBased >= origins.size())
    return;
  const auto &mapped = origins[zeroBased];
  if (targetLoc.endLine > 0) {
    int mappedEnd = mapped.line;
    const auto endIdx = static_cast<size_t>(targetLoc.endLine - 1);
    if (targetLoc.endLine != targetLoc.line && endIdx < origins.size() &&
        origins[endIdx].file == mapped.file &&
        origins[endIdx].line >= mapped.line) {
      mappedEnd = origins[endIdx].line;
    }
    targetLoc.endLine = mappedEnd;
  }
  targetLoc.file = mapped.file;
  targetLoc.line = mapped.line;
}

void remapDiagnosticOrigins(const std::vector<SourceLineOrigin> &origins,
                            Diagnostic &d) {
  applyOriginTable(origins, d.loc);
  for (FixItEdit &fx : d.fixits) {
    SourceLoc fxLoc{fx.file, fx.line, fx.column, fx.endLine, fx.endColumn};
    applyOriginTable(origins, fxLoc);
    fx.file = std::move(fxLoc.file);
    fx.line = fxLoc.line;
    fx.endLine = fxLoc.endLine;
  }
}

std::string buildRefDedupKey(const SemanticReference &ref) {
  std::string key;
  key.reserve(ref.refSpan.file.size() + 48);
  key.append(ref.refSpan.file);
  key.push_back(':');
  key.append(std::to_string(ref.refSpan.line));
  key.push_back(':');
  key.append(std::to_string(ref.refSpan.column));
  key.push_back(':');
  key.append(std::to_string(ref.refSpan.endLine));
  key.push_back(':');
  key.append(std::to_string(ref.refSpan.endColumn));
  key.push_back(':');
  key.append(std::to_string(ref.targetId));
  return key;
}

std::string buildExprLocKey(const SourceLoc &loc,
                            const std::string &moduleName) {
  std::string key;
  key.reserve(loc.file.size() + moduleName.size() + 32);
  key.append(loc.file);
  key.push_back(':');
  key.append(std::to_string(loc.line));
  key.push_back(':');
  key.append(std::to_string(loc.column));
  key.push_back(':');
  key.append(moduleName);
  return key;
}

} // namespace

const char *semanticSymbolKindName(SemanticSymbolKind kind) {
  switch (kind) {
  case SemanticSymbolKind::Input:
    return "input";
  case SemanticSymbolKind::Output:
    return "output";
  case SemanticSymbolKind::Inout:
    return "inout";
  case SemanticSymbolKind::Wire:
    return "wire";
  case SemanticSymbolKind::Reg:
    return "reg";
  case SemanticSymbolKind::Mem:
    return "mem";
  case SemanticSymbolKind::FuncIn:
    return "func_in";
  case SemanticSymbolKind::FuncOut:
    return "func_out";
  case SemanticSymbolKind::FuncSelf:
    return "func_self";
  case SemanticSymbolKind::ProcName:
    return "proc_name";
  case SemanticSymbolKind::StateName:
    return "state_name";
  case SemanticSymbolKind::Struct:
    return "struct";
  case SemanticSymbolKind::StructMember:
    return "struct_member";
  case SemanticSymbolKind::StructVar:
    return "struct_var";
  case SemanticSymbolKind::Module:
    return "module";
  case SemanticSymbolKind::Declare:
    return "declare";
  case SemanticSymbolKind::Submodule:
    return "submodule";
  case SemanticSymbolKind::Integer:
    return "integer";
  case SemanticSymbolKind::Variable:
    return "variable";
  case SemanticSymbolKind::ParamInt:
    return "param_int";
  case SemanticSymbolKind::ParamStr:
    return "param_str";
  case SemanticSymbolKind::LabelName:
    return "label_name";
  }
  return "wire";
}

bool SymbolSpan::contains(const std::string &targetFile, int targetLine,
                          int targetCol) const {
  if (file != targetFile || targetLine < line || targetLine > endLine)
    return false;
  if (line == endLine)
    return targetCol >= column && targetCol < endColumn;
  if (targetLine == line)
    return targetCol >= column;
  if (targetLine == endLine)
    return targetCol < endColumn;
  return true;
}

bool SymbolSpan::touchesEnd(const std::string &targetFile, int targetLine,
                            int targetCol) const {
  return file == targetFile && targetLine == endLine && targetCol == endColumn;
}

SymbolSpan makeIdentifierSpan(const SourceLoc &loc, const std::string &ident) {
  int spanLen = ident.empty() ? 1 : static_cast<int>(ident.size());
  return SymbolSpan{loc.file, loc.line, loc.column, loc.line,
                    loc.column + spanLen};
}

SemanticIndex::SemanticIndex() = default;
SemanticIndex::~SemanticIndex() = default;
SemanticIndex::SemanticIndex(const SemanticIndex &) = default;
SemanticIndex &SemanticIndex::operator=(const SemanticIndex &) = default;
SemanticIndex::SemanticIndex(SemanticIndex &&) noexcept = default;
SemanticIndex &SemanticIndex::operator=(SemanticIndex &&) noexcept = default;

void SemanticIndex::clear() {
  symbols_.clear();
  references_.clear();
  expressions_.clear();
  symbolsByModule_.clear();
  symbolsByScope_.clear();
  refsByTarget_.clear();
  declsByFileLine_.clear();
  refsByFileLine_.clear();
  exprsByFileLine_.clear();
  seenRefKeys_.clear();
  exprIndexByLocKey_.clear();
}

SymbolId SemanticIndex::addSymbol(SemanticSymbol symbol) {
  auto nextId = static_cast<SymbolId>(symbols_.size() + 1);
  symbol.id = nextId;
  size_t vecIdx = symbols_.size();
  if (!symbol.moduleName.empty())
    symbolsByModule_[symbol.moduleName].push_back(nextId);
  if (!symbol.scopeName.empty())
    symbolsByScope_[symbol.scopeName].push_back(nextId);
  if (!symbol.isImplicit && !symbol.declSpan.file.empty()) {
    for (int ln = symbol.declSpan.line; ln <= symbol.declSpan.endLine; ++ln)
      declsByFileLine_[symbol.declSpan.file][ln].push_back(vecIdx);
  }
  symbols_.push_back(std::move(symbol));
  return nextId;
}

void SemanticIndex::updateSymbolWidth(SymbolId id, SemanticWidth width,
                                      bool isSigned, bool widthResolved) {
  if (id == kInvalidSymbolId || id > symbols_.size())
    return;
  auto &sym = symbols_[id - 1];
  sym.width = width;
  sym.isSigned = isSigned;
  sym.widthResolved = widthResolved;
}

void SemanticIndex::updateSymbolMemDepth(SymbolId id, unsigned memDepth) {
  if (id == kInvalidSymbolId || id > symbols_.size())
    return;
  symbols_[id - 1].memDepth = memDepth;
}

void SemanticIndex::addReference(SemanticReference ref) {
  if (ref.targetId == kInvalidSymbolId || ref.targetId > symbols_.size() ||
      ref.refSpan.file.empty())
    return;
  if (!seenRefKeys_.insert(buildRefDedupKey(ref)).second)
    return;
  size_t refIdx = references_.size();
  refsByTarget_[ref.targetId].push_back(refIdx);
  for (int ln = ref.refSpan.line; ln <= ref.refSpan.endLine; ++ln)
    refsByFileLine_[ref.refSpan.file][ln].push_back(refIdx);
  references_.push_back(std::move(ref));
}

void SemanticIndex::addExprInfo(SemanticExprInfo exprInfo) {
  if (exprInfo.loc.file.empty())
    return;
  std::string key = buildExprLocKey(exprInfo.loc, exprInfo.moduleName);
  auto it = exprIndexByLocKey_.find(key);
  if (it != exprIndexByLocKey_.end()) {
    if (exprInfo.widthResolved)
      expressions_[it->second] = std::move(exprInfo);
    return;
  }
  size_t exprIdx = expressions_.size();
  exprIndexByLocKey_[key] = exprIdx;
  exprsByFileLine_[exprInfo.loc.file][exprInfo.loc.line].push_back(exprIdx);
  expressions_.push_back(std::move(exprInfo));
}

const SemanticSymbol *SemanticIndex::getSymbol(SymbolId id) const {
  if (id == kInvalidSymbolId || id > symbols_.size())
    return nullptr;
  return &symbols_[id - 1];
}

std::vector<const SemanticSymbol *>
SemanticIndex::symbolsInModule(const std::string &moduleName) const {
  std::vector<const SemanticSymbol *> out;
  auto it = symbolsByModule_.find(moduleName);
  if (it == symbolsByModule_.end())
    return out;
  out.reserve(it->second.size());
  for (SymbolId id : it->second) {
    if (const auto *sym = getSymbol(id))
      out.push_back(sym);
  }
  return out;
}

const SemanticSymbol *
SemanticIndex::findSymbolInModule(const std::string &moduleName,
                                  const std::string &name) const {
  auto it = symbolsByModule_.find(moduleName);
  if (it == symbolsByModule_.end())
    return nullptr;
  for (SymbolId id : it->second) {
    const auto *sym = getSymbol(id);
    if (sym && sym->name == name && sym->kind != SemanticSymbolKind::Declare &&
        sym->kind != SemanticSymbolKind::Module)
      return sym;
  }
  for (SymbolId id : it->second) {
    const auto *sym = getSymbol(id);
    if (sym && sym->name == name)
      return sym;
  }
  return nullptr;
}

const SemanticSymbol *
SemanticIndex::findSymbolInScope(const std::string &scopeName,
                                 const std::string &name) const {
  auto it = symbolsByScope_.find(scopeName);
  if (it == symbolsByScope_.end())
    return nullptr;
  for (SymbolId id : it->second) {
    const auto *sym = getSymbol(id);
    if (sym && sym->name == name)
      return sym;
  }
  return nullptr;
}

std::vector<const SemanticReference *>
SemanticIndex::findReferences(SymbolId declId) const {
  std::vector<const SemanticReference *> out;
  auto it = refsByTarget_.find(declId);
  if (it == refsByTarget_.end())
    return out;
  out.reserve(it->second.size());
  for (size_t idx : it->second)
    out.push_back(&references_[idx]);
  return out;
}

const SemanticReference *SemanticIndex::findReferenceAt(const std::string &file,
                                                        int line,
                                                        int column) const {
  auto fIt = refsByFileLine_.find(file);
  if (fIt == refsByFileLine_.end())
    return nullptr;
  auto lIt = fIt->second.find(line);
  if (lIt == fIt->second.end())
    return nullptr;
  for (size_t idx : lIt->second) {
    if (references_[idx].refSpan.contains(file, line, column))
      return &references_[idx];
  }
  for (size_t idx : lIt->second) {
    if (references_[idx].refSpan.touchesEnd(file, line, column))
      return &references_[idx];
  }
  return nullptr;
}

const SemanticSymbol *SemanticIndex::findDeclarationAt(const std::string &file,
                                                       int line,
                                                       int column) const {
  auto fIt = declsByFileLine_.find(file);
  if (fIt == declsByFileLine_.end())
    return nullptr;
  auto lIt = fIt->second.find(line);
  if (lIt == fIt->second.end())
    return nullptr;
  for (size_t idx : lIt->second) {
    if (symbols_[idx].declSpan.contains(file, line, column))
      return &symbols_[idx];
  }
  for (size_t idx : lIt->second) {
    if (symbols_[idx].declSpan.touchesEnd(file, line, column))
      return &symbols_[idx];
  }
  return nullptr;
}

const SemanticSymbol *SemanticIndex::findSymbolAt(const std::string &file,
                                                  int line, int column) const {
  if (const auto *ref = findReferenceAt(file, line, column))
    return getSymbol(ref->targetId);
  return findDeclarationAt(file, line, column);
}

const SemanticExprInfo *SemanticIndex::findExprAt(const std::string &file,
                                                  int line, int column) const {
  auto fIt = exprsByFileLine_.find(file);
  if (fIt == exprsByFileLine_.end())
    return nullptr;
  auto lIt = fIt->second.find(line);
  if (lIt == fIt->second.end())
    return nullptr;
  const SemanticExprInfo *best = nullptr;
  for (size_t idx : lIt->second) {
    const auto &info = expressions_[idx];
    if (info.loc.column == column)
      return &info;
    if (info.loc.column <= column &&
        (!best || info.loc.column > best->loc.column))
      best = &info;
  }
  return best;
}

namespace {

void writeSpanJson(std::ostringstream &os, const SymbolSpan &sp) {
  os << "{\"file\":\"" << jsonEscape(sp.file) << "\",\"line\":" << sp.line
     << ",\"column\":" << sp.column << ",\"endLine\":" << sp.endLine
     << ",\"endColumn\":" << sp.endColumn << "}";
}

void writeWidthJson(std::ostringstream &os, const SemanticWidth &w) {
  os << "{\"t\":" << w.t << ",\"v\":" << w.v << ",\"s\":" << w.s << "}";
}

void writeSymbolJson(std::ostringstream &os, const SemanticIndex &index,
                     const SemanticSymbol &sym) {
  os << "{\"id\":" << sym.id << ",\"name\":\"" << jsonEscape(sym.name)
     << "\",\"kind\":\"" << semanticSymbolKindName(sym.kind)
     << "\",\"module\":\"" << jsonEscape(sym.moduleName) << "\",\"scope\":\""
     << jsonEscape(sym.scopeName) << "\",\"typeName\":\""
     << jsonEscape(sym.typeName) << "\",\"declSpan\":";
  writeSpanJson(os, sym.declSpan);
  os << ",\"width\":";
  writeWidthJson(os, sym.width);
  os << ",\"isSigned\":" << (sym.isSigned ? "true" : "false")
     << ",\"widthResolved\":" << (sym.widthResolved ? "true" : "false")
     << ",\"memDepth\":" << sym.memDepth
     << ",\"isImplicit\":" << (sym.isImplicit ? "true" : "false")
     << ",\"declareId\":" << sym.declareId
     << ",\"referenceCount\":" << index.findReferences(sym.id).size() << "}";
}

void writeReferenceJson(std::ostringstream &os, const SemanticIndex &index,
                        const SemanticReference &ref) {
  const SemanticSymbol *target = index.getSymbol(ref.targetId);
  os << "{\"refSpan\":";
  writeSpanJson(os, ref.refSpan);
  os << ",\"module\":\"" << jsonEscape(ref.moduleName)
     << "\",\"targetId\":" << ref.targetId << ",\"targetName\":\""
     << (target ? jsonEscape(target->name) : "") << "\",\"targetKind\":\""
     << (target ? semanticSymbolKindName(target->kind) : "")
     << "\",\"resolvedWidth\":";
  writeWidthJson(os, ref.resolvedWidth);
  os << ",\"isSigned\":" << (ref.isSigned ? "true" : "false")
     << ",\"widthResolved\":" << (ref.widthResolved ? "true" : "false")
     << ",\"isWrite\":" << (ref.isWrite ? "true" : "false") << "}";
}

void writeExprJson(std::ostringstream &os, const SemanticExprInfo &ei) {
  os << "{\"loc\":{\"file\":\"" << jsonEscape(ei.loc.file)
     << "\",\"line\":" << ei.loc.line << ",\"column\":" << ei.loc.column
     << "},\"module\":\"" << jsonEscape(ei.moduleName) << "\",\"width\":";
  writeWidthJson(os, ei.width);
  os << ",\"isSigned\":" << (ei.isSigned ? "true" : "false")
     << ",\"isUnsized\":" << (ei.isUnsized ? "true" : "false")
     << ",\"widthResolved\":" << (ei.widthResolved ? "true" : "false") << "}";
}

void writeQueryJson(std::ostringstream &os, const SemanticIndex &index,
                    const SemanticCursorQuery &q) {
  const SemanticSymbol *sym = index.findSymbolAt(q.file, q.line, q.column);
  const SemanticReference *ref =
      index.findReferenceAt(q.file, q.line, q.column);
  const SemanticSymbol *decl =
      index.findDeclarationAt(q.file, q.line, q.column);
  const SemanticExprInfo *expr = index.findExprAt(q.file, q.line, q.column);
  os << "{\"file\":\"" << jsonEscape(q.file) << "\",\"line\":" << q.line
     << ",\"column\":" << q.column
     << ",\"isReference\":" << (ref != nullptr ? "true" : "false")
     << ",\"isDeclaration\":" << (decl != nullptr ? "true" : "false")
     << ",\"symbol\":";
  if (sym)
    writeSymbolJson(os, index, *sym);
  else
    os << "null";
  os << ",\"expr\":";
  if (expr)
    writeExprJson(os, *expr);
  else
    os << "null";
  os << "}";
}

} // namespace

std::string semanticIndexToJson(
    const SemanticIndex &index,
    const std::vector<SemanticCursorQuery> &queries) {
  std::ostringstream os;
  os << "{\n  \"symbols\": [";
  const auto &syms = index.symbols();
  for (size_t i = 0; i < syms.size(); ++i) {
    os << (i == 0 ? "\n    " : ",\n    ");
    writeSymbolJson(os, index, syms[i]);
  }
  os << (syms.empty() ? "],\n" : "\n  ],\n") << "  \"references\": [";
  const auto &refs = index.references();
  for (size_t i = 0; i < refs.size(); ++i) {
    os << (i == 0 ? "\n    " : ",\n    ");
    writeReferenceJson(os, index, refs[i]);
  }
  os << (refs.empty() ? "],\n" : "\n  ],\n") << "  \"expressions\": [";
  const auto &exprs = index.expressions();
  for (size_t i = 0; i < exprs.size(); ++i) {
    os << (i == 0 ? "\n    " : ",\n    ");
    writeExprJson(os, exprs[i]);
  }
  os << (exprs.empty() ? "],\n" : "\n  ],\n") << "  \"queries\": [";
  for (size_t i = 0; i < queries.size(); ++i) {
    os << (i == 0 ? "\n    " : ",\n    ");
    writeQueryJson(os, index, queries[i]);
  }
  os << (queries.empty() ? "]\n}\n" : "\n  ]\n}\n");
  return os.str();
}

FrontendAnalysisResult
analyzeSourceBuffer(const std::string &filename, const std::string &source,
                    const FrontendAnalysisOptions &options) {
  return analyzeSourceBuffers({{filename, source}}, options);
}

static void appendUniqueIncludedFiles(
    const std::vector<std::string> &included,
    std::unordered_set<std::string> &seenIncludes,
    std::vector<std::string> &out) {
  for (const auto &incPath : included) {
    if (!incPath.empty() && seenIncludes.insert(incPath).second)
      out.push_back(incPath);
  }
}

static void remapPreprocessedUnit(const PreprocessResult &pp, size_t diagMark,
                                  DiagnosticEngine &diag,
                                  std::vector<Token> &unitTokens) {
  if (!pp.used || pp.lineOrigins.empty())
    return;
  for (size_t k = diagMark; k < diag.diags.size(); ++k)
    remapDiagnosticOrigins(pp.lineOrigins, diag.diags[k]);
  for (Token &tk : unitTokens)
    applyOriginTable(pp.lineOrigins, tk.loc);
}

FrontendAnalysisResult analyzeSourceBuffers(
    const std::vector<std::pair<std::string, std::string>> &sources,
    const FrontendAnalysisOptions &options) {
  FrontendAnalysisResult res;
  if (sources.empty())
    return res;

  PreprocessorOptions ppOpts = options.preprocessor;
  CompileConfig cfg = options.compile;
  if (cfg.compatMode == CompatMode::Nsl || ppOpts.compatMode == CompatMode::Nsl) {
    cfg.compatMode = CompatMode::Nsl;
    ppOpts.compatMode = CompatMode::Nsl;
  }

  struct BufferRun {
    LanguageEdition edition = LanguageEdition::V1_0;
    std::string pkg;
    std::string lastFile;
    std::vector<Token> tokens;
  };
  std::vector<BufferRun> runs;
  bool hasPackages =
      !ppOpts.filePackages.empty() || !ppOpts.defaultPackageName.empty();
  std::unordered_set<std::string> seenIncludes;
  for (const auto &[filePath, rawSource] : sources) {
    PreprocessorOptions filePp = ppOpts;
    filePp.edition = resolveFileEditionInOpts(filePath, ppOpts);
    std::string filePkg = resolveFilePackageInOpts(filePath, ppOpts);
    const PreprocessResult pp =
        preprocessSource(filePath, rawSource, filePp, res.diag, res.reqIds);
    appendUniqueIncludedFiles(pp.includedFiles, seenIncludes,
                              res.includedFiles);
    const size_t diagMark = res.diag.diags.size();
    std::vector<Token> unitTokens =
        tokenize(filePath, pp.used ? pp.text : rawSource, res.diag, res.reqIds,
                 filePp.compatMode, filePp.edition);
    remapPreprocessedUnit(pp, diagMark, res.diag, unitTokens);
    if (!unitTokens.empty() && unitTokens.back().kind == TokKind::Eof)
      unitTokens.pop_back();
    bool separateRun = runs.empty() || runs.back().edition != filePp.edition ||
                       runs.back().pkg != filePkg ||
                       (hasPackages && filePp.edition == LanguageEdition::V1_1);
    if (separateRun)
      runs.push_back(BufferRun{filePp.edition, filePkg, filePath, {}});
    runs.back().lastFile = filePath;
    runs.back().tokens.insert(runs.back().tokens.end(),
                              std::make_move_iterator(unitTokens.begin()),
                              std::make_move_iterator(unitTokens.end()));
  }
  if (runs.size() == 1U) {
    runs[0].tokens.push_back(
        Token{TokKind::Eof, "", {runs[0].lastFile, 1, 1}});
    res.ast = parseSourceUnit(runs[0].tokens, res.diag, res.reqIds,
                              cfg.compatMode, runs[0].edition);
    if (!runs[0].pkg.empty())
      tagSourceUnitPackage(res.ast, runs[0].pkg, /*implicitPubForV10=*/true);
  } else {
    res.ast = SourceUnitAST{};
    for (auto &run : runs) {
      run.tokens.push_back(Token{TokKind::Eof, "", {run.lastFile, 1, 1}});
      SourceUnitAST part = parseSourceUnit(
          run.tokens, res.diag, res.reqIds, cfg.compatMode, run.edition);
      tagSourceUnitPackage(part, run.pkg, /*implicitPubForV10=*/true);
      mergeSourceUnitInto(res.ast, std::move(part));
    }
  }
  res.core = elaborateAndCheck(res.ast, cfg, res.diag, res.reqIds, &res.index);
  return res;
}

} // namespace nsx::fe
