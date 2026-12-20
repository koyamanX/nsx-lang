// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

namespace nsx::fe::sema_detail {

namespace {

CorePort::Dir toCorePortDir(PortDeclAST::Dir dir) {
  if (dir == PortDeclAST::Dir::Input)
    return CorePort::Dir::Input;
  if (dir == PortDeclAST::Dir::Output)
    return CorePort::Dir::Output;
  return CorePort::Dir::Inout;
}

SymbolEntry::Kind toTopPortSymbolKind(PortDeclAST::Dir dir) {
  if (dir == PortDeclAST::Dir::Input)
    return SymbolEntry::Kind::Input;
  if (dir == PortDeclAST::Dir::Output)
    return SymbolEntry::Kind::Output;
  return SymbolEntry::Kind::Inout;
}

std::optional<int32_t> evalDefaultParamInt(
    const ParamDeclAST &pr,
    const std::unordered_map<std::string, std::optional<int32_t>> &paramInts) {
  if (!pr.hasDefault || !pr.defaultIntExpr)
    return std::nullopt;
  auto pv = evalPureIntExpr(pr.defaultIntExpr.get(), &paramInts);
  if (!pv || pv->getSignificantBits() > 64)
    return std::nullopt;
  return static_cast<int32_t>(pv->getSExtValue());
}

const ParamDeclAST *findDeclParam(const DeclareAST &cDecl,
                                  const std::string &name) {
  for (const auto &dp : cDecl.params) {
    if (dp.name == name)
      return &dp;
  }
  return nullptr;
}

bool isInputCapableCtrlPort(const SymbolEntry &sym, bool isChild) {
  return sym.kind == SymbolEntry::Kind::Input ||
         sym.kind == SymbolEntry::Kind::Inout ||
         (isChild && (sym.isInoutWire || sym.role == "child_input"));
}

bool isOutputCapableCtrlPort(const SymbolEntry &sym, bool isChild) {
  return sym.kind == SymbolEntry::Kind::Output ||
         sym.kind == SymbolEntry::Kind::Inout ||
         (isChild && (sym.isInoutWire || sym.role == "child_output"));
}

} // namespace

void ModuleElaborator::registerTopPortSignal(const SignalDeclAST &s,
                                             PortDeclAST::Dir dir,
                                             size_t portGroupIdx,
                                             CoreModule &out) {
  if (s.name == "<invalid>")
    return;
  if (!decl_.isInterface &&
      (s.name == config_.clockName || s.name == config_.resetName)) {
    // @req NSX-1.2-016
    // @req NSX-A.2-005
    addReq("NSX-A.2-005");
    diag_.error("E4020", "sema", s.loc,
                "cannot declare implicit signal '" + s.name +
                    "' in non-interface module");
    return;
  }
  int64_t sigW = 1;
  if (s.hasExplicitWidth) {
    // @req NSX-A.2-017
    if (s.widthExpr) {
      auto ev = evalConstIntExpr(s.widthExpr.get(), 0);
      if (!ev) {
        diag_.error("E4010", "sema", s.widthLoc,
                    "signal width must be an elaboration-time integer");
        return;
      }
      sigW = *ev;
    } else {
      sigW = s.width;
    }
    if (sigW < 1 || sigW > 65535) {
      // @req NSX-1.3-003
      // @req NSX-A.2-018
      addReq("NSX-1.3-003");
      addReq("NSX-A.2-018");
      diag_.error("E4010", "sema", s.widthLoc,
                  "signal width must be at least 1");
      return;
    }
  } else {
    // @req NSX-1.3-004
    // @req NSX-A.2-016
    addReqOnce("NSX-1.3-004");
    addReqOnce("NSX-A.2-016");
  }
  if (syms_.count(s.name)) {
    // @req NSX-A.2-020
    addReq("NSX-1.2-013");
    addReq("NSX-A.2-020");
    diag_.error("E4020", "sema", s.loc,
                "duplicate declaration of '" + s.name + "'");
    return;
  }

  SymbolEntry entry;
  CorePort::Dir cdir = toCorePortDir(dir);
  entry.kind = toTopPortSymbolKind(dir);
  if (cdir == CorePort::Dir::Inout)
    entry.resolvedWire = s.name + "__resolved";
  entry.width = static_cast<unsigned>(sigW);
  entry.portGroupIdx = portGroupIdx;
  entry.loc = s.loc;
  entry.displayName = s.name;
  entry.declScopeId = 0;
  syms_[s.name] = entry;

  CorePort cp;
  cp.name = s.name;
  cp.dir = cdir;
  cp.width = entry.width;
  cp.loc = s.loc;
  out.ports.push_back(cp);
  if (cdir == CorePort::Dir::Output) {
    outputNames_.push_back(cp.name);
  } else if (cdir == CorePort::Dir::Inout) {
    topInoutNames_.push_back(cp.name);
    SymbolEntry rEntry;
    rEntry.kind = SymbolEntry::Kind::Wire;
    rEntry.width = entry.width;
    rEntry.loc = s.loc;
    rEntry.isInoutWire = true;
    rEntry.displayName = s.name;
    syms_[entry.resolvedWire] = rEntry;
    wireOrder_.push_back(entry.resolvedWire);
  }
}

void ModuleElaborator::registerTopImplicitPorts(CoreModule &out) {
  if (!decl_.isInterface) {
    // @req NSX-1.2-018
    // @req NSX-6.1-002
    addReq("NSX-1.2-016");
    addReq("NSX-1.2-018");
    addReq("NSX-6.1-002");
    // Compliance scenarios: decl-before-use & implicit clock/reset visibility
    // @req NSX-6.4-011
    // @req NSX-6.4-012
    // @req NSX-6.4-013
    // Compliance scenarios: implicit clk/rst read & interface suppression
    // @req NSX-6.4-014
    // @req NSX-6.4-015
    // @req NSX-6.4-016
    // Compliance scenarios: child clock division & reset propagation
    // @req NSX-6.4-017
    // @req NSX-6.4-018
    // @req NSX-6.4-019
    auto addImplicit = [&](const std::string &nm, const std::string &role) {
      SymbolEntry e;
      e.kind = SymbolEntry::Kind::Input;
      e.width = 1;
      e.loc = mod_.loc;
      e.isImplicit = true;
      e.role = role;
      e.displayName = nm;
      syms_[nm] = e;

      CorePort cp;
      cp.name = nm;
      cp.dir = CorePort::Dir::Input;
      cp.width = 1;
      cp.isImplicit = true;
      cp.role = role;
      cp.loc = mod_.loc;
      out.ports.push_back(cp);
    };
    addImplicit(config_.clockName, "clock");
    addImplicit(config_.resetName, "reset");
    scopes_[0].clockSignal = config_.clockName;
    scopes_[0].resetSignal = config_.resetName;
    scopes_[0].hasReset = true;
    return;
  }

  // @req NSX-1.2-019
  // @req NSX-1.2-020
  // @req NSX-1.2-021
  // @req NSX-6.1-004
  addReq("NSX-1.2-019");
  addReq("NSX-1.2-020");
  addReq("NSX-1.2-021");
  addReq("NSX-6.1-004");
  scopes_[0].clockSignal =
      syms_.count(config_.clockName) ? config_.clockName : "";
  scopes_[0].resetSignal =
      syms_.count(config_.resetName) ? config_.resetName : "";
  scopes_[0].hasReset = syms_.count(config_.resetName) > 0;
}

void ModuleElaborator::registerTopScopeAndPorts(CoreModule &out) {
  ScopeInfo topScope;
  topScope.id = 0;
  topScope.prefix = "";
  topScope.decl = &decl_;
  topScope.mod = &mod_;
  const auto &topEnv = envFor(&mod_);
  topScope.paramInts = topEnv.visibleTopParamInts;
  topScope.paramStrs = topEnv.visibleTopParamStrs;
  for (const auto &pr : decl_.params) {
    if (pr.isString) {
      topScope.paramStrs[pr.name] =
          pr.hasDefault ? std::optional<std::string>(pr.defaultStr)
                        : std::nullopt;
    } else {
      topScope.paramInts[pr.name] =
          evalDefaultParamInt(pr, topScope.paramInts);
    }
  }
  scopes_.push_back(topScope);

  // 1. Register ports from top declare
  addReq("NSX-A.2-017");
  if (!decl_.ports.empty()) {
    // @req NSX-1.2-001
    // @req NSX-1.3-001
    addReqOnce("NSX-1.2-001");
    addReqOnce("NSX-1.3-001");
  }
  for (size_t pIdx = 0; pIdx < decl_.ports.size(); ++pIdx) {
    const auto &p = decl_.ports[pIdx];
    for (const auto &s : p.signals)
      registerTopPortSignal(s, p.dir, pIdx, out);
  }

  // 1.5 Register control ports from top declare (func_in / func_out)
  registerControlPorts(decl_, 0, "", /*isChild=*/false, &out.ports);
  registerTopImplicitPorts(out);
}

void ModuleElaborator::validateControlPortParam(
    const ControlPortDeclAST &cp, size_t paramIdx, const std::string &prefix,
    bool isChild, bool isIn, std::vector<std::string> &paramFqs) {
  const auto &pn = cp.paramNames[paramIdx];
  const auto &ploc =
      (paramIdx < cp.paramLocs.size()) ? cp.paramLocs[paramIdx] : cp.loc;
  if (pn == "<invalid>")
    return;
  std::string pnFq = prefix + pn;
  auto it = syms_.find(pnFq);
  if (it == syms_.end()) {
    if (!isChild) {
      diag_.error("E4021", "sema", ploc,
                  "undeclared parameter signal '" + pn +
                      "' in control port '" + cp.name + "'");
    }
    paramFqs.push_back(pnFq);
    return;
  }

  bool ok = isIn ? isInputCapableCtrlPort(it->second, isChild)
                 : isOutputCapableCtrlPort(it->second, isChild);
  if (!ok && !isChild) {
    std::string msg = isIn ? ("'func_in' parameter '" + pn +
                              "' must be an 'input' or 'inout' port")
                           : ("'func_out' parameter '" + pn +
                              "' must be an 'output' or 'inout' port");
    diag_.error("E4012", "sema", ploc, msg);
  }
  if (it->second.kind == SymbolEntry::Kind::Inout || it->second.isInoutWire) {
    // @req NSX-1.3-024
    // @req NSX-1.3-025
    addReq(isIn ? "NSX-1.3-024" : "NSX-1.3-025");
  }
  paramFqs.push_back(pnFq);
}

std::string ModuleElaborator::resolveControlPortReturn(
    const ControlPortDeclAST &cp, const std::string &prefix, bool isChild,
    bool isIn) {
  if (cp.returnName.empty() || cp.returnName == "<invalid>")
    return "";
  // @req NSX-1.3-006
  // @req NSX-1.3-007
  // @req NSX-1.3-014
  // @req NSX-1.3-017
  addReq("NSX-1.3-006");
  addReq("NSX-1.3-007");
  std::string retFq = prefix + cp.returnName;
  auto it = syms_.find(retFq);
  if (it == syms_.end()) {
    if (!isChild)
      diag_.error("E4021", "sema", cp.returnLoc,
                  "undeclared return port '" + cp.returnName + "'");
    return retFq;
  }
  if (!isChild && it->second.portGroupIdx >= cp.portsCountBefore) {
    diag_.error("E4021", "sema", cp.returnLoc,
                "return port '" + cp.returnName +
                    "' must be declared before control port '" + cp.name +
                    "'");
    return retFq;
  }

  bool ok = isIn ? isOutputCapableCtrlPort(it->second, isChild)
                 : isInputCapableCtrlPort(it->second, isChild);
  if (!ok) {
    addReq(isIn ? "NSX-1.3-014" : "NSX-1.3-017");
    if (!isChild) {
      std::string msg = isIn ? ("'func_in' return port '" + cp.returnName +
                                "' must be an 'output' or 'inout' port")
                             : ("'func_out' return port '" + cp.returnName +
                                "' must be an 'input' or 'inout' port");
      diag_.error("E4012", "sema", cp.returnLoc, msg);
    }
  }
  if (it->second.kind == SymbolEntry::Kind::Inout || it->second.isInoutWire)
    addReq(isIn ? "NSX-1.3-024" : "NSX-1.3-025");
  return retFq;
}

void ModuleElaborator::registerSingleControlPort(
    const DeclareAST &decl, const ControlPortDeclAST &cp, unsigned scopeId,
    const std::string &prefix, bool isChild,
    std::vector<CorePort> *topOutPorts) {
  if (cp.name == "<invalid>")
    return;
  std::string cpFq = prefix + cp.name;
  if (!decl.isInterface && !isChild &&
      (cp.name == config_.clockName || cp.name == config_.resetName)) {
    addReq("NSX-A.2-005");
    diag_.error("E4020", "sema", cp.loc,
                "cannot declare implicit signal '" + cp.name + "'");
    return;
  }
  if (syms_.count(cpFq)) {
    // @req NSX-1.2-013
    addReq("NSX-1.2-013");
    diag_.error("E4020", "sema", cp.loc,
                "duplicate declaration of control port '" + cp.name + "'");
    return;
  }
  bool isIn = (cp.kind == ControlPortDeclAST::Kind::FuncIn);
  // @req NSX-1.3-005
  // @req NSX-1.3-013
  // @req NSX-1.3-016
  addReq(isIn ? "NSX-1.3-013" : "NSX-1.3-016");
  addReq("NSX-1.3-005");
  std::vector<std::string> paramFqs;
  for (size_t k = 0; k < cp.paramNames.size(); ++k)
    validateControlPortParam(cp, k, prefix, isChild, isIn, paramFqs);

  std::string retFq = resolveControlPortReturn(cp, prefix, isChild, isIn);

  SymbolEntry entry;
  entry.kind = isIn ? SymbolEntry::Kind::FuncIn : SymbolEntry::Kind::FuncOut;
  entry.width = 1;
  entry.loc = cp.loc;
  entry.displayName = cp.name;
  entry.isChildControl = isChild;
  entry.declScopeId = scopeId;
  entry.funcParams = std::move(paramFqs);
  entry.funcReturn = retFq;
  syms_[cpFq] = entry;
  controlPortOrder_.push_back(cpFq);

  if (isChild) {
    wireOrder_.push_back(cpFq);
  } else if (topOutPorts) {
    CorePort outCp;
    outCp.name = cp.name;
    outCp.dir = isIn ? CorePort::Dir::Input : CorePort::Dir::Output;
    outCp.width = 1;
    outCp.loc = cp.loc;
    outCp.reqIds = {"NSX-1.3-010", "NSX-4.1-001"};
    topOutPorts->push_back(std::move(outCp));
    if (!isIn)
      outputNames_.push_back(cpFq);
  }
}

void ModuleElaborator::registerControlPorts(
    const DeclareAST &decl, unsigned scopeId, const std::string &prefix,
    bool isChild, std::vector<CorePort> *topOutPorts) {
  for (const auto &cp : decl.controlPorts)
    registerSingleControlPort(decl, cp, scopeId, prefix, isChild, topOutPorts);
}

void ModuleElaborator::elaborateModuleBody(const ModuleAST &m, unsigned scopeId,
                                           bool reportParseDeclOrder) {
  int prevFsm = currentFsmId_;
  FsmOwner prevOwner = currentRegionOwner_;
  currentFsmId_ = -1;
  currentRegionOwner_ = FsmOwner::Module;

  for (const auto &d : m.decls)
    registerDeclItem(d, scopeId);

  std::vector<CondTerm> condStack;
  GuardPathKey pathKey;
  bool seenStmtInModule = false;
  for (const auto &st : m.stmts) {
    if (st->kind == StmtAST::Kind::Decl) {
      if (reportParseDeclOrder && seenStmtInModule && !diag_.hasError) {
        addReq("EBNF-002");
        diag_.error(
            "E2001", "parse", st->loc,
            "internal declaration must appear before statements in module");
      }
      registerDeclItem(st->declItem, scopeId);
    } else {
      if (!seenStmtInModule && currentFsmId_ >= 0)
        finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
      seenStmtInModule = true;
      collectStmt(st.get(), {scopeId, condStack, pathKey,
                             /*isDeadBranch=*/false, /*allowFunc=*/true});
    }
  }
  if (!seenStmtInModule && currentFsmId_ >= 0)
    finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);

  currentFsmId_ = prevFsm;
  currentRegionOwner_ = prevOwner;
}

void ModuleElaborator::applySingleChildParamOverride(
    const ChildParamEvalCtx &ctx, size_t idx, std::set<std::string> &seenP,
    ScopeInfo &cs, std::vector<CoreExternParam> &extParams) {
  const SubmodArgAST &arg = ctx.paramArgs[idx];
  const ParamDeclAST *targetP = nullptr;
  if (ctx.isNamed) {
    targetP = findDeclParam(ctx.cDecl, arg.paramName);
    if (!targetP) {
      diag_.error("E4021", "sema", arg.loc,
                  "unknown parameter '" + arg.paramName + "' for module '" +
                      ctx.cDecl.name + "'");
      return;
    }
    if (!seenP.insert(arg.paramName).second) {
      diag_.error("E4020", "sema", arg.loc,
                  "duplicate parameter override '" + arg.paramName + "'");
      return;
    }
  } else {
    if (idx >= ctx.cDecl.params.size()) {
      diag_.error("E4014", "sema", arg.loc,
                  "too many positional parameter arguments for '" +
                      ctx.cDecl.name + "'");
      return;
    }
    targetP = &ctx.cDecl.params[idx];
  }
  if (targetP->isString != arg.isString) {
    // @req NSX-1.5-010
    addReq("NSX-1.5-010");
    diag_.error("E4012", "sema", arg.loc,
                "parameter type mismatch for '" + targetP->name + "'");
    return;
  }
  // @req NSX-1.5-011
  if (ctx.cDecl.isInterface)
    addReqOnce("NSX-1.5-011");
  CoreExternParam cep;
  cep.name = targetP->name;
  cep.isString = arg.isString;
  if (arg.isString) {
    addReqOnce("NSX-1.5-010");
    cep.strVal = arg.strVal;
    cs.paramStrs[targetP->name] = arg.strVal;
  } else {
    auto iv = evalConstIntExpr(arg.intExpr.get(), ctx.parentScopeId);
    if (!iv) {
      diag_.error("E4010", "sema", arg.loc,
                  "parameter override '" + targetP->name +
                      "' must be a constant integer");
      return;
    }
    cep.intVal = static_cast<int32_t>(*iv);
    cs.paramInts[targetP->name] = static_cast<int32_t>(*iv);
  }
  extParams.push_back(std::move(cep));
}

void ModuleElaborator::applyChildParamOverrides(
    const DeclareAST &cDecl, unsigned parentScopeId,
    const std::vector<SubmodArgAST> &paramArgs, ScopeInfo &cs,
    std::vector<CoreExternParam> &extParams) {
  if (paramArgs.empty())
    return;
  addReq("NSX-1.5-011");
  addReq("NSX-1.5-012");
  ChildParamEvalCtx evalCtx{cDecl, paramArgs, parentScopeId,
                            !paramArgs[0].paramName.empty()};
  std::set<std::string> seenP;
  for (size_t idx = 0; idx < paramArgs.size(); ++idx) {
    applySingleChildParamOverride(evalCtx, idx, seenP, cs, extParams);
  }
}

unsigned ModuleElaborator::evalChildPortWidth(const SignalDeclAST &s,
                                              unsigned childScopeId) {
  if (!s.hasExplicitWidth)
    return 1;
  int64_t w = 1;
  if (s.widthExpr) {
    auto ev = evalConstIntExpr(s.widthExpr.get(), childScopeId);
    if (!ev) {
      diag_.error("E4010", "sema", s.widthLoc,
                  "child port width must be constant");
      return 1;
    }
    w = *ev;
  } else {
    w = s.width;
  }
  if (w < 1) {
    diag_.error("E4010", "sema", s.widthLoc,
                "child port width must be at least 1");
    return 1;
  }
  return static_cast<unsigned>(w);
}

void ModuleElaborator::registerChildDataPorts(
    const ChildElabCtx &ctx, bool &childHasClkPort, bool &childHasRstPort,
    std::vector<CorePort> &extPorts) {
  const std::string &prefix = scopes_[ctx.childScopeId].prefix;
  for (const auto &p : ctx.cDecl.ports) {
    for (const auto &s : p.signals) {
      if (s.name == "<invalid>")
        continue;
      unsigned w = evalChildPortWidth(s, ctx.childScopeId);
      std::string fq = prefix + s.name;
      SymbolEntry entry;
      entry.kind = SymbolEntry::Kind::Wire;
      entry.width = w;
      entry.loc = s.loc;
      entry.displayName = ctx.instPrefix + "." + s.name;
      entry.declScopeId = ctx.childScopeId;
      if (p.dir == PortDeclAST::Dir::Input) {
        entry.role = "child_input";
      } else if (p.dir == PortDeclAST::Dir::Output) {
        entry.role = "child_output";
        if (!ctx.cMod)
          entry.isExtOutput = true;
      } else {
        entry.role = "child_inout";
        entry.isInoutWire = true;
      }
      syms_[fq] = entry;
      wireOrder_.push_back(fq);

      if (s.name == config_.clockName)
        childHasClkPort = true;
      if (s.name == config_.resetName)
        childHasRstPort = true;

      if (!ctx.cMod) {
        CorePort cp;
        cp.name = s.name;
        cp.width = entry.width;
        cp.dir = toCorePortDir(p.dir);
        cp.loc = s.loc;
        extPorts.push_back(cp);
      }
    }
  }
}

void ModuleElaborator::emitChildBodyOrExtern(
    const ChildElabCtx &ctx, std::vector<CoreExternParam> &extParams,
    std::vector<CorePort> &extPorts) {
  if (ctx.cMod) {
    // @req NSX-1.5-004
    // @req NSX-1.5-006
    // @req NSX-1.5-007
    addReqOnce("NSX-1.5-004");
    addReqOnce("NSX-1.5-006");
    addReqOnce("NSX-1.5-007");
    if (activeModules_.count(ctx.cDecl.name)) {
      diag_.error("E4012", "sema", ctx.instLoc,
                  "recursive instantiation of module '" + ctx.cDecl.name + "'");
      return;
    }
    activeModules_.insert(ctx.cDecl.name);
    elaborateModuleBody(*ctx.cMod, ctx.childScopeId,
                        /*reportParseDeclOrder=*/false);
    activeModules_.erase(ctx.cDecl.name);
    return;
  }

  // @req NSX-1.2-007
  // @req NSX-1.5-008
  addReq("NSX-1.2-007");
  addReq("NSX-1.5-008");
  if (!ctx.cDecl.isInterface) {
    auto addExternImplicitPort = [&](const std::string &portName,
                                     const std::string &parentSig) {
      if (parentSig.empty())
        return;
      for (const auto &ep : extPorts) {
        if (ep.name == portName)
          return;
      }
      CorePort ip;
      ip.name = portName;
      ip.dir = CorePort::Dir::Input;
      ip.width = 1;
      extPorts.push_back(ip);
      std::string fq = scopes_[ctx.childScopeId].prefix + portName;
      if (config_.compatMode == CompatMode::Nsl) {
        SymbolEntry entry;
        entry.kind = SymbolEntry::Kind::Wire;
        entry.width = 1;
        entry.role = "child_input";
        entry.displayName = portName;
        entry.declScopeId = ctx.childScopeId;
        syms_[fq] = entry;
        wireOrder_.push_back(fq);
      }
      combWrites_[fq];
    };
    addExternImplicitPort(config_.clockName,
                          scopes_[ctx.parentScopeId].clockSignal);
    if (config_.compatMode == CompatMode::Nsl) {
      addExternImplicitPort(config_.resetName,
                            scopes_[ctx.parentScopeId].resetSignal);
    }
  }
  CoreExternInstance ei;
  ei.moduleName = ctx.cDecl.name;
  ei.instName = ctx.instPrefix;
  ei.isInterface = ctx.cDecl.isInterface;
  ei.params = std::move(extParams);
  ei.ports = std::move(extPorts);
  ei.loc = ctx.instLoc;
  externInstances_.push_back(std::move(ei));
}

void ModuleElaborator::flattenChildInstance(
    const DeclareAST *cDecl, const ModuleAST *cMod,
    const std::string &instPrefix, unsigned parentScopeId,
    const std::vector<SubmodArgAST> &paramArgs, const SourceLoc &instLoc) {
  // @req NSX-1.5-001
  // @req NSX-1.5-002
  // @req NSX-1.5-003
  addReqOnce("NSX-1.5-001");
  addReqOnce("NSX-1.5-002");
  addReqOnce("NSX-1.5-003");
  ScopeInfo cs;
  cs.id = static_cast<unsigned>(scopes_.size());
  cs.prefix = instPrefix + "__";
  cs.decl = cDecl;
  cs.mod = cMod;
  const auto &cEnv = envFor(cMod ? cMod : scopes_[parentScopeId].mod);
  cs.paramInts = cEnv.visibleTopParamInts;
  cs.paramStrs = cEnv.visibleTopParamStrs;

  // Bind defaults from child declare params
  for (const auto &pr : cDecl->params) {
    if (pr.isString) {
      cs.paramStrs[pr.name] =
          pr.hasDefault ? std::optional<std::string>(pr.defaultStr)
                        : std::nullopt;
    } else {
      // @req NSX-1.5-009
      addReqOnce("NSX-1.5-009");
      cs.paramInts[pr.name] = evalDefaultParamInt(pr, cs.paramInts);
    }
  }

  // Check parameter overrides
  std::vector<CoreExternParam> extParams;
  applyChildParamOverrides(*cDecl, parentScopeId, paramArgs, cs, extParams);

  unsigned childScopeId = cs.id;
  scopes_.push_back(cs);
  ChildElabCtx childCtx{*cDecl,        cMod,         instPrefix,
                        parentScopeId, childScopeId, instLoc};

  std::vector<CorePort> extPorts;
  bool childHasClkPort = false;
  bool childHasRstPort = false;
  registerChildDataPorts(childCtx, childHasClkPort, childHasRstPort, extPorts);

  if (cDecl->isInterface) {
    // @req NSX-1.2-006
    // @req NSX-6.1-005
    // @req NSX-6.1-016
    addReq("NSX-1.2-006");
    addReq("NSX-6.1-005");
    addReq("NSX-6.1-016");
    scopes_[childScopeId].clockSignal =
        childHasClkPort ? (cs.prefix + config_.clockName) : "";
    scopes_[childScopeId].resetSignal =
        childHasRstPort ? (cs.prefix + config_.resetName) : "";
    scopes_[childScopeId].hasReset = childHasRstPort;
  } else {
    // @req NSX-1.2-017
    // @req NSX-6.1-006
    addReq("NSX-1.2-017");
    addReq("NSX-6.1-006");
    scopes_[childScopeId].clockSignal = scopes_[parentScopeId].clockSignal;
    scopes_[childScopeId].resetSignal = scopes_[parentScopeId].resetSignal;
    scopes_[childScopeId].hasReset = scopes_[parentScopeId].hasReset;
  }

  registerControlPorts(*cDecl, childScopeId, cs.prefix, /*isChild=*/true,
                       nullptr);
  emitChildBodyOrExtern(childCtx, extParams, extPorts);
}

bool ModuleElaborator::isImplicitSignalCollision(
    unsigned scopeId, const std::string &name) const {
  return !scopes_[scopeId].decl->isInterface &&
         (name == config_.clockName || name == config_.resetName);
}

void ModuleElaborator::registerWireDecl(const DeclItemAST &d,
                                        unsigned scopeId) {
  for (const auto &w : d.wires) {
    if (w.name == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, w.name);
    if (isImplicitSignalCollision(scopeId, w.name)) {
      addReq("NSX-A.2-005");
      diag_.error("E4020", "sema", w.loc,
                  "cannot redeclare implicit signal '" + w.name + "'");
      continue;
    }
    int64_t ww = w.width;
    if (w.hasExplicitWidth && w.widthExpr) {
      auto ev = evalConstIntExpr(w.widthExpr.get(), scopeId);
      if (!ev) {
        diag_.error("E4010", "sema", w.widthLoc,
                    "wire width must be constant");
        continue;
      }
      ww = *ev;
    }
    if (w.hasExplicitWidth && (ww < 1 || ww > 65535)) {
      addReq("NSX-A.2-018");
      diag_.error("E4010", "sema", w.widthLoc,
                  "wire width must be at least 1");
      continue;
    }
    if (syms_.count(fq)) {
      addReq("NSX-A.2-016");
      addReq("NSX-A.2-020");
      diag_.error("E4020", "sema", w.loc,
                  "duplicate declaration of '" + w.name + "'");
      continue;
    }
    // @req NSX-1.4-001
    // @req NSX-1.4-024
    addReqOnce("NSX-1.4-001");
    addReqOnce("NSX-1.4-024");
    SymbolEntry entry;
    entry.kind = SymbolEntry::Kind::Wire;
    entry.width = static_cast<unsigned>(ww);
    entry.loc = w.loc;
    entry.displayName = w.name;
    entry.declScopeId = scopeId;
    syms_[fq] = entry;
    wireOrder_.push_back(fq);
  }
}

void ModuleElaborator::populateMemInitializers(const MemDeclAST &m,
                                               unsigned scopeId, unsigned depth,
                                               unsigned wordW,
                                               SymbolEntry &entry) {
  // @req NSX-1.4-017
  // @req NSX-1.4-018
  // @req NSX-1.4-019
  addReq("NSX-1.4-017");
  addReq("NSX-1.4-018");
  addReq("NSX-1.4-019");
  if (m.initVals.size() > depth) {
    diag_.error("E4010", "sema", m.initLoc,
                "too many initializers for memory '" + m.name + "'");
    return;
  }
  entry.memInitHex.assign(depth, "0");
  entry.memInitZMaskHex.assign(depth, "0");
  entry.memInitHasZ.assign(depth, false);
  for (size_t k = 0; k < m.initVals.size(); ++k) {
    const ExprAST *iv = m.initVals[k].get();
    if (iv && iv->kind == ExprAST::Kind::BitsLit) {
      llvm::APInt v(std::max(iv->bitWidth, wordW), iv->hexVal, 16);
      llvm::APInt z(std::max(iv->bitWidth, wordW), iv->zMaskHex, 16);
      v = v.zextOrTrunc(wordW);
      z = z.zextOrTrunc(wordW);
      llvm::SmallString<64> hv;
      llvm::SmallString<64> hz;
      v.toString(hv, 16, false);
      z.toString(hz, 16, false);
      entry.memInitHex[k] = std::string(hv);
      entry.memInitZMaskHex[k] = std::string(hz);
      entry.memInitHasZ[k] = iv->hasZ && !z.isZero();
    } else {
      // @req NSX-2.2-006
      addReqOnce("NSX-2.2-006");
      auto cInfo = analyzeExpr(iv, /*inConcat=*/false, scopeId);
      if (cInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
        diag_.error("E4010", "sema", m.initLoc,
                    "memory initializer value must be constant");
        break;
      }
      llvm::APInt v = cInfo.intVal.zextOrTrunc(wordW);
      llvm::SmallString<64> hv;
      v.toString(hv, 16, false);
      entry.memInitHex[k] = std::string(hv);
    }
  }
}

void ModuleElaborator::registerMemDecl(const DeclItemAST &d, unsigned scopeId) {
  // @req NSX-1.4-007
  // @req NSX-1.4-008
  addReq("NSX-1.4-007");
  for (const auto &m : d.mems) {
    if (m.name == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, m.name);
    if (isImplicitSignalCollision(scopeId, m.name)) {
      addReq("NSX-A.2-005");
      diag_.error("E4020", "sema", m.loc,
                  "cannot redeclare implicit signal '" + m.name + "'");
      continue;
    }
    if (syms_.count(fq)) {
      addReq("NSX-1.2-013");
      diag_.error("E4020", "sema", m.loc,
                  "duplicate declaration of memory '" + m.name + "'");
      continue;
    }
    auto dVal = evalConstIntExpr(m.depthExpr.get(), scopeId);
    if (!dVal || *dVal < 1 || *dVal > 65536) {
      diag_.error("E4010", "sema", m.depthLoc,
                  "memory depth must be a positive elaboration-time integer");
      continue;
    }
    auto depth = static_cast<unsigned>(*dVal);
    unsigned wordW = 1;
    if (m.widthExpr) {
      auto wVal = evalConstIntExpr(m.widthExpr.get(), scopeId);
      if (!wVal || *wVal < 1 || *wVal > 65535) {
        diag_.error(
            "E4010", "sema", m.widthLoc,
            "memory word width must be a positive elaboration-time integer");
        continue;
      }
      wordW = static_cast<unsigned>(*wVal);
    } else {
      addReq("NSX-1.4-008");
    }
    SymbolEntry entry;
    entry.kind = SymbolEntry::Kind::Mem;
    entry.width = wordW;
    entry.memDepth = depth;
    entry.loc = m.loc;
    entry.displayName = m.name;
    entry.declScopeId = scopeId;
    entry.clockSignal = scopes_[scopeId].clockSignal;
    entry.resetSignal = scopes_[scopeId].resetSignal;
    entry.hasReset = scopes_[scopeId].hasReset;
    entry.regHasInit = m.hasInit;
    if (m.hasInit)
      populateMemInitializers(m, scopeId, depth, wordW, entry);
    syms_[fq] = std::move(entry);
    memOrder_.push_back(fq);
  }
}

std::vector<std::string>
ModuleElaborator::collectProcFormalRegs(const ControlPortDeclAST &pr,
                                        unsigned scopeId) {
  std::vector<std::string> formalRegs;
  for (size_t k = 0; k < pr.paramNames.size(); ++k) {
    const auto &pn = pr.paramNames[k];
    const auto &ploc = (k < pr.paramLocs.size()) ? pr.paramLocs[k] : pr.loc;
    if (pn == "<invalid>")
      continue;
    std::string pnFq = qualify(scopeId, pn);
    auto it = syms_.find(pnFq);
    if (it == syms_.end()) {
      diag_.error("E4021", "sema", ploc,
                  "undeclared formal parameter '" + pn + "' in 'proc_name " +
                      pr.name + "'");
    } else {
      bool isValidScalarReg = (it->second.kind == SymbolEntry::Kind::Reg);
      bool isValidStructReg =
          (it->second.kind == SymbolEntry::Kind::StructVar &&
           it->second.structIsReg && it->second.structArrayLen == 0);
      if (!isValidScalarReg && !isValidStructReg) {
        // @req NSX-1.4-012
        // @req NSX-5.3-027
        addReq("NSX-1.4-012");
        addReq("NSX-5.3-027");
        diag_.error("E4012", "sema", ploc,
                    "'proc_name' formal parameter '" + pn +
                        "' must be a register in the same module");
      } else {
        addReqOnce("NSX-1.4-012");
      }
    }
    formalRegs.push_back(pnFq);
  }
  return formalRegs;
}

void ModuleElaborator::registerProcNameDecl(const DeclItemAST &d,
                                            unsigned scopeId) {
  // @req NSX-1.2-009
  // @req NSX-1.4-011
  // @req NSX-4.2-001
  // @req NSX-4.2-002
  addReq("NSX-1.2-009");
  addReq("NSX-1.4-011");
  addReq("NSX-4.2-001");
  addReq("NSX-4.2-002");
  for (const auto &pr : d.procDecls) {
    if (pr.name == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, pr.name);
    if (isImplicitSignalCollision(scopeId, pr.name)) {
      addReq("NSX-A.2-005");
      diag_.error("E4020", "sema", pr.loc,
                  "cannot redeclare implicit signal '" + pr.name + "'");
      continue;
    }
    if (syms_.count(fq)) {
      addReq("NSX-1.2-013");
      diag_.error("E4020", "sema", pr.loc,
                  "duplicate declaration of procedure '" + pr.name + "'");
      continue;
    }
    std::vector<std::string> formalRegs = collectProcFormalRegs(pr, scopeId);
    std::string actReg = allocCtrlReg("__proc_" + pr.name + "_active", pr.loc,
                                      scopeId, {1, "0", true});
    std::string startW =
        allocCtrlWire("__proc_" + pr.name + "_start", pr.loc, scopeId, 1);
    std::string finishW =
        allocCtrlWire("__proc_" + pr.name + "_finish", pr.loc, scopeId, 1);
    SymbolEntry entry;
    entry.kind = SymbolEntry::Kind::ProcName;
    entry.width = 1;
    entry.loc = pr.loc;
    entry.displayName = pr.name;
    entry.declScopeId = scopeId;
    entry.procActiveRegFq = actReg;
    entry.procStartWireFq = startW;
    entry.procFinishWireFq = finishW;
    entry.procFormalRegs = std::move(formalRegs);
    syms_[fq] = std::move(entry);

    ProcRuntimeInfo pri;
    pri.fq = fq;
    pri.scopeId = scopeId;
    pri.loc = pr.loc;
    pri.activeRegFq = actReg;
    pri.startWireFq = startW;
    pri.finishWireFq = finishW;
    procs_[fq] = std::move(pri);
    procOrder_.push_back(fq);
  }
}

void ModuleElaborator::registerStateNameDecl(const DeclItemAST &d,
                                             unsigned scopeId) {
  // @req NSX-1.2-011
  // @req NSX-1.4-013
  // @req NSX-4.3-001
  // @req NSX-4.3-003
  addReq("NSX-1.2-011");
  addReq("NSX-1.4-013");
  addReq("NSX-4.3-001");
  addReq("NSX-4.3-003");
  SourceLoc firstLoc = d.nameDecls.empty() ? mod_.loc : d.nameDecls[0].loc;
  currentFsmId_ =
      ensureRegionFsm(currentFsmId_, scopeId, currentRegionOwner_, firstLoc);
  auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
  for (const auto &sd : d.nameDecls) {
    if (sd.name == "<invalid>")
      continue;
    if (syms_.count(qualify(scopeId, sd.name))) {
      diag_.error("E4020", "sema", sd.loc,
                  "state name '" + sd.name +
                      "' conflicts with declared signal");
      continue;
    }
    if (fsm.stateIndex.count(sd.name)) {
      diag_.error("E4020", "sema", sd.loc,
                  "duplicate state name '" + sd.name + "' in FSM");
      continue;
    }
    auto idx = static_cast<unsigned>(fsm.stateNames.size());
    fsm.stateNames.push_back(sd.name);
    fsm.stateIndex[sd.name] = idx;
  }
}

void ModuleElaborator::registerFirstStateDecl(const DeclItemAST &d,
                                              unsigned scopeId) {
  // @req NSX-1.4-014
  // @req NSX-4.3-012
  addReq("NSX-1.4-014");
  addReq("NSX-4.3-012");
  if (d.nameDecls.empty() || d.nameDecls[0].name == "<invalid>")
    return;
  currentFsmId_ = ensureRegionFsm(currentFsmId_, scopeId, currentRegionOwner_,
                                  d.nameDecls[0].loc);
  auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
  if (fsm.hasFirstState) {
    diag_.error("E4020", "sema", d.nameDecls[0].loc,
                "duplicate 'first_state' in FSM");
  } else {
    fsm.hasFirstState = true;
    fsm.firstStateName = d.nameDecls[0].name;
    fsm.firstStateLoc = d.nameDecls[0].loc;
  }
}

void ModuleElaborator::registerLabelNameDecl(const DeclItemAST &d) {
  // @req NSX-3.3-019
  addReq("NSX-3.3-019");
  if (!activeSeqCtx_) {
    // @req NSX-5.3-026
    addReq("NSX-5.3-026");
    SourceLoc lloc = d.nameDecls.empty() ? mod_.loc : d.nameDecls[0].loc;
    diag_.error("E4012", "sema", lloc,
                "'label_name' is only permitted inside a 'seq' block");
    return;
  }
  for (const auto &ld : d.nameDecls) {
    if (ld.name == "<invalid>")
      continue;
    if (activeSeqCtx_->labelDeclLocs.count(ld.name)) {
      diag_.error("E4020", "sema", ld.loc,
                  "duplicate label_name '" + ld.name + "' in 'seq'");
      continue;
    }
    activeSeqCtx_->declaredLabels.push_back(ld.name);
    activeSeqCtx_->labelDeclLocs[ld.name] = ld.loc;
  }
}

void ModuleElaborator::registerIntegerDecl(const DeclItemAST &d,
                                           unsigned scopeId) {
  // @req NSX-1.4-015
  // @req NSX-5.1-003
  // @req NSX-5.1-004
  // @req NSX-5.1-005
  addReqOnce("NSX-1.4-015");
  addReqOnce("NSX-5.1-003");
  addReqOnce("NSX-5.1-004");
  addReqOnce("NSX-5.1-005");
  for (const auto &idDecl : d.nameDecls) {
    if (idDecl.name == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, idDecl.name);
    if (syms_.count(fq)) {
      addReq("NSX-1.2-013");
      diag_.error("E4020", "sema", idDecl.loc,
                  "duplicate declaration of integer '" + idDecl.name + "'");
      continue;
    }
    SymbolEntry entry;
    entry.kind = SymbolEntry::Kind::Integer;
    entry.width = 32;
    entry.loc = idDecl.loc;
    entry.displayName = idDecl.name;
    entry.declScopeId = scopeId;
    entry.intHasVal = false;
    entry.intVal = 0;
    syms_[fq] = std::move(entry);
    ++elabEpoch_;
  }
}

void ModuleElaborator::registerVariableDecl(const DeclItemAST &d,
                                            unsigned scopeId) {
  // @req NSX-1.4-016
  // @req NSX-5.1-011
  // @req NSX-5.1-012
  // @req NSX-5.1-013
  addReqOnce("NSX-1.4-016");
  addReq("NSX-5.1-011");
  addReq("NSX-5.1-012");
  addReq("NSX-5.1-013");
  for (const auto &v : d.wires) {
    if (v.name == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, v.name);
    if (syms_.count(fq)) {
      diag_.error("E4020", "sema", v.loc,
                  "duplicate declaration of variable '" + v.name + "'");
      continue;
    }
    int64_t vw = v.width;
    if (v.hasExplicitWidth && v.widthExpr) {
      auto ev = evalConstIntExpr(v.widthExpr.get(), scopeId);
      if (!ev) {
        diag_.error("E4010", "sema", v.widthLoc,
                    "variable width must be an elaboration-time integer");
        continue;
      }
      vw = *ev;
    }
    if (v.hasExplicitWidth && (vw < 1 || vw > 65535)) {
      diag_.error("E4010", "sema", v.widthLoc,
                  "variable width must be at least 1");
      continue;
    }
    SymbolEntry entry;
    entry.kind = SymbolEntry::Kind::Variable;
    entry.width = static_cast<unsigned>(vw);
    entry.loc = v.loc;
    entry.displayName = v.name;
    entry.declScopeId = scopeId;
    entry.varBinding = makeConst(entry.width, llvm::APInt(256, 0), v.loc);
    entry.varDeclCondDepth = currentCondDepth_;
    syms_[fq] = std::move(entry);
    ++elabEpoch_;
  }
}

void ModuleElaborator::registerSingleFuncSelf(const ControlPortDeclAST &fs,
                                              unsigned scopeId) {
  if (fs.name == "<invalid>")
    return;
  std::string fq = qualify(scopeId, fs.name);
  if (isImplicitSignalCollision(scopeId, fs.name)) {
    addReq("NSX-A.2-005");
    diag_.error("E4020", "sema", fs.loc,
                "cannot redeclare implicit signal '" + fs.name + "'");
    return;
  }
  if (syms_.count(fq)) {
    addReq("NSX-1.2-013");
    diag_.error("E4020", "sema", fs.loc,
                "duplicate declaration of '" + fs.name + "'");
    return;
  }
  std::vector<std::string> paramFqs;
  for (size_t k = 0; k < fs.paramNames.size(); ++k) {
    const auto &pn = fs.paramNames[k];
    std::string pnFq = qualify(scopeId, pn);
    const auto &ploc = (k < fs.paramLocs.size()) ? fs.paramLocs[k] : fs.loc;
    auto it = syms_.find(pnFq);
    if (it == syms_.end()) {
      diag_.error("E4021", "sema", ploc,
                  "undeclared wire parameter '" + pn + "' in func_self '" +
                      fs.name + "'");
    } else if (it->second.kind != SymbolEntry::Kind::Wire ||
               !it->second.role.empty()) {
      diag_.error("E4012", "sema", ploc,
                  "'func_self' parameter '" + pn + "' must be a 'wire'");
    }
    paramFqs.push_back(pnFq);
  }
  std::string retFq;
  if (!fs.returnName.empty() && fs.returnName != "<invalid>") {
    retFq = qualify(scopeId, fs.returnName);
    auto it = syms_.find(retFq);
    if (it == syms_.end()) {
      diag_.error("E4021", "sema", fs.returnLoc,
                  "undeclared wire return signal '" + fs.returnName + "'");
    } else if (it->second.kind != SymbolEntry::Kind::Wire ||
               !it->second.role.empty()) {
      diag_.error("E4012", "sema", fs.returnLoc,
                  "'func_self' return signal '" + fs.returnName +
                      "' must be a 'wire'");
    }
  }
  SymbolEntry entry;
  entry.kind = SymbolEntry::Kind::FuncSelf;
  entry.width = 1;
  entry.loc = fs.loc;
  entry.displayName = fs.name;
  entry.declScopeId = scopeId;
  // @req NSX-1.3-018
  // @req NSX-1.3-019
  entry.funcParams = std::move(paramFqs);
  entry.funcReturn = retFq;
  syms_[fq] = entry;
  wireOrder_.push_back(fq);
  controlPortOrder_.push_back(fq);
}

void ModuleElaborator::registerFuncSelfDecl(const DeclItemAST &d,
                                            unsigned scopeId) {
  addReq("NSX-1.3-018");
  addReq("NSX-1.3-019");
  for (const auto &fs : d.funcSelfs)
    registerSingleFuncSelf(fs, scopeId);
}

void ModuleElaborator::evalStructVarInit(const StructVarElabCtx &ctx,
                                         StructInitResult &init) {
  if (!ctx.item.hasMemberInitList) {
    evalInitValue({ctx.item.initExpr.get(), ctx.layout.totalWidth, ctx.scopeId,
                   ctx.item.initLoc,
                   "struct register initializer must be constant"},
                  init.val, init.zMask, init.hasZ);
    return;
  }
  // @req NSX-1.5-024
  // @req NSX-1.5-025
  addReq("NSX-1.5-024");
  if (ctx.item.initVals.size() != ctx.layout.members.size()) {
    addReq("NSX-1.5-025");
    diag_.error("E4010", "sema", ctx.item.initLoc,
                "struct initializer element count does not match struct '" +
                    ctx.sv.structName + "'");
    return;
  }
  for (size_t mi = 0; mi < ctx.layout.members.size(); ++mi) {
    const auto &ml = ctx.layout.members[mi];
    llvm::APInt mv;
    llvm::APInt mz;
    bool mhz = false;
    const SourceLoc &mloc =
        ctx.item.initVals[mi] ? ctx.item.initVals[mi]->loc : ctx.item.initLoc;
    if (evalInitValue({ctx.item.initVals[mi].get(), ml.width, ctx.scopeId, mloc,
                       "struct member initializer must be constant"},
                      mv, mz, mhz)) {
      init.val.insertBits(mv, ml.lsb);
      init.zMask.insertBits(mz, ml.lsb);
      if (mhz)
        init.hasZ = true;
    }
  }
}

void ModuleElaborator::registerStructVarMembers(const StructVarElabCtx &ctx,
                                                const StructInitResult &init) {
  SymbolEntry::Kind elemKind =
      ctx.sv.isReg ? SymbolEntry::Kind::Reg : SymbolEntry::Kind::Wire;
  for (unsigned elem = 0; elem < ctx.arrCount; ++elem) {
    std::string elemPrefix = ctx.fq;
    std::string elemDisplay = ctx.item.name;
    if (ctx.isArr) {
      elemPrefix = ctx.fq + "__" + std::to_string(elem);
      elemDisplay = ctx.item.name + "[" + std::to_string(elem) + "]";
    }
    for (const auto &ml : ctx.layout.members) {
      std::string memFq = elemPrefix + "__m__" + ml.name;
      SymbolEntry me;
      me.kind = elemKind;
      me.width = ml.width;
      me.loc = ctx.item.loc;
      me.displayName = elemDisplay + "." + ml.name;
      me.declScopeId = ctx.scopeId;
      if (ctx.sv.isReg) {
        me.clockSignal = scopes_[ctx.scopeId].clockSignal;
        me.resetSignal = scopes_[ctx.scopeId].resetSignal;
        me.hasReset = scopes_[ctx.scopeId].hasReset;
        me.regHasInit = ctx.item.hasInit;
        if (ctx.item.hasInit) {
          llvm::APInt mv = init.val.extractBits(ml.width, ml.lsb);
          llvm::APInt mz = init.zMask.extractBits(ml.width, ml.lsb);
          llvm::SmallString<64> h;
          llvm::SmallString<64> zh;
          mv.toString(h, 16, false);
          mz.toString(zh, 16, false);
          me.initHex = std::string(h);
          me.initZMaskHex = std::string(zh);
          me.initHasZ = init.hasZ && !mz.isZero();
        }
        syms_[memFq] = std::move(me);
        regOrder_.push_back(memFq);
      } else {
        syms_[memFq] = std::move(me);
        wireOrder_.push_back(memFq);
      }
    }
  }
}

void ModuleElaborator::registerStructVarDecl(const DeclItemAST &d,
                                             unsigned scopeId) {
  // @req NSX-1.5-019
  // @req NSX-1.5-020
  addReq("NSX-1.5-019");
  addReq("NSX-1.5-020");
  const auto &sv = d.structVar;
  const auto &sEnv = envFor(scopes_[scopeId].mod);
  auto sit = structDefs_.find(sv.structName);
  if (sit == structDefs_.end() || !sEnv.visibleStructs.count(sv.structName)) {
    diag_.error("E4021", "sema", sv.typeLoc,
                "undeclared struct type '" + sv.structName + "'");
    return;
  }
  const StructLayout &layout = sit->second;
  for (const auto &item : sv.vars) {
    if (item.name == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, item.name);
    if (isImplicitSignalCollision(scopeId, item.name)) {
      addReq("NSX-A.2-005");
      diag_.error("E4020", "sema", item.loc,
                  "cannot redeclare implicit signal '" + item.name + "'");
      continue;
    }
    if (syms_.count(fq)) {
      addReq("NSX-1.2-013");
      diag_.error("E4020", "sema", item.loc,
                  "duplicate declaration of '" + item.name + "'");
      continue;
    }
    unsigned arrCount = 1;
    bool isArr = false;
    if (item.countExpr) {
      isArr = true;
      auto cv = evalConstIntExpr(item.countExpr.get(), scopeId);
      if (!cv || *cv < 1 || *cv > 65536) {
        diag_.error("E4010", "sema", item.countLoc,
                    "struct array size must be a positive integer");
        continue;
      }
      arrCount = static_cast<unsigned>(*cv);
    }

    StructVarElabCtx varCtx{sv, item, layout, scopeId, fq, isArr, arrCount};
    StructInitResult init{llvm::APInt(layout.totalWidth, 0),
                          llvm::APInt(layout.totalWidth, 0), false};
    if (item.hasInit) {
      evalStructVarInit(varCtx, init);
    }

    SymbolEntry se;
    se.kind = SymbolEntry::Kind::StructVar;
    se.width = layout.totalWidth;
    se.loc = item.loc;
    se.displayName = item.name;
    se.declScopeId = scopeId;
    se.structName = sv.structName;
    se.structIsReg = sv.isReg;
    se.structArrayLen = isArr ? arrCount : 0;
    syms_[fq] = se;

    registerStructVarMembers(varCtx, init);
  }
}

void ModuleElaborator::registerSingleSubmoduleInst(
    const DeclareAST *cDecl, const ModuleAST *cMod,
    const SubmodInstItemAST &inst, unsigned scopeId) {
  if (inst.name == "<invalid>")
    return;
  std::string fq = qualify(scopeId, inst.name);
  if (isImplicitSignalCollision(scopeId, inst.name)) {
    addReq("NSX-A.2-005");
    diag_.error("E4020", "sema", inst.loc,
                "cannot use implicit signal name '" + inst.name +
                    "' for submodule instance");
    return;
  }
  if (syms_.count(fq)) {
    addReq("NSX-1.2-013");
    diag_.error("E4020", "sema", inst.loc,
                "duplicate declaration of '" + inst.name + "'");
    return;
  }
  if (!inst.countExpr) {
    SymbolEntry se;
    se.kind = SymbolEntry::Kind::Submodule;
    se.loc = inst.loc;
    se.displayName = inst.name;
    se.declScopeId = scopeId;
    se.subDecl = cDecl;
    se.subArrayLen = 0;
    se.subInstPrefix = fq;
    se.subIsExternal = (cMod == nullptr);
    syms_[fq] = se;

    flattenChildInstance(cDecl, cMod, fq, scopeId, inst.params, inst.loc);
    return;
  }

  addReq("NSX-1.5-002");
  addReq("NSX-1.5-003");
  addReq("NSX-5.1-003");
  auto cv = evalConstIntExpr(inst.countExpr.get(), scopeId,
                             /*allowStmtInteger=*/false);
  if (!cv || *cv < 1 || *cv > 65536) {
    // @req NSX-5.3-002
    // @req NSX-5.3-004
    addReq("NSX-5.3-002");
    diag_.error("E4010", "sema", inst.countLoc,
                "submodule instance array size must be a positive integer");
    SymbolEntry pe;
    pe.kind = SymbolEntry::Kind::PoisonedInstance;
    pe.loc = inst.loc;
    syms_[fq] = pe;
    return;
  }
  auto n = static_cast<unsigned>(*cv);
  SymbolEntry se;
  se.kind = SymbolEntry::Kind::Submodule;
  se.loc = inst.loc;
  se.displayName = inst.name;
  se.declScopeId = scopeId;
  se.subDecl = cDecl;
  se.subArrayLen = n;
  se.subInstPrefix = fq;
  se.subIsExternal = (cMod == nullptr);
  syms_[fq] = se;

  for (unsigned k = 0; k < n; ++k) {
    flattenChildInstance(cDecl, cMod, fq + "__" + std::to_string(k), scopeId,
                         inst.params, inst.loc);
  }
}

void ModuleElaborator::registerSubmoduleDecl(const DeclItemAST &d,
                                             unsigned scopeId) {
  addReq("NSX-1.5-001");
  const auto &sm = d.submodule;
  const auto &sEnv = envFor(scopes_[scopeId].mod);
  auto dit = availDeclares_.find(sm.moduleName);
  if (dit == availDeclares_.end() ||
      !sEnv.visibleDeclares.count(sm.moduleName)) {
    addReq("NSX-1.2-006");
    diag_.error("E4021", "sema", sm.typeLoc,
                "child module '" + sm.moduleName +
                    "' must be declared before instantiation");
    for (const auto &inst : sm.instances) {
      if (inst.name == "<invalid>")
        continue;
      SymbolEntry pe;
      pe.kind = SymbolEntry::Kind::PoisonedInstance;
      pe.loc = inst.loc;
      syms_[qualify(scopeId, inst.name)] = pe;
    }
    return;
  }
  const DeclareAST *cDecl = dit->second;
  const ModuleAST *cMod = nullptr;
  auto mit = allModules_.find(sm.moduleName);
  if (mit != allModules_.end())
    cMod = mit->second;

  for (const auto &inst : sm.instances)
    registerSingleSubmoduleInst(cDecl, cMod, inst, scopeId);
}

void ModuleElaborator::registerSingleReg(const RegDeclAST &r,
                                         unsigned scopeId) {
  const auto &s = r.sig;
  if (s.name == "<invalid>")
    return;
  std::string fq = qualify(scopeId, s.name);
  if (isImplicitSignalCollision(scopeId, s.name)) {
    addReq("NSX-A.2-005");
    diag_.error("E4020", "sema", s.loc,
                "cannot redeclare implicit signal '" + s.name + "'");
    return;
  }
  int64_t rw = s.width;
  if (s.hasExplicitWidth && s.widthExpr) {
    auto ev = evalConstIntExpr(s.widthExpr.get(), scopeId,
                               /*allowStmtInteger=*/false);
    if (!ev) {
      diag_.error("E4010", "sema", s.widthLoc,
                  "register width must be constant");
      return;
    }
    rw = *ev;
  }
  if (s.hasExplicitWidth && (rw < 1 || rw > 65535)) {
    addReq("NSX-A.2-018");
    diag_.error("E4010", "sema", s.widthLoc,
                "register width must be at least 1");
    return;
  }
  if (syms_.count(fq)) {
    addReq("NSX-A.2-016");
    addReq("NSX-A.2-020");
    diag_.error("E4020", "sema", s.loc,
                "duplicate declaration of '" + s.name + "'");
    return;
  }
  SymbolEntry entry;
  entry.kind = SymbolEntry::Kind::Reg;
  entry.width = static_cast<unsigned>(rw);
  entry.loc = s.loc;
  entry.displayName = s.name;
  entry.declScopeId = scopeId;
  entry.clockSignal = scopes_[scopeId].clockSignal;
  entry.resetSignal = scopes_[scopeId].resetSignal;
  entry.hasReset = scopes_[scopeId].hasReset;
  entry.regHasInit = r.hasInit;
  if (r.hasInit && r.initExpr) {
    addReq("EBNF-094");
    addReqOnce("NSX-2.2-006");
    llvm::APInt v;
    llvm::APInt z;
    bool hz = false;
    if (evalInitValue({r.initExpr.get(), entry.width, scopeId, r.initLoc,
                       "register initializer must be an integer "
                       "expression or bit-string literal"},
                      v, z, hz)) {
      llvm::SmallString<64> hv;
      llvm::SmallString<64> hzStr;
      v.toString(hv, 16, /*Signed=*/false);
      z.toString(hzStr, 16, /*Signed=*/false);
      entry.initHex = std::string(hv);
      entry.initZMaskHex = std::string(hzStr);
      entry.initHasZ = hz;
    }
  }
  syms_[fq] = entry;
  regOrder_.push_back(fq);
}

void ModuleElaborator::registerRegDecl(const DeclItemAST &d, unsigned scopeId) {
  for (const auto &r : d.regs)
    registerSingleReg(r, scopeId);
}

void ModuleElaborator::registerDeclItem(const DeclItemAST &d,
                                        unsigned scopeId) {
  switch (d.kind) {
  case DeclItemAST::Kind::Wire:
    registerWireDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::Mem:
    registerMemDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::ProcName:
    registerProcNameDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::StateName:
    registerStateNameDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::FirstState:
    registerFirstStateDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::LabelName:
    registerLabelNameDecl(d);
    return;
  case DeclItemAST::Kind::Integer:
    registerIntegerDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::Variable:
    registerVariableDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::FuncSelf:
    registerFuncSelfDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::StructVar:
    registerStructVarDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::Submodule:
    registerSubmoduleDecl(d, scopeId);
    return;
  case DeclItemAST::Kind::Reg:
    registerRegDecl(d, scopeId);
    return;
  }
}

const SymbolEntry *ModuleElaborator::lookupSubmoduleSymbol(
    unsigned scopeId, const std::string &name, ResolvedChild &rc) const {
  std::string fq = qualify(scopeId, name);
  auto it = syms_.find(fq);
  if (it == syms_.end())
    return nullptr;
  if (it->second.kind == SymbolEntry::Kind::PoisonedInstance) {
    rc.poisoned = true;
    return nullptr;
  }
  if (it->second.kind != SymbolEntry::Kind::Submodule)
    return nullptr;
  return &it->second;
}

ResolvedChild ModuleElaborator::resolveIndexedChildExpr(const ExprAST *base,
                                                        unsigned scopeId,
                                                        bool emitDiag) {
  ResolvedChild rc;
  const SymbolEntry *sym =
      lookupSubmoduleSymbol(scopeId, base->children[0]->name, rc);
  if (!sym)
    return rc;
  if (sym->subArrayLen == 0) {
    if (emitDiag)
      diag_.error("E4016", "sema", base->loc,
                  "submodule '" + base->children[0]->name +
                      "' is not an array");
    rc.poisoned = true;
    return rc;
  }
  addReq("NSX-1.5-004");
  auto idxOpt = evalConstIntExpr(base->children[1].get(), scopeId);
  if (!idxOpt) {
    if (emitDiag) {
      // @req NSX-1.5-005
      addReq("NSX-1.5-005");
      diag_.error("E4015", "sema", base->idx1Loc,
                  "submodule instance array index must be a constant integer");
    }
    rc.poisoned = true;
    return rc;
  }
  if (*idxOpt < 0 || static_cast<uint64_t>(*idxOpt) >= sym->subArrayLen) {
    if (emitDiag) {
      addReq("NSX-1.5-006");
      diag_.error("E4015", "sema", base->idx1Loc,
                  "submodule instance index out of bounds [0.." +
                      std::to_string(sym->subArrayLen - 1) + "]");
    }
    rc.poisoned = true;
    return rc;
  }
  rc.valid = true;
  rc.decl = sym->subDecl;
  rc.instPrefix = sym->subInstPrefix + "__" + std::to_string(*idxOpt);
  rc.isExternal = sym->subIsExternal;
  return rc;
}

// Resolve a child instance expression (`u` or `u[k]`)
ResolvedChild ModuleElaborator::tryResolveChildExpr(const ExprAST *base,
                                                    unsigned scopeId,
                                                    bool emitDiag) {
  ResolvedChild rc;
  if (!base)
    return rc;
  if (base->kind == ExprAST::Kind::Ident) {
    const SymbolEntry *sym = lookupSubmoduleSymbol(scopeId, base->name, rc);
    if (!sym)
      return rc;
    if (sym->subArrayLen > 0) {
      if (emitDiag) {
        addReq("NSX-1.5-004");
        diag_.error("E4016", "sema", base->loc,
                    "submodule array '" + base->name + "' requires an index");
      }
      rc.poisoned = true;
      return rc;
    }
    rc.valid = true;
    rc.decl = sym->subDecl;
    rc.instPrefix = sym->subInstPrefix;
    rc.isExternal = sym->subIsExternal;
    return rc;
  }
  if (base->kind == ExprAST::Kind::BitSelect && base->children.size() == 2 &&
      base->children[0]->kind == ExprAST::Kind::Ident) {
    return resolveIndexedChildExpr(base, scopeId, emitDiag);
  }
  return rc;
}

ResolvedStructElem ModuleElaborator::tryResolveStructElem(const ExprAST *base,
                                                          unsigned scopeId,
                                                          bool emitDiag) {
  ResolvedStructElem rs;
  if (!base)
    return rs;
  if (base->kind == ExprAST::Kind::Ident) {
    std::string fq = qualify(scopeId, base->name);
    auto it = syms_.find(fq);
    if (it == syms_.end() || it->second.kind != SymbolEntry::Kind::StructVar)
      return rs;
    rs.matched = true;
    if (it->second.structArrayLen > 0) {
      if (emitDiag)
        diag_.error("E4016", "sema", base->loc,
                    "struct array '" + base->name + "' requires an index");
      return rs;
    }
    rs.valid = true;
    rs.elemFq = fq;
    rs.layout = &structDefs_.at(it->second.structName);
    rs.isReg = it->second.structIsReg;
    return rs;
  }
  if (base->kind == ExprAST::Kind::BitSelect && base->children.size() == 2 &&
      base->children[0]->kind == ExprAST::Kind::Ident) {
    std::string fq = qualify(scopeId, base->children[0]->name);
    auto it = syms_.find(fq);
    if (it == syms_.end() || it->second.kind != SymbolEntry::Kind::StructVar)
      return rs;
    if (it->second.structArrayLen == 0)
      return rs; // Plain bit-select on packed scalar struct
    rs.matched = true;
    auto idxOpt = evalConstIntExpr(base->children[1].get(), scopeId);
    if (!idxOpt || *idxOpt < 0 ||
        static_cast<uint64_t>(*idxOpt) >= it->second.structArrayLen) {
      if (emitDiag)
        diag_.error("E4015", "sema", base->idx1Loc,
                    "struct array index out of bounds");
      return rs;
    }
    rs.valid = true;
    rs.elemFq = fq + "__" + std::to_string(*idxOpt);
    rs.layout = &structDefs_.at(it->second.structName);
    rs.isReg = it->second.structIsReg;
    return rs;
  }
  return rs;
}

// Returns canonical wire/port symbol fq if `e` resolves to a direct scalar / member / child port
std::optional<std::string> ModuleElaborator::resolveMemberAccessFq(
    const ExprAST *e, unsigned scopeId, bool emitDiag) {
  if (!e || e->kind != ExprAST::Kind::MemberAccess || e->children.empty())
    return std::nullopt;
  const ExprAST *base = e->children[0].get();

  // Check child instance
  auto rc = tryResolveChildExpr(base, scopeId, emitDiag);
  if (rc.poisoned)
    return std::nullopt;
  if (rc.valid) {
    std::string memberFq = rc.instPrefix + "__" + e->name;
    auto mit = syms_.find(memberFq);
    if (mit == syms_.end()) {
      if (emitDiag) {
        addReq("NSX-5.3-002");
        diag_.error("E4021", "sema", e->loc,
                    "child module '" + rc.decl->name + "' has no member '" +
                        e->name + "'");
      }
      return std::nullopt;
    }
    return memberFq;
  }

  // Check struct variable / array element
  auto rs = tryResolveStructElem(base, scopeId, emitDiag);
  if (rs.matched) {
    if (!rs.valid)
      return std::nullopt;
    const auto *ml = rs.layout->findMember(e->name);
    if (!ml) {
      if (emitDiag) {
        // @req NSX-1.2-012
        // @req NSX-5.3-008
        addReq("NSX-1.2-012");
        addReq("NSX-5.3-008");
        diag_.error("E4021", "sema", e->loc,
                    "struct '" + rs.layout->name + "' has no member '" +
                        e->name + "'");
      }
      return std::nullopt;
    }
    return rs.elemFq + "__m__" + ml->name;
  }

  if (config_.compatMode == CompatMode::Nsl &&
      base->kind == ExprAST::Kind::Call && !tryGetCompatStructCast(base)) {
    return resolveCompatCallMemberFq(e, base, scopeId, emitDiag);
  }

  if (!emitDiag)
    return std::nullopt;

  if (base->kind == ExprAST::Kind::Ident) {
    std::string bFq = qualify(scopeId, base->name);
    if (!syms_.count(bFq)) {
      diag_.error("E4021", "sema", base->loc,
                  "undeclared identifier '" + base->name + "'");
    } else {
      diag_.error("E4016", "sema", e->loc,
                  "signal '" + base->name + "' has no members");
    }
  } else {
    diag_.error("E4016", "sema", e->loc,
                "member access target is neither a struct nor a submodule");
  }
  return std::nullopt;
}

std::optional<std::string> ModuleElaborator::resolveCompatCallMemberFq(
    const ExprAST *e, const ExprAST *base, unsigned scopeId, bool emitDiag) {
  auto calleeFq = resolveCalleeFq(base, scopeId, emitDiag);
  if (!calleeFq || !syms_.count(*calleeFq))
    return std::nullopt;
  const auto &cSym = syms_.at(*calleeFq);
  std::string targetFq = qualify(cSym.declScopeId, e->name);
  auto tit = syms_.find(targetFq);
  if (tit == syms_.end()) {
    if (emitDiag) {
      diag_.error("E4021", "sema", e->loc,
                  "undeclared member '" + e->name + "' on control call");
    }
    return std::nullopt;
  }
  if (tit->second.kind == SymbolEntry::Kind::Output)
    referencedOutputs_.insert(targetFq);
  return targetFq;
}

NonFuncCallInfo ModuleElaborator::classifyNonFuncCall(const ExprAST *callE,
                                                      unsigned scopeId) const {
  NonFuncCallInfo info;
  if (!callE)
    return info;
  if (callE->callee && callE->callee->kind == ExprAST::Kind::MemberAccess) {
    const auto *ma = callE->callee.get();
    if (ma->name == "invoke" && !ma->children.empty() &&
        ma->children[0]->kind == ExprAST::Kind::Ident) {
      std::string fq = qualify(scopeId, ma->children[0]->name);
      auto it = syms_.find(fq);
      if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::ProcName) {
        info.kind = NonFuncCallInfo::Kind::ProcInvoke;
        info.target = fq;
      }
    }
    return info;
  }
  std::string fnName = callE->callee ? callE->callee->name : callE->name;
  std::string fq = qualify(scopeId, fnName);
  auto it = syms_.find(fq);
  if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::ProcName) {
    info.kind = NonFuncCallInfo::Kind::ProcCall;
    info.target = fq;
    return info;
  }
  if (currentFsmId_ >= 0) {
    const auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
    auto sit = fsm.stateIndex.find(fnName);
    if (sit != fsm.stateIndex.end()) {
      info.kind = NonFuncCallInfo::Kind::StateCall;
      info.target = fnName;
      info.stateIdx = sit->second;
    }
  }
  return info;
}

std::optional<std::string> ModuleElaborator::resolveChildCalleeFq(
    const ExprAST *ma, unsigned scopeId, bool emitDiag) {
  auto rc = tryResolveChildExpr(ma->children[0].get(), scopeId, emitDiag);
  if (rc.poisoned)
    return std::nullopt;
  if (!rc.valid) {
    if (emitDiag)
      diag_.error("E4021", "sema", ma->loc,
                  "undeclared child instance for control call '" + ma->name +
                      "'");
    return std::nullopt;
  }
  std::string fq = rc.instPrefix + "__" + ma->name;
  auto it = syms_.find(fq);
  if (it == syms_.end() || it->second.kind != SymbolEntry::Kind::FuncIn) {
    if (emitDiag) {
      addReq("NSX-5.3-002");
      diag_.error("E4021", "sema", ma->loc,
                  "child module '" + rc.decl->name +
                      "' has no 'func_in' port '" + ma->name + "'");
    }
    return std::nullopt;
  }
  // @req NSX-1.3-012
  // @req NSX-1.3-026
  // @req NSX-1.3-027
  // @req NSX-1.3-028
  addReq("NSX-1.3-012");
  addReqOnce("NSX-1.3-026");
  addReqOnce("NSX-1.3-027");
  addReqOnce("NSX-1.3-028");
  return fq;
}

std::optional<std::string> ModuleElaborator::resolveCalleeFq(
    const ExprAST *callE, unsigned scopeId, bool emitDiag) {
  if (!callE)
    return std::nullopt;
  if (callE->callee && callE->callee->kind == ExprAST::Kind::MemberAccess)
    return resolveChildCalleeFq(callE->callee.get(), scopeId, emitDiag);

  std::string fnName = callE->callee ? callE->callee->name : callE->name;
  std::string fq = qualify(scopeId, fnName);
  auto it = syms_.find(fq);
  if (it == syms_.end()) {
    if (emitDiag)
      diag_.error("E4021", "sema", callE->loc,
                  "undeclared control port '" + fnName + "'");
    return std::nullopt;
  }
  if (it->second.kind != SymbolEntry::Kind::FuncOut &&
      it->second.kind != SymbolEntry::Kind::FuncSelf) {
    if (emitDiag)
      diag_.error("E4013", "sema", callE->loc,
                  "cannot invoke '" + fnName + "' from inside module");
    return std::nullopt;
  }
  // @req NSX-1.3-020
  if (!it->second.funcParams.empty())
    addReqOnce("NSX-1.3-020");
  // @req NSX-1.3-023
  if (!it->second.funcReturn.empty())
    addReqOnce("NSX-1.3-023");
  return fq;
}

} // namespace nsx::fe::sema_detail
