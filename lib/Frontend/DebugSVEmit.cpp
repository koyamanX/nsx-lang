// SPDX-License-Identifier: Apache-2.0
#include "DebugSVInternal.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/DebugSVGen.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::debug_sv_detail {

namespace {

bool resolveClockPositive(const StructuredModule &mod,
                          const DebugSVOptions &opts) {
  if (opts.clockEdge.has_value())
    return *opts.clockEdge == ClockEdge::Rising;
  return mod.clockPositive;
}

bool resolveResetPositive(const StructuredModule &mod,
                          const DebugSVOptions &opts) {
  if (opts.resetPolarity.has_value())
    return *opts.resetPolarity == ResetPolarity::ActiveHigh;
  return mod.resetPositive;
}

ResetMode resolveResetMode(const StructuredModule &mod,
                           const DebugSVOptions &opts) {
  if (opts.resetMode.has_value())
    return *opts.resetMode;
  return mod.resetMode;
}

std::string indentSpaces(unsigned level) {
  return std::string(static_cast<size_t>(level) * 2U, ' ');
}

std::string lookupLogicalToSvOrSelf(const BehaviorSymTable &syms,
                                    const std::string &logical) {
  if (logical.empty())
    return {};
  auto it = syms.byLogical.find(logical);
  return (it != syms.byLogical.end()) ? it->second.svIdent : logical;
}

bool exprTouchesVariable(const StructuredExpr *e,
                         const BehaviorSymTable &syms) {
  if (e == nullptr)
    return false;
  if (e->kind == StructuredExpr::Kind::SignalRef ||
      e->kind == StructuredExpr::Kind::IncDec) {
    auto it = syms.byLogical.find(e->name);
    if (it != syms.byLogical.end() && it->second.isVariable)
      return true;
  }
  if (std::any_of(e->args.begin(), e->args.end(), [&](const auto &a) {
        return exprTouchesVariable(a.get(), syms);
      })) {
    return true;
  }
  return std::any_of(
      e->callArgs.begin(), e->callArgs.end(),
      [&](const auto &ca) { return exprTouchesVariable(ca.expr.get(), syms); });
}

bool stmtListTouchesVariable(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const BehaviorSymTable &syms);

bool stmtTouchesVariable(const StructuredStmt *st,
                         const BehaviorSymTable &syms) {
  if (st == nullptr)
    return false;
  if (st->kind == StructuredStmt::Kind::VarAssign)
    return true;
  if (st->isUnpack &&
      std::any_of(st->unpackTargets.begin(), st->unpackTargets.end(),
                  [&](const auto &ut) {
                    auto it = syms.byLogical.find(ut.name);
                    return it != syms.byLogical.end() && it->second.isVariable;
                  })) {
    return true;
  }
  if (exprTouchesVariable(st->rhs.get(), syms) ||
      exprTouchesVariable(st->cond.get(), syms) ||
      exprTouchesVariable(st->target.indexExpr.get(), syms)) {
    return true;
  }
  if (stmtListTouchesVariable(st->thenBody, syms) ||
      stmtListTouchesVariable(st->elseBody, syms) ||
      stmtListTouchesVariable(st->stmts, syms)) {
    return true;
  }
  return std::any_of(st->branches.begin(), st->branches.end(),
                     [&](const auto &br) {
                       return exprTouchesVariable(br.cond.get(), syms) ||
                              stmtListTouchesVariable(br.body, syms);
                     });
}

bool stmtListTouchesVariable(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const BehaviorSymTable &syms) {
  return std::any_of(list.begin(), list.end(), [&](const auto &s) {
    return stmtTouchesVariable(s.get(), syms);
  });
}

bool exprHasCombSideEffect(const StructuredExpr *e,
                           const BehaviorEmitEnv &env) {
  if (e == nullptr)
    return false;
  if (e->kind == StructuredExpr::Kind::IncDec) {
    auto it = env.syms.byLogical.find(e->name);
    if (it != env.syms.byLogical.end() && it->second.isVariable)
      return true;
  }
  if (e->kind == StructuredExpr::Kind::Call &&
      e->callKind != StructuredExpr::CallKind::StructCast &&
      e->callKind != StructuredExpr::CallKind::BuiltinTime &&
      e->callKind != StructuredExpr::CallKind::StateTransition) {
    return true;
  }
  if (std::any_of(e->args.begin(), e->args.end(), [&](const auto &a) {
        return exprHasCombSideEffect(a.get(), env);
      })) {
    return true;
  }
  return std::any_of(
      e->callArgs.begin(), e->callArgs.end(),
      [&](const auto &ca) { return exprHasCombSideEffect(ca.expr.get(), env); });
}

bool stmtListHasCombEffect(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const BehaviorEmitEnv &env);

bool stmtHasCombEffect(const StructuredStmt *st, const BehaviorEmitEnv &env) {
  if (st == nullptr)
    return false;
  if (st->kind == StructuredStmt::Kind::ContinuousAssign ||
      st->kind == StructuredStmt::Kind::VarAssign ||
      st->kind == StructuredStmt::Kind::ReturnStmt ||
      st->kind == StructuredStmt::Kind::FinishStmt) {
    return true;
  }
  if (st->kind == StructuredStmt::Kind::InvokeStmt &&
      st->invokeKind != StructuredStmt::InvokeKind::StateCall) {
    return true;
  }
  if (exprHasCombSideEffect(st->rhs.get(), env) ||
      exprHasCombSideEffect(st->cond.get(), env) ||
      exprHasCombSideEffect(st->target.indexExpr.get(), env)) {
    return true;
  }
  if (std::any_of(st->callArgs.begin(), st->callArgs.end(),
                  [&](const auto &ca) {
                    return exprHasCombSideEffect(ca.expr.get(), env);
                  }) ||
      std::any_of(st->simArgs.begin(), st->simArgs.end(), [&](const auto &sa) {
        return exprHasCombSideEffect(sa.get(), env);
      })) {
    return true;
  }
  if (stmtListHasCombEffect(st->thenBody, env) ||
      stmtListHasCombEffect(st->elseBody, env) ||
      stmtListHasCombEffect(st->stmts, env)) {
    return true;
  }
  return std::any_of(st->branches.begin(), st->branches.end(),
                     [&](const auto &br) {
                       return exprHasCombSideEffect(br.cond.get(), env) ||
                              stmtListHasCombEffect(br.body, env);
                     });
}

bool stmtListHasCombEffect(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const BehaviorEmitEnv &env) {
  return std::any_of(list.begin(), list.end(),
                     [&](const auto &s) { return stmtHasCombEffect(s.get(), env); });
}

struct CombStateArm {
  std::string stateEnumSv;
  SourceLoc loc;
  std::vector<std::shared_ptr<StructuredStmt>> body;
};

struct CombRegion {
  size_t originalOrder = 0;
  bool isSeqWire = false;
  SeqWireSpec seqWire;
  std::string guardExpr;
  std::string caseStateVarSv;
  std::vector<CombStateArm> caseArms;
  std::vector<std::shared_ptr<StructuredStmt>> stmts;
  std::string activeProc;
  SourceLoc loc;
  std::unordered_set<std::string> reads;
  std::unordered_set<std::string> writes;
};

void recordCallArgCombWriteDeps(const std::string &pSv,
                                const StructuredCallArg &ca,
                                const BehaviorEmitEnv &env,
                                std::unordered_set<std::string> &writes) {
  if (ca.expr) {
    auto ioIt = env.callArgExprToInoutIdx.find(ca.expr.get());
    if (ioIt != env.callArgExprToInoutIdx.end()) {
      writes.insert(env.inoutHelpers[ioIt->second].oeWireSv);
      writes.insert(env.inoutHelpers[ioIt->second].outWireSv);
      return;
    }
  }
  if (pSv.empty())
    return;
  auto bit = env.syms.bySv.find(pSv);
  if (bit != env.syms.bySv.end() && bit->second.isCombDriven &&
      !bit->second.isVariable) {
    writes.insert(pSv);
  }
}

void collectLocalFuncCallCombDeps(const StructuredExpr &e,
                                  const BehaviorEmitEnv &env,
                                  std::unordered_set<std::string> &reads,
                                  std::unordered_set<std::string> &writes) {
  auto enIt = env.syms.controlEnableSv.find(e.name);
  if (enIt != env.syms.controlEnableSv.end())
    writes.insert(enIt->second);
  for (const auto &ca : e.callArgs) {
    std::string pSv = resolveLocalParamSv(env.syms, e.name, ca.paramName);
    recordCallArgCombWriteDeps(pSv, ca, env, writes);
  }
  auto rit = env.syms.controlReturnSv.find(e.name);
  if (rit != env.syms.controlReturnSv.end()) {
    auto bit = env.syms.bySv.find(rit->second);
    if (bit != env.syms.bySv.end() && bit->second.isCombDriven)
      reads.insert(rit->second);
  }
}

void collectCallExprCombDeps(const StructuredExpr &e,
                             const std::string &activeProc,
                             const BehaviorEmitEnv &env,
                             std::unordered_set<std::string> &reads,
                             std::unordered_set<std::string> &writes) {
  if (e.callKind == StructuredExpr::CallKind::FuncSelf ||
      e.callKind == StructuredExpr::CallKind::FuncOut ||
      e.callKind == StructuredExpr::CallKind::FuncIn) {
    collectLocalFuncCallCombDeps(e, env, reads, writes);
    return;
  }
  if (e.callKind == StructuredExpr::CallKind::SubmoduleFuncIn) {
    std::string enSv = resolveChildNetSv(env.syms, e.instanceName, e.name);
    if (!enSv.empty())
      writes.insert(enSv);
    for (const auto &ca : e.callArgs) {
      std::string synth = defaultDebugSVControlParamName(e.name, ca.paramName);
      std::string pSv =
          resolveChildNetSv(env.syms, e.instanceName, ca.paramName, synth);
      recordCallArgCombWriteDeps(pSv, ca, env, writes);
    }
    return;
  }
  if (e.callKind == StructuredExpr::CallKind::ProcCall ||
      e.callKind == StructuredExpr::CallKind::ProcInvoke) {
    auto pit = env.seqBundle.procs.find(e.name);
    if (pit != env.seqBundle.procs.end())
      writes.insert(pit->second.startWireSv);
    if (e.callKind == StructuredExpr::CallKind::ProcCall &&
        !activeProc.empty()) {
      auto curIt = env.seqBundle.procs.find(activeProc);
      if (curIt != env.seqBundle.procs.end())
        writes.insert(curIt->second.finishWireSv);
    }
  }
}

void collectExprCombDeps(const StructuredExpr *e, const std::string &activeProc,
                         const BehaviorEmitEnv &env,
                         std::unordered_set<std::string> &reads,
                         std::unordered_set<std::string> &writes) {
  if (e == nullptr)
    return;
  if (e->kind == StructuredExpr::Kind::SignalRef) {
    std::string sv =
        (e->refKind == StructuredExpr::RefKind::ControlPort &&
         env.syms.controlEnableSv.count(e->name) > 0)
            ? env.syms.controlEnableSv.at(e->name)
            : lookupLogicalToSvOrSelf(env.syms, e->name);
    auto bit = env.syms.bySv.find(sv);
    if (bit != env.syms.bySv.end() && bit->second.isCombDriven &&
        !bit->second.isVariable) {
      reads.insert(sv);
    }
  } else if (e->kind == StructuredExpr::Kind::Call) {
    collectCallExprCombDeps(*e, activeProc, env, reads, writes);
  }
  for (const auto &a : e->args)
    collectExprCombDeps(a.get(), activeProc, env, reads, writes);
  for (const auto &ca : e->callArgs)
    collectExprCombDeps(ca.expr.get(), activeProc, env, reads, writes);
}

void recordTargetBaseCombWrite(const StructuredAssignTarget &t,
                               const BehaviorEmitEnv &env,
                               std::unordered_set<std::string> &writes) {
  bool isIo = false;
  bool isVar = false;
  std::string baseSv = resolveTargetBaseSv(t, env.syms, isIo, isVar);
  if (!isIo && !isVar && !baseSv.empty()) {
    auto bit = env.syms.bySv.find(baseSv);
    if (bit != env.syms.bySv.end() && bit->second.isCombDriven)
      writes.insert(baseSv);
  }
}

void recordCombAssignWrites(const StructuredStmt &st,
                            const BehaviorEmitEnv &env,
                            std::unordered_set<std::string> &writes) {
  auto ioIt = env.stmtToInoutIdx.find(&st);
  if (ioIt != env.stmtToInoutIdx.end()) {
    writes.insert(env.inoutHelpers[ioIt->second].oeWireSv);
    writes.insert(env.inoutHelpers[ioIt->second].outWireSv);
    return;
  }
  if (st.isUnpack) {
    for (const auto &ut : st.unpackTargets)
      recordTargetBaseCombWrite(ut, env, writes);
    return;
  }
  if (st.kind != StructuredStmt::Kind::VarAssign)
    recordTargetBaseCombWrite(st.target, env, writes);
}

void collectLeafStmtCombDeps(const StructuredStmt &st,
                             const std::string &activeProc,
                             const BehaviorEmitEnv &env,
                             std::unordered_set<std::string> &reads,
                             std::unordered_set<std::string> &writes) {
  collectExprCombDeps(st.cond.get(), activeProc, env, reads, writes);
  collectExprCombDeps(st.rhs.get(), activeProc, env, reads, writes);
  collectExprCombDeps(st.target.indexExpr.get(), activeProc, env, reads,
                      writes);
  for (const auto &sa : st.simArgs)
    collectExprCombDeps(sa.get(), activeProc, env, reads, writes);

  if (st.kind == StructuredStmt::Kind::ContinuousAssign ||
      st.kind == StructuredStmt::Kind::VarAssign ||
      st.kind == StructuredStmt::Kind::ReturnStmt) {
    recordCombAssignWrites(st, env, writes);
    return;
  }
  if (st.kind == StructuredStmt::Kind::InvokeStmt) {
    StructuredExpr fakeCall;
    fakeCall.kind = StructuredExpr::Kind::Call;
    fakeCall.callKind = invokeKindToCallKind(st.invokeKind);
    fakeCall.instanceName = st.instanceName;
    fakeCall.name = st.calleeName;
    fakeCall.callArgs = st.callArgs;
    collectExprCombDeps(&fakeCall, activeProc, env, reads, writes);
    return;
  }
  if (st.kind == StructuredStmt::Kind::FinishStmt) {
    std::string pName = st.targetName.empty() ? activeProc : st.targetName;
    auto pit = env.seqBundle.procs.find(pName);
    if (pit != env.seqBundle.procs.end())
      writes.insert(pit->second.finishWireSv);
  }
}

void collectStmtCombDeps(const StructuredStmt *st,
                         const std::string &activeProc,
                         const BehaviorEmitEnv &env,
                         std::unordered_set<std::string> &reads,
                         std::unordered_set<std::string> &writes) {
  if (st == nullptr || !stmtHasCombEffect(st, env))
    return;
  collectLeafStmtCombDeps(*st, activeProc, env, reads, writes);
  for (const auto &s : st->thenBody)
    collectStmtCombDeps(s.get(), activeProc, env, reads, writes);
  for (const auto &s : st->elseBody)
    collectStmtCombDeps(s.get(), activeProc, env, reads, writes);
  for (const auto &br : st->branches) {
    collectExprCombDeps(br.cond.get(), activeProc, env, reads, writes);
    for (const auto &s : br.body)
      collectStmtCombDeps(s.get(), activeProc, env, reads, writes);
  }
  for (const auto &s : st->stmts)
    collectStmtCombDeps(s.get(), activeProc, env, reads, writes);
}

void collectSeqWireTextReads(std::string_view exprText,
                             const BehaviorEmitEnv &env,
                             std::unordered_set<std::string> &reads) {
  for (const auto &[svName, info] : env.syms.bySv) {
    if (!info.isCombDriven || info.isVariable)
      continue;
    std::string esc = formatDebugSVIdent(svName);
    if (exprText.find(esc) != std::string_view::npos)
      reads.insert(svName);
  }
}

void appendTopStmtCombRegions(const BehaviorEmitEnv &env, size_t &ord,
                              std::vector<CombRegion> &regs) {
  std::vector<std::shared_ptr<StructuredStmt>> varGroup;
  auto flushVarGroup = [&]() {
    if (varGroup.empty())
      return;
    CombRegion r;
    r.originalOrder = ord++;
    r.loc = varGroup.front()->loc;
    r.stmts = std::move(varGroup);
    varGroup.clear();
    for (const auto &s : r.stmts)
      collectStmtCombDeps(s.get(), {}, env, r.reads, r.writes);
    regs.push_back(std::move(r));
  };

  for (const auto &st : env.regions.topStmts) {
    if (!stmtHasCombEffect(st.get(), env))
      continue;
    if (stmtTouchesVariable(st.get(), env.syms)) {
      varGroup.push_back(st);
      continue;
    }
    flushVarGroup();
    CombRegion r;
    r.originalOrder = ord++;
    r.loc = st->loc;
    r.stmts = {st};
    collectStmtCombDeps(st.get(), {}, env, r.reads, r.writes);
    regs.push_back(std::move(r));
  }
  flushVarGroup();
}

void appendStateCombRegions(const BehaviorEmitEnv &env, size_t &ord,
                            std::vector<CombRegion> &regs) {
  std::unordered_map<std::string, std::vector<const StructuredStateBlock *>>
      topSbByFsm;
  std::vector<std::string> fsmOrder;
  for (const auto &sb : env.regions.stateBlocks) {
    if (!stmtListHasCombEffect(sb.body, env))
      continue;
    if (topSbByFsm.count(sb.fsmName) == 0)
      fsmOrder.push_back(sb.fsmName);
    topSbByFsm[sb.fsmName].push_back(&sb);
  }
  for (const auto &fsmName : fsmOrder) {
    auto fit = env.syms.fsmsByName.find(fsmName);
    if (fit == env.syms.fsmsByName.end())
      continue;
    CombRegion r;
    r.originalOrder = ord++;
    r.caseStateVarSv = fit->second.stateVarIdent;
    r.loc = topSbByFsm[fsmName].front()->loc;
    for (const auto *sb : topSbByFsm[fsmName]) {
      auto sit = fit->second.logicalToSvState.find(sb->stateName);
      std::string stSv =
          (sit != fit->second.logicalToSvState.end()) ? sit->second : sb->stateName;
      r.caseArms.push_back({stSv, sb->loc, sb->body});
      for (const auto &s : sb->body)
        collectStmtCombDeps(s.get(), {}, env, r.reads, r.writes);
    }
    regs.push_back(std::move(r));
  }
}

void appendProcAndFuncCombRegions(const BehaviorEmitEnv &env, size_t &ord,
                                  std::vector<CombRegion> &regs) {
  for (const auto &pd : env.regions.procDefs) {
    if (!stmtListHasCombEffect(pd.body, env))
      continue;
    CombRegion r;
    r.originalOrder = ord++;
    r.activeProc = pd.name;
    auto pit = env.seqBundle.procs.find(pd.name);
    r.guardExpr = (pit != env.seqBundle.procs.end())
                      ? formatDebugSVIdent(pit->second.activeRegSv)
                      : formatDebugSVIdent(pd.name);
    r.loc = pd.loc;
    r.stmts = pd.body;
    for (const auto &s : r.stmts)
      collectStmtCombDeps(s.get(), pd.name, env, r.reads, r.writes);
    regs.push_back(std::move(r));
  }

  for (const auto &fd : env.regions.funcDefs) {
    if (!stmtListHasCombEffect(fd.body, env))
      continue;
    CombRegion r;
    r.originalOrder = ord++;
    r.loc = fd.loc;
    r.stmts = fd.body;
    if (fd.kind == StructuredFuncDef::Kind::ChildFuncOut) {
      std::string netSv = resolveChildNetSv(env.syms, fd.instanceName, fd.name);
      r.guardExpr = formatDebugSVIdent(netSv);
    } else {
      auto enIt = env.syms.controlEnableSv.find(fd.name);
      std::string enSv =
          (enIt != env.syms.controlEnableSv.end()) ? enIt->second : fd.name;
      r.guardExpr = formatDebugSVIdent(enSv);
      auto bit = env.syms.bySv.find(enSv);
      if (bit != env.syms.bySv.end() && bit->second.isCombDriven)
        r.reads.insert(enSv);
    }
    for (const auto &s : r.stmts)
      collectStmtCombDeps(s.get(), {}, env, r.reads, r.writes);
    regs.push_back(std::move(r));
  }
}

std::vector<CombRegion> buildCombRegions(const BehaviorEmitEnv &env) {
  std::vector<CombRegion> regs;
  size_t ord = 0;
  for (const auto &sw : env.seqBundle.combWires) {
    CombRegion r;
    r.originalOrder = ord++;
    r.isSeqWire = true;
    r.seqWire = sw;
    r.loc = sw.loc;
    r.writes.insert(sw.svIdent);
    for (const auto &term : sw.orTermExprs)
      collectSeqWireTextReads(term, env, r.reads);
    r.reads.erase(sw.svIdent);
    regs.push_back(std::move(r));
  }
  appendTopStmtCombRegions(env, ord, regs);
  appendStateCombRegions(env, ord, regs);
  appendProcAndFuncCombRegions(env, ord, regs);
  return regs;
}

bool hasIntersection(const std::unordered_set<std::string> &a,
                     const std::unordered_set<std::string> &b) {
  return std::any_of(a.begin(), a.end(),
                     [&](const auto &x) { return b.count(x) > 0; });
}

size_t pickNextCombRegion(const std::vector<bool> &placed,
                          const std::vector<size_t> &indeg) {
  const size_t n = placed.size();
  for (size_t i = 0; i < n; ++i) {
    if (!placed[i] && indeg[i] == 0U)
      return i;
  }
  for (size_t i = 0; i < n; ++i) {
    if (!placed[i])
      return i;
  }
  return 0U;
}

std::vector<CombRegion> topoOrderCombRegions(std::vector<CombRegion> regs) {
  const size_t n = regs.size();
  if (n <= 1U)
    return regs;

  std::vector<std::vector<size_t>> adj(n);
  std::vector<size_t> indeg(n, 0U);
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j < n; ++j) {
      if (i == j)
        continue;
      const bool iFeedsJ = hasIntersection(regs[i].writes, regs[j].reads);
      const bool jFeedsI = hasIntersection(regs[j].writes, regs[i].reads);
      if (iFeedsJ && !jFeedsI) {
        adj[i].push_back(j);
        ++indeg[j];
      }
    }
  }

  std::vector<bool> placed(n, false);
  std::vector<CombRegion> ordered;
  ordered.reserve(n);
  for (size_t step = 0; step < n; ++step) {
    size_t pick = pickNextCombRegion(placed, indeg);
    placed[pick] = true;
    for (size_t nxt : adj[pick]) {
      if (indeg[nxt] > 0U)
        --indeg[nxt];
    }
    ordered.push_back(std::move(regs[pick]));
  }
  return ordered;
}

void reverseScanStmtList(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const std::string &activeProc, const BehaviorEmitEnv &env,
    std::unordered_set<std::string> &seenWriteLater,
    std::unordered_set<std::string> &backwardsOut);

void reverseScanSingleStmt(const StructuredStmt *st,
                           const std::string &activeProc,
                           const BehaviorEmitEnv &env,
                           std::unordered_set<std::string> &seenWriteLater,
                           std::unordered_set<std::string> &backwardsOut) {
  if (st == nullptr || !stmtHasCombEffect(st, env))
    return;
  if (st->kind == StructuredStmt::Kind::IfStmt) {
    reverseScanStmtList(st->elseBody, activeProc, env, seenWriteLater,
                        backwardsOut);
    reverseScanStmtList(st->thenBody, activeProc, env, seenWriteLater,
                        backwardsOut);
  } else if (st->kind == StructuredStmt::Kind::AltStmt ||
             st->kind == StructuredStmt::Kind::AnyStmt) {
    reverseScanStmtList(st->elseBody, activeProc, env, seenWriteLater,
                        backwardsOut);
    for (size_t i = st->branches.size(); i-- > 0U;) {
      reverseScanStmtList(st->branches[i].body, activeProc, env, seenWriteLater,
                          backwardsOut);
    }
  } else if (st->kind == StructuredStmt::Kind::BlockStmt ||
             st->kind == StructuredStmt::Kind::StateBlockStmt) {
    reverseScanStmtList(st->stmts, activeProc, env, seenWriteLater,
                        backwardsOut);
    return;
  }

  std::unordered_set<std::string> localReads;
  std::unordered_set<std::string> localWrites;
  collectLeafStmtCombDeps(*st, activeProc, env, localReads, localWrites);
  if (st->kind == StructuredStmt::Kind::AltStmt ||
      st->kind == StructuredStmt::Kind::AnyStmt) {
    for (const auto &br : st->branches) {
      collectExprCombDeps(br.cond.get(), activeProc, env, localReads,
                          localWrites);
    }
  }

  for (const auto &r : localReads) {
    if (seenWriteLater.count(r) > 0)
      backwardsOut.insert(r);
  }
  seenWriteLater.insert(localWrites.begin(), localWrites.end());
}

void reverseScanStmtList(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const std::string &activeProc, const BehaviorEmitEnv &env,
    std::unordered_set<std::string> &seenWriteLater,
    std::unordered_set<std::string> &backwardsOut) {
  for (size_t i = list.size(); i-- > 0U;) {
    reverseScanSingleStmt(list[i].get(), activeProc, env, seenWriteLater,
                          backwardsOut);
  }
}

std::vector<std::string>
detectBackwardsCombNets(const std::vector<CombRegion> &ordered,
                        const std::vector<std::string> &drivenOrder,
                        const BehaviorEmitEnv &env) {
  std::unordered_set<std::string> seenWriteLater;
  std::unordered_set<std::string> backwardsSet;

  for (size_t ri = ordered.size(); ri-- > 0U;) {
    const auto &reg = ordered[ri];
    if (reg.isSeqWire) {
      for (const auto &r : reg.reads) {
        if (seenWriteLater.count(r) > 0)
          backwardsSet.insert(r);
      }
      seenWriteLater.insert(reg.writes.begin(), reg.writes.end());
      continue;
    }
    if (!reg.caseStateVarSv.empty()) {
      for (size_t ai = reg.caseArms.size(); ai-- > 0U;) {
        reverseScanStmtList(reg.caseArms[ai].body, {}, env, seenWriteLater,
                            backwardsSet);
      }
      continue;
    }
    reverseScanStmtList(reg.stmts, reg.activeProc, env, seenWriteLater,
                        backwardsSet);
    for (const auto &r : reg.reads) {
      if (seenWriteLater.count(r) > 0)
        backwardsSet.insert(r);
    }
  }

  std::vector<std::string> out;
  for (const auto &sv : drivenOrder) {
    if (backwardsSet.count(sv) > 0)
      out.push_back(sv);
  }
  return out;
}

struct CombWriteCtx {
  const BehaviorEmitEnv &env;
  const std::unordered_map<std::string, std::string> &nextShadowBySv;
  std::unordered_set<std::string> &usedIdents;
  std::vector<std::string> &condTmpSvs;
  std::string activeProc;
};

std::string emitSavedCombBoolCond(std::ostringstream &os, unsigned indent,
                                  const std::string &condExpr,
                                  const SourceLoc &loc,
                                  const CombWriteCtx &wctx) {
  std::string tmpSv = allocateUniqueIdent(
      "__nsx_cond_" + std::to_string(wctx.condTmpSvs.size()), wctx.usedIdents);
  wctx.condTmpSvs.push_back(tmpSv);
  std::string tmpId = formatDebugSVIdent(tmpSv);
  os << indentSpaces(indent) << tmpId << " = (" << condExpr
     << ") ? 1'b1 : 1'b0;" << formatSourceLocComment(loc, wctx.env.opts)
     << "\n";
  return tmpId;
}

std::string resolveCombWriteIdent(const std::string &baseSv,
                                  const CombWriteCtx &wctx) {
  auto nit = wctx.nextShadowBySv.find(baseSv);
  return formatDebugSVIdent(nit != wctx.nextShadowBySv.end() ? nit->second
                                                             : baseSv);
}

struct CombDriveLineSpec {
  std::string writeKey;
  std::string lhsText;
  std::string typedRhs;
  std::string structSvType;
  SourceLoc loc;
};

struct CombCallEffectSpec {
  StructuredExpr::CallKind kind = StructuredExpr::CallKind::FuncSelf;
  std::string instName;
  std::string calleeName;
  const std::vector<StructuredCallArg> *callArgs = nullptr;
  SourceLoc loc;
};

struct TargetRhsSpec {
  const StructuredAssignTarget &target;
  std::string rhsExpr;
  unsigned rhsWidth = 1;
  SourceLoc loc;
};

void emitCombScalarOrStructDrive(std::ostringstream &os, unsigned indent,
                                 const CombDriveLineSpec &spec,
                                 const CombWriteCtx &wctx) {
  auto cit = wctx.env.stats.combMaxSimul.find(spec.writeKey);
  const bool useOr =
      (cit != wctx.env.stats.combMaxSimul.end() && cit->second >= 2U);
  os << indentSpaces(indent) << spec.lhsText << " = ";
  if (!useOr) {
    os << spec.typedRhs;
  } else {
    os << "(" << spec.lhsText << " | " << spec.typedRhs << ")";
  }
  os << ";" << formatSourceLocComment(spec.loc, wctx.env.opts) << "\n";
}

void emitCombCallEffects(std::ostringstream &os, unsigned indent,
                         const CombCallEffectSpec &call,
                         const CombWriteCtx &wctx);

void emitExprPrePostCombSideEffects(std::ostringstream &os, unsigned indent,
                                    const StructuredExpr *e,
                                    const CombWriteCtx &wctx,
                                    std::vector<std::string> &postVarLines);

void emitTernaryCombSideEffects(std::ostringstream &os, unsigned indent,
                                const StructuredExpr &e,
                                const CombWriteCtx &wctx,
                                std::vector<std::string> &postVarLines) {
  emitExprPrePostCombSideEffects(os, indent, e.args[0].get(), wctx,
                                 postVarLines);
  const bool tHas = exprHasCombSideEffect(e.args[1].get(), wctx.env);
  const bool fHas = exprHasCombSideEffect(e.args[2].get(), wctx.env);
  if (!tHas && !fHas)
    return;
  std::string cText = formatPureBoolExpr(*e.args[0], wctx.env.syms, false);
  os << indentSpaces(indent) << "if (" << cText << ") begin\n";
  if (tHas) {
    std::vector<std::string> tPost;
    emitExprPrePostCombSideEffects(os, indent + 1U, e.args[1].get(), wctx,
                                   tPost);
    for (const auto &ln : tPost)
      os << ln;
  }
  if (fHas) {
    os << indentSpaces(indent) << "end else begin\n";
    std::vector<std::string> fPost;
    emitExprPrePostCombSideEffects(os, indent + 1U, e.args[2].get(), wctx,
                                   fPost);
    for (const auto &ln : fPost)
      os << ln;
  }
  os << indentSpaces(indent) << "end\n";
}

void emitExprPrePostCombSideEffects(std::ostringstream &os, unsigned indent,
                                    const StructuredExpr *e,
                                    const CombWriteCtx &wctx,
                                    std::vector<std::string> &postVarLines) {
  if (e == nullptr)
    return;
  if (e->kind == StructuredExpr::Kind::Ternary && e->args.size() >= 3U) {
    emitTernaryCombSideEffects(os, indent, *e, wctx, postVarLines);
    return;
  }
  for (const auto &a : e->args)
    emitExprPrePostCombSideEffects(os, indent, a.get(), wctx, postVarLines);
  for (const auto &ca : e->callArgs)
    emitExprPrePostCombSideEffects(os, indent, ca.expr.get(), wctx, postVarLines);

  if (e->kind == StructuredExpr::Kind::IncDec) {
    auto it = wctx.env.syms.byLogical.find(e->name);
    if (it != wctx.env.syms.byLogical.end() && it->second.isVariable) {
      const unsigned w = std::max(1U, it->second.width);
      std::string id = formatDebugSVIdent(it->second.svIdent);
      const char *op = (e->incDecOp == IncDecKind::PreInc ||
                        e->incDecOp == IncDecKind::PostInc)
                           ? " + "
                           : " - ";
      std::string stmt = id + " = " + std::to_string(w) + "'(" + id + op +
                         std::to_string(w) + "'d1);";
      if (e->incDecOp == IncDecKind::PreInc ||
          e->incDecOp == IncDecKind::PreDec) {
        os << indentSpaces(indent) << stmt
           << formatSourceLocComment(e->loc, wctx.env.opts) << "\n";
      } else {
        postVarLines.push_back(indentSpaces(indent) + stmt +
                               formatSourceLocComment(e->loc, wctx.env.opts) +
                               "\n");
      }
    }
    return;
  }
  if (e->kind == StructuredExpr::Kind::Call) {
    emitCombCallEffects(
        os, indent,
        {e->callKind, e->instanceName, e->name, &e->callArgs, e->loc}, wctx);
  }
}

void emitInoutHelperCombDrive(std::ostringstream &os, unsigned indent,
                              const InoutHelperDrive &ioh,
                              const StructuredExpr &rhsExpr,
                              const SourceLoc &loc, const CombWriteCtx &wctx) {
  std::string rhsVal = castExprToWidth(formatPureExpr(rhsExpr, wctx.env.syms),
                                       rhsExpr.width, ioh.width);
  os << indentSpaces(indent) << resolveCombWriteIdent(ioh.oeWireSv, wctx)
     << " = 1'b1;" << formatSourceLocComment(loc, wctx.env.opts) << "\n";
  os << indentSpaces(indent) << resolveCombWriteIdent(ioh.outWireSv, wctx)
     << " = " << rhsVal << ";\n";
}

void emitCombBoundCallParam(std::ostringstream &os, unsigned indent,
                            const std::string &pSv, const StructuredCallArg &ca,
                            const CombWriteCtx &wctx) {
  if (pSv.empty() || !ca.expr)
    return;
  auto ioIt = wctx.env.callArgExprToInoutIdx.find(ca.expr.get());
  if (ioIt != wctx.env.callArgExprToInoutIdx.end()) {
    emitInoutHelperCombDrive(os, indent, wctx.env.inoutHelpers[ioIt->second],
                             *ca.expr, ca.loc, wctx);
    return;
  }
  auto bit = wctx.env.syms.bySv.find(pSv);
  if (bit != wctx.env.syms.bySv.end() && bit->second.isInout)
    return;
  std::string sType = (bit != wctx.env.syms.bySv.end())
                          ? bit->second.structSvType
                          : std::string();
  unsigned pW =
      (bit != wctx.env.syms.bySv.end()) ? bit->second.width : ca.paramWidth;
  std::string val = castExprToTargetType(formatPureExpr(*ca.expr, wctx.env.syms),
                                         ca.expr->width, pW, sType);
  emitCombScalarOrStructDrive(
      os, indent, {pSv, resolveCombWriteIdent(pSv, wctx), val, sType, ca.loc},
      wctx);
}

void emitCombCallEffects(std::ostringstream &os, unsigned indent,
                         const CombCallEffectSpec &call,
                         const CombWriteCtx &wctx) {
  if (call.kind == StructuredExpr::CallKind::StructCast ||
      call.kind == StructuredExpr::CallKind::BuiltinTime ||
      call.kind == StructuredExpr::CallKind::StateTransition) {
    return;
  }
  if (call.kind == StructuredExpr::CallKind::ProcCall ||
      call.kind == StructuredExpr::CallKind::ProcInvoke) {
    auto pit = wctx.env.seqBundle.procs.find(call.calleeName);
    if (pit != wctx.env.seqBundle.procs.end()) {
      std::string stLhs =
          resolveCombWriteIdent(pit->second.startWireSv, wctx);
      emitCombScalarOrStructDrive(
          os, indent,
          {pit->second.startWireSv, stLhs, "1'b1", {}, call.loc}, wctx);
    }
    if (call.kind == StructuredExpr::CallKind::ProcCall &&
        !wctx.activeProc.empty()) {
      auto curIt = wctx.env.seqBundle.procs.find(wctx.activeProc);
      if (curIt != wctx.env.seqBundle.procs.end()) {
        std::string finLhs =
            resolveCombWriteIdent(curIt->second.finishWireSv, wctx);
        emitCombScalarOrStructDrive(
            os, indent,
            {curIt->second.finishWireSv, finLhs, "1'b1", {}, call.loc}, wctx);
      }
    }
    return;
  }
  if (call.kind == StructuredExpr::CallKind::SubmoduleFuncIn) {
    std::string enSv =
        resolveChildNetSv(wctx.env.syms, call.instName, call.calleeName);
    if (!enSv.empty()) {
      emitCombScalarOrStructDrive(
          os, indent,
          {enSv, resolveCombWriteIdent(enSv, wctx), "1'b1", {}, call.loc},
          wctx);
    }
    if (call.callArgs == nullptr)
      return;
    for (const auto &ca : *call.callArgs) {
      std::string synth =
          defaultDebugSVControlParamName(call.calleeName, ca.paramName);
      std::string pSv = resolveChildNetSv(wctx.env.syms, call.instName,
                                          ca.paramName, synth);
      emitCombBoundCallParam(os, indent, pSv, ca, wctx);
    }
    return;
  }

  auto enIt = wctx.env.syms.controlEnableSv.find(call.calleeName);
  if (enIt != wctx.env.syms.controlEnableSv.end()) {
    const std::string &enSv = enIt->second;
    emitCombScalarOrStructDrive(
        os, indent,
        {enSv, resolveCombWriteIdent(enSv, wctx), "1'b1", {}, call.loc}, wctx);
  }
  if (call.callArgs == nullptr)
    return;
  for (const auto &ca : *call.callArgs) {
    std::string pSv =
        resolveLocalParamSv(wctx.env.syms, call.calleeName, ca.paramName);
    emitCombBoundCallParam(os, indent, pSv, ca, wctx);
  }
}

void emitCombVarWrite(std::ostringstream &os, unsigned indent,
                      const std::string &baseSv, const std::string &structType,
                      const TargetRhsSpec &spec, const CombWriteCtx &wctx) {
  const auto &tgt = spec.target;
  std::string vId = formatDebugSVIdent(baseSv);
  auto bit = wctx.env.syms.bySv.find(baseSv);
  unsigned varTotalW =
      (bit != wctx.env.syms.bySv.end()) ? bit->second.width : tgt.width;

  if (tgt.kind == StructuredAssignTarget::Kind::VariableBitSelect &&
      tgt.indexExpr) {
    std::string lhs =
        (varTotalW <= 1U)
            ? vId
            : (vId + "[" + formatPureExpr(*tgt.indexExpr, wctx.env.syms) + "]");
    os << indentSpaces(indent) << lhs << " = "
       << castExprToWidth(spec.rhsExpr, spec.rhsWidth, 1U) << ";"
       << formatSourceLocComment(spec.loc, wctx.env.opts) << "\n";
    return;
  }
  if (tgt.kind == StructuredAssignTarget::Kind::VariableSlice) {
    std::string lhs =
        (varTotalW <= 1U)
            ? vId
            : (vId + "[" + std::to_string(tgt.msb) + ":" +
               std::to_string(tgt.lsb) + "]");
    std::string val = castExprToWidth(spec.rhsExpr, spec.rhsWidth, tgt.width);
    if (tgt.isReversedSlice && tgt.width > 1U) {
      std::string rev = "{";
      for (unsigned b = 0; b < tgt.width; ++b) {
        if (b > 0U)
          rev += ", ";
        rev += "1'((" + val + ") >> " + std::to_string(b) + ")";
      }
      rev.push_back('}');
      val = std::move(rev);
    }
    os << indentSpaces(indent) << lhs << " = " << val << ";"
       << formatSourceLocComment(spec.loc, wctx.env.opts) << "\n";
    return;
  }
  os << indentSpaces(indent) << vId << " = "
     << castExprToTargetType(spec.rhsExpr, spec.rhsWidth, tgt.width, structType)
     << ";" << formatSourceLocComment(spec.loc, wctx.env.opts) << "\n";
}

void emitCombTargetWrite(std::ostringstream &os, unsigned indent,
                         const TargetRhsSpec &spec, const CombWriteCtx &wctx) {
  const auto &tgt = spec.target;
  bool isIo = false;
  bool isVar = false;
  std::string baseSv = resolveTargetBaseSv(tgt, wctx.env.syms, isIo, isVar);
  if (baseSv.empty() || isIo)
    return;

  auto bit = wctx.env.syms.bySv.find(baseSv);
  const std::string structType =
      (tgt.kind == StructuredAssignTarget::Kind::StructMember ||
       bit == wctx.env.syms.bySv.end())
          ? std::string()
          : bit->second.structSvType;

  if (isVar) {
    emitCombVarWrite(os, indent, baseSv, structType, spec, wctx);
    return;
  }

  std::string lhs = resolveCombWriteIdent(baseSv, wctx);
  if (tgt.arrayIndex >= 0)
    lhs += "[" + std::to_string(tgt.arrayIndex) + "]";
  if (tgt.kind == StructuredAssignTarget::Kind::StructMember)
    lhs += "." + formatDebugSVIdent(tgt.memberName);

  std::string wKey = resolveAssignWriteKey(tgt, wctx.env.syms, true);
  std::string typedRhs =
      castExprToTargetType(spec.rhsExpr, spec.rhsWidth, tgt.width, structType);
  emitCombScalarOrStructDrive(
      os, indent, {wKey, lhs, typedRhs, structType, spec.loc}, wctx);
}

void emitCombStmtList(std::ostringstream &os, unsigned indent,
                      const std::vector<std::shared_ptr<StructuredStmt>> &list,
                      const CombWriteCtx &wctx);

void collectWholeVarWritesInList(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const BehaviorEmitEnv &env, std::vector<std::string> &outVars);

void recordTargetWholeVarWrite(const StructuredAssignTarget &tgt,
                               const BehaviorEmitEnv &env,
                               std::vector<std::string> &outVars) {
  if (tgt.kind != StructuredAssignTarget::Kind::Signal &&
      tgt.kind != StructuredAssignTarget::Kind::WholeStruct) {
    return;
  }
  bool isIo = false;
  bool isVar = false;
  std::string sv = resolveTargetBaseSv(tgt, env.syms, isIo, isVar);
  if (!sv.empty() && isVar &&
      std::find(outVars.begin(), outVars.end(), sv) == outVars.end()) {
    outVars.push_back(std::move(sv));
  }
}

void collectWholeVarWritesInList(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const BehaviorEmitEnv &env, std::vector<std::string> &outVars) {
  for (const auto &sp : list) {
    if (!sp)
      continue;
    const auto &st = *sp;
    if (st.kind == StructuredStmt::Kind::VarAssign ||
        st.kind == StructuredStmt::Kind::ContinuousAssign) {
      if (st.isUnpack) {
        for (const auto &ut : st.unpackTargets)
          recordTargetWholeVarWrite(ut, env, outVars);
      } else {
        recordTargetWholeVarWrite(st.target, env, outVars);
      }
    } else if (st.kind == StructuredStmt::Kind::BlockStmt) {
      collectWholeVarWritesInList(st.stmts, env, outVars);
    } else if (st.kind == StructuredStmt::Kind::IfStmt) {
      collectWholeVarWritesInList(st.thenBody, env, outVars);
      collectWholeVarWritesInList(st.elseBody, env, outVars);
    } else if (st.kind == StructuredStmt::Kind::AltStmt ||
               st.kind == StructuredStmt::Kind::AnyStmt) {
      for (const auto &br : st.branches)
        collectWholeVarWritesInList(br.body, env, outVars);
      collectWholeVarWritesInList(st.elseBody, env, outVars);
    }
  }
}

void emitSequentialGuardedCombBranch(
    std::ostringstream &os, unsigned indent, const std::string &condExpr,
    const SourceLoc &loc,
    const std::vector<std::shared_ptr<StructuredStmt>> &body,
    const CombWriteCtx &wctx) {
  if (!stmtListHasCombEffect(body, wctx.env))
    return;
  std::vector<std::string> wholeVars;
  collectWholeVarWritesInList(body, wctx.env, wholeVars);
  os << indentSpaces(indent) << "if (" << condExpr << ") begin"
     << formatSourceLocComment(loc, wctx.env.opts) << "\n";
  emitCombStmtList(os, indent + 1U, body, wctx);
  if (!wholeVars.empty()) {
    os << indentSpaces(indent) << "end else begin\n";
    for (const auto &vSv : wholeVars)
      os << indentSpaces(indent + 1U) << formatDebugSVIdent(vSv) << " = '0;\n";
  }
  os << indentSpaces(indent) << "end\n";
}

void emitCombAltIfElseChain(std::ostringstream &os, unsigned indent,
                            const StructuredStmt &st,
                            const std::vector<std::string> &condTexts,
                            const CombWriteCtx &wctx) {
  for (size_t i = 0; i < st.branches.size(); ++i) {
    os << indentSpaces(indent) << (i == 0U ? "if (" : "end else if (")
       << condTexts[i] << ") begin"
       << formatSourceLocComment(st.branches[i].loc, wctx.env.opts) << "\n";
    emitCombStmtList(os, indent + 1U, st.branches[i].body, wctx);
  }
  if (st.hasElse && stmtListHasCombEffect(st.elseBody, wctx.env)) {
    os << indentSpaces(indent) << "end else begin"
       << formatSourceLocComment(st.loc, wctx.env.opts) << "\n";
    emitCombStmtList(os, indent + 1U, st.elseBody, wctx);
  }
  if (!st.branches.empty())
    os << indentSpaces(indent) << "end\n";
}

void emitCombGuardedBranches(std::ostringstream &os, unsigned indent,
                             const StructuredStmt &st,
                             const std::vector<std::string> &condTexts,
                             const CombWriteCtx &wctx) {
  const bool isAlt = (st.kind == StructuredStmt::Kind::AltStmt);
  std::string priorFalse;
  for (size_t i = 0; i < st.branches.size(); ++i) {
    std::string eff = condTexts[i];
    if (isAlt && !priorFalse.empty()) {
      eff = priorFalse;
      eff.append(" && (");
      eff.append(condTexts[i]);
      eff.push_back(')');
    }
    emitSequentialGuardedCombBranch(os, indent, eff, st.branches[i].loc,
                                    st.branches[i].body, wctx);
    if (isAlt) {
      std::string neg = "!(" + condTexts[i] + ")";
      if (priorFalse.empty()) {
        priorFalse = std::move(neg);
      } else {
        priorFalse.append(" && ");
        priorFalse.append(neg);
      }
    }
  }
  if (st.hasElse && !condTexts.empty()) {
    std::string anyTrue = "(" + condTexts.front() + ")";
    for (size_t i = 1U; i < condTexts.size(); ++i) {
      anyTrue.append(" || (");
      anyTrue.append(condTexts[i]);
      anyTrue.push_back(')');
    }
    emitSequentialGuardedCombBranch(os, indent, "!(" + anyTrue + ")", st.loc,
                                    st.elseBody, wctx);
  }
}

void emitCombAltOrAnyStmt(std::ostringstream &os, unsigned indent,
                          const StructuredStmt &st, const CombWriteCtx &wctx) {
  const bool isAlt = (st.kind == StructuredStmt::Kind::AltStmt);
  std::vector<std::string> anyWholeVars;
  bool touchesVar = false;
  for (const auto &br : st.branches) {
    collectWholeVarWritesInList(br.body, wctx.env, anyWholeVars);
    touchesVar = touchesVar || stmtListTouchesVariable(br.body, wctx.env.syms);
  }
  collectWholeVarWritesInList(st.elseBody, wctx.env, anyWholeVars);
  touchesVar =
      touchesVar || stmtListTouchesVariable(st.elseBody, wctx.env.syms);

  const bool saveConds =
      !(isAlt && anyWholeVars.empty()) && (!anyWholeVars.empty() || touchesVar);
  std::vector<std::string> condTexts;
  condTexts.reserve(st.branches.size());
  for (const auto &br : st.branches) {
    std::vector<std::string> postVars;
    emitExprPrePostCombSideEffects(os, indent, br.cond.get(), wctx, postVars);
    std::string cExpr = br.cond
                            ? formatPureBoolExpr(*br.cond, wctx.env.syms, true)
                            : std::string("1'b0");
    if (saveConds)
      cExpr = emitSavedCombBoolCond(os, indent, cExpr, br.loc, wctx);
    for (const auto &pv : postVars)
      os << pv;
    condTexts.push_back(std::move(cExpr));
  }

  if (isAlt && anyWholeVars.empty()) {
    emitCombAltIfElseChain(os, indent, st, condTexts, wctx);
    return;
  }
  emitCombGuardedBranches(os, indent, st, condTexts, wctx);
}

void emitCombIfChain(std::ostringstream &os, unsigned indent,
                     const StructuredStmt &st, bool isElseIf,
                     const CombWriteCtx &wctx) {
  std::vector<std::string> postVars;
  if (!isElseIf)
    emitExprPrePostCombSideEffects(os, indent, st.cond.get(), wctx, postVars);
  std::string cText = st.cond ? formatPureBoolExpr(*st.cond, wctx.env.syms, false)
                              : std::string("1'b0");

  std::vector<std::string> branchWholeVars;
  if (!isElseIf) {
    collectWholeVarWritesInList(st.thenBody, wctx.env, branchWholeVars);
    collectWholeVarWritesInList(st.elseBody, wctx.env, branchWholeVars);
  }
  if (!branchWholeVars.empty()) {
    std::string condTmpId =
        emitSavedCombBoolCond(os, indent, cText, st.loc, wctx);
    for (const auto &pv : postVars)
      os << pv;
    emitSequentialGuardedCombBranch(os, indent, condTmpId, st.loc, st.thenBody,
                                    wctx);
    emitSequentialGuardedCombBranch(os, indent, "!" + condTmpId, st.loc,
                                    st.elseBody, wctx);
    return;
  }

  if (!isElseIf) {
    for (const auto &pv : postVars)
      os << pv;
    os << indentSpaces(indent) << "if (" << cText << ") begin"
       << formatSourceLocComment(st.loc, wctx.env.opts) << "\n";
  } else {
    os << indentSpaces(indent) << "end else if (" << cText << ") begin"
       << formatSourceLocComment(st.loc, wctx.env.opts) << "\n";
  }
  emitCombStmtList(os, indent + 1U, st.thenBody, wctx);
  if (!stmtListHasCombEffect(st.elseBody, wctx.env)) {
    os << indentSpaces(indent) << "end\n";
    return;
  }
  if (st.elseBody.size() == 1U && st.elseBody[0] &&
      st.elseBody[0]->kind == StructuredStmt::Kind::IfStmt &&
      !exprHasCombSideEffect(st.elseBody[0]->cond.get(), wctx.env)) {
    emitCombIfChain(os, indent, *st.elseBody[0], true, wctx);
    return;
  }
  os << indentSpaces(indent) << "end else begin\n";
  emitCombStmtList(os, indent + 1U, st.elseBody, wctx);
  os << indentSpaces(indent) << "end\n";
}

void emitCombAssignStmtBody(std::ostringstream &os, unsigned indent,
                            const StructuredStmt &st,
                            const CombWriteCtx &wctx) {
  auto ioIt = wctx.env.stmtToInoutIdx.find(&st);
  if (ioIt != wctx.env.stmtToInoutIdx.end()) {
    emitInoutHelperCombDrive(os, indent, wctx.env.inoutHelpers[ioIt->second],
                             *st.rhs, st.loc, wctx);
    return;
  }
  if (st.isUnpack && !wctx.env.combUnpackTmpSv.empty()) {
    unsigned totalW = 0U;
    for (const auto &ut : st.unpackTargets)
      totalW += std::max(1U, ut.width);
    std::string tmpId = formatDebugSVIdent(wctx.env.combUnpackTmpSv);
    std::string rhsVal = castExprToWidth(formatPureExpr(*st.rhs, wctx.env.syms),
                                         st.rhs->width, totalW);
    os << indentSpaces(indent) << tmpId << " = "
       << castExprToWidth(rhsVal, totalW, wctx.env.stats.maxUnpackWidthComb)
       << ";" << formatSourceLocComment(st.loc, wctx.env.opts) << "\n";
    unsigned curMsb = totalW;
    for (const auto &ut : st.unpackTargets) {
      unsigned uw = std::max(1U, ut.width);
      unsigned hi = curMsb - 1U;
      unsigned lo = curMsb - uw;
      curMsb -= uw;
      std::string part =
          (wctx.env.stats.maxUnpackWidthComb <= 1U)
              ? tmpId
              : (tmpId + "[" + std::to_string(hi) + ":" + std::to_string(lo) +
                 "]");
      emitCombTargetWrite(os, indent, {ut, part, uw, ut.loc}, wctx);
    }
    return;
  }
  emitCombTargetWrite(os, indent,
                      {st.target, formatPureExpr(*st.rhs, wctx.env.syms),
                       st.rhs->width, st.loc},
                      wctx);
}

void emitCombSingleStmt(std::ostringstream &os, unsigned indent,
                        const StructuredStmt &st, const CombWriteCtx &wctx) {
  if (!stmtHasCombEffect(&st, wctx.env))
    return;
  if (st.kind == StructuredStmt::Kind::IfStmt) {
    emitCombIfChain(os, indent, st, false, wctx);
    return;
  }
  if (st.kind == StructuredStmt::Kind::AltStmt ||
      st.kind == StructuredStmt::Kind::AnyStmt) {
    emitCombAltOrAnyStmt(os, indent, st, wctx);
    return;
  }
  if (st.kind == StructuredStmt::Kind::BlockStmt) {
    emitCombStmtList(os, indent, st.stmts, wctx);
    return;
  }

  std::vector<std::string> postVars;
  emitExprPrePostCombSideEffects(os, indent, st.target.indexExpr.get(), wctx,
                                 postVars);
  emitExprPrePostCombSideEffects(os, indent, st.rhs.get(), wctx, postVars);
  for (const auto &sa : st.simArgs)
    emitExprPrePostCombSideEffects(os, indent, sa.get(), wctx, postVars);

  if ((st.kind == StructuredStmt::Kind::ContinuousAssign ||
       st.kind == StructuredStmt::Kind::VarAssign ||
       st.kind == StructuredStmt::Kind::ReturnStmt) &&
      st.rhs) {
    emitCombAssignStmtBody(os, indent, st, wctx);
  } else if (st.kind == StructuredStmt::Kind::InvokeStmt) {
    for (const auto &ca : st.callArgs) {
      emitExprPrePostCombSideEffects(os, indent, ca.expr.get(), wctx,
                                     postVars);
    }
    emitCombCallEffects(os, indent,
                        {invokeKindToCallKind(st.invokeKind), st.instanceName,
                         st.calleeName, &st.callArgs, st.loc},
                        wctx);
  } else if (st.kind == StructuredStmt::Kind::FinishStmt) {
    std::string pName = st.targetName.empty() ? wctx.activeProc : st.targetName;
    auto pit = wctx.env.seqBundle.procs.find(pName);
    if (pit != wctx.env.seqBundle.procs.end()) {
      std::string finLhs =
          resolveCombWriteIdent(pit->second.finishWireSv, wctx);
      emitCombScalarOrStructDrive(
          os, indent,
          {pit->second.finishWireSv, finLhs, "1'b1", {}, st.loc}, wctx);
    }
  }
  for (const auto &pv : postVars)
    os << pv;
}

struct InlineCaseSink {
  std::ostringstream &os;
  unsigned indent;
  const BehaviorEmitEnv &env;
};

template <typename KeepFn, typename BodyFn>
void emitInlineStateCaseGroup(
    const InlineCaseSink &sink,
    const std::vector<std::shared_ptr<StructuredStmt>> &list, size_t &idx,
    KeepFn &&keepArm, BodyFn &&emitBody) {
  const std::string &fsm = list[idx]->fsmName;
  std::vector<const StructuredStmt *> arms;
  while (idx < list.size() && list[idx] &&
         list[idx]->kind == StructuredStmt::Kind::StateBlockStmt &&
         list[idx]->fsmName == fsm) {
    if (keepArm(*list[idx]))
      arms.push_back(list[idx].get());
    ++idx;
  }
  auto fit = sink.env.syms.fsmsByName.find(fsm);
  if (arms.empty() || fit == sink.env.syms.fsmsByName.end())
    return;
  sink.os << indentSpaces(sink.indent) << "case ("
          << formatDebugSVIdent(fit->second.stateVarIdent) << ")"
          << formatSourceLocComment(arms.front()->loc, sink.env.opts) << "\n";
  for (const auto *arm : arms) {
    auto sit = fit->second.logicalToSvState.find(arm->stateName);
    std::string stSv = (sit != fit->second.logicalToSvState.end())
                           ? sit->second
                           : arm->stateName;
    sink.os << indentSpaces(sink.indent + 1U) << formatDebugSVIdent(stSv)
            << ": begin" << formatSourceLocComment(arm->loc, sink.env.opts)
            << "\n";
    emitBody(*arm);
    sink.os << indentSpaces(sink.indent + 1U) << "end\n";
  }
  sink.os << indentSpaces(sink.indent + 1U) << "default: begin\n"
          << indentSpaces(sink.indent + 1U) << "end\n"
          << indentSpaces(sink.indent) << "endcase\n";
}

void emitCombStmtList(std::ostringstream &os, unsigned indent,
                      const std::vector<std::shared_ptr<StructuredStmt>> &list,
                      const CombWriteCtx &wctx) {
  size_t i = 0;
  while (i < list.size()) {
    const auto &st = list[i];
    if (!st) {
      ++i;
      continue;
    }
    if (st->kind == StructuredStmt::Kind::StateBlockStmt) {
      emitInlineStateCaseGroup(
          {os, indent, wctx.env}, list, i,
          [&](const StructuredStmt &arm) {
            return stmtListHasCombEffect(arm.stmts, wctx.env);
          },
          [&](const StructuredStmt &arm) {
            emitCombStmtList(os, indent + 2U, arm.stmts, wctx);
          });
      continue;
    }
    emitCombSingleStmt(os, indent, *st, wctx);
    ++i;
  }
}

void emitCombRegion(std::ostringstream &os, unsigned indent,
                    const CombRegion &reg, const CombWriteCtx &wctx) {
  if (reg.isSeqWire) {
    std::string lhs = resolveCombWriteIdent(reg.seqWire.svIdent, wctx);
    std::string expr = "1'b0";
    if (reg.seqWire.orTermExprs.size() == 1U) {
      expr = reg.seqWire.orTermExprs.front();
    } else if (!reg.seqWire.orTermExprs.empty()) {
      expr = "(" + reg.seqWire.orTermExprs.front() + ")";
      for (size_t i = 1U; i < reg.seqWire.orTermExprs.size(); ++i) {
        expr.append(" | (").append(reg.seqWire.orTermExprs[i]).push_back(')');
      }
    }
    os << indentSpaces(indent) << lhs << " = 1'(" << expr << ");"
       << formatSourceLocComment(reg.loc, wctx.env.opts) << "\n";
    return;
  }
  if (!reg.caseStateVarSv.empty()) {
    os << indentSpaces(indent) << "case ("
       << formatDebugSVIdent(reg.caseStateVarSv) << ")"
       << formatSourceLocComment(reg.loc, wctx.env.opts) << "\n";
    for (const auto &arm : reg.caseArms) {
      os << indentSpaces(indent + 1U) << formatDebugSVIdent(arm.stateEnumSv)
         << ": begin" << formatSourceLocComment(arm.loc, wctx.env.opts) << "\n";
      emitCombStmtList(os, indent + 2U, arm.body, wctx);
      os << indentSpaces(indent + 1U) << "end\n";
    }
    os << indentSpaces(indent + 1U) << "default: begin\n"
       << indentSpaces(indent + 1U) << "end\n"
       << indentSpaces(indent) << "endcase\n";
    return;
  }
  CombWriteCtx subCtx{wctx.env, wctx.nextShadowBySv, wctx.usedIdents,
                      wctx.condTmpSvs, reg.activeProc};
  if (!reg.guardExpr.empty()) {
    os << indentSpaces(indent) << "if (" << reg.guardExpr << ") begin"
       << formatSourceLocComment(reg.loc, wctx.env.opts) << "\n";
    emitCombStmtList(os, indent + 1U, reg.stmts, subCtx);
    os << indentSpaces(indent) << "end\n";
    return;
  }
  emitCombStmtList(os, indent, reg.stmts, subCtx);
}

void emitZeroCombTarget(std::ostringstream &os, unsigned indent,
                        const std::string &svIdent,
                        const BehaviorSymInfo &info) {
  std::string id = formatDebugSVIdent(svIdent);
  if (info.depth > 0U && !info.structSvType.empty()) {
    for (unsigned k = 0; k < info.depth; ++k)
      os << indentSpaces(indent) << id << "[" << k << "] = '0;\n";
    return;
  }
  os << indentSpaces(indent) << id << " = '0;\n";
}

std::vector<std::string> collectDrivenCombSvOrder(const BehaviorEmitEnv &env) {
  std::vector<std::string> out;
  std::unordered_set<std::string> seen;
  auto tryPush = [&](const std::string &sv) {
    auto it = env.syms.bySv.find(sv);
    if (it != env.syms.bySv.end() && it->second.isCombDriven &&
        seen.insert(sv).second) {
      out.push_back(sv);
    }
  };
  for (const auto &p : env.plan.ports)
    tryPush(p.svIdent);
  for (const auto &s : env.plan.signals)
    tryPush(s.svIdent);
  for (const auto &n : env.plan.interconnectNets)
    tryPush(n.svIdent);
  for (const auto &es : env.seqBundle.extraSignals)
    tryPush(es.svIdent);
  return out;
}

void emitMultiPassAlwaysCombLoop(
    std::ostringstream &os, const std::vector<std::string> &drivenOrder,
    const std::string &renderedRegions,
    const std::vector<std::string> &backwards, const std::string &passIterSv,
    const CombWriteCtx &wctx) {
  for (const auto &bSv : backwards)
    emitZeroCombTarget(os, 2U, bSv, wctx.env.syms.bySv.at(bSv));
  const size_t passCount = std::min<size_t>(backwards.size() + 1U, 32U);
  const std::string passId = formatDebugSVIdent(passIterSv);
  os << "    for (" << passId << " = 0; " << passId << " < " << passCount
     << "; " << passId << " = " << passId << " + 1) begin\n";
  for (const auto &sv : drivenOrder) {
    const auto &info = wctx.env.syms.bySv.at(sv);
    auto nit = wctx.nextShadowBySv.find(sv);
    emitZeroCombTarget(
        os, 3U, nit != wctx.nextShadowBySv.end() ? nit->second : sv, info);
  }
  for (const auto &cSv : wctx.condTmpSvs)
    os << "      " << formatDebugSVIdent(cSv) << " = 1'b0;\n";
  os << renderedRegions;
  for (const auto &bSv : backwards) {
    const auto &info = wctx.env.syms.bySv.at(bSv);
    std::string dstId = formatDebugSVIdent(bSv);
    std::string srcId = formatDebugSVIdent(wctx.nextShadowBySv.at(bSv));
    if (info.depth > 0U && !info.structSvType.empty()) {
      for (unsigned k = 0; k < info.depth; ++k) {
        os << "      " << dstId << "[" << k << "] = " << srcId << "[" << k
           << "];\n";
      }
    } else {
      os << "      " << dstId << " = " << srcId << ";\n";
    }
  }
  os << "    end\n"
     << "  end\n";
}

void writeContinuousAssignsAndAlwaysComb(
    std::ostringstream &os, std::unordered_set<std::string> &usedIdents,
    const BehaviorEmitEnv &env) {
  for (const auto &ioh : env.inoutHelpers) {
    os << "  assign " << formatDebugSVIdent(ioh.targetIoSv) << " = "
       << formatDebugSVIdent(ioh.oeWireSv) << " ? "
       << formatDebugSVIdent(ioh.outWireSv) << " : " << ioh.width << "'bz;"
       << formatSourceLocComment(ioh.loc, env.opts) << "\n";
  }
  for (const auto &ms : env.monitors) {
    os << "  assign " << formatDebugSVIdent(ms.curWireSv) << " = "
       << ms.packExprText << ";\n";
  }

  std::vector<std::string> drivenOrder = collectDrivenCombSvOrder(env);
  std::vector<CombRegion> orderedRegs =
      topoOrderCombRegions(buildCombRegions(env));
  if (drivenOrder.empty() && orderedRegs.empty())
    return;

  std::vector<std::string> backwards =
      detectBackwardsCombNets(orderedRegs, drivenOrder, env);
  std::unordered_map<std::string, std::string> nextShadowBySv;
  std::string passIterSv;
  if (!backwards.empty()) {
    passIterSv = allocateUniqueIdent("__nsx_comb_pass", usedIdents);
    for (const auto &bSv : backwards) {
      nextShadowBySv[bSv] =
          allocateUniqueIdent("__nsx_next_" + bSv, usedIdents);
    }
  }

  std::vector<std::string> condTmpSvs;
  CombWriteCtx wctx{env, nextShadowBySv, usedIdents, condTmpSvs, {}};
  std::ostringstream regsOs;
  const unsigned regIndent = backwards.empty() ? 2U : 3U;
  for (const auto &reg : orderedRegs)
    emitCombRegion(regsOs, regIndent, reg, wctx);

  os << "  always_comb begin\n";
  if (!passIterSv.empty())
    os << "    int " << formatDebugSVIdent(passIterSv) << ";\n";
  if (!env.combUnpackTmpSv.empty()) {
    os << "    "
       << formatPackedLogicType("logic", false, env.stats.maxUnpackWidthComb)
       << " " << formatDebugSVIdent(env.combUnpackTmpSv) << ";\n";
  }
  for (const auto &cSv : condTmpSvs)
    os << "    logic " << formatDebugSVIdent(cSv) << ";\n";
  for (const auto &bSv : backwards) {
    const auto &info = env.syms.bySv.at(bSv);
    EmittedSignalSpec nextSpec{
        nextShadowBySv[bSv],
        nextShadowBySv[bSv],
        !info.structSvType.empty() ? StructuredSignal::Kind::StructWire
                                   : StructuredSignal::Kind::Wire,
        info.width,
        info.isSigned,
        info.depth,
        info.structSvType};
    os << "  " << formatSignalDeclLine(nextSpec, false) << "\n";
  }

  if (backwards.empty()) {
    for (const auto &sv : drivenOrder)
      emitZeroCombTarget(os, 2U, sv, env.syms.bySv.at(sv));
    for (const auto &cSv : condTmpSvs)
      os << "    " << formatDebugSVIdent(cSv) << " = 1'b0;\n";
    os << regsOs.str() << "  end\n";
    return;
  }
  emitMultiPassAlwaysCombLoop(os, drivenOrder, regsOs.str(), backwards,
                              passIterSv, wctx);
}

// ---------------------------------------------------------------------------
// Sequential Domains, Initial Block, Always_FF, and 4-State Conflict Guards
// ---------------------------------------------------------------------------

struct SeqDomainSpec {
  std::string clkSv;
  std::string rstSv;
  bool hasReset = false;

  bool operator==(const SeqDomainSpec &o) const {
    return clkSv == o.clkSv && rstSv == o.rstSv && hasReset == o.hasReset;
  }
  bool operator!=(const SeqDomainSpec &o) const { return !(*this == o); }
};

SeqDomainSpec domainForSymInfo(const BehaviorSymInfo &info,
                               const BehaviorSymTable &syms) {
  std::string clkLog =
      info.clockLogical.empty() ? syms.defaultClockLogical : info.clockLogical;
  std::string rstLog =
      info.resetLogical.empty() ? syms.defaultResetLogical : info.resetLogical;
  SeqDomainSpec dom;
  dom.clkSv = lookupLogicalToSvOrSelf(syms, clkLog);
  if (info.isReg && info.hasReset && info.hasInit && !rstLog.empty()) {
    dom.hasReset = true;
    dom.rstSv = lookupLogicalToSvOrSelf(syms, rstLog);
  }
  return dom;
}

SeqDomainSpec domainForFsm(const BehaviorSymTable &syms) {
  SeqDomainSpec dom;
  dom.clkSv = lookupLogicalToSvOrSelf(syms, syms.defaultClockLogical);
  if (syms.defaultHasReset && !syms.defaultResetLogical.empty()) {
    dom.hasReset = true;
    dom.rstSv = lookupLogicalToSvOrSelf(syms, syms.defaultResetLogical);
  }
  return dom;
}

SeqDomainSpec domainForClockOnly(const std::string &clockLogical,
                                 const BehaviorSymTable &syms) {
  SeqDomainSpec dom;
  std::string clkLog =
      clockLogical.empty() ? syms.defaultClockLogical : clockLogical;
  dom.clkSv = lookupLogicalToSvOrSelf(syms, clkLog);
  dom.hasReset = false;
  return dom;
}

bool callArgsWriteDomainReg(const std::vector<StructuredCallArg> &callArgs,
                            const SeqDomainSpec &dom,
                            const BehaviorEmitEnv &env) {
  return std::any_of(callArgs.begin(), callArgs.end(), [&](const auto &ca) {
    auto rit = env.syms.byLogical.find(ca.paramName);
    return rit != env.syms.byLogical.end() && rit->second.isReg &&
           domainForSymInfo(rit->second, env.syms) == dom;
  });
}

bool exprHasEffectInDomain(const StructuredExpr *e, const SeqDomainSpec &dom,
                           const std::string &activeFsm,
                           const BehaviorEmitEnv &env) {
  if (e == nullptr)
    return false;
  if (e->kind == StructuredExpr::Kind::IncDec) {
    auto it = env.syms.byLogical.find(e->name);
    if (it != env.syms.byLogical.end() && it->second.isReg &&
        domainForSymInfo(it->second, env.syms) == dom) {
      return true;
    }
  } else if (e->kind == StructuredExpr::Kind::Call) {
    if (e->callKind == StructuredExpr::CallKind::StateTransition) {
      std::string fsm = activeFsm;
      if (fsm.empty() && env.syms.stateToOwnerFsm.count(e->name) > 0)
        fsm = env.syms.stateToOwnerFsm.at(e->name);
      if (!fsm.empty() && domainForFsm(env.syms) == dom)
        return true;
    } else if ((e->callKind == StructuredExpr::CallKind::ProcCall ||
                e->callKind == StructuredExpr::CallKind::ProcInvoke) &&
               callArgsWriteDomainReg(e->callArgs, dom, env)) {
      return true;
    }
  }
  if (std::any_of(e->args.begin(), e->args.end(), [&](const auto &a) {
        return exprHasEffectInDomain(a.get(), dom, activeFsm, env);
      })) {
    return true;
  }
  return std::any_of(e->callArgs.begin(), e->callArgs.end(),
                     [&](const auto &ca) {
                       return exprHasEffectInDomain(ca.expr.get(), dom,
                                                    activeFsm, env);
                     });
}

bool targetMatchesDomain(const StructuredAssignTarget &t,
                         const SeqDomainSpec &dom, const BehaviorEmitEnv &env) {
  auto it = env.syms.byLogical.find(t.name);
  if (it == env.syms.byLogical.end())
    return false;
  if (t.kind == StructuredAssignTarget::Kind::MemWord)
    return domainForClockOnly(it->second.clockLogical, env.syms) == dom;
  return it->second.isReg && domainForSymInfo(it->second, env.syms) == dom;
}

bool leafStmtHasEffectInDomain(const StructuredStmt &st,
                               const SeqDomainSpec &dom,
                               const std::string &activeFsm,
                               const BehaviorEmitEnv &env) {
  if (exprHasEffectInDomain(st.cond.get(), dom, activeFsm, env) ||
      exprHasEffectInDomain(st.rhs.get(), dom, activeFsm, env) ||
      exprHasEffectInDomain(st.target.indexExpr.get(), dom, activeFsm, env)) {
    return true;
  }
  if (std::any_of(st.simArgs.begin(), st.simArgs.end(), [&](const auto &sa) {
        return exprHasEffectInDomain(sa.get(), dom, activeFsm, env);
      })) {
    return true;
  }
  if (st.kind == StructuredStmt::Kind::RegAssign) {
    if (!st.isUnpack)
      return targetMatchesDomain(st.target, dom, env);
    return std::any_of(
        st.unpackTargets.begin(), st.unpackTargets.end(),
        [&](const auto &ut) { return targetMatchesDomain(ut, dom, env); });
  }
  if (st.kind == StructuredStmt::Kind::GotoStmt && !st.isSeqLabel)
    return domainForFsm(env.syms) == dom;
  if (st.kind == StructuredStmt::Kind::InvokeStmt) {
    if (std::any_of(st.callArgs.begin(), st.callArgs.end(),
                    [&](const auto &ca) {
                      return exprHasEffectInDomain(ca.expr.get(), dom,
                                                   activeFsm, env);
                    })) {
      return true;
    }
    if (st.invokeKind == StructuredStmt::InvokeKind::StateCall)
      return domainForFsm(env.syms) == dom;
    if (st.invokeKind == StructuredStmt::InvokeKind::ProcCall ||
        st.invokeKind == StructuredStmt::InvokeKind::ProcInvoke) {
      return callArgsWriteDomainReg(st.callArgs, dom, env);
    }
  }
  return st.kind == StructuredStmt::Kind::SimTaskStmt &&
         env.opts.target == CompileTarget::Sim &&
         domainForClockOnly(st.clockSignal, env.syms) == dom;
}

bool listHasEffectInDomain(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const SeqDomainSpec &dom, const std::string &activeFsm,
    const BehaviorEmitEnv &env);

bool stmtHasEffectInDomain(const StructuredStmt *st, const SeqDomainSpec &dom,
                           const std::string &activeFsm,
                           const BehaviorEmitEnv &env) {
  if (st == nullptr)
    return false;
  if (leafStmtHasEffectInDomain(*st, dom, activeFsm, env))
    return true;
  if (listHasEffectInDomain(st->thenBody, dom, activeFsm, env) ||
      listHasEffectInDomain(st->elseBody, dom, activeFsm, env)) {
    return true;
  }
  if (std::any_of(st->branches.begin(), st->branches.end(),
                  [&](const auto &br) {
                    return exprHasEffectInDomain(br.cond.get(), dom, activeFsm,
                                                 env) ||
                           listHasEffectInDomain(br.body, dom, activeFsm, env);
                  })) {
    return true;
  }
  const std::string &subFsm =
      (st->kind == StructuredStmt::Kind::StateBlockStmt) ? st->fsmName
                                                         : activeFsm;
  return listHasEffectInDomain(st->stmts, dom, subFsm, env);
}

bool listHasEffectInDomain(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const SeqDomainSpec &dom, const std::string &activeFsm,
    const BehaviorEmitEnv &env) {
  return std::any_of(list.begin(), list.end(), [&](const auto &s) {
    return stmtHasEffectInDomain(s.get(), dom, activeFsm, env);
  });
}

void collectSignalInitialLines(const BehaviorEmitEnv &env,
                               std::vector<std::string> &lines) {
  for (const auto &s : env.plan.signals) {
    auto it = env.syms.bySv.find(s.svIdent);
    if (it == env.syms.bySv.end())
      continue;
    const auto &info = it->second;
    if (info.isReg && !info.hasReset && info.hasInit &&
        !info.initLiteral.empty()) {
      std::string id = formatDebugSVIdent(info.svIdent);
      if (info.depth == 0U) {
        lines.push_back("    " + id + " = " + info.initLiteral + ";\n");
        continue;
      }
      for (unsigned k = 0; k < info.depth; ++k) {
        lines.push_back("    " + id + "[" + std::to_string(k) +
                        "] = " + info.initLiteral + ";\n");
      }
    } else if (info.isMem && info.hasInit && !info.memInitLiterals.empty()) {
      std::string id = formatDebugSVIdent(info.svIdent);
      const unsigned lim =
          std::min<unsigned>(std::max(1U, info.depth),
                             static_cast<unsigned>(info.memInitLiterals.size()));
      for (unsigned k = 0; k < lim; ++k) {
        lines.push_back("    " + id + "[" + std::to_string(k) +
                        "] = " + info.memInitLiterals[k] + ";\n");
      }
    }
  }
}

void writeInitialBlockIfNeeded(std::ostringstream &os,
                               const BehaviorEmitEnv &env) {
  std::vector<std::string> lines;
  collectSignalInitialLines(env, lines);
  for (const auto &[pName, pPlan] : env.seqBundle.procs) {
    (void)pName;
    const auto &info = env.syms.bySv.at(pPlan.activeRegSv);
    if (!info.hasReset)
      lines.push_back("    " + formatDebugSVIdent(info.svIdent) + " = 1'b0;\n");
  }
  for (const auto &ff : env.seqBundle.seqFFs) {
    if (!ff.hasReset) {
      lines.push_back("    " + formatDebugSVIdent(ff.svIdent) + " = " +
                      std::to_string(ff.width) + "'h0;\n");
    }
  }
  if (env.seqBundle.hasSimInitWarmup) {
    lines.push_back("    " + formatDebugSVIdent(env.seqBundle.initPre0Sv) +
                    " = 1'b0;\n");
    lines.push_back("    " + formatDebugSVIdent(env.seqBundle.initPre1Sv) +
                    " = 1'b0;\n");
    lines.push_back("    " + formatDebugSVIdent(env.seqBundle.initS0Sv) +
                    " = 1'b0;\n");
  }
  if (!env.syms.simTimeRegSv.empty()) {
    lines.push_back("    " + formatDebugSVIdent(env.syms.simTimeRegSv) +
                    " = 64'd0;\n");
  }
  if (!env.syms.simRandRegSv.empty()) {
    lines.push_back("    " + formatDebugSVIdent(env.syms.simRandRegSv) +
                    " = 32'd0;\n");
  }
  for (const auto &ms : env.monitors) {
    lines.push_back("    " + formatDebugSVIdent(ms.armedRegSv) + " = 1'b0;\n");
    lines.push_back("    " + formatDebugSVIdent(ms.seededRegSv) + " = 1'b0;\n");
  }

  if (lines.empty())
    return;
  os << "  initial begin\n";
  for (const auto &ln : lines)
    os << ln;
  os << "  end\n";
}

struct SeqEmitCtx {
  const BehaviorEmitEnv &env;
  const SeqDomainSpec &dom;
  bool resetPositive = true;
  std::string activeFsm;
  std::unordered_set<std::string> *pathSeenRegLeaves = nullptr;
};

void emitFsmTransitionUpdate(std::ostringstream &os, unsigned indent,
                             const std::string &fsmName,
                             const std::string &targetStateLogical,
                             const SourceLoc &loc, const SeqEmitCtx &sctx) {
  auto fit = sctx.env.syms.fsmsByName.find(fsmName);
  if (fit == sctx.env.syms.fsmsByName.end())
    return;
  const auto &fsm = fit->second;
  auto sit = fsm.logicalToSvState.find(targetStateLogical);
  if (sit == fsm.logicalToSvState.end())
    return;
  const std::string stVar = formatDebugSVIdent(fsm.stateVarIdent);
  const std::string tgtEnum = formatDebugSVIdent(sit->second);
  os << indentSpaces(indent) << stVar << " <= " << tgtEnum << ";"
     << formatSourceLocComment(loc, sctx.env.opts) << "\n";

  auto cit = sctx.env.fsmConflictLocals.find(fsmName);
  if (cit == sctx.env.fsmConflictLocals.end())
    return;
  const std::string wcnt = formatDebugSVIdent(cit->second.first);
  const std::string wtgt = formatDebugSVIdent(cit->second.second);
  os << indentSpaces(indent) << "if (" << wcnt << " == 0) begin\n"
     << indentSpaces(indent + 1U) << wcnt << " = 1;\n"
     << indentSpaces(indent + 1U) << wtgt << " = " << tgtEnum << ";\n"
     << indentSpaces(indent) << "end else if (" << wtgt << " != " << tgtEnum
     << ") begin\n"
     << indentSpaces(indent + 1U) << wcnt << " = 2;\n"
     << indentSpaces(indent) << "end\n";
}

void incrementTargetRegLeafWriteCounts(std::ostringstream &os, unsigned indent,
                                       const StructuredAssignTarget &tgt,
                                       const SeqEmitCtx &sctx) {
  for (const auto &regKey : resolveRegLeafWriteKeys(tgt, sctx.env.syms)) {
    auto wit = sctx.env.regWcntSv.find(regKey);
    if (wit == sctx.env.regWcntSv.end())
      continue;
    if (sctx.pathSeenRegLeaves != nullptr &&
        !sctx.pathSeenRegLeaves->insert(regKey).second) {
      continue;
    }
    std::string wcnt = formatDebugSVIdent(wit->second);
    os << indentSpaces(indent) << wcnt << " = " << wcnt << " + 1;\n";
  }
}

void emitMemWordNonBlockingWrite(std::ostringstream &os, unsigned indent,
                                 const TargetRhsSpec &spec,
                                 const BehaviorSymInfo &info,
                                 const SeqEmitCtx &sctx) {
  const auto &tgt = spec.target;
  const std::string baseId = formatDebugSVIdent(info.svIdent);
  const unsigned depth = std::max(1U, info.depth);
  std::string addrText = formatPureExpr(*tgt.indexExpr, sctx.env.syms);
  std::string dataVal =
      castExprToWidth(spec.rhsExpr, spec.rhsWidth, info.width);

  unsigned curInd = indent;
  bool closeRstGuard = false;
  if (info.hasReset) {
    std::string rstLog = info.resetLogical.empty()
                             ? sctx.env.syms.defaultResetLogical
                             : info.resetLogical;
    std::string rstSv = lookupLogicalToSvOrSelf(sctx.env.syms, rstLog);
    if (!rstSv.empty()) {
      std::string notRst = sctx.resetPositive
                               ? ("!" + formatDebugSVIdent(rstSv))
                               : formatDebugSVIdent(rstSv);
      os << indentSpaces(curInd) << "if (" << notRst << ") begin\n";
      ++curInd;
      closeRstGuard = true;
    }
  }

  os << indentSpaces(curInd) << baseId << "[" << addrText << "] <= " << dataVal
     << ";" << formatSourceLocComment(spec.loc, sctx.env.opts) << "\n";
  auto hit = sctx.env.memHazardLocals.find(info.svIdent);
  if (hit != sctx.env.memHazardLocals.end()) {
    const unsigned maxAw = sctx.env.stats.memMaxAddrWidth.count(info.svIdent)
                               ? sctx.env.stats.memMaxAddrWidth.at(info.svIdent)
                               : 1U;
    const unsigned cmpW = std::max({32U, tgt.indexExpr->width, maxAw});
    std::string addrCmp = castExprToWidth(addrText, tgt.indexExpr->width, cmpW);
    std::string wcnt = formatDebugSVIdent(hit->second.first);
    std::string warr = formatDebugSVIdent(hit->second.second);
    os << indentSpaces(curInd) << "if (" << addrCmp << " < " << cmpW << "'d"
       << depth << ") begin\n"
       << indentSpaces(curInd + 1U) << warr << "[" << wcnt
       << "] = " << addrCmp << ";\n"
       << indentSpaces(curInd + 1U) << wcnt << " = " << wcnt << " + 1;\n"
       << indentSpaces(curInd) << "end\n";
  }
  if (closeRstGuard)
    os << indentSpaces(indent) << "end\n";
}

void emitRegTargetNonBlockingWrite(std::ostringstream &os, unsigned indent,
                                   const TargetRhsSpec &spec,
                                   const SeqEmitCtx &sctx) {
  const auto &tgt = spec.target;
  if (!targetMatchesDomain(tgt, sctx.dom, sctx.env))
    return;
  const auto &info = sctx.env.syms.byLogical.at(tgt.name);
  if (tgt.kind == StructuredAssignTarget::Kind::MemWord && tgt.indexExpr) {
    emitMemWordNonBlockingWrite(os, indent, spec, info, sctx);
    return;
  }

  std::string lhs = formatDebugSVIdent(info.svIdent);
  if (tgt.arrayIndex >= 0)
    lhs += "[" + std::to_string(tgt.arrayIndex) + "]";
  std::string structType = info.structSvType;
  if (tgt.kind == StructuredAssignTarget::Kind::StructMember) {
    lhs += "." + formatDebugSVIdent(tgt.memberName);
    structType.clear();
  }
  std::string typedVal =
      castExprToTargetType(spec.rhsExpr, spec.rhsWidth, tgt.width, structType);
  os << indentSpaces(indent) << lhs << " <= " << typedVal << ";"
     << formatSourceLocComment(spec.loc, sctx.env.opts) << "\n";
  incrementTargetRegLeafWriteCounts(os, indent, tgt, sctx);
}

void emitIncDecSeqSideEffect(std::ostringstream &os, unsigned indent,
                             const StructuredExpr &e, const SeqEmitCtx &sctx) {
  auto it = sctx.env.syms.byLogical.find(e.name);
  if (it == sctx.env.syms.byLogical.end() || !it->second.isReg ||
      domainForSymInfo(it->second, sctx.env.syms) != sctx.dom) {
    return;
  }
  StructuredAssignTarget tgt;
  tgt.kind = it->second.structSvType.empty()
                 ? StructuredAssignTarget::Kind::Signal
                 : StructuredAssignTarget::Kind::WholeStruct;
  tgt.name = e.name;
  tgt.width = it->second.width;
  tgt.loc = e.loc;
  std::string id = formatDebugSVIdent(it->second.svIdent);
  const char *op =
      (e.incDecOp == IncDecKind::PreInc || e.incDecOp == IncDecKind::PostInc)
          ? " + "
          : " - ";
  std::string nextVal = std::to_string(it->second.width) + "'(" + id + op +
                        std::to_string(it->second.width) + "'d1)";
  emitRegTargetNonBlockingWrite(
      os, indent, {tgt, nextVal, it->second.width, e.loc}, sctx);
}

void emitCallSeqSideEffect(std::ostringstream &os, unsigned indent,
                           const StructuredExpr &e, const SeqEmitCtx &sctx) {
  if (e.callKind == StructuredExpr::CallKind::StateTransition) {
    std::string fsm = sctx.activeFsm;
    if (fsm.empty() && sctx.env.syms.stateToOwnerFsm.count(e.name) > 0)
      fsm = sctx.env.syms.stateToOwnerFsm.at(e.name);
    if (!fsm.empty() && domainForFsm(sctx.env.syms) == sctx.dom)
      emitFsmTransitionUpdate(os, indent, fsm, e.name, e.loc, sctx);
    return;
  }
  if (e.callKind != StructuredExpr::CallKind::ProcCall &&
      e.callKind != StructuredExpr::CallKind::ProcInvoke) {
    return;
  }
  for (const auto &ca : e.callArgs) {
    if (!ca.expr)
      continue;
    auto rit = sctx.env.syms.byLogical.find(ca.paramName);
    if (rit == sctx.env.syms.byLogical.end() || !rit->second.isReg)
      continue;
    StructuredAssignTarget tgt;
    tgt.kind = rit->second.structSvType.empty()
                   ? StructuredAssignTarget::Kind::Signal
                   : StructuredAssignTarget::Kind::WholeStruct;
    tgt.name = ca.paramName;
    tgt.width = rit->second.width;
    tgt.loc = ca.loc;
    emitRegTargetNonBlockingWrite(
        os, indent,
        {tgt, formatPureExpr(*ca.expr, sctx.env.syms), ca.expr->width, ca.loc},
        sctx);
  }
}

void emitExprSeqSideEffects(std::ostringstream &os, unsigned indent,
                            const StructuredExpr *e, const SeqEmitCtx &sctx) {
  if (e == nullptr)
    return;
  if (e->kind == StructuredExpr::Kind::Ternary && e->args.size() >= 3U) {
    emitExprSeqSideEffects(os, indent, e->args[0].get(), sctx);
    const bool tHas = exprHasEffectInDomain(e->args[1].get(), sctx.dom,
                                            sctx.activeFsm, sctx.env);
    const bool fHas = exprHasEffectInDomain(e->args[2].get(), sctx.dom,
                                            sctx.activeFsm, sctx.env);
    if (!tHas && !fHas)
      return;
    std::string cText = formatPureBoolExpr(*e->args[0], sctx.env.syms, false);
    os << indentSpaces(indent) << "if (" << cText << ") begin\n";
    if (tHas) {
      std::unordered_set<std::string> tSeen;
      SeqEmitCtx tCtx{sctx.env, sctx.dom, sctx.resetPositive, sctx.activeFsm,
                      &tSeen};
      emitExprSeqSideEffects(os, indent + 1U, e->args[1].get(), tCtx);
    }
    if (fHas) {
      os << indentSpaces(indent) << "end else begin\n";
      std::unordered_set<std::string> fSeen;
      SeqEmitCtx fCtx{sctx.env, sctx.dom, sctx.resetPositive, sctx.activeFsm,
                      &fSeen};
      emitExprSeqSideEffects(os, indent + 1U, e->args[2].get(), fCtx);
    }
    os << indentSpaces(indent) << "end\n";
    return;
  }
  for (const auto &a : e->args)
    emitExprSeqSideEffects(os, indent, a.get(), sctx);
  for (const auto &ca : e->callArgs)
    emitExprSeqSideEffects(os, indent, ca.expr.get(), sctx);

  if (e->kind == StructuredExpr::Kind::IncDec)
    emitIncDecSeqSideEffect(os, indent, *e, sctx);
  else if (e->kind == StructuredExpr::Kind::Call)
    emitCallSeqSideEffect(os, indent, *e, sctx);
}

void emitClockedSimTask(std::ostringstream &os, unsigned indent,
                        const StructuredStmt &st, const SeqEmitCtx &sctx) {
  if (sctx.env.opts.target != CompileTarget::Sim ||
      domainForClockOnly(st.clockSignal, sctx.env.syms) != sctx.dom) {
    return;
  }
  auto formatSysCall = [&](const char *sysTask) {
    std::string call = std::string(sysTask) + "(";
    if (st.hasFormat) {
      call += "\"" + escapeSVStringLiteral(st.formatStr) + "\"";
      for (const auto &arg : st.simArgs)
        call += ", " + formatPureExpr(*arg, sctx.env.syms);
    }
    call += ");";
    return call;
  };
  const std::string cmt = formatSourceLocComment(st.loc, sctx.env.opts);
  if (st.simTaskName == "display") {
    os << indentSpaces(indent) << formatSysCall("$display") << cmt << "\n";
  } else if (st.simTaskName == "write") {
    os << indentSpaces(indent) << formatSysCall("$write") << cmt << "\n";
  } else if (st.simTaskName == "finish") {
    if (st.hasFormat)
      os << indentSpaces(indent) << formatSysCall("$display") << cmt << "\n";
    os << indentSpaces(indent) << "$finish;"
       << (st.hasFormat ? std::string() : cmt) << "\n";
  } else if (st.simTaskName == "stop") {
    if (st.hasFormat)
      os << indentSpaces(indent) << formatSysCall("$display") << cmt << "\n";
    os << indentSpaces(indent) << "$stop;"
       << (st.hasFormat ? std::string() : cmt) << "\n";
  } else if (st.simTaskName == "monitor") {
    auto mit = sctx.env.stmtToMonitorIdx.find(&st);
    if (mit != sctx.env.stmtToMonitorIdx.end()) {
      const auto &ms = sctx.env.monitors[mit->second];
      std::string armId = formatDebugSVIdent(ms.armedRegSv);
      std::string initId = formatDebugSVIdent(ms.initRegSv);
      std::string curId = formatDebugSVIdent(ms.curWireSv);
      os << indentSpaces(indent) << "if (!" << armId << ") begin" << cmt
         << "\n"
         << indentSpaces(indent + 1U) << armId << " <= 1'b1;\n"
         << indentSpaces(indent + 1U) << initId << " <= " << curId << ";\n"
         << indentSpaces(indent + 1U) << ms.displayStmtText << "\n"
         << indentSpaces(indent) << "end\n";
    }
  }
}

void emitSeqStmtList(std::ostringstream &os, unsigned indent,
                     const std::vector<std::shared_ptr<StructuredStmt>> &list,
                     const SeqEmitCtx &sctx);

void emitSeqScopedStmtList(
    std::ostringstream &os, unsigned indent,
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const SeqEmitCtx &parentCtx) {
  std::unordered_set<std::string> branchSeen;
  SeqEmitCtx subCtx{parentCtx.env, parentCtx.dom, parentCtx.resetPositive,
                    parentCtx.activeFsm, &branchSeen};
  emitSeqStmtList(os, indent, list, subCtx);
}

void emitSeqIfChain(std::ostringstream &os, unsigned indent,
                    const StructuredStmt &st, bool isElseIf,
                    const SeqEmitCtx &sctx) {
  if (!isElseIf)
    emitExprSeqSideEffects(os, indent, st.cond.get(), sctx);
  std::string cText = st.cond ? formatPureBoolExpr(*st.cond, sctx.env.syms, false)
                              : std::string("1'b0");
  const bool hasThen =
      listHasEffectInDomain(st.thenBody, sctx.dom, sctx.activeFsm, sctx.env);
  const bool hasElse =
      listHasEffectInDomain(st.elseBody, sctx.dom, sctx.activeFsm, sctx.env);
  if (!hasThen && !hasElse)
    return;

  if (!isElseIf) {
    os << indentSpaces(indent) << "if (" << cText << ") begin"
       << formatSourceLocComment(st.loc, sctx.env.opts) << "\n";
  } else {
    os << indentSpaces(indent) << "end else if (" << cText << ") begin"
       << formatSourceLocComment(st.loc, sctx.env.opts) << "\n";
  }
  if (hasThen)
    emitSeqScopedStmtList(os, indent + 1U, st.thenBody, sctx);
  if (!hasElse) {
    os << indentSpaces(indent) << "end\n";
    return;
  }
  if (st.elseBody.size() == 1U && st.elseBody[0] &&
      st.elseBody[0]->kind == StructuredStmt::Kind::IfStmt &&
      !exprHasEffectInDomain(st.elseBody[0]->cond.get(), sctx.dom,
                             sctx.activeFsm, sctx.env)) {
    emitSeqIfChain(os, indent, *st.elseBody[0], true, sctx);
    return;
  }
  os << indentSpaces(indent) << "end else begin\n";
  emitSeqScopedStmtList(os, indent + 1U, st.elseBody, sctx);
  os << indentSpaces(indent) << "end\n";
}

void emitSeqAnyBranches(std::ostringstream &os, unsigned indent,
                        const StructuredStmt &st,
                        const std::vector<std::string> &condTexts,
                        const SeqEmitCtx &sctx) {
  for (size_t i = 0; i < st.branches.size(); ++i) {
    if (!listHasEffectInDomain(st.branches[i].body, sctx.dom, sctx.activeFsm,
                               sctx.env)) {
      continue;
    }
    os << indentSpaces(indent) << "if (" << condTexts[i] << ") begin"
       << formatSourceLocComment(st.branches[i].loc, sctx.env.opts) << "\n";
    emitSeqScopedStmtList(os, indent + 1U, st.branches[i].body, sctx);
    os << indentSpaces(indent) << "end\n";
  }
  if (st.hasElse && !condTexts.empty() &&
      listHasEffectInDomain(st.elseBody, sctx.dom, sctx.activeFsm, sctx.env)) {
    std::string anyTrue = "(" + condTexts.front() + ")";
    for (size_t i = 1U; i < condTexts.size(); ++i)
      anyTrue += " || (" + condTexts[i] + ")";
    os << indentSpaces(indent) << "if (!(" << anyTrue << ")) begin"
       << formatSourceLocComment(st.loc, sctx.env.opts) << "\n";
    emitSeqScopedStmtList(os, indent + 1U, st.elseBody, sctx);
    os << indentSpaces(indent) << "end\n";
  }
}

void emitSeqAltOrAnyStmt(std::ostringstream &os, unsigned indent,
                         const StructuredStmt &st, const SeqEmitCtx &sctx) {
  for (const auto &br : st.branches)
    emitExprSeqSideEffects(os, indent, br.cond.get(), sctx);

  std::vector<std::string> condTexts;
  condTexts.reserve(st.branches.size());
  for (const auto &br : st.branches) {
    condTexts.push_back(br.cond ? formatPureBoolExpr(*br.cond, sctx.env.syms, true)
                                : std::string("1'b0"));
  }

  const bool anyBody =
      listHasEffectInDomain(st.elseBody, sctx.dom, sctx.activeFsm, sctx.env) ||
      std::any_of(st.branches.begin(), st.branches.end(), [&](const auto &br) {
        return listHasEffectInDomain(br.body, sctx.dom, sctx.activeFsm,
                                     sctx.env);
      });
  if (!anyBody)
    return;

  if (st.kind != StructuredStmt::Kind::AltStmt) {
    emitSeqAnyBranches(os, indent, st, condTexts, sctx);
    return;
  }

  for (size_t i = 0; i < st.branches.size(); ++i) {
    os << indentSpaces(indent) << (i == 0U ? "if (" : "end else if (")
       << condTexts[i] << ") begin"
       << formatSourceLocComment(st.branches[i].loc, sctx.env.opts) << "\n";
    emitSeqScopedStmtList(os, indent + 1U, st.branches[i].body, sctx);
  }
  if (st.hasElse &&
      listHasEffectInDomain(st.elseBody, sctx.dom, sctx.activeFsm, sctx.env)) {
    os << indentSpaces(indent) << "end else begin"
       << formatSourceLocComment(st.loc, sctx.env.opts) << "\n";
    emitSeqScopedStmtList(os, indent + 1U, st.elseBody, sctx);
  }
  if (!st.branches.empty())
    os << indentSpaces(indent) << "end\n";
}

void emitSeqRegAssignBody(std::ostringstream &os, unsigned indent,
                          const StructuredStmt &st, const SeqEmitCtx &sctx) {
  if (!st.isUnpack || sctx.env.seqUnpackTmpSv.empty()) {
    emitRegTargetNonBlockingWrite(
        os, indent,
        {st.target, formatPureExpr(*st.rhs, sctx.env.syms), st.rhs->width,
         st.loc},
        sctx);
    return;
  }
  unsigned totalW = 0U;
  for (const auto &ut : st.unpackTargets)
    totalW += std::max(1U, ut.width);
  std::string tmpId = formatDebugSVIdent(sctx.env.seqUnpackTmpSv);
  std::string rhsVal = castExprToWidth(formatPureExpr(*st.rhs, sctx.env.syms),
                                       st.rhs->width, totalW);
  os << indentSpaces(indent) << tmpId << " = "
     << castExprToWidth(rhsVal, totalW, sctx.env.stats.maxUnpackWidthSeq) << ";"
     << formatSourceLocComment(st.loc, sctx.env.opts) << "\n";
  unsigned curMsb = totalW;
  for (const auto &ut : st.unpackTargets) {
    unsigned uw = std::max(1U, ut.width);
    unsigned hi = curMsb - 1U;
    unsigned lo = curMsb - uw;
    curMsb -= uw;
    std::string part =
        (sctx.env.stats.maxUnpackWidthSeq <= 1U)
            ? tmpId
            : (tmpId + "[" + std::to_string(hi) + ":" + std::to_string(lo) +
               "]");
    emitRegTargetNonBlockingWrite(os, indent, {ut, part, uw, ut.loc}, sctx);
  }
}

void emitSeqSingleStmt(std::ostringstream &os, unsigned indent,
                       const StructuredStmt &st, const SeqEmitCtx &sctx) {
  if (!stmtHasEffectInDomain(&st, sctx.dom, sctx.activeFsm, sctx.env))
    return;
  if (st.kind == StructuredStmt::Kind::IfStmt) {
    emitSeqIfChain(os, indent, st, false, sctx);
    return;
  }
  if (st.kind == StructuredStmt::Kind::AltStmt ||
      st.kind == StructuredStmt::Kind::AnyStmt) {
    emitSeqAltOrAnyStmt(os, indent, st, sctx);
    return;
  }
  if (st.kind == StructuredStmt::Kind::BlockStmt) {
    emitSeqStmtList(os, indent, st.stmts, sctx);
    return;
  }

  emitExprSeqSideEffects(os, indent, st.target.indexExpr.get(), sctx);
  emitExprSeqSideEffects(os, indent, st.rhs.get(), sctx);
  for (const auto &sa : st.simArgs)
    emitExprSeqSideEffects(os, indent, sa.get(), sctx);

  if (st.kind == StructuredStmt::Kind::RegAssign && st.rhs) {
    emitSeqRegAssignBody(os, indent, st, sctx);
    return;
  }
  if (st.kind == StructuredStmt::Kind::GotoStmt && !st.isSeqLabel &&
      domainForFsm(sctx.env.syms) == sctx.dom) {
    std::string fsm = st.fsmName.empty() ? sctx.activeFsm : st.fsmName;
    emitFsmTransitionUpdate(os, indent, fsm, st.targetName, st.loc, sctx);
    return;
  }
  if (st.kind == StructuredStmt::Kind::InvokeStmt) {
    StructuredExpr fakeCall;
    fakeCall.kind = StructuredExpr::Kind::Call;
    fakeCall.callKind = invokeKindToCallKind(st.invokeKind);
    fakeCall.instanceName = st.instanceName;
    fakeCall.name = st.calleeName;
    fakeCall.callArgs = st.callArgs;
    fakeCall.loc = st.loc;
    emitExprSeqSideEffects(os, indent, &fakeCall, sctx);
    return;
  }
  if (st.kind == StructuredStmt::Kind::SimTaskStmt)
    emitClockedSimTask(os, indent, st, sctx);
}

void emitSeqStmtList(std::ostringstream &os, unsigned indent,
                     const std::vector<std::shared_ptr<StructuredStmt>> &list,
                     const SeqEmitCtx &sctx) {
  size_t i = 0;
  while (i < list.size()) {
    const auto &st = list[i];
    if (!st) {
      ++i;
      continue;
    }
    if (st->kind == StructuredStmt::Kind::StateBlockStmt) {
      const std::string fsm = st->fsmName;
      SeqEmitCtx armCtx{sctx.env, sctx.dom, sctx.resetPositive, fsm};
      emitInlineStateCaseGroup(
          {os, indent, sctx.env}, list, i,
          [&](const StructuredStmt &arm) {
            return listHasEffectInDomain(arm.stmts, sctx.dom, fsm, sctx.env);
          },
          [&](const StructuredStmt &arm) {
            emitSeqScopedStmtList(os, indent + 2U, arm.stmts, armCtx);
          });
      continue;
    }
    emitSeqSingleStmt(os, indent, *st, sctx);
    ++i;
  }
}

void emitSingleSeqFFUpdate(std::ostringstream &os, unsigned indent,
                           const SeqFFSpec &ff, const SeqDomainSpec &dom,
                           const BehaviorEmitEnv &env) {
  const auto &info = env.syms.bySv.at(ff.svIdent);
  if (domainForSymInfo(info, env.syms) != dom)
    return;
  std::string ffId = formatDebugSVIdent(ff.svIdent);
  if (!ff.directWriteEnExpr.empty()) {
    os << indentSpaces(indent) << "if (" << ff.directWriteEnExpr << ") begin"
       << formatSourceLocComment(ff.loc, env.opts) << "\n"
       << indentSpaces(indent + 1U) << ffId << " <= " << ff.directNextExpr
       << ";\n"
       << indentSpaces(indent) << "end\n";
    return;
  }
  if (!ff.directNextExpr.empty()) {
    os << indentSpaces(indent) << ffId << " <= " << ff.width << "'("
       << ff.directNextExpr << ");" << formatSourceLocComment(ff.loc, env.opts)
       << "\n";
    return;
  }
  std::string normNext = "1'b0";
  if (!ff.nextTermExprs.empty()) {
    normNext = "(" + ff.nextTermExprs.front() + ")";
    for (size_t i = 1U; i < ff.nextTermExprs.size(); ++i)
      normNext.append(" | (").append(ff.nextTermExprs[i]).push_back(')');
  }
  if (ff.isProcOwned && env.seqBundle.procs.count(ff.ownerProcLogical) > 0) {
    const auto &pr = env.seqBundle.procs.at(ff.ownerProcLogical);
    std::string actId = formatDebugSVIdent(pr.activeRegSv);
    std::string finId = formatDebugSVIdent(pr.finishWireSv);
    std::string stId = formatDebugSVIdent(pr.startWireSv);
    std::string adv = "(";
    adv.append(actId)
        .append(" & ~")
        .append(finId)
        .append(" & (")
        .append(normNext)
        .append("))");
    std::string nxt = adv;
    if (ff.isProcEntryStep) {
      nxt = "(";
      nxt.append(stId).append(" | ").append(adv).push_back(')');
    }
    os << indentSpaces(indent) << ffId << " <= 1'(" << nxt << ");"
       << formatSourceLocComment(ff.loc, env.opts) << "\n";
    return;
  }
  os << indentSpaces(indent) << ffId << " <= 1'(" << normNext << ");"
     << formatSourceLocComment(ff.loc, env.opts) << "\n";
}

void emitProcAndSeqFFUpdatesForDomain(std::ostringstream &os, unsigned indent,
                                      const SeqDomainSpec &dom,
                                      const BehaviorEmitEnv &env) {
  for (const auto &cp : env.mod.controlPorts) {
    if (cp.kind != StructuredControlPort::Kind::ProcName)
      continue;
    auto pit = env.seqBundle.procs.find(cp.name);
    if (pit == env.seqBundle.procs.end())
      continue;
    const auto &info = env.syms.bySv.at(pit->second.activeRegSv);
    if (domainForSymInfo(info, env.syms) != dom)
      continue;
    std::string actId = formatDebugSVIdent(pit->second.activeRegSv);
    std::string stId = formatDebugSVIdent(pit->second.startWireSv);
    std::string finId = formatDebugSVIdent(pit->second.finishWireSv);
    os << indentSpaces(indent) << "if (" << stId << ") begin"
       << formatSourceLocComment(cp.loc, env.opts) << "\n"
       << indentSpaces(indent + 1U) << actId << " <= 1'b1;\n"
       << indentSpaces(indent) << "end else if (" << finId << ") begin\n"
       << indentSpaces(indent + 1U) << actId << " <= 1'b0;\n"
       << indentSpaces(indent) << "end\n";
  }

  for (const auto &ff : env.seqBundle.seqFFs)
    emitSingleSeqFFUpdate(os, indent, ff, dom, env);

  if (env.seqBundle.hasSimInitWarmup &&
      domainForClockOnly(env.seqBundle.initClockLogical, env.syms) == dom) {
    std::string p0 = formatDebugSVIdent(env.seqBundle.initPre0Sv);
    std::string p1 = formatDebugSVIdent(env.seqBundle.initPre1Sv);
    std::string s0 = formatDebugSVIdent(env.seqBundle.initS0Sv);
    os << indentSpaces(indent) << p0 << " <= 1'b1;\n"
       << indentSpaces(indent) << p1 << " <= " << p0 << ";\n"
       << indentSpaces(indent) << s0 << " <= (" << p0 << " & ~" << p1
       << ");\n";
  }

  const SeqDomainSpec defClkOnly =
      domainForClockOnly(env.syms.defaultClockLogical, env.syms);
  if (!env.syms.simTimeRegSv.empty() && defClkOnly == dom) {
    std::string tId = formatDebugSVIdent(env.syms.simTimeRegSv);
    os << indentSpaces(indent) << tId << " <= 64'(" << tId << " + 64'd1);\n";
  }
  if (!env.syms.simRandRegSv.empty() && defClkOnly == dom) {
    std::string rId = formatDebugSVIdent(env.syms.simRandRegSv);
    os << indentSpaces(indent) << rId << " <= 32'(" << rId
       << " * 32'd1664525 + 32'd1013904223);\n";
  }
}

struct DomainConflictItems {
  std::vector<std::string> regKeys;
  std::vector<std::string> fsmNames;
  std::vector<std::string> memSvs;
};

std::string stripRegKeySuffix(const std::string &regKey) {
  size_t p = regKey.find_first_of("[.");
  return (p == std::string::npos) ? regKey : regKey.substr(0, p);
}

DomainConflictItems collectDomainConflictItems(const SeqDomainSpec &dom,
                                               const BehaviorEmitEnv &env) {
  DomainConflictItems items;
  for (const auto &s : env.plan.signals) {
    auto it = env.syms.bySv.find(s.svIdent);
    if (it == env.syms.bySv.end())
      continue;
    if (it->second.isReg && domainForSymInfo(it->second, env.syms) == dom) {
      for (const auto &[regKey, wcnt] : env.regWcntSv) {
        (void)wcnt;
        if (stripRegKeySuffix(regKey) == s.svIdent)
          items.regKeys.push_back(regKey);
      }
      std::sort(items.regKeys.begin(), items.regKeys.end());
      items.regKeys.erase(
          std::unique(items.regKeys.begin(), items.regKeys.end()),
          items.regKeys.end());
    }
    if (it->second.isMem &&
        domainForClockOnly(it->second.clockLogical, env.syms) == dom &&
        env.memHazardLocals.count(s.svIdent) > 0) {
      items.memSvs.push_back(s.svIdent);
    }
  }
  if (domainForFsm(env.syms) == dom) {
    for (const auto &fsm : env.plan.fsms) {
      if (env.fsmConflictLocals.count(fsm.fsmName) > 0)
        items.fsmNames.push_back(fsm.fsmName);
    }
  }
  return items;
}

void emitDomainConflictLocalsAndInit(std::ostringstream &os, unsigned indent,
                                     const DomainConflictItems &items,
                                     bool needsSeqUnpack,
                                     const BehaviorEmitEnv &env) {
  if (needsSeqUnpack && !env.seqUnpackTmpSv.empty()) {
    os << indentSpaces(indent)
       << formatPackedLogicType("logic", false, env.stats.maxUnpackWidthSeq)
       << " " << formatDebugSVIdent(env.seqUnpackTmpSv) << ";\n";
  }
  for (const auto &rk : items.regKeys) {
    os << indentSpaces(indent) << "int "
       << formatDebugSVIdent(env.regWcntSv.at(rk)) << ";\n";
  }
  for (const auto &fn : items.fsmNames) {
    const auto &fsm = env.syms.fsmsByName.at(fn);
    const auto &locs = env.fsmConflictLocals.at(fn);
    os << indentSpaces(indent) << "int " << formatDebugSVIdent(locs.first)
       << ";\n"
       << indentSpaces(indent) << formatDebugSVIdent(fsm.enumTypeIdent) << " "
       << formatDebugSVIdent(locs.second) << ";\n";
  }
  for (const auto &mSv : items.memSvs) {
    const auto &locs = env.memHazardLocals.at(mSv);
    const unsigned sites = std::max(2U, env.stats.memTotalSites.at(mSv));
    const unsigned cmpW = std::max(32U, env.stats.memMaxAddrWidth.at(mSv));
    os << indentSpaces(indent) << "int " << formatDebugSVIdent(locs.first)
       << ";\n"
       << indentSpaces(indent) << formatPackedLogicType("logic", false, cmpW)
       << " " << formatDebugSVIdent(locs.second) << " [0:" << (sites - 1U)
       << "];\n"
       << indentSpaces(indent) << "int " << formatDebugSVIdent(locs.first)
       << "_i;\n"
       << indentSpaces(indent) << "int " << formatDebugSVIdent(locs.first)
       << "_j;\n"
       << indentSpaces(indent) << "logic " << formatDebugSVIdent(locs.first)
       << "_haz;\n";
  }

  for (const auto &rk : items.regKeys) {
    os << indentSpaces(indent) << formatDebugSVIdent(env.regWcntSv.at(rk))
       << " = 0;\n";
  }
  for (const auto &fn : items.fsmNames) {
    const auto &fsm = env.syms.fsmsByName.at(fn);
    const auto &locs = env.fsmConflictLocals.at(fn);
    os << indentSpaces(indent) << formatDebugSVIdent(locs.first) << " = 0;\n"
       << indentSpaces(indent) << formatDebugSVIdent(locs.second) << " = "
       << formatDebugSVIdent(fsm.stateVarIdent) << ";\n";
  }
  for (const auto &mSv : items.memSvs) {
    const auto &locs = env.memHazardLocals.at(mSv);
    std::string cntId = formatDebugSVIdent(locs.first);
    std::string arrId = formatDebugSVIdent(locs.second);
    const unsigned sites = std::max(2U, env.stats.memTotalSites.at(mSv));
    os << indentSpaces(indent) << cntId << " = 0;\n"
       << indentSpaces(indent) << cntId << "_haz = 1'b0;\n";
    for (unsigned k = 0; k < sites; ++k)
      os << indentSpaces(indent) << arrId << "[" << k << "] = '0;\n";
  }
}

void emitDomainConflictGuards(std::ostringstream &os, unsigned indent,
                              const DomainConflictItems &items,
                              const BehaviorEmitEnv &env) {
  for (const auto &rk : items.regKeys) {
    std::string baseSv = stripRegKeySuffix(rk);
    const auto &info = env.syms.bySv.at(baseSv);
    std::string lhsText = formatDebugSVIdent(baseSv);
    if (rk.size() > baseSv.size()) {
      std::string suffix = rk.substr(baseSv.size());
      if (!suffix.empty() && suffix[0] == '.') {
        lhsText += "." + formatDebugSVIdent(suffix.substr(1U));
      } else {
        size_t dotPos = suffix.find('.');
        if (dotPos == std::string::npos) {
          lhsText += suffix;
        } else {
          lhsText += suffix.substr(0, dotPos) + "." +
                     formatDebugSVIdent(suffix.substr(dotPos + 1U));
        }
      }
    }
    std::string xVal = "'x";
    std::string dispLabel = info.logicalName;
    if (rk.size() > baseSv.size())
      dispLabel += rk.substr(baseSv.size());

    os << indentSpaces(indent) << "if ("
       << formatDebugSVIdent(env.regWcntSv.at(rk)) << " > 1) begin\n";
    if (env.opts.target == CompileTarget::Sim) {
      os << indentSpaces(indent + 1U)
         << "$warning(\"NSX runtime warning [NSX-3.2-018]: simultaneous writes "
            "to register '"
         << escapeSVStringLiteral(dispLabel) << "'\");\n";
    }
    os << indentSpaces(indent + 1U) << lhsText << " <= " << xVal << ";\n"
       << indentSpaces(indent) << "end\n";
  }

  for (const auto &fn : items.fsmNames) {
    const auto &fsm = env.syms.fsmsByName.at(fn);
    const auto &locs = env.fsmConflictLocals.at(fn);
    os << indentSpaces(indent) << "if (" << formatDebugSVIdent(locs.first)
       << " > 1) begin\n";
    if (env.opts.target == CompileTarget::Sim) {
      os << indentSpaces(indent + 1U)
         << "$warning(\"NSX runtime warning [NSX-4.3-015]: simultaneous "
            "transitions to distinct states in FSM '"
         << escapeSVStringLiteral(fsm.fsmName) << "'\");\n";
    }
    os << indentSpaces(indent + 1U) << formatDebugSVIdent(fsm.stateVarIdent)
       << " <= " << formatDebugSVIdent(fsm.enumTypeIdent) << "'('x);\n"
       << indentSpaces(indent) << "end\n";
  }

  for (const auto &mSv : items.memSvs) {
    const auto &info = env.syms.bySv.at(mSv);
    const auto &locs = env.memHazardLocals.at(mSv);
    const unsigned sites = std::max(2U, env.stats.memTotalSites.at(mSv));
    std::string cntId = formatDebugSVIdent(locs.first);
    std::string arrId = formatDebugSVIdent(locs.second);
    std::string iId = cntId + "_i";
    std::string jId = cntId + "_j";
    std::string hId = cntId + "_haz";
    os << indentSpaces(indent) << "if (" << cntId << " > 1) begin\n"
       << indentSpaces(indent + 1U) << "for (" << iId << " = 0; " << iId
       << " < " << sites << "; " << iId << " = " << iId << " + 1) begin\n"
       << indentSpaces(indent + 2U) << "for (" << jId << " = " << iId
       << " + 1; " << jId << " < " << sites << "; " << jId << " = " << jId
       << " + 1) begin\n"
       << indentSpaces(indent + 3U) << "if ((" << iId << " < " << cntId
       << ") && (" << jId << " < " << cntId << ") && (" << arrId << "[" << iId
       << "] == " << arrId << "[" << jId << "])) begin\n"
       << indentSpaces(indent + 4U) << hId << " = 1'b1;\n"
       << indentSpaces(indent + 3U) << "end\n"
       << indentSpaces(indent + 2U) << "end\n"
       << indentSpaces(indent + 1U) << "end\n"
       << indentSpaces(indent + 1U) << "if (" << hId << ") begin\n"
       << indentSpaces(indent + 2U)
       << "$error(\"NSX runtime error [NSX-5.3-032]: memory write hazard on '"
       << escapeSVStringLiteral(info.logicalName) << "'\");\n"
       << indentSpaces(indent + 2U) << "$fatal(1);\n"
       << indentSpaces(indent + 1U) << "end\n"
       << indentSpaces(indent) << "end\n";
  }
}

void emitResetAssignmentsForDomain(std::ostringstream &os, unsigned indent,
                                   const SeqDomainSpec &dom,
                                   const BehaviorEmitEnv &env) {
  if (domainForFsm(env.syms) == dom) {
    for (const auto &fsm : env.plan.fsms) {
      os << indentSpaces(indent) << formatDebugSVIdent(fsm.stateVarIdent)
         << " <= " << formatDebugSVIdent(fsm.initialStateIdent) << ";\n";
    }
  }
  for (const auto &s : env.plan.signals) {
    auto it = env.syms.bySv.find(s.svIdent);
    if (it == env.syms.bySv.end())
      continue;
    const auto &info = it->second;
    if (!info.isReg || domainForSymInfo(info, env.syms) != dom)
      continue;
    std::string id = formatDebugSVIdent(info.svIdent);
    std::string val =
        info.initLiteral.empty() ? std::string("'0") : info.initLiteral;
    if (info.depth > 0U) {
      for (unsigned k = 0; k < info.depth; ++k)
        os << indentSpaces(indent) << id << "[" << k << "] <= " << val << ";\n";
    } else {
      os << indentSpaces(indent) << id << " <= " << val << ";\n";
    }
  }
  for (const auto &ff : env.seqBundle.seqFFs) {
    const auto &info = env.syms.bySv.at(ff.svIdent);
    if (domainForSymInfo(info, env.syms) == dom) {
      os << indentSpaces(indent) << formatDebugSVIdent(ff.svIdent) << " <= "
         << ff.width << "'h0;\n";
    }
  }
}

void emitTopStateBlocksForDomain(std::ostringstream &os, unsigned indent,
                                 const SeqDomainSpec &dom, bool resetPositive,
                                 const BehaviorEmitEnv &env) {
  std::unordered_map<std::string, std::vector<const StructuredStateBlock *>>
      topSbByFsm;
  std::vector<std::string> fsmOrder;
  for (const auto &sb : env.regions.stateBlocks) {
    if (!listHasEffectInDomain(sb.body, dom, sb.fsmName, env))
      continue;
    if (topSbByFsm.count(sb.fsmName) == 0)
      fsmOrder.push_back(sb.fsmName);
    topSbByFsm[sb.fsmName].push_back(&sb);
  }
  for (const auto &fn : fsmOrder) {
    auto fit = env.syms.fsmsByName.find(fn);
    if (fit == env.syms.fsmsByName.end())
      continue;
    os << indentSpaces(indent) << "case ("
       << formatDebugSVIdent(fit->second.stateVarIdent) << ")"
       << formatSourceLocComment(topSbByFsm[fn].front()->loc, env.opts) << "\n";
    SeqEmitCtx sbCtx{env, dom, resetPositive, fn};
    for (const auto *sb : topSbByFsm[fn]) {
      auto sit = fit->second.logicalToSvState.find(sb->stateName);
      std::string stSv = (sit != fit->second.logicalToSvState.end())
                             ? sit->second
                             : sb->stateName;
      os << indentSpaces(indent + 1U) << formatDebugSVIdent(stSv) << ": begin"
         << formatSourceLocComment(sb->loc, env.opts) << "\n";
      emitSeqScopedStmtList(os, indent + 2U, sb->body, sbCtx);
      os << indentSpaces(indent + 1U) << "end\n";
    }
    os << indentSpaces(indent + 1U) << "default: begin\n"
       << indentSpaces(indent + 1U) << "end\n"
       << indentSpaces(indent) << "endcase\n";
  }
}

void emitDomainActiveBody(std::ostringstream &os, unsigned indent,
                          const SeqDomainSpec &dom, bool resetPositive,
                          const BehaviorEmitEnv &env) {
  DomainConflictItems cItems = collectDomainConflictItems(dom, env);
  emitDomainConflictLocalsAndInit(os, indent, cItems,
                                  env.stats.maxUnpackWidthSeq > 0U, env);

  SeqEmitCtx baseCtx{env, dom, resetPositive, {}, nullptr};
  emitSeqScopedStmtList(os, indent, env.regions.topStmts, baseCtx);
  emitTopStateBlocksForDomain(os, indent, dom, resetPositive, env);

  for (const auto &pd : env.regions.procDefs) {
    if (!listHasEffectInDomain(pd.body, dom, {}, env))
      continue;
    auto pit = env.seqBundle.procs.find(pd.name);
    std::string pCond = (pit != env.seqBundle.procs.end())
                            ? formatDebugSVIdent(pit->second.activeRegSv)
                            : formatDebugSVIdent(pd.name);
    os << indentSpaces(indent) << "if (" << pCond << ") begin"
       << formatSourceLocComment(pd.loc, env.opts) << "\n";
    emitSeqScopedStmtList(os, indent + 1U, pd.body, baseCtx);
    os << indentSpaces(indent) << "end\n";
  }

  for (const auto &fd : env.regions.funcDefs) {
    if (!listHasEffectInDomain(fd.body, dom, {}, env))
      continue;
    std::string fnCond;
    if (fd.kind == StructuredFuncDef::Kind::ChildFuncOut) {
      fnCond = formatDebugSVIdent(
          resolveChildNetSv(env.syms, fd.instanceName, fd.name));
    } else {
      auto enIt = env.syms.controlEnableSv.find(fd.name);
      fnCond = formatDebugSVIdent(
          enIt != env.syms.controlEnableSv.end() ? enIt->second : fd.name);
    }
    os << indentSpaces(indent) << "if (" << fnCond << ") begin"
       << formatSourceLocComment(fd.loc, env.opts) << "\n";
    emitSeqScopedStmtList(os, indent + 1U, fd.body, baseCtx);
    os << indentSpaces(indent) << "end\n";
  }

  emitProcAndSeqFFUpdatesForDomain(os, indent, dom, env);
  emitDomainConflictGuards(os, indent, cItems, env);
}

void pushUniqueDomain(std::vector<SeqDomainSpec> &domains,
                      const SeqDomainSpec &d) {
  if (d.clkSv.empty())
    return;
  if (std::find(domains.begin(), domains.end(), d) == domains.end())
    domains.push_back(d);
}

void collectStmtSimTaskDomains(const StructuredStmt *st,
                               const BehaviorEmitEnv &env,
                               std::vector<SeqDomainSpec> &domains) {
  if (st == nullptr)
    return;
  if (st->kind == StructuredStmt::Kind::SimTaskStmt &&
      env.opts.target == CompileTarget::Sim) {
    pushUniqueDomain(domains, domainForClockOnly(st->clockSignal, env.syms));
  }
  for (const auto &s : st->thenBody)
    collectStmtSimTaskDomains(s.get(), env, domains);
  for (const auto &s : st->elseBody)
    collectStmtSimTaskDomains(s.get(), env, domains);
  for (const auto &br : st->branches) {
    for (const auto &s : br.body)
      collectStmtSimTaskDomains(s.get(), env, domains);
  }
  for (const auto &s : st->stmts)
    collectStmtSimTaskDomains(s.get(), env, domains);
}

std::vector<SeqDomainSpec> collectActiveSeqDomains(const BehaviorEmitEnv &env) {
  std::vector<SeqDomainSpec> domains;
  if (!env.plan.fsms.empty())
    pushUniqueDomain(domains, domainForFsm(env.syms));
  for (const auto &s : env.plan.signals) {
    auto it = env.syms.bySv.find(s.svIdent);
    if (it == env.syms.bySv.end())
      continue;
    if (it->second.isReg)
      pushUniqueDomain(domains, domainForSymInfo(it->second, env.syms));
    else if (it->second.isMem)
      pushUniqueDomain(domains,
                       domainForClockOnly(it->second.clockLogical, env.syms));
  }
  for (const auto &ff : env.seqBundle.seqFFs) {
    pushUniqueDomain(domains,
                     domainForSymInfo(env.syms.bySv.at(ff.svIdent), env.syms));
  }
  if (env.seqBundle.hasSimInitWarmup) {
    pushUniqueDomain(
        domains, domainForClockOnly(env.seqBundle.initClockLogical, env.syms));
  }
  if (!env.syms.simTimeRegSv.empty() || !env.syms.simRandRegSv.empty()) {
    pushUniqueDomain(domains,
                     domainForClockOnly(env.syms.defaultClockLogical, env.syms));
  }

  for (const auto &s : env.regions.topStmts)
    collectStmtSimTaskDomains(s.get(), env, domains);
  for (const auto &fd : env.regions.funcDefs) {
    for (const auto &s : fd.body)
      collectStmtSimTaskDomains(s.get(), env, domains);
  }
  for (const auto &pd : env.regions.procDefs) {
    for (const auto &s : pd.body)
      collectStmtSimTaskDomains(s.get(), env, domains);
  }
  for (const auto &sb : env.regions.stateBlocks) {
    for (const auto &s : sb.body)
      collectStmtSimTaskDomains(s.get(), env, domains);
  }
  return domains;
}

bool domainHasAnyAction(const SeqDomainSpec &dom, const BehaviorEmitEnv &env) {
  if (dom.hasReset)
    return true;
  if (listHasEffectInDomain(env.regions.topStmts, dom, {}, env))
    return true;
  for (const auto &sb : env.regions.stateBlocks) {
    if (listHasEffectInDomain(sb.body, dom, sb.fsmName, env))
      return true;
  }
  for (const auto &pd : env.regions.procDefs) {
    if (listHasEffectInDomain(pd.body, dom, {}, env))
      return true;
  }
  for (const auto &fd : env.regions.funcDefs) {
    if (listHasEffectInDomain(fd.body, dom, {}, env))
      return true;
  }
  if (env.seqBundle.hasSimInitWarmup &&
      domainForClockOnly(env.seqBundle.initClockLogical, env.syms) == dom) {
    return true;
  }
  const SeqDomainSpec defClk =
      domainForClockOnly(env.syms.defaultClockLogical, env.syms);
  if ((!env.syms.simTimeRegSv.empty() || !env.syms.simRandRegSv.empty()) &&
      defClk == dom) {
    return true;
  }
  for (const auto &[pName, pPlan] : env.seqBundle.procs) {
    (void)pName;
    if (domainForSymInfo(env.syms.bySv.at(pPlan.activeRegSv), env.syms) == dom)
      return true;
  }
  return std::any_of(
      env.seqBundle.seqFFs.begin(), env.seqBundle.seqFFs.end(),
      [&](const auto &ff) {
        return domainForSymInfo(env.syms.bySv.at(ff.svIdent), env.syms) == dom;
      });
}

void writeAlwaysFFAndMonitors(std::ostringstream &os,
                              const BehaviorEmitEnv &env) {
  const bool clkPos = resolveClockPositive(env.mod, env.opts);
  const bool rstPos = resolveResetPositive(env.mod, env.opts);
  const ResetMode rstMode = resolveResetMode(env.mod, env.opts);
  const char *clkEdgeKw = clkPos ? "posedge" : "negedge";
  const char *rstEdgeKw = rstPos ? "posedge" : "negedge";

  for (const auto &dom : collectActiveSeqDomains(env)) {
    if (!domainHasAnyAction(dom, env))
      continue;
    os << "  always_ff @(" << clkEdgeKw << " " << formatDebugSVIdent(dom.clkSv);
    if (dom.hasReset && rstMode == ResetMode::Async)
      os << " or " << rstEdgeKw << " " << formatDebugSVIdent(dom.rstSv);
    os << ") begin\n";

    if (dom.hasReset) {
      std::string rstCond = rstPos ? formatDebugSVIdent(dom.rstSv)
                                   : ("!" + formatDebugSVIdent(dom.rstSv));
      os << "    if (" << rstCond << ") begin\n";
      emitResetAssignmentsForDomain(os, 3U, dom, env);
      os << "    end else begin\n";
      emitDomainActiveBody(os, 3U, dom, rstPos, env);
      os << "    end\n";
    } else {
      emitDomainActiveBody(os, 2U, dom, rstPos, env);
    }
    os << "  end\n";
  }

  for (const auto &ms : env.monitors) {
    std::string armId = formatDebugSVIdent(ms.armedRegSv);
    std::string seedId = formatDebugSVIdent(ms.seededRegSv);
    std::string initId = formatDebugSVIdent(ms.initRegSv);
    std::string prevId = formatDebugSVIdent(ms.prevRegSv);
    std::string curId = formatDebugSVIdent(ms.curWireSv);
    os << "  always @(" << armId << " or " << curId << ") begin\n"
       << "    if (" << armId << ") begin\n"
       << "      if (!" << seedId << ") begin\n"
       << "        " << seedId << " = 1'b1;\n"
       << "        " << prevId << " = " << initId << ";\n"
       << "      end\n"
       << "      if (" << curId << " !== " << prevId << ") begin\n"
       << "        " << prevId << " = " << curId << ";\n"
       << "        " << ms.displayStmtText << "\n"
       << "      end\n"
       << "    end\n"
       << "  end\n";
  }
}

} // namespace

void writeModuleBehavioral(std::ostringstream &os, const StructuredModule &mod,
                           const ResolvedModulePlan &plan,
                           const StructRegistry &structs,
                           const DebugSVOptions &opts) {
  const bool emitVis = opts.emitVisibilityAttrs && !mod.isExternal;
  writeModuleOpenHeader(os, mod, plan, emitVis);
  if (mod.isExternal) {
    writeModuleCloseFooter(os, plan);
    return;
  }

  std::unordered_set<std::string> usedIdents = plan.usedIdents;
  BehaviorEmitEnv env{mod, plan, structs, opts, {}, {}, {}, {}, {},
                      {},  {},   {},      {},   {}, {}, {}, {}, {}};
  prepareBehaviorEmitEnv(usedIdents, env);

  writeFsmDeclarations(os, plan.fsms, opts.emitInitComments, emitVis);
  if (!env.syms.unconnectedClockWireSv.empty()) {
    os << "  wire " << formatDebugSVIdent(env.syms.unconnectedClockWireSv)
       << " = 1'b0;\n";
  }
  for (const auto &s : plan.signals)
    os << formatSignalDeclLine(s, opts.emitInitComments, emitVis) << "\n";
  for (const auto &es : env.seqBundle.extraSignals)
    os << formatSignalDeclLine(es, false, emitVis) << "\n";
  for (const auto &net : plan.interconnectNets)
    os << formatSignalDeclLine(net, false, emitVis) << "\n";
  writeChildInstances(os, plan.instances, opts.emitExternalStubs);

  writeInitialBlockIfNeeded(os, env);
  writeContinuousAssignsAndAlwaysComb(os, usedIdents, env);
  writeAlwaysFFAndMonitors(os, env);
  writeModuleCloseFooter(os, plan);
}

} // namespace nsx::fe::debug_sv_detail
