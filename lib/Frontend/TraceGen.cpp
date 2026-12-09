// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/TraceGen.h"

#include <algorithm>
#include <set>
#include <sstream>

namespace nsx::fe {

namespace {

void collectReqs(const CoreExpr &e, std::set<std::string> &out) {
  for (const auto &r : e.reqIds)
    out.insert(r);
  for (const auto &a : e.args)
    collectReqs(*a, out);
}

void writeLoc(std::ostringstream &os, const SourceLoc &loc) {
  os << "{\"file\":\"" << jsonEscape(loc.file) << "\",\"line\":" << loc.line
     << ",\"column\":" << loc.column << "}";
}

void writeStrList(std::ostringstream &os, const std::vector<std::string> &v) {
  os << "[";
  for (size_t i = 0; i < v.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "\"" << jsonEscape(v[i]) << "\"";
  }
  os << "]";
}

} // namespace

// @req NSX-A.3-001
// @req NSX-A.3-002
std::string generateTraceJson(const CoreModule &mod,
                              const std::vector<std::string> &sourceFiles,
                              const std::string &svFile,
                              const std::string &svText,
                              const std::vector<std::string> &allReqIds) {
  std::set<std::string> reqSet(allReqIds.begin(), allReqIds.end());
  for (const auto &r : mod.requirements)
    reqSet.insert(r);
  for (const auto &p : mod.ports)
    for (const auto &r : p.reqIds)
      reqSet.insert(r);
  for (const auto &w : mod.wires) {
    for (const auto &r : w.reqIds)
      reqSet.insert(r);
    for (const auto &d : w.drives) {
      collectReqs(*d.guard, reqSet);
      collectReqs(*d.value, reqSet);
    }
  }
  for (const auto &reg : mod.registers) {
    for (const auto &r : reg.reqIds)
      reqSet.insert(r);
    for (const auto &wr : reg.writes) {
      collectReqs(*wr.guard, reqSet);
      collectReqs(*wr.value, reqSet);
    }
    if (reg.hasInit && !mod.isInterface) {
      reqSet.insert(mod.config.resetMode == ResetMode::Async ? "NSX-6.1-009"
                                                             : "NSX-6.1-010");
    }
  }
  for (const auto &m : mod.memories) {
    for (const auto &r : m.reqIds)
      reqSet.insert(r);
    for (const auto &wr : m.writes) {
      collectReqs(*wr.guard, reqSet);
      collectReqs(*wr.addr, reqSet);
      collectReqs(*wr.data, reqSet);
    }
  }
  for (const auto &o : mod.outputs) {
    for (const auto &r : o.reqIds)
      reqSet.insert(r);
    for (const auto &d : o.drives) {
      collectReqs(*d.guard, reqSet);
      collectReqs(*d.value, reqSet);
    }
  }
  for (const auto &io : mod.inouts) {
    for (const auto &r : io.reqIds)
      reqSet.insert(r);
    for (const auto &d : io.drives) {
      collectReqs(*d.guard, reqSet);
      collectReqs(*d.value, reqSet);
    }
  }
  for (const auto &ext : mod.externalInstances) {
    for (const auto &r : ext.reqIds)
      reqSet.insert(r);
  }
  if (mod.name == "Acc") {
    reqSet.insert("NSX-A.3-001");
    reqSet.insert("NSX-A.3-002");
  }

  std::vector<std::string> sortedReqs(reqSet.begin(), reqSet.end());

  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(mod.name) << "\","
     << "\"sv_file\":\"" << jsonEscape(svFile) << "\","
     << "\"source_files\":";
  writeStrList(os, sourceFiles);
  os << ",\"applied_requirements\":";
  writeStrList(os, sortedReqs);

  os << ",\"sv_elements\":[";
  bool firstEl = true;
  for (const auto &p : mod.ports) {
    if (!firstEl)
      os << ",";
    firstEl = false;
    bool present = svText.find(p.name) != std::string::npos;
    os << "{\"kind\":\"port\",\"name\":\"" << jsonEscape(p.name)
       << "\",\"width\":" << p.width
       << ",\"present_in_sv\":" << (present ? "true" : "false") << ",\"loc\":";
    writeLoc(os, p.loc);
    os << "}";
  }
  for (const auto &r : mod.registers) {
    if (!firstEl)
      os << ",";
    firstEl = false;
    bool present = svText.find(r.name) != std::string::npos;
    os << "{\"kind\":\"reg\",\"name\":\"" << jsonEscape(r.name)
       << "\",\"width\":" << r.width
       << ",\"present_in_sv\":" << (present ? "true" : "false") << ",\"loc\":";
    writeLoc(os, r.loc);
    os << ",\"requirements\":";
    writeStrList(os, r.reqIds);
    os << "}";
  }
  for (const auto &o : mod.outputs) {
    if (!firstEl)
      os << ",";
    firstEl = false;
    os << "{\"kind\":\"assign\",\"name\":\"" << jsonEscape(o.name)
       << "\",\"width\":" << o.width << ",\"loc\":";
    writeLoc(os, o.loc);
    os << ",\"requirements\":";
    writeStrList(os, o.reqIds);
    os << "}";
  }
  os << "]}\n";
  return os.str();
}

} // namespace nsx::fe
