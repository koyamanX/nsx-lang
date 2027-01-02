// SPDX-License-Identifier: Apache-2.0
#include "nsx/Verify/SMTEncoder.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <bitwuzla/cpp/bitwuzla.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional> // IWYU pragma: keep
#include <memory>     // IWYU pragma: keep
#include <optional>   // IWYU pragma: keep
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::verify {

using namespace nsx::fe;

namespace {

unsigned ceilLog2Min1(unsigned value) {
  unsigned v = std::max(2U, value) - 1U;
  unsigned bits = 0;
  while (v > 0U) {
    v >>= 1U;
    ++bits;
  }
  return std::max(1U, bits);
}

unsigned hexDigitBits(char c) {
  if (c >= '0' && c <= '9')
    return static_cast<unsigned>(c - '0');
  if (c >= 'a' && c <= 'f')
    return static_cast<unsigned>(c - 'a') + 10U;
  if (c >= 'A' && c <= 'F')
    return static_cast<unsigned>(c - 'A') + 10U;
  return 0U;
}

std::string hexToExactBinary(unsigned width, const std::string &hexVal) {
  if (width == 0U)
    return "0";
  std::string rawBin;
  rawBin.reserve(hexVal.size() * 4U);
  for (char c : hexVal) {
    if (c == '_')
      continue;
    unsigned nib = hexDigitBits(c);
    rawBin.push_back((nib & 8U) != 0U ? '1' : '0');
    rawBin.push_back((nib & 4U) != 0U ? '1' : '0');
    rawBin.push_back((nib & 2U) != 0U ? '1' : '0');
    rawBin.push_back((nib & 1U) != 0U ? '1' : '0');
  }
  if (rawBin.size() >= width)
    return rawBin.substr(rawBin.size() - width, width);
  return std::string(width - rawBin.size(), '0') + rawBin;
}

std::string uint64ToExactBinary(unsigned width, uint64_t val) {
  std::string out(width, '0');
  for (unsigned i = 0; i < width && i < 64U; ++i) {
    if (((val >> i) & uint64_t{1}) != 0U)
      out[width - 1U - i] = '1';
  }
  return out;
}

std::string fitBinaryWidth(const std::string &bits, unsigned targetW) {
  if (bits.size() == targetW)
    return bits;
  if (bits.size() > targetW)
    return bits.substr(bits.size() - targetW);
  return std::string(targetW - bits.size(), '0') + bits;
}

std::string formatSmtBvLiteralFromBin(const std::string &binStr) {
  if (binStr.empty())
    return "#b0";
  if ((binStr.size() % 4U) != 0U)
    return "#b" + binStr;
  static constexpr const char *kHex = "0123456789abcdef";
  std::string hexOut = "#x";
  hexOut.reserve(2U + (binStr.size() / 4U));
  for (size_t i = 0; i < binStr.size(); i += 4U) {
    unsigned nib = 0;
    for (size_t k = 0; k < 4U; ++k) {
      nib <<= 1U;
      if (binStr[i + k] == '1')
        nib |= 1U;
    }
    hexOut.push_back(kHex[nib]);
  }
  return hexOut;
}

std::string formatSmtSymbol(const std::string &raw) {
  bool simple = !raw.empty() &&
                std::isdigit(static_cast<unsigned char>(raw[0])) == 0;
  for (char c : raw) {
    auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) == 0 && c != '_') {
      simple = false;
      break;
    }
  }
  if (simple)
    return raw;
  std::string out = "|";
  for (char c : raw) {
    if (c == '|' || c == '\\')
      out.push_back('_');
    else
      out.push_back(c);
  }
  out.push_back('|');
  return out;
}

std::string bvSortSmt2(unsigned width) {
  return "(_ BitVec " + std::to_string(std::max(1U, width)) + ")";
}

std::string arraySortSmt2(unsigned addrW, unsigned dataW) {
  return "(Array " + bvSortSmt2(addrW) + " " + bvSortSmt2(dataW) + ")";
}

bool isSignedCmpPred(const std::string &pred) {
  return pred == "slt" || pred == "sle" || pred == "sgt" || pred == "sge";
}

std::string smtApp2(const char *op, const std::string &a,
                    const std::string &b) {
  std::string out;
  out.reserve(std::char_traits<char>::length(op) + a.size() + b.size() + 5U);
  out.push_back('(');
  out.append(op);
  out.push_back(' ');
  out.append(a);
  out.push_back(' ');
  out.append(b);
  out.push_back(')');
  return out;
}

std::string smtApp3(const char *op, const std::string &a, const std::string &b,
                    const std::string &c) {
  std::string out;
  out.reserve(std::char_traits<char>::length(op) + a.size() + b.size() +
              c.size() + 6U);
  out.push_back('(');
  out.append(op);
  out.push_back(' ');
  out.append(a);
  out.push_back(' ');
  out.append(b);
  out.push_back(' ');
  out.append(c);
  out.push_back(')');
  return out;
}

} // namespace

SMTEncoder::SMTEncoder(bitwuzla::TermManager &tm) : tm_(tm) {}

void SMTEncoder::resetState() {
  nextUid_ = 0;
  resetPortNames_.clear();
  inoutPortNames_.clear();
  wireMeta_.clear();
  wireStateFreeState_.clear();
  evalVisitingWires_.clear();
  memMeta_.clear();
  signalEnv_.clear();
  inoutExtOeEnv_.clear();
  memEnv_.clear();
  exprCache_.clear();
  guardWalkVisited_.clear();
  smtDecls_.clear();
  smtDefs_.clear();
  constraints_.clear();
  constraintsSmt2_.clear();
  memWriteEvents_.clear();
  memAccessChecks_.clear();
}

void SMTEncoder::prepareModuleMetadata() {
  if (opts_.bound > kMaxSmtUnrollBound) {
    throw std::invalid_argument(
        "SMT unroll bound " + std::to_string(opts_.bound) +
        " exceeds maximum " + std::to_string(kMaxSmtUnrollBound));
  }
  const unsigned totalCycles = opts_.bound + 1U;
  signalEnv_.resize(totalCycles);
  inoutExtOeEnv_.resize(totalCycles);
  memEnv_.resize(totalCycles);

  std::unordered_set<std::string> candidateResets;
  if (!mod_->config.resetName.empty())
    candidateResets.insert(mod_->config.resetName);
  for (const auto &r : mod_->registers) {
    if (r.hasReset) {
      candidateResets.insert(r.resetSignal.empty() ? mod_->config.resetName
                                                   : r.resetSignal);
    }
  }
  for (const auto &m : mod_->memories) {
    if (m.hasReset) {
      candidateResets.insert(m.resetSignal.empty() ? mod_->config.resetName
                                                   : m.resetSignal);
    }
  }
  for (const auto &p : mod_->ports) {
    if (p.dir == CorePort::Dir::Inout)
      inoutPortNames_.insert(p.name);
    if (p.dir == CorePort::Dir::Input &&
        (p.role == "reset" || candidateResets.count(p.name) > 0U)) {
      resetPortNames_.insert(p.name);
    }
  }
  for (const auto &io : mod_->inouts)
    inoutPortNames_.insert(io.name);
  for (const auto &w : mod_->wires)
    wireMeta_[w.name] = &w;
  for (const auto &m : mod_->memories) {
    MemMeta meta;
    meta.mem = &m;
    meta.addrWidth = ceilLog2Min1(m.depth);
    meta.dataWidth = std::max(1U, m.width);
    memMeta_[m.name] = meta;
  }
}

void SMTEncoder::unrollModule(const CoreModule &mod,
                              const SMTUnrollOptions &opts) {
  mod_ = &mod;
  opts_ = opts;
  resetState();
  prepareModuleMetadata();
  initCycleZeroState();
  for (unsigned c = 0; c <= opts_.bound; ++c)
    unrollSingleCycle(c);
}

void SMTEncoder::initCycleZeroState() {
  for (const auto &r : mod_->registers) {
    std::string sym = "c0_reg_" + r.name;
    if (opts_.initialMode == InitialStateMode::Unconstrained) {
      signalEnv_[0][r.name] = allocSymbolicBv(sym, r.width);
    } else {
      DualTerm initVal = computeRegInitValue(r);
      signalEnv_[0][r.name] = bindDefBv(sym, initVal);
    }
  }
  for (const auto &m : mod_->memories) {
    const auto &meta = memMeta_.at(m.name);
    std::string sym = "c0_mem_" + m.name;
    if (opts_.initialMode == InitialStateMode::Unconstrained) {
      memEnv_[0][m.name] =
          allocSymbolicArray(sym, meta.addrWidth, meta.dataWidth);
    } else {
      auto [arrTerm, arrSmt] = computeMemInitArray(meta);
      memEnv_[0][m.name] = bindDefArray(sym, meta.addrWidth, meta.dataWidth,
                                        arrTerm, arrSmt);
    }
  }
}

void SMTEncoder::unrollSingleCycle(unsigned cycle) {
  bindCycleInputs(cycle);
  bindCycleExternOutputs(cycle);
  applyCycleAsyncResets(cycle);
  evaluateCycleWires(cycle);
  evaluateCycleOutputs(cycle);
  advanceRegisters(cycle);
  advanceMemories(cycle);
}

void SMTEncoder::bindCycleInputs(unsigned cycle) {
  for (const auto &p : mod_->ports) {
    if (p.dir != CorePort::Dir::Input && p.dir != CorePort::Dir::Inout)
      continue;
    std::string sym =
        "c" + std::to_string(cycle) + "_in_" + p.name;
    DualTerm inTerm = allocSymbolicBv(sym, p.width);
    signalEnv_[cycle][p.name] = inTerm;

    if (opts_.constrainResetInactive && resetPortNames_.count(p.name) > 0U &&
        p.width == 1U) {
      const bool activeHigh =
          mod_->config.resetPolarity == ResetPolarity::ActiveHigh;
      DualTerm inactiveLit = makeConstBits(1U, activeHigh ? "0" : "1");
      DualBool eqBool{
          tm_.mk_term(bitwuzla::Kind::EQUAL, {inTerm.term, inactiveLit.term}),
          "(= " + inTerm.smt2 + " " + inactiveLit.smt2 + ")",
      };
      addConstraint(eqBool);
    }
  }
}

void SMTEncoder::bindCycleExternOutputs(unsigned cycle) {
  for (const auto &ext : mod_->externalInstances) {
    std::unordered_map<std::string, unsigned> portWidths;
    for (const auto &ep : ext.ports)
      portWidths[ep.name] = ep.width;
    for (const auto &[portName, wireName] : ext.outputWires) {
      unsigned w = 1U;
      auto it = portWidths.find(portName);
      if (it != portWidths.end())
        w = it->second;
      std::string sym = "c" + std::to_string(cycle) + "_ext_" + wireName;
      signalEnv_[cycle][wireName] = allocSymbolicBv(sym, w);
    }
  }
}

bool SMTEncoder::checkExprStateFree(const CoreExpr &expr) {
  if (expr.kind == CoreExpr::Kind::Reg || expr.kind == CoreExpr::Kind::MemRead)
    return false;
  if (expr.kind == CoreExpr::Kind::Wire && !checkWireStateFree(expr.name))
    return false;
  return std::all_of(expr.args.begin(), expr.args.end(),
                     [&](const std::shared_ptr<CoreExpr> &ch) {
                       return !ch || checkExprStateFree(*ch);
                     });
}

bool SMTEncoder::checkWireStateFree(const std::string &wireName) {
  auto stIt = wireStateFreeState_.find(wireName);
  if (stIt != wireStateFreeState_.end())
    return stIt->second == 1;
  auto wIt = wireMeta_.find(wireName);
  if (wIt == wireMeta_.end())
    return false;
  wireStateFreeState_[wireName] = 0;
  bool ok = true;
  for (const auto &drv : wIt->second->drives) {
    if ((drv.guard && !checkExprStateFree(*drv.guard)) ||
        (drv.value && !checkExprStateFree(*drv.value))) {
      ok = false;
      break;
    }
  }
  wireStateFreeState_[wireName] = ok ? 1 : 2;
  return ok;
}

void SMTEncoder::evalPrereqStateFreeWires(const CoreExpr &expr,
                                          unsigned cycle) {
  if (expr.kind == CoreExpr::Kind::Wire)
    (void)ensureStateFreeWireEvaluated(expr.name, cycle);
  for (const auto &ch : expr.args) {
    if (ch)
      evalPrereqStateFreeWires(*ch, cycle);
  }
}

bool SMTEncoder::ensureStateFreeWireEvaluated(const std::string &wireName,
                                              unsigned cycle) {
  if (hasSignal(cycle, wireName))
    return true;
  if (!checkWireStateFree(wireName))
    return false;
  if (!evalVisitingWires_.insert(wireName).second)
    return false;
  const CoreWire &w = *wireMeta_.at(wireName);
  for (const auto &drv : w.drives) {
    if (drv.guard)
      evalPrereqStateFreeWires(*drv.guard, cycle);
    if (drv.value)
      evalPrereqStateFreeWires(*drv.value, cycle);
  }
  evalVisitingWires_.erase(wireName);
  DualTerm val = encodeGuardedList(w.drives, w.width, cycle);
  std::string sym = "c" + std::to_string(cycle) + "_wire_" + w.name;
  signalEnv_[cycle][w.name] = bindDefBv(sym, val);
  return true;
}

void SMTEncoder::applyCycleAsyncResets(unsigned cycle) {
  if (mod_->config.resetMode != ResetMode::Async)
    return;
  for (const auto &r : mod_->registers) {
    if (!r.hasInit || !r.hasReset)
      continue;
    const std::string &rstName =
        r.resetSignal.empty() ? mod_->config.resetName : r.resetSignal;
    if (opts_.constrainResetInactive && resetPortNames_.count(rstName) > 0U)
      continue;
    if (!hasSignal(cycle, rstName) &&
        !ensureStateFreeWireEvaluated(rstName, cycle)) {
      continue;
    }
    DualBool rstActive = getResetActive(cycle, rstName);
    DualTerm rstVal = encodeConstBits(
        {r.width, r.initHexVal, r.initZMaskHex, r.initHasZ, "0", false}, cycle);
    DualTerm effVal =
        makeIteBv(rstActive, rstVal, signalEnv_[cycle].at(r.name));
    std::string sym = "c" + std::to_string(cycle) + "_reg_eff_" + r.name;
    signalEnv_[cycle][r.name] = bindDefBv(sym, effVal);
  }
}

void SMTEncoder::evaluateCycleWires(unsigned cycle) {
  for (const auto &w : mod_->wires) {
    if (hasSignal(cycle, w.name))
      continue;
    DualTerm val = encodeGuardedList(w.drives, w.width, cycle);
    std::string sym = "c" + std::to_string(cycle) + "_wire_" + w.name;
    signalEnv_[cycle][w.name] = bindDefBv(sym, val);
  }
}

void SMTEncoder::evaluateCycleOutputs(unsigned cycle) {
  for (const auto &o : mod_->outputs) {
    DualTerm val = encodeGuardedList(o.drives, o.width, cycle);
    std::string sym = "c" + std::to_string(cycle) + "_out_" + o.name;
    signalEnv_[cycle][o.name] = bindDefBv(sym, val);
  }
}

DualTerm SMTEncoder::computeRegInitValue(const CoreReg &reg) {
  if (reg.hasInit) {
    return encodeConstBits(
        {reg.width, reg.initHexVal, reg.initZMaskHex, reg.initHasZ, "0", false},
        0U);
  }
  if (reg.powerOnZero)
    return makeConstBits(reg.width, "0");
  return allocSymbolicBv("init_reg_" + reg.name, reg.width);
}

DualTerm SMTEncoder::computeRegNextValue(const CoreReg &reg, unsigned cycle) {
  DualTerm curVal = signalEnv_[cycle].at(reg.name);
  const std::string &rstName =
      reg.resetSignal.empty() ? mod_->config.resetName : reg.resetSignal;
  DualBool notReset =
      reg.hasReset ? getResetInactive(cycle, rstName) : makeTrueBool();

  DualTerm stepVal = curVal;
  if (!reg.writes.empty()) {
    std::vector<DualBool> guards;
    std::vector<DualTerm> values;
    guards.reserve(reg.writes.size());
    values.reserve(reg.writes.size());
    for (const auto &wr : reg.writes) {
      collectGuardedMemReads(*wr.guard, cycle, notReset);
      DualTerm gBv = resizeBv(encodeExprDual(*wr.guard, cycle), 1U, false);
      DualBool gBool = bv1ToBool(gBv);
      collectGuardedMemReads(*wr.value, cycle, makeAndBool(notReset, gBool));
      DualTerm vBv =
          resizeBv(encodeExprDual(*wr.value, cycle), reg.width, false);
      guards.push_back(std::move(gBool));
      values.push_back(std::move(vBv));
    }

    for (size_t i = reg.writes.size(); i-- > 0;)
      stepVal = makeIteBv(guards[i], values[i], stepVal);

    if (reg.writes.size() >= 2U) {
      DualBool conflict = makeFalseBool();
      for (size_t i = 0; i < guards.size(); ++i) {
        for (size_t j = i + 1U; j < guards.size(); ++j)
          conflict = makeOrBool(conflict, makeAndBool(guards[i], guards[j]));
      }
      DualTerm unk = allocSymbolicBv("c" + std::to_string(cycle) +
                                         "_reg_conflict_" + reg.name + "_" +
                                         std::to_string(nextUid_++),
                                     reg.width);
      stepVal = makeIteBv(conflict, unk, stepVal);
    }
  }

  if (reg.hasInit && reg.hasReset && signalEnv_[cycle].count(rstName) > 0U) {
    DualBool rstActive = getResetActive(cycle, rstName);
    DualTerm rstVal = encodeConstBits(
        {reg.width, reg.initHexVal, reg.initZMaskHex, reg.initHasZ, "0", false},
        cycle);
    stepVal = makeIteBv(rstActive, rstVal, stepVal);
  }
  return stepVal;
}

void SMTEncoder::advanceRegisters(unsigned cycle) {
  for (const auto &r : mod_->registers) {
    DualTerm nextVal = computeRegNextValue(r, cycle);
    if (cycle < opts_.bound) {
      std::string sym =
          "c" + std::to_string(cycle + 1U) + "_reg_" + r.name;
      signalEnv_[cycle + 1U][r.name] = bindDefBv(sym, nextVal);
    }
  }
}

std::pair<bitwuzla::Term, std::string>
SMTEncoder::computeMemInitArray(const MemMeta &meta) {
  const CoreMem &m = *meta.mem;
  if (!m.hasInit) {
    return allocSymbolicArray("init_mem_" + m.name, meta.addrWidth,
                              meta.dataWidth);
  }
  auto [baseTerm, baseSmt] =
      allocSymbolicArray("init_mem_base_" + m.name, meta.addrWidth,
                         meta.dataWidth);
  size_t count = std::min<size_t>(m.depth, m.initHexVals.size());
  auto addrSort = tm_.mk_bv_sort(meta.addrWidth);
  for (size_t k = 0; k < count; ++k) {
    std::string idxBin =
        uint64ToExactBinary(meta.addrWidth, static_cast<uint64_t>(k));
    bitwuzla::Term idxTerm = tm_.mk_bv_value(addrSort, idxBin, 2);
    std::string idxSmt = formatSmtBvLiteralFromBin(idxBin);
    bool hasZ = k < m.initHasZVals.size() ? m.initHasZVals[k] : false;
    std::string zMask =
        (hasZ && k < m.initZMaskHexVals.size()) ? m.initZMaskHexVals[k] : "0";
    DualTerm word = encodeConstBits(
        {meta.dataWidth, m.initHexVals[k], zMask, hasZ, "0", false}, 0U);
    baseTerm =
        tm_.mk_term(bitwuzla::Kind::ARRAY_STORE, {baseTerm, idxTerm, word.term});
    baseSmt = smtApp3("store", baseSmt, idxSmt, word.smt2);
  }
  return {baseTerm, baseSmt};
}

std::pair<bitwuzla::Term, std::string>
SMTEncoder::computeMemNextArray(const MemMeta &meta, unsigned cycle) {
  const CoreMem &m = *meta.mem;
  auto [curTerm, curSmt] = memEnv_[cycle].at(m.name);
  if (m.writes.empty())
    return {curTerm, curSmt};

  const std::string &rstName =
      m.resetSignal.empty() ? mod_->config.resetName : m.resetSignal;
  DualBool notReset =
      m.hasReset ? getResetInactive(cycle, rstName) : makeTrueBool();

  for (size_t wi = 0; wi < m.writes.size(); ++wi) {
    const auto &wr = m.writes[wi];
    collectGuardedMemReads(*wr.guard, cycle, notReset);
    DualTerm rawG = resizeBv(encodeExprDual(*wr.guard, cycle), 1U, false);
    DualBool gActive = makeAndBool(notReset, bv1ToBool(rawG));

    collectGuardedMemReads(*wr.addr, cycle, gActive);
    collectGuardedMemReads(*wr.data, cycle, gActive);

    DualTerm addrVal = encodeExprDual(*wr.addr, cycle);
    DualTerm dataVal =
        resizeBv(encodeExprDual(*wr.data, cycle), meta.dataWidth, false);

    recordMemAccessCheck({&meta, cycle, /*isWrite=*/true, &wr, wr.loc},
                         gActive, addrVal);

    unsigned cmpW = std::max(addrVal.width, meta.addrWidth + 1U);
    DualTerm addrExt = resizeBv(addrVal, cmpW, false);
    std::string depthBin = uint64ToExactBinary(cmpW, m.depth);
    DualTerm depthTerm{
        tm_.mk_bv_value(tm_.mk_bv_sort(cmpW), depthBin, 2),
        formatSmtBvLiteralFromBin(depthBin),
        cmpW,
    };
    DualBool inBounds{
        tm_.mk_term(bitwuzla::Kind::BV_ULT, {addrExt.term, depthTerm.term}),
        "(bvult " + addrExt.smt2 + " " + depthTerm.smt2 + ")",
    };
    DualBool effEn = makeAndBool(gActive, inBounds);
    DualTerm idxTerm = resizeBv(addrVal, meta.addrWidth, false);

    bitwuzla::Term storedTerm = tm_.mk_term(
        bitwuzla::Kind::ARRAY_STORE, {curTerm, idxTerm.term, dataVal.term});
    std::string storedSmt = smtApp3("store", curSmt, idxTerm.smt2, dataVal.smt2);
    bitwuzla::Term nextTerm =
        tm_.mk_term(bitwuzla::Kind::ITE, {effEn.term, storedTerm, curTerm});
    std::string nextSmt = smtApp3("ite", effEn.smt2, storedSmt, curSmt);
    if (wi + 1U < m.writes.size()) {
      std::string stepSym = "c" + std::to_string(cycle) + "_mem_" + m.name +
                            "_w" + std::to_string(wi);
      auto bound = bindDefArray(stepSym, meta.addrWidth, meta.dataWidth,
                                nextTerm, nextSmt);
      curTerm = bound.first;
      curSmt = std::move(bound.second);
    } else {
      curTerm = nextTerm;
      curSmt = std::move(nextSmt);
    }

    SMTMemWriteEvent ev;
    ev.memName = m.name;
    ev.cycle = cycle;
    ev.writeIndex = static_cast<unsigned>(wi);
    ev.addrWidth = addrVal.width;
    ev.dataWidth = meta.dataWidth;
    ev.loc = wr.loc;
    ev.activeEnable = std::move(gActive);
    ev.effectiveEnable = std::move(effEn);
    ev.rawGuard = std::move(rawG);
    ev.addr = std::move(addrVal);
    ev.data = std::move(dataVal);
    memWriteEvents_.push_back(std::move(ev));
  }
  return {curTerm, curSmt};
}

void SMTEncoder::advanceMemories(unsigned cycle) {
  for (const auto &m : mod_->memories) {
    const auto &meta = memMeta_.at(m.name);
    auto [nextTerm, nextSmt] = computeMemNextArray(meta, cycle);
    if (cycle < opts_.bound) {
      std::string sym =
          "c" + std::to_string(cycle + 1U) + "_mem_" + m.name;
      memEnv_[cycle + 1U][m.name] = bindDefArray(
          sym, meta.addrWidth, meta.dataWidth, nextTerm, nextSmt);
    }
  }
}

DualTerm SMTEncoder::encodeGuardedList(
    const std::vector<CoreGuardedValue> &list, unsigned width, unsigned cycle) {
  DualBool topActive = makeTrueBool();
  if (list.empty())
    return makeConstBits(width, "0");
  if (list.size() == 1U && list[0].guard->kind == CoreExpr::Kind::Const &&
      list[0].guard->hexVal == "1" && !list[0].guard->hasZ &&
      !list[0].guard->hasX) {
    collectGuardedMemReads(*list[0].value, cycle, topActive);
    return resizeBv(encodeExprDual(*list[0].value, cycle), width, false);
  }
  DualTerm acc = makeConstBits(width, "0");
  for (size_t i = list.size(); i-- > 0;) {
    collectGuardedMemReads(*list[i].guard, cycle, topActive);
    DualTerm gBv = resizeBv(encodeExprDual(*list[i].guard, cycle), 1U, false);
    DualBool gBool = bv1ToBool(gBv);
    collectGuardedMemReads(*list[i].value, cycle, gBool);
    DualTerm vBv =
        resizeBv(encodeExprDual(*list[i].value, cycle), width, false);
    acc = makeIteBv(gBool, vBv, acc);
  }
  return acc;
}

bitwuzla::Term SMTEncoder::encodeExpr(const CoreExpr &expr, unsigned cycle) {
  collectGuardedMemReads(expr, cycle, makeTrueBool());
  return encodeExprDual(expr, cycle).term;
}

std::string SMTEncoder::encodeExprSmt2(const CoreExpr &expr, unsigned cycle) {
  collectGuardedMemReads(expr, cycle, makeTrueBool());
  return encodeExprDual(expr, cycle).smt2;
}

DualTerm SMTEncoder::encodeExprDual(const CoreExpr &expr, unsigned cycle) {
  auto key = std::make_pair(cycle, &expr);
  auto it = exprCache_.find(key);
  if (it != exprCache_.end())
    return it->second;

  DualTerm res = encodeExprUncached(expr, cycle);
  if (expr.kind != CoreExpr::Kind::Const &&
      expr.kind != CoreExpr::Kind::Input &&
      expr.kind != CoreExpr::Kind::Wire && expr.kind != CoreExpr::Kind::Reg) {
    std::string sym =
        "c" + std::to_string(cycle) + "_n_" + std::to_string(nextUid_++);
    res = bindDefBv(sym, res);
  }
  exprCache_.emplace(key, res);
  return res;
}

DualTerm SMTEncoder::encodeExprUncached(const CoreExpr &expr, unsigned cycle) {
  switch (expr.kind) {
  case CoreExpr::Kind::Const:
    return encodeConstExpr(expr, cycle);
  case CoreExpr::Kind::Input:
  case CoreExpr::Kind::Wire:
  case CoreExpr::Kind::Reg:
    return resizeBv(getSignalDual(cycle, expr.name), expr.width, false);
  case CoreExpr::Kind::Resize:
    return resizeBv(encodeExprDual(*expr.args[0], cycle), expr.width,
                    expr.isSigned);
  case CoreExpr::Kind::Slice:
    return encodeSliceExpr(expr, cycle);
  case CoreExpr::Kind::BitSelect:
    return encodeBitSelectExpr(expr, cycle);
  case CoreExpr::Kind::Concat:
    return encodeConcatExpr(expr, cycle);
  case CoreExpr::Kind::Add:
  case CoreExpr::Kind::Sub:
  case CoreExpr::Kind::Mul:
  case CoreExpr::Kind::And:
  case CoreExpr::Kind::Or:
  case CoreExpr::Kind::Xor:
    return encodeBinaryBvExpr(expr, cycle);
  case CoreExpr::Kind::Not: {
    DualTerm arg = resizeBv(encodeExprDual(*expr.args[0], cycle), expr.width,
                            false);
    return {tm_.mk_term(bitwuzla::Kind::BV_NOT, {arg.term}),
            "(bvnot " + arg.smt2 + ")", expr.width};
  }
  case CoreExpr::Kind::Shl:
  case CoreExpr::Kind::Shr:
    return encodeShiftExpr(expr, cycle);
  case CoreExpr::Kind::Cmp:
    return encodeCmpExpr(expr, cycle);
  case CoreExpr::Kind::Reduce:
    return encodeReduceExpr(expr, cycle);
  case CoreExpr::Kind::Mux:
    return encodeMuxExpr(expr, cycle);
  case CoreExpr::Kind::MemRead:
    return encodeMemReadExpr(expr, cycle);
  case CoreExpr::Kind::Resolve:
    return encodeResolveExpr(expr, cycle);
  }
  return makeConstBits(expr.width, "0");
}

DualTerm SMTEncoder::encodeConstExpr(const CoreExpr &expr, unsigned cycle) {
  return encodeConstBits({expr.width, expr.hexVal, expr.zMaskHex, expr.hasZ,
                          expr.xMaskHex, expr.hasX},
                         cycle);
}

DualTerm SMTEncoder::encodeConstBits(const ConstBitsDesc &desc,
                                     unsigned cycle) {
  unsigned w = std::max(1U, desc.width);
  std::string vBin = hexToExactBinary(w, desc.hexVal);
  if (!desc.hasZ && !desc.hasX) {
    return {
        tm_.mk_bv_value(tm_.mk_bv_sort(w), vBin, 2),
        formatSmtBvLiteralFromBin(vBin),
        w,
    };
  }
  std::string zBin =
      desc.hasZ ? hexToExactBinary(w, desc.zMaskHex) : std::string(w, '0');
  std::string xBin =
      desc.hasX ? hexToExactBinary(w, desc.xMaskHex) : std::string(w, '0');

  std::vector<DualTerm> parts;
  size_t pos = 0;
  while (pos < w) {
    bool isUnk = (zBin[pos] == '1' || xBin[pos] == '1');
    size_t end = pos + 1U;
    while (end < w && ((zBin[end] == '1' || xBin[end] == '1') == isUnk))
      ++end;
    auto runW = static_cast<unsigned>(end - pos);
    if (isUnk) {
      std::string sym = "c" + std::to_string(cycle) + "_xz_" +
                        std::to_string(nextUid_++);
      parts.push_back(allocSymbolicBv(sym, runW));
    } else {
      std::string subBin = vBin.substr(pos, runW);
      parts.push_back({tm_.mk_bv_value(tm_.mk_bv_sort(runW), subBin, 2),
                       formatSmtBvLiteralFromBin(subBin), runW});
    }
    pos = end;
  }
  return concatBvs(parts);
}

DualTerm SMTEncoder::encodeSliceExpr(const CoreExpr &expr, unsigned cycle) {
  DualTerm arg = encodeExprDual(*expr.args[0], cycle);
  auto extractSafeBit = [&](unsigned idx) -> DualTerm {
    if (idx < arg.width)
      return extractBv(arg, idx, idx);
    return allocSymbolicBv("c" + std::to_string(cycle) + "_oobslice_" +
                               std::to_string(nextUid_++),
                           1U);
  };
  if (expr.msbIdx >= expr.lsbIdx) {
    if (expr.msbIdx < arg.width) {
      DualTerm sl = extractBv(arg, expr.msbIdx, expr.lsbIdx);
      return resizeBv(sl, expr.width, false);
    }
    std::vector<DualTerm> bits;
    for (unsigned idx = expr.msbIdx;; --idx) {
      bits.push_back(extractSafeBit(idx));
      if (idx == expr.lsbIdx)
        break;
    }
    return resizeBv(concatBvs(bits), expr.width, false);
  }
  std::vector<DualTerm> revBits;
  for (unsigned idx = expr.msbIdx; idx <= expr.lsbIdx; ++idx)
    revBits.push_back(extractSafeBit(idx));
  return resizeBv(concatBvs(revBits), expr.width, false);
}

DualTerm SMTEncoder::extractDynamicBit0(const DualTerm &base,
                                        const DualTerm &idx) {
  unsigned sw = std::max(base.width, idx.width);
  DualTerm bExt = resizeBv(base, sw, false);
  DualTerm iExt = resizeBv(idx, sw, false);
  DualTerm shifted{
      tm_.mk_term(bitwuzla::Kind::BV_SHR, {bExt.term, iExt.term}),
      "(bvlshr " + bExt.smt2 + " " + iExt.smt2 + ")",
      sw,
  };
  return (sw == 1U) ? shifted : extractBv(shifted, 0U, 0U);
}

DualBool SMTEncoder::makeIndexInRangeBool(const DualTerm &idx, unsigned limit) {
  unsigned cmpW = std::max(idx.width, ceilLog2Min1(limit + 1U));
  DualTerm idxCmp = resizeBv(idx, cmpW, false);
  std::string widthBin = uint64ToExactBinary(cmpW, limit);
  DualTerm widthTerm{tm_.mk_bv_value(tm_.mk_bv_sort(cmpW), widthBin, 2),
                     formatSmtBvLiteralFromBin(widthBin), cmpW};
  return {
      tm_.mk_term(bitwuzla::Kind::BV_ULT, {idxCmp.term, widthTerm.term}),
      "(bvult " + idxCmp.smt2 + " " + widthTerm.smt2 + ")",
  };
}

DualTerm SMTEncoder::encodeBitSelectExpr(const CoreExpr &expr, unsigned cycle) {
  DualTerm base = encodeExprDual(*expr.args[0], cycle);
  DualTerm idx = encodeExprDual(*expr.args[1], cycle);
  DualTerm bit0 = extractDynamicBit0(base, idx);
  DualBool inRange = makeIndexInRangeBool(idx, base.width);
  DualTerm oobBit = allocSymbolicBv(
      "c" + std::to_string(cycle) + "_bsel_oob_" + std::to_string(nextUid_++),
      1U);
  return resizeBv(makeIteBv(inRange, bit0, oobBit), expr.width, false);
}

DualTerm SMTEncoder::encodeConcatExpr(const CoreExpr &expr, unsigned cycle) {
  if (expr.args.empty())
    return makeConstBits(expr.width, "0");
  std::vector<DualTerm> parts;
  parts.reserve(expr.args.size());
  for (const auto &a : expr.args)
    parts.push_back(encodeExprDual(*a, cycle));
  return resizeBv(concatBvs(parts), expr.width, false);
}

DualTerm SMTEncoder::encodeBinaryBvExpr(const CoreExpr &expr, unsigned cycle) {
  DualTerm lhs =
      resizeBv(encodeExprDual(*expr.args[0], cycle), expr.width, false);
  DualTerm rhs =
      resizeBv(encodeExprDual(*expr.args[1], cycle), expr.width, false);
  bitwuzla::Kind k = bitwuzla::Kind::BV_ADD;
  const char *smtOp = "bvadd";
  switch (expr.kind) {
  case CoreExpr::Kind::Add:
    k = bitwuzla::Kind::BV_ADD;
    smtOp = "bvadd";
    break;
  case CoreExpr::Kind::Sub:
    k = bitwuzla::Kind::BV_SUB;
    smtOp = "bvsub";
    break;
  case CoreExpr::Kind::Mul:
    k = bitwuzla::Kind::BV_MUL;
    smtOp = "bvmul";
    break;
  case CoreExpr::Kind::And:
    k = bitwuzla::Kind::BV_AND;
    smtOp = "bvand";
    break;
  case CoreExpr::Kind::Or:
    k = bitwuzla::Kind::BV_OR;
    smtOp = "bvor";
    break;
  case CoreExpr::Kind::Xor:
    k = bitwuzla::Kind::BV_XOR;
    smtOp = "bvxor";
    break;
  default:
    break;
  }
  return {
      tm_.mk_term(k, {lhs.term, rhs.term}),
      std::string("(") + smtOp + " " + lhs.smt2 + " " + rhs.smt2 + ")",
      expr.width,
  };
}

DualTerm SMTEncoder::encodeShiftExpr(const CoreExpr &expr, unsigned cycle) {
  DualTerm lhs = encodeExprDual(*expr.args[0], cycle);
  DualTerm rhs = encodeExprDual(*expr.args[1], cycle);
  unsigned maxW = std::max({lhs.width, rhs.width, expr.width});
  bool arithRight = (expr.kind == CoreExpr::Kind::Shr) && expr.isSigned;
  DualTerm extLhs = resizeBv(lhs, maxW, arithRight);
  DualTerm extRhs = resizeBv(rhs, maxW, false);

  bitwuzla::Kind k = bitwuzla::Kind::BV_SHL;
  const char *smtOp = "bvshl";
  if (expr.kind == CoreExpr::Kind::Shr) {
    k = arithRight ? bitwuzla::Kind::BV_ASHR : bitwuzla::Kind::BV_SHR;
    smtOp = arithRight ? "bvashr" : "bvlshr";
  }
  DualTerm shifted{
      tm_.mk_term(k, {extLhs.term, extRhs.term}),
      std::string("(") + smtOp + " " + extLhs.smt2 + " " + extRhs.smt2 + ")",
      maxW,
  };
  return resizeBv(shifted, expr.width, false);
}

DualTerm SMTEncoder::encodeCmpExpr(const CoreExpr &expr, unsigned cycle) {
  DualTerm lhs = encodeExprDual(*expr.args[0], cycle);
  DualTerm rhs = encodeExprDual(*expr.args[1], cycle);
  unsigned cmpW = std::max(lhs.width, rhs.width);
  bool sgn = isSignedCmpPred(expr.opAttr);
  lhs = resizeBv(lhs, cmpW, sgn);
  rhs = resizeBv(rhs, cmpW, sgn);

  const std::string &p = expr.opAttr;
  DualBool cmpBool;
  if (p == "ne") {
    cmpBool = {tm_.mk_term(bitwuzla::Kind::DISTINCT, {lhs.term, rhs.term}),
               "(not (= " + lhs.smt2 + " " + rhs.smt2 + "))"};
  } else {
    bitwuzla::Kind k = bitwuzla::Kind::EQUAL;
    const char *smtOp = "=";
    if (p == "ult") {
      k = bitwuzla::Kind::BV_ULT;
      smtOp = "bvult";
    } else if (p == "ule") {
      k = bitwuzla::Kind::BV_ULE;
      smtOp = "bvule";
    } else if (p == "ugt") {
      k = bitwuzla::Kind::BV_UGT;
      smtOp = "bvugt";
    } else if (p == "uge") {
      k = bitwuzla::Kind::BV_UGE;
      smtOp = "bvuge";
    } else if (p == "slt") {
      k = bitwuzla::Kind::BV_SLT;
      smtOp = "bvslt";
    } else if (p == "sle") {
      k = bitwuzla::Kind::BV_SLE;
      smtOp = "bvsle";
    } else if (p == "sgt") {
      k = bitwuzla::Kind::BV_SGT;
      smtOp = "bvsgt";
    } else if (p == "sge") {
      k = bitwuzla::Kind::BV_SGE;
      smtOp = "bvsge";
    }
    cmpBool = {tm_.mk_term(k, {lhs.term, rhs.term}),
               std::string("(") + smtOp + " " + lhs.smt2 + " " + rhs.smt2 + ")"};
  }
  return resizeBv(boolToBv1(cmpBool), expr.width, false);
}

DualTerm SMTEncoder::encodeReduceExpr(const CoreExpr &expr, unsigned cycle) {
  DualTerm arg = encodeExprDual(*expr.args[0], cycle);
  const std::string &k = expr.opAttr;
  DualTerm red1;
  if (k == "and" || k == "nand") {
    std::string onesBin(arg.width, '1');
    DualTerm allOnes{tm_.mk_bv_ones(tm_.mk_bv_sort(arg.width)),
                     formatSmtBvLiteralFromBin(onesBin), arg.width};
    DualBool eq{tm_.mk_term(bitwuzla::Kind::EQUAL, {arg.term, allOnes.term}),
                "(= " + arg.smt2 + " " + allOnes.smt2 + ")"};
    red1 = boolToBv1(k == "nand" ? makeNotBool(eq) : eq);
  } else if (k == "or" || k == "nor") {
    DualTerm zero = makeConstBits(arg.width, "0");
    DualBool ne{tm_.mk_term(bitwuzla::Kind::DISTINCT, {arg.term, zero.term}),
                "(not (= " + arg.smt2 + " " + zero.smt2 + "))"};
    red1 = boolToBv1(k == "nor" ? makeNotBool(ne) : ne);
  } else {
    DualTerm acc = extractBv(arg, 0U, 0U);
    for (unsigned i = 1U; i < arg.width; ++i) {
      DualTerm bi = extractBv(arg, i, i);
      acc = {tm_.mk_term(bitwuzla::Kind::BV_XOR, {acc.term, bi.term}),
             "(bvxor " + acc.smt2 + " " + bi.smt2 + ")", 1U};
    }
    if (k == "xnor") {
      acc = {tm_.mk_term(bitwuzla::Kind::BV_NOT, {acc.term}),
             "(bvnot " + acc.smt2 + ")", 1U};
    }
    red1 = std::move(acc);
  }
  return resizeBv(red1, expr.width, false);
}

DualTerm SMTEncoder::encodeMuxExpr(const CoreExpr &expr, unsigned cycle) {
  DualTerm cBv = resizeBv(encodeExprDual(*expr.args[0], cycle), 1U, false);
  DualTerm tBv =
      resizeBv(encodeExprDual(*expr.args[1], cycle), expr.width, false);
  DualTerm fBv =
      resizeBv(encodeExprDual(*expr.args[2], cycle), expr.width, false);
  return makeIteBv(bv1ToBool(cBv), tBv, fBv);
}

DualTerm SMTEncoder::encodeMemReadExpr(const CoreExpr &expr, unsigned cycle) {
  auto metaIt = memMeta_.find(expr.name);
  if (metaIt == memMeta_.end() || memEnv_[cycle].count(expr.name) == 0U)
    return makeConstBits(expr.width, "0");
  const auto &meta = metaIt->second;
  const auto &[arrTerm, arrSmt] = memEnv_[cycle].at(expr.name);

  DualTerm addr = encodeExprDual(*expr.args[0], cycle);
  DualTerm idx = resizeBv(addr, meta.addrWidth, false);
  DualTerm sel{
      tm_.mk_term(bitwuzla::Kind::ARRAY_SELECT, {arrTerm, idx.term}),
      "(select " + arrSmt + " " + idx.smt2 + ")",
      meta.dataWidth,
  };

  const bool canExceedDepth =
      addr.width >= 32U || (uint64_t{1} << addr.width) > meta.mem->depth;
  if (canExceedDepth) {
    unsigned cmpW = std::max(addr.width, meta.addrWidth + 1U);
    DualTerm addrExt = resizeBv(addr, cmpW, false);
    std::string depthBin = uint64ToExactBinary(cmpW, meta.mem->depth);
    DualTerm depthTerm{tm_.mk_bv_value(tm_.mk_bv_sort(cmpW), depthBin, 2),
                       formatSmtBvLiteralFromBin(depthBin), cmpW};
    DualBool inBounds{
        tm_.mk_term(bitwuzla::Kind::BV_ULT, {addrExt.term, depthTerm.term}),
        "(bvult " + addrExt.smt2 + " " + depthTerm.smt2 + ")",
    };
    DualTerm oobUnk = allocSymbolicBv(
        "c" + std::to_string(cycle) + "_memoob_" + expr.name + "_" +
            std::to_string(nextUid_++),
        meta.dataWidth);
    sel = makeIteBv(inBounds, sel, oobUnk);
  }
  return resizeBv(sel, expr.width, false);
}

DualTerm SMTEncoder::makeOnesBits(unsigned width) {
  unsigned w = std::max(1U, width);
  return {tm_.mk_bv_ones(tm_.mk_bv_sort(w)),
          formatSmtBvLiteralFromBin(std::string(w, '1')), w};
}

SMTEncoder::TriStateDriver
SMTEncoder::encodeConcatTriStateDriver(const CoreExpr &drv, unsigned cycle) {
  unsigned w = std::max(1U, drv.width);
  if (drv.args.empty())
    return {makeConstBits(w, "0"), makeOnesBits(w)};
  std::vector<DualTerm> vals;
  std::vector<DualTerm> drivens;
  vals.reserve(drv.args.size());
  drivens.reserve(drv.args.size());
  for (const auto &a : drv.args) {
    TriStateDriver sub = encodeTriStateDriver(*a, cycle);
    vals.push_back(std::move(sub.val));
    drivens.push_back(std::move(sub.driven));
  }
  DualTerm cVal = concatBvs(vals);
  DualTerm cDrv = concatBvs(drivens);
  if (w > cDrv.width) {
    cVal = resizeBv(cVal, w, false);
    cDrv = concatBvs({makeOnesBits(w - cDrv.width), cDrv});
  } else if (w < cDrv.width) {
    cVal = resizeBv(cVal, w, false);
    cDrv = resizeBv(cDrv, w, false);
  }
  return {cVal, cDrv};
}

SMTEncoder::TriStateDriver
SMTEncoder::encodeSliceTriStateDriver(const CoreExpr &drv, unsigned cycle) {
  unsigned w = std::max(1U, drv.width);
  TriStateDriver sub = encodeTriStateDriver(*drv.args[0], cycle);
  unsigned subW = std::min(sub.val.width, sub.driven.width);
  DualTerm sVal;
  DualTerm sDrv;
  if (drv.msbIdx >= drv.lsbIdx && drv.msbIdx < subW) {
    sVal = extractBv(sub.val, drv.msbIdx, drv.lsbIdx);
    sDrv = extractBv(sub.driven, drv.msbIdx, drv.lsbIdx);
  } else {
    std::vector<DualTerm> valBits;
    std::vector<DualTerm> drvBits;
    auto pushBit = [&](unsigned idx) {
      if (idx < subW) {
        valBits.push_back(extractBv(sub.val, idx, idx));
        drvBits.push_back(extractBv(sub.driven, idx, idx));
      } else {
        valBits.push_back(allocSymbolicBv("c" + std::to_string(cycle) +
                                              "_oobslice_" +
                                              std::to_string(nextUid_++),
                                          1U));
        drvBits.push_back(makeConstBits(1U, "1"));
      }
    };
    if (drv.msbIdx >= drv.lsbIdx) {
      for (unsigned idx = drv.msbIdx;; --idx) {
        pushBit(idx);
        if (idx == drv.lsbIdx)
          break;
      }
    } else {
      for (unsigned idx = drv.msbIdx; idx <= drv.lsbIdx; ++idx)
        pushBit(idx);
    }
    sVal = concatBvs(valBits);
    sDrv = concatBvs(drvBits);
  }
  if (w > sDrv.width) {
    sVal = resizeBv(sVal, w, false);
    sDrv = concatBvs({makeOnesBits(w - sDrv.width), sDrv});
  } else if (w < sDrv.width) {
    sVal = resizeBv(sVal, w, false);
    sDrv = resizeBv(sDrv, w, false);
  }
  return {sVal, sDrv};
}

SMTEncoder::TriStateDriver
SMTEncoder::encodeBitSelectTriStateDriver(const CoreExpr &drv, unsigned cycle) {
  unsigned w = std::max(1U, drv.width);
  TriStateDriver sub = encodeTriStateDriver(*drv.args[0], cycle);
  DualTerm idx = encodeExprDual(*drv.args[1], cycle);
  unsigned baseW = std::min(sub.val.width, sub.driven.width);
  DualTerm valBit0 = extractDynamicBit0(sub.val, idx);
  DualTerm drvBit0 = extractDynamicBit0(sub.driven, idx);
  DualBool inRange = makeIndexInRangeBool(idx, baseW);
  DualTerm oobBit = allocSymbolicBv(
      "c" + std::to_string(cycle) + "_bsel_oob_" + std::to_string(nextUid_++),
      1U);
  DualTerm selVal = makeIteBv(inRange, valBit0, oobBit);
  DualTerm selDrv = makeIteBv(inRange, drvBit0, makeConstBits(1U, "1"));
  if (w > 1U) {
    selVal = resizeBv(selVal, w, false);
    selDrv = concatBvs({makeOnesBits(w - 1U), selDrv});
  }
  return {selVal, selDrv};
}

SMTEncoder::TriStateDriver
SMTEncoder::encodeResizeTriStateDriver(const CoreExpr &drv, unsigned cycle) {
  unsigned w = std::max(1U, drv.width);
  TriStateDriver sub = encodeTriStateDriver(*drv.args[0], cycle);
  DualTerm val = resizeBv(sub.val, w, drv.isSigned);
  DualTerm driven;
  if (w <= sub.driven.width)
    driven = resizeBv(sub.driven, w, false);
  else if (drv.isSigned)
    driven = resizeBv(sub.driven, w, true);
  else
    driven = concatBvs({makeOnesBits(w - sub.driven.width), sub.driven});
  return {val, driven};
}

SMTEncoder::TriStateDriver
SMTEncoder::encodeTriStateDriver(const CoreExpr &drv, unsigned cycle) {
  unsigned w = std::max(1U, drv.width);
  if (drv.kind == CoreExpr::Kind::Const) {
    DualTerm val = encodeExprDual(drv, cycle);
    std::string zBin =
        drv.hasZ ? hexToExactBinary(w, drv.zMaskHex) : std::string(w, '0');
    std::string xBin =
        drv.hasX ? hexToExactBinary(w, drv.xMaskHex) : std::string(w, '0');
    std::string drvBin(w, '1');
    for (unsigned i = 0; i < w; ++i) {
      if (zBin[i] == '1' && xBin[i] == '0')
        drvBin[i] = '0';
    }
    DualTerm mask{tm_.mk_bv_value(tm_.mk_bv_sort(w), drvBin, 2),
                  formatSmtBvLiteralFromBin(drvBin), w};
    return {val, mask};
  }
  if (drv.kind == CoreExpr::Kind::Concat)
    return encodeConcatTriStateDriver(drv, cycle);
  if (drv.kind == CoreExpr::Kind::Slice && !drv.args.empty())
    return encodeSliceTriStateDriver(drv, cycle);
  if (drv.kind == CoreExpr::Kind::BitSelect && drv.args.size() >= 2U)
    return encodeBitSelectTriStateDriver(drv, cycle);
  if (drv.kind == CoreExpr::Kind::Resize && !drv.args.empty())
    return encodeResizeTriStateDriver(drv, cycle);
  if (drv.kind == CoreExpr::Kind::Mux) {
    DualBool cBool =
        bv1ToBool(resizeBv(encodeExprDual(*drv.args[0], cycle), 1U, false));
    TriStateDriver tDrv = encodeTriStateDriver(*drv.args[1], cycle);
    TriStateDriver fDrv = encodeTriStateDriver(*drv.args[2], cycle);
    return {
        makeIteBv(cBool, resizeBv(tDrv.val, w, false),
                  resizeBv(fDrv.val, w, false)),
        makeIteBv(cBool, resizeBv(tDrv.driven, w, false),
                  resizeBv(fDrv.driven, w, false)),
    };
  }
  if (drv.kind == CoreExpr::Kind::Input &&
      inoutPortNames_.count(drv.name) > 0U) {
    DualTerm val = resizeBv(encodeExprDual(drv, cycle), w, false);
    auto &oeMap = inoutExtOeEnv_[cycle];
    auto it = oeMap.find(drv.name);
    if (it == oeMap.end()) {
      DualTerm oe = allocSymbolicBv("c" + std::to_string(cycle) + "_io_oe_" +
                                        drv.name + "_" +
                                        std::to_string(nextUid_++),
                                    w);
      it = oeMap.emplace(drv.name, std::move(oe)).first;
    }
    return {val, resizeBv(it->second, w, false)};
  }
  return {resizeBv(encodeExprDual(drv, cycle), w, false), makeOnesBits(w)};
}

DualTerm SMTEncoder::encodeResolveExpr(const CoreExpr &expr, unsigned cycle) {
  unsigned w = std::max(1U, expr.width);
  if (expr.args.empty()) {
    return allocSymbolicBv(
        "c" + std::to_string(cycle) + "_float_" + std::to_string(nextUid_++),
        w);
  }
  DualTerm anyDriven = makeConstBits(w, "0");
  DualTerm onesMask = makeConstBits(w, "0");
  DualTerm zerosMask = makeConstBits(w, "0");

  auto bvAnd = [&](const DualTerm &a, const DualTerm &b) -> DualTerm {
    return {tm_.mk_term(bitwuzla::Kind::BV_AND, {a.term, b.term}),
            "(bvand " + a.smt2 + " " + b.smt2 + ")", w};
  };
  auto bvOr = [&](const DualTerm &a, const DualTerm &b) -> DualTerm {
    return {tm_.mk_term(bitwuzla::Kind::BV_OR, {a.term, b.term}),
            "(bvor " + a.smt2 + " " + b.smt2 + ")", w};
  };
  auto bvNot = [&](const DualTerm &a) -> DualTerm {
    return {tm_.mk_term(bitwuzla::Kind::BV_NOT, {a.term}),
            "(bvnot " + a.smt2 + ")", w};
  };

  for (const auto &a : expr.args) {
    TriStateDriver d = encodeTriStateDriver(*a, cycle);
    DualTerm dv = resizeBv(d.val, w, false);
    DualTerm dm = resizeBv(d.driven, w, false);
    anyDriven = bvOr(anyDriven, dm);
    onesMask = bvOr(onesMask, bvAnd(dm, dv));
    zerosMask = bvOr(zerosMask, bvAnd(dm, bvNot(dv)));
  }

  DualTerm conflictMask = bvAnd(onesMask, zerosMask);
  DualTerm floatMask = bvNot(anyDriven);
  DualTerm undetMask = bvOr(floatMask, conflictMask);
  DualTerm unk = allocSymbolicBv(
      "c" + std::to_string(cycle) + "_res_unk_" + std::to_string(nextUid_++),
      w);
  return bvOr(bvAnd(onesMask, bvNot(undetMask)), bvAnd(unk, undetMask));
}

void SMTEncoder::collectGuardedMemReads(const CoreExpr &expr, unsigned cycle,
                                        const DualBool &activeCond) {
  GuardWalkKey gKey{cycle, &expr, activeCond.term.id()};
  if (!guardWalkVisited_.insert(gKey).second)
    return;

  if (expr.kind == CoreExpr::Kind::Mux && expr.args.size() == 3U) {
    collectGuardedMemReads(*expr.args[0], cycle, activeCond);
    DualTerm cBv = resizeBv(encodeExprDual(*expr.args[0], cycle), 1U, false);
    DualBool cBool = bv1ToBool(cBv);
    collectGuardedMemReads(*expr.args[1], cycle,
                           makeAndBool(activeCond, cBool));
    collectGuardedMemReads(*expr.args[2], cycle,
                           makeAndBool(activeCond, makeNotBool(cBool)));
    return;
  }

  for (const auto &ch : expr.args) {
    if (ch)
      collectGuardedMemReads(*ch, cycle, activeCond);
  }

  if (expr.kind == CoreExpr::Kind::MemRead && !expr.args.empty()) {
    auto it = memMeta_.find(expr.name);
    if (it != memMeta_.end()) {
      DualTerm addr = encodeExprDual(*expr.args[0], cycle);
      recordMemAccessCheck(
          {&it->second, cycle, /*isWrite=*/false, &expr, expr.loc}, activeCond,
          addr);
    }
  }
}

void SMTEncoder::recordMemAccessCheck(const MemAccessSite &site,
                                      const DualBool &activeCond,
                                      const DualTerm &addr) {
  const MemMeta &meta = *site.meta;
  unsigned cmpW = std::max(addr.width, meta.addrWidth + 1U);
  DualTerm addrExt = resizeBv(addr, cmpW, false);
  std::string depthBin = uint64ToExactBinary(cmpW, meta.mem->depth);
  DualTerm depthTerm{tm_.mk_bv_value(tm_.mk_bv_sort(cmpW), depthBin, 2),
                     formatSmtBvLiteralFromBin(depthBin), cmpW};
  DualBool oob{
      tm_.mk_term(bitwuzla::Kind::BV_UGE, {addrExt.term, depthTerm.term}),
      "(bvuge " + addrExt.smt2 + " " + depthTerm.smt2 + ")",
  };
  SMTMemAccessCheck chk;
  chk.memName = meta.mem->name;
  chk.cycle = site.cycle;
  chk.depth = meta.mem->depth;
  chk.isWrite = site.isWrite;
  chk.siteKey = site.siteKey;
  chk.loc = site.loc;
  chk.activeCond = activeCond;
  chk.outOfBounds = std::move(oob);
  chk.addr = addr;
  memAccessChecks_.push_back(std::move(chk));
}

DualBool SMTEncoder::bv1ToBool(const DualTerm &bv1) {
  DualTerm b = resizeBv(bv1, 1U, false);
  DualTerm one = makeConstBits(1U, "1");
  return {tm_.mk_term(bitwuzla::Kind::EQUAL, {b.term, one.term}),
          "(= " + b.smt2 + " #b1)"};
}

DualTerm SMTEncoder::boolToBv1(const DualBool &b) {
  if (b.term.is_true())
    return makeConstBits(1U, "1");
  if (b.term.is_false())
    return makeConstBits(1U, "0");
  return makeIteBv(b, makeConstBits(1U, "1"), makeConstBits(1U, "0"));
}

DualTerm SMTEncoder::resizeBv(const DualTerm &in, unsigned targetWidth,
                              bool isSigned) {
  unsigned outW = std::max(1U, targetWidth);
  if (in.width == outW)
    return in;
  if (outW < in.width)
    return extractBv(in, outW - 1U, 0U);
  unsigned pad = outW - in.width;
  if (isSigned) {
    return {
        tm_.mk_term(bitwuzla::Kind::BV_SIGN_EXTEND, {in.term}, {pad}),
        "((_ sign_extend " + std::to_string(pad) + ") " + in.smt2 + ")",
        outW,
    };
  }
  return {
      tm_.mk_term(bitwuzla::Kind::BV_ZERO_EXTEND, {in.term}, {pad}),
      "((_ zero_extend " + std::to_string(pad) + ") " + in.smt2 + ")",
      outW,
  };
}

DualTerm SMTEncoder::makeConstBits(unsigned width, const std::string &hexVal) {
  return encodeConstBits({width, hexVal, "0", false, "0", false}, 0U);
}

DualBool SMTEncoder::makeTrueBool() { return {tm_.mk_true(), "true"}; }

DualBool SMTEncoder::makeFalseBool() { return {tm_.mk_false(), "false"}; }

DualBool SMTEncoder::makeNotBool(const DualBool &a) {
  if (a.term.is_true())
    return makeFalseBool();
  if (a.term.is_false())
    return makeTrueBool();
  return {tm_.mk_term(bitwuzla::Kind::NOT, {a.term}), "(not " + a.smt2 + ")"};
}

DualBool SMTEncoder::makeAndBool(const DualBool &a, const DualBool &b) {
  if (a.term.is_false() || b.term.is_false())
    return makeFalseBool();
  if (a.term.is_true())
    return b;
  if (b.term.is_true())
    return a;
  return {tm_.mk_term(bitwuzla::Kind::AND, {a.term, b.term}),
          "(and " + a.smt2 + " " + b.smt2 + ")"};
}

DualBool SMTEncoder::makeOrBool(const DualBool &a, const DualBool &b) {
  if (a.term.is_true() || b.term.is_true())
    return makeTrueBool();
  if (a.term.is_false())
    return b;
  if (b.term.is_false())
    return a;
  return {tm_.mk_term(bitwuzla::Kind::OR, {a.term, b.term}),
          "(or " + a.smt2 + " " + b.smt2 + ")"};
}

DualTerm SMTEncoder::makeIteBv(const DualBool &cond, const DualTerm &tVal,
                               const DualTerm &fVal) {
  if (cond.term.is_true())
    return tVal;
  if (cond.term.is_false())
    return fVal;
  return {
      tm_.mk_term(bitwuzla::Kind::ITE, {cond.term, tVal.term, fVal.term}),
      "(ite " + cond.smt2 + " " + tVal.smt2 + " " + fVal.smt2 + ")",
      tVal.width,
  };
}

DualTerm SMTEncoder::extractBv(const DualTerm &in, unsigned hi, unsigned lo) {
  unsigned outW = hi - lo + 1U;
  if (lo == 0U && outW == in.width)
    return in;
  return {
      tm_.mk_term(bitwuzla::Kind::BV_EXTRACT, {in.term}, {hi, lo}),
      "((_ extract " + std::to_string(hi) + " " + std::to_string(lo) + ") " +
          in.smt2 + ")",
      outW,
  };
}

DualTerm SMTEncoder::concatBvs(const std::vector<DualTerm> &parts) {
  if (parts.empty())
    return makeConstBits(1U, "0");
  if (parts.size() == 1U)
    return parts[0];
  std::vector<bitwuzla::Term> terms;
  terms.reserve(parts.size());
  terms.push_back(parts[0].term);
  unsigned totalW = parts[0].width;
  std::string smt = parts[0].smt2;
  for (size_t i = 1U; i < parts.size(); ++i) {
    terms.push_back(parts[i].term);
    totalW += parts[i].width;
    smt = smtApp2("concat", smt, parts[i].smt2);
  }
  return {tm_.mk_term(bitwuzla::Kind::BV_CONCAT, terms), std::move(smt),
          totalW};
}

DualTerm SMTEncoder::allocSymbolicBv(const std::string &rawSym,
                                     unsigned width) {
  unsigned w = std::max(1U, width);
  std::string fullRaw = opts_.symbolPrefix + rawSym;
  std::string sym = formatSmtSymbol(fullRaw);
  bitwuzla::Term t = tm_.mk_const(tm_.mk_bv_sort(w), fullRaw);
  smtDecls_.push_back("(declare-const " + sym + " " + bvSortSmt2(w) + ")");
  return {t, sym, w};
}

std::pair<bitwuzla::Term, std::string>
SMTEncoder::allocSymbolicArray(const std::string &rawSym, unsigned addrW,
                               unsigned dataW) {
  std::string fullRaw = opts_.symbolPrefix + rawSym;
  std::string sym = formatSmtSymbol(fullRaw);
  auto arrSort =
      tm_.mk_array_sort(tm_.mk_bv_sort(addrW), tm_.mk_bv_sort(dataW));
  bitwuzla::Term t = tm_.mk_const(arrSort, fullRaw);
  smtDecls_.push_back("(declare-const " + sym + " " +
                      arraySortSmt2(addrW, dataW) + ")");
  return {t, sym};
}

DualTerm SMTEncoder::bindDefBv(const std::string &rawSym, const DualTerm &val) {
  std::string sym = formatSmtSymbol(opts_.symbolPrefix + rawSym);
  smtDefs_.push_back("(define-fun " + sym + " () " + bvSortSmt2(val.width) +
                     " " + val.smt2 + ")");
  return {val.term, sym, val.width};
}

std::pair<bitwuzla::Term, std::string>
SMTEncoder::bindDefArray(const std::string &rawSym, unsigned addrW,
                         unsigned dataW, const bitwuzla::Term &arrTerm,
                         const std::string &arrSmt2) {
  std::string sym = formatSmtSymbol(opts_.symbolPrefix + rawSym);
  smtDefs_.push_back("(define-fun " + sym + " () " +
                     arraySortSmt2(addrW, dataW) + " " + arrSmt2 + ")");
  return {arrTerm, sym};
}

void SMTEncoder::addConstraint(const DualBool &cond) {
  constraints_.push_back(cond.term);
  constraintsSmt2_.push_back(cond.smt2);
}

bool SMTEncoder::hasSignal(unsigned cycle, const std::string &name) const {
  return cycle < signalEnv_.size() && signalEnv_[cycle].count(name) > 0U;
}

DualTerm SMTEncoder::getSignalDual(unsigned cycle,
                                   const std::string &name) const {
  if (hasSignal(cycle, name))
    return signalEnv_[cycle].at(name);
  return {};
}

bitwuzla::Term SMTEncoder::getSignalTerm(unsigned cycle,
                                         const std::string &name) const {
  return getSignalDual(cycle, name).term;
}

std::string SMTEncoder::getSignalSmt2(unsigned cycle,
                                      const std::string &name) const {
  return getSignalDual(cycle, name).smt2;
}

bool SMTEncoder::hasMemory(unsigned cycle, const std::string &name) const {
  return cycle < memEnv_.size() && memEnv_[cycle].count(name) > 0U;
}

bitwuzla::Term SMTEncoder::getMemoryTerm(unsigned cycle,
                                         const std::string &name) const {
  if (hasMemory(cycle, name))
    return memEnv_[cycle].at(name).first;
  return {};
}

std::string SMTEncoder::getMemorySmt2(unsigned cycle,
                                      const std::string &name) const {
  if (hasMemory(cycle, name))
    return memEnv_[cycle].at(name).second;
  return "";
}

unsigned SMTEncoder::getMemoryAddrWidth(const std::string &name) const {
  auto it = memMeta_.find(name);
  return it != memMeta_.end() ? it->second.addrWidth : 1U;
}

bool SMTEncoder::hasInoutExtOe(unsigned cycle, const std::string &name) const {
  return cycle < inoutExtOeEnv_.size() && inoutExtOeEnv_[cycle].count(name) > 0U;
}

bitwuzla::Term SMTEncoder::getInoutExtOeTerm(unsigned cycle,
                                             const std::string &name) const {
  if (hasInoutExtOe(cycle, name))
    return inoutExtOeEnv_[cycle].at(name).term;
  return {};
}

SMTInoutMasks SMTEncoder::encodeInternalInoutMasks(const CoreOutput &io,
                                                   unsigned cycle) {
  unsigned w = std::max(1U, io.width);
  DualBool topActive = makeTrueBool();
  bitwuzla::Term ones = makeConstBits(w, "0").term;
  bitwuzla::Term zeros = ones;
  for (const auto &gv : io.drives) {
    if (!gv.value)
      continue;
    DualBool active = topActive;
    if (gv.guard) {
      collectGuardedMemReads(*gv.guard, cycle, topActive);
      active = bv1ToBool(resizeBv(encodeExprDual(*gv.guard, cycle), 1U, false));
    }
    collectGuardedMemReads(*gv.value, cycle, active);
    TriStateDriver d = encodeTriStateDriver(*gv.value, cycle);
    bitwuzla::Term dv = resizeBv(d.val, w, false).term;
    bitwuzla::Term dm = resizeBv(d.driven, w, false).term;
    if (gv.guard) {
      dm = tm_.mk_term(bitwuzla::Kind::ITE,
                       {active.term, dm, makeConstBits(w, "0").term});
    }
    bitwuzla::Term notDv = tm_.mk_term(bitwuzla::Kind::BV_NOT, {dv});
    ones = tm_.mk_term(bitwuzla::Kind::BV_OR,
                       {ones, tm_.mk_term(bitwuzla::Kind::BV_AND, {dm, dv})});
    zeros =
        tm_.mk_term(bitwuzla::Kind::BV_OR,
                    {zeros, tm_.mk_term(bitwuzla::Kind::BV_AND, {dm, notDv})});
  }
  return {ones, zeros};
}

void SMTEncoder::appendStateEqualityTerms(
    unsigned c1, unsigned c2, std::vector<bitwuzla::Term> &eqsOut) const {
  if (mod_ == nullptr)
    return;
  for (const auto &r : mod_->registers) {
    eqsOut.push_back(
        tm_.mk_term(bitwuzla::Kind::EQUAL,
                    {getSignalTerm(c1, r.name), getSignalTerm(c2, r.name)}));
  }
  for (const auto &m : mod_->memories) {
    eqsOut.push_back(
        tm_.mk_term(bitwuzla::Kind::EQUAL,
                    {getMemoryTerm(c1, m.name), getMemoryTerm(c2, m.name)}));
  }
}

void SMTEncoder::pinSingleMemoryCycle(
    const std::string &memName, unsigned cycle, unsigned addrW,
    const std::unordered_set<std::string> &addrBins,
    const PostEdgePinCtx &ctx) const {
  if (!hasMemory(cycle, memName) || !ctx.dstEnc.hasMemory(cycle, memName))
    return;
  auto &dstTm = ctx.dstEnc.termManager();
  bitwuzla::Term srcArr = getMemoryTerm(cycle, memName);
  bitwuzla::Term dstArr = ctx.dstEnc.getMemoryTerm(cycle, memName);
  auto srcAddrSort = tm_.mk_bv_sort(addrW);
  auto dstAddrSort = dstTm.mk_bv_sort(addrW);
  for (const auto &idxBits : addrBins) {
    bitwuzla::Term sIdx = tm_.mk_bv_value(srcAddrSort, idxBits, 2);
    bitwuzla::Term sSel =
        tm_.mk_term(bitwuzla::Kind::ARRAY_SELECT, {srcArr, sIdx});
    std::string wordBits = ctx.srcSolver.get_value(sSel).value<std::string>(2);
    bitwuzla::Term dIdx = dstTm.mk_bv_value(dstAddrSort, idxBits, 2);
    bitwuzla::Term dSel =
        dstTm.mk_term(bitwuzla::Kind::ARRAY_SELECT, {dstArr, dIdx});
    ctx.dstSolver.assert_formula(
        dstTm.mk_term(bitwuzla::Kind::EQUAL,
                      {dSel, dstTm.mk_bv_value(dSel.sort(), wordBits, 2)}));
  }
}

void SMTEncoder::pinPostEdgeMemories(unsigned badCycle,
                                     bitwuzla::Bitwuzla &srcSolver,
                                     SMTEncoder &dstEnc,
                                     bitwuzla::Bitwuzla &dstSolver,
                                     PostEdgePinState *pinStateOut) const {
  if (mod_ == nullptr)
    return;
  PostEdgePinCtx ctx{srcSolver, dstEnc, dstSolver};
  for (const auto &m : mod_->memories) {
    if (!hasMemory(0U, m.name) || !dstEnc.hasMemory(0U, m.name))
      continue;
    unsigned addrW = getMemoryAddrWidth(m.name);
    std::unordered_set<std::string> addrBins;
    unsigned cap = std::min<unsigned>(m.depth, 4096U);
    addrBins.reserve(cap + 8U);
    for (unsigned idx = 0; idx < cap; ++idx)
      addrBins.insert(uint64ToExactBinary(addrW, idx));
    for (const auto &chk : memAccessChecks_) {
      if (chk.cycle <= badCycle && chk.memName == m.name) {
        std::string rawBits =
            srcSolver.get_value(chk.addr.term).value<std::string>(2);
        addrBins.insert(fitBinaryWidth(rawBits, addrW));
      }
    }
    pinSingleMemoryCycle(m.name, 0U, addrW, addrBins, ctx);
    if (badCycle > 0U)
      pinSingleMemoryCycle(m.name, badCycle, addrW, addrBins, ctx);
    if (pinStateOut != nullptr)
      (*pinStateOut)[m.name] = std::move(addrBins);
  }
}

void SMTEncoder::pinPostEdgeObserver(unsigned badCycle,
                                     bitwuzla::Bitwuzla &srcSolver,
                                     SMTEncoder &dstEnc,
                                     bitwuzla::Bitwuzla &dstSolver,
                                     PostEdgePinState *pinStateOut) const {
  if (mod_ == nullptr)
    return;
  auto &dstTm = dstEnc.termManager();
  const unsigned obsCycle = badCycle + 1U;
  auto pinTerm = [&](const bitwuzla::Term &st, const bitwuzla::Term &dt) {
    std::string bits = srcSolver.get_value(st).value<std::string>(2);
    dstSolver.assert_formula(dstTm.mk_term(
        bitwuzla::Kind::EQUAL, {dt, dstTm.mk_bv_value(dt.sort(), bits, 2)}));
  };
  auto pinSig = [&](unsigned sc, unsigned dc, const std::string &nm) {
    if (hasSignal(sc, nm) && dstEnc.hasSignal(dc, nm))
      pinTerm(getSignalTerm(sc, nm), dstEnc.getSignalTerm(dc, nm));
  };
  for (const auto &p : mod_->ports) {
    if (p.dir == CorePort::Dir::Output)
      continue;
    for (unsigned c = 0; c <= obsCycle; ++c) {
      unsigned sc = std::min(c, badCycle);
      pinSig(sc, c, p.name);
      if (hasInoutExtOe(sc, p.name) && dstEnc.hasInoutExtOe(c, p.name)) {
        pinTerm(getInoutExtOeTerm(sc, p.name),
                dstEnc.getInoutExtOeTerm(c, p.name));
      }
    }
  }
  for (const auto &ext : mod_->externalInstances) {
    for (const auto &kv : ext.outputWires) {
      for (unsigned c = 0; c <= obsCycle; ++c)
        pinSig(std::min(c, badCycle), c, kv.second);
    }
  }
  for (const auto &r : mod_->registers) {
    for (unsigned c = 0; c <= badCycle; ++c)
      pinSig(c, c, r.name);
  }
  pinPostEdgeMemories(badCycle, srcSolver, dstEnc, dstSolver, pinStateOut);
}

bool SMTEncoder::refinePostEdgeMemories(unsigned badCycle,
                                        bitwuzla::Bitwuzla &srcSolver,
                                        SMTEncoder &dstEnc,
                                        bitwuzla::Bitwuzla &dstSolver,
                                        PostEdgePinState &pinState) const {
  if (mod_ == nullptr)
    return false;
  const unsigned obsCycle = badCycle + 1U;
  PostEdgePinState pendingByMem;
  for (const auto &chk : dstEnc.memAccessChecks()) {
    if (chk.cycle != obsCycle || chk.depth <= 4096U)
      continue;
    if (!hasMemory(0U, chk.memName) || !dstEnc.hasMemory(0U, chk.memName))
      continue;
    unsigned addrW = getMemoryAddrWidth(chk.memName);
    std::string rawBits =
        dstSolver.get_value(chk.addr.term).value<std::string>(2);
    std::string idxBits = fitBinaryWidth(rawBits, addrW);
    if (pinState[chk.memName].insert(idxBits).second)
      pendingByMem[chk.memName].insert(std::move(idxBits));
  }
  if (pendingByMem.empty())
    return false;
  PostEdgePinCtx ctx{srcSolver, dstEnc, dstSolver};
  for (const auto &kv : pendingByMem) {
    unsigned addrW = getMemoryAddrWidth(kv.first);
    pinSingleMemoryCycle(kv.first, 0U, addrW, kv.second, ctx);
    if (badCycle > 0U)
      pinSingleMemoryCycle(kv.first, badCycle, addrW, kv.second, ctx);
  }
  return true;
}

bool SMTEncoder::solvePostEdgeObserver(unsigned badCycle,
                                       bitwuzla::Bitwuzla &srcSolver,
                                       SMTEncoder &dstEnc,
                                       bitwuzla::Bitwuzla &dstSolver) const {
  constexpr unsigned kMaxPostEdgeRefineRounds = 64U;
  PostEdgePinState pinState;
  pinPostEdgeObserver(badCycle, srcSolver, dstEnc, dstSolver, &pinState);
  if (dstSolver.check_sat() != bitwuzla::Result::SAT)
    return false;
  for (unsigned round = 0; round <= kMaxPostEdgeRefineRounds; ++round) {
    if (!refinePostEdgeMemories(badCycle, srcSolver, dstEnc, dstSolver,
                                pinState)) {
      return true;
    }
    if (round == kMaxPostEdgeRefineRounds ||
        dstSolver.check_sat() != bitwuzla::Result::SAT) {
      return false;
    }
  }
  return false;
}

DualBool SMTEncoder::getResetActive(unsigned cycle,
                                    const std::string &resetSignal) {
  const std::string &rst =
      resetSignal.empty() ? mod_->config.resetName : resetSignal;
  if (!hasSignal(cycle, rst))
    return makeFalseBool();
  DualTerm sig = resizeBv(signalEnv_[cycle].at(rst), 1U, false);
  bool activeHigh = mod_->config.resetPolarity == ResetPolarity::ActiveHigh;
  DualTerm activeVal = makeConstBits(1U, activeHigh ? "1" : "0");
  return {tm_.mk_term(bitwuzla::Kind::EQUAL, {sig.term, activeVal.term}),
          "(= " + sig.smt2 + " " + activeVal.smt2 + ")"};
}

DualBool SMTEncoder::getResetInactive(unsigned cycle,
                                      const std::string &resetSignal) {
  return makeNotBool(getResetActive(cycle, resetSignal));
}

bitwuzla::Result SMTEncoder::checkTransitionSatisfiable() {
  bitwuzla::Options bOpts;
  bOpts.set(bitwuzla::Option::PRODUCE_MODELS, 1);
  bitwuzla::Bitwuzla solver(tm_, bOpts);
  for (const auto &c : constraints_)
    solver.assert_formula(c);
  return solver.check_sat();
}

std::string SMTEncoder::emitSmtLib2(
    const std::vector<std::string> &extraBoolAssertionsSmt2) const {
  std::ostringstream os;
  os << "; NSX CoreIR SMT-LIB2 Transition System\n";
  if (mod_) {
    os << "; Module: " << mod_->name << " (cycles 0.." << opts_.bound << ")\n";
  }
  os << "(set-logic QF_ABV)\n";
  for (const auto &d : smtDecls_)
    os << d << "\n";
  for (const auto &df : smtDefs_)
    os << df << "\n";
  for (const auto &c : constraintsSmt2_)
    os << "(assert " << c << ")\n";
  for (const auto &extra : extraBoolAssertionsSmt2)
    os << "(assert " << extra << ")\n";
  os << "(check-sat)\n";
  return os.str();
}

bool encodeModuleToSmtLib2(const CoreModule &mod, const SMTUnrollOptions &opts,
                           std::string &smt2Out, std::string &errOut) {
  try {
    bitwuzla::TermManager tm;
    SMTEncoder encoder(tm);
    encoder.unrollModule(mod, opts);
    if (encoder.checkTransitionSatisfiable() != bitwuzla::Result::SAT) {
      errOut = "internal error: unrolled SMT transition system for module '" +
               mod.name + "' is unsatisfiable";
      return false;
    }
    smt2Out = encoder.emitSmtLib2();
    return true;
  } catch (const std::invalid_argument &ex) {
    errOut = ex.what();
    return false;
  } catch (const bitwuzla::Exception &ex) {
    errOut = std::string("Bitwuzla SMT encoding error: ") + ex.what();
    return false;
  }
}

} // namespace nsx::verify
