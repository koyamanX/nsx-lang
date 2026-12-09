// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

namespace nsx::fe::sema_detail {

void ModuleElaborator::checkWriteConflicts() {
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
      std::map<GuardPathKey, bool> seenKeys;
      for (const auto &w : writes) {
        if (w.dead)
          continue;
        if (seenKeys.count(w.pathKey)) {
          // @req NSX-5.3-017
          addReq("NSX-5.3-017");
          std::string disp = displayNameFor(sigName);
          diag_.error("E4031", "sema", w.loc,
                      "unconditional parallel assignments to combinational signal '" +
                          disp + "'");
          break;
        }
        seenKeys[w.pathKey] = true;
      }
    }
    for (const auto &[sigName, writes] : regWrites_) {
      std::map<GuardPathKey, bool> seenKeys;
      size_t liveCount = 0;
      bool hadConflict = false;
      for (const auto &w : writes) {
        if (w.dead)
          continue;
        ++liveCount;
        if (seenKeys.count(w.pathKey)) {
          // @req NSX-2.5-006
          // @req NSX-3.2-012
          // @req NSX-5.3-018
          addReq("NSX-2.5-006");
          addReq("NSX-3.2-012");
          addReq("NSX-5.3-018");
          hadConflict = true;
          std::string disp = displayNameFor(sigName);
          diag_.error("E4032", "sema", w.loc,
                      "unconditional parallel synchronous writes to register '" +
                          disp + "'");
          break;
        }
        seenKeys[w.pathKey] = true;
      }
      if (!hadConflict && liveCount >= 2) {
        // @req NSX-3.2-017
        addReqOnce("NSX-3.2-017");
      }
    }
    for (const auto &mName : memOrder_) {
      std::map<std::pair<uint64_t, GuardPathKey>, SourceLoc> seenMem;
      size_t liveMemWrites = 0;
      bool hadStaticMemConflict = false;
      for (const auto &w : memWrites_[mName]) {
        if (!w.dead)
          ++liveMemWrites;
        if (w.dead || !w.hasConstAddr || w.constAddr.isNegative() ||
            w.constAddr.getActiveBits() > 64)
          continue;
        uint64_t a = w.constAddr.getZExtValue();
        auto key = std::make_pair(a, w.pathKey);
        if (seenMem.count(key)) {
          // @req NSX-5.3-019
          addReq("NSX-5.3-019");
          hadStaticMemConflict = true;
          diag_.error("E4033", "sema", w.loc,
                      "unconditional parallel synchronous writes to memory '" +
                          mName + "[" + std::to_string(a) + "]'");
          break;
        }
        seenMem[key] = w.loc;
      }
      if (!hadStaticMemConflict && liveMemWrites >= 2) {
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

void ModuleElaborator::collectCoreExprDeps(const CoreExpr *e, std::set<std::string> &deps) {
  if (!e)
    return;
  if (e->kind == CoreExpr::Kind::Wire && !e->name.empty()) {
    deps.insert(e->name);
    return;
  }
  for (const auto &a : e->args)
    collectCoreExprDeps(a.get(), deps);
}

bool ModuleElaborator::arePathKeysMutex(const GuardPathKey &a, const GuardPathKey &b) const {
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
  if (e->kind == ExprAST::Kind::Ident) {
    std::string fq = qualify(scopeId, e->name);
    auto it = syms_.find(fq);
    if (it != syms_.end()) {
      if (it->second.kind == SymbolEntry::Kind::Inout) {
        deps.insert(it->second.resolvedWire);
      } else if (it->second.kind == SymbolEntry::Kind::StructVar) {
        const auto &layout = structDefs_.at(it->second.structName);
        if (!it->second.structIsReg && it->second.structArrayLen == 0) {
          for (const auto &ml : layout.members)
            deps.insert(fq + "__m__" + ml.name);
        }
      } else if (it->second.kind == SymbolEntry::Kind::Variable) {
        if (it->second.varBinding)
          collectCoreExprDeps(it->second.varBinding.get(), deps);
      } else if (it->second.kind == SymbolEntry::Kind::Wire ||
                 it->second.kind == SymbolEntry::Kind::Output ||
                 it->second.kind == SymbolEntry::Kind::FuncOut ||
                 it->second.kind == SymbolEntry::Kind::FuncSelf ||
                 it->second.isChildControl) {
        deps.insert(fq);
      }
    }
  }
  if (e->kind == ExprAST::Kind::BitSelect && e->children.size() == 2) {
    auto rs = tryResolveStructElem(e, scopeId, /*emitDiag=*/false);
    if (rs.valid && !rs.isReg) {
      for (const auto &ml : rs.layout->members)
        deps.insert(rs.elemFq + "__m__" + ml.name);
      return;
    }
  }
  if (e->kind == ExprAST::Kind::MemberAccess) {
    if (auto fqOpt = resolveMemberAccessFq(e, scopeId, /*emitDiag=*/false)) {
      auto it = syms_.find(*fqOpt);
      if (it != syms_.end() &&
          (it->second.kind == SymbolEntry::Kind::Wire ||
           it->second.kind == SymbolEntry::Kind::Output ||
           it->second.kind == SymbolEntry::Kind::FuncIn ||
           it->second.kind == SymbolEntry::Kind::FuncOut ||
           it->second.kind == SymbolEntry::Kind::FuncSelf))
        deps.insert(*fqOpt);
    }
    return;
  }
  if (e->kind == ExprAST::Kind::Call) {
    if (auto fqOpt = resolveCalleeFq(e, scopeId, /*emitDiag=*/false)) {
      const auto &sym = syms_.at(*fqOpt);
      if (sym.kind == SymbolEntry::Kind::FuncOut ||
          sym.kind == SymbolEntry::Kind::FuncSelf || sym.isChildControl)
        deps.insert(*fqOpt);
      if (!sym.funcReturn.empty()) {
        auto rit = syms_.find(sym.funcReturn);
        if (rit != syms_.end()) {
          if (rit->second.kind == SymbolEntry::Kind::Inout)
            deps.insert(rit->second.resolvedWire);
          else if (rit->second.kind == SymbolEntry::Kind::Wire ||
                   rit->second.kind == SymbolEntry::Kind::Output)
            deps.insert(sym.funcReturn);
        }
      }
    }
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
                        "'");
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
