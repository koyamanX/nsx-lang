// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/CoreIR.h"

#include "nsx/Frontend/Diagnostic.h"

#include <cstddef>
#include <memory>
#include <ostream> // IWYU pragma: keep
#include <sstream>
#include <string>
#include <vector>

namespace nsx::fe {

namespace {

const char *boolStr(bool v) { return v ? "true" : "false"; }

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

const char *portDirStr(CorePort::Dir dir) {
  switch (dir) {
  case CorePort::Dir::Input:
    return "input";
  case CorePort::Dir::Output:
    return "output";
  case CorePort::Dir::Inout:
    return "inout";
  }
  return "inout";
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

void writeExpr(std::ostringstream &os, const CoreExpr &e);

void writeExprList(std::ostringstream &os,
                   const std::vector<std::shared_ptr<CoreExpr>> &exprs) {
  os << "[";
  for (size_t i = 0; i < exprs.size(); ++i) {
    if (i > 0)
      os << ",";
    writeExpr(os, *exprs[i]);
  }
  os << "]";
}

void writeExpr(std::ostringstream &os, const CoreExpr &e) {
  os << "{\"op\":\"" << opKindStr(e.kind) << "\",\"width\":" << e.width
     << ",\"loc\":";
  writeJsonLoc(os, e.loc);
  os << ",\"req_ids\":";
  writeJsonStrList(os, e.reqIds);

  switch (e.kind) {
  case CoreExpr::Kind::Const:
    os << ",\"hex_val\":\"" << jsonEscape(e.hexVal) << "\""
       << ",\"z_mask_hex\":\"" << jsonEscape(e.zMaskHex) << "\""
       << ",\"has_z\":" << boolStr(e.hasZ)
       << ",\"x_mask_hex\":\"" << jsonEscape(e.xMaskHex) << "\""
       << ",\"has_x\":" << boolStr(e.hasX);
    break;
  case CoreExpr::Kind::Input:
  case CoreExpr::Kind::Wire:
  case CoreExpr::Kind::Reg:
    os << ",\"name\":\"" << jsonEscape(e.name) << "\"";
    break;
  case CoreExpr::Kind::Resize:
    os << ",\"signed\":" << boolStr(e.isSigned)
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
    os << ",\"args\":";
    writeExprList(os, e.args);
    break;
  default:
    if (e.args.size() == 1) {
      os << ",\"arg\":";
      writeExpr(os, *e.args[0]);
    } else {
      os << ",\"args\":";
      writeExprList(os, e.args);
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
    writeJsonLoc(os, list[i].loc);
    os << "}";
  }
  os << "]";
}

void writeConfig(std::ostringstream &os, const CompileConfig &cfg) {
  os << "{"
     << "\"clock_edge\":\"" << clockEdgeStr(cfg.clockEdge) << "\","
     << "\"reset_polarity\":\"" << resetPolarityStr(cfg.resetPolarity) << "\","
     << "\"reset_mode\":\"" << resetModeStr(cfg.resetMode) << "\","
     << "\"target\":\"" << compileTargetStr(cfg.target) << "\","
     << "\"clock_name\":\"" << jsonEscape(cfg.clockName) << "\","
     << "\"reset_name\":\"" << jsonEscape(cfg.resetName) << "\""
     << "}";
}

void writePorts(std::ostringstream &os, const std::vector<CorePort> &ports) {
  os << "[";
  for (size_t i = 0; i < ports.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &p = ports[i];
    os << "{\"name\":\"" << jsonEscape(p.name)
       << "\",\"dir\":\"" << portDirStr(p.dir)
       << "\",\"width\":" << p.width
       << ",\"implicit\":" << boolStr(p.isImplicit)
       << ",\"role\":\"" << jsonEscape(p.role) << "\"}";
  }
  os << "]";
}

void writeWires(std::ostringstream &os, const std::vector<CoreWire> &wires) {
  os << "[";
  for (size_t i = 0; i < wires.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &w = wires[i];
    os << "{\"name\":\"" << jsonEscape(w.name) << "\",\"width\":" << w.width
       << ",\"drives\":";
    writeGuardedList(os, w.drives);
    os << ",\"req_ids\":";
    writeJsonStrList(os, w.reqIds);
    os << "}";
  }
  os << "]";
}

void writeRegister(std::ostringstream &os, const CoreReg &r,
                   const CompileConfig &cfg) {
  const std::string &clk =
      r.clockSignal.empty() ? cfg.clockName : r.clockSignal;
  const std::string &rst =
      r.resetSignal.empty() ? cfg.resetName : r.resetSignal;
  os << "{\"name\":\"" << jsonEscape(r.name) << "\",\"width\":" << r.width
     << ",\"has_init\":" << boolStr(r.hasInit)
     << ",\"init_hex\":\"" << jsonEscape(r.initHexVal) << "\""
     << ",\"init_z_mask_hex\":\"" << jsonEscape(r.initZMaskHex) << "\""
     << ",\"init_has_z\":" << boolStr(r.initHasZ)
     << ",\"clock_signal\":\"" << jsonEscape(clk)
     << "\",\"reset_signal\":\"" << jsonEscape(rst)
     << "\",\"has_reset\":" << boolStr(r.hasReset)
     << ",\"writes\":";
  writeGuardedList(os, r.writes);
  os << ",\"req_ids\":";
  writeJsonStrList(os, r.reqIds);
  os << "}";
}

void writeRegisters(std::ostringstream &os,
                    const std::vector<CoreReg> &registers,
                    const CompileConfig &cfg) {
  os << "[";
  for (size_t i = 0; i < registers.size(); ++i) {
    if (i > 0)
      os << ",";
    writeRegister(os, registers[i], cfg);
  }
  os << "]";
}

void writeBoolList(std::ostringstream &os, const std::vector<bool> &vals) {
  os << "[";
  for (size_t i = 0; i < vals.size(); ++i) {
    if (i > 0)
      os << ",";
    os << boolStr(vals[i]);
  }
  os << "]";
}

void writeMemWrites(std::ostringstream &os,
                    const std::vector<CoreMemWrite> &writes) {
  os << "[";
  for (size_t i = 0; i < writes.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "{\"guard\":";
    writeExpr(os, *writes[i].guard);
    os << ",\"addr\":";
    writeExpr(os, *writes[i].addr);
    os << ",\"data\":";
    writeExpr(os, *writes[i].data);
    os << ",\"loc\":";
    writeJsonLoc(os, writes[i].loc);
    os << "}";
  }
  os << "]";
}

void writeMemory(std::ostringstream &os, const CoreMem &m,
                 const CompileConfig &cfg) {
  const std::string &clk =
      m.clockSignal.empty() ? cfg.clockName : m.clockSignal;
  const std::string &rst =
      m.resetSignal.empty() ? cfg.resetName : m.resetSignal;
  os << "{\"name\":\"" << jsonEscape(m.name) << "\",\"depth\":" << m.depth
     << ",\"width\":" << m.width
     << ",\"has_init\":" << boolStr(m.hasInit)
     << ",\"clock_signal\":\"" << jsonEscape(clk)
     << "\",\"reset_signal\":\"" << jsonEscape(rst)
     << "\",\"has_reset\":" << boolStr(m.hasReset)
     << ",\"init_hex\":";
  writeJsonStrList(os, m.initHexVals);
  os << ",\"init_z_mask_hex\":";
  writeJsonStrList(os, m.initZMaskHexVals);
  os << ",\"init_has_z\":";
  writeBoolList(os, m.initHasZVals);
  os << ",\"writes\":";
  writeMemWrites(os, m.writes);
  os << ",\"req_ids\":";
  writeJsonStrList(os, m.reqIds);
  os << "}";
}

void writeMemories(std::ostringstream &os,
                   const std::vector<CoreMem> &memories,
                   const CompileConfig &cfg) {
  os << "[";
  for (size_t i = 0; i < memories.size(); ++i) {
    if (i > 0)
      os << ",";
    writeMemory(os, memories[i], cfg);
  }
  os << "]";
}

void writeOutputs(std::ostringstream &os,
                  const std::vector<CoreOutput> &outputs) {
  os << "[";
  for (size_t i = 0; i < outputs.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &o = outputs[i];
    os << "{\"name\":\"" << jsonEscape(o.name) << "\",\"width\":" << o.width
       << ",\"drives\":";
    writeGuardedList(os, o.drives);
    os << ",\"req_ids\":";
    writeJsonStrList(os, o.reqIds);
    os << "}";
  }
  os << "]";
}

void writeSimTask(std::ostringstream &os, const CoreSimTask &st,
                  const CompileConfig &cfg) {
  const std::string &clk =
      st.clockSignal.empty() ? cfg.clockName : st.clockSignal;
  os << "{\"kind\":\"" << jsonEscape(st.kind) << "\""
     << ",\"has_format\":" << boolStr(st.hasFormat)
     << ",\"format\":\"" << jsonEscape(st.formatStr) << "\""
     << ",\"clock_signal\":\"" << jsonEscape(clk) << "\""
     << ",\"guard\":";
  writeExpr(os, *st.guard);
  os << ",\"args\":";
  writeExprList(os, st.args);
  os << ",\"loc\":";
  writeJsonLoc(os, st.loc);
  os << ",\"req_ids\":";
  writeJsonStrList(os, st.reqIds);
  os << "}";
}

void writeSimTasks(std::ostringstream &os,
                   const std::vector<CoreSimTask> &simTasks,
                   const CompileConfig &cfg) {
  os << "[";
  for (size_t i = 0; i < simTasks.size(); ++i) {
    if (i > 0)
      os << ",";
    writeSimTask(os, simTasks[i], cfg);
  }
  os << "]";
}

} // namespace

void writeJsonLoc(std::ostream &os, const SourceLoc &loc) {
  os << "{\"file\":\"" << jsonEscape(loc.file) << "\",\"line\":" << loc.line
     << ",\"column\":" << loc.column << "}";
}

void writeJsonStrList(std::ostream &os, const std::vector<std::string> &v) {
  os << "[";
  for (size_t i = 0; i < v.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "\"" << jsonEscape(v[i]) << "\"";
  }
  os << "]";
}

std::string coreModuleToJson(const CoreModule &mod) {
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(mod.name) << "\","
     << "\"interface\":" << boolStr(mod.isInterface) << ","
     << "\"is_simulation\":" << boolStr(mod.isSimulation) << ","
     << "\"config\":";
  writeConfig(os, mod.config);

  os << ",\"ports\":";
  writePorts(os, mod.ports);

  os << ",\"wires\":";
  writeWires(os, mod.wires);

  os << ",\"registers\":";
  writeRegisters(os, mod.registers, mod.config);

  os << ",\"memories\":";
  writeMemories(os, mod.memories, mod.config);

  os << ",\"outputs\":";
  writeOutputs(os, mod.outputs);

  os << ",\"inouts\":";
  writeOutputs(os, mod.inouts);

  os << ",\"has_external_instances\":"
     << boolStr(!mod.externalInstances.empty()) << ",";

  if (!mod.simTasks.empty()) {
    os << "\"sim_tasks\":";
    writeSimTasks(os, mod.simTasks, mod.config);
    os << ",";
  }

  os << "\"requirements\":";
  writeJsonStrList(os, mod.requirements);
  os << "}\n";
  return os.str();
}

std::string coreProgramToJson(const CoreProgram &prog) {
  std::ostringstream os;
  os << "{\"schema_version\":\"1.0\",\"modules\":[";
  for (size_t i = 0; i < prog.modules.size(); ++i) {
    if (i > 0)
      os << ",";
    std::string modJson = coreModuleToJson(prog.modules[i]);
    if (!modJson.empty() && modJson.back() == '\n')
      modJson.pop_back();
    os << modJson;
  }
  os << "]}\n";
  return os.str();
}

} // namespace nsx::fe
