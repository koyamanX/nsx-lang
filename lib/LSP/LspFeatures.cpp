// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/LspFeatures.h"

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/SemanticIndex.h"
#include "nsx/LSP/Json.h"
#include "nsx/LSP/JsonRpc.h"
#include "nsx/LSP/LspWorkspace.h"
#include "nsx/LSP/TextPosition.h"
#include "nsx/LSP/Uri.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::lsp {

namespace {

using nsx::fe::ControlPortDeclAST;
using nsx::fe::DeclItemAST;
using nsx::fe::FixItEdit;
using nsx::fe::kInvalidSymbolId;
using nsx::fe::SemanticExprInfo;
using nsx::fe::SemanticIndex;
using nsx::fe::SemanticReference;
using nsx::fe::SemanticSymbol;
using nsx::fe::SemanticSymbolKind;
using nsx::fe::SemanticWidth;
using nsx::fe::SourceUnitAST;
using nsx::fe::SymbolId;
using nsx::fe::SymbolSpan;

struct CursorContext {
  std::string uri;
  std::string filePath;
  std::string docText;
  LspPosition lspPos;
  int nsxLine1 = 1;
  int nsxCol1 = 1;
  const AnalysisUnitCache *unit = nullptr;
};

struct CursorLookupHit {
  const SemanticSymbol *sym = nullptr;
  const SemanticReference *ref = nullptr;
  const SemanticSymbol *decl = nullptr;
  const SemanticExprInfo *expr = nullptr;
};

bool extractDocUri(const JsonValue &params, std::string &uriOut,
                   std::string &filePathOut) {
  const JsonValue *td = params.find("textDocument");
  const JsonValue *uriVal = td ? td->find("uri") : nullptr;
  if (!uriVal || !uriVal->isString())
    return false;
  uriOut = uriVal->strVal();
  filePathOut = uriToFilePath(uriOut);
  return !filePathOut.empty();
}

bool resolveCursorContext(LspWorkspace &ws, const JsonValue &params,
                          CursorContext &ctxOut) {
  if (!extractDocUri(params, ctxOut.uri, ctxOut.filePath))
    return false;
  const JsonValue *posVal = params.find("position");
  if (!posVal || !parseLspPosition(*posVal, ctxOut.lspPos))
    return false;
  ws.getDocumentText(ctxOut.filePath, ctxOut.docText);
  lspToNsxPosition(ctxOut.docText, ctxOut.lspPos, ctxOut.nsxLine1,
                   ctxOut.nsxCol1);
  ctxOut.unit = ws.ensureAnalyzed(ctxOut.filePath);
  return ctxOut.unit != nullptr;
}

CursorLookupHit queryIndexAtCursor(const CursorContext &ctx) {
  CursorLookupHit hit;
  if (!ctx.unit)
    return hit;
  const SemanticIndex &index = ctx.unit->result.index;
  for (const auto &fKey :
       LspWorkspace::lookupIndexFileKeys(*ctx.unit, ctx.filePath)) {
    if (!hit.ref)
      hit.ref = index.findReferenceAt(fKey, ctx.nsxLine1, ctx.nsxCol1);
    if (!hit.decl)
      hit.decl = index.findDeclarationAt(fKey, ctx.nsxLine1, ctx.nsxCol1);
    if (!hit.sym)
      hit.sym = index.findSymbolAt(fKey, ctx.nsxLine1, ctx.nsxCol1);
    if (!hit.expr)
      hit.expr = index.findExprAt(fKey, ctx.nsxLine1, ctx.nsxCol1);
  }
  return hit;
}

JsonValue spanToLocationJson(const LspWorkspace &ws, const SymbolSpan &span) {
  std::string normPath = normalizeFilePath(span.file);
  std::string uri = ws.resolveUriForPath(normPath);
  std::string text;
  ws.getDocumentText(normPath, text);
  LspRange range = nsxSpanToLspRange(text, span.line, span.column, span.endLine,
                                     span.endColumn);
  return lspLocationToJson(uri, range);
}

LspRange spanToRangeInFile(const LspWorkspace &ws, const SymbolSpan &span) {
  std::string normPath = normalizeFilePath(span.file);
  std::string text;
  ws.getDocumentText(normPath, text);
  return nsxSpanToLspRange(text, span.line, span.column, span.endLine,
                           span.endColumn);
}

const char *specIdForSymbolKind(SemanticSymbolKind kind) {
  switch (kind) {
  case SemanticSymbolKind::Module:
  case SemanticSymbolKind::Declare:
    return "NSX-1.2-001";
  case SemanticSymbolKind::Input:
  case SemanticSymbolKind::Output:
  case SemanticSymbolKind::Inout:
    return "NSX-1.3-001";
  case SemanticSymbolKind::Wire:
  case SemanticSymbolKind::Reg:
  case SemanticSymbolKind::Mem:
  case SemanticSymbolKind::Variable:
  case SemanticSymbolKind::Integer:
    return "NSX-1.4-001";
  case SemanticSymbolKind::Struct:
  case SemanticSymbolKind::StructMember:
  case SemanticSymbolKind::StructVar:
  case SemanticSymbolKind::Submodule:
  case SemanticSymbolKind::ParamInt:
  case SemanticSymbolKind::ParamStr:
    return "NSX-1.5-001";
  case SemanticSymbolKind::FuncIn:
  case SemanticSymbolKind::FuncOut:
    return "NSX-4.1-001";
  case SemanticSymbolKind::FuncSelf:
  case SemanticSymbolKind::ProcName:
    return "NSX-4.2-001";
  case SemanticSymbolKind::StateName:
  case SemanticSymbolKind::LabelName:
    return "NSX-4.3-001";
  }
  return "NSX-1.2-001";
}

const ControlPortDeclAST *
findControlPortInVec(const std::vector<ControlPortDeclAST> &ports,
                     const std::string &portName) {
  for (const auto &cp : ports) {
    if (cp.name == portName)
      return &cp;
  }
  return nullptr;
}

const ControlPortDeclAST *
findModuleInternalControlPort(const nsx::fe::ModuleAST &mod,
                              const std::string &portName) {
  for (const auto &di : mod.decls) {
    if (di.kind == DeclItemAST::Kind::FuncSelf) {
      if (const auto *fs = findControlPortInVec(di.funcSelfs, portName))
        return fs;
    } else if (di.kind == DeclItemAST::Kind::ProcName) {
      if (const auto *pr = findControlPortInVec(di.procDecls, portName))
        return pr;
    }
  }
  return nullptr;
}

const ControlPortDeclAST *findControlPortDecl(const SourceUnitAST &ast,
                                              const std::string &moduleName,
                                              const std::string &portName) {
  for (const auto &d : ast.declares) {
    if (d.name == moduleName) {
      if (const auto *cp = findControlPortInVec(d.controlPorts, portName))
        return cp;
    }
  }
  for (const auto &m : ast.modules) {
    if (m.name == moduleName) {
      if (const auto *cp = findModuleInternalControlPort(m, portName))
        return cp;
    }
  }
  return nullptr;
}

std::string formatControlPortSignature(const SourceUnitAST &ast,
                                       const SemanticIndex &index,
                                       const SemanticSymbol &sym) {
  std::ostringstream os;
  os << nsx::fe::semanticSymbolKindName(sym.kind) << ' ';
  if (!sym.moduleName.empty())
    os << sym.moduleName << '.';
  os << sym.name << '(';
  const ControlPortDeclAST *cp =
      findControlPortDecl(ast, sym.moduleName, sym.name);
  if (cp) {
    for (size_t i = 0; i < cp->paramNames.size(); ++i) {
      if (i > 0)
        os << ", ";
      const std::string &pName = cp->paramNames[i];
      os << pName;
      const SemanticSymbol *pSym =
          index.findSymbolInModule(sym.moduleName, pName);
      if (pSym && pSym->widthResolved && pSym->width.t > 0)
        os << '[' << pSym->width.t << ']';
    }
  }
  os << ')';
  if (cp && !cp->returnName.empty() && cp->returnName != "<invalid>") {
    os << " : " << cp->returnName;
    const SemanticSymbol *rSym =
        index.findSymbolInModule(sym.moduleName, cp->returnName);
    if (rSym && rSym->widthResolved && rSym->width.t > 0)
      os << '[' << rSym->width.t << ']';
  }
  return os.str();
}

std::string formatSymbolHeaderLine(const SourceUnitAST &ast,
                                   const SemanticIndex &index,
                                   const SemanticSymbol &sym) {
  switch (sym.kind) {
  case SemanticSymbolKind::FuncIn:
  case SemanticSymbolKind::FuncOut:
  case SemanticSymbolKind::FuncSelf:
  case SemanticSymbolKind::ProcName:
    return formatControlPortSignature(ast, index, sym);
  case SemanticSymbolKind::Declare:
    return "declare " + sym.name;
  case SemanticSymbolKind::Module:
    return "module " + sym.name;
  case SemanticSymbolKind::Struct:
    return "struct " + sym.name + " [" + std::to_string(sym.width.t) + "]";
  case SemanticSymbolKind::StructMember:
    return "struct_member " + sym.scopeName + "." + sym.name + "[" +
           std::to_string(sym.width.t) + "]";
  case SemanticSymbolKind::StructVar:
    return "struct " + sym.typeName + " " + sym.name;
  case SemanticSymbolKind::Submodule:
    return sym.typeName + " " + sym.name;
  case SemanticSymbolKind::Mem:
    return "mem " + sym.name + "[" + std::to_string(sym.memDepth) + "][" +
           std::to_string(sym.width.t) + "]";
  default: {
    std::string line =
        std::string(nsx::fe::semanticSymbolKindName(sym.kind)) + " " + sym.name;
    if (sym.widthResolved && sym.width.t > 0 &&
        sym.kind != SemanticSymbolKind::StateName &&
        sym.kind != SemanticSymbolKind::LabelName) {
      line += "[" + std::to_string(sym.width.t) + "]";
    }
    return line;
  }
  }
}

void appendWidthMarkdownLine(std::ostringstream &os, std::string_view label,
                             const SemanticWidth &w, bool isSigned) {
  os << "- " << label << ": `" << w.t << "`-bit `"
     << (isSigned ? "signed" : "unsigned") << "` (`T=" << w.t << ", V=" << w.v
     << ", S=" << w.s << "`)\n";
}

void appendControlReturnHover(std::ostringstream &os, const SourceUnitAST &ast,
                              const SemanticIndex &index,
                              const SemanticSymbol &sym) {
  if (sym.kind != SemanticSymbolKind::FuncIn &&
      sym.kind != SemanticSymbolKind::FuncOut &&
      sym.kind != SemanticSymbolKind::FuncSelf) {
    return;
  }
  const ControlPortDeclAST *cp =
      findControlPortDecl(ast, sym.moduleName, sym.name);
  if (!cp || cp->returnName.empty() || cp->returnName == "<invalid>")
    return;
  const SemanticSymbol *rSym =
      index.findSymbolInModule(sym.moduleName, cp->returnName);
  if (rSym && rSym->widthResolved && rSym->width.t > 0)
    appendWidthMarkdownLine(os, "Return bit-width", rSym->width, rSym->isSigned);
}

std::string buildSymbolHoverMarkdown(const SourceUnitAST &ast,
                                     const SemanticIndex &index,
                                     const SemanticSymbol &sym,
                                     const SemanticReference *ref,
                                     const SemanticExprInfo *expr) {
  std::ostringstream os;
  os << "```nsx\n" << formatSymbolHeaderLine(ast, index, sym) << "\n```\n";
  if (!sym.moduleName.empty())
    os << "- Scope: module `" << sym.moduleName << "`\n";
  else if (!sym.scopeName.empty())
    os << "- Scope: `" << sym.scopeName << "`\n";

  if (sym.widthResolved && sym.width.t > 0)
    appendWidthMarkdownLine(os, "Bit-width", sym.width, sym.isSigned);
  appendControlReturnHover(os, ast, index, sym);

  if (expr && expr->widthResolved &&
      (expr->width != sym.width || expr->isSigned != sym.isSigned)) {
    appendWidthMarkdownLine(os, "Expression width", expr->width,
                            expr->isSigned);
  } else if (ref && ref->widthResolved &&
             (ref->resolvedWidth != sym.width ||
              ref->isSigned != sym.isSigned)) {
    appendWidthMarkdownLine(os, "Reference width", ref->resolvedWidth,
                            ref->isSigned);
  }
  os << "- Spec: `" << specIdForSymbolKind(sym.kind) << "`";
  return os.str();
}

bool isCursorOnCodeTokenForExpr(const CursorContext &ctx) {
  size_t off = lspPositionToByteOffset(ctx.docText, ctx.lspPos);
  if (off >= ctx.docText.size())
    return false;
  char ch = ctx.docText[off];
  if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ';')
    return false;
  std::string prefix = extractLinePrefixToLspChar(ctx.docText, ctx.lspPos);
  if (prefix.find("//") != std::string::npos)
    return false;
  if (size_t semi = prefix.find(';'); semi != std::string::npos)
    return false;
  return true;
}

std::vector<SymbolId> collectLinkedSymbolIds(const SemanticIndex &index,
                                             const SemanticSymbol &sym) {
  std::vector<SymbolId> ids;
  auto addUnique = [&](SymbolId id) {
    if (id != kInvalidSymbolId &&
        std::find(ids.begin(), ids.end(), id) == ids.end()) {
      ids.push_back(id);
    }
  };
  addUnique(sym.id);
  SymbolId declAnchor = kInvalidSymbolId;
  if (sym.kind == SemanticSymbolKind::Declare)
    declAnchor = sym.id;
  else if (sym.declareId != kInvalidSymbolId)
    declAnchor = sym.declareId;

  if (declAnchor != kInvalidSymbolId) {
    addUnique(declAnchor);
    for (const auto &other : index.symbols()) {
      if (other.declareId == declAnchor)
        addUnique(other.id);
    }
  }
  return ids;
}

std::vector<SymbolSpan> collectUniqueSortedSpans(const SemanticIndex &index,
                                                 const SemanticSymbol &sym,
                                                 bool includeDeclarations) {
  std::vector<SymbolId> linked = collectLinkedSymbolIds(index, sym);
  std::vector<SymbolSpan> rawSpans;
  for (SymbolId id : linked) {
    if (includeDeclarations) {
      const SemanticSymbol *s = index.getSymbol(id);
      if (s && !s->isImplicit && !s->declSpan.file.empty())
        rawSpans.push_back(s->declSpan);
    }
    for (const SemanticReference *ref : index.findReferences(id)) {
      if (!ref->refSpan.file.empty())
        rawSpans.push_back(ref->refSpan);
    }
  }

  for (auto &sp : rawSpans)
    sp.file = normalizeFilePath(sp.file);

  auto spanLess = [](const SymbolSpan &a, const SymbolSpan &b) {
    return std::tie(a.file, a.line, a.column, a.endLine, a.endColumn) <
           std::tie(b.file, b.line, b.column, b.endLine, b.endColumn);
  };
  auto spanEq = [](const SymbolSpan &a, const SymbolSpan &b) {
    return std::tie(a.file, a.line, a.column, a.endLine, a.endColumn) ==
           std::tie(b.file, b.line, b.column, b.endLine, b.endColumn);
  };
  std::sort(rawSpans.begin(), rawSpans.end(), spanLess);
  rawSpans.erase(std::unique(rawSpans.begin(), rawSpans.end(), spanEq),
                 rawSpans.end());
  return rawSpans;
}

int lspSymbolKindForSemantic(SemanticSymbolKind kind) {
  switch (kind) {
  case SemanticSymbolKind::Module:
    return 2; // Module
  case SemanticSymbolKind::Declare:
    return 11; // Interface
  case SemanticSymbolKind::Struct:
    return 23; // Struct
  case SemanticSymbolKind::FuncIn:
  case SemanticSymbolKind::FuncOut:
  case SemanticSymbolKind::FuncSelf:
    return 6; // Method
  case SemanticSymbolKind::ProcName:
    return 12; // Function
  case SemanticSymbolKind::Input:
  case SemanticSymbolKind::Output:
  case SemanticSymbolKind::Inout:
    return 7; // Property
  case SemanticSymbolKind::StructMember:
  case SemanticSymbolKind::Submodule:
    return 8; // Field
  case SemanticSymbolKind::ParamInt:
  case SemanticSymbolKind::ParamStr:
    return 14; // Constant
  case SemanticSymbolKind::StateName:
    return 22; // EnumMember
  case SemanticSymbolKind::LabelName:
    return 20; // Key
  case SemanticSymbolKind::Wire:
  case SemanticSymbolKind::Reg:
  case SemanticSymbolKind::Mem:
  case SemanticSymbolKind::StructVar:
  case SemanticSymbolKind::Integer:
  case SemanticSymbolKind::Variable:
    return 13; // Variable
  }
  return 13;
}

bool isDeclareOwnedChildKind(SemanticSymbolKind kind) {
  return kind == SemanticSymbolKind::Input ||
         kind == SemanticSymbolKind::Output ||
         kind == SemanticSymbolKind::Inout ||
         kind == SemanticSymbolKind::FuncIn ||
         kind == SemanticSymbolKind::FuncOut ||
         kind == SemanticSymbolKind::ParamInt ||
         kind == SemanticSymbolKind::ParamStr;
}

std::string symbolDetailText(const SemanticSymbol &sym) {
  if (sym.kind == SemanticSymbolKind::Submodule ||
      sym.kind == SemanticSymbolKind::StructVar) {
    return sym.typeName;
  }
  if (sym.kind == SemanticSymbolKind::Mem) {
    return "[" + std::to_string(sym.memDepth) + "][" +
           std::to_string(sym.width.t) + "]";
  }
  if (sym.widthResolved && sym.width.t > 0 &&
      sym.kind != SemanticSymbolKind::Declare &&
      sym.kind != SemanticSymbolKind::Module &&
      sym.kind != SemanticSymbolKind::StateName &&
      sym.kind != SemanticSymbolKind::LabelName) {
    return "[" + std::to_string(sym.width.t) + "]";
  }
  return nsx::fe::semanticSymbolKindName(sym.kind);
}

struct DocSymbolNode {
  std::string name;
  std::string detail;
  int kind = 13;
  LspRange range;
  LspRange selectionRange;
  std::vector<DocSymbolNode> children;

  JsonValue toJson() const {
    JsonValue obj = JsonValue::object({
        {"name", name},
        {"detail", detail},
        {"kind", kind},
        {"range", lspRangeToJson(range)},
        {"selectionRange", lspRangeToJson(selectionRange)},
    });
    if (!children.empty()) {
      JsonValue chArr = JsonValue::array();
      for (const auto &ch : children)
        chArr.push(ch.toJson());
      obj.set("children", std::move(chArr));
    }
    return obj;
  }
};

DocSymbolNode makeLeafDocSymbol(std::string_view docText,
                                const SemanticSymbol &sym) {
  LspRange sel =
      nsxSpanToLspRange(docText, sym.declSpan.line, sym.declSpan.column,
                        sym.declSpan.endLine, sym.declSpan.endColumn);
  DocSymbolNode node;
  node.name = sym.name;
  node.detail = symbolDetailText(sym);
  node.kind = lspSymbolKindForSemantic(sym.kind);
  node.range = sel;
  node.selectionRange = sel;
  return node;
}

bool isIdentChar(char c) {
  auto uc = static_cast<unsigned char>(c);
  return std::isalnum(uc) != 0 || uc == '_';
}

struct CompletionPrefixInfo {
  std::string baseIdent;
  std::string partial;
  bool isDotAccess = false;
  bool isAfterGoto = false;
};

size_t skipBracketSuffixBackward(std::string_view text, size_t pos) {
  if (pos == 0 || text[pos - 1] != ']')
    return pos;
  int depth = 1;
  --pos;
  while (pos > 0 && depth > 0) {
    --pos;
    if (text[pos] == ']')
      ++depth;
    else if (text[pos] == '[')
      --depth;
  }
  return pos;
}

CompletionPrefixInfo analyzeCompletionPrefix(std::string_view linePrefix) {
  CompletionPrefixInfo info;
  size_t end = linePrefix.size();
  size_t partStart = end;
  while (partStart > 0 && isIdentChar(linePrefix[partStart - 1]))
    --partStart;
  info.partial = std::string(linePrefix.substr(partStart, end - partStart));

  if (partStart > 0 && linePrefix[partStart - 1] == '.') {
    size_t p = partStart - 1;
    while (p > 0 && (linePrefix[p - 1] == ' ' || linePrefix[p - 1] == '\t'))
      --p;
    p = skipBracketSuffixBackward(linePrefix, p);
    size_t baseEnd = p;
    while (p > 0 && isIdentChar(linePrefix[p - 1]))
      --p;
    if (baseEnd > p) {
      info.isDotAccess = true;
      info.baseIdent = std::string(linePrefix.substr(p, baseEnd - p));
      return info;
    }
  }

  size_t kwEnd = partStart;
  while (kwEnd > 0 &&
         (linePrefix[kwEnd - 1] == ' ' || linePrefix[kwEnd - 1] == '\t'))
    --kwEnd;
  size_t kwStart = kwEnd;
  while (kwStart > 0 && isIdentChar(linePrefix[kwStart - 1]))
    --kwStart;
  if (kwEnd < partStart &&
      linePrefix.substr(kwStart, kwEnd - kwStart) == "goto") {
    info.isAfterGoto = true;
  }
  return info;
}

struct BlockBoundsSpec {
  nsx::fe::SourceLoc start;
  nsx::fe::SourceLoc end;
  bool hasCloseBrace = false;
  int nextTopLine = 0;
};

int findNextTopItemLineInFile(const SourceUnitAST &ast,
                              const std::string &targetFileKey,
                              int afterLine) {
  int best = 0;
  auto consider = [&](const nsx::fe::SourceLoc &loc) {
    if (loc.line > afterLine && canonicalPathKey(loc.file) == targetFileKey &&
        (best == 0 || loc.line < best)) {
      best = loc.line;
    }
  };
  for (const auto &s : ast.structs)
    consider(s.loc);
  for (const auto &p : ast.topParams)
    consider(p.loc);
  for (const auto &d : ast.declares)
    consider(d.loc);
  for (const auto &m : ast.modules)
    consider(m.loc);
  return best;
}

bool isCursorWithinBlockBounds(const BlockBoundsSpec &spec,
                               const std::string &targetFileKey, int nsxLine1,
                               int nsxCol1) {
  if (nsxLine1 < spec.start.line)
    return false;
  if (nsxLine1 == spec.start.line && nsxCol1 < spec.start.column)
    return false;
  const bool sameEndFile =
      !spec.end.file.empty() && canonicalPathKey(spec.end.file) == targetFileKey;
  if (spec.hasCloseBrace && sameEndFile && spec.end.line > 0) {
    if (nsxLine1 > spec.end.line)
      return false;
    if (nsxLine1 == spec.end.line && nsxCol1 > spec.end.column)
      return false;
    return true;
  }
  if (!spec.hasCloseBrace && sameEndFile && spec.end.line > 0) {
    if (nsxLine1 > spec.end.line)
      return false;
    if (nsxLine1 == spec.end.line && nsxCol1 >= spec.end.column)
      return false;
    return true;
  }
  if (spec.nextTopLine > 0 && nsxLine1 >= spec.nextTopLine)
    return false;
  return true;
}

std::string findEnclosingModuleName(const SourceUnitAST &ast,
                                    const std::string &targetFileKey,
                                    int nsxLine1, int nsxCol1) {
  std::string bestName;
  int bestLine = -1;
  for (const auto &mod : ast.modules) {
    if (canonicalPathKey(mod.loc.file) != targetFileKey)
      continue;
    BlockBoundsSpec spec{mod.loc, mod.endLoc, mod.hasCloseBrace,
                         findNextTopItemLineInFile(ast, targetFileKey, mod.loc.line)};
    if (isCursorWithinBlockBounds(spec, targetFileKey, nsxLine1, nsxCol1) &&
        mod.loc.line >= bestLine) {
      bestLine = mod.loc.line;
      bestName = mod.name;
    }
  }
  for (const auto &decl : ast.declares) {
    if (canonicalPathKey(decl.loc.file) != targetFileKey)
      continue;
    BlockBoundsSpec spec{decl.loc, decl.endLoc, decl.hasCloseBrace,
                         findNextTopItemLineInFile(ast, targetFileKey, decl.loc.line)};
    if (isCursorWithinBlockBounds(spec, targetFileKey, nsxLine1, nsxCol1) &&
        decl.loc.line > bestLine) {
      bestLine = decl.loc.line;
      bestName = decl.name;
    }
  }
  return bestName;
}

bool startsWithPrefix(std::string_view word, std::string_view prefix) {
  return prefix.empty() ||
         (word.size() >= prefix.size() &&
          word.substr(0, prefix.size()) == prefix);
}

int completionItemKindForSymbol(SemanticSymbolKind kind) {
  switch (kind) {
  case SemanticSymbolKind::FuncIn:
  case SemanticSymbolKind::FuncOut:
  case SemanticSymbolKind::FuncSelf:
    return 2; // Method
  case SemanticSymbolKind::ProcName:
    return 3; // Function
  case SemanticSymbolKind::StructMember:
  case SemanticSymbolKind::Submodule:
    return 5; // Field
  case SemanticSymbolKind::Input:
  case SemanticSymbolKind::Output:
  case SemanticSymbolKind::Inout:
    return 10; // Property
  case SemanticSymbolKind::Declare:
    return 8; // Interface
  case SemanticSymbolKind::Module:
    return 9; // Module
  case SemanticSymbolKind::StateName:
  case SemanticSymbolKind::LabelName:
    return 20; // EnumMember
  case SemanticSymbolKind::ParamInt:
  case SemanticSymbolKind::ParamStr:
    return 21; // Constant
  case SemanticSymbolKind::Struct:
    return 22; // Struct
  default:
    return 6; // Variable
  }
}

struct CompletionCollector {
  JsonValue items = JsonValue::array();
  std::unordered_set<std::string> seenLabels;
  std::string partial;

  void add(const std::string &label, int kind, std::string detail,
           std::string_view sortPrefix = "1_") {
    if (label.empty() || label == "<invalid>" ||
        !startsWithPrefix(label, partial)) {
      return;
    }
    if (!seenLabels.insert(label).second)
      return;
    std::string sortText(sortPrefix);
    sortText += label;
    items.push(JsonValue::object({
        {"label", label},
        {"kind", kind},
        {"detail", std::move(detail)},
        {"sortText", std::move(sortText)},
    }));
  }
};

JsonValue buildDotCompletions(const SourceUnitAST &ast,
                              const SemanticIndex &index,
                              const std::string &enclosingModule,
                              const CompletionPrefixInfo &prefixInfo) {
  CompletionCollector col;
  col.partial = prefixInfo.partial;
  if (enclosingModule.empty())
    return std::move(col.items);
  const SemanticSymbol *baseSym =
      index.findSymbolInModule(enclosingModule, prefixInfo.baseIdent);
  if (!baseSym)
    return std::move(col.items);

  if (baseSym->kind == SemanticSymbolKind::Submodule &&
      !baseSym->typeName.empty()) {
    for (const SemanticSymbol *childSym :
         index.symbolsInModule(baseSym->typeName)) {
      if (childSym->isImplicit)
        continue;
      if (childSym->kind == SemanticSymbolKind::Input ||
          childSym->kind == SemanticSymbolKind::Output ||
          childSym->kind == SemanticSymbolKind::Inout ||
          childSym->kind == SemanticSymbolKind::FuncIn ||
          childSym->kind == SemanticSymbolKind::FuncOut) {
        col.add(childSym->name, completionItemKindForSymbol(childSym->kind),
                formatSymbolHeaderLine(ast, index, *childSym), "0_");
      }
    }
    return std::move(col.items);
  }

  if (baseSym->kind == SemanticSymbolKind::StructVar &&
      !baseSym->typeName.empty()) {
    for (const auto &sym : index.symbols()) {
      if (sym.kind == SemanticSymbolKind::StructMember &&
          sym.scopeName == baseSym->typeName) {
        col.add(sym.name, completionItemKindForSymbol(sym.kind),
                symbolDetailText(sym), "0_");
      }
    }
  }
  return std::move(col.items);
}

constexpr std::array<std::string_view, 37> kNsxCompletionKeywords = {
    "declare",    "module",     "interface",  "simulation", "input",
    "output",     "inout",      "wire",       "reg",        "mem",
    "variable",   "integer",    "param_int",  "param_str",  "func_in",
    "func_out",   "func_self",  "func",       "return",     "proc_name",
    "proc",       "finish",     "invoke",     "state_name", "first_state",
    "state",      "goto",       "label_name", "struct",     "if",
    "else",       "alt",        "any",        "seq",        "for",
    "while",      "generate",
};

void appendChangeEdit(JsonValue &changes, const std::string &uri,
                      JsonValue edit) {
  if (const JsonValue *cur = changes.find(uri); cur && cur->isArray()) {
    JsonValue updated = *cur;
    updated.push(std::move(edit));
    changes.set(uri, std::move(updated));
  } else {
    changes.set(uri, JsonValue::array({std::move(edit)}));
  }
}

void attachDocSymbolToParent(DocSymbolNode &parent, DocSymbolNode &&child) {
  parent.range = mergeLspRanges(parent.range, child.range);
  parent.children.push_back(std::move(child));
}

bool tryAttachChildDocSymbol(
    const SemanticSymbol &sym, DocSymbolNode &child,
    std::vector<DocSymbolNode> &roots,
    const std::unordered_map<std::string, size_t> &declareIdxByName,
    const std::unordered_map<std::string, size_t> &moduleIdxByName,
    const std::unordered_map<std::string, size_t> &structIdxByName) {
  if (sym.kind == SemanticSymbolKind::StructMember) {
    auto sIt = structIdxByName.find(sym.scopeName);
    if (sIt != structIdxByName.end()) {
      attachDocSymbolToParent(roots[sIt->second], std::move(child));
      return true;
    }
  }
  if (sym.moduleName.empty())
    return false;

  auto dIt = declareIdxByName.find(sym.moduleName);
  auto mIt = moduleIdxByName.find(sym.moduleName);
  if (isDeclareOwnedChildKind(sym.kind) && dIt != declareIdxByName.end()) {
    attachDocSymbolToParent(roots[dIt->second], std::move(child));
    return true;
  }
  if (mIt != moduleIdxByName.end()) {
    attachDocSymbolToParent(roots[mIt->second], std::move(child));
    return true;
  }
  if (dIt != declareIdxByName.end()) {
    attachDocSymbolToParent(roots[dIt->second], std::move(child));
    return true;
  }
  return false;
}

JsonValue buildFixItChanges(const LspWorkspace &ws,
                            const std::string &defaultFilePath,
                            const std::vector<FixItEdit> &fixits) {
  JsonValue changes = JsonValue::object();
  for (const FixItEdit &fx : fixits) {
    std::string fxPath =
        normalizeFilePath(fx.file.empty() ? defaultFilePath : fx.file);
    std::string fxUri = ws.resolveUriForPath(fxPath);
    std::string fxText;
    ws.getDocumentText(fxPath, fxText);
    LspRange fxRange =
        nsxSpanToLspRange(fxText, fx.line, fx.column, fx.resolvedEndLine(),
                          fx.resolvedEndColumn());
    appendChangeEdit(changes, fxUri, lspTextEditToJson(fxRange, fx.replacement));
  }
  return changes;
}

bool codeActionFilterAllowsQuickFix(const JsonValue &params) {
  const JsonValue *ctx = params.find("context");
  const JsonValue *only = ctx ? ctx->find("only") : nullptr;
  if (!only || !only->isArray() || only->asArray().empty())
    return true;
  const auto &arr = only->asArray();
  return std::any_of(arr.begin(), arr.end(), [](const JsonValue &item) {
    std::string_view kind = item.asString();
    return kind == "quickfix" || startsWithPrefix("quickfix", kind);
  });
}

} // namespace

JsonValue handleHover(LspWorkspace &ws, const JsonValue &params) {
  CursorContext ctx;
  if (!resolveCursorContext(ws, params, ctx))
    return nullptr;

  CursorLookupHit hit = queryIndexAtCursor(ctx);
  if (hit.sym) {
    std::string md = buildSymbolHoverMarkdown(
        ctx.unit->result.ast, ctx.unit->result.index, *hit.sym, hit.ref,
        hit.expr);
    JsonValue result = JsonValue::object({
        {"contents",
         JsonValue::object({
             {"kind", "markdown"},
             {"value", std::move(md)},
         })},
    });
    if (hit.ref) {
      result.set("range", lspRangeToJson(spanToRangeInFile(ws, hit.ref->refSpan)));
    } else if (hit.decl) {
      result.set("range",
                 lspRangeToJson(spanToRangeInFile(ws, hit.decl->declSpan)));
    }
    return result;
  }

  if (hit.expr && hit.expr->widthResolved && isCursorOnCodeTokenForExpr(ctx)) {
    std::ostringstream os;
    os << "```nsx\nexpression";
    if (hit.expr->isUnsized)
      os << " (unsized)";
    os << "\n```\n";
    if (!hit.expr->moduleName.empty())
      os << "- Scope: module `" << hit.expr->moduleName << "`\n";
    appendWidthMarkdownLine(os, "Bit-width", hit.expr->width,
                            hit.expr->isSigned);
    os << "- Spec: `NSX-2.2-001`";
    return JsonValue::object({
        {"contents",
         JsonValue::object({
             {"kind", "markdown"},
             {"value", os.str()},
         })},
    });
  }
  return nullptr;
}

JsonValue handleDefinition(LspWorkspace &ws, const JsonValue &params) {
  CursorContext ctx;
  if (!resolveCursorContext(ws, params, ctx))
    return nullptr;

  CursorLookupHit hit = queryIndexAtCursor(ctx);
  if (!hit.sym)
    return nullptr;

  const SemanticIndex &index = ctx.unit->result.index;
  const SemanticSymbol *target = hit.sym;

  // When already standing on `module Foo`, jump to `declare Foo`, and vice versa.
  if (!hit.ref) {
    if (target->kind == SemanticSymbolKind::Module &&
        target->declareId != kInvalidSymbolId) {
      if (const SemanticSymbol *declSym = index.getSymbol(target->declareId))
        target = declSym;
    } else if (target->kind == SemanticSymbolKind::Declare) {
      for (const auto &other : index.symbols()) {
        if (other.kind == SemanticSymbolKind::Module &&
            other.declareId == target->id) {
          target = &other;
          break;
        }
      }
    }
  }

  if (target->declSpan.file.empty())
    return nullptr;
  return spanToLocationJson(ws, target->declSpan);
}

JsonValue handleReferences(LspWorkspace &ws, const JsonValue &params) {
  CursorContext ctx;
  if (!resolveCursorContext(ws, params, ctx))
    return JsonValue::array();

  CursorLookupHit hit = queryIndexAtCursor(ctx);
  if (!hit.sym)
    return JsonValue::array();

  bool includeDecl = false;
  if (const JsonValue *refCtx = params.find("context")) {
    if (const JsonValue *inc = refCtx->find("includeDeclaration"))
      includeDecl = inc->asBool(false);
  }

  std::vector<SymbolSpan> spans =
      collectUniqueSortedSpans(ctx.unit->result.index, *hit.sym, includeDecl);
  JsonValue locations = JsonValue::array();
  for (const auto &sp : spans)
    locations.push(spanToLocationJson(ws, sp));
  return locations;
}

JsonValue handlePrepareRename(LspWorkspace &ws, const JsonValue &params) {
  CursorContext ctx;
  if (!resolveCursorContext(ws, params, ctx))
    return nullptr;

  CursorLookupHit hit = queryIndexAtCursor(ctx);
  if (!hit.sym || hit.sym->isImplicit)
    return nullptr;

  const SymbolSpan *activeSpan = nullptr;
  if (hit.ref)
    activeSpan = &hit.ref->refSpan;
  else if (hit.decl)
    activeSpan = &hit.decl->declSpan;
  if (!activeSpan || activeSpan->file.empty())
    return nullptr;

  LspRange range = nsxSpanToLspRange(ctx.docText, activeSpan->line,
                                     activeSpan->column, activeSpan->endLine,
                                     activeSpan->endColumn);
  return JsonValue::object({
      {"range", lspRangeToJson(range)},
      {"placeholder", hit.sym->name},
  });
}

static bool isSameRenamedEntity(const SemanticSymbol &a,
                                const SemanticSymbol &b) {
  if (a.id == b.id)
    return true;
  if (a.kind == SemanticSymbolKind::Module && a.declareId == b.id)
    return true;
  if (b.kind == SemanticSymbolKind::Module && b.declareId == a.id)
    return true;
  return false;
}

static bool hasRenameSymbolConflict(const SemanticIndex &index,
                                    const SemanticSymbol &target,
                                    const std::string &newName) {
  if (newName == target.name)
    return false;
  const auto &allSyms = index.symbols();
  if (target.kind == SemanticSymbolKind::StructMember) {
    return std::any_of(allSyms.begin(), allSyms.end(),
                       [&](const SemanticSymbol &sym) {
                         return sym.kind == SemanticSymbolKind::StructMember &&
                                sym.scopeName == target.scopeName &&
                                sym.name == newName;
                       });
  }
  if (target.moduleName.empty()) {
    return std::any_of(
        allSyms.begin(), allSyms.end(), [&](const SemanticSymbol &sym) {
          return !isSameRenamedEntity(target, sym) && sym.name == newName &&
                 ((sym.moduleName.empty() && sym.scopeName.empty()) ||
                  sym.kind == SemanticSymbolKind::Declare ||
                  sym.kind == SemanticSymbolKind::Module ||
                  sym.kind == SemanticSymbolKind::Struct);
        });
  }
  const auto modSyms = index.symbolsInModule(target.moduleName);
  if (std::any_of(modSyms.begin(), modSyms.end(),
                  [&](const SemanticSymbol *modSym) {
                    return !isSameRenamedEntity(target, *modSym) &&
                           modSym->name == newName;
                  })) {
    return true;
  }
  return std::any_of(allSyms.begin(), allSyms.end(),
                     [&](const SemanticSymbol &sym) {
                       return sym.moduleName.empty() && sym.scopeName.empty() &&
                              sym.name == newName;
                     });
}

static bool validateAndResolveRenameSpan(const LspWorkspace &ws,
                                         const SymbolSpan &sp,
                                         std::string_view expectedIdent,
                                         std::string &uriOut,
                                         LspRange &rangeOut) {
  std::string normPath = normalizeFilePath(sp.file);
  std::string fileText;
  if (normPath.empty() || !ws.getDocumentText(normPath, fileText))
    return false;
  uriOut = ws.resolveUriForPath(normPath);
  rangeOut = nsxSpanToLspRange(fileText, sp.line, sp.column, sp.endLine,
                               sp.endColumn);
  size_t sOff = lspPositionToByteOffset(fileText, rangeOut.start);
  size_t eOff = lspPositionToByteOffset(fileText, rangeOut.end);
  return eOff >= sOff && eOff <= fileText.size() &&
         std::string_view(fileText).substr(sOff, eOff - sOff) == expectedIdent;
}

JsonValue handleRename(LspWorkspace &ws, const JsonValue &params,
                       int &errCodeOut, std::string &errMsgOut) {
  errCodeOut = 0;
  errMsgOut.clear();

  const JsonValue *newNameVal = params.find("newName");
  if (!newNameVal || !newNameVal->isString()) {
    errCodeOut = rpc_err::kInvalidParams;
    errMsgOut = "missing 'newName' parameter for textDocument/rename";
    return nullptr;
  }
  const std::string &newName = newNameVal->strVal();
  if (!nsx::driver::isValidNsxIdentifier(newName)) {
    errCodeOut = rpc_err::kInvalidParams;
    errMsgOut = "invalid NSX identifier '" + newName + "'";
    return nullptr;
  }

  CursorContext ctx;
  if (!resolveCursorContext(ws, params, ctx))
    return nullptr;

  CursorLookupHit hit = queryIndexAtCursor(ctx);
  if (!hit.sym || hit.sym->isImplicit) {
    errCodeOut = rpc_err::kInvalidParams;
    errMsgOut = "cannot rename symbol at requested position";
    return nullptr;
  }
  if (hasRenameSymbolConflict(ctx.unit->result.index, *hit.sym, newName)) {
    errCodeOut = rpc_err::kInvalidParams;
    errMsgOut = "rename target '" + newName +
                "' conflicts with an existing symbol in scope";
    return nullptr;
  }

  std::vector<SymbolSpan> spans = collectUniqueSortedSpans(
      ctx.unit->result.index, *hit.sym, /*includeDeclarations=*/true);
  if (spans.empty())
    return JsonValue::object({{"changes", JsonValue::object()}});

  JsonValue changes = JsonValue::object();
  std::unordered_map<std::string, std::vector<LspRange>> rangesByUri;
  std::vector<std::pair<std::string, LspRange>> verifiedEdits;
  verifiedEdits.reserve(spans.size());

  for (const auto &sp : spans) {
    std::string uri;
    LspRange r;
    if (!validateAndResolveRenameSpan(ws, sp, hit.sym->name, uri, r)) {
      errCodeOut = rpc_err::kInvalidParams;
      errMsgOut = "cannot safely rename symbol across macro-expanded span";
      return nullptr;
    }
    auto &existingRanges = rangesByUri[uri];
    for (const auto &prev : existingRanges) {
      if (lspRangesOverlap(prev, r) && !(prev.end == r.start || r.end == prev.start)) {
        errCodeOut = rpc_err::kInvalidParams;
        errMsgOut = "conflicting overlapping rename edits";
        return nullptr;
      }
    }
    existingRanges.push_back(r);
    verifiedEdits.emplace_back(std::move(uri), r);
  }

  for (const auto &[uri, r] : verifiedEdits)
    appendChangeEdit(changes, uri, lspTextEditToJson(r, newName));
  return JsonValue::object({{"changes", std::move(changes)}});
}

JsonValue handleDocumentSymbol(LspWorkspace &ws, const JsonValue &params) {
  std::string uri;
  std::string filePath;
  if (!extractDocUri(params, uri, filePath))
    return JsonValue::array();

  const AnalysisUnitCache *unit = ws.ensureAnalyzed(filePath);
  if (!unit)
    return JsonValue::array();

  std::string docText;
  ws.getDocumentText(filePath, docText);
  std::string targetKey = canonicalPathKey(filePath);

  std::vector<DocSymbolNode> roots;
  std::unordered_map<std::string, size_t> declareIdxByName;
  std::unordered_map<std::string, size_t> moduleIdxByName;
  std::unordered_map<std::string, size_t> structIdxByName;

  const auto &symbols = unit->result.index.symbols();
  for (const auto &sym : symbols) {
    if (sym.isImplicit || canonicalPathKey(sym.declSpan.file) != targetKey)
      continue;
    if (sym.kind == SemanticSymbolKind::Declare) {
      declareIdxByName[sym.name] = roots.size();
      roots.push_back(makeLeafDocSymbol(docText, sym));
    } else if (sym.kind == SemanticSymbolKind::Module) {
      moduleIdxByName[sym.name] = roots.size();
      roots.push_back(makeLeafDocSymbol(docText, sym));
    } else if (sym.kind == SemanticSymbolKind::Struct) {
      structIdxByName[sym.name] = roots.size();
      roots.push_back(makeLeafDocSymbol(docText, sym));
    }
  }

  for (const auto &sym : symbols) {
    if (sym.isImplicit || canonicalPathKey(sym.declSpan.file) != targetKey)
      continue;
    if (sym.kind == SemanticSymbolKind::Declare ||
        sym.kind == SemanticSymbolKind::Module ||
        sym.kind == SemanticSymbolKind::Struct) {
      continue;
    }

    DocSymbolNode child = makeLeafDocSymbol(docText, sym);
    if (!tryAttachChildDocSymbol(sym, child, roots, declareIdxByName,
                                 moduleIdxByName, structIdxByName)) {
      roots.push_back(std::move(child));
    }
  }

  JsonValue out = JsonValue::array();
  for (const auto &root : roots)
    out.push(root.toJson());
  return out;
}

JsonValue handleCompletion(LspWorkspace &ws, const JsonValue &params) {
  CursorContext ctx;
  if (!resolveCursorContext(ws, params, ctx))
    return JsonValue::array();

  const SemanticIndex &index = ctx.unit->result.index;
  const SourceUnitAST &ast = ctx.unit->result.ast;
  std::string linePrefix = extractLinePrefixToLspChar(ctx.docText, ctx.lspPos);
  CompletionPrefixInfo prefixInfo = analyzeCompletionPrefix(linePrefix);
  std::string enclosingMod = findEnclosingModuleName(
      ast, canonicalPathKey(ctx.filePath), ctx.nsxLine1, ctx.nsxCol1);

  if (prefixInfo.isDotAccess)
    return buildDotCompletions(ast, index, enclosingMod, prefixInfo);

  CompletionCollector col;
  col.partial = prefixInfo.partial;

  if (!enclosingMod.empty()) {
    for (const SemanticSymbol *sym : index.symbolsInModule(enclosingMod)) {
      if (sym->isImplicit || sym->kind == SemanticSymbolKind::Declare ||
          sym->kind == SemanticSymbolKind::Module) {
        continue;
      }
      std::string_view prio =
          (prefixInfo.isAfterGoto &&
           (sym->kind == SemanticSymbolKind::StateName ||
            sym->kind == SemanticSymbolKind::LabelName))
              ? "0_"
              : "1_";
      col.add(sym->name, completionItemKindForSymbol(sym->kind),
              formatSymbolHeaderLine(ast, index, *sym), prio);
    }
  }

  for (const auto &sym : index.symbols()) {
    if (sym.kind == SemanticSymbolKind::Declare ||
        sym.kind == SemanticSymbolKind::Struct ||
        (sym.moduleName.empty() &&
         (sym.kind == SemanticSymbolKind::ParamInt ||
          sym.kind == SemanticSymbolKind::ParamStr))) {
      col.add(sym.name, completionItemKindForSymbol(sym.kind),
              formatSymbolHeaderLine(ast, index, sym), "2_");
    }
  }

  for (std::string_view kw : kNsxCompletionKeywords)
    col.add(std::string(kw), /*kind=*/14, "keyword", "3_");
  return std::move(col.items);
}

JsonValue handleCodeAction(LspWorkspace &ws, const JsonValue &params) {
  std::string uri;
  std::string filePath;
  if (!extractDocUri(params, uri, filePath) ||
      !codeActionFilterAllowsQuickFix(params)) {
    return JsonValue::array();
  }
  const JsonValue *rangeVal = params.find("range");
  LspRange reqRange;
  if (!rangeVal || !parseLspRange(*rangeVal, reqRange))
    return JsonValue::array();

  const AnalysisUnitCache *unit = ws.ensureAnalyzed(filePath);
  if (!unit)
    return JsonValue::array();

  std::string fileKey = canonicalPathKey(filePath);
  auto dIt = unit->diagsByKey.find(fileKey);
  if (dIt == unit->diagsByKey.end())
    return JsonValue::array();

  JsonValue actions = JsonValue::array();
  for (const auto &entry : dIt->second) {
    if (entry.raw.fixits.empty() ||
        !lspRangesOverlap(entry.lspRange, reqRange)) {
      continue;
    }

    JsonValue changes = buildFixItChanges(ws, filePath, entry.raw.fixits);
    std::string title = !entry.raw.fixits.front().description.empty()
                            ? entry.raw.fixits.front().description
                            : ("Fix " + entry.raw.code);
    actions.push(JsonValue::object({
        {"title", std::move(title)},
        {"kind", "quickfix"},
        {"isPreferred", true},
        {"diagnostics", JsonValue::array({entry.lspJson})},
        {"edit", JsonValue::object({{"changes", std::move(changes)}})},
    }));
  }
  return actions;
}

JsonValue handleFormatting(const LspWorkspace &ws, const JsonValue &params) {
  std::string uri;
  std::string filePath;
  if (!extractDocUri(params, uri, filePath))
    return JsonValue::array();

  std::string docText;
  if (!ws.getDocumentText(filePath, docText))
    return JsonValue::array();

  std::string formatted = nsx::format::formatNsxSource(docText);
  if (formatted == docText)
    return JsonValue::array();

  LspRange fullRange{LspPosition{0, 0},
                     byteOffsetToLspPosition(docText, docText.size())};
  return JsonValue::array({lspTextEditToJson(fullRange, formatted)});
}

JsonValue handleRangeFormatting(const LspWorkspace &ws,
                                const JsonValue &params) {
  std::string uri;
  std::string filePath;
  if (!extractDocUri(params, uri, filePath))
    return JsonValue::array();

  const JsonValue *rangeVal = params.find("range");
  LspRange reqRange;
  if (!rangeVal || !parseLspRange(*rangeVal, reqRange))
    return JsonValue::array();

  std::string docText;
  if (!ws.getDocumentText(filePath, docText))
    return JsonValue::array();

  int startLine1 = reqRange.start.line + 1;
  int endLine1 = reqRange.end.line + 1;
  if (reqRange.end.character == 0 && reqRange.end.line > reqRange.start.line)
    --endLine1;

  nsx::format::FormatTextEdit edit =
      nsx::format::computeNsxRangeEdit(docText, startLine1, endLine1);
  if (!edit.hasChange)
    return JsonValue::array();

  LspRange editRange{byteOffsetToLspPosition(docText, edit.startOffset),
                     byteOffsetToLspPosition(docText, edit.endOffset)};
  return JsonValue::array({lspTextEditToJson(editRange, edit.replacement)});
}

} // namespace nsx::lsp
