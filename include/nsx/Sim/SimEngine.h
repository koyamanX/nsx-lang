// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_SIM_SIMENGINE_H
#define NSX_SIM_SIMENGINE_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimCoverage.h"

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::sim {

enum class SimStopReason {
  Running,
  MaxCycles,
  Finish,
  Stop,
  MemHazard,
  StimulusDone,
};

const char *simStopReasonToString(SimStopReason reason);

struct SimEvent {
  uint64_t cycle = 0;
  std::string kind; // "display", "write", "monitor", "finish", "stop", "warning", "error"
  std::string reqId;
  std::string target;
  std::string text;
};

struct SimSignalTrace {
  std::string name;
  std::string displayName;
  std::vector<std::string> scopePath;
  std::string localName;
  std::string kind; // "clock", "reset", "input", "output", "inout", "wire", "reg", "fsm", "control"
  unsigned width = 1;
  bool isControl = false;
  std::string controlKind;
  std::vector<std::string> fsmEnum;
  std::vector<std::string> cycleBinValues;
  std::vector<std::string> cycleHexValues;
  std::vector<std::string> cycleStateNames;
  std::vector<uint64_t> firedCycles;
};

struct SimCycleControlSnapshot {
  uint64_t cycle = 0;
  std::vector<std::string> firedControls;
  uint64_t activeGuardCount = 0;
  uint64_t totalGuardCount = 0;
};

struct SimTraceData {
  uint64_t numCycles = 0;
  std::string clockName = "m_clock";
  std::string resetName = "p_reset";
  bool clockRisingEdge = true;
  bool resetActiveHigh = true;
  std::vector<SimSignalTrace> signals;
  std::vector<SimCycleControlSnapshot> cycleControls;
  std::vector<bool> syntheticTopClockSteps;
};

struct SimConfig {
  uint64_t maxCycles = 100000;
  uint64_t resetCycles = 1;
  bool recordWaveform = false;
  bool enableRuntimeChecks = true;
  bool executeSimTasks = true;
  bool collectCoverage = false;
};

struct SimRunResult {
  std::string moduleName;
  SimStopReason stopReason = SimStopReason::Running;
  uint64_t cyclesExecuted = 0;
  std::string stdoutText;
  std::vector<std::string> warnings;
  std::vector<std::string> errors;
  std::vector<SimEvent> events;
  std::unordered_map<std::string, Vec4> finalSamples;
  std::vector<std::unordered_map<std::string, Vec4>> scriptedSamples;
  SimTraceData trace;
  SimModuleCoverage coverage;

  bool passed() const {
    return errors.empty() && stopReason != SimStopReason::Stop &&
           stopReason != SimStopReason::MemHazard;
  }
};

class SimEngine {
public:
  explicit SimEngine(const nsx::fe::CoreModule &mod, const SimConfig &cfg = {});

  void resetToInitialState();
  bool setReset(bool active);
  bool driveInput(const std::string &name, const Vec4 &val);
  void driveInputBatch(
      const std::vector<std::pair<std::string, Vec4>> &updates);
  bool driveInputLiteral(const std::string &name, std::string_view literal,
                         std::string &errOut);
  void settleCombinational();
  void tick();

  bool hasSignal(const std::string &name) const;
  Vec4 sampleSignal(const std::string &name);
  Vec4 readMemoryWord(const std::string &memName, unsigned index) const;

  SimRunResult runAuto();
  bool runStimulusScript(std::string_view scriptText, std::string &errOut);
  SimRunResult finalizeResult();

  uint64_t currentCycle() const { return cycleCount_; }
  bool isStopped() const { return stopped_; }
  SimStopReason stopReason() const { return stopReason_; }

private:
  struct MonitorState {
    bool armed = false;
    std::vector<Vec4> lastArgs;
  };

  void addDistinctClock(const std::string &clkSignal);
  void initTraceDescriptors();
  bool applyAsyncResetToRegisters();
  bool applyAsyncResetToMemories();
  bool applySingleAsyncResetPass();
  void applyAsyncReset();
  void evaluateWiresAndOutputs();
  Vec4 evalExpr(const nsx::fe::CoreExpr &expr) const;
  Vec4 evalGuardedList(const std::vector<nsx::fe::CoreGuardedValue> &list,
                       unsigned width) const;
  bool isResetActiveBit(Bit4 rstBit) const;
  bool isSignalResetActive(const std::string &rstName);
  bool isTopResetActive();
  SimExprTruthEval makeExprTruthEval() const;
  static Bit4 evalExprTruthThunk(const void *ctx,
                                 const nsx::fe::CoreExpr &expr);
  bool isFiredClock(const std::unordered_map<std::string, bool> &fired,
                    const std::string &clkSignal) const;
  bool hasMemoryRunNormalTick(const std::string &memName) const;
  void recordTermination(SimStopReason reason);
  Bit4 evalClockTruth(const std::string &clkName);
  std::unordered_map<std::string, bool> computeTickFiredClocks();
  void stepFiredRegisters(const std::unordered_map<std::string, bool> &fired,
                          std::unordered_map<std::string, Vec4> &nextRegs,
                          std::vector<size_t> &activeNonResetRegs);
  bool stepFiredMemories(
      const std::unordered_map<std::string, bool> &fired,
      std::unordered_map<std::string, std::vector<Vec4>> &nextMems,
      std::vector<std::string> &hazardousMems,
      std::vector<std::string> &normalTickMems);
  void commitStepFsmCoverage(
      const std::vector<size_t> &activeNonResetRegs,
      const std::unordered_map<std::string, Vec4> &nextRegs);
  void executeClockStep(const std::unordered_map<std::string, bool> &fired);
  void executeClockCascade(std::unordered_map<std::string, bool> fired);
  Vec4 computeRegisterNext(const nsx::fe::CoreReg &reg, const Vec4 &curVal);
  std::vector<Vec4> computeMemoryNext(const nsx::fe::CoreMem &mem,
                                      const std::vector<Vec4> &curWords,
                                      bool &fatalStopOut);
  void dispatchSimTask(size_t idx, const nsx::fe::CoreSimTask &st,
                       std::vector<Vec4> argVals);
  void evaluatePreEdgeSimTasks(
      const std::unordered_map<std::string, bool> &fired);
  void evaluatePostEdgeMonitors();
  void accumulateGuardCounts(
      const std::vector<nsx::fe::CoreGuardedValue> &list,
      SimCycleControlSnapshot &ctrlSnap) const;
  void recordCurrentCycleWaveform(bool syntheticTopClock);
  void recordFinalSnapshot();
  bool handleStimTick(std::istringstream &ls, unsigned lineNo,
                      std::string &errOut);
  bool handleStimDrive(std::istringstream &ls, unsigned lineNo,
                       std::string &errOut);
  void handleStimSample(std::istringstream &ls);
  bool dispatchStimLine(const std::string &line, unsigned lineNo,
                        std::string &errOut);

  const nsx::fe::CoreModule &mod_;
  SimConfig cfg_;
  uint64_t cycleCount_ = 0;
  std::unordered_map<std::string, bool> memHasRunNormalTick_;
  bool stopped_ = false;
  bool combSampledSinceSettle_ = false;
  SimStopReason stopReason_ = SimStopReason::Running;

  std::unordered_map<std::string, unsigned> inputWidths_;
  std::unordered_map<std::string, nsx::fe::CorePort::Dir> inputDirs_;
  std::unordered_map<std::string, std::string> inoutResolvedMap_;
  std::vector<std::string> distinctClocks_;

  std::unordered_map<std::string, Vec4> inputVals_;
  std::unordered_map<std::string, Vec4> regVals_;
  std::unordered_map<std::string, Vec4> wireVals_;
  std::unordered_map<std::string, Vec4> outputVals_;
  std::unordered_map<std::string, std::vector<Vec4>> memVals_;

  std::vector<MonitorState> monitors_;
  std::string stdoutBuf_;
  std::vector<std::string> warnings_;
  std::vector<std::string> errors_;
  std::vector<SimEvent> events_;
  std::vector<std::unordered_map<std::string, Vec4>> scriptedSamples_;
  SimTraceData trace_;
  SimCoverageTracker coverageTracker_;
};

} // namespace nsx::sim

#endif // NSX_SIM_SIMENGINE_H
