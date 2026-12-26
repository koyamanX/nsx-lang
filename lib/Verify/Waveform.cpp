// SPDX-License-Identifier: Apache-2.0
#include "nsx/Verify/Waveform.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Version.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace nsx::verify {

using namespace nsx::fe;

namespace {

std::string makeVcdId(size_t index) {
  std::string code;
  size_t cur = index;
  while (true) {
    char ch = static_cast<char>(33U + (cur % 94U));
    code.push_back(ch);
    if (cur < 94U)
      break;
    cur = (cur / 94U) - 1U;
  }
  return code;
}

std::string sanitizeVcdIdent(const std::string &raw) {
  if (raw.empty())
    return "sig";
  std::string out;
  out.reserve(raw.size());
  for (char ch : raw) {
    auto uc = static_cast<unsigned char>(ch);
    if (std::isalnum(uc) != 0 || ch == '_')
      out.push_back(ch);
    else
      out.push_back('_');
  }
  if (std::isdigit(static_cast<unsigned char>(out[0])) != 0)
    out.insert(out.begin(), '_');
  return out;
}

struct VcdChannel {
  std::string id;
  std::string vcdType; // "wire", "reg", "string"
  std::string name;
  std::string rawName;
  std::string targetName;
  std::string sigKind;
  std::string postEdgeValue;
  unsigned width = 1;
  bool isClock = false;
  bool isString = false;
  bool badCycleMemWrite = false;
  std::vector<std::string> cycleValues;
};

struct MemWriteKey {
  std::string memName;
  unsigned writeIndex = 0;

  bool operator<(const MemWriteKey &other) const {
    if (memName != other.memName)
      return memName < other.memName;
    return writeIndex < other.writeIndex;
  }
};

char normalizeVcdScalarBit(char raw) {
  if (raw == '1')
    return '1';
  if (raw == 'x' || raw == 'X')
    return 'x';
  if (raw == 'z' || raw == 'Z')
    return 'z';
  return '0';
}

void emitVcdChangeLine(std::ostringstream &os, const VcdChannel &ch,
                       const std::string &val) {
  if (ch.isString) {
    os << "s" << sanitizeVcdIdent(val) << " " << ch.id << "\n";
  } else if (ch.width == 1U) {
    char bit = val.empty() ? '0' : normalizeVcdScalarBit(val.back());
    os << bit << ch.id << "\n";
  } else {
    os << "b" << (val.empty() ? "0" : val) << " " << ch.id << "\n";
  }
}

bool sameSourceLoc(const SourceLoc &a, const SourceLoc &b) {
  return !a.file.empty() && a.file == b.file && a.line == b.line &&
         a.column == b.column;
}

bool matchesTargetIdentity(const PropertyVerificationResult &prop,
                           const std::string &rawName,
                           const std::string &dispName) {
  if (!prop.rawTargetName.empty())
    return rawName == prop.rawTargetName;
  return dispName == prop.targetName;
}

bool isViolatingMemWritePort(const PropertyVerificationResult &prop,
                             const std::string &rawMemName,
                             const std::string &memTarget, unsigned writeIndex,
                             const CounterexampleMemWrite *badCycleEv) {
  if (badCycleEv == nullptr ||
      !matchesTargetIdentity(prop, rawMemName, memTarget)) {
    return false;
  }
  const int wi = static_cast<int>(writeIndex);
  if (prop.kind == SafetyPropertyKind::MemWriteHazard) {
    if (prop.primaryWriteIndex >= 0 || prop.secondaryWriteIndex >= 0)
      return wi == prop.primaryWriteIndex || wi == prop.secondaryWriteIndex;
    return prop.primaryLoc.line == 0 ||
           sameSourceLoc(badCycleEv->loc, prop.primaryLoc) ||
           (prop.hasSecondaryLoc &&
            sameSourceLoc(badCycleEv->loc, prop.secondaryLoc));
  }
  if (prop.kind == SafetyPropertyKind::MemOutOfBounds) {
    if (prop.primaryWriteIndex >= 0)
      return wi == prop.primaryWriteIndex;
    return prop.primaryLoc.line == 0 ||
           sameSourceLoc(badCycleEv->loc, prop.primaryLoc);
  }
  return false;
}

struct VcdChannelBuilderState {
  size_t nextId = 0;
  std::set<std::string> usedNames;
  std::vector<VcdChannel> channels;

  std::string allocUniqueName(const std::string &base) {
    std::string clean = sanitizeVcdIdent(base);
    if (usedNames.insert(clean).second)
      return clean;
    for (unsigned suffix = 1U;; ++suffix) {
      std::string cand = clean + "_" + std::to_string(suffix);
      if (usedNames.insert(cand).second)
        return cand;
    }
  }
};

void buildSignalVcdChannels(const CounterexampleTrace &cex,
                            VcdChannelBuilderState &st) {
  for (const auto &sig : cex.signals) {
    std::string disp = sig.displayName.empty() ? sig.name : sig.displayName;
    VcdChannel ch;
    ch.id = makeVcdId(st.nextId++);
    ch.vcdType = (sig.kind == "reg" || sig.kind == "fsm") ? "reg" : "wire";
    ch.name = st.allocUniqueName(disp);
    ch.rawName = sig.name;
    ch.targetName = disp;
    ch.sigKind = sig.kind;
    ch.postEdgeValue = sig.postEdgeBinValue;
    ch.width = std::max(1U, sig.width);
    ch.isClock = (sig.kind == "clock");
    ch.cycleValues = sig.cycleBinValues;
    st.channels.push_back(ch);

    if (sig.kind == "fsm" && !sig.fsmStateNames.empty()) {
      VcdChannel stCh;
      stCh.id = makeVcdId(st.nextId++);
      stCh.vcdType = "string";
      stCh.name = st.allocUniqueName(ch.name + "_state");
      stCh.rawName = sig.name;
      stCh.targetName = disp;
      stCh.sigKind = "fsm_state";
      stCh.postEdgeValue = sig.postEdgeFsmState;
      stCh.width = 1U;
      stCh.isString = true;
      stCh.cycleValues = sig.fsmStateNames;
      st.channels.push_back(std::move(stCh));
    }
  }
}

struct MemPortVcdMeta {
  unsigned addrW = 1;
  unsigned dataW = 1;
  std::vector<const CounterexampleMemWrite *> perCycle;
};

void ingestMemWriteEvent(unsigned numCycles, const CounterexampleMemWrite &mw,
                         std::map<MemWriteKey, MemPortVcdMeta> &grouped) {
  MemWriteKey key{mw.memName, mw.writeIndex};
  auto &pm = grouped[key];
  pm.addrW = std::max(1U, mw.addrWidth);
  pm.dataW = std::max(1U, mw.dataWidth);
  if (pm.perCycle.empty())
    pm.perCycle.assign(numCycles, nullptr);
  if (mw.cycle < numCycles && pm.perCycle[mw.cycle] == nullptr)
    pm.perCycle[mw.cycle] = &mw;
}

std::map<MemWriteKey, MemPortVcdMeta>
collectGroupedMemWrites(const PropertyVerificationResult &prop) {
  const auto &cex = prop.cex;
  std::map<MemWriteKey, MemPortVcdMeta> grouped;
  for (const auto &mw : cex.memWrites)
    ingestMemWriteEvent(cex.numCycles, mw, grouped);
  if (prop.kind != SafetyPropertyKind::MemOutOfBounds)
    return grouped;
  for (const auto &mw : cex.attemptedOobWrites) {
    if (!matchesTargetIdentity(prop, mw.memName,
                               formatVerifyDisplayName(mw.memName))) {
      continue;
    }
    if (prop.primaryWriteIndex >= 0 &&
        static_cast<int>(mw.writeIndex) != prop.primaryWriteIndex) {
      continue;
    }
    ingestMemWriteEvent(cex.numCycles, mw, grouped);
  }
  return grouped;
}

void buildMemWriteVcdChannels(const PropertyVerificationResult &prop,
                              VcdChannelBuilderState &st) {
  const auto &cex = prop.cex;
  if (cex.numCycles == 0U)
    return;
  auto grouped = collectGroupedMemWrites(prop);
  if (grouped.empty())
    return;

  for (const auto &kv : grouped) {
    std::string memDisp = formatVerifyDisplayName(kv.first.memName);
    std::string prefix = sanitizeVcdIdent(kv.first.memName) + "_wr" +
                         std::to_string(kv.first.writeIndex);
    VcdChannel weCh;
    weCh.id = makeVcdId(st.nextId++);
    weCh.vcdType = "wire";
    weCh.name = st.allocUniqueName(prefix + "_we");
    weCh.rawName = kv.first.memName;
    weCh.targetName = memDisp;
    weCh.sigKind = "mem_we";

    VcdChannel addrCh;
    addrCh.id = makeVcdId(st.nextId++);
    addrCh.vcdType = "wire";
    addrCh.name = st.allocUniqueName(prefix + "_addr");
    addrCh.rawName = kv.first.memName;
    addrCh.targetName = memDisp;
    addrCh.sigKind = "mem_addr";
    addrCh.width = kv.second.addrW;

    VcdChannel dataCh;
    dataCh.id = makeVcdId(st.nextId++);
    dataCh.vcdType = "wire";
    dataCh.name = st.allocUniqueName(prefix + "_data");
    dataCh.rawName = kv.first.memName;
    dataCh.targetName = memDisp;
    dataCh.sigKind = "mem_data";
    dataCh.width = kv.second.dataW;
    const auto *badEv = (prop.violationCycle < kv.second.perCycle.size())
                            ? kv.second.perCycle[prop.violationCycle]
                            : nullptr;
    dataCh.badCycleMemWrite = isViolatingMemWritePort(
        prop, kv.first.memName, memDisp, kv.first.writeIndex, badEv);

    weCh.cycleValues.reserve(cex.numCycles);
    addrCh.cycleValues.reserve(cex.numCycles);
    dataCh.cycleValues.reserve(cex.numCycles);
    for (unsigned c = 0; c < cex.numCycles; ++c) {
      const auto *ev = kv.second.perCycle[c];
      weCh.cycleValues.emplace_back(ev != nullptr ? "1" : "0");
      addrCh.cycleValues.push_back(
          ev != nullptr ? ev->addrBin : std::string(kv.second.addrW, '0'));
      dataCh.cycleValues.push_back(
          ev != nullptr ? ev->dataBin : std::string(kv.second.dataW, '0'));
    }
    st.channels.push_back(std::move(weCh));
    st.channels.push_back(std::move(addrCh));
    st.channels.push_back(std::move(dataCh));
  }
}

bool isCombinationalViolation(const PropertyVerificationResult &prop) {
  if (prop.kind == SafetyPropertyKind::MultiDriverConflict)
    return true;
  if (prop.kind == SafetyPropertyKind::MemOutOfBounds)
    return prop.description.find("memory write") == std::string::npos;
  return false;
}

std::string postEdgeChannelValue(const PropertyVerificationResult &prop,
                                 const VcdChannel &ch,
                                 const std::string &lastVal) {
  const bool sameTarget =
      matchesTargetIdentity(prop, ch.rawName, ch.targetName);
  if (prop.kind == SafetyPropertyKind::RegWriteConflict &&
      ch.sigKind == "reg" && sameTarget) {
    return std::string(ch.width, 'x');
  }
  if (prop.kind == SafetyPropertyKind::FsmTransitionConflict && sameTarget) {
    if (ch.sigKind == "fsm")
      return std::string(ch.width, 'x');
    if (ch.sigKind == "fsm_state")
      return "X";
  }
  if ((prop.kind == SafetyPropertyKind::MemWriteHazard ||
       prop.kind == SafetyPropertyKind::MemOutOfBounds) &&
      ch.sigKind == "mem_data" && ch.badCycleMemWrite) {
    return std::string(ch.width, 'x');
  }
  if (ch.sigKind == "mem_we")
    return "0";
  if (!ch.postEdgeValue.empty())
    return ch.postEdgeValue;
  return lastVal;
}

unsigned applyConflictXToVcdChannels(const PropertyVerificationResult &prop,
                                     VcdChannelBuilderState &st) {
  const unsigned baseCycles = prop.cex.numCycles;
  const unsigned badCyc = prop.violationCycle;
  if (baseCycles == 0U || badCyc >= baseCycles)
    return baseCycles;

  if (isCombinationalViolation(prop)) {
    if (prop.kind == SafetyPropertyKind::MultiDriverConflict) {
      for (auto &ch : st.channels) {
        if (matchesTargetIdentity(prop, ch.rawName, ch.targetName) &&
            (ch.sigKind == "wire" || ch.sigKind == "output" ||
             ch.sigKind == "inout") &&
            badCyc < ch.cycleValues.size()) {
          ch.cycleValues[badCyc] = std::string(ch.width, 'x');
        }
      }
    } else {
      VcdChannel oobCh;
      oobCh.id = makeVcdId(st.nextId++);
      oobCh.vcdType = "wire";
      oobCh.name =
          st.allocUniqueName(sanitizeVcdIdent(prop.targetName) + "_oob_read");
      oobCh.rawName = prop.rawTargetName;
      oobCh.targetName = prop.targetName;
      oobCh.sigKind = "mem_oob";
      oobCh.width = 1U;
      oobCh.cycleValues.assign(baseCycles, "0");
      oobCh.cycleValues[badCyc] = "x";
      st.channels.push_back(std::move(oobCh));
    }
    return baseCycles;
  }

  for (auto &ch : st.channels) {
    if (ch.isClock)
      continue;
    std::string last = ch.cycleValues.empty() ? std::string(ch.width, '0')
                                              : ch.cycleValues.back();
    ch.cycleValues.push_back(postEdgeChannelValue(prop, ch, last));
  }
  return baseCycles + 1U;
}

void writeVcdDefinitions(std::ostringstream &os,
                         const ModuleVerificationResult &res,
                         const PropertyVerificationResult &prop,
                         const std::vector<VcdChannel> &channels) {
  os << "$date\n   NSX Formal Verification Counterexample\n$end\n"
     << "$version\n   NSX Verify " << nsx::getNsxVersionString() << "\n$end\n"
     << "$comment\n   Module: " << res.moduleName << " | Violated: "
     << prop.reqId << " [" << prop.diagCode << "] at cycle "
     << prop.violationCycle << "\n$end\n"
     << "$timescale 1ns $end\n"
     << "$scope module " << sanitizeVcdIdent(res.moduleName) << " $end\n";
  for (const auto &ch : channels) {
    os << "$var " << ch.vcdType << " " << ch.width << " " << ch.id << " "
       << ch.name;
    if (!ch.isString && ch.width > 1U)
      os << " [" << (ch.width - 1U) << ":0]";
    os << " $end\n";
  }
  os << "$upscope $end\n$enddefinitions $end\n";
}

std::string resolveVcdCycleValue(const VcdChannel &ch, unsigned cycle,
                                 const std::string &clkActive) {
  if (ch.isClock)
    return clkActive;
  if (cycle < ch.cycleValues.size())
    return ch.cycleValues[cycle];
  return "0";
}

void emitVcdHalfCycleFall(std::ostringstream &os, unsigned cycle,
                          const std::string &clkIdle,
                          const std::vector<VcdChannel> &channels,
                          std::vector<std::string> &prevVals) {
  os << "#" << ((cycle * 10U) + 5U) << "\n";
  for (size_t i = 0; i < channels.size(); ++i) {
    if (channels[i].isClock && prevVals[i] != clkIdle) {
      emitVcdChangeLine(os, channels[i], clkIdle);
      prevVals[i] = clkIdle;
    }
  }
}

void writeVcdTimeline(std::ostringstream &os, const CounterexampleTrace &cex,
                      unsigned totalCycles,
                      const std::vector<VcdChannel> &channels) {
  const std::string clkActive = cex.clockRisingEdge ? "1" : "0";
  const std::string clkIdle = cex.clockRisingEdge ? "0" : "1";
  std::vector<std::string> prevVals(channels.size());

  for (unsigned c = 0; c < totalCycles; ++c) {
    os << "#" << (c * 10U) << "\n";
    if (c == 0U)
      os << "$dumpvars\n";
    for (size_t i = 0; i < channels.size(); ++i) {
      std::string val = resolveVcdCycleValue(channels[i], c, clkActive);
      if (c == 0U || val != prevVals[i]) {
        emitVcdChangeLine(os, channels[i], val);
        prevVals[i] = std::move(val);
      }
    }
    if (c == 0U)
      os << "$end\n";
    emitVcdHalfCycleFall(os, c, clkIdle, channels, prevVals);
  }
  os << "#" << (totalCycles * 10U) << "\n";
}

void writeSignalTraceJson(std::ostringstream &os,
                          const CounterexampleSignalTrace &sig) {
  os << "{"
     << "\"name\":\"" << jsonEscape(sig.name) << "\","
     << "\"display_name\":\"" << jsonEscape(sig.displayName) << "\","
     << "\"kind\":\"" << jsonEscape(sig.kind) << "\","
     << "\"width\":" << sig.width << ","
     << "\"values_bin\":";
  writeJsonStrList(os, sig.cycleBinValues);
  os << ",\"values_hex\":";
  writeJsonStrList(os, sig.cycleHexValues);
  if (!sig.fsmStateNames.empty()) {
    os << ",\"state_names\":";
    writeJsonStrList(os, sig.fsmStateNames);
  }
  os << "}";
}

void writeMemWriteJson(std::ostringstream &os,
                       const CounterexampleMemWrite &mw) {
  os << "{"
     << "\"cycle\":" << mw.cycle << ","
     << "\"write_index\":" << mw.writeIndex << ","
     << "\"memory\":\"" << jsonEscape(mw.memName) << "\","
     << "\"addr_width\":" << mw.addrWidth << ","
     << "\"data_width\":" << mw.dataWidth << ","
     << "\"addr_bin\":\"" << jsonEscape(mw.addrBin) << "\","
     << "\"addr_hex\":\"" << jsonEscape(mw.addrHex) << "\","
     << "\"data_bin\":\"" << jsonEscape(mw.dataBin) << "\","
     << "\"data_hex\":\"" << jsonEscape(mw.dataHex) << "\","
     << "\"loc\":";
  writeJsonLoc(os, mw.loc);
  os << "}";
}

void writeViolatedPropertyMetaJson(std::ostringstream &os,
                                   const PropertyVerificationResult &prop) {
  os << "{"
     << "\"kind\":\"" << safetyPropertyKindToString(prop.kind) << "\","
     << "\"req_id\":\"" << jsonEscape(prop.reqId) << "\","
     << "\"code\":\"" << jsonEscape(prop.diagCode) << "\","
     << "\"target\":\"" << jsonEscape(prop.targetName) << "\","
     << "\"description\":\"" << jsonEscape(prop.description) << "\","
     << "\"violation_cycle\":" << prop.violationCycle << ","
     << "\"primary_loc\":";
  writeJsonLoc(os, prop.primaryLoc);
  if (prop.hasSecondaryLoc) {
    os << ",\"secondary_loc\":";
    writeJsonLoc(os, prop.secondaryLoc);
  }
  os << "}";
}

void writeCexPayloadFields(std::ostringstream &os,
                           const CounterexampleTrace &cex) {
  os << "\"num_cycles\":" << cex.numCycles << ","
     << "\"clock\":{\"name\":\"" << jsonEscape(cex.clockName) << "\",\"edge\":\""
     << (cex.clockRisingEdge ? "rising" : "falling") << "\"},"
     << "\"reset\":{\"name\":\"" << jsonEscape(cex.resetName)
     << "\",\"polarity\":\""
     << (cex.resetActiveHigh ? "active-high" : "active-low") << "\"},"
     << "\"signals\":[";
  for (size_t i = 0; i < cex.signals.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeSignalTraceJson(os, cex.signals[i]);
  }
  os << "],\"memory_writes\":[";
  for (size_t i = 0; i < cex.memWrites.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeMemWriteJson(os, cex.memWrites[i]);
  }
  os << "]";
}

} // namespace

bool detectWaveformFormat(const std::string &path, WaveformFormat &fmtOut) {
  size_t dot = path.rfind('.');
  if (dot == std::string::npos || dot == 0U)
    return false;
  std::string ext = path.substr(dot);
  for (char &ch : ext)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (ext == ".vcd") {
    fmtOut = WaveformFormat::Vcd;
    return true;
  }
  if (ext == ".json") {
    fmtOut = WaveformFormat::Json;
    return true;
  }
  return false;
}

const PropertyVerificationResult *
selectShortestViolatedProperty(const ModuleVerificationResult &res) {
  const PropertyVerificationResult *best = nullptr;
  for (const auto &p : res.properties) {
    if (p.status != PropertyStatus::Violated)
      continue;
    if (best == nullptr || p.violationCycle < best->violationCycle)
      best = &p;
  }
  return best;
}

// @req CLI-1.4-003
std::string renderCounterexampleVcd(const ModuleVerificationResult &res) {
  const auto *prop = selectShortestViolatedProperty(res);
  if (prop == nullptr)
    return "";

  VcdChannelBuilderState st;
  buildSignalVcdChannels(prop->cex, st);
  buildMemWriteVcdChannels(*prop, st);
  const unsigned totalCycles = applyConflictXToVcdChannels(*prop, st);

  std::ostringstream os;
  writeVcdDefinitions(os, res, *prop, st.channels);
  writeVcdTimeline(os, prop->cex, totalCycles, st.channels);
  return os.str();
}

// @req CLI-1.4-003
std::string renderCounterexampleJson(const ModuleVerificationResult &res) {
  const auto *shortest = selectShortestViolatedProperty(res);
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(res.moduleName) << "\","
     << "\"overall_status\":\""
     << overallVerifyStatusToString(res.overallStatus) << "\"";

  if (shortest != nullptr) {
    os << ",\"violation_cycle\":" << shortest->violationCycle
       << ",\"violated_property\":";
    writeViolatedPropertyMetaJson(os, *shortest);
    os << ",";
    writeCexPayloadFields(os, shortest->cex);
  }

  os << ",\"violations\":[";
  bool firstV = true;
  for (const auto &p : res.properties) {
    if (p.status != PropertyStatus::Violated)
      continue;
    if (!firstV)
      os << ",";
    firstV = false;
    os << "{\"property\":";
    writeViolatedPropertyMetaJson(os, p);
    os << ",";
    writeCexPayloadFields(os, p.cex);
    os << "}";
  }
  os << "]}\n";
  return os.str();
}

bool renderCounterexampleWaveform(const ModuleVerificationResult &res,
                                  WaveformFormat fmt, std::string &outText,
                                  std::string &errOut) {
  if (selectShortestViolatedProperty(res) == nullptr) {
    errOut = "module has no violated property counterexample to render";
    return false;
  }
  outText = (fmt == WaveformFormat::Vcd) ? renderCounterexampleVcd(res)
                                         : renderCounterexampleJson(res);
  return true;
}

bool removeStaleWaveformFile(const std::string &path, std::string &errOut) {
  if (path.empty() || path == "-")
    return true;
  std::error_code ec;
  std::filesystem::path target(path);
  if (!std::filesystem::exists(target, ec) && !ec)
    return true;
  if (std::filesystem::is_directory(target, ec)) {
    errOut = "cannot overwrite directory '" + path + "' with --wave";
    return false;
  }
  std::filesystem::remove(target, ec);
  if (ec) {
    errOut =
        "failed removing stale --wave file '" + path + "': " + ec.message();
    return false;
  }
  return true;
}

std::string formatVerificationSummaryLine(const char *toolPrefix,
                                          const ModuleVerificationResult &res) {
  std::ostringstream os;
  os << toolPrefix << ": module '" << res.moduleName << "' "
     << overallVerifyStatusToString(res.overallStatus)
     << " (mode=" << (res.proveMode ? "k-induction" : "bmc")
     << ", bound=" << res.bound
     << ", properties=" << res.properties.size() << ")\n";
  return os.str();
}

} // namespace nsx::verify
