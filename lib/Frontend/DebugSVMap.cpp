// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/DebugSVGen.h"

#include "DebugSVInternal.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include <algorithm>
#include <cstddef>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe {

namespace {

using namespace debug_sv_detail;

const char *jsonBool(bool v) { return v ? "true" : "false"; }

const char *portDirToJson(StructuredPort::Dir dir) {
  switch (dir) {
  case StructuredPort::Dir::Input:
    return "input";
  case StructuredPort::Dir::Output:
    return "output";
  case StructuredPort::Dir::Inout:
    return "inout";
  }
  return "inout";
}

bool shouldPreserveDebugSvSignals(const CompileConfig &cfg) {
  return cfg.debugMode || (cfg.optLevel == OptLevel::O0) ||
         (cfg.compatMode == CompatMode::Nsl &&
          cfg.target == CompileTarget::Sim);
}

std::string fsmLogicalDisplayName(const std::string &rawName) {
  if (rawName.empty() || rawName == "__fsm_0")
    return "FSM";
  return rawName;
}

SourceLoc lookupLocOrFallback(
    const std::unordered_map<std::string, SourceLoc> &map,
    const std::string &key, const SourceLoc &fallback) {
  auto it = map.find(key);
  if (it != map.end() && it->second.line > 0)
    return it->second;
  return fallback;
}

struct ModuleDebugBundle {
  const StructuredModule *mod = nullptr;
  ResolvedModulePlan plan;
  SeqLoweringBundle seqBundle;
  std::vector<InoutHelperDrive> inoutHelpers;
  std::unordered_map<std::string, SourceLoc> locByLogical;
  std::unordered_map<std::string, SourceLoc> extraLocBySv;
  std::unordered_map<std::string, StructuredFsmDef> fsmDefsByName;
  std::unordered_set<std::string> funcSelfEnables;
  std::unordered_set<std::string> procEnables;
  std::unordered_set<std::string> procControlWireSvs;
  std::unordered_set<std::string> seqHelperSvs;
};

struct InstanceVisitRecord {
  std::string name;
  std::string svName;
  std::string logicalPath;
  std::string svPath;
  std::string targetModule;
  std::string baseModule;
  bool isExternal = false;
  SourceLoc loc;
  const ModuleDebugBundle *bundle = nullptr;
};

void populateControlPortLocs(const StructuredModule &mod,
                             ModuleDebugBundle &bundle) {
  for (const auto &cp : mod.controlPorts) {
    bundle.locByLogical[cp.name] = cp.loc;
    if (cp.kind == StructuredControlPort::Kind::FuncSelf)
      bundle.funcSelfEnables.insert(cp.name);
    else if (cp.kind == StructuredControlPort::Kind::ProcName)
      bundle.procEnables.insert(cp.name);

    for (const auto &fp : cp.params) {
      const SourceLoc fpLoc = (fp.loc.line > 0) ? fp.loc : cp.loc;
      if (bundle.locByLogical.count(fp.name) == 0)
        bundle.locByLogical[fp.name] = fpLoc;
      bundle.locByLogical[defaultDebugSVControlParamName(cp.name, fp.name)] =
          fpLoc;
    }
    if (cp.returnWidth > 0U || !cp.returnPortName.empty()) {
      std::string retName =
          defaultDebugSVControlReturnName(cp.name, cp.returnPortName);
      if (bundle.locByLogical.count(retName) == 0)
        bundle.locByLogical[retName] = cp.loc;
    }
  }
}

void populateDeclaredSymbolLocs(const StructuredModule &mod,
                                ModuleDebugBundle &bundle) {
  for (const auto &p : mod.ports)
    bundle.locByLogical[p.name] = p.loc;
  for (const auto &s : mod.signals)
    bundle.locByLogical[s.name] = s.loc;
  populateControlPortLocs(mod, bundle);
  for (const auto &fsm : mod.fsmStates)
    bundle.fsmDefsByName[fsm.name] = fsm;
  for (const auto &inst : mod.instances) {
    const std::string instKey = effectiveInstanceKey(inst);
    bundle.locByLogical[instKey] = inst.loc;
    for (const auto &ip : inst.ports) {
      const SourceLoc ipLoc = (ip.loc.line > 0) ? ip.loc : inst.loc;
      bundle.locByLogical[joinTwoParts(instKey, ".", ip.name)] = ipLoc;
    }
  }
}

void populateExtraHelperMeta(const StructuredModule &mod,
                             const BehaviorEmitEnv &env,
                             ModuleDebugBundle &bundle) {
  for (const auto &[pName, pPlan] : env.seqBundle.procs) {
    const SourceLoc pLoc =
        lookupLocOrFallback(bundle.locByLogical, pName, mod.loc);
    bundle.procControlWireSvs.insert(pPlan.startWireSv);
    bundle.procControlWireSvs.insert(pPlan.finishWireSv);
    bundle.extraLocBySv[pPlan.startWireSv] = pLoc;
    bundle.extraLocBySv[pPlan.finishWireSv] = pLoc;
  }
  for (const auto &sw : env.seqBundle.combWires) {
    bundle.seqHelperSvs.insert(sw.svIdent);
    bundle.extraLocBySv[sw.svIdent] = (sw.loc.line > 0) ? sw.loc : mod.loc;
  }
  for (const auto &ff : env.seqBundle.seqFFs) {
    bundle.seqHelperSvs.insert(ff.svIdent);
    bundle.extraLocBySv[ff.svIdent] = (ff.loc.line > 0) ? ff.loc : mod.loc;
  }
  for (const auto &ioh : env.inoutHelpers) {
    const SourceLoc ioLoc = (ioh.loc.line > 0) ? ioh.loc : mod.loc;
    bundle.extraLocBySv[ioh.oeWireSv] = ioLoc;
    bundle.extraLocBySv[ioh.outWireSv] = ioLoc;
  }
}

ModuleDebugBundle buildModuleDebugBundle(const StructuredModule &mod,
                                         const StructRegistry &structs,
                                         const ChildPortMap &portMap,
                                         const DebugSVOptions &opts) {
  ModuleDebugBundle bundle;
  bundle.mod = &mod;
  bundle.plan = buildModulePlan(mod, structs, &portMap);
  populateDeclaredSymbolLocs(mod, bundle);
  if (mod.isExternal)
    return bundle;

  std::unordered_set<std::string> usedIdents = bundle.plan.usedIdents;
  BehaviorEmitEnv env{mod, bundle.plan, structs, opts, {}, {}, {}, {}, {},
                      {},  {},          {},      {},   {}, {}, {}, {}};
  prepareBehaviorEmitEnv(usedIdents, env);
  populateExtraHelperMeta(mod, env, bundle);
  bundle.seqBundle = std::move(env.seqBundle);
  bundle.inoutHelpers = std::move(env.inoutHelpers);
  return bundle;
}

const StructuredModule *selectTopStructuredModule(const StructuredProgram &prog,
                                                  const CoreModule *flatCore) {
  if (prog.modules.empty())
    return nullptr;
  std::string wanted = prog.topModule;
  if (wanted.empty() && flatCore != nullptr)
    wanted = flatCore->name;
  if (!wanted.empty()) {
    for (const auto &m : prog.modules) {
      if (effectiveModuleName(m) == wanted || m.baseModuleName == wanted)
        return &m;
    }
  }
  for (const auto &m : prog.modules) {
    if (m.isTop)
      return &m;
  }
  return &prog.modules.back();
}

const EmittedStructRecord *findStructRecordBySvType(
    const StructRegistry &structs, std::string_view svTypeName) {
  if (svTypeName.empty())
    return nullptr;
  auto it = structs.byTypeName.find(std::string(svTypeName));
  if (it == structs.byTypeName.end())
    return nullptr;
  return &structs.orderedDefs[it->second];
}

void writeStructFieldsJson(std::ostringstream &os,
                           const StructuredStructDef &def, bool includeType) {
  auto members = sortedMembersMsbToLsb(def);
  os << "[";
  for (size_t i = 0; i < members.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &m = members[i];
    const unsigned w = std::max(1U, m.width);
    os << "{\"name\":\"" << jsonEscape(m.name) << "\",\"msb\":" << m.msb
       << ",\"lsb\":" << m.lsb << ",\"width\":" << w;
    if (includeType) {
      os << ",\"type\":\""
         << jsonEscape(formatPackedLogicType("logic", false, w))
         << "\",\"loc\":";
      writeJsonLoc(os, m.loc);
    }
    os << "}";
  }
  os << "]";
}

void writeDebugStructsSection(std::ostringstream &os,
                              const StructRegistry &structs) {
  os << "[";
  for (size_t i = 0; i < structs.orderedDefs.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &rec = structs.orderedDefs[i];
    os << "{\"name\":\"" << jsonEscape(rec.def.name) << "\",\"sv_name\":\""
       << jsonEscape(rec.svTypeName)
       << "\",\"total_width\":" << std::max(1U, rec.def.totalWidth)
       << ",\"fields\":";
    writeStructFieldsJson(os, rec.def, true);
    os << ",\"members\":";
    writeStructFieldsJson(os, rec.def, false);
    os << ",\"loc\":";
    writeJsonLoc(os, rec.def.loc);
    os << "}";
  }
  os << "]";
}

void collectInstancesRecursive(
    const ModuleDebugBundle &cur, const std::string &parentLogical,
    const std::string &parentSv,
    const std::unordered_map<std::string, ModuleDebugBundle> &bundles,
    std::unordered_set<std::string> &activeStack,
    std::vector<InstanceVisitRecord> &visits) {
  if (cur.mod == nullptr || cur.mod->isExternal)
    return;
  for (const auto &inst : cur.mod->instances) {
    const std::string instKey = effectiveInstanceKey(inst);
    auto svIt = cur.plan.symbols.instanceNames.find(instKey);
    const std::string instSv = (svIt != cur.plan.symbols.instanceNames.end())
                                   ? svIt->second
                                   : defaultDebugSVInstanceName(inst);
    const std::string targetMod = effectiveInstanceTarget(inst);
    const std::string baseMod =
        inst.declareName.empty() ? targetMod : inst.declareName;
    auto bIt = bundles.find(targetMod);
    const ModuleDebugBundle *childBundle =
        (bIt != bundles.end()) ? &bIt->second : nullptr;

    InstanceVisitRecord rec;
    rec.name = instKey;
    rec.svName = instSv;
    rec.logicalPath = joinTwoParts(parentLogical, ".", instKey);
    rec.svPath = joinTwoParts(parentSv, ".", instSv);
    rec.targetModule = targetMod;
    rec.baseModule = baseMod;
    rec.isExternal =
        inst.isExternal || (childBundle != nullptr && childBundle->mod != nullptr &&
                            childBundle->mod->isExternal);
    rec.loc = inst.loc;
    rec.bundle = childBundle;
    const std::string nextLogical = rec.logicalPath;
    const std::string nextSv = rec.svPath;
    visits.push_back(std::move(rec));

    if (!inst.isExternal && childBundle != nullptr &&
        childBundle->mod != nullptr && !childBundle->mod->isExternal &&
        activeStack.insert(targetMod).second) {
      collectInstancesRecursive(*childBundle, nextLogical, nextSv, bundles,
                                activeStack, visits);
      activeStack.erase(targetMod);
    }
  }
}

void writeDebugInstancesSection(
    std::ostringstream &os, const std::vector<InstanceVisitRecord> &visits) {
  os << "[";
  for (size_t i = 0; i < visits.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &v = visits[i];
    os << "{\"name\":\"" << jsonEscape(v.name) << "\",\"sv_name\":\""
       << jsonEscape(v.svName) << "\",\"logical_path\":\""
       << jsonEscape(v.logicalPath) << "\",\"sv_path\":\""
       << jsonEscape(v.svPath) << "\",\"module\":\""
       << jsonEscape(v.targetModule) << "\",\"base_module\":\""
       << jsonEscape(v.baseModule)
       << "\",\"is_external\":" << jsonBool(v.isExternal) << ",\"loc\":";
    writeJsonLoc(os, v.loc);
    os << "}";
  }
  os << "]";
}

void writeTopPortsSection(std::ostringstream &os,
                          const ModuleDebugBundle &top) {
  const SourceLoc fallback =
      (top.mod->declareLoc.line > 0) ? top.mod->declareLoc : top.mod->loc;
  os << "[";
  for (size_t i = 0; i < top.plan.ports.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &p = top.plan.ports[i];
    os << "{\"name\":\"" << jsonEscape(p.logicalName) << "\",\"sv_name\":\""
       << jsonEscape(p.svIdent) << "\",\"dir\":\"" << portDirToJson(p.dir)
       << "\",\"width\":" << p.width << ",\"implicit\":" << jsonBool(p.isImplicit)
       << ",\"role\":\"" << jsonEscape(p.role) << "\",\"loc\":";
    writeJsonLoc(os,
                 lookupLocOrFallback(top.locByLogical, p.logicalName, fallback));
    os << "}";
  }
  os << "]";
}

void writeTopWiresSection(std::ostringstream &os, const ModuleDebugBundle &top,
                          const CoreModule *flatCore,
                          const CompileConfig &cfg) {
  os << "[";
  bool first = true;
  std::unordered_set<std::string> seen;
  for (const auto &s : top.plan.signals) {
    if (s.kind != StructuredSignal::Kind::Wire &&
        s.kind != StructuredSignal::Kind::Variable) {
      continue;
    }
    if (top.funcSelfEnables.count(s.logicalName) > 0)
      continue;
    seen.insert(s.logicalName);
    const bool emitted = isWireSymbolPreservedInSv(cfg, s.logicalName);
    if (!first)
      os << ",";
    first = false;
    os << "{\"name\":\"" << jsonEscape(s.logicalName) << "\",\"sv_name\":";
    if (emitted)
      os << "\"" << jsonEscape(s.svIdent) << "\"";
    else
      os << "null";
    os << ",\"emitted\":" << jsonBool(emitted) << ",\"width\":" << s.width
       << ",\"loc\":";
    writeJsonLoc(
        os, lookupLocOrFallback(top.locByLogical, s.logicalName, top.mod->loc));
    os << "}";
  }
  if (flatCore != nullptr) {
    for (const auto &w : flatCore->wires) {
      if (w.name.find("__") == std::string::npos || !seen.insert(w.name).second)
        continue;
      if (!first)
        os << ",";
      first = false;
      os << "{\"name\":\"" << jsonEscape(w.name)
         << "\",\"sv_name\":null,\"emitted\":false,\"width\":" << w.width
         << ",\"loc\":";
      writeJsonLoc(os, w.loc);
      os << "}";
    }
  }
  os << "]";
}

void writeTopRegistersSection(std::ostringstream &os,
                              const ModuleDebugBundle &top) {
  os << "[";
  bool first = true;
  for (const auto &s : top.plan.signals) {
    if (s.kind != StructuredSignal::Kind::Reg &&
        s.kind != StructuredSignal::Kind::StructReg) {
      continue;
    }
    if (!first)
      os << ",";
    first = false;
    os << "{\"name\":\"" << jsonEscape(s.logicalName) << "\",\"ir_name\":\""
       << jsonEscape(s.logicalName) << "\",\"sv_name\":\""
       << jsonEscape(s.svIdent) << "\",\"width\":" << s.width
       << ",\"is_fsm_state\":false,\"fsm_states\":[],\"loc\":";
    writeJsonLoc(
        os, lookupLocOrFallback(top.locByLogical, s.logicalName, top.mod->loc));
    os << "}";
  }
  for (const auto &fsm : top.plan.fsms) {
    auto fit = top.fsmDefsByName.find(fsm.fsmName);
    const std::vector<std::string> emptyStates;
    const auto &states =
        (fit != top.fsmDefsByName.end()) ? fit->second.states : emptyStates;
    const SourceLoc loc =
        (fit != top.fsmDefsByName.end()) ? fit->second.loc : top.mod->loc;
    const std::string disp = fsmLogicalDisplayName(fsm.fsmName);
    const std::string irName =
        fsm.fsmName.empty() ? fsm.stateVarIdent : fsm.fsmName;
    if (!first)
      os << ",";
    first = false;
    os << "{\"name\":\"" << jsonEscape(disp) << "\",\"ir_name\":\""
       << jsonEscape(irName) << "\",\"sv_name\":\""
       << jsonEscape(fsm.stateVarIdent) << "\",\"width\":" << fsm.encodingWidth
       << ",\"is_fsm_state\":true,\"fsm_states\":";
    writeJsonStrList(os, states);
    os << ",\"loc\":";
    writeJsonLoc(os, loc);
    os << "}";
  }
  os << "]";
}

void writeTopMemoriesSection(std::ostringstream &os,
                             const ModuleDebugBundle &top) {
  os << "[";
  bool first = true;
  for (const auto &s : top.plan.signals) {
    if (s.kind != StructuredSignal::Kind::Mem)
      continue;
    if (!first)
      os << ",";
    first = false;
    os << "{\"name\":\"" << jsonEscape(s.logicalName) << "\",\"sv_name\":\""
       << jsonEscape(s.svIdent) << "\",\"depth\":" << std::max(1U, s.depth)
       << ",\"width\":" << s.width << ",\"loc\":";
    writeJsonLoc(
        os, lookupLocOrFallback(top.locByLogical, s.logicalName, top.mod->loc));
    os << "}";
  }
  os << "]";
}

void writeFsmEncodingMapJson(std::ostringstream &os,
                             const std::vector<std::string> &states) {
  os << "{";
  for (size_t i = 0; i < states.size(); ++i) {
    if (i > 0U)
      os << ",";
    os << "\"" << jsonEscape(states[i]) << "\":" << i;
  }
  os << "}";
}

void writeTopFsmStatesSection(std::ostringstream &os,
                              const ModuleDebugBundle &top) {
  os << "[";
  for (size_t i = 0; i < top.plan.fsms.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &fsm = top.plan.fsms[i];
    auto fit = top.fsmDefsByName.find(fsm.fsmName);
    const std::vector<std::string> emptyStates;
    const auto &states =
        (fit != top.fsmDefsByName.end()) ? fit->second.states : emptyStates;
    const SourceLoc loc =
        (fit != top.fsmDefsByName.end()) ? fit->second.loc : top.mod->loc;
    os << "{\"name\":\"" << jsonEscape(fsmLogicalDisplayName(fsm.fsmName))
       << "\",\"sv_name\":\"" << jsonEscape(fsm.stateVarIdent)
       << "\",\"enum_type\":\"" << jsonEscape(fsm.enumTypeIdent)
       << "\",\"width\":" << fsm.encodingWidth << ",\"states\":";
    writeJsonStrList(os, states);
    os << ",\"state_encoding\":";
    writeFsmEncodingMapJson(os, states);
    os << ",\"loc\":";
    writeJsonLoc(os, loc);
    os << "}";
  }
  os << "]";
}

struct SignalIdentityJson {
  const char *kind = "wire";
  std::string_view logicalName;
  std::string logicalPath;
  std::string_view instancePath;
  const std::string *svName = nullptr;
  std::string svPath;
  unsigned width = 1;
  bool emitted = true;
};

void writeSignalCommonPrefix(std::ostringstream &os, bool &first,
                             const SignalIdentityJson &id) {
  if (!first)
    os << ",";
  first = false;
  os << "{\"kind\":\"" << id.kind << "\",\"logical_name\":\""
     << jsonEscape(std::string(id.logicalName)) << "\",\"logical_path\":\""
     << jsonEscape(id.logicalPath) << "\",\"instance\":\""
     << jsonEscape(std::string(id.instancePath)) << "\",\"sv_name\":";
  if (id.emitted && id.svName != nullptr) {
    os << "\"" << jsonEscape(*id.svName) << "\",\"sv_path\":\""
       << jsonEscape(id.svPath) << "\"";
  } else {
    os << "null,\"sv_path\":null";
  }
  os << ",\"emitted\":" << jsonBool(id.emitted) << ",\"width\":" << id.width;
}

void appendOptionalStructAttrs(std::ostringstream &os,
                               const StructRegistry &structs,
                               std::string_view svStructType) {
  const EmittedStructRecord *rec =
      findStructRecordBySvType(structs, svStructType);
  if (rec == nullptr)
    return;
  os << ",\"struct_type\":\"" << jsonEscape(rec->def.name)
     << "\",\"sv_struct_type\":\"" << jsonEscape(rec->svTypeName)
     << "\",\"fields\":";
  writeStructFieldsJson(os, rec->def, true);
}

void emitInstancePortSignals(std::ostringstream &os, bool &first,
                             const InstanceVisitRecord &instRec,
                             const StructRegistry &structs) {
  const auto &b = *instRec.bundle;
  const SourceLoc fallback =
      (b.mod->declareLoc.line > 0) ? b.mod->declareLoc : b.mod->loc;
  for (const auto &p : b.plan.ports) {
    const char *kind = "port";
    if (p.role == "func_in")
      kind = "func_in";
    else if (p.role == "func_out")
      kind = "func_out";
    SignalIdentityJson id{kind,
                          p.logicalName,
                          joinTwoParts(instRec.logicalPath, ".", p.logicalName),
                          instRec.logicalPath,
                          &p.svIdent,
                          joinTwoParts(instRec.svPath, ".", p.svIdent),
                          p.width,
                          true};
    writeSignalCommonPrefix(os, first, id);
    os << ",\"dir\":\"" << portDirToJson(p.dir)
       << "\",\"signed\":" << jsonBool(p.isSigned)
       << ",\"implicit\":" << jsonBool(p.isImplicit) << ",\"role\":\""
       << jsonEscape(p.role) << "\"";
    appendOptionalStructAttrs(os, structs, p.structTypeName);
    os << ",\"loc\":";
    writeJsonLoc(os,
                 lookupLocOrFallback(b.locByLogical, p.logicalName, fallback));
    os << "}";
  }
}

void emitInstanceFsmSignals(std::ostringstream &os, bool &first,
                            const InstanceVisitRecord &instRec) {
  const auto &b = *instRec.bundle;
  for (const auto &fsm : b.plan.fsms) {
    auto fit = b.fsmDefsByName.find(fsm.fsmName);
    const std::vector<std::string> emptyStates;
    const auto &states =
        (fit != b.fsmDefsByName.end()) ? fit->second.states : emptyStates;
    const SourceLoc loc =
        (fit != b.fsmDefsByName.end()) ? fit->second.loc : b.mod->loc;
    const std::string disp = fsmLogicalDisplayName(fsm.fsmName);
    SignalIdentityJson id{"state_enum",
                          disp,
                          joinTwoParts(instRec.logicalPath, ".", disp),
                          instRec.logicalPath,
                          &fsm.stateVarIdent,
                          joinTwoParts(instRec.svPath, ".", fsm.stateVarIdent),
                          fsm.encodingWidth,
                          true};
    writeSignalCommonPrefix(os, first, id);
    os << ",\"enum_type\":\"" << jsonEscape(fsm.enumTypeIdent)
       << "\",\"states\":";
    writeJsonStrList(os, states);
    os << ",\"state_encoding\":";
    writeFsmEncodingMapJson(os, states);
    os << ",\"loc\":";
    writeJsonLoc(os, loc);
    os << "}";
  }
}

void emitSingleDeclaredSignal(std::ostringstream &os, bool &first,
                              const InstanceVisitRecord &instRec,
                              const EmittedSignalSpec &s,
                              const StructRegistry &structs,
                              const CompileConfig &cfg) {
  const auto &b = *instRec.bundle;
  const char *kind = "wire";
  bool emitted = true;
  if (b.funcSelfEnables.count(s.logicalName) > 0) {
    kind = "func_self";
  } else if (b.procEnables.count(s.logicalName) > 0) {
    kind = "proc";
  } else if (s.kind == StructuredSignal::Kind::StructWire ||
             s.kind == StructuredSignal::Kind::StructReg) {
    kind = "struct";
  } else if (s.kind == StructuredSignal::Kind::Mem) {
    kind = "mem";
  } else if (s.kind == StructuredSignal::Kind::Reg) {
    kind = "reg";
  } else {
    emitted = isWireSymbolPreservedInSv(cfg, s.logicalName);
  }

  SignalIdentityJson id{
      kind,
      s.logicalName,
      joinTwoParts(instRec.logicalPath, ".", s.logicalName),
      instRec.logicalPath,
      emitted ? &s.svIdent : nullptr,
      emitted ? joinTwoParts(instRec.svPath, ".", s.svIdent) : std::string(),
      s.width,
      emitted};
  writeSignalCommonPrefix(os, first, id);
  os << ",\"signed\":" << jsonBool(s.isSigned);
  if (s.kind == StructuredSignal::Kind::Mem) {
    os << ",\"depth\":" << std::max(1U, s.depth)
       << ",\"elem_width\":" << s.width;
  } else if (s.kind == StructuredSignal::Kind::StructWire ||
             s.kind == StructuredSignal::Kind::StructReg) {
    os << ",\"storage\":\""
       << (s.kind == StructuredSignal::Kind::StructReg ? "reg" : "wire")
       << "\"";
    if (s.depth > 0U)
      os << ",\"depth\":" << s.depth << ",\"elem_width\":" << s.width;
    appendOptionalStructAttrs(os, structs, s.structTypeName);
  }
  os << ",\"loc\":";
  writeJsonLoc(
      os, lookupLocOrFallback(b.locByLogical, s.logicalName, b.mod->loc));
  os << "}";
}

SourceLoc resolveInterconnectLoc(const ModuleDebugBundle &b,
                                 const std::string &netLogical) {
  auto direct = b.locByLogical.find(netLogical);
  if (direct != b.locByLogical.end() && direct->second.line > 0)
    return direct->second;
  const size_t dot = netLogical.rfind('.');
  if (dot != std::string::npos) {
    return lookupLocOrFallback(b.locByLogical, netLogical.substr(0, dot),
                               b.mod->loc);
  }
  return b.mod->loc;
}

void emitInstanceHelperAndInterconnectSignals(
    std::ostringstream &os, bool &first, const InstanceVisitRecord &instRec,
    const StructRegistry &structs) {
  const auto &b = *instRec.bundle;
  for (const auto &es : b.seqBundle.extraSignals) {
    const char *kind = "helper";
    if (b.procControlWireSvs.count(es.svIdent) > 0)
      kind = "proc_control";
    else if (b.seqHelperSvs.count(es.svIdent) > 0)
      kind = "seq_state";
    SignalIdentityJson id{kind,
                          es.logicalName,
                          joinTwoParts(instRec.logicalPath, ".", es.logicalName),
                          instRec.logicalPath,
                          &es.svIdent,
                          joinTwoParts(instRec.svPath, ".", es.svIdent),
                          es.width,
                          true};
    writeSignalCommonPrefix(os, first, id);
    os << ",\"loc\":";
    writeJsonLoc(os, lookupLocOrFallback(b.extraLocBySv, es.svIdent, b.mod->loc));
    os << "}";
  }
  for (const auto &net : b.plan.interconnectNets) {
    SignalIdentityJson id{"interconnect",
                          net.logicalName,
                          joinTwoParts(instRec.logicalPath, ".", net.logicalName),
                          instRec.logicalPath,
                          &net.svIdent,
                          joinTwoParts(instRec.svPath, ".", net.svIdent),
                          net.width,
                          true};
    writeSignalCommonPrefix(os, first, id);
    appendOptionalStructAttrs(os, structs, net.structTypeName);
    os << ",\"loc\":";
    writeJsonLoc(os, resolveInterconnectLoc(b, net.logicalName));
    os << "}";
  }
}

void emitLoweredCoreInternalWires(std::ostringstream &os, bool &first,
                                  const std::string &topSvName,
                                  const CoreModule *flatCore) {
  if (flatCore == nullptr)
    return;
  for (const auto &w : flatCore->wires) {
    if (w.name.find("__") == std::string::npos)
      continue;
    SignalIdentityJson id{"wire",
                          w.name,
                          joinTwoParts(topSvName, ".", w.name),
                          topSvName,
                          nullptr,
                          {},
                          w.width,
                          false};
    writeSignalCommonPrefix(os, first, id);
    os << ",\"loc\":";
    writeJsonLoc(os, w.loc);
    os << "}";
  }
}

void writeDebugSignalsSection(std::ostringstream &os,
                              const std::vector<InstanceVisitRecord> &visits,
                              const StructRegistry &structs,
                              const CoreModule *flatCore,
                              const CompileConfig &cfg,
                              const std::string &topSvName) {
  const bool emitHelpers = shouldPreserveDebugSvSignals(cfg);
  os << "[";
  bool first = true;
  for (const auto &instRec : visits) {
    if (instRec.bundle == nullptr || instRec.bundle->mod == nullptr ||
        instRec.bundle->mod->isExternal) {
      continue;
    }
    emitInstancePortSignals(os, first, instRec, structs);
    emitInstanceFsmSignals(os, first, instRec);
    for (const auto &s : instRec.bundle->plan.signals)
      emitSingleDeclaredSignal(os, first, instRec, s, structs, cfg);
    if (emitHelpers)
      emitInstanceHelperAndInterconnectSignals(os, first, instRec, structs);
  }
  emitLoweredCoreInternalWires(os, first, topSvName, flatCore);
  os << "]";
}

} // namespace

std::string emitDebugSymbolMapJson(const StructuredProgram &prog,
                                   const CoreModule *flatCore,
                                   const CompileConfig &cfg) {
  const StructuredModule *topMod = selectTopStructuredModule(prog, flatCore);
  if (topMod == nullptr)
    return (flatCore != nullptr) ? coreModuleToDebugMapJson(*flatCore) : "{}\n";

  std::vector<StructuredModule> synthStubs;
  const bool filterSynth =
      (cfg.target == CompileTarget::Synth) && !topMod->isSimulation;
  auto ordered = collectOrderedModules(prog, synthStubs, filterSynth);
  StructRegistry structs = buildProgramStructRegistry(ordered);
  const DebugSVOptions svOpts = makeDebugSVOptions(cfg);

  ChildPortMap portMap;
  std::unordered_map<std::string, ModuleDebugBundle> bundles;
  for (const StructuredModule *m : ordered) {
    const std::string modName = effectiveModuleName(*m);
    ModuleDebugBundle b = buildModuleDebugBundle(*m, structs, portMap, svOpts);
    portMap[modName] = b.plan.ports;
    bundles.emplace(modName, std::move(b));
  }

  const std::string topSvName = effectiveModuleName(*topMod);
  auto topIt = bundles.find(topSvName);
  if (topIt == bundles.end())
    return (flatCore != nullptr) ? coreModuleToDebugMapJson(*flatCore) : "{}\n";

  const std::string topBase =
      topMod->baseModuleName.empty() ? topSvName : topMod->baseModuleName;
  std::vector<InstanceVisitRecord> visits;
  visits.push_back(InstanceVisitRecord{topSvName, topSvName, topSvName,
                                       topSvName, topSvName, topBase,
                                       topMod->isExternal, topMod->loc,
                                       &topIt->second});
  std::unordered_set<std::string> activeStack = {topSvName};
  collectInstancesRecursive(topIt->second, topSvName, topSvName, bundles,
                            activeStack, visits);

  std::ostringstream os;
  os << "{\"schema_version\":\"1.0\",\"module\":\"" << jsonEscape(topSvName)
     << "\",\"opt_level\":\"" << optLevelToString(cfg.optLevel)
     << "\",\"debug\":" << jsonBool(cfg.debugMode) << ",\"instances\":";
  writeDebugInstancesSection(os, visits);
  os << ",\"structs\":";
  writeDebugStructsSection(os, structs);
  os << ",\"ports\":";
  writeTopPortsSection(os, topIt->second);
  os << ",\"wires\":";
  writeTopWiresSection(os, topIt->second, flatCore, cfg);
  os << ",\"registers\":";
  writeTopRegistersSection(os, topIt->second);
  os << ",\"memories\":";
  writeTopMemoriesSection(os, topIt->second);
  os << ",\"fsm_states\":";
  writeTopFsmStatesSection(os, topIt->second);
  os << ",\"signals\":";
  writeDebugSignalsSection(os, visits, structs, flatCore, cfg, topSvName);
  os << "}\n";
  return os.str();
}

} // namespace nsx::fe
