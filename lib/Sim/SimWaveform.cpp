// SPDX-License-Identifier: Apache-2.0
#include "nsx/Sim/SimWaveform.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimEngine.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::sim {

using namespace nsx::fe;

namespace {

std::string encodeSimVcdCode(size_t idx) {
  std::string token;
  size_t rem = idx;
  for (;;) {
    token.push_back(static_cast<char>(33U + (rem % 94U)));
    if (rem < 94U)
      break;
    rem = (rem / 94U) - 1U;
  }
  return token;
}

std::string cleanSimVcdToken(const std::string &name) {
  if (name.empty())
    return "sig";
  std::string res;
  res.reserve(name.size());
  for (char ch : name) {
    auto u = static_cast<unsigned char>(ch);
    res.push_back((std::isalnum(u) != 0 || ch == '_') ? ch : '_');
  }
  if (std::isdigit(static_cast<unsigned char>(res.front())) != 0)
    res.insert(res.begin(), '_');
  return res;
}

struct SimVcdTrack {
  std::string code;
  std::string declKind;
  std::string leafIdent;
  std::vector<std::string> scopeSegments;
  unsigned bitWidth = 1;
  bool isClockLine = false;
  bool isStateLabel = false;
  std::vector<std::string> valuesPerStep;
};

struct ScopeTreeNode {
  std::string name;
  std::vector<size_t> trackIndices;
  std::map<std::string, ScopeTreeNode> children;
};

void insertTrackIntoScopeTree(ScopeTreeNode &root, const SimVcdTrack &trk,
                              size_t trackIdx) {
  ScopeTreeNode *cur = &root;
  for (size_t i = 1U; i < trk.scopeSegments.size(); ++i) {
    std::string seg = cleanSimVcdToken(trk.scopeSegments[i]);
    auto &child = cur->children[seg];
    if (child.name.empty())
      child.name = seg;
    cur = &child;
  }
  cur->trackIndices.push_back(trackIdx);
}

void writeScopeTreeVcd(std::ostringstream &os, const ScopeTreeNode &node,
                       const std::vector<SimVcdTrack> &tracks) {
  os << "$scope module " << cleanSimVcdToken(node.name) << " $end\n";
  std::set<std::string> usedInScope;
  for (size_t idx : node.trackIndices) {
    const auto &t = tracks[idx];
    std::string nm = cleanSimVcdToken(t.leafIdent);
    if (!usedInScope.insert(nm).second) {
      for (unsigned s = 1U;; ++s) {
        std::string cand = nm + "_" + std::to_string(s);
        if (usedInScope.insert(cand).second) {
          nm = std::move(cand);
          break;
        }
      }
    }
    os << "$var " << t.declKind << " " << t.bitWidth << " " << t.code << " "
       << nm;
    if (!t.isStateLabel && t.bitWidth > 1U)
      os << " [" << (t.bitWidth - 1U) << ":0]";
    os << " $end\n";
  }
  for (const auto &kv : node.children)
    writeScopeTreeVcd(os, kv.second, tracks);
  os << "$upscope $end\n";
}

void writeSingleVcdTransition(std::ostringstream &os, const SimVcdTrack &trk,
                              const std::string &val) {
  if (trk.isStateLabel) {
    os << "s" << cleanSimVcdToken(val) << " " << trk.code << "\n";
    return;
  }
  if (trk.bitWidth == 1U) {
    char c = val.empty() ? '0' : val.back();
    if (c != '0' && c != '1' && c != 'x' && c != 'z')
      c = 'x';
    os << c << trk.code << "\n";
    return;
  }
  os << "b" << (val.empty() ? "0" : val) << " " << trk.code << "\n";
}

std::vector<SimVcdTrack> buildSimVcdTracks(const SimTraceData &trace) {
  std::vector<SimVcdTrack> tracks;
  size_t nextCode = 0;
  for (const auto &sig : trace.signals) {
    SimVcdTrack trk;
    trk.code = encodeSimVcdCode(nextCode++);
    trk.declKind = (sig.kind == "reg" || sig.kind == "fsm") ? "reg" : "wire";
    trk.leafIdent = sig.localName.empty() ? sig.name : sig.localName;
    trk.scopeSegments = sig.scopePath;
    trk.bitWidth = std::max(1U, sig.width);
    trk.isClockLine = (sig.kind == "clock");
    trk.valuesPerStep = sig.cycleBinValues;
    tracks.push_back(trk);

    if (sig.kind == "fsm" && !sig.cycleStateNames.empty()) {
      SimVcdTrack stTrk;
      stTrk.code = encodeSimVcdCode(nextCode++);
      stTrk.declKind = "string";
      stTrk.leafIdent = trk.leafIdent + "_state";
      stTrk.scopeSegments = sig.scopePath;
      stTrk.bitWidth = 1U;
      stTrk.isStateLabel = true;
      stTrk.valuesPerStep = sig.cycleStateNames;
      tracks.push_back(std::move(stTrk));
    }
  }
  return tracks;
}

bool isUtf8Continuation(unsigned char b) {
  return b >= 0x80U && b <= 0xBFU;
}

bool hasUtf8Continuations(std::string_view s, size_t pos, size_t count) {
  if (pos + count >= s.size())
    return false;
  for (size_t k = 1U; k <= count; ++k) {
    if (!isUtf8Continuation(static_cast<unsigned char>(s[pos + k])))
      return false;
  }
  return true;
}

size_t validUtf8ThreeByteLen(unsigned char b0, std::string_view s, size_t pos) {
  if (!hasUtf8Continuations(s, pos, 2U))
    return 0U;
  auto b1 = static_cast<unsigned char>(s[pos + 1U]);
  if ((b0 == 0xE0U && b1 < 0xA0U) || (b0 == 0xEDU && b1 >= 0xA0U))
    return 0U;
  return 3U;
}

size_t validUtf8FourByteLen(unsigned char b0, std::string_view s, size_t pos) {
  if (!hasUtf8Continuations(s, pos, 3U))
    return 0U;
  auto b1 = static_cast<unsigned char>(s[pos + 1U]);
  if ((b0 == 0xF0U && b1 < 0x90U) || (b0 == 0xF4U && b1 >= 0x90U))
    return 0U;
  return 4U;
}

size_t validUtf8SeqLen(std::string_view s, size_t pos) {
  auto b0 = static_cast<unsigned char>(s[pos]);
  if (b0 < 0x80U)
    return 1U;
  if (b0 >= 0xC2U && b0 <= 0xDFU)
    return hasUtf8Continuations(s, pos, 1U) ? 2U : 0U;
  if (b0 >= 0xE0U && b0 <= 0xEFU)
    return validUtf8ThreeByteLen(b0, s, pos);
  if (b0 >= 0xF0U && b0 <= 0xF4U)
    return validUtf8FourByteLen(b0, s, pos);
  return 0U;
}

void appendUnicodeByteEscape(std::string &out, unsigned char b) {
  static constexpr std::array<char, 16> kHex = {
      '0', '1', '2', '3', '4', '5', '6', '7',
      '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  out += "\\u00";
  out.push_back(kHex[(b >> 4U) & 0xFU]);
  out.push_back(kHex[b & 0xFU]);
}

void appendAsciiJsonChar(std::string &out, unsigned char b) {
  switch (b) {
  case '"':
    out += "\\\"";
    return;
  case '\\':
    out += "\\\\";
    return;
  case '\b':
    out += "\\b";
    return;
  case '\f':
    out += "\\f";
    return;
  case '\n':
    out += "\\n";
    return;
  case '\r':
    out += "\\r";
    return;
  case '\t':
    out += "\\t";
    return;
  default:
    if (b < 0x20U)
      appendUnicodeByteEscape(out, b);
    else
      out.push_back(static_cast<char>(b));
    return;
  }
}

std::string jsonEscapeBytesUtf8Safe(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t pos = 0; pos < s.size();) {
    size_t seqLen = validUtf8SeqLen(s, pos);
    if (seqLen > 1U) {
      out.append(s.substr(pos, seqLen));
      pos += seqLen;
    } else if (seqLen == 1U) {
      appendAsciiJsonChar(out, static_cast<unsigned char>(s[pos]));
      ++pos;
    } else {
      appendUnicodeByteEscape(out, static_cast<unsigned char>(s[pos]));
      ++pos;
    }
  }
  return out;
}

void writeJsonUint64List(std::ostringstream &os,
                         const std::vector<uint64_t> &vals) {
  os << "[";
  for (size_t i = 0; i < vals.size(); ++i) {
    if (i > 0U)
      os << ",";
    os << vals[i];
  }
  os << "]";
}

void writeSampleMapJson(std::ostringstream &os,
                        const std::unordered_map<std::string, Vec4> &samples) {
  std::vector<std::string> keys;
  keys.reserve(samples.size());
  for (const auto &kv : samples)
    keys.push_back(kv.first);
  std::sort(keys.begin(), keys.end());

  os << "{";
  for (size_t i = 0; i < keys.size(); ++i) {
    if (i > 0U)
      os << ",";
    const Vec4 &v = samples.at(keys[i]);
    os << "\"" << jsonEscape(keys[i]) << "\":{"
       << "\"width\":" << v.width() << ","
       << "\"bin\":\"" << v.toBinString() << "\","
       << "\"hex\":\"" << v.toHexString() << "\"";
    auto u = v.toUint64();
    if (u.has_value())
      os << ",\"uint\":" << *u;
    os << "}";
  }
  os << "}";
}

void writeSimEventsJson(std::ostringstream &os,
                        const std::vector<SimEvent> &events) {
  os << "[";
  for (size_t i = 0; i < events.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &ev = events[i];
    os << "{"
       << "\"cycle\":" << ev.cycle << ","
       << "\"kind\":\"" << jsonEscape(ev.kind) << "\"";
    if (!ev.reqId.empty())
      os << ",\"req_id\":\"" << jsonEscape(ev.reqId) << "\"";
    if (!ev.target.empty())
      os << ",\"target\":\"" << jsonEscape(ev.target) << "\"";
    os << ",\"text\":\"" << jsonEscapeBytesUtf8Safe(ev.text) << "\"}";
  }
  os << "]";
}

void writeSimSignalJson(std::ostringstream &os, const SimSignalTrace &sig) {
  os << "{"
     << "\"name\":\"" << jsonEscape(sig.name) << "\","
     << "\"display_name\":\"" << jsonEscape(sig.displayName) << "\","
     << "\"local_name\":\"" << jsonEscape(sig.localName) << "\","
     << "\"scope\":";
  writeJsonStrList(os, sig.scopePath);
  os << ",\"kind\":\"" << jsonEscape(sig.kind) << "\","
     << "\"width\":" << sig.width << ","
     << "\"is_control\":" << (sig.isControl ? "true" : "false");
  if (!sig.controlKind.empty())
    os << ",\"control_kind\":\"" << jsonEscape(sig.controlKind) << "\"";
  if (!sig.fsmEnum.empty()) {
    os << ",\"fsm_enum\":";
    writeJsonStrList(os, sig.fsmEnum);
  }
  os << ",\"values_bin\":";
  writeJsonStrList(os, sig.cycleBinValues);
  os << ",\"values_hex\":";
  writeJsonStrList(os, sig.cycleHexValues);
  if (!sig.cycleStateNames.empty()) {
    os << ",\"state_names\":";
    writeJsonStrList(os, sig.cycleStateNames);
  }
  if (sig.isControl) {
    os << ",\"fired_cycles\":";
    writeJsonUint64List(os, sig.firedCycles);
  }
  os << "}";
}

std::string resolveSimTrackValue(const SimVcdTrack &trk, uint64_t step,
                                 bool syntheticTopClock,
                                 const std::string &clkActive) {
  if (trk.isClockLine && syntheticTopClock)
    return clkActive;
  if (step < trk.valuesPerStep.size())
    return trk.valuesPerStep[step];
  return "0";
}

void emitSimVcdIdleClocks(std::ostringstream &os,
                          const std::vector<SimVcdTrack> &tracks,
                          std::vector<std::string> &prev,
                          const std::string &clkIdle, uint64_t timestamp) {
  os << "#" << timestamp << "\n";
  for (size_t i = 0; i < tracks.size(); ++i) {
    if (tracks[i].isClockLine && prev[i] != clkIdle) {
      writeSingleVcdTransition(os, tracks[i], clkIdle);
      prev[i] = clkIdle;
    }
  }
}

void emitSimVcdTimeline(std::ostringstream &os, const SimTraceData &tr,
                        const std::vector<SimVcdTrack> &tracks) {
  const std::string clkActive = tr.clockRisingEdge ? "1" : "0";
  const std::string clkIdle = tr.clockRisingEdge ? "0" : "1";
  std::vector<std::string> prev(tracks.size());

  for (uint64_t step = 0; step < tr.numCycles; ++step) {
    const bool syntheticTopClock =
        step < tr.syntheticTopClockSteps.size() &&
        tr.syntheticTopClockSteps[step];
    os << "#" << (step * 10ULL) << "\n";
    if (step == 0ULL)
      os << "$dumpvars\n";
    for (size_t i = 0; i < tracks.size(); ++i) {
      std::string val =
          resolveSimTrackValue(tracks[i], step, syntheticTopClock, clkActive);
      if (step == 0ULL || val != prev[i]) {
        writeSingleVcdTransition(os, tracks[i], val);
        prev[i] = std::move(val);
      }
    }
    if (step == 0ULL)
      os << "$end\n";
    if (syntheticTopClock && step + 1ULL < tr.numCycles) {
      emitSimVcdIdleClocks(os, tracks, prev, clkIdle,
                           (step * 10ULL) + 5ULL);
    }
  }
}

} // namespace

bool detectSimWaveFormat(const std::string &path, SimWaveFormat &fmtOut) {
  size_t dot = path.rfind('.');
  if (dot == std::string::npos || dot == 0U)
    return false;
  std::string ext = path.substr(dot);
  for (char &ch : ext)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (ext == ".vcd") {
    fmtOut = SimWaveFormat::Vcd;
    return true;
  }
  if (ext == ".json") {
    fmtOut = SimWaveFormat::Json;
    return true;
  }
  return false;
}

std::string jsonEscapeSimText(std::string_view text) {
  return jsonEscapeBytesUtf8Safe(text);
}

std::string renderSimWaveformVcd(const CoreModule &mod,
                                 const SimRunResult &res) {
  const auto &tr = res.trace;
  auto tracks = buildSimVcdTracks(tr);

  ScopeTreeNode root;
  root.name = mod.name;
  for (size_t i = 0; i < tracks.size(); ++i)
    insertTrackIntoScopeTree(root, tracks[i], i);

  std::ostringstream os;
  os << "$date\n   NSX 4-State Cycle Simulation\n$end\n"
     << "$version\n   NSXSim 1.0\n$end\n"
     << "$comment\n   Module: " << mod.name
     << " | Stop: " << simStopReasonToString(res.stopReason)
     << " | Cycles: " << res.cyclesExecuted << "\n$end\n"
     << "$timescale 1ns $end\n";
  writeScopeTreeVcd(os, root, tracks);
  os << "$enddefinitions $end\n";
  emitSimVcdTimeline(os, tr, tracks);
  return os.str();
}

std::string renderSimWaveformJson(const CoreModule &mod,
                                  const SimRunResult &res) {
  const auto &tr = res.trace;
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(mod.name) << "\","
     << "\"passed\":" << (res.passed() ? "true" : "false") << ","
     << "\"stop_reason\":\"" << simStopReasonToString(res.stopReason) << "\","
     << "\"cycles_executed\":" << res.cyclesExecuted << ","
     << "\"num_samples\":" << tr.numCycles << ","
     << "\"clock\":{\"name\":\"" << jsonEscape(tr.clockName) << "\",\"edge\":\""
     << (tr.clockRisingEdge ? "rising" : "falling") << "\"},"
     << "\"reset\":{\"name\":\"" << jsonEscape(tr.resetName)
     << "\",\"polarity\":\""
     << (tr.resetActiveHigh ? "active-high" : "active-low") << "\"},"
     << "\"stdout\":\"" << jsonEscapeBytesUtf8Safe(res.stdoutText) << "\","
     << "\"warnings\":";
  writeJsonStrList(os, res.warnings);
  os << ",\"errors\":";
  writeJsonStrList(os, res.errors);
  os << ",\"signals\":[";
  for (size_t i = 0; i < tr.signals.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeSimSignalJson(os, tr.signals[i]);
  }
  os << "],\"control_activity\":[";
  for (size_t i = 0; i < tr.cycleControls.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &cc = tr.cycleControls[i];
    os << "{\"cycle\":" << cc.cycle << ",\"active_guards\":"
       << cc.activeGuardCount << ",\"total_guards\":" << cc.totalGuardCount
       << ",\"fired_controls\":";
    writeJsonStrList(os, cc.firedControls);
    os << "}";
  }
  os << "],\"events\":";
  writeSimEventsJson(os, res.events);
  os << "}\n";
  return os.str();
}

std::string renderSimReportJson(const SimRunResult &res) {
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(res.moduleName) << "\","
     << "\"passed\":" << (res.passed() ? "true" : "false") << ","
     << "\"stop_reason\":\"" << simStopReasonToString(res.stopReason) << "\","
     << "\"cycles_executed\":" << res.cyclesExecuted << ","
     << "\"stdout\":\"" << jsonEscapeBytesUtf8Safe(res.stdoutText) << "\","
     << "\"warnings\":";
  writeJsonStrList(os, res.warnings);
  os << ",\"errors\":";
  writeJsonStrList(os, res.errors);
  os << ",\"final_samples\":";
  writeSampleMapJson(os, res.finalSamples);
  os << ",\"scripted_samples\":[";
  for (size_t i = 0; i < res.scriptedSamples.size(); ++i) {
    if (i > 0U)
      os << ",";
    writeSampleMapJson(os, res.scriptedSamples[i]);
  }
  os << "],\"events\":";
  writeSimEventsJson(os, res.events);
  os << "}\n";
  return os.str();
}

bool executeSimSession(const CoreModule &mod, const SimCliInvocation &inv,
                       SimCliOutputs &out, std::string &errOut) {
  if (!mod.externalInstances.empty()) {
    errOut = "cannot simulate module '" + mod.name +
             "' containing external interface instance '" +
             mod.externalInstances.front().instName +
             "' without simulation model";
    return false;
  }
  SimConfig cfg;
  cfg.maxCycles = inv.maxCycles;
  cfg.resetCycles = inv.resetCycles;
  cfg.recordWaveform = !inv.wavePath.empty();
  cfg.enableRuntimeChecks = true;
  cfg.executeSimTasks = true;

  SimEngine engine(mod, cfg);
  if (inv.hasStimulus) {
    if (!engine.runStimulusScript(inv.stimulusText, errOut))
      return false;
    out.result = engine.finalizeResult();
  } else {
    out.result = engine.runAuto();
  }

  if (!inv.wavePath.empty()) {
    out.wavePayload = (inv.waveFmt == SimWaveFormat::Vcd)
                          ? renderSimWaveformVcd(mod, out.result)
                          : renderSimWaveformJson(mod, out.result);
  }
  if (!inv.reportJsonPath.empty())
    out.reportJsonPayload = renderSimReportJson(out.result);
  return true;
}

} // namespace nsx::sim
