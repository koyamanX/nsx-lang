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

bool ModuleElaborator::resolveDeclSignalWidth(
    const SignalDeclAST &s, unsigned scopeId, const SignalWidthCheckSpec &spec,
    unsigned &widthOut) {
  int64_t val = s.width;
  if (s.hasExplicitWidth && s.widthExpr) {
    bool hadSubErr = false;
    auto ev = evalConstIntExprChecked(s.widthExpr.get(), scopeId,
                                      spec.allowStmtInt, hadSubErr);
    if (!ev) {
      if (!hadSubErr)
        diag_.error("E4010", "sema", s.widthLoc, spec.nonConstMsg);
      widthOut = 1;
      return false;
    }
    val = *ev;
  }
  if (s.hasExplicitWidth && (val < 1 || val > 65535)) {
    if (spec.minReq)
      addReq(spec.minReq);
    diag_.error("E4010", "sema", s.widthLoc, spec.minWidthMsg);
    widthOut = 1;
    return false;
  }
  widthOut = static_cast<unsigned>(val);
  return true;
}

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
  unsigned sigW = 1;
  bool widthPoisoned = false;
  if (s.hasExplicitWidth) {
    // @req NSX-A.2-017
    // @req NSX-1.3-003
    // @req NSX-A.2-018
    if (!resolveDeclSignalWidth(
            s, 0,
            {"signal width must be an elaboration-time integer",
             "signal width must be at least 1", "NSX-A.2-018", true},
            sigW)) {
      if (s.width < 1 && !s.widthExpr)
        addReq("NSX-1.3-003");
      widthPoisoned = true;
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
  entry.width = sigW;
  entry.portGroupIdx = portGroupIdx;
  entry.loc = s.loc;
  entry.displayName = s.name;
  entry.declScopeId = 0;
  entry.isPoisoned = widthPoisoned;
  entry.symbolId = lookupDeclareMemberSymbolId(decl_.name, s.name);
  if (index_ && entry.symbolId != kInvalidSymbolId) {
    index_->updateSymbolWidth(entry.symbolId,
                              {entry.width, entry.width, entry.width}, false,
                              !widthPoisoned);
  }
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
    rEntry.isPoisoned = widthPoisoned;
    rEntry.symbolId = entry.symbolId;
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
      if (isIndexingScope(0)) {
        SemanticSymbol isym;
        isym.moduleName = mod_.name;
        isym.scopeName = mod_.name;
        isym.name = nm;
        isym.kind = SemanticSymbolKind::Input;
        isym.declSpan = makeIdentifierSpan(mod_.loc, nm);
        isym.width = {1, 1, 1};
        isym.widthResolved = true;
        isym.isImplicit = true;
        e.symbolId = index_->addSymbol(std::move(isym));
      }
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
  if (topParamOverrides_ != nullptr) {
    for (const auto &[k, v] : topParamOverrides_->ints)
      topScope.paramInts[k] = v;
    for (const auto &[k, v] : topParamOverrides_->strs)
      topScope.paramStrs[k] = v;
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
  preRegisterPoisonedNames(0, decl_.poisonedNames);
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
    SymbolEntry pe;
    pe.kind = SymbolEntry::Kind::Wire;
    pe.width = 1;
    pe.loc = ploc;
    pe.displayName = pn;
    pe.isPoisoned = true;
    syms_[pnFq] = std::move(pe);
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
    SymbolEntry pe;
    pe.kind = SymbolEntry::Kind::Wire;
    pe.width = 1;
    pe.loc = cp.returnLoc;
    pe.displayName = cp.returnName;
    pe.isPoisoned = true;
    syms_[retFq] = std::move(pe);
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
  entry.symbolId = lookupDeclareMemberSymbolId(decl.name, cp.name);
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
      if (reportParseDeclOrder && seenStmtInModule && !thisModuleHasError()) {
        addReq("EBNF-002");
        diag_.error(
            "E2001", "parse", st->loc,
            "internal declaration must appear before statements in module");
      }
      registerDeclItem(st->declItem, scopeId);
    } else {
      if (!seenStmtInModule) {
        preRegisterPoisonedNames(scopeId, m.poisonedNames);
        if (currentFsmId_ >= 0)
          finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
        if (scopeId == 0)
          moduleTopFsmId_ = currentFsmId_;
      }
      seenStmtInModule = true;
      collectStmt(st.get(), {scopeId, condStack, pathKey,
                             /*isDeadBranch=*/false, /*allowFunc=*/true});
    }
  }
  if (!seenStmtInModule) {
    preRegisterPoisonedNames(scopeId, m.poisonedNames);
    if (currentFsmId_ >= 0)
      finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
    if (scopeId == 0)
      moduleTopFsmId_ = currentFsmId_;
  }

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
    recordSymbolRef(
        ctx.parentScopeId,
        {lookupDeclareMemberSymbolId(ctx.cDecl.name, arg.paramName), arg.loc,
         arg.paramName, 32, true});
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
    bool hadSubErr = false;
    auto iv = evalConstIntExprChecked(arg.intExpr.get(), ctx.parentScopeId,
                                      true, hadSubErr);
    if (!iv) {
      if (!hadSubErr) {
        diag_.error("E4010", "sema", arg.loc,
                    "parameter override '" + targetP->name +
                        "' must be a constant integer");
      }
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
    bool hadSubErr = false;
    auto ev = evalConstIntExprChecked(s.widthExpr.get(), childScopeId, true,
                                      hadSubErr);
    if (!ev) {
      if (!hadSubErr)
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
      entry.symbolId = lookupDeclareMemberSymbolId(ctx.cDecl.name, s.name);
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
  if (shallowChildHierarchy_) {
    ChildInstanceRecord rec;
    rec.instPrefix = ctx.instPrefix;
    rec.baseInstName = pendingChildMeta_.baseName.empty()
                           ? ctx.instPrefix
                           : pendingChildMeta_.baseName;
    rec.arrayLen = pendingChildMeta_.arrayLen;
    rec.arrayIndex = pendingChildMeta_.arrayIndex;
    rec.decl = &ctx.cDecl;
    rec.mod = ctx.cMod;
    rec.childScopeId = ctx.childScopeId;
    rec.explicitOverrides = extParams;
    rec.loc = ctx.instLoc;
    childInstances_.push_back(std::move(rec));
    pendingChildMeta_ = {};
    return;
  }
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
    unsigned prevIndexingScope = indexingScopeId_;
    if (index_ && indexMaps_ &&
        indexMaps_->indexedModuleBodies.insert(ctx.cMod->name).second) {
      indexingScopeId_ = ctx.childScopeId;
    }
    elaborateModuleBody(*ctx.cMod, ctx.childScopeId,
                        /*reportParseDeclOrder=*/false);
    indexingScopeId_ = prevIndexingScope;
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
  preRegisterPoisonedNames(childScopeId, cDecl->poisonedNames);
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
    unsigned resolvedW = 1;
    bool widthOk = resolveDeclSignalWidth(
        w, scopeId,
        {"wire width must be constant", "wire width must be at least 1",
         "NSX-A.2-018", true},
        resolvedW);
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
    entry.width = resolvedW;
    entry.loc = w.loc;
    entry.displayName = w.name;
    entry.declScopeId = scopeId;
    entry.isPoisoned = !widthOk;
    entry.symbolId = recordSymbolDecl(
        scopeId,
        {SemanticSymbolKind::Wire, w.name, w.loc, entry.width, widthOk});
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
      FeAPInt v(std::max(iv->bitWidth, wordW), iv->hexVal, 16);
      FeAPInt z(std::max(iv->bitWidth, wordW), iv->zMaskHex, 16);
      v = v.zextOrTrunc(wordW);
      z = z.zextOrTrunc(wordW);
      entry.memInitHex[k] = apIntToHex(v);
      entry.memInitZMaskHex[k] = apIntToHex(z);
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
      FeAPInt v = cInfo.intVal.zextOrTrunc(wordW);
      entry.memInitHex[k] = apIntToHex(v);
    }
  }
}

bool ModuleElaborator::resolveMemDimensions(const MemDeclAST &m,
                                            unsigned scopeId,
                                            unsigned &depthOut,
                                            unsigned &wordWOut) {
  bool memPoisoned = false;
  bool hadDepthSubErr = false;
  auto dVal =
      evalConstIntExprChecked(m.depthExpr.get(), scopeId, true, hadDepthSubErr);
  depthOut = 1;
  if (!dVal || *dVal < 1 || *dVal > 65536) {
    if (!hadDepthSubErr) {
      diag_.error("E4010", "sema", m.depthLoc,
                  "memory depth must be a positive elaboration-time integer");
    }
    memPoisoned = true;
  } else {
    depthOut = static_cast<unsigned>(*dVal);
  }
  wordWOut = 1;
  if (m.widthExpr) {
    bool hadWidthSubErr = false;
    auto wVal = evalConstIntExprChecked(m.widthExpr.get(), scopeId, true,
                                        hadWidthSubErr);
    if (!wVal || *wVal < 1 || *wVal > 65535) {
      if (!hadWidthSubErr) {
        diag_.error(
            "E4010", "sema", m.widthLoc,
            "memory word width must be a positive elaboration-time integer");
      }
      memPoisoned = true;
    } else {
      wordWOut = static_cast<unsigned>(*wVal);
    }
  } else {
    addReq("NSX-1.4-008");
  }
  return !memPoisoned;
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
    unsigned depth = 1;
    unsigned wordW = 1;
    bool memPoisoned = !resolveMemDimensions(m, scopeId, depth, wordW);
    SymbolEntry entry;
    entry.kind = SymbolEntry::Kind::Mem;
    entry.width = wordW;
    entry.memDepth = depth;
    entry.loc = m.loc;
    entry.displayName = m.name;
    entry.declScopeId = scopeId;
    entry.isPoisoned = memPoisoned;
    entry.symbolId = recordSymbolDecl(
        scopeId,
        {SemanticSymbolKind::Mem, m.name, m.loc, wordW, !memPoisoned});
    if (index_ && entry.symbolId != kInvalidSymbolId)
      index_->updateSymbolMemDepth(entry.symbolId, depth);
    entry.clockSignal = scopes_[scopeId].clockSignal;
    entry.resetSignal = scopes_[scopeId].resetSignal;
    entry.hasReset = scopes_[scopeId].hasReset;
    entry.hasSimReset = scopes_[scopeId].hasReset;
    entry.regHasInit = m.hasInit;
    if (m.hasInit && !memPoisoned)
      populateMemInitializers(m, scopeId, depth, wordW, entry);
    syms_[fq] = std::move(entry);
    memOrder_.push_back(fq);
  }
}

void ModuleElaborator::bindProcFormalReg(const std::string &pnFq,
                                         const std::string &pn,
                                         const std::string &procName,
                                         const SourceLoc &ploc,
                                         unsigned scopeId) {
  auto &sym = syms_.at(pnFq);
  std::string procFq = qualify(scopeId, procName);
  bool strict11 = isEdition11Strict(scopeId);
  auto bindOwner = [&](const std::string &targetFq, bool checkDup) {
    if (!strict11)
      return;
    // @req NSX-8.11-001
    addReqOnce("NSX-8.11-001");
    auto oit = procFormalOwner_.find(targetFq);
    if (oit != procFormalOwner_.end()) {
      if (checkDup) {
        addReq("NSX-8.11-001");
        std::string ownerDisp =
            (oit->second == procFq) ? procName : displayNameFor(oit->second);
        diag_.error("E4012", "sema", ploc,
                    "'proc_name' formal parameter register '" + pn +
                        "' is already bound to 'proc_name " + ownerDisp + "'",
                    "NSX-8.11-001");
      }
      return;
    }
    procFormalOwner_[targetFq] = procFq;
  };
  if (sym.kind == SymbolEntry::Kind::Reg) {
    sym.isProcFormalReg = true;
    bindOwner(pnFq, /*checkDup=*/true);
  } else if (sym.kind == SymbolEntry::Kind::StructVar && sym.structIsReg &&
             sym.structArrayLen == 0) {
    bindOwner(pnFq, /*checkDup=*/true);
    const auto &layout = structDefs_.at(sym.structName);
    for (const auto &ml : layout.members) {
      std::string mFq = pnFq + "__m__" + ml.name;
      auto mit = syms_.find(mFq);
      if (mit != syms_.end())
        mit->second.isProcFormalReg = true;
      bindOwner(mFq, /*checkDup=*/false);
    }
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
      recordSymbolRef(scopeId,
                      {it->second.symbolId, ploc, pn, it->second.width, true});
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
        bindProcFormalReg(pnFq, pn, pr.name, ploc, scopeId);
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
    syms_[actReg].isProcActive = true;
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
    entry.symbolId = recordSymbolDecl(
        scopeId, {SemanticSymbolKind::ProcName, pr.name, pr.loc, 1, true});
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
    SymbolId stSymId = recordSymbolDecl(
        scopeId, {SemanticSymbolKind::StateName, sd.name, sd.loc, 1, true});
    if (stSymId != kInvalidSymbolId)
      fsm.stateSymbolIds[sd.name] = stSymId;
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
    SymbolId lblId =
        recordSymbolDecl(activeSeqCtx_->scopeId,
                         {SemanticSymbolKind::LabelName, ld.name, ld.loc, 1,
                          true});
    if (lblId != kInvalidSymbolId)
      activeSeqCtx_->labelSymbolIds[ld.name] = lblId;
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
    entry.symbolId = recordSymbolDecl(
        scopeId,
        {SemanticSymbolKind::Integer, idDecl.name, idDecl.loc, 32, true});
    entry.intHasVal = false;
    entry.intVal = 0;
    syms_[fq] = std::move(entry);
    variableOrder_.push_back(fq);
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
    unsigned resolvedW = 1;
    bool widthOk = resolveDeclSignalWidth(
        v, scopeId,
        {"variable width must be an elaboration-time integer",
         "variable width must be at least 1", nullptr, true},
        resolvedW);
    SymbolEntry entry;
    entry.kind = SymbolEntry::Kind::Variable;
    entry.width = resolvedW;
    entry.loc = v.loc;
    entry.displayName = v.name;
    entry.declScopeId = scopeId;
    entry.isPoisoned = !widthOk;
    entry.symbolId = recordSymbolDecl(
        scopeId,
        {SemanticSymbolKind::Variable, v.name, v.loc, entry.width, widthOk});
    entry.varBinding = makeConst(entry.width, FeAPInt(256, 0), v.loc);
    entry.varDeclCondDepth = currentCondDepth_;
    syms_[fq] = std::move(entry);
    variableOrder_.push_back(fq);
    ++elabEpoch_;
  }
}

namespace {

bool isValidFuncSelfWireSym(const SymbolEntry &sym) {
  if (sym.kind == SymbolEntry::Kind::Wire)
    return sym.role.empty();
  if (sym.kind == SymbolEntry::Kind::StructVar)
    return !sym.structIsReg && sym.structArrayLen == 0;
  return false;
}

} // namespace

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
    } else {
      recordSymbolRef(scopeId,
                      {it->second.symbolId, ploc, pn, it->second.width, true});
      if (!it->second.isPoisoned && !isValidFuncSelfWireSym(it->second)) {
        diag_.error("E4012", "sema", ploc,
                    "'func_self' parameter '" + pn + "' must be a 'wire'");
      }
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
    } else {
      recordSymbolRef(scopeId, {it->second.symbolId, fs.returnLoc,
                                fs.returnName, it->second.width, false});
      if (!it->second.isPoisoned && !isValidFuncSelfWireSym(it->second)) {
        diag_.error("E4012", "sema", fs.returnLoc,
                    "'func_self' return signal '" + fs.returnName +
                        "' must be a 'wire'");
      }
    }
  }
  SymbolEntry entry;
  entry.kind = SymbolEntry::Kind::FuncSelf;
  entry.width = 1;
  entry.loc = fs.loc;
  entry.displayName = fs.name;
  entry.declScopeId = scopeId;
  entry.symbolId = recordSymbolDecl(
      scopeId, {SemanticSymbolKind::FuncSelf, fs.name, fs.loc, 1, true});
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
    FeAPInt mv;
    FeAPInt mz;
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
      me.symbolId = ml.symbolId;
      me.isPoisoned = ml.isPoisoned;
      if (ctx.sv.isReg) {
        me.clockSignal = scopes_[ctx.scopeId].clockSignal;
        me.resetSignal = scopes_[ctx.scopeId].resetSignal;
        me.hasReset = scopes_[ctx.scopeId].hasReset;
        me.regHasInit = ctx.item.hasInit;
        if (ctx.item.hasInit) {
          FeAPInt mv = init.val.extractBits(ml.width, ml.lsb);
          FeAPInt mz = init.zMask.extractBits(ml.width, ml.lsb);
          me.initHex = apIntToHex(mv);
          me.initZMaskHex = apIntToHex(mz);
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

void ModuleElaborator::registerPoisonedStructVars(const StructVarDeclAST &sv,
                                                  unsigned scopeId) {
  if (!poisonedStructs_.count(sv.structName) && sv.structName != "<invalid>") {
    diag_.error("E4021", "sema", sv.typeLoc,
                "undeclared struct type '" + sv.structName + "'");
  }
  for (const auto &item : sv.vars) {
    if (item.name == "<invalid>")
      continue;
    std::string fq = qualify(scopeId, item.name);
    if (syms_.count(fq))
      continue;
    SymbolEntry pe;
    pe.kind = sv.isReg ? SymbolEntry::Kind::Reg : SymbolEntry::Kind::Wire;
    pe.width = 1;
    pe.loc = item.loc;
    pe.displayName = item.name;
    pe.declScopeId = scopeId;
    pe.isPoisoned = true;
    pe.symbolId = recordSymbolDecl(
        scopeId, {SemanticSymbolKind::StructVar, item.name, item.loc, 1, false,
                  sv.structName});
    syms_[fq] = std::move(pe);
  }
}

void ModuleElaborator::registerSingleStructVarItem(
    const StructVarDeclAST &sv, const StructVarItemAST &item,
    const StructLayout &layout, unsigned scopeId) {
  if (item.name == "<invalid>")
    return;
  std::string fq = qualify(scopeId, item.name);
  if (isImplicitSignalCollision(scopeId, item.name)) {
    addReq("NSX-A.2-005");
    diag_.error("E4020", "sema", item.loc,
                "cannot redeclare implicit signal '" + item.name + "'");
    return;
  }
  if (syms_.count(fq)) {
    addReq("NSX-1.2-013");
    diag_.error("E4020", "sema", item.loc,
                "duplicate declaration of '" + item.name + "'");
    return;
  }
  unsigned arrCount = 1;
  bool isArr = false;
  bool arrPoisoned = false;
  if (item.countExpr) {
    isArr = true;
    bool hadSubErr = false;
    auto cv =
        evalConstIntExprChecked(item.countExpr.get(), scopeId, true, hadSubErr);
    if (!cv || *cv < 1 || *cv > 65536) {
      if (!hadSubErr) {
        diag_.error("E4010", "sema", item.countLoc,
                    "struct array size must be a positive integer");
      }
      arrPoisoned = true;
    } else {
      arrCount = static_cast<unsigned>(*cv);
    }
  }

  StructVarElabCtx varCtx{sv, item, layout, scopeId, fq, isArr, arrCount};
  StructInitResult init{FeAPInt(layout.totalWidth, 0),
                        FeAPInt(layout.totalWidth, 0), false};
  if (item.hasInit && !arrPoisoned)
    evalStructVarInit(varCtx, init);

  SymbolEntry se;
  se.kind = SymbolEntry::Kind::StructVar;
  se.width = layout.totalWidth;
  se.loc = item.loc;
  se.displayName = item.name;
  se.declScopeId = scopeId;
  se.structName = sv.structName;
  se.structIsReg = sv.isReg;
  se.structArrayLen = isArr ? arrCount : 0;
  se.isPoisoned = arrPoisoned;
  se.symbolId = recordSymbolDecl(
      scopeId, {SemanticSymbolKind::StructVar, item.name, item.loc,
                layout.totalWidth, !arrPoisoned && !layout.hasParseError,
                sv.structName});
  if (sv.isReg) {
    se.clockSignal = scopes_[scopeId].clockSignal;
    se.resetSignal = scopes_[scopeId].resetSignal;
    se.hasReset = scopes_[scopeId].hasReset;
    se.regHasInit = item.hasInit && !arrPoisoned;
    if (se.regHasInit) {
      se.initHex = apIntToHex(init.val);
      se.initZMaskHex = apIntToHex(init.zMask);
      se.initHasZ = init.hasZ && !init.zMask.isZero();
    }
  }
  syms_[fq] = se;
  structVarOrder_.push_back(fq);

  if (!arrPoisoned)
    registerStructVarMembers(varCtx, init);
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
    registerPoisonedStructVars(sv, scopeId);
    return;
  }
  const StructLayout &layout = sit->second;
  recordSymbolRef(scopeId, {layout.symbolId, sv.typeLoc, sv.structName,
                            layout.totalWidth, false});
  for (const auto &item : sv.vars)
    registerSingleStructVarItem(sv, item, layout, scopeId);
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
    se.symbolId = recordSymbolDecl(
        scopeId, {SemanticSymbolKind::Submodule, inst.name, inst.loc, 0, false,
                  cDecl->name});
    syms_[fq] = se;
    pendingChildMeta_ = {inst.name, 0U, -1};
    flattenChildInstance(cDecl, cMod, fq, scopeId, inst.params, inst.loc);
    return;
  }

  addReq("NSX-1.5-002");
  addReq("NSX-1.5-003");
  addReq("NSX-5.1-003");
  bool hadSubErr = false;
  auto cv = evalConstIntExprChecked(inst.countExpr.get(), scopeId,
                                    /*allowStmtInteger=*/false, hadSubErr);
  if (!cv || *cv < 1 || *cv > 65536) {
    // @req NSX-5.3-002
    // @req NSX-5.3-004
    addReq("NSX-5.3-002");
    if (!hadSubErr) {
      diag_.error("E4010", "sema", inst.countLoc,
                  "submodule instance array size must be a positive integer");
    }
    SymbolEntry pe;
    pe.kind = SymbolEntry::Kind::PoisonedInstance;
    pe.loc = inst.loc;
    pe.symbolId = recordSymbolDecl(
        scopeId, {SemanticSymbolKind::Submodule, inst.name, inst.loc, 0, false,
                  cDecl->name});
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
  se.symbolId = recordSymbolDecl(
      scopeId, {SemanticSymbolKind::Submodule, inst.name, inst.loc, 0, false,
                cDecl->name});
  syms_[fq] = se;

  for (unsigned k = 0; k < n; ++k) {
    pendingChildMeta_ = {inst.name, n, static_cast<int>(k)};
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
    if (!poisonedDeclares_.count(sm.moduleName) &&
        sm.moduleName != "<invalid>") {
      addReq("NSX-1.2-006");
      diag_.error("E4021", "sema", sm.typeLoc,
                  "child module '" + sm.moduleName +
                      "' must be declared before instantiation");
    }
    for (const auto &inst : sm.instances) {
      if (inst.name == "<invalid>")
        continue;
      SymbolEntry pe;
      pe.kind = SymbolEntry::Kind::PoisonedInstance;
      pe.loc = inst.loc;
      pe.symbolId = recordSymbolDecl(
          scopeId, {SemanticSymbolKind::Submodule, inst.name, inst.loc, 0,
                    false, sm.moduleName});
      syms_[qualify(scopeId, inst.name)] = pe;
    }
    return;
  }
  if (indexMaps_) {
    auto dSymIt = indexMaps_->declareIds.find(sm.moduleName);
    if (dSymIt != indexMaps_->declareIds.end()) {
      recordSymbolRef(scopeId,
                      {dSymIt->second, sm.typeLoc, sm.moduleName, 0, false});
    }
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
  unsigned resolvedW = 1;
  bool widthOk = resolveDeclSignalWidth(
      s, scopeId,
      {"register width must be constant", "register width must be at least 1",
       "NSX-A.2-018", false},
      resolvedW);
  if (syms_.count(fq)) {
    addReq("NSX-A.2-016");
    addReq("NSX-A.2-020");
    diag_.error("E4020", "sema", s.loc,
                "duplicate declaration of '" + s.name + "'");
    return;
  }
  SymbolEntry entry;
  entry.kind = SymbolEntry::Kind::Reg;
  entry.width = resolvedW;
  entry.loc = s.loc;
  entry.displayName = s.name;
  entry.declScopeId = scopeId;
  entry.isPoisoned = !widthOk;
  entry.symbolId = recordSymbolDecl(
      scopeId, {SemanticSymbolKind::Reg, s.name, s.loc, entry.width, widthOk});
  entry.clockSignal = scopes_[scopeId].clockSignal;
  entry.resetSignal = scopes_[scopeId].resetSignal;
  entry.hasReset = scopes_[scopeId].hasReset;
  entry.regHasInit = r.hasInit;
  if (r.hasInit && r.initExpr && !exprHasParseError(r.initExpr.get()) &&
      widthOk) {
    addReq("EBNF-094");
    addReqOnce("NSX-2.2-006");
    FeAPInt v;
    FeAPInt z;
    bool hz = false;
    if (evalInitValue({r.initExpr.get(), entry.width, scopeId, r.initLoc,
                       "register initializer must be an integer "
                       "expression or bit-string literal"},
                      v, z, hz)) {
      entry.initHex = apIntToHex(v);
      entry.initZMaskHex = apIntToHex(z);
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
  default:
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
  if (!sym) {
    if (rc.poisoned) {
      recordFqRef(scopeId, qualify(scopeId, base->children[0]->name),
                  base->children[0]->loc, base->children[0]->name, false);
    }
    return rc;
  }
  recordSymbolRef(scopeId, {sym->symbolId, base->children[0]->loc,
                            base->children[0]->name, 0, false});
  if (sym->subArrayLen == 0) {
    if (emitDiag)
      diag_.error("E4016", "sema", base->loc,
                  "submodule '" + base->children[0]->name +
                      "' is not an array");
    rc.poisoned = true;
    return rc;
  }
  addReq("NSX-1.5-004");
  bool hadSubErr = false;
  auto idxOpt = evalConstIntExprChecked(base->children[1].get(), scopeId, true,
                                        hadSubErr);
  if (!idxOpt) {
    if (emitDiag && !hadSubErr) {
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
    if (!sym) {
      if (rc.poisoned)
        recordFqRef(scopeId, qualify(scopeId, base->name), base->loc,
                    base->name, false);
      return rc;
    }
    recordSymbolRef(scopeId, {sym->symbolId, base->loc, base->name, 0, false});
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

ResolvedStructElem ModuleElaborator::resolveIndexedStructElem(
    const ExprAST *base, unsigned scopeId, bool emitDiag) {
  ResolvedStructElem rs;
  std::string fq = qualify(scopeId, base->children[0]->name);
  auto it = syms_.find(fq);
  if (it == syms_.end() || it->second.kind != SymbolEntry::Kind::StructVar)
    return rs;
  if (it->second.structArrayLen == 0 && !it->second.isPoisoned)
    return rs;
  recordSymbolRef(scopeId, {it->second.symbolId, base->children[0]->loc,
                            base->children[0]->name, it->second.width, false});
  rs.matched = true;
  if (it->second.isPoisoned)
    return rs;
  bool hadSubErr = false;
  auto idxOpt =
      evalConstIntExprChecked(base->children[1].get(), scopeId, true, hadSubErr);
  if (!idxOpt || *idxOpt < 0 ||
      static_cast<uint64_t>(*idxOpt) >= it->second.structArrayLen) {
    if (emitDiag && !hadSubErr)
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
    recordSymbolRef(scopeId, {it->second.symbolId, base->loc, base->name,
                              it->second.width, false});
    rs.matched = true;
    if (it->second.isPoisoned)
      return rs;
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
    return resolveIndexedStructElem(base, scopeId, emitDiag);
  }
  return rs;
}

void ModuleElaborator::reportInvalidMemberAccessBase(const ExprAST *e,
                                                     const ExprAST *base,
                                                     unsigned scopeId) {
  if (base->kind != ExprAST::Kind::Ident) {
    diag_.error("E4016", "sema", e->loc,
                "member access target is neither a struct nor a submodule");
    return;
  }
  std::string bFq = qualify(scopeId, base->name);
  auto bIt = syms_.find(bFq);
  if (bIt == syms_.end()) {
    diag_.error("E4021", "sema", base->loc,
                "undeclared identifier '" + base->name + "'");
    return;
  }
  if (!bIt->second.isPoisoned) {
    recordSymbolRef(scopeId, {bIt->second.symbolId, base->loc, base->name,
                              bIt->second.width, false});
    diag_.error("E4016", "sema", e->loc,
                "signal '" + base->name + "' has no members");
  }
}

// Returns canonical wire/port symbol fq if `e` resolves to a direct scalar / member / child port
std::optional<std::string> ModuleElaborator::resolveMemberAccessFq(
    const ExprAST *e, unsigned scopeId, bool emitDiag) {
  if (!e || e->kind != ExprAST::Kind::MemberAccess || e->children.empty())
    return std::nullopt;
  const ExprAST *base = e->children[0].get();

  auto rc = tryResolveChildExpr(base, scopeId, emitDiag);
  if (rc.poisoned)
    return std::nullopt;
  if (rc.valid) {
    std::string memberFq = rc.instPrefix + "__" + e->name;
    auto mit = syms_.find(memberFq);
    if (mit == syms_.end()) {
      if (emitDiag && !rc.decl->hasParseError) {
        addReq("NSX-5.3-002");
        diag_.error("E4021", "sema", e->loc,
                    "child module '" + rc.decl->name + "' has no member '" +
                        e->name + "'");
      }
      return std::nullopt;
    }
    recordSymbolRef(scopeId, {mit->second.symbolId, e->loc, e->name,
                              mit->second.width, false});
    return memberFq;
  }

  auto rs = tryResolveStructElem(base, scopeId, emitDiag);
  if (rs.matched) {
    if (!rs.valid)
      return std::nullopt;
    const auto *ml = rs.layout->findMember(e->name);
    if (!ml) {
      if (emitDiag && !rs.layout->hasParseError &&
          !rs.layout->poisonedMembers.count(e->name)) {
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
    recordSymbolRef(scopeId, {ml->symbolId, e->loc, e->name, ml->width, false});
    return rs.elemFq + "__m__" + ml->name;
  }

  if (config_.compatMode == CompatMode::Nsl &&
      base->kind == ExprAST::Kind::Call && !tryGetCompatStructCast(base)) {
    return resolveCompatCallMemberFq(e, base, scopeId, emitDiag);
  }

  if (emitDiag && base->kind != ExprAST::Kind::Error)
    reportInvalidMemberAccessBase(e, base, scopeId);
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
    if (emitDiag && !rc.decl->hasParseError) {
      addReq("NSX-5.3-002");
      diag_.error("E4021", "sema", ma->loc,
                  "child module '" + rc.decl->name +
                      "' has no 'func_in' port '" + ma->name + "'");
    }
    return std::nullopt;
  }
  recordSymbolRef(scopeId, {it->second.symbolId, ma->loc, ma->name, 1, false});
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
  SourceLoc fnLoc = callE->callee ? callE->callee->loc : callE->loc;
  std::string fq = qualify(scopeId, fnName);
  auto it = syms_.find(fq);
  if (it == syms_.end()) {
    if (emitDiag)
      diag_.error("E4021", "sema", callE->loc,
                  "undeclared control port '" + fnName + "'");
    return std::nullopt;
  }
  recordSymbolRef(scopeId, {it->second.symbolId, fnLoc, fnName, 1, false});
  if (it->second.isPoisoned)
    return std::nullopt;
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
