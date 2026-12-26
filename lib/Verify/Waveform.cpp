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
#include <ostream> // IWYU pragma: keep
#include <set>
#include <sstream>
#include <string>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include <system_error>
#include <utility>
#include <vector>

namespace nsx::verify {

using namespace nsx::fe;

std::string makeVcdIdentifierCode(size_t index) {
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

std::string sanitizeVcdIdentifier(const std::string &raw) {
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

namespace {

struct VcdChannel {
  VcdSignalItem item;
  std::string rawName;
  std::string targetName;
  std::string sigKind;
  std::string postEdgeValue;
  bool badCycleMemWrite = false;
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

void emitVcdChangeLine(std::ostream &os, const VcdSignalItem &ch,
                       const std::string &val) {
  if (ch.isString) {
    os << "s" << sanitizeVcdIdentifier(val) << " " << ch.id << "\n";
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
    std::string clean = sanitizeVcdIdentifier(base);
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
    ch.item.id = makeVcdIdentifierCode(st.nextId++);
    ch.item.vcdType =
        (sig.kind == "reg" || sig.kind == "fsm") ? "reg" : "wire";
    ch.item.name = st.allocUniqueName(disp);
    ch.rawName = sig.name;
    ch.targetName = disp;
    ch.sigKind = sig.kind;
    ch.postEdgeValue = sig.postEdgeBinValue;
    ch.item.width = std::max(1U, sig.width);
    ch.item.isClock = (sig.kind == "clock");
    ch.item.cycleValues = sig.cycleBinValues;
    st.channels.push_back(ch);

    if (sig.kind == "fsm" && !sig.fsmStateNames.empty()) {
      VcdChannel stCh;
      stCh.item.id = makeVcdIdentifierCode(st.nextId++);
      stCh.item.vcdType = "string";
      stCh.item.name = st.allocUniqueName(ch.item.name + "_state");
      stCh.rawName = sig.name;
      stCh.targetName = disp;
      stCh.sigKind = "fsm_state";
      stCh.postEdgeValue = sig.postEdgeFsmState;
      stCh.item.width = 1U;
      stCh.item.isString = true;
      stCh.item.cycleValues = sig.fsmStateNames;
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
    std::string prefix = sanitizeVcdIdentifier(kv.first.memName) + "_wr" +
                         std::to_string(kv.first.writeIndex);
    VcdChannel weCh;
    weCh.item.id = makeVcdIdentifierCode(st.nextId++);
    weCh.item.vcdType = "wire";
    weCh.item.name = st.allocUniqueName(prefix + "_we");
    weCh.rawName = kv.first.memName;
    weCh.targetName = memDisp;
    weCh.sigKind = "mem_we";

    VcdChannel addrCh;
    addrCh.item.id = makeVcdIdentifierCode(st.nextId++);
    addrCh.item.vcdType = "wire";
    addrCh.item.name = st.allocUniqueName(prefix + "_addr");
    addrCh.rawName = kv.first.memName;
    addrCh.targetName = memDisp;
    addrCh.sigKind = "mem_addr";
    addrCh.item.width = kv.second.addrW;

    VcdChannel dataCh;
    dataCh.item.id = makeVcdIdentifierCode(st.nextId++);
    dataCh.item.vcdType = "wire";
    dataCh.item.name = st.allocUniqueName(prefix + "_data");
    dataCh.rawName = kv.first.memName;
    dataCh.targetName = memDisp;
    dataCh.sigKind = "mem_data";
    dataCh.item.width = kv.second.dataW;
    const auto *badEv = (prop.violationCycle < kv.second.perCycle.size())
                            ? kv.second.perCycle[prop.violationCycle]
                            : nullptr;
    dataCh.badCycleMemWrite = isViolatingMemWritePort(
        prop, kv.first.memName, memDisp, kv.first.writeIndex, badEv);

    weCh.item.cycleValues.reserve(cex.numCycles);
    addrCh.item.cycleValues.reserve(cex.numCycles);
    dataCh.item.cycleValues.reserve(cex.numCycles);
    for (unsigned c = 0; c < cex.numCycles; ++c) {
      const auto *ev = kv.second.perCycle[c];
      weCh.item.cycleValues.emplace_back(ev != nullptr ? "1" : "0");
      addrCh.item.cycleValues.push_back(
          ev != nullptr ? ev->addrBin : std::string(kv.second.addrW, '0'));
      dataCh.item.cycleValues.push_back(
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
    return std::string(ch.item.width, 'x');
  }
  if (prop.kind == SafetyPropertyKind::FsmTransitionConflict && sameTarget) {
    if (ch.sigKind == "fsm")
      return std::string(ch.item.width, 'x');
    if (ch.sigKind == "fsm_state")
      return "X";
  }
  if ((prop.kind == SafetyPropertyKind::MemWriteHazard ||
       prop.kind == SafetyPropertyKind::MemOutOfBounds) &&
      ch.sigKind == "mem_data" && ch.badCycleMemWrite) {
    return std::string(ch.item.width, 'x');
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
            badCyc < ch.item.cycleValues.size()) {
          ch.item.cycleValues[badCyc] = std::string(ch.item.width, 'x');
        }
      }
    } else {
      VcdChannel oobCh;
      oobCh.item.id = makeVcdIdentifierCode(st.nextId++);
      oobCh.item.vcdType = "wire";
      oobCh.item.name = st.allocUniqueName(
          sanitizeVcdIdentifier(prop.targetName) + "_oob_read");
      oobCh.rawName = prop.rawTargetName;
      oobCh.targetName = prop.targetName;
      oobCh.sigKind = "mem_oob";
      oobCh.item.width = 1U;
      oobCh.item.cycleValues.assign(baseCycles, "0");
      oobCh.item.cycleValues[badCyc] = "x";
      st.channels.push_back(std::move(oobCh));
    }
    return baseCycles;
  }

  for (auto &ch : st.channels) {
    if (ch.item.isClock)
      continue;
    std::string last = ch.item.cycleValues.empty()
                           ? std::string(ch.item.width, '0')
                           : ch.item.cycleValues.back();
    ch.item.cycleValues.push_back(postEdgeChannelValue(prop, ch, last));
  }
  return baseCycles + 1U;
}

void writeVcdDefinitions(std::ostringstream &os,
                         const ModuleVerificationResult &res,
                         const PropertyVerificationResult &prop,
                         const std::vector<VcdSignalItem> &items) {
  os << "$date\n   NSX Formal Verification Counterexample\n$end\n"
     << "$version\n   NSX Verify " << nsx::getNsxVersionString() << "\n$end\n"
     << "$comment\n   Module: " << res.moduleName << " | Violated: "
     << prop.reqId << " [" << prop.diagCode << "] at cycle "
     << prop.violationCycle << "\n$end\n"
     << "$timescale 1ns $end\n"
     << "$scope module " << sanitizeVcdIdentifier(res.moduleName) << " $end\n";
  for (const auto &it : items)
    writeVcdVarDecl(os, it);
  os << "$upscope $end\n$enddefinitions $end\n";
}

std::string resolveVcdCycleValue(const VcdSignalItem &ch, unsigned cycle,
                                 const std::string &clkActive) {
  if (ch.isClock && !ch.sampledClock)
    return clkActive;
  if (cycle < ch.cycleValues.size())
    return ch.cycleValues[cycle];
  if (ch.isClock)
    return clkActive;
  return "0";
}

void emitVcdHalfCycleFall(std::ostream &os, unsigned cycle,
                          const std::string &clkIdle,
                          const std::vector<VcdSignalItem> &channels,
                          std::vector<std::string> &prevVals) {
  os << "#" << ((cycle * 10U) + 5U) << "\n";
  for (size_t i = 0; i < channels.size(); ++i) {
    if (channels[i].isClock && !channels[i].sampledClock &&
        prevVals[i] != clkIdle) {
      emitVcdChangeLine(os, channels[i], clkIdle);
      prevVals[i] = clkIdle;
    }
  }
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
    writeCounterexampleSignalJson(os, cex.signals[i]);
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

void writeVcdVarDecl(std::ostream &os, const VcdSignalItem &item) {
  os << "$var " << item.vcdType << " " << item.width << " " << item.id << " "
     << item.name;
  if (!item.isString && item.width > 1U)
    os << " [" << (item.width - 1U) << ":0]";
  os << " $end\n";
}

void writeVcdValueTimeline(std::ostream &os, bool clockRisingEdge,
                           unsigned totalCycles,
                           const std::vector<VcdSignalItem> &items) {
  const std::string clkActive = clockRisingEdge ? "1" : "0";
  const std::string clkIdle = clockRisingEdge ? "0" : "1";
  std::vector<std::string> prevVals(items.size());

  for (unsigned c = 0; c < totalCycles; ++c) {
    os << "#" << (c * 10U) << "\n";
    if (c == 0U)
      os << "$dumpvars\n";
    for (size_t i = 0; i < items.size(); ++i) {
      std::string val = resolveVcdCycleValue(items[i], c, clkActive);
      if (c == 0U || val != prevVals[i]) {
        emitVcdChangeLine(os, items[i], val);
        prevVals[i] = std::move(val);
      }
    }
    if (c == 0U)
      os << "$end\n";
    emitVcdHalfCycleFall(os, c, clkIdle, items, prevVals);
  }
  os << "#" << (totalCycles * 10U) << "\n";
}

void writeCounterexampleSignalJson(std::ostream &os,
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
  if (!sig.postEdgeBinValue.empty())
    os << ",\"post_edge_bin\":\"" << jsonEscape(sig.postEdgeBinValue) << "\"";
  if (!sig.postEdgeFsmState.empty())
    os << ",\"post_edge_state\":\"" << jsonEscape(sig.postEdgeFsmState) << "\"";
  os << "}";
}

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

  std::vector<VcdSignalItem> items;
  items.reserve(st.channels.size());
  for (auto &ch : st.channels)
    items.push_back(std::move(ch.item));

  std::ostringstream os;
  writeVcdDefinitions(os, res, *prop, items);
  writeVcdValueTimeline(os, prop->cex.clockRisingEdge, totalCycles, items);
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
  if (path.empty() || path == "-" || isDiscardDevicePath(path))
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

namespace {

bool expandFirstSymlinkComponent(const std::filesystem::path &cur,
                                 std::filesystem::path &nextOut) {
  std::filesystem::path acc;
  for (auto it = cur.begin(); it != cur.end(); ++it) {
    if (*it == ".")
      continue;
    if (*it == "..") {
      if (acc.has_relative_path())
        acc = acc.parent_path();
      continue;
    }
    acc /= *it;
    std::error_code symEc;
    auto st = std::filesystem::symlink_status(acc, symEc);
    if (symEc || !std::filesystem::is_symlink(st))
      continue;
    std::filesystem::path target = std::filesystem::read_symlink(acc, symEc);
    if (symEc)
      return false;
    std::filesystem::path base =
        target.is_absolute() ? target : (acc.parent_path() / target);
    for (++it; it != cur.end(); ++it)
      base /= *it;
    nextOut = std::move(base);
    return true;
  }
  return false;
}

std::filesystem::path
pickCanonicalCyclePath(const std::vector<std::filesystem::path> &seen,
                       size_t cycleStart) {
  std::filesystem::path best = seen[cycleStart].lexically_normal();
  for (size_t i = cycleStart + 1U; i < seen.size(); ++i) {
    std::filesystem::path cand = seen[i].lexically_normal();
    if (cand < best)
      best = std::move(cand);
  }
  return best;
}

std::filesystem::path
resolveOutputTargetPath(const std::filesystem::path &raw) {
  constexpr unsigned kMaxSymlinkHops = 40U;
  std::error_code absEc;
  std::filesystem::path cur = std::filesystem::absolute(raw, absEc);
  if (absEc)
    cur = raw;

  std::vector<std::filesystem::path> seen;
  seen.reserve(8U);
  seen.push_back(cur);
  for (unsigned hop = 0; hop < kMaxSymlinkHops; ++hop) {
    std::filesystem::path next;
    if (!expandFirstSymlinkComponent(cur, next))
      break;
    std::error_code nextAbsEc;
    std::filesystem::path absNext = std::filesystem::absolute(next, nextAbsEc);
    cur = nextAbsEc ? next : absNext;
    auto it = std::find(seen.begin(), seen.end(), cur);
    if (it != seen.end()) {
      auto idx = static_cast<size_t>(it - seen.begin());
      return pickCanonicalCyclePath(seen, idx);
    }
    seen.push_back(cur);
  }

  std::filesystem::path norm = cur.lexically_normal();
  std::error_code wcEc;
  std::filesystem::path wc = std::filesystem::weakly_canonical(norm, wcEc);
  return wcEc ? norm : wc.lexically_normal();
}

#ifdef _WIN32
bool isWindowsNulDeviceName(const std::string &raw) {
  std::string tail = raw;
  if (raw.rfind("\\\\.\\", 0) == 0)
    tail = raw.substr(4);
  if (tail.size() != 3U)
    return false;
  return std::tolower(static_cast<unsigned char>(tail[0])) == 'n' &&
         std::tolower(static_cast<unsigned char>(tail[1])) == 'u' &&
         std::tolower(static_cast<unsigned char>(tail[2])) == 'l';
}
#endif

bool areSameFilesystemTarget(const std::string &pathA,
                             const std::string &pathB) {
  if (pathA.empty() || pathB.empty())
    return false;
  if (isDiscardDevicePath(pathA) || isDiscardDevicePath(pathB))
    return false;
#ifndef _WIN32
  struct stat stA {};
  struct stat stB {};
  if (::stat(pathA.c_str(), &stA) == 0 && ::stat(pathB.c_str(), &stB) == 0)
    return stA.st_dev == stB.st_dev && stA.st_ino == stB.st_ino;
#else
  std::error_code eqEc;
  if (std::filesystem::equivalent(pathA, pathB, eqEc) && !eqEc)
    return true;
#endif
  return resolveOutputTargetPath(pathA) == resolveOutputTargetPath(pathB);
}

bool writeClaimsConflict(StdoutClaim a, StdoutClaim b) {
  if (a == StdoutClaim::None || b == StdoutClaim::None)
    return false;
  if (a == StdoutClaim::OnSuccessOnly && b == StdoutClaim::OnErrorOnly)
    return false;
  if (a == StdoutClaim::OnErrorOnly && b == StdoutClaim::OnSuccessOnly)
    return false;
  return true;
}

} // namespace

bool isDiscardDevicePath(const std::string &path) {
  if (path.empty() || path == "-")
    return false;
#ifdef _WIN32
  return isWindowsNulDeviceName(path);
#else
  struct stat stCand {};
  struct stat stNull {};
  if (::stat(path.c_str(), &stCand) == 0 &&
      ::stat("/dev/null", &stNull) == 0) {
    return stCand.st_dev == stNull.st_dev && stCand.st_ino == stNull.st_ino;
  }
  return false;
#endif
}

bool areSameOutputFilePath(const std::string &pathA, const std::string &pathB) {
  if (pathA == "-" || pathB == "-")
    return false;
  return areSameFilesystemTarget(pathA, pathB);
}

OutputDestinationEntry
makeStdoutCapableDestination(std::string label, const std::string &dest,
                             StdoutClaim dashClaim) {
  if (dest == "-")
    return {std::move(label), std::string(), dashClaim, StdoutClaim::None};
  return {std::move(label), dest, StdoutClaim::None,
          dest.empty() ? StdoutClaim::None : dashClaim};
}

bool validateDistinctOutputDestinations(
    const std::vector<OutputDestinationEntry> &entries, std::string &errOut) {
  std::vector<const OutputDestinationEntry *> active;
  active.reserve(entries.size());
  for (const auto &e : entries) {
    if (e.stdoutClaim != StdoutClaim::None || !e.path.empty())
      active.push_back(&e);
  }
  for (size_t i = 0; i < active.size(); ++i) {
    for (size_t j = i + 1U; j < active.size(); ++j) {
      if (writeClaimsConflict(active[i]->stdoutClaim,
                              active[j]->stdoutClaim)) {
        errOut = "conflicting output destination '-' between " +
                 active[i]->label + " and " + active[j]->label +
                 " (cannot both write to stdout)";
        return false;
      }
      if (active[i]->stdoutClaim == StdoutClaim::None &&
          active[j]->stdoutClaim == StdoutClaim::None &&
          writeClaimsConflict(active[i]->fileClaim, active[j]->fileClaim) &&
          areSameFilesystemTarget(active[i]->path, active[j]->path)) {
        errOut = "conflicting output destination '" + active[j]->path +
                 "' between " + active[i]->label + " and " + active[j]->label;
        return false;
      }
    }
  }
  return true;
}

bool validateOutputsDoNotAliasInputs(
    const std::vector<OutputDestinationEntry> &outputs,
    const std::vector<InputSourceEntry> &inputs, std::string &errOut) {
  for (const auto &out : outputs) {
    if (out.stdoutClaim != StdoutClaim::None || out.path.empty())
      continue;
    for (const auto &in : inputs) {
      if (areSameFilesystemTarget(out.path, in.path)) {
        errOut = out.label + " must not overwrite " + in.label + " '" +
                 in.path + "'";
        return false;
      }
    }
  }
  return true;
}

bool validateOutputsDoNotAliasIncludedFiles(
    const std::vector<OutputDestinationEntry> &outputs,
    const std::vector<std::string> &includedFiles,
    const std::string &inputLabel, std::string &errOut) {
  if (includedFiles.empty())
    return true;
  std::vector<InputSourceEntry> entries;
  entries.reserve(includedFiles.size());
  for (const auto &inc : includedFiles)
    entries.push_back({inputLabel, inc});
  return validateOutputsDoNotAliasInputs(outputs, entries, errOut);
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
