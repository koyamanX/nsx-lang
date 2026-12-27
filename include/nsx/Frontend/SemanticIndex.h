// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_SEMANTICINDEX_H
#define NSX_FRONTEND_SEMANTICINDEX_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe {

using SymbolId = uint32_t;
constexpr SymbolId kInvalidSymbolId = 0;

enum class SemanticSymbolKind {
  Input,
  Output,
  Inout,
  Wire,
  Reg,
  Mem,
  FuncIn,
  FuncOut,
  FuncSelf,
  ProcName,
  StateName,
  Struct,
  StructMember,
  StructVar,
  Module,
  Declare,
  Submodule,
  Integer,
  Variable,
  ParamInt,
  ParamStr,
  LabelName,
};

const char *semanticSymbolKindName(SemanticSymbolKind kind);

struct SymbolSpan {
  std::string file;
  int line = 1;
  int column = 1;
  int endLine = 1;
  int endColumn = 1;

  bool contains(const std::string &targetFile, int targetLine,
                int targetCol) const;
  bool touchesEnd(const std::string &targetFile, int targetLine,
                  int targetCol) const;
};

SymbolSpan makeIdentifierSpan(const SourceLoc &loc, const std::string &ident);

struct SemanticWidth {
  unsigned t = 1;
  unsigned v = 1;
  unsigned s = 1;

  bool operator==(const SemanticWidth &other) const {
    return t == other.t && v == other.v && s == other.s;
  }
  bool operator!=(const SemanticWidth &other) const {
    return !(*this == other);
  }
};

struct SemanticSymbol {
  std::string moduleName;
  std::string scopeName;
  std::string name;
  std::string typeName;
  SymbolSpan declSpan;
  SemanticWidth width;
  SymbolId id = kInvalidSymbolId;
  SymbolId declareId = kInvalidSymbolId;
  unsigned memDepth = 0;
  SemanticSymbolKind kind = SemanticSymbolKind::Wire;
  bool isSigned = false;
  bool widthResolved = false;
  bool isImplicit = false;
};

struct SemanticReference {
  SymbolSpan refSpan;
  std::string moduleName;
  SemanticWidth resolvedWidth;
  SymbolId targetId = kInvalidSymbolId;
  bool isSigned = false;
  bool widthResolved = false;
  bool isWrite = false;
};

struct SemanticExprInfo {
  SourceLoc loc;
  std::string moduleName;
  SemanticWidth width;
  bool isSigned = false;
  bool isUnsized = false;
  bool widthResolved = false;
};

class SemanticIndex {
public:
  SemanticIndex();
  ~SemanticIndex();
  SemanticIndex(const SemanticIndex &);
  SemanticIndex &operator=(const SemanticIndex &);
  SemanticIndex(SemanticIndex &&) noexcept;
  SemanticIndex &operator=(SemanticIndex &&) noexcept;

  void clear();
  bool empty() const { return symbols_.empty() && references_.empty(); }

  SymbolId addSymbol(SemanticSymbol symbol);
  void updateSymbolWidth(SymbolId id, SemanticWidth width, bool isSigned,
                         bool widthResolved);
  void updateSymbolMemDepth(SymbolId id, unsigned memDepth);
  void addReference(SemanticReference ref);
  void addExprInfo(SemanticExprInfo exprInfo);

  const std::vector<SemanticSymbol> &symbols() const { return symbols_; }
  const std::vector<SemanticReference> &references() const {
    return references_;
  }
  const std::vector<SemanticExprInfo> &expressions() const {
    return expressions_;
  }

  const SemanticSymbol *getSymbol(SymbolId id) const;
  std::vector<const SemanticSymbol *>
  symbolsInModule(const std::string &moduleName) const;
  const SemanticSymbol *findSymbolInModule(const std::string &moduleName,
                                           const std::string &name) const;
  const SemanticSymbol *findSymbolInScope(const std::string &scopeName,
                                          const std::string &name) const;
  std::vector<const SemanticReference *> findReferences(SymbolId declId) const;

  const SemanticReference *findReferenceAt(const std::string &file, int line,
                                           int column) const;
  const SemanticSymbol *findDeclarationAt(const std::string &file, int line,
                                          int column) const;
  const SemanticSymbol *findSymbolAt(const std::string &file, int line,
                                     int column) const;
  const SemanticExprInfo *findExprAt(const std::string &file, int line,
                                     int column) const;

private:
  using LineBuckets = std::unordered_map<int, std::vector<size_t>>;

  std::vector<SemanticSymbol> symbols_;
  std::vector<SemanticReference> references_;
  std::vector<SemanticExprInfo> expressions_;
  std::unordered_map<std::string, std::vector<SymbolId>> symbolsByModule_;
  std::unordered_map<std::string, std::vector<SymbolId>> symbolsByScope_;
  std::unordered_map<SymbolId, std::vector<size_t>> refsByTarget_;
  std::unordered_map<std::string, LineBuckets> declsByFileLine_;
  std::unordered_map<std::string, LineBuckets> refsByFileLine_;
  std::unordered_map<std::string, LineBuckets> exprsByFileLine_;
  std::unordered_set<std::string> seenRefKeys_;
  std::unordered_map<std::string, size_t> exprIndexByLocKey_;
};

struct SemanticCursorQuery {
  std::string file;
  int line = 1;
  int column = 1;
};

std::string semanticIndexToJson(
    const SemanticIndex &index,
    const std::vector<SemanticCursorQuery> &queries = {});

struct FrontendAnalysisOptions {
  PreprocessorOptions preprocessor;
  CompileConfig compile;
};

struct FrontendAnalysisResult {
  SourceUnitAST ast;
  CoreProgram core;
  DiagnosticEngine diag;
  SemanticIndex index;
  std::vector<std::string> reqIds;
  std::vector<std::string> includedFiles;
};

FrontendAnalysisResult
analyzeSourceBuffer(const std::string &filename, const std::string &source,
                    const FrontendAnalysisOptions &options = {});

FrontendAnalysisResult analyzeSourceBuffers(
    const std::vector<std::pair<std::string, std::string>> &sources,
    const FrontendAnalysisOptions &options = {});

} // namespace nsx::fe

#endif // NSX_FRONTEND_SEMANTICINDEX_H
