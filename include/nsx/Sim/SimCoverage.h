// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_SIM_SIMCOVERAGE_H
#define NSX_SIM_SIMCOVERAGE_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Sim/FourState.h"

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::sim {

struct SimGuardHitEntry {
  nsx::fe::SourceLoc loc;
  std::string targetKind;
  std::string targetLogicalName;
  uint64_t hits = 0;
};

struct SimFsmTransitionHitEntry {
  std::string fromState;
  std::string toState;
  nsx::fe::SourceLoc loc;
  uint64_t hits = 0;
};

struct SimFsmHitEntry {
  nsx::fe::SourceLoc loc;
  std::string fallbackName;
  std::vector<std::string> stateNames;
  std::vector<uint64_t> stateHits;
  std::vector<SimFsmTransitionHitEntry> transitions;
};

struct SimModuleCoverage {
  bool enabled = false;
  std::vector<SimGuardHitEntry> guards;
  std::vector<SimFsmHitEntry> fsms;
};

struct SimExprTruthEval {
  const void *ctx = nullptr;
  Bit4 (*evalFn)(const void *ctx, const nsx::fe::CoreExpr &expr) = nullptr;

  Bit4 operator()(const nsx::fe::CoreExpr &expr) const {
    return evalFn(ctx, expr);
  }
};

class SimCoverageTracker {
public:
  void reset(const nsx::fe::CoreModule &mod, bool enable);
  bool isEnabled() const { return enabled_; }
  uint64_t sampledCycles() const { return sampledCycles_; }

  void sampleCombinational(SimExprTruthEval evalTruth);
  void sampleRegisterStep(size_t regIdx, const Vec4 &curVal,
                          SimExprTruthEval evalTruth);
  void sampleMemoryStep(size_t memIdx, SimExprTruthEval evalTruth);
  void noteCommittedRegisterState(size_t regIdx, const Vec4 &curVal,
                                  const Vec4 &nextVal);
  void flushPendingFsmPostState(size_t regIdx);

  SimModuleCoverage exportCoverage() const;

private:
  struct BoundGuardEval {
    const nsx::fe::CoreExpr *guard = nullptr;
    size_t guardOutIdx = 0;
  };

  struct BoundFsmTransEval {
    const nsx::fe::CoreExpr *guard = nullptr;
    size_t transIdx = 0;
    size_t guardOutIdx = 0;
    bool hasGuardOut = false;
  };

  struct BoundFsmRuntime {
    size_t fsmOutIdx = 0;
    std::vector<size_t> stateIdxMap;
    std::vector<BoundFsmTransEval> transitions;
    bool hasPendingPostState = false;
    Vec4 lastPreVal;
    Vec4 lastPostVal;
  };

  struct BuildContext;

  static void applyPendingFsmPostState(const BoundFsmRuntime &rt,
                                       std::vector<SimFsmHitEntry> &fsms);
  void bindCombSignalDrives(const std::string &rawName,
                            const nsx::fe::SourceLoc &declLoc,
                            const std::vector<nsx::fe::CoreGuardedValue> &drives,
                            const char *defaultKind, bool isInoutList,
                            BuildContext &bctx);
  void bindNonFsmRegWrites(size_t regIdx, const nsx::fe::CoreReg &r,
                           BuildContext &bctx);
  void bindSingleFsmTransition(const nsx::fe::CoreReg &r,
                               const nsx::fe::CoreGuardedValue &tr,
                               bool bindRuntime, BoundFsmRuntime &rt,
                               BuildContext &bctx);
  void bindFsmRegister(const nsx::fe::CoreModule &mod, size_t regIdx,
                       const nsx::fe::CoreReg &r, BuildContext &bctx);
  void bindMemoryWrites(size_t memIdx, const nsx::fe::CoreMem &m,
                        BuildContext &bctx);

  bool enabled_ = false;
  uint64_t sampledCycles_ = 0;
  std::vector<SimGuardHitEntry> guardsOut_;
  std::vector<SimFsmHitEntry> fsmsOut_;
  std::vector<BoundGuardEval> combEvals_;
  std::vector<std::vector<BoundGuardEval>> regWriteEvals_;
  std::vector<std::vector<BoundGuardEval>> memWriteEvals_;
  std::unordered_map<size_t, BoundFsmRuntime> fsmByRegIdx_;
};

struct SimMetricSummary {
  uint64_t covered = 0;
  uint64_t total = 0;
  double percent = 100.0;
};

struct SimCoverageSummary {
  SimMetricSummary guards;
  SimMetricSummary lines;
  SimMetricSummary fsmStates;
  SimMetricSummary fsmTransitions;
};

struct SimFileGuardReport {
  std::string file;
  int line = 1;
  int column = 1;
  std::string kind;
  std::string target;
  uint64_t hits = 0;
};

struct SimFileCoverageReport {
  std::string file;
  uint64_t guardsCovered = 0;
  uint64_t guardsTotal = 0;
  double guardPercent = 100.0;
  uint64_t linesCovered = 0;
  uint64_t linesTotal = 0;
  double linePercent = 100.0;
  std::vector<int> coveredLines;
  std::vector<int> uncoveredLines;
  std::vector<SimFileGuardReport> guards;
};

struct SimFsmStateReport {
  std::string name;
  uint64_t hits = 0;
};

struct SimFsmTransitionReport {
  std::string fromState;
  std::string toState;
  std::string file;
  int line = 1;
  int column = 1;
  uint64_t hits = 0;
};

struct SimFsmCoverageReport {
  std::string name;
  std::string file;
  int line = 1;
  int column = 1;
  uint64_t statesCovered = 0;
  uint64_t statesTotal = 0;
  double statePercent = 100.0;
  std::vector<std::string> visitedStates;
  std::vector<std::string> unvisitedStates;
  std::vector<SimFsmStateReport> states;
  uint64_t transitionsCovered = 0;
  uint64_t transitionsTotal = 0;
  double transitionPercent = 100.0;
  std::vector<SimFsmTransitionReport> transitions;
};

struct SimCoverageReport {
  SimCoverageSummary summary;
  std::vector<SimFileCoverageReport> files;
  std::vector<SimFsmCoverageReport> fsms;
};

struct SimResolvedSourceLoc {
  bool include = false;
  std::string canonicalFileKey;
  std::string displayFile;
  std::string owningModule;
};

struct SimLocResolver {
  const void *ctx = nullptr;
  SimResolvedSourceLoc (*resolveFn)(const void *ctx,
                                    const nsx::fe::SourceLoc &loc) = nullptr;

  SimResolvedSourceLoc operator()(const nsx::fe::SourceLoc &loc) const {
    return resolveFn(ctx, loc);
  }
};

class SimCoverageAggregator {
public:
  void addModuleCoverage(const SimModuleCoverage &cov, SimLocResolver resolver);
  void seedBaselineModule(const nsx::fe::CoreModule &mod,
                          SimLocResolver resolver);
  bool hasAnyItems() const {
    return !guardsByKey_.empty() || !fsmsByKey_.empty();
  }

  SimCoverageReport finalize() const;

private:
  struct GuardKey {
    std::string fileKey;
    int line = 1;
    int column = 1;
    std::string kindGroup;
    std::string subTarget;

    bool operator<(const GuardKey &o) const;
  };

  struct FsmKey {
    std::string fileKey;
    int line = 1;
    int column = 1;

    bool operator<(const FsmKey &o) const;
  };

  struct TransKey {
    std::string fileKey;
    int line = 1;
    int column = 1;
    std::string fromState;
    std::string toState;

    bool operator<(const TransKey &o) const;
  };

  struct AggFsmData {
    std::string displayFile;
    std::string owningModule;
    int line = 1;
    int column = 1;
    std::vector<std::string> stateNames;
    std::vector<uint64_t> stateHits;
    std::vector<TransKey> transOrder;
    std::unordered_map<size_t, SimFsmTransitionReport> transByOrder;
  };

  void mergeSingleGuard(const SimGuardHitEntry &g, SimLocResolver resolver);
  static void mergeFsmTransition(AggFsmData &agg,
                                 const SimFsmTransitionHitEntry &tr,
                                 const SimResolvedSourceLoc &fsmLoc,
                                 SimLocResolver resolver);
  void mergeSingleFsm(const SimFsmHitEntry &f, SimLocResolver resolver);
  static SimFsmCoverageReport buildFsmReportEntry(const AggFsmData &agg,
                                                  std::string resolvedName);

  std::vector<std::pair<GuardKey, SimFileGuardReport>> guardsByKey_;
  std::vector<std::pair<FsmKey, AggFsmData>> fsmsByKey_;
};

double computeCoveragePercent(uint64_t covered, uint64_t total);

void writeSimCoverageObjectJson(std::ostream &os, const SimCoverageReport &rep);
std::string renderSimCoverageJson(const SimCoverageReport &rep);
std::string renderSimCoverageText(const SimCoverageReport &rep);

} // namespace nsx::sim

#endif // NSX_SIM_SIMCOVERAGE_H
