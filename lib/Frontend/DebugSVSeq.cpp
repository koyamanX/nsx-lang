// SPDX-License-Identifier: Apache-2.0
#include "DebugSVInternal.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/DebugSVGen.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::debug_sv_detail {

namespace {

std::string joinParenOr(const std::vector<std::string> &terms) {
  if (terms.empty())
    return "1'b0";
  if (terms.size() == 1U)
    return terms.front();
  std::string out = "(" + terms.front() + ")";
  for (size_t i = 1U; i < terms.size(); ++i)
    out += " | (" + terms[i] + ")";
  return out;
}

std::string joinParenAnd(const std::vector<std::string> &terms) {
  if (terms.empty())
    return "1'b1";
  if (terms.size() == 1U)
    return terms.front();
  std::string out = "(" + terms.front() + ")";
  for (size_t i = 1U; i < terms.size(); ++i)
    out += " & (" + terms[i] + ")";
  return out;
}

std::string andTwoTerms(const std::string &a, const std::string &b) {
  if (a == "1'b1")
    return b;
  if (b == "1'b1")
    return a;
  return "(" + a + ") & (" + b + ")";
}

std::shared_ptr<StructuredExpr> makeSyntheticWireRef(const std::string &svName,
                                                     const SourceLoc &loc) {
  auto e = std::make_shared<StructuredExpr>();
  e->kind = StructuredExpr::Kind::SignalRef;
  e->refKind = StructuredExpr::RefKind::Wire;
  e->name = svName;
  e->width = 1U;
  e->loc = loc;
  return e;
}

void registerHelperWire(const std::string &svName, const SourceLoc &loc,
                        BehaviorSymTable &syms, SeqLoweringBundle &bundle) {
  EmittedSignalSpec spec;
  spec.logicalName = svName;
  spec.svIdent = svName;
  spec.kind = StructuredSignal::Kind::Wire;
  spec.width = 1U;
  bundle.extraSignals.push_back(spec);
  bundle.synthActiveWireSvs.insert(svName);

  BehaviorSymInfo info;
  info.logicalName = svName;
  info.svIdent = svName;
  info.width = 1U;
  info.isCombDriven = true;
  syms.byLogical[svName] = info;
  syms.bySv[svName] = std::move(info);
  (void)loc;
}

struct HelperRegSpec {
  std::string svName;
  unsigned width = 1U;
  std::string clkLogical;
  std::string rstLogical;
  bool hasReset = false;
};

void registerHelperReg(const HelperRegSpec &reg, BehaviorSymTable &syms,
                       SeqLoweringBundle &bundle) {
  EmittedSignalSpec spec;
  spec.logicalName = reg.svName;
  spec.svIdent = reg.svName;
  spec.kind = StructuredSignal::Kind::Reg;
  spec.width = std::max(1U, reg.width);
  bundle.extraSignals.push_back(spec);

  BehaviorSymInfo info;
  info.logicalName = reg.svName;
  info.svIdent = reg.svName;
  info.width = std::max(1U, reg.width);
  info.isReg = true;
  info.hasReset = reg.hasReset;
  info.hasInit = true;
  info.clockLogical = reg.clkLogical;
  info.resetLogical = reg.rstLogical;
  info.initLiteral = std::to_string(std::max(1U, reg.width)) + "'h0";
  syms.byLogical[reg.svName] = info;
  syms.bySv[reg.svName] = std::move(info);
}

void collectExprRegReads(const StructuredExpr *e, const BehaviorSymTable &syms,
                         std::unordered_set<std::string> &outRegs) {
  if (e == nullptr)
    return;
  if (e->kind == StructuredExpr::Kind::SignalRef) {
    auto it = syms.byLogical.find(e->name);
    if (it != syms.byLogical.end() && it->second.isReg)
      outRegs.insert(e->name);
  }
  for (const auto &ch : e->args)
    collectExprRegReads(ch.get(), syms, outRegs);
  for (const auto &ca : e->callArgs)
    collectExprRegReads(ca.expr.get(), syms, outRegs);
}

bool callArgsWriteAnyRegInSet(const std::vector<StructuredCallArg> &callArgs,
                              const std::unordered_set<std::string> &regs);

bool exprWritesAnyRegInSet(const StructuredExpr *e,
                           const std::unordered_set<std::string> &regs) {
  if (e == nullptr || regs.empty())
    return false;
  if (e->kind == StructuredExpr::Kind::IncDec && regs.count(e->name) > 0)
    return true;
  if (e->kind == StructuredExpr::Kind::Call &&
      (e->callKind == StructuredExpr::CallKind::ProcCall ||
       e->callKind == StructuredExpr::CallKind::ProcInvoke) &&
      callArgsWriteAnyRegInSet(e->callArgs, regs)) {
    return true;
  }
  if (std::any_of(e->args.begin(), e->args.end(), [&](const auto &ch) {
        return exprWritesAnyRegInSet(ch.get(), regs);
      })) {
    return true;
  }
  return std::any_of(e->callArgs.begin(), e->callArgs.end(),
                     [&](const auto &ca) {
                       return exprWritesAnyRegInSet(ca.expr.get(), regs);
                     });
}

bool callArgsWriteAnyRegInSet(const std::vector<StructuredCallArg> &callArgs,
                              const std::unordered_set<std::string> &regs) {
  return std::any_of(callArgs.begin(), callArgs.end(), [&](const auto &ca) {
    return regs.count(ca.paramName) > 0 ||
           exprWritesAnyRegInSet(ca.expr.get(), regs);
  });
}

bool leafStmtWritesAnyRegInSet(const StructuredStmt &st,
                               const std::unordered_set<std::string> &regs) {
  if (exprWritesAnyRegInSet(st.target.indexExpr.get(), regs) ||
      exprWritesAnyRegInSet(st.rhs.get(), regs) ||
      exprWritesAnyRegInSet(st.cond.get(), regs)) {
    return true;
  }
  if (std::any_of(st.simArgs.begin(), st.simArgs.end(), [&](const auto &sa) {
        return exprWritesAnyRegInSet(sa.get(), regs);
      })) {
    return true;
  }
  if (st.kind == StructuredStmt::Kind::RegAssign) {
    if (st.isUnpack) {
      return std::any_of(
          st.unpackTargets.begin(), st.unpackTargets.end(),
          [&](const StructuredAssignTarget &t) { return regs.count(t.name) > 0; });
    }
    return regs.count(st.target.name) > 0;
  }
  if (st.kind == StructuredStmt::Kind::InvokeStmt) {
    if ((st.invokeKind == StructuredStmt::InvokeKind::ProcCall ||
         st.invokeKind == StructuredStmt::InvokeKind::ProcInvoke) &&
        callArgsWriteAnyRegInSet(st.callArgs, regs)) {
      return true;
    }
    return std::any_of(st.callArgs.begin(), st.callArgs.end(),
                       [&](const auto &ca) {
                         return exprWritesAnyRegInSet(ca.expr.get(), regs);
                       });
  }
  return false;
}

bool stageWritesAnyRegInSet(const StructuredSeqStage &stg,
                            const std::unordered_set<std::string> &regs);

bool stmtWritesAnyRegInSet(const StructuredStmt *st,
                           const std::unordered_set<std::string> &regs) {
  if (st == nullptr || regs.empty())
    return false;
  if (leafStmtWritesAnyRegInSet(*st, regs))
    return true;
  for (const auto &s : st->thenBody) {
    if (stmtWritesAnyRegInSet(s.get(), regs))
      return true;
  }
  for (const auto &s : st->elseBody) {
    if (stmtWritesAnyRegInSet(s.get(), regs))
      return true;
  }
  for (const auto &br : st->branches) {
    if (exprWritesAnyRegInSet(br.cond.get(), regs))
      return true;
    for (const auto &s : br.body) {
      if (stmtWritesAnyRegInSet(s.get(), regs))
        return true;
    }
  }
  if (std::any_of(st->seqStages.begin(), st->seqStages.end(),
                  [&](const auto &sub) {
                    return stageWritesAnyRegInSet(sub, regs);
                  })) {
    return true;
  }
  return std::any_of(st->stmts.begin(), st->stmts.end(), [&](const auto &s) {
    return stmtWritesAnyRegInSet(s.get(), regs);
  });
}

bool stageWritesAnyRegInSet(const StructuredSeqStage &stg,
                            const std::unordered_set<std::string> &regs) {
  if (regs.empty())
    return false;
  if (exprWritesAnyRegInSet(stg.cond.get(), regs))
    return true;
  auto listHits = [&](const std::vector<std::shared_ptr<StructuredStmt>> &lst) {
    return std::any_of(lst.begin(), lst.end(), [&](const auto &s) {
      return stmtWritesAnyRegInSet(s.get(), regs);
    });
  };
  if (listHits(stg.initStmts) || listHits(stg.updateStmts) ||
      listHits(stg.body)) {
    return true;
  }
  return std::any_of(
      stg.subStages.begin(), stg.subStages.end(),
      [&](const auto &sub) { return stageWritesAnyRegInSet(sub, regs); });
}

bool stmtHasSeqLabelGoto(const StructuredStmt *st) {
  if (st == nullptr)
    return false;
  if (st->kind == StructuredStmt::Kind::GotoStmt && st->isSeqLabel)
    return true;
  for (const auto &s : st->thenBody) {
    if (stmtHasSeqLabelGoto(s.get()))
      return true;
  }
  for (const auto &s : st->elseBody) {
    if (stmtHasSeqLabelGoto(s.get()))
      return true;
  }
  for (const auto &br : st->branches) {
    for (const auto &s : br.body) {
      if (stmtHasSeqLabelGoto(s.get()))
        return true;
    }
  }
  return std::any_of(st->stmts.begin(), st->stmts.end(), [&](const auto &s) {
    return stmtHasSeqLabelGoto(s.get());
  });
}

bool stageMayJumpSeqLabel(const StructuredSeqStage &stg) {
  for (const auto &s : stg.body) {
    if (stmtHasSeqLabelGoto(s.get()))
      return true;
  }
  return !stg.subStages.empty() && stageMayJumpSeqLabel(stg.subStages.back());
}

std::shared_ptr<StructuredExpr>
cloneExprWithRegDelta(const std::shared_ptr<StructuredExpr> &e,
                      const std::string &regLogical, bool isAdd,
                      unsigned regWidth) {
  if (!e)
    return nullptr;
  if (e->kind == StructuredExpr::Kind::SignalRef && e->name == regLogical) {
    auto one = std::make_shared<StructuredExpr>();
    one->kind = StructuredExpr::Kind::Const;
    one->width = regWidth;
    one->hexVal = "1";
    one->loc = e->loc;

    auto bin = std::make_shared<StructuredExpr>();
    bin->kind = StructuredExpr::Kind::Binary;
    bin->binaryOp = isAdd ? BinaryOpKind::Add : BinaryOpKind::Sub;
    bin->width = regWidth;
    bin->loc = e->loc;
    bin->args = {e, std::move(one)};
    return bin;
  }
  auto copy = std::make_shared<StructuredExpr>(*e);
  copy->args.clear();
  for (const auto &a : e->args)
    copy->args.push_back(cloneExprWithRegDelta(a, regLogical, isAdd, regWidth));
  copy->callArgs.clear();
  for (const auto &ca : e->callArgs) {
    StructuredCallArg nca = ca;
    nca.expr = cloneExprWithRegDelta(ca.expr, regLogical, isAdd, regWidth);
    copy->callArgs.push_back(std::move(nca));
  }
  return copy;
}

struct StepScanResult {
  bool uncondGoto = false;
  std::vector<std::string> localGotoGuards;
  bool foundProcWait = false;
  std::string procWaitLocalGuard = "1'b1";
};

bool exprCallsProcDirect(const StructuredExpr *e,
                         const std::string &targetProc) {
  if (e == nullptr)
    return false;
  if (e->kind == StructuredExpr::Kind::Call &&
      e->callKind == StructuredExpr::CallKind::ProcCall &&
      e->name == targetProc) {
    return true;
  }
  for (const auto &a : e->args) {
    if (exprCallsProcDirect(a.get(), targetProc))
      return true;
  }
  return std::any_of(e->callArgs.begin(), e->callArgs.end(),
                     [&](const auto &ca) {
                       return exprCallsProcDirect(ca.expr.get(), targetProc);
                     });
}

class SeqLowerer {
public:
  SeqLowerer(const StructuredModule &mod, const DebugSVOptions &opts,
             BehaviorSymTable &syms, std::unordered_set<std::string> &used,
             SeqLoweringBundle &bundle)
      : mod_(mod), opts_(opts), syms_(syms), used_(used), bundle_(bundle) {}

  void registerProcs() {
    for (const auto &cp : mod_.controlPorts) {
      if (cp.kind != StructuredControlPort::Kind::ProcName)
        continue;
      ProcLoweringPlan p;
      p.logicalName = cp.name;
      auto enIt = syms_.controlEnableSv.find(cp.name);
      p.activeRegSv = (enIt != syms_.controlEnableSv.end()) ? enIt->second
                                                            : cp.name;
      p.startWireSv = allocateUniqueIdent(cp.name + "_start", used_);
      p.finishWireSv = allocateUniqueIdent(cp.name + "_finish", used_);
      registerHelperWire(p.startWireSv, cp.loc, syms_, bundle_);
      registerHelperWire(p.finishWireSv, cp.loc, syms_, bundle_);
      for (const auto &fp : cp.params)
        p.formalParamNames.push_back(fp.name);
      bundle_.procs[cp.name] = std::move(p);
    }
  }

  std::vector<std::shared_ptr<StructuredStmt>>
  rewriteStmtList(const std::vector<std::shared_ptr<StructuredStmt>> &in,
                  const std::string &guardExpr,
                  const StructuredFuncDef *enclosingFunc = nullptr) {
    std::vector<std::shared_ptr<StructuredStmt>> out;
    out.reserve(in.size());
    for (const auto &st : in) {
      auto rw = rewriteSingleStmt(st, guardExpr, enclosingFunc);
      if (rw)
        out.push_back(std::move(rw));
    }
    return out;
  }

  std::vector<std::shared_ptr<StructuredStmt>> takeHoistedTopStmts() {
    return std::move(hoistedTopStmts_);
  }

private:
  struct ActiveSeqCtx {
    std::string stem;
    StructuredSeqMetadata meta;
    bool isProcOwned = false;
    std::unordered_map<std::string, size_t> labelToFFIdx;
    std::unordered_map<std::string, std::vector<std::string>> labelIncoming;
    std::vector<std::shared_ptr<StructuredStmt>> emittedStmts;
    unsigned nextStepIdx = 0;
  };

  struct ChainFlow {
    std::vector<std::string> combEntry;
    std::vector<std::string> ffIncoming;
  };

  const StructuredModule &mod_;
  const DebugSVOptions &opts_;
  BehaviorSymTable &syms_;
  std::unordered_set<std::string> &used_;
  SeqLoweringBundle &bundle_;
  unsigned nextSeqIdx_ = 0;
  std::vector<std::shared_ptr<StructuredStmt>> hoistedTopStmts_;

  std::string ensureSimInitPulse(const std::string &clkLogical,
                                 const SourceLoc &loc) {
    if (!bundle_.hasSimInitWarmup) {
      bundle_.hasSimInitWarmup = true;
      bundle_.initClockLogical =
          clkLogical.empty() ? syms_.defaultClockLogical : clkLogical;
      bundle_.initPre0Sv = allocateUniqueIdent("__nsx_init_pre0", used_);
      bundle_.initPre1Sv = allocateUniqueIdent("__nsx_init_pre1", used_);
      bundle_.initS0Sv = allocateUniqueIdent("__nsx_init_s0", used_);
      registerHelperReg(
          {bundle_.initPre0Sv, 1U, bundle_.initClockLogical, {}, false}, syms_,
          bundle_);
      registerHelperReg(
          {bundle_.initPre1Sv, 1U, bundle_.initClockLogical, {}, false}, syms_,
          bundle_);
      registerHelperReg(
          {bundle_.initS0Sv, 1U, bundle_.initClockLogical, {}, false}, syms_,
          bundle_);
      (void)loc;
    }
    return formatDebugSVIdent(bundle_.initS0Sv);
  }

  std::string computeSeqStem(const StructuredSeqMetadata &meta,
                             bool isSimInit) {
    const unsigned idx = nextSeqIdx_++;
    if (isSimInit)
      return "init_seq_" + std::to_string(idx);
    if ((meta.ownerKind == "proc" || meta.ownerKind == "func") &&
        !meta.ownerName.empty()) {
      return meta.ownerName + "_seq";
    }
    return "seq_" + std::to_string(idx);
  }

  std::string allocSeqWire(ActiveSeqCtx &ctx, std::string_view suffix,
                           const std::vector<std::string> &orTerms,
                           const SourceLoc &loc) {
    std::string sv =
        allocateUniqueIdent(joinTwoParts(ctx.stem, "_", suffix), used_);
    registerHelperWire(sv, loc, syms_, bundle_);
    bundle_.combWires.push_back(SeqWireSpec{sv, orTerms, loc});
    return sv;
  }

  size_t allocSeqFF(ActiveSeqCtx &ctx, std::string_view suffix, unsigned width,
                    bool isProcEntry,
                    const std::vector<std::string> &incomingTerms,
                    const SourceLoc &loc) {
    std::string sv =
        allocateUniqueIdent(joinTwoParts(ctx.stem, "_", suffix), used_);
    const std::string clk = ctx.meta.clockSignal.empty()
                                ? syms_.defaultClockLogical
                                : ctx.meta.clockSignal;
    const std::string rst = ctx.meta.resetSignal.empty()
                                ? syms_.defaultResetLogical
                                : ctx.meta.resetSignal;
    const bool hasRst = ctx.meta.hasReset && !rst.empty();
    registerHelperReg({sv, width, clk, rst, hasRst}, syms_, bundle_);

    SeqFFSpec ff;
    ff.svIdent = std::move(sv);
    ff.width = width;
    ff.clockLogical = clk;
    ff.resetLogical = rst;
    ff.hasReset = hasRst;
    ff.isProcOwned = ctx.isProcOwned;
    ff.isProcEntryStep = isProcEntry;
    ff.ownerProcLogical = ctx.isProcOwned ? ctx.meta.ownerName : std::string();
    ff.nextTermExprs = incomingTerms;
    ff.loc = loc;
    size_t idx = bundle_.seqFFs.size();
    bundle_.seqFFs.push_back(std::move(ff));
    return idx;
  }

  std::string allocStageActivation(ActiveSeqCtx &ctx,
                                   const std::vector<std::string> &labels,
                                   bool isEntryCandidate, const SourceLoc &loc,
                                   ChainFlow &flow) {
    const unsigned stepNo = ctx.nextStepIdx++;
    const bool isPureEntry = isEntryCandidate && !ctx.isProcOwned &&
                             flow.ffIncoming.empty() && labels.empty();
    if (isPureEntry) {
      std::string actW = allocSeqWire(
          ctx, "act" + std::to_string(stepNo), flow.combEntry, loc);
      flow.combEntry.clear();
      return actW;
    }

    size_t ffIdx = allocSeqFF(ctx, "s" + std::to_string(stepNo), 1U,
                              isEntryCandidate && ctx.isProcOwned,
                              flow.ffIncoming, loc);
    for (const auto &lbl : labels)
      ctx.labelToFFIdx[lbl] = ffIdx;
    std::string ffSv = bundle_.seqFFs[ffIdx].svIdent;
    flow.ffIncoming.clear();
    if (flow.combEntry.empty())
      return ffSv;

    std::vector<std::string> terms;
    terms.reserve(1U + flow.combEntry.size());
    terms.push_back(formatDebugSVIdent(ffSv));
    for (const auto &ce : flow.combEntry)
      terms.push_back(ce);
    flow.combEntry.clear();
    return allocSeqWire(ctx, "act" + std::to_string(stepNo), terms, loc);
  }

  void appendStageIfBlock(
      ActiveSeqCtx &ctx, const std::string &actSv, const SourceLoc &loc,
      const std::vector<std::shared_ptr<StructuredStmt>> &body) {
    if (body.empty())
      return;
    auto ifNode = std::make_shared<StructuredStmt>();
    ifNode->kind = StructuredStmt::Kind::IfStmt;
    ifNode->cond = makeSyntheticWireRef(actSv, loc);
    ifNode->thenBody = body;
    ifNode->loc = loc;
    ctx.emittedStmts.push_back(std::move(ifNode));
  }

  void scanStepBranchList(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      const std::string &stepActExpr, const std::string &waitedProc,
      std::vector<std::string> &localConds, ActiveSeqCtx &ctx,
      StepScanResult &res) {
    for (const auto &st : stmts)
      scanStepStmt(st.get(), stepActExpr, waitedProc, localConds, ctx, res);
  }

  void scanStepAltOrAny(const StructuredStmt *st, const std::string &stepActExpr,
                        const std::string &waitedProc,
                        std::vector<std::string> &localConds, ActiveSeqCtx &ctx,
                        StepScanResult &res) {
    const bool isAlt = (st->kind == StructuredStmt::Kind::AltStmt);
    const size_t baseLen = localConds.size();
    std::vector<std::string> armConds;
    armConds.reserve(st->branches.size());
    for (const auto &br : st->branches) {
      armConds.push_back(br.cond ? formatPureBoolExpr(*br.cond, syms_, true)
                                 : std::string("1'b0"));
    }
    for (size_t i = 0; i < st->branches.size(); ++i) {
      if (isAlt) {
        for (size_t j = 0; j < i; ++j)
          localConds.push_back("~(" + armConds[j] + ")");
      }
      localConds.push_back(armConds[i]);
      scanStepBranchList(st->branches[i].body, stepActExpr, waitedProc,
                         localConds, ctx, res);
      localConds.resize(baseLen);
    }
    if (st->hasElse && !st->elseBody.empty()) {
      for (const auto &ac : armConds)
        localConds.push_back("~(" + ac + ")");
      scanStepBranchList(st->elseBody, stepActExpr, waitedProc, localConds, ctx,
                         res);
      localConds.resize(baseLen);
    }
  }

  void scanStepStmt(const StructuredStmt *st, const std::string &stepActExpr,
                    const std::string &waitedProc,
                    std::vector<std::string> &localConds, ActiveSeqCtx &ctx,
                    StepScanResult &res) {
    if (st == nullptr)
      return;
    if (st->kind == StructuredStmt::Kind::GotoStmt && st->isSeqLabel) {
      std::string localG = joinParenAnd(localConds);
      ctx.labelIncoming[st->targetName].push_back(
          andTwoTerms(stepActExpr, localG));
      if (localConds.empty())
        res.uncondGoto = true;
      else
        res.localGotoGuards.push_back(std::move(localG));
      return;
    }
    if (!waitedProc.empty() && !res.foundProcWait) {
      bool hitsProc =
          (st->kind == StructuredStmt::Kind::InvokeStmt &&
           st->invokeKind == StructuredStmt::InvokeKind::ProcCall &&
           st->calleeName == waitedProc) ||
          exprCallsProcDirect(st->rhs.get(), waitedProc) ||
          exprCallsProcDirect(st->cond.get(), waitedProc);
      if (hitsProc) {
        res.foundProcWait = true;
        res.procWaitLocalGuard = joinParenAnd(localConds);
      }
    }
    if (st->kind == StructuredStmt::Kind::BlockStmt ||
        st->kind == StructuredStmt::Kind::StateBlockStmt) {
      scanStepBranchList(st->stmts, stepActExpr, waitedProc, localConds, ctx,
                         res);
      return;
    }
    if (st->kind == StructuredStmt::Kind::IfStmt) {
      std::string cStr = st->cond ? formatPureBoolExpr(*st->cond, syms_, false)
                                  : std::string("1'b0");
      localConds.push_back(cStr);
      scanStepBranchList(st->thenBody, stepActExpr, waitedProc, localConds, ctx,
                         res);
      localConds.pop_back();
      if (!st->elseBody.empty()) {
        localConds.push_back("~(" + cStr + ")");
        scanStepBranchList(st->elseBody, stepActExpr, waitedProc, localConds,
                           ctx, res);
        localConds.pop_back();
      }
      return;
    }
    if (st->kind == StructuredStmt::Kind::AltStmt ||
        st->kind == StructuredStmt::Kind::AnyStmt) {
      scanStepAltOrAny(st, stepActExpr, waitedProc, localConds, ctx, res);
    }
  }

  void lowerDelayStage(ActiveSeqCtx &ctx, const StructuredSeqStage &stg,
                       bool isEntryCandidate, ChainFlow &flow) {
    std::vector<std::string> delayIn = std::move(flow.ffIncoming);
    for (const auto &ce : flow.combEntry)
      delayIn.push_back(ce);
    flow.ffIncoming.clear();
    flow.combEntry.clear();

    if (stg.delayCycles == 0ULL) {
      flow.combEntry = std::move(delayIn);
      return;
    }

    size_t d0Idx =
        allocSeqFF(ctx, "dly" + std::to_string(ctx.nextStepIdx++), 1U,
                   isEntryCandidate && ctx.isProcOwned, delayIn, stg.loc);
    for (const auto &lbl : stg.labels)
      ctx.labelToFFIdx[lbl] = d0Idx;
    std::string prevBit = formatDebugSVIdent(bundle_.seqFFs[d0Idx].svIdent);

    uint64_t rem = stg.delayCycles - 1ULL;
    while (rem > 0ULL) {
      if (rem == 1ULL) {
        size_t d1Idx =
            allocSeqFF(ctx, "dly" + std::to_string(ctx.nextStepIdx++), 1U,
                       false, {prevBit}, stg.loc);
        prevBit = formatDebugSVIdent(bundle_.seqFFs[d1Idx].svIdent);
        break;
      }
      const auto chunkW =
          static_cast<unsigned>(std::min<uint64_t>(rem, 1024ULL));
      size_t srIdx =
          allocSeqFF(ctx, "dly_sr" + std::to_string(ctx.nextStepIdx++), chunkW,
                     false, {}, stg.loc);
      std::string srId = formatDebugSVIdent(bundle_.seqFFs[srIdx].svIdent);
      std::string shifted = "{";
      shifted.append(srId)
          .append("[")
          .append(std::to_string(chunkW - 2U))
          .append(":0], ")
          .append(prevBit)
          .push_back('}');
      if (ctx.isProcOwned && bundle_.procs.count(ctx.meta.ownerName) > 0) {
        const auto &pr = bundle_.procs.at(ctx.meta.ownerName);
        std::string muxExpr = "(";
        muxExpr.append(formatDebugSVIdent(pr.activeRegSv))
            .append(" & ~")
            .append(formatDebugSVIdent(pr.finishWireSv))
            .append(") ? ")
            .append(shifted)
            .append(" : ")
            .append(std::to_string(chunkW))
            .append("'h0");
        bundle_.seqFFs[srIdx].directNextExpr = std::move(muxExpr);
      } else {
        bundle_.seqFFs[srIdx].directNextExpr = std::move(shifted);
      }
      prevBit = srId + "[" + std::to_string(chunkW - 1U) + "]";
      rem -= chunkW;
    }
    flow.ffIncoming = {std::move(prevBit)};
  }

  void lowerStepOrEmptyStage(ActiveSeqCtx &ctx, const StructuredSeqStage &stg,
                             bool isEntryCandidate, ChainFlow &flow) {
    std::string actSv =
        allocStageActivation(ctx, stg.labels, isEntryCandidate, stg.loc, flow);
    std::string actExpr = formatDebugSVIdent(actSv);
    if (stg.kind == StructuredSeqStage::Kind::Empty) {
      flow.ffIncoming.push_back(std::move(actExpr));
      return;
    }

    auto rewrittenBody = rewriteStmtList(stg.body, actExpr);
    StepScanResult scan;
    std::vector<std::string> localConds;
    scanStepBranchList(rewrittenBody, actExpr,
                       stg.waitsForProc ? stg.waitedProcName : std::string(),
                       localConds, ctx, scan);
    appendStageIfBlock(ctx, actSv, stg.loc, rewrittenBody);

    if (stg.waitsForProc && bundle_.procs.count(stg.waitedProcName) > 0) {
      const std::string finId =
          formatDebugSVIdent(bundle_.procs.at(stg.waitedProcName).finishWireSv);
      size_t waitIdx = allocSeqFF(
          ctx, "pwait" + std::to_string(ctx.nextStepIdx++), 1U, false, {},
          stg.loc);
      const std::string waitId =
          formatDebugSVIdent(bundle_.seqFFs[waitIdx].svIdent);
      const std::string enterW = andTwoTerms(actExpr, scan.procWaitLocalGuard);
      bundle_.seqFFs[waitIdx].directNextExpr =
          "(" + enterW + ") | (" + waitId + " & ~" + finId + ")";
      flow.combEntry.push_back("(" + waitId + " & " + finId + ")");
      if (scan.procWaitLocalGuard != "1'b1") {
        flow.ffIncoming.push_back("(" + actExpr + " & ~(" +
                                  scan.procWaitLocalGuard + "))");
      }
      return;
    }

    if (scan.uncondGoto)
      return;
    if (scan.localGotoGuards.empty()) {
      flow.ffIncoming.push_back(std::move(actExpr));
      return;
    }
    flow.ffIncoming.push_back("(" + actExpr + " & ~(" +
                              joinParenOr(scan.localGotoGuards) + "))");
  }

  void lowerWhileStage(ActiveSeqCtx &ctx, const StructuredSeqStage &stg,
                       bool isEntryCandidate, ChainFlow &flow) {
    const unsigned stepNo = ctx.nextStepIdx++;
    size_t w0Idx = allocSeqFF(ctx, "w" + std::to_string(stepNo), 1U,
                              isEntryCandidate && ctx.isProcOwned,
                              flow.ffIncoming, stg.loc);
    for (const auto &lbl : stg.labels)
      ctx.labelToFFIdx[lbl] = w0Idx;
    flow.ffIncoming.clear();

    std::string w0ActSv = bundle_.seqFFs[w0Idx].svIdent;
    if (!flow.combEntry.empty()) {
      std::vector<std::string> terms = {formatDebugSVIdent(w0ActSv)};
      for (const auto &ce : flow.combEntry)
        terms.push_back(ce);
      flow.combEntry.clear();
      w0ActSv = allocSeqWire(ctx, "wact" + std::to_string(stepNo), terms,
                             stg.loc);
    }

    const std::string w0Expr = formatDebugSVIdent(w0ActSv);
    const std::string condStr =
        stg.cond ? formatPureBoolExpr(*stg.cond, syms_, false) : "1'b0";
    const std::string enterB0 = andTwoTerms(w0Expr, condStr);
    const std::string exitFalse = andTwoTerms(w0Expr, "~(" + condStr + ")");

    if (stg.subStages.size() <= 1U) {
      ChainFlow subFlow{{enterB0}, {}};
      lowerStageChain(ctx, stg.subStages, false, subFlow);
      for (const auto &ex : collectFlowExits(subFlow))
        bundle_.seqFFs[w0Idx].nextTermExprs.push_back(ex);
      flow.ffIncoming = {exitFalse};
      return;
    }

    ChainFlow b0Flow{{enterB0}, {}};
    lowerStageChain(ctx, {stg.subStages.front()}, false, b0Flow);
    std::vector<StructuredSeqStage> midStages(
        stg.subStages.begin() + 1,
        stg.subStages.begin() +
            static_cast<std::ptrdiff_t>(stg.subStages.size() - 1U));
    ChainFlow midFlow{{}, collectFlowExits(b0Flow)};
    lowerStageChain(ctx, midStages, false, midFlow);
    ChainFlow lastFlow{{}, collectFlowExits(midFlow)};
    lowerStageChain(ctx, {stg.subStages.back()}, false, lastFlow);
    auto afterLast = collectFlowExits(lastFlow);

    std::unordered_set<std::string> condRegs;
    collectExprRegReads(stg.cond.get(), syms_, condRegs);
    const bool writesCondReg =
        stageWritesAnyRegInSet(stg.subStages.back(), condRegs);

    std::vector<std::string> exits = {exitFalse};
    for (const auto &ex : afterLast) {
      if (!writesCondReg) {
        bundle_.seqFFs[w0Idx].nextTermExprs.push_back(
            andTwoTerms(ex, condStr));
        exits.push_back(andTwoTerms(ex, "~(" + condStr + ")"));
      } else {
        bundle_.seqFFs[w0Idx].nextTermExprs.push_back(ex);
      }
    }
    flow.ffIncoming = std::move(exits);
  }

  void applyForUpdateAndLoopBack(ActiveSeqCtx &ctx,
                                 const StructuredSeqStage &stg, size_t loop0Idx,
                                 const std::vector<std::string> &triggers,
                                 std::vector<std::string> &loopExits) {
    const std::string trigExpr = joinParenOr(triggers);
    if (!stg.updateStmts.empty()) {
      std::string updActSv = allocSeqWire(
          ctx, "fupd_act" + std::to_string(ctx.nextStepIdx++), triggers,
          stg.loc);
      auto rwUpd =
          rewriteStmtList(stg.updateStmts, formatDebugSVIdent(updActSv));
      appendStageIfBlock(ctx, updActSv, stg.loc, rwUpd);
    }

    if (stg.updateStmts.size() == 1U && stg.cond) {
      std::unordered_set<std::string> condRegs;
      collectExprRegReads(stg.cond.get(), syms_, condRegs);
      const bool concurrentBodyWritesCond =
          !stg.subStages.empty() && !stageMayJumpSeqLabel(stg.subStages.back()) &&
          stageWritesAnyRegInSet(stg.subStages.back(), condRegs);
      const auto &upd = stg.updateStmts.front();
      if (!concurrentBodyWritesCond && upd && upd->isIncDec &&
          upd->kind == StructuredStmt::Kind::RegAssign && upd->rhs &&
          upd->rhs->kind == StructuredExpr::Kind::Binary) {
        const bool isAdd = (upd->rhs->binaryOp == BinaryOpKind::Add);
        auto substCond = cloneExprWithRegDelta(
            stg.cond, upd->target.name, isAdd, std::max(1U, upd->target.width));
        std::string nextCondStr = formatPureBoolExpr(*substCond, syms_, false);
        bundle_.seqFFs[loop0Idx].nextTermExprs.push_back(
            andTwoTerms(trigExpr, nextCondStr));
        loopExits.push_back(andTwoTerms(trigExpr, "~(" + nextCondStr + ")"));
        return;
      }
    }
    bundle_.seqFFs[loop0Idx].nextTermExprs.push_back(trigExpr);
  }

  void lowerForStage(ActiveSeqCtx &ctx, const StructuredSeqStage &stg,
                     bool isEntryCandidate, ChainFlow &flow) {
    std::string initActSv =
        allocStageActivation(ctx, stg.labels, isEntryCandidate, stg.loc, flow);
    std::string initActExpr = formatDebugSVIdent(initActSv);
    if (!stg.initStmts.empty()) {
      auto rwInit = rewriteStmtList(stg.initStmts, initActExpr);
      appendStageIfBlock(ctx, initActSv, stg.loc, rwInit);
    }

    size_t loop0Idx = allocSeqFF(
        ctx, "floop" + std::to_string(ctx.nextStepIdx++), 1U, false,
        {initActExpr}, stg.loc);
    const std::string loop0Expr =
        formatDebugSVIdent(bundle_.seqFFs[loop0Idx].svIdent);
    const std::string condStr =
        stg.cond ? formatPureBoolExpr(*stg.cond, syms_, false) : "1'b1";
    const std::string enterBody = andTwoTerms(loop0Expr, condStr);

    std::vector<std::string> loopExits;
    if (stg.cond)
      loopExits.push_back(andTwoTerms(loop0Expr, "~(" + condStr + ")"));

    std::vector<std::string> lastExits;
    if (stg.subStages.size() <= 1U) {
      ChainFlow subFlow{{enterBody}, {}};
      lowerStageChain(ctx, stg.subStages, false, subFlow);
      lastExits = collectFlowExits(subFlow);
    } else {
      ChainFlow b0Flow{{enterBody}, {}};
      lowerStageChain(ctx, {stg.subStages.front()}, false, b0Flow);
      std::vector<StructuredSeqStage> rest(stg.subStages.begin() + 1,
                                           stg.subStages.end());
      ChainFlow restFlow{{}, collectFlowExits(b0Flow)};
      lowerStageChain(ctx, rest, false, restFlow);
      lastExits = collectFlowExits(restFlow);
    }

    const bool lastHasGoto =
        !stg.subStages.empty() && stageMayJumpSeqLabel(stg.subStages.back());
    if (lastHasGoto && !stg.updateStmts.empty()) {
      size_t updFFIdx = allocSeqFF(
          ctx, "fupd" + std::to_string(ctx.nextStepIdx++), 1U, false, lastExits,
          stg.loc);
      std::string updId = formatDebugSVIdent(bundle_.seqFFs[updFFIdx].svIdent);
      applyForUpdateAndLoopBack(ctx, stg, loop0Idx, {updId}, loopExits);
    } else {
      applyForUpdateAndLoopBack(ctx, stg, loop0Idx, lastExits, loopExits);
    }
    flow.ffIncoming = std::move(loopExits);
  }

  static std::vector<std::string> collectFlowExits(ChainFlow &flow) {
    std::vector<std::string> out = std::move(flow.ffIncoming);
    for (const auto &ce : flow.combEntry)
      out.push_back(ce);
    flow.ffIncoming.clear();
    flow.combEntry.clear();
    return out;
  }

  void lowerStageChain(ActiveSeqCtx &ctx,
                       const std::vector<StructuredSeqStage> &stages,
                       bool isTopChain, ChainFlow &flow) {
    bool pendingEntry = isTopChain;
    for (const auto &stg : stages) {
      const bool isEntryCandidate = pendingEntry;
      if (stg.kind != StructuredSeqStage::Kind::Delay ||
          stg.delayCycles > 0ULL) {
        pendingEntry = false;
      }
      switch (stg.kind) {
      case StructuredSeqStage::Kind::Delay:
        lowerDelayStage(ctx, stg, isEntryCandidate, flow);
        break;
      case StructuredSeqStage::Kind::While:
        lowerWhileStage(ctx, stg, isEntryCandidate, flow);
        break;
      case StructuredSeqStage::Kind::For:
        lowerForStage(ctx, stg, isEntryCandidate, flow);
        break;
      case StructuredSeqStage::Kind::Step:
      case StructuredSeqStage::Kind::Empty:
        lowerStepOrEmptyStage(ctx, stg, isEntryCandidate, flow);
        break;
      }
    }
  }

  std::shared_ptr<StructuredStmt>
  lowerSeqBlockStmt(const StructuredStmt &seqStmt,
                    const std::string &guardExpr) {
    if (seqStmt.isSimInit && opts_.target != CompileTarget::Sim)
      return nullptr;

    ActiveSeqCtx ctx;
    ctx.meta = seqStmt.seqMeta;
    ctx.isProcOwned =
        !seqStmt.isSimInit && (seqStmt.seqMeta.ownerKind == "proc");
    ctx.stem = computeSeqStem(seqStmt.seqMeta, seqStmt.isSimInit);

    ChainFlow flow;
    if (seqStmt.isSimInit) {
      flow.combEntry.push_back(
          ensureSimInitPulse(seqStmt.seqMeta.clockSignal, seqStmt.loc));
    } else if (!ctx.isProcOwned) {
      flow.combEntry.push_back(guardExpr.empty() ? "1'b1" : guardExpr);
    }

    lowerStageChain(ctx, seqStmt.seqStages, true, flow);

    for (const auto &[lbl, edges] : ctx.labelIncoming) {
      auto tIt = ctx.labelToFFIdx.find(lbl);
      if (tIt == ctx.labelToFFIdx.end())
        continue;
      auto &dest = bundle_.seqFFs[tIt->second].nextTermExprs;
      dest.insert(dest.end(), edges.begin(), edges.end());
    }

    if (ctx.emittedStmts.empty())
      return nullptr;
    if (!ctx.isProcOwned) {
      for (auto &emitted : ctx.emittedStmts)
        hoistedTopStmts_.push_back(std::move(emitted));
      return nullptr;
    }
    auto blk = std::make_shared<StructuredStmt>();
    blk->kind = StructuredStmt::Kind::BlockStmt;
    blk->stmts = std::move(ctx.emittedStmts);
    blk->loc = seqStmt.loc;
    return blk;
  }

  std::shared_ptr<StructuredStmt>
  rewriteAltOrAnyStmt(const StructuredStmt &st, const std::string &guardExpr,
                      const StructuredFuncDef *enclosingFunc) {
    auto copy = std::make_shared<StructuredStmt>(st);
    copy->branches.clear();
    const bool isAlt = (st.kind == StructuredStmt::Kind::AltStmt);
    std::vector<std::string> armConds;
    armConds.reserve(st.branches.size());
    for (const auto &br : st.branches) {
      armConds.push_back(br.cond ? formatPureBoolExpr(*br.cond, syms_, true)
                                 : std::string("1'b0"));
    }
    for (size_t i = 0; i < st.branches.size(); ++i) {
      std::vector<std::string> terms = {guardExpr};
      if (isAlt) {
        for (size_t j = 0; j < i; ++j)
          terms.push_back("~(" + armConds[j] + ")");
      }
      terms.push_back(armConds[i]);
      StructuredGuardedBranch nbr = st.branches[i];
      nbr.body = rewriteStmtList(st.branches[i].body, joinParenAnd(terms),
                                 enclosingFunc);
      copy->branches.push_back(std::move(nbr));
    }
    if (st.hasElse) {
      std::vector<std::string> elseTerms = {guardExpr};
      for (const auto &ac : armConds)
        elseTerms.push_back("~(" + ac + ")");
      copy->elseBody = rewriteStmtList(st.elseBody, joinParenAnd(elseTerms),
                                       enclosingFunc);
    }
    return copy;
  }

  std::shared_ptr<StructuredStmt>
  rewriteSingleStmt(const std::shared_ptr<StructuredStmt> &st,
                    const std::string &guardExpr,
                    const StructuredFuncDef *enclosingFunc) {
    if (!st)
      return nullptr;
    if (st->kind == StructuredStmt::Kind::SeqBlock)
      return lowerSeqBlockStmt(*st, guardExpr);
    if (st->kind == StructuredStmt::Kind::ReturnStmt &&
        enclosingFunc != nullptr) {
      auto copy = std::make_shared<StructuredStmt>(*st);
      std::string retPort = defaultDebugSVControlReturnName(
          enclosingFunc->name, st->target.name);
      if (enclosingFunc->kind == StructuredFuncDef::Kind::ChildFuncOut) {
        copy->target.kind = StructuredAssignTarget::Kind::SubmodulePort;
        copy->target.instanceName = enclosingFunc->instanceName;
        copy->target.memberName = std::move(retPort);
      } else {
        copy->target.name = std::move(retPort);
      }
      return copy;
    }
    if (st->kind == StructuredStmt::Kind::IfStmt) {
      auto copy = std::make_shared<StructuredStmt>(*st);
      std::string cStr = st->cond ? formatPureBoolExpr(*st->cond, syms_, false)
                                  : std::string("1'b0");
      copy->thenBody = rewriteStmtList(
          st->thenBody, andTwoTerms(guardExpr, cStr), enclosingFunc);
      if (!st->elseBody.empty()) {
        copy->elseBody =
            rewriteStmtList(st->elseBody,
                            andTwoTerms(guardExpr, "~(" + cStr + ")"),
                            enclosingFunc);
      }
      return copy;
    }
    if (st->kind == StructuredStmt::Kind::AltStmt ||
        st->kind == StructuredStmt::Kind::AnyStmt) {
      return rewriteAltOrAnyStmt(*st, guardExpr, enclosingFunc);
    }
    if (st->kind == StructuredStmt::Kind::BlockStmt) {
      auto copy = std::make_shared<StructuredStmt>(*st);
      copy->stmts = rewriteStmtList(st->stmts, guardExpr, enclosingFunc);
      return copy;
    }
    if (st->kind == StructuredStmt::Kind::StateBlockStmt) {
      auto copy = std::make_shared<StructuredStmt>(*st);
      std::string stateCond = guardExpr;
      auto fit = syms_.fsmsByName.find(st->fsmName);
      if (fit != syms_.fsmsByName.end()) {
        auto sit = fit->second.logicalToSvState.find(st->stateName);
        if (sit != fit->second.logicalToSvState.end()) {
          std::string eq = "(" + formatDebugSVIdent(fit->second.stateVarIdent) +
                           " == " + formatDebugSVIdent(sit->second) + ")";
          stateCond = andTwoTerms(guardExpr, eq);
        }
      }
      copy->stmts = rewriteStmtList(st->stmts, stateCond, enclosingFunc);
      return copy;
    }
    return st;
  }
};

} // namespace

void lowerProcsAndSeqsForModule(const StructuredModule &mod,
                                const DebugSVOptions &opts,
                                BehaviorSymTable &syms,
                                std::unordered_set<std::string> &usedIdents,
                                SeqLoweringBundle &out,
                                RewrittenModuleRegions &rewritten) {
  SeqLowerer lowerer(mod, opts, syms, usedIdents, out);
  lowerer.registerProcs();

  rewritten.topStmts = lowerer.rewriteStmtList(mod.topStmts, "1'b1");

  rewritten.stateBlocks = mod.stateBlocks;
  for (auto &sb : rewritten.stateBlocks) {
    std::string stGuard = "1'b1";
    auto fit = syms.fsmsByName.find(sb.fsmName);
    if (fit != syms.fsmsByName.end()) {
      auto sit = fit->second.logicalToSvState.find(sb.stateName);
      if (sit != fit->second.logicalToSvState.end()) {
        stGuard = "(" + formatDebugSVIdent(fit->second.stateVarIdent) +
                  " == " + formatDebugSVIdent(sit->second) + ")";
      }
    }
    sb.body = lowerer.rewriteStmtList(sb.body, stGuard);
  }

  rewritten.funcDefs = mod.funcDefs;
  for (auto &fd : rewritten.funcDefs) {
    std::string fnGuard = "1'b1";
    if (fd.kind == StructuredFuncDef::Kind::ChildFuncOut) {
      std::string key = joinTwoParts(fd.instanceName, ".", fd.name);
      auto nit = syms.childPortToNetSv.find(key);
      if (nit != syms.childPortToNetSv.end())
        fnGuard = formatDebugSVIdent(nit->second);
    } else {
      auto eit = syms.controlEnableSv.find(fd.name);
      if (eit != syms.controlEnableSv.end())
        fnGuard = formatDebugSVIdent(eit->second);
    }
    fd.body = lowerer.rewriteStmtList(fd.body, fnGuard, &fd);
  }

  rewritten.procDefs = mod.procDefs;
  for (auto &pd : rewritten.procDefs) {
    std::string pGuard = "1'b1";
    auto pit = out.procs.find(pd.name);
    if (pit != out.procs.end())
      pGuard = formatDebugSVIdent(pit->second.activeRegSv);
    pd.body = lowerer.rewriteStmtList(pd.body, pGuard);
  }

  auto hoisted = lowerer.takeHoistedTopStmts();
  for (auto &hs : hoisted)
    rewritten.topStmts.push_back(std::move(hs));
}

} // namespace nsx::fe::debug_sv_detail
