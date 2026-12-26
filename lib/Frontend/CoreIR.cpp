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

const char *optLevelToString(OptLevel level) {
  switch (level) {
  case OptLevel::O0:
    return "O0";
  case OptLevel::O1:
    return "O1";
  case OptLevel::O2:
    return "O2";
  }
  return "O2";
}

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
     << "\"opt_level\":\"" << optLevelToString(cfg.optLevel) << "\","
     << "\"debug\":" << boolStr(cfg.debugMode) << ","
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

const std::string &regLogicalName(const CoreReg &r) {
  return r.displayName.empty() ? r.name : r.displayName;
}

void writeDebugInstances(std::ostringstream &os, const CoreModule &mod) {
  os << "[{\"logical_path\":\"" << jsonEscape(mod.name)
     << "\",\"sv_path\":\"" << jsonEscape(mod.name)
     << "\",\"module\":\"" << jsonEscape(mod.name) << "\"}";
  for (const auto &inst : mod.externalInstances) {
    std::string path = mod.name + "." + inst.instName;
    os << ",{\"logical_path\":\"" << jsonEscape(path)
       << "\",\"sv_path\":\"" << jsonEscape(path)
       << "\",\"module\":\"" << jsonEscape(inst.moduleName) << "\",\"loc\":";
    writeJsonLoc(os, inst.loc);
    os << "}";
  }
  os << "]";
}

void writeDebugPorts(std::ostringstream &os,
                     const std::vector<CorePort> &ports) {
  os << "[";
  for (size_t i = 0; i < ports.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &p = ports[i];
    os << "{\"name\":\"" << jsonEscape(p.name)
       << "\",\"sv_name\":\"" << jsonEscape(p.name)
       << "\",\"dir\":\"" << portDirStr(p.dir)
       << "\",\"width\":" << p.width
       << ",\"implicit\":" << boolStr(p.isImplicit)
       << ",\"role\":\"" << jsonEscape(p.role) << "\",\"loc\":";
    writeJsonLoc(os, p.loc);
    os << "}";
  }
  os << "]";
}

void writeDebugWires(std::ostringstream &os,
                     const std::vector<CoreWire> &wires,
                     const CompileConfig &cfg) {
  os << "[";
  for (size_t i = 0; i < wires.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &w = wires[i];
    const bool preserved = isWireSymbolPreservedInSv(cfg, w.name);
    os << "{\"name\":\"" << jsonEscape(w.name) << "\",\"sv_name\":";
    if (preserved)
      os << "\"" << jsonEscape(w.name) << "\"";
    else
      os << "null";
    os << ",\"emitted\":" << boolStr(preserved)
       << ",\"width\":" << w.width << ",\"loc\":";
    writeJsonLoc(os, w.loc);
    os << "}";
  }
  os << "]";
}

void writeDebugRegisters(std::ostringstream &os,
                         const std::vector<CoreReg> &regs) {
  os << "[";
  for (size_t i = 0; i < regs.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &r = regs[i];
    os << "{\"name\":\"" << jsonEscape(regLogicalName(r))
       << "\",\"ir_name\":\"" << jsonEscape(r.name)
       << "\",\"sv_name\":\"" << jsonEscape(r.name)
       << "\",\"width\":" << r.width
       << ",\"is_fsm_state\":" << boolStr(r.isFsmState)
       << ",\"fsm_states\":";
    writeJsonStrList(os, r.fsmStateNames);
    os << ",\"loc\":";
    writeJsonLoc(os, r.loc);
    os << "}";
  }
  os << "]";
}

void writeDebugMemories(std::ostringstream &os,
                        const std::vector<CoreMem> &memories) {
  os << "[";
  for (size_t i = 0; i < memories.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &m = memories[i];
    os << "{\"name\":\"" << jsonEscape(m.name)
       << "\",\"sv_name\":\"" << jsonEscape(m.name)
       << "\",\"depth\":" << m.depth
       << ",\"width\":" << m.width << ",\"loc\":";
    writeJsonLoc(os, m.loc);
    os << "}";
  }
  os << "]";
}

void writeDebugFsmStates(std::ostringstream &os,
                         const std::vector<CoreReg> &regs) {
  os << "[";
  bool first = true;
  for (const auto &r : regs) {
    if (!r.isFsmState)
      continue;
    if (!first)
      os << ",";
    first = false;
    os << "{\"name\":\"" << jsonEscape(regLogicalName(r))
       << "\",\"sv_name\":\"" << jsonEscape(r.name)
       << "\",\"width\":" << r.width << ",\"states\":";
    writeJsonStrList(os, r.fsmStateNames);
    os << ",\"loc\":";
    writeJsonLoc(os, r.loc);
    os << "}";
  }
  os << "]";
}

struct DebugSignalEntry {
  const char *kind;
  const std::string &logicalName;
  const std::string *svName;
  bool emitted;
  unsigned width;
  const SourceLoc &loc;
};

void appendDebugSignalEntry(std::ostringstream &os, bool &first,
                            const DebugSignalEntry &entry) {
  if (!first)
    os << ",";
  first = false;
  os << "{\"kind\":\"" << entry.kind
     << "\",\"logical_name\":\"" << jsonEscape(entry.logicalName)
     << "\",\"sv_name\":";
  if (entry.svName != nullptr)
    os << "\"" << jsonEscape(*entry.svName) << "\"";
  else
    os << "null";
  os << ",\"emitted\":" << boolStr(entry.emitted)
     << ",\"width\":" << entry.width << ",\"loc\":";
  writeJsonLoc(os, entry.loc);
  os << "}";
}

void writeDebugSignals(std::ostringstream &os, const CoreModule &mod) {
  os << "[";
  bool first = true;
  for (const auto &p : mod.ports) {
    appendDebugSignalEntry(
        os, first, {"port", p.name, &p.name, true, p.width, p.loc});
  }
  for (const auto &w : mod.wires) {
    const bool preserved = isWireSymbolPreservedInSv(mod.config, w.name);
    appendDebugSignalEntry(os, first,
                           {"wire", w.name, preserved ? &w.name : nullptr,
                            preserved, w.width, w.loc});
  }
  for (const auto &r : mod.registers) {
    const char *kind = r.isFsmState ? "state_enum" : "reg";
    appendDebugSignalEntry(
        os, first, {kind, regLogicalName(r), &r.name, true, r.width, r.loc});
  }
  for (const auto &m : mod.memories) {
    appendDebugSignalEntry(
        os, first, {"mem", m.name, &m.name, true, m.width, m.loc});
  }
  os << "]";
}

} // namespace

bool isWireSymbolPreservedInSv(const CompileConfig &cfg,
                               const std::string &wireName) {
  const bool preserveMode =
      cfg.debugMode || cfg.optLevel == OptLevel::O0 ||
      (cfg.compatMode == CompatMode::Nsl && cfg.target == CompileTarget::Sim);
  return preserveMode && !wireName.empty() &&
         wireName.find("__") == std::string::npos;
}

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

std::string coreModuleToDebugMapJson(const CoreModule &mod) {
  std::ostringstream os;
  os << "{\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(mod.name) << "\","
     << "\"opt_level\":\"" << optLevelToString(mod.config.optLevel) << "\","
     << "\"debug\":" << boolStr(mod.config.debugMode) << ","
     << "\"instances\":";
  writeDebugInstances(os, mod);
  os << ",\"ports\":";
  writeDebugPorts(os, mod.ports);
  os << ",\"wires\":";
  writeDebugWires(os, mod.wires, mod.config);
  os << ",\"registers\":";
  writeDebugRegisters(os, mod.registers);
  os << ",\"memories\":";
  writeDebugMemories(os, mod.memories);
  os << ",\"fsm_states\":";
  writeDebugFsmStates(os, mod.registers);
  os << ",\"signals\":";
  writeDebugSignals(os, mod);
  os << "}\n";
  return os.str();
}

} // namespace nsx::fe
