// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

namespace nsx::fe::sema_detail {

namespace {

SourceLoc exprOrStmtLoc(const ExprAST *expr, const SourceLoc &fallback) {
  return expr ? expr->loc : fallback;
}

bool isIncrementOp(IncDecKind op) {
  return op == IncDecKind::PreInc || op == IncDecKind::PostInc;
}

std::optional<std::string> resolveConstStringArg(
    const ExprAST *arg,
    const std::unordered_map<std::string, std::optional<std::string>>
        &paramStrs) {
  if (arg->kind == ExprAST::Kind::StringLit)
    return arg->name;
  if (arg->kind == ExprAST::Kind::Ident) {
    auto it = paramStrs.find(arg->name);
    if (it != paramStrs.end())
      return it->second;
  }
  return std::nullopt;
}

bool hasSimRadixFormatSpec(const std::string &fmt) {
  return fmt.find("%b") != std::string::npos ||
         fmt.find("%o") != std::string::npos ||
         fmt.find("%d") != std::string::npos ||
         fmt.find("%x") != std::string::npos ||
         fmt.find("%c") != std::string::npos;
}

unsigned simTaskArgWidth(const ExprEvalInfo &ai) {
  return (ai.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32U : ai.w.s;
}

bool blockStartsWithLocalFsmDecl(
    const std::vector<std::unique_ptr<StmtAST>> &stmts) {
  for (const auto &s : stmts) {
    if (s->kind != StmtAST::Kind::Decl)
      break;
    if (s->declItem.kind == DeclItemAST::Kind::StateName ||
        s->declItem.kind == DeclItemAST::Kind::FirstState)
      return true;
  }
  return false;
}

std::shared_ptr<CoreExpr> reverseSliceBits(
    const std::shared_ptr<CoreExpr> &partV, unsigned sliceW,
    const SourceLoc &loc) {
  auto rev = std::make_shared<CoreExpr>();
  rev->kind = CoreExpr::Kind::Concat;
  rev->width = sliceW;
  rev->loc = loc;
  for (unsigned k = 0; k < sliceW; ++k) {
    auto sl = std::make_shared<CoreExpr>();
    sl->kind = CoreExpr::Kind::Slice;
    sl->width = 1;
    sl->msbIdx = k;
    sl->lsbIdx = k;
    sl->loc = loc;
    sl->args.push_back(partV);
    rev->args.push_back(std::move(sl));
  }
  return rev;
}

} // namespace

struct ModuleElaborator::StmtGuardCtx {
  unsigned scopeId;
  const std::vector<CondTerm> &condStack;
  const GuardPathKey &pathKey;
  bool isDeadBranch;
};

struct ModuleElaborator::StmtAssignCtx {
  unsigned scopeId;
  std::vector<CondTerm> &condStack;
  const GuardPathKey &pathKey;
  bool isDeadBranch;

  StmtGuardCtx guard() const {
    return {scopeId, condStack, pathKey, isDeadBranch};
  }
};

struct ModuleElaborator::BitSliceRange {
  unsigned hi;
  unsigned lo;
};

struct ModuleElaborator::ScalarIdentTarget {
  SymbolEntry &sym;
  const std::string &targetRaw;
  const std::string &fq;
};

struct ModuleElaborator::UnpackLeafTarget {
  bool isVariable = false;
  std::string fq;
  unsigned width = 1;
  SourceLoc loc;
};

struct ModuleElaborator::AssignTargetInfo {
  bool isMemTarget = false;
  bool isWholeStructTarget = false;
  std::string targetFq;
  std::string memTargetFq;
  const ExprAST *memAddrExpr = nullptr;
  const StructLayout *structLayout = nullptr;
  std::string structElemFq;
  bool structIsReg = false;
};

void ModuleElaborator::addWholeStructWireCombWrite(const std::string &targetFq,
                                                   const SymbolEntry &sym,
                                                   const RawGuardedStmt &gs) {
  if (sym.structIsReg || sym.structArrayLen > 0)
    return;
  auto sit = structDefs_.find(sym.structName);
  if (sit == structDefs_.end())
    return;
  const auto &layout = sit->second;
  for (const auto &ml : layout.members) {
    std::string mFq = targetFq + "__m__" + ml.name;
    RawGuardedStmt mgs = gs;
    if (gs.preLoweredRhs) {
      if (ml.msb + 1U != layout.totalWidth || ml.lsb != 0U) {
        auto sl = std::make_shared<CoreExpr>();
        sl->kind = CoreExpr::Kind::Slice;
        sl->width = ml.width;
        sl->msbIdx = ml.msb;
        sl->lsbIdx = ml.lsb;
        sl->loc = gs.loc;
        sl->args.push_back(gs.preLoweredRhs);
        mgs.preLoweredRhs = std::move(sl);
      }
    } else {
      mgs.sliceMsb = static_cast<int>(ml.msb);
      mgs.sliceLsb = static_cast<int>(ml.lsb);
      mgs.sliceSrcW = layout.totalWidth;
    }
    addCombOrInoutWrite(mFq, std::move(mgs));
  }
}

void ModuleElaborator::addCombOrInoutWrite(const std::string &targetFq,
                                           RawGuardedStmt gs) {
  auto it = syms_.find(targetFq);
  if (it == syms_.end())
    return;
  if (it->second.kind == SymbolEntry::Kind::StructVar) {
    addWholeStructWireCombWrite(targetFq, it->second, gs);
    return;
  }
  const bool isInoutTarget =
      it->second.kind == SymbolEntry::Kind::Inout || it->second.isInoutWire;
  const std::string &depKey =
      (it->second.kind == SymbolEntry::Kind::Inout) ? it->second.resolvedWire
                                                    : targetFq;
  auto &deps = combDeps_[depKey];
  for (const auto &ct : gs.conds) {
    if (ct.preLoweredCond)
      collectCoreExprDeps(ct.preLoweredCond.get(), deps);
    else if (!ct.directWireFq.empty())
      deps.insert(ct.directWireFq);
    else
      collectDeps(ct.expr, ct.scopeId, deps);
  }
  if (gs.preLoweredRhs)
    collectCoreExprDeps(gs.preLoweredRhs.get(), deps);
  else
    collectDeps(gs.rhs, gs.rhsScopeId, deps);

  if (isInoutTarget)
    inoutDrives_[targetFq].push_back(std::move(gs));
  else
    combWrites_[targetFq].push_back(std::move(gs));
}

void ModuleElaborator::freezeCondStack(std::vector<CondTerm> &conds,
                                       const SourceLoc &loc) {
  if (elabEpoch_ == 0 && !inSimInit_)
    return;
  for (auto &ct : conds) {
    if (ct.preLoweredCond || !ct.directWireFq.empty() || !ct.expr)
      continue;
    auto ci = getCachedInfo(ct.expr, ct.scopeId);
    if (ci.kind == ExprEvalInfo::Kind::Invalid)
      continue;
    unsigned cw = (ci.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : ci.w.s;
    auto cVal = lowerExpr(ct.expr, ct.scopeId, cw);
    if (ct.useLsb0) {
      if (cVal->width == 1) {
        ct.preLoweredCond = std::move(cVal);
      } else {
        auto sl = std::make_shared<CoreExpr>();
        sl->kind = CoreExpr::Kind::Slice;
        sl->width = 1;
        sl->msbIdx = 0;
        sl->lsbIdx = 0;
        sl->loc = ct.expr->loc;
        sl->args.push_back(std::move(cVal));
        ct.preLoweredCond = std::move(sl);
      }
    } else {
      ct.preLoweredCond = toBool1(std::move(cVal), ct.expr->loc);
    }
    ct.expr = nullptr;
  }
  (void)loc;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeVarSliceSplice(
    const std::shared_ptr<CoreExpr> &oldVal, unsigned varW, unsigned hi,
    unsigned lo, const std::shared_ptr<CoreExpr> &newPart,
    const SourceLoc &loc) {
  std::vector<std::shared_ptr<CoreExpr>> parts;
  if (hi + 1 < varW) {
    auto hiSlice = std::make_shared<CoreExpr>();
    hiSlice->kind = CoreExpr::Kind::Slice;
    hiSlice->width = varW - (hi + 1);
    hiSlice->msbIdx = varW - 1;
    hiSlice->lsbIdx = hi + 1;
    hiSlice->loc = loc;
    hiSlice->args.push_back(oldVal);
    parts.push_back(std::move(hiSlice));
  }
  unsigned partW = hi - lo + 1;
  parts.push_back(makeResize(newPart, partW, false, loc));
  if (lo > 0) {
    auto loSlice = std::make_shared<CoreExpr>();
    loSlice->kind = CoreExpr::Kind::Slice;
    loSlice->width = lo;
    loSlice->msbIdx = lo - 1;
    loSlice->lsbIdx = 0;
    loSlice->loc = loc;
    loSlice->args.push_back(oldVal);
    parts.push_back(std::move(loSlice));
  }
  if (parts.size() == 1)
    return parts[0];
  auto cat = std::make_shared<CoreExpr>();
  cat->kind = CoreExpr::Kind::Concat;
  cat->width = varW;
  cat->loc = loc;
  cat->args = std::move(parts);
  return cat;
}

namespace {

bool canPreLowerGuardedRhs(const ExprEvalInfo &info) {
  if (info.kind == ExprEvalInfo::Kind::Invalid) {
    return false;
  }
  return info.kind != ExprEvalInfo::Kind::ConstReal;
}

} // namespace

void ModuleElaborator::prepareGuardedStmt(RawGuardedStmt &gs,
                                          unsigned targetW) {
  if (elabEpoch_ == 0 && !inSimInit_) {
    return;
  }
  freezeCondStack(gs.conds, gs.loc);
  if (!gs.rhs || gs.preLoweredRhs) {
    return;
  }
  const auto ri = getCachedInfo(gs.rhs, gs.rhsScopeId);
  if (canPreLowerGuardedRhs(ri)) {
    gs.preLoweredRhs = lowerGuardedStmtRhs(gs, targetW);
  }
}

bool ModuleElaborator::condStackHasRuntimeBranch(
    const std::vector<CondTerm> &conds, size_t declDepth) {
  for (size_t i = declDepth; i < conds.size(); ++i) {
    const auto &ct = conds[i];
    if (ct.preLoweredCond || !ct.directWireFq.empty() || !ct.expr)
      return true;
    auto cv = evalConstCondTruth(ct.expr, ct.scopeId, ct.useLsb0);
    if (!cv.has_value())
      return true;
  }
  return false;
}

void ModuleElaborator::bindVariableValue(
    const std::string &fq, const std::shared_ptr<CoreExpr> &valExpr,
    const std::vector<CondTerm> &condStack, const GuardPathKey &pathKey,
    unsigned scopeId, const SourceLoc &loc) {
  auto &sym = syms_.at(fq);
  if (condStackHasRuntimeBranch(condStack, sym.varDeclCondDepth)) {
    // @req NSX-5.1-019
    // @req NSX-5.1-020
    // @req NSX-5.1-021
    addReq("NSX-5.1-019");
    addReq("NSX-5.1-020");
    addReq("NSX-5.1-021");
    std::string vw =
        allocCtrlWire("__var_" + sym.displayName, loc, scopeId, sym.width);
    RawGuardedStmt gs;
    gs.conds = condStack;
    freezeCondStack(gs.conds, loc);
    gs.pathKey = pathKey;
    gs.preLoweredRhs = valExpr;
    gs.loc = loc;
    addCombOrInoutWrite(vw, std::move(gs));
    sym.varBinding = makeWireRef(vw, loc, sym.width);
  } else {
    sym.varBinding = valExpr;
  }
  ++elabEpoch_;
}

// @req NSX-5.1-022
void ModuleElaborator::bindVariableSlice(
    const std::string &fq, const BitSliceRange &range,
    const std::shared_ptr<CoreExpr> &partV, const StmtGuardCtx &ctx,
    const SourceLoc &loc) {
  const unsigned hi = range.hi;
  const unsigned lo = range.lo;
  auto &sym = syms_.at(fq);
  auto oldV = sym.varBinding
                  ? sym.varBinding
                  : makeConst(sym.width, FeAPInt(256, 0), loc);
  if (!condStackHasRuntimeBranch(ctx.condStack, sym.varDeclCondDepth)) {
    sym.varBinding = makeVarSliceSplice(oldV, sym.width, hi, lo, partV, loc);
    ++elabEpoch_;
    return;
  }
  addReq("NSX-5.1-022");
  std::vector<CondTerm> branchConds;
  for (size_t i = sym.varDeclCondDepth; i < ctx.condStack.size(); ++i) {
    const auto &ct = ctx.condStack[i];
    if (!ct.preLoweredCond && ct.directWireFq.empty() && ct.expr) {
      auto cv = evalConstCondTruth(ct.expr, ct.scopeId, ct.useLsb0);
      if (cv.has_value() && *cv)
        continue;
    }
    branchConds.push_back(ct);
  }
  auto guardExpr = buildGuardExpr(branchConds, loc);
  unsigned sliceW = hi - lo + 1;
  std::shared_ptr<CoreExpr> oldSlice;
  if (hi + 1 == sym.width && lo == 0) {
    oldSlice = oldV;
  } else {
    auto sl = std::make_shared<CoreExpr>();
    sl->kind = CoreExpr::Kind::Slice;
    sl->width = sliceW;
    sl->msbIdx = hi;
    sl->lsbIdx = lo;
    sl->loc = loc;
    sl->args.push_back(oldV);
    oldSlice = std::move(sl);
  }
  auto mux = std::make_shared<CoreExpr>();
  mux->kind = CoreExpr::Kind::Mux;
  mux->width = sliceW;
  mux->loc = loc;
  mux->args = {std::move(guardExpr), makeResize(partV, sliceW, false, loc),
               std::move(oldSlice)};
  auto nextV = makeVarSliceSplice(oldV, sym.width, hi, lo, mux, loc);
  std::string vw = allocCtrlWire("__varslice_" + sym.displayName, loc,
                                 ctx.scopeId, sym.width);
  addDirectCombWrite(vw, nextV, loc);
  collectCoreExprDeps(nextV.get(), combDeps_[vw]);
  sym.varBinding = makeWireRef(vw, loc, sym.width);
  ++elabEpoch_;
}

void ModuleElaborator::makeGuardedExprWrite(const std::string &targetFq,
                                            bool isSync,
                                            const RawGuardedStmt &gsIn,
                                            unsigned targetW) {
  RawGuardedStmt gs = gsIn;
  prepareGuardedStmt(gs, targetW);
  auto it = syms_.find(targetFq);
  if (it != syms_.end() && !it->second.funcHasBody &&
      (it->second.kind == SymbolEntry::Kind::FuncIn ||
       it->second.kind == SymbolEntry::Kind::FuncSelf)) {
    // @req NSX-4.1-010
    addReqOnce("NSX-4.1-010");
  }
  if (gs.rhs) {
    auto ri = getCachedInfo(gs.rhs, gs.rhsScopeId);
    if (ri.kind == ExprEvalInfo::Kind::UnsizedInt) {
      // @req NSX-2.1-010
      // @req NSX-2.2-004
      // @req NSX-5.3-015
      addReqOnce("NSX-2.1-010");
      addReqOnce("NSX-2.2-004");
      addReqOnce("NSX-5.3-015");
    } else if (ri.kind == ExprEvalInfo::Kind::SizedSig) {
      // @req NSX-5.3-014
      addReqOnce("NSX-5.3-014");
      if (ri.w.s > targetW) {
        // @req NSX-5.3-016
        addReqOnce("NSX-5.3-016");
      }
    }
  }
  if (!isSync) {
    addReq("NSX-3.1-005");
    addCombOrInoutWrite(targetFq, std::move(gs));
  } else {
    combDeps_.try_emplace(targetFq);
    regWrites_[targetFq].push_back(std::move(gs));
  }
}

bool ModuleElaborator::evalGenerateIntExpr(const ExprAST *ex, unsigned scopeId,
                                           const SourceLoc &fallbackLoc,
                                           const char *errMsg,
                                           FeAPInt &valOut,
                                           const char *reqId) {
  if (!ex || exprHasParseError(ex))
    return false;
  size_t baseDiag = diag_.diags.size();
  auto info = analyzeExpr(ex, /*inConcat=*/false, scopeId);
  if (info.kind == ExprEvalInfo::Kind::UnsizedInt) {
    valOut = info.intVal;
    return true;
  }
  bool erased = false;
  if (diag_.diags.size() > baseDiag) {
    auto newEnd = std::remove_if(
        diag_.diags.begin() + static_cast<ptrdiff_t>(baseDiag),
        diag_.diags.end(), [](const Diagnostic &d) {
          return d.code == "E4018" || d.code == "E4016";
        });
    erased = (newEnd != diag_.diags.end());
    diag_.diags.erase(newEnd, diag_.diags.end());
    diag_.hasError = !diag_.diags.empty();
  }
  if (diag_.diags.size() > baseDiag ||
      (info.kind == ExprEvalInfo::Kind::Invalid && !erased &&
       !exprContainsStringLit(ex))) {
    return false;
  }
  if (reqId)
    addReq(reqId);
  diag_.error("E3002", "sema", exprOrStmtLoc(ex, fallbackLoc), errMsg);
  return false;
}

bool ModuleElaborator::applyGenerateIncDecUpdate(const StmtAST *upd,
                                                 unsigned scopeId,
                                                 bool isDeadBranch) {
  if (upd->incDecExpr->name == "<invalid>")
    return false;
  std::string uFq = qualify(scopeId, upd->incDecExpr->name);
  auto uit = syms_.find(uFq);
  if (uit != syms_.end()) {
    const SourceLoc &uloc = upd->incDecExpr->idx1Loc.file.empty()
                                ? upd->loc
                                : upd->incDecExpr->idx1Loc;
    recordSymbolRef(scopeId,
                    {uit->second.symbolId, uloc, upd->incDecExpr->name,
                     uit->second.width, true});
    if (uit->second.isPoisoned)
      return false;
  }
  if (uit == syms_.end() || uit->second.kind != SymbolEntry::Kind::Integer ||
      !uit->second.intHasVal) {
    diag_.error("E3002", "sema", upd->loc,
                "invalid 'generate' increment/decrement update target");
    return false;
  }
  if (!isDeadBranch) {
    int32_t delta = isIncrementOp(upd->incDecExpr->incDecOp) ? 1 : -1;
    uit->second.intVal = static_cast<int32_t>(
        static_cast<uint32_t>(uit->second.intVal) +
        static_cast<uint32_t>(delta));
    ++elabEpoch_;
  }
  return true;
}

bool ModuleElaborator::applyGenerateAssignUpdate(const StmtAST *upd,
                                                 unsigned scopeId,
                                                 bool isDeadBranch) {
  if (upd->lhsName == "<invalid>" ||
      (upd->lhsExpr && upd->lhsExpr->kind == ExprAST::Kind::Error)) {
    return false;
  }
  std::string uFq = qualify(scopeId, upd->lhsName);
  auto uit = syms_.find(uFq);
  if (uit != syms_.end()) {
    recordSymbolRef(scopeId, {uit->second.symbolId, upd->lhsLoc, upd->lhsName,
                              uit->second.width, true});
    if (uit->second.isPoisoned)
      return false;
  }
  if (uit == syms_.end() || uit->second.kind != SymbolEntry::Kind::Integer) {
    diag_.error("E3002", "sema", upd->loc,
                "'generate' update target must be declared 'integer'");
    return false;
  }
  FeAPInt uVal(256, 0);
  if (!evalGenerateIntExpr(
          upd->rhs.get(), scopeId, upd->loc,
          "'generate' update expression must be computable at elaboration time",
          uVal)) {
    return false;
  }
  if (!isDeadBranch) {
    uit->second.intHasVal = true;
    uit->second.intAssignedByStmt = true;
    uit->second.intVal = static_cast<int32_t>(uVal.trunc(32).getSExtValue());
    ++elabEpoch_;
  }
  return true;
}

bool ModuleElaborator::applyGenerateUpdate(const StmtAST *st, unsigned scopeId,
                                           bool isDeadBranch) {
  const StmtAST *upd = st->forUpdateStmt.get();
  if (upd && upd->kind == StmtAST::Kind::IncDec && upd->incDecExpr)
    return applyGenerateIncDecUpdate(upd, scopeId, isDeadBranch);
  if (upd && upd->kind == StmtAST::Kind::Assign)
    return applyGenerateAssignUpdate(upd, scopeId, isDeadBranch);
  if (upd && upd->kind == StmtAST::Kind::EmptyStep)
    return false;
  diag_.error("E3002", "sema", st->loc, "invalid 'generate' update clause");
  return false;
}

void ModuleElaborator::collectGenerateStmt(const StmtAST *st,
                                           const StmtWalkCtx &ctx) {
  // @req NSX-5.2-001
  // @req NSX-5.2-002
  // @req NSX-5.2-003
  addReq("NSX-5.2-001");
  addReq("NSX-5.2-002");
  addReq("NSX-5.2-003");
  // Compile-time unrolling & integer/variable carry-over
  // @req NSX-5.2-004
  // @req NSX-5.2-005
  // @req NSX-5.2-008
  // @req NSX-5.2-009
  addReq("NSX-5.2-004");
  addReq("NSX-5.2-005");
  addReqOnce("NSX-5.2-008");
  addReqOnce("NSX-5.2-009");
  if (st->lhsName == "<invalid>")
    return;
  std::string idxFq = qualify(ctx.scopeId, st->lhsName);
  auto it = syms_.find(idxFq);
  if (it == syms_.end()) {
    diag_.error("E4021", "sema", st->lhsLoc,
                "undeclared index identifier '" + st->lhsName +
                    "' in 'generate'");
    return;
  }
  recordSymbolRef(ctx.scopeId, {it->second.symbolId, st->lhsLoc, st->lhsName,
                                it->second.width, true});
  if (it->second.isPoisoned)
    return;
  if (it->second.kind != SymbolEntry::Kind::Integer) {
    diag_.error("E4012", "sema", st->lhsLoc,
                "'generate' index variable '" + st->lhsName +
                    "' must be declared as 'integer'");
    return;
  }
  // @req NSX-5.3-011
  FeAPInt initVal(256, 0);
  if (!evalGenerateIntExpr(
          st->rhs.get(), ctx.scopeId, st->loc,
          "'generate' initializer must evaluate at elaboration time", initVal,
          "NSX-5.3-011")) {
    return;
  }
  if (!ctx.isDeadBranch) {
    auto &idxSym = it->second;
    idxSym.intHasVal = true;
    idxSym.intAssignedByStmt = true;
    idxSym.intVal =
        static_cast<int32_t>(initVal.trunc(32).getSExtValue());
    ++elabEpoch_;
  }
  const unsigned kMaxGenIters = 10000;
  unsigned iterCount = 0;
  while (true) {
    FeAPInt condVal(256, 0);
    if (!evalGenerateIntExpr(
            st->cond.get(), ctx.scopeId, st->loc,
            "'generate' condition must be computable at elaboration time",
            condVal, "NSX-5.3-011")) {
      return;
    }
    if (condVal.isZero())
      break;
    if (iterCount >= kMaxGenIters) {
      // @req NSX-5.3-010
      addReq("NSX-5.3-010");
      diag_.error("E3001", "sema", st->loc,
                  "'generate' loop exceeded maximum iteration limit (10000)");
      return;
    }
    ++iterCount;
    // @req NSX-5.2-006
    // @req NSX-5.2-007
    addReqOnce("NSX-5.2-006");
    addReqOnce("NSX-5.2-007");
    collectStmt(st->thenBranch.get(), ctx);
    if (!applyGenerateUpdate(st, ctx.scopeId, ctx.isDeadBranch))
      return;
    if (ctx.isDeadBranch)
      break;
  }
}

void ModuleElaborator::collectSimDelayStmt(const StmtAST *st) {
  if (!decl_.isSimulation) {
    addReq("NSX-6.3-027");
    addReq("NSX-6.3-032");
    diag_.error("E5001", "sema", st->loc,
                "'_delay' requires 'declare ... simulation'");
    return;
  }
  diag_.error("E4012", "sema", st->loc,
              "'_delay' is only permitted inside '_init' or 'seq'");
}

bool ModuleElaborator::parseReadMemRangeArgs(const StmtAST *st,
                                             unsigned scopeId,
                                             int64_t &startOut,
                                             int64_t &endOut) {
  startOut = 0;
  endOut = -1;
  if (st->simArgs.size() >= 3) {
    bool hadStartErr = false;
    auto sv = evalConstIntExprChecked(st->simArgs[2].get(), scopeId, true,
                                      hadStartErr);
    if (!sv || *sv < 0) {
      if (!hadStartErr)
        diag_.error("E4010", "sema", st->simArgs[2]->loc,
                    "invalid start index in '_" + st->lhsName + "'");
      return false;
    }
    startOut = *sv;
  }
  if (st->simArgs.size() >= 4) {
    bool hadEndErr = false;
    auto ev =
        evalConstIntExprChecked(st->simArgs[3].get(), scopeId, true, hadEndErr);
    if (!ev || *ev < startOut) {
      if (!hadEndErr)
        diag_.error("E4010", "sema", st->simArgs[3]->loc,
                    "invalid end index in '_" + st->lhsName + "'");
      return false;
    }
    endOut = *ev;
  }
  return true;
}

void ModuleElaborator::collectReadMemStmt(const StmtAST *st, unsigned scopeId,
                                          bool isDeadBranch) {
  // @req NSX-6.3-013
  // @req NSX-6.3-014
  // @req NSX-6.3-015
  // @req NSX-6.3-034
  addReq(st->lhsName == "readmemb" ? "NSX-6.3-013" : "NSX-6.3-014");
  if (st->simArgs.size() < 2)
    return;
  const ExprAST *fArg = st->simArgs[0].get();
  const ExprAST *mArg = st->simArgs[1].get();
  if (fArg->kind == ExprAST::Kind::Ident &&
      scopes_[scopeId].paramStrs.count(fArg->name)) {
    recordSymbolRef(scopeId,
                    {lookupParamSymbolId(scopeId, fArg->name), fArg->loc,
                     fArg->name, 0, false});
  }
  if (fArg->kind == ExprAST::Kind::Error)
    return;
  auto fnameOpt = resolveConstStringArg(fArg, scopes_[scopeId].paramStrs);
  if (!fnameOpt.has_value()) {
    diag_.error("E5003", "sema", fArg->loc,
                "expected memory file name string in '_" + st->lhsName + "'");
    return;
  }
  if (mArg->kind == ExprAST::Kind::Error)
    return;
  if (mArg->kind != ExprAST::Kind::Ident) {
    addReq("NSX-6.3-015");
    addReq("NSX-6.3-034");
    diag_.error("E5003", "sema", mArg->loc,
                "target of '_" + st->lhsName + "' must be a declared 'mem'");
    return;
  }
  std::string mFq = qualify(scopeId, mArg->name);
  auto mit = syms_.find(mFq);
  if (mit != syms_.end()) {
    recordSymbolRef(scopeId,
                    {mit->second.symbolId, mArg->loc, mArg->name,
                     mit->second.width, true});
    if (mit->second.isPoisoned)
      return;
  }
  if (mit == syms_.end() || mit->second.kind != SymbolEntry::Kind::Mem) {
    addReq("NSX-6.3-015");
    addReq("NSX-6.3-034");
    diag_.error("E5003", "sema", mArg->loc,
                "'" + mArg->name + "' is not a 'mem' in '_" + st->lhsName +
                    "'");
    return;
  }
  int64_t startIdx = 0;
  int64_t endIdx = -1;
  if (!parseReadMemRangeArgs(st, scopeId, startIdx, endIdx))
    return;
  if (!isDeadBranch) {
    // @req NSX-6.3-016
    addReq("NSX-6.3-016");
    loadReadMemFile({*fnameOpt, st->loc.file, st->lhsName == "readmemb",
                     startIdx, endIdx, st->loc}, mit->second);
  }
}

void ModuleElaborator::recordSimTaskKindReqs(const std::string &kind) {
  if (kind == "display") {
    // @req NSX-6.3-005
    // @req NSX-6.3-037
    addReqOnce("NSX-6.3-005");
    if (!regOrder_.empty())
      addReqOnce("NSX-6.3-037");
  } else if (kind == "write") {
    // @req NSX-6.3-035
    addReqOnce("NSX-6.3-035");
  } else if (kind == "monitor") {
    // @req NSX-6.3-006
    addReqOnce("NSX-6.3-006");
  } else if (kind == "finish") {
    // @req NSX-6.3-008
    addReqOnce("NSX-6.3-008");
  } else if (kind == "stop") {
    // @req NSX-6.3-011
    addReqOnce("NSX-6.3-011");
  }
}

void ModuleElaborator::collectSimTaskStmt(
    const StmtAST *st, unsigned scopeId, const std::vector<CondTerm> &condStack,
    bool isDeadBranch) {
  // Simulation tasks on clock edge:
  // @req NSX-6.2-010
  // @req NSX-6.2-011
  // @req NSX-6.3-004
  addReq("NSX-6.2-010");
  addReqOnce("NSX-6.2-011");
  addReq("NSX-6.3-004");
  // Compliance scenarios: sim task formatting, _finish/_stop & ordering (102-107)
  // @req NSX-6.3-010
  // @req NSX-6.3-012
  // @req NSX-6.3-028
  // Order independence of simultaneous display/finish:
  // @req NSX-6.3-029
  // @req NSX-6.3-030
  // @req NSX-6.3-031
  // Simulation-only task conformance cases:
  // @req NSX-6.4-102
  // @req NSX-6.4-103
  // @req NSX-6.4-104
  // @req NSX-6.4-105
  // @req NSX-6.4-106
  // @req NSX-6.4-107
  recordSimTaskKindReqs(st->lhsName);

  RawSimTask task;
  task.kind = st->lhsName;
  task.scopeId = scopeId;
  task.loc = st->loc;
  task.conds = condStack;
  freezeCondStack(task.conds, st->loc);
  size_t firstExprIdx = 0;
  if (!st->simArgs.empty()) {
    task.hasFormat = true;
    if (st->lhsName == "finish") {
      // @req NSX-6.3-009
      addReqOnce("NSX-6.3-009");
    }
    const ExprAST *fmtE = st->simArgs[0].get();
    if (fmtE->kind == ExprAST::Kind::Ident &&
        scopes_[scopeId].paramStrs.count(fmtE->name)) {
      recordSymbolRef(scopeId,
                      {lookupParamSymbolId(scopeId, fmtE->name), fmtE->loc,
                       fmtE->name, 0, false});
    }
    if (fmtE->kind == ExprAST::Kind::Error) {
      for (size_t i = 1; i < st->simArgs.size(); ++i)
        analyzeExpr(st->simArgs[i].get(), /*inConcat=*/false, scopeId);
      return;
    }
    auto fmtOpt = resolveConstStringArg(fmtE, scopes_[scopeId].paramStrs);
    if (!fmtOpt.has_value()) {
      diag_.error("E4012", "sema", fmtE->loc,
                  "expected string literal format in '_" + st->lhsName + "'");
      return;
    }
    task.formatStr = std::move(*fmtOpt);
    if (hasSimRadixFormatSpec(task.formatStr)) {
      // @req NSX-6.3-007
      addReqOnce("NSX-6.3-007");
    }
    firstExprIdx = 1;
  }
  for (size_t i = firstExprIdx; i < st->simArgs.size(); ++i) {
    const ExprAST *argE = st->simArgs[i].get();
    auto ai = analyzeExpr(argE, /*inConcat=*/false, scopeId);
    if (ai.kind == ExprEvalInfo::Kind::ConstReal) {
      diag_.error("E4012", "sema", argE->loc,
                  "real expression cannot be passed directly to '_" +
                      st->lhsName + "'");
    }
    task.argAsts.push_back(argE);
    if (!isDeadBranch && ai.kind != ExprEvalInfo::Kind::Invalid &&
        ai.kind != ExprEvalInfo::Kind::ConstReal) {
      task.preLoweredArgs.push_back(
          lowerExpr(argE, scopeId, simTaskArgWidth(ai)));
    }
  }
  if (st->lhsName == "monitor" && task.argAsts.empty()) {
    diag_.error("E2001", "sema", st->loc,
                "'_monitor' requires at least one value expression");
    return;
  }
  if (!isDeadBranch)
    simTasks_.push_back(std::move(task));
}

void ModuleElaborator::collectBlockStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    GuardPathKey &pathKey, bool isDeadBranch, bool isRegionBody) {
  // @req NSX-1.2-010
  // @req NSX-3.2-001
  // @req NSX-3.2-002
  addReq("NSX-1.2-010");
  addReqOnce("NSX-3.2-001");
  addReqOnce("NSX-3.2-002");
  unsigned prevCD = currentCondDepth_;
  currentCondDepth_ = static_cast<unsigned>(condStack.size());
  int prevFsm = currentFsmId_;
  FsmOwner prevOwner = currentRegionOwner_;
  const bool hasLocalFsmDecl = blockStartsWithLocalFsmDecl(st->stmts);
  if (hasLocalFsmDecl) {
    currentRegionOwner_ = isRegionBody ? prevOwner : FsmOwner::ParBlock;
    currentFsmId_ = -1;
  }

  bool seenStmtInBlock = false;
  for (const auto &s : st->stmts) {
    if (s->kind == StmtAST::Kind::Decl) {
      if (seenStmtInBlock && !thisModuleHasError()) {
        addReq("EBNF-012");
        diag_.error(
            "E2001", "parse", s->loc,
            "internal declaration must appear before statements in parallel block");
      }
      registerDeclItem(s->declItem, scopeId);
    } else {
      if (!seenStmtInBlock && hasLocalFsmDecl && currentFsmId_ >= 0) {
        finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
        if (scopeId == 0)
          regionFsmByStmt_[st] = currentFsmId_;
      }
      seenStmtInBlock = true;
      collectStmt(s.get(), {scopeId, condStack, pathKey, isDeadBranch});
    }
  }
  if (!seenStmtInBlock && hasLocalFsmDecl && currentFsmId_ >= 0) {
    finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
    if (scopeId == 0)
      regionFsmByStmt_[st] = currentFsmId_;
  }

  currentFsmId_ = prevFsm;
  currentRegionOwner_ = prevOwner;
  currentCondDepth_ = prevCD;
}

void ModuleElaborator::collectIfStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    GuardPathKey &pathKey, bool isDeadBranch) {
  analyzeExpr(st->cond.get(), /*inConcat=*/false, scopeId);
  collectExprSideEffects(st->cond.get(), scopeId, condStack, pathKey,
                         isDeadBranch);
  unsigned sid = nextStmtId_++;
  auto constT = evalConstCondTruth(st->cond.get(), scopeId, /*useLsb0=*/false);
  bool prevProcCond = inProcCond_;
  if (!currentProcFq_.empty() && inSeqDepth_ == 0)
    inProcCond_ = true;

  // @req NSX-3.2-003
  addReqOnce("NSX-3.2-003");
  if (st->elseBranch) {
    // @req NSX-3.2-004
    addReqOnce("NSX-3.2-004");
  } else {
    // @req NSX-3.2-005
    addReqOnce("NSX-3.2-005");
  }
  condStack.push_back({st->cond.get(), scopeId, "", false, false});
  if (!constT.has_value())
    freezeCondStack(condStack, st->loc);
  bool thenDead = isDeadBranch || (constT.has_value() && !*constT);
  bool pushThenKey = !constT.has_value();
  if (pushThenKey) {
    mutexStmtIds_.insert(sid);
    pathKey.emplace_back(sid, 0);
  }
  // Note: constant-false dead branches still run name/type checks cleanly (NSX-5.2-013)
  if (constT.has_value() && !*constT) {
    // @req NSX-5.2-013
    addReq("NSX-5.2-013");
  }
  if (constT.has_value()) {
    // @req NSX-5.2-010
    // @req NSX-5.2-011
    addReq("NSX-5.2-010");
    addReq("NSX-5.2-011");
  } else {
    // @req NSX-5.2-012
    addReq("NSX-5.2-012");
  }
  collectStmt(st->thenBranch.get(), {scopeId, condStack, pathKey, thenDead});
  if (pushThenKey)
    pathKey.pop_back();
  condStack.pop_back();

  if (st->elseBranch) {
    condStack.push_back({st->cond.get(), scopeId, "", true, false});
    bool elseDead = isDeadBranch || (constT.has_value() && *constT);
    bool pushElseKey = !constT.has_value();
    if (pushElseKey) {
      mutexStmtIds_.insert(sid);
      pathKey.emplace_back(sid, 1);
    }
    collectStmt(st->elseBranch.get(), {scopeId, condStack, pathKey, elseDead});
    if (pushElseKey)
      pathKey.pop_back();
    condStack.pop_back();
  }
  inProcCond_ = prevProcCond;
}

void ModuleElaborator::collectAltStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    GuardPathKey &pathKey, bool isDeadBranch) {
  // @req NSX-3.2-006
  // @req NSX-3.2-010
  // @req NSX-3.2-013
  // @req NSX-3.2-015
  // @req NSX-3.2-016
  // @req NSX-5.3-020
  addReq("NSX-3.2-006");
  addReq("NSX-3.2-013");
  addReq("NSX-3.2-015");
  addReq("NSX-3.2-016");
  addReq("NSX-5.3-020");
  StmtWalkCtx ctx{scopeId, condStack, pathKey, isDeadBranch};
  analyzeGuardedBranchConds(st, ctx);
  unsigned sid = nextStmtId_++;
  mutexStmtIds_.insert(sid);
  bool prevProcCond = inProcCond_;
  if (!currentProcFq_.empty() && inSeqDepth_ == 0)
    inProcCond_ = true;
  size_t origCondLen = condStack.size();
  bool priorAlwaysTrue = false;
  for (size_t k = 0; k < st->branches.size(); ++k) {
    for (size_t j = 0; j < k; ++j)
      condStack.push_back(
          {st->branches[j].cond.get(), scopeId, "", true, true});
    if (collectGuardedBranchArm(st->branches[k], sid, static_cast<unsigned>(k),
                                priorAlwaysTrue, ctx))
      priorAlwaysTrue = true;
    condStack.resize(origCondLen);
  }
  collectGuardedElseBranch(st, sid, origCondLen, priorAlwaysTrue, ctx);
  inProcCond_ = prevProcCond;
}

void ModuleElaborator::collectAnyStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    GuardPathKey &pathKey, bool isDeadBranch) {
  // @req NSX-3.2-007
  // @req NSX-3.2-014
  // @req NSX-3.2-018
  // @req NSX-3.2-019
  addReq("NSX-3.2-007");
  addReq("NSX-3.2-014");
  addReq("NSX-3.2-015");
  addReq("NSX-3.2-016");
  addReq("NSX-5.3-021");
  if (st->branches.size() >= 2) {
    addReqOnce("NSX-3.2-018");
    addReqOnce("NSX-3.2-019");
  }
  StmtWalkCtx ctx{scopeId, condStack, pathKey, isDeadBranch};
  analyzeGuardedBranchConds(st, ctx);
  unsigned sid = nextStmtId_++;
  size_t origCondLen = condStack.size();
  bool anyAlwaysTrue = false;
  for (size_t k = 0; k < st->branches.size(); ++k) {
    if (collectGuardedBranchArm(st->branches[k], sid, static_cast<unsigned>(k),
                                /*blockedByPrior=*/false, ctx))
      anyAlwaysTrue = true;
    condStack.resize(origCondLen);
  }
  collectGuardedElseBranch(st, sid, origCondLen, anyAlwaysTrue, ctx);
}

void ModuleElaborator::analyzeGuardedBranchConds(const StmtAST *st,
                                                 const StmtWalkCtx &ctx) {
  for (const auto &br : st->branches) {
    analyzeExpr(br.cond.get(), /*inConcat=*/false, ctx.scopeId);
    collectExprSideEffects(br.cond.get(), ctx.scopeId, ctx.condStack,
                           ctx.pathKey, ctx.isDeadBranch);
  }
}

bool ModuleElaborator::collectGuardedBranchArm(const GuardedBranchAST &branch,
                                               unsigned sid, unsigned armIdx,
                                               bool blockedByPrior,
                                               const StmtWalkCtx &ctx) {
  ctx.condStack.push_back({branch.cond.get(), ctx.scopeId, "", false, true});
  auto constT =
      evalConstCondTruth(branch.cond.get(), ctx.scopeId, /*useLsb0=*/true);
  bool armDead =
      ctx.isDeadBranch || blockedByPrior || (constT.has_value() && !*constT);
  bool unconditionalThis = !blockedByPrior && constT.has_value() && *constT;
  if (!unconditionalThis)
    ctx.pathKey.emplace_back(sid, armIdx);
  collectStmt(branch.body.get(),
              {ctx.scopeId, ctx.condStack, ctx.pathKey, armDead});
  if (!unconditionalThis)
    ctx.pathKey.pop_back();
  return unconditionalThis;
}

void ModuleElaborator::collectGuardedElseBranch(const StmtAST *st, unsigned sid,
                                                size_t origCondLen,
                                                bool hasAlwaysTrueArm,
                                                const StmtWalkCtx &ctx) {
  if (!st->elseBranch)
    return;
  addReq("NSX-3.2-010");
  for (const auto &br : st->branches)
    ctx.condStack.push_back({br.cond.get(), ctx.scopeId, "", true, true});
  bool elseDead = ctx.isDeadBranch || hasAlwaysTrueArm;
  ctx.pathKey.emplace_back(sid, static_cast<unsigned>(st->branches.size()));
  collectStmt(st->elseBranch.get(),
              {ctx.scopeId, ctx.condStack, ctx.pathKey, elseDead});
  ctx.pathKey.pop_back();
  ctx.condStack.resize(origCondLen);
}

void ModuleElaborator::collectIncDecStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    const GuardPathKey &pathKey, bool isDeadBranch) {
  if (!st->incDecExpr || st->incDecExpr->name == "<invalid>") {
    analyzeExpr(nullptr, /*inConcat=*/false, scopeId);
    collectExprSideEffects(nullptr, scopeId, condStack, pathKey, isDeadBranch);
    return;
  }
  const bool isInc = isIncrementOp(st->incDecExpr->incDecOp);
  const int32_t delta = isInc ? 1 : -1;
  const auto opKind = isInc ? CoreExpr::Kind::Add : CoreExpr::Kind::Sub;
  std::string fq = qualify(scopeId, st->incDecExpr->name);
  auto it = syms_.find(fq);
  const SourceLoc &idLoc = st->incDecExpr->idx1Loc.file.empty()
                               ? st->loc
                               : st->incDecExpr->idx1Loc;
  if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Integer) {
    recordSymbolRef(scopeId,
                    {it->second.symbolId, idLoc, st->incDecExpr->name,
                     it->second.width, true});
    if (it->second.isPoisoned)
      return;
    if (!it->second.intHasVal) {
      diag_.error("E3016", "sema", st->loc,
                  "unassigned 'integer' '" + st->incDecExpr->name + "'");
    } else if (!isDeadBranch) {
      it->second.intVal = static_cast<int32_t>(
          static_cast<uint32_t>(it->second.intVal) +
          static_cast<uint32_t>(delta));
      ++elabEpoch_;
    }
    return;
  }
  if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Variable) {
    recordSymbolRef(scopeId,
                    {it->second.symbolId, idLoc, st->incDecExpr->name,
                     it->second.width, true});
    if (it->second.isPoisoned)
      return;
    if (!isDeadBranch) {
      auto oldV = it->second.varBinding;
      if (!oldV)
        oldV = makeConst(it->second.width, FeAPInt(256, 0), st->loc);
      auto op = std::make_shared<CoreExpr>();
      op->kind = opKind;
      op->width = it->second.width;
      op->loc = st->loc;
      op->args = {std::move(oldV),
                  makeConst(it->second.width, FeAPInt(256, 1), st->loc)};
      bindVariableValue(fq, op, condStack, pathKey, scopeId, st->loc);
    }
    return;
  }
  analyzeExpr(st->incDecExpr.get(), /*inConcat=*/false, scopeId);
  collectExprSideEffects(st->incDecExpr.get(), scopeId, condStack, pathKey,
                         isDeadBranch);
}

bool ModuleElaborator::appendUnpackStructVarTarget(
    const StmtAST *st, const ExprAST *te, const std::string &fq,
    const SymbolEntry &sym, std::vector<UnpackLeafTarget> &leaves) {
  if (sym.structArrayLen > 0) {
    diag_.error("E4016", "sema", te->loc,
                "struct array '" + te->name + "' requires an index");
    return false;
  }
  if (sym.structIsReg != st->isSync) {
    diag_.error("E4012", "sema", st->opLoc,
                st->isSync
                    ? ("cannot use synchronous ':=' on struct wire '" +
                       te->name + "'")
                    : ("cannot use combinational '=' on struct reg '" +
                       te->name + "'"));
    return false;
  }
  addReq("NSX-1.5-021");
  const auto &layout = structDefs_.at(sym.structName);
  for (const auto &ml : layout.members)
    leaves.push_back({false, fq + "__m__" + ml.name, ml.width, te->loc});
  return true;
}

bool ModuleElaborator::appendUnpackIdentTarget(
    const StmtAST *st, const ExprAST *te, unsigned scopeId,
    std::vector<UnpackLeafTarget> &leaves) {
  std::string fq = qualify(scopeId, te->name);
  auto it = syms_.find(fq);
  if (it == syms_.end()) {
    addReq("NSX-A.2-019");
    diag_.error("E4021", "sema", te->loc,
                "undeclared target identifier '" + te->name + "'");
    return false;
  }
  recordSymbolRef(
      scopeId, {it->second.symbolId, te->loc, te->name, it->second.width, true});
  if (it->second.isPoisoned ||
      it->second.kind == SymbolEntry::Kind::PoisonedInstance) {
    return false;
  }
  auto k = it->second.kind;
  if (k == SymbolEntry::Kind::Mem) {
    addReq("NSX-3.1-020");
    diag_.error("E4011", "sema", te->loc,
                "unindexed write to memory '" + te->name +
                    "' is not allowed");
    return false;
  }
  if (k == SymbolEntry::Kind::StructVar)
    return appendUnpackStructVarTarget(st, te, fq, it->second, leaves);
  if (k == SymbolEntry::Kind::Reg) {
    if (st->isSync) {
      leaves.push_back({false, fq, it->second.width, te->loc});
      return true;
    }
    diag_.error("E4012", "sema", st->opLoc,
                "cannot use combinational '=' on register '" + te->name + "'");
    return false;
  }
  if (k == SymbolEntry::Kind::Input || k == SymbolEntry::Kind::FuncIn) {
    addReq("NSX-1.3-001");
    addReq("NSX-A.2-023");
    diag_.error("E4013", "sema", st->opLoc,
                "cannot assign to input port '" + te->name + "'");
    return false;
  }
  if (k == SymbolEntry::Kind::FuncOut || k == SymbolEntry::Kind::FuncSelf ||
      k == SymbolEntry::Kind::Integer) {
    diag_.error("E4012", "sema", te->loc,
                "cannot use target '" + te->name + "' in '.{...} ='");
    return false;
  }
  if (k == SymbolEntry::Kind::Variable) {
    leaves.push_back({true, fq, it->second.width, te->loc});
    return true;
  }
  if (k == SymbolEntry::Kind::Wire || k == SymbolEntry::Kind::Output ||
      k == SymbolEntry::Kind::Inout) {
    if (st->isSync) {
      diag_.error("E4012", "sema", st->opLoc,
                  "cannot use synchronous ':=' on combinational signal '" +
                      te->name + "'");
      return false;
    }
    leaves.push_back({false, fq, it->second.width, te->loc});
    return true;
  }
  diag_.error("E4012", "sema", te->loc,
              "invalid target '" + te->name + "' in '.{...} ='");
  return false;
}

bool ModuleElaborator::appendUnpackMemberTarget(
    const StmtAST *st, const ExprAST *te, unsigned scopeId,
    std::vector<UnpackLeafTarget> &leaves) {
  auto rc =
      tryResolveChildExpr(te->children[0].get(), scopeId, /*emitDiag=*/true);
  if (rc.poisoned)
    return false;
  if (rc.valid) {
    std::string childFq = rc.instPrefix + "__" + te->name;
    auto mit = syms_.find(childFq);
    if (mit == syms_.end()) {
      if (!rc.decl->hasParseError) {
        addReq("NSX-5.3-002");
        diag_.error("E4021", "sema", te->loc,
                    "child module '" + rc.decl->name + "' has no port '" +
                        te->name + "'");
      }
      return false;
    }
    recordSymbolRef(scopeId,
                    {mit->second.symbolId, te->loc, te->name,
                     mit->second.width, true});
    if (mit->second.isPoisoned)
      return false;
    if (mit->second.role == "child_input" ||
        mit->second.role == "child_inout") {
      addReq("NSX-1.3-002");
      leaves.push_back({false, childFq, mit->second.width, te->loc});
      return true;
    }
    addReq("NSX-1.3-002");
    diag_.error("E4013", "sema", te->loc,
                "cannot drive child module port '" + te->name + "'");
    return false;
  }
  auto rs =
      tryResolveStructElem(te->children[0].get(), scopeId, /*emitDiag=*/true);
  if (!rs.matched) {
    if (te->children[0]->kind != ExprAST::Kind::Error)
      diag_.error("E4016", "sema", te->loc, "invalid member assignment target");
    return false;
  }
  if (!rs.valid)
    return false;
  const auto *ml = rs.layout->findMember(te->name);
  if (!ml) {
    if (!rs.layout->hasParseError &&
        !rs.layout->poisonedMembers.count(te->name)) {
      // @req NSX-5.3-008
      addReq("NSX-1.2-012");
      addReq("NSX-5.3-008");
      diag_.error("E4021", "sema", te->loc,
                  "struct '" + rs.layout->name + "' has no member '" +
                      te->name + "'");
    }
    return false;
  }
  recordSymbolRef(scopeId, {ml->symbolId, te->loc, te->name, ml->width, true});
  if (ml->isPoisoned)
    return false;
  if (rs.isReg) {
    diag_.error("E4012", "sema", st->opLoc,
                "cannot use combinational '=' on struct reg member '" +
                    te->name + "'");
    return false;
  }
  addReq("NSX-1.5-022");
  addReq("NSX-2.4-019");
  addReq("NSX-3.1-022");
  leaves.push_back({false, rs.elemFq + "__m__" + ml->name, ml->width, te->loc});
  return true;
}

bool ModuleElaborator::appendUnpackTarget(
    const StmtAST *st, const ExprAST *te, unsigned scopeId,
    std::vector<UnpackLeafTarget> &leaves) {
  if (!te || te->kind == ExprAST::Kind::Error)
    return false;
  if (te->kind == ExprAST::Kind::Ident)
    return appendUnpackIdentTarget(st, te, scopeId, leaves);
  if (te->kind == ExprAST::Kind::MemberAccess && !te->children.empty())
    return appendUnpackMemberTarget(st, te, scopeId, leaves);
  addReq("NSX-2.4-018");
  addReq("NSX-A.2-024");
  addReq("NSX-3.1-020");
  diag_.error("E4011", "sema", te->loc, "invalid target in '.{...} ='");
  return false;
}

void ModuleElaborator::collectUnpackAssignStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    const GuardPathKey &pathKey, bool isDeadBranch) {
  // @req NSX-3.1-035
  // @req NSX-3.1-036
  addReq("NSX-3.1-035");
  addReq("NSX-3.1-036");
  std::vector<UnpackLeafTarget> leaves;
  bool targetsOk = true;
  for (const auto &te : st->lhsUnpackTargets) {
    if (!appendUnpackTarget(st, te.get(), scopeId, leaves))
      targetsOk = false;
  }

  auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
  collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                         isDeadBranch);
  if (rhsInfo.kind == ExprEvalInfo::Kind::ConstReal) {
    diag_.error(
        "E4012", "sema", exprOrStmtLoc(st->rhs.get(), st->loc),
        "real expression must be converted with '_int(...)' before assignment");
    return;
  }
  if (!targetsOk || leaves.empty() ||
      rhsInfo.kind == ExprEvalInfo::Kind::Invalid)
    return;

  unsigned totalW = 0;
  for (const auto &lf : leaves)
    totalW += lf.width;
  if (totalW == 0)
    return;

  std::string unpackW = allocCtrlWire("__unpack", st->loc, scopeId, totalW);
  {
    RawGuardedStmt ugs;
    ugs.conds = condStack;
    ugs.pathKey = pathKey;
    ugs.dead = isDeadBranch;
    ugs.rhs = st->rhs.get();
    ugs.rhsScopeId = scopeId;
    ugs.loc = st->loc;
    prepareGuardedStmt(ugs, totalW);
    addCombOrInoutWrite(unpackW, std::move(ugs));
  }

  auto unpackRef = makeWireRef(unpackW, st->loc, totalW);
  unsigned curMsb = totalW;
  // @req NSX-2.4-010
  addReq("NSX-2.4-010");
  for (const auto &lf : leaves) {
    unsigned msb = curMsb - 1;
    unsigned lsb = curMsb - lf.width;
    curMsb -= lf.width;
    auto sl = std::make_shared<CoreExpr>();
    sl->kind = CoreExpr::Kind::Slice;
    sl->width = lf.width;
    sl->msbIdx = msb;
    sl->lsbIdx = lsb;
    sl->loc = lf.loc;
    sl->args.push_back(unpackRef);

    if (lf.isVariable) {
      if (!isDeadBranch)
        bindVariableValue(lf.fq, sl, condStack, pathKey, scopeId, lf.loc);
    } else {
      addReq("NSX-3.1-005");
      addReq("NSX-3.1-025");
      addReq("NSX-A.2-021");
      RawGuardedStmt lgs;
      lgs.conds = condStack;
      lgs.pathKey = pathKey;
      lgs.dead = isDeadBranch;
      lgs.preLoweredRhs = sl;
      lgs.loc = lf.loc;
      if (elabEpoch_ > 0 || inSimInit_)
        freezeCondStack(lgs.conds, lf.loc);
      if (st->isSync) {
        combDeps_.try_emplace(lf.fq);
        regWrites_[lf.fq].push_back(std::move(lgs));
      } else {
        addCombOrInoutWrite(lf.fq, std::move(lgs));
      }
    }
  }
}

ModuleElaborator::LhsResolveStatus ModuleElaborator::resolveChildPortLhs(
    const StmtAST *st, const ExprAST *lhs, unsigned scopeId,
    const ResolvedChild &rc, AssignTargetInfo &out) {
  std::string childFq = rc.instPrefix + "__" + lhs->name;
  auto mit = syms_.find(childFq);
  if (mit == syms_.end()) {
    if (rc.decl->hasParseError) {
      analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      return LhsResolveStatus::Handled;
    }
    addReq("NSX-5.3-002");
    diag_.error("E4021", "sema", lhs->loc,
                "child module '" + rc.decl->name + "' has no port '" +
                    lhs->name + "'");
    return LhsResolveStatus::Failed;
  }
  recordSymbolRef(
      scopeId, {mit->second.symbolId, lhs->loc, lhs->name, mit->second.width, true});
  if (mit->second.isPoisoned) {
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
    return LhsResolveStatus::Handled;
  }
  if (mit->second.role != "child_input" && mit->second.role != "child_inout") {
    addReq("NSX-1.3-002");
    diag_.error("E4013", "sema", lhs->loc,
                "cannot drive child module port '" + lhs->name + "'");
    return LhsResolveStatus::Failed;
  }
  // @req NSX-1.3-002
  // @req NSX-3.1-004
  // @req NSX-3.1-015
  addReq("NSX-1.3-002");
  addReqOnce("NSX-3.1-004");
  addReqOnce("NSX-3.1-015");
  if (st->isSync) {
    diag_.error("E4012", "sema", st->opLoc,
                "child port '" + lhs->name + "' must use '='");
    return LhsResolveStatus::Failed;
  }
  out.targetFq = childFq;
  return LhsResolveStatus::Ready;
}

ModuleElaborator::LhsResolveStatus ModuleElaborator::resolveMemberAccessLhs(
    const StmtAST *st, const ExprAST *lhs, unsigned scopeId,
    AssignTargetInfo &out) {
  auto rc =
      tryResolveChildExpr(lhs->children[0].get(), scopeId, /*emitDiag=*/true);
  if (rc.poisoned) {
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
    return LhsResolveStatus::Handled;
  }
  if (rc.valid)
    return resolveChildPortLhs(st, lhs, scopeId, rc, out);
  auto rs =
      tryResolveStructElem(lhs->children[0].get(), scopeId, /*emitDiag=*/true);
  if (!rs.matched) {
    if (lhs->children[0]->kind == ExprAST::Kind::Error) {
      analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      return LhsResolveStatus::Handled;
    }
    diag_.error("E4016", "sema", lhs->loc, "invalid member assignment target");
    return LhsResolveStatus::Failed;
  }
  if (!rs.valid)
    return LhsResolveStatus::Failed;
  const auto *ml = rs.layout->findMember(lhs->name);
  if (!ml) {
    if (rs.layout->hasParseError ||
        rs.layout->poisonedMembers.count(lhs->name)) {
      analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      return LhsResolveStatus::Handled;
    }
    addReq("NSX-1.2-012");
    addReq("NSX-5.3-008");
    diag_.error("E4021", "sema", lhs->loc,
                "struct '" + rs.layout->name + "' has no member '" + lhs->name +
                    "'");
    return LhsResolveStatus::Failed;
  }
  recordSymbolRef(scopeId, {ml->symbolId, lhs->loc, lhs->name, ml->width, true});
  if (ml->isPoisoned) {
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
    return LhsResolveStatus::Handled;
  }
  // @req NSX-1.5-022
  // @req NSX-2.4-019
  // @req NSX-3.1-022
  addReq("NSX-1.5-022");
  addReq("NSX-2.4-019");
  addReq("NSX-3.1-022");
  out.targetFq = rs.elemFq + "__m__" + ml->name;
  if (!st->isSync && rs.isReg) {
    diag_.error("E4012", "sema", st->opLoc,
                "cannot use combinational '=' on struct reg member '" +
                    lhs->name + "'; use ':='");
    return LhsResolveStatus::Failed;
  }
  if (st->isSync && !rs.isReg) {
    diag_.error("E4012", "sema", st->opLoc,
                "cannot use synchronous ':=' on struct wire member '" +
                    lhs->name + "'; use '='");
    return LhsResolveStatus::Failed;
  }
  return LhsResolveStatus::Ready;
}

void ModuleElaborator::collectVariableBitAssign(
    const StmtAST *st, const ExprAST *lhs, const std::string &baseFq,
    unsigned varWidth, const StmtAssignCtx &ctx) {
  // @req NSX-2.4-020
  // @req NSX-3.1-023
  // @req NSX-5.1-016
  addReq("NSX-2.4-020");
  addReq("NSX-3.1-023");
  addReq("NSX-5.1-016");
  if (st->isSync) {
    diag_.error("E4012", "sema", st->opLoc,
                "variable bit assignment must use '='");
    return;
  }
  bool hadIdxErr = false;
  auto idxOpt =
      evalConstIntExprChecked(lhs->children[1].get(), ctx.scopeId, true, hadIdxErr);
  auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
  if (!idxOpt || *idxOpt < 0 || static_cast<unsigned>(*idxOpt) >= varWidth) {
    if (!hadIdxErr)
      diag_.error("E4015", "sema", lhs->idx1Loc,
                  "variable bit index out of range");
    return;
  }
  if (!ctx.isDeadBranch && rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
      rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
    collectExprSideEffects(st->rhs.get(), ctx.scopeId, ctx.condStack,
                           ctx.pathKey, ctx.isDeadBranch);
    auto bitIdx = static_cast<unsigned>(*idxOpt);
    auto partV = lowerExpr(st->rhs.get(), ctx.scopeId, 1);
    bindVariableSlice(baseFq, {bitIdx, bitIdx}, partV, ctx.guard(), st->loc);
  }
}

ModuleElaborator::LhsResolveStatus ModuleElaborator::resolveBitSelectLhs(
    const StmtAST *st, const ExprAST *lhs, const StmtAssignCtx &ctx,
    AssignTargetInfo &out) {
  std::string baseFq = qualify(ctx.scopeId, lhs->children[0]->name);
  auto it = syms_.find(baseFq);
  if (it == syms_.end()) {
    addReq("NSX-A.2-019");
    diag_.error("E4021", "sema", lhs->children[0]->loc,
                "undeclared target identifier '" + lhs->children[0]->name +
                    "'");
    return LhsResolveStatus::Failed;
  }
  recordSymbolRef(ctx.scopeId,
                  {it->second.symbolId, lhs->children[0]->loc,
                   lhs->children[0]->name, it->second.width, true});
  if (it->second.isPoisoned ||
      it->second.kind == SymbolEntry::Kind::PoisonedInstance) {
    analyzeExpr(lhs->children[1].get(), /*inConcat=*/false, ctx.scopeId);
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
    return LhsResolveStatus::Handled;
  }
  if (it->second.kind == SymbolEntry::Kind::Mem) {
    out.isMemTarget = true;
    out.memTargetFq = baseFq;
    out.memAddrExpr = lhs->children[1].get();
    if (st->lhsHasBitSelect) {
      addReq("NSX-3.1-020");
      diag_.error("E4011", "sema", lhs->loc,
                  "partial bit write to memory word is not allowed");
      return LhsResolveStatus::Failed;
    }
    if (!st->isSync) {
      diag_.error("E4012", "sema", st->opLoc, "memory write must use ':='");
      return LhsResolveStatus::Failed;
    }
    return LhsResolveStatus::Ready;
  }
  if (it->second.kind == SymbolEntry::Kind::StructVar &&
      it->second.structArrayLen > 0) {
    auto rs = tryResolveStructElem(lhs, ctx.scopeId, /*emitDiag=*/true);
    if (!rs.valid)
      return LhsResolveStatus::Failed;
    if (!st->isSync && rs.isReg) {
      diag_.error("E4012", "sema", st->opLoc,
                  "struct register array element write must use ':='");
      return LhsResolveStatus::Failed;
    }
    if (st->isSync && !rs.isReg) {
      diag_.error("E4012", "sema", st->opLoc,
                  "struct wire array element write must use '='");
      return LhsResolveStatus::Failed;
    }
    out.isWholeStructTarget = true;
    out.structLayout = rs.layout;
    out.structElemFq = rs.elemFq;
    out.structIsReg = rs.isReg;
    return LhsResolveStatus::Ready;
  }
  if (it->second.kind == SymbolEntry::Kind::Variable) {
    collectVariableBitAssign(st, lhs, baseFq, it->second.width, ctx);
    return LhsResolveStatus::Handled;
  }
  // @req NSX-2.4-018
  // @req NSX-A.2-024
  // @req NSX-3.1-020
  // @req NSX-3.1-021
  addReq("NSX-2.4-018");
  addReq("NSX-A.2-024");
  addReq("NSX-3.1-020");
  addReq("NSX-3.1-021");
  diag_.error("E4011", "sema", lhs->loc,
              "partial bit write to '" + lhs->children[0]->name +
                  "' is not allowed");
  return LhsResolveStatus::Failed;
}

ModuleElaborator::LhsResolveStatus ModuleElaborator::resolveSliceLhs(
    const StmtAST *st, const ExprAST *lhs, const StmtAssignCtx &ctx) {
  std::string baseFq = qualify(ctx.scopeId, lhs->children[0]->name);
  auto it = syms_.find(baseFq);
  if (it != syms_.end()) {
    recordSymbolRef(ctx.scopeId,
                    {it->second.symbolId, lhs->children[0]->loc,
                     lhs->children[0]->name, it->second.width, true});
    if (it->second.isPoisoned ||
        it->second.kind == SymbolEntry::Kind::PoisonedInstance) {
      analyzeExpr(lhs->children[1].get(), /*inConcat=*/false, ctx.scopeId);
      analyzeExpr(lhs->children[2].get(), /*inConcat=*/false, ctx.scopeId);
      analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
      return LhsResolveStatus::Handled;
    }
  }
  if (it == syms_.end() || it->second.kind != SymbolEntry::Kind::Variable) {
    addReq("NSX-2.4-018");
    addReq("NSX-A.2-024");
    addReq("NSX-3.1-020");
    diag_.error("E4011", "sema", lhs->loc,
                "partial bit or slice write is not allowed");
    return LhsResolveStatus::Failed;
  }
  // @req NSX-2.4-020
  // @req NSX-3.1-023
  // @req NSX-5.1-016
  addReq("NSX-2.4-020");
  addReq("NSX-3.1-023");
  addReq("NSX-5.1-016");
  if (st->isSync) {
    diag_.error("E4012", "sema", st->opLoc,
                "variable slice assignment must use '='");
    return LhsResolveStatus::Handled;
  }
  bool hadI1Err = false;
  bool hadI2Err = false;
  auto i1Opt =
      evalConstIntExprChecked(lhs->children[1].get(), ctx.scopeId, true, hadI1Err);
  auto i2Opt =
      evalConstIntExprChecked(lhs->children[2].get(), ctx.scopeId, true, hadI2Err);
  auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
  if (!i1Opt || !i2Opt || *i1Opt < 0 || *i2Opt < 0 ||
      static_cast<unsigned>(*i1Opt) >= it->second.width ||
      static_cast<unsigned>(*i2Opt) >= it->second.width) {
    if (!hadI1Err && !hadI2Err)
      diag_.error("E4015", "sema", lhs->idx1Loc,
                  "variable slice bounds out of range");
    return LhsResolveStatus::Handled;
  }
  if (!ctx.isDeadBranch && rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
      rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
    collectExprSideEffects(st->rhs.get(), ctx.scopeId, ctx.condStack,
                           ctx.pathKey, ctx.isDeadBranch);
    auto b1 = static_cast<unsigned>(*i1Opt);
    auto b2 = static_cast<unsigned>(*i2Opt);
    unsigned hi = std::max(b1, b2);
    unsigned lo = std::min(b1, b2);
    unsigned sliceW = hi - lo + 1;
    auto partV = lowerExpr(st->rhs.get(), ctx.scopeId, sliceW);
    if (b1 < b2 && sliceW > 1)
      partV = reverseSliceBits(partV, sliceW, st->loc);
    bindVariableSlice(baseFq, {hi, lo}, partV, ctx.guard(), st->loc);
  }
  return LhsResolveStatus::Handled;
}

void ModuleElaborator::assignCombIntegerOrVar(const StmtAST *st,
                                              SymbolEntry &sym,
                                              const std::string &fq,
                                              const StmtGuardCtx &ctx) {
  auto rInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
  if (sym.kind == SymbolEntry::Kind::Integer) {
    // @req NSX-5.1-002
    // @req NSX-5.1-006
    // @req NSX-5.1-009
    // @req NSX-5.1-010
    addReq("NSX-5.1-002");
    addReq("NSX-5.1-006");
    addReqOnce("NSX-5.1-009");
    addReqOnce("NSX-5.1-010");
    if (rInfo.kind == ExprEvalInfo::Kind::Invalid)
      return;
    if (rInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
      // @req NSX-5.1-007
      // @req NSX-5.3-012
      addReq("NSX-5.1-007");
      addReq("NSX-5.3-012");
      diag_.error(
          "E3015", "sema", exprOrStmtLoc(st->rhs.get(), st->loc),
          "right-hand side of 'integer' assignment must be an elaboration-time integer");
      if (!ctx.isDeadBranch) {
        sym.intHasVal = true;
        sym.intAssignedByStmt = true;
        sym.intVal = 0;
        ++elabEpoch_;
      }
      return;
    }
    if (!ctx.isDeadBranch) {
      sym.intHasVal = true;
      sym.intAssignedByStmt = true;
      sym.intVal = static_cast<int32_t>(rInfo.intVal.trunc(32).getSExtValue());
      ++elabEpoch_;
    }
    return;
  }

  // @req NSX-5.1-014
  // @req NSX-5.1-015
  // @req NSX-5.1-017
  // @req NSX-5.1-018
  addReq("NSX-5.1-014");
  addReq("NSX-5.1-015");
  addReqOnce("NSX-5.1-017");
  if (rInfo.kind == ExprEvalInfo::Kind::Invalid)
    return;
  if (rInfo.kind == ExprEvalInfo::Kind::ConstReal) {
    diag_.error(
        "E4012", "sema", exprOrStmtLoc(st->rhs.get(), st->loc),
        "real value must be converted with '_int(...)' before assignment");
    return;
  }
  if (!ctx.isDeadBranch) {
    auto val = lowerExpr(st->rhs.get(), ctx.scopeId, sym.width);
    bindVariableValue(fq, val, ctx.condStack, ctx.pathKey, ctx.scopeId,
                      st->loc);
  }
}

ModuleElaborator::LhsResolveStatus
ModuleElaborator::resolveCombScalarIdentLhs(const StmtAST *st,
                                            const ScalarIdentTarget &ident,
                                            const StmtGuardCtx &ctx,
                                            AssignTargetInfo &out) {
  // @req NSX-1.4-002
  // @req NSX-2.2-016
  // @req NSX-3.1-004
  // @req NSX-3.1-005
  // @req NSX-3.1-025
  // @req NSX-A.2-021
  addReq("NSX-A.2-021");
  auto kind = ident.sym.kind;
  if (kind == SymbolEntry::Kind::Reg) {
    // @req NSX-A.3-003
    // @req NSX-A.3-004
    addReq("NSX-A.3-003");
    addReq("NSX-A.3-004");
    diag_.error("E4012", "sema", st->opLoc,
                "cannot use combinational '=' on register '" + ident.targetRaw +
                    "'; use ':='");
    return LhsResolveStatus::Failed;
  }
  if (kind == SymbolEntry::Kind::Input || kind == SymbolEntry::Kind::FuncIn) {
    // @req NSX-A.2-023
    addReq("NSX-1.3-001");
    addReq("NSX-A.2-023");
    diag_.error("E4013", "sema", st->opLoc,
                "cannot assign to input port '" + ident.targetRaw + "'");
    return LhsResolveStatus::Failed;
  }
  if (kind == SymbolEntry::Kind::FuncOut ||
      kind == SymbolEntry::Kind::FuncSelf) {
    diag_.error("E4012", "sema", st->opLoc,
                "cannot directly assign control port '" + ident.targetRaw +
                    "'");
    return LhsResolveStatus::Failed;
  }
  if (kind == SymbolEntry::Kind::Integer ||
      kind == SymbolEntry::Kind::Variable) {
    assignCombIntegerOrVar(st, ident.sym, ident.fq, ctx);
    return LhsResolveStatus::Handled;
  }
  addReqOnce("NSX-1.4-002");
  addReqOnce("NSX-2.2-016");
  addReqOnce("NSX-3.1-004");
  addReqOnce("NSX-3.1-025");
  out.targetFq = ident.fq;
  return LhsResolveStatus::Ready;
}

ModuleElaborator::LhsResolveStatus ModuleElaborator::resolveSyncScalarIdentLhs(
    const StmtAST *st, SymbolEntry::Kind kind, const std::string &targetRaw,
    const std::string &fq, AssignTargetInfo &out) {
  // @req NSX-2.2-015
  // @req NSX-3.1-008
  // @req NSX-A.2-022
  addReq("NSX-A.2-022");
  if (kind == SymbolEntry::Kind::Input || kind == SymbolEntry::Kind::FuncIn) {
    addReq("NSX-A.2-023");
    diag_.error("E4013", "sema", st->opLoc,
                "cannot write to input port '" + targetRaw + "'");
    return LhsResolveStatus::Failed;
  }
  if (kind != SymbolEntry::Kind::Reg) {
    // Elaboration-time integer and variable targets also reject ':=':
    // @req NSX-5.1-002
    // @req NSX-5.1-006
    // @req NSX-5.1-007
    // @req NSX-5.1-009
    // @req NSX-5.1-010
    // @req NSX-5.1-014
    // @req NSX-5.1-015
    // @req NSX-5.1-017
    // @req NSX-5.1-018
    // @req NSX-5.3-012
    diag_.error("E4012", "sema", st->opLoc,
                "synchronous ':=' target '" + targetRaw +
                    "' must be a register or memory word");
    return LhsResolveStatus::Failed;
  }
  addReqOnce("NSX-2.2-015");
  addReqOnce("NSX-3.1-008");
  out.targetFq = fq;
  return LhsResolveStatus::Ready;
}

ModuleElaborator::LhsResolveStatus ModuleElaborator::resolveIdentLhs(
    const StmtAST *st, const ExprAST *lhs, const StmtGuardCtx &ctx,
    AssignTargetInfo &out) {
  std::string targetRaw = lhs ? lhs->name : st->lhsName;
  std::string fq = qualify(ctx.scopeId, targetRaw);
  auto it = syms_.find(fq);
  if (it == syms_.end()) {
    // @req NSX-A.2-019
    addReq("NSX-A.2-019");
    diag_.error("E4021", "sema", st->lhsLoc,
                "undeclared target identifier '" + targetRaw + "'");
    return LhsResolveStatus::Failed;
  }
  recordSymbolRef(ctx.scopeId,
                  {it->second.symbolId, st->lhsLoc, targetRaw,
                   it->second.width, true});
  if (it->second.isPoisoned ||
      it->second.kind == SymbolEntry::Kind::PoisonedInstance) {
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
    return LhsResolveStatus::Handled;
  }
  if (it->second.kind == SymbolEntry::Kind::Mem) {
    addReq("NSX-3.1-020");
    diag_.error("E4011", "sema", st->lhsLoc,
                "unindexed write to memory '" + targetRaw +
                    "' is not allowed");
    return LhsResolveStatus::Failed;
  }
  if (it->second.kind == SymbolEntry::Kind::StructVar) {
    if (it->second.structArrayLen > 0) {
      diag_.error("E4016", "sema", st->lhsLoc,
                  "struct array '" + targetRaw + "' requires an index");
      return LhsResolveStatus::Failed;
    }
    if (!st->isSync && it->second.structIsReg) {
      diag_.error("E4012", "sema", st->opLoc,
                  "cannot use combinational '=' on struct reg '" + targetRaw +
                      "'; use ':='");
      return LhsResolveStatus::Failed;
    }
    if (st->isSync && !it->second.structIsReg) {
      diag_.error("E4012", "sema", st->opLoc,
                  "cannot use synchronous ':=' on struct wire '" + targetRaw +
                      "'; use '='");
      return LhsResolveStatus::Failed;
    }
    // @req NSX-1.5-021
    addReq("NSX-1.5-021");
    out.isWholeStructTarget = true;
    out.structLayout = &structDefs_.at(it->second.structName);
    out.structElemFq = fq;
    out.structIsReg = it->second.structIsReg;
    return LhsResolveStatus::Ready;
  }
  if (!st->isSync) {
    return resolveCombScalarIdentLhs(st, {it->second, targetRaw, fq}, ctx, out);
  }
  return resolveSyncScalarIdentLhs(st, it->second.kind, targetRaw, fq, out);
}

ModuleElaborator::LhsResolveStatus ModuleElaborator::resolveAssignLhs(
    const StmtAST *st, const StmtAssignCtx &ctx, AssignTargetInfo &out) {
  const ExprAST *lhs = st->lhsExpr.get();
  if (lhs && lhs->kind == ExprAST::Kind::Error) {
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
    return LhsResolveStatus::Handled;
  }
  if (lhs && lhs->kind == ExprAST::Kind::MemberAccess)
    return resolveMemberAccessLhs(st, lhs, ctx.scopeId, out);
  if (lhs &&
      (lhs->kind == ExprAST::Kind::BitSelect ||
       lhs->kind == ExprAST::Kind::Slice) &&
      !lhs->children.empty() && lhs->children[0]->kind == ExprAST::Kind::Error) {
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, ctx.scopeId);
    return LhsResolveStatus::Handled;
  }
  if (lhs && lhs->kind == ExprAST::Kind::BitSelect &&
      lhs->children.size() == 2 &&
      lhs->children[0]->kind == ExprAST::Kind::Ident) {
    return resolveBitSelectLhs(st, lhs, ctx, out);
  }
  if (lhs && lhs->kind == ExprAST::Kind::Slice && lhs->children.size() == 3 &&
      lhs->children[0]->kind == ExprAST::Kind::Ident) {
    return resolveSliceLhs(st, lhs, ctx);
  }
  if (lhs && lhs->kind != ExprAST::Kind::Ident) {
    addReq("NSX-2.4-018");
    addReq("NSX-A.2-024");
    addReq("NSX-3.1-020");
    diag_.error("E4011", "sema", lhs->loc,
                "partial bit or slice write is not allowed");
    return LhsResolveStatus::Failed;
  }
  return resolveIdentLhs(st, lhs, ctx.guard(), out);
}

void ModuleElaborator::emitMemAssignWrite(const StmtAST *st,
                                          const StmtGuardCtx &ctx,
                                          const AssignTargetInfo &target,
                                          const ExprEvalInfo &rhsInfo) {
  // @req NSX-1.4-010
  // @req NSX-3.1-012
  // @req NSX-3.1-028
  // @req NSX-3.1-029
  addReq("NSX-1.4-010");
  addReq("NSX-3.1-012");
  addReq("NSX-3.1-028");
  addReq("NSX-3.1-029");
  combDeps_.try_emplace(target.memTargetFq);
  RawMemWrite mw;
  mw.conds = ctx.condStack;
  mw.pathKey = ctx.pathKey;
  mw.dead = ctx.isDeadBranch;
  mw.addr = target.memAddrExpr;
  mw.addrScopeId = ctx.scopeId;
  mw.rhs = st->rhs.get();
  mw.rhsScopeId = ctx.scopeId;
  mw.loc = st->loc;
  const auto ai = getCachedInfo(target.memAddrExpr, ctx.scopeId);
  if (ai.kind == ExprEvalInfo::Kind::UnsizedInt) {
    mw.hasConstAddr = true;
    mw.constAddr = ai.intVal;
  } else if (target.memAddrExpr &&
             target.memAddrExpr->kind == ExprAST::Kind::BitsLit &&
             !target.memAddrExpr->hasZ) {
    mw.hasConstAddr = true;
    mw.constAddr = FeAPInt(target.memAddrExpr->bitWidth,
                               target.memAddrExpr->hexVal.empty()
                                   ? "0"
                                   : target.memAddrExpr->hexVal,
                               16);
  }
  if ((elabEpoch_ > 0 || inSimInit_) && !ctx.isDeadBranch) {
    freezeCondStack(mw.conds, st->loc);
    unsigned minAddrW = std::max(
        1U,
        log2Ceil32(std::max(2U, syms_.at(target.memTargetFq).memDepth)));
    if (ai.kind == ExprEvalInfo::Kind::UnsizedInt && !ai.intVal.isNegative()) {
      unsigned aw =
          std::max({minAddrW, 1U, ai.intVal.getActiveBits()});
      mw.preLoweredAddr = lowerExpr(target.memAddrExpr, ctx.scopeId, aw);
    } else if (ai.kind == ExprEvalInfo::Kind::SizedSig) {
      mw.preLoweredAddr = lowerExpr(target.memAddrExpr, ctx.scopeId, ai.w.s);
    }
    if (rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
        rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
      mw.preLoweredRhs = lowerExpr(st->rhs.get(), ctx.scopeId,
                                   syms_.at(target.memTargetFq).width);
    }
  }
  memWrites_[target.memTargetFq].push_back(std::move(mw));
}

void ModuleElaborator::emitWholeStructAssignWrite(
    const StmtAST *st, unsigned scopeId, const std::vector<CondTerm> &condStack,
    const GuardPathKey &pathKey, bool isDeadBranch,
    const AssignTargetInfo &target) {
  for (const auto &ml : target.structLayout->members) {
    std::string mFq = target.structElemFq + "__m__" + ml.name;
    RawGuardedStmt gs;
    gs.conds = condStack;
    gs.pathKey = pathKey;
    gs.dead = isDeadBranch;
    gs.rhs = st->rhs.get();
    gs.rhsScopeId = scopeId;
    gs.loc = st->loc;
    gs.sliceMsb = static_cast<int>(ml.msb);
    gs.sliceLsb = static_cast<int>(ml.lsb);
    gs.sliceSrcW = target.structLayout->totalWidth;
    prepareGuardedStmt(gs, ml.width);
    if (!target.structIsReg) {
      addReq("NSX-3.1-005");
      addCombOrInoutWrite(mFq, std::move(gs));
    } else {
      combDeps_.try_emplace(mFq);
      regWrites_[mFq].push_back(std::move(gs));
    }
  }
}

void ModuleElaborator::collectAssignStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    const GuardPathKey &pathKey, bool isDeadBranch) {
  if (st->isLhsUnpack) {
    collectUnpackAssignStmt(st, scopeId, condStack, pathKey, isDeadBranch);
    return;
  }

  StmtAssignCtx actx{scopeId, condStack, pathKey, isDeadBranch};
  AssignTargetInfo target;
  LhsResolveStatus status = resolveAssignLhs(st, actx, target);
  if (status == LhsResolveStatus::Handled)
    return;

  if (target.memAddrExpr)
    analyzeExpr(target.memAddrExpr, /*inConcat=*/false, scopeId);
  auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
  if (status != LhsResolveStatus::Ready)
    return;

  if (target.memAddrExpr)
    collectExprSideEffects(target.memAddrExpr, scopeId, condStack, pathKey,
                           isDeadBranch);
  collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                         isDeadBranch);

  if (target.isMemTarget && target.memAddrExpr) {
    emitMemAssignWrite(st, actx.guard(), target, rhsInfo);
    return;
  }
  if (target.isWholeStructTarget && target.structLayout) {
    emitWholeStructAssignWrite(st, scopeId, condStack, pathKey, isDeadBranch,
                               target);
    return;
  }

  RawGuardedStmt gs;
  gs.conds = condStack;
  gs.pathKey = pathKey;
  gs.dead = isDeadBranch;
  gs.rhs = st->rhs.get();
  gs.rhsScopeId = scopeId;
  gs.loc = st->loc;

  if (rhsInfo.kind == ExprEvalInfo::Kind::ConstReal) {
    diag_.error(
        "E4012", "sema", exprOrStmtLoc(st->rhs.get(), st->loc),
        "real expression must be converted with '_int(...)' before assignment");
    return;
  }
  makeGuardedExprWrite(target.targetFq, st->isSync, gs,
                       syms_.at(target.targetFq).width);
}

void ModuleElaborator::collectStmt(const StmtAST *st, const StmtWalkCtx &ctx) {
  if (!st || st->kind == StmtAST::Kind::EmptyStep)
    return;

  switch (st->kind) {
  case StmtAST::Kind::EmptyStep:
    return;
  case StmtAST::Kind::Generate:
    collectGenerateStmt(st, ctx);
    return;
  case StmtAST::Kind::SimInit:
    collectSimInitStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                       ctx.isDeadBranch, ctx.allowFunc);
    return;
  case StmtAST::Kind::SimDelay:
    collectSimDelayStmt(st);
    return;
  case StmtAST::Kind::ReadMem:
    collectReadMemStmt(st, ctx.scopeId, ctx.isDeadBranch);
    return;
  case StmtAST::Kind::SimTask:
    collectSimTaskStmt(st, ctx.scopeId, ctx.condStack, ctx.isDeadBranch);
    return;
  case StmtAST::Kind::Decl:
    diag_.error(
        "E2001", "parse", st->loc,
        "internal declaration is only permitted at the start of a module or parallel block");
    registerDeclItem(st->declItem, ctx.scopeId);
    return;
  case StmtAST::Kind::Block:
    collectBlockStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                     ctx.isDeadBranch, ctx.isRegionBody);
    return;
  case StmtAST::Kind::Seq:
    collectSeqStmt(st, ctx.scopeId, ctx.condStack, ctx.isDeadBranch);
    return;
  case StmtAST::Kind::While:
  case StmtAST::Kind::For:
    addReq("NSX-3.3-022");
    diag_.error(
        "E4012", "sema", st->loc,
        "loop statements ('while'/'for') are only permitted directly inside 'seq'");
    return;
  case StmtAST::Kind::LabelDef:
    diag_.error("E2001", "parse", st->loc,
                "position label is only permitted inside 'seq'");
    return;
  case StmtAST::Kind::ProcBody:
    collectProcBodyStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                        ctx.isDeadBranch, ctx.allowFunc);
    return;
  case StmtAST::Kind::StateBody:
    collectStateBodyStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                         ctx.isDeadBranch);
    return;
  case StmtAST::Kind::Goto:
    collectGotoStmt(st, ctx.condStack, ctx.pathKey, ctx.isDeadBranch);
    return;
  case StmtAST::Kind::Finish:
    collectFinishStmt(st, ctx.scopeId, ctx.condStack);
    return;
  case StmtAST::Kind::If:
    collectIfStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                  ctx.isDeadBranch);
    return;
  case StmtAST::Kind::Alt:
    collectAltStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                   ctx.isDeadBranch);
    return;
  case StmtAST::Kind::Any:
    collectAnyStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                   ctx.isDeadBranch);
    return;
  case StmtAST::Kind::FuncBody:
    collectFuncBodyStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                        ctx.isDeadBranch, ctx.allowFunc);
    return;
  case StmtAST::Kind::Return:
    collectReturnStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                      ctx.isDeadBranch);
    return;
  case StmtAST::Kind::Call:
    analyzeExpr(st->callExpr.get(), /*inConcat=*/false, ctx.scopeId);
    collectExprSideEffects(st->callExpr.get(), ctx.scopeId, ctx.condStack,
                           ctx.pathKey, ctx.isDeadBranch);
    return;
  case StmtAST::Kind::IncDec:
    collectIncDecStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                      ctx.isDeadBranch);
    return;
  case StmtAST::Kind::Assign:
    collectAssignStmt(st, ctx.scopeId, ctx.condStack, ctx.pathKey,
                      ctx.isDeadBranch);
    return;
  default:
    return;
  }
}

} // namespace nsx::fe::sema_detail
