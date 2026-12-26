// SPDX-License-Identifier: Apache-2.0
#include "nsx/Sim/SimWaveform.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimEngine.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <string>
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
    os << ",\"text\":\"" << jsonEscape(ev.text) << "\"}";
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

  const std::string clkActive = tr.clockRisingEdge ? "1" : "0";
  const std::string clkIdle = tr.clockRisingEdge ? "0" : "1";
  std::vector<std::string> prev(tracks.size());

  for (uint64_t step = 0; step < tr.numCycles; ++step) {
    os << "#" << (step * 10ULL) << "\n";
    if (step == 0ULL)
      os << "$dumpvars\n";
    for (size_t i = 0; i < tracks.size(); ++i) {
      std::string val = tracks[i].isClockLine
                            ? clkActive
                            : (step < tracks[i].valuesPerStep.size()
                                   ? tracks[i].valuesPerStep[step]
                                   : "0");
      if (step == 0ULL || val != prev[i]) {
        writeSingleVcdTransition(os, tracks[i], val);
        prev[i] = std::move(val);
      }
    }
    if (step == 0ULL)
      os << "$end\n";
    if (step + 1ULL < tr.numCycles) {
      os << "#" << ((step * 10ULL) + 5ULL) << "\n";
      for (size_t i = 0; i < tracks.size(); ++i) {
        if (tracks[i].isClockLine && prev[i] != clkIdle) {
          writeSingleVcdTransition(os, tracks[i], clkIdle);
          prev[i] = clkIdle;
        }
      }
    }
  }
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
     << "\"stdout\":\"" << jsonEscape(res.stdoutText) << "\","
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
     << "\"stdout\":\"" << jsonEscape(res.stdoutText) << "\","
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
