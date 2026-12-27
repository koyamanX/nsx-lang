// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/DebugSVGen.h"

#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/StructuredIR.h"

#include <algorithm>
#include <array>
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

// NSL/NSX-only keywords in kReservedWords (specs/reserved-words.csv) that are
// NOT SystemVerilog reserved keywords (sorted).
constexpr std::array<std::string_view, 23> kNslOnlyKeywords = {
    "alt",        "any",       "declare",    "finish",    "first_state",
    "func",       "func_in",   "func_out",   "func_self", "goto",
    "invoke",     "label",     "label_name", "mem",       "param_int",
    "param_str",  "proc",      "proc_name",  "seq",       "simulation",
    "state",      "state_name", "variable",
};

constexpr bool constexprSvLess(std::string_view a, std::string_view b) {
  const size_t n = a.size() < b.size() ? a.size() : b.size();
  for (size_t i = 0; i < n; ++i) {
    if (a[i] != b[i])
      return static_cast<unsigned char>(a[i]) <
             static_cast<unsigned char>(b[i]);
  }
  return a.size() < b.size();
}

constexpr bool areNslOnlyKeywordsSorted() {
  for (size_t i = 1; i < kNslOnlyKeywords.size(); ++i) {
    if (!constexprSvLess(kNslOnlyKeywords[i - 1], kNslOnlyKeywords[i]))
      return false;
  }
  return true;
}
static_assert(areNslOnlyKeywordsSorted(),
              "kNslOnlyKeywords must remain strictly sorted");

constexpr bool isAsciiAlpha(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

constexpr bool isAsciiDigit(char ch) { return ch >= '0' && ch <= '9'; }

bool isSimpleSVIdentifier(std::string_view ident) {
  if (ident.empty())
    return false;
  if (!isAsciiAlpha(ident.front()) && ident.front() != '_')
    return false;
  return std::all_of(ident.begin(), ident.end(), [](char ch) {
    return isAsciiAlpha(ch) || isAsciiDigit(ch) || ch == '_' || ch == '$';
  });
}

std::string sanitizeEscapedBody(std::string_view ident) {
  std::string out;
  out.reserve(ident.size());
  for (char ch : ident) {
    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
      out.push_back('_');
    else
      out.push_back(ch);
  }
  if (out.empty())
    return "unnamed";
  return out;
}

void appendSepSpaceIfNeeded(std::string &buf) {
  if (!buf.empty() && buf.back() != ' ')
    buf.push_back(' ');
}

std::string joinTwoParts(std::string_view lhs, std::string_view sep,
                         std::string_view rhs) {
  std::string out;
  out.reserve(lhs.size() + sep.size() + rhs.size());
  out.append(lhs);
  out.append(sep);
  out.append(rhs);
  return out;
}

std::string effectiveModuleName(const StructuredModule &mod) {
  return mod.specializedName.empty() ? mod.baseModuleName : mod.specializedName;
}

std::string effectiveInstanceKey(const StructuredInstance &inst) {
  return inst.instanceName.empty() ? inst.baseInstanceName : inst.instanceName;
}

std::string effectiveInstanceTarget(const StructuredInstance &inst) {
  return inst.targetModuleName.empty() ? inst.declareName
                                       : inst.targetModuleName;
}

std::string allocateUniqueIdent(std::string_view preferred,
                                std::unordered_set<std::string> &used,
                                std::string_view altFallback = {}) {
  std::string base(preferred.empty() ? "sym" : preferred);
  if (used.insert(base).second)
    return base;
  if (!altFallback.empty()) {
    std::string alt(altFallback);
    if (used.insert(alt).second)
      return alt;
    base = std::move(alt);
  }
  unsigned suffix = 2;
  while (true) {
    std::string cand = joinTwoParts(base, "_", std::to_string(suffix++));
    if (used.insert(cand).second)
      return cand;
  }
}

std::vector<StructuredStructMember>
sortedMembersMsbToLsb(const StructuredStructDef &sd) {
  std::vector<StructuredStructMember> members = sd.members;
  std::stable_sort(members.begin(), members.end(),
                   [](const StructuredStructMember &a,
                      const StructuredStructMember &b) {
                     return a.msb > b.msb;
                   });
  return members;
}

bool sameStructLayout(const StructuredStructDef &a,
                      const StructuredStructDef &b) {
  if (a.totalWidth != b.totalWidth || a.members.size() != b.members.size())
    return false;
  auto ma = sortedMembersMsbToLsb(a);
  auto mb = sortedMembersMsbToLsb(b);
  for (size_t i = 0; i < ma.size(); ++i) {
    if (ma[i].name != mb[i].name || ma[i].width != mb[i].width ||
        ma[i].msb != mb[i].msb || ma[i].lsb != mb[i].lsb) {
      return false;
    }
  }
  return true;
}

struct EmittedStructRecord {
  std::string svTypeName;
  StructuredStructDef def;
};

using ModuleStructTypeMap =
    std::unordered_map<std::string,
                       std::unordered_map<std::string, std::string>>;

struct StructRegistry {
  std::vector<EmittedStructRecord> orderedDefs;
  std::unordered_map<std::string, size_t> byTypeName;
  ModuleStructTypeMap perModuleMap;

  std::string resolveType(std::string_view modName,
                          std::string_view logicalStructName) const {
    if (logicalStructName.empty())
      return {};
    auto mit = perModuleMap.find(std::string(modName));
    if (mit != perModuleMap.end()) {
      auto sit = mit->second.find(std::string(logicalStructName));
      if (sit != mit->second.end())
        return sit->second;
    }
    return std::string(logicalStructName);
  }
};

void registerModuleStructs(const StructuredModule &mod, StructRegistry &reg,
                           std::unordered_set<std::string> &usedTypeNames) {
  const std::string modName = effectiveModuleName(mod);
  auto &localMap = reg.perModuleMap[modName];
  for (const auto &sd : mod.structs) {
    auto existingIt = reg.byTypeName.find(sd.name);
    if (existingIt != reg.byTypeName.end() &&
        sameStructLayout(reg.orderedDefs[existingIt->second].def, sd)) {
      localMap[sd.name] = reg.orderedDefs[existingIt->second].svTypeName;
      continue;
    }
    std::string chosen =
        (existingIt == reg.byTypeName.end())
            ? allocateUniqueIdent(sd.name, usedTypeNames)
            : allocateUniqueIdent(joinTwoParts(modName, "_", sd.name),
                                  usedTypeNames);
    size_t idx = reg.orderedDefs.size();
    reg.orderedDefs.push_back(EmittedStructRecord{chosen, sd});
    reg.byTypeName.emplace(chosen, idx);
    localMap[sd.name] = std::move(chosen);
  }
}

struct EmittedPortSpec {
  std::string logicalName;
  std::string svIdent;
  StructuredPort::Dir dir = StructuredPort::Dir::Input;
  unsigned width = 1;
  bool isSigned = false;
  bool isImplicit = false;
  std::string role;
  std::string structTypeName;
};

struct EmittedSignalSpec {
  std::string svIdent;
  StructuredSignal::Kind kind = StructuredSignal::Kind::Wire;
  unsigned width = 1;
  bool isSigned = false;
  unsigned depth = 0;
  std::string structTypeName;
  bool isInoutNet = false;
  std::string trailingComment;
};

struct EmittedFsmSpec {
  std::string enumTypeIdent;
  std::string stateVarIdent;
  unsigned encodingWidth = 1;
  std::string initialStateIdent;
  std::vector<std::string> stateEnumIdents;
};

struct EmittedInstanceBinding {
  std::string childPortSvIdent;
  std::string parentExprText;
};

struct EmittedInstanceSpec {
  std::string targetModuleName;
  std::string instanceSvIdent;
  std::vector<EmittedInstanceBinding> bindings;
};

struct ResolvedModulePlan {
  DebugSVModuleSymbols symbols;
  std::vector<EmittedPortSpec> ports;
  std::vector<EmittedFsmSpec> fsms;
  std::vector<EmittedSignalSpec> signals;
  std::vector<EmittedSignalSpec> interconnectNets;
  std::vector<EmittedInstanceSpec> instances;
};

using ChildPortMap =
    std::unordered_map<std::string, std::vector<EmittedPortSpec>>;

unsigned minEncodingWidth(size_t stateCount) {
  if (stateCount <= 2)
    return 1U;
  unsigned bits = 0;
  size_t maxVal = stateCount - 1U;
  while (maxVal > 0) {
    ++bits;
    maxVal >>= 1U;
  }
  return std::max(1U, bits);
}

std::string computeFsmStem(std::string_view rawName, size_t fallbackIndex) {
  size_t pos = 0;
  while (pos < rawName.size() && rawName[pos] == '_')
    ++pos;
  std::string stem(rawName.substr(pos));
  if (stem.empty())
    return "fsm_" + std::to_string(fallbackIndex);
  return stem;
}

std::string buildSignalInitComment(const StructuredSignal &sig) {
  if (!sig.hasInit || sig.kind == StructuredSignal::Kind::Mem ||
      sig.initHex.empty()) {
    return {};
  }
  const unsigned w = std::max(1U, sig.width);
  return "init: " + std::to_string(w) + "'h" + sig.initHex;
}

bool hasLocalModuleSymbol(const DebugSVModuleSymbols &syms,
                          const std::string &name) {
  return syms.signalNames.count(name) > 0 || syms.portNames.count(name) > 0;
}

std::string getLocalModuleSymbolSv(const DebugSVModuleSymbols &syms,
                                   const std::string &name) {
  auto sit = syms.signalNames.find(name);
  if (sit != syms.signalNames.end())
    return sit->second;
  auto pit = syms.portNames.find(name);
  if (pit != syms.portNames.end())
    return pit->second;
  return {};
}

void collectBasePortsAndSignals(
    const StructuredModule &mod, ResolvedModulePlan &plan,
    std::unordered_set<std::string> &used,
    std::unordered_map<std::string, size_t> &portIdx) {
  plan.symbols.moduleName = effectiveModuleName(mod);
  used.insert(plan.symbols.moduleName);
  for (const auto &sd : mod.structs)
    used.insert(sd.name);

  for (const auto &p : mod.ports) {
    std::string sv = allocateUniqueIdent(p.name, used);
    plan.symbols.portNames[p.name] = sv;
    portIdx[p.name] = plan.ports.size();
    plan.ports.push_back(EmittedPortSpec{p.name, std::move(sv), p.dir,
                                         std::max(1U, p.width), p.isSigned,
                                         p.isImplicit, p.role,
                                         p.structTypeName});
  }

  for (const auto &s : mod.signals) {
    std::string sv = allocateUniqueIdent(s.name, used);
    plan.symbols.signalNames[s.name] = sv;
    plan.signals.push_back(EmittedSignalSpec{
        std::move(sv), s.kind, std::max(1U, s.width), s.isSigned, s.depth,
        s.structTypeName, false, buildSignalInitComment(s)});
  }
}

void appendSynthesizedPort(const EmittedPortSpec &spec,
                           ResolvedModulePlan &plan,
                           std::unordered_map<std::string, size_t> &portIdx) {
  plan.symbols.portNames[spec.logicalName] = spec.svIdent;
  portIdx[spec.logicalName] = plan.ports.size();
  plan.ports.push_back(spec);
}

void expandBoundaryControlParams(
    const StructuredControlPort &cp, StructuredPort::Dir paramDir,
    ResolvedModulePlan &plan, std::unordered_set<std::string> &used,
    std::unordered_map<std::string, size_t> &portIdx) {
  for (const auto &fp : cp.params) {
    auto pit = portIdx.find(fp.name);
    if (pit != portIdx.end()) {
      auto &existing = plan.ports[pit->second];
      if (existing.structTypeName.empty() && !fp.structTypeName.empty())
        existing.structTypeName = fp.structTypeName;
      if (fp.isSigned)
        existing.isSigned = true;
      continue;
    }
    std::string synthName = defaultDebugSVControlParamName(cp.name, fp.name);
    std::string sv = allocateUniqueIdent(synthName, used);
    appendSynthesizedPort(
        EmittedPortSpec{synthName, std::move(sv), paramDir,
                        std::max(1U, fp.width), fp.isSigned, false, {},
                        fp.structTypeName},
        plan, portIdx);
  }
}

void expandBoundaryControlPort(
    const StructuredControlPort &cp, ResolvedModulePlan &plan,
    std::unordered_set<std::string> &used,
    std::unordered_map<std::string, size_t> &portIdx) {
  const bool isFuncIn = (cp.kind == StructuredControlPort::Kind::FuncIn);
  const auto paramDir =
      isFuncIn ? StructuredPort::Dir::Input : StructuredPort::Dir::Output;
  const auto retDir =
      isFuncIn ? StructuredPort::Dir::Output : StructuredPort::Dir::Input;
  const char *roleStr = isFuncIn ? "func_in" : "func_out";

  auto enIt = portIdx.find(cp.name);
  if (enIt != portIdx.end()) {
    plan.symbols.controlEnableNames[cp.name] = plan.ports[enIt->second].svIdent;
  } else {
    std::string enSv = allocateUniqueIdent(cp.name, used);
    plan.symbols.controlEnableNames[cp.name] = enSv;
    appendSynthesizedPort(
        EmittedPortSpec{cp.name, std::move(enSv), paramDir, 1U, false, false,
                        roleStr, {}},
        plan, portIdx);
  }

  expandBoundaryControlParams(cp, paramDir, plan, used, portIdx);

  if (cp.returnWidth == 0 && cp.returnPortName.empty())
    return;
  std::string retLogical =
      defaultDebugSVControlReturnName(cp.name, cp.returnPortName);
  auto rit = portIdx.find(retLogical);
  if (rit != portIdx.end()) {
    plan.symbols.controlReturnNames[cp.name] = plan.ports[rit->second].svIdent;
    return;
  }
  std::string retSv = allocateUniqueIdent(retLogical, used);
  plan.symbols.controlReturnNames[cp.name] = retSv;
  appendSynthesizedPort(
      EmittedPortSpec{retLogical, std::move(retSv), retDir,
                      std::max(1U, cp.returnWidth), false, false, {}, {}},
      plan, portIdx);
}

StructuredSignal::Kind selectInternalParamSignalKind(bool isProc,
                                                     bool hasStructType) {
  if (hasStructType) {
    return isProc ? StructuredSignal::Kind::StructReg
                  : StructuredSignal::Kind::StructWire;
  }
  return isProc ? StructuredSignal::Kind::Reg : StructuredSignal::Kind::Wire;
}

void expandInternalControlParams(const StructuredControlPort &cp, bool isProc,
                                 ResolvedModulePlan &plan,
                                 std::unordered_set<std::string> &used) {
  for (const auto &fp : cp.params) {
    if (hasLocalModuleSymbol(plan.symbols, fp.name))
      continue;
    std::string synthName = defaultDebugSVControlParamName(cp.name, fp.name);
    std::string sv = allocateUniqueIdent(synthName, used);
    plan.symbols.signalNames[synthName] = sv;
    auto sigKind =
        selectInternalParamSignalKind(isProc, !fp.structTypeName.empty());
    plan.signals.push_back(
        EmittedSignalSpec{std::move(sv), sigKind, std::max(1U, fp.width),
                          fp.isSigned, 0U, fp.structTypeName, false, {}});
  }
}

void expandInternalControlPort(const StructuredControlPort &cp,
                               ResolvedModulePlan &plan,
                               std::unordered_set<std::string> &used) {
  const bool isProc = (cp.kind == StructuredControlPort::Kind::ProcName);
  if (hasLocalModuleSymbol(plan.symbols, cp.name)) {
    plan.symbols.controlEnableNames[cp.name] =
        getLocalModuleSymbolSv(plan.symbols, cp.name);
  } else {
    std::string fallback = isProc ? (cp.name + "_active") : std::string();
    std::string sv = allocateUniqueIdent(cp.name, used, fallback);
    plan.symbols.signalNames[cp.name] = sv;
    plan.symbols.controlEnableNames[cp.name] = sv;
    plan.signals.push_back(EmittedSignalSpec{
        std::move(sv),
        isProc ? StructuredSignal::Kind::Reg : StructuredSignal::Kind::Wire,
        1U, false, 0U, {}, false, {}});
  }

  expandInternalControlParams(cp, isProc, plan, used);

  if (isProc || (cp.returnWidth == 0 && cp.returnPortName.empty()))
    return;
  std::string retLogical =
      defaultDebugSVControlReturnName(cp.name, cp.returnPortName);
  if (hasLocalModuleSymbol(plan.symbols, retLogical)) {
    plan.symbols.controlReturnNames[cp.name] =
        getLocalModuleSymbolSv(plan.symbols, retLogical);
    return;
  }
  std::string retSv = allocateUniqueIdent(retLogical, used);
  plan.symbols.signalNames[retLogical] = retSv;
  plan.symbols.controlReturnNames[cp.name] = retSv;
  plan.signals.push_back(EmittedSignalSpec{
      std::move(retSv), StructuredSignal::Kind::Wire,
      std::max(1U, cp.returnWidth), false, 0U, {}, false, {}});
}

std::vector<std::vector<std::string>>
allocateAllFsmStateIdents(const std::vector<StructuredFsmDef> &fsms,
                          std::unordered_set<std::string> &used) {
  std::vector<std::vector<std::string>> out(fsms.size());
  for (size_t fi = 0; fi < fsms.size(); ++fi) {
    std::string stem = computeFsmStem(fsms[fi].name, fi);
    for (const auto &st : fsms[fi].states) {
      out[fi].push_back(
          allocateUniqueIdent(st, used, joinTwoParts(stem, "_", st)));
    }
  }
  return out;
}

void resolveFsmSpecs(const StructuredModule &mod, ResolvedModulePlan &plan,
                     std::unordered_set<std::string> &used) {
  const bool singleDefaultFsm =
      mod.fsmStates.size() == 1U &&
      (mod.fsmStates[0].name.empty() || mod.fsmStates[0].name == "__fsm_0");
  auto perFsmStates = allocateAllFsmStateIdents(mod.fsmStates, used);

  for (size_t fi = 0; fi < mod.fsmStates.size(); ++fi) {
    const auto &fsm = mod.fsmStates[fi];
    if (fsm.states.empty())
      continue;
    std::string stem = computeFsmStem(fsm.name, fi);
    std::string enumTypeSv = allocateUniqueIdent(
        singleDefaultFsm ? "state_t" : (stem + "_state_t"), used,
        stem + "_state_t");
    std::string stateVarSv = allocateUniqueIdent(
        singleDefaultFsm ? "state" : (stem + "_state"), used, stem + "_state");

    DebugSVFsmNaming naming;
    naming.fsmName = fsm.name;
    naming.enumTypeName = enumTypeSv;
    naming.stateVarName = stateVarSv;
    for (size_t si = 0; si < fsm.states.size(); ++si)
      naming.stateEnumNames.emplace_back(fsm.states[si], perFsmStates[fi][si]);
    plan.symbols.fsms.push_back(std::move(naming));

    EmittedFsmSpec spec;
    spec.enumTypeIdent = std::move(enumTypeSv);
    spec.stateVarIdent = std::move(stateVarSv);
    spec.encodingWidth =
        std::max(fsm.encodingWidth, minEncodingWidth(fsm.states.size()));
    const size_t initIdx =
        (fsm.initialStateIndex < perFsmStates[fi].size())
            ? fsm.initialStateIndex
            : 0U;
    spec.initialStateIdent = perFsmStates[fi][initIdx];
    spec.stateEnumIdents = std::move(perFsmStates[fi]);
    plan.fsms.push_back(std::move(spec));
  }
}

std::vector<EmittedPortSpec>
buildFallbackChildPorts(const StructuredInstance &inst) {
  std::vector<EmittedPortSpec> out;
  out.reserve(inst.ports.size());
  for (const auto &ip : inst.ports) {
    out.push_back(EmittedPortSpec{ip.name, ip.name, ip.dir,
                                  std::max(1U, ip.width), ip.isSigned,
                                  ip.isImplicit, ip.role, {}});
  }
  return out;
}

std::string resolveImplicitPortExpr(const DebugSVModuleSymbols &syms,
                                    const std::string &bindingName) {
  std::string found = getLocalModuleSymbolSv(syms, bindingName);
  if (found.empty())
    return "1'b0";
  return formatDebugSVIdent(found);
}

std::vector<std::string>
allocateInstanceSvIdents(const std::vector<StructuredInstance> &instances,
                         DebugSVModuleSymbols &symbols,
                         std::unordered_set<std::string> &used) {
  std::vector<std::string> out;
  out.reserve(instances.size());
  for (const auto &inst : instances) {
    std::string pref = defaultDebugSVInstanceName(inst);
    std::string alt;
    if (inst.arrayIndex >= 0) {
      std::string base = inst.baseInstanceName.empty() ? inst.instanceName
                                                       : inst.baseInstanceName;
      alt = joinTwoParts(base, "__", std::to_string(inst.arrayIndex));
    }
    std::string chosen = allocateUniqueIdent(pref, used, alt);
    symbols.instanceNames[effectiveInstanceKey(inst)] = chosen;
    out.push_back(std::move(chosen));
  }
  return out;
}

void bindSingleInstancePorts(const StructuredInstance &inst,
                             const std::string &instSv,
                             const std::vector<EmittedPortSpec> &targetPorts,
                             ResolvedModulePlan &plan,
                             std::unordered_set<std::string> &used) {
  const std::string instKey = effectiveInstanceKey(inst);
  EmittedInstanceSpec instSpec;
  instSpec.targetModuleName = effectiveInstanceTarget(inst);
  instSpec.instanceSvIdent = instSv;

  for (const auto &cp : targetPorts) {
    if (cp.isImplicit && (cp.role == "clock" || cp.role == "reset")) {
      const std::string &rawBind =
          (cp.role == "clock") ? inst.clockBinding : inst.resetBinding;
      instSpec.bindings.push_back(
          {cp.svIdent, resolveImplicitPortExpr(plan.symbols, rawBind)});
      continue;
    }

    std::string netSv = allocateUniqueIdent(
        defaultDebugSVInstancePortNetName(instSv, cp.logicalName), used);
    plan.symbols.instancePortNets[joinTwoParts(instKey, ".", cp.logicalName)] =
        netSv;

    const bool isInout = (cp.dir == StructuredPort::Dir::Inout);
    auto netKind = !cp.structTypeName.empty()
                       ? StructuredSignal::Kind::StructWire
                       : StructuredSignal::Kind::Wire;
    plan.interconnectNets.push_back(
        EmittedSignalSpec{netSv, netKind, std::max(1U, cp.width), cp.isSigned,
                          0U, cp.structTypeName, isInout, {}});
    instSpec.bindings.push_back({cp.svIdent, formatDebugSVIdent(netSv)});
  }
  plan.instances.push_back(std::move(instSpec));
}

void resolveInstanceSpecs(const StructuredModule &mod,
                          const ChildPortMap *childPortMap,
                          ResolvedModulePlan &plan,
                          std::unordered_set<std::string> &used) {
  auto instSvNames =
      allocateInstanceSvIdents(mod.instances, plan.symbols, used);
  for (size_t idx = 0; idx < mod.instances.size(); ++idx) {
    const auto &inst = mod.instances[idx];
    const std::string targetMod = effectiveInstanceTarget(inst);
    if (childPortMap != nullptr) {
      auto cit = childPortMap->find(targetMod);
      if (cit != childPortMap->end()) {
        bindSingleInstancePorts(inst, instSvNames[idx], cit->second, plan,
                                used);
        continue;
      }
    }
    auto fallback = buildFallbackChildPorts(inst);
    bindSingleInstancePorts(inst, instSvNames[idx], fallback, plan, used);
  }
}

ResolvedModulePlan buildModulePlan(const StructuredModule &mod,
                                   const ChildPortMap *childPortMap) {
  ResolvedModulePlan plan;
  std::unordered_set<std::string> used;
  std::unordered_map<std::string, size_t> portIdx;
  collectBasePortsAndSignals(mod, plan, used, portIdx);

  for (const auto &cp : mod.controlPorts) {
    if (cp.kind == StructuredControlPort::Kind::FuncIn ||
        cp.kind == StructuredControlPort::Kind::FuncOut) {
      expandBoundaryControlPort(cp, plan, used, portIdx);
    } else {
      expandInternalControlPort(cp, plan, used);
    }
  }

  resolveFsmSpecs(mod, plan, used);
  resolveInstanceSpecs(mod, childPortMap, plan, used);
  return plan;
}

std::string formatPackedLogicType(const char *storageKw, bool isSigned,
                                  unsigned width) {
  std::string out(storageKw);
  if (isSigned)
    out += " signed";
  if (width > 1U)
    out += " [" + std::to_string(width - 1U) + ":0]";
  return out;
}

std::string formatStructOrLogicType(std::string_view structTypeName,
                                    bool isInoutNet, bool isSigned,
                                    unsigned width, std::string_view modName,
                                    const StructRegistry &structs) {
  if (!structTypeName.empty()) {
    std::string resolved = structs.resolveType(modName, structTypeName);
    std::string escaped = formatDebugSVIdent(resolved);
    return isInoutNet ? ("wire " + escaped) : escaped;
  }
  return formatPackedLogicType(isInoutNet ? "wire" : "logic", isSigned, width);
}

std::string formatPortDeclLine(const EmittedPortSpec &p,
                               std::string_view modName,
                               const StructRegistry &structs) {
  const char *dirKw = "inout";
  if (p.dir == StructuredPort::Dir::Input)
    dirKw = "input";
  else if (p.dir == StructuredPort::Dir::Output)
    dirKw = "output";

  const bool isInout = (p.dir == StructuredPort::Dir::Inout);
  std::string line = "  ";
  line += dirKw;
  line.push_back(' ');
  line += formatStructOrLogicType(p.structTypeName, isInout, p.isSigned,
                                  p.width, modName, structs);
  appendSepSpaceIfNeeded(line);
  line += formatDebugSVIdent(p.svIdent);
  return line;
}

bool signalHasUnpackedDimension(const EmittedSignalSpec &s) {
  if (s.kind == StructuredSignal::Kind::Mem)
    return true;
  if (s.kind == StructuredSignal::Kind::StructWire ||
      s.kind == StructuredSignal::Kind::StructReg) {
    return s.depth > 0U;
  }
  return false;
}

std::string formatSignalDeclLine(const EmittedSignalSpec &s,
                                 std::string_view modName,
                                 const StructRegistry &structs,
                                 bool emitInitComments) {
  const bool useStructType = (s.kind == StructuredSignal::Kind::StructWire ||
                              s.kind == StructuredSignal::Kind::StructReg) &&
                             !s.structTypeName.empty();
  std::string line = "  ";
  line += formatStructOrLogicType(useStructType ? s.structTypeName
                                                : std::string_view{},
                                  s.isInoutNet, s.isSigned, s.width, modName,
                                  structs);
  appendSepSpaceIfNeeded(line);
  line += formatDebugSVIdent(s.svIdent);

  if (signalHasUnpackedDimension(s)) {
    unsigned elemCount = std::max(1U, s.depth);
    appendSepSpaceIfNeeded(line);
    line += "[0:" + std::to_string(elemCount - 1U) + "]";
  }
  line.push_back(';');
  if (emitInitComments && !s.trailingComment.empty())
    line += " // " + s.trailingComment;
  return line;
}

void writeStructTypedef(std::ostringstream &os,
                        const EmittedStructRecord &rec) {
  os << "typedef struct packed {\n";
  auto members = sortedMembersMsbToLsb(rec.def);
  for (const auto &m : members) {
    os << "  " << formatPackedLogicType("logic", false, std::max(1U, m.width))
       << " " << formatDebugSVIdent(m.name) << ";\n";
  }
  os << "} " << formatDebugSVIdent(rec.svTypeName) << ";\n";
}

void writeFsmDeclarations(std::ostringstream &os,
                          const std::vector<EmittedFsmSpec> &fsms,
                          bool emitInitComments) {
  for (const auto &fsm : fsms) {
    os << "  typedef enum logic [" << (fsm.encodingWidth - 1U) << ":0] {\n";
    for (size_t i = 0; i < fsm.stateEnumIdents.size(); ++i) {
      os << "    " << formatDebugSVIdent(fsm.stateEnumIdents[i]) << " = "
         << fsm.encodingWidth << "'d" << i;
      if (i + 1U < fsm.stateEnumIdents.size())
        os << ",";
      os << "\n";
    }
    std::string typeText = formatDebugSVIdent(fsm.enumTypeIdent);
    os << "  } " << typeText << ";\n";
    std::string declLine = "  " + typeText;
    appendSepSpaceIfNeeded(declLine);
    declLine += formatDebugSVIdent(fsm.stateVarIdent) + ";";
    if (emitInitComments && !fsm.initialStateIdent.empty())
      declLine += " // init: " + fsm.initialStateIdent;
    os << declLine << "\n";
  }
}

void writeChildInstances(std::ostringstream &os,
                         const std::vector<EmittedInstanceSpec> &instances) {
  for (const auto &inst : instances) {
    std::string head = "  " + formatDebugSVIdent(inst.targetModuleName);
    appendSepSpaceIfNeeded(head);
    head += formatDebugSVIdent(inst.instanceSvIdent);
    appendSepSpaceIfNeeded(head);
    if (inst.bindings.empty()) {
      os << head << "();\n";
      continue;
    }
    os << head << "(\n";
    for (size_t i = 0; i < inst.bindings.size(); ++i) {
      const auto &b = inst.bindings[i];
      os << "    ." << formatDebugSVIdent(b.childPortSvIdent) << "("
         << b.parentExprText << ")";
      if (i + 1U < inst.bindings.size())
        os << ",";
      os << "\n";
    }
    os << "  );\n";
  }
}

void writeModuleDeclaration(std::ostringstream &os, const StructuredModule &mod,
                            const ResolvedModulePlan &plan,
                            const StructRegistry &structs,
                            const DebugSVOptions &opts) {
  const std::string modName = effectiveModuleName(mod);
  if (mod.isExternal)
    os << "(* blackbox *)\n";
  std::string head = "module " + formatDebugSVIdent(modName);
  appendSepSpaceIfNeeded(head);
  if (plan.ports.empty()) {
    os << head << "();\n";
  } else {
    os << head << "(\n";
    for (size_t i = 0; i < plan.ports.size(); ++i) {
      os << formatPortDeclLine(plan.ports[i], modName, structs);
      if (i + 1U < plan.ports.size())
        os << ",";
      os << "\n";
    }
    os << ");\n";
  }

  if (!mod.isExternal) {
    writeFsmDeclarations(os, plan.fsms, opts.emitInitComments);
    for (const auto &s : plan.signals) {
      os << formatSignalDeclLine(s, modName, structs, opts.emitInitComments)
         << "\n";
    }
    for (const auto &net : plan.interconnectNets)
      os << formatSignalDeclLine(net, modName, structs, false) << "\n";
    writeChildInstances(os, plan.instances);
  }
  os << "endmodule\n";
}

StructuredModule synthesizeExternalStubModule(const StructuredInstance &inst) {
  StructuredModule stub;
  const std::string targetMod = effectiveInstanceTarget(inst);
  stub.baseModuleName = inst.declareName.empty() ? targetMod : inst.declareName;
  stub.specializedName = targetMod;
  stub.isExternal = true;
  stub.isInterface = inst.isInterface;
  for (const auto &ip : inst.ports) {
    StructuredPort sp;
    sp.name = ip.name;
    sp.dir = ip.dir;
    sp.width = std::max(1U, ip.width);
    sp.isSigned = ip.isSigned;
    sp.isImplicit = ip.isImplicit;
    sp.role = ip.role;
    sp.loc = ip.loc;
    stub.ports.push_back(std::move(sp));
  }
  return stub;
}

struct TopoOrderTracker {
  const std::unordered_map<std::string, const StructuredModule *> &byName;
  std::unordered_set<std::string> visiting;
  std::unordered_set<std::string> visited;
  std::vector<const StructuredModule *> ordered;

  void visit(const std::string &name) {
    if (visited.count(name) > 0 || visiting.count(name) > 0)
      return;
    auto it = byName.find(name);
    if (it == byName.end() || it->second == nullptr)
      return;
    visiting.insert(name);
    for (const auto &inst : it->second->instances) {
      std::string childTarget = effectiveInstanceTarget(inst);
      if (!childTarget.empty() && childTarget != name)
        visit(childTarget);
    }
    visiting.erase(name);
    visited.insert(name);
    ordered.push_back(it->second);
  }
};

std::vector<const StructuredModule *>
collectOrderedModules(const StructuredProgram &prog,
                      std::vector<StructuredModule> &synthExternalStubs) {
  std::unordered_map<std::string, const StructuredModule *> byName;
  for (const auto &m : prog.modules) {
    std::string nm = effectiveModuleName(m);
    if (!nm.empty() && byName.count(nm) == 0)
      byName[nm] = &m;
  }

  for (const auto &m : prog.modules) {
    for (const auto &inst : m.instances) {
      std::string target = effectiveInstanceTarget(inst);
      if (!inst.isExternal || target.empty() || byName.count(target) > 0)
        continue;
      synthExternalStubs.push_back(synthesizeExternalStubModule(inst));
      byName[target] = nullptr;
    }
  }
  for (const auto &stub : synthExternalStubs)
    byName[effectiveModuleName(stub)] = &stub;

  TopoOrderTracker tracker{byName, {}, {}, {}};
  for (const auto &stub : synthExternalStubs)
    tracker.visit(effectiveModuleName(stub));
  for (const auto &m : prog.modules) {
    std::string nm = effectiveModuleName(m);
    if (!m.isTop && nm != prog.topModule)
      tracker.visit(nm);
  }
  for (const auto &m : prog.modules)
    tracker.visit(effectiveModuleName(m));
  return std::move(tracker.ordered);
}

ChildPortMap collectProgramChildPortMap(const StructuredProgram &prog) {
  std::vector<StructuredModule> stubs;
  auto ordered = collectOrderedModules(prog, stubs);
  ChildPortMap portMap;
  for (const StructuredModule *mod : ordered) {
    ResolvedModulePlan childPlan = buildModulePlan(*mod, &portMap);
    portMap[effectiveModuleName(*mod)] = std::move(childPlan.ports);
  }
  return portMap;
}

} // namespace

bool isSystemVerilogKeyword(std::string_view ident) {
  if (ident == "1step")
    return true;
  if (std::binary_search(kNslOnlyKeywords.begin(), kNslOnlyKeywords.end(),
                         ident)) {
    return false;
  }
  return isReservedWord271(std::string(ident));
}

std::string formatDebugSVIdent(std::string_view ident) {
  if (!isSimpleSVIdentifier(ident) || isSystemVerilogKeyword(ident))
    return "\\" + sanitizeEscapedBody(ident) + " ";
  return std::string(ident);
}

std::string defaultDebugSVInstanceName(const StructuredInstance &inst) {
  std::string base = inst.baseInstanceName.empty() ? inst.instanceName
                                                   : inst.baseInstanceName;
  if (base.empty())
    base = "inst";
  if (inst.arrayIndex >= 0)
    return base + "_" + std::to_string(inst.arrayIndex);
  return base;
}

std::string defaultDebugSVInstancePortNetName(std::string_view instSvName,
                                              std::string_view portName) {
  return std::string(instSvName) + "__" + std::string(portName);
}

std::string defaultDebugSVControlParamName(std::string_view ctrlName,
                                           std::string_view paramName) {
  return std::string(ctrlName) + "_" + std::string(paramName);
}

std::string defaultDebugSVControlReturnName(std::string_view ctrlName,
                                            std::string_view returnPortName) {
  if (!returnPortName.empty())
    return std::string(returnPortName);
  return std::string(ctrlName) + "_ret";
}

DebugSVModuleSymbols
resolveDebugSVModuleSymbols(const StructuredModule &mod,
                            const StructuredProgram *prog) {
  if (prog != nullptr) {
    auto portMap = collectProgramChildPortMap(*prog);
    return buildModulePlan(mod, &portMap).symbols;
  }
  return buildModulePlan(mod, nullptr).symbols;
}

std::string emitDebugSVModuleDeclarations(const StructuredModule &mod,
                                          const DebugSVOptions &opts,
                                          const StructuredProgram *prog) {
  StructRegistry structs;
  std::unordered_set<std::string> usedTypeNames;
  if (prog != nullptr) {
    for (const auto &pm : prog->modules)
      usedTypeNames.insert(effectiveModuleName(pm));
    for (const auto &pm : prog->modules)
      registerModuleStructs(pm, structs, usedTypeNames);
  } else {
    usedTypeNames.insert(effectiveModuleName(mod));
    registerModuleStructs(mod, structs, usedTypeNames);
  }

  std::ostringstream os;
  if (prog == nullptr) {
    for (const auto &rec : structs.orderedDefs) {
      writeStructTypedef(os, rec);
      os << "\n";
    }
  }

  if (prog != nullptr) {
    auto portMap = collectProgramChildPortMap(*prog);
    ResolvedModulePlan plan = buildModulePlan(mod, &portMap);
    writeModuleDeclaration(os, mod, plan, structs, opts);
  } else {
    ResolvedModulePlan plan = buildModulePlan(mod, nullptr);
    writeModuleDeclaration(os, mod, plan, structs, opts);
  }
  return os.str();
}

std::string emitDebugSVDeclarations(const StructuredProgram &prog,
                                    const DebugSVOptions &opts) {
  std::ostringstream os;
  if (opts.emitHeaderComment)
    os << "// Generated by NSX (-O0 1:1 Debug SystemVerilog Declarations)\n";

  std::vector<StructuredModule> synthStubs;
  auto ordered = collectOrderedModules(prog, synthStubs);
  if (ordered.empty())
    return os.str();

  StructRegistry structs;
  std::unordered_set<std::string> usedTypeNames;
  for (const StructuredModule *mod : ordered)
    usedTypeNames.insert(effectiveModuleName(*mod));
  for (const StructuredModule *mod : ordered)
    registerModuleStructs(*mod, structs, usedTypeNames);

  bool emittedBlock = false;
  for (const auto &rec : structs.orderedDefs) {
    if (emittedBlock)
      os << "\n";
    writeStructTypedef(os, rec);
    emittedBlock = true;
  }

  ChildPortMap portMap;
  for (const StructuredModule *mod : ordered) {
    if (emittedBlock)
      os << "\n";
    ResolvedModulePlan plan = buildModulePlan(*mod, &portMap);
    writeModuleDeclaration(os, *mod, plan, structs, opts);
    portMap[effectiveModuleName(*mod)] = std::move(plan.ports);
    emittedBlock = true;
  }
  return os.str();
}

} // namespace nsx::fe
