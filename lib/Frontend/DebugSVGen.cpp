// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/DebugSVGen.h"

#include "DebugSVInternal.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/StructuredIR.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe {

namespace debug_sv_detail {

namespace {

constexpr std::array<std::string_view, 23> kNslOnlyKeywords = {
    "alt",        "any",       "declare",    "finish",    "first_state",
    "func",       "func_in",   "func_out",   "func_self", "goto",
    "invoke",     "label",     "label_name", "mem",       "param_int",
    "param_str",  "proc",      "proc_name",  "seq",       "simulation",
    "state",      "state_name", "variable",
};

constexpr std::array<std::string_view, 68> kVerilatorSymRsvdWords = {
    "MS",               "alignas",       "alignof",      "and",
    "and_eq",           "asm",           "atomic_cancel","atomic_commit",
    "atomic_noexcept",  "auto",          "bitand",       "bitor",
    "bool",             "catch",         "char",         "char16_t",
    "char32_t",         "char8_t",       "class",        "co_await",
    "co_return",        "co_yield",      "compl",        "concept",
    "const_cast",       "consteval",     "constexpr",    "constinit",
    "decltype",         "delete",        "double",       "dynamic_cast",
    "explicit",         "export",        "false",        "float",
    "friend",           "inline",        "interrupt",    "main",
    "mutable",          "namespace",     "new",          "noexcept",
    "not",              "not_eq",        "nullptr",      "operator",
    "or",               "or_eq",         "private",      "protected",
    "public",           "reflexpr",      "register",     "reinterpret_cast",
    "requires",         "sizeof",        "static_assert","static_cast",
    "switch",           "synchronized",  "template",     "this",
    "thread_local",     "throw",         "true",         "try",
};

constexpr std::array<std::string_view, 8> kVerilatorSymRsvdWordsTail = {
    "typeid",  "typename", "using",   "virtual",
    "volatile","wchar_t",  "xor",     "xor_eq",
};

bool isVerilatorSymRsvdWord(std::string_view ident) {
  return std::binary_search(kVerilatorSymRsvdWords.begin(),
                            kVerilatorSymRsvdWords.end(), ident) ||
         std::binary_search(kVerilatorSymRsvdWordsTail.begin(),
                            kVerilatorSymRsvdWordsTail.end(), ident);
}

bool planNeedsVerilatorSymRsvdGuard(const ResolvedModulePlan &plan) {
  return std::any_of(plan.usedIdents.begin(), plan.usedIdents.end(),
                     [](const std::string &id) {
                       return isVerilatorSymRsvdWord(id);
                     });
}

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

constexpr std::string_view kVerilatorPublicFlatRdAttr =
    "/* verilator public_flat_rd */";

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

unsigned parseHexNibble(char ch) {
  if (ch >= '0' && ch <= '9')
    return static_cast<unsigned>(ch - '0');
  if (ch >= 'a' && ch <= 'f')
    return 10U + static_cast<unsigned>(ch - 'a');
  if (ch >= 'A' && ch <= 'F')
    return 10U + static_cast<unsigned>(ch - 'A');
  return 0U;
}

char toHexDigit(unsigned nib) {
  return static_cast<char>(nib < 10U ? ('0' + nib) : ('a' + (nib - 10U)));
}

bool extractHexBitAt(std::string_view hexStr, unsigned bitIdx) {
  const unsigned nibIdx = bitIdx / 4U;
  if (nibIdx >= hexStr.size())
    return false;
  const char digit = hexStr[hexStr.size() - 1U - nibIdx];
  return ((parseHexNibble(digit) >> (bitIdx % 4U)) & 1U) != 0U;
}

std::string maskHexToWidth(unsigned width, std::string_view rawHex) {
  const unsigned w = std::max(1U, width);
  const unsigned maxNibbles = (w + 3U) / 4U;
  std::string trimmed(rawHex.empty() ? std::string_view("0") : rawHex);
  if (trimmed.size() > maxNibbles)
    trimmed = trimmed.substr(trimmed.size() - maxNibbles);
  if (!trimmed.empty() && trimmed.size() == maxNibbles && (w % 4U) != 0U) {
    unsigned topMask = (1U << (w % 4U)) - 1U;
    trimmed[0] = toHexDigit(parseHexNibble(trimmed[0]) & topMask);
  }
  size_t nz = 0;
  while (nz + 1U < trimmed.size() && trimmed[nz] == '0')
    ++nz;
  if (nz > 0)
    trimmed.erase(0, nz);
  return trimmed;
}

std::string buildSignalInitComment(const StructuredSignal &sig) {
  if (!sig.hasInit || sig.kind == StructuredSignal::Kind::Mem)
    return {};
  if (sig.initHex.empty() && (!sig.initHasZ || sig.initZMaskHex.empty()))
    return {};
  const std::string_view valHex = sig.initHex.empty()
                                      ? std::string_view("0")
                                      : std::string_view(sig.initHex);
  return "init: " + formatFourStateLiteral(sig.width, valHex, sig.initZMaskHex,
                                           sig.initHasZ);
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

void reserveNonEmptyIdent(std::string_view name,
                          std::unordered_set<std::string> &used) {
  if (!name.empty())
    used.emplace(name);
}

void reserveModuleTypeIdentifiers(const StructuredModule &mod,
                                  std::string_view modName,
                                  const StructRegistry &structs,
                                  std::unordered_set<std::string> &used) {
  reserveNonEmptyIdent(modName, used);
  for (const auto &rec : structs.orderedDefs)
    reserveNonEmptyIdent(rec.svTypeName, used);
  for (const auto &sd : mod.structs) {
    reserveNonEmptyIdent(sd.name, used);
    reserveNonEmptyIdent(structs.resolveType(modName, sd.name), used);
  }
  for (const auto &p : mod.ports)
    reserveNonEmptyIdent(structs.resolveType(modName, p.structTypeName), used);
  for (const auto &s : mod.signals)
    reserveNonEmptyIdent(structs.resolveType(modName, s.structTypeName), used);
  for (const auto &cp : mod.controlPorts) {
    for (const auto &fp : cp.params) {
      reserveNonEmptyIdent(structs.resolveType(modName, fp.structTypeName),
                           used);
    }
  }
  for (const auto &inst : mod.instances)
    reserveNonEmptyIdent(inst.declareName, used);
}

bool stmtListHasUnclockedSeq(
    const std::vector<std::shared_ptr<StructuredStmt>> &list);

bool stmtHasUnclockedSeq(const StructuredStmt *st) {
  if (st == nullptr)
    return false;
  if (st->kind == StructuredStmt::Kind::SeqBlock)
    return st->seqMeta.clockSignal.empty();
  if (st->kind == StructuredStmt::Kind::SimTaskStmt)
    return st->clockSignal.empty();
  if (stmtListHasUnclockedSeq(st->thenBody) ||
      stmtListHasUnclockedSeq(st->elseBody) ||
      stmtListHasUnclockedSeq(st->stmts)) {
    return true;
  }
  return std::any_of(st->branches.begin(), st->branches.end(),
                     [](const auto &br) {
                       return stmtListHasUnclockedSeq(br.body);
                     });
}

bool stmtListHasUnclockedSeq(
    const std::vector<std::shared_ptr<StructuredStmt>> &list) {
  return std::any_of(list.begin(), list.end(),
                     [](const auto &s) { return stmtHasUnclockedSeq(s.get()); });
}

bool childMapHasImplicitClock(const StructuredModule &mod,
                              const ChildPortMap *childPortMap) {
  if (childPortMap == nullptr)
    return false;
  for (const auto &inst : mod.instances) {
    auto cit = childPortMap->find(effectiveInstanceTarget(inst));
    if (cit == childPortMap->end())
      continue;
    if (std::any_of(cit->second.begin(), cit->second.end(),
                    [](const EmittedPortSpec &ep) {
                      return ep.isImplicit && ep.role == "clock";
                    })) {
      return true;
    }
  }
  return false;
}

bool moduleHasUnclockedLocalSeq(const StructuredModule &mod) {
  if (!mod.fsmStates.empty() || !mod.procDefs.empty())
    return true;
  if (std::any_of(mod.controlPorts.begin(), mod.controlPorts.end(),
                  [](const StructuredControlPort &cp) {
                    return cp.kind == StructuredControlPort::Kind::ProcName;
                  })) {
    return true;
  }
  if (std::any_of(mod.signals.begin(), mod.signals.end(),
                  [](const StructuredSignal &s) {
                    return (s.kind == StructuredSignal::Kind::Reg ||
                            s.kind == StructuredSignal::Kind::StructReg ||
                            s.kind == StructuredSignal::Kind::Mem) &&
                           s.clockSignal.empty();
                  })) {
    return true;
  }
  if (stmtListHasUnclockedSeq(mod.topStmts))
    return true;
  return std::any_of(
      mod.funcDefs.begin(), mod.funcDefs.end(),
      [](const auto &fd) { return stmtListHasUnclockedSeq(fd.body); });
}

bool interfaceModuleNeedsParentClock(const StructuredModule &mod,
                                     const ChildPortMap *childPortMap) {
  if (!mod.isInterface || mod.isExternal || mod.clockName.empty())
    return false;
  if (std::any_of(mod.ports.begin(), mod.ports.end(), [&](const auto &p) {
        return p.name == mod.clockName;
      })) {
    return false;
  }
  return moduleHasUnclockedLocalSeq(mod) ||
         childMapHasImplicitClock(mod, childPortMap);
}

void collectBasePortsAndSignals(
    const StructuredModule &mod, const StructRegistry &structs,
    const ChildPortMap *childPortMap, ResolvedModulePlan &plan,
    std::unordered_set<std::string> &used,
    std::unordered_map<std::string, size_t> &portIdx) {
  plan.symbols.moduleName = effectiveModuleName(mod);
  const std::string &modName = plan.symbols.moduleName;
  reserveModuleTypeIdentifiers(mod, modName, structs, used);

  for (const auto &p : mod.ports) {
    std::string sv = allocateUniqueIdent(p.name, used);
    plan.symbols.portNames[p.name] = sv;
    portIdx[p.name] = plan.ports.size();
    plan.ports.push_back(EmittedPortSpec{
        p.name, std::move(sv), p.dir, std::max(1U, p.width), p.isSigned,
        p.isImplicit, p.role, structs.resolveType(modName, p.structTypeName)});
  }
  if (!mod.isTop && childPortMap != nullptr &&
      interfaceModuleNeedsParentClock(mod, childPortMap)) {
    std::string clkSv = allocateUniqueIdent(mod.clockName, used);
    plan.symbols.portNames[mod.clockName] = clkSv;
    portIdx[mod.clockName] = plan.ports.size();
    plan.ports.push_back(EmittedPortSpec{mod.clockName, std::move(clkSv),
                                         StructuredPort::Dir::Input, 1U, false,
                                         true, "clock", {}});
  }

  for (const auto &s : mod.signals) {
    std::string sv = allocateUniqueIdent(s.name, used);
    plan.symbols.signalNames[s.name] = sv;
    plan.signals.push_back(EmittedSignalSpec{
        s.name, std::move(sv), s.kind, std::max(1U, s.width), s.isSigned,
        s.depth, structs.resolveType(modName, s.structTypeName), false, false,
        StructuredPort::Dir::Input, buildSignalInitComment(s)});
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
    const StructRegistry &structs, ResolvedModulePlan &plan,
    std::unordered_set<std::string> &used,
    std::unordered_map<std::string, size_t> &portIdx) {
  const std::string &modName = plan.symbols.moduleName;
  for (const auto &fp : cp.params) {
    std::string resolvedStruct =
        structs.resolveType(modName, fp.structTypeName);
    auto pit = portIdx.find(fp.name);
    if (pit != portIdx.end()) {
      auto &existing = plan.ports[pit->second];
      if (existing.structTypeName.empty() && !resolvedStruct.empty())
        existing.structTypeName = std::move(resolvedStruct);
      if (fp.isSigned)
        existing.isSigned = true;
      continue;
    }
    std::string synthName = defaultDebugSVControlParamName(cp.name, fp.name);
    std::string sv = allocateUniqueIdent(synthName, used);
    appendSynthesizedPort(
        EmittedPortSpec{synthName, std::move(sv), paramDir,
                        std::max(1U, fp.width), fp.isSigned, false, {},
                        std::move(resolvedStruct)},
        plan, portIdx);
  }
}

void expandBoundaryControlPort(
    const StructuredControlPort &cp, const StructRegistry &structs,
    ResolvedModulePlan &plan, std::unordered_set<std::string> &used,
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

  expandBoundaryControlParams(cp, paramDir, structs, plan, used, portIdx);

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
                                 const StructRegistry &structs,
                                 ResolvedModulePlan &plan,
                                 std::unordered_set<std::string> &used) {
  const std::string &modName = plan.symbols.moduleName;
  for (const auto &fp : cp.params) {
    if (hasLocalModuleSymbol(plan.symbols, fp.name))
      continue;
    std::string synthName = defaultDebugSVControlParamName(cp.name, fp.name);
    std::string sv = allocateUniqueIdent(synthName, used);
    plan.symbols.signalNames[synthName] = sv;
    std::string resolvedStruct =
        structs.resolveType(modName, fp.structTypeName);
    auto sigKind = selectInternalParamSignalKind(isProc, !resolvedStruct.empty());
    plan.signals.push_back(EmittedSignalSpec{
        synthName, std::move(sv), sigKind, std::max(1U, fp.width), fp.isSigned,
        0U, std::move(resolvedStruct), false, false, StructuredPort::Dir::Input,
        {}});
  }
}

void expandInternalControlPort(const StructuredControlPort &cp,
                               const StructRegistry &structs,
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
        cp.name, std::move(sv),
        isProc ? StructuredSignal::Kind::Reg : StructuredSignal::Kind::Wire,
        1U, false, 0U, {}, false, false, StructuredPort::Dir::Input, {}});
  }

  expandInternalControlParams(cp, isProc, structs, plan, used);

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
      retLogical, std::move(retSv), StructuredSignal::Kind::Wire,
      std::max(1U, cp.returnWidth), false, 0U, {}, false, false,
      StructuredPort::Dir::Input, {}});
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

    EmittedFsmSpec spec;
    spec.fsmName = fsm.name;
    spec.enumTypeIdent = std::move(enumTypeSv);
    spec.stateVarIdent = std::move(stateVarSv);
    spec.encodingWidth =
        std::max(fsm.encodingWidth, minEncodingWidth(fsm.states.size()));
    const size_t initIdx =
        (fsm.initialStateIndex < perFsmStates[fi].size())
            ? fsm.initialStateIndex
            : 0U;
    spec.initialStateIdent = perFsmStates[fi][initIdx];
    for (size_t si = 0; si < fsm.states.size(); ++si) {
      naming.stateEnumNames.emplace_back(fsm.states[si], perFsmStates[fi][si]);
      spec.logicalToSvState[fsm.states[si]] = perFsmStates[fi][si];
    }
    plan.symbols.fsms.push_back(std::move(naming));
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
  instSpec.isExternal = inst.isExternal;
  instSpec.externalDeclaredName =
      inst.declareName.empty() ? instSpec.targetModuleName : inst.declareName;
  instSpec.paramOverrides = inst.paramOverrides;
  instSpec.instanceSvIdent = instSv;

  for (const auto &cp : targetPorts) {
    if (cp.isImplicit && (cp.role == "clock" || cp.role == "reset")) {
      const std::string &rawBind =
          (cp.role == "clock") ? inst.clockBinding : inst.resetBinding;
      const std::string &effBind =
          (rawBind.empty() && cp.role == "clock") ? cp.logicalName : rawBind;
      instSpec.bindings.push_back(
          {cp.svIdent, resolveImplicitPortExpr(plan.symbols, effBind)});
      continue;
    }

    std::string netLogical = joinTwoParts(instKey, ".", cp.logicalName);
    std::string netSv = allocateUniqueIdent(
        defaultDebugSVInstancePortNetName(instSv, cp.logicalName), used);
    plan.symbols.instancePortNets[netLogical] = netSv;

    const bool isInout = (cp.dir == StructuredPort::Dir::Inout);
    auto netKind = !cp.structTypeName.empty()
                       ? StructuredSignal::Kind::StructWire
                       : StructuredSignal::Kind::Wire;
    plan.interconnectNets.push_back(EmittedSignalSpec{
        std::move(netLogical), netSv, netKind, std::max(1U, cp.width),
        cp.isSigned, 0U, cp.structTypeName, isInout, true, cp.dir, {}});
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

std::string formatPortDeclLine(const EmittedPortSpec &p,
                               bool emitVisibilityAttrs) {
  const char *dirKw = "inout";
  if (p.dir == StructuredPort::Dir::Input)
    dirKw = "input";
  else if (p.dir == StructuredPort::Dir::Output)
    dirKw = "output";

  const bool isInout = (p.dir == StructuredPort::Dir::Inout);
  std::string line = "  ";
  line += dirKw;
  line.push_back(' ');
  line +=
      formatStructOrLogicType(p.structTypeName, isInout, p.isSigned, p.width);
  appendSepSpaceIfNeeded(line);
  line += formatDebugSVIdent(p.svIdent);
  if (emitVisibilityAttrs) {
    appendSepSpaceIfNeeded(line);
    line += kVerilatorPublicFlatRdAttr;
  }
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

bool structNeedsVerilatorSymRsvdGuard(const EmittedStructRecord &rec) {
  if (isVerilatorSymRsvdWord(rec.svTypeName))
    return true;
  return std::any_of(rec.def.members.begin(), rec.def.members.end(),
                     [](const StructuredStructMember &m) {
                       return isVerilatorSymRsvdWord(m.name);
                     });
}

void writeStructTypedef(std::ostringstream &os,
                        const EmittedStructRecord &rec) {
  const bool guardSym = structNeedsVerilatorSymRsvdGuard(rec);
  if (guardSym)
    os << "/* verilator lint_off SYMRSVDWORD */\n";
  os << "typedef struct packed {\n";
  auto members = sortedMembersMsbToLsb(rec.def);
  for (const auto &m : members) {
    os << "  " << formatPackedLogicType("logic", false, std::max(1U, m.width))
       << " " << formatDebugSVIdent(m.name) << ";\n";
  }
  os << "} " << formatDebugSVIdent(rec.svTypeName) << ";\n";
  if (guardSym)
    os << "/* verilator lint_on SYMRSVDWORD */\n";
}

void writeModuleDeclaration(std::ostringstream &os, const StructuredModule &mod,
                            const ResolvedModulePlan &plan,
                            const DebugSVOptions &opts) {
  const bool emitVis = opts.emitVisibilityAttrs && !mod.isExternal;
  writeModuleOpenHeader(os, mod, plan, emitVis);
  if (!mod.isExternal) {
    writeFsmDeclarations(os, plan.fsms, opts.emitInitComments, emitVis);
    for (const auto &s : plan.signals)
      os << formatSignalDeclLine(s, opts.emitInitComments, emitVis) << "\n";
    for (const auto &net : plan.interconnectNets)
      os << formatSignalDeclLine(net, false, emitVis) << "\n";
    writeChildInstances(os, plan.instances, opts.emitExternalStubs);
  }
  writeModuleCloseFooter(os, plan);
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

void markReachableFromSynth(
    const std::string &name,
    const std::unordered_map<std::string, const StructuredModule *> &byName,
    std::unordered_set<std::string> &keep) {
  if (!keep.insert(name).second)
    return;
  auto it = byName.find(name);
  if (it == byName.end() || it->second == nullptr)
    return;
  for (const auto &inst : it->second->instances) {
    std::string target = effectiveInstanceTarget(inst);
    if (!target.empty())
      markReachableFromSynth(target, byName, keep);
  }
}

std::vector<const StructuredModule *>
filterModulesForRoot(const std::vector<const StructuredModule *> &all,
                     const std::string &rootName) {
  std::unordered_map<std::string, const StructuredModule *> byName;
  for (const StructuredModule *m : all)
    byName[effectiveModuleName(*m)] = m;
  if (byName.count(rootName) == 0)
    return all;
  std::unordered_set<std::string> keep;
  markReachableFromSynth(rootName, byName, keep);
  std::vector<const StructuredModule *> out;
  out.reserve(all.size());
  for (const StructuredModule *m : all) {
    if (keep.count(effectiveModuleName(*m)) > 0)
      out.push_back(m);
  }
  return out;
}
std::vector<const StructuredModule *>
filterModulesForSynthTarget(const std::vector<const StructuredModule *> &all) {
  std::unordered_map<std::string, const StructuredModule *> byName;
  std::unordered_set<std::string> instantiatedBySynth;
  for (const StructuredModule *m : all) {
    byName[effectiveModuleName(*m)] = m;
    if (!m->isSimulation && !m->isExternal) {
      for (const auto &inst : m->instances)
        instantiatedBySynth.insert(effectiveInstanceTarget(inst));
    }
  }
  std::unordered_set<std::string> keep;
  for (const StructuredModule *m : all) {
    std::string nm = effectiveModuleName(*m);
    if (!m->isSimulation && !m->isExternal &&
        instantiatedBySynth.count(nm) == 0) {
      markReachableFromSynth(nm, byName, keep);
    }
  }
  std::vector<const StructuredModule *> out;
  out.reserve(all.size());
  for (const StructuredModule *m : all) {
    if (keep.count(effectiveModuleName(*m)) > 0)
      out.push_back(m);
  }
  return out;
}

StructRegistry buildSingleModuleStructRegistry(const StructuredModule &mod) {
  StructRegistry structs;
  std::unordered_set<std::string> usedTypeNames;
  usedTypeNames.insert(effectiveModuleName(mod));
  for (const auto &inst : mod.instances) {
    std::string target = effectiveInstanceTarget(inst);
    if (!target.empty())
      usedTypeNames.insert(std::move(target));
    if (!inst.declareName.empty())
      usedTypeNames.insert(inst.declareName);
  }
  registerModuleStructs(mod, structs, usedTypeNames);
  return structs;
}

ChildPortMap collectProgramChildPortMap(
    const std::vector<const StructuredModule *> &ordered,
    const StructRegistry &structs) {
  ChildPortMap portMap;
  for (const StructuredModule *mod : ordered) {
    ResolvedModulePlan childPlan = buildModulePlan(*mod, structs, &portMap);
    portMap[effectiveModuleName(*mod)] = std::move(childPlan.ports);
  }
  return portMap;
}

std::string emitModuleImpl(const StructuredModule &mod,
                           const DebugSVOptions &opts,
                           const StructuredProgram *prog,
                           bool includeBehavior) {
  std::ostringstream os;
  if (prog != nullptr) {
    std::vector<StructuredModule> stubs;
    auto ordered = collectOrderedModules(*prog, stubs);
    StructRegistry structs = buildProgramStructRegistry(ordered);
    auto portMap = collectProgramChildPortMap(ordered, structs);
    ResolvedModulePlan plan = buildModulePlan(mod, structs, &portMap);
    if (includeBehavior)
      writeModuleBehavioral(os, mod, plan, structs, opts);
    else
      writeModuleDeclaration(os, mod, plan, opts);
    return os.str();
  }

  StructRegistry structs = buildSingleModuleStructRegistry(mod);
  for (const auto &rec : structs.orderedDefs) {
    writeStructTypedef(os, rec);
    os << "\n";
  }
  ResolvedModulePlan plan = buildModulePlan(mod, structs, nullptr);
  if (includeBehavior)
    writeModuleBehavioral(os, mod, plan, structs, opts);
  else
    writeModuleDeclaration(os, mod, plan, opts);
  return os.str();
}

void noteSkippedExternalModule(std::ostringstream &os,
                               const StructuredModule &mod,
                               std::unordered_set<std::string> &notedExternals,
                               bool &emittedBlock) {
  std::string extName = mod.baseModuleName.empty() ? effectiveModuleName(mod)
                                                   : mod.baseModuleName;
  if (!notedExternals.insert(extName).second)
    return;
  if (emittedBlock)
    os << "\n";
  os << "// external module " << extName << "\n";
  emittedBlock = true;
}

std::string emitProgramImpl(const StructuredProgram &prog,
                            const DebugSVOptions &opts, bool includeBehavior,
                            const char *headerText) {
  std::ostringstream os;
  if (opts.emitHeaderComment)
    os << headerText << "\n";

  std::vector<StructuredModule> synthStubs;
  const bool filterSynth =
      includeBehavior && (opts.target == CompileTarget::Synth);
  auto ordered = collectOrderedModules(prog, synthStubs, filterSynth);
  if (!opts.rootModule.empty())
    ordered = filterModulesForRoot(ordered, opts.rootModule);
  if (ordered.empty())
    return os.str();

  StructRegistry structs = buildProgramStructRegistry(ordered);
  bool emittedBlock = false;
  for (const auto &rec : structs.orderedDefs) {
    if (emittedBlock)
      os << "\n";
    writeStructTypedef(os, rec);
    emittedBlock = true;
  }

  ChildPortMap portMap;
  std::unordered_set<std::string> notedExternals;
  for (const StructuredModule *mod : ordered) {
    ResolvedModulePlan plan = buildModulePlan(*mod, structs, &portMap);
    if (mod->isExternal && !opts.emitExternalStubs) {
      noteSkippedExternalModule(os, *mod, notedExternals, emittedBlock);
      portMap[effectiveModuleName(*mod)] = std::move(plan.ports);
      continue;
    }
    if (emittedBlock)
      os << "\n";
    if (includeBehavior)
      writeModuleBehavioral(os, *mod, plan, structs, opts);
    else
      writeModuleDeclaration(os, *mod, plan, opts);
    portMap[effectiveModuleName(*mod)] = std::move(plan.ports);
    emittedBlock = true;
  }
  return os.str();
}

void populateExternalStubModules(
    const StructuredProgram &prog,
    std::unordered_map<std::string, const StructuredModule *> &byName,
    std::vector<StructuredModule> &synthExternalStubs) {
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
}

} // namespace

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

std::vector<const StructuredModule *>
collectOrderedModules(const StructuredProgram &prog,
                      std::vector<StructuredModule> &synthExternalStubs,
                      bool filterSynthOnly) {
  std::unordered_map<std::string, const StructuredModule *> byName;
  for (const auto &m : prog.modules) {
    std::string nm = effectiveModuleName(m);
    if (!nm.empty() && byName.count(nm) == 0)
      byName[nm] = &m;
  }
  populateExternalStubModules(prog, byName, synthExternalStubs);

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

  if (filterSynthOnly)
    return filterModulesForSynthTarget(tracker.ordered);
  return std::move(tracker.ordered);
}

StructRegistry buildProgramStructRegistry(
    const std::vector<const StructuredModule *> &ordered) {
  StructRegistry structs;
  std::unordered_set<std::string> usedTypeNames;
  for (const StructuredModule *mod : ordered) {
    usedTypeNames.insert(effectiveModuleName(*mod));
    if (!mod->baseModuleName.empty())
      usedTypeNames.insert(mod->baseModuleName);
  }
  for (const StructuredModule *mod : ordered)
    registerModuleStructs(*mod, structs, usedTypeNames);
  return structs;
}

ResolvedModulePlan buildModulePlan(const StructuredModule &mod,
                                   const StructRegistry &structs,
                                   const ChildPortMap *childPortMap) {
  ResolvedModulePlan plan;
  std::unordered_map<std::string, size_t> portIdx;
  collectBasePortsAndSignals(mod, structs, childPortMap, plan, plan.usedIdents,
                             portIdx);

  for (const auto &cp : mod.controlPorts) {
    if (cp.kind == StructuredControlPort::Kind::FuncIn ||
        cp.kind == StructuredControlPort::Kind::FuncOut) {
      expandBoundaryControlPort(cp, structs, plan, plan.usedIdents, portIdx);
    } else {
      expandInternalControlPort(cp, structs, plan, plan.usedIdents);
    }
  }

  resolveFsmSpecs(mod, plan, plan.usedIdents);
  resolveInstanceSpecs(mod, childPortMap, plan, plan.usedIdents);
  return plan;
}

std::string StructRegistry::resolveType(
    std::string_view modName, std::string_view logicalStructName) const {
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

std::string allocateUniqueIdent(std::string_view preferred,
                                std::unordered_set<std::string> &used,
                                std::string_view altFallback) {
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

std::string formatFourStateLiteral(unsigned width, std::string_view valHex,
                                   std::string_view zMaskHex, bool hasZ,
                                   std::string_view xMaskHex, bool hasX) {
  const unsigned w = std::max(1U, width);
  const bool useZ = hasZ && !zMaskHex.empty();
  const bool useX = hasX && !xMaskHex.empty();
  if (!useZ && !useX)
    return std::to_string(w) + "'h" + maskHexToWidth(w, valHex);

  std::string bits;
  bits.reserve(w);
  bool sawAnyZX = false;
  for (unsigned idx = 0; idx < w; ++idx) {
    const unsigned bitPos = w - 1U - idx;
    if (useX && extractHexBitAt(xMaskHex, bitPos)) {
      bits.push_back('x');
      sawAnyZX = true;
    } else if (useZ && extractHexBitAt(zMaskHex, bitPos)) {
      bits.push_back('z');
      sawAnyZX = true;
    } else {
      bits.push_back(extractHexBitAt(valHex, bitPos) ? '1' : '0');
    }
  }
  if (!sawAnyZX)
    return std::to_string(w) + "'h" + maskHexToWidth(w, valHex);
  return std::to_string(w) + "'b" + bits;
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

std::string formatStructOrLogicType(std::string_view resolvedStructType,
                                    bool isInoutNet, bool isSigned,
                                    unsigned width) {
  if (!resolvedStructType.empty()) {
    std::string escaped = formatDebugSVIdent(resolvedStructType);
    return isInoutNet ? ("wire " + escaped) : escaped;
  }
  return formatPackedLogicType(isInoutNet ? "wire" : "logic", isSigned, width);
}

std::string formatSignalDeclLine(const EmittedSignalSpec &s,
                                 bool emitInitComments,
                                 bool emitVisibilityAttrs) {
  const bool useStructType = (s.kind == StructuredSignal::Kind::StructWire ||
                              s.kind == StructuredSignal::Kind::StructReg) &&
                             !s.structTypeName.empty();
  std::string line = "  ";
  line += formatStructOrLogicType(useStructType ? s.structTypeName
                                                : std::string_view{},
                                  s.isInoutNet, s.isSigned, s.width);
  appendSepSpaceIfNeeded(line);
  line += formatDebugSVIdent(s.svIdent);

  if (signalHasUnpackedDimension(s)) {
    unsigned elemCount = std::max(1U, s.depth);
    appendSepSpaceIfNeeded(line);
    line += "[0:" + std::to_string(elemCount - 1U) + "]";
  }
  if (emitVisibilityAttrs) {
    appendSepSpaceIfNeeded(line);
    line += kVerilatorPublicFlatRdAttr;
  }
  line.push_back(';');
  if (emitInitComments && !s.trailingComment.empty())
    line += " // " + s.trailingComment;
  return line;
}

std::string formatSourceLocComment(const SourceLoc &loc,
                                   const DebugSVOptions &opts) {
  if (!opts.emitSourceLocComments || loc.file.empty() || loc.line <= 0)
    return {};
  std::string_view path(loc.file);
  const size_t slash = path.find_last_of("/\\");
  if (slash != std::string_view::npos)
    path.remove_prefix(slash + 1U);
  if (path.empty())
    return {};
  return " // " + std::string(path) + ":" + std::to_string(loc.line);
}

void writeModuleOpenHeader(std::ostringstream &os, const StructuredModule &mod,
                           const ResolvedModulePlan &plan,
                           bool emitVisibilityAttrs) {
  if (planNeedsVerilatorSymRsvdGuard(plan))
    os << "/* verilator lint_off SYMRSVDWORD */\n";
  const std::string modName = effectiveModuleName(mod);
  if (mod.isExternal)
    os << "(* blackbox *)\n";
  std::string head = "module " + formatDebugSVIdent(modName);
  appendSepSpaceIfNeeded(head);
  if (plan.ports.empty()) {
    os << head << "();\n";
    return;
  }
  os << head << "(\n";
  for (size_t i = 0; i < plan.ports.size(); ++i) {
    os << formatPortDeclLine(plan.ports[i], emitVisibilityAttrs);
    if (i + 1U < plan.ports.size())
      os << ",";
    os << "\n";
  }
  os << ");\n";
}

void writeModuleCloseFooter(std::ostringstream &os,
                            const ResolvedModulePlan &plan) {
  os << "endmodule\n";
  if (planNeedsVerilatorSymRsvdGuard(plan))
    os << "/* verilator lint_on SYMRSVDWORD */\n";
}

void writeFsmDeclarations(std::ostringstream &os,
                          const std::vector<EmittedFsmSpec> &fsms,
                          bool emitInitComments, bool emitVisibilityAttrs) {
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
    declLine += formatDebugSVIdent(fsm.stateVarIdent);
    if (emitVisibilityAttrs) {
      appendSepSpaceIfNeeded(declLine);
      declLine += kVerilatorPublicFlatRdAttr;
    }
    declLine.push_back(';');
    if (emitInitComments && !fsm.initialStateIdent.empty())
      declLine += " // init: " + fsm.initialStateIdent;
    os << declLine << "\n";
  }
}

static std::string formatInstanceParamValue(const StructuredParam &param) {
  if (param.isString)
    return "\"" + escapeSVStringLiteral(param.strVal) + "\"";
  if (param.intVal == INT32_MIN)
    return "(-2147483647 - 1)";
  return std::to_string(param.intVal);
}

static void
appendExternalParamOverrides(std::string &head,
                             const std::vector<StructuredParam> &params) {
  if (params.empty())
    return;
  appendSepSpaceIfNeeded(head);
  head += "#(";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i > 0U)
      head += ", ";
    head += ".";
    head += formatDebugSVIdent(params[i].name);
    head += "(";
    head += formatInstanceParamValue(params[i]);
    head += ")";
  }
  head.push_back(')');
}

void writeChildInstances(std::ostringstream &os,
                         const std::vector<EmittedInstanceSpec> &instances,
                         bool emitExternalStubs) {
  for (const auto &inst : instances) {
    const bool useDeclaredExternal = !emitExternalStubs && inst.isExternal;
    const std::string &modIdent =
        (useDeclaredExternal && !inst.externalDeclaredName.empty())
            ? inst.externalDeclaredName
            : inst.targetModuleName;
    std::string head = "  " + formatDebugSVIdent(modIdent);
    if (useDeclaredExternal)
      appendExternalParamOverrides(head, inst.paramOverrides);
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

} // namespace debug_sv_detail

DebugSVOptions makeDebugSVOptions(const CompileConfig &cfg) {
  DebugSVOptions opts;
  opts.emitVisibilityAttrs = cfg.debugMode;
  opts.clockEdge = cfg.clockEdge;
  opts.resetPolarity = cfg.resetPolarity;
  opts.resetMode = cfg.resetMode;
  opts.target = cfg.target;
  opts.compatMode = cfg.compatMode;
  return opts;
}

bool isSystemVerilogKeyword(std::string_view ident) {
  if (ident == "1step")
    return true;
  if (std::binary_search(debug_sv_detail::kNslOnlyKeywords.begin(),
                         debug_sv_detail::kNslOnlyKeywords.end(), ident)) {
    return false;
  }
  return isReservedWord271(std::string(ident));
}

std::string formatDebugSVIdent(std::string_view ident) {
  if (!debug_sv_detail::isSimpleSVIdentifier(ident) ||
      isSystemVerilogKeyword(ident)) {
    return "\\" + debug_sv_detail::sanitizeEscapedBody(ident) + " ";
  }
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
    std::vector<StructuredModule> stubs;
    auto ordered = debug_sv_detail::collectOrderedModules(*prog, stubs);
    auto structs = debug_sv_detail::buildProgramStructRegistry(ordered);
    auto portMap = debug_sv_detail::collectProgramChildPortMap(ordered, structs);
    return debug_sv_detail::buildModulePlan(mod, structs, &portMap).symbols;
  }
  auto structs = debug_sv_detail::buildSingleModuleStructRegistry(mod);
  return debug_sv_detail::buildModulePlan(mod, structs, nullptr).symbols;
}

std::string emitDebugSVModuleDeclarations(const StructuredModule &mod,
                                          const DebugSVOptions &opts,
                                          const StructuredProgram *prog) {
  return debug_sv_detail::emitModuleImpl(mod, opts, prog, false);
}

std::string emitDebugSVDeclarations(const StructuredProgram &prog,
                                    const DebugSVOptions &opts) {
  return debug_sv_detail::emitProgramImpl(
      prog, opts, false,
      "// Generated by NSX (-O0 1:1 Debug SystemVerilog Declarations)");
}

std::string emitDebugSVModule(const StructuredModule &mod,
                              const DebugSVOptions &opts,
                              const StructuredProgram *prog) {
  return debug_sv_detail::emitModuleImpl(mod, opts, prog, true);
}

std::string emitDebugSV(const StructuredProgram &prog,
                        const DebugSVOptions &opts) {
  return debug_sv_detail::emitProgramImpl(
      prog, opts, true, "// Generated by NSX (-O0 1:1 Debug SystemVerilog)");
}

} // namespace nsx::fe
