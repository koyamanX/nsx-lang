// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

namespace nsx::fe::sema_detail {

std::string ModuleElaborator::allocCtrlWire(const std::string &display, const SourceLoc &loc,
                          unsigned scopeId, unsigned width) {
  std::string fq = "__nsx_ctl_" + std::to_string(nextCtrlUid_++) + "_w";
  SymbolEntry se;
  se.kind = SymbolEntry::Kind::Wire;
  se.width = width;
  se.loc = loc;
  se.displayName = display;
  se.declScopeId = scopeId;
  syms_[fq] = std::move(se);
  wireOrder_.push_back(fq);
  return fq;
}

std::string ModuleElaborator::allocCtrlReg(const std::string &display, const SourceLoc &loc,
                         unsigned scopeId, unsigned width,
                         const std::string &initHex,
                         bool hasInit, bool forceNoReset) {
  std::string fq = "__nsx_ctl_" + std::to_string(nextCtrlUid_++) + "_r";
  SymbolEntry se;
  se.kind = SymbolEntry::Kind::Reg;
  se.width = width;
  se.loc = loc;
  se.displayName = display;
  se.declScopeId = scopeId;
  se.clockSignal = scopes_[scopeId].clockSignal;
  se.resetSignal = scopes_[scopeId].resetSignal;
  se.hasReset = forceNoReset ? false : scopes_[scopeId].hasReset;
  se.regHasInit = forceNoReset ? false : hasInit;
  se.powerOnZero = forceNoReset;
  se.initHex = initHex;
  se.initZMaskHex = "0";
  se.initHasZ = false;
  syms_[fq] = std::move(se);
  regOrder_.push_back(fq);
  return fq;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeWireRef(const std::string &fq, const SourceLoc &loc,
                                      unsigned width) {
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Wire;
  e->width = width;
  e->name = fq;
  e->loc = loc;
  return e;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeRegRef(const std::string &fq, const SourceLoc &loc,
                                     unsigned width) {
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Reg;
  e->width = width;
  e->name = fq;
  e->loc = loc;
  return e;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeLogicNot(std::shared_ptr<CoreExpr> a,
                                       const SourceLoc &loc) {
  auto n = std::make_shared<CoreExpr>();
  n->kind = CoreExpr::Kind::Not;
  n->width = 1;
  n->loc = loc;
  n->args.push_back(std::move(a));
  return n;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeLogicAnd(std::shared_ptr<CoreExpr> a,
                                       std::shared_ptr<CoreExpr> b,
                                       const SourceLoc &loc) {
  if (!a) return b;
  if (!b) return a;
  auto n = std::make_shared<CoreExpr>();
  n->kind = CoreExpr::Kind::And;
  n->width = 1;
  n->loc = loc;
  n->args = {std::move(a), std::move(b)};
  return n;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeLogicOr(std::shared_ptr<CoreExpr> a,
                                      std::shared_ptr<CoreExpr> b,
                                      const SourceLoc &loc) {
  if (!a) return b;
  if (!b) return a;
  auto n = std::make_shared<CoreExpr>();
  n->kind = CoreExpr::Kind::Or;
  n->width = 1;
  n->loc = loc;
  n->args = {std::move(a), std::move(b)};
  return n;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeOrList(const std::vector<std::shared_ptr<CoreExpr>> &xs,
                                     const SourceLoc &loc) {
  if (xs.empty())
    return makeConst(1, llvm::APInt(256, 0), loc);
  std::shared_ptr<CoreExpr> acc = xs[0];
  for (size_t i = 1; i < xs.size(); ++i)
    acc = makeLogicOr(acc, xs[i], loc);
  return acc;
}

std::shared_ptr<CoreExpr> ModuleElaborator::cloneWithRegIncDecSubst(const std::shared_ptr<CoreExpr> &e,
                                                  const std::string &regFq,
                                                  int delta, unsigned regW) {
  if (!e)
    return nullptr;
  if (e->kind == CoreExpr::Kind::Reg && e->name == regFq) {
    auto op = std::make_shared<CoreExpr>();
    op->kind = (delta > 0) ? CoreExpr::Kind::Add : CoreExpr::Kind::Sub;
    op->width = regW;
    op->loc = e->loc;
    op->args = {e, makeConst(regW, llvm::APInt(256, 1), e->loc)};
    return op;
  }
  auto copy = std::make_shared<CoreExpr>(*e);
  copy->args.clear();
  for (const auto &a : e->args)
    copy->args.push_back(cloneWithRegIncDecSubst(a, regFq, delta, regW));
  return copy;
}

int ModuleElaborator::ensureRegionFsm(int existingFsmId, unsigned scopeId, FsmOwner owner,
                    const SourceLoc &loc) {
  if (existingFsmId >= 0)
    return existingFsmId;
  FsmInfo fsm;
  fsm.id = static_cast<unsigned>(fsms_.size());
  fsm.scopeId = scopeId;
  fsm.owner = owner;
  fsm.dispatchSid = nextStmtId_++;
  mutexStmtIds_.insert(fsm.dispatchSid);
  fsm.loc = loc;
  fsms_.push_back(std::move(fsm));
  return static_cast<int>(fsms_.size() - 1);
}

void ModuleElaborator::finalizeFsmInit(FsmInfo &fsm) {
  if (fsm.finalizedInit)
    return;
  fsm.finalizedInit = true;
  unsigned n = static_cast<unsigned>(fsm.stateNames.size());
  fsm.width = (n <= 2) ? 1U : llvm::Log2_32_Ceil(n);
  if (fsm.hasFirstState) {
    auto it = fsm.stateIndex.find(fsm.firstStateName);
    if (it == fsm.stateIndex.end()) {
      addReq("NSX-4.3-004");
      diag_.error("E4021", "sema", fsm.firstStateLoc,
                  "unknown initial state '" + fsm.firstStateName + "'");
      fsm.initIdx = 0;
    } else {
      fsm.initIdx = it->second;
    }
  } else {
    fsm.initIdx = 0;
  }
  llvm::APInt iv(fsm.width, fsm.initIdx);
  llvm::SmallString<32> hx;
  iv.toString(hx, 16, false);
  fsm.regName = allocCtrlReg("__fsm_" + std::to_string(fsm.id), fsm.loc,
                             fsm.scopeId, fsm.width, std::string(hx), true);
  syms_[fsm.regName].isFsmState = true;
}

void ModuleElaborator::addDirectCombWrite(const std::string &wireFq,
                        std::shared_ptr<CoreExpr> valExpr,
                        const SourceLoc &loc) {
  RawGuardedStmt gs;
  gs.loc = loc;
  gs.preLoweredRhs = std::move(valExpr);
  addCombOrInoutWrite(wireFq, std::move(gs));
}

void ModuleElaborator::addUncondCtrlRegWrite(const std::string &regFq,
                           std::shared_ptr<CoreExpr> valExpr,
                           const SourceLoc &loc) {
  RawGuardedStmt gs;
  gs.loc = loc;
  gs.preLoweredRhs = std::move(valExpr);
  combDeps_.try_emplace(regFq);
  regWrites_[regFq].push_back(std::move(gs));
}

void ModuleElaborator::finalizeControlHardware() {
  // 1. Finalize procedures (starting/finishing wires and active FF)
  // Compliance scenarios: procedure calls, invoke/finish handoff & priority (068-086)
  // @req NSX-6.4-068
  // @req NSX-6.4-069
  // @req NSX-6.4-070
  // @req NSX-6.4-071
  // @req NSX-6.4-072
  // Procedure sequential & resume behavior
  // @req NSX-6.4-073
  // @req NSX-6.4-074
  // @req NSX-6.4-075
  // @req NSX-6.4-076
  // @req NSX-6.4-077
  // Procedure finish & restart semantics
  // @req NSX-6.4-078
  // @req NSX-6.4-079
  // @req NSX-6.4-080
  // @req NSX-6.4-081
  // @req NSX-6.4-082
  // State machines inside procs & funcs
  // @req NSX-6.4-083
  // @req NSX-6.4-084
  // @req NSX-6.4-085
  // @req NSX-6.4-086
  for (const auto &pFq : procOrder_) {
    // @req NSX-4.2-008
    addReqOnce("NSX-4.2-008");
    if (scopes_[procs_.at(pFq).scopeId].hasReset) {
      // @req NSX-6.1-015
      addReqOnce("NSX-6.1-015");
    }
    auto &pr = procs_.at(pFq);
    std::vector<std::shared_ptr<CoreExpr>> sConds;
    for (const auto &r : pr.startReqs)
      sConds.push_back(buildGuardExpr(r.conds, r.loc));
    addDirectCombWrite(pr.startWireFq, makeOrList(sConds, pr.loc), pr.loc);
    if (!pr.startReqs.empty()) {
      // @req NSX-4.2-012
      // @req NSX-4.2-013
      addReqOnce("NSX-4.2-012");
      addReqOnce("NSX-4.2-013");
      if (!pr.finishReqs.empty()) {
        // @req NSX-4.2-026
        // @req NSX-4.2-027
        // @req NSX-4.2-031
        addReqOnce("NSX-4.2-026");
        addReqOnce("NSX-4.2-027");
        addReqOnce("NSX-4.2-031");
      }
    }

    std::vector<std::shared_ptr<CoreExpr>> fConds;
    for (const auto &r : pr.finishReqs)
      fConds.push_back(buildGuardExpr(r.conds, r.loc));
    addDirectCombWrite(pr.finishWireFq, makeOrList(fConds, pr.loc), pr.loc);

    auto startW = makeWireRef(pr.startWireFq, pr.loc, 1);
    auto finW = makeWireRef(pr.finishWireFq, pr.loc, 1);
    auto actR = makeRegRef(pr.activeRegFq, pr.loc, 1);
    auto one = makeConst(1, llvm::APInt(256, 1), pr.loc);
    auto zero = makeConst(1, llvm::APInt(256, 0), pr.loc);

    auto muxFin = std::make_shared<CoreExpr>();
    muxFin->kind = CoreExpr::Kind::Mux;
    muxFin->width = 1;
    muxFin->loc = pr.loc;
    muxFin->args = {finW, zero, actR};

    // @req NSX-4.2-018
    // @req NSX-4.2-029
    // Start overrides simultaneous finish when re-invoked
    auto muxStart = std::make_shared<CoreExpr>();
    muxStart->kind = CoreExpr::Kind::Mux;
    muxStart->width = 1;
    muxStart->loc = pr.loc;
    muxStart->args = {startW, one, muxFin};

    addUncondCtrlRegWrite(pr.activeRegFq, std::move(muxStart), pr.loc);
  }

  // 2. Finalize proc-wait FFs inside func seq
  // @req NSX-4.2-020
  // @req NSX-4.2-021
  for (const auto &pw : procWaitFFs_) {
    const auto &pr = procs_.at(pw.calleeProcFq);
    auto curR = makeRegRef(pw.ffRegFq, pw.loc, 1);
    auto notFin = makeLogicNot(makeWireRef(pr.finishWireFq, pw.loc, 1), pw.loc);
    auto holdWait = makeLogicAnd(curR, notFin, pw.loc);
    addUncondCtrlRegWrite(pw.ffRegFq, makeLogicOr(pw.enterExpr, holdWait, pw.loc),
                          pw.loc);
  }

  // 3. Finalize seq step FFs (including proc seq restart & finish override)
  if (!seqStepFFs_.empty()) {
    // @req NSX-3.3-001
    // @req NSX-3.3-002
    // @req NSX-3.3-005
    addReqOnce("NSX-3.3-001");
    addReqOnce("NSX-3.3-002");
    addReqOnce("NSX-3.3-005");
  }
  for (const auto &sf : seqStepFFs_) {
    auto normNext = makeOrList(sf.nextExprs, sf.loc);
    if (sf.ownerProcFq.empty()) {
      addUncondCtrlRegWrite(sf.ffRegFq, std::move(normNext), sf.loc);
    } else {
      // @req NSX-4.2-010
      // @req NSX-4.2-011
      // @req NSX-4.2-023
      // @req NSX-4.2-024
      // @req NSX-4.2-025
      // @req NSX-4.2-032
      addReqOnce("NSX-4.2-010");
      addReqOnce("NSX-4.2-011");
      addReqOnce("NSX-4.2-023");
      addReqOnce("NSX-4.2-024");
      addReqOnce("NSX-4.2-025");
      addReqOnce("NSX-4.2-032");
      const auto &pr = procs_.at(sf.ownerProcFq);
      auto keepOld = makeLogicAnd(
          makeRegRef(pr.activeRegFq, sf.loc, 1),
          makeLogicNot(makeWireRef(pr.finishWireFq, sf.loc, 1), sf.loc),
          sf.loc);
      auto advOld = makeLogicAnd(keepOld, normNext, sf.loc);
      auto nxt = sf.isEntryStep
                     ? makeLogicOr(makeWireRef(pr.startWireFq, sf.loc, 1),
                                   advOld, sf.loc)
                     : advOld;
      addUncondCtrlRegWrite(sf.ffRegFq, std::move(nxt), sf.loc);
    }
  }

  // 4. Finalize FSM initial state and state transition writes
  for (auto &fsm : fsms_) {
    // @req NSX-4.3-005
    // @req NSX-4.3-008
    addReqOnce("NSX-4.3-005");
    addReqOnce("NSX-4.3-008");
    if (fsm.owner == FsmOwner::Proc) {
      // @req NSX-4.3-010
      addReqOnce("NSX-4.3-010");
    }
    finalizeFsmInit(fsm);
    std::map<GuardPathKey, std::pair<unsigned, SourceLoc>> seenKeys;
    std::vector<FsmTransition> activeTrans;
    for (const auto &t : fsm.transitions) {
      if (t.dead)
        continue;
      auto it = seenKeys.find(t.pathKey);
      if (it != seenKeys.end()) {
        if (it->second.first != t.targetIdx) {
          // @req NSX-4.3-014
          addReq("NSX-4.3-014");
          diag_.error("E4032", "sema", t.loc,
                      "unconditional simultaneous transitions to different states in FSM");
          break;
        }
        continue;
      }
      seenKeys[t.pathKey] = {t.targetIdx, t.loc};
      activeTrans.push_back(t);
    }
    if (activeTrans.size() > 1) {
      // @req NSX-4.3-015
      addReqOnce("NSX-4.3-015");
    }
    if (activeTrans.empty())
      continue;
    bool allMutex = true;
    for (size_t i = 0; i < activeTrans.size() && allMutex; ++i) {
      for (size_t j = i + 1; j < activeTrans.size(); ++j) {
        if (activeTrans[i].targetIdx != activeTrans[j].targetIdx &&
            !arePathKeysMutex(activeTrans[i].pathKey, activeTrans[j].pathKey)) {
          allMutex = false;
          break;
        }
      }
    }
    if (allMutex) {
      std::vector<std::shared_ptr<CoreExpr>> guards;
      for (const auto &t : activeTrans)
        guards.push_back(buildGuardExpr(t.conds, t.loc));
      auto anyGuard = makeOrList(guards, activeTrans[0].loc);
      auto valExpr = makeConst(fsm.width,
                               llvm::APInt(256, activeTrans.back().targetIdx),
                               activeTrans.back().loc);
      for (size_t i = activeTrans.size() - 1; i > 0; --i) {
        size_t idx = i - 1;
        auto mx = std::make_shared<CoreExpr>();
        mx->kind = CoreExpr::Kind::Mux;
        mx->width = fsm.width;
        mx->loc = activeTrans[idx].loc;
        mx->args = {
            guards[idx],
            makeConst(fsm.width, llvm::APInt(256, activeTrans[idx].targetIdx),
                      activeTrans[idx].loc),
            valExpr};
        valExpr = std::move(mx);
      }
      RawGuardedStmt gs;
      gs.loc = fsm.loc;
      gs.conds.push_back(CondTerm{nullptr, fsm.scopeId, "", false, false, anyGuard});
      gs.preLoweredRhs = std::move(valExpr);
      combDeps_.try_emplace(fsm.regName);
      regWrites_[fsm.regName].push_back(std::move(gs));
    } else {
      std::vector<unsigned> targetOrder;
      std::unordered_map<unsigned, std::vector<const FsmTransition *>> byTarget;
      for (const auto &t : activeTrans) {
        if (!byTarget.count(t.targetIdx))
          targetOrder.push_back(t.targetIdx);
        byTarget[t.targetIdx].push_back(&t);
      }
      for (unsigned targetIdx : targetOrder) {
        const auto &group = byTarget.at(targetIdx);
        if (group.size() == 1) {
          const auto &t = *group[0];
          RawGuardedStmt gs;
          gs.conds = t.conds;
          gs.pathKey = t.pathKey;
          gs.loc = t.loc;
          gs.preLoweredRhs =
              makeConst(fsm.width, llvm::APInt(256, targetIdx), t.loc);
          combDeps_.try_emplace(fsm.regName);
          regWrites_[fsm.regName].push_back(std::move(gs));
        } else {
          std::vector<std::shared_ptr<CoreExpr>> tGuards;
          tGuards.reserve(group.size());
          for (const auto *tp : group)
            tGuards.push_back(buildGuardExpr(tp->conds, tp->loc));
          const SourceLoc &gLoc = group[0]->loc;
          RawGuardedStmt gs;
          gs.loc = gLoc;
          gs.pathKey.push_back({nextStmtId_++, targetIdx});
          gs.conds.push_back(CondTerm{nullptr, fsm.scopeId, "", false, false,
                                      makeOrList(tGuards, gLoc)});
          gs.preLoweredRhs =
              makeConst(fsm.width, llvm::APInt(256, targetIdx), gLoc);
          combDeps_.try_emplace(fsm.regName);
          regWrites_[fsm.regName].push_back(std::move(gs));
        }
      }
    }
  }
}

void ModuleElaborator::recordCallEffects(const ExprAST *callE, unsigned scopeId,
                       std::vector<CondTerm> &condStack,
                       const GuardPathKey &pathKey, bool isDeadBranch) {
  auto nfc = classifyNonFuncCall(callE, scopeId);
  if (nfc.kind == NonFuncCallInfo::Kind::ProcCall ||
      nfc.kind == NonFuncCallInfo::Kind::ProcInvoke) {
    bool isInvoke = (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke);
    if (inSimInit_ && !isDeadBranch) {
      // @req NSX-6.3-033
      addReq("NSX-6.3-033");
      diag_.error("E5002", "sema", callE->loc,
                  "cannot transfer control to procedure '" +
                      syms_.at(nfc.target).displayName + "' inside '_init'");
      return;
    }
    // @req NSX-4.1-005
  // @req NSX-4.1-006
  // @req NSX-4.1-007
  // @req NSX-4.1-008
  // @req NSX-4.1-013
  for (const auto &ca : callE->callArgs)
      collectExprSideEffects(ca.expr.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
    const auto &pSym = syms_.at(nfc.target);
    const auto &fRegs = pSym.procFormalRegs;
    if (callE->callArgs.size() == fRegs.size() && !fRegs.empty()) {
      // @req NSX-4.2-005
      // @req NSX-4.2-006
      // @req NSX-4.2-007
      // @req NSX-4.2-022
      addReq("NSX-4.2-005");
      addReqOnce("NSX-4.2-006");
      addReqOnce("NSX-4.2-007");
      addReqOnce("NSX-4.2-022");
      for (size_t i = 0; i < fRegs.size(); ++i) {
        const std::string &rFq = fRegs[i];
        auto rit = syms_.find(rFq);
        if (rit == syms_.end())
          continue;
        const ExprAST *argE = callE->callArgs[i].expr.get();
        if (rit->second.kind == SymbolEntry::Kind::StructVar &&
            rit->second.structIsReg && rit->second.structArrayLen == 0) {
          const auto &layout = structDefs_.at(rit->second.structName);
          for (const auto &ml : layout.members) {
            RawGuardedStmt gs;
            gs.conds = condStack;
            gs.pathKey = pathKey;
            gs.dead = isDeadBranch;
            gs.rhs = argE;
            gs.rhsScopeId = scopeId;
            gs.loc = callE->loc;
            gs.sliceMsb = static_cast<int>(ml.msb);
            gs.sliceLsb = static_cast<int>(ml.lsb);
            gs.sliceSrcW = layout.totalWidth;
            std::string mFq = rFq + "__m__" + ml.name;
            combDeps_.try_emplace(mFq);
            prepareGuardedStmt(gs, ml.width);
            regWrites_[mFq].push_back(std::move(gs));
          }
        } else if (rit->second.kind == SymbolEntry::Kind::Reg) {
          RawGuardedStmt gs;
          gs.conds = condStack;
          gs.pathKey = pathKey;
          gs.dead = isDeadBranch;
          gs.rhs = argE;
          gs.rhsScopeId = scopeId;
          gs.loc = callE->loc;
          combDeps_.try_emplace(rFq);
          prepareGuardedStmt(gs, rit->second.width);
          regWrites_[rFq].push_back(std::move(gs));
        }
      }
    }
    RawFuncInvoke inv;
    inv.conds = condStack;
    inv.loc = callE->loc;
    procs_[nfc.target].startReqs.push_back(std::move(inv));
    if (!isInvoke && !currentProcFq_.empty()) {
      // Handoff from active proc P to Q: P finishes at end of cycle N
      // @req NSX-4.2-014
      // @req NSX-4.2-015
      // @req NSX-4.2-019
      addReqOnce("NSX-4.2-014");
      addReqOnce("NSX-4.2-015");
      addReqOnce("NSX-4.2-019");
      RawFuncInvoke finv;
      finv.conds = condStack;
      finv.loc = callE->loc;
      procs_[currentProcFq_].finishReqs.push_back(std::move(finv));
    } else if (isInvoke && !currentProcFq_.empty()) {
      // @req NSX-4.2-016
      // @req NSX-4.2-017
      addReqOnce("NSX-4.2-016");
      addReqOnce("NSX-4.2-017");
    } else if (!isInvoke && activeSeqCtx_ && !activeSeqCtx_->isProcOwned &&
               !activeSeqCtx_->currentStepBaseWireFq.empty() &&
               !isDeadBranch) {
      // Direct proc call inside func seq waits until Q finishes
      // @req NSX-4.2-020
      // @req NSX-4.2-021
      addReq("NSX-4.2-020");
      addReq("NSX-4.2-021");
      size_t baseLen = 0;
      for (size_t i = 0; i < condStack.size(); ++i) {
        if (condStack[i].directWireFq == activeSeqCtx_->currentStepBaseWireFq) {
          baseLen = i + 1;
          break;
        }
      }
      std::vector<CondTerm> localConds(condStack.begin() + baseLen, condStack.end());
      activeSeqCtx_->currentStepHasProcWait = true;
      activeSeqCtx_->currentStepProcCalleeFq = nfc.target;
      activeSeqCtx_->currentStepProcWaitGuard = buildGuardExpr(localConds, callE->loc);
    }
    return;
  }
  if (nfc.kind == NonFuncCallInfo::Kind::StateCall) {
    addReq("NSX-4.3-013");
    if (currentFsmId_ >= 0) {
      FsmTransition tr;
      tr.conds = condStack;
      tr.pathKey = pathKey;
      tr.dead = isDeadBranch;
      tr.targetIdx = nfc.stateIdx;
      tr.loc = callE->loc;
      fsms_[static_cast<size_t>(currentFsmId_)].transitions.push_back(std::move(tr));
    }
    return;
  }
  auto fqOpt = resolveCalleeFq(callE, scopeId, /*emitDiag=*/false);
  if (!fqOpt)
    return;
  const auto &it = syms_.at(*fqOpt);
  const auto &params = it.funcParams;
  std::vector<std::pair<std::string, const ExprAST *>> bound;
  bool hasNamed = false;
  for (const auto &a : callE->callArgs) {
    if (!a.paramName.empty()) {
      hasNamed = true;
      break;
    }
  }
  if (hasNamed) {
    std::map<std::string, const ExprAST *> byName;
    for (const auto &a : callE->callArgs) {
      if (!a.paramName.empty() && !byName.count(a.paramName))
        byName[a.paramName] = a.expr.get();
    }
    std::string prefix = scopes_[it.declScopeId].prefix;
    for (const auto &pnFq : params) {
      std::string rawPn = (pnFq.size() > prefix.size() &&
                           pnFq.compare(0, prefix.size(), prefix) == 0)
                              ? pnFq.substr(prefix.size())
                              : pnFq;
      if (byName.count(rawPn))
        bound.push_back({pnFq, byName[rawPn]});
    }
  } else if (callE->callArgs.size() == params.size()) {
    for (size_t i = 0; i < params.size(); ++i)
      bound.push_back({params[i], callE->callArgs[i].expr.get()});
  }

  // @req NSX-4.1-005
  // @req NSX-4.1-006
  // @req NSX-4.1-013
  addReqOnce("NSX-4.1-005");
  addReqOnce("NSX-4.1-013");
  if (!params.empty()) {
    addReqOnce("NSX-4.1-006");
    // @req NSX-4.1-007
    // @req NSX-4.1-008
    addReqOnce(hasNamed ? "NSX-4.1-008" : "NSX-4.1-007");
  }
  for (const auto &ca : callE->callArgs)
    collectExprSideEffects(ca.expr.get(), scopeId, condStack, pathKey,
                           isDeadBranch);

  for (const auto &[pnameFq, argExpr] : bound) {
    // @req NSX-2.2-005
    // @req NSX-2.2-018
    addReqOnce("NSX-2.2-005");
    addReqOnce("NSX-2.2-018");
    RawGuardedStmt gs;
    gs.conds = condStack;
    gs.pathKey = pathKey;
    gs.dead = isDeadBranch;
    gs.rhs = argExpr;
    gs.rhsScopeId = scopeId;
    gs.loc = callE->loc;
    prepareGuardedStmt(gs, syms_.at(pnameFq).width);
    addCombOrInoutWrite(pnameFq, std::move(gs));
  }

  RawFuncInvoke inv;
  inv.conds = condStack;
  freezeCondStack(inv.conds, callE->loc);
  inv.loc = callE->loc;
  for (const auto &ct : inv.conds) {
    if (ct.preLoweredCond)
      collectCoreExprDeps(ct.preLoweredCond.get(), combDeps_[*fqOpt]);
    else if (!ct.directWireFq.empty())
      combDeps_[*fqOpt].insert(ct.directWireFq);
    else
      collectDeps(ct.expr, ct.scopeId, combDeps_[*fqOpt]);
  }
  funcInvocations_[*fqOpt].push_back(std::move(inv));
}

void ModuleElaborator::collectExprSideEffects(const ExprAST *e, unsigned scopeId,
                            std::vector<CondTerm> &condStack,
                            const GuardPathKey &pathKey, bool isDeadBranch) {
  if (!e)
    return;
  if (e->kind == ExprAST::Kind::Cond && e->children.size() == 3) {
    collectExprSideEffects(e->children[0].get(), scopeId, condStack, pathKey,
                           isDeadBranch);
    unsigned cid = nextStmtId_++;
    GuardPathKey kT = pathKey;
    kT.push_back({cid, 0});
    condStack.push_back({e->children[0].get(), scopeId, "", false, false});
    collectExprSideEffects(e->children[1].get(), scopeId, condStack, kT,
                           isDeadBranch);
    condStack.pop_back();
    GuardPathKey kF = pathKey;
    kF.push_back({cid, 1});
    condStack.push_back({e->children[0].get(), scopeId, "", true, false});
    collectExprSideEffects(e->children[2].get(), scopeId, condStack, kF,
                           isDeadBranch);
    condStack.pop_back();
    return;
  }
  if (e->kind == ExprAST::Kind::IncDec) {
    std::string fq = qualify(scopeId, e->name);
    auto it = syms_.find(fq);
    if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Reg) {
      addReq("NSX-2.5-001");
      addReq("NSX-2.5-005");
      RawGuardedStmt gs;
      gs.conds = condStack;
      if (elabEpoch_ > 0 || inSimInit_)
        freezeCondStack(gs.conds, e->loc);
      gs.pathKey = pathKey;
      gs.dead = isDeadBranch;
      gs.loc = e->loc;
      gs.incDecDelta = (e->incDecOp == IncDecKind::PreInc ||
                        e->incDecOp == IncDecKind::PostInc)
                           ? 1
                           : -1;
      gs.incDecTarget = fq;
      gs.incDecWidth = it->second.width;
      regWrites_[fq].push_back(std::move(gs));
    } else if (it != syms_.end() &&
               it->second.kind == SymbolEntry::Kind::StructVar &&
               it->second.structIsReg && it->second.structArrayLen == 0) {
      addReq("NSX-1.5-020");
      addReq("NSX-2.5-001");
      addReq("NSX-2.5-005");
      const auto &layout = structDefs_.at(it->second.structName);
      auto regRef = makeScalarRefExpr(fq, layout.totalWidth, e->loc);
      auto wholeNext = std::make_shared<CoreExpr>();
      wholeNext->kind = (e->incDecOp == IncDecKind::PreInc ||
                         e->incDecOp == IncDecKind::PostInc)
                            ? CoreExpr::Kind::Add
                            : CoreExpr::Kind::Sub;
      wholeNext->width = layout.totalWidth;
      wholeNext->loc = e->loc;
      wholeNext->reqIds = {(wholeNext->kind == CoreExpr::Kind::Add)
                               ? "NSX-2.5-001"
                               : "NSX-2.5-005"};
      wholeNext->args = {
          std::move(regRef),
          makeConst(layout.totalWidth, llvm::APInt(256, 1), e->loc)};
      for (const auto &ml : layout.members) {
        std::string mFq = fq + "__m__" + ml.name;
        RawGuardedStmt gs;
        gs.conds = condStack;
        if (elabEpoch_ > 0 || inSimInit_)
          freezeCondStack(gs.conds, e->loc);
        gs.pathKey = pathKey;
        gs.dead = isDeadBranch;
        gs.loc = e->loc;
        auto sl = std::make_shared<CoreExpr>();
        sl->kind = CoreExpr::Kind::Slice;
        sl->width = ml.width;
        sl->msbIdx = ml.msb;
        sl->lsbIdx = ml.lsb;
        sl->loc = e->loc;
        sl->args.push_back(wholeNext);
        gs.preLoweredRhs = std::move(sl);
        regWrites_[mFq].push_back(std::move(gs));
      }
    }
    return;
  }
  if (e->kind == ExprAST::Kind::Call) {
    recordCallEffects(e, scopeId, condStack, pathKey, isDeadBranch);
    return;
  }
  for (const auto &ch : e->children)
    collectExprSideEffects(ch.get(), scopeId, condStack, pathKey,
                           isDeadBranch);
}

bool ModuleElaborator::stmtMayJumpSeqLabel(const StmtAST *st, const SeqScopeCtx &sctx) const {
  if (!st)
    return false;
  switch (st->kind) {
  case StmtAST::Kind::Goto:
    return sctx.labelDeclLocs.count(st->lhsName) > 0;
  case StmtAST::Kind::Block:
    for (const auto &s : st->stmts)
      if (stmtMayJumpSeqLabel(s.get(), sctx))
        return true;
    return false;
  case StmtAST::Kind::If:
    return stmtMayJumpSeqLabel(st->thenBranch.get(), sctx) ||
           stmtMayJumpSeqLabel(st->elseBranch.get(), sctx);
  case StmtAST::Kind::Alt:
  case StmtAST::Kind::Any:
    for (const auto &br : st->branches)
      if (stmtMayJumpSeqLabel(br.body.get(), sctx))
        return true;
    return stmtMayJumpSeqLabel(st->elseBranch.get(), sctx);
  default:
    return false;
  }
}

void ModuleElaborator::collectExprRegReads(const ExprAST *e, unsigned scopeId,
                         std::set<std::string> &regsOut) {
  if (!e)
    return;
  if (e->kind == ExprAST::Kind::Ident) {
    std::string fq = qualify(scopeId, e->name);
    auto it = syms_.find(fq);
    if (it != syms_.end()) {
      if (it->second.kind == SymbolEntry::Kind::Reg)
        regsOut.insert(fq);
      else if (it->second.kind == SymbolEntry::Kind::StructVar &&
               it->second.structIsReg && it->second.structArrayLen == 0) {
        for (const auto &ml : structDefs_.at(it->second.structName).members)
          regsOut.insert(fq + "__m__" + ml.name);
      }
    }
    return;
  }
  for (const auto &ch : e->children)
    collectExprRegReads(ch.get(), scopeId, regsOut);
  for (const auto &ca : e->callArgs)
    collectExprRegReads(ca.expr.get(), scopeId, regsOut);
}

bool ModuleElaborator::stmtWritesAnyRegInSet(const StmtAST *st, unsigned scopeId,
                           const std::set<std::string> &regs) const {
  if (!st || regs.empty())
    return false;
  switch (st->kind) {
  case StmtAST::Kind::Assign:
    if (st->isSync && !st->lhsName.empty()) {
      std::string fq = qualify(scopeId, st->lhsName);
      if (regs.count(fq) > 0)
        return true;
      auto it = syms_.find(fq);
      if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::StructVar &&
          it->second.structIsReg && it->second.structArrayLen == 0) {
        for (const auto &ml : structDefs_.at(it->second.structName).members)
          if (regs.count(fq + "__m__" + ml.name) > 0)
            return true;
      }
    }
    return false;
  case StmtAST::Kind::Block:
    for (const auto &s : st->stmts)
      if (stmtWritesAnyRegInSet(s.get(), scopeId, regs))
        return true;
    return false;
  case StmtAST::Kind::If:
    return stmtWritesAnyRegInSet(st->thenBranch.get(), scopeId, regs) ||
           stmtWritesAnyRegInSet(st->elseBranch.get(), scopeId, regs);
  case StmtAST::Kind::Alt:
  case StmtAST::Kind::Any:
    for (const auto &br : st->branches)
      if (stmtWritesAnyRegInSet(br.body.get(), scopeId, regs))
        return true;
    return stmtWritesAnyRegInSet(st->elseBranch.get(), scopeId, regs);
  default:
    return false;
  }
}

// Execute a sequence of sequential items starting from initial combinational entryConds
// and/or FF incoming transitions, returning fallthrough exit expressions.
// Compliance scenarios: sequential steps & wait-free control flow (040-049)
// @req NSX-6.4-040
// @req NSX-6.4-041
// @req NSX-6.4-042
// @req NSX-6.4-043
// @req NSX-6.4-044
// @req NSX-6.4-045
// @req NSX-6.4-046
// @req NSX-6.4-047
// @req NSX-6.4-048
// @req NSX-6.4-049
// Compliance scenarios: seq loops & nested sequential composition (050-059)
// @req NSX-6.4-050
// @req NSX-6.4-051
// @req NSX-6.4-052
// @req NSX-6.4-053
// @req NSX-6.4-054
// @req NSX-6.4-055
// @req NSX-6.4-056
// @req NSX-6.4-057
// @req NSX-6.4-058
// @req NSX-6.4-059
// Compliance scenarios: labels/goto/finish in seq (060-067)
// @req NSX-6.4-060
// @req NSX-6.4-061
// @req NSX-6.4-062
// @req NSX-6.4-063
// @req NSX-6.4-064
// @req NSX-6.4-065
// @req NSX-6.4-066
// @req NSX-6.4-067
// Compliance scenarios: reset/edge options & init behavior (6.5-001..006)
// @req NSX-6.5-001
// @req NSX-6.5-002
// @req NSX-6.5-003
// @req NSX-6.5-004
// @req NSX-6.5-005
// @req NSX-6.5-006
std::vector<std::shared_ptr<CoreExpr>> ModuleElaborator::buildSeqChain(
    const std::vector<const StmtAST *> &items, unsigned scopeId,
    const std::vector<CondTerm> &outerConds, const GuardPathKey &outerPath,
    bool isDeadBranch, SeqScopeCtx &sctx,
    std::vector<std::shared_ptr<CoreExpr>> combEntryConds,
    std::vector<std::shared_ptr<CoreExpr>> ffIncoming,
    bool isTopEntryChain) {
  for (size_t idx = 0; idx < items.size(); ++idx) {
    const StmtAST *st = items[idx];
    if (!st)
      continue;
    if (st->kind == StmtAST::Kind::Decl) {
      if (st->declItem.kind == DeclItemAST::Kind::LabelName) {
        addReq("NSX-3.3-006");
      }
      diag_.error("E2001", "parse", st->loc,
                  "internal declaration in 'seq' must appear before position labels and statements");
      registerDeclItem(st->declItem, scopeId);
      continue;
    }
    if (st->kind == StmtAST::Kind::LabelDef) {
      // @req NSX-3.3-006
      // @req NSX-3.3-020
      addReq("NSX-3.3-006");
      addReq("NSX-3.3-020");
      if (!sctx.labelDeclLocs.count(st->lhsName)) {
        diag_.error("E4021", "sema", st->loc,
                    "position label '" + st->lhsName +
                        "' must be declared with 'label_name' before definition");
      } else if (!sctx.definedLabels.insert(st->lhsName).second) {
        diag_.error("E4020", "sema", st->loc,
                    "duplicate position label definition '" + st->lhsName + "'");
      } else {
        // Attach this label name to the next step allocated in this chain
        sctx.labelStepWire[st->lhsName] = "__pending__";
      }
      continue;
    }

    std::vector<std::string> attachedLabels;
    for (const auto &lbl : sctx.declaredLabels) {
      auto it = sctx.labelStepWire.find(lbl);
      if (it != sctx.labelStepWire.end() && it->second == "__pending__")
        attachedLabels.push_back(lbl);
    }

    if (st->kind == StmtAST::Kind::While) {
      // @req NSX-3.3-022
      // @req NSX-3.3-024
      // @req NSX-3.3-026
      // @req NSX-3.3-027
      // @req NSX-3.3-028
      // @req NSX-3.3-029
      // @req NSX-3.3-030
      addReq("NSX-3.3-022");
      addReqOnce("NSX-3.3-024");
      addReq("NSX-3.3-026");
      addReq("NSX-3.3-027");
      addReq("NSX-3.3-028");
      addReq("NSX-3.3-029");
      addReq("NSX-3.3-030");

      std::string w0FF = allocCtrlReg("__seq_while_w0", st->loc, scopeId, 1, "0",
                                      !sctx.isSimInit, sctx.isSimInit);
      size_t w0FFIdx = seqStepFFs_.size();
      seqStepFFs_.push_back(SeqStepFFInfo{
          w0FF, sctx.ownerProcFq, isTopEntryChain && idx == 0 && sctx.isProcOwned,
          ffIncoming, st->loc});
      for (const auto &lbl : attachedLabels)
        sctx.labelStepWire[lbl] = std::to_string(w0FFIdx);

      std::string w0ActW = allocCtrlWire("__seq_while_act0", st->loc, scopeId, 1);
      std::vector<std::shared_ptr<CoreExpr>> w0Terms;
      w0Terms.push_back(makeRegRef(w0FF, st->loc, 1));
      for (const auto &ce : combEntryConds)
        w0Terms.push_back(ce);
      addDirectCombWrite(w0ActW, makeOrList(w0Terms, st->loc), st->loc);
      combEntryConds.clear();
      ffIncoming.clear();

      auto w0ActExpr = makeWireRef(w0ActW, st->loc, 1);
      analyzeExpr(st->cond.get(), /*inConcat=*/false, scopeId);
      // Side effects in condition happen whenever loop check is active? Eval condition value:
      auto cInfo = getCachedInfo(st->cond.get(), scopeId);
      unsigned cw = (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : cInfo.w.s;
      auto condBool = toBool1(lowerExpr(st->cond.get(), scopeId, cw), st->cond->loc);

      auto exitOnFalse = makeLogicAnd(w0ActExpr, makeLogicNot(condBool, st->loc), st->loc);
      auto enterBody0 = makeLogicAnd(w0ActExpr, condBool, st->loc);

      std::vector<const StmtAST *> bodyItems;
      for (const auto &bs : st->stmts)
        bodyItems.push_back(bs.get());

      if (bodyItems.size() <= 1) {
        // @req NSX-3.3-025
        addReqOnce("NSX-3.3-025");
        // Single-step while body: executes on enterBody0, loops back to w0FF
        std::vector<std::shared_ptr<CoreExpr>> b1Comb = {enterBody0};
        auto b1Exits = buildSeqChain(bodyItems, scopeId, outerConds, outerPath,
                                     isDeadBranch, sctx, b1Comb, {}, false);
        for (const auto &ex : b1Exits)
          seqStepFFs_[w0FFIdx].nextExprs.push_back(ex);
        ffIncoming = {exitOnFalse};
      } else {
        // Multi-step while body (B_0 .. B_{K-1})
        std::vector<const StmtAST *> headItem = {bodyItems[0]};
        auto afterB0 = buildSeqChain(headItem, scopeId, outerConds, outerPath,
                                     isDeadBranch, sctx, {enterBody0}, {}, false);
        std::vector<const StmtAST *> restItems(bodyItems.begin() + 1,
                                               bodyItems.begin() + (bodyItems.size() - 1));
        auto beforeLast = buildSeqChain(restItems, scopeId, outerConds, outerPath,
                                        isDeadBranch, sctx, {}, afterB0, false);
        std::vector<const StmtAST *> lastItem = {bodyItems.back()};
        auto afterLast = buildSeqChain(lastItem, scopeId, outerConds, outerPath,
                                       isDeadBranch, sctx, {}, beforeLast, false);

        std::set<std::string> condRegs;
        collectExprRegReads(st->cond.get(), scopeId, condRegs);
        bool writesCondReg = stmtWritesAnyRegInSet(bodyItems.back(), scopeId, condRegs);

        std::vector<std::shared_ptr<CoreExpr>> nextExits = {exitOnFalse};
        if (!writesCondReg) {
          for (const auto &ex : afterLast) {
            seqStepFFs_[w0FFIdx].nextExprs.push_back(
                makeLogicAnd(ex, condBool, st->loc));
            nextExits.push_back(
                makeLogicAnd(ex, makeLogicNot(condBool, st->loc), st->loc));
          }
        } else {
          for (const auto &ex : afterLast)
            seqStepFFs_[w0FFIdx].nextExprs.push_back(ex);
        }
        ffIncoming = std::move(nextExits);
      }
      continue;
    }

    if (st->kind == StmtAST::Kind::For) {
      // Loop control sequencing:
      // @req NSX-3.3-022
      // @req NSX-3.3-031
      // @req NSX-3.3-032
      // Loop entry/exit & iteration steps:
      // @req NSX-3.3-033
      // @req NSX-3.3-034
      // @req NSX-3.3-035
      // Update & infinite-loop variants:
      // @req NSX-3.3-036
      // @req NSX-3.3-037
      // @req NSX-3.3-038
      // @req NSX-3.3-039
      // @req NSX-3.3-044
      addReq("NSX-3.3-031");
      addReq("NSX-3.3-032");
      addReq("NSX-3.3-033");
      addReqOnce("NSX-3.3-034");
      addReq("NSX-3.3-035");
      addReq("NSX-3.3-036");
      addReqOnce("NSX-3.3-044");

      // Step S_init (always 1 step)
      bool needInitFF = sctx.isProcOwned || !ffIncoming.empty() || !attachedLabels.empty() ||
                        !(isTopEntryChain && idx == 0);
      std::string initActW = allocCtrlWire("__seq_for_init", st->loc, scopeId, 1);
      if (needInitFF) {
        std::string initFF = allocCtrlReg("__seq_for_initff", st->loc, scopeId, 1, "0",
                                          !sctx.isSimInit, sctx.isSimInit);
        size_t initFFIdx = seqStepFFs_.size();
        seqStepFFs_.push_back(SeqStepFFInfo{
            initFF, sctx.ownerProcFq, isTopEntryChain && idx == 0 && sctx.isProcOwned,
            ffIncoming, st->loc});
        for (const auto &lbl : attachedLabels)
          sctx.labelStepWire[lbl] = std::to_string(initFFIdx);
        std::vector<std::shared_ptr<CoreExpr>> terms = {makeRegRef(initFF, st->loc, 1)};
        for (const auto &ce : combEntryConds)
          terms.push_back(ce);
        addDirectCombWrite(initActW, makeOrList(terms, st->loc), st->loc);
      } else {
        addDirectCombWrite(initActW, makeOrList(combEntryConds, st->loc), st->loc);
      }
      combEntryConds.clear();
      ffIncoming.clear();

      auto initActExpr = makeWireRef(initActW, st->loc, 1);
      // Elaborate for_initializers in parallel under initActW
      // @req NSX-3.3-040
      // @req NSX-3.3-041
      if (!st->forInits.empty()) {
        addReqOnce("NSX-3.3-040");
        addReqOnce("NSX-3.3-041");
      }
      {
        std::vector<CondTerm> ic = outerConds;
        ic.push_back(CondTerm{nullptr, scopeId, initActW, false, false, nullptr});
        GuardPathKey ik = outerPath;
        ik.push_back({nextStmtId_++, 0});
        for (const auto &fi : st->forInits) {
          if (!fi.isAssign) {
            // @req NSX-3.3-042
            // @req NSX-3.3-043
            addReqOnce("NSX-3.3-042");
            addReqOnce("NSX-3.3-043");
          }
          analyzeExpr(fi.expr.get(), /*inConcat=*/false, scopeId);
          collectExprSideEffects(fi.expr.get(), scopeId, ic, ik, isDeadBranch);
          if (fi.isAssign) {
            std::string rFq = qualify(scopeId, fi.name);
            auto rit = syms_.find(rFq);
            if (rit == syms_.end()) {
              diag_.error("E4021", "sema", fi.loc,
                          "undeclared loop variable '" + fi.name + "' in 'for' init");
            } else if (rit->second.kind != SymbolEntry::Kind::Reg) {
              diag_.error("E4012", "sema", fi.loc,
                          "'for' initializer target '" + fi.name + "' must be a register");
            } else {
              RawGuardedStmt gs;
              gs.conds = ic;
              gs.pathKey = ik;
              gs.dead = isDeadBranch;
              gs.rhs = fi.expr.get();
              gs.rhsScopeId = scopeId;
              gs.loc = fi.loc;
              combDeps_.try_emplace(rFq);
              regWrites_[rFq].push_back(std::move(gs));
            }
          }
        }
      }

      // Step S_loop_0 (condition check + entry to B_0)
      std::string loop0FF = allocCtrlReg("__seq_for_l0", st->loc, scopeId, 1, "0",
                                         !sctx.isSimInit, sctx.isSimInit);
      size_t loop0FFIdx = seqStepFFs_.size();
      seqStepFFs_.push_back(SeqStepFFInfo{loop0FF, sctx.ownerProcFq, false, {initActExpr}, st->loc});
      auto loop0ActExpr = makeRegRef(loop0FF, st->loc, 1);

      std::shared_ptr<CoreExpr> condExpr;
      if (st->cond) {
        analyzeExpr(st->cond.get(), /*inConcat=*/false, scopeId);
        auto cInfo = getCachedInfo(st->cond.get(), scopeId);
        unsigned cw = (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : cInfo.w.s;
        condExpr = toBool1(lowerExpr(st->cond.get(), scopeId, cw), st->cond->loc);
      } else {
        addReq("NSX-3.3-038");
        addReq("NSX-3.3-039");
        condExpr = makeConst(1, llvm::APInt(256, 1), st->loc);
      }

      auto exitFalseExpr = makeLogicAnd(loop0ActExpr, makeLogicNot(condExpr, st->loc), st->loc);
      auto bodyEnterExpr = makeLogicAnd(loop0ActExpr, condExpr, st->loc);

      std::vector<const StmtAST *> bodyItems;
      for (const auto &bs : st->stmts)
        bodyItems.push_back(bs.get());

      // Helper to emit update and compute post-update transitions
      auto emitUpdateAndLoopBack = [&](const std::vector<std::shared_ptr<CoreExpr>> &triggerExprs,
                                       std::vector<std::shared_ptr<CoreExpr>> &outExits) {
        auto trig = makeOrList(triggerExprs, st->loc);
        if (!st->forUpdateStmt) {
          seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
          return;
        }
        std::vector<CondTerm> uc = outerConds;
        uc.push_back(CondTerm{nullptr, scopeId, "", false, false, trig});
        GuardPathKey uk = outerPath;
        uk.push_back({nextStmtId_++, 0});
        collectStmt(st->forUpdateStmt.get(), scopeId, uc, uk, isDeadBranch, false);

        if (st->forUpdateStmt->kind == StmtAST::Kind::IncDec && st->cond) {
          const ExprAST *incE = st->forUpdateStmt->incDecExpr.get();
          std::string rFq = qualify(scopeId, incE->name);
          auto rit = syms_.find(rFq);
          if (rit != syms_.end() && rit->second.kind == SymbolEntry::Kind::Reg) {
            int delta = (incE->incDecOp == IncDecKind::PreInc ||
                         incE->incDecOp == IncDecKind::PostInc)
                            ? 1
                            : -1;
            auto nextCond = cloneWithRegIncDecSubst(condExpr, rFq, delta, rit->second.width);
            addReq("NSX-3.3-037");
            seqStepFFs_[loop0FFIdx].nextExprs.push_back(
                makeLogicAnd(trig, nextCond, st->loc));
            outExits.push_back(
                makeLogicAnd(trig, makeLogicNot(nextCond, st->loc), st->loc));
            return;
          }
        }
        seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
      };

      std::vector<std::shared_ptr<CoreExpr>> loopExits;
      if (st->cond)
        loopExits.push_back(exitFalseExpr);

      bool lastHasGoto = !bodyItems.empty() && stmtMayJumpSeqLabel(bodyItems.back(), sctx);
      std::vector<std::shared_ptr<CoreExpr>> lastExits;
      if (bodyItems.size() <= 1) {
        lastExits = buildSeqChain(bodyItems, scopeId, outerConds, outerPath,
                                  isDeadBranch, sctx, {bodyEnterExpr}, {}, false);
      } else {
        std::vector<const StmtAST *> firstItem = {bodyItems[0]};
        auto afterB0 = buildSeqChain(firstItem, scopeId, outerConds, outerPath,
                                     isDeadBranch, sctx, {bodyEnterExpr}, {}, false);
        std::vector<const StmtAST *> midAndLast(bodyItems.begin() + 1, bodyItems.end());
        lastExits = buildSeqChain(midAndLast, scopeId, outerConds, outerPath,
                                  isDeadBranch, sctx, {}, afterB0, false);
      }

      if (!lastHasGoto) {
        emitUpdateAndLoopBack(lastExits, loopExits);
      } else {
        addReq("NSX-3.3-044");
        if (!st->forUpdateStmt) {
          for (const auto &ex : lastExits)
            seqStepFFs_[loop0FFIdx].nextExprs.push_back(ex);
        } else {
          // Dedicated S_update step when conditional goto in last step was not taken
          std::string updFF = allocCtrlReg("__seq_for_upd", st->loc, scopeId, 1, "0",
                                           !sctx.isSimInit, sctx.isSimInit);
          seqStepFFs_.push_back(SeqStepFFInfo{updFF, sctx.ownerProcFq, false, lastExits, st->loc});
          emitUpdateAndLoopBack({makeRegRef(updFF, st->loc, 1)}, loopExits);
        }
      }
      ffIncoming = std::move(loopExits);
      continue;
    }

    if (st->kind == StmtAST::Kind::SimDelay) {
      if (!decl_.isSimulation) {
        addReq("NSX-6.3-027");
        addReq("NSX-6.3-032");
        diag_.error("E5001", "sema", st->loc,
                    "'_delay' requires 'declare ... simulation'");
        continue;
      }
      // @req NSX-6.3-024
      // @req NSX-6.3-025
      // @req NSX-6.3-026
      addReq("NSX-6.3-024");
      addReq("NSX-6.3-025");
      addReq("NSX-6.3-026");
      auto dv = evalConstIntExpr(st->cond.get(), scopeId);
      if (!dv || *dv < 0 || *dv > 1000000) {
        diag_.error("E4010", "sema", st->loc,
                    "'_delay' argument must be a non-negative constant integer");
        continue;
      }
      int64_t nCyc = *dv;
      if (nCyc == 0)
        continue;
      std::vector<std::shared_ptr<CoreExpr>> delayIn = std::move(ffIncoming);
      for (const auto &ce : combEntryConds)
        delayIn.push_back(ce);
      ffIncoming.clear();
      combEntryConds.clear();
      if (nCyc <= 32) {
        for (int64_t k = 0; k < nCyc; ++k) {
          std::string dff = allocCtrlReg("__seq_delay", st->loc, scopeId, 1,
                                         "0", !sctx.isSimInit, sctx.isSimInit);
          seqStepFFs_.push_back(SeqStepFFInfo{
              dff, sctx.ownerProcFq, false, std::move(delayIn), st->loc});
          delayIn = {makeRegRef(dff, st->loc, 1)};
        }
        ffIncoming = std::move(delayIn);
      } else {
        std::string cntReg = allocCtrlReg("__seq_delay_cnt", st->loc, scopeId,
                                          32, "0", !sctx.isSimInit, sctx.isSimInit);
        auto cntRef = makeRegRef(cntReg, st->loc, 32);
        auto startE = makeOrList(delayIn, st->loc);
        auto oneC = makeConst(32, llvm::APInt(256, 1), st->loc);
        auto zeroC = makeConst(32, llvm::APInt(256, 0), st->loc);
        auto isZero = std::make_shared<CoreExpr>();
        isZero->kind = CoreExpr::Kind::Cmp;
        isZero->width = 1;
        isZero->opAttr = "eq";
        isZero->loc = st->loc;
        isZero->args = {cntRef, zeroC};
        auto isOne = std::make_shared<CoreExpr>();
        isOne->kind = CoreExpr::Kind::Cmp;
        isOne->width = 1;
        isOne->opAttr = "eq";
        isOne->loc = st->loc;
        isOne->args = {cntRef, oneC};
        auto decVal = std::make_shared<CoreExpr>();
        decVal->kind = CoreExpr::Kind::Sub;
        decVal->width = 32;
        decVal->loc = st->loc;
        decVal->args = {cntRef, oneC};
        auto loadVal = makeConst(32, llvm::APInt(256, static_cast<uint64_t>(nCyc)), st->loc);
        auto loadEn = makeLogicAnd(startE, isZero, st->loc);
        auto runEn = makeLogicNot(isZero, st->loc);
        auto nxtMux = std::make_shared<CoreExpr>();
        nxtMux->kind = CoreExpr::Kind::Mux;
        nxtMux->width = 32;
        nxtMux->loc = st->loc;
        nxtMux->args = {loadEn, loadVal, decVal};
        RawGuardedStmt gs;
        gs.loc = st->loc;
        gs.conds.push_back(CondTerm{nullptr, scopeId, "", false, false,
                                    makeLogicOr(loadEn, runEn, st->loc)});
        gs.preLoweredRhs = std::move(nxtMux);
        regWrites_[cntReg].push_back(std::move(gs));
        ffIncoming = {std::move(isOne)};
      }
      continue;
    }

    // Standard 1-step item inside seq
    // @req NSX-3.3-003
    // @req NSX-3.3-004
    // @req NSX-3.3-005
    addReq("NSX-3.3-003");
    addReq("NSX-3.3-004");
    addReq("NSX-3.3-005");
    if (st->kind == StmtAST::Kind::EmptyStep) {
      // @req NSX-3.3-018
      addReq("NSX-3.3-018");
    }
    if (st->kind == StmtAST::Kind::Block) {
      // @req NSX-3.3-007
      addReq("NSX-3.3-007");
    }
    if (st->kind == StmtAST::Kind::If) {
      // @req NSX-3.3-008
      addReqOnce("NSX-3.3-008");
    }
    if (st->kind == StmtAST::Kind::Alt || st->kind == StmtAST::Kind::Any) {
      // @req NSX-3.3-016
      // @req NSX-3.3-017
      addReq("NSX-3.3-016");
      addReq("NSX-3.3-017");
    }
    if (st->kind == StmtAST::Kind::Goto) {
      // @req NSX-3.3-021
      addReqOnce("NSX-3.3-021");
    }

    bool isPureEntry = (isTopEntryChain && idx == 0 && !sctx.isProcOwned &&
                        ffIncoming.empty() && attachedLabels.empty());
    std::string stepActW = allocCtrlWire("__seq_step", st->loc, scopeId, 1);
    if (isPureEntry) {
      addDirectCombWrite(stepActW, makeOrList(combEntryConds, st->loc), st->loc);
    } else {
      std::string stepFF = allocCtrlReg("__seq_stepff", st->loc, scopeId, 1, "0",
                                        !sctx.isSimInit, sctx.isSimInit);
      size_t ffIdx = seqStepFFs_.size();
      seqStepFFs_.push_back(SeqStepFFInfo{
          stepFF, sctx.ownerProcFq, isTopEntryChain && idx == 0 && sctx.isProcOwned,
          ffIncoming, st->loc});
      for (const auto &lbl : attachedLabels)
        sctx.labelStepWire[lbl] = std::to_string(ffIdx);
      std::vector<std::shared_ptr<CoreExpr>> terms = {makeRegRef(stepFF, st->loc, 1)};
      for (const auto &ce : combEntryConds)
        terms.push_back(ce);
      addDirectCombWrite(stepActW, makeOrList(terms, st->loc), st->loc);
    }
    combEntryConds.clear();
    ffIncoming.clear();

    std::string prevStepWire = sctx.currentStepBaseWireFq;
    auto prevExitGotos = std::move(sctx.currentStepExitGotos);
    bool prevUncondGoto = sctx.currentStepUncondGoto;
    bool prevHasWait = sctx.currentStepHasProcWait;
    auto prevWaitGuard = sctx.currentStepProcWaitGuard;
    std::string prevWaitCallee = std::move(sctx.currentStepProcCalleeFq);

    sctx.currentStepBaseWireFq = stepActW;
    sctx.currentStepExitGotos.clear();
    sctx.currentStepUncondGoto = false;
    sctx.currentStepHasProcWait = false;
    sctx.currentStepProcWaitGuard = nullptr;
    sctx.currentStepProcCalleeFq.clear();

    std::vector<CondTerm> stepConds = outerConds;
    stepConds.push_back(CondTerm{nullptr, scopeId, stepActW, false, false, nullptr});
    GuardPathKey stepPath = outerPath;
    stepPath.push_back({nextStmtId_++, 0});
    collectStmt(st, scopeId, stepConds, stepPath, isDeadBranch, /*allowFunc=*/false);

    if (sctx.currentStepHasProcWait && !sctx.currentStepProcCalleeFq.empty()) {
      auto actE = makeWireRef(stepActW, st->loc, 1);
      auto wGuard = sctx.currentStepProcWaitGuard
                        ? sctx.currentStepProcWaitGuard
                        : makeConst(1, llvm::APInt(256, 1), st->loc);
      auto enterWait = makeLogicAnd(actE, wGuard, st->loc);
      std::string waitFF = allocCtrlReg("__seq_pwait", st->loc, scopeId, 1, "0",
                                        !sctx.isSimInit, sctx.isSimInit);
      procWaitFFs_.push_back(
          ProcWaitFFInfo{waitFF, sctx.currentStepProcCalleeFq, enterWait, st->loc});
      const auto &calleePr = procs_.at(sctx.currentStepProcCalleeFq);
      auto resumeComb = makeLogicAnd(
          makeRegRef(waitFF, st->loc, 1),
          makeWireRef(calleePr.finishWireFq, st->loc, 1), st->loc);
      combEntryConds.push_back(std::move(resumeComb));
      if (!(sctx.currentStepProcWaitGuard &&
            sctx.currentStepProcWaitGuard->kind == CoreExpr::Kind::Const &&
            sctx.currentStepProcWaitGuard->hexVal == "1")) {
        ffIncoming.push_back(
            makeLogicAnd(actE, makeLogicNot(wGuard, st->loc), st->loc));
      }
    } else if (!sctx.currentStepUncondGoto) {
      auto actE = makeWireRef(stepActW, st->loc, 1);
      if (sctx.currentStepExitGotos.empty()) {
        ffIncoming.push_back(actE);
      } else {
        auto notAnyGoto =
            makeLogicNot(makeOrList(sctx.currentStepExitGotos, st->loc), st->loc);
        ffIncoming.push_back(makeLogicAnd(actE, notAnyGoto, st->loc));
      }
    }

    sctx.currentStepBaseWireFq = std::move(prevStepWire);
    sctx.currentStepExitGotos = std::move(prevExitGotos);
    sctx.currentStepUncondGoto = prevUncondGoto;
    sctx.currentStepHasProcWait = prevHasWait;
    sctx.currentStepProcWaitGuard = std::move(prevWaitGuard);
    sctx.currentStepProcCalleeFq = std::move(prevWaitCallee);
  }

  // Return combined outputs for the enclosing construct
  std::vector<std::shared_ptr<CoreExpr>> res = ffIncoming;
  for (const auto &ce : combEntryConds)
    res.push_back(ce);
  return res;
}

void ModuleElaborator::collectSimInitStmt(const StmtAST *st, unsigned scopeId,
                                          std::vector<CondTerm> &condStack,
                                          GuardPathKey &pathKey, bool isDeadBranch,
                                          bool allowFunc) {
    if (!decl_.isSimulation) {
      addReq("NSX-1.2-022");
      addReq("NSX-6.3-027");
      addReq("NSX-6.3-032");
      diag_.error("E5001", "sema", st->loc,
                  "'_init' requires 'declare ... simulation'");
      return;
    }
    // @req NSX-6.3-021
    // @req NSX-6.3-022
    // @req NSX-6.3-023
    addReq("NSX-6.3-021");
    addReq("NSX-6.3-022");
    addReq("NSX-6.3-023");
    if (!allowFunc || !currentFuncFq_.empty() || !currentProcFq_.empty() ||
        inSeqDepth_ > 0) {
      diag_.error("E4012", "sema", st->loc,
                  "'_init' is only permitted at module top level");
      return;
    }
    const StmtAST *blk = st->thenBranch.get();
    if (!blk || blk->stmts.empty())
      return;
    std::string pre0 = allocCtrlReg("__init_pre0", st->loc, scopeId, 1, "0", false, true);
    std::string pre1 = allocCtrlReg("__init_pre1", st->loc, scopeId, 1, "0", false, true);
    std::string step0 = allocCtrlReg("__init_s0", st->loc, scopeId, 1, "0", false, true);
    addUncondCtrlRegWrite(pre0, makeConst(1, llvm::APInt(256, 1), st->loc), st->loc);
    addUncondCtrlRegWrite(pre1, makeRegRef(pre0, st->loc, 1), st->loc);
    addUncondCtrlRegWrite(
        step0,
        makeLogicAnd(makeRegRef(pre0, st->loc, 1),
                     makeLogicNot(makeRegRef(pre1, st->loc, 1), st->loc),
                     st->loc),
        st->loc);

    SeqScopeCtx sctx;
    sctx.scopeId = scopeId;
    sctx.isSimInit = true;
    SeqScopeCtx *prevSeqCtx = activeSeqCtx_;
    activeSeqCtx_ = &sctx;
    bool prevInInit = inSimInit_;
    inSimInit_ = true;
    ++inSeqDepth_;
    std::vector<const StmtAST *> items;
    for (const auto &s : blk->stmts)
      items.push_back(s.get());
    buildSeqChain(items, scopeId, condStack, pathKey, isDeadBranch, sctx,
                  {makeRegRef(step0, st->loc, 1)}, {}, /*isTopEntryChain=*/true);
    --inSeqDepth_;
    inSimInit_ = prevInInit;
    activeSeqCtx_ = prevSeqCtx;
    return;
}

void ModuleElaborator::collectSeqStmt(const StmtAST *st, unsigned scopeId,
                                      std::vector<CondTerm> &condStack,
                                      bool isDeadBranch) {
    // @req NSX-3.1-003
    // @req NSX-3.3-001
    // @req NSX-3.3-002
    // @req NSX-3.3-013
    // @req NSX-3.3-014
    // @req NSX-3.3-015
    addReq("NSX-3.1-003");
    addReq("NSX-3.3-001");
    addReq("NSX-3.3-002");
    addReq("NSX-3.3-013");
    addReq("NSX-3.3-014");
    addReq("NSX-3.3-015");
    if (!currentFuncFq_.empty()) {
      // Sequential func body handles overlapped calls cycle-by-cycle
      // @req NSX-4.1-014
      addReqOnce("NSX-4.1-014");
    }
    if (!currentProcFq_.empty() && (inSeqDepth_ > 0 || inProcCond_)) {
      // @req NSX-3.3-011
      // @req NSX-3.3-012
      addReq("NSX-3.3-011");
      addReq("NSX-3.3-012");
      diag_.error("E4012", "sema", st->loc,
                  "nested or conditional 'seq' is not permitted inside 'proc'");
      return;
    }
    if (inNonFuncState_) {
      // @req NSX-4.3-016
      addReq("NSX-4.3-016");
      diag_.error("E4012", "sema", st->loc,
                  "'seq' is not permitted inside a module- or procedure-owned state");
      return;
    }
    bool isProcSeq = !currentProcFq_.empty();
    std::string ownerProcFq = currentProcFq_;
    SeqScopeCtx sctx;
    sctx.scopeId = scopeId;
    sctx.isProcOwned = isProcSeq;
    sctx.ownerProcFq = ownerProcFq;
    sctx.isSimInit = inSimInit_;
    SeqScopeCtx *prevSeqCtx = activeSeqCtx_;
    activeSeqCtx_ = &sctx;
    ++inSeqDepth_;

    std::vector<const StmtAST *> items;
    bool seenNonDecl = false;
    for (const auto &sub : st->stmts) {
      if (!seenNonDecl && sub->kind == StmtAST::Kind::Decl) {
        registerDeclItem(sub->declItem, scopeId);
      } else {
        seenNonDecl = true;
        items.push_back(sub.get());
      }
    }

    std::vector<std::shared_ptr<CoreExpr>> entryComb;
    if (!isProcSeq)
      entryComb.push_back(buildGuardExpr(condStack, st->loc));

    std::vector<CondTerm> seqOuterConds;
    GuardPathKey seqOuterPath;
    buildSeqChain(items, scopeId, seqOuterConds, seqOuterPath, isDeadBranch,
                  sctx, std::move(entryComb), {}, /*isTopEntryChain=*/true);

    // Connect any pending `goto L;` edges to L's resolved target FF
    for (const auto &lbl : sctx.declaredLabels) {
      auto gtIt = sctx.labelIncoming.find(lbl);
      if (gtIt == sctx.labelIncoming.end() || gtIt->second.empty())
        continue;
      auto tgtIt = sctx.labelStepWire.find(lbl);
      if (tgtIt == sctx.labelStepWire.end() || tgtIt->second == "__pending__")
        continue;
      size_t ffIdx = static_cast<size_t>(std::stoul(tgtIt->second));
      for (const auto &ge : gtIt->second)
        seqStepFFs_[ffIdx].nextExprs.push_back(ge);
    }

    --inSeqDepth_;
    activeSeqCtx_ = prevSeqCtx;
    return;
}

void ModuleElaborator::collectProcBodyStmt(const StmtAST *st, unsigned scopeId,
                                           std::vector<CondTerm> &condStack,
                                           GuardPathKey &pathKey, bool isDeadBranch,
                                           bool allowFunc) {
    // @req NSX-1.2-009
    // @req NSX-4.2-009
    // @req NSX-4.2-010
    addReq("NSX-4.2-009");
    if (!allowFunc || !currentFuncFq_.empty() || !currentProcFq_.empty()) {
      diag_.error("E4012", "sema", st->loc,
                  "'proc' body is only permitted at module top level");
    }
    std::string pFq = qualify(scopeId, st->lhsName);
    auto it = syms_.find(pFq);
    if (it == syms_.end()) {
      diag_.error("E4021", "sema", st->lhsLoc,
                  "undeclared procedure '" + st->lhsName + "'");
      return;
    }
    if (it->second.kind != SymbolEntry::Kind::ProcName) {
      diag_.error("E4012", "sema", st->lhsLoc,
                  "'" + st->lhsName + "' is not a 'proc_name'");
      return;
    }
    if (it->second.procHasBody) {
      diag_.error("E4020", "sema", st->lhsLoc,
                  "duplicate body definition for procedure '" + st->lhsName + "'");
      return;
    }
    it->second.procHasBody = true;

    unsigned sid = nextStmtId_++;
    auto actRead = makeRegRef(it->second.procActiveRegFq, st->loc, 1);
    condStack.push_back(CondTerm{nullptr, scopeId, "", false, false, actRead});
    pathKey.push_back({sid, 0});

    std::string prevProc = currentProcFq_;
    bool prevProcCond = inProcCond_;
    int prevFsm = currentFsmId_;
    FsmOwner prevOwner = currentRegionOwner_;
    currentProcFq_ = pFq;
    inProcCond_ = false;
    currentFsmId_ = -1;
    currentRegionOwner_ = FsmOwner::Proc;
    collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/true);
    currentProcFq_ = prevProc;
    inProcCond_ = prevProcCond;
    currentFsmId_ = prevFsm;
    currentRegionOwner_ = prevOwner;

    pathKey.pop_back();
    condStack.pop_back();
    return;
}

void ModuleElaborator::collectStateBodyStmt(const StmtAST *st, unsigned scopeId,
                                            std::vector<CondTerm> &condStack,
                                            GuardPathKey &pathKey, bool isDeadBranch) {
    // @req NSX-4.3-002
    // @req NSX-4.3-006
    // @req NSX-4.3-009
    addReq("NSX-4.3-002");
    addReq("NSX-4.3-006");
    addReq("NSX-4.3-009");
    if (currentFsmId_ < 0) {
      diag_.error("E4021", "sema", st->lhsLoc,
                  "undeclared state '" + st->lhsName + "' in current region");
      return;
    }
    auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
    auto sit = fsm.stateIndex.find(st->lhsName);
    if (sit == fsm.stateIndex.end()) {
      diag_.error("E4021", "sema", st->lhsLoc,
                  "state '" + st->lhsName + "' does not belong to current FSM region");
      return;
    }
    if (!fsm.definedStates.insert(st->lhsName).second) {
      diag_.error("E4020", "sema", st->lhsLoc,
                  "duplicate body definition for state '" + st->lhsName + "'");
      return;
    }
    finalizeFsmInit(fsm);
    unsigned sIdx = sit->second;
    auto cmp = std::make_shared<CoreExpr>();
    cmp->kind = CoreExpr::Kind::Cmp;
    cmp->width = 1;
    cmp->opAttr = "eq";
    cmp->loc = st->loc;
    cmp->args = {
        makeRegRef(fsm.regName, st->loc, fsm.width),
        makeConst(fsm.width, llvm::APInt(256, sIdx), st->loc)};

    bool prevNonFunc = inNonFuncState_;
    if (fsm.owner != FsmOwner::Func) {
      // @req NSX-4.3-016
      inNonFuncState_ = true;
    } else {
      // @req NSX-4.3-017
      // @req NSX-4.3-018
      // @req NSX-4.3-019
      addReq("NSX-4.3-017");
      addReqOnce("NSX-4.3-018");
      addReqOnce("NSX-4.3-019");
    }

    condStack.push_back(CondTerm{nullptr, scopeId, "", false, false, std::move(cmp)});
    pathKey.push_back({fsm.dispatchSid, sIdx});
    collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/false);
    pathKey.pop_back();
    condStack.pop_back();
    inNonFuncState_ = prevNonFunc;
    return;
}

void ModuleElaborator::collectGotoStmt(const StmtAST *st,
                                       const std::vector<CondTerm> &condStack,
                                       const GuardPathKey &pathKey, bool isDeadBranch) {
    // @req NSX-3.4-010
    addReq("NSX-3.4-010");
    if (activeSeqCtx_ && activeSeqCtx_->labelDeclLocs.count(st->lhsName)) {
      // @req NSX-3.3-021
      addReq("NSX-3.3-021");
      if (!isDeadBranch) {
        auto fullJump = buildGuardExpr(condStack, st->loc);
        activeSeqCtx_->labelIncoming[st->lhsName].push_back(fullJump);
        size_t baseLen = 0;
        for (size_t i = 0; i < condStack.size(); ++i) {
          if (condStack[i].directWireFq == activeSeqCtx_->currentStepBaseWireFq) {
            baseLen = i + 1;
            break;
          }
        }
        if (condStack.size() == baseLen) {
          activeSeqCtx_->currentStepUncondGoto = true;
        } else {
          std::vector<CondTerm> localConds(condStack.begin() + baseLen, condStack.end());
          activeSeqCtx_->currentStepExitGotos.push_back(
              buildGuardExpr(localConds, st->loc));
        }
      }
      return;
    }
    if (currentFsmId_ >= 0) {
      auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
      auto sit = fsm.stateIndex.find(st->lhsName);
      if (sit != fsm.stateIndex.end()) {
        // @req NSX-4.3-004
        // @req NSX-4.3-007
        // @req NSX-4.3-011
        addReqOnce("NSX-4.3-004");
        addReq("NSX-4.3-007");
        addReqOnce("NSX-4.3-011");
        FsmTransition tr;
        tr.conds = condStack;
        tr.pathKey = pathKey;
        tr.dead = isDeadBranch;
        tr.targetIdx = sit->second;
        tr.loc = st->loc;
        fsm.transitions.push_back(std::move(tr));
        return;
      }
    }
    // @req NSX-5.3-009
    // @req NSX-5.3-028
    addReq("NSX-4.3-004");
    addReq("NSX-4.3-011");
    addReq("NSX-5.3-009");
    addReq("NSX-5.3-028");
    diag_.error("E4021", "sema", st->lhsLoc,
                "undeclared or out-of-scope jump target '" + st->lhsName + "'");
    return;
}

void ModuleElaborator::collectFinishStmt(const StmtAST *st, unsigned scopeId,
                                         const std::vector<CondTerm> &condStack) {
    // @req NSX-4.2-018
    // @req NSX-4.2-019
    // @req NSX-4.2-028
    addReq("NSX-4.2-018");
    if (st->lhsName.empty()) {
      if (currentProcFq_.empty()) {
        diag_.error("E4012", "sema", st->loc,
                    "'finish' without a procedure name is only permitted inside 'proc'");
        return;
      }
      RawFuncInvoke finv;
      finv.conds = condStack;
      finv.loc = st->loc;
      procs_[currentProcFq_].finishReqs.push_back(std::move(finv));
    } else {
      addReq("NSX-4.2-028");
      std::string pFq = qualify(scopeId, st->lhsName);
      auto it = syms_.find(pFq);
      if (it == syms_.end()) {
        diag_.error("E4021", "sema", st->lhsLoc,
                    "undeclared procedure '" + st->lhsName + "' in finish");
        return;
      }
      if (it->second.kind != SymbolEntry::Kind::ProcName) {
        diag_.error("E4012", "sema", st->lhsLoc,
                    "'" + st->lhsName + "' is not a 'proc_name'");
        return;
      }
      RawFuncInvoke finv;
      finv.conds = condStack;
      finv.loc = st->loc;
      procs_[pFq].finishReqs.push_back(std::move(finv));
    }
    return;
}

void ModuleElaborator::collectFuncBodyStmt(const StmtAST *st, unsigned scopeId,
                                           std::vector<CondTerm> &condStack,
                                           GuardPathKey &pathKey, bool isDeadBranch,
                                           bool allowFunc) {
    // @req NSX-1.3-026
    // @req NSX-1.3-028
    // @req NSX-4.1-009
    // @req NSX-4.1-010
    addReq("NSX-1.3-026");
    addReq("NSX-1.3-028");
    addReq("NSX-4.1-009");
    if (!allowFunc || !currentFuncFq_.empty()) {
      diag_.error("E4012", "sema", st->loc,
                  "'func' body is only permitted at module top level");
    }
    std::string fnFq;
    if (st->funcInstName.empty()) {
      fnFq = qualify(scopeId, st->funcName);
      auto it = syms_.find(fnFq);
      if (it == syms_.end()) {
        diag_.error("E4021", "sema", st->funcNameLoc,
                    "undeclared control port '" + st->funcName + "'");
        return;
      }
      if (it->second.kind != SymbolEntry::Kind::FuncIn &&
          it->second.kind != SymbolEntry::Kind::FuncSelf) {
        diag_.error("E4012", "sema", st->funcNameLoc,
                    "'func' body target '" + st->funcName +
                        "' must be 'func_in' or 'func_self'");
        return;
      }
    } else {
      addReq("NSX-1.3-027");
      std::string instPrefix = qualify(scopeId, st->funcInstName);
      auto sit = syms_.find(instPrefix);
      if (sit == syms_.end() ||
          sit->second.kind == SymbolEntry::Kind::PoisonedInstance) {
        if (sit == syms_.end())
          diag_.error("E4021", "sema", st->funcInstLoc,
                      "undeclared child instance '" + st->funcInstName + "'");
        return;
      }
      if (sit->second.kind != SymbolEntry::Kind::Submodule) {
        diag_.error("E4016", "sema", st->funcInstLoc,
                    "'" + st->funcInstName + "' is not a child module instance");
        return;
      }
      if (st->funcInstIndexExpr) {
        auto idxOpt = evalConstIntExpr(st->funcInstIndexExpr.get(), scopeId);
        if (!idxOpt || *idxOpt < 0 ||
            static_cast<uint64_t>(*idxOpt) >= sit->second.subArrayLen) {
          diag_.error("E4015", "sema", st->funcInstLoc,
                      "child instance index out of range in 'func'");
          return;
        }
        instPrefix += "__" + std::to_string(*idxOpt);
      } else if (sit->second.subArrayLen > 0) {
        diag_.error("E4016", "sema", st->funcInstLoc,
                    "child array '" + st->funcInstName + "' requires an index");
        return;
      }
      fnFq = instPrefix + "__" + st->funcName;
      auto it = syms_.find(fnFq);
      if (it == syms_.end() ||
          it->second.kind != SymbolEntry::Kind::FuncOut) {
        diag_.error("E4021", "sema", st->funcNameLoc,
                    "child instance has no 'func_out' port '" +
                        st->funcName + "'");
        return;
      }
    }
    auto &fnSym = syms_.at(fnFq);
    if (fnSym.funcHasBody) {
      diag_.error("E4020", "sema", st->funcNameLoc,
                  "duplicate body definition for control port '" +
                      st->funcName + "'");
      return;
    }
    fnSym.funcHasBody = true;

    unsigned sid = nextStmtId_++;
    mutexStmtIds_.insert(sid);
    condStack.push_back({nullptr, scopeId, fnFq, false, false});
    pathKey.push_back({sid, 0});
    std::string prevFunc = currentFuncFq_;
    std::string prevProc = currentProcFq_;
    int prevFsm = currentFsmId_;
    FsmOwner prevOwner = currentRegionOwner_;
    currentFuncFq_ = fnFq;
    currentProcFq_.clear();
    currentFsmId_ = -1;
    currentRegionOwner_ = FsmOwner::Func;
    collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/true);
    currentFuncFq_ = prevFunc;
    currentProcFq_ = prevProc;
    currentFsmId_ = prevFsm;
    currentRegionOwner_ = prevOwner;
    pathKey.pop_back();
    condStack.pop_back();
    return;
}

void ModuleElaborator::collectReturnStmt(const StmtAST *st, unsigned scopeId,
                                         std::vector<CondTerm> &condStack,
                                         GuardPathKey &pathKey, bool isDeadBranch) {
    // @req NSX-4.1-011
    // @req NSX-4.1-012
    addReq("NSX-4.1-011");
    addReq("NSX-4.1-012");
    analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
    if (currentFuncFq_.empty()) {
      diag_.error("E4012", "sema", st->loc,
                  "'return' is only permitted inside a 'func' body");
      return;
    }
    const auto &retName = syms_.at(currentFuncFq_).funcReturn;
    if (retName.empty()) {
      diag_.error("E4012", "sema", st->loc,
                  "control port has no return signal");
      return;
    }
    collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                           isDeadBranch);
    RawGuardedStmt gs;
    gs.conds = condStack;
    gs.pathKey = pathKey;
    gs.dead = isDeadBranch;
    gs.rhs = st->rhs.get();
    gs.rhsScopeId = scopeId;
    gs.loc = st->loc;
    prepareGuardedStmt(gs, syms_.at(retName).width);
    addCombOrInoutWrite(retName, std::move(gs));
    return;
}

} // namespace nsx::fe::sema_detail
