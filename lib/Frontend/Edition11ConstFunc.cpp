// SPDX-License-Identifier: Apache-2.0
#include "Edition11Internal.h"

#include "FrontendSupport.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::ed11_detail {

namespace {

bool validateConstFuncDeclPurity(Edition11Lowerer &low, const StmtAST *st) {
  const auto &di = st->declItem;
  if (di.kind == DeclItemAST::Kind::Const ||
      di.kind == DeclItemAST::Kind::Integer) {
    return true;
  }
  if (di.kind == DeclItemAST::Kind::Wire ||
      di.kind == DeclItemAST::Kind::Variable) {
    bool hasArr = std::any_of(di.wires.begin(), di.wires.end(),
                              [](const SignalDeclAST &w) {
                                return w.arrayCountExpr != nullptr;
                              });
    if (!hasArr)
      return true;
    low.diag().error("E4035", "sema", st->loc,
                     "local arrays are not supported inside 'const func'",
                     "NSX-8.8-002");
    return false;
  }
  if (di.kind == DeclItemAST::Kind::StructVar && !di.structVar.isReg) {
    bool hasArr = std::any_of(di.structVar.vars.begin(),
                              di.structVar.vars.end(),
                              [](const StructVarItemAST &v) {
                                return v.countExpr != nullptr;
                              });
    if (!hasArr)
      return true;
    low.diag().error("E4035", "sema", st->loc,
                     "local arrays are not supported inside 'const func'",
                     "NSX-8.8-002");
    return false;
  }
  low.addReq("NSX-8.8-002");
  low.diag().error("E4035", "sema", st->loc,
                   "stateful or hierarchical declarations are not permitted "
                   "inside 'const func'",
                   "NSX-8.8-002");
  return false;
}

bool validateConstFuncStmtPurity(Edition11Lowerer &low, const StmtAST *st) {
  if (!st)
    return true;
  switch (st->kind) {
  case StmtAST::Kind::Decl:
    return validateConstFuncDeclPurity(low, st);
  case StmtAST::Kind::Assign:
    if (!st->isSync)
      return true;
    low.addReq("NSX-8.8-002");
    low.diag().error("E4035", "sema", st->opLoc,
                     "synchronous ':=' write is not permitted inside "
                     "'const func'",
                     "NSX-8.8-002");
    return false;
  case StmtAST::Kind::Block:
  case StmtAST::Kind::ConstIf:
  case StmtAST::Kind::ConstFor:
    return std::all_of(st->stmts.begin(), st->stmts.end(),
                       [&](const auto &ch) {
                         return validateConstFuncStmtPurity(low, ch.get());
                       }) &&
           std::all_of(st->elseStmts.begin(), st->elseStmts.end(),
                       [&](const auto &ech) {
                         return validateConstFuncStmtPurity(low, ech.get());
                       });
  case StmtAST::Kind::If:
    return validateConstFuncStmtPurity(low, st->thenBranch.get()) &&
           validateConstFuncStmtPurity(low, st->elseBranch.get());
  case StmtAST::Kind::Alt:
  case StmtAST::Kind::Any:
    return std::all_of(st->branches.begin(), st->branches.end(),
                       [&](const auto &br) {
                         return validateConstFuncStmtPurity(low, br.body.get());
                       }) &&
           validateConstFuncStmtPurity(low, st->elseBranch.get());
  case StmtAST::Kind::Match:
    return std::all_of(st->matchArms.begin(), st->matchArms.end(),
                       [&](const auto &arm) {
                         return validateConstFuncStmtPurity(low,
                                                            arm.body.get());
                       });
  case StmtAST::Kind::Return:
  case StmtAST::Kind::EmptyStep:
    return true;
  default:
    low.addReq("NSX-8.8-002");
    low.diag().error("E4035", "sema", st->loc,
                     "sequential, side-effecting, or simulation statements are "
                     "not permitted inside 'const func'",
                     "NSX-8.8-002");
    return false;
  }
}

bool coerceConstToType11(const SigType11 &target, const ConstValue11 &inVal,
                         ConstValue11 &outVal) {
  if (inVal.isReal)
    return false;
  outVal = inVal;
  if (target.kind == SigType11::Kind::UnsizedInt) {
    if (!inVal.enumType.empty() || !inVal.structType.empty())
      return false;
    outVal.isSized = false;
    outVal.width = 0;
    return true;
  }
  if (target.kind == SigType11::Kind::Enum) {
    if (inVal.enumType != target.typeName)
      return false;
    outVal.isSized = true;
    outVal.width = target.width;
    return true;
  }
  if (target.kind == SigType11::Kind::Struct) {
    if (inVal.structType != target.typeName)
      return false;
    outVal.isSized = true;
    outVal.width = target.width;
    return true;
  }
  if (!inVal.enumType.empty() || !inVal.structType.empty())
    return false;
  outVal.isSized = true;
  outVal.width = target.width;
  outVal.intVal = inVal.intVal.zextOrTrunc(target.width).zextOrTrunc(256);
  return true;
}

struct ConstEvalState11 {
  std::unordered_map<std::string, ConstValue11> env;
  std::unordered_map<std::string, SigType11> varTypes;
  bool returned = false;
  bool failed = false;
  ConstValue11 retVal;
};

OptVal11<FeAPInt> evalConstRangeBound11(Edition11Lowerer &low,
                                        const PatternAST *b,
                                        const ConstEvalState11 &st) {
  if (b->kind == PatternAST::Kind::EnumVariant) {
    auto eit = low.enums().find(b->typeName);
    if (eit != low.enums().end() &&
        eit->second.variantMap.count(b->variantName)) {
      return eit->second.variantMap.at(b->variantName).zextOrTrunc(256);
    }
    return {};
  }
  return low.evalConstInt(b->litExpr.get(), st.env);
}

bool evalConstSinglePatternAtom11(Edition11Lowerer &low, const PatternAST *pat,
                                  const ConstValue11 &target,
                                  const ConstEvalState11 &st) {
  if (pat->kind == PatternAST::Kind::EnumVariant) {
    auto eit = low.enums().find(pat->typeName);
    if (eit == low.enums().end() ||
        !eit->second.variantMap.count(pat->variantName)) {
      return false;
    }
    unsigned w = std::max(1U, target.width);
    return target.intVal.zextOrTrunc(w) ==
           eit->second.variantMap.at(pat->variantName).zextOrTrunc(w);
  }
  if (pat->kind == PatternAST::Kind::Literal) {
    if (!pat->litExpr)
      return false;
    unsigned w = (target.width > 0) ? target.width : 64U;
    FeAPInt tv = target.intVal.zextOrTrunc(w);
    if (pat->litExpr->kind == ExprAST::Kind::PatternBitsLit) {
      FeAPInt pv = parseHexToFeAPInt(w, pat->litExpr->hexVal);
      FeAPInt qm = parseHexToFeAPInt(w, pat->litExpr->qMaskHex);
      return ((tv ^ pv) & (~qm)).isZero();
    }
    auto lv = low.evalConstExpr(pat->litExpr.get(), st.env);
    return static_cast<bool>(lv) && tv == lv->intVal.zextOrTrunc(w);
  }
  if (pat->kind != PatternAST::Kind::Range || !pat->rangeLo || !pat->rangeHi)
    return false;
  auto lo = evalConstRangeBound11(low, pat->rangeLo.get(), st);
  auto hi = evalConstRangeBound11(low, pat->rangeHi.get(), st);
  if (!lo || !hi)
    return false;
  if (target.width > 0) {
    unsigned w = target.width;
    FeAPInt tv = target.intVal.zextOrTrunc(w);
    return lo->zextOrTrunc(w).ule(tv) && tv.ule(hi->zextOrTrunc(w));
  }
  return lo->sle(target.intVal) && target.intVal.sle(*hi);
}

bool evalConstPatternMatch11(Edition11Lowerer &low, const PatternAST *pat,
                             const std::vector<ConstValue11> &targets,
                             const ConstEvalState11 &st) {
  if (!pat)
    return false;
  if (pat->kind == PatternAST::Kind::Wildcard)
    return true;
  if (pat->kind == PatternAST::Kind::Or) {
    return std::any_of(pat->items.begin(), pat->items.end(),
                       [&](const auto &sub) {
                         return evalConstPatternMatch11(low, sub.get(), targets,
                                                        st);
                       });
  }
  if (pat->kind == PatternAST::Kind::Tuple) {
    if (pat->items.size() != targets.size())
      return false;
    for (size_t i = 0; i < targets.size(); ++i) {
      if (!evalConstPatternMatch11(low, pat->items[i].get(), {targets[i]}, st))
        return false;
    }
    return true;
  }
  if (targets.size() != 1)
    return false;
  return evalConstSinglePatternAtom11(low, pat, targets[0], st);
}

bool resolveLocalStructVarType11(
    Edition11Lowerer &low, const StructVarDeclAST &svd,
    const std::unordered_map<std::string, ConstValue11> &constEnv,
    const ModuleLoweringEnv11 *modEnv, SigType11 &vtOut) {
  vtOut = SigType11{SigType11::Kind::Bits, 1U, ""};
  if (svd.hasPrefixWidth) {
    FeAPInt wv(256, 0);
    if (!low.evalConstIntVal(svd.prefixWidthExpr.get(), constEnv, wv, modEnv) ||
        wv.isNegative() || wv.isZero()) {
      return false;
    }
    vtOut.width = static_cast<unsigned>(wv.getZExtValue());
    return true;
  }
  return low.resolveNamedValueType11(svd.structName, svd.typeLoc, vtOut,
                                     "NSX-8.6-002");
}

void execConstFuncStructVarDecl11(Edition11Lowerer &low,
                                  const StructVarDeclAST &svd,
                                  ConstEvalState11 &state) {
  SigType11 vt;
  if (!resolveLocalStructVarType11(low, svd, state.env, nullptr, vt)) {
    state.failed = true;
    return;
  }
  for (const auto &v : svd.vars) {
    state.varTypes[v.name] = vt;
    ConstValue11 initCv;
    initCv.isSized = true;
    initCv.width = vt.width;
    if (vt.kind == SigType11::Kind::Enum)
      initCv.enumType = vt.typeName;
    else if (vt.kind == SigType11::Kind::Struct)
      initCv.structType = vt.typeName;
    if (v.hasInit && v.initExpr) {
      auto rv = low.evalConstExpr(v.initExpr.get(), state.env);
      if (!rv || !coerceConstToType11(vt, *rv, initCv)) {
        state.failed = true;
        return;
      }
    }
    state.env[v.name] = std::move(initCv);
  }
}

void execConstFuncDecl11(Edition11Lowerer &low, const DeclItemAST &di,
                         ConstEvalState11 &state) {
  if (di.kind == DeclItemAST::Kind::Const && di.constDecl) {
    ConstValue11 cv;
    if (!low.evalConstDecl(*di.constDecl, state.env, cv))
      state.failed = true;
    else
      state.env[di.constDecl->name] = std::move(cv);
    return;
  }
  if (di.kind == DeclItemAST::Kind::Integer) {
    for (const auto &nd : di.nameDecls) {
      state.varTypes[nd.name] = SigType11{SigType11::Kind::UnsizedInt, 0, ""};
      state.env[nd.name] = ConstValue11{};
    }
    return;
  }
  if (di.kind == DeclItemAST::Kind::Wire ||
      di.kind == DeclItemAST::Kind::Variable) {
    for (const auto &w : di.wires) {
      unsigned bw = (w.width > 0) ? static_cast<unsigned>(w.width) : 1U;
      if (w.widthExpr) {
        FeAPInt wv(256, 0);
        if (!low.evalConstIntVal(w.widthExpr.get(), state.env, wv) ||
            wv.isNegative() || wv.isZero()) {
          state.failed = true;
          return;
        }
        bw = static_cast<unsigned>(wv.getZExtValue());
      }
      state.varTypes[w.name] = SigType11{SigType11::Kind::Bits, bw, ""};
      ConstValue11 z;
      z.isSized = true;
      z.width = bw;
      state.env[w.name] = z;
    }
    return;
  }
  if (di.kind == DeclItemAST::Kind::StructVar)
    execConstFuncStructVarDecl11(low, di.structVar, state);
  else
    state.failed = true;
}

void execConstFuncStmt11(Edition11Lowerer &low, const StmtAST *st,
                         const SigType11 &retType, ConstEvalState11 &state);

void execConstFuncFor11(Edition11Lowerer &low, const StmtAST *st,
                        const SigType11 &retType, ConstEvalState11 &state) {
  FeAPInt lo(256, 0);
  FeAPInt hi(256, 0);
  if (!low.evalConstIntVal(st->lhsExpr.get(), state.env, lo) ||
      !low.evalConstIntVal(st->rhs.get(), state.env, hi)) {
    state.failed = true;
    return;
  }
  if (st->constForInclusive ? lo.sgt(hi) : lo.sge(hi))
    return;
  bool hadPrev = state.env.count(st->lhsName) > 0;
  ConstValue11 prev = hadPrev ? state.env[st->lhsName] : ConstValue11{};
  for (FeAPInt cur = lo;; cur += FeAPInt(256, 1)) {
    ConstValue11 lv;
    lv.intVal = cur;
    lv.isLoopVar = true;
    state.env[st->lhsName] = lv;
    for (const auto &ch : st->stmts) {
      execConstFuncStmt11(low, ch.get(), retType, state);
      if (state.returned || state.failed)
        break;
    }
    if (state.returned || state.failed)
      break;
    if (st->constForInclusive ? (cur == hi)
                              : ((cur + FeAPInt(256, 1)).sge(hi))) {
      break;
    }
  }
  if (hadPrev)
    state.env[st->lhsName] = prev;
  else
    state.env.erase(st->lhsName);
}

void execConstFuncStmtList11(Edition11Lowerer &low,
                             const std::vector<std::unique_ptr<StmtAST>> &list,
                             const SigType11 &retType,
                             ConstEvalState11 &state) {
  for (const auto &ch : list) {
    execConstFuncStmt11(low, ch.get(), retType, state);
    if (state.returned || state.failed)
      return;
  }
}

void execConstFuncMatch11(Edition11Lowerer &low, const StmtAST *st,
                          const SigType11 &retType, ConstEvalState11 &state) {
  std::vector<ConstValue11> tvals;
  for (const auto &mt : st->matchTargets) {
    auto tv = low.evalConstExpr(mt.get(), state.env);
    if (!tv) {
      state.failed = true;
      return;
    }
    tvals.push_back(*tv);
  }
  for (const auto &arm : st->matchArms) {
    if (evalConstPatternMatch11(low, arm.pattern.get(), tvals, state)) {
      execConstFuncStmt11(low, arm.body.get(), retType, state);
      return;
    }
  }
  state.failed = true;
}

void execConstFuncStmt11(Edition11Lowerer &low, const StmtAST *st,
                         const SigType11 &retType, ConstEvalState11 &state) {
  if (!st || state.returned || state.failed)
    return;
  switch (st->kind) {
  case StmtAST::Kind::EmptyStep:
    return;
  case StmtAST::Kind::Decl:
    execConstFuncDecl11(low, st->declItem, state);
    return;
  case StmtAST::Kind::Assign: {
    auto tid = state.varTypes.find(st->lhsName);
    auto rv = low.evalConstExpr(st->rhs.get(), state.env);
    ConstValue11 coerced;
    if (tid == state.varTypes.end() || !rv ||
        !coerceConstToType11(tid->second, *rv, coerced)) {
      state.failed = true;
      return;
    }
    state.env[st->lhsName] = std::move(coerced);
    return;
  }
  case StmtAST::Kind::Return: {
    auto rv = low.evalConstExpr(st->rhs.get(), state.env);
    if (!rv || !coerceConstToType11(retType, *rv, state.retVal))
      state.failed = true;
    else
      state.returned = true;
    return;
  }
  case StmtAST::Kind::Block:
    execConstFuncStmtList11(low, st->stmts, retType, state);
    return;
  case StmtAST::Kind::If: {
    FeAPInt cv(256, 0);
    if (!low.evalConstIntVal(st->cond.get(), state.env, cv))
      state.failed = true;
    else
      execConstFuncStmt11(
          low, !cv.isZero() ? st->thenBranch.get() : st->elseBranch.get(),
          retType, state);
    return;
  }
  case StmtAST::Kind::ConstIf: {
    FeAPInt cv(256, 0);
    if (!low.evalConstIntVal(st->cond.get(), state.env, cv))
      state.failed = true;
    else
      execConstFuncStmtList11(low, !cv.isZero() ? st->stmts : st->elseStmts,
                              retType, state);
    return;
  }
  case StmtAST::Kind::ConstFor:
    execConstFuncFor11(low, st, retType, state);
    return;
  case StmtAST::Kind::Match:
    execConstFuncMatch11(low, st, retType, state);
    return;
  default:
    state.failed = true;
    return;
  }
}

struct InlineSymState11 {
  std::unordered_map<std::string, std::string> varWire;
  std::unordered_map<std::string, SigType11> varType;
  bool definitelyReturned = false;
  std::string hasRetWire;
  std::string retValWire;
};

std::unique_ptr<ExprAST> makeCondSelectExpr11(const std::string &condWire,
                                              std::unique_ptr<ExprAST> tExpr,
                                              std::unique_ptr<ExprAST> fExpr,
                                              const SourceLoc &loc) {
  auto cn = std::make_unique<ExprAST>();
  cn->kind = ExprAST::Kind::Cond;
  cn->loc = loc;
  cn->children.push_back(Edition11Lowerer::makeIdentExpr(condWire, loc));
  cn->children.push_back(std::move(tExpr));
  cn->children.push_back(std::move(fExpr));
  return cn;
}

std::string makeOrCondWire11(Edition11Lowerer &low, ModuleLoweringEnv11 &env,
                             const std::string &aWire, const std::string &bWire,
                             const SourceLoc &loc) {
  if (aWire.empty())
    return bWire;
  if (bWire.empty())
    return aWire;
  auto orE = std::make_unique<ExprAST>();
  orE->kind = ExprAST::Kind::Binary;
  orE->binaryOp = BinaryOpKind::LogOr;
  orE->loc = loc;
  orE->children.push_back(Edition11Lowerer::makeIdentExpr(aWire, loc));
  orE->children.push_back(Edition11Lowerer::makeIdentExpr(bWire, loc));
  return low.bindExprToHelperWire(env, std::move(orE), 1U, loc, "nsx11_cfr");
}

std::string makeAndCondWire11(Edition11Lowerer &low, ModuleLoweringEnv11 &env,
                              const std::string &aWire,
                              const std::string &bWire, const SourceLoc &loc) {
  if (aWire.empty())
    return bWire;
  if (bWire.empty())
    return aWire;
  auto andE = std::make_unique<ExprAST>();
  andE->kind = ExprAST::Kind::Binary;
  andE->binaryOp = BinaryOpKind::LogAnd;
  andE->loc = loc;
  andE->children.push_back(Edition11Lowerer::makeIdentExpr(aWire, loc));
  andE->children.push_back(Edition11Lowerer::makeIdentExpr(bWire, loc));
  return low.bindExprToHelperWire(env, std::move(andE), 1U, loc, "nsx11_cfr");
}

std::string makeAndNotCondWire11(Edition11Lowerer &low,
                                 ModuleLoweringEnv11 &env,
                                 const std::string &notWire,
                                 const std::string &condWire,
                                 const SourceLoc &loc) {
  if (notWire.empty())
    return condWire;
  auto neg = std::make_unique<ExprAST>();
  neg->kind = ExprAST::Kind::Unary;
  neg->unaryOp = UnaryOpKind::Not;
  neg->loc = loc;
  neg->children.push_back(Edition11Lowerer::makeIdentExpr(notWire, loc));
  if (condWire.empty())
    return low.bindExprToHelperWire(env, std::move(neg), 1U, loc, "nsx11_cfr");
  std::string negWire =
      low.bindExprToHelperWire(env, std::move(neg), 1U, loc, "nsx11_cfr");
  return makeAndCondWire11(low, env, negWire, condWire, loc);
}

void syncBindingsFromSymState11(const InlineSymState11 &sym,
                                ModuleLoweringEnv11 &env) {
  env.inlineLocalBindings.clear();
  for (const auto &kv : sym.varWire) {
    env.inlineLocalBindings[kv.first] = LoweredExprResult11{
        Edition11Lowerer::makeIdentExpr(kv.second, SourceLoc{}),
        sym.varType.at(kv.first)};
  }
}

struct InlineMergeCtx11 {
  Edition11Lowerer *low = nullptr;
  ModuleLoweringEnv11 *env = nullptr;
  SigType11 retType;
  SourceLoc loc;
};

void mergePartialReturnArm11(const InlineMergeCtx11 &mc, InlineSymState11 &sym,
                             const std::string &hitWire,
                             const std::string &branchRetValWire) {
  unsigned rw = std::max(1U, mc.retType.width);
  std::string take =
      makeAndNotCondWire11(*mc.low, *mc.env, sym.hasRetWire, hitWire, mc.loc);
  if (sym.retValWire.empty()) {
    sym.retValWire = branchRetValWire;
  } else {
    auto mv = makeCondSelectExpr11(
        take, Edition11Lowerer::makeIdentExpr(branchRetValWire, mc.loc),
        Edition11Lowerer::makeIdentExpr(sym.retValWire, mc.loc), mc.loc);
    sym.retValWire = mc.low->bindExprToHelperWire(*mc.env, std::move(mv), rw,
                                                  mc.loc, "nsx11_cfv");
  }
  sym.hasRetWire =
      makeOrCondWire11(*mc.low, *mc.env, sym.hasRetWire, hitWire, mc.loc);
}

void mergeInlineBranchStates11(const InlineMergeCtx11 &mc,
                               const std::string &cWire,
                               const InlineSymState11 &thenSym,
                               const InlineSymState11 &elseSym,
                               InlineSymState11 &sym) {
  Edition11Lowerer &low = *mc.low;
  ModuleLoweringEnv11 &env = *mc.env;
  const SourceLoc &loc = mc.loc;
  for (const auto &kv : sym.varWire) {
    const std::string &vn = kv.first;
    const std::string &tw = thenSym.varWire.at(vn);
    const std::string &ew = elseSym.varWire.at(vn);
    if (tw == ew)
      continue;
    unsigned vw = std::max(1U, sym.varType.at(vn).width);
    auto selE = makeCondSelectExpr11(
        cWire, Edition11Lowerer::makeIdentExpr(tw, loc),
        Edition11Lowerer::makeIdentExpr(ew, loc), loc);
    if (!sym.hasRetWire.empty()) {
      selE = makeCondSelectExpr11(
          sym.hasRetWire, Edition11Lowerer::makeIdentExpr(kv.second, loc),
          std::move(selE), loc);
    }
    sym.varWire[vn] =
        low.bindExprToHelperWire(env, std::move(selE), vw, loc, "nsx11_cfv");
  }

  unsigned rw = std::max(1U, mc.retType.width);
  if (thenSym.definitelyReturned && elseSym.definitelyReturned) {
    auto bothVal = makeCondSelectExpr11(
        cWire, Edition11Lowerer::makeIdentExpr(thenSym.retValWire, loc),
        Edition11Lowerer::makeIdentExpr(elseSym.retValWire, loc), loc);
    if (!sym.hasRetWire.empty()) {
      bothVal = makeCondSelectExpr11(
          sym.hasRetWire, Edition11Lowerer::makeIdentExpr(sym.retValWire, loc),
          std::move(bothVal), loc);
    }
    sym.retValWire =
        low.bindExprToHelperWire(env, std::move(bothVal), rw, loc, "nsx11_cfv");
    sym.definitelyReturned = true;
    sym.hasRetWire.clear();
    return;
  }

  auto retFlag = [&](const InlineSymState11 &bs) -> std::string {
    if (!bs.definitelyReturned)
      return bs.hasRetWire;
    return low.bindExprToHelperWire(
        env, Edition11Lowerer::makeBitsLitExpr(1, FeAPInt(1, 1), loc), 1U, loc,
        "nsx11_cfr");
  };
  std::string tFlag = retFlag(thenSym);
  if (!tFlag.empty()) {
    std::string tHit = makeAndCondWire11(low, env, cWire, tFlag, loc);
    mergePartialReturnArm11(mc, sym, tHit, thenSym.retValWire);
  }
  std::string eFlag = retFlag(elseSym);
  if (!eFlag.empty()) {
    std::string eHit = makeAndNotCondWire11(low, env, cWire, eFlag, loc);
    mergePartialReturnArm11(mc, sym, eHit, elseSym.retValWire);
  }
}

bool execInlineStructVarDecl11(Edition11Lowerer &low,
                               const StructVarDeclAST &svd,
                               ModuleLoweringEnv11 &env,
                               InlineSymState11 &sym) {
  SigType11 vt;
  if (!resolveLocalStructVarType11(low, svd, env.consts, &env, vt))
    return false;
  for (const auto &v : svd.vars) {
    sym.varType[v.name] = vt;
    std::unique_ptr<ExprAST> initE = Edition11Lowerer::makeBitsLitExpr(
        vt.width, FeAPInt(vt.width, 0), v.loc);
    if (v.hasInit && v.initExpr) {
      syncBindingsFromSymState11(sym, env);
      auto li = low.lowerExpr(v.initExpr.get(), env);
      if (!low.checkTypeCompatibility(vt, li.type, v.initLoc,
                                      "in local initializer")) {
        return false;
      }
      initE = std::move(li.expr);
    }
    sym.varWire[v.name] = low.bindExprToHelperWire(
        env, std::move(initE), vt.width, v.loc, "nsx11_cfv");
  }
  return true;
}

bool execInlineDecl11(Edition11Lowerer &low, const StmtAST *st,
                      ModuleLoweringEnv11 &env, InlineSymState11 &sym) {
  const auto &di = st->declItem;
  if (di.kind == DeclItemAST::Kind::Const && di.constDecl) {
    ConstValue11 cv;
    if (!low.evalConstDecl(*di.constDecl, env.consts, cv, &env))
      return false;
    env.consts[di.constDecl->name] = std::move(cv);
    return true;
  }
  if (di.kind == DeclItemAST::Kind::Wire ||
      di.kind == DeclItemAST::Kind::Variable) {
    for (const auto &w : di.wires) {
      unsigned bw = (w.width > 0) ? static_cast<unsigned>(w.width) : 1U;
      if (w.widthExpr) {
        FeAPInt wv(256, 0);
        if (!low.evalConstIntVal(w.widthExpr.get(), env.consts, wv, &env) ||
            wv.isNegative() || wv.isZero()) {
          return false;
        }
        bw = static_cast<unsigned>(wv.getZExtValue());
      }
      sym.varType[w.name] = SigType11{SigType11::Kind::Bits, bw, ""};
      sym.varWire[w.name] = low.bindExprToHelperWire(
          env, Edition11Lowerer::makeBitsLitExpr(bw, FeAPInt(bw, 0), w.loc), bw,
          w.loc, "nsx11_cfv");
    }
    return true;
  }
  if (di.kind == DeclItemAST::Kind::StructVar)
    return execInlineStructVarDecl11(low, di.structVar, env, sym);
  low.diag().error("E4035", "sema", st->loc,
                   "unsupported local declaration in hardware-inlined "
                   "'const func'",
                   "NSX-8.8-004");
  return false;
}

bool execInlineConstFuncStmt11(Edition11Lowerer &low, const StmtAST *st,
                               const SigType11 &retType,
                               ModuleLoweringEnv11 &env, InlineSymState11 &sym);

bool execInlineIfStmt11(Edition11Lowerer &low, const StmtAST *st,
                        const SigType11 &retType, ModuleLoweringEnv11 &env,
                        InlineSymState11 &sym) {
  auto cRes = low.lowerExpr(st->cond.get(), env);
  if (cRes.type.kind == SigType11::Kind::Enum ||
      cRes.type.kind == SigType11::Kind::Struct) {
    low.diag().error("E4031", "sema", st->cond->loc,
                     "composite type cannot be used as boolean condition");
    return false;
  }
  std::string cWire = low.bindExprToHelperWire(env, std::move(cRes.expr), 1U,
                                               st->loc, "nsx11_cfc");
  InlineSymState11 thenSym = sym;
  thenSym.definitelyReturned = false;
  thenSym.hasRetWire.clear();
  thenSym.retValWire.clear();
  InlineSymState11 elseSym = thenSym;

  auto savedConsts = env.consts;
  if (!execInlineConstFuncStmt11(low, st->thenBranch.get(), retType, env,
                                 thenSym)) {
    return false;
  }
  env.consts = savedConsts;
  if (st->elseBranch &&
      !execInlineConstFuncStmt11(low, st->elseBranch.get(), retType, env,
                                 elseSym)) {
    return false;
  }
  env.consts = std::move(savedConsts);
  InlineMergeCtx11 mc{&low, &env, retType, st->loc};
  mergeInlineBranchStates11(mc, cWire, thenSym, elseSym, sym);
  return true;
}

bool execInlineSelectionBranches11(Edition11Lowerer &low,
                                   const StmtAST *selNode, size_t idx,
                                   const SigType11 &retType,
                                   ModuleLoweringEnv11 &env,
                                   InlineSymState11 &sym) {
  if (idx >= selNode->branches.size()) {
    return execInlineConstFuncStmt11(low, selNode->elseBranch.get(), retType,
                                     env, sym);
  }
  std::string cW = low.bindExprToHelperWire(
      env, Edition11Lowerer::cloneExprBasic(selNode->branches[idx].cond.get()),
      1U, selNode->branches[idx].loc, "nsx11_cfc");
  InlineSymState11 tSym = sym;
  tSym.definitelyReturned = false;
  tSym.hasRetWire.clear();
  tSym.retValWire.clear();
  InlineSymState11 eSym = tSym;
  if (!execInlineConstFuncStmt11(low, selNode->branches[idx].body.get(),
                                 retType, env, tSym)) {
    return false;
  }
  if (!execInlineSelectionBranches11(low, selNode, idx + 1, retType, env,
                                     eSym)) {
    return false;
  }
  InlineMergeCtx11 mc{&low, &env, retType, selNode->loc};
  mergeInlineBranchStates11(mc, cW, tSym, eSym, sym);
  return true;
}

bool execInlineLoweredMatchNode11(Edition11Lowerer &low, const StmtAST *ls,
                                  const SigType11 &retType,
                                  ModuleLoweringEnv11 &env,
                                  InlineSymState11 &sym) {
  if (!ls || sym.definitelyReturned)
    return true;
  if (ls->kind == StmtAST::Kind::Block) {
    for (const auto &c : ls->stmts) {
      if (!execInlineLoweredMatchNode11(low, c.get(), retType, env, sym))
        return false;
    }
    return true;
  }
  if (ls->kind == StmtAST::Kind::Any || ls->kind == StmtAST::Kind::Alt)
    return execInlineSelectionBranches11(low, ls, 0, retType, env, sym);
  if (ls->kind == StmtAST::Kind::Assign &&
      sym.varType.count(ls->lhsName) == 0) {
    env.pendingPreStmts.push_back(makeSimpleAssignStmt11(
        Edition11Lowerer::cloneExprBasic(ls->lhsExpr.get()), ls->lhsName,
        Edition11Lowerer::cloneExprBasic(ls->rhs.get()), false, ls->loc));
    return true;
  }
  return execInlineConstFuncStmt11(low, ls, retType, env, sym);
}

bool execInlineMatchStmt11(Edition11Lowerer &low, const StmtAST *st,
                           const SigType11 &retType, ModuleLoweringEnv11 &env,
                           InlineSymState11 &sym) {
  auto savedSigs = env.sigs;
  for (const auto &kv : sym.varType)
    env.sigs[kv.first] = kv.second;
  std::vector<std::unique_ptr<StmtAST>> loweredMatch;
  low.lowerMatchStmt(st, env, loweredMatch);
  env.sigs = std::move(savedSigs);
  if (low.diag().hasError)
    return false;
  for (const auto &lm : loweredMatch) {
    if (!execInlineLoweredMatchNode11(low, lm.get(), retType, env, sym))
      return false;
  }
  return true;
}

bool execInlineConstFor11(Edition11Lowerer &low, const StmtAST *st,
                          const SigType11 &retType, ModuleLoweringEnv11 &env,
                          InlineSymState11 &sym) {
  FeAPInt lo(256, 0);
  FeAPInt hi(256, 0);
  if (!low.evalConstIntVal(st->lhsExpr.get(), env.consts, lo, &env) ||
      !low.evalConstIntVal(st->rhs.get(), env.consts, hi, &env)) {
    low.diag().error("E4010", "sema", st->loc,
                     "'const for' bounds must be compile-time integers",
                     "NSX-8.2-005");
    return false;
  }
  if (st->constForInclusive ? lo.sgt(hi) : lo.sge(hi))
    return true;
  bool hadPrev = env.consts.count(st->lhsName) > 0;
  ConstValue11 prev = hadPrev ? env.consts[st->lhsName] : ConstValue11{};
  bool ok = true;
  for (FeAPInt cur = lo;; cur += FeAPInt(256, 1)) {
    ConstValue11 lv;
    lv.intVal = cur;
    lv.isLoopVar = true;
    env.consts[st->lhsName] = lv;
    for (const auto &ch : st->stmts) {
      if (!execInlineConstFuncStmt11(low, ch.get(), retType, env, sym)) {
        ok = false;
        break;
      }
      if (sym.definitelyReturned)
        break;
    }
    if (!ok || sym.definitelyReturned)
      break;
    if (st->constForInclusive ? (cur == hi)
                              : ((cur + FeAPInt(256, 1)).sge(hi))) {
      break;
    }
  }
  if (hadPrev)
    env.consts[st->lhsName] = prev;
  else
    env.consts.erase(st->lhsName);
  return ok;
}

std::unique_ptr<ExprAST> ensureSizedInlineVal11(std::unique_ptr<ExprAST> valE,
                                                unsigned currentW,
                                                unsigned targetW,
                                                const SourceLoc &loc) {
  if (currentW != 0)
    return valE;
  auto wc = std::make_unique<ExprAST>();
  wc->kind = ExprAST::Kind::WidthCast;
  wc->loc = loc;
  wc->castWidth = targetW;
  wc->children.push_back(std::move(valE));
  return wc;
}

bool execInlineAssign11(Edition11Lowerer &low, const StmtAST *st,
                        ModuleLoweringEnv11 &env, InlineSymState11 &sym) {
  auto vtIt = sym.varType.find(st->lhsName);
  if (vtIt == sym.varType.end()) {
    low.diag().error("E4015", "sema", st->lhsLoc,
                     "assignment inside 'const func' must target a local "
                     "variable or wire",
                     "NSX-8.8-002");
    return false;
  }
  auto rhsRes = low.lowerExpr(st->rhs.get(), env);
  if (!low.checkTypeCompatibility(vtIt->second, rhsRes.type, st->opLoc,
                                  "in local assignment")) {
    return false;
  }
  unsigned vw = std::max(1U, vtIt->second.width);
  auto valE = ensureSizedInlineVal11(std::move(rhsRes.expr),
                                     rhsRes.type.width, vw, st->opLoc);
  if (!sym.hasRetWire.empty()) {
    valE = makeCondSelectExpr11(
        sym.hasRetWire,
        Edition11Lowerer::makeIdentExpr(sym.varWire[st->lhsName], st->loc),
        std::move(valE), st->loc);
  }
  sym.varWire[st->lhsName] =
      low.bindExprToHelperWire(env, std::move(valE), vw, st->loc, "nsx11_cfv");
  return true;
}

bool execInlineReturn11(Edition11Lowerer &low, const StmtAST *st,
                        const SigType11 &retType, ModuleLoweringEnv11 &env,
                        InlineSymState11 &sym) {
  auto rRes = low.lowerExpr(st->rhs.get(), env);
  if (!low.checkTypeCompatibility(retType, rRes.type, st->loc,
                                  "in 'return' of 'const func'")) {
    return false;
  }
  unsigned rw = std::max(1U, retType.width);
  auto valE =
      ensureSizedInlineVal11(std::move(rRes.expr), rRes.type.width, rw, st->loc);
  if (!sym.hasRetWire.empty()) {
    valE = makeCondSelectExpr11(
        sym.hasRetWire,
        Edition11Lowerer::makeIdentExpr(sym.retValWire, st->loc),
        std::move(valE), st->loc);
  }
  sym.retValWire = low.bindExprToHelperWire(env, std::move(valE), rw, st->loc,
                                            "nsx11_cfv");
  sym.definitelyReturned = true;
  sym.hasRetWire.clear();
  return true;
}

bool execInlineStmtList11(Edition11Lowerer &low,
                          const std::vector<std::unique_ptr<StmtAST>> &list,
                          const SigType11 &retType, ModuleLoweringEnv11 &env,
                          InlineSymState11 &sym) {
  for (const auto &ch : list) {
    if (!execInlineConstFuncStmt11(low, ch.get(), retType, env, sym))
      return false;
    if (sym.definitelyReturned)
      break;
  }
  return true;
}

bool execInlineConstFuncStmt11(Edition11Lowerer &low, const StmtAST *st,
                               const SigType11 &retType,
                               ModuleLoweringEnv11 &env,
                               InlineSymState11 &sym) {
  if (!st || sym.definitelyReturned)
    return true;
  syncBindingsFromSymState11(sym, env);

  switch (st->kind) {
  case StmtAST::Kind::EmptyStep:
    return true;
  case StmtAST::Kind::Decl:
    return execInlineDecl11(low, st, env, sym);
  case StmtAST::Kind::Assign:
    return execInlineAssign11(low, st, env, sym);
  case StmtAST::Kind::Return:
    return execInlineReturn11(low, st, retType, env, sym);
  case StmtAST::Kind::Block:
    return execInlineStmtList11(low, st->stmts, retType, env, sym);
  case StmtAST::Kind::ConstIf: {
    FeAPInt cv(256, 0);
    if (!low.evalConstIntVal(st->cond.get(), env.consts, cv, &env)) {
      low.diag().error("E4010", "sema", st->loc,
                       "'const if' condition must be a compile-time integer",
                       "NSX-8.2-003");
      return false;
    }
    return execInlineStmtList11(
        low, !cv.isZero() ? st->stmts : st->elseStmts, retType, env, sym);
  }
  case StmtAST::Kind::ConstFor:
    return execInlineConstFor11(low, st, retType, env, sym);
  case StmtAST::Kind::If:
    return execInlineIfStmt11(low, st, retType, env, sym);
  case StmtAST::Kind::Match:
    return execInlineMatchStmt11(low, st, retType, env, sym);
  default:
    return false;
  }
}

bool resolveCallParamIndex11(const ConstFuncInfo11 &fn, size_t posIdx,
                             const std::string &paramName,
                             size_t &resolvedIdxOut) {
  if (paramName.empty()) {
    resolvedIdxOut = posIdx;
    return true;
  }
  for (size_t j = 0; j < fn.params.size(); ++j) {
    if (fn.params[j].first == paramName) {
      resolvedIdxOut = j;
      return true;
    }
  }
  return false;
}

struct InlineCallSetup11 {
  InlineSymState11 sym;
  std::unordered_map<std::string, ConstValue11> consts;
};

bool bindInlineConstFuncArgs11(Edition11Lowerer &low, const ExprAST *callExpr,
                               const std::string &fnName,
                               const ConstFuncInfo11 &fn,
                               ModuleLoweringEnv11 &env,
                               InlineCallSetup11 &setupOut) {
  setupOut.consts = fn.capturedConsts;
  for (size_t i = 0; i < callExpr->callArgs.size(); ++i) {
    const auto &ca = callExpr->callArgs[i];
    size_t pIdx = i;
    if (!resolveCallParamIndex11(fn, i, ca.paramName, pIdx)) {
      low.diag().error("E4035", "sema", ca.loc,
                       "unknown parameter '" + ca.paramName + "' in call to '" +
                           fnName + "'",
                       "NSX-8.8-001");
      return false;
    }
    const std::string &pName = fn.params[pIdx].first;
    const SigType11 &pType = fn.params[pIdx].second;
    if (pType.kind == SigType11::Kind::UnsizedInt) {
      FeAPInt iv(256, 0);
      if (!low.evalConstIntVal(ca.expr.get(), env.consts, iv, &env)) {
        std::string msg = "'integer' parameter '";
        msg.append(pName);
        msg.append("' of 'const func ");
        msg.append(fnName);
        msg.append("' requires a compile-time integer argument");
        low.diag().error("E4010", "sema", ca.loc, msg, "NSX-8.8-004");
        return false;
      }
      ConstValue11 cv;
      cv.intVal = iv;
      setupOut.consts[pName] = cv;
      continue;
    }
    auto la = low.lowerExpr(ca.expr.get(), env);
    if (!low.checkTypeCompatibility(
            pType, la.type, ca.loc,
            "in argument to 'const func " + fnName + "'")) {
      return false;
    }
    unsigned pw = std::max(1U, pType.width);
    auto sizedArg =
        ensureSizedInlineVal11(std::move(la.expr), la.type.width, pw, ca.loc);
    setupOut.sym.varWire[pName] = low.bindExprToHelperWire(
        env, std::move(sizedArg), pw, ca.loc, "nsx11_cfa");
    setupOut.sym.varType[pName] = pType;
  }
  return true;
}

LoweredExprResult11 makeConstFoldedFuncResult11(const ConstValue11 &cv,
                                                const SigType11 &retType,
                                                const SourceLoc &loc) {
  if (retType.kind == SigType11::Kind::UnsizedInt) {
    return {Edition11Lowerer::makeUIntLitExpr(cv.intVal.getZExtValue(), loc),
            retType};
  }
  return {Edition11Lowerer::makeBitsLitExpr(retType.width, cv.intVal, loc),
          retType};
}

} // namespace

// @req NSX-8.8-001
// @req NSX-8.8-002
bool Edition11Lowerer::registerConstFuncDef11(
    const ConstFuncDefAST &fn,
    const std::unordered_map<std::string, ConstValue11> &constEnv,
    std::unordered_map<std::string, ConstFuncInfo11> &destMap,
    bool isInherited) {
  addReq("NSX-8.8-001");
  validateNoInvalidAttrs(fn.attrs, "'const func'");
  if (fn.name == "<invalid>" || fn.hasParseError)
    return false;
  if (destMap.count(fn.name) > 0) {
    diag_.error("E4020", "sema", fn.loc,
                "duplicate 'const func' definition '" + fn.name + "'",
                "NSX-8.8-001");
    return false;
  }

  ConstFuncInfo11 info;
  info.ast = &fn;
  info.capturedConsts = constEnv;
  info.isInheritedFromDeclare = isInherited;

  std::unordered_set<std::string> seenParams;
  for (const auto &prm : fn.params) {
    if (!seenParams.insert(prm.name).second) {
      diag_.error("E4020", "sema", prm.loc,
                  "duplicate parameter '" + prm.name + "' in 'const func " +
                      fn.name + "'",
                  "NSX-8.8-001");
      return false;
    }
    SigType11 pt;
    if (!resolveTypeSpec11(prm.type, constEnv, pt))
      return false;
    info.params.emplace_back(prm.name, std::move(pt));
  }
  if (!resolveTypeSpec11(fn.returnType, constEnv, info.returnType))
    return false;

  for (const auto &st : fn.stmts) {
    if (!validateConstFuncStmtPurity(*this, st.get()))
      return false;
  }

  info.isValid = true;
  destMap[fn.name] = std::move(info);
  return true;
}

const ConstFuncInfo11 *Edition11Lowerer::lookupConstFunc11(
    const std::string &name, const ModuleLoweringEnv11 *modEnv) const {
  if (modEnv != nullptr) {
    auto mit = modEnv->constFuncs.find(name);
    if (mit != modEnv->constFuncs.end())
      return &mit->second;
  }
  auto tit = topConstFuncs_.find(name);
  if (tit != topConstFuncs_.end())
    return &tit->second;
  return nullptr;
}

// @req NSX-8.8-002
// @req NSX-8.8-003
// @req NSX-8.8-004
OptVal11<ConstValue11> Edition11Lowerer::tryEvalConstFuncCall11(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue11> &constEnv,
    const ModuleLoweringEnv11 *modEnv) {
  if (!e || !e->callee || e->callee->kind != ExprAST::Kind::Ident)
    return {};
  const std::string &fnName = e->callee->name;
  const ConstFuncInfo11 *fn = lookupConstFunc11(fnName, modEnv);
  if (!fn || !fn->isValid || !fn->ast)
    return {};

  addReq("NSX-8.8-004");
  if (fn->isInheritedFromDeclare)
    addReq("NSX-8.8-001");

  if (std::find(activeConstFuncStack_.begin(), activeConstFuncStack_.end(),
                fnName) != activeConstFuncStack_.end()) {
    addReq("NSX-8.8-002");
    diag_.error("E4035", "sema", e->loc,
                "recursive call to 'const func " + fnName +
                    "' is not permitted",
                "NSX-8.8-002");
    return {};
  }
  if (e->callArgs.size() != fn->params.size())
    return {};

  ConstEvalState11 state;
  state.env = fn->capturedConsts;
  for (size_t i = 0; i < fn->params.size(); ++i) {
    const auto &ca = e->callArgs[i];
    size_t paramIdx = i;
    if (!resolveCallParamIndex11(*fn, i, ca.paramName, paramIdx))
      return {};
    auto av = evalConstExpr(ca.expr.get(), constEnv, modEnv);
    ConstValue11 bound;
    if (!av || !coerceConstToType11(fn->params[paramIdx].second, *av, bound))
      return {};
    state.env[fn->params[paramIdx].first] = std::move(bound);
  }

  activeConstFuncStack_.push_back(fnName);
  for (const auto &st : fn->ast->stmts) {
    execConstFuncStmt11(*this, st.get(), fn->returnType, state);
    if (state.returned || state.failed)
      break;
  }
  activeConstFuncStack_.pop_back();

  if (state.failed)
    return {};
  if (!state.returned) {
    addReq("NSX-8.8-003");
    diag_.error("E4035", "sema", fn->ast->loc,
                "'const func " + fnName +
                    "' did not reach a 'return' statement",
                "NSX-8.8-003");
    return {};
  }
  return state.retVal;
}

// @req NSX-8.8-001
// @req NSX-8.8-002
// @req NSX-8.8-003
// @req NSX-8.8-004
bool Edition11Lowerer::tryInlineConstFuncCall11(const ExprAST *e,
                                                ModuleLoweringEnv11 &env,
                                                LoweredExprResult11 &out) {
  if (!e || !e->callee || e->callee->kind != ExprAST::Kind::Ident)
    return false;
  const std::string &fnName = e->callee->name;
  const ConstFuncInfo11 *fn = lookupConstFunc11(fnName, &env);
  if (!fn || !fn->isValid || !fn->ast)
    return false;

  addReq("NSX-8.8-004");
  if (fn->isInheritedFromDeclare)
    addReq("NSX-8.8-001");

  if (std::find(activeConstFuncStack_.begin(), activeConstFuncStack_.end(),
                fnName) != activeConstFuncStack_.end()) {
    addReq("NSX-8.8-002");
    diag_.error("E4035", "sema", e->loc,
                "recursive call to 'const func " + fnName +
                    "' is not permitted",
                "NSX-8.8-002");
    out = {makeIdentExpr("<invalid>", e->loc), {}};
    return true;
  }
  if (e->callArgs.size() != fn->params.size()) {
    diag_.error("E4035", "sema", e->loc,
                "'const func " + fnName + "' expects " +
                    std::to_string(fn->params.size()) + " argument(s), got " +
                    std::to_string(e->callArgs.size()),
                "NSX-8.8-001");
    out = {makeIdentExpr("<invalid>", e->loc), {}};
    return true;
  }

  if (!env.inConstFuncInline || env.inlineLocalBindings.empty()) {
    if (auto cv = tryEvalConstFuncCall11(e, env.consts, &env)) {
      out = makeConstFoldedFuncResult11(*cv, fn->returnType, e->loc);
      return true;
    }
    if (diag_.hasError) {
      out = {makeIdentExpr("<invalid>", e->loc), {}};
      return true;
    }
  }

  if (!env.allowHoistMatchStmts) {
    diag_.error("E4035", "sema", e->loc,
                "runtime 'const func' call cannot appear directly inside a "
                "loop/selection guard",
                "NSX-8.8-004");
    out = {makeIdentExpr("<invalid>", e->loc), {}};
    return true;
  }
  if (fn->returnType.kind == SigType11::Kind::UnsizedInt) {
    diag_.error("E4035", "sema", e->loc,
                "'const func " + fnName +
                    "' returning 'integer' requires compile-time constant "
                    "arguments",
                "NSX-8.8-004");
    out = {makeIdentExpr("<invalid>", e->loc), {}};
    return true;
  }

  InlineCallSetup11 setup;
  if (!bindInlineConstFuncArgs11(*this, e, fnName, *fn, env, setup)) {
    out = {makeIdentExpr("<invalid>", e->loc), {}};
    return true;
  }

  auto savedConsts = std::move(env.consts);
  auto savedInlineBindings = std::move(env.inlineLocalBindings);
  bool savedInInline = env.inConstFuncInline;
  env.consts = std::move(setup.consts);
  env.inConstFuncInline = true;

  activeConstFuncStack_.push_back(fnName);
  bool ok =
      execInlineStmtList11(*this, fn->ast->stmts, fn->returnType, env, setup.sym);
  activeConstFuncStack_.pop_back();

  env.consts = std::move(savedConsts);
  env.inlineLocalBindings = std::move(savedInlineBindings);
  env.inConstFuncInline = savedInInline;

  if (!ok || !setup.sym.definitelyReturned || setup.sym.retValWire.empty()) {
    if (ok) {
      addReq("NSX-8.8-003");
      diag_.error("E4035", "sema", fn->ast->loc,
                  "'const func " + fnName +
                      "' must return a value on all control-flow paths",
                  "NSX-8.8-003");
    }
    out = {makeIdentExpr("<invalid>", e->loc), {}};
    return true;
  }
  out = {makeIdentExpr(setup.sym.retValWire, e->loc), fn->returnType};
  return true;
}

} // namespace nsx::fe::ed11_detail
