// SPDX-License-Identifier: Apache-2.0
#include "nsx/Verify/Verifier.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Verify/SMTEncoder.h"

#include <bitwuzla/cpp/bitwuzla.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional> // IWYU pragma: keep
#include <ios>        // IWYU pragma: keep
#include <memory>     // IWYU pragma: keep
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::verify {

using namespace nsx::fe;

namespace {

struct EncodedProperty {
  SafetyPropertyKind kind = SafetyPropertyKind::RegWriteConflict;
  std::string reqId;
  std::string diagCode;
  std::string rawTargetName;
  std::string targetName;
  std::string description;
  SourceLoc primaryLoc;
  SourceLoc secondaryLoc;
  bool hasSecondaryLoc = false;
  int primaryWriteIndex = -1;
  int secondaryWriteIndex = -1;
  std::vector<bitwuzla::Term> cycleBadTerms;
  std::vector<std::string> cycleBadSmt2;
};

struct CanonicalMemSite {
  std::string memName;
  unsigned depth = 1;
  bool isWrite = false;
  int writeIndex = -1;
  const void *siteKey = nullptr;
  SourceLoc loc;
};

bool areSameStaticConst(const CoreExpr &a, const CoreExpr &b) {
  return a.kind == CoreExpr::Kind::Const && b.kind == CoreExpr::Kind::Const &&
         !a.hasZ && !a.hasX && !b.hasZ && !b.hasX && a.width == b.width &&
         a.hexVal == b.hexVal;
}

std::string canonicalLowerHex(const std::string &hexVal) {
  std::string out;
  out.reserve(hexVal.size());
  for (char c : hexVal) {
    if (c == '_')
      continue;
    char lo =
        (c >= 'A' && c <= 'F') ? static_cast<char>(c - 'A' + 'a') : c;
    if (!out.empty() || lo != '0')
      out.push_back(lo);
  }
  return out.empty() ? "0" : out;
}

bool areDistinctStaticConstAddrs(const CoreExpr &a, const CoreExpr &b) {
  if (a.kind != CoreExpr::Kind::Const || b.kind != CoreExpr::Kind::Const ||
      a.hasZ || a.hasX || b.hasZ || b.hasX) {
    return false;
  }
  return canonicalLowerHex(a.hexVal) != canonicalLowerHex(b.hexVal);
}

DualBool makeAnd(bitwuzla::TermManager &tm, const DualBool &a,
                 const DualBool &b) {
  if (a.term.is_false() || b.term.is_false())
    return {tm.mk_false(), "false"};
  if (a.term.is_true())
    return b;
  if (b.term.is_true())
    return a;
  return {tm.mk_term(bitwuzla::Kind::AND, {a.term, b.term}),
          "(and " + a.smt2 + " " + b.smt2 + ")"};
}

DualBool makeOr(bitwuzla::TermManager &tm, const DualBool &a,
                const DualBool &b) {
  if (a.term.is_true() || b.term.is_true())
    return {tm.mk_true(), "true"};
  if (a.term.is_false())
    return b;
  if (b.term.is_false())
    return a;
  return {tm.mk_term(bitwuzla::Kind::OR, {a.term, b.term}),
          "(or " + a.smt2 + " " + b.smt2 + ")"};
}

DualBool makeNeqBv(bitwuzla::TermManager &tm, const DualTerm &a,
                   const DualTerm &b) {
  return {tm.mk_term(bitwuzla::Kind::DISTINCT, {a.term, b.term}),
          "(not (= " + a.smt2 + " " + b.smt2 + "))"};
}

DualBool makeEqBv(bitwuzla::TermManager &tm, const DualTerm &a,
                  const DualTerm &b) {
  return {tm.mk_term(bitwuzla::Kind::EQUAL, {a.term, b.term}),
          "(= " + a.smt2 + " " + b.smt2 + ")"};
}

std::string uint64ToHex(uint64_t val) {
  std::ostringstream os;
  os << std::hex << val;
  return os.str();
}

struct PairPropertySpec {
  SafetyPropertyKind kind;
  const char *reqId;
  const char *diagCode;
  std::string rawTargetName;
  std::string targetName;
  std::string description;
};

EncodedProperty makePairProperty(const PairPropertySpec &spec,
                                 const SourceLoc &locA, const SourceLoc &locB,
                                 unsigned numCycles) {
  EncodedProperty p;
  p.kind = spec.kind;
  p.reqId = spec.reqId;
  p.diagCode = spec.diagCode;
  p.rawTargetName = spec.rawTargetName;
  p.targetName = spec.targetName;
  p.description = spec.description;
  p.primaryLoc = locA;
  p.secondaryLoc = locB;
  p.hasSecondaryLoc = true;
  p.cycleBadTerms.reserve(numCycles);
  p.cycleBadSmt2.reserve(numCycles);
  return p;
}

void buildRegConflictProps(const CoreModule &mod, SMTEncoder &enc,
                           std::vector<EncodedProperty> &out) {
  auto &tm = enc.termManager();
  unsigned nCyc = enc.numCycles();
  for (const auto &r : mod.registers) {
    if (r.isFsmState || r.writes.size() < 2U)
      continue;
    PairPropertySpec spec{SafetyPropertyKind::RegWriteConflict,
                          "NSX-3.2-018",
                          "V6001",
                          r.name,
                          formatVerifyDisplayName(r.name, r.displayName),
                          ""};
    spec.description = "simultaneous writes to register '" + spec.targetName + "'";
    for (size_t i = 0; i < r.writes.size(); ++i) {
      for (size_t j = i + 1U; j < r.writes.size(); ++j) {
        EncodedProperty p =
            makePairProperty(spec, r.writes[i].loc, r.writes[j].loc, nCyc);
        for (unsigned c = 0; c < nCyc; ++c) {
          DualBool nr = r.hasReset ? enc.getResetInactive(c, r.resetSignal)
                                   : DualBool{tm.mk_true(), "true"};
          DualBool gi = enc.bv1ToBool(enc.encodeExprDual(*r.writes[i].guard, c));
          DualBool gj = enc.bv1ToBool(enc.encodeExprDual(*r.writes[j].guard, c));
          DualBool bad = makeAnd(tm, nr, makeAnd(tm, gi, gj));
          p.cycleBadTerms.push_back(bad.term);
          p.cycleBadSmt2.push_back(bad.smt2);
        }
        out.push_back(std::move(p));
      }
    }
  }
}

void buildFsmConflictProps(const CoreModule &mod, SMTEncoder &enc,
                           std::vector<EncodedProperty> &out) {
  auto &tm = enc.termManager();
  unsigned nCyc = enc.numCycles();
  for (const auto &r : mod.registers) {
    if (!r.isFsmState)
      continue;
    const auto &trans =
        !r.rawFsmTransitions.empty() ? r.rawFsmTransitions : r.writes;
    if (trans.size() < 2U)
      continue;
    PairPropertySpec spec{SafetyPropertyKind::FsmTransitionConflict,
                          "NSX-4.3-015",
                          "V6002",
                          r.name,
                          formatVerifyDisplayName(r.name, r.displayName),
                          ""};
    spec.description =
        "simultaneous transitions to distinct states in '" + spec.targetName + "'";
    for (size_t i = 0; i < trans.size(); ++i) {
      for (size_t j = i + 1U; j < trans.size(); ++j) {
        if (areSameStaticConst(*trans[i].value, *trans[j].value))
          continue;
        EncodedProperty p =
            makePairProperty(spec, trans[i].loc, trans[j].loc, nCyc);
        for (unsigned c = 0; c < nCyc; ++c) {
          DualBool nr = r.hasReset ? enc.getResetInactive(c, r.resetSignal)
                                   : DualBool{tm.mk_true(), "true"};
          DualBool gi = enc.bv1ToBool(enc.encodeExprDual(*trans[i].guard, c));
          DualBool gj = enc.bv1ToBool(enc.encodeExprDual(*trans[j].guard, c));
          DualTerm vi =
              enc.resizeBv(enc.encodeExprDual(*trans[i].value, c), r.width,
                           false);
          DualTerm vj =
              enc.resizeBv(enc.encodeExprDual(*trans[j].value, c), r.width,
                           false);
          DualBool neq = makeNeqBv(tm, vi, vj);
          DualBool bad =
              makeAnd(tm, nr, makeAnd(tm, makeAnd(tm, gi, gj), neq));
          p.cycleBadTerms.push_back(bad.term);
          p.cycleBadSmt2.push_back(bad.smt2);
        }
        out.push_back(std::move(p));
      }
    }
  }
}

DualBool encodeMemHazardCycle(const CoreMem &m, const CoreMemWrite &wi,
                              const CoreMemWrite &wj, unsigned idxW, unsigned c,
                              SMTEncoder &enc) {
  auto &tm = enc.termManager();
  DualBool nr = m.hasReset ? enc.getResetInactive(c, m.resetSignal)
                           : DualBool{tm.mk_true(), "true"};
  DualBool gi = enc.bv1ToBool(enc.encodeExprDual(*wi.guard, c));
  DualBool gj = enc.bv1ToBool(enc.encodeExprDual(*wj.guard, c));
  DualTerm ai = enc.encodeExprDual(*wi.addr, c);
  DualTerm aj = enc.encodeExprDual(*wj.addr, c);
  unsigned cmpW = std::max({ai.width, aj.width, idxW + 1U});
  DualTerm aiExt = enc.resizeBv(ai, cmpW, false);
  DualTerm ajExt = enc.resizeBv(aj, cmpW, false);
  DualTerm depthTerm = enc.makeConstBits(cmpW, uint64ToHex(m.depth));
  DualBool sameAddr = makeEqBv(tm, aiExt, ajExt);
  DualBool inBounds{
      tm.mk_term(bitwuzla::Kind::BV_ULT, {aiExt.term, depthTerm.term}),
      "(bvult " + aiExt.smt2 + " " + depthTerm.smt2 + ")",
  };
  return makeAnd(
      tm, nr, makeAnd(tm, makeAnd(tm, gi, gj), makeAnd(tm, sameAddr, inBounds)));
}

void buildMemHazardProps(const CoreModule &mod, SMTEncoder &enc,
                         std::vector<EncodedProperty> &out) {
  unsigned nCyc = enc.numCycles();
  for (const auto &m : mod.memories) {
    if (m.writes.size() < 2U)
      continue;
    PairPropertySpec spec{SafetyPropertyKind::MemWriteHazard,
                          "NSX-5.3-031",
                          "V6003",
                          m.name,
                          formatVerifyDisplayName(m.name),
                          ""};
    spec.description = "simultaneous writes to identical valid address in "
                       "memory '" +
                       spec.targetName + "'";
    unsigned idxW = enc.getMemoryAddrWidth(m.name);
    for (size_t i = 0; i < m.writes.size(); ++i) {
      for (size_t j = i + 1U; j < m.writes.size(); ++j) {
        if (areDistinctStaticConstAddrs(*m.writes[i].addr, *m.writes[j].addr))
          continue;
        EncodedProperty p =
            makePairProperty(spec, m.writes[i].loc, m.writes[j].loc, nCyc);
        p.primaryWriteIndex = static_cast<int>(i);
        p.secondaryWriteIndex = static_cast<int>(j);
        for (unsigned c = 0; c < nCyc; ++c) {
          DualBool bad = encodeMemHazardCycle(m, m.writes[i], m.writes[j], idxW,
                                              c, enc);
          p.cycleBadTerms.push_back(bad.term);
          p.cycleBadSmt2.push_back(bad.smt2);
        }
        out.push_back(std::move(p));
      }
    }
  }
}

void walkExprForMemReads(
    const CoreExpr &expr,
    const std::unordered_map<std::string, unsigned> &memDepths,
    std::unordered_set<const void *> &seen,
    std::vector<CanonicalMemSite> &sites) {
  for (const auto &ch : expr.args) {
    if (ch)
      walkExprForMemReads(*ch, memDepths, seen, sites);
  }
  if (expr.kind == CoreExpr::Kind::MemRead && seen.insert(&expr).second) {
    auto it = memDepths.find(expr.name);
    if (it != memDepths.end()) {
      sites.push_back({expr.name, it->second, false, -1, &expr, expr.loc});
    }
  }
}

std::vector<CanonicalMemSite>
collectCanonicalMemSites(const CoreModule &mod) {
  std::unordered_map<std::string, unsigned> memDepths;
  for (const auto &m : mod.memories)
    memDepths[m.name] = m.depth;

  std::vector<CanonicalMemSite> sites;
  std::unordered_set<const void *> seen;
  for (const auto &w : mod.wires) {
    for (const auto &d : w.drives) {
      walkExprForMemReads(*d.guard, memDepths, seen, sites);
      walkExprForMemReads(*d.value, memDepths, seen, sites);
    }
  }
  for (const auto &o : mod.outputs) {
    for (const auto &d : o.drives) {
      walkExprForMemReads(*d.guard, memDepths, seen, sites);
      walkExprForMemReads(*d.value, memDepths, seen, sites);
    }
  }
  for (const auto &r : mod.registers) {
    for (const auto &wr : r.writes) {
      walkExprForMemReads(*wr.guard, memDepths, seen, sites);
      walkExprForMemReads(*wr.value, memDepths, seen, sites);
    }
  }
  for (const auto &m : mod.memories) {
    for (size_t wi = 0; wi < m.writes.size(); ++wi) {
      const auto &wr = m.writes[wi];
      walkExprForMemReads(*wr.guard, memDepths, seen, sites);
      walkExprForMemReads(*wr.addr, memDepths, seen, sites);
      walkExprForMemReads(*wr.data, memDepths, seen, sites);
      if (seen.insert(&wr).second) {
        sites.push_back(
            {m.name, m.depth, true, static_cast<int>(wi), &wr, wr.loc});
      }
    }
  }
  return sites;
}

void buildMemOobProps(const CoreModule &mod, SMTEncoder &enc,
                      std::vector<EncodedProperty> &out) {
  auto &tm = enc.termManager();
  unsigned nCyc = enc.numCycles();
  auto sites = collectCanonicalMemSites(mod);
  if (sites.empty())
    return;

  std::unordered_map<const void *, std::vector<const SMTMemAccessCheck *>>
      bySite;
  for (const auto &chk : enc.memAccessChecks())
    bySite[chk.siteKey].push_back(&chk);

  for (const auto &site : sites) {
    std::string disp = formatVerifyDisplayName(site.memName);
    EncodedProperty p;
    p.kind = SafetyPropertyKind::MemOutOfBounds;
    p.reqId = "NSX-1.4-021";
    p.diagCode = "V6004";
    p.rawTargetName = site.memName;
    p.targetName = disp;
    p.description = std::string("out-of-bounds memory ") +
                    (site.isWrite ? "write" : "read") + " on '" + disp +
                    "' (depth " + std::to_string(site.depth) + ")";
    p.primaryLoc = site.loc;
    p.primaryWriteIndex = site.writeIndex;
    p.cycleBadTerms.assign(nCyc, tm.mk_false());
    p.cycleBadSmt2.assign(nCyc, "false");

    auto it = bySite.find(site.siteKey);
    if (it != bySite.end()) {
      for (const auto *chk : it->second) {
        if (chk->cycle >= nCyc)
          continue;
        DualBool cur{p.cycleBadTerms[chk->cycle], p.cycleBadSmt2[chk->cycle]};
        DualBool hit = makeAnd(tm, chk->activeCond, chk->outOfBounds);
        DualBool merged = makeOr(tm, cur, hit);
        p.cycleBadTerms[chk->cycle] = merged.term;
        p.cycleBadSmt2[chk->cycle] = merged.smt2;
      }
    }
    out.push_back(std::move(p));
  }
}

void addMultiDriverPropsForSignal(const std::string &rawName,
                                  const std::string &dispName, unsigned width,
                                  const std::vector<CoreGuardedValue> &drives,
                                  SMTEncoder &enc,
                                  std::vector<EncodedProperty> &out) {
  if (drives.size() < 2U)
    return;
  auto &tm = enc.termManager();
  unsigned nCyc = enc.numCycles();
  PairPropertySpec spec{SafetyPropertyKind::MultiDriverConflict, "NSX-5.3-017",
                        "V6005", rawName, dispName,
                        "conflicting simultaneous drivers on combinational "
                        "signal '" +
                            dispName + "'"};
  for (size_t i = 0; i < drives.size(); ++i) {
    for (size_t j = i + 1U; j < drives.size(); ++j) {
      if (areSameStaticConst(*drives[i].value, *drives[j].value))
        continue;
      EncodedProperty p =
          makePairProperty(spec, drives[i].loc, drives[j].loc, nCyc);
      for (unsigned c = 0; c < nCyc; ++c) {
        DualBool gi = enc.bv1ToBool(enc.encodeExprDual(*drives[i].guard, c));
        DualBool gj = enc.bv1ToBool(enc.encodeExprDual(*drives[j].guard, c));
        DualTerm vi =
            enc.resizeBv(enc.encodeExprDual(*drives[i].value, c), width, false);
        DualTerm vj =
            enc.resizeBv(enc.encodeExprDual(*drives[j].value, c), width, false);
        DualBool neq = makeNeqBv(tm, vi, vj);
        DualBool bad = makeAnd(tm, makeAnd(tm, gi, gj), neq);
        p.cycleBadTerms.push_back(bad.term);
        p.cycleBadSmt2.push_back(bad.smt2);
      }
      out.push_back(std::move(p));
    }
  }
}

void buildMultiDriverProps(const CoreModule &mod, SMTEncoder &enc,
                           std::vector<EncodedProperty> &out) {
  for (const auto &w : mod.wires) {
    addMultiDriverPropsForSignal(w.name, formatVerifyDisplayName(w.name),
                                 w.width, w.drives, enc, out);
  }
  for (const auto &o : mod.outputs) {
    addMultiDriverPropsForSignal(o.name, formatVerifyDisplayName(o.name),
                                 o.width, o.drives, enc, out);
  }
}

std::vector<EncodedProperty> buildAllSafetyProperties(const CoreModule &mod,
                                                      SMTEncoder &enc) {
  std::vector<EncodedProperty> props;
  buildRegConflictProps(mod, enc, props);
  buildFsmConflictProps(mod, enc, props);
  buildMemHazardProps(mod, enc, props);
  buildMemOobProps(mod, enc, props);
  buildMultiDriverProps(mod, enc, props);
  return props;
}

void extractSignalValues(const SMTEncoder &enc, bitwuzla::Bitwuzla &solver,
                         unsigned maxCycle, const std::string &rawName,
                         CounterexampleSignalTrace &sig,
                         const std::vector<std::string> *fsmNames = nullptr) {
  sig.cycleBinValues.reserve(maxCycle + 1U);
  sig.cycleHexValues.reserve(maxCycle + 1U);
  if (fsmNames)
    sig.fsmStateNames.reserve(maxCycle + 1U);
  for (unsigned c = 0; c <= maxCycle; ++c) {
    std::string binVal(sig.width, '0');
    if (enc.hasSignal(c, rawName)) {
      bitwuzla::Term mv = solver.get_value(enc.getSignalTerm(c, rawName));
      binVal = mv.value<std::string>(2);
    }
    sig.cycleBinValues.push_back(binVal);
    sig.cycleHexValues.push_back(binToLowerHexString(binVal));
    if (fsmNames) {
      uint64_t idx = binToUint64Value(binVal);
      sig.fsmStateNames.push_back(idx < fsmNames->size() ? (*fsmNames)[idx]
                                                         : ("#" + std::to_string(idx)));
    }
  }
}

bool isSynchronousViolationKind(const EncodedProperty &ep) {
  if (ep.kind == SafetyPropertyKind::RegWriteConflict ||
      ep.kind == SafetyPropertyKind::FsmTransitionConflict ||
      ep.kind == SafetyPropertyKind::MemWriteHazard) {
    return true;
  }
  return ep.kind == SafetyPropertyKind::MemOutOfBounds &&
         ep.primaryWriteIndex >= 0;
}

struct ObsSolverBundle {
  bitwuzla::TermManager tm;
  SMTEncoder enc;
  bitwuzla::Bitwuzla solver;

  ObsSolverBundle(const CoreModule &mod, unsigned obsCycle,
                  const bitwuzla::Options &opts)
      : enc(tm), solver(tm, [&]() {
          SMTUnrollOptions uOpts;
          uOpts.bound = obsCycle;
          uOpts.initialMode = InitialStateMode::ResetInit;
          uOpts.constrainResetInactive = true;
          enc.unrollModule(mod, uOpts);
          return opts;
        }()) {
    for (const auto &c : enc.constraints())
      solver.assert_formula(c);
  }
};

struct PostEdge3ValEvaluator {
  ObsSolverBundle &obs;
  unsigned obsCycle = 0;
  std::unordered_map<std::string, const CoreWire *> wireMap;
  std::unordered_map<std::string, std::string> env;
  std::unordered_set<std::string> visiting;
  bool hasCorruptedMem = false;
  std::string corruptedMem;
  uint64_t corruptedAddr = 0;

  static bool hasUnknown(const std::string &bits) {
    return bits.find('x') != std::string::npos;
  }

  static std::string resize3(const std::string &in, unsigned w, bool isSigned) {
    if (in.empty())
      return std::string(w, '0');
    if (in.size() == w)
      return in;
    if (in.size() > w)
      return in.substr(in.size() - w);
    char pad = isSigned ? in.front() : '0';
    return std::string(w - in.size(), pad) + in;
  }

  static std::string mergeUnknown(const std::string &a, const std::string &b) {
    std::string out(a.size(), 'x');
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
      if (a[i] != 'x' && a[i] == b[i])
        out[i] = a[i];
    }
    return out;
  }

  static char evalBitOp(CoreExpr::Kind kind, char a, char b) {
    if (kind == CoreExpr::Kind::And) {
      if (a == '0' || b == '0')
        return '0';
      return (a == '1' && b == '1') ? '1' : 'x';
    }
    if (kind == CoreExpr::Kind::Or) {
      if (a == '1' || b == '1')
        return '1';
      return (a == '0' && b == '0') ? '0' : 'x';
    }
    if (a == 'x' || b == 'x')
      return 'x';
    return (a == b) ? '0' : '1';
  }

  std::string evalSignal(const std::string &name, unsigned w) {
    auto it = env.find(name);
    if (it != env.end())
      return resize3(it->second, w, false);
    auto wit = wireMap.find(name);
    if (wit != wireMap.end() && visiting.insert(name).second) {
      std::string v = evalGuardedList(wit->second->drives, wit->second->width);
      visiting.erase(name);
      env[name] = v;
      return resize3(v, w, false);
    }
    if (obs.enc.hasSignal(obsCycle, name)) {
      std::string v = obs.solver
                          .get_value(obs.enc.getSignalTerm(obsCycle, name))
                          .value<std::string>(2);
      env[name] = v;
      return resize3(v, w, false);
    }
    return std::string(w, '0');
  }

  static char invertBit3(char c) {
    if (c == '0')
      return '1';
    if (c == '1')
      return '0';
    return 'x';
  }

  static std::string evalTaintedBitwise(CoreExpr::Kind kind, unsigned width,
                                        const std::string &a,
                                        const std::string &b) {
    std::string lhs = resize3(a, width, false);
    std::string rhs = resize3(b, width, false);
    std::string out(width, 'x');
    for (size_t i = 0; i < width; ++i)
      out[i] = evalBitOp(kind, lhs[i], rhs[i]);
    return out;
  }

  static std::string evalTaintedSlice(const CoreExpr &e,
                                      const std::string &in) {
    std::string out;
    for (unsigned b = e.msbIdx;; --b) {
      out.push_back(b < in.size() ? in[in.size() - 1U - b] : '0');
      if (b == e.lsbIdx)
        break;
    }
    return resize3(out, e.width, false);
  }

  static std::string evalTaintedMux(unsigned width,
                                    const std::vector<std::string> &args) {
    std::string c = resize3(args[0], 1U, false);
    std::string t = resize3(args[1], width, false);
    std::string f = resize3(args[2], width, false);
    if (c == "1")
      return t;
    if (c == "0")
      return f;
    return mergeUnknown(t, f);
  }

  static std::string evalTaintedExpr(const CoreExpr &e,
                                     const std::vector<std::string> &args) {
    if (e.kind == CoreExpr::Kind::Not && !args.empty()) {
      std::string out = resize3(args[0], e.width, false);
      for (char &c : out)
        c = invertBit3(c);
      return out;
    }
    if ((e.kind == CoreExpr::Kind::And || e.kind == CoreExpr::Kind::Or ||
         e.kind == CoreExpr::Kind::Xor) &&
        args.size() >= 2U) {
      return evalTaintedBitwise(e.kind, e.width, args[0], args[1]);
    }
    if (e.kind == CoreExpr::Kind::Resize && !args.empty())
      return resize3(args[0], e.width, e.isSigned);
    if (e.kind == CoreExpr::Kind::Concat) {
      std::string cat;
      for (const auto &s : args)
        cat += s;
      return resize3(cat, e.width, false);
    }
    if (e.kind == CoreExpr::Kind::Slice && !args.empty())
      return evalTaintedSlice(e, args[0]);
    if (e.kind == CoreExpr::Kind::Mux && args.size() >= 3U)
      return evalTaintedMux(e.width, args);
    return std::string(e.width, 'x');
  }

  std::string evalExpr(const CoreExpr &e) {
    if (e.kind == CoreExpr::Kind::Input || e.kind == CoreExpr::Kind::Wire ||
        e.kind == CoreExpr::Kind::Reg) {
      return evalSignal(e.name, e.width);
    }
    if (e.kind == CoreExpr::Kind::Const && (e.hasX || e.hasZ))
      return std::string(e.width, 'x');

    std::vector<std::string> args;
    args.reserve(e.args.size());
    bool anyX = false;
    for (const auto &ch : e.args) {
      std::string val = ch ? evalExpr(*ch) : "";
      anyX = anyX || hasUnknown(val);
      args.push_back(std::move(val));
    }
    if (e.kind == CoreExpr::Kind::MemRead && !anyX && !args.empty() &&
        hasCorruptedMem && e.name == corruptedMem &&
        binToUint64Value(args[0]) == corruptedAddr) {
      return std::string(e.width, 'x');
    }
    if (!anyX) {
      bitwuzla::Term t = obs.enc.encodeExpr(e, obsCycle);
      return resize3(obs.solver.get_value(t).value<std::string>(2), e.width,
                     false);
    }
    return evalTaintedExpr(e, args);
  }

  std::string evalGuardedList(const std::vector<CoreGuardedValue> &list,
                              unsigned width) {
    std::string acc(width, '0');
    for (size_t i = list.size(); i-- > 0;) {
      std::string g = resize3(evalExpr(*list[i].guard), 1U, false);
      if (g == "0")
        continue;
      std::string v = resize3(evalExpr(*list[i].value), width, false);
      acc = (g == "1") ? std::move(v) : mergeUnknown(v, acc);
    }
    return acc;
  }
};

void seedPostEdgeState(const CoreModule &mod, const EncodedProperty &ep,
                       unsigned badCycle, const CounterexampleTrace &trace,
                       PostEdge3ValEvaluator &ev) {
  for (const auto &w : mod.wires)
    ev.wireMap[w.name] = &w;
  for (const auto &p : mod.ports) {
    if (p.dir != CorePort::Dir::Output)
      ev.evalSignal(p.name, p.width);
  }
  for (const auto &r : mod.registers) {
    bool isConflictedReg =
        (ep.kind == SafetyPropertyKind::RegWriteConflict && !r.isFsmState &&
         r.name == ep.rawTargetName) ||
        (ep.kind == SafetyPropertyKind::FsmTransitionConflict && r.isFsmState &&
         r.name == ep.rawTargetName);
    if (isConflictedReg)
      ev.env[r.name] = std::string(r.width, 'x');
    else
      ev.evalSignal(r.name, r.width);
  }
  if (ep.kind != SafetyPropertyKind::MemWriteHazard)
    return;
  for (const auto &mw : trace.memWrites) {
    if (mw.cycle == badCycle && mw.memName == ep.rawTargetName &&
        static_cast<int>(mw.writeIndex) == ep.primaryWriteIndex) {
      ev.hasCorruptedMem = true;
      ev.corruptedMem = ep.rawTargetName;
      ev.corruptedAddr = binToUint64Value(mw.addrBin);
      break;
    }
  }
}

std::string resolvePostEdgeFsmState(
    const std::unordered_map<std::string, const CoreReg *> &regMap,
    const std::string &sigName, const std::string &postBin) {
  if (PostEdge3ValEvaluator::hasUnknown(postBin))
    return "X";
  auto rit = regMap.find(sigName);
  uint64_t idx = binToUint64Value(postBin);
  if (rit != regMap.end() && idx < rit->second->fsmStateNames.size())
    return rit->second->fsmStateNames[idx];
  return "#" + std::to_string(idx);
}

void assignPostEdgeTraceSignals(const CoreModule &mod,
                                const PostEdge3ValEvaluator &ev,
                                CounterexampleTrace &trace) {
  std::unordered_map<std::string, const CoreReg *> regMap;
  for (const auto &r : mod.registers)
    regMap[r.name] = &r;

  for (auto &sig : trace.signals) {
    if (sig.kind == "clock")
      continue;
    auto it = ev.env.find(sig.name);
    if (it != ev.env.end()) {
      sig.postEdgeBinValue =
          PostEdge3ValEvaluator::resize3(it->second, sig.width, false);
    } else if (sig.cycleBinValues.empty()) {
      sig.postEdgeBinValue = std::string(sig.width, '0');
    } else {
      sig.postEdgeBinValue = sig.cycleBinValues.back();
    }
    if (sig.kind == "fsm") {
      sig.postEdgeFsmState =
          resolvePostEdgeFsmState(regMap, sig.name, sig.postEdgeBinValue);
    }
  }
}

void populatePostEdgeObservation(const CoreModule &mod, const SMTEncoder &enc,
                                 bitwuzla::Bitwuzla &solver,
                                 const EncodedProperty &ep, unsigned badCycle,
                                 CounterexampleTrace &trace) {
  if (!isSynchronousViolationKind(ep))
    return;
  const unsigned obsCycle = badCycle + 1U;
  bitwuzla::Options bOpts;
  bOpts.set(bitwuzla::Option::PRODUCE_MODELS, 1);
  ObsSolverBundle obs(mod, obsCycle, bOpts);
  if (!enc.solvePostEdgeObserver(badCycle, solver, obs.enc, obs.solver))
    return;

  PostEdge3ValEvaluator ev{obs, obsCycle, {}, {}, {}, false, "", 0};
  seedPostEdgeState(mod, ep, badCycle, trace, ev);
  for (const auto &o : mod.outputs)
    ev.env[o.name] = ev.evalGuardedList(o.drives, o.width);
  for (const auto &w : mod.wires)
    ev.evalSignal(w.name, w.width);
  assignPostEdgeTraceSignals(mod, ev, trace);
}

std::string classifyPortTraceKind(const CoreModule &mod, const CorePort &p) {
  if (p.role == "clock" || p.name == mod.config.clockName)
    return "clock";
  if (p.role == "reset" || p.name == mod.config.resetName)
    return "reset";
  if (p.dir == CorePort::Dir::Input)
    return "input";
  if (p.dir == CorePort::Dir::Output)
    return "output";
  return "inout";
}

void extractCounterexampleMemWrites(const SMTEncoder &enc,
                                    bitwuzla::Bitwuzla &solver,
                                    unsigned badCycle,
                                    CounterexampleTrace &trace) {
  for (const auto &ev : enc.memWriteEvents()) {
    if (ev.cycle > badCycle)
      continue;
    const bool committed = solver.get_value(ev.effectiveEnable.term).is_true();
    const bool attempted = solver.get_value(ev.activeEnable.term).is_true();
    if (!committed && !attempted)
      continue;
    CounterexampleMemWrite mw;
    mw.cycle = ev.cycle;
    mw.writeIndex = ev.writeIndex;
    mw.memName = ev.memName;
    mw.addrWidth = ev.addrWidth;
    mw.dataWidth = ev.dataWidth;
    mw.addrBin = solver.get_value(ev.addr.term).value<std::string>(2);
    mw.addrHex = binToLowerHexString(mw.addrBin);
    mw.dataBin = solver.get_value(ev.data.term).value<std::string>(2);
    mw.dataHex = binToLowerHexString(mw.dataBin);
    mw.loc = ev.loc;
    if (committed)
      trace.memWrites.push_back(std::move(mw));
    else
      trace.attemptedOobWrites.push_back(std::move(mw));
  }
}

CounterexampleTrace extractCounterexample(const CoreModule &mod,
                                          const SMTEncoder &enc,
                                          bitwuzla::Bitwuzla &solver,
                                          const EncodedProperty &ep,
                                          unsigned badCycle) {
  CounterexampleTrace trace;
  trace.numCycles = badCycle + 1U;
  trace.clockName = mod.config.clockName;
  trace.resetName = mod.config.resetName;
  trace.clockRisingEdge = (mod.config.clockEdge == ClockEdge::Rising);
  trace.resetActiveHigh = (mod.config.resetPolarity == ResetPolarity::ActiveHigh);

  for (const auto &p : mod.ports) {
    CounterexampleSignalTrace st;
    st.name = p.name;
    st.displayName = formatVerifyDisplayName(p.name);
    st.width = p.width;
    st.kind = classifyPortTraceKind(mod, p);
    extractSignalValues(enc, solver, badCycle, p.name, st);
    trace.signals.push_back(std::move(st));
  }

  for (const auto &w : mod.wires) {
    if (w.name.rfind("__", 0) == 0)
      continue;
    CounterexampleSignalTrace st;
    st.name = w.name;
    st.displayName = formatVerifyDisplayName(w.name);
    st.kind = "wire";
    st.width = w.width;
    extractSignalValues(enc, solver, badCycle, w.name, st);
    trace.signals.push_back(std::move(st));
  }

  for (const auto &r : mod.registers) {
    CounterexampleSignalTrace st;
    st.name = r.name;
    st.displayName = formatVerifyDisplayName(r.name, r.displayName);
    st.kind = r.isFsmState ? "fsm" : "reg";
    st.width = r.width;
    extractSignalValues(enc, solver, badCycle, r.name, st,
                        r.isFsmState ? &r.fsmStateNames : nullptr);
    trace.signals.push_back(std::move(st));
  }

  extractCounterexampleMemWrites(enc, solver, badCycle, trace);
  populatePostEdgeObservation(mod, enc, solver, ep, badCycle, trace);
  return trace;
}

bitwuzla::Term buildStateDistinctTerm(const CoreModule &mod, SMTEncoder &enc,
                                      unsigned c1, unsigned c2) {
  auto &tm = enc.termManager();
  std::vector<bitwuzla::Term> eqs;
  eqs.reserve(mod.registers.size() + mod.memories.size());
  enc.appendStateEqualityTerms(c1, c2, eqs);
  if (eqs.empty())
    return tm.mk_true();
  bitwuzla::Term allEq =
      (eqs.size() == 1U) ? eqs[0] : tm.mk_term(bitwuzla::Kind::AND, eqs);
  return tm.mk_term(bitwuzla::Kind::NOT, {allEq});
}

PropertyVerificationResult evaluatePropertyInBmc(
    const CoreModule &mod, SMTEncoder &enc, bitwuzla::Bitwuzla &solver,
    const EncodedProperty &ep, unsigned bound) {
  auto &tm = enc.termManager();
  PropertyVerificationResult pr;
  pr.kind = ep.kind;
  pr.reqId = ep.reqId;
  pr.diagCode = ep.diagCode;
  pr.rawTargetName = ep.rawTargetName;
  pr.targetName = ep.targetName;
  pr.description = ep.description;
  pr.primaryLoc = ep.primaryLoc;
  pr.secondaryLoc = ep.secondaryLoc;
  pr.hasSecondaryLoc = ep.hasSecondaryLoc;
  pr.primaryWriteIndex = ep.primaryWriteIndex;
  pr.secondaryWriteIndex = ep.secondaryWriteIndex;
  pr.boundChecked = bound;

  bitwuzla::Term anyBad = (ep.cycleBadTerms.size() == 1U)
                              ? ep.cycleBadTerms[0]
                              : tm.mk_term(bitwuzla::Kind::OR, ep.cycleBadTerms);
  if (solver.check_sat({anyBad}) != bitwuzla::Result::SAT) {
    pr.status = PropertyStatus::SafeBounded;
    return pr;
  }

  pr.status = PropertyStatus::Violated;
  for (unsigned c = 0; c <= bound; ++c) {
    if (solver.check_sat({ep.cycleBadTerms[c]}) == bitwuzla::Result::SAT) {
      pr.violationCycle = c;
      pr.cex = extractCounterexample(mod, enc, solver, ep, c);
      break;
    }
  }
  return pr;
}

std::string buildBmcSmtLib2Output(const SMTEncoder &enc,
                                  const std::vector<EncodedProperty> &encoded) {
  std::vector<std::string> allBadSmt2;
  for (const auto &ep : encoded) {
    for (const auto &s : ep.cycleBadSmt2) {
      if (s != "false")
        allBadSmt2.push_back(s);
    }
  }
  std::vector<std::string> extra;
  if (!allBadSmt2.empty()) {
    std::string disj = (allBadSmt2.size() == 1U) ? allBadSmt2[0] : "(or";
    if (allBadSmt2.size() > 1U) {
      for (const auto &s : allBadSmt2) {
        disj.push_back(' ');
        disj.append(s);
      }
      disj.push_back(')');
    }
    extra.push_back(std::move(disj));
  }
  return enc.emitSmtLib2(extra);
}

void runBmcPhase(const CoreModule &mod, const VerifyOptions &opts,
                 std::vector<PropertyVerificationResult> &results,
                 std::string &smt2Out) {
  bitwuzla::TermManager tm;
  SMTEncoder enc(tm);
  SMTUnrollOptions uOpts;
  uOpts.bound = opts.bound;
  uOpts.initialMode = InitialStateMode::ResetInit;
  uOpts.constrainResetInactive = true;
  enc.unrollModule(mod, uOpts);

  auto encoded = buildAllSafetyProperties(mod, enc);

  bitwuzla::Options bOpts;
  bOpts.set(bitwuzla::Option::PRODUCE_MODELS, 1);
  bitwuzla::Bitwuzla solver(tm, bOpts);
  for (const auto &c : enc.constraints())
    solver.assert_formula(c);

  results.reserve(encoded.size());
  for (const auto &ep : encoded) {
    results.push_back(
        evaluatePropertyInBmc(mod, enc, solver, ep, opts.bound));
  }

  if (opts.emitSmt2)
    smt2Out = buildBmcSmtLib2Output(enc, encoded);
}

bool pruneNonInductiveCandidates(
    bitwuzla::TermManager &tm, bitwuzla::Bitwuzla &solver,
    const std::vector<EncodedProperty> &encoded, unsigned k,
    const std::vector<size_t> &proved, std::vector<size_t> &candidates) {
  bool removedAny = false;
  while (!candidates.empty()) {
    std::vector<bitwuzla::Term> baseAssumps;
    baseAssumps.reserve(((proved.size() + candidates.size()) * k) + 1U);
    for (unsigned c = 0; c < k; ++c) {
      for (size_t pIdx : proved) {
        baseAssumps.push_back(
            tm.mk_term(bitwuzla::Kind::NOT, {encoded[pIdx].cycleBadTerms[c]}));
      }
      for (size_t cIdx : candidates) {
        baseAssumps.push_back(
            tm.mk_term(bitwuzla::Kind::NOT, {encoded[cIdx].cycleBadTerms[c]}));
      }
    }

    size_t failedPos = candidates.size();
    for (size_t pos = 0; pos < candidates.size(); ++pos) {
      baseAssumps.push_back(encoded[candidates[pos]].cycleBadTerms[k]);
      bool isSat = (solver.check_sat(baseAssumps) == bitwuzla::Result::SAT);
      baseAssumps.pop_back();
      if (isSat) {
        failedPos = pos;
        break;
      }
    }
    if (failedPos == candidates.size())
      break;
    candidates.erase(candidates.begin() + static_cast<ptrdiff_t>(failedPos));
    removedAny = true;
  }
  return removedAny;
}

bool isMonotonicBootFlag(const CoreReg &r, bool &initZeroOut) {
  if (r.isProcActive || r.isFsmState || r.width != 1U || !r.hasReset ||
      !r.hasInit || r.initHasZ || r.writes.empty()) {
    return false;
  }
  std::string initHex = canonicalLowerHex(r.initHexVal);
  if (initHex != "0" && initHex != "1")
    return false;
  const char *targetVal = (initHex == "0") ? "1" : "0";
  for (const auto &w : r.writes) {
    if (!w.value || w.value->kind != CoreExpr::Kind::Const || w.value->hasX ||
        w.value->hasZ || canonicalLowerHex(w.value->hexVal) != targetVal) {
      return false;
    }
  }
  initZeroOut = (initHex == "0");
  return true;
}

EncodedProperty makeAuxLemma(SMTEncoder &enc, const CoreReg &regA,
                             const CoreReg &regB, bool invertA) {
  auto &tm = enc.termManager();
  unsigned nCyc = enc.numCycles();
  EncodedProperty p;
  p.cycleBadTerms.reserve(nCyc);
  for (unsigned c = 0; c < nCyc; ++c) {
    DualBool nr = enc.getResetInactive(c, regA.resetSignal);
    DualBool ba = enc.bv1ToBool(enc.getSignalDual(c, regA.name));
    if (invertA) {
      ba = {tm.mk_term(bitwuzla::Kind::NOT, {ba.term}),
            "(not " + ba.smt2 + ")"};
    }
    DualBool bb = enc.bv1ToBool(enc.getSignalDual(c, regB.name));
    p.cycleBadTerms.push_back(makeAnd(tm, nr, makeAnd(tm, ba, bb)).term);
  }
  return p;
}

bool isAuxProcActiveReg(const CoreReg &r) {
  return r.isProcActive && r.width == 1U && r.hasReset && r.hasInit &&
         !r.initHasZ && canonicalLowerHex(r.initHexVal) == "0";
}

bool shareClockAndReset(const CoreReg &a, const CoreReg &b) {
  return a.clockSignal == b.clockSignal && a.resetSignal == b.resetSignal;
}

void collectAuxControlRegs(
    const CoreModule &mod, const SMTEncoder &enc,
    std::vector<const CoreReg *> &procActRegs,
    std::vector<std::pair<const CoreReg *, bool>> &bootFlags) {
  constexpr size_t kMaxAuxProcActRegs = 64U;
  constexpr size_t kMaxAuxBootRegs = 16U;
  for (const auto &r : mod.registers) {
    if (!enc.hasSignal(0, r.name))
      continue;
    if (isAuxProcActiveReg(r)) {
      if (procActRegs.size() < kMaxAuxProcActRegs)
        procActRegs.push_back(&r);
      continue;
    }
    bool initZero = false;
    if (bootFlags.size() < kMaxAuxBootRegs && isMonotonicBootFlag(r, initZero))
      bootFlags.emplace_back(&r, initZero);
  }
}

std::vector<EncodedProperty>
buildAuxControlMutexLemmas(const CoreModule &mod, SMTEncoder &enc) {
  std::vector<const CoreReg *> procActRegs;
  std::vector<std::pair<const CoreReg *, bool>> bootFlags;
  collectAuxControlRegs(mod, enc, procActRegs, bootFlags);

  std::vector<EncodedProperty> aux;
  for (size_t i = 0; i < procActRegs.size(); ++i) {
    for (size_t j = i + 1U; j < procActRegs.size(); ++j) {
      if (shareClockAndReset(*procActRegs[i], *procActRegs[j])) {
        aux.push_back(
            makeAuxLemma(enc, *procActRegs[i], *procActRegs[j], false));
      }
    }
  }
  for (const auto &[bReg, initZero] : bootFlags) {
    for (const CoreReg *actReg : procActRegs) {
      if (shareClockAndReset(*bReg, *actReg))
        aux.push_back(makeAuxLemma(enc, *bReg, *actReg, initZero));
    }
  }
  return aux;
}

std::vector<size_t> collectPendingKInductionIndices(
    std::vector<PropertyVerificationResult> &results) {
  std::vector<size_t> pending;
  for (size_t i = 0; i < results.size(); ++i) {
    if (results[i].status == PropertyStatus::SafeBounded) {
      results[i].status = PropertyStatus::Inconclusive;
      pending.push_back(i);
    }
  }
  return pending;
}

void seedAuxControlLemmas(const CoreModule &mod, SMTEncoder &enc,
                          std::vector<EncodedProperty> &encoded,
                          std::vector<size_t> &closedSet) {
  auto aux = buildAuxControlMutexLemmas(mod, enc);
  for (auto &lemma : aux) {
    closedSet.push_back(encoded.size());
    encoded.push_back(std::move(lemma));
  }
}

void recordKInductionStepProofs(
    unsigned k, size_t numUserProps, const std::vector<size_t> &closedSet,
    std::vector<size_t> &pending, std::vector<size_t> &proved,
    std::vector<PropertyVerificationResult> &results) {
  std::unordered_set<size_t> newlyProved(closedSet.begin(), closedSet.end());
  for (size_t idx : closedSet) {
    if (idx >= numUserProps)
      proved.push_back(idx);
  }
  std::vector<size_t> stillPending;
  for (size_t idx : pending) {
    if (newlyProved.count(idx) > 0U) {
      results[idx].status = PropertyStatus::Proved;
      results[idx].inductionDepth = k;
      proved.push_back(idx);
    } else {
      stillPending.push_back(idx);
    }
  }
  pending = std::move(stillPending);
}

void runKInductionPhase(const CoreModule &mod, unsigned maxBound,
                        std::vector<PropertyVerificationResult> &results) {
  std::vector<size_t> pending = collectPendingKInductionIndices(results);
  if (pending.empty())
    return;

  bitwuzla::TermManager tm;
  SMTEncoder enc(tm);
  SMTUnrollOptions uOpts;
  uOpts.bound = maxBound;
  uOpts.initialMode = InitialStateMode::Unconstrained;
  uOpts.constrainResetInactive = true;
  enc.unrollModule(mod, uOpts);

  auto encoded = buildAllSafetyProperties(mod, enc);
  const size_t numUserProps = encoded.size();
  bitwuzla::Options bOpts;
  bitwuzla::Bitwuzla solver(tm, bOpts);
  for (const auto &c : enc.constraints())
    solver.assert_formula(c);

  const bool hasState = !mod.registers.empty() || !mod.memories.empty();
  const unsigned maxK = hasState ? maxBound : 0U;
  std::vector<size_t> proved;
  bool auxSeeded = false;

  for (unsigned k = 0; k <= maxK && !pending.empty(); ++k) {
    if (k > 0U && hasState) {
      for (unsigned i = 0; i < k; ++i)
        solver.assert_formula(buildStateDistinctTerm(mod, enc, i, k));
    }
    std::vector<size_t> closedSet = pending;
    if (k == 1U && !auxSeeded) {
      auxSeeded = true;
      seedAuxControlLemmas(mod, enc, encoded, closedSet);
    }
    (void)pruneNonInductiveCandidates(tm, solver, encoded, k, proved,
                                      closedSet);
    if (closedSet.empty())
      continue;
    recordKInductionStepProofs(k, numUserProps, closedSet, pending, proved,
                               results);
  }
}

void populateVerificationDiagnostics(ModuleVerificationResult &res) {
  DiagnosticEngine eng;
  for (const auto &p : res.properties) {
    if (p.status == PropertyStatus::Violated) {
      std::ostringstream msg;
      msg << p.description << " reachable at cycle " << p.violationCycle;
      if (p.hasSecondaryLoc) {
        msg << " (conflicts with " << p.secondaryLoc.file << ":"
            << p.secondaryLoc.line << ":" << p.secondaryLoc.column << ")";
      }
      eng.error(p.diagCode, "verify", p.primaryLoc, msg.str(), p.reqId);
      if (p.hasSecondaryLoc) {
        std::ostringstream sub;
        sub << "conflicting " << safetyPropertyKindToString(p.kind)
            << " statement for '" << p.targetName << "' (with "
            << p.primaryLoc.file << ":" << p.primaryLoc.line << ":"
            << p.primaryLoc.column << ")";
        eng.info(p.diagCode, "verify", p.secondaryLoc, sub.str(), p.reqId);
      }
    } else if (p.status == PropertyStatus::Inconclusive) {
      std::ostringstream msg;
      msg << "k-induction inconclusive at bound " << p.boundChecked << " for "
          << p.description << " (no violation found up to cycle "
          << p.boundChecked << ")";
      eng.warning("V6000", "verify", p.primaryLoc, msg.str(), p.reqId);
    }
  }
  res.diagnostics = std::move(eng.diags);
}

void writePropertyJson(std::ostringstream &os,
                       const PropertyVerificationResult &p) {
  os << "{"
     << "\"kind\":\"" << safetyPropertyKindToString(p.kind) << "\","
     << "\"req_id\":\"" << jsonEscape(p.reqId) << "\","
     << "\"code\":\"" << jsonEscape(p.diagCode) << "\","
     << "\"target\":\"" << jsonEscape(p.targetName) << "\","
     << "\"description\":\"" << jsonEscape(p.description) << "\","
     << "\"status\":\"" << propertyStatusToString(p.status) << "\","
     << "\"bound_checked\":" << p.boundChecked << ","
     << "\"induction_depth\":" << p.inductionDepth << ","
     << "\"violation_cycle\":" << p.violationCycle << ","
     << "\"primary_loc\":";
  writeJsonLoc(os, p.primaryLoc);
  if (p.hasSecondaryLoc) {
    os << ",\"secondary_loc\":";
    writeJsonLoc(os, p.secondaryLoc);
  }
  os << "}";
}

} // namespace

std::string formatVerifyDisplayName(const std::string &raw,
                                    const std::string &explicitDisplay) {
  if (raw.rfind("__fsm_", 0) == 0 || explicitDisplay.rfind("__fsm_", 0) == 0)
    return "FSM";
  if (!explicitDisplay.empty())
    return explicitDisplay;
  if (raw.rfind("__out_", 0) == 0 && raw.size() > 6U)
    return raw.substr(6U);
  std::string out = raw;
  size_t pos = 0;
  while ((pos = out.find("__m__", pos)) != std::string::npos) {
    out.replace(pos, 5U, ".");
    ++pos;
  }
  pos = 0;
  while ((pos = out.find("__", pos)) != std::string::npos) {
    if (pos == 0U)
      break;
    out.replace(pos, 2U, ".");
    ++pos;
  }
  return out;
}

std::string binToLowerHexString(const std::string &binStr) {
  if (binStr.empty())
    return "0";
  static constexpr const char *kHex = "0123456789abcdef";
  size_t rem = binStr.size() % 4U;
  std::string padded =
      (rem == 0U) ? binStr : (std::string(4U - rem, '0') + binStr);
  std::string out;
  out.reserve(padded.size() / 4U);
  for (size_t i = 0; i < padded.size(); i += 4U) {
    unsigned nib = 0;
    for (size_t k = 0; k < 4U; ++k) {
      nib <<= 1U;
      if (padded[i + k] == '1')
        nib |= 1U;
    }
    out.push_back(kHex[nib]);
  }
  size_t firstNonZero = out.find_first_not_of('0');
  if (firstNonZero == std::string::npos)
    return "0";
  return out.substr(firstNonZero);
}

uint64_t binToUint64Value(const std::string &binStr) {
  uint64_t v = 0;
  for (char c : binStr)
    v = (v << 1U) | (c == '1' ? uint64_t{1} : uint64_t{0});
  return v;
}

const char *safetyPropertyKindToString(SafetyPropertyKind kind) {
  switch (kind) {
  case SafetyPropertyKind::RegWriteConflict:
    return "reg_write_conflict";
  case SafetyPropertyKind::FsmTransitionConflict:
    return "fsm_transition_conflict";
  case SafetyPropertyKind::MemWriteHazard:
    return "mem_write_hazard";
  case SafetyPropertyKind::MemOutOfBounds:
    return "mem_out_of_bounds";
  case SafetyPropertyKind::MultiDriverConflict:
    return "multi_driver_conflict";
  }
  return "reg_write_conflict";
}

const char *propertyStatusToString(PropertyStatus status) {
  switch (status) {
  case PropertyStatus::SafeBounded:
    return "UNSAT";
  case PropertyStatus::Proved:
    return "PROVED";
  case PropertyStatus::Inconclusive:
    return "INCONCLUSIVE";
  case PropertyStatus::Violated:
    return "SAT";
  }
  return "UNSAT";
}

const char *overallVerifyStatusToString(OverallVerifyStatus status) {
  switch (status) {
  case OverallVerifyStatus::SafeBounded:
    return "SAFE";
  case OverallVerifyStatus::Proved:
    return "PROVED";
  case OverallVerifyStatus::Inconclusive:
    return "INCONCLUSIVE";
  case OverallVerifyStatus::Violated:
    return "VIOLATED";
  }
  return "SAFE";
}

ModuleVerificationResult verifyCoreModule(const CoreModule &mod,
                                          const VerifyOptions &opts) {
  ModuleVerificationResult res;
  res.moduleName = mod.name;
  res.proveMode = opts.prove;
  res.bound = opts.bound;

  bool resolvedByFastPass = false;
  if (opts.prove && !opts.emitSmt2 && opts.bound > 1U) {
    VerifyOptions fastOpts = opts;
    fastOpts.bound = 1U;
    std::vector<PropertyVerificationResult> fastProps;
    std::string unusedSmt2;
    runBmcPhase(mod, fastOpts, fastProps, unusedSmt2);
    runKInductionPhase(mod, 1U, fastProps);
    bool anyFastInconclusive = false;
    for (const auto &p : fastProps) {
      if (p.status == PropertyStatus::Inconclusive) {
        anyFastInconclusive = true;
        break;
      }
    }
    if (!anyFastInconclusive) {
      for (auto &p : fastProps)
        p.boundChecked = opts.bound;
      res.properties = std::move(fastProps);
      resolvedByFastPass = true;
    }
  }

  if (!resolvedByFastPass) {
    runBmcPhase(mod, opts, res.properties, res.smt2);
    if (opts.prove)
      runKInductionPhase(mod, opts.bound, res.properties);
  }

  bool anyViolated = false;
  bool anyInconclusive = false;
  for (const auto &p : res.properties) {
    if (p.status == PropertyStatus::Violated)
      anyViolated = true;
    else if (p.status == PropertyStatus::Inconclusive)
      anyInconclusive = true;
  }

  if (anyViolated)
    res.overallStatus = OverallVerifyStatus::Violated;
  else if (opts.prove)
    res.overallStatus = anyInconclusive ? OverallVerifyStatus::Inconclusive
                                        : OverallVerifyStatus::Proved;
  else
    res.overallStatus = OverallVerifyStatus::SafeBounded;

  populateVerificationDiagnostics(res);
  return res;
}

std::string verificationResultToJson(const ModuleVerificationResult &res) {
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(res.moduleName) << "\","
     << "\"mode\":\"" << (res.proveMode ? "k-induction" : "bmc") << "\","
     << "\"bound\":" << res.bound << ","
     << "\"overall_status\":\""
     << overallVerifyStatusToString(res.overallStatus) << "\","
     << "\"passed\":" << (res.passed() ? "true" : "false") << ","
     << "\"properties\":[";
  for (size_t i = 0; i < res.properties.size(); ++i) {
    if (i > 0U)
      os << ",";
    writePropertyJson(os, res.properties[i]);
  }
  os << "],\"diagnostics\":" << diagnosticsToJson(res.diagnostics) << "}\n";
  return os.str();
}

} // namespace nsx::verify
