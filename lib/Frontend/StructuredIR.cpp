// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/StructuredIR.h"

#include "FrontendSupport.h" // IWYU pragma: keep
#include "SemaInternal.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm> // IWYU pragma: keep
#include <cctype>
#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <functional> // IWYU pragma: keep
#include <memory>
#include <optional> // IWYU pragma: keep
#include <ostream> // IWYU pragma: keep
#include <set> // IWYU pragma: keep
#include <sstream>
#include <string>
#include <tuple> // IWYU pragma: keep
#include <unordered_map> // IWYU pragma: keep
#include <unordered_set> // IWYU pragma: keep
#include <utility>
#include <vector>

namespace nsx::fe::sema_detail {

CoreModule ModuleElaborator::runShallowForStructured(
    const ModuleParamOverrides *overrides) {
  modDiagStart_ = diag_.diags.size();
  topParamOverrides_ = overrides;
  shallowChildHierarchy_ = true;

  CoreModule shallow{mod_.name, decl_.isInterface, decl_.isSimulation, config_,
                     {},        {},                {},                 {},
                     {},        {},                {},                 {},
                     {}};
  registerTopScopeAndPorts(shallow);
  activeModules_.insert(mod_.name);
  elaborateModuleBody(mod_, /*scopeId=*/0, /*reportParseDeclOrder=*/false);
  activeModules_.erase(mod_.name);
  finalizeControlHardware();
  return shallow;
}

namespace {

struct SpecializationKey {
  std::string baseModuleName;
  std::vector<std::pair<std::string, int32_t>> intParams;
  std::vector<std::pair<std::string, std::string>> strParams;

  bool operator==(const SpecializationKey &o) const {
    return baseModuleName == o.baseModuleName && intParams == o.intParams &&
           strParams == o.strParams;
  }
};

struct SpecializationKeyHash {
  size_t operator()(const SpecializationKey &k) const {
    size_t h = std::hash<std::string>{}(k.baseModuleName);
    for (const auto &[nm, iv] : k.intParams) {
      h ^= std::hash<std::string>{}(nm) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
      h ^= std::hash<int32_t>{}(iv) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
    }
    for (const auto &[nm, sv] : k.strParams) {
      h ^= std::hash<std::string>{}(nm) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
      h ^= std::hash<std::string>{}(sv) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
    }
    return h;
  }
};

struct SpecializationTask {
  SpecializationKey key;
  const DeclareAST *decl = nullptr;
  const ModuleAST *mod = nullptr;
  ModuleParamOverrides overrides;
};

std::string formatParamIntSuffix(int64_t val) {
  if (val >= 0)
    return std::to_string(val);
  uint64_t mag = static_cast<uint64_t>(-(val + 1)) + 1ULL;
  return "n" + std::to_string(mag);
}

std::string sanitizeParamStrForIdent(const std::string &raw) {
  if (raw.empty())
    return "empty";
  std::string out;
  out.reserve(raw.size());
  for (unsigned char ch : raw) {
    if (std::isalnum(ch) != 0)
      out.push_back(static_cast<char>(ch));
    else
      out.push_back('_');
  }
  return out;
}

void computeDeclareDefaults(
    const DeclareAST &decl, const ModuleLexicalEnv &lexEnv,
    std::unordered_map<std::string, std::optional<int32_t>> &defInts,
    std::unordered_map<std::string, std::optional<std::string>> &defStrs) {
  defInts = lexEnv.visibleTopParamInts;
  defStrs = lexEnv.visibleTopParamStrs;
  for (const auto &pr : decl.params) {
    if (pr.isString) {
      if (pr.hasDefault)
        defStrs[pr.name] = std::optional<std::string>(pr.defaultStr);
    } else if (pr.hasDefault && pr.defaultIntExpr) {
      auto pv = evalPureIntExpr(pr.defaultIntExpr.get(), &defInts);
      if (pv && pv->getSignificantBits() <= 64)
        defInts[pr.name] = static_cast<int32_t>(pv->getSExtValue());
      else
        defInts[pr.name] = std::nullopt;
    }
  }
}

bool matchesDeclareDefaults(const DeclareAST &decl,
                            const ModuleLexicalEnv &lexEnv,
                            const SpecializationKey &key) {
  if (decl.params.empty())
    return true;
  std::unordered_map<std::string, std::optional<int32_t>> defInts;
  std::unordered_map<std::string, std::optional<std::string>> defStrs;
  computeDeclareDefaults(decl, lexEnv, defInts, defStrs);
  for (const auto &[nm, iv] : key.intParams) {
    auto it = defInts.find(nm);
    if (it == defInts.end())
      return false;
    const auto &defVal = it->second;
    if (!defVal.has_value() || *defVal != iv)
      return false;
  }
  for (const auto &[nm, sv] : key.strParams) {
    auto it = defStrs.find(nm);
    if (it == defStrs.end())
      return false;
    const auto &defVal = it->second;
    if (!defVal.has_value() || *defVal != sv)
      return false;
  }
  return true;
}

std::string buildCandidateSpecName(const DeclareAST &decl,
                                   const ModuleLexicalEnv &lexEnv,
                                   const SpecializationKey &key) {
  if (matchesDeclareDefaults(decl, lexEnv, key))
    return decl.name;
  std::unordered_map<std::string, int32_t> intMap;
  for (const auto &[k, v] : key.intParams)
    intMap[k] = v;
  std::unordered_map<std::string, std::string> strMap;
  for (const auto &[k, v] : key.strParams)
    strMap[k] = v;

  std::string name = decl.name;
  for (const auto &pr : decl.params) {
    name += "_";
    name += pr.name;
    if (pr.isString) {
      name += "_";
      name += sanitizeParamStrForIdent(strMap[pr.name]);
    } else {
      name += formatParamIntSuffix(intMap[pr.name]);
    }
  }
  return name;
}

class SpecializationRegistry {
public:
  explicit SpecializationRegistry(const SemaSharedEnv &env) : env_(env) {
    for (const auto &[dName, dPtr] : env_.availDeclares) {
      (void)dPtr;
      reservedDeclareNames_.insert(dName);
    }
  }

  std::string intern(const DeclareAST &decl, const ModuleAST *mod,
                     const SpecializationKey &key,
                     const ModuleParamOverrides &overrides,
                     bool preferBaseName = false) {
    auto it = keyToName_.find(key);
    if (it != keyToName_.end())
      return it->second;

    const ModuleLexicalEnv &lexEnv = lookupEnv(mod);
    std::string cand = preferBaseName
                           ? decl.name
                           : buildCandidateSpecName(decl, lexEnv, key);
    bool isDefault = (cand == decl.name);
    std::string chosen = cand;
    unsigned suffix = 2;
    while (usedNames_.count(chosen) > 0 ||
           (!isDefault && reservedDeclareNames_.count(chosen) > 0)) {
      chosen = cand + "_" + std::to_string(suffix++);
    }
    usedNames_.insert(chosen);
    keyToName_[key] = chosen;
    queue_.push_back(SpecializationTask{key, &decl, mod, overrides});
    return chosen;
  }

  bool hasPending() const { return cursor_ < queue_.size(); }
  SpecializationTask popNext() { return queue_[cursor_++]; }

  const ModuleLexicalEnv &lookupEnv(const ModuleAST *mod) const {
    if (mod != nullptr) {
      auto it = env_.moduleEnvs.find(mod);
      if (it != env_.moduleEnvs.end())
        return it->second;
    }
    return emptyEnv_;
  }

private:
  const SemaSharedEnv &env_;
  ModuleLexicalEnv emptyEnv_;
  std::unordered_set<std::string> reservedDeclareNames_;
  std::unordered_set<std::string> usedNames_;
  std::unordered_map<SpecializationKey, std::string, SpecializationKeyHash>
      keyToName_;
  std::vector<SpecializationTask> queue_;
  size_t cursor_ = 0;
};

SpecializationKey makeKeyFromScope(
    const DeclareAST &decl,
    const std::unordered_map<std::string, std::optional<int32_t>> &pInts,
    const std::unordered_map<std::string, std::optional<std::string>> &pStrs,
    ModuleParamOverrides &overridesOut) {
  SpecializationKey key;
  key.baseModuleName = decl.name;
  for (const auto &[k, v] : pInts) {
    if (v.has_value())
      overridesOut.ints[k] = *v;
  }
  for (const auto &[k, v] : pStrs) {
    if (v.has_value())
      overridesOut.strs[k] = *v;
  }
  for (const auto &pr : decl.params) {
    if (pr.isString) {
      auto it = pStrs.find(pr.name);
      if (it != pStrs.end() && it->second.has_value()) {
        std::string sv = it->second.value_or("");
        key.strParams.emplace_back(pr.name, sv);
        overridesOut.strs[pr.name] = std::move(sv);
      } else {
        key.strParams.emplace_back(pr.name, "");
      }
    } else {
      auto it = pInts.find(pr.name);
      if (it != pInts.end() && it->second.has_value()) {
        int32_t iv = it->second.value_or(0);
        key.intParams.emplace_back(pr.name, iv);
        overridesOut.ints[pr.name] = iv;
      } else {
        key.intParams.emplace_back(pr.name, 0);
      }
    }
  }
  return key;
}

StructuredPort::Dir toStructuredPortDir(PortDeclAST::Dir dir) {
  if (dir == PortDeclAST::Dir::Input)
    return StructuredPort::Dir::Input;
  if (dir == PortDeclAST::Dir::Output)
    return StructuredPort::Dir::Output;
  return StructuredPort::Dir::Inout;
}

StructuredPort::Dir toStructuredPortDirFromCore(CorePort::Dir dir) {
  if (dir == CorePort::Dir::Input)
    return StructuredPort::Dir::Input;
  if (dir == CorePort::Dir::Output)
    return StructuredPort::Dir::Output;
  return StructuredPort::Dir::Inout;
}

bool isSyntheticSymbolName(const std::string &name) {
  return name.rfind("__nsx_ctl_", 0) == 0 ||
         name.find("__m__") != std::string::npos;
}

void pushUniqueStr(std::vector<std::string> &vec, const std::string &val) {
  if (!val.empty() && std::find(vec.begin(), vec.end(), val) == vec.end())
    vec.push_back(val);
}

std::string stripPrefixIfPresent(const std::string &fq,
                                 const std::string &prefix) {
  if (!prefix.empty() && fq.size() > prefix.size() &&
      fq.compare(0, prefix.size(), prefix) == 0) {
    return fq.substr(prefix.size());
  }
  return fq;
}

bool isCompileTimeMathName(const std::string &name) {
  return name == "_int" || name == "_real" || name == "_sqrt" ||
         name == "_pow" || name == "_log10";
}

} // namespace

class StructuredModuleExtractor {
public:
  StructuredModuleExtractor(ModuleElaborator &elab, const CoreModule &shallowCm,
                            SpecializationRegistry &registry,
                            const std::string &specializedName)
      : elab_(elab), shallowCm_(shallowCm), registry_(registry) {
    sm_.baseModuleName = elab_.decl_.name;
    sm_.specializedName = specializedName;
    sm_.isSimulation = elab_.decl_.isSimulation;
    sm_.isInterface = elab_.decl_.isInterface;
    sm_.clockName = elab_.config_.clockName;
    sm_.resetName = elab_.config_.resetName;
    sm_.clockPositive = (elab_.config_.clockEdge == ClockEdge::Rising);
    sm_.resetPositive =
        (elab_.config_.resetPolarity == ResetPolarity::ActiveHigh);
    sm_.resetMode = elab_.config_.resetMode;
    sm_.loc = elab_.mod_.loc;
    sm_.declareLoc = elab_.decl_.loc;
  }

  StructuredModule extract(bool isExternalMod) {
    sm_.isExternal = isExternalMod;
    if (isExternalMod)
      sm_.loc = elab_.decl_.loc;
    populateResolvedParams();
    populateVisibleStructs();
    populatePorts();
    if (!isExternalMod) {
      populateSignals();
      populateInstances();
      populateFsmDefs();
      resetIntegersForReplay();
      extractBehavioralRegions();
    }
    populateControlPorts();
    return std::move(sm_);
  }

private:
  ModuleElaborator &elab_;
  const CoreModule &shallowCm_;
  SpecializationRegistry &registry_;
  StructuredModule sm_;
  std::unordered_map<std::string, size_t> instPrefixToIdx_;
  std::unordered_map<int, size_t> fsmIdToOutIdx_;
  std::string currentFuncFq_;
  std::string currentProcName_;
  unsigned nextSeqUid_ = 0;

  struct ActiveSeqState {
    std::unordered_set<std::string> labels;
    bool inNonProcSeq = false;
    std::string stepWaitedProc;
  };
  ActiveSeqState *activeSeq_ = nullptr;

  void populateResolvedParams() {
    if (elab_.scopes_.empty())
      return;
    const auto &sc = elab_.scopes_[0];
    std::unordered_map<std::string, std::optional<int32_t>> defInts;
    std::unordered_map<std::string, std::optional<std::string>> defStrs;
    computeDeclareDefaults(elab_.decl_, elab_.envFor(&elab_.mod_), defInts,
                           defStrs);
    for (const auto &pr : elab_.decl_.params) {
      StructuredParam sp;
      sp.name = pr.name;
      sp.isString = pr.isString;
      sp.loc = pr.loc;
      if (pr.isString) {
        auto it = sc.paramStrs.find(pr.name);
        if (it != sc.paramStrs.end() && it->second.has_value()) {
          const auto &val = it->second;
          sp.strVal = *val;
        }
        auto dit = defStrs.find(pr.name);
        bool matchesDef = false;
        if (pr.hasDefault && dit != defStrs.end()) {
          const auto &dval = dit->second;
          matchesDef = dval.has_value() && *dval == sp.strVal;
        }
        sp.isOverridden = !matchesDef;
      } else {
        auto it = sc.paramInts.find(pr.name);
        if (it != sc.paramInts.end() && it->second.has_value()) {
          const auto &val = it->second;
          sp.intVal = *val;
        }
        auto dit = defInts.find(pr.name);
        bool matchesDef = false;
        if (pr.hasDefault && dit != defInts.end()) {
          const auto &dval = dit->second;
          matchesDef = dval.has_value() && *dval == sp.intVal;
        }
        sp.isOverridden = !matchesDef;
      }
      sm_.resolvedParams.push_back(std::move(sp));
    }
  }

  void populateVisibleStructs() {
    const auto &vis = elab_.envFor(&elab_.mod_).visibleStructs;
    std::vector<const StructLayout *> ordered;
    for (const auto &sName : vis) {
      auto it = elab_.structDefs_.find(sName);
      if (it != elab_.structDefs_.end() && !it->second.hasParseError)
        ordered.push_back(&it->second);
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const StructLayout *a, const StructLayout *b) {
                return std::tie(a->loc.file, a->loc.line, a->loc.column,
                                a->name) <
                       std::tie(b->loc.file, b->loc.line, b->loc.column,
                                b->name);
              });
    for (const StructLayout *sl : ordered) {
      StructuredStructDef sd;
      sd.name = sl->name;
      sd.totalWidth = sl->totalWidth;
      sd.loc = sl->loc;
      for (const auto &ml : sl->members) {
        if (ml.isPoisoned)
          continue;
        sd.members.push_back(
            {ml.name, ml.width, ml.msb, ml.lsb, ml.loc});
      }
      sm_.structs.push_back(std::move(sd));
    }
  }

  void populatePorts() {
    for (const auto &cp : shallowCm_.ports) {
      StructuredPort sp;
      sp.name = cp.name;
      sp.dir = toStructuredPortDirFromCore(cp.dir);
      sp.width = cp.width;
      sp.isImplicit = cp.isImplicit;
      sp.role = cp.role;
      sp.loc = cp.loc;
      auto sit = elab_.syms_.find(cp.name);
      if (sit != elab_.syms_.end() && sp.role.empty()) {
        if (sit->second.kind == SymbolEntry::Kind::FuncIn)
          sp.role = "func_in";
        else if (sit->second.kind == SymbolEntry::Kind::FuncOut)
          sp.role = "func_out";
      }
      sm_.ports.push_back(std::move(sp));
    }
  }

  void populateSignals() {
    populateWireSignals();
    populateRegSignals();
    populateMemSignals();
    populateVariableSignals();
    populateStructSignals();
  }

  void populateWireSignals() {
    for (const auto &wName : elab_.wireOrder_) {
      const auto &sym = elab_.syms_.at(wName);
      if (sym.declScopeId != 0 || sym.isInoutWire || !sym.role.empty() ||
          sym.kind != SymbolEntry::Kind::Wire || isSyntheticSymbolName(wName) ||
          sym.isPoisoned) {
        continue;
      }
      StructuredSignal sig;
      sig.name = sym.displayName.empty() ? wName : sym.displayName;
      sig.kind = StructuredSignal::Kind::Wire;
      sig.width = sym.width;
      sig.loc = sym.loc;
      sm_.signals.push_back(std::move(sig));
    }
  }

  void populateRegSignals() {
    for (const auto &rName : elab_.regOrder_) {
      const auto &sym = elab_.syms_.at(rName);
      if (sym.declScopeId != 0 || sym.kind != SymbolEntry::Kind::Reg ||
          sym.isFsmState || isSyntheticSymbolName(rName) || sym.isPoisoned) {
        continue;
      }
      StructuredSignal sig;
      sig.name = sym.displayName.empty() ? rName : sym.displayName;
      sig.kind = StructuredSignal::Kind::Reg;
      sig.width = sym.width;
      sig.clockSignal = sym.clockSignal;
      sig.resetSignal = sym.resetSignal;
      sig.hasReset = sym.hasReset;
      sig.resetMode = elab_.config_.resetMode;
      sig.hasInit = sym.regHasInit;
      sig.initHex = sym.initHex;
      sig.initZMaskHex = sym.initZMaskHex;
      sig.initHasZ = sym.initHasZ;
      sig.loc = sym.loc;
      sm_.signals.push_back(std::move(sig));
    }
  }

  void populateMemSignals() {
    for (const auto &mName : elab_.memOrder_) {
      const auto &sym = elab_.syms_.at(mName);
      if (sym.declScopeId != 0 || sym.isPoisoned)
        continue;
      StructuredSignal sig;
      sig.name = sym.displayName.empty() ? mName : sym.displayName;
      sig.kind = StructuredSignal::Kind::Mem;
      sig.width = sym.width;
      sig.depth = sym.memDepth;
      sig.clockSignal = sym.clockSignal;
      sig.resetSignal = sym.resetSignal;
      sig.hasReset = sym.hasReset;
      sig.resetMode = elab_.config_.resetMode;
      sig.hasInit = sym.regHasInit;
      sig.memInitHex = sym.memInitHex;
      sig.memInitZMaskHex = sym.memInitZMaskHex;
      sig.memInitHasZ = sym.memInitHasZ;
      sig.loc = sym.loc;
      sm_.signals.push_back(std::move(sig));
    }
  }

  void populateVariableSignals() {
    for (const auto &vName : elab_.variableOrder_) {
      const auto &sym = elab_.syms_.at(vName);
      if (sym.declScopeId != 0 || sym.isPoisoned)
        continue;
      StructuredSignal sig;
      sig.name = sym.displayName.empty() ? vName : sym.displayName;
      sig.kind = StructuredSignal::Kind::Variable;
      sig.width = sym.width;
      sig.loc = sym.loc;
      sm_.signals.push_back(std::move(sig));
    }
  }

  void populateStructSignals() {
    for (const auto &sName : elab_.structVarOrder_) {
      const auto &sym = elab_.syms_.at(sName);
      if (sym.declScopeId != 0 || sym.isPoisoned)
        continue;
      StructuredSignal sig;
      sig.name = sym.displayName.empty() ? sName : sym.displayName;
      sig.kind = sym.structIsReg ? StructuredSignal::Kind::StructReg
                                 : StructuredSignal::Kind::StructWire;
      sig.width = sym.width;
      sig.depth = sym.structArrayLen;
      sig.structTypeName = sym.structName;
      if (sym.structIsReg) {
        sig.clockSignal = sym.clockSignal;
        sig.resetSignal = sym.resetSignal;
        sig.hasReset = sym.hasReset;
        sig.resetMode = elab_.config_.resetMode;
        sig.hasInit = sym.regHasInit;
        sig.initHex = sym.initHex;
        sig.initZMaskHex = sym.initZMaskHex;
        sig.initHasZ = sym.initHasZ;
      }
      sig.loc = sym.loc;
      sm_.signals.push_back(std::move(sig));
    }
  }

  void populateInstancePorts(const ChildInstanceRecord &rec,
                             StructuredInstance &inst) {
    const std::string &prefix = elab_.scopes_[rec.childScopeId].prefix;
    for (const auto &p : rec.decl->ports) {
      for (const auto &s : p.signals) {
        if (s.name == "<invalid>")
          continue;
        auto it = elab_.syms_.find(prefix + s.name);
        unsigned w = (it != elab_.syms_.end()) ? it->second.width : 1U;
        StructuredInstancePort ip;
        ip.name = s.name;
        ip.dir = toStructuredPortDir(p.dir);
        ip.width = w;
        ip.loc = s.loc;
        inst.ports.push_back(std::move(ip));
      }
    }
    for (const auto &cp : rec.decl->controlPorts) {
      if (cp.name == "<invalid>")
        continue;
      bool isIn = (cp.kind == ControlPortDeclAST::Kind::FuncIn);
      StructuredInstancePort ip;
      ip.name = cp.name;
      ip.dir = isIn ? StructuredPort::Dir::Input : StructuredPort::Dir::Output;
      ip.width = 1;
      ip.isControl = true;
      ip.role = isIn ? "func_in" : "func_out";
      ip.loc = cp.loc;
      inst.ports.push_back(std::move(ip));
    }
    if (!rec.decl->isInterface) {
      if (!inst.clockBinding.empty()) {
        inst.ports.push_back({elab_.config_.clockName,
                              StructuredPort::Dir::Input, 1, false, false, true,
                              "clock", rec.loc});
      }
      if (!inst.resetBinding.empty()) {
        inst.ports.push_back({elab_.config_.resetName,
                              StructuredPort::Dir::Input, 1, false, false, true,
                              "reset", rec.loc});
      }
    }
  }

  static void appendStringParamOverrideIfDiff(
      const ParamDeclAST &pr, const ScopeInfo &childScope,
      const std::unordered_map<std::string, std::optional<std::string>>
          &defStrs,
      const SourceLoc &loc, StructuredInstance &inst) {
    auto it = childScope.paramStrs.find(pr.name);
    if (it == childScope.paramStrs.end())
      return;
    const std::optional<std::string> &optStr = it->second;
    if (!optStr.has_value())
      return;
    const std::string &actualStr = *optStr;
    if (pr.hasDefault) {
      auto dit = defStrs.find(pr.name);
      if (dit != defStrs.end()) {
        const auto &defOpt = dit->second;
        if (defOpt.has_value() && *defOpt == actualStr)
          return;
      }
    }
    StructuredParam sp;
    sp.name = pr.name;
    sp.isString = true;
    sp.strVal = actualStr;
    sp.isOverridden = true;
    sp.loc = loc;
    inst.paramOverrides.push_back(std::move(sp));
  }

  static void appendIntParamOverrideIfDiff(
      const ParamDeclAST &pr, const ScopeInfo &childScope,
      const std::unordered_map<std::string, std::optional<int32_t>> &defInts,
      const SourceLoc &loc, StructuredInstance &inst) {
    auto it = childScope.paramInts.find(pr.name);
    if (it == childScope.paramInts.end())
      return;
    const std::optional<int32_t> &optInt = it->second;
    if (!optInt.has_value())
      return;
    const int32_t actualInt = *optInt;
    if (pr.hasDefault) {
      auto dit = defInts.find(pr.name);
      if (dit != defInts.end()) {
        const auto &defOpt = dit->second;
        if (defOpt.has_value() && *defOpt == actualInt)
          return;
      }
    }
    StructuredParam sp;
    sp.name = pr.name;
    sp.isString = false;
    sp.intVal = actualInt;
    sp.isOverridden = true;
    sp.loc = loc;
    inst.paramOverrides.push_back(std::move(sp));
  }

  void populateExternalScopeOverrides(const DeclareAST &decl,
                                      const ScopeInfo &childScope,
                                      const SourceLoc &loc,
                                      StructuredInstance &inst) {
    if (!inst.isExternal || decl.params.empty())
      return;
    std::unordered_map<std::string, std::optional<int32_t>> defInts;
    std::unordered_map<std::string, std::optional<std::string>> defStrs;
    computeDeclareDefaults(decl, registry_.lookupEnv(nullptr), defInts,
                           defStrs);
    for (const auto &pr : decl.params) {
      bool already = std::any_of(
          inst.paramOverrides.begin(), inst.paramOverrides.end(),
          [&](const StructuredParam &p) { return p.name == pr.name; });
      if (already)
        continue;
      if (pr.isString)
        appendStringParamOverrideIfDiff(pr, childScope, defStrs, loc, inst);
      else
        appendIntParamOverrideIfDiff(pr, childScope, defInts, loc, inst);
    }
  }

  void populateInstances() {
    for (const auto &rec : elab_.childInstances_) {
      if (rec.decl == nullptr)
        continue;
      const auto &childScope = elab_.scopes_[rec.childScopeId];
      ModuleParamOverrides childOverrides;
      SpecializationKey cKey = makeKeyFromScope(
          *rec.decl, childScope.paramInts, childScope.paramStrs,
          childOverrides);
      std::string targetMod =
          registry_.intern(*rec.decl, rec.mod, cKey, childOverrides);

      StructuredInstance inst;
      inst.baseInstanceName = rec.baseInstName;
      inst.arrayLength = rec.arrayLen;
      inst.arrayIndex = rec.arrayIndex;
      inst.instanceName =
          (rec.arrayIndex >= 0)
              ? (rec.baseInstName + "[" + std::to_string(rec.arrayIndex) + "]")
              : rec.baseInstName;
      inst.declareName = rec.decl->name;
      inst.targetModuleName = std::move(targetMod);
      inst.isInterface = rec.decl->isInterface;
      inst.isExternal = (rec.mod == nullptr);
      inst.clockBinding = childScope.clockSignal;
      inst.resetBinding = childScope.resetSignal;
      inst.loc = rec.loc;
      for (const auto &ep : rec.explicitOverrides) {
        StructuredParam sp;
        sp.name = ep.name;
        sp.isString = ep.isString;
        sp.intVal = ep.intVal;
        sp.strVal = ep.strVal;
        sp.isOverridden = true;
        sp.loc = rec.loc;
        inst.paramOverrides.push_back(std::move(sp));
      }
      populateExternalScopeOverrides(*rec.decl, childScope, rec.loc, inst);
      populateInstancePorts(rec, inst);
      instPrefixToIdx_[rec.instPrefix] = sm_.instances.size();
      sm_.instances.push_back(std::move(inst));
    }
  }

  std::vector<StructuredFormalParam>
  buildFormalParams(const std::vector<std::string> &paramFqs,
                    const std::string &prefix) const {
    std::vector<StructuredFormalParam> out;
    for (const auto &pfq : paramFqs) {
      auto it = elab_.syms_.find(pfq);
      if (it == elab_.syms_.end())
        continue;
      StructuredFormalParam fp;
      fp.name = stripPrefixIfPresent(pfq, prefix);
      fp.width = it->second.width;
      if (it->second.kind == SymbolEntry::Kind::StructVar)
        fp.structTypeName = it->second.structName;
      fp.loc = it->second.loc;
      out.push_back(std::move(fp));
    }
    return out;
  }

  void populateControlPorts() {
    for (const auto &cpFq : elab_.controlPortOrder_) {
      const auto &sym = elab_.syms_.at(cpFq);
      if (sym.declScopeId != 0 || sym.isChildControl)
        continue;
      StructuredControlPort scp;
      scp.name = sym.displayName.empty() ? cpFq : sym.displayName;
      if (sym.kind == SymbolEntry::Kind::FuncIn)
        scp.kind = StructuredControlPort::Kind::FuncIn;
      else if (sym.kind == SymbolEntry::Kind::FuncOut)
        scp.kind = StructuredControlPort::Kind::FuncOut;
      else
        scp.kind = StructuredControlPort::Kind::FuncSelf;
      scp.params = buildFormalParams(sym.funcParams, "");
      if (!sym.funcReturn.empty()) {
        scp.returnPortName = sym.funcReturn;
        auto rit = elab_.syms_.find(sym.funcReturn);
        if (rit != elab_.syms_.end())
          scp.returnWidth = rit->second.width;
      }
      scp.hasBody = sym.funcHasBody;
      scp.loc = sym.loc;
      sm_.controlPorts.push_back(std::move(scp));
    }
    for (const auto &pFq : elab_.procOrder_) {
      const auto &pr = elab_.procs_.at(pFq);
      if (pr.scopeId != 0)
        continue;
      const auto &sym = elab_.syms_.at(pFq);
      StructuredControlPort scp;
      scp.name = sym.displayName.empty() ? pFq : sym.displayName;
      scp.kind = StructuredControlPort::Kind::ProcName;
      scp.params = buildFormalParams(sym.procFormalRegs, "");
      scp.hasBody = sym.procHasBody;
      scp.loc = sym.loc;
      sm_.controlPorts.push_back(std::move(scp));
    }
  }

  static std::string fsmOwnerKindStr(ModuleElaborator::FsmOwner owner) {
    switch (owner) {
    case ModuleElaborator::FsmOwner::Module:
      return "module";
    case ModuleElaborator::FsmOwner::Func:
      return "func";
    case ModuleElaborator::FsmOwner::Proc:
      return "proc";
    case ModuleElaborator::FsmOwner::ParBlock:
      return "block";
    }
    return "module";
  }

  void populateFsmDefs() {
    for (const auto &fsm : elab_.fsms_) {
      if (fsm.scopeId != 0 || fsm.stateNames.empty())
        continue;
      StructuredFsmDef fd;
      fd.name = "__fsm_" + std::to_string(fsm.id);
      fd.ownerKind = fsmOwnerKindStr(fsm.owner);
      fd.ownerName = sm_.baseModuleName;
      fd.initialStateIndex = fsm.initIdx;
      if (fsm.initIdx < fsm.stateNames.size())
        fd.initialState = fsm.stateNames[fsm.initIdx];
      fd.encodingWidth = fsm.width;
      fd.states = fsm.stateNames;
      fd.loc = fsm.loc;
      fsmIdToOutIdx_[static_cast<int>(fsm.id)] = sm_.fsmStates.size();
      sm_.fsmStates.push_back(std::move(fd));
    }
  }

  void resetIntegersForReplay() {
    for (auto &[fq, sym] : elab_.syms_) {
      (void)fq;
      if (sym.kind == SymbolEntry::Kind::Integer) {
        sym.intHasVal = false;
        sym.intVal = 0;
      }
    }
    ++elab_.elabEpoch_;
    elab_.currentFsmId_ = elab_.moduleTopFsmId_;
  }

  std::string currentFsmName() const {
    if (elab_.currentFsmId_ < 0)
      return "";
    return "__fsm_" + std::to_string(elab_.currentFsmId_);
  }

  bool isInitialFsmState(const std::string &stateName) const {
    if (elab_.currentFsmId_ < 0 ||
        static_cast<size_t>(elab_.currentFsmId_) >= elab_.fsms_.size()) {
      return false;
    }
    const auto &fsm = elab_.fsms_[static_cast<size_t>(elab_.currentFsmId_)];
    auto it = fsm.stateIndex.find(stateName);
    return it != fsm.stateIndex.end() && it->second == fsm.initIdx;
  }

  bool isCompileTimeIdentExpr(const ExprAST *e) const {
    if (e->name == "_time" || e->name == "_random")
      return false;
    std::string fq = elab_.resolveIdentReadFq(0, e->name);
    auto it = elab_.syms_.find(fq);
    if (it != elab_.syms_.end())
      return it->second.kind == SymbolEntry::Kind::Integer;
    auto pit = elab_.scopes_[0].paramInts.find(e->name);
    if (pit != elab_.scopes_[0].paramInts.end() && pit->second.has_value())
      return true;
    auto pst = elab_.scopes_[0].paramStrs.find(e->name);
    return pst != elab_.scopes_[0].paramStrs.end() && pst->second.has_value();
  }

  bool exprIsSignalIndependent(const ExprAST *e) const {
    if (e == nullptr || e->kind == ExprAST::Kind::Error)
      return false;
    switch (e->kind) {
    case ExprAST::Kind::UIntLit:
    case ExprAST::Kind::BitsLit:
    case ExprAST::Kind::NamedBitsLit:
    case ExprAST::Kind::RealLit:
    case ExprAST::Kind::StringLit:
      return true;
    case ExprAST::Kind::Ident:
      return isCompileTimeIdentExpr(e);
    case ExprAST::Kind::MemberAccess:
    case ExprAST::Kind::IncDec:
    case ExprAST::Kind::Error:
      return false;
    case ExprAST::Kind::Call:
      return e->callee && e->callee->kind == ExprAST::Kind::Ident &&
             isCompileTimeMathName(e->callee->name) &&
             std::all_of(e->callArgs.begin(), e->callArgs.end(),
                         [this](const CallArgAST &ca) {
                           return exprIsSignalIndependent(ca.expr.get());
                         });
    case ExprAST::Kind::Cond: {
      if (e->children.size() < 3U ||
          !exprIsSignalIndependent(e->children[0].get())) {
        return false;
      }
      const ExprEvalInfo cInfo =
          elab_.analyzeExpr(e->children[0].get(), false, 0);
      if (cInfo.kind != ExprEvalInfo::Kind::UnsizedInt)
        return false;
      const ExprAST *chosen =
          !cInfo.intVal.isZero() ? e->children[1].get() : e->children[2].get();
      return exprIsSignalIndependent(chosen);
    }
    default:
      return std::all_of(e->children.begin(), e->children.end(),
                         [this](const std::unique_ptr<ExprAST> &ch) {
                           return exprIsSignalIndependent(ch.get());
                         });
    }
  }
  bool exprUsesElabOnlyValue(const ExprAST *e) const {
    if (e == nullptr)
      return false;
    if (e->kind == ExprAST::Kind::RealLit ||
        e->kind == ExprAST::Kind::StringLit) {
      return true;
    }
    if (e->kind == ExprAST::Kind::Ident) {
      auto it = elab_.syms_.find(e->name);
      return it != elab_.syms_.end() &&
             it->second.kind == SymbolEntry::Kind::Integer;
    }
    if (e->kind == ExprAST::Kind::Call && e->callee &&
        e->callee->kind == ExprAST::Kind::Ident &&
        isCompileTimeMathName(e->callee->name)) {
      return true;
    }
    if (exprUsesElabOnlyValue(e->callee.get()))
      return true;
    return std::any_of(e->children.begin(), e->children.end(),
                       [this](const std::unique_ptr<ExprAST> &ch) {
                         return exprUsesElabOnlyValue(ch.get());
                       }) ||
           std::any_of(e->callArgs.begin(), e->callArgs.end(),
                       [this](const CallArgAST &ca) {
                         return exprUsesElabOnlyValue(ca.expr.get());
                       });
  }

  static std::shared_ptr<StructuredExpr>
  makeIntConstExpr(const FeAPInt &val, unsigned hintWidth, const SourceLoc &loc,
                   const std::string &rawText = "") {
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Const;
    node->loc = loc;
    node->isUnsized = true;
    node->radix = 10;
    node->isSigned = val.isNegative();
    unsigned minBits = std::max(1U, val.getActiveBits());
    node->width = (hintWidth > 0) ? hintWidth : std::max(32U, minBits);
    if (val.getSignificantBits() <= 64)
      node->intVal = val.getSExtValue();
    node->rawText = rawText.empty() ? std::to_string(node->intVal) : rawText;
    node->hexVal = apIntToHex(val.sextOrTrunc(node->width));
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateIdentExpr(const ExprAST *e, const ExprEvalInfo &info,
                     unsigned hintWidth) {
    if (e->name == "_time" || e->name == "_random") {
      auto node = std::make_shared<StructuredExpr>();
      node->kind = StructuredExpr::Kind::SignalRef;
      node->refKind = StructuredExpr::RefKind::SimBuiltin;
      node->name = e->name;
      node->width = (e->name == "_time") ? 64U : 32U;
      node->loc = e->loc;
      return node;
    }
    std::string fq = elab_.resolveIdentReadFq(0, e->name);
    auto it = elab_.syms_.find(fq);
    if (it == elab_.syms_.end()) {
      auto pit = elab_.scopes_[0].paramInts.find(e->name);
      if (pit != elab_.scopes_[0].paramInts.end()) {
        const std::optional<int32_t> &optParam = pit->second;
        if (optParam.has_value()) {
          int32_t pVal = *optParam;
          auto node = std::make_shared<StructuredExpr>();
          node->kind = StructuredExpr::Kind::ParamRef;
          node->name = e->name;
          node->intVal = pVal;
          node->isSigned = (pVal < 0);
          unsigned minBits = std::max(1U, info.intVal.getActiveBits());
          node->width = (hintWidth > 0) ? hintWidth : std::max(32U, minBits);
          node->hexVal = apIntToHex(info.intVal.sextOrTrunc(node->width));
          node->loc = e->loc;
          return node;
        }
      }
      return makeIntConstExpr(FeAPInt(256, 0), hintWidth, e->loc, e->name);
    }
    const auto &sym = it->second;
    if (sym.kind == SymbolEntry::Kind::Integer)
      return makeIntConstExpr(info.intVal, hintWidth, e->loc);

    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::SignalRef;
    node->name = sym.displayName.empty() ? fq : sym.displayName;
    node->width = sym.width;
    node->loc = e->loc;
    switch (sym.kind) {
    case SymbolEntry::Kind::Input:
    case SymbolEntry::Kind::Output:
    case SymbolEntry::Kind::Inout:
      node->refKind = StructuredExpr::RefKind::Port;
      break;
    case SymbolEntry::Kind::Reg:
      node->refKind = StructuredExpr::RefKind::Reg;
      break;
    case SymbolEntry::Kind::Variable:
      node->refKind = StructuredExpr::RefKind::Variable;
      break;
    case SymbolEntry::Kind::StructVar:
      node->refKind = sym.structIsReg ? StructuredExpr::RefKind::StructReg
                                      : StructuredExpr::RefKind::StructWire;
      node->structTypeName = sym.structName;
      break;
    case SymbolEntry::Kind::FuncIn:
    case SymbolEntry::Kind::FuncOut:
    case SymbolEntry::Kind::FuncSelf:
    case SymbolEntry::Kind::ProcName:
      node->refKind = StructuredExpr::RefKind::ControlPort;
      break;
    default:
      node->refKind = StructuredExpr::RefKind::Wire;
      break;
    }
    return node;
  }

  std::string lookupStructuredInstanceName(const std::string &instPrefix,
                                           const std::string &accessedPort,
                                           const std::string &invokedMethod) {
    auto it = instPrefixToIdx_.find(instPrefix);
    if (it == instPrefixToIdx_.end())
      return instPrefix;
    auto &inst = sm_.instances[it->second];
    if (!accessedPort.empty())
      pushUniqueStr(inst.accessedPorts, accessedPort);
    if (!invokedMethod.empty())
      pushUniqueStr(inst.invokedMethods, invokedMethod);
    return inst.instanceName;
  }

  std::shared_ptr<StructuredExpr>
  translateStructElemBase(const ExprAST *base, const ResolvedStructElem &rs) {
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::SignalRef;
    node->refKind = rs.isReg ? StructuredExpr::RefKind::StructReg
                             : StructuredExpr::RefKind::StructWire;
    node->structTypeName = rs.layout->name;
    node->width = rs.layout->totalWidth;
    node->loc = base->loc;
    if (base->kind == ExprAST::Kind::BitSelect && base->children.size() == 2) {
      node->name = base->children[0]->name;
      auto idx = elab_.evalConstIntExpr(base->children[1].get(), 0);
      node->arrayIndex = idx ? static_cast<int>(*idx) : 0;
    } else {
      node->name = base->name;
    }
    return node;
  }

  std::shared_ptr<StructuredExpr> translateMemberAccessExpr(const ExprAST *e) {
    const ExprAST *base = e->children[0].get();
    if (const auto *castLayout = elab_.tryGetCompatStructCast(base)) {
      const auto *ml = castLayout->findMember(e->name);
      if (ml != nullptr) {
        auto node = std::make_shared<StructuredExpr>();
        node->kind = StructuredExpr::Kind::StructMember;
        node->structTypeName = castLayout->name;
        node->memberName = ml->name;
        node->msb = ml->msb;
        node->lsb = ml->lsb;
        node->width = ml->width;
        node->loc = e->loc;
        node->args.push_back(translateExpr(base, castLayout->totalWidth));
        return node;
      }
    }
    auto rc = elab_.tryResolveChildExpr(base, 0, /*emitDiag=*/false);
    if (rc.valid) {
      std::string memberFq = rc.instPrefix + "__" + e->name;
      const auto &sym = elab_.syms_.at(memberFq);
      bool isCtrl = (sym.kind == SymbolEntry::Kind::FuncIn ||
                     sym.kind == SymbolEntry::Kind::FuncOut);
      std::string instName = lookupStructuredInstanceName(
          rc.instPrefix, isCtrl ? "" : e->name, isCtrl ? e->name : "");
      auto node = std::make_shared<StructuredExpr>();
      node->kind = StructuredExpr::Kind::SubmodulePortRef;
      node->instanceName = std::move(instName);
      node->memberName = e->name;
      node->name = e->name;
      node->isControlPort = isCtrl;
      node->width = sym.width;
      node->loc = e->loc;
      return node;
    }
    auto rs = elab_.tryResolveStructElem(base, 0, /*emitDiag=*/false);
    if (rs.valid && rs.layout != nullptr) {
      const auto *ml = rs.layout->findMember(e->name);
      if (ml != nullptr) {
        auto node = std::make_shared<StructuredExpr>();
        node->kind = StructuredExpr::Kind::StructMember;
        node->structTypeName = rs.layout->name;
        node->memberName = ml->name;
        node->msb = ml->msb;
        node->lsb = ml->lsb;
        node->width = ml->width;
        node->loc = e->loc;
        node->args.push_back(translateStructElemBase(base, rs));
        return node;
      }
    }
    return makeIntConstExpr(FeAPInt(256, 0), 1, e->loc);
  }

  std::vector<StructuredCallArg>
  translateBoundControlArgs(const ExprAST *callE,
                            const std::vector<std::string> &formalFqs,
                            const std::string &prefix) {
    std::vector<StructuredCallArg> out;
    bool hasNamed = false;
    for (const auto &ca : callE->callArgs) {
      if (!ca.paramName.empty())
        hasNamed = true;
    }
    if (hasNamed) {
      std::unordered_map<std::string, const CallArgAST *> byName;
      for (const auto &ca : callE->callArgs)
        byName[ca.paramName] = &ca;
      for (const auto &pfq : formalFqs) {
        std::string raw = stripPrefixIfPresent(pfq, prefix);
        auto it = byName.find(raw);
        if (it == byName.end())
          continue;
        unsigned pw = elab_.syms_.count(pfq) ? elab_.syms_.at(pfq).width : 1U;
        out.push_back(
            {raw, pw, translateExpr(it->second->expr.get(), pw), it->second->loc});
      }
      return out;
    }
    size_t cnt = std::min(callE->callArgs.size(), formalFqs.size());
    for (size_t i = 0; i < cnt; ++i) {
      const std::string &pfq = formalFqs[i];
      std::string raw = stripPrefixIfPresent(pfq, prefix);
      unsigned pw = elab_.syms_.count(pfq) ? elab_.syms_.at(pfq).width : 1U;
      out.push_back({raw, pw, translateExpr(callE->callArgs[i].expr.get(), pw),
                     callE->callArgs[i].loc});
    }
    return out;
  }

  void recordProcWaitIfApplicable(const std::string &procName, bool isInvoke) {
    if (!isInvoke && activeSeq_ != nullptr && activeSeq_->inNonProcSeq &&
        activeSeq_->stepWaitedProc.empty()) {
      activeSeq_->stepWaitedProc = procName;
    }
  }

  std::shared_ptr<StructuredExpr>
  translateNonFuncCallExpr(const ExprAST *e, const NonFuncCallInfo &nfc) {
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Call;
    node->width = 1;
    node->loc = e->loc;
    if (nfc.kind == NonFuncCallInfo::Kind::StateCall) {
      node->callKind = StructuredExpr::CallKind::StateTransition;
      node->name = nfc.target;
      return node;
    }
    const auto &pSym = elab_.syms_.at(nfc.target);
    bool isInv = (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke);
    node->callKind = isInv ? StructuredExpr::CallKind::ProcInvoke
                           : StructuredExpr::CallKind::ProcCall;
    node->name = pSym.displayName.empty() ? nfc.target : pSym.displayName;
    node->callArgs = translateBoundControlArgs(e, pSym.procFormalRegs, "");
    recordProcWaitIfApplicable(node->name, isInv);
    return node;
  }

  std::shared_ptr<StructuredExpr> translateCallExpr(const ExprAST *e,
                                                    const ExprEvalInfo &info) {
    if (const auto *layout = elab_.tryGetCompatStructCast(e)) {
      auto node = std::make_shared<StructuredExpr>();
      node->kind = StructuredExpr::Kind::Call;
      node->callKind = StructuredExpr::CallKind::StructCast;
      node->name = layout->name;
      node->structTypeName = layout->name;
      node->width = layout->totalWidth;
      node->loc = e->loc;
      if (!e->callArgs.empty()) {
        node->args.push_back(
            translateExpr(e->callArgs[0].expr.get(), layout->totalWidth));
      }
      return node;
    }
    if (e->callee && e->callee->kind == ExprAST::Kind::Ident &&
        e->callee->name == "_time") {
      auto node = std::make_shared<StructuredExpr>();
      node->kind = StructuredExpr::Kind::Call;
      node->callKind = StructuredExpr::CallKind::BuiltinTime;
      node->name = "_time";
      node->width = 64;
      node->loc = e->loc;
      return node;
    }
    auto nfc = elab_.classifyNonFuncCall(e, 0);
    if (nfc.kind != NonFuncCallInfo::Kind::None)
      return translateNonFuncCallExpr(e, nfc);

    auto fqOpt = elab_.resolveCalleeFq(e, 0, /*emitDiag=*/false);
    if (!fqOpt || !elab_.syms_.count(*fqOpt))
      return makeIntConstExpr(FeAPInt(256, 0), 1, e->loc);

    const auto &sym = elab_.syms_.at(*fqOpt);
    const std::string &prefix = elab_.scopes_[sym.declScopeId].prefix;
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Call;
    node->width = info.w.s;
    node->loc = e->loc;
    node->name = sym.displayName;
    if (!sym.funcReturn.empty())
      node->returnSignalName = stripPrefixIfPresent(sym.funcReturn, prefix);
    if (sym.isChildControl && e->callee &&
        e->callee->kind == ExprAST::Kind::MemberAccess) {
      auto rc =
          elab_.tryResolveChildExpr(e->callee->children[0].get(), 0, false);
      node->callKind = StructuredExpr::CallKind::SubmoduleFuncIn;
      node->instanceName =
          lookupStructuredInstanceName(rc.instPrefix, "", sym.displayName);
    } else if (sym.kind == SymbolEntry::Kind::FuncOut) {
      node->callKind = StructuredExpr::CallKind::FuncOut;
    } else if (sym.kind == SymbolEntry::Kind::FuncIn) {
      node->callKind = StructuredExpr::CallKind::FuncIn;
    } else {
      node->callKind = StructuredExpr::CallKind::FuncSelf;
    }
    node->callArgs = translateBoundControlArgs(e, sym.funcParams, prefix);
    return node;
  }

  std::shared_ptr<StructuredExpr> translateBitSelectExpr(const ExprAST *e) {
    if (e->children[0]->kind == ExprAST::Kind::Ident) {
      auto mit = elab_.syms_.find(e->children[0]->name);
      if (mit != elab_.syms_.end() &&
          mit->second.kind == SymbolEntry::Kind::Mem) {
        unsigned minAddrW =
            std::max(1U, log2Ceil32(std::max(2U, mit->second.memDepth)));
        const ExprEvalInfo idxInfo =
            elab_.analyzeExpr(e->children[1].get(), false, 0);
        if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt &&
            !idxInfo.intVal.isNegative()) {
          minAddrW = std::max(minAddrW, idxInfo.intVal.getActiveBits());
        }
        auto node = std::make_shared<StructuredExpr>();
        node->kind = StructuredExpr::Kind::MemRead;
        node->name = mit->second.displayName;
        node->width = mit->second.width;
        node->loc = e->loc;
        node->args.push_back(translateExpr(e->children[1].get(), minAddrW));
        return node;
      }
    }
    auto rs = elab_.tryResolveStructElem(e, 0, /*emitDiag=*/false);
    if (rs.valid && rs.layout != nullptr)
      return translateStructElemBase(e, rs);

    const ExprEvalInfo baseInfo =
        elab_.analyzeExpr(e->children[0].get(), false, 0);
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::BitSelect;
    node->width = 1;
    node->loc = e->loc;
    node->args.push_back(translateExpr(e->children[0].get(), baseInfo.w.s));
    auto cIdx = elab_.evalConstIntExpr(e->children[1].get(), 0);
    if (cIdx.has_value() && *cIdx >= 0) {
      node->hasConstIndex = true;
      node->constIndex = static_cast<unsigned>(*cIdx);
      node->args.push_back(makeIntConstExpr(
          FeAPInt(256, static_cast<uint64_t>(*cIdx)), 32,
          e->children[1]->loc));
    } else {
      const ExprEvalInfo idxInfo =
          elab_.analyzeExpr(e->children[1].get(), false, 0);
      node->args.push_back(translateExpr(e->children[1].get(), idxInfo.w.s));
    }
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateSliceExpr(const ExprAST *e, const ExprEvalInfo &info) {
    const ExprEvalInfo baseInfo =
        elab_.analyzeExpr(e->children[0].get(), false, 0);
    auto i1 = elab_.evalConstIntExpr(e->children[1].get(), 0);
    auto i2 = elab_.evalConstIntExpr(e->children[2].get(), 0);
    unsigned b1 = (i1 && *i1 >= 0) ? static_cast<unsigned>(*i1) : 0U;
    unsigned b2 = (i2 && *i2 >= 0) ? static_cast<unsigned>(*i2) : 0U;
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Slice;
    node->leftIdx = b1;
    node->rightIdx = b2;
    node->msb = std::max(b1, b2);
    node->lsb = std::min(b1, b2);
    node->isReversed = (b1 < b2);
    node->width = info.w.s;
    node->loc = e->loc;
    node->args.push_back(translateExpr(e->children[0].get(), baseInfo.w.s));
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateLiteralExpr(const ExprAST *e, const ExprEvalInfo &info,
                       unsigned hintWidth) {
    if (e->kind == ExprAST::Kind::UIntLit)
      return makeIntConstExpr(info.intVal, hintWidth, e->loc, e->uintText);

    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Const;
    node->loc = e->loc;
    if (e->kind == ExprAST::Kind::BitsLit) {
      node->width = e->bitWidth;
      node->radix = 16;
      node->hexVal = e->hexVal;
      node->zMaskHex = e->zMaskHex.empty() ? "0" : e->zMaskHex;
      node->hasZ = e->hasZ;
      return node;
    }
    if (e->kind == ExprAST::Kind::NamedBitsLit) {
      node->width = info.w.s;
      node->radix = e->namedRadix;
      node->rawText = e->uintText;
      decodeNamedBitsDigits(info.w.s, e->namedRadix, e->uintText, node->hexVal,
                            node->zMaskHex, node->hasZ);
      if (node->zMaskHex.empty())
        node->zMaskHex = "0";
      return node;
    }
    return makeIntConstExpr(info.intVal, hintWidth, e->loc, e->name);
  }

  static unsigned resolveContextExprWidth(const ExprEvalInfo &info,
                                          unsigned hintWidth) {
    if (info.kind == ExprEvalInfo::Kind::SizedSig)
      return std::max({1U, hintWidth, info.w.s});
    return std::max(1U, hintWidth > 0U ? hintWidth : 32U);
  }

  static unsigned resolveComparisonOperandWidth(const ExprEvalInfo &lInfo,
                                                const ExprEvalInfo &rInfo,
                                                bool lInt, bool rInt) {
    unsigned rawCmpW = std::max(lInfo.w.s, rInfo.w.s);
    if (lInt && rInt)
      rawCmpW = 32U;
    else if (rInt)
      rawCmpW = lInfo.w.s;
    else if (lInt)
      rawCmpW = rInfo.w.s;
    return std::max(1U, rawCmpW);
  }

  std::shared_ptr<StructuredExpr>
  translateBinaryExpr(const ExprAST *e, const ExprEvalInfo &info,
                      unsigned hintWidth) {
    const ExprAST *lAst = e->children[0].get();
    const ExprAST *rAst = e->children[1].get();
    const ExprEvalInfo lInfo = elab_.analyzeExpr(lAst, false, 0);
    const ExprEvalInfo rInfo = elab_.analyzeExpr(rAst, false, 0);
    const bool lInt = (lInfo.kind == ExprEvalInfo::Kind::UnsizedInt);
    const bool rInt = (rInfo.kind == ExprEvalInfo::Kind::UnsizedInt);

    unsigned outW = 0U;
    unsigned lHint = 0U;
    unsigned rHint = 0U;
    switch (e->binaryOp) {
    case BinaryOpKind::Add:
    case BinaryOpKind::Sub:
    case BinaryOpKind::Mul:
    case BinaryOpKind::BitAnd:
    case BinaryOpKind::BitOr:
    case BinaryOpKind::BitXor:
    case BinaryOpKind::Div:
    case BinaryOpKind::Mod:
      outW = resolveContextExprWidth(info, hintWidth);
      lHint = outW;
      rHint = outW;
      break;
    case BinaryOpKind::Shl:
    case BinaryOpKind::Shr: {
      const unsigned ctxW = resolveContextExprWidth(info, hintWidth);
      if (rInt && rInfo.intVal.isNegative())
        return makeIntConstExpr(FeAPInt(256, 0), ctxW, e->loc);
      outW = (rInt && info.kind == ExprEvalInfo::Kind::SizedSig)
                 ? std::max(1U, info.w.s)
                 : ctxW;
      lHint = outW;
      rHint = rInt ? std::max({1U, outW, rInfo.intVal.getActiveBits()})
                   : rInfo.w.s;
      break;
    }
    case BinaryOpKind::Eq:
    case BinaryOpKind::Ne:
    case BinaryOpKind::Lt:
    case BinaryOpKind::Le:
    case BinaryOpKind::Gt:
    case BinaryOpKind::Ge: {
      const unsigned cmpW =
          resolveComparisonOperandWidth(lInfo, rInfo, lInt, rInt);
      lHint = lInt ? cmpW : lInfo.w.s;
      rHint = rInt ? cmpW : rInfo.w.s;
      outW = 1U;
      break;
    }
    case BinaryOpKind::LogAnd:
    case BinaryOpKind::LogOr:
      // @req NSX-2.3-018
      lHint = lInt ? 0U : lInfo.w.s;
      rHint = rInt ? 0U : rInfo.w.s;
      outW = 1U;
      break;
    }

    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Binary;
    node->binaryOp = e->binaryOp;
    node->width = std::max(1U, outW);
    node->loc = e->loc;
    node->args.push_back(translateExpr(lAst, lHint));
    node->args.push_back(translateExpr(rAst, rHint));
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateCondExpr(const ExprAST *e, const ExprEvalInfo &info,
                    unsigned hintWidth) {
    const ExprAST *cAst = e->children[0].get();
    const ExprEvalInfo cInfo = elab_.analyzeExpr(cAst, false, 0);
    if (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt &&
        exprIsSignalIndependent(cAst) && exprUsesElabOnlyValue(cAst)) {
      const ExprAST *chosen =
          !cInfo.intVal.isZero() ? e->children[1].get() : e->children[2].get();
      return translateExpr(chosen, hintWidth);
    }
    unsigned outW = resolveContextExprWidth(info, hintWidth);
    // @req NSX-2.3-018
    unsigned cw =
        (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 0U : cInfo.w.s;
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Ternary;
    node->width = std::max(1U, outW);
    node->loc = e->loc;
    node->args.push_back(translateExpr(cAst, cw));
    node->args.push_back(translateExpr(e->children[1].get(), node->width));
    node->args.push_back(translateExpr(e->children[2].get(), node->width));
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateWidthCastExpr(const ExprAST *e, const ExprEvalInfo &info) {
    const ExprAST *valAst =
        (e->children.size() == 2) ? e->children[1].get() : e->children[0].get();
    const ExprEvalInfo sub = elab_.analyzeExpr(valAst, false, 0);
    unsigned cw = std::max(1U, info.w.s);
    unsigned srcW = (sub.kind == ExprEvalInfo::Kind::UnsizedInt) ? cw : sub.w.s;
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::WidthCast;
    node->width = cw;
    node->isSigned = e->isSignedCast;
    node->loc = e->loc;
    node->args.push_back(translateExpr(valAst, srcW));
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateConcatOrReplicateExpr(const ExprAST *e, const ExprEvalInfo &info) {
    auto node = std::make_shared<StructuredExpr>();
    node->width = info.w.s;
    node->loc = e->loc;
    if (e->kind == ExprAST::Kind::Concat) {
      node->kind = StructuredExpr::Kind::Concat;
      for (const auto &ch : e->children) {
        const ExprEvalInfo ci = elab_.analyzeExpr(ch.get(), false, 0);
        node->args.push_back(translateExpr(ch.get(), ci.w.s));
      }
      return node;
    }
    auto cnt = elab_.evalConstIntExpr(e->children[0].get(), 0);
    const ExprEvalInfo ei =
        elab_.analyzeExpr(e->children[1].get(), false, 0);
    node->kind = StructuredExpr::Kind::Replicate;
    node->replicateCount =
        (cnt && *cnt > 0) ? static_cast<unsigned>(*cnt) : 1U;
    node->args.push_back(translateExpr(e->children[1].get(), ei.w.s));
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateUnaryExpr(const ExprAST *e, const ExprEvalInfo &info,
                     unsigned hintWidth) {
    const ExprAST *subAst = e->children[0].get();
    const ExprEvalInfo subInfo = elab_.analyzeExpr(subAst, false, 0);
    const bool isWidthContextUnary = (e->unaryOp == UnaryOpKind::Negate ||
                                      e->unaryOp == UnaryOpKind::Plus ||
                                      e->unaryOp == UnaryOpKind::BitNot);
    unsigned outW = 1U;
    // @req NSX-2.3-018
    unsigned subHint =
        (subInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 0U : subInfo.w.s;
    if (isWidthContextUnary) {
      outW = resolveContextExprWidth(info, hintWidth);
      subHint = outW;
    }
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::Unary;
    node->unaryOp = e->unaryOp;
    node->width = std::max(1U, outW);
    node->loc = e->loc;
    node->args.push_back(translateExpr(subAst, subHint));
    return node;
  }

  std::shared_ptr<StructuredExpr>
  translateIncDecExpr(const ExprAST *e, const ExprEvalInfo &info) {
    auto node = std::make_shared<StructuredExpr>();
    node->kind = StructuredExpr::Kind::IncDec;
    node->incDecOp = e->incDecOp;
    node->name = e->name;
    node->width = info.w.s;
    node->loc = e->loc;
    return node;
  }

  bool shouldFoldElabOnlyExpr(const ExprAST *e,
                              const ExprEvalInfo &info) const {
    if (info.kind != ExprEvalInfo::Kind::UnsizedInt)
      return false;
    if (e->kind == ExprAST::Kind::Ident || e->kind == ExprAST::Kind::UIntLit ||
        e->kind == ExprAST::Kind::Cond) {
      return false;
    }
    return exprIsSignalIndependent(e);
  }

  std::shared_ptr<StructuredExpr> translateExpr(const ExprAST *e,
                                                unsigned hintWidth = 0) {
    if (e == nullptr || e->kind == ExprAST::Kind::Error)
      return makeIntConstExpr(FeAPInt(256, 0), hintWidth, sm_.loc);

    const ExprEvalInfo info = elab_.analyzeExpr(e, false, 0);
    if (info.kind == ExprEvalInfo::Kind::Invalid)
      return makeIntConstExpr(FeAPInt(256, 0), hintWidth, e->loc);
    if (shouldFoldElabOnlyExpr(e, info))
      return makeIntConstExpr(info.intVal, hintWidth, e->loc);

    switch (e->kind) {
    case ExprAST::Kind::Ident:
      return translateIdentExpr(e, info, hintWidth);
    case ExprAST::Kind::MemberAccess:
      return translateMemberAccessExpr(e);
    case ExprAST::Kind::Call:
      return translateCallExpr(e, info);
    case ExprAST::Kind::BitSelect:
      return translateBitSelectExpr(e);
    case ExprAST::Kind::Slice:
      return translateSliceExpr(e, info);
    case ExprAST::Kind::UIntLit:
    case ExprAST::Kind::BitsLit:
    case ExprAST::Kind::NamedBitsLit:
    case ExprAST::Kind::StringLit:
    case ExprAST::Kind::RealLit:
      return translateLiteralExpr(e, info, hintWidth);
    case ExprAST::Kind::WidthCast:
      return translateWidthCastExpr(e, info);
    case ExprAST::Kind::Concat:
    case ExprAST::Kind::Replicate:
      return translateConcatOrReplicateExpr(e, info);
    case ExprAST::Kind::Unary:
      return translateUnaryExpr(e, info, hintWidth);
    case ExprAST::Kind::Binary:
      return translateBinaryExpr(e, info, hintWidth);
    case ExprAST::Kind::Cond:
      return translateCondExpr(e, info, hintWidth);
    case ExprAST::Kind::IncDec:
      return translateIncDecExpr(e, info);
    case ExprAST::Kind::Error:
      break;
    }
    return makeIntConstExpr(FeAPInt(256, 0), hintWidth, e->loc);
  }

  bool resolveTargetExpr(const ExprAST *lhs, const SourceLoc &fallbackLoc,
                         StructuredAssignTarget &out, bool &isVarOut) {
    isVarOut = false;
    if (lhs == nullptr)
      return false;
    if (lhs->kind == ExprAST::Kind::Ident)
      return resolveIdentTarget(lhs->name, lhs->loc, out, isVarOut);
    if (lhs->kind == ExprAST::Kind::MemberAccess && !lhs->children.empty())
      return resolveMemberTarget(lhs, out);
    if (lhs->kind == ExprAST::Kind::BitSelect && lhs->children.size() == 2 &&
        lhs->children[0]->kind == ExprAST::Kind::Ident) {
      return resolveIndexedTarget(lhs, out, isVarOut);
    }
    if (lhs->kind == ExprAST::Kind::Slice && lhs->children.size() == 3 &&
        lhs->children[0]->kind == ExprAST::Kind::Ident) {
      return resolveVariableSliceTarget(lhs, out, isVarOut);
    }
    (void)fallbackLoc;
    return false;
  }

  bool resolveIdentTarget(const std::string &name, const SourceLoc &loc,
                          StructuredAssignTarget &out, bool &isVarOut) {
    auto it = elab_.syms_.find(name);
    if (it == elab_.syms_.end())
      return false;
    const auto &sym = it->second;
    out.name = sym.displayName.empty() ? name : sym.displayName;
    out.width = sym.width;
    out.loc = loc;
    if (sym.kind == SymbolEntry::Kind::StructVar) {
      out.kind = StructuredAssignTarget::Kind::WholeStruct;
      out.structTypeName = sym.structName;
      return true;
    }
    out.kind = StructuredAssignTarget::Kind::Signal;
    isVarOut = (sym.kind == SymbolEntry::Kind::Variable);
    return true;
  }

  bool resolveMemberTarget(const ExprAST *lhs, StructuredAssignTarget &out) {
    const ExprAST *base = lhs->children[0].get();
    auto rc = elab_.tryResolveChildExpr(base, 0, false);
    if (rc.valid) {
      std::string childFq = rc.instPrefix + "__" + lhs->name;
      auto mit = elab_.syms_.find(childFq);
      if (mit == elab_.syms_.end())
        return false;
      out.kind = StructuredAssignTarget::Kind::SubmodulePort;
      out.instanceName =
          lookupStructuredInstanceName(rc.instPrefix, lhs->name, "");
      out.memberName = lhs->name;
      out.name = lhs->name;
      out.width = mit->second.width;
      out.loc = lhs->loc;
      return true;
    }
    auto rs = elab_.tryResolveStructElem(base, 0, false);
    if (rs.valid && rs.layout != nullptr) {
      const auto *ml = rs.layout->findMember(lhs->name);
      if (ml == nullptr)
        return false;
      out.kind = StructuredAssignTarget::Kind::StructMember;
      out.structTypeName = rs.layout->name;
      out.memberName = ml->name;
      out.msb = ml->msb;
      out.lsb = ml->lsb;
      out.width = ml->width;
      out.loc = lhs->loc;
      if (base->kind == ExprAST::Kind::BitSelect && base->children.size() == 2) {
        out.name = base->children[0]->name;
        auto idx = elab_.evalConstIntExpr(base->children[1].get(), 0);
        out.arrayIndex = idx ? static_cast<int>(*idx) : 0;
      } else {
        out.name = base->name;
      }
      return true;
    }
    return false;
  }

  bool resolveIndexedTarget(const ExprAST *lhs, StructuredAssignTarget &out,
                            bool &isVarOut) {
    const std::string &baseName = lhs->children[0]->name;
    auto it = elab_.syms_.find(baseName);
    if (it == elab_.syms_.end())
      return false;
    const auto &sym = it->second;
    out.name = sym.displayName.empty() ? baseName : sym.displayName;
    out.loc = lhs->loc;
    if (sym.kind == SymbolEntry::Kind::Mem) {
      unsigned minAddrW =
          std::max(1U, log2Ceil32(std::max(2U, sym.memDepth)));
      const ExprEvalInfo idxInfo =
          elab_.analyzeExpr(lhs->children[1].get(), false, 0);
      if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt &&
          !idxInfo.intVal.isNegative()) {
        minAddrW = std::max(minAddrW, idxInfo.intVal.getActiveBits());
      }
      out.kind = StructuredAssignTarget::Kind::MemWord;
      out.width = sym.width;
      out.indexExpr = translateExpr(lhs->children[1].get(), minAddrW);
      return true;
    }
    if (sym.kind == SymbolEntry::Kind::StructVar && sym.structArrayLen > 0) {
      auto idx = elab_.evalConstIntExpr(lhs->children[1].get(), 0);
      out.kind = StructuredAssignTarget::Kind::WholeStruct;
      out.structTypeName = sym.structName;
      out.arrayIndex = idx ? static_cast<int>(*idx) : 0;
      out.width = sym.width;
      return true;
    }
    if (sym.kind == SymbolEntry::Kind::Variable) {
      auto idx = elab_.evalConstIntExpr(lhs->children[1].get(), 0);
      unsigned bitIdx = (idx && *idx >= 0) ? static_cast<unsigned>(*idx) : 0U;
      out.kind = StructuredAssignTarget::Kind::VariableBitSelect;
      out.msb = bitIdx;
      out.lsb = bitIdx;
      out.width = 1;
      out.indexExpr = makeIntConstExpr(FeAPInt(256, bitIdx), 32,
                                       lhs->children[1]->loc);
      isVarOut = true;
      return true;
    }
    return false;
  }

  bool resolveVariableSliceTarget(const ExprAST *lhs,
                                  StructuredAssignTarget &out,
                                  bool &isVarOut) {
    const std::string &baseName = lhs->children[0]->name;
    auto it = elab_.syms_.find(baseName);
    if (it == elab_.syms_.end() ||
        it->second.kind != SymbolEntry::Kind::Variable) {
      return false;
    }
    auto i1 = elab_.evalConstIntExpr(lhs->children[1].get(), 0);
    auto i2 = elab_.evalConstIntExpr(lhs->children[2].get(), 0);
    unsigned b1 = (i1 && *i1 >= 0) ? static_cast<unsigned>(*i1) : 0U;
    unsigned b2 = (i2 && *i2 >= 0) ? static_cast<unsigned>(*i2) : 0U;
    out.kind = StructuredAssignTarget::Kind::VariableSlice;
    out.name = it->second.displayName.empty() ? baseName : it->second.displayName;
    out.msb = std::max(b1, b2);
    out.lsb = std::min(b1, b2);
    out.isReversedSlice = (b1 < b2);
    out.width = out.msb - out.lsb + 1U;
    out.loc = lhs->loc;
    isVarOut = true;
    return true;
  }

  void translateUnpackAssign(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto node = std::make_shared<StructuredStmt>();
    node->kind = st->isSync ? StructuredStmt::Kind::RegAssign
                            : StructuredStmt::Kind::ContinuousAssign;
    node->isUnpack = true;
    node->loc = st->loc;
    unsigned totalW = 0;
    for (const auto &te : st->lhsUnpackTargets) {
      StructuredAssignTarget tgt;
      bool dummyVar = false;
      if (resolveTargetExpr(te.get(), st->loc, tgt, dummyVar)) {
        totalW += tgt.width;
        node->unpackTargets.push_back(std::move(tgt));
      }
    }
    node->rhs = translateExpr(st->rhs.get(), totalW);
    outList.push_back(std::move(node));
  }

  void translateAssignStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    if (st->isLhsUnpack) {
      translateUnpackAssign(st, outList);
      return;
    }
    const ExprAST *lhs = st->lhsExpr.get();
    std::string rawIdent =
        (lhs && lhs->kind == ExprAST::Kind::Ident) ? lhs->name : st->lhsName;
    if (!st->isSync && (!lhs || lhs->kind == ExprAST::Kind::Ident)) {
      auto iit = elab_.syms_.find(rawIdent);
      if (iit != elab_.syms_.end() &&
          iit->second.kind == SymbolEntry::Kind::Integer) {
        auto rInfo = elab_.analyzeExpr(st->rhs.get(), false, 0);
        if (rInfo.kind == ExprEvalInfo::Kind::UnsizedInt) {
          iit->second.intHasVal = true;
          iit->second.intAssignedByStmt = true;
          iit->second.intVal =
              static_cast<int32_t>(rInfo.intVal.trunc(32).getSExtValue());
          ++elab_.elabEpoch_;
        }
        return;
      }
    }
    StructuredAssignTarget tgt;
    bool isVar = false;
    bool ok = lhs ? resolveTargetExpr(lhs, st->loc, tgt, isVar)
                  : resolveIdentTarget(st->lhsName, st->lhsLoc, tgt, isVar);
    if (!ok)
      return;
    auto node = std::make_shared<StructuredStmt>();
    if (isVar)
      node->kind = StructuredStmt::Kind::VarAssign;
    else if (st->isSync)
      node->kind = StructuredStmt::Kind::RegAssign;
    else
      node->kind = StructuredStmt::Kind::ContinuousAssign;
    node->target = std::move(tgt);
    node->rhs = translateExpr(st->rhs.get(), node->target.width);
    node->loc = st->loc;
    outList.push_back(std::move(node));
  }

  void translateIncDecStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    if (!st->incDecExpr || st->incDecExpr->name == "<invalid>")
      return;
    const std::string &nm = st->incDecExpr->name;
    bool isInc = (st->incDecExpr->incDecOp == IncDecKind::PreInc ||
                  st->incDecExpr->incDecOp == IncDecKind::PostInc);
    auto it = elab_.syms_.find(nm);
    if (it == elab_.syms_.end())
      return;
    if (it->second.kind == SymbolEntry::Kind::Integer) {
      int32_t delta = isInc ? 1 : -1;
      it->second.intVal = static_cast<int32_t>(
          static_cast<uint32_t>(it->second.intVal) +
          static_cast<uint32_t>(delta));
      ++elab_.elabEpoch_;
      return;
    }
    StructuredAssignTarget tgt;
    bool isVar = false;
    if (!resolveIdentTarget(nm, st->loc, tgt, isVar))
      return;
    auto lhsRef = std::make_shared<StructuredExpr>();
    lhsRef->kind = StructuredExpr::Kind::SignalRef;
    lhsRef->name = tgt.name;
    lhsRef->width = tgt.width;
    lhsRef->loc = st->loc;
    if (isVar) {
      lhsRef->refKind = StructuredExpr::RefKind::Variable;
    } else if (it->second.kind == SymbolEntry::Kind::StructVar) {
      lhsRef->refKind = StructuredExpr::RefKind::StructReg;
      lhsRef->structTypeName = it->second.structName;
    } else {
      lhsRef->refKind = StructuredExpr::RefKind::Reg;
    }

    auto bin = std::make_shared<StructuredExpr>();
    bin->kind = StructuredExpr::Kind::Binary;
    bin->binaryOp = isInc ? BinaryOpKind::Add : BinaryOpKind::Sub;
    bin->width = tgt.width;
    bin->loc = st->loc;
    bin->args = {std::move(lhsRef),
                 makeIntConstExpr(FeAPInt(256, 1), tgt.width, st->loc, "1")};

    auto node = std::make_shared<StructuredStmt>();
    node->kind = isVar ? StructuredStmt::Kind::VarAssign
                       : StructuredStmt::Kind::RegAssign;
    node->isIncDec = true;
    node->target = std::move(tgt);
    node->rhs = std::move(bin);
    node->loc = st->loc;
    outList.push_back(std::move(node));
  }

  void translateGenerateStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto it = elab_.syms_.find(st->lhsName);
    if (it == elab_.syms_.end() ||
        it->second.kind != SymbolEntry::Kind::Integer) {
      return;
    }
    auto initInfo = elab_.analyzeExpr(st->rhs.get(), false, 0);
    if (initInfo.kind != ExprEvalInfo::Kind::UnsizedInt)
      return;
    it->second.intHasVal = true;
    it->second.intAssignedByStmt = true;
    it->second.intVal =
        static_cast<int32_t>(initInfo.intVal.trunc(32).getSExtValue());
    ++elab_.elabEpoch_;

    constexpr unsigned kMaxIters = 10000;
    for (unsigned iter = 0; iter < kMaxIters; ++iter) {
      auto condInfo = elab_.analyzeExpr(st->cond.get(), false, 0);
      if (condInfo.kind != ExprEvalInfo::Kind::UnsizedInt ||
          condInfo.intVal.isZero()) {
        break;
      }
      appendBodyStmts(st->thenBranch.get(), outList, /*unwrapBlock=*/true);
      if (!elab_.applyGenerateUpdate(st, 0, false))
        break;
    }
  }

  void translateIfStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto cInfo = elab_.analyzeExpr(st->cond.get(), false, 0);
    if (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt &&
        exprIsSignalIndependent(st->cond.get())) {
      if (!cInfo.intVal.isZero())
        appendBodyStmts(st->thenBranch.get(), outList, /*unwrapBlock=*/true);
      else if (st->elseBranch)
        appendBodyStmts(st->elseBranch.get(), outList, /*unwrapBlock=*/true);
      return;
    }
    auto node = std::make_shared<StructuredStmt>();
    node->kind = StructuredStmt::Kind::IfStmt;
    node->loc = st->loc;
    node->cond = translateExpr(st->cond.get(), 0);
    appendBodyStmts(st->thenBranch.get(), node->thenBody, /*unwrapBlock=*/true);
    if (st->elseBranch) {
      node->hasElse = true;
      appendBodyStmts(st->elseBranch.get(), node->elseBody,
                      /*unwrapBlock=*/true);
    }
    outList.push_back(std::move(node));
  }

  void translateGuardedSelectStmt(
      const StmtAST *st, StructuredStmt::Kind kind,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto node = std::make_shared<StructuredStmt>();
    node->kind = kind;
    node->loc = st->loc;
    for (const auto &br : st->branches) {
      StructuredGuardedBranch sbr;
      sbr.loc = br.loc;
      sbr.cond = translateExpr(br.cond.get(), 0);
      appendBodyStmts(br.body.get(), sbr.body, /*unwrapBlock=*/true);
      node->branches.push_back(std::move(sbr));
    }
    if (st->elseBranch) {
      node->hasElse = true;
      appendBodyStmts(st->elseBranch.get(), node->elseBody,
                      /*unwrapBlock=*/true);
    }
    outList.push_back(std::move(node));
  }

  void translateCallStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    const ExprAST *ce = st->callExpr.get();
    if (ce == nullptr)
      return;
    auto node = std::make_shared<StructuredStmt>();
    node->kind = StructuredStmt::Kind::InvokeStmt;
    node->loc = st->loc;

    auto nfc = elab_.classifyNonFuncCall(ce, 0);
    if (nfc.kind == NonFuncCallInfo::Kind::StateCall) {
      node->invokeKind = StructuredStmt::InvokeKind::StateCall;
      node->calleeName = nfc.target;
      outList.push_back(std::move(node));
      return;
    }
    if (nfc.kind == NonFuncCallInfo::Kind::ProcCall ||
        nfc.kind == NonFuncCallInfo::Kind::ProcInvoke) {
      const auto &pSym = elab_.syms_.at(nfc.target);
      bool isInv = (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke);
      node->invokeKind = isInv ? StructuredStmt::InvokeKind::ProcInvoke
                               : StructuredStmt::InvokeKind::ProcCall;
      node->calleeName = pSym.displayName.empty() ? nfc.target : pSym.displayName;
      node->callArgs = translateBoundControlArgs(ce, pSym.procFormalRegs, "");
      recordProcWaitIfApplicable(node->calleeName, isInv);
      outList.push_back(std::move(node));
      return;
    }
    auto fqOpt = elab_.resolveCalleeFq(ce, 0, false);
    if (!fqOpt || !elab_.syms_.count(*fqOpt))
      return;
    const auto &sym = elab_.syms_.at(*fqOpt);
    const std::string &prefix = elab_.scopes_[sym.declScopeId].prefix;
    node->calleeName = sym.displayName;
    if (sym.isChildControl && ce->callee &&
        ce->callee->kind == ExprAST::Kind::MemberAccess) {
      auto rc =
          elab_.tryResolveChildExpr(ce->callee->children[0].get(), 0, false);
      node->invokeKind = StructuredStmt::InvokeKind::SubmoduleFuncIn;
      node->instanceName =
          lookupStructuredInstanceName(rc.instPrefix, "", sym.displayName);
    } else if (sym.kind == SymbolEntry::Kind::FuncOut) {
      node->invokeKind = StructuredStmt::InvokeKind::FuncOut;
    } else if (sym.kind == SymbolEntry::Kind::FuncIn) {
      node->invokeKind = StructuredStmt::InvokeKind::FuncIn;
    } else {
      node->invokeKind = StructuredStmt::InvokeKind::FuncSelf;
    }
    node->callArgs = translateBoundControlArgs(ce, sym.funcParams, prefix);
    outList.push_back(std::move(node));
  }

  void translateReturnStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    if (currentFuncFq_.empty() || !elab_.syms_.count(currentFuncFq_))
      return;
    const auto &fnSym = elab_.syms_.at(currentFuncFq_);
    if (fnSym.funcReturn.empty() || !elab_.syms_.count(fnSym.funcReturn))
      return;
    const auto &retSym = elab_.syms_.at(fnSym.funcReturn);
    const std::string &prefix = elab_.scopes_[fnSym.declScopeId].prefix;
    auto node = std::make_shared<StructuredStmt>();
    node->kind = StructuredStmt::Kind::ReturnStmt;
    node->target.kind = StructuredAssignTarget::Kind::Signal;
    node->target.name = stripPrefixIfPresent(fnSym.funcReturn, prefix);
    node->target.width = retSym.width;
    node->target.loc = st->loc;
    node->rhs = translateExpr(st->rhs.get(), retSym.width);
    node->loc = st->loc;
    outList.push_back(std::move(node));
  }

  void translateSimTaskStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto node = std::make_shared<StructuredStmt>();
    node->kind = StructuredStmt::Kind::SimTaskStmt;
    node->simTaskName = st->lhsName;
    node->clockSignal = elab_.scopes_[0].clockSignal;
    node->loc = st->loc;
    size_t startIdx = 0;
    if (!st->simArgs.empty()) {
      const ExprAST *fmtE = st->simArgs[0].get();
      if (fmtE->kind == ExprAST::Kind::StringLit) {
        node->hasFormat = true;
        node->formatStr = fmtE->name;
        startIdx = 1;
      } else if (fmtE->kind == ExprAST::Kind::Ident) {
        auto it = elab_.scopes_[0].paramStrs.find(fmtE->name);
        if (it != elab_.scopes_[0].paramStrs.end()) {
          const std::optional<std::string> &optFmt = it->second;
          if (optFmt.has_value()) {
            node->hasFormat = true;
            node->formatStr = *optFmt;
            startIdx = 1;
          }
        }
      }
    }
    for (size_t i = startIdx; i < st->simArgs.size(); ++i)
      node->simArgs.push_back(translateExpr(st->simArgs[i].get(), 0));
    outList.push_back(std::move(node));
  }

  static StructuredStmt::InvokeKind
  mapCallKindToInvokeKind(StructuredExpr::CallKind ck) {
    switch (ck) {
    case StructuredExpr::CallKind::FuncIn:
      return StructuredStmt::InvokeKind::FuncIn;
    case StructuredExpr::CallKind::FuncOut:
      return StructuredStmt::InvokeKind::FuncOut;
    case StructuredExpr::CallKind::SubmoduleFuncIn:
      return StructuredStmt::InvokeKind::SubmoduleFuncIn;
    case StructuredExpr::CallKind::ProcCall:
      return StructuredStmt::InvokeKind::ProcCall;
    case StructuredExpr::CallKind::ProcInvoke:
      return StructuredStmt::InvokeKind::ProcInvoke;
    case StructuredExpr::CallKind::StateTransition:
      return StructuredStmt::InvokeKind::StateCall;
    default:
      return StructuredStmt::InvokeKind::FuncSelf;
    }
  }

  void translateSeqForHeader(const StmtAST *st, StructuredSeqStage &stage) {
    for (const auto &fi : st->forInits) {
      if (fi.isAssign && !fi.name.empty()) {
        StructuredAssignTarget tgt;
        bool isVar = false;
        if (resolveIdentTarget(fi.name, fi.loc, tgt, isVar)) {
          auto initNode = std::make_shared<StructuredStmt>();
          initNode->kind = isVar ? StructuredStmt::Kind::VarAssign
                                 : StructuredStmt::Kind::RegAssign;
          initNode->target = std::move(tgt);
          initNode->rhs = translateExpr(fi.expr.get(), initNode->target.width);
          initNode->loc = fi.loc;
          stage.initStmts.push_back(std::move(initNode));
        }
      } else if (fi.expr && fi.expr->kind == ExprAST::Kind::Call) {
        auto exprCopy = translateExpr(fi.expr.get(), 0);
        if (exprCopy && exprCopy->kind == StructuredExpr::Kind::Call) {
          auto inv = std::make_shared<StructuredStmt>();
          inv->kind = StructuredStmt::Kind::InvokeStmt;
          inv->invokeKind = mapCallKindToInvokeKind(exprCopy->callKind);
          inv->calleeName = exprCopy->name;
          inv->instanceName = exprCopy->instanceName;
          inv->callArgs = exprCopy->callArgs;
          inv->loc = fi.loc;
          stage.initStmts.push_back(std::move(inv));
        }
      }
    }
    if (st->cond)
      stage.cond = translateExpr(st->cond.get(), 0);
    if (st->forUpdateStmt)
      appendTranslatedStmt(st->forUpdateStmt.get(), stage.updateStmts);
  }

  void populateSeqLoopStage(
      const StmtAST *item, unsigned &stageCounter,
      std::vector<std::pair<std::string, unsigned>> &labelMap,
      StructuredSeqStage &stg) {
    stg.kind = (item->kind == StmtAST::Kind::While)
                   ? StructuredSeqStage::Kind::While
                   : StructuredSeqStage::Kind::For;
    if (item->kind == StmtAST::Kind::While)
      stg.cond = translateExpr(item->cond.get(), 0);
    else
      translateSeqForHeader(item, stg);
    std::vector<const StmtAST *> subItems;
    subItems.reserve(item->stmts.size());
    for (const auto &bs : item->stmts)
      subItems.push_back(bs.get());
    translateSeqItems(subItems, stageCounter, labelMap, stg.subStages);
  }

  void populateSeqStepStage(const StmtAST *item, StructuredSeqStage &stg) {
    stg.kind = StructuredSeqStage::Kind::Step;
    if (activeSeq_ != nullptr)
      activeSeq_->stepWaitedProc.clear();
    appendBodyStmts(item, stg.body, /*unwrapBlock=*/true);
    if (activeSeq_ != nullptr && !activeSeq_->stepWaitedProc.empty()) {
      stg.waitsForProc = true;
      stg.waitedProcName = activeSeq_->stepWaitedProc;
      activeSeq_->stepWaitedProc.clear();
    }
  }

  void translateSeqItems(
      const std::vector<const StmtAST *> &items, unsigned &stageCounter,
      std::vector<std::pair<std::string, unsigned>> &labelMap,
      std::vector<StructuredSeqStage> &stagesOut) {
    std::vector<std::string> pendingLabels;
    for (const StmtAST *item : items) {
      if (item == nullptr || item->kind == StmtAST::Kind::Decl)
        continue;
      if (item->kind == StmtAST::Kind::LabelDef) {
        pendingLabels.push_back(item->lhsName);
        continue;
      }
      StructuredSeqStage stg;
      stg.stageIndex = stageCounter++;
      stg.labels = std::move(pendingLabels);
      pendingLabels.clear();
      for (const auto &lbl : stg.labels)
        labelMap.emplace_back(lbl, stg.stageIndex);
      stg.loc = item->loc;

      if (item->kind == StmtAST::Kind::EmptyStep) {
        stg.kind = StructuredSeqStage::Kind::Empty;
      } else if (item->kind == StmtAST::Kind::SimDelay) {
        stg.kind = StructuredSeqStage::Kind::Delay;
        auto dv = elab_.evalConstIntExpr(item->cond.get(), 0);
        stg.delayCycles = (dv && *dv > 0) ? static_cast<uint64_t>(*dv) : 0ULL;
        if (stg.delayCycles > 1ULL)
          stageCounter += static_cast<unsigned>(stg.delayCycles - 1ULL);
      } else if (item->kind == StmtAST::Kind::While ||
                 item->kind == StmtAST::Kind::For) {
        populateSeqLoopStage(item, stageCounter, labelMap, stg);
      } else {
        populateSeqStepStage(item, stg);
      }
      stagesOut.push_back(std::move(stg));
    }
  }

  void translateSeqOrInitStmt(
      const StmtAST *st, bool isSimInit,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto node = std::make_shared<StructuredStmt>();
    node->kind = StructuredStmt::Kind::SeqBlock;
    node->isSimInit = isSimInit;
    node->loc = st->loc;

    StructuredSeqMetadata &meta = node->seqMeta;
    meta.seqId = "__seq_" + std::to_string(nextSeqUid_++);
    if (isSimInit) {
      meta.ownerKind = "sim_init";
      meta.ownerName = sm_.baseModuleName;
    } else if (!currentProcName_.empty()) {
      meta.ownerKind = "proc";
      meta.ownerName = currentProcName_;
    } else if (!currentFuncFq_.empty()) {
      meta.ownerKind = "func";
      meta.ownerName = elab_.displayNameFor(currentFuncFq_);
    } else {
      meta.ownerKind = "module";
      meta.ownerName = sm_.baseModuleName;
    }
    meta.clockSignal = elab_.scopes_[0].clockSignal;
    meta.resetSignal = elab_.scopes_[0].resetSignal;
    meta.hasReset = !isSimInit && elab_.scopes_[0].hasReset;

    const auto &rawStmts =
        (isSimInit && st->thenBranch) ? st->thenBranch->stmts : st->stmts;
    ActiveSeqState seqState;
    seqState.inNonProcSeq = !isSimInit && currentProcName_.empty();
    std::vector<const StmtAST *> items;
    for (const auto &sub : rawStmts) {
      if (sub->kind == StmtAST::Kind::Decl) {
        if (sub->declItem.kind == DeclItemAST::Kind::LabelName) {
          for (const auto &ld : sub->declItem.nameDecls) {
            if (ld.name != "<invalid>") {
              meta.declaredLabels.push_back(ld.name);
              seqState.labels.insert(ld.name);
            }
          }
        }
      } else {
        items.push_back(sub.get());
      }
    }

    ActiveSeqState *prevSeq = activeSeq_;
    activeSeq_ = &seqState;
    unsigned stageCounter = 0;
    translateSeqItems(items, stageCounter, meta.labelStages, node->seqStages);
    activeSeq_ = prevSeq;

    meta.totalStages = std::max(1U, stageCounter);
    meta.stageCounterWidth =
        (meta.totalStages <= 2U) ? 1U : log2Ceil32(meta.totalStages);
    outList.push_back(std::move(node));
  }

  void appendBodyStmts(const StmtAST *body,
                       std::vector<std::shared_ptr<StructuredStmt>> &outList,
                       bool unwrapBlock) {
    if (body == nullptr)
      return;
    if (unwrapBlock && body->kind == StmtAST::Kind::Block) {
      int prevFsm = elab_.currentFsmId_;
      auto fit = elab_.regionFsmByStmt_.find(body);
      if (fit != elab_.regionFsmByStmt_.end())
        elab_.currentFsmId_ = fit->second;
      for (const auto &s : body->stmts)
        appendTranslatedStmt(s.get(), outList);
      elab_.currentFsmId_ = prevFsm;
      return;
    }
    appendTranslatedStmt(body, outList);
  }

  void translateGotoOrFinishStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto node = std::make_shared<StructuredStmt>();
    node->loc = st->loc;
    if (st->kind == StmtAST::Kind::Goto) {
      node->kind = StructuredStmt::Kind::GotoStmt;
      node->targetName = st->lhsName;
      node->isSeqLabel =
          (activeSeq_ != nullptr && activeSeq_->labels.count(st->lhsName) > 0);
      if (!node->isSeqLabel)
        node->fsmName = currentFsmName();
    } else {
      node->kind = StructuredStmt::Kind::FinishStmt;
      node->hasExplicitTarget = !st->lhsName.empty();
      node->targetName = st->lhsName.empty() ? currentProcName_ : st->lhsName;
    }
    outList.push_back(std::move(node));
  }

  void translateBlockOrStateStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    auto node = std::make_shared<StructuredStmt>();
    node->loc = st->loc;
    if (st->kind == StmtAST::Kind::Block) {
      node->kind = StructuredStmt::Kind::BlockStmt;
      appendBodyStmts(st, node->stmts, /*unwrapBlock=*/true);
    } else {
      node->kind = StructuredStmt::Kind::StateBlockStmt;
      node->stateName = st->lhsName;
      node->fsmName = currentFsmName();
      node->isInitialState = isInitialFsmState(st->lhsName);
      appendBodyStmts(st->thenBranch.get(), node->stmts, /*unwrapBlock=*/true);
    }
    outList.push_back(std::move(node));
  }

  void appendTranslatedStmt(
      const StmtAST *st,
      std::vector<std::shared_ptr<StructuredStmt>> &outList) {
    if (st == nullptr)
      return;
    switch (st->kind) {
    case StmtAST::Kind::Generate:
      translateGenerateStmt(st, outList);
      return;
    case StmtAST::Kind::Assign:
      translateAssignStmt(st, outList);
      return;
    case StmtAST::Kind::IncDec:
      translateIncDecStmt(st, outList);
      return;
    case StmtAST::Kind::If:
      translateIfStmt(st, outList);
      return;
    case StmtAST::Kind::Alt:
      translateGuardedSelectStmt(st, StructuredStmt::Kind::AltStmt, outList);
      return;
    case StmtAST::Kind::Any:
      translateGuardedSelectStmt(st, StructuredStmt::Kind::AnyStmt, outList);
      return;
    case StmtAST::Kind::Call:
      translateCallStmt(st, outList);
      return;
    case StmtAST::Kind::Return:
      translateReturnStmt(st, outList);
      return;
    case StmtAST::Kind::Goto:
    case StmtAST::Kind::Finish:
      translateGotoOrFinishStmt(st, outList);
      return;
    case StmtAST::Kind::Seq:
    case StmtAST::Kind::SimInit:
      translateSeqOrInitStmt(st, st->kind == StmtAST::Kind::SimInit, outList);
      return;
    case StmtAST::Kind::SimTask:
      translateSimTaskStmt(st, outList);
      return;
    case StmtAST::Kind::Block:
    case StmtAST::Kind::StateBody:
      translateBlockOrStateStmt(st, outList);
      return;
    default:
      return;
    }
  }

  void extractTopFuncDef(const StmtAST *st) {
    auto fnFqOpt = elab_.resolveFuncBodyTargetFq(st, 0);
    if (!fnFqOpt || !elab_.syms_.count(*fnFqOpt))
      return;
    const auto &sym = elab_.syms_.at(*fnFqOpt);
    const std::string &prefix = elab_.scopes_[sym.declScopeId].prefix;

    StructuredFuncDef fd;
    fd.name = st->funcName;
    fd.loc = st->loc;
    if (!st->funcInstName.empty()) {
      fd.kind = StructuredFuncDef::Kind::ChildFuncOut;
      std::string instPrefix = st->funcInstName;
      if (st->funcInstIndexExpr) {
        auto idx = elab_.evalConstIntExpr(st->funcInstIndexExpr.get(), 0);
        if (idx && *idx >= 0)
          instPrefix += "__" + std::to_string(*idx);
      }
      fd.instanceName =
          lookupStructuredInstanceName(instPrefix, "", st->funcName);
    } else if (sym.kind == SymbolEntry::Kind::FuncIn) {
      fd.kind = StructuredFuncDef::Kind::FuncIn;
    } else {
      fd.kind = StructuredFuncDef::Kind::FuncSelf;
    }
    fd.params = buildFormalParams(sym.funcParams, prefix);
    if (!sym.funcReturn.empty() && elab_.syms_.count(sym.funcReturn)) {
      fd.returnPortName = stripPrefixIfPresent(sym.funcReturn, prefix);
      fd.returnTypeWidth = elab_.syms_.at(sym.funcReturn).width;
    }

    std::string prevFunc = currentFuncFq_;
    currentFuncFq_ = *fnFqOpt;
    if (st->thenBranch) {
      auto fit = elab_.regionFsmByStmt_.find(st->thenBranch.get());
      if (fit != elab_.regionFsmByStmt_.end() &&
          fsmIdToOutIdx_.count(fit->second) > 0) {
        sm_.fsmStates[fsmIdToOutIdx_.at(fit->second)].ownerName = fd.name;
      }
    }
    appendBodyStmts(st->thenBranch.get(), fd.body, /*unwrapBlock=*/true);
    currentFuncFq_ = std::move(prevFunc);
    sm_.funcDefs.push_back(std::move(fd));
  }

  void extractTopProcDef(const StmtAST *st) {
    auto it = elab_.syms_.find(st->lhsName);
    if (it == elab_.syms_.end() ||
        it->second.kind != SymbolEntry::Kind::ProcName) {
      return;
    }
    StructuredProcDef pd;
    pd.name = st->lhsName;
    pd.params = buildFormalParams(it->second.procFormalRegs, "");
    pd.loc = st->loc;

    std::string prevProc = currentProcName_;
    int prevFsm = elab_.currentFsmId_;
    currentProcName_ = st->lhsName;
    elab_.currentFsmId_ = -1;
    if (st->thenBranch) {
      auto fit = elab_.regionFsmByStmt_.find(st->thenBranch.get());
      if (fit != elab_.regionFsmByStmt_.end() &&
          fsmIdToOutIdx_.count(fit->second) > 0) {
        sm_.fsmStates[fsmIdToOutIdx_.at(fit->second)].ownerName = pd.name;
      }
    }
    appendBodyStmts(st->thenBranch.get(), pd.body, /*unwrapBlock=*/true);
    elab_.currentFsmId_ = prevFsm;
    currentProcName_ = std::move(prevProc);
    sm_.procDefs.push_back(std::move(pd));
  }

  void extractTopStateBlock(const StmtAST *st) {
    StructuredStateBlock sb;
    sb.stateName = st->lhsName;
    sb.fsmName = currentFsmName();
    sb.isInitial = isInitialFsmState(st->lhsName);
    sb.loc = st->loc;
    appendBodyStmts(st->thenBranch.get(), sb.body, /*unwrapBlock=*/true);
    sm_.stateBlocks.push_back(std::move(sb));
  }

  void extractBehavioralRegions() {
    for (const auto &st : elab_.mod_.stmts) {
      if (st->kind == StmtAST::Kind::FuncBody)
        extractTopFuncDef(st.get());
      else if (st->kind == StmtAST::Kind::ProcBody)
        extractTopProcDef(st.get());
      else if (st->kind == StmtAST::Kind::StateBody)
        extractTopStateBlock(st.get());
      else
        appendTranslatedStmt(st.get(), sm_.topStmts);
    }
  }
};

namespace {

void scanSubmodsForFilter(const StmtAST *st, std::set<std::string> &out) {
  if (st == nullptr)
    return;
  if (st->kind == StmtAST::Kind::Decl &&
      st->declItem.kind == DeclItemAST::Kind::Submodule) {
    out.insert(st->declItem.submodule.moduleName);
  }
  scanSubmodsForFilter(st->thenBranch.get(), out);
  scanSubmodsForFilter(st->elseBranch.get(), out);
  for (const auto &br : st->branches)
    scanSubmodsForFilter(br.body.get(), out);
  for (const auto &ch : st->stmts)
    scanSubmodsForFilter(ch.get(), out);
}

void collectInstantiationSets(const SourceUnitAST &unit,
                              const StructuredUnitSummary &summary,
                              std::set<std::string> &byAny,
                              std::set<std::string> &bySynth) {
  for (const auto &[modIdx, declIdx] : summary.modulesToElaborate) {
    const auto &m = unit.modules[modIdx];
    const auto &d = unit.declares[declIdx];
    std::set<std::string> local;
    for (const auto &di : m.decls) {
      if (di.kind == DeclItemAST::Kind::Submodule)
        local.insert(di.submodule.moduleName);
    }
    for (const auto &st : m.stmts)
      scanSubmodsForFilter(st.get(), local);
    byAny.insert(local.begin(), local.end());
    if (!d.isSimulation)
      bySynth.insert(local.begin(), local.end());
  }
}

bool hasMissingRequiredParam(const DeclareAST &decl,
                             const ModuleLexicalEnv &env) {
  return std::any_of(decl.params.begin(), decl.params.end(),
                     [&](const ParamDeclAST &pr) {
                       if (pr.hasDefault)
                         return false;
                       if (pr.isString) {
                         auto it = env.visibleTopParamStrs.find(pr.name);
                         return it == env.visibleTopParamStrs.end() ||
                                !it->second.has_value();
                       }
                       auto it = env.visibleTopParamInts.find(pr.name);
                       return it == env.visibleTopParamInts.end() ||
                              !it->second.has_value();
                     });
}

std::vector<std::string> seedRootSpecializations(
    const SourceUnitAST &unit, const SemaSharedEnv &sharedEnv,
    const StructuredUnitSummary &summary, SpecializationRegistry &registry) {
  std::set<std::string> byAny;
  std::set<std::string> bySynth;
  collectInstantiationSets(unit, summary, byAny, bySynth);

  std::vector<std::string> rootNames;
  for (const auto &[modIdx, declIdx] : summary.modulesToElaborate) {
    const auto &m = unit.modules[modIdx];
    const auto &d = unit.declares[declIdx];
    const auto &lexEnv = registry.lookupEnv(&m);
    if (hasMissingRequiredParam(d, lexEnv) && byAny.count(m.name) > 0)
      continue;
    bool isExplicitTop =
        (!summary.requestedTop.empty() && m.name == summary.requestedTop);
    bool isUninstantiated = (byAny.count(m.name) == 0);
    bool isSynthRoot =
        (!d.isSimulation && sharedEnv.config.target == CompileTarget::Synth &&
         bySynth.count(m.name) == 0);
    if (!isExplicitTop && !isUninstantiated && !isSynthRoot)
      continue;

    std::unordered_map<std::string, std::optional<int32_t>> defInts;
    std::unordered_map<std::string, std::optional<std::string>> defStrs;
    computeDeclareDefaults(d, lexEnv, defInts, defStrs);
    ModuleParamOverrides ov;
    SpecializationKey key = makeKeyFromScope(d, defInts, defStrs, ov);
    rootNames.push_back(registry.intern(d, &m, key, ov, /*preferBaseName=*/true));
  }

  if (rootNames.empty() && !summary.modulesToElaborate.empty()) {
    const auto &[modIdx, declIdx] = summary.modulesToElaborate.back();
    const auto &m = unit.modules[modIdx];
    const auto &d = unit.declares[declIdx];
    const auto &lexEnv = registry.lookupEnv(&m);
    if (!hasMissingRequiredParam(d, lexEnv) || byAny.count(m.name) == 0) {
      std::unordered_map<std::string, std::optional<int32_t>> defInts;
      std::unordered_map<std::string, std::optional<std::string>> defStrs;
      computeDeclareDefaults(d, lexEnv, defInts, defStrs);
      ModuleParamOverrides ov;
      SpecializationKey key = makeKeyFromScope(d, defInts, defStrs, ov);
      rootNames.push_back(
          registry.intern(d, &m, key, ov, /*preferBaseName=*/true));
    }
  }
  return rootNames;
}

void dfsTopoSortModules(
    const std::string &modName,
    const std::unordered_map<std::string, StructuredModule> &builtByName,
    std::unordered_set<std::string> &visited,
    std::vector<StructuredModule> &orderedOut) {
  if (!visited.insert(modName).second)
    return;
  auto it = builtByName.find(modName);
  if (it == builtByName.end())
    return;
  for (const auto &inst : it->second.instances)
    dfsTopoSortModules(inst.targetModuleName, builtByName, visited, orderedOut);
  orderedOut.push_back(it->second);
}

void prependSpecializedCoreModules(
    const StructuredProgram &structuredProg,
    const std::unordered_map<std::string, SpecializationTask> &taskByName,
    const SemaSharedEnv &sharedEnv, CoreProgram &coreProg) {
  std::unordered_set<std::string> existingNames;
  for (const auto &cm : coreProg.modules)
    existingNames.insert(cm.name);

  std::vector<CoreModule> extraMods;
  for (const auto &sm : structuredProg.modules) {
    if (sm.isExternal || existingNames.count(sm.specializedName) > 0)
      continue;
    if (sharedEnv.config.target == CompileTarget::Synth && sm.isSimulation)
      continue;
    auto tit = taskByName.find(sm.specializedName);
    if (tit == taskByName.end() || tit->second.mod == nullptr)
      continue;
    DiagnosticEngine specDiag;
    std::vector<std::string> specReqs;
    ModuleElaborator fullElab(*tit->second.decl, *tit->second.mod, sharedEnv,
                              specDiag, specReqs);
    CoreModule specCm =
        fullElab.run(&tit->second.overrides, sm.specializedName);
    if (!specDiag.hasError) {
      existingNames.insert(sm.specializedName);
      extraMods.push_back(std::move(specCm));
    }
  }
  if (!extraMods.empty()) {
    extraMods.insert(extraMods.end(),
                     std::make_move_iterator(coreProg.modules.begin()),
                     std::make_move_iterator(coreProg.modules.end()));
    coreProg.modules = std::move(extraMods);
  }
}

} // namespace

void buildStructuredProgram(const SourceUnitAST &unit,
                            const SemaSharedEnv &sharedEnv,
                            const StructuredUnitSummary &summary,
                            StructuredProgram &out,
                            CoreProgram *specializedCoreOut) {
  SpecializationRegistry registry(sharedEnv);
  std::vector<std::string> roots =
      seedRootSpecializations(unit, sharedEnv, summary, registry);

  std::vector<std::string> buildOrder;
  std::unordered_map<std::string, StructuredModule> builtByName;
  std::unordered_map<std::string, SpecializationTask> taskByName;
  while (registry.hasPending()) {
    SpecializationTask task = registry.popNext();
    DiagnosticEngine scratchDiag;
    std::vector<std::string> scratchReqs;
    ModuleAST dummyExternalMod;
    dummyExternalMod.name = task.decl->name;
    dummyExternalMod.loc = task.decl->loc;
    const ModuleAST &modRef =
        (task.mod != nullptr) ? *task.mod : dummyExternalMod;

    ModuleElaborator elab(*task.decl, modRef, sharedEnv, scratchDiag,
                          scratchReqs);
    CoreModule shallowCm = elab.runShallowForStructured(&task.overrides);
    std::string specName =
        registry.intern(*task.decl, task.mod, task.key, task.overrides);
    StructuredModuleExtractor extractor(elab, shallowCm, registry, specName);
    StructuredModule sm = extractor.extract(task.mod == nullptr);
    buildOrder.push_back(specName);
    taskByName.emplace(specName, std::move(task));
    builtByName.emplace(std::move(specName), std::move(sm));
  }

  std::unordered_set<std::string> visited;
  for (const auto &rootName : roots)
    dfsTopoSortModules(rootName, builtByName, visited, out.modules);
  for (const auto &nm : buildOrder)
    dfsTopoSortModules(nm, builtByName, visited, out.modules);

  if (!summary.requestedTop.empty()) {
    for (const auto &m : out.modules) {
      if (m.specializedName == summary.requestedTop ||
          m.baseModuleName == summary.requestedTop) {
        out.topModule = m.specializedName;
      }
    }
  }
  if (out.topModule.empty() && !roots.empty())
    out.topModule = roots.back();
  if (out.topModule.empty() && !out.modules.empty())
    out.topModule = out.modules.back().specializedName;

  for (auto &m : out.modules)
    m.isTop = (m.specializedName == out.topModule);

  if (specializedCoreOut != nullptr) {
    prependSpecializedCoreModules(out, taskByName, sharedEnv,
                                  *specializedCoreOut);
  }
}

} // namespace nsx::fe::sema_detail

namespace nsx::fe {

namespace {

const char *jsonBool(bool v) { return v ? "true" : "false"; }

const char *resetModeJson(ResetMode mode) {
  return mode == ResetMode::Async ? "async" : "sync";
}

const char *portDirJson(StructuredPort::Dir dir) {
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

const char *signalKindJson(StructuredSignal::Kind kind) {
  switch (kind) {
  case StructuredSignal::Kind::Wire:
    return "wire";
  case StructuredSignal::Kind::Reg:
    return "reg";
  case StructuredSignal::Kind::Mem:
    return "mem";
  case StructuredSignal::Kind::Variable:
    return "variable";
  case StructuredSignal::Kind::StructWire:
    return "struct_wire";
  case StructuredSignal::Kind::StructReg:
    return "struct_reg";
  }
  return "wire";
}

const char *controlPortKindJson(StructuredControlPort::Kind kind) {
  switch (kind) {
  case StructuredControlPort::Kind::FuncIn:
    return "func_in";
  case StructuredControlPort::Kind::FuncOut:
    return "func_out";
  case StructuredControlPort::Kind::FuncSelf:
    return "func_self";
  case StructuredControlPort::Kind::ProcName:
    return "proc_name";
  }
  return "func_in";
}

const char *unaryOpJson(UnaryOpKind op) {
  switch (op) {
  case UnaryOpKind::Plus:
    return "+";
  case UnaryOpKind::Not:
    return "!";
  case UnaryOpKind::BitNot:
    return "~";
  case UnaryOpKind::RedAnd:
    return "&";
  case UnaryOpKind::RedXor:
    return "^";
  case UnaryOpKind::RedOr:
    return "|";
  case UnaryOpKind::RedNand:
    return "~&";
  case UnaryOpKind::RedXnor:
    return "~^";
  case UnaryOpKind::RedNor:
    return "~|";
  case UnaryOpKind::Negate:
    return "-";
  }
  return "!";
}

const char *binaryOpJson(BinaryOpKind op) {
  switch (op) {
  case BinaryOpKind::LogOr:
    return "||";
  case BinaryOpKind::LogAnd:
    return "&&";
  case BinaryOpKind::BitOr:
    return "|";
  case BinaryOpKind::BitAnd:
    return "&";
  case BinaryOpKind::BitXor:
    return "^";
  case BinaryOpKind::Eq:
    return "==";
  case BinaryOpKind::Ne:
    return "!=";
  case BinaryOpKind::Lt:
    return "<";
  case BinaryOpKind::Le:
    return "<=";
  case BinaryOpKind::Gt:
    return ">";
  case BinaryOpKind::Ge:
    return ">=";
  case BinaryOpKind::Shl:
    return "<<";
  case BinaryOpKind::Shr:
    return ">>";
  case BinaryOpKind::Add:
    return "+";
  case BinaryOpKind::Sub:
    return "-";
  case BinaryOpKind::Mul:
    return "*";
  case BinaryOpKind::Div:
    return "/";
  case BinaryOpKind::Mod:
    return "%";
  }
  return "+";
}

const char *incDecOpJson(IncDecKind op) {
  switch (op) {
  case IncDecKind::PreInc:
    return "pre_inc";
  case IncDecKind::PostInc:
    return "post_inc";
  case IncDecKind::PreDec:
    return "pre_dec";
  case IncDecKind::PostDec:
    return "post_dec";
  }
  return "post_inc";
}

const char *exprKindJson(StructuredExpr::Kind kind) {
  switch (kind) {
  case StructuredExpr::Kind::Const:
    return "const";
  case StructuredExpr::Kind::SignalRef:
    return "signal_ref";
  case StructuredExpr::Kind::ParamRef:
    return "param_ref";
  case StructuredExpr::Kind::StructMember:
    return "struct_member";
  case StructuredExpr::Kind::SubmodulePortRef:
    return "submodule_port_ref";
  case StructuredExpr::Kind::MemRead:
    return "mem_read";
  case StructuredExpr::Kind::BitSelect:
    return "bit_select";
  case StructuredExpr::Kind::Slice:
    return "slice";
  case StructuredExpr::Kind::WidthCast:
    return "width_cast";
  case StructuredExpr::Kind::Concat:
    return "concat";
  case StructuredExpr::Kind::Replicate:
    return "replicate";
  case StructuredExpr::Kind::Unary:
    return "unary";
  case StructuredExpr::Kind::Binary:
    return "binary";
  case StructuredExpr::Kind::Ternary:
    return "ternary";
  case StructuredExpr::Kind::Call:
    return "call";
  case StructuredExpr::Kind::IncDec:
    return "inc_dec";
  }
  return "const";
}

const char *refKindJson(StructuredExpr::RefKind kind) {
  switch (kind) {
  case StructuredExpr::RefKind::Port:
    return "port";
  case StructuredExpr::RefKind::Wire:
    return "wire";
  case StructuredExpr::RefKind::Reg:
    return "reg";
  case StructuredExpr::RefKind::Variable:
    return "variable";
  case StructuredExpr::RefKind::StructWire:
    return "struct_wire";
  case StructuredExpr::RefKind::StructReg:
    return "struct_reg";
  case StructuredExpr::RefKind::ControlPort:
    return "control_port";
  case StructuredExpr::RefKind::SimBuiltin:
    return "sim_builtin";
  }
  return "wire";
}

const char *callKindJson(StructuredExpr::CallKind kind) {
  switch (kind) {
  case StructuredExpr::CallKind::FuncIn:
    return "func_in";
  case StructuredExpr::CallKind::FuncOut:
    return "func_out";
  case StructuredExpr::CallKind::FuncSelf:
    return "func_self";
  case StructuredExpr::CallKind::SubmoduleFuncIn:
    return "submodule_func_in";
  case StructuredExpr::CallKind::ProcCall:
    return "proc_call";
  case StructuredExpr::CallKind::ProcInvoke:
    return "proc_invoke";
  case StructuredExpr::CallKind::StateTransition:
    return "state_transition";
  case StructuredExpr::CallKind::StructCast:
    return "struct_cast";
  case StructuredExpr::CallKind::BuiltinTime:
    return "builtin_time";
  }
  return "func_self";
}

const char *targetKindJson(StructuredAssignTarget::Kind kind) {
  switch (kind) {
  case StructuredAssignTarget::Kind::Signal:
    return "signal";
  case StructuredAssignTarget::Kind::SubmodulePort:
    return "submodule_port";
  case StructuredAssignTarget::Kind::StructMember:
    return "struct_member";
  case StructuredAssignTarget::Kind::WholeStruct:
    return "whole_struct";
  case StructuredAssignTarget::Kind::MemWord:
    return "mem_word";
  case StructuredAssignTarget::Kind::VariableBitSelect:
    return "variable_bit_select";
  case StructuredAssignTarget::Kind::VariableSlice:
    return "variable_slice";
  }
  return "signal";
}

const char *stmtKindJson(StructuredStmt::Kind kind) {
  switch (kind) {
  case StructuredStmt::Kind::ContinuousAssign:
    return "continuous_assign";
  case StructuredStmt::Kind::RegAssign:
    return "reg_assign";
  case StructuredStmt::Kind::VarAssign:
    return "var_assign";
  case StructuredStmt::Kind::ReturnStmt:
    return "return";
  case StructuredStmt::Kind::IfStmt:
    return "if";
  case StructuredStmt::Kind::AltStmt:
    return "alt";
  case StructuredStmt::Kind::AnyStmt:
    return "any";
  case StructuredStmt::Kind::InvokeStmt:
    return "invoke";
  case StructuredStmt::Kind::GotoStmt:
    return "goto";
  case StructuredStmt::Kind::FinishStmt:
    return "finish";
  case StructuredStmt::Kind::SeqBlock:
    return "seq";
  case StructuredStmt::Kind::SimTaskStmt:
    return "sim_task";
  case StructuredStmt::Kind::BlockStmt:
    return "block";
  case StructuredStmt::Kind::StateBlockStmt:
    return "state_block";
  }
  return "block";
}

const char *invokeKindJson(StructuredStmt::InvokeKind kind) {
  switch (kind) {
  case StructuredStmt::InvokeKind::FuncIn:
    return "func_in";
  case StructuredStmt::InvokeKind::FuncOut:
    return "func_out";
  case StructuredStmt::InvokeKind::FuncSelf:
    return "func_self";
  case StructuredStmt::InvokeKind::SubmoduleFuncIn:
    return "submodule_func_in";
  case StructuredStmt::InvokeKind::ProcCall:
    return "proc_call";
  case StructuredStmt::InvokeKind::ProcInvoke:
    return "proc_invoke";
  case StructuredStmt::InvokeKind::StateCall:
    return "state_call";
  }
  return "func_self";
}

const char *seqStageKindJson(StructuredSeqStage::Kind kind) {
  switch (kind) {
  case StructuredSeqStage::Kind::Step:
    return "step";
  case StructuredSeqStage::Kind::While:
    return "while";
  case StructuredSeqStage::Kind::For:
    return "for";
  case StructuredSeqStage::Kind::Delay:
    return "delay";
  case StructuredSeqStage::Kind::Empty:
    return "empty";
  }
  return "step";
}

const char *funcDefKindJson(StructuredFuncDef::Kind kind) {
  switch (kind) {
  case StructuredFuncDef::Kind::FuncIn:
    return "func_in";
  case StructuredFuncDef::Kind::FuncSelf:
    return "func_self";
  case StructuredFuncDef::Kind::ChildFuncOut:
    return "child_func_out";
  }
  return "func_in";
}

void writeStructuredExpr(std::ostringstream &os, const StructuredExpr &e);
void writeStructuredStmt(std::ostringstream &os, const StructuredStmt &st);

void writeStructuredExprArray(
    std::ostringstream &os,
    const std::vector<std::shared_ptr<StructuredExpr>> &list) {
  os << "[";
  for (size_t i = 0; i < list.size(); ++i) {
    if (i > 0)
      os << ",";
    writeStructuredExpr(os, *list[i]);
  }
  os << "]";
}

void writeStructuredCallArgs(std::ostringstream &os,
                             const std::vector<StructuredCallArg> &args) {
  os << "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "{\"param_name\":\"" << jsonEscape(args[i].paramName)
       << "\",\"width\":" << args[i].paramWidth << ",\"expr\":";
    writeStructuredExpr(os, *args[i].expr);
    os << ",\"loc\":";
    writeJsonLoc(os, args[i].loc);
    os << "}";
  }
  os << "]";
}

void writeStructuredExprPayload(std::ostringstream &os,
                                const StructuredExpr &e) {
  switch (e.kind) {
  case StructuredExpr::Kind::Const:
    os << ",\"radix\":" << e.radix << ",\"unsized\":" << jsonBool(e.isUnsized)
       << ",\"raw_text\":\"" << jsonEscape(e.rawText) << "\",\"hex_val\":\""
       << jsonEscape(e.hexVal) << "\",\"z_mask_hex\":\""
       << jsonEscape(e.zMaskHex) << "\",\"has_z\":" << jsonBool(e.hasZ)
       << ",\"x_mask_hex\":\"" << jsonEscape(e.xMaskHex)
       << "\",\"has_x\":" << jsonBool(e.hasX);
    return;
  case StructuredExpr::Kind::SignalRef:
    os << ",\"ref_kind\":\"" << refKindJson(e.refKind) << "\",\"name\":\""
       << jsonEscape(e.name) << "\"";
    if (!e.structTypeName.empty())
      os << ",\"struct_type\":\"" << jsonEscape(e.structTypeName) << "\"";
    if (e.arrayIndex >= 0)
      os << ",\"array_index\":" << e.arrayIndex;
    return;
  case StructuredExpr::Kind::ParamRef:
    os << ",\"name\":\"" << jsonEscape(e.name) << "\",\"int_val\":" << e.intVal
       << ",\"hex_val\":\"" << jsonEscape(e.hexVal) << "\"";
    return;
  case StructuredExpr::Kind::StructMember:
    os << ",\"struct_type\":\"" << jsonEscape(e.structTypeName)
       << "\",\"member_name\":\"" << jsonEscape(e.memberName)
       << "\",\"msb\":" << e.msb << ",\"lsb\":" << e.lsb
       << ",\"bit_offset\":" << e.lsb << ",\"base\":";
    writeStructuredExpr(os, *e.args[0]);
    return;
  case StructuredExpr::Kind::SubmodulePortRef:
    os << ",\"instance_name\":\"" << jsonEscape(e.instanceName)
       << "\",\"port_name\":\"" << jsonEscape(e.memberName)
       << "\",\"is_control\":" << jsonBool(e.isControlPort);
    return;
  case StructuredExpr::Kind::MemRead:
    os << ",\"mem_name\":\"" << jsonEscape(e.name) << "\",\"addr\":";
    writeStructuredExpr(os, *e.args[0]);
    return;
  case StructuredExpr::Kind::BitSelect:
    os << ",\"has_const_index\":" << jsonBool(e.hasConstIndex)
       << ",\"const_index\":" << e.constIndex << ",\"base\":";
    writeStructuredExpr(os, *e.args[0]);
    os << ",\"index\":";
    writeStructuredExpr(os, *e.args[1]);
    return;
  case StructuredExpr::Kind::Slice:
    os << ",\"msb\":" << e.msb << ",\"lsb\":" << e.lsb
       << ",\"left_idx\":" << e.leftIdx << ",\"right_idx\":" << e.rightIdx
       << ",\"reversed\":" << jsonBool(e.isReversed) << ",\"base\":";
    writeStructuredExpr(os, *e.args[0]);
    return;
  case StructuredExpr::Kind::WidthCast:
    os << ",\"arg\":";
    writeStructuredExpr(os, *e.args[0]);
    return;
  case StructuredExpr::Kind::Concat:
    os << ",\"args\":";
    writeStructuredExprArray(os, e.args);
    return;
  case StructuredExpr::Kind::Replicate:
    os << ",\"count\":" << e.replicateCount << ",\"elem\":";
    writeStructuredExpr(os, *e.args[0]);
    return;
  case StructuredExpr::Kind::Unary:
    os << ",\"op\":\"" << jsonEscape(unaryOpJson(e.unaryOp)) << "\",\"arg\":";
    writeStructuredExpr(os, *e.args[0]);
    return;
  case StructuredExpr::Kind::Binary:
    os << ",\"op\":\"" << jsonEscape(binaryOpJson(e.binaryOp)) << "\",\"lhs\":";
    writeStructuredExpr(os, *e.args[0]);
    os << ",\"rhs\":";
    writeStructuredExpr(os, *e.args[1]);
    return;
  case StructuredExpr::Kind::Ternary:
    os << ",\"cond\":";
    writeStructuredExpr(os, *e.args[0]);
    os << ",\"true_expr\":";
    writeStructuredExpr(os, *e.args[1]);
    os << ",\"false_expr\":";
    writeStructuredExpr(os, *e.args[2]);
    return;
  case StructuredExpr::Kind::Call:
    os << ",\"call_kind\":\"" << callKindJson(e.callKind)
       << "\",\"instance_name\":\"" << jsonEscape(e.instanceName)
       << "\",\"callee_name\":\"" << jsonEscape(e.name)
       << "\",\"return_signal\":\"" << jsonEscape(e.returnSignalName) << "\"";
    if (!e.args.empty()) {
      os << ",\"cast_arg\":";
      writeStructuredExpr(os, *e.args[0]);
    }
    os << ",\"args\":";
    writeStructuredCallArgs(os, e.callArgs);
    return;
  case StructuredExpr::Kind::IncDec:
    os << ",\"op\":\"" << incDecOpJson(e.incDecOp) << "\",\"target_name\":\""
       << jsonEscape(e.name) << "\"";
    return;
  }
}

void writeStructuredExpr(std::ostringstream &os, const StructuredExpr &e) {
  os << "{\"kind\":\"" << exprKindJson(e.kind) << "\",\"width\":" << e.width
     << ",\"signed\":" << jsonBool(e.isSigned) << ",\"loc\":";
  writeJsonLoc(os, e.loc);
  writeStructuredExprPayload(os, e);
  os << "}";
}

void writeAssignTarget(std::ostringstream &os,
                       const StructuredAssignTarget &t) {
  os << "{\"target_kind\":\"" << targetKindJson(t.kind) << "\",\"name\":\""
     << jsonEscape(t.name) << "\",\"width\":" << t.width
     << ",\"signed\":" << jsonBool(t.isSigned);
  if (!t.instanceName.empty())
    os << ",\"instance_name\":\"" << jsonEscape(t.instanceName) << "\"";
  if (!t.structTypeName.empty())
    os << ",\"struct_type\":\"" << jsonEscape(t.structTypeName) << "\"";
  if (!t.memberName.empty())
    os << ",\"member_name\":\"" << jsonEscape(t.memberName) << "\"";
  if (t.arrayIndex >= 0)
    os << ",\"array_index\":" << t.arrayIndex;
  if (t.kind == StructuredAssignTarget::Kind::StructMember ||
      t.kind == StructuredAssignTarget::Kind::VariableBitSelect ||
      t.kind == StructuredAssignTarget::Kind::VariableSlice) {
    os << ",\"msb\":" << t.msb << ",\"lsb\":" << t.lsb;
  }
  if (t.kind == StructuredAssignTarget::Kind::VariableSlice)
    os << ",\"reversed\":" << jsonBool(t.isReversedSlice);
  if (t.indexExpr) {
    os << ",\"index\":";
    writeStructuredExpr(os, *t.indexExpr);
  }
  os << ",\"loc\":";
  writeJsonLoc(os, t.loc);
  os << "}";
}

void writeStructuredStmtArray(
    std::ostringstream &os,
    const std::vector<std::shared_ptr<StructuredStmt>> &list) {
  os << "[";
  for (size_t i = 0; i < list.size(); ++i) {
    if (i > 0)
      os << ",";
    writeStructuredStmt(os, *list[i]);
  }
  os << "]";
}

void writeGuardedBranches(std::ostringstream &os,
                          const std::vector<StructuredGuardedBranch> &arms) {
  os << "[";
  for (size_t i = 0; i < arms.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "{\"cond\":";
    writeStructuredExpr(os, *arms[i].cond);
    os << ",\"body\":";
    writeStructuredStmtArray(os, arms[i].body);
    os << ",\"loc\":";
    writeJsonLoc(os, arms[i].loc);
    os << "}";
  }
  os << "]";
}

void writeSeqStages(std::ostringstream &os,
                    const std::vector<StructuredSeqStage> &stages) {
  os << "[";
  for (size_t i = 0; i < stages.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &stg = stages[i];
    os << "{\"kind\":\"" << seqStageKindJson(stg.kind)
       << "\",\"stage_index\":" << stg.stageIndex << ",\"labels\":";
    writeJsonStrList(os, stg.labels);
    if (stg.cond) {
      os << ",\"cond\":";
      writeStructuredExpr(os, *stg.cond);
    }
    if (!stg.initStmts.empty()) {
      os << ",\"init_stmts\":";
      writeStructuredStmtArray(os, stg.initStmts);
    }
    if (!stg.updateStmts.empty()) {
      os << ",\"update_stmts\":";
      writeStructuredStmtArray(os, stg.updateStmts);
    }
    if (stg.kind == StructuredSeqStage::Kind::Delay)
      os << ",\"delay_cycles\":" << stg.delayCycles;
    os << ",\"waits_for_proc\":" << jsonBool(stg.waitsForProc);
    if (stg.waitsForProc)
      os << ",\"waited_proc\":\"" << jsonEscape(stg.waitedProcName) << "\"";
    os << ",\"body\":";
    writeStructuredStmtArray(os, stg.body);
    if (!stg.subStages.empty()) {
      os << ",\"sub_stages\":";
      writeSeqStages(os, stg.subStages);
    }
    os << ",\"loc\":";
    writeJsonLoc(os, stg.loc);
    os << "}";
  }
  os << "]";
}

void writeSeqMeta(std::ostringstream &os, const StructuredSeqMetadata &m) {
  os << "{\"seq_id\":\"" << jsonEscape(m.seqId) << "\",\"owner_kind\":\""
     << jsonEscape(m.ownerKind) << "\",\"owner_name\":\""
     << jsonEscape(m.ownerName) << "\",\"total_stages\":" << m.totalStages
     << ",\"stage_counter_width\":" << m.stageCounterWidth
     << ",\"clock_signal\":\"" << jsonEscape(m.clockSignal)
     << "\",\"reset_signal\":\"" << jsonEscape(m.resetSignal)
     << "\",\"has_reset\":" << jsonBool(m.hasReset) << ",\"declared_labels\":";
  writeJsonStrList(os, m.declaredLabels);
  os << ",\"label_stages\":[";
  for (size_t i = 0; i < m.labelStages.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "{\"label\":\"" << jsonEscape(m.labelStages[i].first)
       << "\",\"stage_index\":" << m.labelStages[i].second << "}";
  }
  os << "]}";
}

void writeStructuredStmtPayload(std::ostringstream &os,
                                const StructuredStmt &st) {
  switch (st.kind) {
  case StructuredStmt::Kind::ContinuousAssign:
  case StructuredStmt::Kind::RegAssign:
  case StructuredStmt::Kind::VarAssign:
    os << ",\"is_unpack\":" << jsonBool(st.isUnpack)
       << ",\"is_inc_dec\":" << jsonBool(st.isIncDec);
    if (st.isUnpack) {
      os << ",\"unpack_targets\":[";
      for (size_t i = 0; i < st.unpackTargets.size(); ++i) {
        if (i > 0)
          os << ",";
        writeAssignTarget(os, st.unpackTargets[i]);
      }
      os << "]";
    } else {
      os << ",\"target\":";
      writeAssignTarget(os, st.target);
    }
    os << ",\"rhs\":";
    writeStructuredExpr(os, *st.rhs);
    return;
  case StructuredStmt::Kind::ReturnStmt:
    os << ",\"return_port\":\"" << jsonEscape(st.target.name)
       << "\",\"width\":" << st.target.width << ",\"rhs\":";
    writeStructuredExpr(os, *st.rhs);
    return;
  case StructuredStmt::Kind::IfStmt:
    os << ",\"cond\":";
    writeStructuredExpr(os, *st.cond);
    os << ",\"then_body\":";
    writeStructuredStmtArray(os, st.thenBody);
    os << ",\"else_body\":";
    writeStructuredStmtArray(os, st.elseBody);
    return;
  case StructuredStmt::Kind::AltStmt:
  case StructuredStmt::Kind::AnyStmt:
    os << ",\"branches\":";
    writeGuardedBranches(os, st.branches);
    os << ",\"has_else\":" << jsonBool(st.hasElse) << ",\"else_body\":";
    writeStructuredStmtArray(os, st.elseBody);
    return;
  case StructuredStmt::Kind::InvokeStmt:
    os << ",\"invoke_kind\":\"" << invokeKindJson(st.invokeKind)
       << "\",\"instance_name\":\"" << jsonEscape(st.instanceName)
       << "\",\"callee_name\":\"" << jsonEscape(st.calleeName) << "\",\"args\":";
    writeStructuredCallArgs(os, st.callArgs);
    return;
  case StructuredStmt::Kind::GotoStmt:
    os << ",\"target_name\":\"" << jsonEscape(st.targetName)
       << "\",\"is_seq_label\":" << jsonBool(st.isSeqLabel)
       << ",\"fsm_name\":\"" << jsonEscape(st.fsmName) << "\"";
    return;
  case StructuredStmt::Kind::FinishStmt:
    os << ",\"target_proc\":\"" << jsonEscape(st.targetName)
       << "\",\"has_explicit_target\":" << jsonBool(st.hasExplicitTarget);
    return;
  case StructuredStmt::Kind::SeqBlock:
    os << ",\"is_sim_init\":" << jsonBool(st.isSimInit) << ",\"metadata\":";
    writeSeqMeta(os, st.seqMeta);
    os << ",\"stages\":";
    writeSeqStages(os, st.seqStages);
    return;
  case StructuredStmt::Kind::SimTaskStmt:
    os << ",\"task_name\":\"" << jsonEscape(st.simTaskName)
       << "\",\"has_format\":" << jsonBool(st.hasFormat) << ",\"format\":\""
       << jsonEscape(st.formatStr) << "\",\"clock_signal\":\""
       << jsonEscape(st.clockSignal) << "\",\"args\":";
    writeStructuredExprArray(os, st.simArgs);
    return;
  case StructuredStmt::Kind::BlockStmt:
    os << ",\"stmts\":";
    writeStructuredStmtArray(os, st.stmts);
    return;
  case StructuredStmt::Kind::StateBlockStmt:
    os << ",\"state_name\":\"" << jsonEscape(st.stateName)
       << "\",\"fsm_name\":\"" << jsonEscape(st.fsmName)
       << "\",\"is_initial\":" << jsonBool(st.isInitialState) << ",\"body\":";
    writeStructuredStmtArray(os, st.stmts);
    return;
  }
}

void writeStructuredStmt(std::ostringstream &os, const StructuredStmt &st) {
  os << "{\"kind\":\"" << stmtKindJson(st.kind) << "\",\"loc\":";
  writeJsonLoc(os, st.loc);
  writeStructuredStmtPayload(os, st);
  os << "}";
}

void writeParamList(std::ostringstream &os,
                    const std::vector<StructuredParam> &params) {
  os << "[";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &p = params[i];
    os << "{\"name\":\"" << jsonEscape(p.name) << "\",\"kind\":\""
       << (p.isString ? "param_str" : "param_int") << "\",\"value\":";
    if (p.isString)
      os << "\"" << jsonEscape(p.strVal) << "\"";
    else
      os << p.intVal;
    os << ",\"is_overridden\":" << jsonBool(p.isOverridden) << ",\"loc\":";
    writeJsonLoc(os, p.loc);
    os << "}";
  }
  os << "]";
}

void writeFormalParamList(std::ostringstream &os,
                          const std::vector<StructuredFormalParam> &params) {
  os << "[";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &p = params[i];
    os << "{\"name\":\"" << jsonEscape(p.name) << "\",\"width\":" << p.width
       << ",\"signed\":" << jsonBool(p.isSigned) << ",\"struct_type\":\""
       << jsonEscape(p.structTypeName) << "\",\"loc\":";
    writeJsonLoc(os, p.loc);
    os << "}";
  }
  os << "]";
}

void writeModuleStructs(std::ostringstream &os,
                        const std::vector<StructuredStructDef> &structs) {
  os << "[";
  for (size_t i = 0; i < structs.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &sd = structs[i];
    os << "{\"name\":\"" << jsonEscape(sd.name)
       << "\",\"width\":" << sd.totalWidth << ",\"members\":[";
    for (size_t j = 0; j < sd.members.size(); ++j) {
      if (j > 0)
        os << ",";
      const auto &m = sd.members[j];
      os << "{\"name\":\"" << jsonEscape(m.name) << "\",\"width\":" << m.width
         << ",\"msb\":" << m.msb << ",\"lsb\":" << m.lsb
         << ",\"bit_offset\":" << m.lsb << ",\"loc\":";
      writeJsonLoc(os, m.loc);
      os << "}";
    }
    os << "],\"loc\":";
    writeJsonLoc(os, sd.loc);
    os << "}";
  }
  os << "]";
}

void writePortJsonPrefix(std::ostringstream &os, const std::string &name,
                         StructuredPort::Dir dir, unsigned width,
                         bool isSigned) {
  os << "{\"name\":\"" << jsonEscape(name) << "\",\"dir\":\""
     << portDirJson(dir) << "\",\"width\":" << width
     << ",\"signed\":" << jsonBool(isSigned);
}

void writeModulePorts(std::ostringstream &os,
                      const std::vector<StructuredPort> &ports) {
  os << "[";
  for (size_t i = 0; i < ports.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &p = ports[i];
    writePortJsonPrefix(os, p.name, p.dir, p.width, p.isSigned);
    os << ",\"implicit\":" << jsonBool(p.isImplicit) << ",\"role\":\""
       << jsonEscape(p.role) << "\",\"struct_type\":\""
       << jsonEscape(p.structTypeName) << "\",\"loc\":";
    writeJsonLoc(os, p.loc);
    os << "}";
  }
  os << "]";
}

void writeBoolArray(std::ostringstream &os, const std::vector<bool> &vals) {
  os << "[";
  for (size_t i = 0; i < vals.size(); ++i) {
    if (i > 0)
      os << ",";
    os << jsonBool(vals[i]);
  }
  os << "]";
}

void writeModuleSignals(std::ostringstream &os,
                        const std::vector<StructuredSignal> &signals) {
  os << "[";
  for (size_t i = 0; i < signals.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &s = signals[i];
    os << "{\"name\":\"" << jsonEscape(s.name) << "\",\"kind\":\""
       << signalKindJson(s.kind) << "\",\"width\":" << s.width
       << ",\"signed\":" << jsonBool(s.isSigned) << ",\"depth\":" << s.depth
       << ",\"struct_type\":\"" << jsonEscape(s.structTypeName)
       << "\",\"clock_signal\":\"" << jsonEscape(s.clockSignal)
       << "\",\"reset_signal\":\"" << jsonEscape(s.resetSignal)
       << "\",\"has_reset\":" << jsonBool(s.hasReset) << ",\"reset_mode\":\""
       << resetModeJson(s.resetMode)
       << "\",\"has_init\":" << jsonBool(s.hasInit);
    if (s.kind == StructuredSignal::Kind::Mem) {
      os << ",\"init_hex\":";
      writeJsonStrList(os, s.memInitHex);
      os << ",\"init_z_mask_hex\":";
      writeJsonStrList(os, s.memInitZMaskHex);
      os << ",\"init_has_z\":";
      writeBoolArray(os, s.memInitHasZ);
    } else {
      os << ",\"init_hex\":\"" << jsonEscape(s.initHex)
         << "\",\"init_z_mask_hex\":\"" << jsonEscape(s.initZMaskHex)
         << "\",\"init_has_z\":" << jsonBool(s.initHasZ);
    }
    os << ",\"loc\":";
    writeJsonLoc(os, s.loc);
    os << "}";
  }
  os << "]";
}

void writeModuleControlPorts(
    std::ostringstream &os,
    const std::vector<StructuredControlPort> &controlPorts) {
  os << "[";
  for (size_t i = 0; i < controlPorts.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &cp = controlPorts[i];
    os << "{\"name\":\"" << jsonEscape(cp.name) << "\",\"kind\":\""
       << controlPortKindJson(cp.kind) << "\",\"params\":";
    writeFormalParamList(os, cp.params);
    os << ",\"return_port\":\"" << jsonEscape(cp.returnPortName)
       << "\",\"return_width\":" << cp.returnWidth
       << ",\"has_body\":" << jsonBool(cp.hasBody) << ",\"loc\":";
    writeJsonLoc(os, cp.loc);
    os << "}";
  }
  os << "]";
}

void writeModuleFsms(std::ostringstream &os,
                     const std::vector<StructuredFsmDef> &fsms) {
  os << "[";
  for (size_t i = 0; i < fsms.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &f = fsms[i];
    os << "{\"name\":\"" << jsonEscape(f.name) << "\",\"owner_kind\":\""
       << jsonEscape(f.ownerKind) << "\",\"owner_name\":\""
       << jsonEscape(f.ownerName) << "\",\"initial_state\":\""
       << jsonEscape(f.initialState)
       << "\",\"initial_index\":" << f.initialStateIndex
       << ",\"encoding_width\":" << f.encodingWidth << ",\"states\":";
    writeJsonStrList(os, f.states);
    os << ",\"loc\":";
    writeJsonLoc(os, f.loc);
    os << "}";
  }
  os << "]";
}

void writeInstancePorts(std::ostringstream &os,
                        const std::vector<StructuredInstancePort> &ports) {
  os << "[";
  for (size_t i = 0; i < ports.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &p = ports[i];
    writePortJsonPrefix(os, p.name, p.dir, p.width, p.isSigned);
    os << ",\"is_control\":" << jsonBool(p.isControl)
       << ",\"implicit\":" << jsonBool(p.isImplicit) << ",\"role\":\""
       << jsonEscape(p.role) << "\",\"loc\":";
    writeJsonLoc(os, p.loc);
    os << "}";
  }
  os << "]";
}

void writeModuleInstances(std::ostringstream &os,
                          const std::vector<StructuredInstance> &instances) {
  os << "[";
  for (size_t i = 0; i < instances.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &inst = instances[i];
    os << "{\"instance_name\":\"" << jsonEscape(inst.instanceName)
       << "\",\"base_instance_name\":\"" << jsonEscape(inst.baseInstanceName)
       << "\",\"array_length\":" << inst.arrayLength
       << ",\"array_index\":" << inst.arrayIndex << ",\"declare_name\":\""
       << jsonEscape(inst.declareName) << "\",\"target_module_name\":\""
       << jsonEscape(inst.targetModuleName)
       << "\",\"is_interface\":" << jsonBool(inst.isInterface)
       << ",\"is_external\":" << jsonBool(inst.isExternal)
       << ",\"clock_binding\":\"" << jsonEscape(inst.clockBinding)
       << "\",\"reset_binding\":\"" << jsonEscape(inst.resetBinding)
       << "\",\"param_overrides\":";
    writeParamList(os, inst.paramOverrides);
    os << ",\"ports\":";
    writeInstancePorts(os, inst.ports);
    os << ",\"accessed_ports\":";
    writeJsonStrList(os, inst.accessedPorts);
    os << ",\"invoked_methods\":";
    writeJsonStrList(os, inst.invokedMethods);
    os << ",\"loc\":";
    writeJsonLoc(os, inst.loc);
    os << "}";
  }
  os << "]";
}

void writeModuleRegions(std::ostringstream &os, const StructuredModule &mod) {
  os << ",\"top_stmts\":";
  writeStructuredStmtArray(os, mod.topStmts);

  os << ",\"func_defs\":[";
  for (size_t i = 0; i < mod.funcDefs.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &fd = mod.funcDefs[i];
    os << "{\"name\":\"" << jsonEscape(fd.name) << "\",\"kind\":\""
       << funcDefKindJson(fd.kind) << "\",\"instance_name\":\""
       << jsonEscape(fd.instanceName) << "\",\"params\":";
    writeFormalParamList(os, fd.params);
    os << ",\"return_port\":\"" << jsonEscape(fd.returnPortName)
       << "\",\"return_width\":" << fd.returnTypeWidth << ",\"body\":";
    writeStructuredStmtArray(os, fd.body);
    os << ",\"loc\":";
    writeJsonLoc(os, fd.loc);
    os << "}";
  }
  os << "]";

  os << ",\"proc_defs\":[";
  for (size_t i = 0; i < mod.procDefs.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &pd = mod.procDefs[i];
    os << "{\"name\":\"" << jsonEscape(pd.name) << "\",\"params\":";
    writeFormalParamList(os, pd.params);
    os << ",\"body\":";
    writeStructuredStmtArray(os, pd.body);
    os << ",\"loc\":";
    writeJsonLoc(os, pd.loc);
    os << "}";
  }
  os << "]";

  os << ",\"state_blocks\":[";
  for (size_t i = 0; i < mod.stateBlocks.size(); ++i) {
    if (i > 0)
      os << ",";
    const auto &sb = mod.stateBlocks[i];
    os << "{\"state_name\":\"" << jsonEscape(sb.stateName)
       << "\",\"fsm_name\":\"" << jsonEscape(sb.fsmName)
       << "\",\"is_initial\":" << jsonBool(sb.isInitial) << ",\"body\":";
    writeStructuredStmtArray(os, sb.body);
    os << ",\"loc\":";
    writeJsonLoc(os, sb.loc);
    os << "}";
  }
  os << "]";
}

void writeStructuredModuleBody(std::ostringstream &os,
                               const StructuredModule &mod) {
  os << "{\"name\":\"" << jsonEscape(mod.specializedName)
     << "\",\"specialized_name\":\"" << jsonEscape(mod.specializedName)
     << "\",\"base_module_name\":\"" << jsonEscape(mod.baseModuleName)
     << "\",\"is_top\":" << jsonBool(mod.isTop)
     << ",\"is_simulation\":" << jsonBool(mod.isSimulation)
     << ",\"is_interface\":" << jsonBool(mod.isInterface)
     << ",\"is_external\":" << jsonBool(mod.isExternal)
     << ",\"clock_name\":\"" << jsonEscape(mod.clockName)
     << "\",\"reset_name\":\"" << jsonEscape(mod.resetName)
     << "\",\"clock_positive\":" << jsonBool(mod.clockPositive)
     << ",\"reset_positive\":" << jsonBool(mod.resetPositive)
     << ",\"reset_mode\":\"" << resetModeJson(mod.resetMode) << "\",\"loc\":";
  writeJsonLoc(os, mod.loc);
  os << ",\"declare_loc\":";
  writeJsonLoc(os, mod.declareLoc);
  os << ",\"resolved_params\":";
  writeParamList(os, mod.resolvedParams);
  os << ",\"structs\":";
  writeModuleStructs(os, mod.structs);
  os << ",\"ports\":";
  writeModulePorts(os, mod.ports);
  os << ",\"signals\":";
  writeModuleSignals(os, mod.signals);
  os << ",\"control_ports\":";
  writeModuleControlPorts(os, mod.controlPorts);
  os << ",\"fsm_states\":";
  writeModuleFsms(os, mod.fsmStates);
  os << ",\"instances\":";
  writeModuleInstances(os, mod.instances);
  writeModuleRegions(os, mod);
  os << "}";
}

} // namespace

std::string structuredModuleToJson(const StructuredModule &mod) {
  std::ostringstream os;
  writeStructuredModuleBody(os, mod);
  os << "\n";
  return os.str();
}

std::string structuredProgramToJson(const StructuredProgram &prog) {
  std::ostringstream os;
  os << "{\"schema_version\":\"1.0\",\"top_module\":\""
     << jsonEscape(prog.topModule) << "\",\"modules\":[";
  for (size_t i = 0; i < prog.modules.size(); ++i) {
    if (i > 0)
      os << ",";
    writeStructuredModuleBody(os, prog.modules[i]);
  }
  os << "]}\n";
  return os.str();
}

} // namespace nsx::fe
