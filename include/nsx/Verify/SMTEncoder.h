// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_VERIFY_SMTENCODER_H
#define NSX_VERIFY_SMTENCODER_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <bitwuzla/cpp/bitwuzla.h>

#include <cstddef>
#include <cstdint>
#include <functional> // IWYU pragma: keep
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::verify {

inline constexpr unsigned kMaxSmtUnrollBound = 10000U;

enum class InitialStateMode {
  ResetInit,
  Unconstrained,
};

struct SMTUnrollOptions {
  unsigned bound = 20;
  InitialStateMode initialMode = InitialStateMode::ResetInit;
  bool constrainResetInactive = true;
  std::string symbolPrefix;
};

struct DualTerm {
  bitwuzla::Term term;
  std::string smt2;
  unsigned width = 1;
};

struct DualBool {
  bitwuzla::Term term;
  std::string smt2;
};

struct SMTMemWriteEvent {
  std::string memName;
  unsigned cycle = 0;
  unsigned writeIndex = 0;
  unsigned addrWidth = 1;
  unsigned dataWidth = 1;
  nsx::fe::SourceLoc loc;
  DualBool activeEnable;
  DualBool effectiveEnable;
  DualTerm rawGuard;
  DualTerm addr;
  DualTerm data;
};

struct SMTMemAccessCheck {
  std::string memName;
  unsigned cycle = 0;
  unsigned depth = 1;
  bool isWrite = false;
  const void *siteKey = nullptr;
  nsx::fe::SourceLoc loc;
  DualBool activeCond;
  DualBool outOfBounds;
  DualTerm addr;
};

struct SMTInoutMasks {
  bitwuzla::Term onesMask;
  bitwuzla::Term zerosMask;
};

class SMTEncoder {
public:
  explicit SMTEncoder(bitwuzla::TermManager &tm);

  void unrollModule(const nsx::fe::CoreModule &mod,
                    const SMTUnrollOptions &opts = {});

  bitwuzla::Term encodeExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  std::string encodeExprSmt2(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeExprDual(const nsx::fe::CoreExpr &expr, unsigned cycle);

  DualTerm encodeGuardedList(const std::vector<nsx::fe::CoreGuardedValue> &list,
                             unsigned width, unsigned cycle);

  DualBool bv1ToBool(const DualTerm &bv1);
  DualTerm boolToBv1(const DualBool &b);
  DualTerm resizeBv(const DualTerm &in, unsigned targetWidth, bool isSigned);
  DualTerm makeConstBits(unsigned width, const std::string &hexVal);

  bitwuzla::TermManager &termManager() { return tm_; }
  const nsx::fe::CoreModule *module() const { return mod_; }
  const SMTUnrollOptions &options() const { return opts_; }
  unsigned numCycles() const { return opts_.bound + 1U; }

  bool hasSignal(unsigned cycle, const std::string &name) const;
  DualTerm getSignalDual(unsigned cycle, const std::string &name) const;
  bitwuzla::Term getSignalTerm(unsigned cycle, const std::string &name) const;
  std::string getSignalSmt2(unsigned cycle, const std::string &name) const;

  bool hasMemory(unsigned cycle, const std::string &name) const;
  bitwuzla::Term getMemoryTerm(unsigned cycle, const std::string &name) const;
  std::string getMemorySmt2(unsigned cycle, const std::string &name) const;
  unsigned getMemoryAddrWidth(const std::string &name) const;

  bool hasInoutExtOe(unsigned cycle, const std::string &name) const;
  bitwuzla::Term getInoutExtOeTerm(unsigned cycle,
                                   const std::string &name) const;
  SMTInoutMasks encodeInternalInoutMasks(const nsx::fe::CoreOutput &io,
                                         unsigned cycle);
  using PostEdgePinState =
      std::unordered_map<std::string, std::unordered_set<std::string>>;

  void appendStateEqualityTerms(unsigned c1, unsigned c2,
                                std::vector<bitwuzla::Term> &eqsOut) const;
  void pinPostEdgeObserver(unsigned badCycle, bitwuzla::Bitwuzla &srcSolver,
                           SMTEncoder &dstEnc, bitwuzla::Bitwuzla &dstSolver,
                           PostEdgePinState *pinStateOut = nullptr) const;
  bool refinePostEdgeMemories(unsigned badCycle, bitwuzla::Bitwuzla &srcSolver,
                              SMTEncoder &dstEnc,
                              bitwuzla::Bitwuzla &dstSolver,
                              PostEdgePinState &pinState) const;
  bool solvePostEdgeObserver(unsigned badCycle, bitwuzla::Bitwuzla &srcSolver,
                             SMTEncoder &dstEnc,
                             bitwuzla::Bitwuzla &dstSolver) const;

  DualBool getResetActive(unsigned cycle, const std::string &resetSignal);
  DualBool getResetInactive(unsigned cycle, const std::string &resetSignal);

  const std::vector<bitwuzla::Term> &constraints() const {
    return constraints_;
  }
  const std::vector<std::string> &constraintsSmt2() const {
    return constraintsSmt2_;
  }

  const std::vector<SMTMemWriteEvent> &memWriteEvents() const {
    return memWriteEvents_;
  }
  const std::vector<SMTMemAccessCheck> &memAccessChecks() const {
    return memAccessChecks_;
  }

  bitwuzla::Result checkTransitionSatisfiable();

  std::string emitSmtLib2(
      const std::vector<std::string> &extraBoolAssertionsSmt2 = {}) const;

private:
  struct TriStateDriver {
    DualTerm val;
    DualTerm driven;
  };

  struct MemMeta {
    const nsx::fe::CoreMem *mem = nullptr;
    unsigned addrWidth = 1;
    unsigned dataWidth = 1;
  };

  struct ExprCacheHash {
    size_t operator()(
        const std::pair<unsigned, const nsx::fe::CoreExpr *> &k) const {
      size_t h1 = std::hash<unsigned>{}(k.first);
      size_t h2 = std::hash<const void *>{}(k.second);
      return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
    }
  };

  struct GuardWalkKey {
    unsigned cycle = 0;
    const nsx::fe::CoreExpr *expr = nullptr;
    uint64_t activeId = 0;
    bool operator==(const GuardWalkKey &o) const {
      return cycle == o.cycle && expr == o.expr && activeId == o.activeId;
    }
  };

  struct GuardWalkHash {
    size_t operator()(const GuardWalkKey &k) const {
      size_t h1 = std::hash<unsigned>{}(k.cycle);
      size_t h2 = std::hash<const void *>{}(k.expr);
      size_t h3 = std::hash<uint64_t>{}(k.activeId);
      return h1 ^ (h2 << 1U) ^ (h3 << 2U);
    }
  };

  void resetState();
  void prepareModuleMetadata();
  void initCycleZeroState();
  void unrollSingleCycle(unsigned cycle);
  void bindCycleInputs(unsigned cycle);
  void bindCycleExternOutputs(unsigned cycle);
  void applyCycleAsyncResets(unsigned cycle);
  bool checkExprStateFree(const nsx::fe::CoreExpr &expr);
  bool checkWireStateFree(const std::string &wireName);
  void evalPrereqStateFreeWires(const nsx::fe::CoreExpr &expr, unsigned cycle);
  bool ensureStateFreeWireEvaluated(const std::string &wireName,
                                    unsigned cycle);
  void evaluateCycleWires(unsigned cycle);
  void evaluateCycleOutputs(unsigned cycle);
  void advanceRegisters(unsigned cycle);
  void advanceMemories(unsigned cycle);

  DualTerm computeRegInitValue(const nsx::fe::CoreReg &reg);
  DualTerm computeRegNextValue(const nsx::fe::CoreReg &reg, unsigned cycle);
  std::pair<bitwuzla::Term, std::string>
  computeMemInitArray(const MemMeta &meta);
  std::pair<bitwuzla::Term, std::string>
  computeMemNextArray(const MemMeta &meta, unsigned cycle);

  struct ConstBitsDesc {
    unsigned width = 1;
    std::string hexVal;
    std::string zMaskHex;
    bool hasZ = false;
    std::string xMaskHex = "0";
    bool hasX = false;
  };

  DualTerm encodeExprUncached(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeConstExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeConstBits(const ConstBitsDesc &desc, unsigned cycle);
  DualTerm extractDynamicBit0(const DualTerm &base, const DualTerm &idx);
  DualBool makeIndexInRangeBool(const DualTerm &idx, unsigned limit);
  DualTerm encodeSliceExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeBitSelectExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeConcatExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeBinaryBvExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeShiftExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeCmpExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeReduceExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeMuxExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeMemReadExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm encodeResolveExpr(const nsx::fe::CoreExpr &expr, unsigned cycle);
  DualTerm makeOnesBits(unsigned width);
  TriStateDriver encodeConcatTriStateDriver(const nsx::fe::CoreExpr &drv,
                                            unsigned cycle);
  TriStateDriver encodeSliceTriStateDriver(const nsx::fe::CoreExpr &drv,
                                           unsigned cycle);
  TriStateDriver encodeBitSelectTriStateDriver(const nsx::fe::CoreExpr &drv,
                                               unsigned cycle);
  TriStateDriver encodeResizeTriStateDriver(const nsx::fe::CoreExpr &drv,
                                            unsigned cycle);
  TriStateDriver encodeTriStateDriver(const nsx::fe::CoreExpr &drv,
                                      unsigned cycle);
  struct PostEdgePinCtx {
    bitwuzla::Bitwuzla &srcSolver;
    SMTEncoder &dstEnc;
    bitwuzla::Bitwuzla &dstSolver;
  };

  void pinSingleMemoryCycle(const std::string &memName, unsigned cycle,
                            unsigned addrW,
                            const std::unordered_set<std::string> &addrBins,
                            const PostEdgePinCtx &ctx) const;
  void pinPostEdgeMemories(unsigned badCycle, bitwuzla::Bitwuzla &srcSolver,
                           SMTEncoder &dstEnc, bitwuzla::Bitwuzla &dstSolver,
                           PostEdgePinState *pinStateOut = nullptr) const;

  struct MemAccessSite {
    const MemMeta *meta = nullptr;
    unsigned cycle = 0;
    bool isWrite = false;
    const void *siteKey = nullptr;
    nsx::fe::SourceLoc loc;
  };

  void collectGuardedMemReads(const nsx::fe::CoreExpr &expr, unsigned cycle,
                              const DualBool &activeCond);
  void recordMemAccessCheck(const MemAccessSite &site,
                            const DualBool &activeCond, const DualTerm &addr);

  DualBool makeTrueBool();
  DualBool makeFalseBool();
  DualBool makeNotBool(const DualBool &a);
  DualBool makeAndBool(const DualBool &a, const DualBool &b);
  DualBool makeOrBool(const DualBool &a, const DualBool &b);
  DualTerm makeIteBv(const DualBool &cond, const DualTerm &tVal,
                     const DualTerm &fVal);
  DualTerm extractBv(const DualTerm &in, unsigned hi, unsigned lo);
  DualTerm concatBvs(const std::vector<DualTerm> &parts);
  DualTerm allocSymbolicBv(const std::string &rawSym, unsigned width);
  std::pair<bitwuzla::Term, std::string>
  allocSymbolicArray(const std::string &rawSym, unsigned addrW, unsigned dataW);
  DualTerm bindDefBv(const std::string &rawSym, const DualTerm &val);
  std::pair<bitwuzla::Term, std::string>
  bindDefArray(const std::string &rawSym, unsigned addrW, unsigned dataW,
               const bitwuzla::Term &arrTerm, const std::string &arrSmt2);
  void addConstraint(const DualBool &cond);

  bitwuzla::TermManager &tm_;
  const nsx::fe::CoreModule *mod_ = nullptr;
  SMTUnrollOptions opts_;
  uint64_t nextUid_ = 0;

  std::unordered_set<std::string> resetPortNames_;
  std::unordered_set<std::string> inoutPortNames_;
  std::unordered_map<std::string, const nsx::fe::CoreWire *> wireMeta_;
  std::unordered_map<std::string, int> wireStateFreeState_;
  std::unordered_set<std::string> evalVisitingWires_;
  std::unordered_map<std::string, MemMeta> memMeta_;
  std::vector<std::unordered_map<std::string, DualTerm>> signalEnv_;
  std::vector<std::unordered_map<std::string, DualTerm>> inoutExtOeEnv_;
  std::vector<std::unordered_map<std::string,
                                 std::pair<bitwuzla::Term, std::string>>>
      memEnv_;

  std::unordered_map<std::pair<unsigned, const nsx::fe::CoreExpr *>, DualTerm,
                     ExprCacheHash>
      exprCache_;
  std::unordered_set<GuardWalkKey, GuardWalkHash> guardWalkVisited_;

  std::vector<std::string> smtDecls_;
  std::vector<std::string> smtDefs_;
  std::vector<bitwuzla::Term> constraints_;
  std::vector<std::string> constraintsSmt2_;
  std::vector<SMTMemWriteEvent> memWriteEvents_;
  std::vector<SMTMemAccessCheck> memAccessChecks_;
};

/// Convenience helper: unrolls `mod` for `opts.bound` cycles and emits a
/// standalone `(set-logic QF_ABV)` SMT-LIB2 document while verifying internal
/// Bitwuzla term construction.
bool encodeModuleToSmtLib2(const nsx::fe::CoreModule &mod,
                           const SMTUnrollOptions &opts, std::string &smt2Out,
                           std::string &errOut);

} // namespace nsx::verify

#endif // NSX_VERIFY_SMTENCODER_H
