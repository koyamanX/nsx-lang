// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

namespace nsx::fe::sema_detail {

void ModuleElaborator::addCombOrInoutWrite(const std::string &targetFq, RawGuardedStmt gs) {
  auto it = syms_.find(targetFq);
  if (it == syms_.end())
    return;
  if (it->second.kind == SymbolEntry::Kind::Inout || it->second.isInoutWire) {
    for (const auto &ct : gs.conds) {
      if (ct.preLoweredCond)
        collectCoreExprDeps(
            ct.preLoweredCond.get(),
            combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                          ? it->second.resolvedWire
                          : targetFq]);
      else if (!ct.directWireFq.empty())
        combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                      ? it->second.resolvedWire
                      : targetFq]
            .insert(ct.directWireFq);
      else
        collectDeps(ct.expr, ct.scopeId,
                    combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                                  ? it->second.resolvedWire
                                  : targetFq]);
    }
    if (gs.preLoweredRhs)
      collectCoreExprDeps(
          gs.preLoweredRhs.get(),
          combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                        ? it->second.resolvedWire
                        : targetFq]);
    else
      collectDeps(gs.rhs, gs.rhsScopeId,
                  combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                                ? it->second.resolvedWire
                                : targetFq]);
    inoutDrives_[targetFq].push_back(std::move(gs));
  } else {
    for (const auto &ct : gs.conds) {
      if (ct.preLoweredCond)
        collectCoreExprDeps(ct.preLoweredCond.get(), combDeps_[targetFq]);
      else if (!ct.directWireFq.empty())
        combDeps_[targetFq].insert(ct.directWireFq);
      else
        collectDeps(ct.expr, ct.scopeId, combDeps_[targetFq]);
    }
    if (gs.preLoweredRhs)
      collectCoreExprDeps(gs.preLoweredRhs.get(), combDeps_[targetFq]);
    else
      collectDeps(gs.rhs, gs.rhsScopeId, combDeps_[targetFq]);
    combWrites_[targetFq].push_back(std::move(gs));
  }
}

void ModuleElaborator::freezeCondStack(std::vector<CondTerm> &conds, const SourceLoc &loc) {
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
    const std::shared_ptr<CoreExpr> &oldVal, unsigned varW,
    unsigned hi, unsigned lo, const std::shared_ptr<CoreExpr> &newPart,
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

void ModuleElaborator::prepareGuardedStmt(RawGuardedStmt &gs, unsigned targetW) {
  if (elabEpoch_ == 0 && !inSimInit_)
    return;
  freezeCondStack(gs.conds, gs.loc);
  if (gs.rhs && !gs.preLoweredRhs) {
    auto ri = getCachedInfo(gs.rhs, gs.rhsScopeId);
    if (ri.kind != ExprEvalInfo::Kind::Invalid &&
        ri.kind != ExprEvalInfo::Kind::ConstReal) {
      if (gs.sliceMsb >= 0) {
        auto full = lowerExpr(gs.rhs, gs.rhsScopeId, gs.sliceSrcW);
        auto sl = std::make_shared<CoreExpr>();
        sl->kind = CoreExpr::Kind::Slice;
        sl->width = targetW;
        sl->msbIdx = static_cast<unsigned>(gs.sliceMsb);
        sl->lsbIdx = static_cast<unsigned>(gs.sliceLsb);
        sl->loc = gs.loc;
        sl->args.push_back(std::move(full));
        gs.preLoweredRhs = std::move(sl);
      } else {
        gs.preLoweredRhs = lowerExpr(gs.rhs, gs.rhsScopeId, targetW);
      }
    }
  }
}

bool ModuleElaborator::condStackHasRuntimeBranch(const std::vector<CondTerm> &conds,
                               size_t declDepth) {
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

void ModuleElaborator::bindVariableValue(const std::string &fq,
                       const std::shared_ptr<CoreExpr> &valExpr,
                       const std::vector<CondTerm> &condStack,
                       const GuardPathKey &pathKey, unsigned scopeId,
                       const SourceLoc &loc) {
  auto &sym = syms_.at(fq);
  if (condStackHasRuntimeBranch(condStack, sym.varDeclCondDepth)) {
    // @req NSX-5.1-019
    // @req NSX-5.1-020
    // @req NSX-5.1-021
    addReq("NSX-5.1-019");
    addReq("NSX-5.1-020");
    addReq("NSX-5.1-021");
    std::string vw = allocCtrlWire("__var_" + sym.displayName, loc, scopeId, sym.width);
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
void ModuleElaborator::bindVariableSlice(const std::string &fq, unsigned hi, unsigned lo,
                       const std::shared_ptr<CoreExpr> &partV,
                       const std::vector<CondTerm> &condStack,
                       unsigned scopeId, const SourceLoc &loc) {
  auto &sym = syms_.at(fq);
  auto oldV = sym.varBinding
                  ? sym.varBinding
                  : makeConst(sym.width, llvm::APInt(256, 0), loc);
  if (!condStackHasRuntimeBranch(condStack, sym.varDeclCondDepth)) {
    sym.varBinding =
        makeVarSliceSplice(oldV, sym.width, hi, lo, partV, loc);
    ++elabEpoch_;
    return;
  }
  addReq("NSX-5.1-022");
  std::vector<CondTerm> branchConds;
  for (size_t i = sym.varDeclCondDepth; i < condStack.size(); ++i) {
    const auto &ct = condStack[i];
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
  std::string vw =
      allocCtrlWire("__varslice_" + sym.displayName, loc, scopeId, sym.width);
  addDirectCombWrite(vw, nextV, loc);
  collectCoreExprDeps(nextV.get(), combDeps_[vw]);
  sym.varBinding = makeWireRef(vw, loc, sym.width);
  ++elabEpoch_;
}

void ModuleElaborator::makeGuardedExprWrite(const std::string &targetFq, bool isSync,
                          const RawGuardedStmt &gsIn, unsigned targetW) {
  RawGuardedStmt gs = gsIn;
  prepareGuardedStmt(gs, targetW);
  const auto &it = syms_.find(targetFq);
  if (it != syms_.end() && !it->second.funcHasBody &&
      (it->second.kind == SymbolEntry::Kind::FuncIn ||
       it->second.kind == SymbolEntry::Kind::FuncSelf)) {
    // @req NSX-4.1-010
    addReqOnce("NSX-4.1-010");
  }
  if (!isSync) {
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
    addReq("NSX-3.1-005");
    addCombOrInoutWrite(targetFq, std::move(gs));
  } else {
    if (gs.rhs) {
      auto ri = getCachedInfo(gs.rhs, gs.rhsScopeId);
      if (ri.kind == ExprEvalInfo::Kind::UnsizedInt) {
        addReqOnce("NSX-2.1-010");
        addReqOnce("NSX-2.2-004");
        addReqOnce("NSX-5.3-015");
      } else if (ri.kind == ExprEvalInfo::Kind::SizedSig) {
        addReqOnce("NSX-5.3-014");
        if (ri.w.s > targetW)
          addReqOnce("NSX-5.3-016");
      }
    }
    combDeps_.try_emplace(targetFq);
    regWrites_[targetFq].push_back(std::move(gs));
  }
}

void ModuleElaborator::collectStmt(const StmtAST *st, unsigned scopeId,
                 std::vector<CondTerm> &condStack, GuardPathKey &pathKey,
                 bool isDeadBranch, bool allowFunc, bool isRegionBody) {
  if (!st)
    return;
  if (st->kind == StmtAST::Kind::EmptyStep) {
    return;
  }
  if (st->kind == StmtAST::Kind::Generate) {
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
    std::string idxFq = qualify(scopeId, st->lhsName);
    auto it = syms_.find(idxFq);
    if (it == syms_.end()) {
      diag_.error("E4021", "sema", st->lhsLoc,
                  "undeclared index identifier '" + st->lhsName + "' in 'generate'");
      return;
    }
    if (it->second.kind != SymbolEntry::Kind::Integer) {
      diag_.error("E4012", "sema", st->lhsLoc,
                  "'generate' index variable '" + st->lhsName +
                      "' must be declared as 'integer'");
      return;
    }
    auto analyzeElabNoCascade = [&](const ExprAST *ex) {
      size_t baseDiag = diag_.diags.size();
      auto info = analyzeExpr(ex, /*inConcat=*/false, scopeId);
      if (info.kind != ExprEvalInfo::Kind::UnsizedInt &&
          diag_.diags.size() > baseDiag) {
        diag_.diags.erase(
            std::remove_if(diag_.diags.begin() + static_cast<ptrdiff_t>(baseDiag),
                           diag_.diags.end(),
                           [](const Diagnostic &d) {
                             return d.code == "E4018" || d.code == "E4016";
                           }),
            diag_.diags.end());
        diag_.hasError = !diag_.diags.empty();
      }
      return info;
    };
    auto &idxSym = it->second;
    auto initInfo = analyzeElabNoCascade(st->rhs.get());
    if (initInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
      // @req NSX-5.3-011
      addReq("NSX-5.3-011");
      diag_.error("E3002", "sema", st->rhs ? st->rhs->loc : st->loc,
                  "'generate' initializer must evaluate at elaboration time");
      return;
    }
    if (!isDeadBranch) {
      idxSym.intHasVal = true;
      idxSym.intAssignedByStmt = true;
      idxSym.intVal = static_cast<int32_t>(initInfo.intVal.trunc(32).getSExtValue());
      ++elabEpoch_;
    }
    const unsigned kMaxGenIters = 10000;
    unsigned iterCount = 0;
    while (true) {
      auto condInfo = analyzeElabNoCascade(st->cond.get());
      if (condInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
        addReq("NSX-5.3-011");
        diag_.error("E3002", "sema", st->cond ? st->cond->loc : st->loc,
                    "'generate' condition must be computable at elaboration time");
        return;
      }
      if (condInfo.intVal.isZero())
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
      collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                  isDeadBranch, allowFunc, isRegionBody);
      const StmtAST *upd = st->forUpdateStmt.get();
      if (upd && upd->kind == StmtAST::Kind::IncDec && upd->incDecExpr) {
        std::string uFq = qualify(scopeId, upd->incDecExpr->name);
        auto uit = syms_.find(uFq);
        if (uit == syms_.end() || uit->second.kind != SymbolEntry::Kind::Integer ||
            !uit->second.intHasVal) {
          diag_.error("E3002", "sema", upd->loc,
                      "invalid 'generate' increment/decrement update target");
          return;
        }
        if (!isDeadBranch) {
          int32_t delta = (upd->incDecExpr->incDecOp == IncDecKind::PreInc ||
                           upd->incDecExpr->incDecOp == IncDecKind::PostInc)
                              ? 1
                              : -1;
          uit->second.intVal = static_cast<int32_t>(
              static_cast<uint32_t>(uit->second.intVal) +
              static_cast<uint32_t>(delta));
          ++elabEpoch_;
        }
      } else if (upd && upd->kind == StmtAST::Kind::Assign) {
        std::string uFq = qualify(scopeId, upd->lhsName);
        auto uit = syms_.find(uFq);
        if (uit == syms_.end() || uit->second.kind != SymbolEntry::Kind::Integer) {
          diag_.error("E3002", "sema", upd->loc,
                      "'generate' update target must be declared 'integer'");
          return;
        }
        auto uInfo = analyzeElabNoCascade(upd->rhs.get());
        if (uInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
          diag_.error("E3002", "sema", upd->rhs ? upd->rhs->loc : upd->loc,
                      "'generate' update expression must be computable at elaboration time");
          return;
        }
        if (!isDeadBranch) {
          uit->second.intHasVal = true;
          uit->second.intAssignedByStmt = true;
          uit->second.intVal =
              static_cast<int32_t>(uInfo.intVal.trunc(32).getSExtValue());
          ++elabEpoch_;
        }
      } else {
        diag_.error("E3002", "sema", st->loc, "invalid 'generate' update clause");
        return;
      }
      if (isDeadBranch)
        break;
    }
    return;
  }
  if (st->kind == StmtAST::Kind::SimInit) {
    collectSimInitStmt(st, scopeId, condStack, pathKey, isDeadBranch, allowFunc);
    return;
  }
  if (st->kind == StmtAST::Kind::SimDelay) {
    if (!decl_.isSimulation) {
      addReq("NSX-6.3-027");
      addReq("NSX-6.3-032");
      diag_.error("E5001", "sema", st->loc,
                  "'_delay' requires 'declare ... simulation'");
      return;
    }
    diag_.error("E4012", "sema", st->loc,
                "'_delay' is only permitted inside '_init' or 'seq'");
    return;
  }
  if (st->kind == StmtAST::Kind::ReadMem) {
    // @req NSX-6.3-013
    // @req NSX-6.3-014
    // @req NSX-6.3-015
    // @req NSX-6.3-034
    addReq(st->lhsName == "readmemb" ? "NSX-6.3-013" : "NSX-6.3-014");
    if (st->simArgs.size() < 2)
      return;
    std::string fname;
    const ExprAST *fArg = st->simArgs[0].get();
    if (fArg->kind == ExprAST::Kind::StringLit) {
      fname = fArg->name;
    } else if (fArg->kind == ExprAST::Kind::Ident) {
      auto pit = scopes_[scopeId].paramStrs.find(fArg->name);
      if (pit != scopes_[scopeId].paramStrs.end() && pit->second.has_value()) {
        fname = *pit->second;
      } else {
        diag_.error("E5003", "sema", fArg->loc,
                    "expected memory file name string in '_" + st->lhsName + "'");
        return;
      }
    } else {
      diag_.error("E5003", "sema", fArg->loc,
                  "expected memory file name string in '_" + st->lhsName + "'");
      return;
    }
    const ExprAST *mArg = st->simArgs[1].get();
    if (mArg->kind != ExprAST::Kind::Ident) {
      addReq("NSX-6.3-015");
      addReq("NSX-6.3-034");
      diag_.error("E5003", "sema", mArg->loc,
                  "target of '_" + st->lhsName + "' must be a declared 'mem'");
      return;
    }
    std::string mFq = qualify(scopeId, mArg->name);
    auto mit = syms_.find(mFq);
    if (mit == syms_.end() || mit->second.kind != SymbolEntry::Kind::Mem) {
      addReq("NSX-6.3-015");
      addReq("NSX-6.3-034");
      diag_.error("E5003", "sema", mArg->loc,
                  "'" + mArg->name + "' is not a 'mem' in '_" + st->lhsName + "'");
      return;
    }
    int64_t startIdx = 0;
    int64_t endIdx = -1;
    if (st->simArgs.size() >= 3) {
      auto sv = evalConstIntExpr(st->simArgs[2].get(), scopeId);
      if (!sv || *sv < 0) {
        diag_.error("E4010", "sema", st->simArgs[2]->loc,
                    "invalid start index in '_" + st->lhsName + "'");
        return;
      }
      startIdx = *sv;
    }
    if (st->simArgs.size() >= 4) {
      auto ev = evalConstIntExpr(st->simArgs[3].get(), scopeId);
      if (!ev || *ev < startIdx) {
        diag_.error("E4010", "sema", st->simArgs[3]->loc,
                    "invalid end index in '_" + st->lhsName + "'");
        return;
      }
      endIdx = *ev;
    }
    if (!isDeadBranch) {
      // @req NSX-6.3-016
      addReq("NSX-6.3-016");
      loadReadMemFile(fname, st->loc.file, st->lhsName == "readmemb",
                      mit->second, startIdx, endIdx, st->loc);
    }
    return;
  }
  if (st->kind == StmtAST::Kind::SimTask) {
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
    if (st->lhsName == "display") {
      // @req NSX-6.3-005
      // @req NSX-6.3-037
      addReqOnce("NSX-6.3-005");
      if (!regOrder_.empty())
        addReqOnce("NSX-6.3-037");
    } else if (st->lhsName == "write") {
      // @req NSX-6.3-035
      addReqOnce("NSX-6.3-035");
    } else if (st->lhsName == "monitor") {
      // @req NSX-6.3-006
      addReqOnce("NSX-6.3-006");
    } else if (st->lhsName == "finish") {
      // @req NSX-6.3-008
      addReqOnce("NSX-6.3-008");
    } else if (st->lhsName == "stop") {
      // @req NSX-6.3-011
      addReqOnce("NSX-6.3-011");
    }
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
      if (fmtE->kind == ExprAST::Kind::StringLit) {
        task.formatStr = fmtE->name;
      } else if (fmtE->kind == ExprAST::Kind::Ident &&
                 scopes_[scopeId].paramStrs.count(fmtE->name) &&
                 scopes_[scopeId].paramStrs.at(fmtE->name).has_value()) {
        task.formatStr = *scopes_[scopeId].paramStrs.at(fmtE->name);
      } else {
        diag_.error("E4012", "sema", fmtE->loc,
                    "expected string literal format in '_" + st->lhsName + "'");
        return;
      }
      if (task.formatStr.find("%b") != std::string::npos ||
          task.formatStr.find("%o") != std::string::npos ||
          task.formatStr.find("%d") != std::string::npos ||
          task.formatStr.find("%x") != std::string::npos ||
          task.formatStr.find("%c") != std::string::npos) {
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
        unsigned aw = (ai.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : ai.w.s;
        task.preLoweredArgs.push_back(lowerExpr(argE, scopeId, aw));
      }
    }
    if (st->lhsName == "monitor" && task.argAsts.empty()) {
      diag_.error("E2001", "sema", st->loc,
                  "'_monitor' requires at least one value expression");
      return;
    }
    if (!isDeadBranch)
      simTasks_.push_back(std::move(task));
    return;
  }
  if (st->kind == StmtAST::Kind::Decl) {
    diag_.error("E2001", "parse", st->loc,
                "internal declaration is only permitted at the start of a module or parallel block");
    registerDeclItem(st->declItem, scopeId);
    return;
  }
  if (st->kind == StmtAST::Kind::Block) {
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
    bool hasLocalFsmDecl = false;
    for (const auto &s : st->stmts) {
      if (s->kind != StmtAST::Kind::Decl)
        break;
      if (s->declItem.kind == DeclItemAST::Kind::StateName ||
          s->declItem.kind == DeclItemAST::Kind::FirstState) {
        hasLocalFsmDecl = true;
        break;
      }
    }
    if (hasLocalFsmDecl) {
      currentRegionOwner_ = isRegionBody ? prevOwner : FsmOwner::ParBlock;
      currentFsmId_ = -1;
    }

    bool seenStmtInBlock = false;
    for (const auto &s : st->stmts) {
      if (s->kind == StmtAST::Kind::Decl) {
        if (seenStmtInBlock && !diag_.hasError) {
          addReq("EBNF-012");
          diag_.error("E2001", "parse", s->loc,
                      "internal declaration must appear before statements in parallel block");
        }
        registerDeclItem(s->declItem, scopeId);
      } else {
        if (!seenStmtInBlock && hasLocalFsmDecl && currentFsmId_ >= 0)
          finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
        seenStmtInBlock = true;
        collectStmt(s.get(), scopeId, condStack, pathKey, isDeadBranch,
                    /*allowFunc=*/false, /*isRegionBody=*/false);
      }
    }
    if (!seenStmtInBlock && hasLocalFsmDecl && currentFsmId_ >= 0)
      finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);

    currentFsmId_ = prevFsm;
    currentRegionOwner_ = prevOwner;
    currentCondDepth_ = prevCD;
    return;
  }
  if (st->kind == StmtAST::Kind::Seq) {
    collectSeqStmt(st, scopeId, condStack, isDeadBranch);
    return;
  }
  if (st->kind == StmtAST::Kind::While || st->kind == StmtAST::Kind::For) {
    addReq("NSX-3.3-022");
    diag_.error("E4012", "sema", st->loc,
                "loop statements ('while'/'for') are only permitted directly inside 'seq'");
    return;
  }
  if (st->kind == StmtAST::Kind::LabelDef) {
    diag_.error("E2001", "parse", st->loc,
                "position label is only permitted inside 'seq'");
    return;
  }
  if (st->kind == StmtAST::Kind::ProcBody) {
    collectProcBodyStmt(st, scopeId, condStack, pathKey, isDeadBranch, allowFunc);
    return;
  }
  if (st->kind == StmtAST::Kind::StateBody) {
    collectStateBodyStmt(st, scopeId, condStack, pathKey, isDeadBranch);
    return;
  }
  if (st->kind == StmtAST::Kind::Goto) {
    collectGotoStmt(st, condStack, pathKey, isDeadBranch);
    return;
  }
  if (st->kind == StmtAST::Kind::Finish) {
    collectFinishStmt(st, scopeId, condStack);
    return;
  }
  if (st->kind == StmtAST::Kind::If) {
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
      pathKey.push_back({sid, 0});
    }
    if (!thenDead || !constT.has_value()) {
      // Note: constant-false dead branches still run name/type checks cleanly (NSX-5.2-013)
    }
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
    collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey, thenDead,
                false);
    if (pushThenKey)
      pathKey.pop_back();
    condStack.pop_back();

    if (st->elseBranch) {
      condStack.push_back({st->cond.get(), scopeId, "", true, false});
      bool elseDead = isDeadBranch || (constT.has_value() && *constT);
      bool pushElseKey = !constT.has_value();
      if (pushElseKey) {
        mutexStmtIds_.insert(sid);
        pathKey.push_back({sid, 1});
      }
      collectStmt(st->elseBranch.get(), scopeId, condStack, pathKey, elseDead,
                  false);
      if (pushElseKey)
        pathKey.pop_back();
      condStack.pop_back();
    }
    inProcCond_ = prevProcCond;
    return;
  }
  if (st->kind == StmtAST::Kind::Alt) {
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
    for (const auto &br : st->branches) {
      analyzeExpr(br.cond.get(), /*inConcat=*/false, scopeId);
      collectExprSideEffects(br.cond.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
    }
    unsigned sid = nextStmtId_++;
    mutexStmtIds_.insert(sid);
    bool prevProcCond = inProcCond_;
    if (!currentProcFq_.empty() && inSeqDepth_ == 0)
      inProcCond_ = true;
    size_t origCondLen = condStack.size();
    bool priorAlwaysTrue = false;
    for (size_t k = 0; k < st->branches.size(); ++k) {
      for (size_t j = 0; j < k; ++j)
        condStack.push_back({st->branches[j].cond.get(), scopeId, "", true, true});
      condStack.push_back({st->branches[k].cond.get(), scopeId, "", false, true});

      auto constT = evalConstCondTruth(st->branches[k].cond.get(), scopeId,
                                       /*useLsb0=*/true);
      bool armDead =
          isDeadBranch || priorAlwaysTrue || (constT.has_value() && !*constT);
      bool unconditionalThis =
          !priorAlwaysTrue && constT.has_value() && *constT;
      if (unconditionalThis)
        priorAlwaysTrue = true;
      if (!unconditionalThis)
        pathKey.push_back({sid, static_cast<unsigned>(k)});
      collectStmt(st->branches[k].body.get(), scopeId, condStack, pathKey,
                  armDead, false);
      if (!unconditionalThis)
        pathKey.pop_back();
      condStack.resize(origCondLen);
    }
    if (st->elseBranch) {
      addReq("NSX-3.2-010");
      for (size_t j = 0; j < st->branches.size(); ++j)
        condStack.push_back({st->branches[j].cond.get(), scopeId, "", true, true});
      bool elseDead = isDeadBranch || priorAlwaysTrue;
      pathKey.push_back({sid, static_cast<unsigned>(st->branches.size())});
      collectStmt(st->elseBranch.get(), scopeId, condStack, pathKey, elseDead,
                  false);
      pathKey.pop_back();
      condStack.resize(origCondLen);
    }
    inProcCond_ = prevProcCond;
    return;
  }
  if (st->kind == StmtAST::Kind::Any) {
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
    for (const auto &br : st->branches) {
      analyzeExpr(br.cond.get(), /*inConcat=*/false, scopeId);
      collectExprSideEffects(br.cond.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
    }
    unsigned sid = nextStmtId_++;
    size_t origCondLen = condStack.size();
    bool anyAlwaysTrue = false;
    for (size_t k = 0; k < st->branches.size(); ++k) {
      condStack.push_back({st->branches[k].cond.get(), scopeId, "", false, true});
      auto constT = evalConstCondTruth(st->branches[k].cond.get(), scopeId,
                                       /*useLsb0=*/true);
      bool armDead = isDeadBranch || (constT.has_value() && !*constT);
      bool unconditionalThis = constT.has_value() && *constT;
      if (unconditionalThis)
        anyAlwaysTrue = true;
      if (!unconditionalThis)
        pathKey.push_back({sid, static_cast<unsigned>(k)});
      collectStmt(st->branches[k].body.get(), scopeId, condStack, pathKey,
                  armDead, false);
      if (!unconditionalThis)
        pathKey.pop_back();
      condStack.resize(origCondLen);
    }
    if (st->elseBranch) {
      addReq("NSX-3.2-010");
      for (size_t j = 0; j < st->branches.size(); ++j)
        condStack.push_back({st->branches[j].cond.get(), scopeId, "", true, true});
      bool elseDead = isDeadBranch || anyAlwaysTrue;
      pathKey.push_back({sid, static_cast<unsigned>(st->branches.size())});
      collectStmt(st->elseBranch.get(), scopeId, condStack, pathKey, elseDead,
                  false);
      pathKey.pop_back();
      condStack.resize(origCondLen);
    }
    return;
  }
  if (st->kind == StmtAST::Kind::FuncBody) {
    collectFuncBodyStmt(st, scopeId, condStack, pathKey, isDeadBranch, allowFunc);
    return;
  }
  if (st->kind == StmtAST::Kind::Return) {
    collectReturnStmt(st, scopeId, condStack, pathKey, isDeadBranch);
    return;
  }
  if (st->kind == StmtAST::Kind::Call) {
    analyzeExpr(st->callExpr.get(), /*inConcat=*/false, scopeId);
    collectExprSideEffects(st->callExpr.get(), scopeId, condStack, pathKey,
                           isDeadBranch);
    return;
  }
  if (st->kind == StmtAST::Kind::IncDec) {
    if (st->incDecExpr) {
      std::string fq = qualify(scopeId, st->incDecExpr->name);
      auto it = syms_.find(fq);
      if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Integer) {
        if (!it->second.intHasVal) {
          diag_.error("E3016", "sema", st->loc,
                      "unassigned 'integer' '" + st->incDecExpr->name + "'");
        } else if (!isDeadBranch) {
          int32_t d = (st->incDecExpr->incDecOp == IncDecKind::PreInc ||
                       st->incDecExpr->incDecOp == IncDecKind::PostInc)
                          ? 1
                          : -1;
          it->second.intVal = static_cast<int32_t>(
              static_cast<uint32_t>(it->second.intVal) +
              static_cast<uint32_t>(d));
          ++elabEpoch_;
        }
        return;
      }
      if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Variable) {
        if (!isDeadBranch) {
          auto oldV = it->second.varBinding
                          ? it->second.varBinding
                          : makeConst(it->second.width, llvm::APInt(256, 0), st->loc);
          auto op = std::make_shared<CoreExpr>();
          op->kind = (st->incDecExpr->incDecOp == IncDecKind::PreInc ||
                      st->incDecExpr->incDecOp == IncDecKind::PostInc)
                         ? CoreExpr::Kind::Add
                         : CoreExpr::Kind::Sub;
          op->width = it->second.width;
          op->loc = st->loc;
          op->args = {std::move(oldV),
                      makeConst(it->second.width, llvm::APInt(256, 1), st->loc)};
          bindVariableValue(fq, std::move(op), condStack, pathKey, scopeId, st->loc);
        }
        return;
      }
    }
    analyzeExpr(st->incDecExpr.get(), /*inConcat=*/false, scopeId);
    collectExprSideEffects(st->incDecExpr.get(), scopeId, condStack, pathKey,
                           isDeadBranch);
    return;
  }

  // Assign
  if (st->isLhsUnpack) {
    // @req NSX-3.1-035
    // @req NSX-3.1-036
    addReq("NSX-3.1-035");
    addReq("NSX-3.1-036");
    struct UnpackLeafTarget {
      bool isVariable = false;
      std::string fq;
      unsigned width = 1;
      SourceLoc loc;
    };
    std::vector<UnpackLeafTarget> leaves;
    bool targetsOk = true;
    auto appendTargetExpr = [&](const ExprAST *te) -> bool {
      if (!te)
        return false;
      if (te->kind == ExprAST::Kind::Ident) {
        std::string fq = qualify(scopeId, te->name);
        auto it = syms_.find(fq);
        if (it == syms_.end()) {
          addReq("NSX-A.2-019");
          diag_.error("E4021", "sema", te->loc,
                      "undeclared target identifier '" + te->name + "'");
          return false;
        }
        if (it->second.kind == SymbolEntry::Kind::Mem) {
          addReq("NSX-3.1-020");
          diag_.error("E4011", "sema", te->loc,
                      "unindexed write to memory '" + te->name +
                          "' is not allowed");
          return false;
        }
        if (it->second.kind == SymbolEntry::Kind::StructVar) {
          if (it->second.structArrayLen > 0) {
            diag_.error("E4016", "sema", te->loc,
                        "struct array '" + te->name + "' requires an index");
            return false;
          }
          if (it->second.structIsReg) {
            diag_.error("E4012", "sema", st->opLoc,
                        "cannot use combinational '=' on struct reg '" +
                            te->name + "'");
            return false;
          }
          addReq("NSX-1.5-021");
          const auto &layout = structDefs_.at(it->second.structName);
          for (const auto &ml : layout.members)
            leaves.push_back({false, fq + "__m__" + ml.name, ml.width, te->loc});
          return true;
        }
        auto k = it->second.kind;
        if (k == SymbolEntry::Kind::Reg) {
          diag_.error("E4012", "sema", st->opLoc,
                      "cannot use combinational '=' on register '" +
                          te->name + "'");
          return false;
        }
        if (k == SymbolEntry::Kind::Input || k == SymbolEntry::Kind::FuncIn) {
          addReq("NSX-1.3-001");
          addReq("NSX-A.2-023");
          diag_.error("E4013", "sema", st->opLoc,
                      "cannot assign to input port '" + te->name + "'");
          return false;
        }
        if (k == SymbolEntry::Kind::FuncOut ||
            k == SymbolEntry::Kind::FuncSelf ||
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
          leaves.push_back({false, fq, it->second.width, te->loc});
          return true;
        }
        diag_.error("E4012", "sema", te->loc,
                    "invalid target '" + te->name + "' in '.{...} ='");
        return false;
      }
      if (te->kind == ExprAST::Kind::MemberAccess && !te->children.empty()) {
        auto rc =
            tryResolveChildExpr(te->children[0].get(), scopeId, /*emitDiag=*/true);
        if (rc.poisoned)
          return false;
        if (rc.valid) {
          std::string childFq = rc.instPrefix + "__" + te->name;
          auto mit = syms_.find(childFq);
          if (mit == syms_.end()) {
            addReq("NSX-5.3-002");
            diag_.error("E4021", "sema", te->loc,
                        "child module '" + rc.decl->name + "' has no port '" +
                            te->name + "'");
            return false;
          }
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
        auto rs = tryResolveStructElem(te->children[0].get(), scopeId,
                                       /*emitDiag=*/true);
        if (rs.matched) {
          if (!rs.valid)
            return false;
          const auto *ml = rs.layout->findMember(te->name);
          if (!ml) {
            // @req NSX-5.3-008
            addReq("NSX-1.2-012");
            addReq("NSX-5.3-008");
            diag_.error("E4021", "sema", te->loc,
                        "struct '" + rs.layout->name + "' has no member '" +
                            te->name + "'");
            return false;
          }
          if (rs.isReg) {
            diag_.error("E4012", "sema", st->opLoc,
                        "cannot use combinational '=' on struct reg member '" +
                            te->name + "'");
            return false;
          }
          addReq("NSX-1.5-022");
          addReq("NSX-2.4-019");
          addReq("NSX-3.1-022");
          leaves.push_back(
              {false, rs.elemFq + "__m__" + ml->name, ml->width, te->loc});
          return true;
        }
        diag_.error("E4016", "sema", te->loc,
                    "invalid member assignment target");
        return false;
      }
      addReq("NSX-2.4-018");
      addReq("NSX-A.2-024");
      addReq("NSX-3.1-020");
      diag_.error("E4011", "sema", te->loc,
                  "invalid target in '.{...} ='");
      return false;
    };

    for (const auto &te : st->lhsUnpackTargets) {
      if (!appendTargetExpr(te.get()))
        targetsOk = false;
    }

    auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
    collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                           isDeadBranch);
    if (rhsInfo.kind == ExprEvalInfo::Kind::ConstReal) {
      diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                  "real expression must be converted with '_int(...)' before assignment");
      return;
    }
    if (!targetsOk || leaves.empty() || rhsInfo.kind == ExprEvalInfo::Kind::Invalid)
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
        addCombOrInoutWrite(lf.fq, std::move(lgs));
      }
    }
    return;
  }

  const ExprAST *lhs = st->lhsExpr.get();
  bool lhsOk = false;
  bool isMemTarget = false;
  bool isWholeStructTarget = false;
  std::string targetFq;
  std::string memTargetFq;
  const ExprAST *memAddrExpr = nullptr;
  const StructLayout *structLayout = nullptr;
  std::string structElemFq;
  bool structIsReg = false;

  if (lhs && lhs->kind == ExprAST::Kind::MemberAccess) {
    auto rc = tryResolveChildExpr(lhs->children[0].get(), scopeId,
                                  /*emitDiag=*/true);
    if (rc.poisoned) {
      analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      return;
    }
    if (rc.valid) {
      std::string childFq = rc.instPrefix + "__" + lhs->name;
      auto mit = syms_.find(childFq);
      if (mit == syms_.end()) {
        addReq("NSX-5.3-002");
        diag_.error("E4021", "sema", lhs->loc,
                    "child module '" + rc.decl->name + "' has no port '" +
                        lhs->name + "'");
      } else if (mit->second.role == "child_input" ||
                 mit->second.role == "child_inout") {
        // @req NSX-1.3-002
        // @req NSX-3.1-004
        // @req NSX-3.1-015
        addReq("NSX-1.3-002");
        addReqOnce("NSX-3.1-004");
        addReqOnce("NSX-3.1-015");
        if (st->isSync) {
          diag_.error("E4012", "sema", st->opLoc,
                      "child port '" + lhs->name + "' must use '='");
        } else {
          lhsOk = true;
          targetFq = childFq;
        }
      } else {
        addReq("NSX-1.3-002");
        diag_.error("E4013", "sema", lhs->loc,
                    "cannot drive child module port '" + lhs->name + "'");
      }
    } else {
      auto rs = tryResolveStructElem(lhs->children[0].get(), scopeId,
                                     /*emitDiag=*/true);
      if (rs.matched) {
        if (rs.valid) {
          const auto *ml = rs.layout->findMember(lhs->name);
          if (!ml) {
            addReq("NSX-1.2-012");
            addReq("NSX-5.3-008");
            diag_.error("E4021", "sema", lhs->loc,
                        "struct '" + rs.layout->name + "' has no member '" +
                            lhs->name + "'");
          } else {
            // @req NSX-1.5-022
            // @req NSX-2.4-019
            // @req NSX-3.1-022
            addReq("NSX-1.5-022");
            addReq("NSX-2.4-019");
            addReq("NSX-3.1-022");
            targetFq = rs.elemFq + "__m__" + ml->name;
            if (!st->isSync && rs.isReg) {
              diag_.error("E4012", "sema", st->opLoc,
                          "cannot use combinational '=' on struct reg member '" +
                              lhs->name + "'; use ':='");
            } else if (st->isSync && !rs.isReg) {
              diag_.error("E4012", "sema", st->opLoc,
                          "cannot use synchronous ':=' on struct wire member '" +
                              lhs->name + "'; use '='");
            } else {
              lhsOk = true;
            }
          }
        }
      } else {
        diag_.error("E4016", "sema", lhs->loc,
                    "invalid member assignment target");
      }
    }
  } else if (lhs && lhs->kind == ExprAST::Kind::BitSelect &&
             lhs->children.size() == 2 &&
             lhs->children[0]->kind == ExprAST::Kind::Ident) {
    std::string baseFq = qualify(scopeId, lhs->children[0]->name);
    auto it = syms_.find(baseFq);
    if (it == syms_.end()) {
      addReq("NSX-A.2-019");
      diag_.error("E4021", "sema", lhs->children[0]->loc,
                  "undeclared target identifier '" + lhs->children[0]->name +
                      "'");
    } else if (it->second.kind == SymbolEntry::Kind::Mem) {
      isMemTarget = true;
      memTargetFq = baseFq;
      memAddrExpr = lhs->children[1].get();
      if (st->lhsHasBitSelect) {
        addReq("NSX-3.1-020");
        diag_.error("E4011", "sema", lhs->loc,
                    "partial bit write to memory word is not allowed");
      } else if (!st->isSync) {
        diag_.error("E4012", "sema", st->opLoc,
                    "memory write must use ':='");
      } else {
        lhsOk = true;
      }
    } else if (it->second.kind == SymbolEntry::Kind::StructVar &&
               it->second.structArrayLen > 0) {
      auto rs = tryResolveStructElem(lhs, scopeId, /*emitDiag=*/true);
      if (rs.valid) {
        if (!st->isSync && rs.isReg) {
          diag_.error("E4012", "sema", st->opLoc,
                      "struct register array element write must use ':='");
        } else if (st->isSync && !rs.isReg) {
          diag_.error("E4012", "sema", st->opLoc,
                      "struct wire array element write must use '='");
        } else {
          lhsOk = true;
          isWholeStructTarget = true;
          structLayout = rs.layout;
          structElemFq = rs.elemFq;
          structIsReg = rs.isReg;
        }
      }
    } else if (it->second.kind == SymbolEntry::Kind::Variable) {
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
      auto idxOpt = evalConstIntExpr(lhs->children[1].get(), scopeId);
      auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      if (!idxOpt || *idxOpt < 0 ||
          static_cast<unsigned>(*idxOpt) >= it->second.width) {
        diag_.error("E4015", "sema", lhs->idx1Loc,
                    "variable bit index out of range");
        return;
      }
      if (!isDeadBranch && rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
          rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
        collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                               isDeadBranch);
        unsigned bitIdx = static_cast<unsigned>(*idxOpt);
        auto partV = lowerExpr(st->rhs.get(), scopeId, 1);
        bindVariableSlice(baseFq, bitIdx, bitIdx, partV, condStack, scopeId,
                          st->loc);
      }
      return;
    } else {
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
    }
  } else if (lhs && lhs->kind == ExprAST::Kind::Slice &&
             lhs->children.size() == 3 &&
             lhs->children[0]->kind == ExprAST::Kind::Ident) {
    std::string baseFq = qualify(scopeId, lhs->children[0]->name);
    auto it = syms_.find(baseFq);
    if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Variable) {
      // @req NSX-2.4-020
      // @req NSX-3.1-023
      // @req NSX-5.1-016
      addReq("NSX-2.4-020");
      addReq("NSX-3.1-023");
      addReq("NSX-5.1-016");
      if (st->isSync) {
        diag_.error("E4012", "sema", st->opLoc,
                    "variable slice assignment must use '='");
        return;
      }
      auto i1Opt = evalConstIntExpr(lhs->children[1].get(), scopeId);
      auto i2Opt = evalConstIntExpr(lhs->children[2].get(), scopeId);
      auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      if (!i1Opt || !i2Opt || *i1Opt < 0 || *i2Opt < 0 ||
          static_cast<unsigned>(*i1Opt) >= it->second.width ||
          static_cast<unsigned>(*i2Opt) >= it->second.width) {
        diag_.error("E4015", "sema", lhs->idx1Loc,
                    "variable slice bounds out of range");
        return;
      }
      if (!isDeadBranch && rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
          rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
        collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                               isDeadBranch);
        unsigned b1 = static_cast<unsigned>(*i1Opt);
        unsigned b2 = static_cast<unsigned>(*i2Opt);
        unsigned hi = std::max(b1, b2);
        unsigned lo = std::min(b1, b2);
        unsigned sliceW = hi - lo + 1;
        auto partV = lowerExpr(st->rhs.get(), scopeId, sliceW);
        if (b1 < b2 && sliceW > 1) {
          auto rev = std::make_shared<CoreExpr>();
          rev->kind = CoreExpr::Kind::Concat;
          rev->width = sliceW;
          rev->loc = st->loc;
          for (unsigned k = 0; k < sliceW; ++k) {
            auto sl = std::make_shared<CoreExpr>();
            sl->kind = CoreExpr::Kind::Slice;
            sl->width = 1;
            sl->msbIdx = k;
            sl->lsbIdx = k;
            sl->loc = st->loc;
            sl->args.push_back(partV);
            rev->args.push_back(std::move(sl));
          }
          partV = std::move(rev);
        }
        bindVariableSlice(baseFq, hi, lo, partV, condStack, scopeId, st->loc);
      }
      return;
    }
    addReq("NSX-2.4-018");
    addReq("NSX-A.2-024");
    addReq("NSX-3.1-020");
    diag_.error("E4011", "sema", lhs->loc,
                "partial bit or slice write is not allowed");
  } else if (lhs && lhs->kind != ExprAST::Kind::Ident) {
    addReq("NSX-2.4-018");
    addReq("NSX-A.2-024");
    addReq("NSX-3.1-020");
    diag_.error("E4011", "sema", lhs->loc,
                "partial bit or slice write is not allowed");
  } else {
    std::string targetRaw = lhs ? lhs->name : st->lhsName;
    std::string fq = qualify(scopeId, targetRaw);
    auto it = syms_.find(fq);
    if (it == syms_.end()) {
      // @req NSX-A.2-019
      addReq("NSX-A.2-019");
      diag_.error("E4021", "sema", st->lhsLoc,
                  "undeclared target identifier '" + targetRaw + "'");
    } else if (it->second.kind == SymbolEntry::Kind::Mem) {
      addReq("NSX-3.1-020");
      diag_.error("E4011", "sema", st->lhsLoc,
                  "unindexed write to memory '" + targetRaw + "' is not allowed");
    } else if (it->second.kind == SymbolEntry::Kind::StructVar) {
      if (it->second.structArrayLen > 0) {
        diag_.error("E4016", "sema", st->lhsLoc,
                    "struct array '" + targetRaw + "' requires an index");
      } else if (!st->isSync && it->second.structIsReg) {
        diag_.error("E4012", "sema", st->opLoc,
                    "cannot use combinational '=' on struct reg '" +
                        targetRaw + "'; use ':='");
      } else if (st->isSync && !it->second.structIsReg) {
        diag_.error("E4012", "sema", st->opLoc,
                    "cannot use synchronous ':=' on struct wire '" +
                        targetRaw + "'; use '='");
      } else {
        // @req NSX-1.5-021
        addReq("NSX-1.5-021");
        lhsOk = true;
        isWholeStructTarget = true;
        structLayout = &structDefs_.at(it->second.structName);
        structElemFq = fq;
        structIsReg = it->second.structIsReg;
      }
    } else {
      auto kind = it->second.kind;
      if (!st->isSync) {
        // @req NSX-1.4-002
        // @req NSX-2.2-016
        // @req NSX-3.1-004
        // @req NSX-3.1-005
        // @req NSX-3.1-025
        // @req NSX-A.2-021
        addReq("NSX-A.2-021");
        if (kind == SymbolEntry::Kind::Reg) {
          // @req NSX-A.3-003
          // @req NSX-A.3-004
          addReq("NSX-A.3-003");
          addReq("NSX-A.3-004");
          diag_.error("E4012", "sema", st->opLoc,
                      "cannot use combinational '=' on register '" +
                          targetRaw + "'; use ':='");
        } else if (kind == SymbolEntry::Kind::Input ||
                   kind == SymbolEntry::Kind::FuncIn) {
          // @req NSX-A.2-023
          addReq("NSX-1.3-001");
          addReq("NSX-A.2-023");
          diag_.error("E4013", "sema", st->opLoc,
                      "cannot assign to input port '" + targetRaw + "'");
        } else if (kind == SymbolEntry::Kind::FuncOut ||
                   kind == SymbolEntry::Kind::FuncSelf) {
          diag_.error("E4012", "sema", st->opLoc,
                      "cannot directly assign control port '" + targetRaw +
                          "'");
        } else if (kind == SymbolEntry::Kind::Integer ||
                   kind == SymbolEntry::Kind::Variable) {
          auto rInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
          if (kind == SymbolEntry::Kind::Integer) {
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
              diag_.error("E3015", "sema", st->rhs ? st->rhs->loc : st->loc,
                          "right-hand side of 'integer' assignment must be an elaboration-time integer");
              if (!isDeadBranch) {
                it->second.intHasVal = true;
                it->second.intAssignedByStmt = true;
                it->second.intVal = 0;
                ++elabEpoch_;
              }
              return;
            }
            if (!isDeadBranch) {
              it->second.intHasVal = true;
              it->second.intAssignedByStmt = true;
              it->second.intVal =
                  static_cast<int32_t>(rInfo.intVal.trunc(32).getSExtValue());
              ++elabEpoch_;
            }
          } else {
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
              diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                          "real value must be converted with '_int(...)' before assignment");
              return;
            }
            if (!isDeadBranch) {
              auto val = lowerExpr(st->rhs.get(), scopeId, it->second.width);
              bindVariableValue(fq, val, condStack, pathKey, scopeId, st->loc);
            }
          }
          return;
        } else {
          addReqOnce("NSX-1.4-002");
          addReqOnce("NSX-2.2-016");
          addReqOnce("NSX-3.1-004");
          addReqOnce("NSX-3.1-025");
          lhsOk = true;
          targetFq = fq;
        }
      } else {
        // @req NSX-2.2-015
        // @req NSX-3.1-008
        // @req NSX-A.2-022
        addReq("NSX-A.2-022");
        if (kind == SymbolEntry::Kind::Input ||
            kind == SymbolEntry::Kind::FuncIn) {
          addReq("NSX-A.2-023");
          diag_.error("E4013", "sema", st->opLoc,
                      "cannot write to input port '" + targetRaw + "'");
        } else if (kind != SymbolEntry::Kind::Reg) {
          diag_.error("E4012", "sema", st->opLoc,
                      "synchronous ':=' target '" + targetRaw +
                          "' must be a register or memory word");
        } else if (kind == SymbolEntry::Kind::Integer ||
                   kind == SymbolEntry::Kind::Variable) {
          auto rInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
          if (kind == SymbolEntry::Kind::Integer) {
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
              diag_.error("E3015", "sema", st->rhs ? st->rhs->loc : st->loc,
                          "right-hand side of 'integer' assignment must be an elaboration-time integer");
              if (!isDeadBranch) {
                it->second.intHasVal = true;
                it->second.intAssignedByStmt = true;
                it->second.intVal = 0;
                ++elabEpoch_;
              }
              return;
            }
            if (!isDeadBranch) {
              it->second.intHasVal = true;
              it->second.intAssignedByStmt = true;
              it->second.intVal =
                  static_cast<int32_t>(rInfo.intVal.trunc(32).getSExtValue());
              ++elabEpoch_;
            }
          } else {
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
              diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                          "real value must be converted with '_int(...)' before assignment");
              return;
            }
            if (!isDeadBranch) {
              auto val = lowerExpr(st->rhs.get(), scopeId, it->second.width);
              bindVariableValue(fq, val, condStack, pathKey, scopeId, st->loc);
            }
          }
          return;
        } else {
          addReqOnce("NSX-2.2-015");
          addReqOnce("NSX-3.1-008");
          lhsOk = true;
          targetFq = fq;
        }
      }
    }
  }

  if (memAddrExpr)
    analyzeExpr(memAddrExpr, /*inConcat=*/false, scopeId);
  auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
  (void)rhsInfo;
  if (!lhsOk)
    return;

  if (memAddrExpr)
    collectExprSideEffects(memAddrExpr, scopeId, condStack, pathKey,
                           isDeadBranch);
  collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                         isDeadBranch);

  if (isMemTarget) {
    // @req NSX-1.4-010
    // @req NSX-3.1-012
    // @req NSX-3.1-028
    // @req NSX-3.1-029
    addReq("NSX-1.4-010");
    addReq("NSX-3.1-012");
    addReq("NSX-3.1-028");
    addReq("NSX-3.1-029");
    combDeps_.try_emplace(memTargetFq);
    RawMemWrite mw;
    mw.conds = condStack;
    mw.pathKey = pathKey;
    mw.dead = isDeadBranch;
    mw.addr = memAddrExpr;
    mw.addrScopeId = scopeId;
    mw.rhs = st->rhs.get();
    mw.rhsScopeId = scopeId;
    mw.loc = st->loc;
    const auto ai = getCachedInfo(memAddrExpr, scopeId);
    if (ai.kind == ExprEvalInfo::Kind::UnsizedInt) {
      mw.hasConstAddr = true;
      mw.constAddr = ai.intVal;
    } else if (memAddrExpr->kind == ExprAST::Kind::BitsLit &&
               !memAddrExpr->hasZ) {
      mw.hasConstAddr = true;
      mw.constAddr = llvm::APInt(
          memAddrExpr->bitWidth,
          memAddrExpr->hexVal.empty() ? "0" : memAddrExpr->hexVal, 16);
    }
    if ((elabEpoch_ > 0 || inSimInit_) && !isDeadBranch) {
      freezeCondStack(mw.conds, st->loc);
      unsigned minAddrW = std::max(
          1U, llvm::Log2_32_Ceil(std::max(2U, syms_.at(memTargetFq).memDepth)));
      if (ai.kind == ExprEvalInfo::Kind::UnsizedInt && !ai.intVal.isNegative()) {
        unsigned aw = std::max(minAddrW, std::max(1U, ai.intVal.getActiveBits()));
        mw.preLoweredAddr = lowerExpr(memAddrExpr, scopeId, aw);
      } else if (ai.kind == ExprEvalInfo::Kind::SizedSig) {
        mw.preLoweredAddr = lowerExpr(memAddrExpr, scopeId, ai.w.s);
      }
      if (rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
          rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
        mw.preLoweredRhs = lowerExpr(st->rhs.get(), scopeId, syms_.at(memTargetFq).width);
      }
    }
    memWrites_[memTargetFq].push_back(std::move(mw));
    return;
  }

  if (isWholeStructTarget && structLayout) {
    for (const auto &ml : structLayout->members) {
      std::string mFq = structElemFq + "__m__" + ml.name;
      RawGuardedStmt gs;
      gs.conds = condStack;
      gs.pathKey = pathKey;
      gs.dead = isDeadBranch;
      gs.rhs = st->rhs.get();
      gs.rhsScopeId = scopeId;
      gs.loc = st->loc;
      gs.sliceMsb = static_cast<int>(ml.msb);
      gs.sliceLsb = static_cast<int>(ml.lsb);
      gs.sliceSrcW = structLayout->totalWidth;
      prepareGuardedStmt(gs, ml.width);
      if (!structIsReg) {
        addReq("NSX-3.1-005");
        addCombOrInoutWrite(mFq, std::move(gs));
      } else {
        combDeps_.try_emplace(mFq);
        regWrites_[mFq].push_back(std::move(gs));
      }
    }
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
    diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                "real expression must be converted with '_int(...)' before assignment");
    return;
  }
  makeGuardedExprWrite(targetFq, st->isSync, gs, syms_.at(targetFq).width);
  return;
}

} // namespace nsx::fe::sema_detail
