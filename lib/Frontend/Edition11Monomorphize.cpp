// SPDX-License-Identifier: Apache-2.0
#include "Edition11Internal.h"

#include "FrontendSupport.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::ed11_detail {

namespace {

constexpr size_t kMaxGenericMonoDepth11 = 64;

std::string apIntToDecKey11(const FeAPInt &v) {
  FeAPInt mag = v.isNegative() ? -v : v;
  if (mag.isZero())
    return "0";
  std::string digits;
  FeAPInt cur = mag.zextOrTrunc(256);
  FeAPInt ten(256, 10);
  while (!cur.isZero()) {
    FeAPInt q(256, 0);
    FeAPInt r(256, 0);
    FeAPInt::udivrem(cur, ten, q, r);
    digits.push_back(static_cast<char>('0' + r.getZExtValue()));
    cur = q;
  }
  std::reverse(digits.begin(), digits.end());
  if (!v.isNegative())
    return digits;
  std::string neg = "n";
  neg.append(digits);
  return neg;
}

ConstDeclAST makeSyntheticIntConstDecl11(const std::string &name,
                                         const FeAPInt &val,
                                         const SourceLoc &loc) {
  ConstDeclAST cd;
  cd.name = name;
  cd.loc = loc;
  cd.isIntegerType = true;
  cd.valueExpr = Edition11Lowerer::makeSignedIntExpr(val, loc);
  return cd;
}

struct ConcreteType11 {
  bool isBits = false;
  unsigned bitWidth = 1;
  std::string typeName;

  std::string canonicalKey() const {
    if (isBits)
      return "b" + std::to_string(bitWidth);
    std::string k = "t_";
    k.append(typeName);
    return k;
  }
};

struct BoundGenericParam11 {
  GenericParamAST::Kind kind = GenericParamAST::Kind::Type;
  ConcreteType11 typeVal;
  FeAPInt intVal = FeAPInt(256, 0);
  std::string moduleName;

  std::string canonicalKey() const {
    if (kind == GenericParamAST::Kind::Type)
      return typeVal.canonicalKey();
    if (kind == GenericParamAST::Kind::ConstInt)
      return apIntToDecKey11(intVal);
    std::string k = "m_";
    k.append(moduleName);
    return k;
  }
};

struct SubstContext11 {
  std::unordered_map<std::string, BoundGenericParam11> subst;
  std::unordered_map<std::string, ConstValue11> consts;
  std::unordered_set<std::string> shadowedNames;
  std::unordered_map<std::string, const ConstFuncDefAST *> localGenericFuncs;
  std::vector<ConstFuncDefAST> *emittedLocalFuncs = nullptr;
};

bool sameConcreteSigType11(const SigType11 &a, const SigType11 &b) {
  if (a.kind != b.kind)
    return false;
  if (a.kind == SigType11::Kind::Enum || a.kind == SigType11::Kind::Struct)
    return a.typeName == b.typeName;
  return a.width == b.width;
}

std::string lookupStrMapOrEmpty11(
    const std::unordered_map<std::string, std::string> &m,
    const std::string &k) {
  auto it = m.find(k);
  return (it != m.end()) ? it->second : std::string{};
}

void collectTopNames11(const SourceUnitAST &unit,
                       std::unordered_set<std::string> &names) {
  for (const auto &e : unit.enums)
    names.insert(e.name);
  for (const auto &c : unit.topConsts)
    names.insert(c.name);
  for (const auto &f : unit.constFuncs)
    names.insert(f.name);
  for (const auto &s : unit.structs)
    names.insert(s.name);
  for (const auto &p : unit.topParams)
    names.insert(p.name);
  for (const auto &d : unit.declares)
    names.insert(d.name);
  for (const auto &m : unit.modules)
    names.insert(m.name);
}

bool exprContainsGenericArgs11(const ExprAST *e) {
  if (!e)
    return false;
  if (!e->genericArgs.empty())
    return true;
  if (exprContainsGenericArgs11(e->callee.get()))
    return true;
  for (const auto &ca : e->callArgs) {
    if (exprContainsGenericArgs11(ca.expr.get()))
      return true;
  }
  for (const auto &arm : e->matchArms) {
    if (arm.pattern && !arm.pattern->typeGenericArgs.empty())
      return true;
    if (exprContainsGenericArgs11(arm.body.get()))
      return true;
  }
  return std::any_of(e->children.begin(), e->children.end(),
                     [](const auto &ch) {
                       return exprContainsGenericArgs11(ch.get());
                     });
}

bool declItemContainsGenericArgs11(const DeclItemAST &di) {
  if (!di.structVar.typeGenericArgs.empty() ||
      !di.submodule.moduleGenericArgs.empty()) {
    return true;
  }
  for (const auto &m : di.mems) {
    if (!m.elemTypeGenericArgs.empty())
      return true;
  }
  return di.constDecl &&
         (!di.constDecl->typeGenericArgs.empty() ||
          exprContainsGenericArgs11(di.constDecl->valueExpr.get()));
}

bool stmtExprsContainGenericArgs11(const StmtAST *st) {
  if (exprContainsGenericArgs11(st->lhsExpr.get()) ||
      exprContainsGenericArgs11(st->lhsIndex.get()) ||
      exprContainsGenericArgs11(st->rhs.get()) ||
      exprContainsGenericArgs11(st->cond.get()) ||
      exprContainsGenericArgs11(st->callExpr.get())) {
    return true;
  }
  return std::any_of(st->matchTargets.begin(), st->matchTargets.end(),
                     [](const auto &t) {
                       return exprContainsGenericArgs11(t.get());
                     });
}

bool stmtContainsGenericArgs11(const StmtAST *st) {
  if (!st)
    return false;
  if (st->kind == StmtAST::Kind::Decl &&
      declItemContainsGenericArgs11(st->declItem)) {
    return true;
  }
  if (stmtExprsContainGenericArgs11(st))
    return true;
  for (const auto &arm : st->matchArms) {
    if ((arm.pattern && !arm.pattern->typeGenericArgs.empty()) ||
        stmtContainsGenericArgs11(arm.body.get())) {
      return true;
    }
  }
  if (stmtContainsGenericArgs11(st->thenBranch.get()) ||
      stmtContainsGenericArgs11(st->elseBranch.get())) {
    return true;
  }
  for (const auto &br : st->branches) {
    if (exprContainsGenericArgs11(br.cond.get()) ||
        stmtContainsGenericArgs11(br.body.get())) {
      return true;
    }
  }
  return std::any_of(st->stmts.begin(), st->stmts.end(),
                     [](const auto &ch) {
                       return stmtContainsGenericArgs11(ch.get());
                     }) ||
         std::any_of(st->elseStmts.begin(), st->elseStmts.end(),
                     [](const auto &ech) {
                       return stmtContainsGenericArgs11(ech.get());
                     });
}

class Edition11Monomorphizer {
public:
  Edition11Monomorphizer(const SourceUnitAST &unit, const CompileConfig &config,
                         DiagnosticEngine &diag,
                         std::vector<std::string> &reqIds)
      : unit_(unit), config_(config), diag_(diag), reqIds_(reqIds),
        evalHelper_(config, scratchDiag_, scratchReqs_) {}

  SourceUnitAST run();

private:
  const SourceUnitAST &unit_;
  const CompileConfig &config_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;

  DiagnosticEngine scratchDiag_;
  std::vector<std::string> scratchReqs_;
  SourceUnitAST scratchOutUnit_;
  std::vector<std::unique_ptr<ConstFuncDefAST>> evalOwnedFuncs_;
  std::vector<std::unique_ptr<DeclareAST>> evalOwnedDeclares_;
  Edition11Lowerer evalHelper_;

  SourceUnitAST outUnit_;
  std::unordered_set<std::string> usedGlobalNames_;

  std::unordered_map<std::string, const EnumDefAST *> enumDefs_;
  std::unordered_map<std::string, const StructDefAST *> structDefs_;
  std::unordered_map<std::string, const ConstFuncDefAST *> funcDefs_;
  std::unordered_map<std::string, const DeclareAST *> declareDefs_;
  std::unordered_map<std::string, const ModuleAST *> moduleDefs_;

  std::unordered_map<std::string, std::string> specNames_;
  std::unordered_set<std::string> activeSpecs_;
  std::vector<std::string> activeStack_;
  std::unordered_set<std::string> emittedConcreteDeclares_;
  std::unordered_set<std::string> emittedConcreteModules_;
  std::unordered_map<std::string, std::unordered_set<std::string>>
      explicitProtoMap_;

  void addReq(const char *id) { reqIds_.emplace_back(id); }

  bool validateGenericParamList(const std::vector<GenericParamAST> &params,
                                bool allowModuleProto);
  void indexDeclareAndModuleTemplates();
  void indexAndValidateTemplates();
  void validateDeclareModulePairs();

  SubstContext11 makeRootContext() const;
  bool evalConstIntInCtx(const ExprAST *e, const SubstContext11 &ctx,
                         FeAPInt &out);

  bool mapGenericArgSlots(const std::string &targetName,
                          const std::vector<GenericParamAST> &params,
                          const std::vector<GenericArgAST> &args,
                          const SourceLoc &useLoc,
                          std::vector<const GenericArgAST *> &slotsOut);

  bool bindTypeParam(const GenericParamAST &gp, const GenericArgAST &arg,
                     const SubstContext11 &callerCtx, BoundGenericParam11 &out);
  bool bindConstIntParam(const GenericParamAST &gp, const GenericArgAST &arg,
                         const SubstContext11 &callerCtx,
                         BoundGenericParam11 &out);
  bool bindModuleProtoParam(const GenericParamAST &gp, const GenericArgAST &arg,
                            const SubstContext11 &callerCtx,
                            const SubstContext11 &calleeCtx,
                            BoundGenericParam11 &out);

  struct GenericBindSpec11 {
    const std::string *targetName = nullptr;
    const std::vector<GenericParamAST> *params = nullptr;
    const std::vector<GenericArgAST> *args = nullptr;
    const SubstContext11 *callerCtx = nullptr;
    SourceLoc useLoc;
    const std::vector<GenericParamAST> *fallbackDefaults = nullptr;
  };

  bool bindGenericParams(const GenericBindSpec11 &spec,
                         SubstContext11 &calleeCtxOut,
                         std::string &tupleKeyOut);

  bool pushActiveSpec(const std::string &specKey, const std::string &dispName,
                      const SourceLoc &loc);
  void popActiveSpec(const std::string &specKey);

  bool resolveValueTypeRef(const std::string &name,
                           const std::vector<GenericArgAST> &args,
                           const SourceLoc &loc, const SubstContext11 &ctx,
                           ConcreteType11 &out);
  std::string resolveEnumSpecialize(const EnumDefAST &ed,
                                    const std::vector<GenericArgAST> &args,
                                    const SourceLoc &loc,
                                    const SubstContext11 &ctx);
  std::string resolveStructSpecialize(const StructDefAST &sd,
                                      const std::vector<GenericArgAST> &args,
                                      const SourceLoc &loc,
                                      const SubstContext11 &ctx);
  std::string resolveConstFuncSpecialize(const ConstFuncDefAST &fn,
                                         const std::vector<GenericArgAST> &args,
                                         const SourceLoc &loc,
                                         const SubstContext11 &ctx,
                                         bool emitLocalToCtx = false);
  std::string handleNonGenericModuleOrDeclareRef(
      const std::string &name, const std::vector<GenericArgAST> &args,
      const SourceLoc &loc, const DeclareAST *dPtr, const ModuleAST *mPtr);
  void emitSpecializedModuleBody(const ModuleAST &m, const DeclareAST *dPtr,
                                 const std::string &concreteName,
                                 const SubstContext11 &declCtx);
  void materializeSpecializedDeclareAndModule(
      const DeclareAST *dPtr, const ModuleAST *mPtr,
      const std::vector<GenericParamAST> &primaryParams,
      const std::string &concreteName, const SubstContext11 &declCtx,
      bool emitToOutUnit);
  std::string resolveModuleOrDeclareSpecialize(
      const std::string &name, const std::vector<GenericArgAST> &args,
      const SourceLoc &loc, const SubstContext11 &ctx, bool emitToOutUnit);
  void tryEmitDefaultedGenericTopItem(const std::string &name);
  void emitDefaultedGenericTopItems();

  bool instantiateProtocolForConformance(const std::string &protoName,
                                         const std::vector<GenericArgAST> &args,
                                         const SourceLoc &loc,
                                         const SubstContext11 &ctx,
                                         std::string &protoEvalNameOut);
  bool checkProtocolConformance(const std::string &actualModName,
                                const std::string &protoDeclName,
                                const std::string &protoDisplayName,
                                const SourceLoc &loc);
  bool checkProtocolPortsConform(const DeclareInfo11 &actualInfo,
                                 const DeclareInfo11 &protoInfo,
                                 std::string &reasonOut) const;
  bool checkProtocolCtrlPortsConform(const DeclareInfo11 &actualInfo,
                                     const DeclareInfo11 &protoInfo,
                                     std::string &reasonOut) const;

  EnumDefAST buildConcreteEnum(const EnumDefAST &ed,
                               const std::string &concreteName,
                               const SubstContext11 &ctx);
  StructDefAST buildConcreteStruct(const StructDefAST &sd,
                                   const std::string &concreteName,
                                   const SubstContext11 &ctx);
  void transformStructBodyItems(const std::vector<StructBodyItemAST> &items,
                                const SubstContext11 &ctx, bool pruneConstIf,
                                std::vector<StructBodyItemAST> &out);
  StructMemberAST transformStructMember(const StructMemberAST &m,
                                        const SubstContext11 &ctx);

  ConstFuncDefAST buildConcreteConstFunc(const ConstFuncDefAST &fn,
                                         const std::string &concreteName,
                                         const SubstContext11 &inCtx,
                                         bool injectConstParams);
  TypeSpec11AST transformTypeSpec(const TypeSpec11AST &ts,
                                  const SubstContext11 &ctx);
  ConstDeclAST transformConstDecl(const ConstDeclAST &cd,
                                  const SubstContext11 &ctx);

  DeclareAST buildConcreteDeclare(const DeclareAST &d,
                                  const std::string &concreteName,
                                  const SubstContext11 &inCtx,
                                  bool injectConstParams);
  void transformOneDeclareSimpleItem(const DeclareBodyItemAST &bi,
                                     SubstContext11 &ctx,
                                     std::vector<DeclareBodyItemAST> &out);
  void transformDeclareItems(const std::vector<DeclareBodyItemAST> &items,
                             SubstContext11 &ctx, bool pruneConstIf,
                             std::vector<DeclareBodyItemAST> &out);
  PortDeclAST transformPortDecl(const PortDeclAST &p,
                                const SubstContext11 &ctx);
  ControlPortDeclAST transformControlPort(const ControlPortDeclAST &cp,
                                          const SubstContext11 &ctx);
  ParamDeclAST transformParamDecl(const ParamDeclAST &pr,
                                  const SubstContext11 &ctx);

  bool synthesizeProtoInheritedDeclare(const ModuleAST &m,
                                       const std::string &concreteModName,
                                       const SubstContext11 &modCtx);
  void collectInheritedLocalGenericFuncs(const ModuleAST &m,
                                         SubstContext11 &ctx) const;
  ModuleAST buildConcreteModule(const ModuleAST &m,
                                const std::string &concreteName,
                                const SubstContext11 &inCtx,
                                bool injectConstParams);

  void transformStmtInto(const StmtAST *st, SubstContext11 &ctx,
                         bool isGenericContext,
                         std::vector<std::unique_ptr<StmtAST>> &out);
  std::unique_ptr<StmtAST> transformSingleStmt(const StmtAST *st,
                                               SubstContext11 &ctx,
                                               bool isGenericContext);
  void transformConstIfStmtInto(const StmtAST *st, SubstContext11 &ctx,
                                bool isGenericContext,
                                std::vector<std::unique_ptr<StmtAST>> &out);
  void transformConstForStmtInto(const StmtAST *st, SubstContext11 &ctx,
                                 bool isGenericContext,
                                 std::vector<std::unique_ptr<StmtAST>> &out);
  void transformStmtExprFields(const StmtAST *st, const SubstContext11 &ctx,
                               StmtAST &ns);
  void transformWireList(const std::vector<SignalDeclAST> &src,
                         SubstContext11 &ctx,
                         std::vector<SignalDeclAST> &dst);
  void transformStmtChildStmts(const StmtAST *st, SubstContext11 &ctx,
                               bool isGenericContext, StmtAST &ns);
  void transformRegOrVarList(const std::vector<RegDeclAST> &src,
                             SubstContext11 &ctx, std::vector<RegDeclAST> &dst);
  void transformMemDeclList(const std::vector<MemDeclAST> &src,
                            SubstContext11 &ctx, std::vector<MemDeclAST> &dst);
  void transformStructVarDecl(const StructVarDeclAST &sv, SubstContext11 &ctx,
                              StructVarDeclAST &out);
  void transformSubmoduleDecl(const SubmodDeclAST &sm, SubstContext11 &ctx,
                              SubmodDeclAST &out);
  bool transformDeclItem(const DeclItemAST &di, SubstContext11 &ctx,
                         DeclItemAST &out);
  void emitRootTopItem(SourceUnitAST::TopItemKind kind, size_t idx);

  bool tryResolveIdentTypeTargetExpr(const ExprAST *tExpr,
                                     const SubstContext11 &ctx,
                                     bool &isBitsOut,
                                     std::unique_ptr<ExprAST> &resolvedOut);

  std::unique_ptr<PatternAST> transformPattern(const PatternAST *pat,
                                               const SubstContext11 &ctx);
  std::unique_ptr<ExprAST> transformExpr(const ExprAST *e,
                                         const SubstContext11 &ctx);
  std::unique_ptr<ExprAST> transformPathRefExpr(const ExprAST *e,
                                                const SubstContext11 &ctx);
  std::unique_ptr<ExprAST> transformStructLitExpr(const ExprAST *e,
                                                  const SubstContext11 &ctx);
  std::unique_ptr<ExprAST> transformCallExpr(const ExprAST *e,
                                             const SubstContext11 &ctx);
  std::unique_ptr<ExprAST> transformWidthCastExpr(const ExprAST *e,
                                                  const SubstContext11 &ctx);
  std::unique_ptr<ExprAST> transformWidthOfExpr(const ExprAST *e,
                                                const SubstContext11 &ctx);
};

// @req NSX-8.9-001
bool Edition11Monomorphizer::validateGenericParamList(
    const std::vector<GenericParamAST> &params, bool allowModuleProto) {
  if (params.empty())
    return true;
  addReq("NSX-8.9-001");
  std::unordered_set<std::string> seen;
  bool seenDefault = false;
  bool ok = true;
  for (const auto &gp : params) {
    if (!seen.insert(gp.name).second) {
      diag_.error("E4020", "sema", gp.loc,
                  "duplicate generic parameter '" + gp.name + "'",
                  "NSX-8.9-001");
      ok = false;
    }
    if (gp.kind == GenericParamAST::Kind::ModuleProto && !allowModuleProto) {
      diag_.error("E4035", "sema", gp.loc,
                  "module protocol parameter '" + gp.name +
                      "' is only permitted on 'declare' or 'module'",
                  "NSX-8.9-001");
      ok = false;
    }
    if (gp.hasDefault) {
      seenDefault = true;
    } else if (seenDefault) {
      diag_.error("E4035", "sema", gp.loc,
                  "non-defaulted generic parameter '" + gp.name +
                      "' cannot follow a generic parameter with a default",
                  "NSX-8.9-001");
      ok = false;
    }
  }
  return ok;
}

// @req NSX-8.9-004
// @req NSX-8.9-005
void Edition11Monomorphizer::validateDeclareModulePairs() {
  for (const auto &m : unit_.modules) {
    if (!m.protoName.empty()) {
      addReq("NSX-8.9-005");
      if (declareDefs_.count(m.name) > 0) {
        diag_.error("E4035", "sema", m.loc,
                    "module '" + m.name + "' inheriting protocol '" +
                        m.protoName + "' cannot also have 'declare " + m.name +
                        "'",
                    "NSX-8.9-005");
      }
      if (declareDefs_.count(m.protoName) == 0) {
        diag_.error("E4035", "sema", m.protoLoc,
                    "unknown protocol declare '" + m.protoName +
                        "' inherited by module '" + m.name + "'",
                    "NSX-8.9-005");
      }
      continue;
    }
    auto dit = declareDefs_.find(m.name);
    if (dit == declareDefs_.end())
      continue;
    const DeclareAST &d = *dit->second;
    if (d.genericParams.empty() && m.genericParams.empty())
      continue;
    addReq("NSX-8.9-004");
    bool match = (d.genericParams.size() == m.genericParams.size());
    for (size_t i = 0; match && i < d.genericParams.size(); ++i) {
      if (d.genericParams[i].kind != m.genericParams[i].kind ||
          (d.genericParams[i].kind == GenericParamAST::Kind::ModuleProto &&
           d.genericParams[i].protoName != m.genericParams[i].protoName)) {
        match = false;
      }
    }
    if (!match) {
      diag_.error("E4035", "sema", m.loc,
                  "generic parameter list of 'module " + m.name +
                      "' does not match 'declare " + m.name + "'",
                  "NSX-8.9-004");
    }
  }
}

void Edition11Monomorphizer::indexDeclareAndModuleTemplates() {
  for (const auto &d : unit_.declares) {
    validateGenericParamList(d.genericParams, /*allowModuleProto=*/true);
    for (const auto &bi : d.bodyItems) {
      if (bi.kind == DeclareBodyItemAST::Kind::ConstFunc && bi.constFunc) {
        validateGenericParamList(bi.constFunc->genericParams,
                                 /*allowModuleProto=*/false);
      }
    }
    declareDefs_.emplace(d.name, &d);
  }
  for (const auto &m : unit_.modules) {
    validateGenericParamList(m.genericParams, /*allowModuleProto=*/true);
    for (const auto &st : m.stmts) {
      if (st && st->kind == StmtAST::Kind::Decl &&
          st->declItem.kind == DeclItemAST::Kind::ConstFunc &&
          st->declItem.constFunc) {
        validateGenericParamList(st->declItem.constFunc->genericParams,
                                 /*allowModuleProto=*/false);
      }
    }
    moduleDefs_.emplace(m.name, &m);
  }
}

void Edition11Monomorphizer::indexAndValidateTemplates() {
  collectTopNames11(unit_, usedGlobalNames_);
  usedGlobalNames_.insert(config_.clockName);
  usedGlobalNames_.insert(config_.resetName);

  for (const auto &ed : unit_.enums) {
    validateGenericParamList(ed.genericParams, /*allowModuleProto=*/false);
    if (!ed.genericParams.empty() &&
        (!enumDefs_.emplace(ed.name, &ed).second || structDefs_.count(ed.name))) {
      diag_.error("E4020", "sema", ed.loc,
                  "duplicate type definition '" + ed.name + "'", "NSX-8.3-001");
    } else {
      enumDefs_.emplace(ed.name, &ed);
    }
  }
  for (const auto &sd : unit_.structs) {
    validateGenericParamList(sd.genericParams, /*allowModuleProto=*/false);
    if (!sd.genericParams.empty() &&
        (!structDefs_.emplace(sd.name, &sd).second ||
         enumDefs_.count(sd.name))) {
      diag_.error("E4020", "sema", sd.loc,
                  "duplicate type definition '" + sd.name + "'", "NSX-8.6-001");
    } else {
      structDefs_.emplace(sd.name, &sd);
    }
  }
  for (const auto &fn : unit_.constFuncs) {
    validateGenericParamList(fn.genericParams, /*allowModuleProto=*/false);
    funcDefs_.emplace(fn.name, &fn);
  }
  indexDeclareAndModuleTemplates();
  validateDeclareModulePairs();
}

SubstContext11 Edition11Monomorphizer::makeRootContext() const {
  SubstContext11 ctx;
  ctx.consts = evalHelper_.topConsts();
  return ctx;
}

bool Edition11Monomorphizer::evalConstIntInCtx(const ExprAST *e,
                                               const SubstContext11 &ctx,
                                               FeAPInt &out) {
  if (!e)
    return false;
  auto transformed = transformExpr(e, ctx);
  return evalHelper_.evalConstIntVal(transformed.get(), ctx.consts, out);
}

// @req NSX-8.9-002
bool Edition11Monomorphizer::mapGenericArgSlots(
    const std::string &targetName, const std::vector<GenericParamAST> &params,
    const std::vector<GenericArgAST> &args, const SourceLoc &useLoc,
    std::vector<const GenericArgAST *> &slotsOut) {
  addReq("NSX-8.9-002");
  slotsOut.assign(params.size(), nullptr);
  if (args.empty())
    return true;
  bool named = !args.front().paramName.empty();
  if (!named) {
    if (args.size() > params.size()) {
      diag_.error("E4035", "sema", args[params.size()].loc,
                  "too many generic arguments for '" + targetName +
                      "' (expected at most " + std::to_string(params.size()) +
                      ", got " + std::to_string(args.size()) + ")",
                  "NSX-8.9-002");
      return false;
    }
    for (size_t i = 0; i < args.size(); ++i) {
      if (!args[i].paramName.empty()) {
        diag_.error("E4035", "sema", args[i].loc,
                    "cannot mix positional and named generic arguments",
                    "NSX-8.9-002");
        return false;
      }
      slotsOut[i] = &args[i];
    }
    return true;
  }
  for (const auto &a : args) {
    if (a.paramName.empty()) {
      diag_.error("E4035", "sema", a.loc,
                  "cannot mix positional and named generic arguments",
                  "NSX-8.9-002");
      return false;
    }
    auto it = std::find_if(params.begin(), params.end(),
                           [&](const GenericParamAST &gp) {
                             return gp.name == a.paramName;
                           });
    if (it == params.end()) {
      diag_.error("E4035", "sema", a.loc,
                  "unknown generic parameter '" + a.paramName + "' for '" +
                      targetName + "'",
                  "NSX-8.9-002");
      return false;
    }
    auto idx = static_cast<size_t>(std::distance(params.begin(), it));
    if (slotsOut[idx] != nullptr) {
      diag_.error("E4035", "sema", a.loc,
                  "duplicate generic argument for parameter '" + a.paramName +
                      "'",
                  "NSX-8.9-002");
      return false;
    }
    slotsOut[idx] = &a;
  }
  (void)useLoc;
  return true;
}

// @req NSX-8.9-002
bool Edition11Monomorphizer::bindTypeParam(const GenericParamAST &gp,
                                           const GenericArgAST &arg,
                                           const SubstContext11 &callerCtx,
                                           BoundGenericParam11 &out) {
  out.kind = GenericParamAST::Kind::Type;
  if (arg.isBracketBits) {
    FeAPInt wv(256, 0);
    if (!evalConstIntInCtx(arg.widthExpr.get(), callerCtx, wv) ||
        wv.isNegative() || wv.isZero() || wv.getActiveBits() > 16U) {
      // @req NSX-8.6-007
      addReq("NSX-8.6-007");
      diag_.error("E4011", "sema", arg.loc,
                  "bitwidth in generic type argument 'bit<W>' for '" + gp.name +
                      "' must be a positive compile-time integer",
                  "NSX-8.6-007");
      return false;
    }
    out.typeVal.isBits = true;
    out.typeVal.bitWidth = static_cast<unsigned>(wv.getZExtValue());
    return true;
  }
  if (arg.targetName.empty()) {
    diag_.error("E4035", "sema", arg.loc,
                "expected value type ('bit', 'bit<W>', 'struct', or 'enum') "
                "for generic type parameter '" +
                    gp.name + "'",
                "NSX-8.9-002");
    return false;
  }
  return resolveValueTypeRef(arg.targetName, arg.subArgs, arg.loc, callerCtx,
                             out.typeVal);
}

// @req NSX-8.9-002
bool Edition11Monomorphizer::bindConstIntParam(const GenericParamAST &gp,
                                               const GenericArgAST &arg,
                                               const SubstContext11 &callerCtx,
                                               BoundGenericParam11 &out) {
  out.kind = GenericParamAST::Kind::ConstInt;
  if (arg.isBracketBits || !arg.subArgs.empty() || !arg.expr) {
    diag_.error("E4035", "sema", arg.loc,
                "expected compile-time integer expression for generic "
                "parameter 'const " +
                    gp.name + "'",
                "NSX-8.9-002");
    return false;
  }
  if (!arg.targetName.empty()) {
    auto sit = callerCtx.subst.find(arg.targetName);
    if (sit != callerCtx.subst.end() &&
        sit->second.kind != GenericParamAST::Kind::ConstInt) {
      diag_.error("E4035", "sema", arg.loc,
                  "expected compile-time integer for 'const " + gp.name +
                      "', got type or module parameter '" + arg.targetName +
                      "'",
                  "NSX-8.9-002");
      return false;
    }
    if (sit == callerCtx.subst.end() &&
        callerCtx.consts.count(arg.targetName) == 0 &&
        (structDefs_.count(arg.targetName) > 0 ||
         enumDefs_.count(arg.targetName) > 0 ||
         declareDefs_.count(arg.targetName) > 0 ||
         moduleDefs_.count(arg.targetName) > 0)) {
      diag_.error("E4035", "sema", arg.loc,
                  "expected compile-time integer for 'const " + gp.name +
                      "', got type or module '" + arg.targetName + "'",
                  "NSX-8.9-002");
      return false;
    }
  }
  FeAPInt val(256, 0);
  if (!evalConstIntInCtx(arg.expr.get(), callerCtx, val)) {
    diag_.error("E4010", "sema", arg.loc,
                "generic argument for 'const " + gp.name +
                    "' must evaluate to a compile-time integer",
                "NSX-8.9-002");
    return false;
  }
  out.intVal = val.sextOrTrunc(256);
  return true;
}

// @req NSX-8.9-002
// @req NSX-8.9-006
bool Edition11Monomorphizer::bindModuleProtoParam(
    const GenericParamAST &gp, const GenericArgAST &arg,
    const SubstContext11 &callerCtx, const SubstContext11 &calleeCtx,
    BoundGenericParam11 &out) {
  out.kind = GenericParamAST::Kind::ModuleProto;
  if (arg.isBracketBits || arg.targetName.empty()) {
    diag_.error("E4035", "sema", arg.loc,
                "expected module name for protocol parameter '" + gp.name + "'",
                "NSX-8.9-002");
    return false;
  }
  std::string actualMod;
  auto sit = callerCtx.subst.find(arg.targetName);
  if (sit != callerCtx.subst.end()) {
    if (sit->second.kind != GenericParamAST::Kind::ModuleProto) {
      diag_.error("E4035", "sema", arg.loc,
                  "expected module for protocol parameter '" + gp.name +
                      "', got non-module parameter '" + arg.targetName + "'",
                  "NSX-8.9-002");
      return false;
    }
    if (!arg.subArgs.empty()) {
      diag_.error("E4035", "sema", arg.loc,
                  "cannot supply generic arguments to module parameter '" +
                      arg.targetName + "'",
                  "NSX-8.9-002");
      return false;
    }
    actualMod = sit->second.moduleName;
  } else {
    if (declareDefs_.count(arg.targetName) == 0 &&
        moduleDefs_.count(arg.targetName) == 0) {
      diag_.error("E4035", "sema", arg.loc,
                  "expected module for protocol parameter '" + gp.name +
                      "', got '" + arg.targetName + "'",
                  "NSX-8.9-002");
      return false;
    }
    actualMod = resolveModuleOrDeclareSpecialize(
        arg.targetName, arg.subArgs, arg.loc, callerCtx, /*emitToOutUnit=*/true);
    if (actualMod.empty())
      return false;
  }

  std::string protoEvalName;
  if (!instantiateProtocolForConformance(gp.protoName, gp.protoArgs,
                                         gp.protoLoc, calleeCtx,
                                         protoEvalName)) {
    return false;
  }
  if (!checkProtocolConformance(actualMod, protoEvalName, gp.protoName,
                                arg.loc)) {
    return false;
  }
  out.moduleName = std::move(actualMod);
  return true;
}

bool Edition11Monomorphizer::bindGenericParams(const GenericBindSpec11 &spec,
                                               SubstContext11 &calleeCtxOut,
                                               std::string &tupleKeyOut) {
  const std::string &targetName = *spec.targetName;
  const auto &params = *spec.params;
  const auto &args = *spec.args;
  const SubstContext11 &callerCtx = *spec.callerCtx;
  calleeCtxOut = makeRootContext();
  tupleKeyOut.clear();
  std::vector<const GenericArgAST *> slots;
  if (!mapGenericArgSlots(targetName, params, args, spec.useLoc, slots))
    return false;

  for (size_t i = 0; i < params.size(); ++i) {
    const GenericParamAST &gp = params[i];
    const GenericArgAST *argPtr = slots[i];
    const SubstContext11 *evalCtx = &callerCtx;
    if (!argPtr) {
      if (gp.hasDefault) {
        argPtr = &gp.defaultArg;
        evalCtx = &calleeCtxOut;
      } else if (spec.fallbackDefaults && i < spec.fallbackDefaults->size() &&
                 (*spec.fallbackDefaults)[i].hasDefault) {
        argPtr = &(*spec.fallbackDefaults)[i].defaultArg;
        evalCtx = &calleeCtxOut;
      } else {
        diag_.error("E4035", "sema", spec.useLoc,
                    "missing required generic argument for parameter '" +
                        gp.name + "' of '" + targetName + "'",
                    "NSX-8.9-002");
        return false;
      }
    }
    BoundGenericParam11 bound;
    bool ok = false;
    if (gp.kind == GenericParamAST::Kind::Type)
      ok = bindTypeParam(gp, *argPtr, *evalCtx, bound);
    else if (gp.kind == GenericParamAST::Kind::ConstInt)
      ok = bindConstIntParam(gp, *argPtr, *evalCtx, bound);
    else
      ok = bindModuleProtoParam(gp, *argPtr, *evalCtx, calleeCtxOut, bound);
    if (!ok)
      return false;

    if (!tupleKeyOut.empty())
      tupleKeyOut.push_back('_');
    tupleKeyOut.append(bound.canonicalKey());
    if (bound.kind == GenericParamAST::Kind::ConstInt) {
      ConstValue11 cv;
      cv.intVal = bound.intVal;
      calleeCtxOut.consts[gp.name] = cv;
    }
    calleeCtxOut.subst[gp.name] = std::move(bound);
  }
  return true;
}

// @req NSX-8.9-003
bool Edition11Monomorphizer::pushActiveSpec(const std::string &specKey,
                                            const std::string &dispName,
                                            const SourceLoc &loc) {
  if (activeSpecs_.count(specKey) > 0) {
    addReq("NSX-8.9-003");
    diag_.error("E4036", "sema", loc,
                "cyclic generic monomorphization detected for '" + dispName +
                    "'",
                "NSX-8.9-003");
    return false;
  }
  if (activeStack_.size() >= kMaxGenericMonoDepth11) {
    addReq("NSX-8.9-003");
    diag_.error("E4036", "sema", loc,
                "maximum generic monomorphization depth exceeded at '" +
                    dispName + "'",
                "NSX-8.9-003");
    return false;
  }
  activeSpecs_.insert(specKey);
  activeStack_.push_back(specKey);
  return true;
}

void Edition11Monomorphizer::popActiveSpec(const std::string &specKey) {
  activeSpecs_.erase(specKey);
  if (!activeStack_.empty() && activeStack_.back() == specKey)
    activeStack_.pop_back();
}

// @req NSX-8.9-002
bool Edition11Monomorphizer::resolveValueTypeRef(
    const std::string &name, const std::vector<GenericArgAST> &args,
    const SourceLoc &loc, const SubstContext11 &ctx, ConcreteType11 &out) {
  if (ctx.shadowedNames.count(name) == 0) {
    auto sit = ctx.subst.find(name);
    if (sit != ctx.subst.end()) {
      if (sit->second.kind != GenericParamAST::Kind::Type) {
        addReq("NSX-8.9-002");
        diag_.error("E4035", "sema", loc,
                    "'" + name + "' is not a value type generic parameter",
                    "NSX-8.9-002");
        return false;
      }
      if (!args.empty()) {
        addReq("NSX-8.9-002");
        diag_.error("E4035", "sema", loc,
                    "cannot apply generic arguments to type parameter '" +
                        name + "'",
                    "NSX-8.9-002");
        return false;
      }
      out = sit->second.typeVal;
      return true;
    }
  }
  if (auto eit = enumDefs_.find(name); eit != enumDefs_.end()) {
    std::string cname = resolveEnumSpecialize(*eit->second, args, loc, ctx);
    if (cname.empty())
      return false;
    out = ConcreteType11{false, 0, std::move(cname)};
    return true;
  }
  if (auto stIt = structDefs_.find(name); stIt != structDefs_.end()) {
    std::string cname = resolveStructSpecialize(*stIt->second, args, loc, ctx);
    if (cname.empty())
      return false;
    out = ConcreteType11{false, 0, std::move(cname)};
    return true;
  }
  if (!args.empty()) {
    addReq("NSX-8.9-002");
    diag_.error("E4035", "sema", loc,
                "unknown generic value type '" + name + "'", "NSX-8.9-002");
    return false;
  }
  if (declareDefs_.count(name) > 0 || moduleDefs_.count(name) > 0 ||
      ctx.consts.count(name) > 0) {
    addReq("NSX-8.9-002");
    diag_.error("E4035", "sema", loc,
                "'" + name + "' is not a value type ('struct' or 'enum')",
                "NSX-8.9-002");
    return false;
  }
  out = ConcreteType11{false, 0, name};
  return true;
}

// @req NSX-8.9-002
// @req NSX-8.9-003
std::string Edition11Monomorphizer::resolveEnumSpecialize(
    const EnumDefAST &ed, const std::vector<GenericArgAST> &args,
    const SourceLoc &loc, const SubstContext11 &ctx) {
  if (ed.genericParams.empty()) {
    if (!args.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", loc,
                  "'enum " + ed.name +
                      "' is not generic and does not accept generic arguments",
                  "NSX-8.9-002");
      return {};
    }
    return ed.name;
  }
  addReq("NSX-8.9-003");
  SubstContext11 calleeCtx;
  std::string tupleKey;
  if (!bindGenericParams({&ed.name, &ed.genericParams, &args, &ctx, loc},
                         calleeCtx, tupleKey)) {
    return {};
  }
  std::string specKey = "enum:" + ed.name + ":" + tupleKey;
  if (auto it = specNames_.find(specKey); it != specNames_.end())
    return it->second;
  if (!pushActiveSpec(specKey, ed.name, loc))
    return {};

  std::string concreteName =
      mangleNsl11Ident(ed.name, tupleKey, &usedGlobalNames_);
  EnumDefAST outEd = buildConcreteEnum(ed, concreteName, calleeCtx);
  popActiveSpec(specKey);
  specNames_[specKey] = concreteName;
  evalHelper_.processTopEnum(outEd);
  size_t idx = outUnit_.enums.size();
  outUnit_.enums.push_back(std::move(outEd));
  outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Enum, idx);
  return concreteName;
}

// @req NSX-8.9-002
// @req NSX-8.9-003
std::string Edition11Monomorphizer::resolveStructSpecialize(
    const StructDefAST &sd, const std::vector<GenericArgAST> &args,
    const SourceLoc &loc, const SubstContext11 &ctx) {
  if (sd.genericParams.empty()) {
    if (!args.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", loc,
                  "'struct " + sd.name +
                      "' is not generic and does not accept generic arguments",
                  "NSX-8.9-002");
      return {};
    }
    return sd.name;
  }
  addReq("NSX-8.9-003");
  SubstContext11 calleeCtx;
  std::string tupleKey;
  if (!bindGenericParams({&sd.name, &sd.genericParams, &args, &ctx, loc},
                         calleeCtx, tupleKey)) {
    return {};
  }
  std::string specKey = "struct:" + sd.name + ":" + tupleKey;
  if (auto it = specNames_.find(specKey); it != specNames_.end())
    return it->second;
  if (!pushActiveSpec(specKey, sd.name, loc))
    return {};

  std::string concreteName =
      mangleNsl11Ident(sd.name, tupleKey, &usedGlobalNames_);
  StructDefAST outSd = buildConcreteStruct(sd, concreteName, calleeCtx);
  popActiveSpec(specKey);
  specNames_[specKey] = concreteName;
  evalHelper_.processTopStruct(outSd, scratchOutUnit_);
  size_t idx = outUnit_.structs.size();
  outUnit_.structs.push_back(std::move(outSd));
  outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Struct, idx);
  return concreteName;
}

// @req NSX-8.9-002
// @req NSX-8.9-003
std::string Edition11Monomorphizer::resolveConstFuncSpecialize(
    const ConstFuncDefAST &fn, const std::vector<GenericArgAST> &args,
    const SourceLoc &loc, const SubstContext11 &ctx, bool emitLocalToCtx) {
  if (fn.genericParams.empty()) {
    if (!args.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", loc,
                  "'const func " + fn.name +
                      "' is not generic and does not accept generic arguments",
                  "NSX-8.9-002");
      return {};
    }
    return fn.name;
  }
  addReq("NSX-8.9-003");
  SubstContext11 calleeCtx;
  std::string tupleKey;
  if (!bindGenericParams({&fn.name, &fn.genericParams, &args, &ctx, loc},
                         calleeCtx, tupleKey)) {
    return {};
  }
  if (emitLocalToCtx) {
    for (const auto &[k, v] : ctx.consts) {
      if (calleeCtx.consts.count(k) == 0)
        calleeCtx.consts[k] = v;
    }
  }
  std::string scopeTag = emitLocalToCtx ? "lfunc:" : "func:";
  std::string specKey = scopeTag + fn.name + ":" + tupleKey;
  if (!emitLocalToCtx) {
    if (auto it = specNames_.find(specKey); it != specNames_.end())
      return it->second;
  }
  if (!pushActiveSpec(specKey, fn.name, loc))
    return {};

  std::string concreteName =
      mangleNsl11Ident(fn.name, tupleKey, &usedGlobalNames_);
  ConstFuncDefAST outFn = buildConcreteConstFunc(
      fn, concreteName, calleeCtx, /*injectConstParams=*/true);
  popActiveSpec(specKey);
  if (emitLocalToCtx && ctx.emittedLocalFuncs) {
    ctx.emittedLocalFuncs->push_back(std::move(outFn));
    return concreteName;
  }
  specNames_[specKey] = concreteName;
  evalOwnedFuncs_.push_back(std::make_unique<ConstFuncDefAST>(
      buildConcreteConstFunc(fn, concreteName, calleeCtx,
                             /*injectConstParams=*/true)));
  evalHelper_.processTopConstFunc(*evalOwnedFuncs_.back());
  size_t idx = outUnit_.constFuncs.size();
  outUnit_.constFuncs.push_back(std::move(outFn));
  outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::ConstFunc, idx);
  return concreteName;
}

std::string Edition11Monomorphizer::handleNonGenericModuleOrDeclareRef(
    const std::string &name, const std::vector<GenericArgAST> &args,
    const SourceLoc &loc, const DeclareAST *dPtr, const ModuleAST *mPtr) {
  if (!args.empty()) {
    addReq("NSX-8.9-002");
    diag_.error("E4035", "sema", loc,
                "module '" + name +
                    "' is not generic and does not accept generic arguments",
                "NSX-8.9-002");
    return {};
  }
  if (mPtr && !mPtr->protoName.empty() &&
      emittedConcreteDeclares_.count(name) == 0) {
    SubstContext11 rootCtx = makeRootContext();
    synthesizeProtoInheritedDeclare(*mPtr, name, rootCtx);
  } else if (dPtr && evalHelper_.declares().count(name) == 0) {
    SubstContext11 rootCtx = makeRootContext();
    evalOwnedDeclares_.push_back(std::make_unique<DeclareAST>(
        buildConcreteDeclare(*dPtr, name, rootCtx, false)));
    evalHelper_.processTopDeclare(*evalOwnedDeclares_.back(), scratchOutUnit_);
  }
  return name;
}

void Edition11Monomorphizer::emitSpecializedModuleBody(
    const ModuleAST &m, const DeclareAST *dPtr, const std::string &concreteName,
    const SubstContext11 &declCtx) {
  SubstContext11 modCtx = declCtx;
  if (dPtr) {
    modCtx.subst.clear();
    for (size_t i = 0; i < dPtr->genericParams.size(); ++i) {
      const auto &b = declCtx.subst.at(dPtr->genericParams[i].name);
      modCtx.subst[m.genericParams[i].name] = b;
      if (b.kind == GenericParamAST::Kind::ConstInt) {
        ConstValue11 cv;
        cv.intVal = b.intVal;
        modCtx.consts[m.genericParams[i].name] = cv;
      }
    }
  }
  auto regDeclIt = evalHelper_.declares().find(concreteName);
  if (regDeclIt != evalHelper_.declares().end()) {
    for (const auto &[ck, cv] : regDeclIt->second.consts)
      modCtx.consts[ck] = cv;
  }
  ModuleAST outM = buildConcreteModule(m, concreteName, modCtx,
                                       /*injectConstParams=*/true);
  emittedConcreteModules_.insert(concreteName);
  size_t midx = outUnit_.modules.size();
  outUnit_.modules.push_back(std::move(outM));
  outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Module, midx);
}

void Edition11Monomorphizer::materializeSpecializedDeclareAndModule(
    const DeclareAST *dPtr, const ModuleAST *mPtr,
    const std::vector<GenericParamAST> &primaryParams,
    const std::string &concreteName, const SubstContext11 &declCtx,
    bool emitToOutUnit) {
  if (mPtr && !mPtr->protoName.empty()) {
    synthesizeProtoInheritedDeclare(*mPtr, concreteName, declCtx);
  } else if (dPtr) {
    DeclareAST outD = buildConcreteDeclare(*dPtr, concreteName, declCtx,
                                           /*injectConstParams=*/true);
    evalOwnedDeclares_.push_back(std::make_unique<DeclareAST>(
        buildConcreteDeclare(*dPtr, concreteName, declCtx,
                             /*injectConstParams=*/true)));
    evalHelper_.processTopDeclare(*evalOwnedDeclares_.back(), scratchOutUnit_);
    if (emitToOutUnit) {
      emittedConcreteDeclares_.insert(concreteName);
      size_t didx = outUnit_.declares.size();
      outUnit_.declares.push_back(std::move(outD));
      outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Declare, didx);
    }
  }

  if (emitToOutUnit && mPtr &&
      mPtr->genericParams.size() == primaryParams.size()) {
    emitSpecializedModuleBody(*mPtr, dPtr, concreteName, declCtx);
  }
}

// @req NSX-8.9-002
// @req NSX-8.9-003
// @req NSX-8.9-005
std::string Edition11Monomorphizer::resolveModuleOrDeclareSpecialize(
    const std::string &name, const std::vector<GenericArgAST> &args,
    const SourceLoc &loc, const SubstContext11 &ctx, bool emitToOutUnit) {
  auto dit = declareDefs_.find(name);
  auto mit = moduleDefs_.find(name);
  if (dit == declareDefs_.end() && mit == moduleDefs_.end())
    return name;

  const DeclareAST *dPtr = (dit != declareDefs_.end()) ? dit->second : nullptr;
  const ModuleAST *mPtr = (mit != moduleDefs_.end()) ? mit->second : nullptr;
  const auto &primaryParams =
      dPtr ? dPtr->genericParams : mPtr->genericParams;
  const auto *fallbackParams =
      (dPtr && mPtr) ? &mPtr->genericParams : nullptr;

  if (primaryParams.empty())
    return handleNonGenericModuleOrDeclareRef(name, args, loc, dPtr, mPtr);

  addReq("NSX-8.9-003");
  SubstContext11 declCtx;
  std::string tupleKey;
  if (!bindGenericParams(
          {&name, &primaryParams, &args, &ctx, loc, fallbackParams}, declCtx,
          tupleKey)) {
    return {};
  }
  std::string specKey = "mod:" + name + ":" + tupleKey;
  if (auto it = specNames_.find(specKey); it != specNames_.end())
    return it->second;
  if (!pushActiveSpec(specKey, name, loc))
    return {};

  std::string concreteName =
      mangleNsl11Ident(name, tupleKey, &usedGlobalNames_);
  specNames_[specKey] = concreteName;
  materializeSpecializedDeclareAndModule(dPtr, mPtr, primaryParams,
                                         concreteName, declCtx, emitToOutUnit);
  popActiveSpec(specKey);
  return concreteName;
}

bool Edition11Monomorphizer::instantiateProtocolForConformance(
    const std::string &protoName, const std::vector<GenericArgAST> &args,
    const SourceLoc &loc, const SubstContext11 &ctx,
    std::string &protoEvalNameOut) {
  auto dit = declareDefs_.find(protoName);
  if (dit == declareDefs_.end()) {
    addReq("NSX-8.9-006");
    diag_.error("E4035", "sema", loc,
                "unknown protocol declare '" + protoName + "'", "NSX-8.9-006");
    return false;
  }
  const DeclareAST &protoD = *dit->second;
  if (protoD.genericParams.empty()) {
    if (!args.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", loc,
                  "protocol '" + protoName +
                      "' is not generic and does not accept generic arguments",
                  "NSX-8.9-002");
      return false;
    }
    if (evalHelper_.declares().count(protoName) == 0) {
      SubstContext11 rootCtx = makeRootContext();
      evalOwnedDeclares_.push_back(std::make_unique<DeclareAST>(
          buildConcreteDeclare(protoD, protoName, rootCtx, false)));
      evalHelper_.processTopDeclare(*evalOwnedDeclares_.back(),
                                    scratchOutUnit_);
    }
    protoEvalNameOut = protoName;
    return true;
  }
  SubstContext11 protoCtx;
  std::string tupleKey;
  if (!bindGenericParams(
          {&protoName, &protoD.genericParams, &args, &ctx, loc}, protoCtx,
          tupleKey)) {
    return false;
  }
  std::string specKey = "protoeval:" + protoName + ":" + tupleKey;
  if (auto it = specNames_.find(specKey); it != specNames_.end()) {
    protoEvalNameOut = it->second;
    return true;
  }
  std::string evalName =
      mangleNsl11Ident(protoName, "pe_" + tupleKey, &usedGlobalNames_);
  specNames_[specKey] = evalName;
  evalOwnedDeclares_.push_back(std::make_unique<DeclareAST>(
      buildConcreteDeclare(protoD, evalName, protoCtx, true)));
  evalHelper_.processTopDeclare(*evalOwnedDeclares_.back(), scratchOutUnit_);
  protoEvalNameOut = std::move(evalName);
  return true;
}

bool Edition11Monomorphizer::checkProtocolPortsConform(
    const DeclareInfo11 &actualInfo, const DeclareInfo11 &protoInfo,
    std::string &reasonOut) const {
  for (const auto &pname : protoInfo.scalarPorts) {
    if (actualInfo.scalarPorts.count(pname) == 0) {
      reasonOut = "missing scalar I/O port '" + pname + "'";
      return false;
    }
    if (actualInfo.portDirs.at(pname) != protoInfo.portDirs.at(pname)) {
      reasonOut = "direction mismatch on port '" + pname + "'";
      return false;
    }
    if (!sameConcreteSigType11(actualInfo.ports.at(pname),
                               protoInfo.ports.at(pname))) {
      reasonOut = "type or bitwidth mismatch on port '" + pname + "'";
      return false;
    }
  }
  for (const auto &[aname, pArr] : protoInfo.portArrays) {
    auto ait = actualInfo.portArrays.find(aname);
    if (ait == actualInfo.portArrays.end()) {
      reasonOut = "missing array I/O port '" + aname + "'";
      return false;
    }
    if (actualInfo.portDirs.at(aname) != protoInfo.portDirs.at(aname) ||
        ait->second.count != pArr.count ||
        !sameConcreteSigType11(ait->second.elemType, pArr.elemType)) {
      reasonOut =
          "direction, element type, or array length mismatch on port '" +
          aname + "'";
      return false;
    }
  }
  return true;
}

bool Edition11Monomorphizer::checkProtocolCtrlPortsConform(
    const DeclareInfo11 &actualInfo, const DeclareInfo11 &protoInfo,
    std::string &reasonOut) const {
  for (const auto &cname : protoInfo.scalarCtrlPorts) {
    if (actualInfo.scalarCtrlPorts.count(cname) == 0) {
      reasonOut = "missing control port '" + cname + "'";
      return false;
    }
    if (actualInfo.ctrlKinds.at(cname) != protoInfo.ctrlKinds.at(cname) ||
        actualInfo.ctrlParams.at(cname) != protoInfo.ctrlParams.at(cname) ||
        lookupStrMapOrEmpty11(actualInfo.ctrlReturn, cname) !=
            lookupStrMapOrEmpty11(protoInfo.ctrlReturn, cname)) {
      reasonOut = "signature mismatch on control port '" + cname + "'";
      return false;
    }
  }
  for (const auto &[caname, pCai] : protoInfo.ctrlArrays) {
    auto cait = actualInfo.ctrlArrays.find(caname);
    if (cait == actualInfo.ctrlArrays.end()) {
      reasonOut = "missing control port array '" + caname + "'";
      return false;
    }
    if (actualInfo.ctrlKinds.at(caname) != protoInfo.ctrlKinds.at(caname) ||
        cait->second.count != pCai.count ||
        cait->second.baseParamNames != pCai.baseParamNames ||
        cait->second.baseReturnName != pCai.baseReturnName) {
      reasonOut = "signature or array length mismatch on control port '" +
                  caname + "'";
      return false;
    }
  }
  return true;
}

// @req NSX-8.9-006
bool Edition11Monomorphizer::checkProtocolConformance(
    const std::string &actualModName, const std::string &protoDeclName,
    const std::string &protoDisplayName, const SourceLoc &loc) {
  addReq("NSX-8.9-006");
  auto expIt = explicitProtoMap_.find(actualModName);
  if (expIt != explicitProtoMap_.end() &&
      expIt->second.count(protoDeclName) > 0) {
    return true;
  }
  auto ait = evalHelper_.declares().find(actualModName);
  auto pit = evalHelper_.declares().find(protoDeclName);
  if (ait == evalHelper_.declares().end() ||
      pit == evalHelper_.declares().end()) {
    diag_.error("E4037", "sema", loc,
                "module '" + actualModName +
                    "' has no interface declaration matching protocol '" +
                    protoDisplayName + "'",
                "NSX-8.9-006");
    return false;
  }
  std::string reason;
  if (!checkProtocolPortsConform(ait->second, pit->second, reason) ||
      !checkProtocolCtrlPortsConform(ait->second, pit->second, reason)) {
    diag_.error("E4037", "sema", loc,
                "module '" + actualModName +
                    "' does not conform to protocol '" + protoDisplayName +
                    "': " + reason,
                "NSX-8.9-006");
    return false;
  }
  return true;
}

// @req NSX-8.9-005
bool Edition11Monomorphizer::synthesizeProtoInheritedDeclare(
    const ModuleAST &m, const std::string &concreteModName,
    const SubstContext11 &modCtx) {
  addReq("NSX-8.9-005");
  if (declareDefs_.count(m.name) > 0)
    return false;
  auto pit = declareDefs_.find(m.protoName);
  if (pit == declareDefs_.end())
    return false;
  const DeclareAST &protoD = *pit->second;

  SubstContext11 protoCtx = makeRootContext();
  std::string tupleKey;
  if (protoD.genericParams.empty()) {
    if (!m.protoArgs.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", m.protoLoc,
                  "protocol '" + m.protoName +
                      "' is not generic and does not accept generic arguments",
                  "NSX-8.9-002");
      return false;
    }
  } else if (!bindGenericParams(
                 {&m.protoName, &protoD.genericParams, &m.protoArgs, &modCtx,
                  m.protoLoc},
                 protoCtx, tupleKey)) {
    return false;
  }

  std::string protoEvalName;
  if (!instantiateProtocolForConformance(m.protoName, m.protoArgs, m.protoLoc,
                                         modCtx, protoEvalName)) {
    return false;
  }

  DeclareAST synthD = buildConcreteDeclare(
      protoD, concreteModName, protoCtx, !protoD.genericParams.empty());
  synthD.loc = m.loc;
  synthD.endLoc = m.endLoc;
  synthD.isPub = m.isPub;
  synthD.isInterface = false;
  evalOwnedDeclares_.push_back(std::make_unique<DeclareAST>(buildConcreteDeclare(
      protoD, concreteModName, protoCtx, !protoD.genericParams.empty())));
  evalOwnedDeclares_.back()->loc = m.loc;
  evalOwnedDeclares_.back()->endLoc = m.endLoc;
  evalOwnedDeclares_.back()->isPub = m.isPub;
  evalOwnedDeclares_.back()->isInterface = false;
  evalHelper_.processTopDeclare(*evalOwnedDeclares_.back(), scratchOutUnit_);
  explicitProtoMap_[concreteModName].insert(protoEvalName);

  emittedConcreteDeclares_.insert(concreteModName);
  size_t didx = outUnit_.declares.size();
  outUnit_.declares.push_back(std::move(synthD));
  outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Declare, didx);
  return true;
}

EnumDefAST Edition11Monomorphizer::buildConcreteEnum(
    const EnumDefAST &ed, const std::string &concreteName,
    const SubstContext11 &ctx) {
  EnumDefAST out;
  out.name = concreteName;
  out.loc = ed.loc;
  out.isPub = ed.isPub;
  out.hasExplicitWidth = ed.hasExplicitWidth;
  out.widthLoc = ed.widthLoc;
  out.attrs = ed.attrs;
  out.hasParseError = ed.hasParseError;
  if (ed.widthExpr)
    out.widthExpr = transformExpr(ed.widthExpr.get(), ctx);
  for (const auto &v : ed.variants) {
    EnumVariantAST nv;
    nv.name = v.name;
    nv.loc = v.loc;
    nv.hasExplicitValue = v.hasExplicitValue;
    if (v.valueExpr)
      nv.valueExpr = transformExpr(v.valueExpr.get(), ctx);
    out.variants.push_back(std::move(nv));
  }
  return out;
}

StructMemberAST Edition11Monomorphizer::transformStructMember(
    const StructMemberAST &m, const SubstContext11 &ctx) {
  StructMemberAST nm;
  nm.name = m.name;
  nm.loc = m.loc;
  nm.typeLoc = m.typeLoc;
  nm.widthLoc = m.widthLoc;
  nm.arrayCountLoc = m.arrayCountLoc;
  if (m.arrayCountExpr)
    nm.arrayCountExpr = transformExpr(m.arrayCountExpr.get(), ctx);
  if (m.hasPrefixWidth) {
    nm.hasPrefixWidth = true;
    if (m.widthExpr)
      nm.widthExpr = transformExpr(m.widthExpr.get(), ctx);
    return nm;
  }
  if (!m.typeName.empty()) {
    ConcreteType11 ct;
    if (resolveValueTypeRef(m.typeName, m.typeGenericArgs, m.typeLoc, ctx,
                            ct)) {
      if (ct.isBits) {
        nm.hasPrefixWidth = true;
        nm.widthLoc = m.typeLoc;
        nm.widthExpr = Edition11Lowerer::makeUIntLitExpr(ct.bitWidth, m.typeLoc);
      } else {
        nm.typeName = ct.typeName;
      }
    }
    return nm;
  }
  if (m.widthExpr)
    nm.widthExpr = transformExpr(m.widthExpr.get(), ctx);
  return nm;
}

void Edition11Monomorphizer::transformStructBodyItems(
    const std::vector<StructBodyItemAST> &items, const SubstContext11 &ctx,
    bool pruneConstIf, std::vector<StructBodyItemAST> &out) {
  for (const auto &it : items) {
    if (!it.isConstIf || !it.constIf) {
      StructBodyItemAST nit;
      nit.isConstIf = false;
      nit.member = transformStructMember(it.member, ctx);
      out.push_back(std::move(nit));
      continue;
    }
    FeAPInt cv(256, 0);
    if (pruneConstIf && evalConstIntInCtx(it.constIf->cond.get(), ctx, cv)) {
      addReq("NSX-8.2-003");
      addReq("NSX-8.2-004");
      const auto &active =
          !cv.isZero() ? it.constIf->thenItems : it.constIf->elseItems;
      transformStructBodyItems(active, ctx, pruneConstIf, out);
      continue;
    }
    StructBodyItemAST nit;
    nit.isConstIf = true;
    nit.constIf = std::make_unique<ConstIfStructAST>();
    nit.constIf->loc = it.constIf->loc;
    nit.constIf->cond = transformExpr(it.constIf->cond.get(), ctx);
    transformStructBodyItems(it.constIf->thenItems, ctx, pruneConstIf,
                             nit.constIf->thenItems);
    transformStructBodyItems(it.constIf->elseItems, ctx, pruneConstIf,
                             nit.constIf->elseItems);
    out.push_back(std::move(nit));
  }
}

StructDefAST Edition11Monomorphizer::buildConcreteStruct(
    const StructDefAST &sd, const std::string &concreteName,
    const SubstContext11 &ctx) {
  StructDefAST out;
  out.name = concreteName;
  out.loc = sd.loc;
  out.isPub = sd.isPub;
  out.attrs = sd.attrs;
  out.poisonedNames = sd.poisonedNames;
  out.hasParseError = sd.hasParseError;
  bool isGeneric = !sd.genericParams.empty();
  if (sd.bodyItems.empty() && !sd.members.empty()) {
    for (const auto &m : sd.members)
      out.members.push_back(transformStructMember(m, ctx));
  } else {
    transformStructBodyItems(sd.bodyItems, ctx, isGeneric, out.bodyItems);
  }
  return out;
}

TypeSpec11AST Edition11Monomorphizer::transformTypeSpec(
    const TypeSpec11AST &ts, const SubstContext11 &ctx) {
  TypeSpec11AST out;
  out.isInteger = ts.isInteger;
  out.isBracketBits = ts.isBracketBits;
  out.loc = ts.loc;
  if (ts.isInteger)
    return out;
  if (ts.isBracketBits) {
    if (ts.widthExpr)
      out.widthExpr = transformExpr(ts.widthExpr.get(), ctx);
    return out;
  }
  if (!ts.typeName.empty()) {
    ConcreteType11 ct;
    if (resolveValueTypeRef(ts.typeName, ts.genericArgs, ts.loc, ctx, ct)) {
      if (ct.isBits) {
        out.isBracketBits = true;
        out.widthExpr = Edition11Lowerer::makeUIntLitExpr(ct.bitWidth, ts.loc);
      } else {
        out.typeName = ct.typeName;
      }
    }
  }
  return out;
}

ConstDeclAST Edition11Monomorphizer::transformConstDecl(
    const ConstDeclAST &cd, const SubstContext11 &ctx) {
  ConstDeclAST out;
  out.name = cd.name;
  out.loc = cd.loc;
  out.isPub = cd.isPub;
  out.isIntegerType = cd.isIntegerType;
  out.hasExplicitWidth = cd.hasExplicitWidth;
  out.typeLoc = cd.typeLoc;
  out.widthLoc = cd.widthLoc;
  out.attrs = cd.attrs;
  if (cd.widthExpr)
    out.widthExpr = transformExpr(cd.widthExpr.get(), ctx);
  if (!cd.typeName.empty()) {
    ConcreteType11 ct;
    if (resolveValueTypeRef(cd.typeName, cd.typeGenericArgs, cd.typeLoc, ctx,
                            ct)) {
      if (ct.isBits) {
        out.hasExplicitWidth = true;
        out.widthLoc = cd.typeLoc;
        out.widthExpr =
            Edition11Lowerer::makeUIntLitExpr(ct.bitWidth, cd.typeLoc);
      } else {
        out.typeName = ct.typeName;
      }
    }
  }
  if (cd.valueExpr)
    out.valueExpr = transformExpr(cd.valueExpr.get(), ctx);
  return out;
}

ConstFuncDefAST Edition11Monomorphizer::buildConcreteConstFunc(
    const ConstFuncDefAST &fn, const std::string &concreteName,
    const SubstContext11 &inCtx, bool injectConstParams) {
  SubstContext11 ctx = inCtx;
  ConstFuncDefAST out;
  out.name = concreteName;
  out.loc = fn.loc;
  out.isPub = fn.isPub;
  out.attrs = fn.attrs;
  out.hasParseError = fn.hasParseError;
  for (const auto &prm : fn.params) {
    ConstFuncParamAST np;
    np.name = prm.name;
    np.loc = prm.loc;
    np.type = transformTypeSpec(prm.type, ctx);
    out.params.push_back(std::move(np));
  }
  out.returnType = transformTypeSpec(fn.returnType, ctx);

  for (const auto &prm : fn.params)
    ctx.shadowedNames.insert(prm.name);

  if (injectConstParams) {
    for (const auto &gp : fn.genericParams) {
      if (gp.kind != GenericParamAST::Kind::ConstInt ||
          ctx.shadowedNames.count(gp.name) > 0) {
        continue;
      }
      auto st = std::make_unique<StmtAST>();
      st->kind = StmtAST::Kind::Decl;
      st->loc = gp.loc;
      st->declItem.kind = DeclItemAST::Kind::Const;
      st->declItem.constDecl = std::make_unique<ConstDeclAST>(
          makeSyntheticIntConstDecl11(gp.name, ctx.subst.at(gp.name).intVal,
                                      gp.loc));
      out.stmts.push_back(std::move(st));
    }
  }
  bool isGen = !fn.genericParams.empty();
  for (const auto &st : fn.stmts)
    transformStmtInto(st.get(), ctx, isGen, out.stmts);
  return out;
}

PortDeclAST Edition11Monomorphizer::transformPortDecl(
    const PortDeclAST &p, const SubstContext11 &ctx) {
  PortDeclAST out;
  out.dir = p.dir;
  out.typeLoc = p.typeLoc;
  out.hasPrefixWidth = p.hasPrefixWidth;
  out.prefixWidthLoc = p.prefixWidthLoc;
  if (p.prefixWidthExpr)
    out.prefixWidthExpr = transformExpr(p.prefixWidthExpr.get(), ctx);
  if (!p.typeName.empty()) {
    ConcreteType11 ct;
    if (resolveValueTypeRef(p.typeName, p.typeGenericArgs, p.typeLoc, ctx,
                            ct)) {
      if (ct.isBits) {
        out.hasPrefixWidth = true;
        out.prefixWidthLoc = p.typeLoc;
        out.prefixWidthExpr =
            Edition11Lowerer::makeUIntLitExpr(ct.bitWidth, p.typeLoc);
      } else {
        out.typeName = ct.typeName;
      }
    }
  }
  for (const auto &sig : p.signals) {
    out.signals.push_back(copySignalDeclMeta11(
        sig, sig.widthExpr ? transformExpr(sig.widthExpr.get(), ctx) : nullptr,
        sig.arrayCountExpr ? transformExpr(sig.arrayCountExpr.get(), ctx)
                           : nullptr));
  }
  return out;
}

ControlPortDeclAST Edition11Monomorphizer::transformControlPort(
    const ControlPortDeclAST &cp, const SubstContext11 &ctx) {
  ControlPortDeclAST out = cp;
  if (cp.arrayCountExpr) {
    auto te = transformExpr(cp.arrayCountExpr.get(), ctx);
    out.arrayCountExpr = std::shared_ptr<ExprAST>(std::move(te));
  }
  return out;
}

ParamDeclAST Edition11Monomorphizer::transformParamDecl(
    const ParamDeclAST &pr, const SubstContext11 &ctx) {
  ParamDeclAST out;
  out.isString = pr.isString;
  out.name = pr.name;
  out.loc = pr.loc;
  out.hasDefault = pr.hasDefault;
  out.defaultStr = pr.defaultStr;
  out.defaultLoc = pr.defaultLoc;
  if (pr.defaultIntExpr)
    out.defaultIntExpr = transformExpr(pr.defaultIntExpr.get(), ctx);
  return out;
}

void Edition11Monomorphizer::transformOneDeclareSimpleItem(
    const DeclareBodyItemAST &bi, SubstContext11 &ctx,
    std::vector<DeclareBodyItemAST> &out) {
  if (bi.kind == DeclareBodyItemAST::Kind::ConstFunc && bi.constFunc) {
    if (!bi.constFunc->genericParams.empty()) {
      ctx.localGenericFuncs[bi.constFunc->name] = bi.constFunc.get();
      return;
    }
    DeclareBodyItemAST nbi;
    nbi.kind = DeclareBodyItemAST::Kind::ConstFunc;
    nbi.constFunc = std::make_unique<ConstFuncDefAST>(
        buildConcreteConstFunc(*bi.constFunc, bi.constFunc->name, ctx,
                               /*injectConstParams=*/false));
    out.push_back(std::move(nbi));
    return;
  }
  DeclareBodyItemAST nbi;
  nbi.kind = bi.kind;
  if (bi.kind == DeclareBodyItemAST::Kind::Port) {
    nbi.port = transformPortDecl(bi.port, ctx);
  } else if (bi.kind == DeclareBodyItemAST::Kind::ControlPort) {
    for (const auto &cp : bi.controlPorts)
      nbi.controlPorts.push_back(transformControlPort(cp, ctx));
  } else if (bi.kind == DeclareBodyItemAST::Kind::Param) {
    for (const auto &pr : bi.params)
      nbi.params.push_back(transformParamDecl(pr, ctx));
  } else if (bi.kind == DeclareBodyItemAST::Kind::Const) {
    nbi.constDecl = transformConstDecl(bi.constDecl, ctx);
    ConstValue11 cv;
    if (evalHelper_.evalConstDecl(nbi.constDecl, ctx.consts, cv))
      ctx.consts[nbi.constDecl.name] = cv;
    ctx.shadowedNames.insert(nbi.constDecl.name);
  }
  out.push_back(std::move(nbi));
}

void Edition11Monomorphizer::transformDeclareItems(
    const std::vector<DeclareBodyItemAST> &items, SubstContext11 &ctx,
    bool pruneConstIf, std::vector<DeclareBodyItemAST> &out) {
  for (const auto &bi : items) {
    if (bi.kind != DeclareBodyItemAST::Kind::ConstIf || !bi.constIf) {
      transformOneDeclareSimpleItem(bi, ctx, out);
      continue;
    }
    FeAPInt cv(256, 0);
    if (pruneConstIf && evalConstIntInCtx(bi.constIf->cond.get(), ctx, cv)) {
      addReq("NSX-8.2-003");
      addReq("NSX-8.2-004");
      const auto &active =
          !cv.isZero() ? bi.constIf->thenItems : bi.constIf->elseItems;
      transformDeclareItems(active, ctx, pruneConstIf, out);
      continue;
    }
    DeclareBodyItemAST nbi;
    nbi.kind = DeclareBodyItemAST::Kind::ConstIf;
    nbi.constIf = std::make_unique<ConstIfDeclareAST>();
    nbi.constIf->loc = bi.constIf->loc;
    nbi.constIf->cond = transformExpr(bi.constIf->cond.get(), ctx);
    transformDeclareItems(bi.constIf->thenItems, ctx, pruneConstIf,
                          nbi.constIf->thenItems);
    transformDeclareItems(bi.constIf->elseItems, ctx, pruneConstIf,
                          nbi.constIf->elseItems);
    out.push_back(std::move(nbi));
  }
}

DeclareAST Edition11Monomorphizer::buildConcreteDeclare(
    const DeclareAST &d, const std::string &concreteName,
    const SubstContext11 &inCtx, bool injectConstParams) {
  SubstContext11 ctx = inCtx;
  std::vector<ConstFuncDefAST> localSpecs;
  ctx.emittedLocalFuncs = &localSpecs;

  DeclareAST out = copyDeclareHeader11(d, concreteName);

  if (injectConstParams) {
    for (const auto &gp : d.genericParams) {
      if (gp.kind != GenericParamAST::Kind::ConstInt)
        continue;
      DeclareBodyItemAST cbi;
      cbi.kind = DeclareBodyItemAST::Kind::Const;
      cbi.constDecl = makeSyntheticIntConstDecl11(
          gp.name, ctx.subst.at(gp.name).intVal, gp.loc);
      out.bodyItems.push_back(std::move(cbi));
    }
  }

  if (d.bodyItems.empty() &&
      (!d.ports.empty() || !d.controlPorts.empty() || !d.params.empty())) {
    for (const auto &pr : d.params)
      out.params.push_back(transformParamDecl(pr, ctx));
    for (const auto &p : d.ports)
      out.ports.push_back(transformPortDecl(p, ctx));
    for (const auto &cp : d.controlPorts)
      out.controlPorts.push_back(transformControlPort(cp, ctx));
  } else {
    transformDeclareItems(d.bodyItems, ctx, !d.genericParams.empty(),
                          out.bodyItems);
  }
  for (auto &lfn : localSpecs) {
    DeclareBodyItemAST fbi;
    fbi.kind = DeclareBodyItemAST::Kind::ConstFunc;
    fbi.constFunc = std::make_unique<ConstFuncDefAST>(std::move(lfn));
    out.bodyItems.push_back(std::move(fbi));
  }
  return out;
}

void Edition11Monomorphizer::transformRegOrVarList(
    const std::vector<RegDeclAST> &src, SubstContext11 &ctx,
    std::vector<RegDeclAST> &dst) {
  for (const auto &r : src) {
    ctx.shadowedNames.insert(r.sig.name);
    RegDeclAST nr;
    nr.sig = copySignalDeclMeta11(
        r.sig,
        r.sig.widthExpr ? transformExpr(r.sig.widthExpr.get(), ctx) : nullptr,
        r.sig.arrayCountExpr ? transformExpr(r.sig.arrayCountExpr.get(), ctx)
                             : nullptr);
    nr.hasInit = r.hasInit;
    nr.hasMemberInitList = r.hasMemberInitList;
    nr.initLoc = r.initLoc;
    if (r.initExpr)
      nr.initExpr = transformExpr(r.initExpr.get(), ctx);
    for (const auto &iv : r.initVals)
      nr.initVals.push_back(transformExpr(iv.get(), ctx));
    dst.push_back(std::move(nr));
  }
}

void Edition11Monomorphizer::transformMemDeclList(
    const std::vector<MemDeclAST> &src, SubstContext11 &ctx,
    std::vector<MemDeclAST> &dst) {
  for (const auto &m : src) {
    ctx.shadowedNames.insert(m.name);
    MemDeclAST nm;
    nm.name = m.name;
    nm.loc = m.loc;
    nm.elemTypeLoc = m.elemTypeLoc;
    nm.hasPrefixWidth = m.hasPrefixWidth;
    nm.prefixWidthLoc = m.prefixWidthLoc;
    nm.depthLoc = m.depthLoc;
    nm.widthLoc = m.widthLoc;
    nm.hasInit = m.hasInit;
    nm.initLoc = m.initLoc;
    if (m.prefixWidthExpr)
      nm.prefixWidthExpr = transformExpr(m.prefixWidthExpr.get(), ctx);
    if (!m.elemTypeName.empty()) {
      ConcreteType11 ct;
      if (resolveValueTypeRef(m.elemTypeName, m.elemTypeGenericArgs,
                              m.elemTypeLoc, ctx, ct)) {
        if (ct.isBits) {
          nm.hasPrefixWidth = true;
          nm.prefixWidthLoc = m.elemTypeLoc;
          nm.prefixWidthExpr =
              Edition11Lowerer::makeUIntLitExpr(ct.bitWidth, m.elemTypeLoc);
        } else {
          nm.elemTypeName = ct.typeName;
        }
      }
    }
    if (m.depthExpr)
      nm.depthExpr = transformExpr(m.depthExpr.get(), ctx);
    if (m.widthExpr)
      nm.widthExpr = transformExpr(m.widthExpr.get(), ctx);
    for (const auto &iv : m.initVals)
      nm.initVals.push_back(transformExpr(iv.get(), ctx));
    dst.push_back(std::move(nm));
  }
}

void Edition11Monomorphizer::transformStructVarDecl(const StructVarDeclAST &sv,
                                                    SubstContext11 &ctx,
                                                    StructVarDeclAST &out) {
  out.typeLoc = sv.typeLoc;
  out.hasPrefixWidth = sv.hasPrefixWidth;
  out.prefixWidthLoc = sv.prefixWidthLoc;
  out.isReg = sv.isReg;
  out.isVariable = sv.isVariable;
  if (sv.prefixWidthExpr)
    out.prefixWidthExpr = transformExpr(sv.prefixWidthExpr.get(), ctx);
  if (!sv.structName.empty()) {
    ConcreteType11 ct;
    if (resolveValueTypeRef(sv.structName, sv.typeGenericArgs, sv.typeLoc, ctx,
                            ct)) {
      if (ct.isBits) {
        out.hasPrefixWidth = true;
        out.prefixWidthLoc = sv.typeLoc;
        out.prefixWidthExpr =
            Edition11Lowerer::makeUIntLitExpr(ct.bitWidth, sv.typeLoc);
      } else {
        out.structName = ct.typeName;
      }
    }
  }
  for (const auto &v : sv.vars) {
    ctx.shadowedNames.insert(v.name);
    StructVarItemAST nv;
    nv.name = v.name;
    nv.loc = v.loc;
    nv.countLoc = v.countLoc;
    nv.hasInit = v.hasInit;
    nv.hasMemberInitList = v.hasMemberInitList;
    nv.initLoc = v.initLoc;
    if (v.countExpr)
      nv.countExpr = transformExpr(v.countExpr.get(), ctx);
    if (v.initExpr)
      nv.initExpr = transformExpr(v.initExpr.get(), ctx);
    for (const auto &iv : v.initVals)
      nv.initVals.push_back(transformExpr(iv.get(), ctx));
    out.vars.push_back(std::move(nv));
  }
}

void Edition11Monomorphizer::transformSubmoduleDecl(const SubmodDeclAST &sm,
                                                    SubstContext11 &ctx,
                                                    SubmodDeclAST &out) {
  out.typeLoc = sm.typeLoc;
  auto sit = ctx.subst.find(sm.moduleName);
  if (ctx.shadowedNames.count(sm.moduleName) == 0 && sit != ctx.subst.end()) {
    if (sit->second.kind != GenericParamAST::Kind::ModuleProto) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", sm.typeLoc,
                  "'" + sm.moduleName +
                      "' is not a module protocol generic parameter",
                  "NSX-8.9-002");
    } else if (!sm.moduleGenericArgs.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", sm.typeLoc,
                  "cannot apply generic arguments to module parameter '" +
                      sm.moduleName + "'",
                  "NSX-8.9-002");
    } else {
      out.moduleName = sit->second.moduleName;
    }
  } else {
    out.moduleName = resolveModuleOrDeclareSpecialize(
        sm.moduleName, sm.moduleGenericArgs, sm.typeLoc, ctx,
        /*emitToOutUnit=*/true);
  }
  for (const auto &inst : sm.instances) {
    ctx.shadowedNames.insert(inst.name);
    SubmodInstItemAST ni;
    ni.name = inst.name;
    ni.loc = inst.loc;
    ni.countLoc = inst.countLoc;
    ni.hasParams = inst.hasParams;
    if (inst.countExpr)
      ni.countExpr = transformExpr(inst.countExpr.get(), ctx);
    for (const auto &pa : inst.params) {
      SubmodArgAST npa;
      npa.paramName = pa.paramName;
      npa.loc = pa.loc;
      npa.isString = pa.isString;
      npa.strVal = pa.strVal;
      if (pa.intExpr)
        npa.intExpr = transformExpr(pa.intExpr.get(), ctx);
      ni.params.push_back(std::move(npa));
    }
    out.instances.push_back(std::move(ni));
  }
}

void Edition11Monomorphizer::transformWireList(
    const std::vector<SignalDeclAST> &src, SubstContext11 &ctx,
    std::vector<SignalDeclAST> &dst) {
  for (const auto &w : src) {
    ctx.shadowedNames.insert(w.name);
    dst.push_back(copySignalDeclMeta11(
        w, w.widthExpr ? transformExpr(w.widthExpr.get(), ctx) : nullptr,
        w.arrayCountExpr ? transformExpr(w.arrayCountExpr.get(), ctx)
                         : nullptr));
  }
}

bool Edition11Monomorphizer::transformDeclItem(const DeclItemAST &di,
                                               SubstContext11 &ctx,
                                               DeclItemAST &out) {
  out.kind = di.kind;
  switch (di.kind) {
  case DeclItemAST::Kind::Wire:
  case DeclItemAST::Kind::Variable:
    transformWireList(di.wires, ctx, out.wires);
    return true;
  case DeclItemAST::Kind::Reg:
    transformRegOrVarList(di.regs, ctx, out.regs);
    return true;
  case DeclItemAST::Kind::Mem:
    transformMemDeclList(di.mems, ctx, out.mems);
    return true;
  case DeclItemAST::Kind::FuncSelf:
    for (const auto &fs : di.funcSelfs) {
      ctx.shadowedNames.insert(fs.name);
      out.funcSelfs.push_back(transformControlPort(fs, ctx));
    }
    return true;
  case DeclItemAST::Kind::StructVar:
    transformStructVarDecl(di.structVar, ctx, out.structVar);
    return true;
  case DeclItemAST::Kind::Submodule:
    transformSubmoduleDecl(di.submodule, ctx, out.submodule);
    return true;
  case DeclItemAST::Kind::ProcName:
    for (const auto &p : di.procDecls) {
      ctx.shadowedNames.insert(p.name);
      out.procDecls.push_back(transformControlPort(p, ctx));
    }
    return true;
  case DeclItemAST::Kind::StateName:
  case DeclItemAST::Kind::FirstState:
  case DeclItemAST::Kind::LabelName:
  case DeclItemAST::Kind::Integer:
    for (const auto &nd : di.nameDecls) {
      ctx.shadowedNames.insert(nd.name);
      out.nameDecls.push_back(copySignalDeclMeta11(
          nd, nd.widthExpr ? transformExpr(nd.widthExpr.get(), ctx) : nullptr));
    }
    return true;
  case DeclItemAST::Kind::Const:
    if (di.constDecl) {
      out.constDecl = std::make_unique<ConstDeclAST>(
          transformConstDecl(*di.constDecl, ctx));
      ConstValue11 cv;
      if (evalHelper_.evalConstDecl(*out.constDecl, ctx.consts, cv))
        ctx.consts[out.constDecl->name] = cv;
      ctx.shadowedNames.insert(out.constDecl->name);
    }
    return true;
  case DeclItemAST::Kind::ConstFunc:
    if (di.constFunc) {
      if (!di.constFunc->genericParams.empty()) {
        ctx.localGenericFuncs[di.constFunc->name] = di.constFunc.get();
        return false;
      }
      out.constFunc = std::make_unique<ConstFuncDefAST>(
          buildConcreteConstFunc(*di.constFunc, di.constFunc->name, ctx,
                                 /*injectConstParams=*/false));
      ctx.shadowedNames.insert(di.constFunc->name);
    }
    return true;
  }
  return true;
}

void Edition11Monomorphizer::transformConstIfStmtInto(
    const StmtAST *st, SubstContext11 &ctx, bool isGenericContext,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  FeAPInt cv(256, 0);
  if ((isGenericContext || stmtContainsGenericArgs11(st)) &&
      evalConstIntInCtx(st->cond.get(), ctx, cv)) {
    addReq("NSX-8.2-003");
    addReq("NSX-8.2-004");
    const auto &active = !cv.isZero() ? st->stmts : st->elseStmts;
    for (const auto &ch : active)
      transformStmtInto(ch.get(), ctx, isGenericContext, out);
    return;
  }
  auto ns = std::make_unique<StmtAST>();
  ns->kind = StmtAST::Kind::ConstIf;
  ns->loc = st->loc;
  ns->constIfHasElse = st->constIfHasElse;
  ns->cond = transformExpr(st->cond.get(), ctx);
  for (const auto &ch : st->stmts)
    transformStmtInto(ch.get(), ctx, isGenericContext, ns->stmts);
  for (const auto &ech : st->elseStmts)
    transformStmtInto(ech.get(), ctx, isGenericContext, ns->elseStmts);
  out.push_back(std::move(ns));
}

void Edition11Monomorphizer::transformConstForStmtInto(
    const StmtAST *st, SubstContext11 &ctx, bool isGenericContext,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  bool bodyHasGen = std::any_of(
      st->stmts.begin(), st->stmts.end(),
      [](const auto &ch) { return stmtContainsGenericArgs11(ch.get()); });
  FeAPInt lo(256, 0);
  FeAPInt hi(256, 0);
  if (bodyHasGen && evalConstIntInCtx(st->lhsExpr.get(), ctx, lo) &&
      evalConstIntInCtx(st->rhs.get(), ctx, hi)) {
    addReq("NSX-8.2-005");
    addReq("NSX-8.2-006");
    std::vector<std::unique_ptr<StmtAST>> unrolled;
    for (FeAPInt cur = lo;
         st->constForInclusive ? cur.sle(hi) : cur.slt(hi);
         cur = cur + FeAPInt(256, 1)) {
      SubstContext11 iterCtx = ctx;
      BoundGenericParam11 bp;
      bp.kind = GenericParamAST::Kind::ConstInt;
      bp.intVal = cur;
      iterCtx.subst[st->lhsName] = bp;
      ConstValue11 cv;
      cv.intVal = cur;
      cv.isLoopVar = true;
      iterCtx.consts[st->lhsName] = cv;
      iterCtx.shadowedNames.erase(st->lhsName);
      for (const auto &ch : st->stmts)
        transformStmtInto(ch.get(), iterCtx, isGenericContext, unrolled);
    }
    bool hasTopItems = std::any_of(
        unrolled.begin(), unrolled.end(), [](const auto &us) {
          return us && (us->kind == StmtAST::Kind::Decl ||
                        us->kind == StmtAST::Kind::FuncBody ||
                        us->kind == StmtAST::Kind::ProcBody ||
                        us->kind == StmtAST::Kind::StateBody);
        });
    if (hasTopItems || unrolled.empty()) {
      for (auto &us : unrolled)
        out.push_back(std::move(us));
    } else {
      auto blk = std::make_unique<StmtAST>();
      blk->kind = StmtAST::Kind::Block;
      blk->loc = st->loc;
      blk->stmts = std::move(unrolled);
      out.push_back(std::move(blk));
    }
    return;
  }

  auto ns = std::make_unique<StmtAST>();
  ns->kind = StmtAST::Kind::ConstFor;
  ns->loc = st->loc;
  ns->lhsName = st->lhsName;
  ns->lhsLoc = st->lhsLoc;
  ns->constForInclusive = st->constForInclusive;
  ns->lhsExpr = transformExpr(st->lhsExpr.get(), ctx);
  ns->rhs = transformExpr(st->rhs.get(), ctx);
  SubstContext11 bodyCtx = ctx;
  bodyCtx.shadowedNames.insert(st->lhsName);
  for (const auto &ch : st->stmts)
    transformStmtInto(ch.get(), bodyCtx, isGenericContext, ns->stmts);
  out.push_back(std::move(ns));
}

std::unique_ptr<StmtAST> Edition11Monomorphizer::transformSingleStmt(
    const StmtAST *st, SubstContext11 &ctx, bool isGenericContext) {
  if (!st)
    return nullptr;
  std::vector<std::unique_ptr<StmtAST>> tmp;
  transformStmtInto(st, ctx, isGenericContext, tmp);
  if (tmp.empty()) {
    auto empty = std::make_unique<StmtAST>();
    empty->kind = StmtAST::Kind::Block;
    empty->loc = st->loc;
    return empty;
  }
  if (tmp.size() == 1)
    return std::move(tmp.front());
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = st->loc;
  blk->stmts = std::move(tmp);
  return blk;
}

void Edition11Monomorphizer::transformStmtExprFields(
    const StmtAST *st, const SubstContext11 &ctx, StmtAST &ns) {
  if (st->lhsExpr)
    ns.lhsExpr = transformExpr(st->lhsExpr.get(), ctx);
  if (st->lhsIndex)
    ns.lhsIndex = transformExpr(st->lhsIndex.get(), ctx);
  if (st->rhs)
    ns.rhs = transformExpr(st->rhs.get(), ctx);
  if (st->cond)
    ns.cond = transformExpr(st->cond.get(), ctx);
  if (st->funcInstIndexExpr)
    ns.funcInstIndexExpr = transformExpr(st->funcInstIndexExpr.get(), ctx);
  if (st->funcPortIndexExpr)
    ns.funcPortIndexExpr = transformExpr(st->funcPortIndexExpr.get(), ctx);
  if (st->incDecExpr)
    ns.incDecExpr = transformExpr(st->incDecExpr.get(), ctx);
  if (st->callExpr)
    ns.callExpr = transformExpr(st->callExpr.get(), ctx);
  for (const auto &ut : st->lhsUnpackTargets)
    ns.lhsUnpackTargets.push_back(transformExpr(ut.get(), ctx));
  for (const auto &sa : st->simArgs)
    ns.simArgs.push_back(transformExpr(sa.get(), ctx));
  for (const auto &mt : st->matchTargets)
    ns.matchTargets.push_back(transformExpr(mt.get(), ctx));
  for (const auto &fi : st->forInits) {
    ForInitItemAST nfi;
    nfi.isAssign = fi.isAssign;
    nfi.name = fi.name;
    nfi.loc = fi.loc;
    if (fi.expr)
      nfi.expr = transformExpr(fi.expr.get(), ctx);
    ns.forInits.push_back(std::move(nfi));
  }
}

void Edition11Monomorphizer::transformStmtChildStmts(
    const StmtAST *st, SubstContext11 &ctx, bool isGenericContext,
    StmtAST &ns) {
  if (st->forUpdateStmt) {
    ns.forUpdateStmt =
        transformSingleStmt(st->forUpdateStmt.get(), ctx, isGenericContext);
  }
  if (st->thenBranch) {
    ns.thenBranch =
        transformSingleStmt(st->thenBranch.get(), ctx, isGenericContext);
  }
  if (st->elseBranch) {
    ns.elseBranch =
        transformSingleStmt(st->elseBranch.get(), ctx, isGenericContext);
  }
  for (const auto &br : st->branches) {
    GuardedBranchAST nbr;
    nbr.loc = br.loc;
    nbr.cond = transformExpr(br.cond.get(), ctx);
    nbr.body = transformSingleStmt(br.body.get(), ctx, isGenericContext);
    ns.branches.push_back(std::move(nbr));
  }
  for (const auto &arm : st->matchArms) {
    MatchStmtArmAST narm;
    narm.loc = arm.loc;
    narm.pattern = transformPattern(arm.pattern.get(), ctx);
    narm.body = transformSingleStmt(arm.body.get(), ctx, isGenericContext);
    ns.matchArms.push_back(std::move(narm));
  }
  SubstContext11 subCtx = ctx;
  SubstContext11 &activeCtx =
      (st->kind == StmtAST::Kind::Block || st->kind == StmtAST::Kind::Seq)
          ? subCtx
          : ctx;
  for (const auto &ch : st->stmts)
    transformStmtInto(ch.get(), activeCtx, isGenericContext, ns.stmts);
  for (const auto &ech : st->elseStmts)
    transformStmtInto(ech.get(), activeCtx, isGenericContext, ns.elseStmts);
}

void Edition11Monomorphizer::transformStmtInto(
    const StmtAST *st, SubstContext11 &ctx, bool isGenericContext,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (!st)
    return;
  if (st->kind == StmtAST::Kind::ConstIf) {
    transformConstIfStmtInto(st, ctx, isGenericContext, out);
    return;
  }
  if (st->kind == StmtAST::Kind::ConstFor) {
    transformConstForStmtInto(st, ctx, isGenericContext, out);
    return;
  }
  auto ns = makeStmtShell11(*st);

  if (st->kind == StmtAST::Kind::Decl) {
    if (!transformDeclItem(st->declItem, ctx, ns->declItem))
      return;
    out.push_back(std::move(ns));
    return;
  }
  transformStmtExprFields(st, ctx, *ns);
  transformStmtChildStmts(st, ctx, isGenericContext, *ns);
  out.push_back(std::move(ns));
}

void Edition11Monomorphizer::collectInheritedLocalGenericFuncs(
    const ModuleAST &m, SubstContext11 &ctx) const {
  const std::string &declName = m.protoName.empty() ? m.name : m.protoName;
  auto dit = declareDefs_.find(declName);
  if (dit == declareDefs_.end())
    return;
  for (const auto &bi : dit->second->bodyItems) {
    if (bi.kind == DeclareBodyItemAST::Kind::ConstFunc && bi.constFunc &&
        !bi.constFunc->genericParams.empty()) {
      ctx.localGenericFuncs[bi.constFunc->name] = bi.constFunc.get();
    }
  }
}

ModuleAST Edition11Monomorphizer::buildConcreteModule(
    const ModuleAST &m, const std::string &concreteName,
    const SubstContext11 &inCtx, bool injectConstParams) {
  SubstContext11 ctx = inCtx;
  std::vector<ConstFuncDefAST> localSpecs;
  ctx.emittedLocalFuncs = &localSpecs;
  collectInheritedLocalGenericFuncs(m, ctx);

  ModuleAST out;
  out.name = concreteName;
  out.loc = m.loc;
  out.endLoc = m.endLoc;
  out.isPub = m.isPub;
  out.attrs = m.attrs;
  out.poisonedNames = m.poisonedNames;
  out.hasParseError = m.hasParseError;
  out.hasCloseBrace = m.hasCloseBrace;
  out.isEdition11 = m.isEdition11;

  auto regDeclIt = evalHelper_.declares().find(concreteName);
  if (injectConstParams) {
    for (const auto &gp : m.genericParams) {
      if (gp.kind != GenericParamAST::Kind::ConstInt)
        continue;
      if (regDeclIt != evalHelper_.declares().end() &&
          regDeclIt->second.consts.count(gp.name) > 0) {
        continue;
      }
      auto cst = std::make_unique<StmtAST>();
      cst->kind = StmtAST::Kind::Decl;
      cst->loc = gp.loc;
      cst->declItem.kind = DeclItemAST::Kind::Const;
      cst->declItem.constDecl = std::make_unique<ConstDeclAST>(
          makeSyntheticIntConstDecl11(gp.name, ctx.subst.at(gp.name).intVal,
                                      gp.loc));
      out.stmts.push_back(std::move(cst));
    }
  }

  std::vector<std::unique_ptr<StmtAST>> bodyStmts;
  bool isGen = !m.genericParams.empty();
  for (const auto &st : m.stmts)
    transformStmtInto(st.get(), ctx, isGen, bodyStmts);

  for (auto &lfn : localSpecs) {
    auto fst = std::make_unique<StmtAST>();
    fst->kind = StmtAST::Kind::Decl;
    fst->loc = lfn.loc;
    fst->declItem.kind = DeclItemAST::Kind::ConstFunc;
    fst->declItem.constFunc =
        std::make_unique<ConstFuncDefAST>(std::move(lfn));
    out.stmts.push_back(std::move(fst));
  }
  for (auto &bs : bodyStmts)
    out.stmts.push_back(std::move(bs));
  return out;
}

std::unique_ptr<PatternAST>
Edition11Monomorphizer::transformPattern(const PatternAST *pat,
                                         const SubstContext11 &ctx) {
  if (!pat)
    return nullptr;
  auto np = std::make_unique<PatternAST>();
  np->kind = pat->kind;
  np->loc = pat->loc;
  np->typeName = pat->typeName;
  np->variantName = pat->variantName;
  if (pat->kind == PatternAST::Kind::EnumVariant) {
    ConcreteType11 ct;
    if (resolveValueTypeRef(pat->typeName, pat->typeGenericArgs, pat->loc, ctx,
                            ct) &&
        !ct.isBits) {
      np->typeName = ct.typeName;
    }
  }
  if (pat->litExpr)
    np->litExpr = transformExpr(pat->litExpr.get(), ctx);
  if (pat->rangeLo)
    np->rangeLo = transformPattern(pat->rangeLo.get(), ctx);
  if (pat->rangeHi)
    np->rangeHi = transformPattern(pat->rangeHi.get(), ctx);
  for (const auto &it : pat->items)
    np->items.push_back(transformPattern(it.get(), ctx));
  return np;
}

std::unique_ptr<ExprAST>
Edition11Monomorphizer::transformPathRefExpr(const ExprAST *e,
                                             const SubstContext11 &ctx) {
  auto ne = std::make_unique<ExprAST>();
  ne->kind = ExprAST::Kind::PathRef;
  ne->loc = e->loc;
  ne->parenthesized = e->parenthesized;
  ne->name = e->name;
  ne->memberName = e->memberName;
  ConcreteType11 ct;
  if (resolveValueTypeRef(e->name, e->genericArgs, e->loc, ctx, ct)) {
    if (ct.isBits) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", e->loc,
                  "cannot access enum variant '::" + e->memberName +
                      "' on bit-vector type",
                  "NSX-8.9-002");
    } else {
      ne->name = ct.typeName;
    }
  }
  return ne;
}

std::unique_ptr<ExprAST>
Edition11Monomorphizer::transformStructLitExpr(const ExprAST *e,
                                               const SubstContext11 &ctx) {
  auto ne = std::make_unique<ExprAST>();
  ne->kind = ExprAST::Kind::StructLit;
  ne->loc = e->loc;
  ne->parenthesized = e->parenthesized;
  ne->name = e->name;
  ConcreteType11 ct;
  if (resolveValueTypeRef(e->name, e->genericArgs, e->loc, ctx, ct)) {
    if (ct.isBits) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", e->loc,
                  "cannot construct struct literal from bit-vector type",
                  "NSX-8.9-002");
    } else {
      ne->name = ct.typeName;
    }
  }
  for (const auto &ca : e->callArgs) {
    CallArgAST nca;
    nca.paramName = ca.paramName;
    nca.loc = ca.loc;
    nca.expr = transformExpr(ca.expr.get(), ctx);
    ne->callArgs.push_back(std::move(nca));
  }
  return ne;
}

std::unique_ptr<ExprAST>
Edition11Monomorphizer::transformCallExpr(const ExprAST *e,
                                          const SubstContext11 &ctx) {
  auto ne = std::make_unique<ExprAST>();
  ne->kind = ExprAST::Kind::Call;
  ne->loc = e->loc;
  ne->parenthesized = e->parenthesized;
  if (e->callee && e->callee->kind == ExprAST::Kind::Ident) {
    const std::string &fnName = e->callee->name;
    const auto &gargs = e->callee->genericArgs;
    auto lfit = ctx.localGenericFuncs.find(fnName);
    if (lfit != ctx.localGenericFuncs.end()) {
      std::string cname = resolveConstFuncSpecialize(
          *lfit->second, gargs, e->callee->loc, ctx, /*emitLocalToCtx=*/true);
      ne->callee = Edition11Lowerer::makeIdentExpr(
          cname.empty() ? fnName : cname, e->callee->loc);
    } else if (auto tfit = funcDefs_.find(fnName); tfit != funcDefs_.end()) {
      std::string cname = resolveConstFuncSpecialize(
          *tfit->second, gargs, e->callee->loc, ctx, /*emitLocalToCtx=*/false);
      ne->callee = Edition11Lowerer::makeIdentExpr(
          cname.empty() ? fnName : cname, e->callee->loc);
    } else if (!gargs.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", e->callee->loc,
                  "'" + fnName +
                      "' is not a generic 'const func' and cannot be called "
                      "with '::<...>'",
                  "NSX-8.9-002");
      ne->callee = Edition11Lowerer::makeIdentExpr(fnName, e->callee->loc);
    } else {
      ne->callee = transformExpr(e->callee.get(), ctx);
    }
  } else if (e->callee) {
    ne->callee = transformExpr(e->callee.get(), ctx);
  }
  for (const auto &ca : e->callArgs) {
    CallArgAST nca;
    nca.paramName = ca.paramName;
    nca.loc = ca.loc;
    nca.expr = transformExpr(ca.expr.get(), ctx);
    ne->callArgs.push_back(std::move(nca));
  }
  return ne;
}

bool Edition11Monomorphizer::tryResolveIdentTypeTargetExpr(
    const ExprAST *tExpr, const SubstContext11 &ctx, bool &isBitsOut,
    std::unique_ptr<ExprAST> &resolvedOut) {
  isBitsOut = false;
  if (!tExpr || tExpr->kind != ExprAST::Kind::Ident)
    return false;
  bool isKnownType =
      !tExpr->genericArgs.empty() || enumDefs_.count(tExpr->name) > 0 ||
      structDefs_.count(tExpr->name) > 0 ||
      (ctx.shadowedNames.count(tExpr->name) == 0 &&
       ctx.subst.count(tExpr->name) > 0 &&
       ctx.subst.at(tExpr->name).kind == GenericParamAST::Kind::Type);
  if (!isKnownType)
    return false;
  ConcreteType11 ct;
  if (!resolveValueTypeRef(tExpr->name, tExpr->genericArgs, tExpr->loc, ctx,
                           ct)) {
    resolvedOut = Edition11Lowerer::makeIdentExpr(tExpr->name, tExpr->loc);
    return true;
  }
  if (ct.isBits) {
    isBitsOut = true;
    resolvedOut = Edition11Lowerer::makeUIntLitExpr(ct.bitWidth, tExpr->loc);
  } else {
    resolvedOut = Edition11Lowerer::makeIdentExpr(ct.typeName, tExpr->loc);
  }
  return true;
}

std::unique_ptr<ExprAST>
Edition11Monomorphizer::transformWidthCastExpr(const ExprAST *e,
                                               const SubstContext11 &ctx) {
  auto ne = std::make_unique<ExprAST>();
  ne->kind = ExprAST::Kind::WidthCast;
  ne->loc = e->loc;
  ne->parenthesized = e->parenthesized;
  ne->castWidth = e->castWidth;
  ne->isSignedCast = e->isSignedCast;
  ne->isBracketWidthCast = e->isBracketWidthCast;
  if (e->children.size() == 2 && !e->isBracketWidthCast) {
    bool isBits = false;
    std::unique_ptr<ExprAST> target;
    if (tryResolveIdentTypeTargetExpr(e->children[0].get(), ctx, isBits,
                                      target)) {
      if (isBits)
        ne->isBracketWidthCast = true;
      ne->children.push_back(std::move(target));
      ne->children.push_back(transformExpr(e->children[1].get(), ctx));
      return ne;
    }
  }
  for (const auto &ch : e->children)
    ne->children.push_back(transformExpr(ch.get(), ctx));
  return ne;
}

std::unique_ptr<ExprAST>
Edition11Monomorphizer::transformWidthOfExpr(const ExprAST *e,
                                             const SubstContext11 &ctx) {
  auto ne = std::make_unique<ExprAST>();
  ne->kind = ExprAST::Kind::WidthOf;
  ne->loc = e->loc;
  ne->parenthesized = e->parenthesized;
  ne->name = e->name;
  ne->isBracketWidthCast = e->isBracketWidthCast;
  if (!e->isBracketWidthCast && e->children.size() == 1) {
    bool isBits = false;
    std::unique_ptr<ExprAST> target;
    if (tryResolveIdentTypeTargetExpr(e->children[0].get(), ctx, isBits,
                                      target)) {
      if (isBits)
        ne->isBracketWidthCast = true;
      ne->children.push_back(std::move(target));
      return ne;
    }
  }
  for (const auto &ch : e->children)
    ne->children.push_back(transformExpr(ch.get(), ctx));
  return ne;
}

std::unique_ptr<ExprAST>
Edition11Monomorphizer::transformExpr(const ExprAST *e,
                                      const SubstContext11 &ctx) {
  if (!e)
    return nullptr;
  switch (e->kind) {
  case ExprAST::Kind::Ident: {
    if (!e->genericArgs.empty()) {
      addReq("NSX-8.9-002");
      diag_.error("E4035", "sema", e->loc,
                  "turbofish '" + e->name +
                      "::<...>' must be followed by '(...)', '{...}', "
                      "'::Variant', or '\\'(...)'",
                  "NSX-8.9-002");
      return Edition11Lowerer::makeIdentExpr(e->name, e->loc);
    }
    if (ctx.shadowedNames.count(e->name) == 0) {
      auto sit = ctx.subst.find(e->name);
      if (sit != ctx.subst.end()) {
        if (sit->second.kind == GenericParamAST::Kind::ConstInt)
          return Edition11Lowerer::makeSignedIntExpr(sit->second.intVal,
                                                     e->loc);
        if (sit->second.kind == GenericParamAST::Kind::Type &&
            !sit->second.typeVal.isBits) {
          return Edition11Lowerer::makeIdentExpr(sit->second.typeVal.typeName,
                                                 e->loc);
        }
      }
    }
    return Edition11Lowerer::cloneExprBasic(e);
  }
  case ExprAST::Kind::PathRef:
    return transformPathRefExpr(e, ctx);
  case ExprAST::Kind::StructLit:
    return transformStructLitExpr(e, ctx);
  case ExprAST::Kind::Call:
    return transformCallExpr(e, ctx);
  case ExprAST::Kind::WidthCast:
    return transformWidthCastExpr(e, ctx);
  case ExprAST::Kind::WidthOf:
    return transformWidthOfExpr(e, ctx);
  default:
    break;
  }

  auto ne = makeExprShell11(*e);
  if (e->callee)
    ne->callee = transformExpr(e->callee.get(), ctx);
  for (const auto &ca : e->callArgs) {
    CallArgAST nca;
    nca.paramName = ca.paramName;
    nca.loc = ca.loc;
    nca.expr = transformExpr(ca.expr.get(), ctx);
    ne->callArgs.push_back(std::move(nca));
  }
  for (const auto &arm : e->matchArms) {
    MatchExprArmAST na;
    na.loc = arm.loc;
    na.pattern = transformPattern(arm.pattern.get(), ctx);
    na.body = transformExpr(arm.body.get(), ctx);
    ne->matchArms.push_back(std::move(na));
  }
  for (const auto &ch : e->children)
    ne->children.push_back(transformExpr(ch.get(), ctx));
  return ne;
}

void Edition11Monomorphizer::emitRootTopItem(SourceUnitAST::TopItemKind kind,
                                             size_t idx) {
  SubstContext11 rootCtx = makeRootContext();
  switch (kind) {
  case SourceUnitAST::TopItemKind::Import:
    return;
  case SourceUnitAST::TopItemKind::Enum: {
    const auto &ed = unit_.enums[idx];
    if (!ed.genericParams.empty())
      return;
    EnumDefAST outEd = buildConcreteEnum(ed, ed.name, rootCtx);
    evalHelper_.processTopEnum(outEd);
    size_t oidx = outUnit_.enums.size();
    outUnit_.enums.push_back(std::move(outEd));
    outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Enum, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Const: {
    ConstDeclAST outCd = transformConstDecl(unit_.topConsts[idx], rootCtx);
    evalHelper_.processTopConst(outCd);
    size_t oidx = outUnit_.topConsts.size();
    outUnit_.topConsts.push_back(std::move(outCd));
    outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Const, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::ConstFunc: {
    const auto &fn = unit_.constFuncs[idx];
    if (!fn.genericParams.empty())
      return;
    ConstFuncDefAST outFn = buildConcreteConstFunc(fn, fn.name, rootCtx, false);
    evalOwnedFuncs_.push_back(std::make_unique<ConstFuncDefAST>(
        buildConcreteConstFunc(fn, fn.name, rootCtx, false)));
    evalHelper_.processTopConstFunc(*evalOwnedFuncs_.back());
    size_t oidx = outUnit_.constFuncs.size();
    outUnit_.constFuncs.push_back(std::move(outFn));
    outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::ConstFunc, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Param: {
    ParamDeclAST outPr = transformParamDecl(unit_.topParams[idx], rootCtx);
    evalHelper_.processTopParam(outPr);
    size_t oidx = outUnit_.topParams.size();
    outUnit_.topParams.push_back(std::move(outPr));
    outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Param, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Struct: {
    const auto &sd = unit_.structs[idx];
    if (!sd.genericParams.empty())
      return;
    StructDefAST outSd = buildConcreteStruct(sd, sd.name, rootCtx);
    evalHelper_.processTopStruct(outSd, scratchOutUnit_);
    size_t oidx = outUnit_.structs.size();
    outUnit_.structs.push_back(std::move(outSd));
    outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Struct, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Declare: {
    const auto &d = unit_.declares[idx];
    if (!d.genericParams.empty() || emittedConcreteDeclares_.count(d.name) > 0)
      return;
    DeclareAST outD = buildConcreteDeclare(d, d.name, rootCtx, false);
    evalOwnedDeclares_.push_back(std::make_unique<DeclareAST>(
        buildConcreteDeclare(d, d.name, rootCtx, false)));
    evalHelper_.processTopDeclare(*evalOwnedDeclares_.back(), scratchOutUnit_);
    emittedConcreteDeclares_.insert(d.name);
    size_t oidx = outUnit_.declares.size();
    outUnit_.declares.push_back(std::move(outD));
    outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Declare, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Module: {
    const auto &m = unit_.modules[idx];
    if (!m.genericParams.empty() || emittedConcreteModules_.count(m.name) > 0)
      return;
    if (!m.protoName.empty() && emittedConcreteDeclares_.count(m.name) == 0)
      synthesizeProtoInheritedDeclare(m, m.name, rootCtx);
    SubstContext11 modCtx = rootCtx;
    auto regDeclIt = evalHelper_.declares().find(m.name);
    if (regDeclIt != evalHelper_.declares().end()) {
      for (const auto &[ck, cv] : regDeclIt->second.consts)
        modCtx.consts[ck] = cv;
    }
    ModuleAST outM = buildConcreteModule(m, m.name, modCtx, false);
    emittedConcreteModules_.insert(m.name);
    size_t oidx = outUnit_.modules.size();
    outUnit_.modules.push_back(std::move(outM));
    outUnit_.order.emplace_back(SourceUnitAST::TopItemKind::Module, oidx);
    return;
  }
  }
}

void Edition11Monomorphizer::tryEmitDefaultedGenericTopItem(
    const std::string &name) {
  if (emittedConcreteDeclares_.count(name) > 0 ||
      emittedConcreteModules_.count(name) > 0) {
    return;
  }
  const std::string specPrefix = "mod:" + name + ":";
  for (const auto &[k, _] : specNames_) {
    if (k.compare(0, specPrefix.size(), specPrefix) == 0)
      return;
  }
  auto dit = declareDefs_.find(name);
  auto mit = moduleDefs_.find(name);
  const DeclareAST *dPtr = (dit != declareDefs_.end()) ? dit->second : nullptr;
  const ModuleAST *mPtr = (mit != moduleDefs_.end()) ? mit->second : nullptr;
  if (!dPtr && !mPtr)
    return;
  const auto &primaryParams =
      dPtr ? dPtr->genericParams : mPtr->genericParams;
  const auto *fallbackParams =
      (dPtr && mPtr) ? &mPtr->genericParams : nullptr;
  if (primaryParams.empty() ||
      !std::all_of(primaryParams.begin(), primaryParams.end(),
                   [](const GenericParamAST &gp) { return gp.hasDefault; })) {
    return;
  }
  addReq("NSX-8.9-003");
  SubstContext11 rootCtx = makeRootContext();
  SubstContext11 declCtx;
  std::string tupleKey;
  std::vector<GenericArgAST> emptyArgs;
  SourceLoc loc = dPtr ? dPtr->loc : mPtr->loc;
  if (!bindGenericParams(
          {&name, &primaryParams, &emptyArgs, &rootCtx, loc, fallbackParams},
          declCtx, tupleKey)) {
    return;
  }
  std::string specKey = "rootdef:" + name;
  if (!pushActiveSpec(specKey, name, loc))
    return;
  materializeSpecializedDeclareAndModule(dPtr, mPtr, primaryParams, name,
                                         declCtx, /*emitToOutUnit=*/true);
  popActiveSpec(specKey);
}

void Edition11Monomorphizer::emitDefaultedGenericTopItems() {
  std::string rootPkg;
  for (const auto &[kind, idx] : unit_.order) {
    if (kind == SourceUnitAST::TopItemKind::Declare &&
        !unit_.declares[idx].packageName.empty()) {
      rootPkg = unit_.declares[idx].packageName;
    } else if (kind == SourceUnitAST::TopItemKind::Module &&
               !unit_.modules[idx].packageName.empty()) {
      rootPkg = unit_.modules[idx].packageName;
    }
  }
  for (const auto &[kind, idx] : unit_.order) {
    if (kind == SourceUnitAST::TopItemKind::Declare) {
      const auto &d = unit_.declares[idx];
      if (rootPkg.empty() || d.packageName.empty() || d.packageName == rootPkg)
        tryEmitDefaultedGenericTopItem(d.name);
    } else if (kind == SourceUnitAST::TopItemKind::Module) {
      const auto &m = unit_.modules[idx];
      if (rootPkg.empty() || m.packageName.empty() || m.packageName == rootPkg)
        tryEmitDefaultedGenericTopItem(m.name);
    }
  }
}

SourceUnitAST Edition11Monomorphizer::run() {
  outUnit_.edition = unit_.edition;
  outUnit_.poisonedStructs = unit_.poisonedStructs;
  outUnit_.poisonedDeclares = unit_.poisonedDeclares;
  outUnit_.includedFiles = unit_.includedFiles;

  indexAndValidateTemplates();
  if (diag_.hasError)
    return std::move(outUnit_);

  for (const auto &[kind, idx] : unit_.order)
    emitRootTopItem(kind, idx);
  if (!diag_.hasError)
    emitDefaultedGenericTopItems();
  return std::move(outUnit_);
}

} // namespace

SourceUnitAST monomorphizeEdition11Unit(const SourceUnitAST &unit,
                                        const CompileConfig &config,
                                        DiagnosticEngine &diag,
                                        std::vector<std::string> &reqIds) {
  Edition11Monomorphizer mono(unit, config, diag, reqIds);
  return mono.run();
}

} // namespace nsx::fe::ed11_detail
