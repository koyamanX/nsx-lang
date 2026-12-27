// SPDX-License-Identifier: Apache-2.0
#include "nsx/Sim/SimEngine.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimCoverage.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <memory> // IWYU pragma: keep
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::sim {

using namespace nsx::fe;

namespace {

Vec4 makeRegInitVec(const CoreReg &r) {
  HexMaskLiteral lit;
  lit.width = r.width;
  lit.valHex = r.initHexVal;
  lit.zMaskHex = r.initZMaskHex;
  lit.hasZ = r.initHasZ;
  return Vec4::fromHexMasks(lit);
}

std::vector<Vec4> makeInitialMemoryWords(const CoreMem &m) {
  if (!m.hasInit)
    return std::vector<Vec4>(m.depth, Vec4::allX(m.width));
  std::vector<Vec4> words;
  words.reserve(m.depth);
  for (unsigned k = 0; k < m.depth; ++k) {
    if (k < m.initHexVals.size()) {
      HexMaskLiteral lit;
      lit.width = m.width;
      lit.valHex = m.initHexVals[k];
      if (k < m.initZMaskHexVals.size())
        lit.zMaskHex = m.initZMaskHexVals[k];
      if (k < m.initHasZVals.size())
        lit.hasZ = m.initHasZVals[k];
      words.push_back(Vec4::fromHexMasks(lit));
    } else {
      words.push_back(Vec4::allZero(m.width));
    }
  }
  return words;
}

bool classifyControlSignal(const std::string &rawName, std::string &ctrlKind) {
  if (rawName.rfind("__nsx_ctl_", 0) == 0 ||
      rawName.find("____nsx_ctl_") != std::string::npos ||
      rawName.rfind("__ctrl_", 0) == 0 ||
      rawName.find("____ctrl_") != std::string::npos) {
    ctrlKind = "seq_proc_ctrl";
    return true;
  }
  if (rawName.rfind("__act_", 0) == 0 || rawName.find("____act_") != std::string::npos ||
      rawName.find("__func_") != std::string::npos) {
    ctrlKind = "func_activation";
    return true;
  }
  if (rawName.rfind("__proc_", 0) == 0 || rawName.find("____proc_") != std::string::npos) {
    ctrlKind = "proc_state";
    return true;
  }
  return false;
}

std::vector<std::string> splitDoubleUnderscore(const std::string &rawName) {
  std::vector<std::string> parts;
  size_t pos = 0;
  while (pos <= rawName.size()) {
    size_t sep = rawName.find("__", pos);
    if (sep == std::string::npos) {
      parts.push_back(rawName.substr(pos));
      break;
    }
    parts.push_back(rawName.substr(pos, sep - pos));
    pos = sep + 2U;
  }
  return parts;
}

void partitionHierarchySegments(const std::vector<std::string> &parts,
                                const std::string &rawName,
                                std::vector<std::string> &instSegsOut,
                                std::string &leafOut) {
  instSegsOut.clear();
  leafOut.clear();
  for (size_t i = 0; i < parts.size(); ++i) {
    if (parts[i] == "m" && i + 1U < parts.size()) {
      if (!leafOut.empty())
        leafOut.push_back('.');
      leafOut += parts[i + 1U];
      ++i;
      continue;
    }
    if (i + 1U < parts.size() && !parts[i].empty() && leafOut.empty()) {
      instSegsOut.push_back(parts[i]);
    } else {
      if (!leafOut.empty())
        leafOut.push_back('_');
      leafOut += parts[i];
    }
  }
  if (leafOut.empty())
    leafOut = rawName;
}

std::string formatHierarchyDisplayName(const std::vector<std::string> &instSegs,
                                       const std::string &leaf,
                                       const std::string &explicitDisplay) {
  if (!explicitDisplay.empty() &&
      (instSegs.empty() || explicitDisplay.find('.') != std::string::npos)) {
    return explicitDisplay;
  }
  if (instSegs.empty())
    return leaf;
  std::string joined;
  for (const auto &seg : instSegs) {
    joined += seg;
    joined.push_back('.');
  }
  if (!explicitDisplay.empty() && explicitDisplay.rfind("__", 0) != 0)
    joined += explicitDisplay;
  else
    joined += leaf;
  return joined;
}

void splitNsxHierarchyName(const std::string &moduleName,
                           const std::string &rawName,
                           const std::string &explicitDisplay,
                           std::vector<std::string> &scopePathOut,
                           std::string &localNameOut,
                           std::string &displayOut) {
  scopePathOut.clear();
  scopePathOut.push_back(moduleName);
  if (rawName.rfind("__", 0) == 0) {
    localNameOut = rawName;
    displayOut = explicitDisplay.empty() ? rawName : explicitDisplay;
    return;
  }

  std::vector<std::string> parts = splitDoubleUnderscore(rawName);
  std::vector<std::string> instSegs;
  std::string leaf;
  partitionHierarchySegments(parts, rawName, instSegs, leaf);
  for (const auto &seg : instSegs)
    scopePathOut.push_back(seg);
  localNameOut = leaf;
  displayOut = formatHierarchyDisplayName(instSegs, leaf, explicitDisplay);
}

std::string resolveFsmStateLabel(const std::vector<std::string> &names,
                                 const Vec4 &val) {
  auto idxOpt = val.toUint64();
  if (!idxOpt.has_value() || *idxOpt >= names.size())
    return "X";
  return names[static_cast<size_t>(*idxOpt)];
}

std::string trimWs(std::string_view sv) {
  while (!sv.empty() &&
         std::isspace(static_cast<unsigned char>(sv.front())) != 0)
    sv.remove_prefix(1);
  while (!sv.empty() &&
         std::isspace(static_cast<unsigned char>(sv.back())) != 0)
    sv.remove_suffix(1);
  return std::string(sv);
}

std::string stripStimComments(std::string rawLine) {
  size_t hashPos = rawLine.find('#');
  if (hashPos != std::string::npos)
    rawLine.erase(hashPos);
  size_t slashPos = rawLine.find("//");
  if (slashPos != std::string::npos)
    rawLine.erase(slashPos);
  return trimWs(rawLine);
}

std::string classifyPortTraceKind(const CorePort &p,
                                  const CompileConfig &cfg) {
  if (p.role == "clock" || p.name == cfg.clockName)
    return "clock";
  if (p.role == "reset" || p.name == cfg.resetName)
    return "reset";
  if (p.dir == CorePort::Dir::Output)
    return "output";
  if (p.dir == CorePort::Dir::Inout)
    return "inout";
  return "input";
}

std::string classifyRegTraceKind(const CoreReg &r, bool isCtrl) {
  if (r.isFsmState)
    return "fsm";
  if (isCtrl)
    return "control";
  return "reg";
}

void appendTraceDescriptor(const std::string &moduleName,
                           const std::string &dispHint, SimSignalTrace st,
                           SimTraceData &trace) {
  st.width = std::max(1U, st.width);
  splitNsxHierarchyName(moduleName, st.name, dispHint, st.scopePath,
                        st.localName, st.displayName);
  trace.signals.push_back(std::move(st));
}

void addPortTraceDescriptors(const CoreModule &mod, SimTraceData &trace) {
  for (const auto &p : mod.ports) {
    SimSignalTrace st;
    st.name = p.name;
    st.kind = classifyPortTraceKind(p, mod.config);
    st.width = p.width;
    bool is1BitPort = (p.width == 1U && p.dir != CorePort::Dir::Inout &&
                       st.kind != "clock" && st.kind != "reset");
    st.isControl = false;
    st.controlKind = is1BitPort ? "port_1bit" : "";
    appendTraceDescriptor(mod.name, "", std::move(st), trace);
  }
}

void addRegTraceDescriptors(const CoreModule &mod, SimTraceData &trace) {
  for (const auto &r : mod.registers) {
    if (r.name.rfind("__sim_", 0) == 0 ||
        r.displayName.rfind("__sim_", 0) == 0) {
      continue;
    }
    SimSignalTrace st;
    st.name = r.name;
    st.isControl = classifyControlSignal(r.name, st.controlKind);
    st.kind = classifyRegTraceKind(r, st.isControl);
    st.width = r.width;
    st.fsmEnum = r.fsmStateNames;
    appendTraceDescriptor(mod.name, r.displayName, std::move(st), trace);
  }
}

void addWireTraceDescriptors(const CoreModule &mod, SimTraceData &trace) {
  for (const auto &w : mod.wires) {
    if (w.name.size() > 10U &&
        w.name.compare(w.name.size() - 10U, 10U, "__resolved") == 0) {
      continue;
    }
    SimSignalTrace st;
    st.name = w.name;
    st.isControl = classifyControlSignal(w.name, st.controlKind);
    if (w.name.rfind("__", 0) == 0 && !st.isControl)
      continue;
    st.kind = st.isControl ? "control" : "wire";
    st.width = w.width;
    appendTraceDescriptor(mod.name, "", std::move(st), trace);
  }
}

} // namespace

const char *simStopReasonToString(SimStopReason reason) {
  switch (reason) {
  case SimStopReason::Running:
    return "running";
  case SimStopReason::MaxCycles:
    return "max_cycles";
  case SimStopReason::Finish:
    return "finish";
  case SimStopReason::Stop:
    return "stop";
  case SimStopReason::MemHazard:
    return "mem_hazard";
  case SimStopReason::StimulusDone:
    return "stimulus_done";
  }
  return "running";
}

SimEngine::SimEngine(const CoreModule &mod, const SimConfig &cfg)
    : mod_(mod), cfg_(cfg) {
  for (const auto &p : mod_.ports) {
    if (p.dir == CorePort::Dir::Input || p.dir == CorePort::Dir::Inout) {
      inputWidths_[p.name] = std::max(1U, p.width);
      inputDirs_[p.name] = p.dir;
    }
  }
  for (const auto &io : mod_.inouts) {
    std::string resolvedName = io.name + "__resolved";
    for (const auto &w : mod_.wires) {
      if (w.name == resolvedName) {
        inoutResolvedMap_[io.name] = resolvedName;
        break;
      }
    }
  }
  if (inputWidths_.count(mod_.config.clockName) > 0U ||
      !mod_.simTasks.empty()) {
    addDistinctClock(mod_.config.clockName);
  }
  for (const auto &r : mod_.registers)
    addDistinctClock(r.clockSignal);
  for (const auto &m : mod_.memories)
    addDistinctClock(m.clockSignal);
  for (const auto &st : mod_.simTasks)
    addDistinctClock(st.clockSignal);
  resetToInitialState();
}

void SimEngine::addDistinctClock(const std::string &clkSignal) {
  std::string clk =
      clkSignal.empty() ? mod_.config.clockName : clkSignal;
  if (clk.empty())
    return;
  if (std::find(distinctClocks_.begin(), distinctClocks_.end(), clk) ==
      distinctClocks_.end()) {
    distinctClocks_.push_back(std::move(clk));
  }
}

void SimEngine::initTraceDescriptors() {
  trace_ = SimTraceData{};
  trace_.clockName = mod_.config.clockName;
  trace_.resetName = mod_.config.resetName;
  trace_.clockRisingEdge = (mod_.config.clockEdge == ClockEdge::Rising);
  trace_.resetActiveHigh =
      (mod_.config.resetPolarity == ResetPolarity::ActiveHigh);
  if (!cfg_.recordWaveform)
    return;

  addPortTraceDescriptors(mod_, trace_);
  addRegTraceDescriptors(mod_, trace_);
  addWireTraceDescriptors(mod_, trace_);
}

void SimEngine::resetToInitialState() {
  cycleCount_ = 0;
  memHasRunNormalTick_.clear();
  stopped_ = false;
  combSampledSinceSettle_ = false;
  stopReason_ = SimStopReason::Running;
  inputVals_.clear();
  regVals_.clear();
  wireVals_.clear();
  outputVals_.clear();
  memVals_.clear();
  monitors_.assign(mod_.simTasks.size(), MonitorState{});
  stdoutBuf_.clear();
  warnings_.clear();
  errors_.clear();
  events_.clear();
  scriptedSamples_.clear();

  Bit4 inactiveRst = (mod_.config.resetPolarity == ResetPolarity::ActiveHigh)
                         ? Bit4::B0
                         : Bit4::B1;
  for (const auto &p : mod_.ports) {
    if (p.dir == CorePort::Dir::Input) {
      if (p.name == mod_.config.resetName)
        inputVals_[p.name] = Vec4(std::vector<Bit4>{inactiveRst});
      else
        inputVals_[p.name] = Vec4::allZero(p.width);
    } else if (p.dir == CorePort::Dir::Inout) {
      inputVals_[p.name] = Vec4::allZ(p.width);
    }
  }
  for (const auto &r : mod_.registers) {
    bool startZero = r.hasInit || r.powerOnZero;
    regVals_[r.name] =
        startZero ? Vec4::allZero(r.width) : Vec4::allX(r.width);
  }
  for (const auto &m : mod_.memories) {
    memVals_[m.name] = makeInitialMemoryWords(m);
    memHasRunNormalTick_[m.name] = false;
  }

  initTraceDescriptors();
  coverageTracker_.reset(mod_, cfg_.collectCoverage);
  settleCombinational();
}

bool SimEngine::hasMemoryRunNormalTick(const std::string &memName) const {
  auto it = memHasRunNormalTick_.find(memName);
  return it != memHasRunNormalTick_.end() && it->second;
}

bool SimEngine::isFiredClock(
    const std::unordered_map<std::string, bool> &fired,
    const std::string &clkSignal) const {
  const std::string &clk =
      clkSignal.empty() ? mod_.config.clockName : clkSignal;
  auto fIt = fired.find(clk);
  return fIt != fired.end() && fIt->second;
}

void SimEngine::recordTermination(SimStopReason reason) {
  stopped_ = true;
  if (stopReason_ == SimStopReason::MemHazard)
    return;
  if (stopReason_ == SimStopReason::Stop && reason != SimStopReason::MemHazard)
    return;
  stopReason_ = reason;
}

bool SimEngine::isResetActiveBit(Bit4 rstBit) const {
  return (mod_.config.resetPolarity == ResetPolarity::ActiveHigh)
             ? (rstBit == Bit4::B1)
             : (rstBit == Bit4::B0);
}

bool SimEngine::isSignalResetActive(const std::string &rstName) {
  auto inIt = inputVals_.find(rstName);
  if (inIt != inputVals_.end())
    return isResetActiveBit(inIt->second.bit(0));
  auto wIt = wireVals_.find(rstName);
  if (wIt != wireVals_.end())
    return isResetActiveBit(wIt->second.bit(0));
  return false;
}

bool SimEngine::isTopResetActive() {
  if (mod_.config.resetName.empty())
    return false;
  return isSignalResetActive(mod_.config.resetName);
}

Bit4 SimEngine::evalExprTruthThunk(const void *ctx, const CoreExpr &expr) {
  const auto *self = static_cast<const SimEngine *>(ctx);
  return self->evalExpr(expr).truth();
}

SimExprTruthEval SimEngine::makeExprTruthEval() const {
  return SimExprTruthEval{this, &SimEngine::evalExprTruthThunk};
}

bool SimEngine::applyAsyncResetToRegisters() {
  bool mutated = false;
  for (size_t regIdx = 0; regIdx < mod_.registers.size(); ++regIdx) {
    const auto &r = mod_.registers[regIdx];
    if (!r.hasInit || !r.hasReset)
      continue;
    const std::string &rstSig =
        r.resetSignal.empty() ? mod_.config.resetName : r.resetSignal;
    if (!isSignalResetActive(rstSig))
      continue;
    if (cfg_.collectCoverage)
      coverageTracker_.flushPendingFsmPostState(regIdx);
    Vec4 iv = makeRegInitVec(r).resizeUnsigned(r.width);
    if (regVals_[r.name] != iv) {
      regVals_[r.name] = std::move(iv);
      mutated = true;
    }
  }
  return mutated;
}

bool SimEngine::applyAsyncResetToMemories() {
  bool mutated = false;
  for (const auto &m : mod_.memories) {
    if (!m.hasSimReset || !hasMemoryRunNormalTick(m.name))
      continue;
    const std::string &rstSig =
        m.resetSignal.empty() ? mod_.config.resetName : m.resetSignal;
    if (!isSignalResetActive(rstSig))
      continue;
    Vec4 xWord = Vec4::allX(m.width);
    auto &words = memVals_[m.name];
    if (words.size() != m.depth ||
        std::any_of(words.begin(), words.end(),
                    [&](const Vec4 &w) { return w != xWord; })) {
      words.assign(m.depth, xWord);
      mutated = true;
    }
  }
  return mutated;
}

bool SimEngine::applySingleAsyncResetPass() {
  evaluateWiresAndOutputs();
  const bool regMut = applyAsyncResetToRegisters();
  const bool memMut = applyAsyncResetToMemories();
  return regMut || memMut;
}

void SimEngine::applyAsyncReset() {
  if (mod_.config.resetMode != ResetMode::Async)
    return;
  const size_t maxPasses = mod_.registers.size() + mod_.memories.size() + 2U;
  for (size_t pass = 0; pass < maxPasses; ++pass) {
    if (!applySingleAsyncResetPass())
      break;
  }
}

void SimEngine::evaluateWiresAndOutputs() {
  for (const auto &w : mod_.wires)
    wireVals_[w.name] = evalGuardedList(w.drives, w.width);
  for (const auto &o : mod_.outputs)
    outputVals_[o.name] = evalGuardedList(o.drives, o.width);
}

void SimEngine::settleCombinational() {
  applyAsyncReset();
  evaluateWiresAndOutputs();
  combSampledSinceSettle_ = false;
}

Vec4 SimEngine::evalExpr(const CoreExpr &expr) const {
  switch (expr.kind) {
  case CoreExpr::Kind::Const: {
    HexMaskLiteral lit{expr.width, expr.hexVal,   expr.zMaskHex,
                       expr.hasZ,  expr.xMaskHex, expr.hasX};
    return Vec4::fromHexMasks(lit);
  }
  case CoreExpr::Kind::Input: {
    auto it = inputVals_.find(expr.name);
    return (it != inputVals_.end()) ? it->second.resizeUnsigned(expr.width)
                                    : Vec4::allZero(expr.width);
  }
  case CoreExpr::Kind::Wire: {
    auto it = wireVals_.find(expr.name);
    if (it != wireVals_.end())
      return it->second.resizeUnsigned(expr.width);
    auto inIt = inputVals_.find(expr.name);
    if (inIt != inputVals_.end())
      return inIt->second.resizeUnsigned(expr.width);
    auto regIt = regVals_.find(expr.name);
    return (regIt != regVals_.end()) ? regIt->second.resizeUnsigned(expr.width)
                                     : Vec4::allZero(expr.width);
  }
  case CoreExpr::Kind::Reg: {
    auto it = regVals_.find(expr.name);
    return (it != regVals_.end()) ? it->second.resizeUnsigned(expr.width)
                                  : Vec4::allZero(expr.width);
  }
  case CoreExpr::Kind::Resize: {
    Vec4 v = evalExpr(*expr.args[0]);
    return expr.isSigned ? v.resizeSigned(expr.width)
                         : v.resizeUnsigned(expr.width);
  }
  case CoreExpr::Kind::Slice:
    return evalExpr(*expr.args[0]).slice(expr.msbIdx, expr.lsbIdx);
  case CoreExpr::Kind::BitSelect:
    return evalExpr(*expr.args[0]).bitSelect(evalExpr(*expr.args[1]));
  case CoreExpr::Kind::Concat: {
    std::vector<Vec4> parts;
    parts.reserve(expr.args.size());
    for (const auto &a : expr.args)
      parts.push_back(evalExpr(*a));
    return Vec4::concat(parts);
  }
  case CoreExpr::Kind::Add:
    return Vec4::add(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                     expr.width);
  case CoreExpr::Kind::Sub:
    return Vec4::sub(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                     expr.width);
  case CoreExpr::Kind::Mul:
    return Vec4::mul(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                     expr.width);
  case CoreExpr::Kind::And:
    return Vec4::bitAnd(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                        expr.width);
  case CoreExpr::Kind::Or:
    return Vec4::bitOr(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                       expr.width);
  case CoreExpr::Kind::Xor:
    return Vec4::bitXor(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                        expr.width);
  case CoreExpr::Kind::Not:
    return Vec4::bitNot(evalExpr(*expr.args[0]), expr.width);
  case CoreExpr::Kind::Shl:
    return Vec4::shl(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                     expr.width);
  case CoreExpr::Kind::Shr:
    return Vec4::shr(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                     expr.width);
  case CoreExpr::Kind::Cmp:
    return Vec4::cmp(expr.opAttr, evalExpr(*expr.args[0]),
                     evalExpr(*expr.args[1]));
  case CoreExpr::Kind::Reduce:
    return Vec4::reduce(expr.opAttr, evalExpr(*expr.args[0]));
  case CoreExpr::Kind::Mux:
    return Vec4::mux(evalExpr(*expr.args[0]), evalExpr(*expr.args[1]),
                     evalExpr(*expr.args[2]), expr.width);
  case CoreExpr::Kind::MemRead: {
    Vec4 addr = evalExpr(*expr.args[0]);
    auto memIt = memVals_.find(expr.name);
    auto idxOpt = addr.toUint64();
    if (memIt == memVals_.end() || !idxOpt.has_value() ||
        *idxOpt >= memIt->second.size()) {
      return Vec4::allX(expr.width);
    }
    return memIt->second[static_cast<size_t>(*idxOpt)].resizeUnsigned(
        expr.width);
  }
  case CoreExpr::Kind::Resolve: {
    Vec4 acc = Vec4::allZ(expr.width);
    for (const auto &a : expr.args)
      acc = Vec4::resolve(acc, evalExpr(*a), expr.width);
    return acc;
  }
  }
  return Vec4::allX(expr.width);
}

Vec4 SimEngine::evalGuardedList(const std::vector<CoreGuardedValue> &list,
                                unsigned width) const {
  unsigned w = std::max(1U, width);
  if (list.empty())
    return Vec4::allZero(w);
  if (list.size() == 1U && list[0].guard->kind == CoreExpr::Kind::Const &&
      !list[0].guard->hasZ && !list[0].guard->hasX &&
      list[0].guard->hexVal == "1") {
    return evalExpr(*list[0].value).resizeUnsigned(w);
  }
  Vec4 acc = Vec4::allZero(w);
  for (size_t i = list.size(); i > 0; --i) {
    const auto &gv = list[i - 1U];
    acc = Vec4::mux(evalExpr(*gv.guard), evalExpr(*gv.value), acc, w);
  }
  return acc;
}

bool SimEngine::setReset(bool active) {
  if (stopped_)
    return true;
  bool highBit =
      (mod_.config.resetPolarity == ResetPolarity::ActiveHigh) ? active : !active;
  auto it = inputWidths_.find(mod_.config.resetName);
  if (it == inputWidths_.end())
    return false;
  return driveInput(mod_.config.resetName, Vec4::fromBool(highBit));
}

Bit4 SimEngine::evalClockTruth(const std::string &clkName) {
  auto inIt = inputVals_.find(clkName);
  if (inIt != inputVals_.end())
    return inIt->second.truth();
  auto wIt = wireVals_.find(clkName);
  if (wIt != wireVals_.end())
    return wIt->second.truth();
  return Bit4::B0;
}

bool SimEngine::driveInput(const std::string &name, const Vec4 &val) {
  if (inputWidths_.find(name) == inputWidths_.end())
    return false;
  driveInputBatch({{name, val}});
  return true;
}

void SimEngine::driveInputBatch(
    const std::vector<std::pair<std::string, Vec4>> &updates) {
  if (stopped_ || updates.empty())
    return;

  Bit4 edgePrev =
      (mod_.config.clockEdge == ClockEdge::Rising) ? Bit4::B0 : Bit4::B1;
  Bit4 edgeNext =
      (mod_.config.clockEdge == ClockEdge::Rising) ? Bit4::B1 : Bit4::B0;
  std::unordered_map<std::string, Bit4> preClks;
  for (const auto &c : distinctClocks_)
    preClks[c] = evalClockTruth(c);
  const bool atCycleLimit = (cycleCount_ >= cfg_.maxCycles);
  const bool savedCombSampled = combSampledSinceSettle_;
  std::unordered_map<std::string, Vec4> savedInputs;
  std::unordered_map<std::string, Vec4> savedRegs;
  std::unordered_map<std::string, std::vector<Vec4>> savedMems;
  if (atCycleLimit) {
    savedInputs = inputVals_;
    savedRegs = regVals_;
    savedMems = memVals_;
  }

  for (const auto &kv : updates) {
    auto wIt = inputWidths_.find(kv.first);
    if (wIt != inputWidths_.end())
      inputVals_[kv.first] = kv.second.resizeUnsigned(wIt->second);
  }
  settleCombinational();

  std::unordered_map<std::string, bool> fired;
  bool anyFired = false;
  for (const auto &c : distinctClocks_) {
    Bit4 post = evalClockTruth(c);
    bool f = (preClks[c] == edgePrev && post == edgeNext);
    fired[c] = f;
    anyFired = anyFired || f;
  }
  if (anyFired) {
    if (atCycleLimit) {
      inputVals_ = std::move(savedInputs);
      regVals_ = std::move(savedRegs);
      memVals_ = std::move(savedMems);
      evaluateWiresAndOutputs();
      combSampledSinceSettle_ = savedCombSampled;
      recordTermination(SimStopReason::MaxCycles);
      return;
    }
    ++cycleCount_;
    recordCurrentCycleWaveform(/*syntheticTopClock=*/false);
    executeClockCascade(fired);
  }
  if (!stopped_)
    evaluatePostEdgeMonitors();
}

bool SimEngine::driveInputLiteral(const std::string &name,
                                  std::string_view literal,
                                  std::string &errOut) {
  auto wIt = inputWidths_.find(name);
  if (wIt == inputWidths_.end()) {
    errOut = "unknown input/inout port '" + name + "'";
    return false;
  }
  Vec4 parsed;
  if (!Vec4::parseLiteral(wIt->second, literal, parsed)) {
    errOut = "invalid 4-state literal '" + std::string(literal) +
             "' for port '" + name + "'";
    return false;
  }
  (void)driveInput(name, parsed);
  return true;
}

std::unordered_map<std::string, bool> SimEngine::computeTickFiredClocks() {
  std::unordered_map<std::string, bool> fired;
  const std::string &topClk = mod_.config.clockName;
  if (inputWidths_.find(topClk) == inputWidths_.end()) {
    for (const auto &c : distinctClocks_)
      fired[c] = (c == topClk);
    return fired;
  }

  Bit4 edgePrev =
      (mod_.config.clockEdge == ClockEdge::Rising) ? Bit4::B0 : Bit4::B1;
  Bit4 edgeNext =
      (mod_.config.clockEdge == ClockEdge::Rising) ? Bit4::B1 : Bit4::B0;
  Vec4 savedClk = inputVals_[topClk];

  inputVals_[topClk] = Vec4(std::vector<Bit4>{edgePrev});
  evaluateWiresAndOutputs();
  std::unordered_map<std::string, Bit4> loClks;
  for (const auto &c : distinctClocks_)
    loClks[c] = evalClockTruth(c);

  inputVals_[topClk] = Vec4(std::vector<Bit4>{edgeNext});
  evaluateWiresAndOutputs();
  for (const auto &c : distinctClocks_)
    fired[c] = (loClks[c] == edgePrev && evalClockTruth(c) == edgeNext);

  inputVals_[topClk] = savedClk;
  evaluateWiresAndOutputs();
  return fired;
}

Vec4 SimEngine::computeRegisterNext(const CoreReg &reg, const Vec4 &curVal) {
  const std::string &rstSig =
      reg.resetSignal.empty() ? mod_.config.resetName : reg.resetSignal;
  bool rstActive = reg.hasReset && isSignalResetActive(rstSig);
  if (rstActive && reg.hasInit)
    return makeRegInitVec(reg).resizeUnsigned(reg.width);

  enum class AccState { Hold, One, Conflict };
  AccState state = AccState::Hold;
  Vec4 chosen = curVal;
  for (const auto &wr : reg.writes) {
    Bit4 gb = evalExpr(*wr.guard).truth();
    if (gb == Bit4::B0)
      continue;
    Vec4 candidate = (gb == Bit4::B1)
                         ? evalExpr(*wr.value).resizeUnsigned(reg.width)
                         : Vec4::allX(reg.width);
    if (state == AccState::Hold) {
      state = AccState::One;
      chosen = std::move(candidate);
    } else {
      state = AccState::Conflict;
      chosen = Vec4::allX(reg.width);
    }
  }

  if (state == AccState::Conflict && cfg_.enableRuntimeChecks) {
    std::string label = reg.displayName.empty() ? reg.name : reg.displayName;
    std::string reqId = reg.isFsmState ? "NSX-4.3-015" : "NSX-3.2-018";
    std::string msg =
        reg.isFsmState
            ? ("NSX runtime warning [NSX-4.3-015]: simultaneous transitions to "
               "distinct states in FSM '" +
               label + "'")
            : ("NSX runtime warning [NSX-3.2-018]: simultaneous writes to "
               "register '" +
               label + "'");
    warnings_.push_back(msg);
    events_.push_back(SimEvent{cycleCount_, "warning", reqId, label, msg});
  }
  return chosen;
}

std::vector<Vec4>
SimEngine::computeMemoryNext(const CoreMem &mem,
                             const std::vector<Vec4> &curWords,
                             bool &fatalStopOut) {
  const std::string &rstSig =
      mem.resetSignal.empty() ? mod_.config.resetName : mem.resetSignal;
  if (mem.hasSimReset && isSignalResetActive(rstSig)) {
    return hasMemoryRunNormalTick(mem.name)
               ? std::vector<Vec4>(mem.depth, Vec4::allX(mem.width))
               : curWords;
  }

  struct EvalWr {
    Bit4 en = Bit4::B0;
    Vec4 addr;
    Vec4 data;
  };
  std::vector<EvalWr> reqs;
  reqs.reserve(mem.writes.size());
  for (const auto &wr : mem.writes) {
    reqs.push_back(
        EvalWr{evalExpr(*wr.guard).truth(), evalExpr(*wr.addr), evalExpr(*wr.data)});
  }

  std::vector<unsigned> counts(mem.depth, 0U);
  std::vector<Vec4> nextWords = curWords;
  bool hazard = false;
  bool invalidActiveWrite = false;

  for (const auto &rq : reqs) {
    if (rq.en == Bit4::B0)
      continue;
    if (rq.en != Bit4::B1) {
      invalidActiveWrite = true;
      continue;
    }
    auto idxOpt = rq.addr.toUint64();
    if (!idxOpt.has_value() || *idxOpt >= mem.depth) {
      invalidActiveWrite = true;
      continue;
    }
    auto idx = static_cast<size_t>(*idxOpt);
    counts[idx] += 1U;
    nextWords[idx] = rq.data.resizeUnsigned(mem.width);
    if (counts[idx] >= 2U)
      hazard = true;
  }

  if (hazard) {
    if (cfg_.enableRuntimeChecks) {
      std::string msg = "NSX runtime error [NSX-5.3-032]: memory write hazard on '" +
                        mem.name + "'";
      errors_.push_back(msg);
      events_.push_back(
          SimEvent{cycleCount_, "error", "NSX-5.3-032", mem.name, msg});
      fatalStopOut = true;
    }
    return std::vector<Vec4>(mem.depth, Vec4::allX(mem.width));
  }
  if (invalidActiveWrite)
    return std::vector<Vec4>(mem.depth, Vec4::allX(mem.width));
  return nextWords;
}

void SimEngine::stepFiredRegisters(
    const std::unordered_map<std::string, bool> &fired,
    std::unordered_map<std::string, Vec4> &nextRegs,
    std::vector<size_t> &activeNonResetRegs) {
  for (size_t regIdx = 0; regIdx < mod_.registers.size(); ++regIdx) {
    const auto &r = mod_.registers[regIdx];
    if (!isFiredClock(fired, r.clockSignal))
      continue;
    const std::string &rstSig =
        r.resetSignal.empty() ? mod_.config.resetName : r.resetSignal;
    const bool rstActive = r.hasReset && isSignalResetActive(rstSig);
    const bool resetSubstituted = rstActive && r.hasInit;
    if (cfg_.collectCoverage) {
      if (!resetSubstituted) {
        coverageTracker_.sampleRegisterStep(regIdx, regVals_[r.name],
                                            makeExprTruthEval());
        activeNonResetRegs.push_back(regIdx);
      } else {
        coverageTracker_.flushPendingFsmPostState(regIdx);
      }
    }
    nextRegs[r.name] = computeRegisterNext(r, regVals_[r.name]);
  }
}

bool SimEngine::stepFiredMemories(
    const std::unordered_map<std::string, bool> &fired,
    std::unordered_map<std::string, std::vector<Vec4>> &nextMems,
    std::vector<std::string> &hazardousMems,
    std::vector<std::string> &normalTickMems) {
  bool fatalMemHazard = false;
  for (size_t memIdx = 0; memIdx < mod_.memories.size(); ++memIdx) {
    const auto &m = mod_.memories[memIdx];
    if (!isFiredClock(fired, m.clockSignal))
      continue;
    const std::string &mRstSig =
        m.resetSignal.empty() ? mod_.config.resetName : m.resetSignal;
    const bool mRstSuppressed = m.hasSimReset && isSignalResetActive(mRstSig);
    if (cfg_.collectCoverage && !mRstSuppressed)
      coverageTracker_.sampleMemoryStep(memIdx, makeExprTruthEval());
    if (!mRstSuppressed)
      normalTickMems.push_back(m.name);
    bool thisMemHazard = false;
    nextMems[m.name] = computeMemoryNext(m, memVals_[m.name], thisMemHazard);
    if (thisMemHazard) {
      fatalMemHazard = true;
      hazardousMems.push_back(m.name);
    }
  }
  return fatalMemHazard;
}

void SimEngine::commitStepFsmCoverage(
    const std::vector<size_t> &activeNonResetRegs,
    const std::unordered_map<std::string, Vec4> &nextRegs) {
  if (!cfg_.collectCoverage)
    return;
  for (size_t regIdx : activeNonResetRegs) {
    const auto &r = mod_.registers[regIdx];
    if (!r.isFsmState)
      continue;
    auto nIt = nextRegs.find(r.name);
    if (nIt != nextRegs.end()) {
      coverageTracker_.noteCommittedRegisterState(regIdx, regVals_[r.name],
                                                  nIt->second);
    }
  }
}

void SimEngine::executeClockStep(
    const std::unordered_map<std::string, bool> &fired) {
  std::unordered_map<std::string, Vec4> nextRegs = regVals_;
  std::unordered_map<std::string, std::vector<Vec4>> nextMems = memVals_;
  std::vector<std::string> hazardousMems;
  std::vector<std::string> normalTickMems;
  std::vector<size_t> activeNonResetRegs;

  stepFiredRegisters(fired, nextRegs, activeNonResetRegs);
  const bool fatalMemHazard =
      stepFiredMemories(fired, nextMems, hazardousMems, normalTickMems);

  if (fatalMemHazard) {
    for (const auto &mName : hazardousMems)
      memVals_[mName] = std::move(nextMems[mName]);
    recordTermination(SimStopReason::MemHazard);
    return;
  }

  commitStepFsmCoverage(activeNonResetRegs, nextRegs);
  memVals_ = std::move(nextMems);
  regVals_ = std::move(nextRegs);
  for (const auto &mName : normalTickMems)
    memHasRunNormalTick_[mName] = true;
}

void SimEngine::executeClockCascade(
    std::unordered_map<std::string, bool> fired) {
  Bit4 edgePrev =
      (mod_.config.clockEdge == ClockEdge::Rising) ? Bit4::B0 : Bit4::B1;
  Bit4 edgeNext =
      (mod_.config.clockEdge == ClockEdge::Rising) ? Bit4::B1 : Bit4::B0;
  std::unordered_map<std::string, bool> alreadyFired;
  for (const auto &kv : fired) {
    if (kv.second)
      alreadyFired[kv.first] = true;
  }

  size_t maxRounds = std::max<size_t>(1U, distinctClocks_.size());
  for (size_t round = 0; round < maxRounds; ++round) {
    if (cfg_.collectCoverage && !combSampledSinceSettle_ &&
        !isTopResetActive()) {
      coverageTracker_.sampleCombinational(makeExprTruthEval());
      combSampledSinceSettle_ = true;
    }
    std::unordered_map<std::string, Bit4> preStepClks;
    for (const auto &c : distinctClocks_)
      preStepClks[c] = evalClockTruth(c);

    evaluatePreEdgeSimTasks(fired);
    executeClockStep(fired);
    settleCombinational();
    if (stopped_)
      break;

    std::unordered_map<std::string, bool> newlyFired;
    bool anyNew = false;
    for (const auto &c : distinctClocks_) {
      if (alreadyFired[c])
        continue;
      if (preStepClks[c] == edgePrev && evalClockTruth(c) == edgeNext) {
        newlyFired[c] = true;
        alreadyFired[c] = true;
        anyNew = true;
      }
    }
    if (!anyNew)
      break;
    fired = std::move(newlyFired);
  }
}

void SimEngine::dispatchSimTask(size_t idx, const CoreSimTask &st,
                                std::vector<Vec4> argVals) {
  if (st.kind == "monitor") {
    auto &ms = monitors_[idx];
    if (!ms.armed || ms.lastArgs != argVals) {
      ms.armed = true;
      ms.lastArgs = std::move(argVals);
      std::string rendered =
          formatSimDisplayString(st.formatStr, ms.lastArgs) + "\n";
      stdoutBuf_ += rendered;
      events_.push_back(SimEvent{cycleCount_, "monitor", "", "", rendered});
    }
    return;
  }
  std::string rendered =
      st.hasFormat ? formatSimDisplayString(st.formatStr, argVals) : "";
  if (st.kind == "display") {
    rendered.push_back('\n');
    stdoutBuf_ += rendered;
    events_.push_back(SimEvent{cycleCount_, "display", "", "", rendered});
    return;
  }
  if (st.kind == "write") {
    stdoutBuf_ += rendered;
    events_.push_back(SimEvent{cycleCount_, "write", "", "", rendered});
    return;
  }
  if (st.kind == "finish" || st.kind == "stop") {
    if (st.hasFormat) {
      stdoutBuf_ += rendered;
      stdoutBuf_.push_back('\n');
    }
    events_.push_back(SimEvent{cycleCount_, st.kind, "", "", rendered});
    recordTermination((st.kind == "finish") ? SimStopReason::Finish
                                            : SimStopReason::Stop);
  }
}

void SimEngine::evaluatePreEdgeSimTasks(
    const std::unordered_map<std::string, bool> &fired) {
  if (!cfg_.executeSimTasks || mod_.simTasks.empty())
    return;
  for (size_t idx = 0; idx < mod_.simTasks.size(); ++idx) {
    if (stopped_)
      break;
    const auto &st = mod_.simTasks[idx];
    if (!isFiredClock(fired, st.clockSignal))
      continue;
    if (evalExpr(*st.guard).truth() != Bit4::B1)
      continue;
    std::vector<Vec4> argVals;
    argVals.reserve(st.args.size());
    for (const auto &a : st.args)
      argVals.push_back(evalExpr(*a));
    dispatchSimTask(idx, st, std::move(argVals));
  }
}

void SimEngine::evaluatePostEdgeMonitors() {
  if (!cfg_.executeSimTasks || mod_.simTasks.empty())
    return;
  for (size_t idx = 0; idx < mod_.simTasks.size(); ++idx) {
    const auto &st = mod_.simTasks[idx];
    auto &ms = monitors_[idx];
    if (st.kind != "monitor" || !ms.armed)
      continue;
    std::vector<Vec4> argVals;
    argVals.reserve(st.args.size());
    for (const auto &a : st.args)
      argVals.push_back(evalExpr(*a));
    if (ms.lastArgs != argVals) {
      ms.lastArgs = std::move(argVals);
      std::string rendered =
          formatSimDisplayString(st.formatStr, ms.lastArgs) + "\n";
      stdoutBuf_ += rendered;
      events_.push_back(SimEvent{cycleCount_, "monitor", "", "", rendered});
    }
  }
}

void SimEngine::accumulateGuardCounts(
    const std::vector<CoreGuardedValue> &list,
    SimCycleControlSnapshot &ctrlSnap) const {
  for (const auto &gv : list) {
    ++ctrlSnap.totalGuardCount;
    if (evalExpr(*gv.guard).truth() == Bit4::B1)
      ++ctrlSnap.activeGuardCount;
  }
}

void SimEngine::recordCurrentCycleWaveform(bool syntheticTopClock) {
  if (!cfg_.recordWaveform)
    return;
  uint64_t waveCyc = trace_.numCycles++;
  trace_.syntheticTopClockSteps.push_back(syntheticTopClock);
  SimCycleControlSnapshot ctrlSnap;
  ctrlSnap.cycle = waveCyc;

  for (auto &sig : trace_.signals) {
    Vec4 v = sampleSignal(sig.name);
    if (syntheticTopClock && sig.kind == "clock") {
      Bit4 clkActive = trace_.clockRisingEdge ? Bit4::B1 : Bit4::B0;
      v = Vec4(std::vector<Bit4>{clkActive});
    }
    sig.cycleBinValues.push_back(v.toBinString());
    sig.cycleHexValues.push_back(v.toHexString());
    if (sig.kind == "fsm")
      sig.cycleStateNames.push_back(resolveFsmStateLabel(sig.fsmEnum, v));
    if (sig.isControl && v.truth() == Bit4::B1) {
      sig.firedCycles.push_back(waveCyc);
      ctrlSnap.firedControls.push_back(sig.displayName);
    }
  }

  for (const auto &r : mod_.registers)
    accumulateGuardCounts(r.writes, ctrlSnap);
  for (const auto &o : mod_.outputs)
    accumulateGuardCounts(o.drives, ctrlSnap);
  trace_.cycleControls.push_back(std::move(ctrlSnap));
}

void SimEngine::tick() {
  if (stopped_)
    return;
  if (cycleCount_ >= cfg_.maxCycles) {
    recordTermination(SimStopReason::MaxCycles);
    return;
  }
  ++cycleCount_;
  settleCombinational();
  recordCurrentCycleWaveform(/*syntheticTopClock=*/true);
  auto fired = computeTickFiredClocks();
  executeClockCascade(std::move(fired));
  if (!stopped_)
    evaluatePostEdgeMonitors();
}

bool SimEngine::hasSignal(const std::string &name) const {
  return inputWidths_.count(name) > 0 || regVals_.count(name) > 0 ||
         wireVals_.count(name) > 0 || outputVals_.count(name) > 0 ||
         inoutResolvedMap_.count(name) > 0;
}

Vec4 SimEngine::sampleSignal(const std::string &name) {
  auto ioIt = inoutResolvedMap_.find(name);
  if (ioIt != inoutResolvedMap_.end()) {
    auto wIt = wireVals_.find(ioIt->second);
    if (wIt != wireVals_.end())
      return wIt->second;
  }
  auto outIt = outputVals_.find(name);
  if (outIt != outputVals_.end())
    return outIt->second;
  auto regIt = regVals_.find(name);
  if (regIt != regVals_.end())
    return regIt->second;
  auto wireIt = wireVals_.find(name);
  if (wireIt != wireVals_.end())
    return wireIt->second;
  auto inIt = inputVals_.find(name);
  if (inIt != inputVals_.end())
    return inIt->second;
  return Vec4::allX(1U);
}

Vec4 SimEngine::readMemoryWord(const std::string &memName,
                               unsigned index) const {
  auto it = memVals_.find(memName);
  if (it == memVals_.end() || index >= it->second.size())
    return Vec4::allX(1U);
  return it->second[index];
}

void SimEngine::recordFinalSnapshot() {
  if (!cfg_.recordWaveform || trace_.numCycles == 0U)
    return;
  recordCurrentCycleWaveform(/*syntheticTopClock=*/false);
}

SimRunResult SimEngine::runAuto() {
  resetToInitialState();
  if (cfg_.maxCycles == 0U) {
    recordTermination(SimStopReason::MaxCycles);
    return finalizeResult();
  }
  if (cfg_.resetCycles > 0U &&
      inputWidths_.count(mod_.config.resetName) > 0U) {
    (void)setReset(true);
    for (uint64_t r = 0; r < cfg_.resetCycles && !stopped_; ++r) {
      if (cycleCount_ >= cfg_.maxCycles) {
        recordTermination(SimStopReason::MaxCycles);
        break;
      }
      tick();
    }
    if (!stopped_)
      (void)setReset(false);
  }
  while (!stopped_ && cycleCount_ < cfg_.maxCycles)
    tick();
  if (!stopped_ && cycleCount_ >= cfg_.maxCycles)
    recordTermination(SimStopReason::MaxCycles);
  recordFinalSnapshot();
  return finalizeResult();
}

bool SimEngine::handleStimTick(std::istringstream &ls, unsigned lineNo,
                               std::string &errOut) {
  uint64_t count = 1;
  std::string tok;
  if (ls >> tok) {
    std::string extra;
    if (ls >> extra) {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": unexpected trailing token '" + extra + "' after tick count";
      return false;
    }
    if (!parseSimUint64(tok, count)) {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": invalid tick count '" + tok + "'";
      return false;
    }
  }
  for (uint64_t k = 0; k < count && !stopped_; ++k)
    tick();
  return true;
}

bool SimEngine::handleStimDrive(std::istringstream &ls, unsigned lineNo,
                                std::string &errOut) {
  std::string kv;
  std::vector<std::pair<std::string, Vec4>> batch;
  while (ls >> kv) {
    size_t eq = kv.find('=');
    if (eq == std::string::npos || eq == 0U || eq + 1U >= kv.size()) {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": expected NAME=VALUE in drive, got '" + kv + "'";
      return false;
    }
    std::string portName = kv.substr(0, eq);
    auto wIt = inputWidths_.find(portName);
    if (wIt == inputWidths_.end()) {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": unknown input/inout port '" + portName + "'";
      return false;
    }
    Vec4 parsed;
    if (!Vec4::parseLiteral(wIt->second, kv.substr(eq + 1U), parsed)) {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": invalid 4-state literal '" + kv.substr(eq + 1U) +
               "' for port '" + portName + "'";
      return false;
    }
    batch.emplace_back(std::move(portName), std::move(parsed));
  }
  if (batch.empty()) {
    errOut = "stimulus line " + std::to_string(lineNo) +
             ": 'drive' expects at least one NAME=VALUE";
    return false;
  }
  driveInputBatch(batch);
  return true;
}

void SimEngine::handleStimSample(std::istringstream &ls) {
  settleCombinational();
  std::unordered_map<std::string, Vec4> snap;
  std::string sigName;
  while (ls >> sigName)
    snap[sigName] = sampleSignal(sigName);
  if (snap.empty()) {
    for (const auto &o : mod_.outputs)
      snap[o.name] = sampleSignal(o.name);
    for (const auto &io : mod_.inouts)
      snap[io.name] = sampleSignal(io.name);
  }
  scriptedSamples_.push_back(std::move(snap));
}

bool SimEngine::dispatchStimLine(const std::string &line, unsigned lineNo,
                                 std::string &errOut) {
  std::istringstream ls(line);
  std::string cmd;
  ls >> cmd;
  if (cmd == "reset_on") {
    (void)setReset(true);
    return true;
  }
  if (cmd == "reset_off") {
    (void)setReset(false);
    return true;
  }
  if (cmd == "tick")
    return handleStimTick(ls, lineNo, errOut);
  if (cmd == "drive")
    return handleStimDrive(ls, lineNo, errOut);
  if (cmd == "sample") {
    handleStimSample(ls);
    return true;
  }
  errOut = "stimulus line " + std::to_string(lineNo) +
           ": unknown command '" + cmd + "'";
  return false;
}

bool SimEngine::runStimulusScript(std::string_view scriptText,
                                  std::string &errOut) {
  std::istringstream iss{std::string(scriptText)};
  std::string rawLine;
  unsigned lineNo = 0;
  while (std::getline(iss, rawLine)) {
    ++lineNo;
    std::string line = stripStimComments(std::move(rawLine));
    if (line.empty())
      continue;
    if (!dispatchStimLine(line, lineNo, errOut))
      return false;
  }
  if (!stopped_)
    recordTermination(SimStopReason::StimulusDone);
  recordFinalSnapshot();
  return true;
}

SimRunResult SimEngine::finalizeResult() {
  const bool needFinalCombSample =
      cfg_.collectCoverage && !combSampledSinceSettle_;
  settleCombinational();
  if (needFinalCombSample && !isTopResetActive()) {
    coverageTracker_.sampleCombinational(makeExprTruthEval());
    combSampledSinceSettle_ = true;
  }
  SimRunResult res;
  res.moduleName = mod_.name;
  res.stopReason = stopReason_;
  res.cyclesExecuted = cycleCount_;
  res.stdoutText = stdoutBuf_;
  res.warnings = warnings_;
  res.errors = errors_;
  res.events = events_;
  res.scriptedSamples = scriptedSamples_;
  res.trace = trace_;
  res.coverage = coverageTracker_.exportCoverage();
  for (const auto &p : mod_.ports) {
    if (p.dir == CorePort::Dir::Output || p.dir == CorePort::Dir::Inout)
      res.finalSamples[p.name] = sampleSignal(p.name);
  }
  for (const auto &r : mod_.registers) {
    if (r.name.rfind("__sim_", 0) != 0 &&
        r.displayName.rfind("__sim_", 0) != 0) {
      res.finalSamples[r.name] = sampleSignal(r.name);
    }
  }
  return res;
}

} // namespace nsx::sim
