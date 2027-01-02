// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/FrontendLowering.h"
#include "nsx/Frontend/StructuredIR.h"
#include "SemaInternal.h"

namespace nsx::fe::sema_detail {

std::shared_ptr<CoreExpr> makeConst(unsigned width,
                                           const FeAPInt &val,
                                           const SourceLoc &loc,
                                           std::vector<std::string> reqs) {
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Const;
  e->width = width;
  e->loc = loc;
  e->reqIds = std::move(reqs);
  FeAPInt trunc = val.sextOrTrunc(width);
  e->hexVal = apIntToHex(trunc);
  e->zMaskHex = "0";
  e->hasZ = false;
  e->xMaskHex = "0";
  e->hasX = false;
  return e;
}

namespace {

std::shared_ptr<CoreExpr> makeMaskedZeroConst(unsigned width, bool isZ,
                                              const SourceLoc &loc,
                                              std::vector<std::string> reqs) {
  std::string maskHex = apIntToHex(FeAPInt::getAllOnes(width));
  auto e = makeBitsConst(width, "0", isZ ? maskHex : "0", isZ, loc,
                         std::move(reqs));
  if (!isZ) {
    e->xMaskHex = maskHex;
    e->hasX = true;
  }
  return e;
}

} // namespace

std::shared_ptr<CoreExpr> makeXConst(unsigned width, const SourceLoc &loc,
                                     std::vector<std::string> reqs) {
  return makeMaskedZeroConst(width, /*isZ=*/false, loc, std::move(reqs));
}

std::shared_ptr<CoreExpr> makeZConst(unsigned width, const SourceLoc &loc,
                                     std::vector<std::string> reqs) {
  return makeMaskedZeroConst(width, /*isZ=*/true, loc, std::move(reqs));
}

std::shared_ptr<CoreExpr> makeBitsConst(unsigned width,
                                               const std::string &hexVal,
                                               const std::string &zMaskHex,
                                               bool hasZ, const SourceLoc &loc,
                                               std::vector<std::string> reqs) {
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Const;
  e->width = width;
  e->loc = loc;
  e->hexVal = hexVal;
  e->zMaskHex = zMaskHex;
  e->hasZ = hasZ;
  e->xMaskHex = "0";
  e->hasX = false;
  e->reqIds = std::move(reqs);
  return e;
}

std::shared_ptr<CoreExpr> makeResize(std::shared_ptr<CoreExpr> arg,
                                            unsigned targetW, bool isSigned,
                                            const SourceLoc &loc,
                                            std::vector<std::string> reqs) {
  if (arg->width == targetW)
    return arg;
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Resize;
  e->width = targetW;
  e->isSigned = isSigned;
  e->loc = loc;
  e->reqIds = std::move(reqs);
  if (targetW > arg->width) {
    e->reqIds.emplace_back(isSigned ? "NSX-2.4-016" : "NSX-2.2-014");
    if (!isSigned)
      e->reqIds.emplace_back("NSX-2.4-014");
  } else {
    e->reqIds.emplace_back("NSX-2.2-017");
    e->reqIds.emplace_back(isSigned ? "NSX-2.4-017" : "NSX-2.4-015");
  }
  e->args.push_back(std::move(arg));
  return e;
}

std::shared_ptr<CoreExpr> toBool1(std::shared_ptr<CoreExpr> arg,
                                         const SourceLoc &loc) {
  if (arg->width == 1)
    return arg;
  auto cmp = std::make_shared<CoreExpr>();
  cmp->kind = CoreExpr::Kind::Cmp;
  cmp->width = 1;
  cmp->opAttr = "ne";
  cmp->loc = loc;
  cmp->args.push_back(arg);
  cmp->args.push_back(makeConst(arg->width, FeAPInt(256, 0), loc));
  return cmp;
}

std::string ModuleElaborator::indexingModuleName(unsigned scopeId) const {
  if (scopeId < scopes_.size() && scopes_[scopeId].mod)
    return scopes_[scopeId].mod->name;
  return mod_.name;
}

std::string ModuleElaborator::indexingScopeName(unsigned scopeId) const {
  std::string base = indexingModuleName(scopeId);
  if (!currentFuncFq_.empty())
    return base + "." + displayNameFor(currentFuncFq_);
  if (!currentProcFq_.empty())
    return base + "." + displayNameFor(currentProcFq_);
  return base;
}

SymbolId ModuleElaborator::lookupDeclareMemberSymbolId(
    const std::string &declName, const std::string &memberName) const {
  if (!indexMaps_)
    return kInvalidSymbolId;
  auto dIt = indexMaps_->declareMemberIds.find(declName);
  if (dIt == indexMaps_->declareMemberIds.end())
    return kInvalidSymbolId;
  auto mIt = dIt->second.find(memberName);
  return mIt != dIt->second.end() ? mIt->second : kInvalidSymbolId;
}

SymbolId
ModuleElaborator::lookupParamSymbolId(unsigned scopeId,
                                      const std::string &paramName) const {
  if (!indexMaps_)
    return kInvalidSymbolId;
  if (scopeId < scopes_.size() && scopes_[scopeId].decl) {
    SymbolId id =
        lookupDeclareMemberSymbolId(scopes_[scopeId].decl->name, paramName);
    if (id != kInvalidSymbolId)
      return id;
  }
  auto tIt = indexMaps_->topParamIds.find(paramName);
  return tIt != indexMaps_->topParamIds.end() ? tIt->second : kInvalidSymbolId;
}

SymbolId ModuleElaborator::recordSymbolDecl(unsigned scopeId,
                                            const DeclIndexSpec &spec) {
  if (!isIndexingScope(scopeId) || spec.name.empty() ||
      spec.name == "<invalid>")
    return kInvalidSymbolId;
  SemanticSymbol sym;
  sym.moduleName = indexingModuleName(scopeId);
  sym.scopeName = indexingScopeName(scopeId);
  sym.name = spec.name;
  sym.typeName = spec.typeName;
  sym.kind = spec.kind;
  sym.declSpan = makeIdentifierSpan(spec.loc, spec.name);
  sym.width = {spec.width, spec.width, spec.width};
  sym.isSigned = (spec.kind == SemanticSymbolKind::Integer ||
                  spec.kind == SemanticSymbolKind::ParamInt);
  sym.widthResolved = spec.widthResolved;
  return index_->addSymbol(std::move(sym));
}

void ModuleElaborator::recordSymbolRef(unsigned scopeId,
                                       const RefIndexSpec &spec) {
  if (!isIndexingScope(scopeId) || spec.targetId == kInvalidSymbolId ||
      spec.ident.empty() || spec.ident == "<invalid>")
    return;
  const SemanticSymbol *target = index_->getSymbol(spec.targetId);
  if (!target)
    return;
  SemanticReference ref;
  ref.refSpan = makeIdentifierSpan(spec.loc, spec.ident);
  ref.moduleName = indexingModuleName(scopeId);
  ref.targetId = spec.targetId;
  if (spec.width > 0) {
    ref.resolvedWidth = {spec.width, spec.width, spec.width};
    ref.widthResolved = target->widthResolved;
  } else {
    ref.resolvedWidth = target->width;
    ref.widthResolved = target->widthResolved;
  }
  ref.isSigned = target->isSigned;
  ref.isWrite = spec.isWrite;
  index_->addReference(std::move(ref));
}

void ModuleElaborator::recordFqRef(unsigned scopeId, const std::string &fq,
                                   const SourceLoc &loc,
                                   const std::string &ident, bool isWrite) {
  if (!isIndexingScope(scopeId))
    return;
  auto it = syms_.find(fq);
  if (it == syms_.end())
    return;
  recordSymbolRef(scopeId,
                  {it->second.symbolId, loc, ident, it->second.width, isWrite});
}

void ModuleElaborator::recordExprEval(unsigned scopeId, const ExprAST *e,
                                      const ExprEvalInfo &info) {
  if (!isIndexingScope(scopeId) || !e || e->kind == ExprAST::Kind::Error)
    return;
  SemanticExprInfo ei;
  ei.loc = e->loc;
  ei.moduleName = indexingModuleName(scopeId);
  if (info.kind == ExprEvalInfo::Kind::SizedSig) {
    ei.width = {info.w.t, info.w.v, info.w.s};
    ei.isSigned = (e->kind == ExprAST::Kind::WidthCast && e->isSignedCast);
    ei.widthResolved = true;
  } else if (info.kind == ExprEvalInfo::Kind::UnsizedInt) {
    unsigned bits = std::max(1U, info.intVal.getActiveBits());
    ei.width = {bits, bits, bits};
    ei.isSigned = info.intVal.isNegative();
    ei.isUnsized = true;
    ei.widthResolved = true;
  } else {
    return;
  }
  index_->addExprInfo(std::move(ei));
}

void ModuleElaborator::preRegisterPoisonedNames(
    unsigned scopeId, const std::vector<std::string> &names) {
  for (const auto &nm : names) {
    if (nm.empty() || nm == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, nm);
    if (syms_.count(fq))
      continue;
    SymbolEntry pe;
    pe.kind = SymbolEntry::Kind::Wire;
    pe.width = 1;
    pe.displayName = nm;
    pe.declScopeId = scopeId;
    pe.isPoisoned = true;
    syms_[fq] = std::move(pe);
  }
}

CoreModule ModuleElaborator::run(const ModuleParamOverrides *overrides,
                                 const std::string &overrideName) {
  modDiagStart_ = diag_.diags.size();
  topParamOverrides_ = overrides;
  if (index_ && indexMaps_ && overrides == nullptr &&
      indexMaps_->indexedModuleBodies.insert(mod_.name).second) {
    indexingScopeId_ = 0;
  }

  CoreModule out;
  out.name = overrideName.empty() ? mod_.name : overrideName;
  out.isInterface = decl_.isInterface;
  out.isSimulation = decl_.isSimulation;
  out.config = config_;

  registerTopScopeAndPorts(out);

  activeModules_.insert(mod_.name);
  elaborateModuleBody(mod_, /*scopeId=*/0, /*reportParseDeclOrder=*/true);
  activeModules_.erase(mod_.name);

  finalizeControlHardware();

  checkWriteConflicts();
  if (thisModuleHasError())
    return out;

  std::unordered_map<std::string, std::vector<CoreGuardedValue>> funcDrives;
  buildFuncDrives(funcDrives);

  std::vector<std::string> topoWires;
  prepareOutputShadowsAndSortWires(funcDrives, topoWires);
  if (diag_.hasError)
    return out;

  emitCoreModule(out, topoWires, funcDrives);
  return out;
}

void ModuleElaborator::buildFuncDrives(
    std::unordered_map<std::string, std::vector<CoreGuardedValue>> &funcDrives) {
    for (const auto &fnName : controlPortOrder_) {
      const auto &sym = syms_.at(fnName);
      if (sym.kind != SymbolEntry::Kind::FuncOut &&
          sym.kind != SymbolEntry::Kind::FuncSelf && !sym.isChildControl)
        continue;
      // @req NSX-2.1-005
      // @req NSX-5.3-007
      addReqOnce("NSX-2.1-005");
      addReqOnce("NSX-5.3-007");
      if (sym.kind == SymbolEntry::Kind::FuncOut) {
        // @req NSX-1.3-015
        // @req NSX-4.1-002
        addReqOnce("NSX-1.3-015");
        addReqOnce("NSX-4.1-002");
      }
      CoreGuardedValue gv;
      gv.loc = sym.loc;
      gv.guard = makeConst(1, FeAPInt(256, 1), sym.loc);
      const auto &invs = funcInvocations_[fnName];
      if (invs.empty()) {
        // @req NSX-1.3-010
        // @req NSX-4.1-001
        addReqOnce("NSX-1.3-010");
        addReqOnce("NSX-4.1-001");
        gv.value = makeConst(1, FeAPInt(256, 0), sym.loc,
                             {"NSX-1.3-010", "NSX-4.1-001"});
      } else {
        // @req NSX-1.3-021
        addReqOnce("NSX-1.3-021");
        std::shared_ptr<CoreExpr> cur;
        for (const auto &inv : invs) {
          auto g = buildGuardExpr(inv.conds, inv.loc);
          if (!cur) {
            cur = g;
          } else {
            auto orNode = std::make_shared<CoreExpr>();
            orNode->kind = CoreExpr::Kind::Or;
            orNode->width = 1;
            orNode->loc = sym.loc;
            orNode->args = {cur, g};
            cur = std::move(orNode);
          }
        }
        gv.value = std::move(cur);
      }
      funcDrives[fnName].push_back(std::move(gv));
      collectCoreExprDeps(funcDrives[fnName].back().value.get(), combDeps_[fnName]);
    }
    if (!seqStepFFs_.empty() && !controlPortOrder_.empty()) {
      // @req NSX-4.1-015
      addReqOnce("NSX-4.1-015");
    }

}

CoreWire ModuleElaborator::buildCoreWire(
    const std::string &wName, const SymbolEntry &sym,
    const std::unordered_map<std::string, std::vector<CoreGuardedValue>>
        &funcDrives) {
  CoreWire cw;
  cw.name = wName;
  cw.width = sym.width;
  cw.loc = sym.loc;
  cw.reqIds = {"NSX-3.1-005"};
  if (sym.isInoutWire) {
    // Build resolved inout wire expression
    bool hasResolvedSuffix =
        wName.size() > 10 &&
        wName.compare(wName.size() - 10, 10, "__resolved") == 0;
    std::string rawIoName =
        hasResolvedSuffix ? wName.substr(0, wName.size() - 10) : wName;
    auto resNode = std::make_shared<CoreExpr>();
    resNode->kind = CoreExpr::Kind::Resolve;
    resNode->width = sym.width;
    resNode->loc = sym.loc;
    resNode->reqIds = {"NSX-3.1-016", "NSX-3.1-017", "NSX-3.1-019",
                       "NSX-5.3-035", "NSX-5.3-036"};
    if (rawIoName != wName) {
      // Top-level inout port includes external pin drive
      auto extPin = std::make_shared<CoreExpr>();
      extPin->kind = CoreExpr::Kind::Input;
      extPin->width = sym.width;
      extPin->name = rawIoName;
      extPin->loc = sym.loc;
      resNode->args.push_back(std::move(extPin));
    }
    // @req NSX-3.1-016
    // @req NSX-3.1-017
    // @req NSX-3.1-018
    // @req NSX-3.1-019
    if (inoutDrives_[rawIoName].size() > 1)
      addReqOnce("NSX-3.1-018");
    for (const auto &ws : inoutDrives_[rawIoName]) {
      auto drvExpr = buildInoutDriverExpr(ws, sym.width);
      if (rawIoName == wName) {
        CoreGuardedValue drvGv;
        drvGv.loc = ws.loc;
        drvGv.guard = makeConst(1, FeAPInt(256, 1), ws.loc);
        drvGv.value = drvExpr;
        drvGv.coverageGuard = buildGuardExpr(ws.conds, ws.loc);
        cw.resolvedInoutDrivers.push_back(std::move(drvGv));
      }
      resNode->args.push_back(std::move(drvExpr));
    }
    CoreGuardedValue gv;
    gv.loc = sym.loc;
    gv.guard = makeConst(1, FeAPInt(256, 1), sym.loc);
    gv.value = std::move(resNode);
    cw.drives.push_back(std::move(gv));
    return cw;
  }
  if (funcDrives.count(wName)) {
    cw.drives = funcDrives.at(wName);
    return cw;
  }
  // @req NSX-1.4-003
  // @req NSX-3.1-007
  if (combWrites_[wName].empty()) {
    addReqOnce("NSX-1.4-003");
    addReqOnce("NSX-3.1-007");
  }
  for (const auto &ws : combWrites_[wName])
    cw.drives.push_back(buildGuardedValue(ws, sym.width));
  return cw;
}

void ModuleElaborator::emitCoreWires(
    CoreModule &out, const std::vector<std::string> &topoWires,
    const std::unordered_map<std::string, std::vector<CoreGuardedValue>>
        &funcDrives) {
  // Lower topologically ordered wires (excluding external instance outputs,
  // which are driven by CoreExternInstance)
  for (const auto &wName : topoWires) {
    const auto &sym = syms_.at(wName);
    if (!sym.isExtOutput)
      out.wires.push_back(buildCoreWire(wName, sym, funcDrives));
  }
}

void ModuleElaborator::flushCoreRegs(CoreModule &out, size_t &emittedRegIdx) {
  while (emittedRegIdx < regOrder_.size()) {
    const std::string rName = regOrder_[emittedRegIdx++];
    const auto &sym = syms_.at(rName);
    if (sym.regHasInit) {
      // @req NSX-1.4-004
      addReqOnce("NSX-1.4-004");
    } else {
      // @req NSX-1.4-006
      addReqOnce("NSX-1.4-006");
    }
    CoreReg cr;
    cr.name = rName;
    cr.width = sym.width;
    cr.hasInit = sym.regHasInit;
    cr.initHexVal = sym.initHex;
    cr.initZMaskHex = sym.initZMaskHex;
    cr.initHasZ = sym.initHasZ;
    cr.clockSignal = sym.clockSignal;
    cr.resetSignal = sym.resetSignal;
    cr.hasReset = sym.hasReset;
    cr.powerOnZero = sym.powerOnZero;
    cr.isFsmState = sym.isFsmState;
    cr.isProcActive = sym.isProcActive;
    cr.isProcFormalReg = sym.isProcFormalReg;
    cr.displayName = sym.displayName;
    cr.fsmStateNames = sym.fsmStateNames;
    cr.rawFsmTransitions = sym.rawFsmTransitions;
    cr.deadFsmTransitions = sym.deadFsmTransitions;
    cr.loc = sym.loc;
    // @req NSX-3.1-009
    // @req NSX-3.1-010
    // @req NSX-3.1-011
    addReq("NSX-3.1-009");
    addReq("NSX-3.1-010");
    addReq("NSX-3.1-011");
    cr.reqIds = {"NSX-3.1-009", "NSX-3.1-010", "NSX-3.1-011"};
    if (!regWrites_[rName].empty()) {
      // @req NSX-1.4-005
      // @req NSX-3.3-009
      addReqOnce("NSX-1.4-005");
      addReqOnce("NSX-3.3-009");
    }
    for (const auto &ws : regWrites_[rName]) {
      if (!ws.conds.empty()) {
        // @req NSX-3.3-010
        addReqOnce("NSX-3.3-010");
      }
      cr.writes.push_back(buildGuardedValue(ws, sym.width));
    }
    out.registers.push_back(std::move(cr));
  }
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerMemWriteAddr(const RawMemWrite &mw, unsigned minAddrW) {
  if (mw.preLoweredAddr)
    return mw.preLoweredAddr;
  auto ai = getCachedInfo(mw.addr, mw.addrScopeId);
  if (ai.kind != ExprEvalInfo::Kind::UnsizedInt)
    return lowerExpr(mw.addr, mw.addrScopeId, ai.w.s);
  if (ai.intVal.isNegative())
    return makeXConst(std::max(minAddrW + 1, 2U), mw.addr->loc);
  unsigned aw = std::max({minAddrW, 1U, ai.intVal.getActiveBits()});
  return lowerExpr(mw.addr, mw.addrScopeId, aw);
}

void ModuleElaborator::emitCoreMemories(CoreModule &out) {
  // Compliance scenarios: memory addressing & bounds (087-091)
  // @req NSX-6.4-087
  // @req NSX-6.4-088
  // @req NSX-6.4-089
  // @req NSX-6.4-090
  // @req NSX-6.4-091
  // Compliance scenarios: memory init/reset semantics (092-096)
  // @req NSX-6.4-092
  // @req NSX-6.4-093
  // @req NSX-6.4-094
  // @req NSX-6.4-095
  // @req NSX-6.4-096
  // Compliance scenarios: memory parallel write checks (097-101)
  // @req NSX-6.4-097
  // @req NSX-6.4-098
  // @req NSX-6.4-099
  // @req NSX-6.4-100
  // @req NSX-6.4-101
  for (const auto &mName : memOrder_) {
    const auto &sym = syms_.at(mName);
    // @req NSX-1.4-021
    // @req NSX-1.4-022
    // @req NSX-1.4-023
    addReqOnce("NSX-1.4-021");
    addReqOnce("NSX-1.4-022");
    addReqOnce("NSX-1.4-023");
    if (sym.regHasInit) {
      // @req NSX-1.4-020
      addReqOnce("NSX-1.4-020");
    }
    unsigned minAddrW =
        std::max(1U, log2Ceil32(std::max(2U, sym.memDepth)));
    CoreMem cm;
    cm.name = mName;
    cm.depth = sym.memDepth;
    cm.width = sym.width;
    cm.hasInit = sym.regHasInit;
    cm.clockSignal = sym.clockSignal;
    cm.resetSignal = sym.resetSignal;
    cm.hasReset = sym.hasReset;
    cm.hasSimReset = sym.hasSimReset;
    cm.initHexVals = sym.memInitHex;
    cm.initZMaskHexVals = sym.memInitZMaskHex;
    cm.initHasZVals = sym.memInitHasZ;
    cm.loc = sym.loc;
    cm.reqIds = {"NSX-1.4-007", "NSX-3.1-012"};
    for (const auto &mw : memWrites_[mName]) {
      // @req NSX-3.1-014
      addReqOnce("NSX-3.1-014");
      CoreMemWrite cmw;
      cmw.loc = mw.loc;
      cmw.guard = buildGuardExpr(mw.conds, mw.loc);
      cmw.addr = lowerMemWriteAddr(mw, minAddrW);
      cmw.data = mw.preLoweredRhs
                     ? mw.preLoweredRhs
                     : lowerExpr(mw.rhs, mw.rhsScopeId, sym.width);
      cm.writes.push_back(std::move(cmw));
    }
    out.memories.push_back(std::move(cm));
  }
}

void ModuleElaborator::emitCoreOutputsAndInouts(
    CoreModule &out,
    const std::unordered_map<std::string, std::vector<CoreGuardedValue>>
        &funcDrives) {
  for (const auto &oName : outputNames_) {
    const auto &sym = syms_.at(oName);
    CoreOutput co;
    co.name = oName;
    co.width = sym.width;
    co.loc = sym.loc;
    co.reqIds = {"NSX-3.1-005"};
    auto shIt = outputShadow_.find(oName);
    if (shIt != outputShadow_.end()) {
      CoreGuardedValue gv;
      gv.loc = sym.loc;
      gv.guard = makeConst(1, FeAPInt(256, 1), sym.loc);
      auto ref = std::make_shared<CoreExpr>();
      ref->kind = CoreExpr::Kind::Wire;
      ref->width = sym.width;
      ref->name = shIt->second;
      ref->loc = sym.loc;
      gv.value = std::move(ref);
      co.drives.push_back(std::move(gv));
    } else if (funcDrives.count(oName)) {
      co.drives = funcDrives.at(oName);
    } else {
      if (combWrites_[oName].empty())
        addReqOnce("NSX-3.1-007");
      for (const auto &ws : combWrites_[oName]) {
        if (!ws.conds.empty()) {
          // @req NSX-4.1-016
          addReqOnce("NSX-4.1-016");
        }
        co.drives.push_back(buildGuardedValue(ws, sym.width));
      }
    }
    out.outputs.push_back(std::move(co));
  }

  for (const auto &ioName : topInoutNames_) {
    const auto &sym = syms_.at(ioName);
    CoreOutput cio;
    cio.name = ioName;
    cio.width = sym.width;
    cio.loc = sym.loc;
    cio.reqIds = {"NSX-3.1-016", "NSX-5.3-035"};
    for (const auto &ws : inoutDrives_[ioName]) {
      CoreGuardedValue gv;
      gv.loc = ws.loc;
      gv.guard = makeConst(1, FeAPInt(256, 1), ws.loc);
      gv.value = buildInoutDriverExpr(ws, sym.width);
      gv.coverageGuard = buildGuardExpr(ws.conds, ws.loc);
      cio.drives.push_back(std::move(gv));
    }
    out.inouts.push_back(std::move(cio));
  }
}

void ModuleElaborator::emitCoreExternInstances(CoreModule &out) {
  for (auto &ext : externInstances_) {
    for (const auto &ep : ext.ports) {
      if (ep.dir == CorePort::Dir::Input) {
        std::string fq = ext.instName + "__" + ep.name;
        std::vector<CoreGuardedValue> drvs;
        for (const auto &ws : combWrites_[fq])
          drvs.push_back(buildGuardedValue(ws, ep.width));
        if (drvs.empty() && config_.compatMode == CompatMode::Nsl &&
            !ext.isInterface) {
          if (ep.name == config_.clockName && syms_.count(config_.clockName)) {
            CoreGuardedValue gv;
            gv.guard = makeConst(1, FeAPInt(256, 1), ext.loc);
            gv.value = makeScalarRefExpr(config_.clockName, 1, ext.loc);
            drvs.push_back(std::move(gv));
          } else if (ep.name == config_.resetName &&
                     syms_.count(config_.resetName)) {
            CoreGuardedValue gv;
            gv.guard = makeConst(1, FeAPInt(256, 1), ext.loc);
            gv.value = makeScalarRefExpr(config_.resetName, 1, ext.loc);
            drvs.push_back(std::move(gv));
          }
        }
        ext.inputDrives.emplace_back(ep.name, std::move(drvs));
      } else if (ep.dir == CorePort::Dir::Output) {
        ext.outputWires.emplace_back(ep.name, ext.instName + "__" + ep.name);
      }
    }
    out.externalInstances.push_back(std::move(ext));
  }
}

void ModuleElaborator::emitCoreSimTasks(CoreModule &out) {
  if (config_.target != CompileTarget::Sim) {
    if (!simTasks_.empty()) {
      // @req NSX-6.3-003
      addReq("NSX-6.3-003");
    }
    return;
  }
  for (const auto &rst : simTasks_) {
    CoreSimTask cst;
    cst.kind = rst.kind;
    cst.hasFormat = rst.hasFormat;
    cst.formatStr = rst.formatStr;
    cst.clockSignal = scopes_[rst.scopeId].clockSignal;
    cst.guard = buildGuardExpr(rst.conds, rst.loc);
    cst.loc = rst.loc;
    for (size_t i = 0; i < rst.argAsts.size(); ++i) {
      if (i < rst.preLoweredArgs.size() && rst.preLoweredArgs[i]) {
        cst.args.push_back(rst.preLoweredArgs[i]);
      } else {
        auto ai = getCachedInfo(rst.argAsts[i], rst.scopeId);
        unsigned aw =
            (ai.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : ai.w.s;
        cst.args.push_back(lowerExpr(rst.argAsts[i], rst.scopeId, aw));
      }
    }
    out.simTasks.push_back(std::move(cst));
  }
}

void ModuleElaborator::emitCoreModule(
    CoreModule &out, const std::vector<std::string> &topoWires,
    const std::unordered_map<std::string, std::vector<CoreGuardedValue>>
        &funcDrives) {
  emitCoreWires(out, topoWires, funcDrives);

  size_t emittedRegIdx = 0;
  flushCoreRegs(out, emittedRegIdx);

  emitCoreMemories(out);
  emitCoreOutputsAndInouts(out, funcDrives);
  emitCoreExternInstances(out);
  emitCoreSimTasks(out);

  flushCoreRegs(out, emittedRegIdx);
  remapOutputShadowInModule(out);

  out.requirements = reqIds_;
  std::sort(out.requirements.begin(), out.requirements.end());
  out.requirements.erase(
      std::unique(out.requirements.begin(), out.requirements.end()),
      out.requirements.end());
}

// Non-const reference propagates in-place CoreExpr pointee mutation to callers
// in the type system even though the shared_ptr handle itself is not reseated.
// cppcheck-suppress constParameterReference
void ModuleElaborator::remapCoreExpr(std::shared_ptr<CoreExpr> &e) {
  if (!e)
    return;
  if (e->kind == CoreExpr::Kind::Wire && outputShadow_.count(e->name))
    e->name = outputShadow_.at(e->name);
  for (auto &a : e->args)
    remapCoreExpr(a);
}

void ModuleElaborator::remapGuardedList(std::vector<CoreGuardedValue> &list) {
  for (auto &d : list) {
    remapCoreExpr(d.guard);
    remapCoreExpr(d.value);
    remapCoreExpr(d.coverageGuard);
  }
}

void ModuleElaborator::remapOutputShadowInModule(CoreModule &out) {
  if (outputShadow_.empty())
    return;
  for (auto &w : out.wires) {
    remapGuardedList(w.drives);
    remapGuardedList(w.resolvedInoutDrivers);
  }
  for (auto &r : out.registers) {
    remapGuardedList(r.writes);
    remapGuardedList(r.rawFsmTransitions);
    remapGuardedList(r.deadFsmTransitions);
  }
  for (auto &m : out.memories)
    for (auto &w : m.writes) {
      remapCoreExpr(w.guard);
      remapCoreExpr(w.addr);
      remapCoreExpr(w.data);
    }
  for (auto &o : out.outputs)
    remapGuardedList(o.drives);
  for (auto &io : out.inouts)
    remapGuardedList(io.drives);
  for (auto &ei : out.externalInstances)
    for (auto &idrv : ei.inputDrives)
      remapGuardedList(idrv.second);
  for (auto &st : out.simTasks) {
    remapCoreExpr(st.guard);
    for (auto &a : st.args)
      remapCoreExpr(a);
  }
}

std::shared_ptr<CoreExpr>
ModuleElaborator::ensureSimTimeReg(unsigned scopeId, const SourceLoc &loc) {
  const std::string &rawScopeClk =
      (scopeId < scopes_.size()) ? scopes_[scopeId].clockSignal : std::string();
  const std::string &rawTopClk =
      !scopes_.empty() ? scopes_[0].clockSignal : std::string();
  const std::string resolvedClk =
      rawScopeClk.empty() ? config_.clockName : rawScopeClk;
  const std::string defaultClk =
      rawTopClk.empty() ? config_.clockName : rawTopClk;

  auto &regFq = simTimeRegByClock_[resolvedClk];
  if (regFq.empty()) {
    const bool isDefaultClk = (resolvedClk == defaultClk);
    const std::string dispName =
        isDefaultClk ? std::string("__sim_time")
                     : (std::string("__sim_time$") + resolvedClk);
    const unsigned regScopeId = isDefaultClk ? 0U : scopeId;
    regFq = allocCtrlReg(dispName, loc, regScopeId,
                         {64, "0", /*hasInit=*/false, true});
    auto addNode = std::make_shared<CoreExpr>();
    addNode->kind = CoreExpr::Kind::Add;
    addNode->width = 64;
    addNode->loc = loc;
    addNode->args = {makeRegRef(regFq, loc, 64),
                     makeConst(64, FeAPInt(256, 1), loc)};
    addUncondCtrlRegWrite(regFq, std::move(addNode), loc);
  }
  return makeRegRef(regFq, loc, 64);
}

std::shared_ptr<CoreExpr> ModuleElaborator::ensureSimRandomReg(const SourceLoc &loc) {
  if (simRandomRegFq_.empty()) {
    simRandomRegFq_ = allocCtrlReg("__sim_rand", loc, 0,
                                   {32, "0", /*hasInit=*/false, true});
    auto mulNode = std::make_shared<CoreExpr>();
    mulNode->kind = CoreExpr::Kind::Mul;
    mulNode->width = 32;
    mulNode->loc = loc;
    mulNode->args = {makeRegRef(simRandomRegFq_, loc, 32),
                     makeConst(32, FeAPInt(256, 1664525), loc)};
    auto addNode = std::make_shared<CoreExpr>();
    addNode->kind = CoreExpr::Kind::Add;
    addNode->width = 32;
    addNode->loc = loc;
    addNode->args = {std::move(mulNode),
                     makeConst(32, FeAPInt(256, 1013904223), loc)};
    addUncondCtrlRegWrite(simRandomRegFq_, std::move(addNode), loc);
  }
  return makeRegRef(simRandomRegFq_, loc, 32);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerCondTerm(const CondTerm &ct, const SourceLoc &loc) {
  std::shared_ptr<CoreExpr> b1;
  if (ct.preLoweredCond) {
    b1 = ct.preLoweredCond;
  } else if (!ct.directWireFq.empty()) {
    auto wRef = std::make_shared<CoreExpr>();
    wRef->kind = CoreExpr::Kind::Wire;
    wRef->width = 1;
    wRef->name = ct.directWireFq;
    wRef->loc = loc;
    b1 = std::move(wRef);
  } else {
    auto ci = getCachedInfo(ct.expr, ct.scopeId);
    unsigned cw = (ci.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : ci.w.s;
    auto cVal = lowerExpr(ct.expr, ct.scopeId, cw);
    if (!ct.useLsb0) {
      b1 = toBool1(std::move(cVal), ct.expr->loc);
    } else if (cVal->width == 1) {
      b1 = std::move(cVal);
    } else {
      auto sl = std::make_shared<CoreExpr>();
      sl->kind = CoreExpr::Kind::Slice;
      sl->width = 1;
      sl->msbIdx = 0;
      sl->lsbIdx = 0;
      sl->loc = ct.expr->loc;
      sl->reqIds = {"NSX-3.2-015"};
      sl->args.push_back(std::move(cVal));
      b1 = std::move(sl);
    }
  }
  if (!ct.invert)
    return b1;
  auto inv = std::make_shared<CoreExpr>();
  inv->kind = CoreExpr::Kind::Not;
  inv->width = 1;
  inv->loc = ct.expr ? ct.expr->loc : loc;
  inv->args.push_back(std::move(b1));
  return inv;
}

std::shared_ptr<CoreExpr>
ModuleElaborator::buildGuardExpr(const std::vector<CondTerm> &conds,
                                 const SourceLoc &loc) {
  if (conds.empty())
    return makeConst(1, FeAPInt(256, 1), loc);
  std::shared_ptr<CoreExpr> cur;
  for (const auto &ct : conds) {
    auto b1 = lowerCondTerm(ct, loc);
    if (!cur) {
      cur = std::move(b1);
    } else {
      auto combined = std::make_shared<CoreExpr>();
      combined->kind = CoreExpr::Kind::And;
      combined->width = 1;
      combined->loc = loc;
      combined->args = {std::move(cur), std::move(b1)};
      cur = std::move(combined);
    }
  }
  return cur;
}

std::shared_ptr<CoreExpr>
ModuleElaborator::buildInoutDriverExpr(const RawGuardedStmt &gs, unsigned w) {
  std::shared_ptr<CoreExpr> val;
  if (gs.preLoweredRhs) {
    val = (gs.preLoweredRhs->width == w)
              ? gs.preLoweredRhs
              : makeResize(gs.preLoweredRhs, w, false, gs.loc);
  } else {
    val = lowerExpr(gs.rhs, gs.rhsScopeId, w);
  }
  if (gs.conds.empty())
    return val;
  auto g = buildGuardExpr(gs.conds, gs.loc);
  auto mux = std::make_shared<CoreExpr>();
  mux->kind = CoreExpr::Kind::Mux;
  mux->width = w;
  mux->loc = gs.loc;
  mux->args = {std::move(g), std::move(val), makeZConst(w, gs.loc)};
  return mux;
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerGuardedStmtRhs(const RawGuardedStmt &gs,
                                      unsigned targetW) {
  if (gs.sliceMsb < 0)
    return lowerExpr(gs.rhs, gs.rhsScopeId, targetW);
  auto full = lowerExpr(gs.rhs, gs.rhsScopeId, gs.sliceSrcW);
  auto sl = std::make_shared<CoreExpr>();
  sl->kind = CoreExpr::Kind::Slice;
  sl->width = targetW;
  sl->msbIdx = static_cast<unsigned>(gs.sliceMsb);
  sl->lsbIdx = static_cast<unsigned>(gs.sliceLsb);
  sl->loc = gs.loc;
  sl->args.push_back(std::move(full));
  return sl;
}

CoreGuardedValue ModuleElaborator::buildGuardedValue(const RawGuardedStmt &gs,
                                   unsigned targetW) {
  CoreGuardedValue gv;
  gv.loc = gs.loc;
  gv.guard = buildGuardExpr(gs.conds, gs.loc);
  if (gs.preLoweredRhs) {
    gv.value = gs.preLoweredRhs->width == targetW
                   ? gs.preLoweredRhs
                   : makeResize(gs.preLoweredRhs, targetW, false, gs.loc);
  } else if (gs.incDecDelta != 0) {
    auto regRef = std::make_shared<CoreExpr>();
    regRef->kind = CoreExpr::Kind::Reg;
    regRef->width = targetW;
    regRef->name = gs.incDecTarget;
    regRef->loc = gs.loc;
    auto op = std::make_shared<CoreExpr>();
    op->kind = (gs.incDecDelta > 0) ? CoreExpr::Kind::Add : CoreExpr::Kind::Sub;
    op->width = targetW;
    op->loc = gs.loc;
    op->reqIds = {(gs.incDecDelta > 0) ? "NSX-2.5-001" : "NSX-2.5-005"};
    op->args = {std::move(regRef),
                makeConst(targetW, FeAPInt(256, 1), gs.loc)};
    gv.value = std::move(op);
  } else {
    gv.value = lowerGuardedStmtRhs(gs, targetW);
  }
  return gv;
}

std::shared_ptr<CoreExpr> ModuleElaborator::makeScalarRefExpr(const std::string &fq,
                                            unsigned reqW,
                                            const SourceLoc &loc) {
  auto sit = syms_.find(fq);
  if (sit == syms_.end())
    return makeConst(reqW, FeAPInt(256, 0), loc);
  const auto &sym = sit->second;
  if (sym.kind == SymbolEntry::Kind::Inout) {
    auto node = std::make_shared<CoreExpr>();
    node->kind = CoreExpr::Kind::Wire;
    node->width = sym.width;
    node->name = sym.resolvedWire;
    node->loc = loc;
    return makeResize(node, reqW, false, loc);
  }
  if (sym.kind == SymbolEntry::Kind::StructVar) {
    const auto &layout = structDefs_.at(sym.structName);
    auto cat = std::make_shared<CoreExpr>();
    cat->kind = CoreExpr::Kind::Concat;
    cat->width = layout.totalWidth;
    cat->loc = loc;
    cat->reqIds = {"NSX-1.5-018", "NSX-1.5-021"};
    for (const auto &ml : layout.members)
      cat->args.push_back(
          makeScalarRefExpr(fq + "__m__" + ml.name, ml.width, loc));
    return makeResize(cat, reqW, false, loc);
  }
  if (sym.kind == SymbolEntry::Kind::Variable) {
    auto vb = sym.varBinding ? sym.varBinding
                             : makeConst(sym.width, FeAPInt(256, 0), loc);
    return makeResize(vb, reqW, false, loc);
  }
  if (sym.kind == SymbolEntry::Kind::ProcName) {
    addReq("NSX-4.2-029");
    auto node = std::make_shared<CoreExpr>();
    node->kind = CoreExpr::Kind::Reg;
    node->width = 1;
    node->name = sym.procActiveRegFq;
    node->loc = loc;
    return makeResize(node, reqW, false, loc);
  }
  auto node = std::make_shared<CoreExpr>();
  node->width = sym.width;
  node->name = fq;
  node->loc = loc;
  if (sym.kind == SymbolEntry::Kind::Input ||
      (sym.kind == SymbolEntry::Kind::FuncIn && !sym.isChildControl)) {
    node->kind = CoreExpr::Kind::Input;
  } else if (sym.kind == SymbolEntry::Kind::Reg) {
    node->kind = CoreExpr::Kind::Reg;
  } else if ((sym.kind == SymbolEntry::Kind::Output ||
              sym.kind == SymbolEntry::Kind::FuncOut) &&
             outputShadow_.count(fq)) {
    node->kind = CoreExpr::Kind::Wire;
    node->name = outputShadow_.at(fq);
  } else {
    node->kind = CoreExpr::Kind::Wire;
  }
  return makeResize(node, reqW, false, loc);
}

namespace {

void initArithBitwiseNode(CoreExpr &node, BinaryOpKind op) {
  switch (op) {
  case BinaryOpKind::Add:
    node.kind = CoreExpr::Kind::Add;
    node.reqIds = {"NSX-2.3-004", "NSX-2.3-005"};
    break;
  case BinaryOpKind::Sub:
    node.kind = CoreExpr::Kind::Sub;
    node.reqIds = {"NSX-2.3-004", "NSX-2.3-005"};
    break;
  case BinaryOpKind::Mul:
    node.kind = CoreExpr::Kind::Mul;
    break;
  case BinaryOpKind::BitAnd:
    node.kind = CoreExpr::Kind::And;
    node.reqIds = {"NSX-2.3-008"};
    break;
  case BinaryOpKind::BitOr:
    node.kind = CoreExpr::Kind::Or;
    node.reqIds = {"NSX-2.3-008"};
    break;
  case BinaryOpKind::BitXor:
    node.kind = CoreExpr::Kind::Xor;
    node.reqIds = {"NSX-2.3-008"};
    break;
  default:
    break;
  }
}

std::string binaryCmpOpAttr(BinaryOpKind op) {
  switch (op) {
  case BinaryOpKind::Ne:
    return "ne";
  case BinaryOpKind::Lt:
    return "ult";
  case BinaryOpKind::Le:
    return "ule";
  case BinaryOpKind::Gt:
    return "ugt";
  case BinaryOpKind::Ge:
    return "uge";
  default:
    return "eq";
  }
}

} // namespace

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerMemberAccessExpr(const ExprAST *e, unsigned scopeId,
                                        unsigned reqW) {
  if (!e->children.empty()) {
    const ExprAST *base = e->children[0].get();
    if (const auto *layout = tryGetCompatStructCast(base)) {
      const auto *ml = layout->findMember(e->name);
      if (!ml)
        return makeConst(reqW, FeAPInt(256, 0), e->loc);
      auto pack = lowerExpr(base, scopeId, layout->totalWidth);
      auto sl = std::make_shared<CoreExpr>();
      sl->kind = CoreExpr::Kind::Slice;
      sl->width = ml->width;
      sl->msbIdx = ml->msb;
      sl->lsbIdx = ml->lsb;
      sl->loc = e->loc;
      sl->args.push_back(std::move(pack));
      return makeResize(sl, reqW, false, e->loc);
    }
  }
  auto fqOpt = resolveMemberAccessFq(e, scopeId, /*emitDiag=*/false);
  if (!fqOpt || !syms_.count(*fqOpt))
    return makeConst(reqW, FeAPInt(256, 0), e->loc);
  return makeScalarRefExpr(*fqOpt, reqW, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerCallExpr(const ExprAST *e, unsigned scopeId,
                                unsigned reqW) {
  if (const auto *layout = tryGetCompatStructCast(e)) {
    const auto *argAst = e->callArgs[0].expr.get();
    const auto argInfo = getCachedInfo(argAst, scopeId);
    unsigned srcW = (argInfo.kind == ExprEvalInfo::Kind::UnsizedInt)
                        ? layout->totalWidth
                        : argInfo.w.s;
    auto lowered = lowerExpr(argAst, scopeId, srcW);
    auto sized = makeResize(lowered, layout->totalWidth, false, e->loc);
    return makeResize(sized, reqW, false, e->loc);
  }
  if (e->callee && e->callee->kind == ExprAST::Kind::Ident &&
      e->callee->name == "_time")
    return makeResize(ensureSimTimeReg(scopeId, e->loc), reqW, false, e->loc);
  auto fqOpt = resolveCalleeFq(e, scopeId, /*emitDiag=*/false);
  if (!fqOpt || !syms_.count(*fqOpt))
    return makeConst(reqW, FeAPInt(256, 0), e->loc);
  const auto &sym = syms_.at(*fqOpt);
  if (sym.funcReturn.empty())
    return makeConst(reqW, FeAPInt(256, 0), e->loc);
  return makeScalarRefExpr(sym.funcReturn, reqW, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerIncDecExpr(const ExprAST *e, unsigned scopeId,
                                  unsigned reqW) {
  std::string fq = qualify(scopeId, e->name);
  auto sit = syms_.find(fq);
  if (sit == syms_.end())
    return makeConst(reqW, FeAPInt(256, 0), e->loc);
  const auto &sym = sit->second;
  auto regRef = makeScalarRefExpr(fq, sym.width, e->loc);
  if (e->incDecOp == IncDecKind::PostInc ||
      e->incDecOp == IncDecKind::PostDec) {
    return makeResize(regRef, reqW, false, e->loc,
                      {(e->incDecOp == IncDecKind::PostInc) ? "NSX-2.5-003"
                                                            : "NSX-2.5-005",
                       "NSX-2.5-004"});
  }
  auto op = std::make_shared<CoreExpr>();
  op->kind = (e->incDecOp == IncDecKind::PreInc) ? CoreExpr::Kind::Add
                                                 : CoreExpr::Kind::Sub;
  op->width = sym.width;
  op->loc = e->loc;
  op->reqIds = {(e->incDecOp == IncDecKind::PreInc) ? "NSX-2.5-002"
                                                    : "NSX-2.5-005",
                "NSX-2.5-004"};
  op->args = {std::move(regRef),
              makeConst(sym.width, FeAPInt(256, 1), e->loc)};
  return makeResize(op, reqW, false, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerBitSelectExpr(const ExprAST *e, unsigned scopeId,
                                     unsigned reqW) {
  if (e->children[0]->kind == ExprAST::Kind::Ident) {
    std::string fq = qualify(scopeId, e->children[0]->name);
    auto mit = syms_.find(fq);
    if (mit != syms_.end() && mit->second.kind == SymbolEntry::Kind::Mem) {
      const auto &sym = mit->second;
      const ExprEvalInfo idxInfo = getCachedInfo(e->children[1].get(), scopeId);
      unsigned minAddrW =
          std::max(1U, log2Ceil32(std::max(2U, sym.memDepth)));
      if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt &&
          idxInfo.intVal.isNegative()) {
        return makeResize(makeXConst(sym.width, e->loc), reqW, false, e->loc);
      }
      unsigned addrW =
          (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt)
              ? std::max({minAddrW, 1U, idxInfo.intVal.getActiveBits()})
              : idxInfo.w.s;
      auto mr = std::make_shared<CoreExpr>();
      mr->kind = CoreExpr::Kind::MemRead;
      mr->width = sym.width;
      mr->name = fq;
      mr->loc = e->loc;
      mr->reqIds = {"NSX-1.4-009", "NSX-3.1-013"};
      mr->args.push_back(lowerExpr(e->children[1].get(), scopeId, addrW));
      return makeResize(mr, reqW, false, e->loc);
    }
  }
  auto rs = tryResolveStructElem(e, scopeId, /*emitDiag=*/false);
  if (rs.valid) {
    auto cat = std::make_shared<CoreExpr>();
    cat->kind = CoreExpr::Kind::Concat;
    cat->width = rs.layout->totalWidth;
    cat->loc = e->loc;
    for (const auto &ml : rs.layout->members)
      cat->args.push_back(
          makeScalarRefExpr(rs.elemFq + "__m__" + ml.name, ml.width, e->loc));
    return makeResize(cat, reqW, false, e->loc);
  }

  const ExprEvalInfo baseInfo = getCachedInfo(e->children[0].get(), scopeId);
  const ExprEvalInfo idxInfo = getCachedInfo(e->children[1].get(), scopeId);
  if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt) {
    if (idxInfo.intVal.isNegative())
      return makeResize(makeXConst(1, e->loc), reqW, false, e->loc);
    auto idxVal = static_cast<unsigned>(idxInfo.intVal.getZExtValue());
    auto sl = std::make_shared<CoreExpr>();
    sl->kind = CoreExpr::Kind::Slice;
    sl->width = 1;
    sl->msbIdx = idxVal;
    sl->lsbIdx = idxVal;
    sl->loc = e->loc;
    sl->args.push_back(lowerExpr(e->children[0].get(), scopeId, baseInfo.w.s));
    return makeResize(sl, reqW, false, e->loc);
  }
  auto bs = std::make_shared<CoreExpr>();
  bs->kind = CoreExpr::Kind::BitSelect;
  bs->width = 1;
  bs->loc = e->loc;
  bs->reqIds = {"NSX-2.4-022", "NSX-2.4-023"};
  bs->args.push_back(lowerExpr(e->children[0].get(), scopeId, baseInfo.w.s));
  bs->args.push_back(lowerExpr(e->children[1].get(), scopeId, idxInfo.w.s));
  return makeResize(bs, reqW, false, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerSliceExpr(const ExprAST *e, const ExprEvalInfo &info,
                                 unsigned scopeId, unsigned reqW) {
  const ExprEvalInfo baseInfo = getCachedInfo(e->children[0].get(), scopeId);
  const ExprEvalInfo i1Info = getCachedInfo(e->children[1].get(), scopeId);
  const ExprEvalInfo i2Info = getCachedInfo(e->children[2].get(), scopeId);
  long long i1 = i1Info.intVal.getSExtValue();
  long long i2 = i2Info.intVal.getSExtValue();
  auto baseVal = lowerExpr(e->children[0].get(), scopeId, baseInfo.w.s);
  if (i1 >= 0 && i2 >= 0) {
    auto sl = std::make_shared<CoreExpr>();
    sl->kind = CoreExpr::Kind::Slice;
    sl->width = info.w.s;
    sl->msbIdx = static_cast<unsigned>(i1);
    sl->lsbIdx = static_cast<unsigned>(i2);
    sl->loc = e->loc;
    sl->reqIds = {"NSX-2.4-007"};
    sl->args.push_back(std::move(baseVal));
    return makeResize(sl, reqW, false, e->loc);
  }
  auto cat = std::make_shared<CoreExpr>();
  cat->kind = CoreExpr::Kind::Concat;
  cat->width = info.w.s;
  cat->loc = e->loc;
  long long step = (i1 >= i2) ? -1 : 1;
  for (long long k = i1;; k += step) {
    if (k < 0) {
      cat->args.push_back(makeXConst(1, e->loc));
    } else {
      auto bit = std::make_shared<CoreExpr>();
      bit->kind = CoreExpr::Kind::Slice;
      bit->width = 1;
      bit->msbIdx = static_cast<unsigned>(k);
      bit->lsbIdx = static_cast<unsigned>(k);
      bit->loc = e->loc;
      bit->args.push_back(baseVal);
      cat->args.push_back(std::move(bit));
    }
    if (k == i2)
      break;
  }
  return makeResize(cat, reqW, false, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerWidthCastExpr(const ExprAST *e, unsigned scopeId,
                                     unsigned reqW) {
  unsigned cw = e->castWidth;
  const ExprAST *valAst = e->children[0].get();
  if (e->children.size() == 2) {
    cw = static_cast<unsigned>(
        getCachedInfo(e->children[0].get(), scopeId).intVal.getZExtValue());
    valAst = e->children[1].get();
  }
  auto sub = getCachedInfo(valAst, scopeId);
  unsigned srcW = (sub.kind == ExprEvalInfo::Kind::UnsizedInt) ? cw : sub.w.s;
  auto lowered = lowerExpr(valAst, scopeId, srcW);
  auto castNode = makeResize(lowered, cw, e->isSignedCast, e->loc);
  return makeResize(castNode, reqW, false, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerConcatExpr(const ExprAST *e, const ExprEvalInfo &info,
                                  unsigned scopeId, unsigned reqW) {
  if (e->children.size() == 1) {
    const ExprEvalInfo ci = getCachedInfo(e->children[0].get(), scopeId);
    auto elem = lowerExpr(e->children[0].get(), scopeId, ci.w.s);
    elem->reqIds.emplace_back("NSX-2.4-024");
    return makeResize(elem, reqW, false, e->loc);
  }
  auto cat = std::make_shared<CoreExpr>();
  cat->kind = CoreExpr::Kind::Concat;
  cat->width = info.w.s;
  cat->loc = e->loc;
  cat->reqIds = {"NSX-2.4-008"};
  for (const auto &ch : e->children) {
    const ExprEvalInfo ci = getCachedInfo(ch.get(), scopeId);
    cat->args.push_back(lowerExpr(ch.get(), scopeId, ci.w.s));
  }
  return makeResize(cat, reqW, false, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerUnaryExpr(const ExprAST *e, const ExprEvalInfo &info,
                                 unsigned scopeId, unsigned reqW) {
  const auto *subAst = e->children[0].get();
  const ExprEvalInfo subInfo = getCachedInfo(subAst, scopeId);
  if (e->unaryOp == UnaryOpKind::Negate) {
    unsigned opW = std::max(reqW, info.w.s);
    auto node = std::make_shared<CoreExpr>();
    node->kind = CoreExpr::Kind::Sub;
    node->width = opW;
    node->loc = e->loc;
    node->reqIds = {"NSX-2.3-004", "NSX-2.3-005"};
    node->args.push_back(makeConst(opW, FeAPInt(256, 0), e->loc));
    node->args.push_back(lowerExpr(subAst, scopeId, opW));
    return makeResize(node, reqW, false, e->loc);
  }
  if (e->unaryOp == UnaryOpKind::Plus) {
    unsigned opW = std::max(reqW, info.w.s);
    return makeResize(lowerExpr(subAst, scopeId, opW), reqW, false, e->loc);
  }
  if (e->unaryOp == UnaryOpKind::BitNot) {
    unsigned opW = std::max(reqW, info.w.s);
    auto node = std::make_shared<CoreExpr>();
    node->kind = CoreExpr::Kind::Not;
    node->width = opW;
    node->loc = e->loc;
    node->reqIds = {"NSX-2.3-007"};
    node->args.push_back(lowerExpr(subAst, scopeId, opW));
    return makeResize(node, reqW, false, e->loc);
  }
  if (e->unaryOp == UnaryOpKind::Not) {
    auto condVal = lowerExpr(subAst, scopeId, subInfo.w.s);
    auto cmp = std::make_shared<CoreExpr>();
    cmp->kind = CoreExpr::Kind::Cmp;
    cmp->width = 1;
    cmp->opAttr = "eq";
    cmp->loc = e->loc;
    cmp->args.push_back(condVal);
    cmp->args.push_back(makeConst(subInfo.w.s, FeAPInt(256, 0), e->loc));
    return makeResize(cmp, reqW, false, e->loc);
  }
  std::string k = "and";
  switch (e->unaryOp) {
  case UnaryOpKind::RedAnd:
    k = "and";
    break;
  case UnaryOpKind::RedOr:
    k = "or";
    break;
  case UnaryOpKind::RedXor:
    k = "xor";
    break;
  case UnaryOpKind::RedNand:
    k = "nand";
    break;
  case UnaryOpKind::RedNor:
    k = "nor";
    break;
  case UnaryOpKind::RedXnor:
    k = "xnor";
    break;
  default:
    break;
  }
  auto red = std::make_shared<CoreExpr>();
  red->kind = CoreExpr::Kind::Reduce;
  red->width = 1;
  red->opAttr = k;
  red->loc = e->loc;
  red->args.push_back(lowerExpr(subAst, scopeId, subInfo.w.s));
  return makeResize(red, reqW, false, e->loc);
}

std::shared_ptr<CoreExpr> ModuleElaborator::lowerShiftBinaryExpr(
    const ExprAST *e, const ExprEvalInfo &info, const ShiftExprOperands &ops,
    unsigned scopeId, unsigned reqW) {
  const ExprEvalInfo &rInfo = ops.rhsInfo;
  bool rInt = (rInfo.kind == ExprEvalInfo::Kind::UnsizedInt);
  unsigned opW = rInt ? info.w.s : std::max(reqW, info.w.s);
  if (rInt && rInfo.intVal.isNegative())
    return makeConst(reqW, FeAPInt(256, 0), e->loc);
  unsigned rhsW = rInfo.w.s;
  if (rInt) {
    unsigned bitsNeeded = std::max(1U, rInfo.intVal.getActiveBits());
    rhsW = std::max(opW, bitsNeeded);
  }
  auto node = std::make_shared<CoreExpr>();
  node->kind = (e->binaryOp == BinaryOpKind::Shl) ? CoreExpr::Kind::Shl
                                                  : CoreExpr::Kind::Shr;
  node->width = opW;
  node->loc = e->loc;
  node->args.push_back(lowerExpr(ops.lhs, scopeId, opW));
  node->args.push_back(lowerExpr(ops.rhs, scopeId, rhsW));
  return makeResize(node, reqW, false, e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerBinaryExpr(const ExprAST *e, const ExprEvalInfo &info,
                                  unsigned scopeId, unsigned reqW) {
  const auto *lAst = e->children[0].get();
  const auto *rAst = e->children[1].get();
  const ExprEvalInfo lInfo = getCachedInfo(lAst, scopeId);
  const ExprEvalInfo rInfo = getCachedInfo(rAst, scopeId);
  bool rInt = (rInfo.kind == ExprEvalInfo::Kind::UnsizedInt);

  switch (e->binaryOp) {
  case BinaryOpKind::Add:
  case BinaryOpKind::Sub:
  case BinaryOpKind::Mul:
  case BinaryOpKind::BitAnd:
  case BinaryOpKind::BitOr:
  case BinaryOpKind::BitXor: {
    unsigned opW = std::max(reqW, info.w.s);
    auto node = std::make_shared<CoreExpr>();
    node->width = opW;
    node->loc = e->loc;
    initArithBitwiseNode(*node, e->binaryOp);
    node->args.push_back(lowerExpr(lAst, scopeId, opW));
    node->args.push_back(lowerExpr(rAst, scopeId, opW));
    return makeResize(node, reqW, false, e->loc);
  }

  case BinaryOpKind::Shl:
  case BinaryOpKind::Shr:
    return lowerShiftBinaryExpr(e, info, {lAst, rAst, rInfo}, scopeId, reqW);

  case BinaryOpKind::Eq:
  case BinaryOpKind::Ne:
  case BinaryOpKind::Lt:
  case BinaryOpKind::Le:
  case BinaryOpKind::Gt:
  case BinaryOpKind::Ge: {
    // @req NSX-2.3-016
    // @req NSX-2.3-017
    unsigned cmpW = rInt ? lInfo.w.s : std::max(lInfo.w.s, rInfo.w.s);
    auto cmp = std::make_shared<CoreExpr>();
    cmp->kind = CoreExpr::Kind::Cmp;
    cmp->width = 1;
    cmp->opAttr = binaryCmpOpAttr(e->binaryOp);
    cmp->loc = e->loc;
    cmp->args.push_back(makeResize(lowerExpr(lAst, scopeId, lInfo.w.s), cmpW,
                                   false, lAst->loc));
    auto rLower = rInt ? lowerExpr(rAst, scopeId, cmpW)
                       : makeResize(lowerExpr(rAst, scopeId, rInfo.w.s), cmpW,
                                    false, rAst->loc);
    cmp->args.push_back(std::move(rLower));
    return makeResize(cmp, reqW, false, e->loc);
  }

  case BinaryOpKind::LogAnd:
  case BinaryOpKind::LogOr: {
    // @req NSX-2.3-018
    // @req NSX-2.3-019
    // @req NSX-2.3-024
    auto lBool = toBool1(lowerExpr(lAst, scopeId, lInfo.w.s), lAst->loc);
    unsigned rw = rInt ? 1 : rInfo.w.s;
    auto rBool = toBool1(lowerExpr(rAst, scopeId, rw), rAst->loc);
    auto node = std::make_shared<CoreExpr>();
    node->kind = (e->binaryOp == BinaryOpKind::LogAnd) ? CoreExpr::Kind::And
                                                       : CoreExpr::Kind::Or;
    node->width = 1;
    node->loc = e->loc;
    node->args = {lBool, rBool};
    return makeResize(node, reqW, false, e->loc);
  }
  case BinaryOpKind::Div:
  case BinaryOpKind::Mod:
    break;
  }
  return makeConst(reqW, FeAPInt(256, 0), e->loc);
}

std::shared_ptr<CoreExpr>
ModuleElaborator::lowerExpr(const ExprAST *e, unsigned scopeId, unsigned reqW) {
  if (!e)
    return makeConst(reqW, FeAPInt(256, 0), mod_.loc);
  const ExprEvalInfo info = getCachedInfo(e, scopeId);
  if (info.kind == ExprEvalInfo::Kind::Invalid)
    return makeConst(reqW, FeAPInt(256, 0), e->loc);
  if (info.kind == ExprEvalInfo::Kind::UnsizedInt &&
      e->kind != ExprAST::Kind::Cond) {
    return makeConst(reqW, info.intVal, e->loc);
  }

  switch (e->kind) {
  case ExprAST::Kind::Ident:
    if (e->name == "_time")
      return makeResize(ensureSimTimeReg(scopeId, e->loc), reqW, false, e->loc);
    if (e->name == "_random")
      return makeResize(ensureSimRandomReg(e->loc), reqW, false, e->loc);
    return makeScalarRefExpr(resolveIdentReadFq(scopeId, e->name), reqW,
                             e->loc);

  case ExprAST::Kind::MemberAccess:
    return lowerMemberAccessExpr(e, scopeId, reqW);

  case ExprAST::Kind::Call:
    return lowerCallExpr(e, scopeId, reqW);

  case ExprAST::Kind::IncDec:
    return lowerIncDecExpr(e, scopeId, reqW);

  case ExprAST::Kind::BitSelect:
    return lowerBitSelectExpr(e, scopeId, reqW);

  case ExprAST::Kind::Slice:
    return lowerSliceExpr(e, info, scopeId, reqW);

  case ExprAST::Kind::UIntLit:
  case ExprAST::Kind::StringLit:
    return makeConst(reqW, info.intVal, e->loc);

  case ExprAST::Kind::BitsLit: {
    auto c = makeBitsConst(e->bitWidth, e->hexVal, e->zMaskHex, e->hasZ, e->loc,
                           {"NSX-A.2-008"});
    return makeResize(c, reqW, false, e->loc);
  }

  case ExprAST::Kind::RealLit:
    return makeConst(reqW, FeAPInt(256, 0), e->loc);

  case ExprAST::Kind::NamedBitsLit: {
    std::string hexVal;
    std::string zMaskHex;
    bool hasZ = false;
    decodeNamedBitsDigits(info.w.s, e->namedRadix, e->uintText, hexVal,
                          zMaskHex, hasZ);
    auto c = makeBitsConst(info.w.s, hexVal, zMaskHex, hasZ, e->loc,
                           {"EBNF-098", "NSX-2.1-023"});
    return makeResize(c, reqW, false, e->loc);
  }

  case ExprAST::Kind::WidthCast:
    return lowerWidthCastExpr(e, scopeId, reqW);

  case ExprAST::Kind::Concat:
    return lowerConcatExpr(e, info, scopeId, reqW);

  case ExprAST::Kind::Replicate: {
    const ExprEvalInfo nInfo = getCachedInfo(e->children[0].get(), scopeId);
    const ExprEvalInfo elemInfo = getCachedInfo(e->children[1].get(), scopeId);
    auto count = static_cast<unsigned>(nInfo.intVal.getZExtValue());
    auto cat = std::make_shared<CoreExpr>();
    cat->kind = CoreExpr::Kind::Concat;
    cat->width = info.w.s;
    cat->loc = e->loc;
    cat->reqIds = {"NSX-2.4-011"};
    auto elemVal = lowerExpr(e->children[1].get(), scopeId, elemInfo.w.s);
    for (unsigned i = 0; i < count; ++i)
      cat->args.push_back(elemVal);
    return makeResize(cat, reqW, false, e->loc);
  }

  case ExprAST::Kind::Unary:
    return lowerUnaryExpr(e, info, scopeId, reqW);

  case ExprAST::Kind::Binary:
    return lowerBinaryExpr(e, info, scopeId, reqW);

  case ExprAST::Kind::Cond: {
    const auto *cAst = e->children[0].get();
    const auto *tAst = e->children[1].get();
    const auto *fAst = e->children[2].get();
    const ExprEvalInfo cInfo = getCachedInfo(cAst, scopeId);
    unsigned cw =
        (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 1 : cInfo.w.s;
    auto condVal = toBool1(lowerExpr(cAst, scopeId, cw), cAst->loc);
    auto tVal = lowerExpr(tAst, scopeId, reqW);
    auto fVal = lowerExpr(fAst, scopeId, reqW);
    auto mux = std::make_shared<CoreExpr>();
    mux->kind = CoreExpr::Kind::Mux;
    mux->width = reqW;
    mux->loc = e->loc;
    mux->args = {condVal, tVal, fVal};
    return mux;
  }
  case ExprAST::Kind::Error:
  default:
    break;
  }

  return makeConst(reqW, FeAPInt(256, 0), e->loc);
}

} // namespace nsx::fe::sema_detail

namespace nsx::fe {

using namespace sema_detail;

namespace {

struct UnitElabContext {
  std::unordered_map<std::string, StructLayout> structDefs;
  std::unordered_map<std::string, size_t> declareByName;
  std::unordered_map<std::string, size_t> declareOrderPos;
  std::unordered_map<std::string, const DeclareAST *> availDeclares;
  std::unordered_map<std::string, const ModuleAST *> allModules;
  std::unordered_map<std::string, bool> topParamIsString;
  std::unordered_map<std::string, bool> topParamHasDefault;
  std::unordered_map<std::string, std::optional<int32_t>> topParamInts;
  std::unordered_map<std::string, std::optional<std::string>> topParamStrs;
  std::unordered_set<std::string> curVisibleStructs;
  std::unordered_set<std::string> curVisibleDeclares;
  std::unordered_set<std::string> poisonedStructs;
  std::unordered_set<std::string> poisonedDeclares;
  std::unordered_map<const ModuleAST *, ModuleLexicalEnv> moduleEnvs;
  std::set<std::string> seenModules;
  std::set<std::string> seenTopParams;
  std::set<std::string> instantiatedModules;
  std::vector<std::pair<size_t, size_t>> modulesToElaborate;
  SemanticIndex *index = nullptr;
  SharedIndexMaps indexMaps;
};

void indexPureExprParamRefs(
    const ExprAST *e, const std::string &moduleName, SemanticIndex &index,
    const std::unordered_map<std::string, SymbolId> *localMembers,
    const std::unordered_map<std::string, SymbolId> &topParams) {
  if (!e || e->kind == ExprAST::Kind::Error)
    return;
  if (e->kind == ExprAST::Kind::Ident) {
    SymbolId targetId = kInvalidSymbolId;
    if (localMembers) {
      auto lIt = localMembers->find(e->name);
      if (lIt != localMembers->end())
        targetId = lIt->second;
    }
    if (targetId == kInvalidSymbolId) {
      auto tIt = topParams.find(e->name);
      if (tIt != topParams.end())
        targetId = tIt->second;
    }
    if (const auto *sym = index.getSymbol(targetId)) {
      SemanticReference ref;
      ref.refSpan = makeIdentifierSpan(e->loc, e->name);
      ref.moduleName = moduleName;
      ref.targetId = targetId;
      ref.resolvedWidth = sym->width;
      ref.isSigned = sym->isSigned;
      ref.widthResolved = sym->widthResolved;
      index.addReference(std::move(ref));
    }
  }
  indexPureExprParamRefs(e->callee.get(), moduleName, index, localMembers,
                         topParams);
  for (const auto &ch : e->children)
    indexPureExprParamRefs(ch.get(), moduleName, index, localMembers, topParams);
  for (const auto &ca : e->callArgs)
    indexPureExprParamRefs(ca.expr.get(), moduleName, index, localMembers,
                           topParams);
}

SemanticSymbolKind toPortSemanticKind(PortDeclAST::Dir dir) {
  if (dir == PortDeclAST::Dir::Input)
    return SemanticSymbolKind::Input;
  if (dir == PortDeclAST::Dir::Output)
    return SemanticSymbolKind::Output;
  return SemanticSymbolKind::Inout;
}

bool takePureIntVal(
    const ExprAST *e, FeAPInt &out,
    const std::unordered_map<std::string, std::optional<int32_t>> *params =
        nullptr) {
  auto ev = evalPureIntExpr(e, params);
  if (!ev)
    return false;
  out = *ev;
  return true;
}

void indexDeclarePorts(
    const DeclareAST &d, UnitElabContext &ctx,
    const std::unordered_map<std::string, std::optional<int32_t>> &paramMap,
    std::unordered_map<std::string, SymbolId> &memberIds) {
  for (const auto &port : d.ports) {
    SemanticSymbolKind pKind = toPortSemanticKind(port.dir);
    for (const auto &s : port.signals) {
      if (s.name == "<invalid>" || memberIds.count(s.name))
        continue;
      unsigned w = 1;
      bool resolved = true;
      if (s.hasExplicitWidth) {
        if (s.widthExpr) {
          indexPureExprParamRefs(s.widthExpr.get(), d.name, *ctx.index,
                                 &memberIds, ctx.indexMaps.topParamIds);
          FeAPInt ev(1, 0);
          if (takePureIntVal(s.widthExpr.get(), ev, &paramMap) && ev.sgt(0) &&
              ev.ult(65536))
            w = static_cast<unsigned>(ev.getZExtValue());
          else
            resolved = false;
        } else if (s.width >= 1 && s.width <= 65535) {
          w = static_cast<unsigned>(s.width);
        } else {
          resolved = false;
        }
      }
      SemanticSymbol sym;
      sym.moduleName = d.name;
      sym.scopeName = d.name;
      sym.name = s.name;
      sym.kind = pKind;
      sym.declSpan = makeIdentifierSpan(s.loc, s.name);
      sym.width = {w, w, w};
      sym.widthResolved = resolved;
      memberIds[s.name] = ctx.index->addSymbol(std::move(sym));
    }
  }
}

void addIndexedMemberRef(
    SemanticIndex &index, const std::string &moduleName,
    const std::unordered_map<std::string, SymbolId> &memberIds,
    const std::string &memberName, const SourceLoc &loc) {
  auto it = memberIds.find(memberName);
  if (it == memberIds.end())
    return;
  const auto *target = index.getSymbol(it->second);
  if (!target)
    return;
  SemanticReference ref;
  ref.refSpan = makeIdentifierSpan(loc, memberName);
  ref.moduleName = moduleName;
  ref.targetId = it->second;
  ref.resolvedWidth = target->width;
  ref.widthResolved = target->widthResolved;
  index.addReference(std::move(ref));
}

void indexDeclareControlPorts(
    const DeclareAST &d, UnitElabContext &ctx,
    std::unordered_map<std::string, SymbolId> &memberIds) {
  for (const auto &cp : d.controlPorts) {
    if (cp.name == "<invalid>" || memberIds.count(cp.name))
      continue;
    SemanticSymbol sym;
    sym.moduleName = d.name;
    sym.scopeName = d.name;
    sym.name = cp.name;
    sym.kind = (cp.kind == ControlPortDeclAST::Kind::FuncIn)
                   ? SemanticSymbolKind::FuncIn
                   : SemanticSymbolKind::FuncOut;
    sym.declSpan = makeIdentifierSpan(cp.loc, cp.name);
    sym.width = {1, 1, 1};
    sym.widthResolved = true;
    memberIds[cp.name] = ctx.index->addSymbol(std::move(sym));

    for (size_t k = 0; k < cp.paramNames.size(); ++k) {
      const SourceLoc &ploc =
          (k < cp.paramLocs.size()) ? cp.paramLocs[k] : cp.loc;
      addIndexedMemberRef(*ctx.index, d.name, memberIds, cp.paramNames[k],
                          ploc);
    }
    if (!cp.returnName.empty() && cp.returnName != "<invalid>") {
      addIndexedMemberRef(*ctx.index, d.name, memberIds, cp.returnName,
                          cp.returnLoc);
    }
  }
}

SemanticSymbol makeParamSemanticSymbol(const ParamDeclAST &pr,
                                       const std::string &moduleName,
                                       bool valueResolved) {
  SemanticSymbol pSym;
  pSym.moduleName = moduleName;
  pSym.scopeName = moduleName;
  pSym.name = pr.name;
  pSym.kind = pr.isString ? SemanticSymbolKind::ParamStr
                          : SemanticSymbolKind::ParamInt;
  pSym.declSpan = makeIdentifierSpan(pr.loc, pr.name);
  pSym.width =
      pr.isString ? SemanticWidth{0, 0, 0} : SemanticWidth{32, 32, 32};
  pSym.isSigned = !pr.isString;
  pSym.widthResolved = !pr.isString && valueResolved;
  return pSym;
}

void indexTopDeclareSymbols(const DeclareAST &d, UnitElabContext &ctx) {
  if (!ctx.index)
    return;
  SemanticSymbol declSym;
  declSym.moduleName = d.name;
  declSym.name = d.name;
  declSym.kind = SemanticSymbolKind::Declare;
  declSym.declSpan = makeIdentifierSpan(d.loc, d.name);
  declSym.width = {0, 0, 0};
  ctx.indexMaps.declareIds[d.name] = ctx.index->addSymbol(std::move(declSym));

  auto &memberIds = ctx.indexMaps.declareMemberIds[d.name];
  auto localParams = ctx.topParamInts;
  for (const auto &pr : d.params) {
    if (pr.name == "<invalid>" || memberIds.count(pr.name))
      continue;
    std::optional<int32_t> resolvedVal;
    if (!pr.isString && pr.defaultIntExpr) {
      indexPureExprParamRefs(pr.defaultIntExpr.get(), d.name, *ctx.index,
                             &memberIds, ctx.indexMaps.topParamIds);
      FeAPInt pv(1, 0);
      if (takePureIntVal(pr.defaultIntExpr.get(), pv, &localParams) &&
          pv.getSignificantBits() <= 64) {
        resolvedVal = static_cast<int32_t>(pv.getSExtValue());
      }
    }
    if (!pr.isString)
      localParams[pr.name] = resolvedVal;
    const bool resolved = !pr.hasDefault || resolvedVal.has_value();
    memberIds[pr.name] =
        ctx.index->addSymbol(makeParamSemanticSymbol(pr, d.name, resolved));
  }
  indexDeclarePorts(d, ctx, localParams, memberIds);
  indexDeclareControlPorts(d, ctx, memberIds);
}

void scanSubmodsInStmt(const StmtAST *st,
                       std::set<std::string> &instantiatedModules) {
  if (!st)
    return;
  if (st->kind == StmtAST::Kind::Decl &&
      st->declItem.kind == DeclItemAST::Kind::Submodule)
    instantiatedModules.insert(st->declItem.submodule.moduleName);
  scanSubmodsInStmt(st->thenBranch.get(), instantiatedModules);
  scanSubmodsInStmt(st->elseBranch.get(), instantiatedModules);
  for (const auto &br : st->branches)
    scanSubmodsInStmt(br.body.get(), instantiatedModules);
  for (const auto &ch : st->stmts)
    scanSubmodsInStmt(ch.get(), instantiatedModules);
}

void collectInstantiatedSubmodules(
    const SourceUnitAST &unit, std::set<std::string> &instantiatedModules) {
  for (const auto &m : unit.modules) {
    for (const auto &d : m.decls) {
      if (d.kind == DeclItemAST::Kind::Submodule)
        instantiatedModules.insert(d.submodule.moduleName);
    }
    for (const auto &st : m.stmts)
      scanSubmodsInStmt(st.get(), instantiatedModules);
  }
}

bool structMembersEqual(const std::vector<StructMemberLayout> &a,
                        const std::vector<StructMemberLayout> &b) {
  if (a.size() != b.size())
    return false;
  for (size_t mi = 0; mi < a.size(); ++mi) {
    if (a[mi].name != b[mi].name || a[mi].width != b[mi].width)
      return false;
  }
  return true;
}

void indexStructLayout(StructLayout &sl, bool structErr, UnitElabContext &ctx) {
  if (!ctx.index)
    return;
  SemanticSymbol sSym;
  sSym.scopeName = sl.name;
  sSym.name = sl.name;
  sSym.kind = SemanticSymbolKind::Struct;
  sSym.declSpan = makeIdentifierSpan(sl.loc, sl.name);
  sSym.width = {sl.totalWidth, sl.totalWidth, sl.totalWidth};
  sSym.widthResolved = !structErr && !sl.hasParseError;
  sl.symbolId = ctx.index->addSymbol(std::move(sSym));
  for (auto &ml : sl.members) {
    SemanticSymbol mSym;
    mSym.scopeName = sl.name;
    mSym.name = ml.name;
    mSym.kind = SemanticSymbolKind::StructMember;
    mSym.declSpan = makeIdentifierSpan(ml.loc, ml.name);
    mSym.width = {ml.width, ml.width, ml.width};
    mSym.widthResolved = !ml.isPoisoned;
    ml.symbolId = ctx.index->addSymbol(std::move(mSym));
  }
}

StructMemberLayout evalSingleStructMember(const StructMemberAST &m,
                                          DiagnosticEngine &diag,
                                          bool &structErr) {
  unsigned mw = 1;
  bool memberPoisoned = false;
  if (m.widthExpr) {
    if (exprHasParseError(m.widthExpr.get())) {
      memberPoisoned = true;
      structErr = true;
    } else {
      FeAPInt ev(1, 0);
      if (!takePureIntVal(m.widthExpr.get(), ev) || ev.sle(0) ||
          ev.uge(65536)) {
        diag.error("E4010", "sema", m.widthLoc,
                   "struct member width must be a positive integer");
        memberPoisoned = true;
        structErr = true;
      } else {
        mw = static_cast<unsigned>(ev.getZExtValue());
      }
    }
  }
  StructMemberLayout ml;
  ml.name = m.name;
  ml.loc = m.loc;
  ml.width = mw;
  ml.isPoisoned = memberPoisoned;
  return ml;
}

void processTopStruct(const StructDefAST &sd, UnitElabContext &ctx,
                      DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds) {
  if (sd.name == "<invalid>")
    return;
  if (sd.hasParseError && sd.members.empty())
    ctx.poisonedStructs.insert(sd.name);
  StructLayout sl;
  sl.name = sd.name;
  sl.loc = sd.loc;
  sl.hasParseError = sd.hasParseError;
  for (const auto &pn : sd.poisonedNames) {
    if (!pn.empty() && pn != "<invalid>")
      sl.poisonedMembers.insert(pn);
  }
  std::set<std::string> seenMems;
  unsigned totalW = 0;
  bool structErr = false;
  for (const auto &m : sd.members) {
    if (m.name == "<invalid>")
      continue;
    if (!seenMems.insert(m.name).second) {
      // @req NSX-1.2-012
      reqIds.emplace_back("NSX-1.2-012");
      diag.error("E4020", "sema", m.loc,
                 "duplicate member '" + m.name + "' in struct '" + sd.name +
                     "'");
      structErr = true;
      continue;
    }
    StructMemberLayout ml = evalSingleStructMember(m, diag, structErr);
    totalW += ml.width;
    sl.members.push_back(std::move(ml));
  }
  auto prevStructIt = ctx.structDefs.find(sd.name);
  if (prevStructIt != ctx.structDefs.end()) {
    // @req NSX-1.2-025
    reqIds.emplace_back("NSX-1.2-025");
    if (!structErr &&
        structMembersEqual(sl.members, prevStructIt->second.members)) {
      ctx.curVisibleStructs.insert(sd.name);
      return;
    }
    reqIds.emplace_back("NSX-1.2-013");
    diag.error("E4020", "sema", sd.loc,
               "conflicting redeclaration of 'struct " + sd.name + "'");
    return;
  }
  // @req NSX-1.5-018
  // @req NSX-1.5-023
  sl.totalWidth = std::max(1U, totalW);
  reqIds.emplace_back("NSX-1.5-018");
  reqIds.emplace_back("NSX-1.5-023");
  unsigned curMsb = sl.totalWidth;
  for (auto &ml : sl.members) {
    ml.msb = curMsb - 1;
    ml.lsb = curMsb - ml.width;
    curMsb -= ml.width;
  }
  indexStructLayout(sl, structErr, ctx);
  ctx.structDefs[sd.name] = std::move(sl);
  ctx.curVisibleStructs.insert(sd.name);
}

void evalTopParamCandidate(
    const ParamDeclAST &pr,
    const std::unordered_map<std::string, std::optional<int32_t>> &topParamInts,
    std::optional<int32_t> &candInt, std::optional<std::string> &candStr) {
  if (pr.isString) {
    candStr = pr.hasDefault ? std::optional<std::string>(pr.defaultStr)
                            : std::nullopt;
    return;
  }
  if (pr.hasDefault && pr.defaultIntExpr) {
    FeAPInt pv(1, 0);
    if (takePureIntVal(pr.defaultIntExpr.get(), pv, &topParamInts) &&
        pv.getSignificantBits() <= 64) {
      candInt = static_cast<int32_t>(pv.getSExtValue());
    }
  }
}

void processTopParam(const ParamDeclAST &pr, UnitElabContext &ctx,
                     DiagnosticEngine &diag, std::vector<std::string> &reqIds) {
  if (pr.name == "<invalid>")
    return;
  // @req NSX-1.5-013
  reqIds.emplace_back("NSX-1.5-013");
  std::optional<int32_t> candInt;
  std::optional<std::string> candStr;
  evalTopParamCandidate(pr, ctx.topParamInts, candInt, candStr);
  if (!ctx.seenTopParams.insert(pr.name).second) {
    // @req NSX-1.2-025
    reqIds.emplace_back("NSX-1.2-025");
    bool sameParam = (ctx.topParamIsString[pr.name] == pr.isString &&
                      ctx.topParamHasDefault[pr.name] == pr.hasDefault);
    if (sameParam && pr.hasDefault) {
      sameParam = pr.isString ? (ctx.topParamStrs[pr.name] == candStr)
                              : (ctx.topParamInts[pr.name] == candInt);
    }
    if (sameParam)
      return;
    reqIds.emplace_back("NSX-1.2-013");
    diag.error("E4020", "sema", pr.loc,
               "conflicting redeclaration of top-level parameter '" + pr.name +
                   "'");
    return;
  }
  ctx.topParamIsString[pr.name] = pr.isString;
  ctx.topParamHasDefault[pr.name] = pr.hasDefault;
  if (pr.isString) {
    ctx.topParamStrs[pr.name] = candStr;
  } else {
    ctx.topParamInts[pr.name] = candInt;
  }
  if (ctx.index) {
    if (!pr.isString && pr.defaultIntExpr) {
      indexPureExprParamRefs(pr.defaultIntExpr.get(), "", *ctx.index, nullptr,
                             ctx.indexMaps.topParamIds);
    }
    const bool resolved = !pr.hasDefault || candInt.has_value();
    ctx.indexMaps.topParamIds[pr.name] =
        ctx.index->addSymbol(makeParamSemanticSymbol(pr, "", resolved));
  }
}

void processTopDeclare(const SourceUnitAST &unit, size_t idx, size_t orderIdx,
                       UnitElabContext &ctx, DiagnosticEngine &diag,
                       std::vector<std::string> &reqIds) {
  const auto &d = unit.declares[idx];
  if (d.name == "<invalid>")
    return;
  if (d.failedOpenBrace)
    ctx.poisonedDeclares.insert(d.name);
  // @req NSX-1.2-002
  reqIds.emplace_back("NSX-1.2-002");
  auto prevDeclIt = ctx.declareByName.find(d.name);
  if (prevDeclIt != ctx.declareByName.end()) {
    // @req NSX-1.2-025
    reqIds.emplace_back("NSX-1.2-025");
    if (declareAstEquals(unit.declares[prevDeclIt->second], d,
                         ctx.topParamInts)) {
      ctx.curVisibleDeclares.insert(d.name);
      return;
    }
    // @req NSX-A.2-020
    reqIds.emplace_back("NSX-1.2-013");
    reqIds.emplace_back("NSX-A.2-020");
    diag.error("E4020", "sema", d.loc,
               "conflicting redeclaration of 'declare " + d.name + "'");
    return;
  }
  ctx.declareByName[d.name] = idx;
  ctx.declareOrderPos[d.name] = orderIdx;
  ctx.availDeclares[d.name] = &d;
  ctx.curVisibleDeclares.insert(d.name);
  indexTopDeclareSymbols(d, ctx);
}

void processTopModule(const SourceUnitAST &unit, size_t idx, size_t orderIdx,
                      UnitElabContext &ctx, DiagnosticEngine &diag,
                      std::vector<std::string> &reqIds) {
  const auto &m = unit.modules[idx];
  if (m.name == "<invalid>")
    return;
  // @req NSX-1.2-003
  reqIds.emplace_back("NSX-1.2-003");
  auto declIt = ctx.declareByName.find(m.name);
  if (declIt == ctx.declareByName.end()) {
    if (!ctx.poisonedDeclares.count(m.name)) {
      // @req NSX-1.2-004
      // @req NSX-A.2-015
      reqIds.emplace_back("NSX-1.2-004");
      reqIds.emplace_back("NSX-A.2-015");
      diag.error("E4021", "sema", m.loc,
                 "'declare " + m.name + "' must precede 'module " + m.name +
                     "'");
    }
    return;
  }
  if (ctx.declareOrderPos[m.name] + 1 < orderIdx) {
    // @req NSX-1.2-005
    reqIds.emplace_back("NSX-1.2-005");
  }
  if (ctx.seenModules.count(m.name)) {
    diag.error("E4020", "sema", m.loc, "duplicate 'module " + m.name + "'");
    return;
  }
  ctx.seenModules.insert(m.name);
  ctx.allModules[m.name] = &m;
  ctx.moduleEnvs[&m] =
      ModuleLexicalEnv{ctx.curVisibleStructs, ctx.curVisibleDeclares,
                       ctx.topParamInts, ctx.topParamStrs};
  if (ctx.index) {
    SemanticSymbol mSym;
    mSym.moduleName = m.name;
    mSym.name = m.name;
    mSym.kind = SemanticSymbolKind::Module;
    mSym.declSpan = makeIdentifierSpan(m.loc, m.name);
    mSym.width = {0, 0, 0};
    auto dSymIt = ctx.indexMaps.declareIds.find(m.name);
    if (dSymIt != ctx.indexMaps.declareIds.end())
      mSym.declareId = dSymIt->second;
    ctx.index->addSymbol(std::move(mSym));
  }
  if (unit.declares[declIt->second].failedOpenBrace)
    return;
  ctx.modulesToElaborate.emplace_back(idx, declIt->second);
}

bool hasUnsetRequiredModuleParam(const DeclareAST &mDecl,
                                 const ModuleLexicalEnv &mEnv) {
  return std::any_of(
      mDecl.params.begin(), mDecl.params.end(), [&](const ParamDeclAST &pr) {
        if (pr.hasDefault)
          return false;
        if (pr.isString) {
          auto it = mEnv.visibleTopParamStrs.find(pr.name);
          return it == mEnv.visibleTopParamStrs.end() ||
                 !it->second.has_value();
        }
        auto it = mEnv.visibleTopParamInts.find(pr.name);
        return it == mEnv.visibleTopParamInts.end() || !it->second.has_value();
      });
}

void finalizeStructuredAndSpecializations(const SourceUnitAST &unit,
                                          const CompileConfig &config,
                                          const UnitElabContext &ctx,
                                          bool hasError,
                                          StructuredProgram *structuredOut,
                                          CoreProgram &prog) {
  if (structuredOut == nullptr && !config.elaborateSpecializations)
    return;
  std::string requestedTop;
  if (structuredOut != nullptr) {
    requestedTop = std::move(structuredOut->topModule);
    *structuredOut = StructuredProgram{};
  }
  if (hasError)
    return;
  StructuredProgram localStruct;
  StructuredProgram &targetStruct =
      (structuredOut != nullptr) ? *structuredOut : localStruct;
  const SemaSharedEnv cleanEnv{
      config,          ctx.structDefs,     ctx.availDeclares,
      ctx.allModules,  ctx.moduleEnvs,     ctx.poisonedStructs,
      ctx.poisonedDeclares, nullptr,       nullptr};
  buildStructuredProgram(unit, cleanEnv,
                         {ctx.modulesToElaborate, std::move(requestedTop)},
                         targetStruct,
                         config.elaborateSpecializations ? &prog : nullptr);
}

} // namespace

CoreProgram elaborateAndCheck(const SourceUnitAST &unit,
                              const CompileConfig &config,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds) {
  return elaborateAndCheck(unit, config, diag, reqIds, nullptr, nullptr);
}

CoreProgram elaborateAndCheck(const SourceUnitAST &rawUnit,
                              const CompileConfig &config,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds,
                              SemanticIndex *indexOut,
                              StructuredProgram *structuredOut) {
  CoreProgram prog;
  if (indexOut)
    indexOut->clear();
  SourceUnitAST loweredUnitStorage;
  const SourceUnitAST *unitPtr = &rawUnit;
  if (rawUnit.edition == LanguageEdition::V1_1 ||
      config.edition == LanguageEdition::V1_1) {
    loweredUnitStorage =
        lowerFrontendSourceUnit(rawUnit, config, diag, reqIds);
    if (diag.hasError)
      return prog;
    unitPtr = &loweredUnitStorage;
  }
  const SourceUnitAST &unit = *unitPtr;
  // @req NSX-1.2-023
  reqIds.emplace_back("NSX-1.2-023");
  UnitElabContext ctx;
  ctx.index = indexOut;
  for (const auto &ps : unit.poisonedStructs)
    ctx.poisonedStructs.insert(ps);
  for (const auto &pd : unit.poisonedDeclares)
    ctx.poisonedDeclares.insert(pd);

  // Collect modules instantiated as children across the compilation unit
  collectInstantiatedSubmodules(unit, ctx.instantiatedModules);

  // Pass 1: collect canonical top-level structs, params, declares, and
  // per-module lexical envs
  for (size_t orderIdx = 0; orderIdx < unit.order.size(); ++orderIdx) {
    const auto &[kind, idx] = unit.order[orderIdx];
    switch (kind) {
    case SourceUnitAST::TopItemKind::Struct:
      processTopStruct(unit.structs[idx], ctx, diag, reqIds);
      break;
    case SourceUnitAST::TopItemKind::Param:
      processTopParam(unit.topParams[idx], ctx, diag, reqIds);
      break;
    case SourceUnitAST::TopItemKind::Declare:
      processTopDeclare(unit, idx, orderIdx, ctx, diag, reqIds);
      break;
    case SourceUnitAST::TopItemKind::Module:
      processTopModule(unit, idx, orderIdx, ctx, diag, reqIds);
      break;
    default:
      break;
    }
  }

  // Pass 2: elaborate modules using their recorded lexical visibility
  // environments
  // @req NSX-3.1-001
  // @req NSX-3.1-002
  if (!ctx.modulesToElaborate.empty()) {
    reqIds.emplace_back("NSX-3.1-001");
    reqIds.emplace_back("NSX-3.1-002");
  }
  for (const auto &[modIdx, declIdx] : ctx.modulesToElaborate) {
    const auto &m = unit.modules[modIdx];
    const DeclareAST &mDecl = unit.declares[declIdx];
    const auto &mEnv = ctx.moduleEnvs.at(&m);
    if (hasUnsetRequiredModuleParam(mDecl, mEnv) &&
        ctx.instantiatedModules.count(m.name))
      continue;
    const SemaSharedEnv sharedEnv{
        config,          ctx.structDefs,      ctx.availDeclares,
        ctx.allModules,  ctx.moduleEnvs,      ctx.poisonedStructs,
        ctx.poisonedDeclares, ctx.index,      &ctx.indexMaps};
    ModuleElaborator elab(mDecl, m, sharedEnv, diag, reqIds);
    CoreModule cm = elab.run();
    if (!diag.hasError)
      prog.modules.push_back(std::move(cm));
  }

  finalizeStructuredAndSpecializations(unit, config, ctx, diag.hasError,
                                       structuredOut, prog);
  return prog;
}

} // namespace nsx::fe
