// SPDX-License-Identifier: Apache-2.0
#include "nsx/Sim/SimCoverage.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Sim/FourState.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <ios> // IWYU pragma: keep
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ostream> // IWYU pragma: keep
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::sim {

using namespace nsx::fe;

namespace {

bool isValidUserLoc(const SourceLoc &loc) {
  return !loc.file.empty() && loc.line > 0;
}

bool isSameLocPoint(const SourceLoc &a, const SourceLoc &b) {
  return a.file == b.file && a.line == b.line && a.column == b.column;
}

bool isSyntheticCtrlWire(const std::string &name) {
  if (name.rfind("__nsx_ctl_", 0) == 0 ||
      name.find("____nsx_ctl_") != std::string::npos) {
    return true;
  }
  return name.size() > 10U &&
         name.compare(name.size() - 10U, 10U, "__resolved") == 0;
}

bool isSyntheticCtrlNonFsmReg(const CoreReg &r) {
  if (r.isFsmState)
    return false;
  return r.name.rfind("__nsx_ctl_", 0) == 0 ||
         r.name.find("____nsx_ctl_") != std::string::npos ||
         r.name.rfind("__sim_", 0) == 0 ||
         r.displayName.rfind("__sim_", 0) == 0;
}

void splitInstanceAndLogicalTarget(const std::string &rawName,
                                   std::string &instPrefixOut,
                                   std::string &logicalOut) {
  std::string stripped = rawName;
  if (stripped.rfind("__out_", 0) == 0)
    stripped.erase(0, 6U);

  size_t memberSep = stripped.find("__m__");
  std::string basePart = (memberSep == std::string::npos)
                             ? stripped
                             : stripped.substr(0, memberSep);
  std::string memberSuffix;
  if (memberSep != std::string::npos) {
    memberSuffix = stripped.substr(memberSep + 5U);
    size_t pos = 0;
    while ((pos = memberSuffix.find("__m__", pos)) != std::string::npos)
      memberSuffix.replace(pos, 5U, ".");
  }

  size_t lastInstSep = basePart.rfind("__");
  std::string localBase = basePart;
  if (lastInstSep != std::string::npos) {
    instPrefixOut = basePart.substr(0, lastInstSep);
    localBase = basePart.substr(lastInstSep + 2U);
  } else {
    instPrefixOut.clear();
  }

  logicalOut =
      memberSuffix.empty() ? localBase : (localBase + "." + memberSuffix);
}

std::optional<uint64_t> evalConstUint64(const CoreExpr &e) {
  if (e.kind != CoreExpr::Kind::Const)
    return std::nullopt;
  HexMaskLiteral lit{e.width, e.hexVal,   e.zMaskHex,
                     e.hasZ,  e.xMaskHex, e.hasX};
  return Vec4::fromHexMasks(lit).toUint64();
}

bool exprIsFsmRegRef(const CoreExpr &e, const std::string &fsmRegName) {
  if (e.kind == CoreExpr::Kind::Reg)
    return e.name == fsmRegName;
  if (e.kind == CoreExpr::Kind::Resize && e.args.size() == 1U && e.args[0])
    return exprIsFsmRegRef(*e.args[0], fsmRegName);
  return false;
}

std::optional<uint64_t> findFsmStateEqOnAndSpine(const CoreExpr &e,
                                                 const std::string &fsmRegName) {
  if (e.kind == CoreExpr::Kind::And && e.args.size() == 2U) {
    if (e.args[0]) {
      auto lhs = findFsmStateEqOnAndSpine(*e.args[0], fsmRegName);
      if (lhs.has_value())
        return lhs;
    }
    if (e.args[1])
      return findFsmStateEqOnAndSpine(*e.args[1], fsmRegName);
    return std::nullopt;
  }
  if (e.kind == CoreExpr::Kind::Cmp && e.opAttr == "eq" &&
      e.args.size() == 2U && e.args[0] && e.args[1]) {
    if (exprIsFsmRegRef(*e.args[0], fsmRegName))
      return evalConstUint64(*e.args[1]);
    if (exprIsFsmRegRef(*e.args[1], fsmRegName))
      return evalConstUint64(*e.args[0]);
  }
  return std::nullopt;
}

std::string resolveFsmFromState(const CoreReg &r, const CoreGuardedValue &gv) {
  if (!gv.guard)
    return "*";
  auto fromIdx = findFsmStateEqOnAndSpine(*gv.guard, r.name);
  if (fromIdx.has_value() && *fromIdx < r.fsmStateNames.size())
    return r.fsmStateNames[static_cast<size_t>(*fromIdx)];
  return "*";
}

std::string resolveFsmToState(const CoreReg &r, const CoreGuardedValue &gv) {
  if (!gv.value)
    return "?";
  auto toIdx = evalConstUint64(*gv.value);
  if (toIdx.has_value() && *toIdx < r.fsmStateNames.size())
    return r.fsmStateNames[static_cast<size_t>(*toIdx)];
  return "?";
}

bool isConstAllZ(const CoreExpr &e) {
  if (e.kind != CoreExpr::Kind::Const || !e.hasZ || e.hasX || e.width == 0U)
    return false;
  HexMaskLiteral lit{e.width, e.hexVal,   e.zMaskHex,
                     e.hasZ,  e.xMaskHex, e.hasX};
  return Vec4::fromHexMasks(lit) == Vec4::allZ(e.width);
}

const CoreExpr *resolveInoutDriverGuard(const CoreGuardedValue &gv) {
  if (gv.coverageGuard)
    return gv.coverageGuard.get();
  if (gv.value && gv.value->kind == CoreExpr::Kind::Mux &&
      gv.value->args.size() == 3U && gv.value->args[0] && gv.value->args[2] &&
      isConstAllZ(*gv.value->args[2])) {
    return gv.value->args[0].get();
  }
  return gv.guard.get();
}

std::string canonicalGuardKindGroup(const std::string &kind) {
  if (kind == "wire" || kind == "output" || kind == "inout")
    return "comb";
  return kind;
}

bool isTrackableCombDrive(const CoreGuardedValue &gv, const SourceLoc &declLoc,
                          bool isInoutList) {
  if (!gv.guard || !isValidUserLoc(gv.loc))
    return false;
  if (isInoutList)
    return true;
  if (gv.value && gv.value->kind == CoreExpr::Kind::Resolve)
    return false;
  return !isSameLocPoint(gv.loc, declLoc);
}

std::string normalizeLocFileKey(const std::string &rawFile) {
  if (rawFile.empty())
    return {};
  return std::filesystem::path(rawFile).lexically_normal().generic_string();
}

struct CanonicalGuardSiteKey {
  std::string file;
  int line = 1;
  int column = 1;
  std::string kind;
  std::string subTarget;

  bool operator<(const CanonicalGuardSiteKey &o) const {
    return std::tie(file, line, column, kind, subTarget) <
           std::tie(o.file, o.line, o.column, o.kind, o.subTarget);
  }
};

struct InstanceGuardDedupKey {
  std::string instPrefix;
  CanonicalGuardSiteKey site;
  size_t guardExprId = 0;

  bool operator<(const InstanceGuardDedupKey &o) const {
    return std::tie(instPrefix, site, guardExprId) <
           std::tie(o.instPrefix, o.site, o.guardExprId);
  }
};

std::string buildShallowCoreExprNodeKey(const CoreExpr &e,
                                        const std::vector<size_t> &childIds) {
  std::string out = std::to_string(static_cast<int>(e.kind));
  out.push_back(':');
  out += std::to_string(e.width);
  out.push_back(':');
  out.push_back(e.isSigned ? 's' : 'u');
  if (e.kind == CoreExpr::Kind::Const) {
    out.push_back('#');
    out += e.hexVal;
    if (e.hasZ) {
      out += "|z:";
      out += e.zMaskHex;
    }
    if (e.hasX) {
      out += "|x:";
      out += e.xMaskHex;
    }
  } else {
    if (!e.name.empty()) {
      out.push_back('@');
      out += e.name;
    }
    if (!e.opAttr.empty()) {
      out.push_back('!');
      out += e.opAttr;
    }
    if (e.kind == CoreExpr::Kind::Slice) {
      out.push_back('[');
      out += std::to_string(e.msbIdx);
      out.push_back(':');
      out += std::to_string(e.lsbIdx);
      out.push_back(']');
    }
  }
  if (!childIds.empty()) {
    out.push_back('(');
    for (size_t i = 0; i < childIds.size(); ++i) {
      if (i > 0U)
        out.push_back(',');
      out += std::to_string(childIds[i]);
    }
    out.push_back(')');
  }
  return out;
}

struct CanonicalFsmSiteKey {
  std::string file;
  int line = 1;
  int column = 1;

  bool operator<(const CanonicalFsmSiteKey &o) const {
    return std::tie(file, line, column) < std::tie(o.file, o.line, o.column);
  }
};

struct CanonicalFsmTransKey {
  std::string file;
  int line = 1;
  int column = 1;
  std::string fromState;
  std::string toState;

  bool operator<(const CanonicalFsmTransKey &o) const {
    return std::tie(file, line, column, fromState, toState) <
           std::tie(o.file, o.line, o.column, o.fromState, o.toState);
  }
};

std::string formatPercentFixed2(double pct) {
  std::ostringstream os;
  os << std::fixed << std::setprecision(2) << pct;
  return os.str();
}

void writeJsonIntList(std::ostream &os, const std::vector<int> &vals) {
  os << "[";
  for (size_t i = 0; i < vals.size(); ++i) {
    if (i > 0U)
      os << ",";
    os << vals[i];
  }
  os << "]";
}

void writeMetricSummaryJson(std::ostream &os, const SimMetricSummary &m) {
  os << "{\"covered\":" << m.covered << ",\"total\":" << m.total
     << ",\"percent\":" << formatPercentFixed2(m.percent) << "}";
}

void writeFileCoverageJson(std::ostream &os, const SimFileCoverageReport &f) {
  os << "{"
     << "\"file\":\"" << jsonEscape(f.file) << "\","
     << "\"guards_covered\":" << f.guardsCovered << ","
     << "\"guards_total\":" << f.guardsTotal << ","
     << "\"guard_percent\":" << formatPercentFixed2(f.guardPercent) << ","
     << "\"lines_covered\":" << f.linesCovered << ","
     << "\"lines_total\":" << f.linesTotal << ","
     << "\"line_percent\":" << formatPercentFixed2(f.linePercent) << ","
     << "\"covered_lines\":";
  writeJsonIntList(os, f.coveredLines);
  os << ",\"uncovered_lines\":";
  writeJsonIntList(os, f.uncoveredLines);
  os << ",\"guards\":[";
  for (size_t i = 0; i < f.guards.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &g = f.guards[i];
    os << "{\"line\":" << g.line << ",\"column\":" << g.column << ",\"kind\":\""
       << jsonEscape(g.kind) << "\",\"target\":\"" << jsonEscape(g.target)
       << "\",\"hits\":" << g.hits << "}";
  }
  os << "]}";
}

void writeFsmCoverageJson(std::ostream &os, const SimFsmCoverageReport &fsm) {
  os << "{"
     << "\"name\":\"" << jsonEscape(fsm.name) << "\","
     << "\"file\":\"" << jsonEscape(fsm.file) << "\","
     << "\"line\":" << fsm.line << ","
     << "\"column\":" << fsm.column << ","
     << "\"states_covered\":" << fsm.statesCovered << ","
     << "\"states_total\":" << fsm.statesTotal << ","
     << "\"state_percent\":" << formatPercentFixed2(fsm.statePercent) << ","
     << "\"visited_states\":";
  writeJsonStrList(os, fsm.visitedStates);
  os << ",\"unvisited_states\":";
  writeJsonStrList(os, fsm.unvisitedStates);
  os << ",\"states\":[";
  for (size_t i = 0; i < fsm.states.size(); ++i) {
    if (i > 0U)
      os << ",";
    os << "{\"name\":\"" << jsonEscape(fsm.states[i].name)
       << "\",\"hits\":" << fsm.states[i].hits << "}";
  }
  os << "],\"transitions_covered\":" << fsm.transitionsCovered << ","
     << "\"transitions_total\":" << fsm.transitionsTotal << ","
     << "\"transition_percent\":" << formatPercentFixed2(fsm.transitionPercent)
     << ",\"transitions\":[";
  for (size_t i = 0; i < fsm.transitions.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &tr = fsm.transitions[i];
    os << "{\"from_state\":\"" << jsonEscape(tr.fromState)
       << "\",\"to_state\":\"" << jsonEscape(tr.toState)
       << "\",\"line\":" << tr.line << ",\"column\":" << tr.column
       << ",\"hits\":" << tr.hits << ",\"loc\":{\"file\":\""
       << jsonEscape(tr.file) << "\",\"line\":" << tr.line
       << ",\"column\":" << tr.column << "}}";
  }
  os << "]}";
}

SimFileCoverageReport
buildSingleFileReport(const std::string &fileName,
                      std::vector<SimFileGuardReport> gList) {
  std::sort(gList.begin(), gList.end(),
            [](const SimFileGuardReport &a, const SimFileGuardReport &b) {
              return std::tie(a.line, a.column, a.kind, a.target) <
                     std::tie(b.line, b.column, b.kind, b.target);
            });
  SimFileCoverageReport fileRep;
  fileRep.file = fileName;
  fileRep.guardsTotal = gList.size();
  std::map<int, uint64_t> lineHitMap;
  for (const auto &g : gList) {
    if (g.hits > 0ULL)
      ++fileRep.guardsCovered;
    lineHitMap[g.line] += g.hits;
  }
  fileRep.guardPercent =
      computeCoveragePercent(fileRep.guardsCovered, fileRep.guardsTotal);
  for (const auto &[ln, lHits] : lineHitMap) {
    if (lHits > 0ULL)
      fileRep.coveredLines.push_back(ln);
    else
      fileRep.uncoveredLines.push_back(ln);
  }
  fileRep.linesCovered = fileRep.coveredLines.size();
  fileRep.linesTotal = lineHitMap.size();
  fileRep.linePercent =
      computeCoveragePercent(fileRep.linesCovered, fileRep.linesTotal);
  fileRep.guards = std::move(gList);
  return fileRep;
}

void writeJoinedIntListOrNone(std::ostream &os, const std::vector<int> &vals) {
  if (vals.empty()) {
    os << "none\n";
    return;
  }
  for (size_t i = 0; i < vals.size(); ++i) {
    if (i > 0U)
      os << ", ";
    os << vals[i];
  }
  os << "\n";
}

void writeJoinedStrListOrNone(std::ostream &os,
                              const std::vector<std::string> &vals) {
  if (vals.empty()) {
    os << "none\n";
    return;
  }
  for (size_t i = 0; i < vals.size(); ++i) {
    if (i > 0U)
      os << ", ";
    os << vals[i];
  }
  os << "\n";
}

} // namespace

struct SimCoverageTracker::BuildContext {
  std::map<CanonicalGuardSiteKey, size_t> guardIdxBySite;
  std::set<InstanceGuardDedupKey> seenInstGuards;
  std::unordered_map<const CoreExpr *, size_t> exprIdByPtr;
  std::unordered_map<std::string, size_t> exprIdByNodeKey;
  std::map<CanonicalFsmSiteKey, size_t> fsmIdxBySite;
  std::unordered_map<size_t, std::map<CanonicalFsmTransKey, size_t>>
      fsmTransIdxByFsm;

  size_t internStructuralExprId(const CoreExpr *e) {
    if (e == nullptr)
      return 0U;
    auto pIt = exprIdByPtr.find(e);
    if (pIt != exprIdByPtr.end())
      return pIt->second;
    std::vector<size_t> childIds;
    childIds.reserve(e->args.size());
    for (const auto &ch : e->args)
      childIds.push_back(internStructuralExprId(ch.get()));
    std::string nodeKey = buildShallowCoreExprNodeKey(*e, childIds);
    auto [kIt, inserted] =
        exprIdByNodeKey.emplace(std::move(nodeKey), exprIdByNodeKey.size() + 1U);
    (void)inserted;
    const size_t id = kIt->second;
    exprIdByPtr.emplace(e, id);
    return id;
  }

  static CanonicalGuardSiteKey makeGuardSiteKey(const SourceLoc &loc,
                                                const std::string &kind,
                                                const std::string &logicalTarget) {
    std::string sub = (kind == "fsm_transition") ? logicalTarget : std::string{};
    return CanonicalGuardSiteKey{normalizeLocFileKey(loc.file), loc.line,
                                 loc.column, canonicalGuardKindGroup(kind),
                                 std::move(sub)};
  }

  size_t internGuardSite(std::vector<SimGuardHitEntry> &guardsOut,
                         const SourceLoc &loc, const std::string &kind,
                         const std::string &logicalTarget) {
    CanonicalGuardSiteKey key = makeGuardSiteKey(loc, kind, logicalTarget);
    auto it = guardIdxBySite.find(key);
    if (it != guardIdxBySite.end()) {
      auto &existing = guardsOut[it->second];
      if (kind != "fsm_transition" && !logicalTarget.empty() &&
          (existing.targetLogicalName.empty() ||
           logicalTarget < existing.targetLogicalName)) {
        existing.targetLogicalName = logicalTarget;
      }
      return it->second;
    }
    size_t idx = guardsOut.size();
    guardsOut.push_back(SimGuardHitEntry{loc, kind, logicalTarget, 0});
    guardIdxBySite.emplace(std::move(key), idx);
    return idx;
  }

  bool shouldBindInstanceEval(const std::string &instPrefix,
                              const SourceLoc &loc, const std::string &kind,
                              const CoreExpr *guardExpr,
                              const std::string &logicalTarget = {}) {
    InstanceGuardDedupKey key{instPrefix,
                              makeGuardSiteKey(loc, kind, logicalTarget),
                              internStructuralExprId(guardExpr)};
    return seenInstGuards.insert(std::move(key)).second;
  }

  static size_t internFsmState(SimFsmHitEntry &fsmEntry,
                               const std::string &stateName) {
    auto it = std::find(fsmEntry.stateNames.begin(), fsmEntry.stateNames.end(),
                        stateName);
    if (it != fsmEntry.stateNames.end())
      return static_cast<size_t>(std::distance(fsmEntry.stateNames.begin(), it));
    size_t idx = fsmEntry.stateNames.size();
    fsmEntry.stateNames.push_back(stateName);
    fsmEntry.stateHits.push_back(0ULL);
    return idx;
  }

  size_t internFsmTransition(SimFsmHitEntry &fsmEntry, size_t fsmOutIdx,
                             const SourceLoc &loc,
                             const std::string &fromState,
                             const std::string &toState) {
    CanonicalFsmTransKey key{normalizeLocFileKey(loc.file), loc.line,
                             loc.column, fromState, toState};
    auto &transMap = fsmTransIdxByFsm[fsmOutIdx];
    auto it = transMap.find(key);
    if (it != transMap.end())
      return it->second;
    size_t idx = fsmEntry.transitions.size();
    fsmEntry.transitions.push_back(
        SimFsmTransitionHitEntry{fromState, toState, loc, 0ULL});
    transMap.emplace(std::move(key), idx);
    return idx;
  }
};

// @req CLI-1.5-008
double computeCoveragePercent(uint64_t covered, uint64_t total) {
  if (total == 0ULL)
    return 100.0;
  double raw =
      (100.0 * static_cast<double>(covered)) / static_cast<double>(total);
  return std::round(raw * 100.0) / 100.0;
}

void SimCoverageTracker::bindCombSignalDrives(
    const std::string &rawName, const SourceLoc &declLoc,
    const std::vector<CoreGuardedValue> &drives, const char *defaultKind,
    bool isInoutList, BuildContext &bctx) {
  std::string kind =
      (rawName.rfind("__out_", 0) == 0) ? "output" : defaultKind;
  std::string instPrefix;
  std::string logicalTarget;
  splitInstanceAndLogicalTarget(rawName, instPrefix, logicalTarget);
  for (const auto &gv : drives) {
    if (!isTrackableCombDrive(gv, declLoc, isInoutList))
      continue;
    const CoreExpr *guardExpr =
        isInoutList ? resolveInoutDriverGuard(gv) : gv.guard.get();
    if (guardExpr == nullptr)
      continue;
    size_t outIdx =
        bctx.internGuardSite(guardsOut_, gv.loc, kind, logicalTarget);
    if (bctx.shouldBindInstanceEval(instPrefix, gv.loc, kind, guardExpr))
      combEvals_.push_back(BoundGuardEval{guardExpr, outIdx});
  }
}

void SimCoverageTracker::bindNonFsmRegWrites(size_t regIdx, const CoreReg &r,
                                             BuildContext &bctx) {
  std::string instPrefix;
  std::string logicalTarget;
  splitInstanceAndLogicalTarget(r.name, instPrefix, logicalTarget);
  for (const auto &wr : r.writes) {
    if (!wr.guard || !isValidUserLoc(wr.loc))
      continue;
    size_t outIdx =
        bctx.internGuardSite(guardsOut_, wr.loc, "reg", logicalTarget);
    if (bctx.shouldBindInstanceEval(instPrefix, wr.loc, "reg", wr.guard.get()))
      regWriteEvals_[regIdx].push_back(BoundGuardEval{wr.guard.get(), outIdx});
  }
}

void SimCoverageTracker::bindSingleFsmTransition(
    const CoreReg &r, const CoreGuardedValue &tr, bool bindRuntime,
    BoundFsmRuntime &rt, BuildContext &bctx) {
  if (!tr.guard || !isValidUserLoc(tr.loc))
    return;
  std::string fromSt = resolveFsmFromState(r, tr);
  std::string toSt = resolveFsmToState(r, tr);
  size_t transIdx = bctx.internFsmTransition(
      fsmsOut_[rt.fsmOutIdx], rt.fsmOutIdx, tr.loc, fromSt, toSt);
  std::string label = fromSt + "->" + toSt;
  size_t gIdx =
      bctx.internGuardSite(guardsOut_, tr.loc, "fsm_transition", label);
  if (bindRuntime) {
    rt.transitions.push_back(
        BoundFsmTransEval{tr.guard.get(), transIdx, gIdx, true});
  }
}

void SimCoverageTracker::bindFsmRegister(const CoreModule &mod, size_t regIdx,
                                         const CoreReg &r, BuildContext &bctx) {
  if (!isValidUserLoc(r.loc) || r.fsmStateNames.empty())
    return;
  CanonicalFsmSiteKey fsmKey{normalizeLocFileKey(r.loc.file), r.loc.line,
                             r.loc.column};
  auto fIt = bctx.fsmIdxBySite.find(fsmKey);
  if (fIt == bctx.fsmIdxBySite.end()) {
    size_t newIdx = fsmsOut_.size();
    SimFsmHitEntry fe;
    fe.loc = r.loc;
    fe.fallbackName = mod.name.empty() ? r.displayName : mod.name;
    fsmsOut_.push_back(std::move(fe));
    fIt = bctx.fsmIdxBySite.emplace(std::move(fsmKey), newIdx).first;
  }

  BoundFsmRuntime rt;
  rt.fsmOutIdx = fIt->second;
  auto &targetFsm = fsmsOut_[rt.fsmOutIdx];
  rt.stateIdxMap.reserve(r.fsmStateNames.size());
  for (const auto &sn : r.fsmStateNames)
    rt.stateIdxMap.push_back(BuildContext::internFsmState(targetFsm, sn));

  const auto &activeTrans =
      (!r.rawFsmTransitions.empty() || !r.deadFsmTransitions.empty())
          ? r.rawFsmTransitions
          : r.writes;
  for (const auto &tr : activeTrans)
    bindSingleFsmTransition(r, tr, /*bindRuntime=*/true, rt, bctx);
  for (const auto &tr : r.deadFsmTransitions)
    bindSingleFsmTransition(r, tr, /*bindRuntime=*/false, rt, bctx);
  fsmByRegIdx_.emplace(regIdx, std::move(rt));
}

void SimCoverageTracker::bindMemoryWrites(size_t memIdx, const CoreMem &m,
                                          BuildContext &bctx) {
  std::string instPrefix;
  std::string logicalTarget;
  splitInstanceAndLogicalTarget(m.name, instPrefix, logicalTarget);
  for (const auto &wr : m.writes) {
    if (!wr.guard || !isValidUserLoc(wr.loc))
      continue;
    size_t outIdx =
        bctx.internGuardSite(guardsOut_, wr.loc, "mem", logicalTarget);
    if (bctx.shouldBindInstanceEval(instPrefix, wr.loc, "mem", wr.guard.get()))
      memWriteEvals_[memIdx].push_back(BoundGuardEval{wr.guard.get(), outIdx});
  }
}

// @req CLI-1.5-008
void SimCoverageTracker::reset(const CoreModule &mod, bool enable) {
  enabled_ = enable;
  sampledCycles_ = 0;
  guardsOut_.clear();
  fsmsOut_.clear();
  combEvals_.clear();
  regWriteEvals_.clear();
  memWriteEvals_.clear();
  fsmByRegIdx_.clear();
  if (!enable)
    return;

  BuildContext bctx;
  for (const auto &w : mod.wires) {
    if (isSyntheticCtrlWire(w.name))
      continue;
    if (!w.resolvedInoutDrivers.empty()) {
      bindCombSignalDrives(w.name, w.loc, w.resolvedInoutDrivers, "inout", true,
                           bctx);
    } else {
      bindCombSignalDrives(w.name, w.loc, w.drives, "wire", false, bctx);
    }
  }
  for (const auto &o : mod.outputs)
    bindCombSignalDrives(o.name, o.loc, o.drives, "output", false, bctx);
  for (const auto &io : mod.inouts)
    bindCombSignalDrives(io.name, io.loc, io.drives, "inout", true, bctx);

  regWriteEvals_.resize(mod.registers.size());
  for (size_t regIdx = 0; regIdx < mod.registers.size(); ++regIdx) {
    const auto &r = mod.registers[regIdx];
    if (isSyntheticCtrlNonFsmReg(r))
      continue;
    if (r.isFsmState)
      bindFsmRegister(mod, regIdx, r, bctx);
    else
      bindNonFsmRegWrites(regIdx, r, bctx);
  }

  memWriteEvals_.resize(mod.memories.size());
  for (size_t memIdx = 0; memIdx < mod.memories.size(); ++memIdx)
    bindMemoryWrites(memIdx, mod.memories[memIdx], bctx);
}

void SimCoverageTracker::sampleCombinational(SimExprTruthEval evalTruth) {
  if (!enabled_)
    return;
  ++sampledCycles_;
  for (const auto &bg : combEvals_) {
    if (evalTruth(*bg.guard) == Bit4::B1)
      ++guardsOut_[bg.guardOutIdx].hits;
  }
}

void SimCoverageTracker::sampleRegisterStep(size_t regIdx, const Vec4 &curVal,
                                            SimExprTruthEval evalTruth) {
  if (!enabled_)
    return;
  if (regIdx < regWriteEvals_.size()) {
    for (const auto &bg : regWriteEvals_[regIdx]) {
      if (evalTruth(*bg.guard) == Bit4::B1)
        ++guardsOut_[bg.guardOutIdx].hits;
    }
  }
  auto fsmIt = fsmByRegIdx_.find(regIdx);
  if (fsmIt == fsmByRegIdx_.end())
    return;
  auto &rt = fsmIt->second;
  rt.hasPendingPostState = false;
  auto &fsmOut = fsmsOut_[rt.fsmOutIdx];
  auto curStateIdx = curVal.toUint64();
  if (curStateIdx.has_value() && *curStateIdx < rt.stateIdxMap.size()) {
    size_t mappedIdx = rt.stateIdxMap[static_cast<size_t>(*curStateIdx)];
    if (mappedIdx < fsmOut.stateHits.size())
      ++fsmOut.stateHits[mappedIdx];
  }

  for (const auto &bt : rt.transitions) {
    if (evalTruth(*bt.guard) == Bit4::B1) {
      ++fsmOut.transitions[bt.transIdx].hits;
      if (bt.hasGuardOut)
        ++guardsOut_[bt.guardOutIdx].hits;
    }
  }
}

void SimCoverageTracker::sampleMemoryStep(size_t memIdx,
                                          SimExprTruthEval evalTruth) {
  if (!enabled_ || memIdx >= memWriteEvals_.size())
    return;
  for (const auto &bg : memWriteEvals_[memIdx]) {
    if (evalTruth(*bg.guard) == Bit4::B1)
      ++guardsOut_[bg.guardOutIdx].hits;
  }
}

void SimCoverageTracker::applyPendingFsmPostState(
    const BoundFsmRuntime &rt, std::vector<SimFsmHitEntry> &fsms) {
  if (!rt.hasPendingPostState)
    return;
  auto curIdx = rt.lastPreVal.toUint64();
  auto nextIdx = rt.lastPostVal.toUint64();
  if (!nextIdx.has_value() || *nextIdx >= rt.stateIdxMap.size())
    return;
  if (curIdx.has_value() && *nextIdx == *curIdx)
    return;
  size_t mappedNext = rt.stateIdxMap[static_cast<size_t>(*nextIdx)];
  auto &fsmOut = fsms[rt.fsmOutIdx];
  if (mappedNext < fsmOut.stateHits.size())
    ++fsmOut.stateHits[mappedNext];
}

void SimCoverageTracker::noteCommittedRegisterState(size_t regIdx,
                                                    const Vec4 &curVal,
                                                    const Vec4 &nextVal) {
  if (!enabled_)
    return;
  auto fsmIt = fsmByRegIdx_.find(regIdx);
  if (fsmIt == fsmByRegIdx_.end())
    return;
  auto &rt = fsmIt->second;
  rt.hasPendingPostState = true;
  rt.lastPreVal = curVal;
  rt.lastPostVal = nextVal;
}

void SimCoverageTracker::flushPendingFsmPostState(size_t regIdx) {
  if (!enabled_)
    return;
  auto fsmIt = fsmByRegIdx_.find(regIdx);
  if (fsmIt == fsmByRegIdx_.end())
    return;
  applyPendingFsmPostState(fsmIt->second, fsmsOut_);
  fsmIt->second.hasPendingPostState = false;
}

SimModuleCoverage SimCoverageTracker::exportCoverage() const {
  SimModuleCoverage out;
  out.enabled = enabled_;
  out.guards = guardsOut_;
  out.fsms = fsmsOut_;
  for (const auto &[regIdx, rt] : fsmByRegIdx_) {
    (void)regIdx;
    applyPendingFsmPostState(rt, out.fsms);
  }
  return out;
}

bool SimCoverageAggregator::GuardKey::operator<(const GuardKey &o) const {
  return std::tie(fileKey, line, column, kindGroup, subTarget) <
         std::tie(o.fileKey, o.line, o.column, o.kindGroup, o.subTarget);
}

bool SimCoverageAggregator::FsmKey::operator<(const FsmKey &o) const {
  return std::tie(fileKey, line, column) < std::tie(o.fileKey, o.line, o.column);
}

bool SimCoverageAggregator::TransKey::operator<(const TransKey &o) const {
  return std::tie(fileKey, line, column, fromState, toState) <
         std::tie(o.fileKey, o.line, o.column, o.fromState, o.toState);
}

void SimCoverageAggregator::mergeSingleGuard(const SimGuardHitEntry &g,
                                             SimLocResolver resolver) {
  SimResolvedSourceLoc rLoc = resolver(g.loc);
  if (!rLoc.include)
    return;
  std::string subTarget = (g.targetKind == "fsm_transition")
                              ? g.targetLogicalName
                              : std::string{};
  GuardKey key{rLoc.canonicalFileKey, g.loc.line, g.loc.column,
               canonicalGuardKindGroup(g.targetKind), std::move(subTarget)};
  auto it = std::find_if(
      guardsByKey_.begin(), guardsByKey_.end(),
      [&](const auto &kv) { return !(kv.first < key) && !(key < kv.first); });
  if (it == guardsByKey_.end()) {
    guardsByKey_.emplace_back(
        std::move(key),
        SimFileGuardReport{rLoc.displayFile, g.loc.line, g.loc.column,
                           g.targetKind, g.targetLogicalName, g.hits});
    return;
  }
  if (it->second.kind == "wire" &&
      (g.targetKind == "output" || g.targetKind == "inout")) {
    it->second.kind = g.targetKind;
  }
  if (g.targetKind != "fsm_transition" && !g.targetLogicalName.empty() &&
      (it->second.target.empty() || g.targetLogicalName < it->second.target)) {
    it->second.target = g.targetLogicalName;
  }
  it->second.hits += g.hits;
}

void SimCoverageAggregator::mergeFsmTransition(
    AggFsmData &agg, const SimFsmTransitionHitEntry &tr,
    const SimResolvedSourceLoc &fsmLoc, SimLocResolver resolver) {
  SimResolvedSourceLoc trLoc = resolver(tr.loc);
  std::string trFileKey = trLoc.canonicalFileKey.empty()
                              ? fsmLoc.canonicalFileKey
                              : trLoc.canonicalFileKey;
  std::string trDisplay =
      trLoc.displayFile.empty() ? fsmLoc.displayFile : trLoc.displayFile;
  TransKey tk{trFileKey, tr.loc.line, tr.loc.column, tr.fromState, tr.toState};
  auto tPos = std::find_if(
      agg.transOrder.begin(), agg.transOrder.end(),
      [&](const TransKey &k) { return !(k < tk) && !(tk < k); });
  if (tPos == agg.transOrder.end()) {
    size_t ord = agg.transOrder.size();
    agg.transOrder.push_back(std::move(tk));
    agg.transByOrder.emplace(
        ord, SimFsmTransitionReport{tr.fromState, tr.toState, trDisplay,
                                    tr.loc.line, tr.loc.column, tr.hits});
    return;
  }
  auto idx = static_cast<size_t>(std::distance(agg.transOrder.begin(), tPos));
  agg.transByOrder[idx].hits += tr.hits;
}

void SimCoverageAggregator::mergeSingleFsm(const SimFsmHitEntry &f,
                                           SimLocResolver resolver) {
  SimResolvedSourceLoc rLoc = resolver(f.loc);
  if (!rLoc.include)
    return;
  FsmKey fKey{rLoc.canonicalFileKey, f.loc.line, f.loc.column};
  auto fIt = std::find_if(
      fsmsByKey_.begin(), fsmsByKey_.end(),
      [&](const auto &kv) { return !(kv.first < fKey) && !(fKey < kv.first); });
  if (fIt == fsmsByKey_.end()) {
    AggFsmData data;
    data.displayFile = rLoc.displayFile;
    data.owningModule =
        rLoc.owningModule.empty() ? f.fallbackName : rLoc.owningModule;
    data.line = f.loc.line;
    data.column = f.loc.column;
    data.stateNames = f.stateNames;
    data.stateHits.assign(f.stateNames.size(), 0ULL);
    fsmsByKey_.emplace_back(std::move(fKey), std::move(data));
    fIt = std::prev(fsmsByKey_.end());
  }
  auto &agg = fIt->second;
  const size_t nStates = std::min(agg.stateHits.size(), f.stateHits.size());
  for (size_t s = 0; s < nStates; ++s)
    agg.stateHits[s] += f.stateHits[s];
  for (const auto &tr : f.transitions)
    mergeFsmTransition(agg, tr, rLoc, resolver);
}

// @req CLI-1.5-008
void SimCoverageAggregator::addModuleCoverage(const SimModuleCoverage &cov,
                                              SimLocResolver resolver) {
  for (const auto &g : cov.guards)
    mergeSingleGuard(g, resolver);
  for (const auto &f : cov.fsms)
    mergeSingleFsm(f, resolver);
}

void SimCoverageAggregator::seedBaselineModule(const CoreModule &mod,
                                               SimLocResolver resolver) {
  SimCoverageTracker tracker;
  tracker.reset(mod, /*enable=*/true);
  addModuleCoverage(tracker.exportCoverage(), resolver);
}

SimFsmCoverageReport
SimCoverageAggregator::buildFsmReportEntry(const AggFsmData &agg,
                                           std::string resolvedName) {
  SimFsmCoverageReport fsmRep;
  fsmRep.name = std::move(resolvedName);
  fsmRep.file = agg.displayFile;
  fsmRep.line = agg.line;
  fsmRep.column = agg.column;
  fsmRep.statesTotal = agg.stateNames.size();
  for (size_t i = 0; i < agg.stateNames.size(); ++i) {
    uint64_t h = (i < agg.stateHits.size()) ? agg.stateHits[i] : 0ULL;
    fsmRep.states.push_back(SimFsmStateReport{agg.stateNames[i], h});
    if (h > 0ULL) {
      ++fsmRep.statesCovered;
      fsmRep.visitedStates.push_back(agg.stateNames[i]);
    } else {
      fsmRep.unvisitedStates.push_back(agg.stateNames[i]);
    }
  }
  fsmRep.statePercent =
      computeCoveragePercent(fsmRep.statesCovered, fsmRep.statesTotal);

  for (size_t i = 0; i < agg.transOrder.size(); ++i) {
    auto tIt = agg.transByOrder.find(i);
    if (tIt != agg.transByOrder.end())
      fsmRep.transitions.push_back(tIt->second);
  }
  std::sort(fsmRep.transitions.begin(), fsmRep.transitions.end(),
            [](const SimFsmTransitionReport &a,
               const SimFsmTransitionReport &b) {
              return std::tie(a.line, a.column, a.fromState, a.toState) <
                     std::tie(b.line, b.column, b.fromState, b.toState);
            });
  fsmRep.transitionsTotal = fsmRep.transitions.size();
  for (const auto &tr : fsmRep.transitions) {
    if (tr.hits > 0ULL)
      ++fsmRep.transitionsCovered;
  }
  fsmRep.transitionPercent =
      computeCoveragePercent(fsmRep.transitionsCovered, fsmRep.transitionsTotal);
  return fsmRep;
}

// @req CLI-1.5-008
SimCoverageReport SimCoverageAggregator::finalize() const {
  SimCoverageReport rep;

  std::map<std::string, std::vector<SimFileGuardReport>> guardsPerFile;
  for (const auto &kv : guardsByKey_)
    guardsPerFile[kv.second.file].push_back(kv.second);

  uint64_t totalGuardsCov = 0;
  uint64_t totalGuardsAll = 0;
  uint64_t totalLinesCov = 0;
  uint64_t totalLinesAll = 0;
  for (auto &[fileName, gList] : guardsPerFile) {
    SimFileCoverageReport fileRep =
        buildSingleFileReport(fileName, std::move(gList));
    totalGuardsCov += fileRep.guardsCovered;
    totalGuardsAll += fileRep.guardsTotal;
    totalLinesCov += fileRep.linesCovered;
    totalLinesAll += fileRep.linesTotal;
    rep.files.push_back(std::move(fileRep));
  }

  std::vector<std::pair<FsmKey, AggFsmData>> sortedFsms = fsmsByKey_;
  std::sort(sortedFsms.begin(), sortedFsms.end(),
            [](const auto &a, const auto &b) {
              return std::tie(a.second.displayFile, a.second.line,
                              a.second.column, a.second.owningModule) <
                     std::tie(b.second.displayFile, b.second.line,
                              b.second.column, b.second.owningModule);
            });

  std::map<std::string, size_t> baseNameCounts;
  for (const auto &kv : sortedFsms) {
    std::string base =
        kv.second.owningModule.empty() ? "fsm" : kv.second.owningModule;
    ++baseNameCounts[kv.second.displayFile + "::" + base];
  }
  std::map<std::string, size_t> baseNameSeen;

  uint64_t totalStatesCov = 0;
  uint64_t totalStatesAll = 0;
  uint64_t totalTransCov = 0;
  uint64_t totalTransAll = 0;
  for (const auto &kv : sortedFsms) {
    const auto &agg = kv.second;
    std::string base = agg.owningModule.empty() ? "fsm" : agg.owningModule;
    std::string countKey = agg.displayFile + "::" + base;
    size_t ord = ++baseNameSeen[countKey];
    std::string resolvedName = (baseNameCounts[countKey] > 1U)
                                   ? (base + "#" + std::to_string(ord))
                                   : base;
    SimFsmCoverageReport fsmRep =
        buildFsmReportEntry(agg, std::move(resolvedName));
    totalStatesCov += fsmRep.statesCovered;
    totalStatesAll += fsmRep.statesTotal;
    totalTransCov += fsmRep.transitionsCovered;
    totalTransAll += fsmRep.transitionsTotal;
    rep.fsms.push_back(std::move(fsmRep));
  }

  rep.summary.guards = {totalGuardsCov, totalGuardsAll,
                        computeCoveragePercent(totalGuardsCov, totalGuardsAll)};
  rep.summary.lines = {totalLinesCov, totalLinesAll,
                       computeCoveragePercent(totalLinesCov, totalLinesAll)};
  rep.summary.fsmStates = {
      totalStatesCov, totalStatesAll,
      computeCoveragePercent(totalStatesCov, totalStatesAll)};
  rep.summary.fsmTransitions = {
      totalTransCov, totalTransAll,
      computeCoveragePercent(totalTransCov, totalTransAll)};
  return rep;
}

// @req CLI-1.5-008
void writeSimCoverageObjectJson(std::ostream &os, const SimCoverageReport &rep) {
  os << "{\"schema_version\":\"1.0\",\"summary\":{"
     << "\"guards\":";
  writeMetricSummaryJson(os, rep.summary.guards);
  os << ",\"lines\":";
  writeMetricSummaryJson(os, rep.summary.lines);
  os << ",\"fsm_states\":";
  writeMetricSummaryJson(os, rep.summary.fsmStates);
  os << ",\"fsm_transitions\":";
  writeMetricSummaryJson(os, rep.summary.fsmTransitions);
  os << "},\"files\":[";
  for (size_t i = 0; i < rep.files.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeFileCoverageJson(os, rep.files[i]);
  }
  os << "],\"fsms\":[";
  for (size_t i = 0; i < rep.fsms.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeFsmCoverageJson(os, rep.fsms[i]);
  }
  os << "]}";
}

std::string renderSimCoverageJson(const SimCoverageReport &rep) {
  std::ostringstream os;
  writeSimCoverageObjectJson(os, rep);
  os << "\n";
  return os.str();
}

// @req CLI-1.5-008
std::string renderSimCoverageText(const SimCoverageReport &rep) {
  std::ostringstream os;
  const auto &s = rep.summary;
  os << "Coverage Summary:\n"
     << "  Guards          : " << s.guards.covered << "/" << s.guards.total
     << " (" << formatPercentFixed2(s.guards.percent) << "%)\n"
     << "  Lines           : " << s.lines.covered << "/" << s.lines.total
     << " (" << formatPercentFixed2(s.lines.percent) << "%)\n"
     << "  FSM States      : " << s.fsmStates.covered << "/"
     << s.fsmStates.total << " (" << formatPercentFixed2(s.fsmStates.percent)
     << "%)\n"
     << "  FSM Transitions : " << s.fsmTransitions.covered << "/"
     << s.fsmTransitions.total << " ("
     << formatPercentFixed2(s.fsmTransitions.percent) << "%)\n";

  if (!rep.files.empty()) {
    os << "\nFile Coverage:\n";
    for (const auto &f : rep.files) {
      os << "  " << f.file << "\n"
         << "    Guards : " << f.guardsCovered << "/" << f.guardsTotal << " ("
         << formatPercentFixed2(f.guardPercent) << "%)\n"
         << "    Lines  : " << f.linesCovered << "/" << f.linesTotal << " ("
         << formatPercentFixed2(f.linePercent) << "%) | uncovered lines: ";
      writeJoinedIntListOrNone(os, f.uncoveredLines);
    }
  }

  if (!rep.fsms.empty()) {
    os << "\nFSM Coverage:\n";
    for (const auto &fsm : rep.fsms) {
      os << "  " << fsm.name << " (" << fsm.file << ":" << fsm.line << ")\n"
         << "    States      : " << fsm.statesCovered << "/" << fsm.statesTotal
         << " (" << formatPercentFixed2(fsm.statePercent)
         << "%) | unvisited states: ";
      writeJoinedStrListOrNone(os, fsm.unvisitedStates);
      os << "    Transitions : " << fsm.transitionsCovered << "/"
         << fsm.transitionsTotal << " ("
         << formatPercentFixed2(fsm.transitionPercent) << "%)\n";
    }
  }
  return os.str();
}

} // namespace nsx::sim
