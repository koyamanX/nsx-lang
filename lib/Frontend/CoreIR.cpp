// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/CoreIR.h"

#include <sstream>

namespace nsx::fe {

namespace {

std::string clockEdgeStr(ClockEdge e) {
  return e == ClockEdge::Rising ? "rising" : "falling";
}

std::string resetPolarityStr(ResetPolarity p) {
  return p == ResetPolarity::ActiveHigh ? "active-high" : "active-low";
}

std::string resetModeStr(ResetMode m) {
  return m == ResetMode::Async ? "async" : "sync";
}

std::string compileTargetStr(CompileTarget t) {
  return t == CompileTarget::Synth ? "synth" : "sim";
}

std::string opKindStr(CoreExpr::Kind k) {
  switch (k) {
  case CoreExpr::Kind::Const: return "const";
  case CoreExpr::Kind::Input: return "input";
  case CoreExpr::Kind::Wire: return "wire";
  case CoreExpr::Kind::Reg: return "reg";
  case CoreExpr::Kind::Resize: return "resize";
  case CoreExpr::Kind::Slice: return "slice";
  case CoreExpr::Kind::BitSelect: return "bit_sel";
  case CoreExpr::Kind::Concat: return "concat";
  case CoreExpr::Kind::Add: return "add";
  case CoreExpr::Kind::Sub: return "sub";
  case CoreExpr::Kind::Mul: return "mul";
  case CoreExpr::Kind::And: return "and";
  case CoreExpr::Kind::Or: return "or";
  case CoreExpr::Kind::Xor: return "xor";
  case CoreExpr::Kind::Not: return "not";
  case CoreExpr::Kind::Shl: return "shl";
  case CoreExpr::Kind::Shr: return "shr";
  case CoreExpr::Kind::Cmp: return "cmp";
  case CoreExpr::Kind::Reduce: return "reduce";
  case CoreExpr::Kind::Mux: return "mux";
  case CoreExpr::Kind::MemRead: return "mem_read";
  case CoreExpr::Kind::Resolve: return "resolve";
  }
  return "const";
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

void writeExpr(std::ostringstream &os, const CoreExpr &e) {
  os << "{\"op\":\"" << opKindStr(e.kind) << "\",\"width\":" << e.width
     << ",\"loc\":";
  writeLoc(os, e.loc);
  os << ",\"req_ids\":";
  writeStrList(os, e.reqIds);

  switch (e.kind) {
  case CoreExpr::Kind::Const:
    os << ",\"hex_val\":\"" << jsonEscape(e.hexVal) << "\""
       << ",\"z_mask_hex\":\"" << jsonEscape(e.zMaskHex) << "\""
       << ",\"has_z\":" << (e.hasZ ? "true" : "false")
       << ",\"x_mask_hex\":\"" << jsonEscape(e.xMaskHex) << "\""
       << ",\"has_x\":" << (e.hasX ? "true" : "false");
    break;
  case CoreExpr::Kind::Input:
  case CoreExpr::Kind::Wire:
  case CoreExpr::Kind::Reg:
    os << ",\"name\":\"" << jsonEscape(e.name) << "\"";
    break;
  case CoreExpr::Kind::Resize:
    os << ",\"signed\":" << (e.isSigned ? "true" : "false")
       << ",\"arg\":";
    writeExpr(os, *e.args[0]);
    break;
  case CoreExpr::Kind::Slice:
    os << ",\"msb\":" << e.msbIdx << ",\"lsb\":" << e.lsbIdx << ",\"arg\":";
    writeExpr(os, *e.args[0]);
    break;
  case CoreExpr::Kind::Cmp:
    os << ",\"pred\":\"" << jsonEscape(e.opAttr) << "\",\"args\":[";
    writeExpr(os, *e.args[0]);
    os << ",";
    writeExpr(os, *e.args[1]);
    os << "]";
    break;
  case CoreExpr::Kind::Reduce:
    os << ",\"kind\":\"" << jsonEscape(e.opAttr) << "\",\"arg\":";
    writeExpr(os, *e.args[0]);
    break;
  case CoreExpr::Kind::Mux:
    os << ",\"cond\":";
    writeExpr(os, *e.args[0]);
    os << ",\"true_val\":";
    writeExpr(os, *e.args[1]);
    os << ",\"false_val\":";
    writeExpr(os, *e.args[2]);
    break;
  case CoreExpr::Kind::MemRead:
    os << ",\"name\":\"" << jsonEscape(e.name) << "\",\"addr\":";
    writeExpr(os, *e.args[0]);
    break;
  case CoreExpr::Kind::Resolve:
    os << ",\"args\":[";
    for (size_t i = 0; i < e.args.size(); ++i) {
      if (i > 0)
        os << ",";
      writeExpr(os, *e.args[i]);
    }
    os << "]";
    break;
  default:
    if (e.args.size() == 1) {
      os << ",\"arg\":";
      writeExpr(os, *e.args[0]);
    } else {
      os << ",\"args\":[";
      for (size_t i = 0; i < e.args.size(); ++i) {
        if (i > 0)
          os << ",";
        writeExpr(os, *e.args[i]);
      }
      os << "]";
    }
    break;
  }
  os << "}";
}

void writeGuardedList(std::ostringstream &os,
                      const std::vector<CoreGuardedValue> &list) {
  os << "[";
  for (size_t i = 0; i < list.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "{\"guard\":";
    writeExpr(os, *list[i].guard);
    os << ",\"value\":";
    writeExpr(os, *list[i].value);
    os << ",\"loc\":";
    writeLoc(os, list[i].loc);
    os << "}";
  }
  os << "]";
}

} // namespace

std::string coreModuleToJson(const CoreModule &mod) {
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(mod.name) << "\","
     << "\"interface\":" << (mod.isInterface ? "true" : "false") << ","
     << "\"is_simulation\":" << (mod.isSimulation ? "true" : "false") << ","
     << "\"config\":{"
     << "\"clock_edge\":\"" << clockEdgeStr(mod.config.clockEdge) << "\","
     << "\"reset_polarity\":\"" << resetPolarityStr(mod.config.resetPolarity)
     << "\","
     << "\"reset_mode\":\"" << resetModeStr(mod.config.resetMode) << "\","
     << "\"target\":\"" << compileTargetStr(mod.config.target) << "\","
     << "\"clock_name\":\"" << jsonEscape(mod.config.clockName) << "\","
     << "\"reset_name\":\"" << jsonEscape(mod.config.resetName) << "\""
     << "},";

  os << "\"ports\":[";
  for (size_t i = 0; i < mod.ports.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &p = mod.ports[i];
    const char *dirStr = (p.dir == CorePort::Dir::Input)
                             ? "input"
                             : (p.dir == CorePort::Dir::Output ? "output"
                                                               : "inout");
    os << "{\"name\":\"" << jsonEscape(p.name) << "\",\"dir\":\"" << dirStr
       << "\",\"width\":" << p.width
       << ",\"implicit\":" << (p.isImplicit ? "true" : "false")
       << ",\"role\":\"" << jsonEscape(p.role) << "\"}";
  }
  os << "],";

  os << "\"wires\":[";
  for (size_t i = 0; i < mod.wires.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &w = mod.wires[i];
    os << "{\"name\":\"" << jsonEscape(w.name) << "\",\"width\":" << w.width
       << ",\"drives\":";
    writeGuardedList(os, w.drives);
    os << ",\"req_ids\":";
    writeStrList(os, w.reqIds);
    os << "}";
  }
  os << "],";

  os << "\"registers\":[";
  for (size_t i = 0; i < mod.registers.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &r = mod.registers[i];
    os << "{\"name\":\"" << jsonEscape(r.name) << "\",\"width\":" << r.width
       << ",\"has_init\":" << (r.hasInit ? "true" : "false")
       << ",\"init_hex\":\"" << jsonEscape(r.initHexVal) << "\""
       << ",\"init_z_mask_hex\":\"" << jsonEscape(r.initZMaskHex) << "\""
       << ",\"init_has_z\":" << (r.initHasZ ? "true" : "false")
       << ",\"clock_signal\":\""
       << jsonEscape(r.clockSignal.empty() ? mod.config.clockName : r.clockSignal)
       << "\",\"reset_signal\":\""
       << jsonEscape(r.resetSignal.empty() ? mod.config.resetName : r.resetSignal)
       << "\",\"has_reset\":" << (r.hasReset ? "true" : "false")
       << ",\"writes\":";
    writeGuardedList(os, r.writes);
    os << ",\"req_ids\":";
    writeStrList(os, r.reqIds);
    os << "}";
  }
  os << "],";

  os << "\"memories\":[";
  for (size_t i = 0; i < mod.memories.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &m = mod.memories[i];
    os << "{\"name\":\"" << jsonEscape(m.name) << "\",\"depth\":" << m.depth
       << ",\"width\":" << m.width
       << ",\"has_init\":" << (m.hasInit ? "true" : "false")
       << ",\"clock_signal\":\""
       << jsonEscape(m.clockSignal.empty() ? mod.config.clockName : m.clockSignal)
       << "\",\"reset_signal\":\""
       << jsonEscape(m.resetSignal.empty() ? mod.config.resetName : m.resetSignal)
       << "\",\"has_reset\":" << (m.hasReset ? "true" : "false")
       << ",\"init_hex\":";
    writeStrList(os, m.initHexVals);
    os << ",\"init_z_mask_hex\":";
    writeStrList(os, m.initZMaskHexVals);
    os << ",\"init_has_z\":[";
    for (size_t k = 0; k < m.initHasZVals.size(); ++k) {
      if (k > 0)
        os << ",";
      os << (m.initHasZVals[k] ? "true" : "false");
    }
    os << "],\"writes\":[";
    for (size_t k = 0; k < m.writes.size(); ++k) {
      if (k > 0)
        os << ",";
      os << "{\"guard\":";
      writeExpr(os, *m.writes[k].guard);
      os << ",\"addr\":";
      writeExpr(os, *m.writes[k].addr);
      os << ",\"data\":";
      writeExpr(os, *m.writes[k].data);
      os << ",\"loc\":";
      writeLoc(os, m.writes[k].loc);
      os << "}";
    }
    os << "],\"req_ids\":";
    writeStrList(os, m.reqIds);
    os << "}";
  }
  os << "],";

  os << "\"outputs\":[";
  for (size_t i = 0; i < mod.outputs.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &o = mod.outputs[i];
    os << "{\"name\":\"" << jsonEscape(o.name) << "\",\"width\":" << o.width
       << ",\"drives\":";
    writeGuardedList(os, o.drives);
    os << ",\"req_ids\":";
    writeStrList(os, o.reqIds);
    os << "}";
  }
  os << "],";

  os << "\"inouts\":[";
  for (size_t i = 0; i < mod.inouts.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &io = mod.inouts[i];
    os << "{\"name\":\"" << jsonEscape(io.name) << "\",\"width\":" << io.width
       << ",\"drives\":";
    writeGuardedList(os, io.drives);
    os << ",\"req_ids\":";
    writeStrList(os, io.reqIds);
    os << "}";
  }
  os << "],";

  os << "\"has_external_instances\":"
     << (mod.externalInstances.empty() ? "false" : "true") << ",";

  if (!mod.simTasks.empty()) {
    os << "\"sim_tasks\":[";
    for (size_t i = 0; i < mod.simTasks.size(); ++i) {
      if (i > 0)
        os << ",";
      const auto &st = mod.simTasks[i];
      os << "{\"kind\":\"" << jsonEscape(st.kind) << "\""
         << ",\"has_format\":" << (st.hasFormat ? "true" : "false")
         << ",\"format\":\"" << jsonEscape(st.formatStr) << "\""
         << ",\"guard\":";
      writeExpr(os, *st.guard);
      os << ",\"args\":[";
      for (size_t k = 0; k < st.args.size(); ++k) {
        if (k > 0)
          os << ",";
        writeExpr(os, *st.args[k]);
      }
      os << "],\"loc\":";
      writeLoc(os, st.loc);
      os << ",\"req_ids\":";
      writeStrList(os, st.reqIds);
      os << "}";
    }
    os << "],";
  }

  os << "\"requirements\":";
  writeStrList(os, mod.requirements);
  os << "}\n";
  return os.str();
}

} // namespace nsx::fe
