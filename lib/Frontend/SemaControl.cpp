// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

#include <array>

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

std::string ModuleElaborator::allocCtrlReg(const std::string &display,
                                           const SourceLoc &loc,
                                           unsigned scopeId,
                                           const CtrlRegSpec &spec) {
  std::string fq = "__nsx_ctl_" + std::to_string(nextCtrlUid_++) + "_r";
  SymbolEntry se;
  se.kind = SymbolEntry::Kind::Reg;
  se.width = spec.width;
  se.loc = loc;
  se.displayName = display;
  se.declScopeId = scopeId;
  se.clockSignal = scopes_[scopeId].clockSignal;
  se.resetSignal = scopes_[scopeId].resetSignal;
  se.hasReset = !spec.forceNoReset && scopes_[scopeId].hasReset;
  se.regHasInit = !spec.forceNoReset && spec.hasInit;
  se.powerOnZero = spec.forceNoReset;
  se.initHex = spec.initHex;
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
    return makeConst(1, FeAPInt(256, 0), loc);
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
    op->args = {e, makeConst(regW, FeAPInt(256, 1), e->loc)};
    return op;
  }
  auto copy = std::make_shared<CoreExpr>(*e);
  copy->args.clear();
  copy->args.reserve(e->args.size());
  for (const auto &a : e->args)
    copy->args.push_back(cloneWithRegIncDecSubst(a, regFq, delta, regW));
  return copy;
}

int ModuleElaborator::ensureRegionFsm(int existingFsmId, unsigned scopeId, FsmOwner owner,
                    const SourceLoc &loc) {
  if (existingFsmId >= 0 &&
      fsms_[static_cast<size_t>(existingFsmId)].owner == owner &&
      fsms_[static_cast<size_t>(existingFsmId)].scopeId == scopeId)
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
  auto n = static_cast<unsigned>(fsm.stateNames.size());
  fsm.width = (n <= 2) ? 1U : log2Ceil32(n);
  if (index_) {
    for (const auto &[sName, symId] : fsm.stateSymbolIds) {
      (void)sName;
      index_->updateSymbolWidth(symId, {fsm.width, fsm.width, fsm.width}, false,
                                true);
    }
  }
  if (fsm.hasFirstState) {
    auto it = fsm.stateIndex.find(fsm.firstStateName);
    if (it == fsm.stateIndex.end()) {
      addReq("NSX-4.3-004");
      diag_.error("E4021", "sema", fsm.firstStateLoc,
                  "unknown initial state '" + fsm.firstStateName + "'");
      fsm.initIdx = 0;
    } else {
      fsm.initIdx = it->second;
      auto idIt = fsm.stateSymbolIds.find(fsm.firstStateName);
      if (idIt != fsm.stateSymbolIds.end()) {
        recordSymbolRef(fsm.scopeId,
                        {idIt->second, fsm.firstStateLoc, fsm.firstStateName,
                         fsm.width, false});
      }
    }
  } else {
    fsm.initIdx = 0;
  }
  FeAPInt iv(fsm.width, fsm.initIdx);
  fsm.regName = allocCtrlReg("__fsm_" + std::to_string(fsm.id), fsm.loc,
                             fsm.scopeId, {fsm.width, apIntToHex(iv), true});
  syms_[fsm.regName].isFsmState = true;
  syms_[fsm.regName].fsmStateNames = fsm.stateNames;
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

void ModuleElaborator::finalizeProcHardware() {
  for (const auto &pFq : procOrder_) {
    // @req NSX-4.2-008
    addReqOnce("NSX-4.2-008");
    if (scopes_[procs_.at(pFq).scopeId].hasReset) {
      // @req NSX-6.1-015
      addReqOnce("NSX-6.1-015");
    }
    const auto &pr = procs_.at(pFq);
    std::vector<std::shared_ptr<CoreExpr>> sConds;
    sConds.reserve(pr.startReqs.size());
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
    fConds.reserve(pr.finishReqs.size());
    for (const auto &r : pr.finishReqs)
      fConds.push_back(buildGuardExpr(r.conds, r.loc));
    addDirectCombWrite(pr.finishWireFq, makeOrList(fConds, pr.loc), pr.loc);

    auto startW = makeWireRef(pr.startWireFq, pr.loc, 1);
    auto finW = makeWireRef(pr.finishWireFq, pr.loc, 1);
    auto actR = makeRegRef(pr.activeRegFq, pr.loc, 1);
    auto one = makeConst(1, FeAPInt(256, 1), pr.loc);
    auto zero = makeConst(1, FeAPInt(256, 0), pr.loc);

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
}

void ModuleElaborator::finalizeSeqAndWaitHardware() {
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
}

std::vector<ModuleElaborator::FsmTransition>
ModuleElaborator::collectActiveFsmTransitions(const FsmInfo &fsm) {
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
        diag_.error(
            "E4032", "sema", t.loc,
            "unconditional simultaneous transitions to different states in FSM");
        break;
      }
      continue;
    }
    seenKeys[t.pathKey] = {t.targetIdx, t.loc};
    activeTrans.push_back(t);
  }
  return activeTrans;
}

bool ModuleElaborator::areFsmTransitionsAllMutex(
    const std::vector<FsmTransition> &activeTrans) const {
  for (size_t i = 0; i < activeTrans.size(); ++i) {
    for (size_t j = i + 1; j < activeTrans.size(); ++j) {
      if (activeTrans[i].targetIdx != activeTrans[j].targetIdx &&
          !arePathKeysMutex(activeTrans[i].pathKey, activeTrans[j].pathKey))
        return false;
    }
  }
  return true;
}

void ModuleElaborator::emitMutexFsmTransitions(
    const FsmInfo &fsm, const std::vector<FsmTransition> &activeTrans) {
  std::vector<std::shared_ptr<CoreExpr>> guards;
  guards.reserve(activeTrans.size());
  for (const auto &t : activeTrans)
    guards.push_back(buildGuardExpr(t.conds, t.loc));
  auto anyGuard = makeOrList(guards, activeTrans[0].loc);
  auto valExpr =
      makeConst(fsm.width, FeAPInt(256, activeTrans.back().targetIdx),
                activeTrans.back().loc);
  for (size_t i = activeTrans.size() - 1; i > 0; --i) {
    size_t idx = i - 1;
    auto mx = std::make_shared<CoreExpr>();
    mx->kind = CoreExpr::Kind::Mux;
    mx->width = fsm.width;
    mx->loc = activeTrans[idx].loc;
    mx->args = {guards[idx],
                makeConst(fsm.width, FeAPInt(256, activeTrans[idx].targetIdx),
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
}

void ModuleElaborator::emitGroupedFsmTransitions(
    const FsmInfo &fsm, const std::vector<FsmTransition> &activeTrans) {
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
          makeConst(fsm.width, FeAPInt(256, targetIdx), t.loc);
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
      gs.pathKey.emplace_back(nextStmtId_++, targetIdx);
      gs.conds.push_back(CondTerm{nullptr, fsm.scopeId, "", false, false,
                                  makeOrList(tGuards, gLoc)});
      gs.preLoweredRhs =
          makeConst(fsm.width, FeAPInt(256, targetIdx), gLoc);
      combDeps_.try_emplace(fsm.regName);
      regWrites_[fsm.regName].push_back(std::move(gs));
    }
  }
}

void ModuleElaborator::finalizeSingleFsmHardware(FsmInfo &fsm) {
  // @req NSX-4.3-005
  // @req NSX-4.3-008
  addReqOnce("NSX-4.3-005");
  addReqOnce("NSX-4.3-008");
  if (fsm.owner == FsmOwner::Proc) {
    // @req NSX-4.3-010
    addReqOnce("NSX-4.3-010");
  }
  finalizeFsmInit(fsm);
  auto &deadList = syms_[fsm.regName].deadFsmTransitions;
  for (const auto &t : fsm.transitions) {
    if (!t.dead)
      continue;
    std::shared_ptr<CoreExpr> deadGuard = makeConst(1, FeAPInt(256, 0), t.loc);
    for (const auto &ct : t.conds) {
      if (ct.preLoweredCond && !ct.invert)
        deadGuard = makeLogicAnd(ct.preLoweredCond, std::move(deadGuard), t.loc);
    }
    CoreGuardedValue gv;
    gv.guard = std::move(deadGuard);
    gv.value = makeConst(fsm.width, FeAPInt(256, t.targetIdx), t.loc);
    gv.loc = t.loc;
    deadList.push_back(std::move(gv));
  }
  auto activeTrans = collectActiveFsmTransitions(fsm);
  if (activeTrans.size() > 1) {
    // @req NSX-4.3-015
    addReqOnce("NSX-4.3-015");
  }
  if (activeTrans.empty())
    return;
  auto &rawList = syms_[fsm.regName].rawFsmTransitions;
  rawList.reserve(activeTrans.size());
  for (const auto &t : activeTrans) {
    CoreGuardedValue gv;
    gv.guard = buildGuardExpr(t.conds, t.loc);
    gv.value = makeConst(fsm.width, FeAPInt(256, t.targetIdx), t.loc);
    gv.loc = t.loc;
    rawList.push_back(std::move(gv));
  }
  if (areFsmTransitionsAllMutex(activeTrans))
    emitMutexFsmTransitions(fsm, activeTrans);
  else
    emitGroupedFsmTransitions(fsm, activeTrans);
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
  finalizeProcHardware();
  finalizeSeqAndWaitHardware();

  // 4. Finalize FSM initial state and state transition writes
  for (auto &fsm : fsms_)
    finalizeSingleFsmHardware(fsm);
}

static size_t findStepBaseCondLen(const std::vector<CondTerm> &condStack,
                                  const std::string &baseWireFq) {
  for (size_t i = 0; i < condStack.size(); ++i) {
    if (condStack[i].directWireFq == baseWireFq)
      return i + 1;
  }
  return 0;
}

static void bindNamedFuncCallParams(
    const ExprAST *callE, const std::vector<std::string> &params,
    const std::string &prefix,
    std::vector<std::pair<std::string, const ExprAST *>> &bound) {
  std::map<std::string, const ExprAST *> byName;
  for (const auto &a : callE->callArgs) {
    if (!a.paramName.empty() && !byName.count(a.paramName))
      byName[a.paramName] = a.expr.get();
  }
  for (const auto &pnFq : params) {
    std::string rawPn = (pnFq.size() > prefix.size() &&
                         pnFq.compare(0, prefix.size(), prefix) == 0)
                            ? pnFq.substr(prefix.size())
                            : pnFq;
    auto it = byName.find(rawPn);
    if (it != byName.end())
      bound.emplace_back(pnFq, it->second);
  }
}

static std::vector<std::pair<std::string, const ExprAST *>>
bindFuncCallParams(const ExprAST *callE, const std::vector<std::string> &params,
                   const std::string &prefix, bool &hasNamedOut) {
  hasNamedOut = false;
  for (const auto &a : callE->callArgs) {
    if (!a.paramName.empty()) {
      hasNamedOut = true;
      break;
    }
  }
  std::vector<std::pair<std::string, const ExprAST *>> bound;
  if (hasNamedOut) {
    bindNamedFuncCallParams(callE, params, prefix, bound);
  } else if (callE->callArgs.size() == params.size()) {
    bound.reserve(params.size());
    const size_t n = std::min(params.size(), callE->callArgs.size());
    for (size_t i = 0; i < n; ++i)
      bound.emplace_back(params[i], callE->callArgs[i].expr.get());
  }
  return bound;
}

void ModuleElaborator::recordProcFormalArgWrites(
    const ExprAST *callE, const std::string &procFq, unsigned scopeId,
    const std::vector<CondTerm> &condStack, const GuardPathKey &pathKey,
    bool isDeadBranch) {
  const auto &pSym = syms_.at(procFq);
  const auto &fRegs = pSym.procFormalRegs;
  if (callE->callArgs.size() != fRegs.size() || fRegs.empty())
    return;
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
        gs.isProcFormalWrite = true;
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
      gs.isProcFormalWrite = true;
      gs.rhs = argE;
      gs.rhsScopeId = scopeId;
      gs.loc = callE->loc;
      combDeps_.try_emplace(rFq);
      prepareGuardedStmt(gs, rit->second.width);
      regWrites_[rFq].push_back(std::move(gs));
    }
  }
}

void ModuleElaborator::recordProcCallEffects(
    const ExprAST *callE, const NonFuncCallInfo &nfc, unsigned scopeId,
    std::vector<CondTerm> &condStack, const GuardPathKey &pathKey,
    bool isDeadBranch) {
  bool isInvoke = (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke);
  if (inSimInit_ && !isDeadBranch && config_.compatMode != CompatMode::Nsl) {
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
  recordProcFormalArgWrites(callE, nfc.target, scopeId, condStack, pathKey,
                            isDeadBranch);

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
             !activeSeqCtx_->currentStepBaseWireFq.empty() && !isDeadBranch) {
    // Direct proc call inside func seq waits until Q finishes
    // @req NSX-4.2-020
    // @req NSX-4.2-021
    addReq("NSX-4.2-020");
    addReq("NSX-4.2-021");
    size_t baseLen =
        findStepBaseCondLen(condStack, activeSeqCtx_->currentStepBaseWireFq);
    std::vector<CondTerm> localConds(
        condStack.begin() + static_cast<std::ptrdiff_t>(baseLen),
        condStack.end());
    activeSeqCtx_->currentStepHasProcWait = true;
    activeSeqCtx_->currentStepProcCalleeFq = nfc.target;
    activeSeqCtx_->currentStepProcWaitGuard =
        buildGuardExpr(localConds, callE->loc);
  }
}

void ModuleElaborator::recordFuncCallEffects(
    const ExprAST *callE, const std::string &calleeFq, unsigned scopeId,
    std::vector<CondTerm> &condStack, const GuardPathKey &pathKey,
    bool isDeadBranch) {
  const auto &it = syms_.at(calleeFq);
  const auto &params = it.funcParams;
  bool hasNamed = false;
  auto bound =
      bindFuncCallParams(callE, params, scopes_[it.declScopeId].prefix, hasNamed);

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
    auto pIt = syms_.find(pnameFq);
    if (pIt == syms_.end() || pIt->second.isPoisoned)
      continue;
    const unsigned paramWidth = pIt->second.width;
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
    prepareGuardedStmt(gs, paramWidth);
    addCombOrInoutWrite(pnameFq, std::move(gs));
  }

  RawFuncInvoke inv;
  inv.conds = condStack;
  freezeCondStack(inv.conds, callE->loc);
  inv.loc = callE->loc;
  for (const auto &ct : inv.conds) {
    if (ct.preLoweredCond)
      collectCoreExprDeps(ct.preLoweredCond.get(), combDeps_[calleeFq]);
    else if (!ct.directWireFq.empty())
      combDeps_[calleeFq].insert(ct.directWireFq);
    else
      collectDeps(ct.expr, ct.scopeId, combDeps_[calleeFq]);
  }
  funcInvocations_[calleeFq].push_back(std::move(inv));
}

void ModuleElaborator::recordCallEffects(const ExprAST *callE, unsigned scopeId,
                       std::vector<CondTerm> &condStack,
                       const GuardPathKey &pathKey, bool isDeadBranch) {
  auto nfc = classifyNonFuncCall(callE, scopeId);
  if (nfc.kind == NonFuncCallInfo::Kind::ProcCall ||
      nfc.kind == NonFuncCallInfo::Kind::ProcInvoke) {
    recordProcCallEffects(callE, nfc, scopeId, condStack, pathKey,
                          isDeadBranch);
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
  recordFuncCallEffects(callE, *fqOpt, scopeId, condStack, pathKey,
                        isDeadBranch);
}

void ModuleElaborator::collectIncDecSideEffects(
    const ExprAST *e, unsigned scopeId, const std::vector<CondTerm> &condStack,
    const GuardPathKey &pathKey, bool isDeadBranch) {
  std::string fq = qualify(scopeId, e->name);
  auto it = syms_.find(fq);
  if (it == syms_.end())
    return;
  bool isInc = (e->incDecOp == IncDecKind::PreInc ||
                e->incDecOp == IncDecKind::PostInc);
  if (it->second.kind == SymbolEntry::Kind::Reg) {
    addReq("NSX-2.5-001");
    addReq("NSX-2.5-005");
    RawGuardedStmt gs;
    gs.conds = condStack;
    if (elabEpoch_ > 0 || inSimInit_)
      freezeCondStack(gs.conds, e->loc);
    gs.pathKey = pathKey;
    gs.dead = isDeadBranch;
    gs.loc = e->loc;
    gs.incDecDelta = isInc ? 1 : -1;
    gs.incDecTarget = fq;
    gs.incDecWidth = it->second.width;
    regWrites_[fq].push_back(std::move(gs));
    return;
  }
  if (it->second.kind != SymbolEntry::Kind::StructVar ||
      !it->second.structIsReg || it->second.structArrayLen != 0)
    return;

  addReq("NSX-1.5-020");
  addReq("NSX-2.5-001");
  addReq("NSX-2.5-005");
  const auto &layout = structDefs_.at(it->second.structName);
  auto regRef = makeScalarRefExpr(fq, layout.totalWidth, e->loc);
  auto wholeNext = std::make_shared<CoreExpr>();
  wholeNext->kind = isInc ? CoreExpr::Kind::Add : CoreExpr::Kind::Sub;
  wholeNext->width = layout.totalWidth;
  wholeNext->loc = e->loc;
  wholeNext->reqIds = {isInc ? "NSX-2.5-001" : "NSX-2.5-005"};
  wholeNext->args = {
      std::move(regRef),
      makeConst(layout.totalWidth, FeAPInt(256, 1), e->loc)};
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
    kT.emplace_back(cid, 0);
    condStack.push_back({e->children[0].get(), scopeId, "", false, false});
    collectExprSideEffects(e->children[1].get(), scopeId, condStack, kT,
                           isDeadBranch);
    condStack.pop_back();
    GuardPathKey kF = pathKey;
    kF.emplace_back(cid, 1);
    condStack.push_back({e->children[0].get(), scopeId, "", true, false});
    collectExprSideEffects(e->children[2].get(), scopeId, condStack, kF,
                           isDeadBranch);
    condStack.pop_back();
    return;
  }
  if (e->kind == ExprAST::Kind::IncDec) {
    collectIncDecSideEffects(e, scopeId, condStack, pathKey, isDeadBranch);
    return;
  }
  if (e->kind == ExprAST::Kind::Call) {
    if (tryGetCompatStructCast(e) != nullptr) {
      for (const auto &ca : e->callArgs)
        collectExprSideEffects(ca.expr.get(), scopeId, condStack, pathKey,
                               isDeadBranch);
      return;
    }
    recordCallEffects(e, scopeId, condStack, pathKey, isDeadBranch);
    return;
  }
  for (const auto &ch : e->children)
    collectExprSideEffects(ch.get(), scopeId, condStack, pathKey,
                           isDeadBranch);
}

bool ModuleElaborator::stmtMayJumpSeqLabel(const StmtAST *st, const SeqScopeCtx &sctx) {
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

bool ModuleElaborator::regFqMatchesAnyInSet(
    const std::string &fq, const std::set<std::string> &regs) const {
  if (regs.count(fq) > 0)
    return true;
  auto it = syms_.find(fq);
  if (it == syms_.end() || it->second.kind != SymbolEntry::Kind::StructVar ||
      !it->second.structIsReg || it->second.structArrayLen != 0) {
    return false;
  }
  const auto &members = structDefs_.at(it->second.structName).members;
  return std::any_of(members.begin(), members.end(), [&](const auto &ml) {
    return regs.count(fq + "__m__" + ml.name) > 0;
  });
}

namespace {

const ExprAST *extractBaseIdentExpr(const ExprAST *e) {
  const ExprAST *cur = e;
  while (cur && (cur->kind == ExprAST::Kind::MemberAccess ||
                 cur->kind == ExprAST::Kind::BitSelect ||
                 cur->kind == ExprAST::Kind::Slice) &&
         !cur->children.empty()) {
    cur = cur->children[0].get();
  }
  return (cur && cur->kind == ExprAST::Kind::Ident) ? cur : nullptr;
}

std::string extractCallTargetProcName(const ExprAST &e) {
  if (!e.callee)
    return {};
  if (e.callee->kind == ExprAST::Kind::Ident)
    return e.callee->name;
  if (e.callee->kind == ExprAST::Kind::MemberAccess &&
      e.callee->name == "invoke" && !e.callee->children.empty() &&
      e.callee->children[0]->kind == ExprAST::Kind::Ident) {
    return e.callee->children[0]->name;
  }
  return {};
}

} // namespace

bool ModuleElaborator::exprWritesAnyRegInSet(
    const ExprAST *e, unsigned scopeId,
    const std::set<std::string> &regs) const {
  if (!e || regs.empty())
    return false;
  if (e->kind == ExprAST::Kind::IncDec &&
      regFqMatchesAnyInSet(qualify(scopeId, e->name), regs)) {
    return true;
  }
  if (e->kind == ExprAST::Kind::Call) {
    std::string procName = extractCallTargetProcName(*e);
    if (!procName.empty()) {
      auto pit = syms_.find(qualify(scopeId, procName));
      if (pit != syms_.end() && pit->second.kind == SymbolEntry::Kind::ProcName &&
          std::any_of(pit->second.procFormalRegs.begin(),
                      pit->second.procFormalRegs.end(), [&](const auto &pFq) {
                        return regFqMatchesAnyInSet(pFq, regs);
                      })) {
        return true;
      }
    }
  }
  if (std::any_of(e->children.begin(), e->children.end(), [&](const auto &ch) {
        return exprWritesAnyRegInSet(ch.get(), scopeId, regs);
      })) {
    return true;
  }
  return std::any_of(e->callArgs.begin(), e->callArgs.end(),
                     [&](const auto &ca) {
                       return exprWritesAnyRegInSet(ca.expr.get(), scopeId,
                                                    regs);
                     });
}

bool ModuleElaborator::assignStmtWritesAnyRegInSet(
    const StmtAST *st, unsigned scopeId,
    const std::set<std::string> &regs) const {
  if (!st->isSync)
    return false;
  if (st->isLhsUnpack) {
    return std::any_of(
        st->lhsUnpackTargets.begin(), st->lhsUnpackTargets.end(),
        [&](const auto &te) {
          const ExprAST *id = extractBaseIdentExpr(te.get());
          return id &&
                 regFqMatchesAnyInSet(qualify(scopeId, id->name), regs);
        });
  }
  if (!st->lhsName.empty() &&
      regFqMatchesAnyInSet(qualify(scopeId, st->lhsName), regs)) {
    return true;
  }
  if (st->lhsExpr && st->lhsExpr->kind == ExprAST::Kind::MemberAccess) {
    const ExprAST *id = extractBaseIdentExpr(st->lhsExpr.get());
    if (id) {
      std::string baseFq = qualify(scopeId, id->name);
      if (regs.count(baseFq + "__m__" + st->lhsExpr->name) > 0)
        return true;
    }
  }
  const ExprAST *baseId = extractBaseIdentExpr(st->lhsExpr.get());
  return baseId && regFqMatchesAnyInSet(qualify(scopeId, baseId->name), regs);
}

bool ModuleElaborator::stmtWritesAnyRegInSet(const StmtAST *st, unsigned scopeId,
                           const std::set<std::string> &regs) const {
  if (!st || regs.empty())
    return false;
  const std::array<const ExprAST *, 6> directExprs = {
      st->lhsExpr.get(), st->lhsIndex.get(),  st->rhs.get(),
      st->cond.get(),    st->incDecExpr.get(), st->callExpr.get()};
  if (std::any_of(directExprs.begin(), directExprs.end(),
                  [&](const ExprAST *ex) {
                    return exprWritesAnyRegInSet(ex, scopeId, regs);
                  })) {
    return true;
  }
  if (std::any_of(st->simArgs.begin(), st->simArgs.end(), [&](const auto &sa) {
        return exprWritesAnyRegInSet(sa.get(), scopeId, regs);
      })) {
    return true;
  }
  if (st->kind == StmtAST::Kind::Assign &&
      assignStmtWritesAnyRegInSet(st, scopeId, regs)) {
    return true;
  }
  const std::array<const StmtAST *, 3> childStmts = {
      st->thenBranch.get(), st->elseBranch.get(), st->forUpdateStmt.get()};
  if (std::any_of(childStmts.begin(), childStmts.end(),
                  [&](const StmtAST *cs) {
                    return stmtWritesAnyRegInSet(cs, scopeId, regs);
                  })) {
    return true;
  }
  if (std::any_of(st->branches.begin(), st->branches.end(),
                  [&](const auto &br) {
                    return exprWritesAnyRegInSet(br.cond.get(), scopeId, regs) ||
                           stmtWritesAnyRegInSet(br.body.get(), scopeId, regs);
                  })) {
    return true;
  }
  if (std::any_of(st->forInits.begin(), st->forInits.end(),
                  [&](const auto &fi) {
                    return (fi.isAssign &&
                            regFqMatchesAnyInSet(qualify(scopeId, fi.name),
                                                 regs)) ||
                           exprWritesAnyRegInSet(fi.expr.get(), scopeId, regs);
                  })) {
    return true;
  }
  return std::any_of(st->stmts.begin(), st->stmts.end(), [&](const auto &s) {
    return stmtWritesAnyRegInSet(s.get(), scopeId, regs);
  });
}

static bool isConstOneExpr(const std::shared_ptr<CoreExpr> &e) {
  return e && e->kind == CoreExpr::Kind::Const && e->hexVal == "1";
}

std::vector<std::string>
ModuleElaborator::collectPendingSeqLabels(const SeqScopeCtx &sctx) {
  std::vector<std::string> attachedLabels;
  for (const auto &lbl : sctx.declaredLabels) {
    auto it = sctx.labelStepWire.find(lbl);
    if (it != sctx.labelStepWire.end() && it->second == "__pending__")
      attachedLabels.push_back(lbl);
  }
  return attachedLabels;
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerSeqBoolCond(const ExprAST *cond, unsigned scopeId) {
  if (!cond)
    return makeConst(1, FeAPInt(256, 0), mod_.loc);
  analyzeExpr(cond, /*inConcat=*/false, scopeId);
  auto cInfo = getCachedInfo(cond, scopeId);
  if (cInfo.kind == ExprEvalInfo::Kind::Invalid)
    return makeConst(1, FeAPInt(256, 0), cond->loc);
  unsigned cw = (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : cInfo.w.s;
  return toBool1(lowerExpr(cond, scopeId, cw), cond->loc);
}

std::string ModuleElaborator::allocSeqStepActivation(
    const char *wireDisplay, const char *ffDisplay, const SourceLoc &loc,
    bool isEntryCandidate, const std::vector<std::string> &attachedLabels,
    SeqChainCtx &flow) {
  bool isPureEntry = isEntryCandidate && !flow.sctx.isProcOwned &&
                     flow.ffIncoming.empty() && attachedLabels.empty();
  std::string actW = allocCtrlWire(wireDisplay, loc, flow.scopeId, 1);
  if (isPureEntry) {
    addDirectCombWrite(actW, makeOrList(flow.combEntryConds, loc), loc);
  } else {
    std::string stepFF =
        allocCtrlReg(ffDisplay, loc, flow.scopeId,
                     {1, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
    size_t ffIdx = seqStepFFs_.size();
    seqStepFFs_.push_back(
        SeqStepFFInfo{stepFF, flow.sctx.ownerProcFq,
                      isEntryCandidate && flow.sctx.isProcOwned,
                      flow.ffIncoming, loc});
    for (const auto &lbl : attachedLabels)
      flow.sctx.labelStepWire[lbl] = std::to_string(ffIdx);
    std::vector<std::shared_ptr<CoreExpr>> terms;
    terms.reserve(1 + flow.combEntryConds.size());
    terms.push_back(makeRegRef(stepFF, loc, 1));
    for (const auto &ce : flow.combEntryConds)
      terms.push_back(ce);
    addDirectCombWrite(actW, makeOrList(terms, loc), loc);
  }
  flow.combEntryConds.clear();
  flow.ffIncoming.clear();
  return actW;
}

void ModuleElaborator::handleSeqMisplacedDecl(const StmtAST *st,
                                              unsigned scopeId) {
  if (st->declItem.kind == DeclItemAST::Kind::LabelName)
    addReq("NSX-3.3-006");
  diag_.error(
      "E2001", "parse", st->loc,
      "internal declaration in 'seq' must appear before position labels and statements");
  registerDeclItem(st->declItem, scopeId);
}

void ModuleElaborator::handleSeqLabelDef(const StmtAST *st, SeqScopeCtx &sctx) {
  // @req NSX-3.3-006
  // @req NSX-3.3-020
  addReq("NSX-3.3-006");
  addReq("NSX-3.3-020");
  if (!sctx.labelDeclLocs.count(st->lhsName)) {
    diag_.error("E4021", "sema", st->loc,
                "position label '" + st->lhsName +
                    "' must be declared with 'label_name' before definition");
    return;
  }
  auto idIt = sctx.labelSymbolIds.find(st->lhsName);
  if (idIt != sctx.labelSymbolIds.end()) {
    const SourceLoc &lloc = st->lhsLoc.file.empty() ? st->loc : st->lhsLoc;
    recordSymbolRef(sctx.scopeId,
                    {idIt->second, lloc, st->lhsName, 1, false});
  }
  if (!sctx.definedLabels.insert(st->lhsName).second) {
    diag_.error("E4020", "sema", st->loc,
                "duplicate position label definition '" + st->lhsName + "'");
  } else {
    // Attach this label name to the next step allocated in this chain
    sctx.labelStepWire[st->lhsName] = "__pending__";
  }
}

void ModuleElaborator::buildSeqWhileItem(
    const StmtAST *st, bool isEntryCandidate,
    const std::vector<std::string> &attachedLabels, SeqChainCtx &flow) {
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

  std::string w0FF =
      allocCtrlReg("__seq_while_w0", st->loc, flow.scopeId,
                   {1, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
  size_t w0FFIdx = seqStepFFs_.size();
  seqStepFFs_.push_back(
      SeqStepFFInfo{w0FF, flow.sctx.ownerProcFq,
                    isEntryCandidate && flow.sctx.isProcOwned,
                    flow.ffIncoming, st->loc});
  for (const auto &lbl : attachedLabels)
    flow.sctx.labelStepWire[lbl] = std::to_string(w0FFIdx);

  std::string w0ActW = allocCtrlWire("__seq_while_act0", st->loc, flow.scopeId, 1);
  std::vector<std::shared_ptr<CoreExpr>> w0Terms;
  w0Terms.reserve(1 + flow.combEntryConds.size());
  w0Terms.push_back(makeRegRef(w0FF, st->loc, 1));
  for (const auto &ce : flow.combEntryConds)
    w0Terms.push_back(ce);
  addDirectCombWrite(w0ActW, makeOrList(w0Terms, st->loc), st->loc);
  flow.combEntryConds.clear();
  flow.ffIncoming.clear();

  auto w0ActExpr = makeWireRef(w0ActW, st->loc, 1);
  auto condBool = lowerSeqBoolCond(st->cond.get(), flow.scopeId);

  auto exitOnFalse =
      makeLogicAnd(w0ActExpr, makeLogicNot(condBool, st->loc), st->loc);
  auto enterBody0 = makeLogicAnd(w0ActExpr, condBool, st->loc);

  std::vector<const StmtAST *> bodyItems;
  bodyItems.reserve(st->stmts.size());
  for (const auto &bs : st->stmts)
    bodyItems.push_back(bs.get());

  const SeqChainEnv subEnv{flow.scopeId, flow.outerConds, flow.outerPath,
                           flow.isDeadBranch, flow.sctx};
  if (bodyItems.size() <= 1) {
    // @req NSX-3.3-025
    addReqOnce("NSX-3.3-025");
    // Single-step while body: executes on enterBody0, loops back to w0FF
    std::vector<std::shared_ptr<CoreExpr>> b1Comb = {enterBody0};
    auto b1Exits = buildSeqChain(bodyItems, subEnv, b1Comb, {}, false);
    for (const auto &ex : b1Exits)
      seqStepFFs_[w0FFIdx].nextExprs.push_back(ex);
    flow.ffIncoming = {exitOnFalse};
    return;
  }

  // Multi-step while body (B_0 .. B_{K-1})
  std::vector<const StmtAST *> headItem = {bodyItems[0]};
  auto afterB0 = buildSeqChain(headItem, subEnv, {enterBody0}, {}, false);
  std::vector<const StmtAST *> restItems(
      bodyItems.begin() + 1,
      bodyItems.begin() + static_cast<std::ptrdiff_t>(bodyItems.size() - 1));
  auto beforeLast = buildSeqChain(restItems, subEnv, {}, afterB0, false);
  std::vector<const StmtAST *> lastItem = {bodyItems.back()};
  auto afterLast = buildSeqChain(lastItem, subEnv, {}, beforeLast, false);

  std::set<std::string> condRegs;
  collectExprRegReads(st->cond.get(), flow.scopeId, condRegs);
  bool writesCondReg =
      stmtWritesAnyRegInSet(bodyItems.back(), flow.scopeId, condRegs);

  std::vector<std::shared_ptr<CoreExpr>> nextExits = {exitOnFalse};
  if (!writesCondReg) {
    nextExits.reserve(1 + afterLast.size());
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
  flow.ffIncoming = std::move(nextExits);
}

static bool isNslRangeForStmt(const StmtAST *st, CompatMode compatMode) {
  return compatMode == CompatMode::Nsl && !st->forHasSemicolons &&
         st->forInits.size() == 2 && st->forInits[0].isAssign &&
         !st->forInits[1].isAssign;
}

void ModuleElaborator::elaborateSeqForInits(const StmtAST *st,
                                            const std::string &initActW,
                                            SeqChainCtx &flow) {
  // Elaborate for_initializers in parallel under initActW
  // @req NSX-3.3-040
  // @req NSX-3.3-041
  if (!st->forInits.empty()) {
    addReqOnce("NSX-3.3-040");
    addReqOnce("NSX-3.3-041");
  }
  const bool rangeFor = isNslRangeForStmt(st, config_.compatMode);
  std::vector<CondTerm> ic = flow.outerConds;
  ic.push_back(CondTerm{nullptr, flow.scopeId, initActW, false, false, nullptr});
  GuardPathKey ik = flow.outerPath;
  ik.emplace_back(nextStmtId_++, 0);
  for (size_t idx = 0; idx < st->forInits.size(); ++idx) {
    const auto &fi = st->forInits[idx];
    if (rangeFor && idx == 1) {
      analyzeExpr(fi.expr.get(), /*inConcat=*/false, flow.scopeId);
      continue;
    }
    if (!fi.isAssign) {
      // @req NSX-3.3-042
      // @req NSX-3.3-043
      addReqOnce("NSX-3.3-042");
      addReqOnce("NSX-3.3-043");
    }
    analyzeExpr(fi.expr.get(), /*inConcat=*/false, flow.scopeId);
    collectExprSideEffects(fi.expr.get(), flow.scopeId, ic, ik,
                           flow.isDeadBranch);
    if (!fi.isAssign || fi.name == "<invalid>")
      continue;
    std::string rFq = qualify(flow.scopeId, fi.name);
    auto rit = syms_.find(rFq);
    if (rit == syms_.end()) {
      diag_.error("E4021", "sema", fi.loc,
                  "undeclared loop variable '" + fi.name + "' in 'for' init");
    } else {
      recordSymbolRef(flow.scopeId,
                      {rit->second.symbolId, fi.loc, fi.name,
                       rit->second.width, true});
      if (rit->second.isPoisoned)
        continue;
      if (rit->second.kind != SymbolEntry::Kind::Reg) {
        diag_.error("E4012", "sema", fi.loc,
                    "'for' initializer target '" + fi.name +
                        "' must be a register");
      } else {
        RawGuardedStmt gs;
        gs.conds = ic;
        gs.pathKey = ik;
        gs.dead = flow.isDeadBranch;
        gs.rhs = fi.expr.get();
        gs.rhsScopeId = flow.scopeId;
        gs.loc = fi.loc;
        combDeps_.try_emplace(rFq);
        regWrites_[rFq].push_back(std::move(gs));
      }
    }
  }
}

void ModuleElaborator::emitNslRangeForUpdate(
    const StmtAST *st, size_t loop0FFIdx,
    const std::shared_ptr<CoreExpr> &trig,
    std::vector<std::shared_ptr<CoreExpr>> &outExits, SeqChainCtx &flow) {
  std::string rFq = qualify(flow.scopeId, st->forInits[0].name);
  auto rit = syms_.find(rFq);
  if (rit == syms_.end() || rit->second.kind != SymbolEntry::Kind::Reg) {
    seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
    return;
  }
  const unsigned rw = rit->second.width;
  const ExprAST *initAst = st->forInits[0].expr.get();
  const ExprAST *endAst = st->forInits[1].expr.get();
  const ExprEvalInfo initInfo = getCachedInfo(initAst, flow.scopeId);
  const ExprEvalInfo endInfo = getCachedInfo(endAst, flow.scopeId);
  if (endInfo.kind == ExprEvalInfo::Kind::Invalid) {
    seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
    return;
  }
  const bool endInt = (endInfo.kind == ExprEvalInfo::Kind::UnsizedInt);
  const unsigned cmpW = endInt ? rw : std::max(rw, endInfo.w.s);

  auto atEnd = std::make_shared<CoreExpr>();
  atEnd->kind = CoreExpr::Kind::Cmp;
  atEnd->width = 1;
  atEnd->opAttr = "eq";
  atEnd->loc = st->loc;
  atEnd->args.push_back(
      makeResize(makeRegRef(rFq, st->loc, rw), cmpW, false, st->loc));
  auto rLower = endInt ? lowerExpr(endAst, flow.scopeId, cmpW)
                       : makeResize(lowerExpr(endAst, flow.scopeId, endInfo.w.s),
                                    cmpW, false, endAst->loc);
  atEnd->args.push_back(std::move(rLower));

  auto contTrig = makeLogicAnd(trig, makeLogicNot(atEnd, st->loc), st->loc);
  auto doneTrig = makeLogicAnd(trig, atEnd, st->loc);

  int delta = 1;
  if (initInfo.kind == ExprEvalInfo::Kind::UnsizedInt && endInt &&
      initInfo.intVal.sgt(endInfo.intVal))
    delta = -1;

  RawGuardedStmt gs;
  gs.conds = flow.outerConds;
  gs.conds.push_back(
      CondTerm{nullptr, flow.scopeId, "", false, false, contTrig});
  gs.pathKey = flow.outerPath;
  gs.pathKey.emplace_back(nextStmtId_++, 0);
  gs.dead = flow.isDeadBranch;
  gs.loc = st->loc;
  gs.incDecDelta = delta;
  gs.incDecTarget = rFq;
  gs.incDecWidth = rw;
  regWrites_[rFq].push_back(std::move(gs));

  seqStepFFs_[loop0FFIdx].nextExprs.push_back(contTrig);
  outExits.push_back(doneTrig);
}

void ModuleElaborator::emitSeqForUpdateAndLoopBack(
    const StmtAST *st, size_t loop0FFIdx,
    const std::shared_ptr<CoreExpr> &condExpr,
    const std::vector<std::shared_ptr<CoreExpr>> &triggerExprs,
    std::vector<std::shared_ptr<CoreExpr>> &outExits, SeqChainCtx &flow) {
  auto trig = makeOrList(triggerExprs, st->loc);
  if (isNslRangeForStmt(st, config_.compatMode)) {
    emitNslRangeForUpdate(st, loop0FFIdx, trig, outExits, flow);
    return;
  }
  if (!st->forUpdateStmt) {
    seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
    return;
  }
  std::vector<CondTerm> uc = flow.outerConds;
  uc.push_back(CondTerm{nullptr, flow.scopeId, "", false, false, trig});
  GuardPathKey uk = flow.outerPath;
  uk.emplace_back(nextStmtId_++, 0);
  collectStmt(st->forUpdateStmt.get(),
              {flow.scopeId, uc, uk, flow.isDeadBranch, false});

  if (st->forUpdateStmt->kind == StmtAST::Kind::IncDec && st->cond) {
    std::set<std::string> condRegs;
    collectExprRegReads(st->cond.get(), flow.scopeId, condRegs);
    const bool concurrentBodyWritesCond =
        !st->stmts.empty() &&
        !stmtMayJumpSeqLabel(st->stmts.back().get(), flow.sctx) &&
        stmtWritesAnyRegInSet(st->stmts.back().get(), flow.scopeId, condRegs);
    const ExprAST *incE = st->forUpdateStmt->incDecExpr.get();
    std::string rFq = qualify(flow.scopeId, incE->name);
    auto rit = syms_.find(rFq);
    if (!concurrentBodyWritesCond && rit != syms_.end() &&
        rit->second.kind == SymbolEntry::Kind::Reg) {
      int delta = (incE->incDecOp == IncDecKind::PreInc ||
                   incE->incDecOp == IncDecKind::PostInc)
                      ? 1
                      : -1;
      auto nextCond =
          cloneWithRegIncDecSubst(condExpr, rFq, delta, rit->second.width);
      addReq("NSX-3.3-037");
      seqStepFFs_[loop0FFIdx].nextExprs.push_back(
          makeLogicAnd(trig, nextCond, st->loc));
      outExits.push_back(
          makeLogicAnd(trig, makeLogicNot(nextCond, st->loc), st->loc));
      return;
    }
  }
  seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
}

void ModuleElaborator::buildSeqForItem(
    const StmtAST *st, bool isEntryCandidate,
    const std::vector<std::string> &attachedLabels, SeqChainCtx &flow) {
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
  std::string initActW =
      allocSeqStepActivation("__seq_for_init", "__seq_for_initff", st->loc,
                             isEntryCandidate, attachedLabels, flow);
  auto initActExpr = makeWireRef(initActW, st->loc, 1);
  elaborateSeqForInits(st, initActW, flow);

  // Step S_loop_0 (condition check + entry to B_0)
  std::string loop0FF =
      allocCtrlReg("__seq_for_l0", st->loc, flow.scopeId,
                   {1, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
  size_t loop0FFIdx = seqStepFFs_.size();
  seqStepFFs_.push_back(SeqStepFFInfo{loop0FF, flow.sctx.ownerProcFq, false,
                                      {initActExpr}, st->loc});
  auto loop0ActExpr = makeRegRef(loop0FF, st->loc, 1);

  const bool rangeFor = isNslRangeForStmt(st, config_.compatMode);
  std::shared_ptr<CoreExpr> condExpr;
  if (st->cond) {
    condExpr = lowerSeqBoolCond(st->cond.get(), flow.scopeId);
  } else {
    if (!rangeFor) {
      addReq("NSX-3.3-038");
      addReq("NSX-3.3-039");
    }
    condExpr = makeConst(1, FeAPInt(256, 1), st->loc);
  }

  auto exitFalseExpr =
      makeLogicAnd(loop0ActExpr, makeLogicNot(condExpr, st->loc), st->loc);
  auto bodyEnterExpr = makeLogicAnd(loop0ActExpr, condExpr, st->loc);

  std::vector<const StmtAST *> bodyItems;
  bodyItems.reserve(st->stmts.size());
  for (const auto &bs : st->stmts)
    bodyItems.push_back(bs.get());

  std::vector<std::shared_ptr<CoreExpr>> loopExits;
  if (st->cond)
    loopExits.push_back(exitFalseExpr);

  bool lastHasGoto =
      !bodyItems.empty() && stmtMayJumpSeqLabel(bodyItems.back(), flow.sctx);
  const SeqChainEnv subEnv{flow.scopeId, flow.outerConds, flow.outerPath,
                           flow.isDeadBranch, flow.sctx};
  std::vector<std::shared_ptr<CoreExpr>> lastExits;
  if (bodyItems.size() <= 1) {
    lastExits = buildSeqChain(bodyItems, subEnv, {bodyEnterExpr}, {}, false);
  } else {
    std::vector<const StmtAST *> firstItem = {bodyItems[0]};
    auto afterB0 = buildSeqChain(firstItem, subEnv, {bodyEnterExpr}, {}, false);
    std::vector<const StmtAST *> midAndLast(bodyItems.begin() + 1,
                                            bodyItems.end());
    lastExits = buildSeqChain(midAndLast, subEnv, {}, afterB0, false);
  }

  if (!lastHasGoto) {
    emitSeqForUpdateAndLoopBack(st, loop0FFIdx, condExpr, lastExits, loopExits,
                                flow);
  } else {
    addReq("NSX-3.3-044");
    if (!st->forUpdateStmt && !rangeFor) {
      for (const auto &ex : lastExits)
        seqStepFFs_[loop0FFIdx].nextExprs.push_back(ex);
    } else {
      // Dedicated S_update step when conditional goto in last step was not taken
      std::string updFF =
          allocCtrlReg("__seq_for_upd", st->loc, flow.scopeId,
                       {1, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
      seqStepFFs_.push_back(SeqStepFFInfo{updFF, flow.sctx.ownerProcFq, false,
                                          lastExits, st->loc});
      emitSeqForUpdateAndLoopBack(st, loop0FFIdx, condExpr,
                                  {makeRegRef(updFF, st->loc, 1)}, loopExits,
                                  flow);
    }
  }
  flow.ffIncoming = std::move(loopExits);
}

void ModuleElaborator::emitSeqDelayShiftChunks(
    const SourceLoc &loc, uint64_t rem, std::shared_ptr<CoreExpr> &prevBit,
    SeqChainCtx &flow) {
  while (rem > 0ULL) {
    if (rem == 1ULL) {
      std::string d1 =
          allocCtrlReg("__seq_delay", loc, flow.scopeId,
                       {1, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
      seqStepFFs_.push_back(
          SeqStepFFInfo{d1, flow.sctx.ownerProcFq, false, {prevBit}, loc});
      prevBit = makeRegRef(d1, loc, 1);
      return;
    }
    const auto chunkW = static_cast<unsigned>(std::min<uint64_t>(rem, 64ULL));
    std::string sr =
        allocCtrlReg("__seq_delay_sr", loc, flow.scopeId,
                     {chunkW, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
    auto srRef = makeRegRef(sr, loc, chunkW);
    auto loSlice = std::make_shared<CoreExpr>();
    loSlice->kind = CoreExpr::Kind::Slice;
    loSlice->width = chunkW - 1U;
    loSlice->msbIdx = chunkW - 2U;
    loSlice->lsbIdx = 0U;
    loSlice->loc = loc;
    loSlice->args = {srRef};
    auto shifted = std::make_shared<CoreExpr>();
    shifted->kind = CoreExpr::Kind::Concat;
    shifted->width = chunkW;
    shifted->loc = loc;
    shifted->args = {std::move(loSlice), prevBit};

    if (!flow.sctx.ownerProcFq.empty()) {
      const auto &pr = procs_.at(flow.sctx.ownerProcFq);
      auto keepOld =
          makeLogicAnd(makeRegRef(pr.activeRegFq, loc, 1),
                       makeLogicNot(makeWireRef(pr.finishWireFq, loc, 1), loc),
                       loc);
      auto muxNxt = std::make_shared<CoreExpr>();
      muxNxt->kind = CoreExpr::Kind::Mux;
      muxNxt->width = chunkW;
      muxNxt->loc = loc;
      muxNxt->args = {std::move(keepOld), std::move(shifted),
                      makeConst(chunkW, FeAPInt(256, 0), loc)};
      addUncondCtrlRegWrite(sr, std::move(muxNxt), loc);
    } else {
      addUncondCtrlRegWrite(sr, std::move(shifted), loc);
    }

    auto hiBit = std::make_shared<CoreExpr>();
    hiBit->kind = CoreExpr::Kind::Slice;
    hiBit->width = 1U;
    hiBit->msbIdx = chunkW - 1U;
    hiBit->lsbIdx = chunkW - 1U;
    hiBit->loc = loc;
    hiBit->args = {std::move(srRef)};
    prevBit = std::move(hiBit);
    rem -= chunkW;
  }
}

bool ModuleElaborator::buildSeqSimDelayItem(
    const StmtAST *st, bool isEntryCandidate,
    const std::vector<std::string> &attachedLabels, SeqChainCtx &flow) {
  if (!decl_.isSimulation) {
    addReq("NSX-6.3-027");
    addReq("NSX-6.3-032");
    diag_.error("E5001", "sema", st->loc,
                "'_delay' requires 'declare ... simulation'");
    return false;
  }
  // @req NSX-6.3-024
  // @req NSX-6.3-025
  // @req NSX-6.3-026
  addReq("NSX-6.3-024");
  addReq("NSX-6.3-025");
  addReq("NSX-6.3-026");
  bool hadDelayErr = false;
  auto dv =
      evalConstIntExprChecked(st->cond.get(), flow.scopeId, true, hadDelayErr);
  if (!dv || *dv < 0 || *dv > 1000000) {
    if (!hadDelayErr)
      diag_.error("E4010", "sema", st->loc,
                  "'_delay' argument must be a non-negative constant integer");
    return false;
  }
  int64_t nCyc = *dv;
  if (nCyc == 0)
    return false;

  std::vector<std::shared_ptr<CoreExpr>> delayIn = std::move(flow.ffIncoming);
  delayIn.reserve(delayIn.size() + flow.combEntryConds.size());
  for (const auto &ce : flow.combEntryConds)
    delayIn.push_back(ce);
  flow.ffIncoming.clear();
  flow.combEntryConds.clear();

  std::string d0 =
      allocCtrlReg("__seq_delay", st->loc, flow.scopeId,
                   {1, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
  size_t d0Idx = seqStepFFs_.size();
  seqStepFFs_.push_back(
      SeqStepFFInfo{d0, flow.sctx.ownerProcFq,
                    isEntryCandidate && flow.sctx.isProcOwned,
                    std::move(delayIn), st->loc});
  for (const auto &lbl : attachedLabels)
    flow.sctx.labelStepWire[lbl] = std::to_string(d0Idx);
  std::shared_ptr<CoreExpr> prevBit = makeRegRef(d0, st->loc, 1);

  emitSeqDelayShiftChunks(st->loc, static_cast<uint64_t>(nCyc) - 1ULL, prevBit,
                          flow);
  flow.ffIncoming = {std::move(prevBit)};
  return true;
}

void ModuleElaborator::buildSeqSingleStepItem(
    const StmtAST *st, bool isEntryCandidate,
    const std::vector<std::string> &attachedLabels, SeqChainCtx &flow) {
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

  std::string stepActW =
      allocSeqStepActivation("__seq_step", "__seq_stepff", st->loc,
                             isEntryCandidate, attachedLabels, flow);

  std::string prevStepWire = flow.sctx.currentStepBaseWireFq;
  auto prevExitGotos = std::move(flow.sctx.currentStepExitGotos);
  bool prevUncondGoto = flow.sctx.currentStepUncondGoto;
  bool prevHasWait = flow.sctx.currentStepHasProcWait;
  auto prevWaitGuard = flow.sctx.currentStepProcWaitGuard;
  std::string prevWaitCallee = std::move(flow.sctx.currentStepProcCalleeFq);

  flow.sctx.currentStepBaseWireFq = stepActW;
  flow.sctx.currentStepExitGotos.clear();
  flow.sctx.currentStepUncondGoto = false;
  flow.sctx.currentStepHasProcWait = false;
  flow.sctx.currentStepProcWaitGuard = nullptr;
  flow.sctx.currentStepProcCalleeFq.clear();

  std::vector<CondTerm> stepConds = flow.outerConds;
  stepConds.push_back(
      CondTerm{nullptr, flow.scopeId, stepActW, false, false, nullptr});
  GuardPathKey stepPath = flow.outerPath;
  stepPath.emplace_back(nextStmtId_++, 0);
  collectStmt(st, {flow.scopeId, stepConds, stepPath, flow.isDeadBranch,
                   /*allowFunc=*/false});

  if (flow.sctx.currentStepHasProcWait &&
      !flow.sctx.currentStepProcCalleeFq.empty()) {
    auto actE = makeWireRef(stepActW, st->loc, 1);
    auto wGuard = flow.sctx.currentStepProcWaitGuard
                      ? flow.sctx.currentStepProcWaitGuard
                      : makeConst(1, FeAPInt(256, 1), st->loc);
    auto enterWait = makeLogicAnd(actE, wGuard, st->loc);
    std::string waitFF =
        allocCtrlReg("__seq_pwait", st->loc, flow.scopeId,
                     {1, "0", !flow.sctx.isSimInit, flow.sctx.isSimInit});
    procWaitFFs_.push_back(ProcWaitFFInfo{
        waitFF, flow.sctx.currentStepProcCalleeFq, enterWait, st->loc});
    const auto &calleePr = procs_.at(flow.sctx.currentStepProcCalleeFq);
    auto resumeComb =
        makeLogicAnd(makeRegRef(waitFF, st->loc, 1),
                     makeWireRef(calleePr.finishWireFq, st->loc, 1), st->loc);
    flow.combEntryConds.push_back(std::move(resumeComb));
    if (!isConstOneExpr(flow.sctx.currentStepProcWaitGuard)) {
      flow.ffIncoming.push_back(
          makeLogicAnd(actE, makeLogicNot(wGuard, st->loc), st->loc));
    }
  } else if (!flow.sctx.currentStepUncondGoto) {
    auto actE = makeWireRef(stepActW, st->loc, 1);
    if (flow.sctx.currentStepExitGotos.empty()) {
      flow.ffIncoming.push_back(actE);
    } else {
      auto notAnyGoto = makeLogicNot(
          makeOrList(flow.sctx.currentStepExitGotos, st->loc), st->loc);
      flow.ffIncoming.push_back(makeLogicAnd(actE, notAnyGoto, st->loc));
    }
  }

  flow.sctx.currentStepBaseWireFq = std::move(prevStepWire);
  flow.sctx.currentStepExitGotos = std::move(prevExitGotos);
  flow.sctx.currentStepUncondGoto = prevUncondGoto;
  flow.sctx.currentStepHasProcWait = prevHasWait;
  flow.sctx.currentStepProcWaitGuard = std::move(prevWaitGuard);
  flow.sctx.currentStepProcCalleeFq = std::move(prevWaitCallee);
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
    const std::vector<const StmtAST *> &items, const SeqChainEnv &env,
    std::vector<std::shared_ptr<CoreExpr>> combEntryConds,
    std::vector<std::shared_ptr<CoreExpr>> ffIncoming,
    bool isTopEntryChain) {
  SeqChainCtx flow{env.scopeId, env.outerConds, env.outerPath, env.isDeadBranch,
                   env.sctx,    combEntryConds, ffIncoming};
  bool pendingEntry = isTopEntryChain;
  for (const StmtAST *st : items) {
    if (!st)
      continue;
    if (st->kind == StmtAST::Kind::Decl) {
      handleSeqMisplacedDecl(st, env.scopeId);
      continue;
    }
    if (st->kind == StmtAST::Kind::LabelDef) {
      handleSeqLabelDef(st, env.sctx);
      continue;
    }

    auto attachedLabels = collectPendingSeqLabels(env.sctx);
    const bool isEntryCandidate = pendingEntry;

    if (st->kind == StmtAST::Kind::SimDelay) {
      if (buildSeqSimDelayItem(st, isEntryCandidate, attachedLabels, flow))
        pendingEntry = false;
      continue;
    }
    pendingEntry = false;
    if (st->kind == StmtAST::Kind::While) {
      buildSeqWhileItem(st, isEntryCandidate, attachedLabels, flow);
      continue;
    }
    if (st->kind == StmtAST::Kind::For) {
      buildSeqForItem(st, isEntryCandidate, attachedLabels, flow);
      continue;
    }
    buildSeqSingleStepItem(st, isEntryCandidate, attachedLabels, flow);
  }

  // Return combined outputs for the enclosing construct
  std::vector<std::shared_ptr<CoreExpr>> res;
  res.reserve(ffIncoming.size() + combEntryConds.size());
  for (const auto &fe : ffIncoming)
    res.push_back(fe);
  for (const auto &ce : combEntryConds)
    res.push_back(ce);
  return res;
}

void ModuleElaborator::collectSimInitStmt(const StmtAST *st, unsigned scopeId,
                                          const std::vector<CondTerm> &condStack,
                                          const GuardPathKey &pathKey,
                                          bool isDeadBranch, bool allowFunc) {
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
    const CtrlRegSpec initRegSpec{1, "0", false, true};
    std::string pre0 = allocCtrlReg("__init_pre0", st->loc, scopeId, initRegSpec);
    std::string pre1 = allocCtrlReg("__init_pre1", st->loc, scopeId, initRegSpec);
    std::string step0 = allocCtrlReg("__init_s0", st->loc, scopeId, initRegSpec);
    addUncondCtrlRegWrite(pre0, makeConst(1, FeAPInt(256, 1), st->loc), st->loc);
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
    items.reserve(blk->stmts.size());
    for (const auto &s : blk->stmts)
      items.push_back(s.get());
    buildSeqChain(items, {scopeId, condStack, pathKey, isDeadBranch, sctx},
                  {makeRegRef(step0, st->loc, 1)}, {}, /*isTopEntryChain=*/true);
    --inSeqDepth_;
    inSimInit_ = prevInInit;
    activeSeqCtx_ = prevSeqCtx;
}

void ModuleElaborator::collectSeqStmt(const StmtAST *st, unsigned scopeId,
                                      const std::vector<CondTerm> &condStack,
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
    buildSeqChain(items,
                  {scopeId, seqOuterConds, seqOuterPath, isDeadBranch, sctx},
                  std::move(entryComb), {}, /*isTopEntryChain=*/true);

    // Connect any pending `goto L;` edges to L's resolved target FF
    for (const auto &lbl : sctx.declaredLabels) {
      auto gtIt = sctx.labelIncoming.find(lbl);
      if (gtIt == sctx.labelIncoming.end() || gtIt->second.empty())
        continue;
      auto tgtIt = sctx.labelStepWire.find(lbl);
      if (tgtIt == sctx.labelStepWire.end() || tgtIt->second == "__pending__")
        continue;
      auto ffIdx = static_cast<size_t>(std::stoul(tgtIt->second));
      for (const auto &ge : gtIt->second)
        seqStepFFs_[ffIdx].nextExprs.push_back(ge);
    }

    --inSeqDepth_;
    activeSeqCtx_ = prevSeqCtx;
}

SymbolEntry *ModuleElaborator::resolveProcNameTarget(
    const StmtAST *st, unsigned scopeId, const char *missingSuffix,
    std::string &pFqOut) {
  pFqOut = qualify(scopeId, st->lhsName);
  auto it = syms_.find(pFqOut);
  if (it == syms_.end()) {
    diag_.error("E4021", "sema", st->lhsLoc,
                "undeclared procedure '" + st->lhsName + "'" + missingSuffix);
    return nullptr;
  }
  recordSymbolRef(scopeId,
                  {it->second.symbolId, st->lhsLoc, st->lhsName,
                   it->second.width, false});
  if (it->second.isPoisoned)
    return nullptr;
  if (it->second.kind != SymbolEntry::Kind::ProcName) {
    diag_.error("E4012", "sema", st->lhsLoc,
                "'" + st->lhsName + "' is not a 'proc_name'");
    return nullptr;
  }
  return &it->second;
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
    if (st->lhsName == "<invalid>")
      return;
    std::string pFq;
    SymbolEntry *pSym = resolveProcNameTarget(st, scopeId, "", pFq);
    if (!pSym)
      return;
    if (pSym->procHasBody) {
      diag_.error("E4020", "sema", st->lhsLoc,
                  "duplicate body definition for procedure '" + st->lhsName + "'");
      return;
    }
    pSym->procHasBody = true;

    unsigned sid = nextStmtId_++;
    auto actRead = makeRegRef(pSym->procActiveRegFq, st->loc, 1);
    condStack.push_back(CondTerm{nullptr, scopeId, "", false, false, actRead});
    pathKey.emplace_back(sid, 0);

    std::string prevProc = currentProcFq_;
    bool prevProcCond = inProcCond_;
    int prevFsm = currentFsmId_;
    FsmOwner prevOwner = currentRegionOwner_;
    currentProcFq_ = pFq;
    inProcCond_ = false;
    currentFsmId_ = -1;
    currentRegionOwner_ = FsmOwner::Proc;
    collectStmt(st->thenBranch.get(), {scopeId, condStack, pathKey,
                isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/true});
    currentProcFq_ = prevProc;
    inProcCond_ = prevProcCond;
    currentFsmId_ = prevFsm;
    currentRegionOwner_ = prevOwner;

    pathKey.pop_back();
    condStack.pop_back();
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
    if (st->lhsName == "<invalid>")
      return;
    if (currentFsmId_ < 0 ||
        fsms_[static_cast<size_t>(currentFsmId_)].owner !=
            currentRegionOwner_) {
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
    finalizeFsmInit(fsm);
    auto idIt = fsm.stateSymbolIds.find(st->lhsName);
    if (idIt != fsm.stateSymbolIds.end()) {
      recordSymbolRef(scopeId,
                      {idIt->second, st->lhsLoc, st->lhsName, fsm.width,
                       false});
    }
    if (!fsm.definedStates.insert(st->lhsName).second) {
      diag_.error("E4020", "sema", st->lhsLoc,
                  "duplicate body definition for state '" + st->lhsName + "'");
      return;
    }
    unsigned sIdx = sit->second;
    auto cmp = std::make_shared<CoreExpr>();
    cmp->kind = CoreExpr::Kind::Cmp;
    cmp->width = 1;
    cmp->opAttr = "eq";
    cmp->loc = st->loc;
    cmp->args = {
        makeRegRef(fsm.regName, st->loc, fsm.width),
        makeConst(fsm.width, FeAPInt(256, sIdx), st->loc)};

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
    pathKey.emplace_back(fsm.dispatchSid, sIdx);
    collectStmt(st->thenBranch.get(), {scopeId, condStack, pathKey,
                isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/false});
    pathKey.pop_back();
    condStack.pop_back();
    inNonFuncState_ = prevNonFunc;
}

void ModuleElaborator::collectGotoStmt(const StmtAST *st,
                                       const std::vector<CondTerm> &condStack,
                                       const GuardPathKey &pathKey, bool isDeadBranch) {
    if (st->lhsName == "<invalid>")
      return;
    // @req NSX-3.4-010
    addReq("NSX-3.4-010");
    if (activeSeqCtx_ && activeSeqCtx_->labelDeclLocs.count(st->lhsName)) {
      auto idIt = activeSeqCtx_->labelSymbolIds.find(st->lhsName);
      if (idIt != activeSeqCtx_->labelSymbolIds.end()) {
        recordSymbolRef(activeSeqCtx_->scopeId,
                        {idIt->second, st->lhsLoc, st->lhsName, 1, false});
      }
      // @req NSX-3.3-021
      addReq("NSX-3.3-021");
      if (!isDeadBranch) {
        auto fullJump = buildGuardExpr(condStack, st->loc);
        activeSeqCtx_->labelIncoming[st->lhsName].push_back(fullJump);
        size_t baseLen = findStepBaseCondLen(
            condStack, activeSeqCtx_->currentStepBaseWireFq);
        if (condStack.size() == baseLen) {
          activeSeqCtx_->currentStepUncondGoto = true;
        } else {
          std::vector<CondTerm> localConds(
              condStack.begin() + static_cast<std::ptrdiff_t>(baseLen),
              condStack.end());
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
        finalizeFsmInit(fsm);
        auto idIt = fsm.stateSymbolIds.find(st->lhsName);
        if (idIt != fsm.stateSymbolIds.end()) {
          recordSymbolRef(fsm.scopeId,
                          {idIt->second, st->lhsLoc, st->lhsName, fsm.width,
                           false});
        }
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
      if (st->lhsName == "<invalid>")
        return;
      addReq("NSX-4.2-028");
      std::string pFq;
      if (!resolveProcNameTarget(st, scopeId, " in finish", pFq))
        return;
      RawFuncInvoke finv;
      finv.conds = condStack;
      finv.loc = st->loc;
      procs_[pFq].finishReqs.push_back(std::move(finv));
    }
}

std::optional<std::string>
ModuleElaborator::resolveOwnFuncBodyTargetFq(const StmtAST *st,
                                             unsigned scopeId) {
  std::string fnFq = qualify(scopeId, st->funcName);
  auto it = syms_.find(fnFq);
  if (it == syms_.end()) {
    diag_.error("E4021", "sema", st->funcNameLoc,
                "undeclared control port '" + st->funcName + "'");
    return std::nullopt;
  }
  recordSymbolRef(scopeId,
                  {it->second.symbolId, st->funcNameLoc, st->funcName,
                   it->second.width, false});
  if (it->second.isPoisoned)
    return std::nullopt;
  if (it->second.kind != SymbolEntry::Kind::FuncIn &&
      it->second.kind != SymbolEntry::Kind::FuncSelf) {
    diag_.error("E4012", "sema", st->funcNameLoc,
                "'func' body target '" + st->funcName +
                    "' must be 'func_in' or 'func_self'");
    return std::nullopt;
  }
  return fnFq;
}

std::optional<std::string>
ModuleElaborator::resolveFuncBodyTargetFq(const StmtAST *st, unsigned scopeId) {
  if (st->funcName == "<invalid>" || st->funcInstName == "<invalid>")
    return std::nullopt;
  if (st->funcInstName.empty())
    return resolveOwnFuncBodyTargetFq(st, scopeId);

  addReq("NSX-1.3-027");
  std::string instPrefix = qualify(scopeId, st->funcInstName);
  auto sit = syms_.find(instPrefix);
  if (sit == syms_.end()) {
    diag_.error("E4021", "sema", st->funcInstLoc,
                "undeclared child instance '" + st->funcInstName + "'");
    return std::nullopt;
  }
  recordSymbolRef(scopeId,
                  {sit->second.symbolId, st->funcInstLoc, st->funcInstName, 0,
                   false});
  if (sit->second.isPoisoned ||
      sit->second.kind == SymbolEntry::Kind::PoisonedInstance)
    return std::nullopt;
  if (sit->second.kind != SymbolEntry::Kind::Submodule) {
    diag_.error("E4016", "sema", st->funcInstLoc,
                "'" + st->funcInstName + "' is not a child module instance");
    return std::nullopt;
  }
  if (st->funcInstIndexExpr) {
    bool hadIdxErr = false;
    auto idxOpt = evalConstIntExprChecked(st->funcInstIndexExpr.get(), scopeId,
                                          true, hadIdxErr);
    if (!idxOpt || *idxOpt < 0 ||
        static_cast<uint64_t>(*idxOpt) >= sit->second.subArrayLen) {
      if (!hadIdxErr)
        diag_.error("E4015", "sema", st->funcInstLoc,
                    "child instance index out of range in 'func'");
      return std::nullopt;
    }
    instPrefix += "__" + std::to_string(*idxOpt);
  } else if (sit->second.subArrayLen > 0) {
    diag_.error("E4016", "sema", st->funcInstLoc,
                "child array '" + st->funcInstName + "' requires an index");
    return std::nullopt;
  }
  std::string fnFq = instPrefix + "__" + st->funcName;
  auto it = syms_.find(fnFq);
  if (it != syms_.end()) {
    recordSymbolRef(scopeId,
                    {it->second.symbolId, st->funcNameLoc, st->funcName,
                     it->second.width, false});
  }
  if (it == syms_.end() || it->second.kind != SymbolEntry::Kind::FuncOut) {
    if (!sit->second.subDecl || !sit->second.subDecl->hasParseError) {
      diag_.error("E4021", "sema", st->funcNameLoc,
                  "child instance has no 'func_out' port '" + st->funcName +
                      "'");
    }
    return std::nullopt;
  }
  return fnFq;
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
    auto fnFqOpt = resolveFuncBodyTargetFq(st, scopeId);
    if (!fnFqOpt)
      return;
    const std::string &fnFq = *fnFqOpt;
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
    pathKey.emplace_back(sid, 0);
    std::string prevFunc = currentFuncFq_;
    std::string prevProc = currentProcFq_;
    int prevFsm = currentFsmId_;
    FsmOwner prevOwner = currentRegionOwner_;
    currentFuncFq_ = fnFq;
    currentProcFq_.clear();
    currentFsmId_ = (prevOwner == FsmOwner::Module) ? prevFsm : -1;
    currentRegionOwner_ = FsmOwner::Func;
    collectStmt(st->thenBranch.get(), {scopeId, condStack, pathKey,
                isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/true});
    currentFuncFq_ = prevFunc;
    currentProcFq_ = prevProc;
    currentFsmId_ = prevFsm;
    currentRegionOwner_ = prevOwner;
    pathKey.pop_back();
    condStack.pop_back();
}

void ModuleElaborator::collectReturnStmt(
    const StmtAST *st, unsigned scopeId, std::vector<CondTerm> &condStack,
    const GuardPathKey &pathKey, bool isDeadBranch) {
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
    auto rIt = syms_.find(retName);
    if (rIt == syms_.end() || rIt->second.isPoisoned)
      return;
    const unsigned retWidth = rIt->second.width;
    collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                           isDeadBranch);
    RawGuardedStmt gs;
    gs.conds = condStack;
    gs.pathKey = pathKey;
    gs.dead = isDeadBranch;
    gs.rhs = st->rhs.get();
    gs.rhsScopeId = scopeId;
    gs.loc = st->loc;
    prepareGuardedStmt(gs, retWidth);
    addCombOrInoutWrite(retName, std::move(gs));
}

} // namespace nsx::fe::sema_detail
