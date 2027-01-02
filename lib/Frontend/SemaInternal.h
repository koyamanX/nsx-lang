// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_SEMAINTERNAL_H
#define NSX_FRONTEND_SEMAINTERNAL_H

// IWYU pragma: begin_exports
#include "FrontendSupport.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Sema.h"
#include "nsx/Frontend/SemanticIndex.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
// IWYU pragma: end_exports

namespace nsx::fe::sema_detail {

struct WidthTriple {
  unsigned t = 1;
  unsigned v = 1;
  unsigned s = 1;
};

struct ExprEvalInfo {
  enum class Kind { Invalid, UnsizedInt, SizedSig, ConstReal };
  Kind kind = Kind::Invalid;
  WidthTriple w;
  FeAPInt intVal = FeAPInt(256, 0);
  double realVal = 0.0;
};

struct StructMemberLayout {
  std::string name;
  SourceLoc loc;
  unsigned width = 1;
  unsigned msb = 0;
  unsigned lsb = 0;
  SymbolId symbolId = kInvalidSymbolId;
  bool isPoisoned = false;
};

struct StructLayout {
  std::string name;
  SourceLoc loc;
  std::vector<StructMemberLayout> members;
  std::unordered_set<std::string> poisonedMembers;
  unsigned totalWidth = 1;
  SymbolId symbolId = kInvalidSymbolId;
  bool hasParseError = false;

  const StructMemberLayout *findMember(const std::string &nm) const {
    for (const auto &m : members)
      if (m.name == nm)
        return &m;
    return nullptr;
  }
};

struct SymbolEntry {
  enum class Kind {
    Input,
    Output,
    Inout,
    Wire,
    Reg,
    Mem,
    FuncIn,
    FuncOut,
    FuncSelf,
    StructVar,
    Submodule,
    PoisonedInstance,
    ProcName,
    StateName,
    Integer,
    Variable,
  };
  size_t portGroupIdx = 0;
  const DeclareAST *subDecl = nullptr;
  std::shared_ptr<CoreExpr> varBinding;
  std::vector<std::string> memInitHex;
  std::vector<std::string> memInitZMaskHex;
  std::vector<std::string> funcParams;
  std::vector<std::string> procFormalRegs;
  std::string role;
  std::string displayName;
  std::string resolvedWire;
  std::string initHex;
  std::string initZMaskHex;
  std::string clockSignal;
  std::string resetSignal;
  std::string funcReturn;
  std::string procActiveRegFq;
  std::string procStartWireFq;
  std::string procFinishWireFq;
  std::string structName;
  std::string subInstPrefix;
  SourceLoc loc;
  std::vector<bool> memInitHasZ;

  Kind kind = Kind::Input;
  unsigned width = 1;
  unsigned memDepth = 1;
  int fsmId = -1;
  unsigned stateIndex = 0;
  int32_t intVal = 0;
  unsigned varDeclCondDepth = 0;
  unsigned structArrayLen = 0; // 0 = scalar, >= 1 = array
  unsigned subArrayLen = 0;    // 0 = scalar, >= 1 = array
  unsigned declScopeId = 0;
  SymbolId symbolId = kInvalidSymbolId;

  bool isImplicit = false;
  bool isPoisoned = false;
  bool isInoutWire = false;
  bool isChildControl = false;
  bool isExtOutput = false;
  bool regHasInit = false;
  bool initHasZ = false;
  bool hasReset = true;
  bool hasSimReset = true;
  bool powerOnZero = false;
  bool isFsmState = false;
  bool isProcActive = false;
  bool isProcFormalReg = false;
  bool funcHasBody = false;
  bool procHasBody = false;
  bool stateHasBody = false;
  bool intHasVal = false;
  bool intAssignedByStmt = false;
  bool structIsReg = false;
  bool subIsExternal = false;
  std::vector<std::string> fsmStateNames;
  std::vector<CoreGuardedValue> rawFsmTransitions;
  std::vector<CoreGuardedValue> deadFsmTransitions;
};

struct CondTerm {
  const ExprAST *expr = nullptr;
  unsigned scopeId = 0;
  std::string directWireFq;
  bool invert = false;
  bool useLsb0 = false;
  std::shared_ptr<CoreExpr> preLoweredCond;
};

using GuardPathKey = std::vector<std::pair<unsigned, unsigned>>;

struct RawGuardedStmt {
  std::vector<CondTerm> conds;
  GuardPathKey pathKey;
  bool dead = false;
  bool isProcFormalWrite = false;
  const ExprAST *rhs = nullptr;
  unsigned rhsScopeId = 0;
  SourceLoc loc;
  int incDecDelta = 0;
  std::string incDecTarget;
  unsigned incDecWidth = 1;
  int sliceMsb = -1;
  int sliceLsb = -1;
  unsigned sliceSrcW = 0;
  std::shared_ptr<CoreExpr> preLoweredRhs;
};

struct RawMemWrite {
  std::vector<CondTerm> conds;
  GuardPathKey pathKey;
  bool dead = false;
  const ExprAST *addr = nullptr;
  unsigned addrScopeId = 0;
  bool hasConstAddr = false;
  FeAPInt constAddr = FeAPInt(256, 0);
  const ExprAST *rhs = nullptr;
  unsigned rhsScopeId = 0;
  SourceLoc loc;
  std::shared_ptr<CoreExpr> preLoweredAddr;
  std::shared_ptr<CoreExpr> preLoweredRhs;
};

struct RawSimTask {
  std::string kind;
  bool hasFormat = false;
  std::string formatStr;
  std::vector<CondTerm> conds;
  std::vector<const ExprAST *> argAsts;
  std::vector<std::shared_ptr<CoreExpr>> preLoweredArgs;
  unsigned scopeId = 0;
  SourceLoc loc;
};

struct RawFuncInvoke {
  std::vector<CondTerm> conds;
  SourceLoc loc;
};

struct ModuleLexicalEnv {
  std::unordered_set<std::string> visibleStructs;
  std::unordered_set<std::string> visibleDeclares;
  std::unordered_map<std::string, std::optional<int32_t>> visibleTopParamInts;
  std::unordered_map<std::string, std::optional<std::string>> visibleTopParamStrs;
};

struct ScopeInfo {
  unsigned id = 0;
  std::string prefix;
  const DeclareAST *decl = nullptr;
  const ModuleAST *mod = nullptr;
  std::string clockSignal;
  std::string resetSignal;
  bool hasReset = true;
  bool powerOnZero = false;
  bool isFsmState = false;
  std::unordered_map<std::string, std::optional<int32_t>> paramInts;
  std::unordered_map<std::string, std::optional<std::string>> paramStrs;
};

struct ResolvedChild {
  bool valid = false;
  bool poisoned = false;
  const DeclareAST *decl = nullptr;
  std::string instPrefix;
  bool isExternal = false;
};

struct PureConstVal {
  bool isReal = false;
  FeAPInt intVal = FeAPInt(256, 0);
  double realVal = 0.0;
};

struct PureConstOpt {
  bool has = false;
  PureConstVal val{};
  PureConstOpt() = default;
  // cppcheck-suppress noExplicitConstructor
  PureConstOpt(std::nullopt_t /*unused*/) {}   // NOLINT(*-explicit-conversions)
  // cppcheck-suppress noExplicitConstructor
  PureConstOpt(PureConstVal v)                 // NOLINT(*-explicit-conversions)
      : has(true), val(std::move(v)) {}
  explicit operator bool() const { return has; }
  bool has_value() const { return has; }
  const PureConstVal *operator->() const { return &val; }
  const PureConstVal &operator*() const { return val; }
};

struct PureIntOpt {
  bool has = false;
  FeAPInt val = FeAPInt(256, 0);
  PureIntOpt() = default;
  // cppcheck-suppress noExplicitConstructor
  PureIntOpt(std::nullopt_t /*unused*/) {}     // NOLINT(*-explicit-conversions)
  // cppcheck-suppress noExplicitConstructor
  PureIntOpt(FeAPInt v)                        // NOLINT(*-explicit-conversions)
      : has(true), val(std::move(v)) {}
  explicit operator bool() const { return has; }
  bool has_value() const { return has; }
  const FeAPInt *operator->() const { return &val; }
  const FeAPInt &operator*() const { return val; }
};

struct ResolvedStructElem {
  bool matched = false;
  bool valid = false;
  std::string elemFq;
  const StructLayout *layout = nullptr;
  bool isReg = false;
};

struct NonFuncCallInfo {
  enum class Kind { None, ProcCall, ProcInvoke, StateCall };
  Kind kind = Kind::None;
  std::string target;
  unsigned stateIdx = 0;
};

// Shared constant/AST equivalence helpers (SemaConstEval.cpp)
bool exprHasParseError(const ExprAST *e);
bool exprContainsStringLit(const ExprAST *e);
PureConstOpt evalPureConstExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, std::optional<int32_t>> *params = nullptr);
PureIntOpt evalPureIntExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, std::optional<int32_t>> *params = nullptr);
void decodeNamedBitsDigits(unsigned rawWidth, int radix,
                           const std::string &digits, std::string &hexVal,
                           std::string &zMaskHex, bool &hasZ);
bool declareAstEquals(
    const DeclareAST &a, const DeclareAST &b,
    const std::unordered_map<std::string, std::optional<int32_t>> &params);

// Shared CoreExpr construction helpers (Sema.cpp)
std::shared_ptr<CoreExpr> makeConst(unsigned width, const FeAPInt &val,
                                    const SourceLoc &loc,
                                    std::vector<std::string> reqs = {});
std::shared_ptr<CoreExpr> makeXConst(unsigned width, const SourceLoc &loc,
                                     std::vector<std::string> reqs = {});
std::shared_ptr<CoreExpr> makeZConst(unsigned width, const SourceLoc &loc,
                                     std::vector<std::string> reqs = {});
std::shared_ptr<CoreExpr> makeBitsConst(unsigned width,
                                        const std::string &hexVal,
                                        const std::string &zMaskHex,
                                        bool hasZ, const SourceLoc &loc,
                                        std::vector<std::string> reqs);
std::shared_ptr<CoreExpr> makeResize(std::shared_ptr<CoreExpr> arg,
                                     unsigned targetW, bool isSigned,
                                     const SourceLoc &loc,
                                     std::vector<std::string> reqs = {});
std::shared_ptr<CoreExpr> toBool1(std::shared_ptr<CoreExpr> arg,
                                  const SourceLoc &loc);

struct SharedIndexMaps {
  std::unordered_map<std::string, SymbolId> topParamIds;
  std::unordered_map<std::string, SymbolId> declareIds;
  std::unordered_map<std::string, std::unordered_map<std::string, SymbolId>>
      declareMemberIds;
  std::unordered_set<std::string> indexedModuleBodies;
};

struct SemaSharedEnv {
  const CompileConfig &config;
  const std::unordered_map<std::string, StructLayout> &structDefs;
  const std::unordered_map<std::string, const DeclareAST *> &availDeclares;
  const std::unordered_map<std::string, const ModuleAST *> &allModules;
  const std::unordered_map<const ModuleAST *, ModuleLexicalEnv> &moduleEnvs;
  const std::unordered_set<std::string> &poisonedStructs;
  const std::unordered_set<std::string> &poisonedDeclares;
  SemanticIndex *index = nullptr;
  SharedIndexMaps *indexMaps = nullptr;
};

struct ModuleParamOverrides {
  std::unordered_map<std::string, int32_t> ints;
  std::unordered_map<std::string, std::string> strs;
};

struct ChildInstanceRecord {
  std::string instPrefix;
  std::string baseInstName;
  unsigned arrayLen = 0;
  int arrayIndex = -1;
  const DeclareAST *decl = nullptr;
  const ModuleAST *mod = nullptr;
  unsigned childScopeId = 0;
  std::vector<CoreExternParam> explicitOverrides;
  SourceLoc loc;
};

struct StructuredUnitSummary {
  const std::vector<std::pair<size_t, size_t>> &modulesToElaborate;
  std::string requestedTop;
};

void buildStructuredProgram(const SourceUnitAST &unit,
                            const SemaSharedEnv &sharedEnv,
                            const StructuredUnitSummary &summary,
                            StructuredProgram &out,
                            CoreProgram *specializedCoreOut = nullptr);

class StructuredModuleExtractor;

class ModuleElaborator {
public:
  ModuleElaborator(const DeclareAST &decl, const ModuleAST &mod,
                   const SemaSharedEnv &sharedEnv, DiagnosticEngine &diag,
                   std::vector<std::string> &reqIds)
      : decl_(decl), mod_(mod), config_(sharedEnv.config), diag_(diag),
        reqIds_(reqIds), structDefs_(sharedEnv.structDefs),
        availDeclares_(sharedEnv.availDeclares),
        allModules_(sharedEnv.allModules), moduleEnvs_(sharedEnv.moduleEnvs),
        poisonedStructs_(sharedEnv.poisonedStructs),
        poisonedDeclares_(sharedEnv.poisonedDeclares),
        index_(sharedEnv.index), indexMaps_(sharedEnv.indexMaps) {}

  CoreModule run(const ModuleParamOverrides *overrides = nullptr,
                 const std::string &overrideName = {});
  CoreModule runShallowForStructured(const ModuleParamOverrides *overrides);

private:
  friend class StructuredModuleExtractor;
  const DeclareAST &decl_;
  const ModuleAST &mod_;
  const CompileConfig &config_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
  const std::unordered_map<std::string, StructLayout> &structDefs_;
  const std::unordered_map<std::string, const DeclareAST *> &availDeclares_;
  const std::unordered_map<std::string, const ModuleAST *> &allModules_;
  const std::unordered_map<const ModuleAST *, ModuleLexicalEnv> &moduleEnvs_;
  const std::unordered_set<std::string> &poisonedStructs_;
  const std::unordered_set<std::string> &poisonedDeclares_;
  SemanticIndex *index_ = nullptr;
  SharedIndexMaps *indexMaps_ = nullptr;
  unsigned indexingScopeId_ = UINT32_MAX;
  size_t modDiagStart_ = 0;
  ModuleLexicalEnv emptyEnv_;

  const ModuleLexicalEnv &envFor(const ModuleAST *m) const {
    if (m) {
      auto it = moduleEnvs_.find(m);
      if (it != moduleEnvs_.end())
        return it->second;
    }
    auto selfIt = moduleEnvs_.find(&mod_);
    if (selfIt != moduleEnvs_.end())
      return selfIt->second;
    return emptyEnv_;
  }

  std::vector<ScopeInfo> scopes_;
  std::unordered_map<std::string, SymbolEntry> syms_;
  std::vector<std::string> wireOrder_;
  std::vector<std::string> regOrder_;
  std::vector<std::string> memOrder_;
  std::vector<std::string> variableOrder_;
  std::vector<std::string> structVarOrder_;
  std::vector<std::string> controlPortOrder_;
  std::vector<std::string> outputNames_;
  std::vector<std::string> topInoutNames_;
  std::vector<CoreExternInstance> externInstances_;
  std::set<std::string> referencedOutputs_;
  std::unordered_map<std::string, std::string> outputShadow_;
  std::set<std::string> activeModules_;

  std::map<std::string, std::vector<RawGuardedStmt>> combWrites_;
  std::map<std::string, std::vector<RawGuardedStmt>> inoutDrives_;
  std::map<std::string, std::vector<RawGuardedStmt>> regWrites_;
  std::map<std::string, std::vector<RawMemWrite>> memWrites_;
  std::map<std::string, std::vector<RawFuncInvoke>> funcInvocations_;
  std::vector<RawSimTask> simTasks_;
  std::map<std::string, std::set<std::string>> combDeps_;
  uint64_t elabEpoch_ = 0;
  unsigned currentCondDepth_ = 0;
  bool forbidStmtInteger_ = false;
  bool inSimInit_ = false;
  std::unordered_map<std::string, std::string> simTimeRegByClock_;
  std::string simRandomRegFq_;
  std::map<std::tuple<unsigned, uint64_t, const ExprAST *>, ExprEvalInfo> exprCache_;
  std::string currentFuncFq_;
  std::string currentProcFq_;
  bool inProcCond_ = false;
  int inSeqDepth_ = 0;
  bool inNonFuncState_ = false;
  unsigned nextStmtId_ = 1;
  unsigned nextCtrlUid_ = 1;
  std::set<unsigned> mutexStmtIds_;

  enum class FsmOwner { Module, Func, Proc, ParBlock };
  struct FsmTransition {
    std::vector<CondTerm> conds;
    GuardPathKey pathKey;
    bool dead = false;
    unsigned targetIdx = 0;
    SourceLoc loc;
  };
  struct FsmInfo {
    unsigned id = 0;
    unsigned scopeId = 0;
    FsmOwner owner = FsmOwner::Module;
    unsigned dispatchSid = 0;
    std::vector<std::string> stateNames;
    std::unordered_map<std::string, unsigned> stateIndex;
    std::unordered_map<std::string, SymbolId> stateSymbolIds;
    std::set<std::string> definedStates;
    bool hasFirstState = false;
    std::string firstStateName;
    SourceLoc firstStateLoc;
    unsigned initIdx = 0;
    unsigned width = 1;
    std::string regName;
    SourceLoc loc;
    bool finalizedInit = false;
    std::vector<FsmTransition> transitions;
  };
  struct ProcRuntimeInfo {
    std::string fq;
    unsigned scopeId = 0;
    SourceLoc loc;
    std::string activeRegFq;
    std::string startWireFq;
    std::string finishWireFq;
    std::vector<RawFuncInvoke> startReqs;
    std::vector<RawFuncInvoke> finishReqs;
  };
  struct SeqStepFFInfo {
    std::string ffRegFq;
    std::string ownerProcFq;
    bool isEntryStep = false;
    std::vector<std::shared_ptr<CoreExpr>> nextExprs;
    SourceLoc loc;
  };
  struct ProcWaitFFInfo {
    std::string ffRegFq;
    std::string calleeProcFq;
    std::shared_ptr<CoreExpr> enterExpr;
    SourceLoc loc;
  };
  struct SeqScopeCtx {
    unsigned scopeId = 0;
    std::string ownerProcFq;
    bool isProcOwned = false;
    std::vector<std::string> declaredLabels;
    std::unordered_map<std::string, SourceLoc> labelDeclLocs;
    std::unordered_map<std::string, SymbolId> labelSymbolIds;
    std::unordered_map<std::string, std::string> labelStepWire;
    std::unordered_map<std::string, std::vector<std::shared_ptr<CoreExpr>>> labelIncoming;
    std::set<std::string> definedLabels;
    std::string currentStepBaseWireFq;
    std::vector<std::shared_ptr<CoreExpr>> currentStepExitGotos;
    bool currentStepUncondGoto = false;
    bool currentStepHasProcWait = false;
    std::shared_ptr<CoreExpr> currentStepProcWaitGuard;
    std::string currentStepProcCalleeFq;
    bool isSimInit = false;
  };

  std::vector<FsmInfo> fsms_;
  std::map<unsigned, int> scopeRegionFsm_; // scopeId -> module-level fsmId
  int currentFsmId_ = -1;
  FsmOwner currentRegionOwner_ = FsmOwner::Module;
  std::map<std::string, ProcRuntimeInfo> procs_;
  std::vector<std::string> procOrder_;
  std::unordered_map<std::string, std::string> procFormalOwner_;
  std::vector<SeqStepFFInfo> seqStepFFs_;
  std::vector<ProcWaitFFInfo> procWaitFFs_;
  SeqScopeCtx *activeSeqCtx_ = nullptr;
  std::unordered_set<std::string> seenReqs_;
  const ModuleParamOverrides *topParamOverrides_ = nullptr;
  bool shallowChildHierarchy_ = false;
  int moduleTopFsmId_ = -1;
  std::unordered_map<const StmtAST *, int> regionFsmByStmt_;
  struct PendingChildMeta {
    std::string baseName;
    unsigned arrayLen = 0;
    int arrayIndex = -1;
  };
  PendingChildMeta pendingChildMeta_;
  std::vector<ChildInstanceRecord> childInstances_;

  void addReq(const char *id) { reqIds_.emplace_back(id); }
  void addReqOnce(const char *id) {
    if (seenReqs_.insert(id).second)
      reqIds_.emplace_back(id);
  }

  std::string qualify(unsigned scopeId, const std::string &nm) const {
    return (scopeId < scopes_.size() ? scopes_[scopeId].prefix : std::string()) +
           nm;
  }

  std::string resolveIdentReadFq(unsigned scopeId,
                                 const std::string &nm) const {
    std::string fq = qualify(scopeId, nm);
    if (!syms_.count(fq) && scopes_[scopeId].decl &&
        !scopes_[scopeId].decl->isInterface) {
      if (nm == config_.clockName && !scopes_[scopeId].clockSignal.empty())
        return scopes_[scopeId].clockSignal;
      if (nm == config_.resetName && !scopes_[scopeId].resetSignal.empty())
        return scopes_[scopeId].resetSignal;
    }
    return fq;
  }

  std::string displayNameFor(const std::string &fq) const {
    auto it = syms_.find(fq);
    if (it != syms_.end() && !it->second.displayName.empty())
      return it->second.displayName;
    return fq;
  }

  const StructLayout *tryGetCompatStructCast(const ExprAST *e) const {
    if (config_.compatMode != CompatMode::Nsl || !e ||
        e->kind != ExprAST::Kind::Call || !e->callee ||
        e->callee->kind != ExprAST::Kind::Ident || !e->callee->parenthesized)
      return nullptr;
    auto it = structDefs_.find(e->callee->name);
    return it != structDefs_.end() ? &it->second : nullptr;
  }

  bool thisModuleHasError() const {
    return diag_.diags.size() > modDiagStart_ || mod_.hasParseError ||
           decl_.hasParseError;
  }

  bool isEdition11Strict(unsigned scopeId) const {
    const ModuleAST *m =
        (scopeId < scopes_.size() && scopes_[scopeId].mod)
            ? scopes_[scopeId].mod
            : &mod_;
    return m->edition == LanguageEdition::V1_1 &&
           config_.compatMode != CompatMode::Nsl;
  }

  bool isIndexingScope(unsigned scopeId) const {
    return index_ != nullptr && scopeId == indexingScopeId_;
  }

  struct DeclIndexSpec {
    SemanticSymbolKind kind;
    const std::string &name;
    const SourceLoc &loc;
    unsigned width = 1;
    bool widthResolved = true;
    std::string typeName;
  };

  struct RefIndexSpec {
    SymbolId targetId = kInvalidSymbolId;
    const SourceLoc &loc;
    const std::string &ident;
    unsigned width = 0;
    bool isWrite = false;
  };

  std::string indexingModuleName(unsigned scopeId) const;
  std::string indexingScopeName(unsigned scopeId) const;
  SymbolId lookupDeclareMemberSymbolId(const std::string &declName,
                                       const std::string &memberName) const;
  SymbolId lookupParamSymbolId(unsigned scopeId,
                               const std::string &paramName) const;
  SymbolId recordSymbolDecl(unsigned scopeId, const DeclIndexSpec &spec);
  void recordSymbolRef(unsigned scopeId, const RefIndexSpec &spec);
  void recordFqRef(unsigned scopeId, const std::string &fq,
                   const SourceLoc &loc, const std::string &ident,
                   bool isWrite = false);
  void recordExprEval(unsigned scopeId, const ExprAST *e,
                      const ExprEvalInfo &info);
  void preRegisterPoisonedNames(unsigned scopeId,
                                const std::vector<std::string> &names);

  // Top-level phases orchestrated by run()
  void registerTopScopeAndPorts(CoreModule &out);
  void checkWriteConflicts();
  void checkProcFormalRegOwnership();
  void buildFuncDrives(
      std::unordered_map<std::string, std::vector<CoreGuardedValue>> &funcDrives);
  void prepareOutputShadowsAndSortWires(
      std::unordered_map<std::string, std::vector<CoreGuardedValue>> &funcDrives,
      std::vector<std::string> &topoWires);
  void emitCoreModule(
      CoreModule &out, const std::vector<std::string> &topoWires,
      const std::unordered_map<std::string, std::vector<CoreGuardedValue>> &funcDrives);

  // Constant evaluation & memory file loading (SemaConstEval.cpp)
  std::optional<int64_t> evalConstIntExpr(const ExprAST *e, unsigned scopeId,
                                          bool allowStmtInteger = true);
  std::optional<int64_t> evalConstIntExprChecked(const ExprAST *e,
                                                 unsigned scopeId,
                                                 bool allowStmtInteger,
                                                 bool &hadSubError);
  ExprEvalInfo getCachedInfo(const ExprAST *e, unsigned scopeId);
  std::optional<bool> evalConstCondTruth(const ExprAST *e, unsigned scopeId,
                                         bool useLsb0);
  struct InitEvalQuery {
    const ExprAST *expr = nullptr;
    unsigned targetWidth = 0;
    unsigned scopeId = 0;
    const SourceLoc &errLoc;
    const char *errMsg = "";
  };
  bool evalInitValue(const InitEvalQuery &q, FeAPInt &valOut,
                     FeAPInt &zOut, bool &hasZOut);
  struct ReadMemRequest {
    const std::string &fname;
    const std::string &sourceFile;
    bool isBin = false;
    int64_t startIdx = 0;
    int64_t endIdx = -1;
    const SourceLoc &loc;
  };
  bool loadReadMemFile(const ReadMemRequest &req, SymbolEntry &memSym);

  // Hierarchy & symbol resolution (SemaHierarchy.cpp)
  struct SignalWidthCheckSpec {
    const char *nonConstMsg = "";
    const char *minWidthMsg = "";
    const char *minReq = nullptr;
    bool allowStmtInt = true;
  };
  bool resolveDeclSignalWidth(const SignalDeclAST &s, unsigned scopeId,
                              const SignalWidthCheckSpec &spec,
                              unsigned &widthOut);
  void registerControlPorts(const DeclareAST &decl, unsigned scopeId,
                            const std::string &prefix, bool isChild,
                            std::vector<CorePort> *topOutPorts);
  void elaborateModuleBody(const ModuleAST &m, unsigned scopeId,
                           bool reportParseDeclOrder);
  void flattenChildInstance(const DeclareAST *cDecl, const ModuleAST *cMod,
                            const std::string &instPrefix, unsigned parentScopeId,
                            const std::vector<SubmodArgAST> &paramArgs,
                            const SourceLoc &instLoc);
  void registerDeclItem(const DeclItemAST &d, unsigned scopeId);
  void registerTopPortSignal(const SignalDeclAST &s, PortDeclAST::Dir dir,
                             size_t portGroupIdx, CoreModule &out);
  void registerTopImplicitPorts(CoreModule &out);
  void registerSingleControlPort(const DeclareAST &decl,
                                 const ControlPortDeclAST &cp,
                                 unsigned scopeId, const std::string &prefix,
                                 bool isChild,
                                 std::vector<CorePort> *topOutPorts);
  void validateControlPortParam(const ControlPortDeclAST &cp, size_t paramIdx,
                                const std::string &prefix, bool isChild,
                                bool isIn, std::vector<std::string> &paramFqs);
  std::string resolveControlPortReturn(const ControlPortDeclAST &cp,
                                       const std::string &prefix, bool isChild,
                                       bool isIn);
  void applyChildParamOverrides(const DeclareAST &cDecl,
                                unsigned parentScopeId,
                                const std::vector<SubmodArgAST> &paramArgs,
                                ScopeInfo &cs,
                                std::vector<CoreExternParam> &extParams);
  struct ChildParamEvalCtx {
    const DeclareAST &cDecl;
    const std::vector<SubmodArgAST> &paramArgs;
    unsigned parentScopeId = 0;
    bool isNamed = false;
  };
  struct ChildElabCtx {
    const DeclareAST &cDecl;
    const ModuleAST *cMod = nullptr;
    const std::string &instPrefix;
    unsigned parentScopeId = 0;
    unsigned childScopeId = 0;
    const SourceLoc &instLoc;
  };
  void applySingleChildParamOverride(const ChildParamEvalCtx &ctx, size_t idx,
                                     std::set<std::string> &seenP,
                                     ScopeInfo &cs,
                                     std::vector<CoreExternParam> &extParams);
  unsigned evalChildPortWidth(const SignalDeclAST &s, unsigned childScopeId);
  void registerChildDataPorts(const ChildElabCtx &ctx, bool &childHasClkPort,
                              bool &childHasRstPort,
                              std::vector<CorePort> &extPorts);
  void emitChildBodyOrExtern(const ChildElabCtx &ctx,
                             std::vector<CoreExternParam> &extParams,
                             std::vector<CorePort> &extPorts);
  bool isImplicitSignalCollision(unsigned scopeId,
                                 const std::string &name) const;
  void registerWireDecl(const DeclItemAST &d, unsigned scopeId);
  void registerMemDecl(const DeclItemAST &d, unsigned scopeId);
  bool resolveMemDimensions(const MemDeclAST &m, unsigned scopeId,
                            unsigned &depthOut, unsigned &wordWOut);
  void populateMemInitializers(const MemDeclAST &m, unsigned scopeId,
                               unsigned depth, unsigned wordW,
                               SymbolEntry &entry);
  void registerProcNameDecl(const DeclItemAST &d, unsigned scopeId);
  void bindProcFormalReg(const std::string &pnFq, const std::string &pn,
                         const std::string &procName, const SourceLoc &ploc,
                         unsigned scopeId);
  std::vector<std::string> collectProcFormalRegs(const ControlPortDeclAST &pr,
                                                 unsigned scopeId);
  void registerStateNameDecl(const DeclItemAST &d, unsigned scopeId);
  void registerFirstStateDecl(const DeclItemAST &d, unsigned scopeId);
  void registerLabelNameDecl(const DeclItemAST &d);
  void registerIntegerDecl(const DeclItemAST &d, unsigned scopeId);
  void registerVariableDecl(const DeclItemAST &d, unsigned scopeId);
  void registerFuncSelfDecl(const DeclItemAST &d, unsigned scopeId);
  void registerSingleFuncSelf(const ControlPortDeclAST &fs, unsigned scopeId);
  void registerStructVarDecl(const DeclItemAST &d, unsigned scopeId);
  void registerPoisonedStructVars(const StructVarDeclAST &sv, unsigned scopeId);
  void registerSingleStructVarItem(const StructVarDeclAST &sv,
                                   const StructVarItemAST &item,
                                   const StructLayout &layout,
                                   unsigned scopeId);
  struct StructInitResult {
    FeAPInt val;
    FeAPInt zMask;
    bool hasZ = false;
  };
  struct StructVarElabCtx {
    const StructVarDeclAST &sv;
    const StructVarItemAST &item;
    const StructLayout &layout;
    unsigned scopeId = 0;
    const std::string &fq;
    bool isArr = false;
    unsigned arrCount = 1;
  };
  void evalStructVarInit(const StructVarElabCtx &ctx, StructInitResult &init);
  void registerStructVarMembers(const StructVarElabCtx &ctx,
                                const StructInitResult &init);
  void registerSubmoduleDecl(const DeclItemAST &d, unsigned scopeId);
  void registerSingleSubmoduleInst(const DeclareAST *cDecl,
                                   const ModuleAST *cMod,
                                   const SubmodInstItemAST &inst,
                                   unsigned scopeId);
  const SymbolEntry *lookupSubmoduleSymbol(unsigned scopeId,
                                           const std::string &name,
                                           ResolvedChild &rc) const;
  void registerRegDecl(const DeclItemAST &d, unsigned scopeId);
  void registerSingleReg(const RegDeclAST &r, unsigned scopeId);
  ResolvedChild resolveIndexedChildExpr(const ExprAST *base, unsigned scopeId,
                                        bool emitDiag);
  std::optional<std::string> resolveChildCalleeFq(const ExprAST *ma,
                                                  unsigned scopeId,
                                                  bool emitDiag);
  ResolvedChild tryResolveChildExpr(const ExprAST *base, unsigned scopeId,
                                    bool emitDiag);
  ResolvedStructElem resolveIndexedStructElem(const ExprAST *base,
                                              unsigned scopeId, bool emitDiag);
  ResolvedStructElem tryResolveStructElem(const ExprAST *base, unsigned scopeId,
                                          bool emitDiag);
  void reportInvalidMemberAccessBase(const ExprAST *e, const ExprAST *base,
                                     unsigned scopeId);
  std::optional<std::string> resolveCompatCallMemberFq(const ExprAST *e,
                                                       const ExprAST *base,
                                                       unsigned scopeId,
                                                       bool emitDiag);
  std::optional<std::string> resolveMemberAccessFq(const ExprAST *e,
                                                   unsigned scopeId,
                                                   bool emitDiag);
  NonFuncCallInfo classifyNonFuncCall(const ExprAST *callE,
                                      unsigned scopeId) const;
  std::optional<std::string> resolveCalleeFq(const ExprAST *callE,
                                             unsigned scopeId, bool emitDiag);

  // Expression width inference (SemaWidth.cpp)
  ExprEvalInfo analyzeExpr(const ExprAST *e, bool inConcat, unsigned scopeId);
  bool rejectInvalidConcatOperand(const ExprAST *e, const ExprEvalInfo &info);
  ExprEvalInfo analyzeUncachedExpr(const ExprAST *e, unsigned scopeId,
                                   bool &shouldCache);
  ExprEvalInfo analyzeIdentExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeUnregisteredIdentExpr(const ExprAST *e, unsigned scopeId);
  void recordIdentSignalReqs(const std::string &fq, const SymbolEntry &sym);
  ExprEvalInfo analyzeSymbolIdentExpr(const ExprAST *e, const std::string &fq,
                                      const SymbolEntry &sym);
  ExprEvalInfo analyzeMemberAccessExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeTimeBuiltinCall(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo evalConstMathBuiltinValue(const ExprAST *e,
                                         const std::string &bn, double d0,
                                         double d1);
  ExprEvalInfo analyzeConstMathBuiltinCall(const ExprAST *e,
                                           const std::string &bn,
                                           unsigned scopeId);
  ExprEvalInfo analyzeNonFuncCallExpr(const ExprAST *e, unsigned scopeId,
                                      const NonFuncCallInfo &nfc,
                                      bool &shouldCache);
  void recordNamedControlCallArgRefs(unsigned scopeId, const ExprAST *e,
                                     unsigned declScopeId);
  ExprEvalInfo analyzeCallExpr(const ExprAST *e, unsigned scopeId,
                               bool &shouldCache);
  ExprEvalInfo analyzeIncDecExpr(const ExprAST *e, unsigned scopeId);
  bool tryAnalyzeSpecialBitSelect(const ExprAST *e, unsigned scopeId,
                                  ExprEvalInfo &out);
  ExprEvalInfo analyzeBitSelectExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeSliceExpr(const ExprAST *e, unsigned scopeId);
  std::optional<int64_t> resolveNamedBitsWidth(const ExprAST *e,
                                               unsigned scopeId);
  ExprEvalInfo analyzeNamedBitsLitExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeWidthCastExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeConcatExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeReplicateExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeUnaryExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeSignalShiftOp(const ExprAST *e, WidthTriple lw,
                                    const ExprEvalInfo &rhs, bool rInt);
  ExprEvalInfo analyzeSignalBinaryOp(const ExprAST *e, const ExprEvalInfo &lhs,
                                     const ExprEvalInfo &rhs);
  ExprEvalInfo analyzeBinaryExpr(const ExprAST *e, unsigned scopeId);
  ExprEvalInfo analyzeCondExpr(const ExprAST *e, unsigned scopeId);

  // Control automata & sequential synthesis (SemaControl.cpp)
  std::string allocCtrlWire(const std::string &display, const SourceLoc &loc,
                            unsigned scopeId, unsigned width = 1);
  struct CtrlRegSpec {
    unsigned width = 1;
    std::string initHex = "0";
    bool hasInit = true;
    bool forceNoReset = false;
  };
  std::string allocCtrlReg(const std::string &display, const SourceLoc &loc,
                           unsigned scopeId, const CtrlRegSpec &spec);
  std::shared_ptr<CoreExpr> makeWireRef(const std::string &fq,
                                        const SourceLoc &loc,
                                        unsigned width = 1);
  std::shared_ptr<CoreExpr> makeRegRef(const std::string &fq,
                                       const SourceLoc &loc,
                                       unsigned width = 1);
  std::shared_ptr<CoreExpr> makeLogicNot(std::shared_ptr<CoreExpr> a,
                                         const SourceLoc &loc);
  std::shared_ptr<CoreExpr> makeLogicAnd(std::shared_ptr<CoreExpr> a,
                                         std::shared_ptr<CoreExpr> b,
                                         const SourceLoc &loc);
  std::shared_ptr<CoreExpr> makeLogicOr(std::shared_ptr<CoreExpr> a,
                                        std::shared_ptr<CoreExpr> b,
                                        const SourceLoc &loc);
  std::shared_ptr<CoreExpr> makeOrList(
      const std::vector<std::shared_ptr<CoreExpr>> &xs,
      const SourceLoc &loc);
  std::shared_ptr<CoreExpr> cloneWithRegIncDecSubst(
      const std::shared_ptr<CoreExpr> &e, const std::string &regFq,
      int delta, unsigned regW);
  int ensureRegionFsm(int existingFsmId, unsigned scopeId, FsmOwner owner,
                      const SourceLoc &loc);
  void finalizeFsmInit(FsmInfo &fsm);
  void addDirectCombWrite(const std::string &wireFq,
                          std::shared_ptr<CoreExpr> valExpr,
                          const SourceLoc &loc);
  void addUncondCtrlRegWrite(const std::string &regFq,
                             std::shared_ptr<CoreExpr> valExpr,
                             const SourceLoc &loc);
  void finalizeProcHardware();
  void finalizeSeqAndWaitHardware();
  std::vector<FsmTransition> collectActiveFsmTransitions(const FsmInfo &fsm);
  bool areFsmTransitionsAllMutex(
      const std::vector<FsmTransition> &activeTrans) const;
  void emitMutexFsmTransitions(
      const FsmInfo &fsm, const std::vector<FsmTransition> &activeTrans);
  void emitGroupedFsmTransitions(
      const FsmInfo &fsm, const std::vector<FsmTransition> &activeTrans);
  void finalizeSingleFsmHardware(FsmInfo &fsm);
  void finalizeControlHardware();
  void recordProcFormalArgWrites(const ExprAST *callE,
                                 const std::string &procFq, unsigned scopeId,
                                 const std::vector<CondTerm> &condStack,
                                 const GuardPathKey &pathKey,
                                 bool isDeadBranch);
  void recordProcCallEffects(const ExprAST *callE, const NonFuncCallInfo &nfc,
                             unsigned scopeId,
                             std::vector<CondTerm> &condStack,
                             const GuardPathKey &pathKey, bool isDeadBranch);
  void recordFuncCallEffects(const ExprAST *callE, const std::string &calleeFq,
                             unsigned scopeId,
                             std::vector<CondTerm> &condStack,
                             const GuardPathKey &pathKey, bool isDeadBranch);
  void recordCallEffects(const ExprAST *callE, unsigned scopeId,
                         std::vector<CondTerm> &condStack,
                         const GuardPathKey &pathKey, bool isDeadBranch);
  void collectIncDecSideEffects(const ExprAST *e, unsigned scopeId,
                                const std::vector<CondTerm> &condStack,
                                const GuardPathKey &pathKey, bool isDeadBranch);
  void collectExprSideEffects(const ExprAST *e, unsigned scopeId,
                              std::vector<CondTerm> &condStack,
                              const GuardPathKey &pathKey, bool isDeadBranch);
  static bool stmtMayJumpSeqLabel(const StmtAST *st, const SeqScopeCtx &sctx);
  void collectExprRegReads(const ExprAST *e, unsigned scopeId,
                           std::set<std::string> &regsOut);
  bool regFqMatchesAnyInSet(const std::string &fq,
                            const std::set<std::string> &regs) const;
  bool exprWritesAnyRegInSet(const ExprAST *e, unsigned scopeId,
                             const std::set<std::string> &regs) const;
  bool assignStmtWritesAnyRegInSet(const StmtAST *st, unsigned scopeId,
                                   const std::set<std::string> &regs) const;
  bool stmtWritesAnyRegInSet(const StmtAST *st, unsigned scopeId,
                             const std::set<std::string> &regs) const;
  struct SeqChainEnv {
    unsigned scopeId;
    const std::vector<CondTerm> &outerConds;
    const GuardPathKey &outerPath;
    bool isDeadBranch;
    SeqScopeCtx &sctx;
  };
  struct SeqChainCtx {
    unsigned scopeId;
    const std::vector<CondTerm> &outerConds;
    const GuardPathKey &outerPath;
    bool isDeadBranch;
    SeqScopeCtx &sctx;
    std::vector<std::shared_ptr<CoreExpr>> &combEntryConds;
    std::vector<std::shared_ptr<CoreExpr>> &ffIncoming;
  };
  static std::vector<std::string>
  collectPendingSeqLabels(const SeqScopeCtx &sctx);
  std::shared_ptr<CoreExpr> lowerSeqBoolCond(const ExprAST *cond,
                                             unsigned scopeId);
  std::string allocSeqStepActivation(
      const char *wireDisplay, const char *ffDisplay, const SourceLoc &loc,
      bool isEntryCandidate, const std::vector<std::string> &attachedLabels,
      SeqChainCtx &flow);
  void handleSeqMisplacedDecl(const StmtAST *st, unsigned scopeId);
  void handleSeqLabelDef(const StmtAST *st, SeqScopeCtx &sctx);
  void buildSeqWhileItem(const StmtAST *st, bool isEntryCandidate,
                         const std::vector<std::string> &attachedLabels,
                         SeqChainCtx &flow);
  void elaborateSeqForInits(const StmtAST *st, const std::string &initActW,
                            SeqChainCtx &flow);
  void emitNslRangeForUpdate(
      const StmtAST *st, size_t loop0FFIdx,
      const std::shared_ptr<CoreExpr> &trig,
      std::vector<std::shared_ptr<CoreExpr>> &outExits, SeqChainCtx &flow);
  void emitSeqForUpdateAndLoopBack(
      const StmtAST *st, size_t loop0FFIdx,
      const std::shared_ptr<CoreExpr> &condExpr,
      const std::vector<std::shared_ptr<CoreExpr>> &triggerExprs,
      std::vector<std::shared_ptr<CoreExpr>> &outExits, SeqChainCtx &flow);
  void buildSeqForItem(const StmtAST *st, bool isEntryCandidate,
                       const std::vector<std::string> &attachedLabels,
                       SeqChainCtx &flow);
  void emitSeqDelayShiftChunks(const SourceLoc &loc, uint64_t rem,
                               std::shared_ptr<CoreExpr> &prevBit,
                               SeqChainCtx &flow);
  bool buildSeqSimDelayItem(const StmtAST *st, bool isEntryCandidate,
                            const std::vector<std::string> &attachedLabels,
                            SeqChainCtx &flow);
  void buildSeqSingleStepItem(const StmtAST *st, bool isEntryCandidate,
                              const std::vector<std::string> &attachedLabels,
                              SeqChainCtx &flow);
  std::vector<std::shared_ptr<CoreExpr>> buildSeqChain(
      const std::vector<const StmtAST *> &items, const SeqChainEnv &env,
      std::vector<std::shared_ptr<CoreExpr>> combEntryConds,
      std::vector<std::shared_ptr<CoreExpr>> ffIncoming,
      bool isTopEntryChain);
  std::optional<std::string> resolveOwnFuncBodyTargetFq(const StmtAST *st,
                                                        unsigned scopeId);
  std::optional<std::string> resolveFuncBodyTargetFq(const StmtAST *st,
                                                     unsigned scopeId);
  void collectSimInitStmt(const StmtAST *st, unsigned scopeId,
                          const std::vector<CondTerm> &condStack,
                          const GuardPathKey &pathKey, bool isDeadBranch,
                          bool allowFunc);
  void collectSeqStmt(const StmtAST *st, unsigned scopeId,
                      const std::vector<CondTerm> &condStack,
                      bool isDeadBranch);
  SymbolEntry *resolveProcNameTarget(const StmtAST *st, unsigned scopeId,
                                     const char *missingSuffix,
                                     std::string &pFqOut);
  void collectProcBodyStmt(const StmtAST *st, unsigned scopeId,
                           std::vector<CondTerm> &condStack,
                           GuardPathKey &pathKey, bool isDeadBranch,
                           bool allowFunc);
  void collectStateBodyStmt(const StmtAST *st, unsigned scopeId,
                            std::vector<CondTerm> &condStack,
                            GuardPathKey &pathKey, bool isDeadBranch);
  void collectGotoStmt(const StmtAST *st,
                       const std::vector<CondTerm> &condStack,
                       const GuardPathKey &pathKey, bool isDeadBranch);
  void collectFinishStmt(const StmtAST *st, unsigned scopeId,
                         const std::vector<CondTerm> &condStack);
  void collectFuncBodyStmt(const StmtAST *st, unsigned scopeId,
                           std::vector<CondTerm> &condStack,
                           GuardPathKey &pathKey, bool isDeadBranch,
                           bool allowFunc);
  void collectReturnStmt(const StmtAST *st, unsigned scopeId,
                         std::vector<CondTerm> &condStack,
                         const GuardPathKey &pathKey, bool isDeadBranch);

  // Statements & variable elaboration (SemaStmt.cpp)
  void addWholeStructWireCombWrite(const std::string &targetFq,
                                   const SymbolEntry &sym,
                                   const RawGuardedStmt &gs);
  void addCombOrInoutWrite(const std::string &targetFq, RawGuardedStmt gs);
  void freezeCondStack(std::vector<CondTerm> &conds, const SourceLoc &loc);
  std::shared_ptr<CoreExpr> makeVarSliceSplice(
      const std::shared_ptr<CoreExpr> &oldVal, unsigned varW,
      unsigned hi, unsigned lo, const std::shared_ptr<CoreExpr> &newPart,
      const SourceLoc &loc);
  void prepareGuardedStmt(RawGuardedStmt &gs, unsigned targetW);
  struct StmtWalkCtx {
    unsigned scopeId;
    std::vector<CondTerm> &condStack;
    GuardPathKey &pathKey;
    bool isDeadBranch;
    bool allowFunc = false;
    bool isRegionBody = false;
  };
  struct StmtGuardCtx;
  struct StmtAssignCtx;
  struct BitSliceRange;
  struct ScalarIdentTarget;
  struct UnpackLeafTarget;
  struct AssignTargetInfo;
  enum class LhsResolveStatus { Handled, Failed, Ready };
  bool evalGenerateIntExpr(const ExprAST *ex, unsigned scopeId,
                           const SourceLoc &fallbackLoc, const char *errMsg,
                           FeAPInt &valOut, const char *reqId = nullptr);
  bool applyGenerateIncDecUpdate(const StmtAST *upd, unsigned scopeId,
                                 bool isDeadBranch);
  bool applyGenerateAssignUpdate(const StmtAST *upd, unsigned scopeId,
                                 bool isDeadBranch);
  bool applyGenerateUpdate(const StmtAST *st, unsigned scopeId,
                           bool isDeadBranch);
  void collectGenerateStmt(const StmtAST *st, const StmtWalkCtx &ctx);
  void collectSimDelayStmt(const StmtAST *st);
  bool parseReadMemRangeArgs(const StmtAST *st, unsigned scopeId,
                             int64_t &startOut, int64_t &endOut);
  void collectReadMemStmt(const StmtAST *st, unsigned scopeId,
                          bool isDeadBranch);
  void recordSimTaskKindReqs(const std::string &kind);
  void collectSimTaskStmt(const StmtAST *st, unsigned scopeId,
                          const std::vector<CondTerm> &condStack,
                          bool isDeadBranch);
  void collectBlockStmt(const StmtAST *st, unsigned scopeId,
                        std::vector<CondTerm> &condStack, GuardPathKey &pathKey,
                        bool isDeadBranch, bool isRegionBody);
  void collectIfStmt(const StmtAST *st, unsigned scopeId,
                     std::vector<CondTerm> &condStack, GuardPathKey &pathKey,
                     bool isDeadBranch);
  void analyzeGuardedBranchConds(const StmtAST *st, const StmtWalkCtx &ctx);
  bool collectGuardedBranchArm(const GuardedBranchAST &branch, unsigned sid,
                               unsigned armIdx, bool blockedByPrior,
                               const StmtWalkCtx &ctx);
  void collectGuardedElseBranch(const StmtAST *st, unsigned sid,
                                size_t origCondLen, bool hasAlwaysTrueArm,
                                const StmtWalkCtx &ctx);
  void collectAltStmt(const StmtAST *st, unsigned scopeId,
                      std::vector<CondTerm> &condStack, GuardPathKey &pathKey,
                      bool isDeadBranch);
  void collectAnyStmt(const StmtAST *st, unsigned scopeId,
                      std::vector<CondTerm> &condStack, GuardPathKey &pathKey,
                      bool isDeadBranch);
  void collectIncDecStmt(const StmtAST *st, unsigned scopeId,
                         std::vector<CondTerm> &condStack,
                         const GuardPathKey &pathKey, bool isDeadBranch);
  bool appendUnpackStructVarTarget(const StmtAST *st, const ExprAST *te,
                                   const std::string &fq,
                                   const SymbolEntry &sym,
                                   std::vector<UnpackLeafTarget> &leaves);
  bool appendUnpackIdentTarget(const StmtAST *st, const ExprAST *te,
                               unsigned scopeId,
                               std::vector<UnpackLeafTarget> &leaves);
  bool appendUnpackMemberTarget(const StmtAST *st, const ExprAST *te,
                                unsigned scopeId,
                                std::vector<UnpackLeafTarget> &leaves);
  bool appendUnpackTarget(const StmtAST *st, const ExprAST *te,
                          unsigned scopeId,
                          std::vector<UnpackLeafTarget> &leaves);
  void collectUnpackAssignStmt(const StmtAST *st, unsigned scopeId,
                               std::vector<CondTerm> &condStack,
                               const GuardPathKey &pathKey, bool isDeadBranch);
  LhsResolveStatus resolveChildPortLhs(const StmtAST *st, const ExprAST *lhs,
                                       unsigned scopeId,
                                       const ResolvedChild &rc,
                                       AssignTargetInfo &out);
  LhsResolveStatus resolveMemberAccessLhs(const StmtAST *st, const ExprAST *lhs,
                                          unsigned scopeId,
                                          AssignTargetInfo &out);
  void collectVariableBitAssign(const StmtAST *st, const ExprAST *lhs,
                                const std::string &baseFq, unsigned varWidth,
                                const StmtAssignCtx &ctx);
  LhsResolveStatus resolveBitSelectLhs(const StmtAST *st, const ExprAST *lhs,
                                       const StmtAssignCtx &ctx,
                                       AssignTargetInfo &out);
  LhsResolveStatus resolveSliceLhs(const StmtAST *st, const ExprAST *lhs,
                                   const StmtAssignCtx &ctx);
  void assignCombIntegerOrVar(const StmtAST *st, SymbolEntry &sym,
                              const std::string &fq, const StmtGuardCtx &ctx);
  LhsResolveStatus resolveCombScalarIdentLhs(const StmtAST *st,
                                             const ScalarIdentTarget &ident,
                                             const StmtGuardCtx &ctx,
                                             AssignTargetInfo &out);
  LhsResolveStatus resolveSyncScalarIdentLhs(
      const StmtAST *st, SymbolEntry::Kind kind, const std::string &targetRaw,
      const std::string &fq, AssignTargetInfo &out);
  LhsResolveStatus resolveIdentLhs(const StmtAST *st, const ExprAST *lhs,
                                   const StmtGuardCtx &ctx,
                                   AssignTargetInfo &out);
  LhsResolveStatus resolveAssignLhs(const StmtAST *st, const StmtAssignCtx &ctx,
                                    AssignTargetInfo &out);
  void emitMemAssignWrite(const StmtAST *st, const StmtGuardCtx &ctx,
                          const AssignTargetInfo &target,
                          const ExprEvalInfo &rhsInfo);
  void emitWholeStructAssignWrite(const StmtAST *st, unsigned scopeId,
                                  const std::vector<CondTerm> &condStack,
                                  const GuardPathKey &pathKey,
                                  bool isDeadBranch,
                                  const AssignTargetInfo &target);
  void collectAssignStmt(const StmtAST *st, unsigned scopeId,
                         std::vector<CondTerm> &condStack,
                         const GuardPathKey &pathKey, bool isDeadBranch);
  bool condStackHasRuntimeBranch(const std::vector<CondTerm> &conds,
                                 size_t declDepth);
  void bindVariableValue(const std::string &fq,
                         const std::shared_ptr<CoreExpr> &valExpr,
                         const std::vector<CondTerm> &condStack,
                         const GuardPathKey &pathKey, unsigned scopeId,
                         const SourceLoc &loc);
  void bindVariableSlice(const std::string &fq, const BitSliceRange &range,
                         const std::shared_ptr<CoreExpr> &partV,
                         const StmtGuardCtx &ctx, const SourceLoc &loc);
  void makeGuardedExprWrite(const std::string &targetFq, bool isSync,
                            const RawGuardedStmt &gsIn, unsigned targetW);
  void collectStmt(const StmtAST *st, const StmtWalkCtx &ctx);

  // Conflict & cycle checking (SemaCheck.cpp)
  static void collectCoreExprDeps(const CoreExpr *e,
                                  std::set<std::string> &deps);
  bool arePathKeysMutex(const GuardPathKey &a, const GuardPathKey &b) const;
  void collectDeps(const ExprAST *e, unsigned scopeId,
                   std::set<std::string> &deps);
  void dfsComb(const std::string &u, std::map<std::string, int> &color,
               std::vector<std::string> &order);

  // CoreIR lowering (Sema.cpp)
  CoreWire buildCoreWire(
      const std::string &wName, const SymbolEntry &sym,
      const std::unordered_map<std::string, std::vector<CoreGuardedValue>>
          &funcDrives);
  void emitCoreWires(
      CoreModule &out, const std::vector<std::string> &topoWires,
      const std::unordered_map<std::string, std::vector<CoreGuardedValue>>
          &funcDrives);
  void flushCoreRegs(CoreModule &out, size_t &emittedRegIdx);
  std::shared_ptr<CoreExpr> lowerMemWriteAddr(const RawMemWrite &mw,
                                              unsigned minAddrW);
  void emitCoreMemories(CoreModule &out);
  void emitCoreOutputsAndInouts(
      CoreModule &out,
      const std::unordered_map<std::string, std::vector<CoreGuardedValue>>
          &funcDrives);
  void emitCoreExternInstances(CoreModule &out);
  void emitCoreSimTasks(CoreModule &out);
  void remapCoreExpr(std::shared_ptr<CoreExpr> &e);
  void remapGuardedList(std::vector<CoreGuardedValue> &list);
  void remapOutputShadowInModule(CoreModule &out);
  std::shared_ptr<CoreExpr> ensureSimTimeReg(unsigned scopeId,
                                             const SourceLoc &loc);
  std::shared_ptr<CoreExpr> ensureSimRandomReg(const SourceLoc &loc);
  std::shared_ptr<CoreExpr> lowerCondTerm(const CondTerm &ct,
                                          const SourceLoc &loc);
  std::shared_ptr<CoreExpr> buildGuardExpr(const std::vector<CondTerm> &conds,
                                           const SourceLoc &loc);
  std::shared_ptr<CoreExpr> buildInoutDriverExpr(const RawGuardedStmt &gs,
                                                 unsigned w);
  std::shared_ptr<CoreExpr> lowerGuardedStmtRhs(const RawGuardedStmt &gs,
                                                unsigned targetW);
  CoreGuardedValue buildGuardedValue(const RawGuardedStmt &gs,
                                     unsigned targetW);
  std::shared_ptr<CoreExpr> makeScalarRefExpr(const std::string &fq,
                                              unsigned reqW,
                                              const SourceLoc &loc);
  std::shared_ptr<CoreExpr> lowerMemberAccessExpr(const ExprAST *e,
                                                  unsigned scopeId,
                                                  unsigned reqW);
  std::shared_ptr<CoreExpr> lowerCallExpr(const ExprAST *e, unsigned scopeId,
                                          unsigned reqW);
  std::shared_ptr<CoreExpr> lowerIncDecExpr(const ExprAST *e, unsigned scopeId,
                                            unsigned reqW);
  std::shared_ptr<CoreExpr> lowerBitSelectExpr(const ExprAST *e,
                                               unsigned scopeId,
                                               unsigned reqW);
  std::shared_ptr<CoreExpr> lowerSliceExpr(const ExprAST *e,
                                           const ExprEvalInfo &info,
                                           unsigned scopeId, unsigned reqW);
  std::shared_ptr<CoreExpr> lowerWidthCastExpr(const ExprAST *e,
                                               unsigned scopeId,
                                               unsigned reqW);
  std::shared_ptr<CoreExpr> lowerConcatExpr(const ExprAST *e,
                                            const ExprEvalInfo &info,
                                            unsigned scopeId, unsigned reqW);
  std::shared_ptr<CoreExpr> lowerUnaryExpr(const ExprAST *e,
                                           const ExprEvalInfo &info,
                                           unsigned scopeId, unsigned reqW);
  struct ShiftExprOperands {
    const ExprAST *lhs = nullptr;
    const ExprAST *rhs = nullptr;
    const ExprEvalInfo &rhsInfo;
  };
  std::shared_ptr<CoreExpr> lowerShiftBinaryExpr(const ExprAST *e,
                                                 const ExprEvalInfo &info,
                                                 const ShiftExprOperands &ops,
                                                 unsigned scopeId,
                                                 unsigned reqW);
  std::shared_ptr<CoreExpr> lowerBinaryExpr(const ExprAST *e,
                                            const ExprEvalInfo &info,
                                            unsigned scopeId, unsigned reqW);
  std::shared_ptr<CoreExpr> lowerExpr(const ExprAST *e, unsigned scopeId,
                                      unsigned reqW);
};

} // namespace nsx::fe::sema_detail

#endif // NSX_FRONTEND_SEMAINTERNAL_H
