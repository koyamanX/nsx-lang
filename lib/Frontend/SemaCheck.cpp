// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

namespace nsx::fe::sema_detail {

namespace {

const RawGuardedStmt *
findDuplicateLiveWrite(const std::vector<RawGuardedStmt> &writes,
                       size_t *liveCountOut = nullptr) {
  std::set<GuardPathKey> seenKeys;
  size_t liveCount = 0;
  const RawGuardedStmt *conflict = nullptr;
  for (const auto &w : writes) {
    if (w.dead)
      continue;
    ++liveCount;
    if (!seenKeys.insert(w.pathKey).second) {
      conflict = &w;
      break;
    }
  }
  if (liveCountOut != nullptr)
    *liveCountOut = liveCount;
  return conflict;
}

struct StaticMemWriteConflict {
  const RawMemWrite *write = nullptr;
  uint64_t addr = 0;
  size_t liveWrites = 0;
};

bool isStaticConstMemWrite(const RawMemWrite &w) {
  return !w.dead && w.hasConstAddr && !w.constAddr.isNegative() &&
         w.constAddr.getActiveBits() <= 64;
}

StaticMemWriteConflict
findStaticMemWriteConflict(const std::vector<RawMemWrite> &writes) {
  StaticMemWriteConflict result;
  std::set<std::pair<uint64_t, GuardPathKey>> seenMem;
  for (const auto &w : writes) {
    if (!w.dead)
      ++result.liveWrites;
    if (!isStaticConstMemWrite(w))
      continue;
    uint64_t addr = w.constAddr.getZExtValue();
    if (!seenMem.insert(std::make_pair(addr, w.pathKey)).second) {
      result.write = &w;
      result.addr = addr;
      break;
    }
  }
  return result;
}

void collectCoreExprWireDeps(const CoreExpr *e, std::set<std::string> &deps) {
  if (!e)
    return;
  if (e->kind == CoreExpr::Kind::Wire && !e->name.empty()) {
    deps.insert(e->name);
    return;
  }
  for (const auto &a : e->args)
    collectCoreExprWireDeps(a.get(), deps);
}

void collectStructMemberDeps(const std::string &baseFq,
                             const StructLayout &layout,
                             std::set<std::string> &deps) {
  for (const auto &ml : layout.members)
    deps.insert(baseFq + "__m__" + ml.name);
}

bool isIdentCombDepSymbol(const SymbolEntry &sym) {
  return sym.kind == SymbolEntry::Kind::Wire ||
         sym.kind == SymbolEntry::Kind::Output ||
         sym.kind == SymbolEntry::Kind::FuncOut ||
         sym.kind == SymbolEntry::Kind::FuncSelf || sym.isChildControl;
}

void collectIdentDeps(
    const std::string &fq,
    const std::unordered_map<std::string, SymbolEntry> &syms,
    const std::unordered_map<std::string, StructLayout> &structDefs,
    std::set<std::string> &deps) {
  auto it = syms.find(fq);
  if (it == syms.end())
    return;
  const SymbolEntry &sym = it->second;
  if (sym.kind == SymbolEntry::Kind::Inout) {
    deps.insert(sym.resolvedWire);
    return;
  }
  if (sym.kind == SymbolEntry::Kind::StructVar) {
    const auto &layout = structDefs.at(sym.structName);
    if (!sym.structIsReg && sym.structArrayLen == 0)
      collectStructMemberDeps(fq, layout, deps);
    return;
  }
  if (sym.kind == SymbolEntry::Kind::Variable) {
    if (sym.varBinding)
      collectCoreExprWireDeps(sym.varBinding.get(), deps);
    return;
  }
  if (isIdentCombDepSymbol(sym))
    deps.insert(fq);
}

bool collectStructElemBitSelectDeps(const ResolvedStructElem &rs,
                                    std::set<std::string> &deps) {
  if (!rs.valid || rs.isReg)
    return false;
  collectStructMemberDeps(rs.elemFq, *rs.layout, deps);
  return true;
}

bool isMemberAccessDepKind(SymbolEntry::Kind kind) {
  return kind == SymbolEntry::Kind::Wire || kind == SymbolEntry::Kind::Output ||
         kind == SymbolEntry::Kind::FuncIn ||
         kind == SymbolEntry::Kind::FuncOut ||
         kind == SymbolEntry::Kind::FuncSelf;
}

void collectMemberAccessDeps(
    const std::optional<std::string> &fqOpt,
    const std::unordered_map<std::string, SymbolEntry> &syms,
    std::set<std::string> &deps) {
  if (!fqOpt)
    return;
  auto it = syms.find(*fqOpt);
  if (it != syms.end() && isMemberAccessDepKind(it->second.kind))
    deps.insert(*fqOpt);
}

void collectCalleeSymbolDeps(
    const std::optional<std::string> &fqOpt,
    const std::unordered_map<std::string, SymbolEntry> &syms,
    const std::unordered_map<std::string, StructLayout> &structDefs,
    std::set<std::string> &deps) {
  if (!fqOpt)
    return;
  const auto &sym = syms.at(*fqOpt);
  if (sym.kind == SymbolEntry::Kind::FuncOut ||
      sym.kind == SymbolEntry::Kind::FuncSelf || sym.isChildControl)
    deps.insert(*fqOpt);
  if (sym.funcReturn.empty())
    return;
  auto rit = syms.find(sym.funcReturn);
  if (rit == syms.end())
    return;
  if (rit->second.kind == SymbolEntry::Kind::Inout)
    deps.insert(rit->second.resolvedWire);
  else if (rit->second.kind == SymbolEntry::Kind::StructVar &&
           !rit->second.structIsReg && rit->second.structArrayLen == 0)
    collectStructMemberDeps(sym.funcReturn,
                            structDefs.at(rit->second.structName), deps);
  else if (rit->second.kind == SymbolEntry::Kind::Wire ||
           rit->second.kind == SymbolEntry::Kind::Output)
    deps.insert(sym.funcReturn);
}

} // namespace

void ModuleElaborator::checkProcFormalRegOwnership() {
  if (procFormalOwner_.empty())
    return;
  std::set<std::tuple<std::string, unsigned, unsigned, std::string>> reported;
  for (const auto &[regFq, ownerProcFq] : procFormalOwner_) {
    auto wit = regWrites_.find(regFq);
    if (wit == regWrites_.end())
      continue;
    for (const auto &w : wit->second) {
      if (w.isProcFormalWrite)
        continue;
      auto key =
          std::make_tuple(w.loc.file, w.loc.line, w.loc.column, ownerProcFq);
      if (!reported.insert(key).second)
        continue;
      // @req NSX-8.11-001
      addReq("NSX-8.11-001");
      std::string regDisp = displayNameFor(regFq);
      std::string ownerDisp = displayNameFor(ownerProcFq);
      std::string msg = "register '";
      msg.reserve(96U + regDisp.size() + (ownerDisp.size() * 2U));
      msg.append(regDisp);
      msg.append("' is owned by 'proc_name ");
      msg.append(ownerDisp);
      msg.append("' and cannot be written directly outside calling '");
      msg.append(ownerDisp);
      msg.push_back('\'');
      diag_.error("E4012", "sema", w.loc, msg, "NSX-8.11-001");
    }
  }
}

void ModuleElaborator::checkWriteConflicts() {
  checkProcFormalRegOwnership();
  // 4. Static parallel duplicate write checks (E4031, E4032, E4033) & comb cycles (E4030).
  // @req NSX-5.3-006
  addReqOnce("NSX-5.3-006");
  // Compliance scenarios: combinational/register conflict and priority checks
  // @req NSX-6.4-020
  // @req NSX-6.4-021
  // @req NSX-6.4-022
  // @req NSX-6.4-023
  // Compliance scenarios: alt/any selection & partial assignment diagnostics
  // @req NSX-6.4-024
  // @req NSX-6.4-025
  // @req NSX-6.4-026
  // @req NSX-6.4-027
  // Compliance scenarios: combinational cycle & diagnostic reporting
  // @req NSX-6.4-028
  // @req NSX-6.4-029
  // @req NSX-6.4-030
  // @req NSX-6.4-031
  // Compliance scenarios: memory hazard & register write conflicts
  // @req NSX-6.4-032
  // @req NSX-6.4-033
  // @req NSX-6.4-034
  // @req NSX-6.4-035
  // Compliance scenarios: multi-driver & reset override cases
  // @req NSX-6.4-036
  // @req NSX-6.4-037
  // @req NSX-6.4-038
  // @req NSX-6.4-039
  // @req NSX-6.4-109
  // @req NSX-6.4-110
  for (const auto &[sigName, writes] : combWrites_) {
    const RawGuardedStmt *conflict = findDuplicateLiveWrite(writes);
    if (!conflict)
      continue;
    // @req NSX-5.3-017
    addReq("NSX-5.3-017");
    std::string disp = displayNameFor(sigName);
    diag_.error("E4031", "sema", conflict->loc,
                "unconditional parallel assignments to combinational signal '" +
                    disp + "'",
                "NSX-5.3-017");
  }
  for (const auto &[sigName, writes] : regWrites_) {
    size_t liveCount = 0;
    const RawGuardedStmt *conflict = findDuplicateLiveWrite(writes, &liveCount);
    if (conflict) {
      // @req NSX-2.5-006
      // @req NSX-3.2-012
      // @req NSX-5.3-018
      addReq("NSX-2.5-006");
      addReq("NSX-3.2-012");
      addReq("NSX-5.3-018");
      std::string disp = displayNameFor(sigName);
      diag_.error(
          "E4032", "sema", conflict->loc,
          "unconditional parallel synchronous writes to register '" + disp +
              "'",
          "NSX-5.3-018");
    } else if (liveCount >= 2) {
      // @req NSX-3.2-017
      addReqOnce("NSX-3.2-017");
    }
  }
  for (const auto &mName : memOrder_) {
    StaticMemWriteConflict memConflict =
        findStaticMemWriteConflict(memWrites_[mName]);
    if (memConflict.write) {
      // @req NSX-5.3-019
      addReq("NSX-5.3-019");
      diag_.error("E4033", "sema", memConflict.write->loc,
                  "unconditional parallel synchronous writes to memory '" +
                      mName + "[" + std::to_string(memConflict.addr) + "]'",
                  "NSX-5.3-019");
    } else if (memConflict.liveWrites >= 2) {
      // @req NSX-5.3-022
      // @req NSX-5.3-031
      // @req NSX-5.3-034
      addReqOnce("NSX-5.3-022");
      addReqOnce("NSX-5.3-031");
      addReqOnce("NSX-5.3-034");
    }
  }
}

void ModuleElaborator::prepareOutputShadowsAndSortWires(
    std::unordered_map<std::string, std::vector<CoreGuardedValue>> &funcDrives,
    std::vector<std::string> &topoWires) {
    // Shadow output ports (including top FuncOut) read on RHS
    for (const auto &oName : outputNames_) {
      if (!referencedOutputs_.count(oName))
        continue;
      const auto &oSym = syms_.at(oName);
      std::string shadow = "__out_" + oName;
      SymbolEntry sEntry;
      sEntry.kind = SymbolEntry::Kind::Wire;
      sEntry.width = oSym.width;
      sEntry.loc = oSym.loc;
      sEntry.displayName = oSym.displayName;
      syms_[shadow] = sEntry;
      wireOrder_.push_back(shadow);
      outputShadow_[oName] = shadow;

      if (combWrites_.count(oName)) {
        combWrites_[shadow] = std::move(combWrites_[oName]);
        combWrites_.erase(oName);
      }
      if (funcDrives.count(oName)) {
        funcDrives[shadow] = std::move(funcDrives[oName]);
        funcDrives.erase(oName);
      }
      if (combDeps_.count(oName)) {
        combDeps_[shadow] = std::move(combDeps_[oName]);
        combDeps_.erase(oName);
      }
    }
    for (auto &[lhs, deps] : combDeps_) {
      std::set<std::string> updated;
      for (const auto &d : deps) {
        auto it = outputShadow_.find(d);
        updated.insert(it != outputShadow_.end() ? it->second : d);
      }
      deps = std::move(updated);
    }

  {
    {
      std::map<std::string, int> color; // 0=unvisited, 1=visiting, 2=done
      for (const auto &wName : wireOrder_) {
        if (color[wName] == 0)
          dfsComb(wName, color, topoWires);
      }
      for (const auto &oName : outputNames_) {
        if (color[oName] == 0) {
          std::vector<std::string> dummy;
          dfsComb(oName, color, dummy);
        }
      }
    }
  }
}

void ModuleElaborator::collectCoreExprDeps(const CoreExpr *e,
                                           std::set<std::string> &deps) {
  collectCoreExprWireDeps(e, deps);
}

bool ModuleElaborator::arePathKeysMutex(const GuardPathKey &a,
                                        const GuardPathKey &b) const {
  size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    if (a[i].first == b[i].first && a[i].second != b[i].second &&
        mutexStmtIds_.count(a[i].first))
      return true;
  }
  return false;
}

void ModuleElaborator::collectDeps(const ExprAST *e, unsigned scopeId,
                                   std::set<std::string> &deps) {
  if (!e)
    return;
  if (e->kind == ExprAST::Kind::Ident)
    collectIdentDeps(qualify(scopeId, e->name), syms_, structDefs_, deps);
  if (e->kind == ExprAST::Kind::BitSelect && e->children.size() == 2) {
    if (collectStructElemBitSelectDeps(
            tryResolveStructElem(e, scopeId, /*emitDiag=*/false), deps))
      return;
  }
  if (e->kind == ExprAST::Kind::MemberAccess) {
    collectMemberAccessDeps(
        resolveMemberAccessFq(e, scopeId, /*emitDiag=*/false), syms_, deps);
    return;
  }
  if (e->kind == ExprAST::Kind::Call) {
    collectCalleeSymbolDeps(resolveCalleeFq(e, scopeId, /*emitDiag=*/false),
                            syms_, structDefs_, deps);
    for (const auto &ca : e->callArgs)
      collectDeps(ca.expr.get(), scopeId, deps);
    return;
  }
  for (const auto &ch : e->children)
    collectDeps(ch.get(), scopeId, deps);
}

void ModuleElaborator::dfsComb(const std::string &u, std::map<std::string, int> &color,
             std::vector<std::string> &order) {
  color[u] = 1;
  auto depIt = combDeps_.find(u);
  if (depIt != combDeps_.end()) {
    for (const auto &v : depIt->second) {
      if (color[v] == 1) {
        // @req NSX-5.3-023
        // @req NSX-5.3-024
        // @req NSX-5.3-025
        addReq("NSX-5.3-023");
        addReq("NSX-5.3-024");
        SourceLoc sloc = syms_.count(u) ? syms_[u].loc : mod_.loc;
        diag_.error("E4030", "sema", sloc,
                    "combinational feedback loop involving '" +
                        displayNameFor(u) + "' and '" + displayNameFor(v) +
                        "'",
                    "NSX-5.3-024");
        color[u] = 2;
        return;
      }
      if (color[v] == 0)
        dfsComb(v, color, order);
    }
  }
  color[u] = 2;
  if (syms_.count(u) &&
      (syms_.at(u).kind == SymbolEntry::Kind::Wire ||
       syms_.at(u).kind == SymbolEntry::Kind::FuncSelf ||
       syms_.at(u).isChildControl))
    order.push_back(u);
}

} // namespace nsx::fe::sema_detail
