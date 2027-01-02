// SPDX-License-Identifier: Apache-2.0
#include "PpaAnalysis.h"

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include "llvm/ADT/DenseMap.h" // IWYU pragma: keep
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace nsx::cli {

using namespace nsx::fe;

namespace {

struct SvNsxSymbol {
  std::string svName;
  std::string nsxBaseName;
  std::string fsmStatesSuffix;
  std::string kind;
  unsigned width = 1;
  int priority = 0;
  bool isImplicit = false;
  std::string file;
  int line = 0;
};

struct PrefixMapping {
  std::string irPrefix;
  std::string nsxPrefix;
};

struct LtpStep {
  std::string tag;
  std::string netName;
  std::string viaCell;
  int bit = -1;
};

struct ParsedLtpPath {
  uint64_t depth = 0;
  std::vector<LtpStep> numberedSteps;
  std::optional<LtpStep> ffStep;
};

struct BitSymRef {
  std::string svKey;
  int bit = 0;
  int priority = 0;
};

struct NetlistIndex {
  std::unordered_map<std::string, std::vector<int>> netBits;
  std::unordered_map<int, BitSymRef> bitToSym;
  std::unordered_map<std::string, BitSymRef> cellToSym;
  std::unordered_map<std::string, std::vector<int>> combCellInBits;
  std::unordered_map<int, std::string> bitDriverCombCell;
};

std::string stripRtlilSlash(std::string_view raw) {
  while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front())))
    raw.remove_prefix(1);
  while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back())))
    raw.remove_suffix(1);
  if (!raw.empty() && raw.front() == '\\')
    raw.remove_prefix(1);
  return std::string(raw);
}

constexpr std::string_view kDspMulCellType = "__nsx_dsp_mul";

bool isGateFfCellType(std::string_view ty) {
  return ty.rfind("$_DFF", 0) == 0 || ty.rfind("$_SDFF", 0) == 0 ||
         ty.rfind("$_ALDFF", 0) == 0 || ty.rfind("$_DLATCH", 0) == 0 ||
         ty.rfind("$_SR_", 0) == 0 || ty == "$_FF_";
}

bool isMemoryMacroCellType(std::string_view ty) {
  return ty == "$mem_v2" || ty == "$mem";
}

bool isDspMacroCellType(std::string_view ty) {
  return ty == kDspMulCellType || stripRtlilSlash(ty) == kDspMulCellType;
}

const CoreModule *findCoreModuleByName(const CoreProgram &prog,
                                       std::string_view name) {
  for (const auto &cm : prog.modules) {
    if (cm.name == name)
      return &cm;
  }
  return nullptr;
}

const StructuredModule *
findStructuredModuleByName(const StructuredProgram &prog,
                           std::string_view specName) {
  for (const auto &sm : prog.modules) {
    if (sm.specializedName == specName)
      return &sm;
  }
  return nullptr;
}

const StructuredModule *
resolveRootStructuredModule(const StructuredProgram &prog,
                            std::string_view topName) {
  if (const auto *exact = findStructuredModuleByName(prog, topName))
    return exact;
  for (const auto &sm : prog.modules) {
    if (sm.isTop)
      return &sm;
  }
  return nullptr;
}

std::string formatInstNsxSegment(const StructuredInstance &inst) {
  if (!inst.instanceName.empty())
    return inst.instanceName;
  if (inst.arrayLength > 0 && inst.arrayIndex >= 0)
    return inst.baseInstanceName + "[" + std::to_string(inst.arrayIndex) + "]";
  return inst.baseInstanceName;
}

std::string formatInstIrSegment(const StructuredInstance &inst) {
  std::string seg = inst.baseInstanceName.empty() ? inst.instanceName
                                                  : inst.baseInstanceName;
  if (inst.arrayLength > 0 && inst.arrayIndex >= 0)
    seg += "__" + std::to_string(inst.arrayIndex);
  return seg;
}

struct HierarchyPrefixTables {
  std::vector<PrefixMapping> prefixes;
  std::unordered_map<std::string, std::string> fsmLocToPrefix;
  std::unordered_set<std::string> ambiguousFsmLocs;
};

std::string makeLocKey(const SourceLoc &loc) {
  return loc.file + ":" + std::to_string(loc.line);
}

void recordFsmLocPrefixes(const StructuredModule &sm,
                          const std::string &nsxPrefix,
                          HierarchyPrefixTables &tables) {
  if (nsxPrefix.empty())
    return;
  for (const auto &fsm : sm.fsmStates) {
    std::string key = makeLocKey(fsm.loc);
    auto it = tables.fsmLocToPrefix.find(key);
    if (it == tables.fsmLocToPrefix.end()) {
      tables.fsmLocToPrefix.emplace(std::move(key), nsxPrefix);
    } else if (it->second != nsxPrefix) {
      tables.ambiguousFsmLocs.insert(key);
    }
  }
}

void walkHierarchyPrefixes(const StructuredProgram &prog,
                           const StructuredModule &curMod,
                           const std::string &irBase,
                           const std::string &nsxBase,
                           std::unordered_set<std::string> &ancestorSpecs,
                           HierarchyPrefixTables &tables) {
  if (!ancestorSpecs.insert(curMod.specializedName).second)
    return;
  recordFsmLocPrefixes(curMod, nsxBase, tables);
  for (const auto &inst : curMod.instances) {
    std::string nextIr = irBase + formatInstIrSegment(inst) + "__";
    std::string nextNsx = nsxBase + formatInstNsxSegment(inst) + ".";
    tables.prefixes.push_back({nextIr, nextNsx});
    if (const auto *childSm =
            findStructuredModuleByName(prog, inst.targetModuleName)) {
      walkHierarchyPrefixes(prog, *childSm, nextIr, nextNsx, ancestorSpecs,
                            tables);
    }
  }
  ancestorSpecs.erase(curMod.specializedName);
}

HierarchyPrefixTables buildPrefixTables(const StructuredProgram &prog,
                                        std::string_view topName) {
  HierarchyPrefixTables tables;
  const StructuredModule *topSm = resolveRootStructuredModule(prog, topName);
  if (topSm != nullptr) {
    std::unordered_set<std::string> ancestorSpecs;
    walkHierarchyPrefixes(prog, *topSm, "", "", ancestorSpecs, tables);
  }

  std::sort(tables.prefixes.begin(), tables.prefixes.end(),
            [](const PrefixMapping &a, const PrefixMapping &b) {
              return a.irPrefix.size() > b.irPrefix.size();
            });
  return tables;
}

std::pair<std::string, std::string>
matchInstancePrefix(const std::vector<PrefixMapping> &prefixes,
                    const std::string &irName) {
  for (const auto &pm : prefixes) {
    if (irName.size() > pm.irPrefix.size() &&
        irName.compare(0, pm.irPrefix.size(), pm.irPrefix) == 0) {
      return {pm.nsxPrefix, irName.substr(pm.irPrefix.size())};
    }
  }
  return {"", irName};
}

bool isDigitsOnly(std::string_view s) {
  if (s.empty())
    return false;
  return std::all_of(s.begin(), s.end(), [](unsigned char c) {
    return std::isdigit(c) != 0;
  });
}

std::string decodeFallbackIrSegments(std::string_view raw) {
  std::vector<std::string_view> parts;
  size_t pos = 0;
  while (pos <= raw.size()) {
    size_t sep = raw.find("__", pos);
    if (sep == std::string_view::npos) {
      parts.push_back(raw.substr(pos));
      break;
    }
    parts.push_back(raw.substr(pos, sep - pos));
    pos = sep + 2U;
  }
  std::string out;
  for (std::string_view part : parts) {
    if (part == "m" || part.empty())
      continue;
    if (isDigitsOnly(part) && !out.empty()) {
      out += "[";
      out += part;
      out += "]";
    } else {
      if (!out.empty())
        out.push_back('.');
      out += part;
    }
  }
  return out.empty() ? std::string(raw) : out;
}

std::string formatFsmStatesSuffix(const std::vector<std::string> &states) {
  if (states.empty())
    return "";
  std::string out = " (";
  const size_t limit = std::min<size_t>(states.size(), 4U);
  for (size_t i = 0; i < limit; ++i) {
    if (i > 0U)
      out.push_back('/');
    out += states[i];
  }
  if (states.size() > limit)
    out += "/...";
  out.push_back(')');
  return out;
}

const char *portKindLabel(CorePort::Dir dir) {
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

void registerPortSymbols(const CoreModule &mod,
                         std::unordered_map<std::string, SvNsxSymbol> &out) {
  for (const auto &p : mod.ports) {
    SvNsxSymbol sym;
    sym.svName = p.name;
    sym.nsxBaseName = p.name;
    sym.kind = portKindLabel(p.dir);
    sym.width = p.width;
    sym.priority = p.isImplicit ? 1 : 4;
    sym.isImplicit = p.isImplicit;
    sym.file = p.loc.file;
    sym.line = p.loc.line;
    out[p.name] = sym;

    if (p.dir == CorePort::Dir::Output) {
      SvNsxSymbol shadow = sym;
      shadow.svName = "__out_" + p.name;
      out[shadow.svName] = std::move(shadow);
    } else if (p.dir == CorePort::Dir::Inout) {
      SvNsxSymbol res = sym;
      res.svName = p.name + "__resolved";
      out[res.svName] = std::move(res);
    }
  }
}

SvNsxSymbol buildRegSymbol(const CoreReg &r,
                           const HierarchyPrefixTables &tables) {
  auto [nsxPref, rem] = matchInstancePrefix(tables.prefixes, r.name);
  SvNsxSymbol sym;
  sym.svName = r.name;
  sym.width = r.width;
  sym.priority = 5;
  sym.file = r.loc.file;
  sym.line = r.loc.line;

  if (r.isFsmState) {
    std::string locKey = makeLocKey(r.loc);
    if (nsxPref.empty() && !tables.ambiguousFsmLocs.count(locKey)) {
      auto fit = tables.fsmLocToPrefix.find(locKey);
      if (fit != tables.fsmLocToPrefix.end())
        nsxPref = fit->second;
    }
    sym.kind = "fsm_state";
    sym.nsxBaseName = nsxPref + "state";
    sym.fsmStatesSuffix = formatFsmStatesSuffix(r.fsmStateNames);
    return sym;
  }

  sym.kind = "reg";
  constexpr std::string_view procPref = "__proc_";
  constexpr std::string_view procSuf = "_active";
  if (r.displayName.size() > procPref.size() + procSuf.size() &&
      r.displayName.compare(0, procPref.size(), procPref) == 0 &&
      r.displayName.compare(r.displayName.size() - procSuf.size(),
                            procSuf.size(), procSuf) == 0) {
    sym.nsxBaseName =
        nsxPref + r.displayName.substr(procPref.size(),
                                       r.displayName.size() - procPref.size() -
                                           procSuf.size());
    return sym;
  }
  if (r.displayName.rfind("__seq_", 0) == 0) {
    sym.nsxBaseName = nsxPref + "seq_state";
    return sym;
  }
  if (!r.displayName.empty() && r.displayName.rfind("__", 0) != 0) {
    sym.nsxBaseName = nsxPref + r.displayName;
    return sym;
  }
  sym.nsxBaseName = nsxPref + decodeFallbackIrSegments(rem);
  return sym;
}

std::unordered_map<std::string, SvNsxSymbol>
buildSvSymbolMap(const CoreModule &topMod,
                 const StructuredProgram &structProg) {
  HierarchyPrefixTables tables = buildPrefixTables(structProg, topMod.name);
  std::unordered_map<std::string, SvNsxSymbol> symMap;

  registerPortSymbols(topMod, symMap);
  for (const auto &r : topMod.registers)
    symMap[r.name] = buildRegSymbol(r, tables);

  for (const auto &m : topMod.memories) {
    auto [nsxPref, rem] = matchInstancePrefix(tables.prefixes, m.name);
    SvNsxSymbol sym;
    sym.svName = m.name;
    sym.nsxBaseName = nsxPref + decodeFallbackIrSegments(rem);
    sym.kind = "mem";
    sym.width = m.width;
    sym.priority = 5;
    sym.file = m.loc.file;
    sym.line = m.loc.line;
    symMap[m.name] = std::move(sym);
  }

  for (const auto &w : topMod.wires) {
    if (symMap.count(w.name) > 0U || w.name.rfind("__nsx_ctl_", 0) == 0)
      continue;
    auto [nsxPref, rem] = matchInstancePrefix(tables.prefixes, w.name);
    SvNsxSymbol sym;
    sym.svName = w.name;
    sym.nsxBaseName = nsxPref + decodeFallbackIrSegments(rem);
    sym.kind = "wire";
    sym.width = w.width;
    sym.priority = 2;
    sym.file = w.loc.file;
    sym.line = w.loc.line;
    symMap[w.name] = std::move(sym);
  }
  return symMap;
}

PpaEndpointInfo makeEndpointFromSymbol(const SvNsxSymbol &sym,
                                       const std::string &rawSv, int bit) {
  int normBit =
      (bit >= 0 && static_cast<unsigned>(bit) < sym.width) ? bit : 0;
  std::string nsx = sym.nsxBaseName;
  if (sym.width > 1U)
    nsx += "[" + std::to_string(normBit) + "]";
  nsx += sym.fsmStatesSuffix;

  PpaEndpointInfo ep;
  ep.nsxName = std::move(nsx);
  ep.svName = rawSv.empty() ? sym.svName : rawSv;
  ep.bit = normBit;
  ep.kind = sym.kind;
  ep.file = sym.file;
  ep.line = sym.line;
  return ep;
}

std::pair<std::string, int> inferModuleOriginLoc(const CoreModule &mod) {
  auto checkVec = [](const auto &vec) -> std::optional<SourceLoc> {
    for (const auto &el : vec) {
      if (!el.loc.file.empty() && el.loc.line > 0)
        return el.loc;
    }
    return std::nullopt;
  };
  if (auto loc = checkVec(mod.ports))
    return {loc->file, loc->line};
  if (auto loc = checkVec(mod.registers))
    return {loc->file, loc->line};
  if (auto loc = checkVec(mod.outputs))
    return {loc->file, loc->line};
  if (auto loc = checkVec(mod.wires))
    return {loc->file, loc->line};
  return {"", 0};
}

bool parseYosysStatJson(const std::string &statText,
                        const std::string &modName, PpaModuleMetrics &metrics,
                        std::string &yosysVerOut, std::string &errOut) {
  llvm::Expected<llvm::json::Value> parsed = llvm::json::parse(statText);
  if (!parsed) {
    errOut = "failed parsing Yosys stat JSON output";
    llvm::consumeError(parsed.takeError());
    return false;
  }
  const auto *root = parsed->getAsObject();
  if (root == nullptr) {
    errOut = "invalid Yosys stat JSON root";
    return false;
  }
  if (auto creator = root->getString("creator"))
    yosysVerOut = creator->str();

  const llvm::json::Object *modObj = nullptr;
  if (const auto *mods = root->getObject("modules")) {
    modObj = mods->getObject("\\" + modName);
    if (modObj == nullptr)
      modObj = mods->getObject(modName);
  }
  if (modObj == nullptr)
    modObj = root->getObject("design");
  if (modObj == nullptr) {
    errOut = "missing module '" + modName + "' in Yosys stat JSON";
    return false;
  }

  metrics.combCells = 0;
  metrics.dspCells = 0;
  metrics.ffBits = 0;
  if (const auto *byType = modObj->getObject("num_cells_by_type")) {
    for (const auto &kv : *byType) {
      int64_t cnt = kv.second.getAsInteger().value_or(0);
      if (cnt <= 0)
        continue;
      std::string cellTy = kv.first.str();
      if (isGateFfCellType(cellTy))
        metrics.ffBits += static_cast<uint64_t>(cnt);
      else if (isDspMacroCellType(cellTy))
        metrics.dspCells += static_cast<uint64_t>(cnt);
      else if (cellTy.rfind("$_", 0) == 0)
        metrics.combCells += static_cast<uint64_t>(cnt);
    }
  }
  metrics.gateCells = metrics.combCells + metrics.ffBits;
  return true;
}

uint64_t parseRtlilParamUint(const llvm::json::Object &params,
                             llvm::StringRef key) {
  if (auto iv = params.getInteger(key))
    return iv > 0 ? static_cast<uint64_t>(*iv) : 0ULL;
  auto sv = params.getString(key);
  if (!sv)
    return 0ULL;
  uint64_t val = 0;
  for (char c : *sv) {
    if (c != '0' && c != '1')
      return 0ULL;
    val = (val << 1U) | static_cast<uint64_t>(c - '0');
  }
  return val;
}

std::vector<int> extractConnBitIds(const llvm::json::Array *arr) {
  std::vector<int> out;
  if (arr == nullptr)
    return out;
  out.reserve(arr->size());
  for (const auto &v : *arr) {
    if (auto iv = v.getAsInteger())
      out.push_back(static_cast<int>(*iv));
    else
      out.push_back(-1);
  }
  return out;
}

void updateBitSymMapping(int bitId, const BitSymRef &cand,
                         std::unordered_map<int, BitSymRef> &bitMap) {
  if (bitId < 0)
    return;
  auto it = bitMap.find(bitId);
  if (it == bitMap.end() || cand.priority > it->second.priority)
    bitMap[bitId] = cand;
}

void indexNetlistModuleNames(
    const llvm::json::Object &modObj,
    const std::unordered_map<std::string, SvNsxSymbol> &symMap,
    NetlistIndex &idxOut) {
  const auto *netnames = modObj.getObject("netnames");
  if (netnames == nullptr)
    return;
  for (const auto &kv : *netnames) {
    std::string netName = stripRtlilSlash(kv.first.str());
    const auto *nObj = kv.second.getAsObject();
    if (nObj == nullptr)
      continue;
    std::vector<int> bits = extractConnBitIds(nObj->getArray("bits"));
    auto sit = symMap.find(netName);
    if (sit != symMap.end()) {
      for (size_t k = 0; k < bits.size(); ++k) {
        updateBitSymMapping(
            bits[k], {netName, static_cast<int>(k), sit->second.priority},
            idxOut.bitToSym);
      }
    }
    idxOut.netBits.emplace(std::move(netName), std::move(bits));
  }
}

struct CoreMemLayout {
  uint64_t totalBits = 0;
  uint64_t wordWidth = 0;
};

uint64_t resolveMemoryMacroLayout(
    const std::string &memId, const llvm::json::Object *params,
    const std::unordered_map<std::string, CoreMemLayout> &coreMems,
    uint64_t &memBitsAccum) {
  uint64_t wordWidth = 0;
  auto mit = coreMems.find(memId);
  if (mit != coreMems.end()) {
    memBitsAccum += mit->second.totalBits;
    wordWidth = mit->second.wordWidth;
  } else if (params != nullptr) {
    wordWidth = parseRtlilParamUint(*params, "WIDTH");
    memBitsAccum += parseRtlilParamUint(*params, "SIZE") * wordWidth;
  }
  if (wordWidth == 0ULL && params != nullptr)
    wordWidth = parseRtlilParamUint(*params, "WIDTH");
  return wordWidth;
}

void indexMemoryMacroCell(
    const std::string &cellName, const llvm::json::Object &cObj,
    const std::unordered_map<std::string, CoreMemLayout> &coreMems,
    uint64_t &memBitsAccum, NetlistIndex *idxOut) {
  const auto *params = cObj.getObject("parameters");
  std::string memId = cellName;
  if (params != nullptr) {
    if (auto mid = params->getString("MEMID"))
      memId = stripRtlilSlash(*mid);
  }
  const uint64_t wordWidth =
      resolveMemoryMacroLayout(memId, params, coreMems, memBitsAccum);
  if (idxOut == nullptr)
    return;
  idxOut->cellToSym[cellName] = {memId, 0, 5};
  const auto *conns = cObj.getObject("connections");
  if (conns == nullptr)
    return;
  auto rdBits = extractConnBitIds(conns->getArray("RD_DATA"));
  for (size_t k = 0; k < rdBits.size(); ++k) {
    int memBit = (wordWidth > 0ULL) ? static_cast<int>(k % wordWidth)
                                    : static_cast<int>(k);
    updateBitSymMapping(rdBits[k], {memId, memBit, 5}, idxOut->bitToSym);
  }
}

void indexGateFfCell(const std::string &cellName,
                     const llvm::json::Object &conns, NetlistIndex &idxOut) {
  auto qBits = extractConnBitIds(conns.getArray("Q"));
  if (qBits.empty() || qBits[0] < 0)
    return;
  auto bitIt = idxOut.bitToSym.find(qBits[0]);
  if (bitIt != idxOut.bitToSym.end())
    idxOut.cellToSym[cellName] = bitIt->second;
}

void indexGateCombCell(std::string cellName, const llvm::json::Object &conns,
                       NetlistIndex &idxOut) {
  std::vector<int> inBits;
  for (const auto &ckv : conns) {
    std::string portName = ckv.first.str();
    auto pBits = extractConnBitIds(ckv.second.getAsArray());
    if (portName == "Y") {
      for (int yb : pBits) {
        if (yb >= 0)
          idxOut.bitDriverCombCell[yb] = cellName;
      }
      continue;
    }
    for (int b : pBits) {
      if (b >= 0)
        inBits.push_back(b);
    }
  }
  idxOut.combCellInBits.emplace(std::move(cellName), std::move(inBits));
}

void indexSingleNetlistCell(
    std::string cellName, const llvm::json::Object &cObj,
    const std::unordered_map<std::string, CoreMemLayout> &coreMems,
    uint64_t &memBitsAccum, NetlistIndex *idxOut) {
  std::string_view cType = cObj.getString("type").value_or("");
  if (isMemoryMacroCellType(cType)) {
    indexMemoryMacroCell(cellName, cObj, coreMems, memBitsAccum, idxOut);
    return;
  }
  const auto *conns = cObj.getObject("connections");
  if (idxOut == nullptr || conns == nullptr)
    return;
  if (isGateFfCellType(cType))
    indexGateFfCell(cellName, *conns, *idxOut);
  else if (cType.rfind("$_", 0) == 0 || isDspMacroCellType(cType))
    indexGateCombCell(std::move(cellName), *conns, *idxOut);
}

std::unordered_map<std::string, CoreMemLayout>
buildKnownMemLayouts(const PpaTargetModule &targetMod) {
  std::unordered_map<std::string, CoreMemLayout> layouts;
  if (targetMod.coreMod != nullptr) {
    for (const auto &cm : targetMod.coreMod->memories) {
      layouts[cm.name] = {static_cast<uint64_t>(cm.depth) *
                              static_cast<uint64_t>(cm.width),
                          static_cast<uint64_t>(cm.width)};
    }
    return layouts;
  }
  if (targetMod.structMod != nullptr) {
    for (const auto &sig : targetMod.structMod->signals) {
      if (sig.kind == StructuredSignal::Kind::Mem) {
        layouts[sig.name] = {static_cast<uint64_t>(sig.depth) *
                                 static_cast<uint64_t>(sig.width),
                             static_cast<uint64_t>(sig.width)};
      }
    }
  }
  return layouts;
}

bool parseYosysNetlistJson(
    const std::string &netText, const PpaTargetModule &targetMod,
    const std::unordered_map<std::string, SvNsxSymbol> *symMap,
    uint64_t &memoryBitsOut, NetlistIndex *idxOut, std::string &errOut) {
  llvm::Expected<llvm::json::Value> parsed = llvm::json::parse(netText);
  if (!parsed) {
    errOut = "failed parsing Yosys netlist JSON";
    llvm::consumeError(parsed.takeError());
    return false;
  }
  const auto *root = parsed->getAsObject();
  const auto *mods = root ? root->getObject("modules") : nullptr;
  const llvm::json::Object *modObj = nullptr;
  if (mods != nullptr) {
    modObj = mods->getObject(targetMod.moduleName);
    if (modObj == nullptr)
      modObj = mods->getObject("\\" + targetMod.moduleName);
  }
  if (modObj == nullptr) {
    errOut =
        "missing module '" + targetMod.moduleName + "' in Yosys netlist JSON";
    return false;
  }

  if (idxOut != nullptr && symMap != nullptr)
    indexNetlistModuleNames(*modObj, *symMap, *idxOut);

  auto coreMems = buildKnownMemLayouts(targetMod);

  memoryBitsOut = 0;
  if (const auto *cells = modObj->getObject("cells")) {
    for (const auto &kv : *cells) {
      const auto *cObj = kv.second.getAsObject();
      if (cObj == nullptr)
        continue;
      std::string cName = stripRtlilSlash(kv.first.str());
      indexSingleNetlistCell(std::move(cName), *cObj, coreMems, memoryBitsOut,
                             idxOut);
    }
  }
  return true;
}

bool parseTrailingSpaceBracketBit(std::string_view sig, std::string &netOut,
                                  int &bitOut) {
  if (sig.empty() || sig.back() != ']')
    return false;
  size_t lb = sig.rfind(" [");
  if (lb == std::string_view::npos)
    return false;
  std::string_view digits = sig.substr(lb + 2U, sig.size() - lb - 3U);
  if (!isDigitsOnly(digits) || digits.size() > 7U)
    return false;
  bitOut = std::stoi(std::string(digits));
  netOut = stripRtlilSlash(sig.substr(0, lb));
  return true;
}

std::optional<LtpStep> parseSingleLtpStepLine(std::string_view line) {
  while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front())))
    line.remove_prefix(1);
  while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back())))
    line.remove_suffix(1);
  size_t colon = line.find(':');
  if (colon == std::string_view::npos || colon == 0U)
    return std::nullopt;

  std::string_view tag = line.substr(0, colon);
  if (tag != "ff" && !isDigitsOnly(tag))
    return std::nullopt;

  std::string_view rest = line.substr(colon + 1U);
  while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.front())))
    rest.remove_prefix(1);

  LtpStep step;
  step.tag = std::string(tag);
  if (!rest.empty() && rest.back() == ')') {
    size_t viaPos = rest.rfind(" (via ");
    if (viaPos != std::string_view::npos) {
      step.viaCell = stripRtlilSlash(
          rest.substr(viaPos + 6U, rest.size() - viaPos - 7U));
      rest = rest.substr(0, viaPos);
    }
  }
  if (!parseTrailingSpaceBracketBit(rest, step.netName, step.bit))
    step.netName = stripRtlilSlash(rest);
  return step;
}

bool parseLtpText(const std::string &ltpText, ParsedLtpPath &out) {
  out = ParsedLtpPath{};
  bool foundHeader = false;
  std::istringstream iss(ltpText);
  std::string line;
  while (std::getline(iss, line)) {
    if (!foundHeader) {
      size_t lenPos = line.find("(length=");
      if (line.find("Longest topological path in ") != std::string::npos &&
          lenPos != std::string::npos) {
        size_t numStart = lenPos + 8U;
        size_t rp = line.find(')', numStart);
        if (rp != std::string::npos &&
            isDigitsOnly(
                std::string_view(line).substr(numStart, rp - numStart))) {
          out.depth = std::stoull(line.substr(numStart, rp - numStart));
          foundHeader = true;
        }
      }
      continue;
    }
    auto step = parseSingleLtpStepLine(line);
    if (!step.has_value())
      continue;
    if (step->tag == "ff")
      out.ffStep = std::move(*step);
    else
      out.numberedSteps.push_back(std::move(*step));
  }
  return foundHeader;
}

std::optional<BitSymRef> lookupNetBitSym(const NetlistIndex &netIdx,
                                         const std::string &netName, int bit) {
  auto nit = netIdx.netBits.find(netName);
  if (nit == netIdx.netBits.end() || nit->second.empty())
    return std::nullopt;
  size_t idx =
      (bit >= 0 && static_cast<size_t>(bit) < nit->second.size())
          ? static_cast<size_t>(bit)
          : 0U;
  int bitId = nit->second[idx];
  auto bitIt = netIdx.bitToSym.find(bitId);
  if (bitIt != netIdx.bitToSym.end())
    return bitIt->second;
  return std::nullopt;
}

std::optional<BitSymRef> traceCombBackToKnownStart(const NetlistIndex &netIdx,
                                                   const std::string &cellName) {
  std::vector<std::string> queue = {cellName};
  std::unordered_set<std::string> visited = {cellName};
  for (size_t qi = 0; qi < queue.size() && qi < 256U; ++qi) {
    auto cit = netIdx.combCellInBits.find(queue[qi]);
    if (cit == netIdx.combCellInBits.end())
      continue;
    for (int bId : cit->second) {
      auto sit = netIdx.bitToSym.find(bId);
      if (sit != netIdx.bitToSym.end() && sit->second.priority >= 4)
        return sit->second;
      auto dit = netIdx.bitDriverCombCell.find(bId);
      if (dit != netIdx.bitDriverCombCell.end() &&
          visited.insert(dit->second).second) {
        queue.push_back(dit->second);
      }
    }
  }
  return std::nullopt;
}

std::optional<PpaEndpointInfo> findExplicitInputForBitId(
    const CoreModule &topMod,
    const std::unordered_map<std::string, SvNsxSymbol> &symMap,
    const NetlistIndex &netIdx, int bitId) {
  for (const auto &ip : topMod.ports) {
    if (ip.dir != CorePort::Dir::Input || ip.isImplicit)
      continue;
    auto inNit = netIdx.netBits.find(ip.name);
    if (inNit == netIdx.netBits.end())
      continue;
    for (size_t ib = 0; ib < inNit->second.size(); ++ib) {
      if (inNit->second[ib] == bitId) {
        return makeEndpointFromSymbol(symMap.at(ip.name), ip.name,
                                      static_cast<int>(ib));
      }
    }
  }
  return std::nullopt;
}

bool tryMatchZeroDepthOutputBits(
    const CoreModule &topMod, const SvNsxSymbol &outSym,
    const std::vector<int> &outBits,
    const std::unordered_map<std::string, SvNsxSymbol> &symMap,
    const NetlistIndex &netIdx, PpaCriticalPath &cpOut) {
  for (size_t b = 0; b < outBits.size(); ++b) {
    int bitId = outBits[b];
    if (bitId < 0)
      continue;
    if (auto inEp =
            findExplicitInputForBitId(topMod, symMap, netIdx, bitId)) {
      cpOut.startpoint = std::move(*inEp);
      cpOut.endpoint =
          makeEndpointFromSymbol(outSym, outSym.svName, static_cast<int>(b));
      return true;
    }
    auto bitIt = netIdx.bitToSym.find(bitId);
    if (bitIt != netIdx.bitToSym.end() &&
        bitIt->second.svKey != outSym.svName) {
      const auto &srcSym = symMap.at(bitIt->second.svKey);
      cpOut.startpoint =
          makeEndpointFromSymbol(srcSym, srcSym.svName, bitIt->second.bit);
      cpOut.endpoint =
          makeEndpointFromSymbol(outSym, outSym.svName, static_cast<int>(b));
      return true;
    }
  }
  return false;
}

bool tryResolveZeroDepthFeedthrough(
    const CoreModule &topMod,
    const std::unordered_map<std::string, SvNsxSymbol> &symMap,
    const NetlistIndex &netIdx, PpaCriticalPath &cpOut) {
  for (const auto &p : topMod.ports) {
    if (p.dir != CorePort::Dir::Output)
      continue;
    auto outNit = netIdx.netBits.find(p.name);
    auto outSit = symMap.find(p.name);
    if (outNit == netIdx.netBits.end() || outSit == symMap.end())
      continue;
    if (tryMatchZeroDepthOutputBits(topMod, outSit->second, outNit->second,
                                    symMap, netIdx, cpOut)) {
      return true;
    }
  }
  return false;
}

bool isRtlilConstLiteral(std::string_view tok) {
  size_t q = tok.find('\'');
  return q != std::string_view::npos && q > 0U &&
         isDigitsOnly(tok.substr(0, q));
}

PpaEndpointInfo resolveStartpoint(
    const ParsedLtpPath &ltp, const CoreModule &topMod,
    const std::unordered_map<std::string, SvNsxSymbol> &symMap,
    const NetlistIndex &netIdx) {
  auto [modFile, modLine] = inferModuleOriginLoc(topMod);
  if (ltp.numberedSteps.empty())
    return {"", "", 0, "none", modFile, modLine};

  const LtpStep &s0 = ltp.numberedSteps.front();
  auto sit = symMap.find(s0.netName);
  if (sit != symMap.end())
    return makeEndpointFromSymbol(sit->second, s0.netName, s0.bit);

  if (auto viaBit = lookupNetBitSym(netIdx, s0.netName, s0.bit)) {
    const auto &sym = symMap.at(viaBit->svKey);
    return makeEndpointFromSymbol(sym, sym.svName, viaBit->bit);
  }

  for (size_t i = 1; i < ltp.numberedSteps.size(); ++i) {
    if (ltp.numberedSteps[i].viaCell.empty())
      continue;
    if (auto traced =
            traceCombBackToKnownStart(netIdx, ltp.numberedSteps[i].viaCell)) {
      const auto &sym = symMap.at(traced->svKey);
      return makeEndpointFromSymbol(sym, sym.svName, traced->bit);
    }
  }

  if (isRtlilConstLiteral(s0.netName)) {
    std::string nsxLit = (s0.netName == "1'1") ? "1'b1" : "1'b0";
    return {nsxLit, s0.netName, 0, "const", modFile, modLine};
  }
  return {s0.netName, s0.netName, std::max(0, s0.bit), "wire", modFile,
          modLine};
}

bool isSequentialSymKind(std::string_view kind) {
  return kind == "reg" || kind == "fsm_state" || kind == "mem";
}

int inferFfArrivalBit(const ParsedLtpPath &ltp, const LtpStep &ffStep) {
  if (!ltp.numberedSteps.empty() && ltp.numberedSteps.back().bit >= 0)
    return ltp.numberedSteps.back().bit;
  return ffStep.bit;
}

std::optional<PpaEndpointInfo> tryResolveViaSequentialCell(
    const ParsedLtpPath &ltp, const LtpStep &endStep,
    const std::unordered_map<std::string, SvNsxSymbol> &symMap,
    const NetlistIndex &netIdx) {
  if (endStep.viaCell.empty())
    return std::nullopt;
  const int seqBit = inferFfArrivalBit(ltp, endStep);
  auto vit = symMap.find(endStep.viaCell);
  if (vit != symMap.end())
    return makeEndpointFromSymbol(vit->second, vit->second.svName, seqBit);

  auto cit = netIdx.cellToSym.find(endStep.viaCell);
  if (cit != netIdx.cellToSym.end()) {
    const auto &sym = symMap.at(cit->second.svKey);
    int b = (sym.kind == "mem" && seqBit >= 0) ? seqBit : cit->second.bit;
    return makeEndpointFromSymbol(sym, sym.svName, b);
  }
  return std::nullopt;
}

PpaEndpointInfo resolveEndpoint(
    const ParsedLtpPath &ltp, const CoreModule &topMod,
    const std::unordered_map<std::string, SvNsxSymbol> &symMap,
    const NetlistIndex &netIdx) {
  auto [modFile, modLine] = inferModuleOriginLoc(topMod);
  const bool isFfEnd = ltp.ffStep.has_value();
  const LtpStep *endStep = nullptr;
  if (isFfEnd)
    endStep = &(*ltp.ffStep);
  else if (!ltp.numberedSteps.empty())
    endStep = &ltp.numberedSteps.back();
  if (endStep == nullptr)
    return {"", "", 0, "none", modFile, modLine};

  if (isFfEnd) {
    auto sit = symMap.find(endStep->netName);
    if (sit != symMap.end() && isSequentialSymKind(sit->second.kind)) {
      return makeEndpointFromSymbol(sit->second, endStep->netName,
                                    endStep->bit);
    }
    if (auto viaSeq =
            tryResolveViaSequentialCell(ltp, *endStep, symMap, netIdx)) {
      return *viaSeq;
    }
  }

  auto sit = symMap.find(endStep->netName);
  if (sit != symMap.end())
    return makeEndpointFromSymbol(sit->second, endStep->netName, endStep->bit);

  if (auto viaSeq = tryResolveViaSequentialCell(ltp, *endStep, symMap, netIdx))
    return *viaSeq;

  if (auto viaBit = lookupNetBitSym(netIdx, endStep->netName, endStep->bit)) {
    const auto &sym = symMap.at(viaBit->svKey);
    return makeEndpointFromSymbol(sym, sym.svName, viaBit->bit);
  }

  if (isRtlilConstLiteral(endStep->netName)) {
    std::string nsxLit = (endStep->netName == "1'1") ? "1'b1" : "1'b0";
    return {nsxLit, endStep->netName, 0, "const", modFile, modLine};
  }
  return {endStep->netName,
          endStep->netName,
          std::max(0, endStep->bit),
          isFfEnd ? "reg" : "wire",
          modFile,
          modLine};
}

struct ReachableWalkCtx {
  const CoreProgram &coreProg;
  const StructuredProgram &structProg;
  const CoreModule &topMod;
  std::unordered_set<std::string> visitedSpecs;
  std::unordered_set<std::string> seenSpecNames;
  std::vector<PpaTargetModule> ordered;
};

void walkReachableModulesDfs(const std::string &specName,
                             ReachableWalkCtx &ctx) {
  if (!ctx.visitedSpecs.insert(specName).second)
    return;
  const auto *sm = findStructuredModuleByName(ctx.structProg, specName);
  if (sm == nullptr || sm->isExternal || sm->isSimulation)
    return;
  for (const auto &inst : sm->instances)
    walkReachableModulesDfs(inst.targetModuleName, ctx);

  if (!ctx.seenSpecNames.insert(sm->specializedName).second)
    return;
  const CoreModule *cm =
      findCoreModuleByName(ctx.coreProg, sm->specializedName);
  if (cm == nullptr && sm->specializedName == ctx.topMod.name)
    cm = &ctx.topMod;
  ctx.ordered.push_back({sm->specializedName, sm, cm});
}

struct ModuleArtifactInputs {
  const fs::path &workDir;
  size_t index = 0;
  const PpaTargetModule &targetMod;
  const std::unordered_map<std::string, SvNsxSymbol> *topSymMap = nullptr;
};

struct ModuleArtifactOutputs {
  PpaModuleMetrics metrics;
  ParsedLtpPath ltp;
  NetlistIndex netIdx;
  std::string yosysVersion;
};

bool loadAndParseModulePpa(const ModuleArtifactInputs &in,
                           ModuleArtifactOutputs &out, std::string &errOut) {
  std::string statText;
  std::string netText;
  std::string ltpText;
  const std::string idxStr = std::to_string(in.index);
  if (!nsx::driver::readTextFile(in.workDir / ("stat_" + idxStr + ".json"),
                                 statText, errOut) ||
      !nsx::driver::readTextFile(in.workDir / ("net_" + idxStr + ".json"),
                                 netText, errOut) ||
      !nsx::driver::readTextFile(in.workDir / ("ltp_" + idxStr + ".txt"),
                                 ltpText, errOut)) {
    return false;
  }

  const std::string &modName = in.targetMod.moduleName;
  out.metrics = PpaModuleMetrics{};
  out.metrics.moduleName = modName;
  if (!parseYosysStatJson(statText, modName, out.metrics, out.yosysVersion,
                          errOut)) {
    return false;
  }
  NetlistIndex *netIdxPtr =
      (in.topSymMap != nullptr) ? &out.netIdx : nullptr;
  if (!parseYosysNetlistJson(netText, in.targetMod, in.topSymMap,
                             out.metrics.memoryBits, netIdxPtr, errOut)) {
    return false;
  }
  if (!parseLtpText(ltpText, out.ltp)) {
    errOut = "failed parsing Yosys longest topological path output for '" +
             modName + "'";
    return false;
  }
  out.metrics.maxLogicDepth = out.ltp.depth;
  return true;
}

} // namespace

// @req CLI-1.8-002
std::vector<PpaTargetModule>
collectReachablePpaModules(const CoreProgram &coreProg,
                           const StructuredProgram &structProg,
                           const CoreModule &topMod) {
  ReachableWalkCtx ctx{coreProg, structProg, topMod, {}, {}, {}};
  std::string rootSpec = topMod.name;
  if (const auto *rootSm = resolveRootStructuredModule(structProg, topMod.name))
    rootSpec = rootSm->specializedName;
  walkReachableModulesDfs(rootSpec, ctx);
  if (ctx.seenSpecNames.insert(topMod.name).second)
    ctx.ordered.push_back({topMod.name, nullptr, &topMod});
  return std::move(ctx.ordered);
}

std::string buildYosysDspBlackboxSv() {
  return "(* blackbox *)\n"
         "module __nsx_dsp_mul #(\n"
         "  parameter A_SIGNED = 0,\n"
         "  parameter B_SIGNED = 0,\n"
         "  parameter A_WIDTH = 1,\n"
         "  parameter B_WIDTH = 1,\n"
         "  parameter Y_WIDTH = 1\n"
         ") (\n"
         "  input [A_WIDTH-1:0] A,\n"
         "  input [B_WIDTH-1:0] B,\n"
         "  output [Y_WIDTH-1:0] Y\n"
         ");\n"
         "endmodule\n";
}

// @req CLI-1.8-001
// @req CLI-1.8-002
std::string
buildYosysPpaScript(const std::vector<PpaTargetModule> &targetModules,
                    bool keepDsp) {
  std::ostringstream ys;
  if (keepDsp)
    ys << "read_verilog -sv dsp_bb.sv\n";
  ys << "read_verilog -sv mod.sv\n"
     << "design -save orig\n";
  for (size_t i = 0; i < targetModules.size(); ++i) {
    const std::string &mName = targetModules[i].moduleName;
    ys << "design -load orig\n"
       << "hierarchy -check -top \\" << mName << "\n";
    if (keepDsp) {
      ys << "synth -top \\" << mName
         << " -nofsm -nordff -noalumacc -run :fine\n"
         << "chtype -set \\__nsx_dsp_mul t:$mul\n"
         << "alumacc\n";
    } else {
      ys << "synth -top \\" << mName << " -nofsm -nordff -run :fine\n";
    }
    ys << "opt -fast -full\n"
       << "techmap\n"
       << "opt -fast\n"
       << "abc -fast\n"
       << "opt -fast\n"
       << "write_json net_" << i << ".json\n"
       << "tee -q -o stat_" << i << ".json stat -json\n"
       << "tee -q -o ltp_" << i << ".txt ltp -noff\n";
  }
  return ys.str();
}

// @req CLI-1.8-002
bool extractYosysPpaReport(const fs::path &workDir,
                           const std::vector<PpaTargetModule> &targetModules,
                           const StructuredProgram &structProg,
                           const CoreModule &topMod, PpaReport &reportOut,
                           std::string &errOut) {
  if (targetModules.empty()) {
    errOut = "no target modules available for PPA extraction";
    return false;
  }
  const bool keepDsp = reportOut.keepDsp;
  reportOut = PpaReport{};
  reportOut.topModule = topMod.name;
  reportOut.keepDsp = keepDsp;
  auto topSymMap = buildSvSymbolMap(topMod, structProg);

  for (size_t i = 0; i < targetModules.size(); ++i) {
    const PpaTargetModule &tm = targetModules[i];
    const bool isTop = (i + 1U == targetModules.size());
    ModuleArtifactOutputs modOut;
    if (!loadAndParseModulePpa(
            {workDir, i, tm, isTop ? &topSymMap : nullptr}, modOut, errOut)) {
      return false;
    }
    if (!modOut.yosysVersion.empty())
      reportOut.yosysVersion = std::move(modOut.yosysVersion);
    reportOut.modules.push_back(modOut.metrics);

    if (isTop) {
      reportOut.summary = modOut.metrics;
      reportOut.criticalPath.logicDepth = modOut.ltp.depth;
      if (modOut.ltp.depth != 0ULL ||
          !tryResolveZeroDepthFeedthrough(topMod, topSymMap, modOut.netIdx,
                                          reportOut.criticalPath)) {
        reportOut.criticalPath.startpoint =
            resolveStartpoint(modOut.ltp, topMod, topSymMap, modOut.netIdx);
        reportOut.criticalPath.endpoint =
            resolveEndpoint(modOut.ltp, topMod, topSymMap, modOut.netIdx);
      }
    }
  }

  if (reportOut.yosysVersion.empty())
    reportOut.yosysVersion = "Yosys";
  return true;
}

} // namespace nsx::cli
