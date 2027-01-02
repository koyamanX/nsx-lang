// SPDX-License-Identifier: Apache-2.0
#include "nsx/Verify/EquivCheck.h"

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Verify/SMTEncoder.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"
#include "nsx/Version.h"

#include <bitwuzla/cpp/bitwuzla.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem> // IWYU pragma: keep
#include <functional> // IWYU pragma: keep
#include <ios>        // IWYU pragma: keep
#include <iostream>
#include <memory>     // IWYU pragma: keep
#include <ostream>    // IWYU pragma: keep
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::verify {

using namespace nsx::fe;

namespace {

const char *portDirLabel(CorePort::Dir dir) {
  if (dir == CorePort::Dir::Input)
    return "input";
  if (dir == CorePort::Dir::Output)
    return "output";
  return "inout";
}

bool isClockInfraPort(const CoreModule &mod, const CorePort &p) {
  if (p.role == "clock")
    return true;
  return mod.isInterface && p.dir == CorePort::Dir::Input && p.width == 1U &&
         p.name == mod.config.clockName;
}

bool isResetInfraPort(const CoreModule &mod, const CorePort &p) {
  if (p.role == "reset")
    return true;
  return mod.isInterface && p.dir == CorePort::Dir::Input && p.width == 1U &&
         p.name == mod.config.resetName;
}

bool isInfraPort(const CoreModule &mod, const CorePort &p) {
  return isClockInfraPort(mod, p) || isResetInfraPort(mod, p);
}

const CorePort *findClockInfraPort(const CoreModule &mod) {
  for (const auto &p : mod.ports) {
    if (isClockInfraPort(mod, p) && p.width == 1U)
      return &p;
  }
  return nullptr;
}

const CorePort *findResetInfraPort(const CoreModule &mod) {
  for (const auto &p : mod.ports) {
    if (isResetInfraPort(mod, p) && p.width == 1U)
      return &p;
  }
  return nullptr;
}

bool isConstTrueGuard(const CoreExpr &g) {
  return g.kind == CoreExpr::Kind::Const && !g.hasZ && !g.hasX &&
         g.hexVal == "1";
}

bool hasTopInfraClockPort(const CoreModule &mod) {
  return std::any_of(mod.ports.begin(), mod.ports.end(),
                     [&](const CorePort &p) {
                       return isClockInfraPort(mod, p) &&
                              p.name == mod.config.clockName;
                     });
}

bool resolvesToDefaultModuleClock(
    const CoreModule &mod, const std::string &clockSig,
    const std::unordered_map<std::string, const CoreWire *> &wireMap) {
  if (clockSig.empty() || clockSig == mod.config.clockName)
    return true;
  if (!hasTopInfraClockPort(mod))
    return false;
  std::string cur = clockSig;
  for (unsigned depth = 0; depth < 16U; ++depth) {
    auto it = wireMap.find(cur);
    if (it == wireMap.end() || it->second->drives.size() != 1U)
      return false;
    const auto &drv = it->second->drives.front();
    if (!drv.guard || !drv.value || !isConstTrueGuard(*drv.guard))
      return false;
    if (drv.value->kind == CoreExpr::Kind::Input)
      return drv.value->name == mod.config.clockName;
    if (drv.value->kind != CoreExpr::Kind::Wire)
      return false;
    cur = drv.value->name;
  }
  return false;
}

struct SignalDependencyGraph {
  std::unordered_map<std::string, const CoreWire *> wireMap;
  std::unordered_map<std::string, int> inputDepMemo;
  std::unordered_map<std::string, int> stateDepMemo;

  explicit SignalDependencyGraph(const CoreModule &mod) {
    wireMap.reserve(mod.wires.size());
    for (const auto &w : mod.wires)
      wireMap[w.name] = &w;
  }

  bool exprDependsOnInput(const CoreExpr &expr, const std::string &inputName) {
    if (expr.kind == CoreExpr::Kind::Input)
      return expr.name == inputName;
    if (expr.kind == CoreExpr::Kind::Wire &&
        wireDependsOnInput(expr.name, inputName)) {
      return true;
    }
    return std::any_of(expr.args.begin(), expr.args.end(),
                       [&](const std::shared_ptr<CoreExpr> &ch) {
                         return ch && exprDependsOnInput(*ch, inputName);
                       });
  }

  bool wireDependsOnInput(const std::string &wireName,
                          const std::string &inputName) {
    auto it = inputDepMemo.find(wireName);
    if (it != inputDepMemo.end())
      return it->second == 2;
    auto wIt = wireMap.find(wireName);
    if (wIt == wireMap.end())
      return false;
    inputDepMemo[wireName] = 0;
    bool hit = guardedListDependsOnInput(wIt->second->drives, inputName);
    inputDepMemo[wireName] = hit ? 2 : 1;
    return hit;
  }

  bool guardedListDependsOnInput(const std::vector<CoreGuardedValue> &list,
                                 const std::string &inputName) {
    return std::any_of(
        list.begin(), list.end(), [&](const CoreGuardedValue &gv) {
          return (gv.guard && exprDependsOnInput(*gv.guard, inputName)) ||
                 (gv.value && exprDependsOnInput(*gv.value, inputName));
        });
  }

  bool exprDependsOnState(const CoreExpr &expr) {
    if (expr.kind == CoreExpr::Kind::Reg ||
        expr.kind == CoreExpr::Kind::MemRead) {
      return true;
    }
    if (expr.kind == CoreExpr::Kind::Wire && wireDependsOnState(expr.name))
      return true;
    return std::any_of(expr.args.begin(), expr.args.end(),
                       [&](const std::shared_ptr<CoreExpr> &ch) {
                         return ch && exprDependsOnState(*ch);
                       });
  }

  bool wireDependsOnState(const std::string &wireName) {
    auto it = stateDepMemo.find(wireName);
    if (it != stateDepMemo.end())
      return it->second != 1;
    auto wIt = wireMap.find(wireName);
    if (wIt == wireMap.end())
      return false;
    stateDepMemo[wireName] = 0;
    bool stateful = false;
    for (const auto &drv : wIt->second->drives) {
      if ((drv.guard && exprDependsOnState(*drv.guard)) ||
          (drv.value && exprDependsOnState(*drv.value))) {
        stateful = true;
        break;
      }
    }
    stateDepMemo[wireName] = stateful ? 2 : 1;
    return stateful;
  }
};

bool checkClockNotReadInSeqState(const CoreModule &mod,
                                 SignalDependencyGraph &deps,
                                 DiagnosticEngine &diag) {
  const CorePort *clkPort = findClockInfraPort(mod);
  if (clkPort == nullptr)
    return true;
  const std::string &clkName = clkPort->name;
  auto sigReadsClk = [&](const std::string &sig) {
    const std::string &eff = sig.empty() ? mod.config.resetName : sig;
    return eff == clkName || deps.wireDependsOnInput(eff, clkName);
  };

  for (const auto &r : mod.registers) {
    if (deps.guardedListDependsOnInput(r.writes, clkName) ||
        deps.guardedListDependsOnInput(r.rawFsmTransitions, clkName) ||
        (r.hasReset && sigReadsClk(r.resetSignal))) {
      diag.warning("V6100", "verify", r.loc,
                   "clock signal '" + formatVerifyDisplayName(clkName) +
                       "' used as data in sequential update of '" +
                       formatVerifyDisplayName(r.name, r.displayName) +
                       "' is not modeled by single-edge equivalence miter");
      return false;
    }
  }
  for (const auto &m : mod.memories) {
    bool memHit = m.hasReset && sigReadsClk(m.resetSignal);
    for (const auto &wr : m.writes) {
      if ((wr.guard && deps.exprDependsOnInput(*wr.guard, clkName)) ||
          (wr.addr && deps.exprDependsOnInput(*wr.addr, clkName)) ||
          (wr.data && deps.exprDependsOnInput(*wr.data, clkName))) {
        memHit = true;
        break;
      }
    }
    if (memHit) {
      diag.warning("V6100", "verify", m.loc,
                   "clock signal '" + formatVerifyDisplayName(clkName) +
                       "' used as data in sequential update of memory '" +
                       formatVerifyDisplayName(m.name) +
                       "' is not modeled by single-edge equivalence miter");
      return false;
    }
  }
  return true;
}

bool checkModuleResetModelable(const CoreModule &mod,
                               SignalDependencyGraph &deps,
                               DiagnosticEngine &diag) {
  for (const auto &r : mod.registers) {
    if (!r.hasInit || !r.hasReset)
      continue;
    if (r.initHasZ) {
      diag.warning("V6100", "verify", r.loc,
                   "high-impedance reset value on register '" +
                       formatVerifyDisplayName(r.name, r.displayName) +
                       "' is not modeled in equivalence miter");
      return false;
    }
    if (mod.config.resetMode != ResetMode::Async)
      continue;
    const std::string &rstName =
        r.resetSignal.empty() ? mod.config.resetName : r.resetSignal;
    if (deps.wireMap.count(rstName) > 0U && deps.wireDependsOnState(rstName)) {
      diag.warning("V6100", "verify", r.loc,
                   "state-derived asynchronous reset '" +
                       formatVerifyDisplayName(rstName) +
                       "' is not modeled by cycle-based equivalence miter");
      return false;
    }
  }
  return true;
}

bool checkModuleSingleClockDomain(const CoreModule &mod,
                                  DiagnosticEngine &diag) {
  if (!mod.externalInstances.empty()) {
    const auto &ext = mod.externalInstances.front();
    const std::string &inst =
        ext.instName.empty() ? ext.moduleName : ext.instName;
    diag.warning("V6100", "verify", ext.loc,
                 "external module instance '" + formatVerifyDisplayName(inst) +
                     "' has unmodeled behavior in equivalence miter");
    return false;
  }

  SignalDependencyGraph deps(mod);
  for (const auto &r : mod.registers) {
    if (!resolvesToDefaultModuleClock(mod, r.clockSignal, deps.wireMap)) {
      diag.warning("V6100", "verify", r.loc,
                   "derived/multi-clock domain '" +
                       formatVerifyDisplayName(r.clockSignal) +
                       "' is not modeled by single-clock equivalence miter");
      return false;
    }
  }
  for (const auto &m : mod.memories) {
    if (!resolvesToDefaultModuleClock(mod, m.clockSignal, deps.wireMap)) {
      diag.warning("V6100", "verify", m.loc,
                   "derived/multi-clock domain '" +
                       formatVerifyDisplayName(m.clockSignal) +
                       "' is not modeled by single-clock equivalence miter");
      return false;
    }
  }
  return checkClockNotReadInSeqState(mod, deps, diag) &&
         checkModuleResetModelable(mod, deps, diag);
}

struct MiterInterface {
  std::vector<const CorePort *> sharedInputs;
  std::vector<const CorePort *> outputs;
  std::vector<const CorePort *> inouts;
};

struct MiterPairContext {
  const CoreModule &lhsMod;
  const CoreModule &rhsMod;
  const MiterInterface &iface;
};

std::vector<const CorePort *> collectUserPorts(const CoreModule &mod) {
  std::vector<const CorePort *> out;
  out.reserve(mod.ports.size());
  for (const auto &p : mod.ports) {
    if (!isInfraPort(mod, p))
      out.push_back(&p);
  }
  return out;
}

void classifyMatchedPort(const CorePort &p, MiterInterface &iface) {
  if (p.dir == CorePort::Dir::Input) {
    iface.sharedInputs.push_back(&p);
  } else if (p.dir == CorePort::Dir::Output) {
    iface.outputs.push_back(&p);
  } else {
    iface.sharedInputs.push_back(&p);
    iface.inouts.push_back(&p);
  }
}

bool checkPortCompatibility(const CoreModule &lhsMod, const CoreModule &rhsMod,
                            MiterInterface &ifaceOut, DiagnosticEngine &diag) {
  // @req NSX-0.1-003
  // @req NSX-0.1-004
  auto lhsUser = collectUserPorts(lhsMod);
  auto rhsUser = collectUserPorts(rhsMod);

  std::unordered_map<std::string, const CorePort *> rhsMap;
  rhsMap.reserve(rhsUser.size());
  for (const auto *rp : rhsUser)
    rhsMap[rp->name] = rp;

  std::unordered_set<std::string> seenLhs;
  seenLhs.reserve(lhsUser.size());
  bool ok = true;

  for (const auto *lp : lhsUser) {
    seenLhs.insert(lp->name);
    auto it = rhsMap.find(lp->name);
    if (it == rhsMap.end()) {
      diag.error("V6101", "verify", lp->loc,
                 "external port '" + lp->name + "' in module '" + lhsMod.name +
                     "' is missing in module '" + rhsMod.name + "'",
                 "NSX-0.1-003");
      ok = false;
      continue;
    }
    const CorePort *rp = it->second;
    if (lp->dir != rp->dir) {
      diag.error("V6101", "verify", rp->loc,
                 "external port '" + lp->name + "' direction mismatch: '" +
                     portDirLabel(lp->dir) + "' in '" + lhsMod.name +
                     "' vs '" + portDirLabel(rp->dir) + "' in '" +
                     rhsMod.name + "'",
                 "NSX-0.1-003");
      ok = false;
    }
    if (lp->width != rp->width) {
      diag.error("V6102", "verify", rp->loc,
                 "external port '" + lp->name + "' bit-width mismatch: " +
                     std::to_string(lp->width) + " in '" + lhsMod.name +
                     "' vs " + std::to_string(rp->width) + " in '" +
                     rhsMod.name + "'",
                 "NSX-0.1-004");
      ok = false;
    }
    if (ok)
      classifyMatchedPort(*lp, ifaceOut);
  }

  for (const auto *rp : rhsUser) {
    if (seenLhs.count(rp->name) == 0U) {
      diag.error("V6101", "verify", rp->loc,
                 "external port '" + rp->name + "' in module '" + rhsMod.name +
                     "' is missing in module '" + lhsMod.name + "'",
                 "NSX-0.1-003");
      ok = false;
    }
  }
  return ok;
}

const CoreOutput *findInoutEntry(const CoreModule &mod,
                                 const std::string &name) {
  for (const auto &io : mod.inouts) {
    if (io.name == name)
      return &io;
  }
  return nullptr;
}

struct MiterInoutCycleTerms {
  std::string name;
  unsigned width = 1;
  SMTInoutMasks lhsMasks;
  SMTInoutMasks rhsMasks;
  bitwuzla::Term diffTerm;
};

struct MiterSession {
  bitwuzla::TermManager tm;
  SMTEncoder lhsEnc;
  SMTEncoder rhsEnc;
  std::vector<bitwuzla::Term> miterConstraints;
  std::vector<bitwuzla::Term> cycleBadTerms;
  std::vector<std::vector<MiterInoutCycleTerms>> cycleInouts;

  MiterSession() : lhsEnc(tm), rhsEnc(tm) {}
};

void addSharedClockConstraints(const CoreModule &lhsMod,
                               const CoreModule &rhsMod, unsigned numCycles,
                               MiterSession &ms) {
  const CorePort *lhsClk = findClockInfraPort(lhsMod);
  const CorePort *rhsClk = findClockInfraPort(rhsMod);
  if (lhsClk == nullptr || rhsClk == nullptr)
    return;
  for (unsigned c = 0; c < numCycles; ++c) {
    if (ms.lhsEnc.hasSignal(c, lhsClk->name) &&
        ms.rhsEnc.hasSignal(c, rhsClk->name)) {
      ms.miterConstraints.push_back(ms.tm.mk_term(
          bitwuzla::Kind::EQUAL, {ms.lhsEnc.getSignalTerm(c, lhsClk->name),
                                  ms.rhsEnc.getSignalTerm(c, rhsClk->name)}));
    }
  }
}

void addSharedResetConstraints(const CoreModule &lhsMod,
                               const CoreModule &rhsMod, unsigned numCycles,
                               MiterSession &ms) {
  const CorePort *lhsRst = findResetInfraPort(lhsMod);
  const CorePort *rhsRst = findResetInfraPort(rhsMod);
  if (lhsRst == nullptr || rhsRst == nullptr)
    return;
  for (unsigned c = 0; c < numCycles; ++c) {
    DualBool lAct = ms.lhsEnc.getResetActive(c, lhsRst->name);
    DualBool rAct = ms.rhsEnc.getResetActive(c, rhsRst->name);
    ms.miterConstraints.push_back(
        ms.tm.mk_term(bitwuzla::Kind::EQUAL, {lAct.term, rAct.term}));
  }
}

void addSharedInputConstraints(const MiterInterface &iface, unsigned numCycles,
                               MiterSession &ms) {
  for (unsigned c = 0; c < numCycles; ++c) {
    for (const auto *p : iface.sharedInputs) {
      if (ms.lhsEnc.hasSignal(c, p->name) && ms.rhsEnc.hasSignal(c, p->name)) {
        ms.miterConstraints.push_back(ms.tm.mk_term(
            bitwuzla::Kind::EQUAL, {ms.lhsEnc.getSignalTerm(c, p->name),
                                    ms.rhsEnc.getSignalTerm(c, p->name)}));
      }
      if (p->dir == CorePort::Dir::Inout &&
          ms.lhsEnc.hasInoutExtOe(c, p->name) &&
          ms.rhsEnc.hasInoutExtOe(c, p->name)) {
        ms.miterConstraints.push_back(ms.tm.mk_term(
            bitwuzla::Kind::EQUAL, {ms.lhsEnc.getInoutExtOeTerm(c, p->name),
                                    ms.rhsEnc.getInoutExtOeTerm(c, p->name)}));
      }
    }
  }
}

MiterInoutCycleTerms buildInoutCycleDiff(const CoreModule &lhsMod,
                                         const CoreModule &rhsMod,
                                         const CorePort &port, unsigned cycle,
                                         MiterSession &ms) {
  CoreOutput emptyIo;
  emptyIo.name = port.name;
  emptyIo.width = port.width;
  const CoreOutput *lIo = findInoutEntry(lhsMod, port.name);
  const CoreOutput *rIo = findInoutEntry(rhsMod, port.name);

  MiterInoutCycleTerms entry;
  entry.name = port.name;
  entry.width = port.width;
  entry.lhsMasks =
      ms.lhsEnc.encodeInternalInoutMasks(lIo ? *lIo : emptyIo, cycle);
  entry.rhsMasks =
      ms.rhsEnc.encodeInternalInoutMasks(rIo ? *rIo : emptyIo, cycle);

  bitwuzla::Term eqOnes = ms.tm.mk_term(
      bitwuzla::Kind::EQUAL, {entry.lhsMasks.onesMask, entry.rhsMasks.onesMask});
  bitwuzla::Term eqZeros =
      ms.tm.mk_term(bitwuzla::Kind::EQUAL,
                    {entry.lhsMasks.zerosMask, entry.rhsMasks.zerosMask});
  bitwuzla::Term sameMasks =
      ms.tm.mk_term(bitwuzla::Kind::AND, {eqOnes, eqZeros});
  entry.diffTerm = ms.tm.mk_term(bitwuzla::Kind::NOT, {sameMasks});

  std::string resWire = port.name + "__resolved";
  if (ms.lhsEnc.hasSignal(cycle, resWire) &&
      ms.rhsEnc.hasSignal(cycle, resWire)) {
    bitwuzla::Term sameRes =
        ms.tm.mk_term(bitwuzla::Kind::EQUAL,
                      {ms.lhsEnc.getSignalTerm(cycle, resWire),
                       ms.rhsEnc.getSignalTerm(cycle, resWire)});
    ms.miterConstraints.push_back(
        ms.tm.mk_term(bitwuzla::Kind::IMPLIES, {sameMasks, sameRes}));
  }
  return entry;
}

bool hasAnyMemInitZ(const CoreMem &m) {
  return std::any_of(m.initHasZVals.begin(), m.initHasZVals.end(),
                     [](bool z) { return z; });
}

bool canPairInitialMemState(const CoreMem &lm, const CoreMem &rm) {
  if (lm.depth != rm.depth || lm.width != rm.width || lm.hasInit != rm.hasInit)
    return false;
  if (!lm.hasInit)
    return true;
  return !hasAnyMemInitZ(lm) && !hasAnyMemInitZ(rm) &&
         lm.initHexVals == rm.initHexVals;
}

void addSharedInitialStateConstraints(const CoreModule &lhsMod,
                                      const CoreModule &rhsMod,
                                      MiterSession &ms) {
  std::unordered_map<std::string, const CoreReg *> rhsRegs;
  rhsRegs.reserve(rhsMod.registers.size());
  for (const auto &rr : rhsMod.registers)
    rhsRegs[rr.name] = &rr;

  for (const auto &lr : lhsMod.registers) {
    if (lr.hasInit || lr.powerOnZero)
      continue;
    auto rit = rhsRegs.find(lr.name);
    if (rit == rhsRegs.end())
      continue;
    const CoreReg &rr = *rit->second;
    if (rr.hasInit || rr.powerOnZero || lr.width != rr.width)
      continue;
    if (ms.lhsEnc.hasSignal(0U, lr.name) && ms.rhsEnc.hasSignal(0U, rr.name)) {
      ms.miterConstraints.push_back(
          ms.tm.mk_term(bitwuzla::Kind::EQUAL,
                        {ms.lhsEnc.getSignalTerm(0U, lr.name),
                         ms.rhsEnc.getSignalTerm(0U, rr.name)}));
    }
  }

  std::unordered_map<std::string, const CoreMem *> rhsMems;
  rhsMems.reserve(rhsMod.memories.size());
  for (const auto &rm : rhsMod.memories)
    rhsMems[rm.name] = &rm;

  for (const auto &lm : lhsMod.memories) {
    auto mit = rhsMems.find(lm.name);
    if (mit == rhsMems.end())
      continue;
    const CoreMem &rm = *mit->second;
    if (!canPairInitialMemState(lm, rm))
      continue;
    if (ms.lhsEnc.hasMemory(0U, lm.name) && ms.rhsEnc.hasMemory(0U, rm.name) &&
        ms.lhsEnc.getMemoryAddrWidth(lm.name) ==
            ms.rhsEnc.getMemoryAddrWidth(rm.name)) {
      ms.miterConstraints.push_back(
          ms.tm.mk_term(bitwuzla::Kind::EQUAL,
                        {ms.lhsEnc.getMemoryTerm(0U, lm.name),
                         ms.rhsEnc.getMemoryTerm(0U, rm.name)}));
    }
  }
}

void buildMiterSession(const MiterPairContext &ctx, unsigned bound,
                       InitialStateMode initMode, MiterSession &ms) {
  SMTUnrollOptions lOpts;
  lOpts.bound = bound;
  lOpts.initialMode = initMode;
  lOpts.constrainResetInactive = false;
  lOpts.symbolPrefix = "lhs_";
  ms.lhsEnc.unrollModule(ctx.lhsMod, lOpts);

  SMTUnrollOptions rOpts = lOpts;
  rOpts.symbolPrefix = "rhs_";
  ms.rhsEnc.unrollModule(ctx.rhsMod, rOpts);

  const unsigned nCyc = bound + 1U;
  ms.miterConstraints.insert(ms.miterConstraints.end(),
                             ms.lhsEnc.constraints().begin(),
                             ms.lhsEnc.constraints().end());
  ms.miterConstraints.insert(ms.miterConstraints.end(),
                             ms.rhsEnc.constraints().begin(),
                             ms.rhsEnc.constraints().end());

  if (initMode == InitialStateMode::ResetInit)
    addSharedInitialStateConstraints(ctx.lhsMod, ctx.rhsMod, ms);
  addSharedClockConstraints(ctx.lhsMod, ctx.rhsMod, nCyc, ms);
  addSharedResetConstraints(ctx.lhsMod, ctx.rhsMod, nCyc, ms);

  ms.cycleInouts.resize(nCyc);
  ms.cycleBadTerms.reserve(nCyc);
  for (unsigned c = 0; c < nCyc; ++c) {
    std::vector<bitwuzla::Term> diffs;
    diffs.reserve(ctx.iface.outputs.size() + ctx.iface.inouts.size());
    for (const auto *op : ctx.iface.outputs) {
      bitwuzla::Term lOut = ms.lhsEnc.hasSignal(c, op->name)
                                ? ms.lhsEnc.getSignalTerm(c, op->name)
                                : ms.lhsEnc.makeConstBits(op->width, "0").term;
      bitwuzla::Term rOut = ms.rhsEnc.hasSignal(c, op->name)
                                ? ms.rhsEnc.getSignalTerm(c, op->name)
                                : ms.rhsEnc.makeConstBits(op->width, "0").term;
      diffs.push_back(ms.tm.mk_term(bitwuzla::Kind::DISTINCT, {lOut, rOut}));
    }
    ms.cycleInouts[c].reserve(ctx.iface.inouts.size());
    for (const auto *io : ctx.iface.inouts) {
      auto ioEntry = buildInoutCycleDiff(ctx.lhsMod, ctx.rhsMod, *io, c, ms);
      diffs.push_back(ioEntry.diffTerm);
      ms.cycleInouts[c].push_back(std::move(ioEntry));
    }
    if (diffs.empty())
      ms.cycleBadTerms.push_back(ms.tm.mk_false());
    else if (diffs.size() == 1U)
      ms.cycleBadTerms.push_back(diffs[0]);
    else
      ms.cycleBadTerms.push_back(ms.tm.mk_term(bitwuzla::Kind::OR, diffs));
  }
  addSharedInputConstraints(ctx.iface, nCyc, ms);
}

bool moduleHasState(const CoreModule &mod) {
  return !mod.registers.empty() || !mod.memories.empty();
}

std::string formatTriStateMaskBits(const std::string &onesBin,
                                   const std::string &zerosBin) {
  std::string out(onesBin.size(), 'z');
  for (size_t i = 0; i < onesBin.size() && i < zerosBin.size(); ++i) {
    const bool isOne = onesBin[i] == '1';
    const bool isZero = zerosBin[i] == '1';
    if (isOne && isZero)
      out[i] = 'x';
    else if (isOne)
      out[i] = '1';
    else if (isZero)
      out[i] = '0';
  }
  return out;
}

std::string triStateToHexOrRaw(const std::string &bits) {
  if (bits.find('z') != std::string::npos ||
      bits.find('x') != std::string::npos) {
    return bits;
  }
  return binToLowerHexString(bits);
}

void collectDivergedOutputs(const MiterInterface &iface, const MiterSession &ms,
                            bitwuzla::Bitwuzla &solver, unsigned badCycle,
                            std::vector<EquivDivergedOutput> &out) {
  for (const auto *op : iface.outputs) {
    std::string lBin =
        ms.lhsEnc.hasSignal(badCycle, op->name)
            ? solver.get_value(ms.lhsEnc.getSignalTerm(badCycle, op->name))
                  .value<std::string>(2)
            : std::string(std::max(1U, op->width), '0');
    std::string rBin =
        ms.rhsEnc.hasSignal(badCycle, op->name)
            ? solver.get_value(ms.rhsEnc.getSignalTerm(badCycle, op->name))
                  .value<std::string>(2)
            : std::string(std::max(1U, op->width), '0');
    if (lBin != rBin) {
      out.push_back({op->name, op->width, lBin, binToLowerHexString(lBin), rBin,
                     binToLowerHexString(rBin)});
    }
  }
  for (const auto &io : ms.cycleInouts[badCycle]) {
    std::string lOnes =
        solver.get_value(io.lhsMasks.onesMask).value<std::string>(2);
    std::string lZeros =
        solver.get_value(io.lhsMasks.zerosMask).value<std::string>(2);
    std::string rOnes =
        solver.get_value(io.rhsMasks.onesMask).value<std::string>(2);
    std::string rZeros =
        solver.get_value(io.rhsMasks.zerosMask).value<std::string>(2);
    if (lOnes != rOnes || lZeros != rZeros) {
      std::string lBits = formatTriStateMaskBits(lOnes, lZeros);
      std::string rBits = formatTriStateMaskBits(rOnes, rZeros);
      out.push_back({io.name, io.width, lBits, triStateToHexOrRaw(lBits), rBits,
                     triStateToHexOrRaw(rBits)});
    }
  }
}

void extractEncoderSignalTrace(
    const SMTEncoder &enc, bitwuzla::Bitwuzla &solver, unsigned maxCycle,
    const std::string &rawName, CounterexampleSignalTrace &sig,
    const std::vector<std::string> *fsmNames = nullptr) {
  sig.cycleBinValues.reserve(maxCycle + 1U);
  sig.cycleHexValues.reserve(maxCycle + 1U);
  if (fsmNames != nullptr)
    sig.fsmStateNames.reserve(maxCycle + 1U);
  for (unsigned c = 0; c <= maxCycle; ++c) {
    std::string binVal(sig.width, '0');
    if (enc.hasSignal(c, rawName)) {
      binVal =
          solver.get_value(enc.getSignalTerm(c, rawName)).value<std::string>(2);
    }
    sig.cycleBinValues.push_back(binVal);
    sig.cycleHexValues.push_back(binToLowerHexString(binVal));
    if (fsmNames != nullptr) {
      uint64_t idx = binToUint64Value(binVal);
      sig.fsmStateNames.push_back(idx < fsmNames->size()
                                      ? (*fsmNames)[idx]
                                      : ("#" + std::to_string(idx)));
    }
  }
}

struct MiterModelView {
  const MiterSession &ms;
  bitwuzla::Bitwuzla &solver;
  unsigned cycle = 0;
};

const MiterInoutCycleTerms *
findCycleInoutTerms(const MiterSession &ms, unsigned cycle,
                    const std::string &portName) {
  if (cycle >= ms.cycleInouts.size())
    return nullptr;
  for (const auto &entry : ms.cycleInouts[cycle]) {
    if (entry.name == portName)
      return &entry;
  }
  return nullptr;
}

std::string evalSideInoutTriStateBits(const MiterModelView &view,
                                      const std::string &portName, bool isLhs,
                                      unsigned width) {
  const auto *io = findCycleInoutTerms(view.ms, view.cycle, portName);
  if (io == nullptr)
    return std::string(std::max(1U, width), 'z');
  const SMTInoutMasks &masks = isLhs ? io->lhsMasks : io->rhsMasks;
  std::string onesBin =
      view.solver.get_value(masks.onesMask).value<std::string>(2);
  std::string zerosBin =
      view.solver.get_value(masks.zerosMask).value<std::string>(2);
  return formatTriStateMaskBits(onesBin, zerosBin);
}

void extractSideInoutTrace(const MiterModelView &view,
                           const std::string &portName, bool isLhs,
                           CounterexampleSignalTrace &sig) {
  sig.cycleBinValues.reserve(view.cycle + 1U);
  sig.cycleHexValues.reserve(view.cycle + 1U);
  for (unsigned c = 0; c <= view.cycle; ++c) {
    std::string bits = evalSideInoutTriStateBits({view.ms, view.solver, c},
                                                 portName, isLhs, sig.width);
    sig.cycleBinValues.push_back(bits);
    sig.cycleHexValues.push_back(triStateToHexOrRaw(bits));
  }
}

void appendSideSignals(const CoreModule &mod, const MiterModelView &view,
                       bool isLhs,
                       std::vector<CounterexampleSignalTrace> &dest) {
  const SMTEncoder &enc = isLhs ? view.ms.lhsEnc : view.ms.rhsEnc;
  const std::string prefix = isLhs ? "lhs." : "rhs.";
  for (const auto &p : mod.ports) {
    if (p.dir != CorePort::Dir::Output && p.dir != CorePort::Dir::Inout)
      continue;
    CounterexampleSignalTrace st;
    st.name = prefix + p.name;
    st.displayName = prefix + formatVerifyDisplayName(p.name);
    st.kind = (p.dir == CorePort::Dir::Output) ? "output" : "inout";
    st.width = p.width;
    if (p.dir == CorePort::Dir::Inout) {
      extractSideInoutTrace(view, p.name, isLhs, st);
    } else {
      extractEncoderSignalTrace(enc, view.solver, view.cycle, p.name, st);
    }
    dest.push_back(std::move(st));
  }
  for (const auto &w : mod.wires) {
    if (w.name.rfind("__", 0) == 0 ||
        (w.name.size() > 10U &&
         w.name.compare(w.name.size() - 10U, 10U, "__resolved") == 0)) {
      continue;
    }
    CounterexampleSignalTrace st;
    st.name = prefix + w.name;
    st.displayName = prefix + formatVerifyDisplayName(w.name);
    st.kind = "wire";
    st.width = w.width;
    extractEncoderSignalTrace(enc, view.solver, view.cycle, w.name, st);
    dest.push_back(std::move(st));
  }
  for (const auto &r : mod.registers) {
    CounterexampleSignalTrace st;
    st.name = prefix + r.name;
    st.displayName = prefix + formatVerifyDisplayName(r.name, r.displayName);
    st.kind = r.isFsmState ? "fsm" : "reg";
    st.width = r.width;
    extractEncoderSignalTrace(enc, view.solver, view.cycle, r.name, st,
                              r.isFsmState ? &r.fsmStateNames : nullptr);
    dest.push_back(std::move(st));
  }
}

void fillSidePostEdgeValues(const CoreModule &mod, const MiterModelView &obs,
                            bool isLhs,
                            std::vector<CounterexampleSignalTrace> &sigs) {
  const SMTEncoder &obsEnc = isLhs ? obs.ms.lhsEnc : obs.ms.rhsEnc;
  const std::string prefix = isLhs ? "lhs." : "rhs.";
  std::unordered_map<std::string, const CoreReg *> regMap;
  for (const auto &r : mod.registers)
    regMap[r.name] = &r;

  for (auto &sig : sigs) {
    std::string raw = sig.name.substr(prefix.size());
    if (sig.kind == "inout") {
      sig.postEdgeBinValue =
          evalSideInoutTriStateBits(obs, raw, isLhs, sig.width);
    } else if (obsEnc.hasSignal(obs.cycle, raw)) {
      sig.postEdgeBinValue =
          obs.solver.get_value(obsEnc.getSignalTerm(obs.cycle, raw))
              .value<std::string>(2);
    } else if (!sig.cycleBinValues.empty()) {
      sig.postEdgeBinValue = sig.cycleBinValues.back();
    }
    if (sig.kind == "fsm") {
      auto it = regMap.find(raw);
      uint64_t idx = binToUint64Value(sig.postEdgeBinValue);
      sig.postEdgeFsmState =
          (it != regMap.end() && idx < it->second->fsmStateNames.size())
              ? it->second->fsmStateNames[idx]
              : ("#" + std::to_string(idx));
    }
  }
}

bool solveMiterPostEdgeObserver(const MiterSession &srcMs,
                                bitwuzla::Bitwuzla &srcSolver,
                                unsigned badCycle, MiterSession &obsMs,
                                bitwuzla::Bitwuzla &obsSolver) {
  constexpr unsigned kMaxPostEdgeRefineRounds = 64U;
  SMTEncoder::PostEdgePinState lhsPinState;
  SMTEncoder::PostEdgePinState rhsPinState;
  srcMs.lhsEnc.pinPostEdgeObserver(badCycle, srcSolver, obsMs.lhsEnc, obsSolver,
                                   &lhsPinState);
  srcMs.rhsEnc.pinPostEdgeObserver(badCycle, srcSolver, obsMs.rhsEnc, obsSolver,
                                   &rhsPinState);
  if (obsSolver.check_sat() != bitwuzla::Result::SAT)
    return false;
  for (unsigned round = 0; round <= kMaxPostEdgeRefineRounds; ++round) {
    bool changed = false;
    if (srcMs.lhsEnc.refinePostEdgeMemories(badCycle, srcSolver, obsMs.lhsEnc,
                                            obsSolver, lhsPinState)) {
      if (round == kMaxPostEdgeRefineRounds ||
          obsSolver.check_sat() != bitwuzla::Result::SAT) {
        return false;
      }
      changed = true;
    }
    if (srcMs.rhsEnc.refinePostEdgeMemories(badCycle, srcSolver, obsMs.rhsEnc,
                                            obsSolver, rhsPinState)) {
      if (round == kMaxPostEdgeRefineRounds ||
          obsSolver.check_sat() != bitwuzla::Result::SAT) {
        return false;
      }
      changed = true;
    }
    if (!changed)
      return true;
  }
  return false;
}

void populateEquivPostEdge(const MiterPairContext &ctx,
                           const MiterSession &srcMs,
                           bitwuzla::Bitwuzla &srcSolver, unsigned badCycle,
                           EquivCounterexample &cex) {
  if (!moduleHasState(ctx.lhsMod) && !moduleHasState(ctx.rhsMod))
    return;
  if (badCycle >= kMaxSmtUnrollBound)
    return;

  const unsigned obsCycle = badCycle + 1U;
  MiterSession obsMs;
  buildMiterSession(ctx, obsCycle, InitialStateMode::ResetInit, obsMs);
  bitwuzla::Options bOpts;
  bOpts.set(bitwuzla::Option::PRODUCE_MODELS, 1);
  bitwuzla::Bitwuzla obsSolver(obsMs.tm, bOpts);
  for (const auto &c : obsMs.miterConstraints)
    obsSolver.assert_formula(c);

  if (!solveMiterPostEdgeObserver(srcMs, srcSolver, badCycle, obsMs, obsSolver))
    return;

  cex.hasPostEdge = true;
  for (auto &inSig : cex.sharedInputs) {
    if (inSig.kind != "clock" && !inSig.cycleBinValues.empty())
      inSig.postEdgeBinValue = inSig.cycleBinValues.back();
  }
  MiterModelView obsView{obsMs, obsSolver, obsCycle};
  fillSidePostEdgeValues(ctx.lhsMod, obsView, true, cex.lhsSignals);
  fillSidePostEdgeValues(ctx.rhsMod, obsView, false, cex.rhsSignals);
  cex.postEdgeMiterDiff =
      obsSolver.get_value(obsMs.cycleBadTerms[obsCycle]).is_true() ? "1" : "0";
}

EquivCounterexample extractEquivCounterexample(const MiterPairContext &ctx,
                                               const MiterSession &ms,
                                               bitwuzla::Bitwuzla &solver,
                                               unsigned badCycle) {
  EquivCounterexample cex;
  cex.numCycles = badCycle + 1U;
  const CorePort *lhsClk = findClockInfraPort(ctx.lhsMod);
  const CorePort *rhsClk = findClockInfraPort(ctx.rhsMod);
  if (lhsClk != nullptr) {
    cex.clockName = lhsClk->name;
    cex.clockRisingEdge = (ctx.lhsMod.config.clockEdge == ClockEdge::Rising);
  } else if (rhsClk != nullptr) {
    cex.clockName = rhsClk->name;
    cex.clockRisingEdge = (ctx.rhsMod.config.clockEdge == ClockEdge::Rising);
  } else {
    cex.clockName = ctx.lhsMod.config.clockName;
    cex.clockRisingEdge = (ctx.lhsMod.config.clockEdge == ClockEdge::Rising);
  }
  const CorePort *lhsRst = findResetInfraPort(ctx.lhsMod);
  const CorePort *rhsRst = findResetInfraPort(ctx.rhsMod);
  if (lhsRst != nullptr) {
    cex.resetName = lhsRst->name;
    cex.resetActiveHigh =
        (ctx.lhsMod.config.resetPolarity == ResetPolarity::ActiveHigh);
  } else if (rhsRst != nullptr) {
    cex.resetName = rhsRst->name;
    cex.resetActiveHigh =
        (ctx.rhsMod.config.resetPolarity == ResetPolarity::ActiveHigh);
  } else {
    cex.resetName = ctx.lhsMod.config.resetName;
    cex.resetActiveHigh =
        (ctx.lhsMod.config.resetPolarity == ResetPolarity::ActiveHigh);
  }

  CounterexampleSignalTrace clkSig;
  clkSig.name = cex.clockName;
  clkSig.displayName = cex.clockName;
  clkSig.kind = "clock";
  clkSig.width = 1U;
  if (lhsClk != nullptr) {
    extractEncoderSignalTrace(ms.lhsEnc, solver, badCycle, lhsClk->name,
                              clkSig);
  } else if (rhsClk != nullptr) {
    extractEncoderSignalTrace(ms.rhsEnc, solver, badCycle, rhsClk->name,
                              clkSig);
  } else {
    std::string clkAct = cex.clockRisingEdge ? "1" : "0";
    clkSig.cycleBinValues.assign(cex.numCycles, clkAct);
    clkSig.cycleHexValues.assign(cex.numCycles, clkAct);
  }
  cex.sharedInputs.push_back(std::move(clkSig));

  CounterexampleSignalTrace rstSig;
  rstSig.name = cex.resetName;
  rstSig.displayName = cex.resetName;
  rstSig.kind = "reset";
  rstSig.width = 1U;
  if (lhsRst != nullptr) {
    extractEncoderSignalTrace(ms.lhsEnc, solver, badCycle, lhsRst->name,
                              rstSig);
  } else if (rhsRst != nullptr) {
    extractEncoderSignalTrace(ms.rhsEnc, solver, badCycle, rhsRst->name,
                              rstSig);
  } else {
    std::string rstInactive = cex.resetActiveHigh ? "0" : "1";
    rstSig.cycleBinValues.assign(cex.numCycles, rstInactive);
    rstSig.cycleHexValues.assign(cex.numCycles, rstInactive);
  }
  cex.sharedInputs.push_back(std::move(rstSig));

  for (const auto *p : ctx.iface.sharedInputs) {
    CounterexampleSignalTrace st;
    st.name = p->name;
    st.displayName = formatVerifyDisplayName(p->name);
    st.kind = (p->dir == CorePort::Dir::Input) ? "input" : "inout";
    st.width = p->width;
    extractEncoderSignalTrace(ms.lhsEnc, solver, badCycle, p->name, st);
    cex.sharedInputs.push_back(std::move(st));
  }

  cex.miterDiffBits.assign(cex.numCycles, "0");
  cex.miterDiffBits[badCycle] = "1";

  MiterModelView modelView{ms, solver, badCycle};
  appendSideSignals(ctx.lhsMod, modelView, true, cex.lhsSignals);
  appendSideSignals(ctx.rhsMod, modelView, false, cex.rhsSignals);
  populateEquivPostEdge(ctx, ms, solver, badCycle, cex);
  return cex;
}

struct CandidateInvariant {
  bool isFsmRange = false;
  bool isLhsFsm = false;
  bool isMemEq = false;
  std::string lhsReg;
  std::string rhsReg;
  unsigned width = 1;
  uint64_t fsmBound = 0;
};

bitwuzla::Term encodeInvariantAtCycle(const CandidateInvariant &inv,
                                      unsigned cycle, MiterSession &ms) {
  if (inv.isMemEq) {
    return ms.tm.mk_term(bitwuzla::Kind::EQUAL,
                         {ms.lhsEnc.getMemoryTerm(cycle, inv.lhsReg),
                          ms.rhsEnc.getMemoryTerm(cycle, inv.rhsReg)});
  }
  if (inv.isFsmRange) {
    SMTEncoder &enc = inv.isLhsFsm ? ms.lhsEnc : ms.rhsEnc;
    unsigned cmpW = std::max(inv.width + 1U, 32U);
    DualTerm regVal =
        enc.resizeBv(enc.getSignalDual(cycle, inv.lhsReg), cmpW, false);
    std::ostringstream hexOs;
    hexOs << std::hex << inv.fsmBound;
    DualTerm lim = enc.makeConstBits(cmpW, hexOs.str());
    return ms.tm.mk_term(bitwuzla::Kind::BV_ULT, {regVal.term, lim.term});
  }
  return ms.tm.mk_term(bitwuzla::Kind::EQUAL,
                       {ms.lhsEnc.getSignalTerm(cycle, inv.lhsReg),
                        ms.rhsEnc.getSignalTerm(cycle, inv.rhsReg)});
}

void collectBaseValidMemInvariants(const CoreModule &lhsMod,
                                   const CoreModule &rhsMod,
                                   MiterSession &bmcMs,
                                   bitwuzla::Bitwuzla &bmcSolver,
                                   std::vector<CandidateInvariant> &out) {
  size_t memPairsChecked = 0;
  for (const auto &lm : lhsMod.memories) {
    if (!bmcMs.lhsEnc.hasMemory(0U, lm.name))
      continue;
    unsigned lAddrW = bmcMs.lhsEnc.getMemoryAddrWidth(lm.name);
    for (const auto &rm : rhsMod.memories) {
      if (lm.width != rm.width || lm.depth != rm.depth)
        continue;
      if (!bmcMs.rhsEnc.hasMemory(0U, rm.name) ||
          lAddrW != bmcMs.rhsEnc.getMemoryAddrWidth(rm.name)) {
        continue;
      }
      if (memPairsChecked >= 64U && lm.name != rm.name)
        continue;
      ++memPairsChecked;
      CandidateInvariant cand{false,   false,   true,    lm.name,
                              rm.name, lm.width, 0U};
      bitwuzla::Term bad0 = bmcMs.tm.mk_term(
          bitwuzla::Kind::NOT, {encodeInvariantAtCycle(cand, 0U, bmcMs)});
      if (bmcSolver.check_sat({bad0}) != bitwuzla::Result::SAT)
        out.push_back(std::move(cand));
    }
  }
}

void collectBaseValidInvariants(const CoreModule &lhsMod,
                                const CoreModule &rhsMod, MiterSession &bmcMs,
                                bitwuzla::Bitwuzla &bmcSolver,
                                std::vector<CandidateInvariant> &out) {
  auto addFsmRanges = [&](const CoreModule &mod, bool isLhs) {
    for (const auto &r : mod.registers) {
      if (!r.isFsmState || r.fsmStateNames.empty())
        continue;
      CandidateInvariant cand{true,   isLhs,  false, r.name,
                              "",     r.width, r.fsmStateNames.size()};
      bitwuzla::Term bad0 = bmcMs.tm.mk_term(
          bitwuzla::Kind::NOT, {encodeInvariantAtCycle(cand, 0U, bmcMs)});
      if (bmcSolver.check_sat({bad0}) != bitwuzla::Result::SAT)
        out.push_back(std::move(cand));
    }
  };
  addFsmRanges(lhsMod, true);
  addFsmRanges(rhsMod, false);

  size_t regPairsChecked = 0;
  for (const auto &lr : lhsMod.registers) {
    for (const auto &rr : rhsMod.registers) {
      if (lr.width != rr.width)
        continue;
      if (regPairsChecked >= 256U && lr.name != rr.name)
        continue;
      ++regPairsChecked;
      CandidateInvariant cand{false,   false,   false,   lr.name,
                              rr.name, lr.width, 0U};
      bitwuzla::Term bad0 = bmcMs.tm.mk_term(
          bitwuzla::Kind::NOT, {encodeInvariantAtCycle(cand, 0U, bmcMs)});
      if (bmcSolver.check_sat({bad0}) != bitwuzla::Result::SAT)
        out.push_back(std::move(cand));
    }
  }
  collectBaseValidMemInvariants(lhsMod, rhsMod, bmcMs, bmcSolver, out);
}

std::vector<CandidateInvariant>
discoverInductiveInvariants(const MiterPairContext &ctx,
                            const std::vector<CandidateInvariant> &seedCands) {
  std::vector<CandidateInvariant> active = seedCands;
  if (active.empty())
    return active;

  MiterSession stepMs;
  buildMiterSession(ctx, 1U, InitialStateMode::Unconstrained, stepMs);
  bitwuzla::Options bOpts;
  bOpts.set(bitwuzla::Option::PRODUCE_MODELS, 1);
  bitwuzla::Bitwuzla solver(stepMs.tm, bOpts);
  for (const auto &c : stepMs.miterConstraints)
    solver.assert_formula(c);

  bool changed = true;
  while (changed && !active.empty()) {
    changed = false;
    std::vector<bitwuzla::Term> assumps;
    assumps.reserve(active.size() + 1U);
    std::vector<bitwuzla::Term> nextTerms;
    nextTerms.reserve(active.size());
    for (const auto &inv : active) {
      assumps.push_back(encodeInvariantAtCycle(inv, 0U, stepMs));
      nextTerms.push_back(encodeInvariantAtCycle(inv, 1U, stepMs));
    }

    bitwuzla::Term allNext = (nextTerms.size() == 1U)
                                 ? nextTerms[0]
                                 : stepMs.tm.mk_term(bitwuzla::Kind::AND,
                                                     nextTerms);
    assumps.push_back(stepMs.tm.mk_term(bitwuzla::Kind::NOT, {allNext}));
    if (solver.check_sat(assumps) != bitwuzla::Result::SAT)
      break;

    std::vector<CandidateInvariant> kept;
    kept.reserve(active.size());
    for (size_t i = 0; i < active.size(); ++i) {
      if (solver.get_value(nextTerms[i]).is_true())
        kept.push_back(std::move(active[i]));
      else
        changed = true;
    }
    active = std::move(kept);
  }
  return active;
}

bitwuzla::Term buildJointStateDistinctTerm(const CoreModule &lhsMod,
                                           const CoreModule &rhsMod,
                                           MiterSession &ms, unsigned c1,
                                           unsigned c2) {
  std::vector<bitwuzla::Term> eqs;
  eqs.reserve(lhsMod.registers.size() + lhsMod.memories.size() +
              rhsMod.registers.size() + rhsMod.memories.size());
  ms.lhsEnc.appendStateEqualityTerms(c1, c2, eqs);
  ms.rhsEnc.appendStateEqualityTerms(c1, c2, eqs);
  if (eqs.empty())
    return ms.tm.mk_true();
  bitwuzla::Term allEq =
      (eqs.size() == 1U) ? eqs[0] : ms.tm.mk_term(bitwuzla::Kind::AND, eqs);
  return ms.tm.mk_term(bitwuzla::Kind::NOT, {allEq});
}

bool runEquivKInduction(const MiterPairContext &ctx, unsigned maxBound,
                        const std::vector<CandidateInvariant> &invariants,
                        unsigned &depthOut) {
  const bool hasState =
      moduleHasState(ctx.lhsMod) || moduleHasState(ctx.rhsMod);
  if (!hasState) {
    depthOut = 0U;
    return true;
  }

  MiterSession indMs;
  buildMiterSession(ctx, maxBound, InitialStateMode::Unconstrained, indMs);
  bitwuzla::Options bOpts;
  bitwuzla::Bitwuzla solver(indMs.tm, bOpts);
  for (const auto &c : indMs.miterConstraints)
    solver.assert_formula(c);

  for (unsigned c = 0; c <= maxBound; ++c) {
    for (const auto &inv : invariants)
      solver.assert_formula(encodeInvariantAtCycle(inv, c, indMs));
  }

  for (unsigned k = 0; k <= maxBound; ++k) {
    if (k > 0U) {
      for (unsigned i = 0; i < k; ++i) {
        solver.assert_formula(
            buildJointStateDistinctTerm(ctx.lhsMod, ctx.rhsMod, indMs, i, k));
      }
      solver.assert_formula(
          indMs.tm.mk_term(bitwuzla::Kind::NOT, {indMs.cycleBadTerms[k - 1U]}));
    }
    if (solver.check_sat({indMs.cycleBadTerms[k]}) != bitwuzla::Result::SAT) {
      depthOut = k;
      return true;
    }
  }
  return false;
}

SourceLoc pickDivergenceDiagLoc(const CoreModule &rhsMod,
                                const std::vector<EquivDivergedOutput> &divs) {
  if (!divs.empty()) {
    for (const auto &p : rhsMod.ports) {
      if (p.name == divs.front().name && !p.loc.file.empty())
        return p.loc;
    }
  }
  for (const auto &p : rhsMod.ports) {
    if (!p.loc.file.empty())
      return p.loc;
  }
  return {};
}

void addEquivOutcomeDiagnostic(EquivCheckResult &res,
                               const CoreModule &rhsMod) {
  DiagnosticEngine eng;
  if (res.status == EquivStatus::NotEquivalent) {
    std::ostringstream msg;
    msg << "circuits '" << res.lhsModuleName << "' and '" << res.rhsModuleName
        << "' diverge at cycle " << res.violationCycle;
    if (!res.divergedOutputs.empty()) {
      const auto &d0 = res.divergedOutputs.front();
      msg << " on output '" << d0.name << "' (lhs=0x" << d0.lhsHex
          << ", rhs=0x" << d0.rhsHex << ")";
    }
    eng.error("V6103", "verify",
              pickDivergenceDiagLoc(rhsMod, res.divergedOutputs), msg.str());
  } else if (res.status == EquivStatus::Inconclusive) {
    std::ostringstream msg;
    msg << "equivalence k-induction inconclusive at bound " << res.boundChecked
        << " between '" << res.lhsModuleName << "' and '" << res.rhsModuleName
        << "' (no divergence up to cycle " << res.boundChecked << ")";
    eng.warning("V6100", "verify", pickDivergenceDiagLoc(rhsMod, {}),
                msg.str());
  }
  for (auto &d : eng.diags)
    res.diagnostics.push_back(std::move(d));
}

struct ScopedVcdBuilder {
  size_t nextId = 0;
  std::vector<VcdSignalItem> allItems;
  std::vector<size_t> sharedIndices;
  std::vector<size_t> lhsIndices;
  std::vector<size_t> rhsIndices;
};

std::string allocScopeUniqueVcdName(const std::string &base,
                                    std::set<std::string> &used) {
  std::string clean = sanitizeVcdIdentifier(base);
  if (used.insert(clean).second)
    return clean;
  for (unsigned suffix = 1U;; ++suffix) {
    std::string cand = clean + "_" + std::to_string(suffix);
    if (used.insert(cand).second)
      return cand;
  }
}

std::string stripSidePrefix(const std::string &s, const std::string &prefix) {
  if (!prefix.empty() && s.rfind(prefix, 0) == 0)
    return s.substr(prefix.size());
  return s;
}

std::string chooseMiterDiffSignalName(const EquivCounterexample &cex) {
  std::unordered_set<std::string> reserved;
  auto reserveGroup = [&](const std::vector<CounterexampleSignalTrace> &grp) {
    for (const auto &s : grp) {
      if (!s.name.empty()) {
        reserved.insert(s.name);
        reserved.insert(sanitizeVcdIdentifier(s.name));
      }
      if (!s.displayName.empty()) {
        reserved.insert(s.displayName);
        reserved.insert(sanitizeVcdIdentifier(s.displayName));
      }
    }
  };
  reserveGroup(cex.sharedInputs);
  reserveGroup(cex.lhsSignals);
  reserveGroup(cex.rhsSignals);
  std::string base = "miter_diff";
  if (reserved.count(base) == 0U)
    return base;
  for (unsigned suffix = 1U;; ++suffix) {
    std::string cand = base + "_" + std::to_string(suffix);
    if (reserved.count(cand) == 0U)
      return cand;
  }
}

std::string pickPostEdgeBinValue(const CounterexampleSignalTrace &sig,
                                 unsigned width) {
  if (!sig.postEdgeBinValue.empty())
    return sig.postEdgeBinValue;
  if (!sig.cycleBinValues.empty())
    return sig.cycleBinValues.back();
  return std::string(width, '0');
}

VcdSignalItem buildMainVcdItem(const CounterexampleSignalTrace &sig,
                               const std::string &stripPrefix,
                               bool addPostEdge, ScopedVcdBuilder &b,
                               std::set<std::string> &used) {
  std::string rawDisp = sig.displayName.empty() ? sig.name : sig.displayName;
  std::string baseDisp = stripSidePrefix(rawDisp, stripPrefix);
  VcdSignalItem item;
  item.id = makeVcdIdentifierCode(b.nextId++);
  item.vcdType = (sig.kind == "reg" || sig.kind == "fsm") ? "reg" : "wire";
  item.name = allocScopeUniqueVcdName(baseDisp, used);
  item.width = std::max(1U, sig.width);
  item.isClock = (sig.kind == "clock");
  item.sampledClock = item.isClock && !sig.cycleBinValues.empty();
  item.cycleValues = sig.cycleBinValues;
  if (addPostEdge && (!item.isClock || item.sampledClock))
    item.cycleValues.push_back(pickPostEdgeBinValue(sig, item.width));
  return item;
}

void appendFsmStateVcdItem(const CounterexampleSignalTrace &sig,
                           const std::string &mainName, bool addPostEdge,
                           ScopedVcdBuilder &b, std::set<std::string> &used,
                           std::vector<size_t> &indices) {
  if (sig.kind != "fsm" || sig.fsmStateNames.empty())
    return;
  VcdSignalItem stItem;
  stItem.id = makeVcdIdentifierCode(b.nextId++);
  stItem.vcdType = "string";
  stItem.name = allocScopeUniqueVcdName(mainName + "_state", used);
  stItem.width = 1U;
  stItem.isString = true;
  stItem.cycleValues = sig.fsmStateNames;
  if (addPostEdge) {
    const std::string &postSt = !sig.postEdgeFsmState.empty()
                                    ? sig.postEdgeFsmState
                                    : sig.fsmStateNames.back();
    stItem.cycleValues.push_back(postSt);
  }
  indices.push_back(b.allItems.size());
  b.allItems.push_back(std::move(stItem));
}

void appendTraceListToScope(const std::vector<CounterexampleSignalTrace> &sigs,
                            const std::string &stripPrefix, bool addPostEdge,
                            ScopedVcdBuilder &b, std::vector<size_t> &indices,
                            std::set<std::string> &used) {
  for (const auto &sig : sigs) {
    VcdSignalItem item =
        buildMainVcdItem(sig, stripPrefix, addPostEdge, b, used);
    std::string mainName = item.name;
    indices.push_back(b.allItems.size());
    b.allItems.push_back(std::move(item));
    appendFsmStateVcdItem(sig, mainName, addPostEdge, b, used, indices);
  }
}

void writeSignalArrayJson(std::ostream &os,
                          const std::vector<CounterexampleSignalTrace> &sigs) {
  os << "[";
  for (size_t i = 0; i < sigs.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeCounterexampleSignalJson(os, sigs[i]);
  }
  os << "]";
}

void writeDivergedOutputsJson(std::ostream &os,
                              const std::vector<EquivDivergedOutput> &divs) {
  os << "[";
  for (size_t i = 0; i < divs.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &d = divs[i];
    os << "{"
       << "\"name\":\"" << jsonEscape(d.name) << "\","
       << "\"width\":" << d.width << ","
       << "\"lhs_bin\":\"" << jsonEscape(d.lhsBin) << "\","
       << "\"lhs_hex\":\"" << jsonEscape(d.lhsHex) << "\","
       << "\"rhs_bin\":\"" << jsonEscape(d.rhsBin) << "\","
       << "\"rhs_hex\":\"" << jsonEscape(d.rhsHex) << "\""
       << "}";
  }
  os << "]";
}

void writeCombinedFlatSignalsJson(std::ostream &os,
                                  const EquivCounterexample &cex) {
  os << "[";
  bool first = true;
  auto emitGroup = [&](const std::vector<CounterexampleSignalTrace> &grp) {
    for (const auto &s : grp) {
      if (!first)
        os << ",";
      first = false;
      writeCounterexampleSignalJson(os, s);
    }
  };
  emitGroup(cex.sharedInputs);

  const std::string diffName = chooseMiterDiffSignalName(cex);
  CounterexampleSignalTrace diffSig;
  diffSig.name = diffName;
  diffSig.displayName = diffName;
  diffSig.kind = "miter";
  diffSig.width = 1U;
  diffSig.cycleBinValues = cex.miterDiffBits;
  diffSig.cycleHexValues = cex.miterDiffBits;
  diffSig.postEdgeBinValue = cex.postEdgeMiterDiff;
  if (!first)
    os << ",";
  first = false;
  writeCounterexampleSignalJson(os, diffSig);

  emitGroup(cex.lhsSignals);
  emitGroup(cex.rhsSignals);
  os << "]";
}

bool writeCliPayload(const char *toolName, const std::string &dest,
                     const std::string &payload) {
  if (dest.empty())
    return true;
  if (dest == "-") {
    std::cout << payload;
    std::cout.flush();
    if (!std::cout) {
      std::cerr << toolName << ": failed writing to stdout\n";
      return false;
    }
    return true;
  }
  std::string err;
  if (!nsx::driver::writeTextFile(dest, payload, err)) {
    std::cerr << toolName << ": " << err << "\n";
    return false;
  }
  return true;
}

} // namespace

const char *equivStatusToString(EquivStatus status) {
  switch (status) {
  case EquivStatus::Equivalent:
    return "EQUIVALENT";
  case EquivStatus::Proved:
    return "PROVED";
  case EquivStatus::NotEquivalent:
    return "NOT_EQUIVALENT";
  case EquivStatus::Inconclusive:
    return "INCONCLUSIVE";
  case EquivStatus::PortMismatch:
    return "PORT_MISMATCH";
  }
  return "EQUIVALENT";
}

EquivCheckResult checkCoreModuleEquivalence(const CoreModule &lhsMod,
                                            const CoreModule &rhsMod,
                                            const EquivOptions &opts) {
  EquivCheckResult res;
  res.lhsModuleName = lhsMod.name;
  res.rhsModuleName = rhsMod.name;
  res.proveMode = opts.prove;
  res.bound = opts.bound;

  DiagnosticEngine portDiag;
  MiterInterface iface;
  if (!checkPortCompatibility(lhsMod, rhsMod, iface, portDiag)) {
    res.status = EquivStatus::PortMismatch;
    res.diagnostics = std::move(portDiag.diags);
    return res;
  }

  DiagnosticEngine clkDiag;
  bool lhsClkOk = checkModuleSingleClockDomain(lhsMod, clkDiag);
  bool rhsClkOk = checkModuleSingleClockDomain(rhsMod, clkDiag);
  if (lhsClkOk && rhsClkOk && moduleHasState(lhsMod) &&
      moduleHasState(rhsMod) &&
      lhsMod.config.clockEdge != rhsMod.config.clockEdge) {
    clkDiag.warning(
        "V6100", "verify", pickDivergenceDiagLoc(rhsMod, {}),
        "mismatched active clock edges between stateful modules are not "
        "modeled by single-edge equivalence miter");
    rhsClkOk = false;
  }
  if (!lhsClkOk || !rhsClkOk) {
    res.status = EquivStatus::Inconclusive;
    res.diagnostics = std::move(clkDiag.diags);
    return res;
  }

  MiterPairContext ctx{lhsMod, rhsMod, iface};
  MiterSession bmcMs;
  buildMiterSession(ctx, opts.bound, InitialStateMode::ResetInit, bmcMs);
  bitwuzla::Options bOpts;
  bOpts.set(bitwuzla::Option::PRODUCE_MODELS, 1);
  bitwuzla::Bitwuzla bmcSolver(bmcMs.tm, bOpts);
  for (const auto &c : bmcMs.miterConstraints)
    bmcSolver.assert_formula(c);

  res.boundChecked = opts.bound;
  bitwuzla::Term anyBad =
      (bmcMs.cycleBadTerms.size() == 1U)
          ? bmcMs.cycleBadTerms[0]
          : bmcMs.tm.mk_term(bitwuzla::Kind::OR, bmcMs.cycleBadTerms);

  if (bmcSolver.check_sat({anyBad}) == bitwuzla::Result::SAT) {
    res.status = EquivStatus::NotEquivalent;
    for (unsigned c = 0; c <= opts.bound; ++c) {
      if (bmcSolver.check_sat({bmcMs.cycleBadTerms[c]}) ==
          bitwuzla::Result::SAT) {
        res.violationCycle = c;
        collectDivergedOutputs(iface, bmcMs, bmcSolver, c, res.divergedOutputs);
        res.cex = extractEquivCounterexample(ctx, bmcMs, bmcSolver, c);
        break;
      }
    }
    addEquivOutcomeDiagnostic(res, rhsMod);
    return res;
  }

  if (!opts.prove) {
    res.status = EquivStatus::Equivalent;
    return res;
  }

  std::vector<CandidateInvariant> baseInvs;
  if (moduleHasState(lhsMod) || moduleHasState(rhsMod)) {
    collectBaseValidInvariants(lhsMod, rhsMod, bmcMs, bmcSolver, baseInvs);
  }
  auto provedInvs = discoverInductiveInvariants(ctx, baseInvs);
  if (runEquivKInduction(ctx, opts.bound, provedInvs, res.inductionDepth)) {
    res.status = EquivStatus::Proved;
  } else {
    res.status = EquivStatus::Inconclusive;
    addEquivOutcomeDiagnostic(res, rhsMod);
  }
  return res;
}

std::string renderEquivCounterexampleVcd(const EquivCheckResult &res) {
  if (res.status != EquivStatus::NotEquivalent || res.cex.numCycles == 0U)
    return "";

  const auto &cex = res.cex;
  const bool addPost = cex.hasPostEdge;
  const std::string diffName = chooseMiterDiffSignalName(cex);
  ScopedVcdBuilder b;
  std::set<std::string> sharedUsed;
  appendTraceListToScope(cex.sharedInputs, "", addPost, b, b.sharedIndices,
                         sharedUsed);

  VcdSignalItem diffItem;
  diffItem.id = makeVcdIdentifierCode(b.nextId++);
  diffItem.vcdType = "wire";
  diffItem.name = allocScopeUniqueVcdName(diffName, sharedUsed);
  diffItem.width = 1U;
  diffItem.cycleValues = cex.miterDiffBits;
  if (addPost) {
    diffItem.cycleValues.push_back(cex.postEdgeMiterDiff.empty()
                                       ? cex.miterDiffBits.back()
                                       : cex.postEdgeMiterDiff);
  }
  b.sharedIndices.push_back(b.allItems.size());
  b.allItems.push_back(std::move(diffItem));

  std::set<std::string> lhsUsed;
  std::set<std::string> rhsUsed;
  appendTraceListToScope(cex.lhsSignals, "lhs.", addPost, b, b.lhsIndices,
                         lhsUsed);
  appendTraceListToScope(cex.rhsSignals, "rhs.", addPost, b, b.rhsIndices,
                         rhsUsed);

  std::ostringstream os;
  os << "$date\n   NSX Equivalence Miter Counterexample\n$end\n"
     << "$version\n   NSX Verify " << nsx::getNsxVersionString() << "\n$end\n"
     << "$comment\n   Miter: " << res.lhsModuleName << " (lhs) vs "
     << res.rhsModuleName << " (rhs) | Diverged at cycle "
     << res.violationCycle;
  for (const auto &d : res.divergedOutputs) {
    os << " | lhs." << d.name << "=" << d.lhsBin << " rhs." << d.name << "="
       << d.rhsBin;
  }
  os << "\n$end\n"
     << "$timescale 1ns $end\n"
     << "$scope module miter $end\n";
  for (size_t idx : b.sharedIndices)
    writeVcdVarDecl(os, b.allItems[idx]);
  os << "$scope module lhs $end\n";
  for (size_t idx : b.lhsIndices)
    writeVcdVarDecl(os, b.allItems[idx]);
  os << "$upscope $end\n"
     << "$scope module rhs $end\n";
  for (size_t idx : b.rhsIndices)
    writeVcdVarDecl(os, b.allItems[idx]);
  os << "$upscope $end\n"
     << "$upscope $end\n"
     << "$enddefinitions $end\n";

  const unsigned totalCycles = cex.numCycles + (addPost ? 1U : 0U);
  writeVcdValueTimeline(os, cex.clockRisingEdge, totalCycles, b.allItems);
  return os.str();
}

std::string renderEquivResultJson(const EquivCheckResult &res) {
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"lhs_module\":\"" << jsonEscape(res.lhsModuleName) << "\","
     << "\"rhs_module\":\"" << jsonEscape(res.rhsModuleName) << "\","
     << "\"mode\":\"" << (res.proveMode ? "k-induction" : "bmc") << "\","
     << "\"bound\":" << res.bound << ","
     << "\"bound_checked\":" << res.boundChecked << ","
     << "\"induction_depth\":" << res.inductionDepth << ","
     << "\"status\":\"" << equivStatusToString(res.status) << "\","
     << "\"passed\":" << (res.passed() ? "true" : "false") << ","
     << "\"diverged_outputs\":";
  writeDivergedOutputsJson(os, res.divergedOutputs);

  if (res.status == EquivStatus::NotEquivalent) {
    const auto &cex = res.cex;
    os << ",\"violation_cycle\":" << res.violationCycle
       << ",\"num_cycles\":" << cex.numCycles
       << ",\"clock\":{\"name\":\"" << jsonEscape(cex.clockName)
       << "\",\"edge\":\"" << (cex.clockRisingEdge ? "rising" : "falling")
       << "\"},\"reset\":{\"name\":\"" << jsonEscape(cex.resetName)
       << "\",\"polarity\":\""
       << (cex.resetActiveHigh ? "active-high" : "active-low")
       << "\"},\"miter_diff\":";
    writeJsonStrList(os, cex.miterDiffBits);
    os << ",\"shared_inputs\":";
    writeSignalArrayJson(os, cex.sharedInputs);
    os << ",\"lhs_signals\":";
    writeSignalArrayJson(os, cex.lhsSignals);
    os << ",\"rhs_signals\":";
    writeSignalArrayJson(os, cex.rhsSignals);
    os << ",\"signals\":";
    writeCombinedFlatSignalsJson(os, cex);
  }

  os << ",\"diagnostics\":" << diagnosticsToJson(res.diagnostics) << "}\n";
  return os.str();
}

bool renderEquivWaveform(const EquivCheckResult &res, WaveformFormat fmt,
                         std::string &outText, std::string &errOut) {
  if (res.status != EquivStatus::NotEquivalent) {
    errOut = "equivalence check has no divergence counterexample to render";
    return false;
  }
  outText = (fmt == WaveformFormat::Vcd) ? renderEquivCounterexampleVcd(res)
                                         : renderEquivResultJson(res);
  return true;
}

std::string formatEquivSummaryLine(const char *toolPrefix,
                                   const EquivCheckResult &res) {
  std::ostringstream os;
  os << toolPrefix << ": equivalence check '" << res.lhsModuleName << "' vs '"
     << res.rhsModuleName << "': " << equivStatusToString(res.status);
  if (res.status == EquivStatus::NotEquivalent) {
    os << " at cycle " << res.violationCycle;
  }
  if (res.status != EquivStatus::PortMismatch) {
    os << " (mode=" << (res.proveMode ? "k-induction" : "bmc")
       << ", bound=" << res.bound;
    if (res.status == EquivStatus::Proved)
      os << ", depth=" << res.inductionDepth;
    os << ")";
  }
  os << "\n";
  return os.str();
}

namespace {

const CoreModule *
resolveRhsTargetModule(const EquivCliRequest &req, const CoreModule &lhsMod,
                       const nsx::driver::FrontendCompileResult &rhsRes) {
  if (!req.rhsFe.topName.empty())
    return rhsRes.selectedModule;
  if (!req.lhsTopFallback.empty()) {
    const CoreModule *byTop =
        nsx::driver::selectTargetCoreModule(rhsRes.program, req.lhsTopFallback);
    if (byTop != nullptr)
      return byTop;
  }
  if (!lhsMod.name.empty()) {
    const CoreModule *byLhsName =
        nsx::driver::selectTargetCoreModule(rhsRes.program, lhsMod.name);
    if (byLhsName != nullptr)
      return byLhsName;
  }
  return nsx::driver::selectTargetCoreModule(rhsRes.program, "");
}

} // namespace

std::vector<std::string>
discoverEquivRhsIncludedFiles(const EquivCliRequest &req) {
  std::vector<std::string> included;
  nsx::driver::collectIncludedFilesBestEffort(req.rhsFiles, req.rhsFe.ppOpts,
                                              included);
  return included;
}

bool prepareEquivCliRhs(const EquivCliRequest &req, const CoreModule *lhsMod,
                        PreparedEquivCliRhs &preparedOut,
                        DiagnosticEngine &diag) {
  if (areSameOutputFilePath(req.equivJsonPath, req.wavePath)) {
    std::cerr << req.toolName
              << ": --equiv-json and --wave must not point to the same file '"
              << req.wavePath << "'\n";
    return false;
  }
  if (lhsMod == nullptr) {
    nsx::driver::collectIncludedFilesBestEffort(
        req.rhsFiles, req.rhsFe.ppOpts, preparedOut.rhsCompile.includedFiles);
    std::cerr << req.toolName
              << ": no LHS target module available for equivalence check\n";
    return false;
  }

  nsx::driver::FrontendCompileOptions rhsOpts = req.rhsFe;
  std::string ioErr;
  if (!nsx::driver::compileFilesToCoreIR(req.rhsFiles, rhsOpts,
                                         preparedOut.rhsCompile, ioErr)) {
    nsx::driver::collectIncludedFilesBestEffort(
        req.rhsFiles, rhsOpts.ppOpts, preparedOut.rhsCompile.includedFiles);
    std::cerr << req.toolName << ": " << ioErr << "\n";
    return false;
  }

  for (const auto &d : preparedOut.rhsCompile.diag.diags)
    diag.emit(d);
  if (preparedOut.rhsCompile.diag.hasError)
    return false;

  preparedOut.rhsMod =
      resolveRhsTargetModule(req, *lhsMod, preparedOut.rhsCompile);
  if (preparedOut.rhsMod == nullptr) {
    std::cerr << req.toolName
              << ": no RHS target module available for equivalence check\n";
    return false;
  }
  return true;
}

EquivCliOutcome executePreparedEquivCliFlow(const EquivCliRequest &req,
                                            const CoreModule *lhsMod,
                                            const PreparedEquivCliRhs &prepared,
                                            DiagnosticEngine &diag) {
  EquivCliOutcome out;
  if (lhsMod == nullptr || prepared.rhsMod == nullptr) {
    out.hadFatalError = true;
    return out;
  }
  out.result =
      checkCoreModuleEquivalence(*lhsMod, *prepared.rhsMod, req.equivOpts);
  for (const auto &d : out.result.diagnostics)
    diag.emit(d);

  if (!writeCliPayload(req.toolName, req.equivJsonPath,
                       renderEquivResultJson(out.result))) {
    out.hadFatalError = true;
  }

  if (!req.wavePath.empty()) {
    std::string waveErr;
    if (out.result.status == EquivStatus::NotEquivalent) {
      std::string waveText;
      if (!renderEquivWaveform(out.result, req.waveFmt, waveText, waveErr) ||
          !writeCliPayload(req.toolName, req.wavePath, waveText)) {
        out.hadFatalError = true;
      }
    } else if (!removeStaleWaveformFile(req.wavePath, waveErr)) {
      std::cerr << req.toolName << ": " << waveErr << "\n";
      out.hadFatalError = true;
    }
  }

  std::cerr << formatEquivSummaryLine(req.toolName, out.result);
  out.ok = !out.hadFatalError && out.result.passed();
  return out;
}

EquivCliOutcome runEquivCliFlow(const EquivCliRequest &req,
                                const CoreModule *lhsMod,
                                DiagnosticEngine &diag) {
  PreparedEquivCliRhs prepared;
  if (!prepareEquivCliRhs(req, lhsMod, prepared, diag)) {
    EquivCliOutcome out;
    out.hadFatalError = true;
    return out;
  }
  return executePreparedEquivCliFlow(req, lhsMod, prepared, diag);
}

} // namespace nsx::verify
