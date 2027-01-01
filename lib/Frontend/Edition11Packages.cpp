// SPDX-License-Identifier: Apache-2.0
#include "Edition11Internal.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::ed11_detail {

namespace {

bool itemHasNonEmptyPkg11(const SourceUnitAST &unit,
                          SourceUnitAST::TopItemKind kind, size_t idx,
                          std::string &pkgOut) {
  switch (kind) {
  case SourceUnitAST::TopItemKind::Import:
    pkgOut = unit.imports[idx].packageName;
    break;
  case SourceUnitAST::TopItemKind::Enum:
    pkgOut = unit.enums[idx].packageName;
    break;
  case SourceUnitAST::TopItemKind::Const:
    pkgOut = unit.topConsts[idx].packageName;
    break;
  case SourceUnitAST::TopItemKind::ConstFunc:
    pkgOut = unit.constFuncs[idx].packageName;
    break;
  case SourceUnitAST::TopItemKind::Struct:
    pkgOut = unit.structs[idx].packageName;
    break;
  case SourceUnitAST::TopItemKind::Param:
    pkgOut = unit.topParams[idx].packageName;
    break;
  case SourceUnitAST::TopItemKind::Declare:
    pkgOut = unit.declares[idx].packageName;
    break;
  case SourceUnitAST::TopItemKind::Module:
    pkgOut = unit.modules[idx].packageName;
    break;
  }
  return !pkgOut.empty();
}

struct PkgSymInfo11 {
  std::string pkg;
  std::string origName;
  std::string canonName;
  SourceLoc loc;
  bool isPub = false;
  bool hasDeclare = false;
  bool declareIsPub = false;
  bool hasModule = false;
  bool moduleIsPub = false;
  bool isNonDeclMod = false;
};

struct ImportedBinding11 {
  std::string pkg;
  std::string origName;
  std::string canonName;
  SourceLoc importLoc;
};

struct PkgFileScope11 {
  std::string pkg;
  std::string file;
  std::unordered_map<std::string, std::string> visibleMap;
  std::unordered_set<std::string> shadowedNames;
};

std::string normalizePkg11(const std::string &raw,
                           const std::string &fallbackPkg) {
  return raw.empty() ? fallbackPkg : raw;
}

class Edition11PackageResolver {
public:
  Edition11PackageResolver(const SourceUnitAST &unit,
                           const CompileConfig &config, DiagnosticEngine &diag,
                           std::vector<std::string> &reqIds)
      : unit_(unit), config_(config), diag_(diag), reqIds_(reqIds) {}

  SourceUnitAST run();

private:
  const SourceUnitAST &unit_;
  const CompileConfig &config_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;

  std::string rootPkg_;
  std::unordered_set<std::string> knownPkgs_;
  std::unordered_set<std::string> usedCanonNames_;
  std::unordered_map<std::string,
                     std::unordered_map<std::string, PkgSymInfo11>>
      pkgSymbols_;
  std::unordered_map<std::string,
                     std::unordered_map<std::string, ImportedBinding11>>
      fileImports_;

  void addReq(const char *id) { reqIds_.emplace_back(id); }

  std::string determineRootPackage() const;
  void emitTopItemByKey(SourceUnitAST::TopItemKind kind, size_t idx,
                        SourceUnitAST &out);
  void registerGeneralSym(const std::string &pkg, const std::string &name,
                          bool isPub, const SourceLoc &loc);
  void registerDeclareSym(const DeclareAST &d);
  void registerModuleSym(const ModuleAST &m);
  void finalizeOneSymVisibility(PkgSymInfo11 &info);
  void finalizeNonRootPackageSymbols(const std::string &pkg);
  void finalizePackageSymbolVisibilityAndMangling();
  void indexAllPackagesAndSymbols();

  bool bindSingleImportedSymbol(
      const ImportDeclAST &imp, const std::string &ownPkg,
      const PkgSymInfo11 &targetSym, const SourceLoc &errLoc,
      std::unordered_map<std::string, ImportedBinding11> &fMap);
  void resolveSingleOrGroupImport(
      const ImportDeclAST &imp, const std::string &ownPkg,
      const std::unordered_map<std::string, PkgSymInfo11> &targetTable,
      std::unordered_map<std::string, ImportedBinding11> &fMap);
  void resolveGlobImport(
      const ImportDeclAST &imp, const std::string &ownPkg,
      const std::unordered_map<std::string, PkgSymInfo11> &targetTable,
      std::unordered_map<std::string, ImportedBinding11> &fMap);
  void resolveAllImports();

  PkgFileScope11 buildScope(const std::string &rawPkg,
                            const std::string &file) const;
  std::string resolveRef(const std::string &ident, const SourceLoc &loc,
                         const PkgFileScope11 &scope, bool reportForeign);

  GenericArgAST rewriteGenericArg(const GenericArgAST &arg,
                                  const PkgFileScope11 &scope);
  std::vector<GenericArgAST>
  rewriteGenericArgs(const std::vector<GenericArgAST> &args,
                     const PkgFileScope11 &scope);
  void addGenericParamsToShadow(const std::vector<GenericParamAST> &gps,
                                PkgFileScope11 &scope);
  std::vector<GenericParamAST>
  rewriteGenericParams(const std::vector<GenericParamAST> &params,
                       PkgFileScope11 &scope);

  TypeSpec11AST rewriteTypeSpec(const TypeSpec11AST &ts,
                                const PkgFileScope11 &scope);
  ConstDeclAST rewriteConstDecl(const ConstDeclAST &cd,
                                const PkgFileScope11 &scope,
                                const std::string &canonName);
  EnumDefAST rewriteEnumDef(const EnumDefAST &ed);
  StructMemberAST rewriteStructMember(const StructMemberAST &m,
                                      const PkgFileScope11 &scope);
  void rewriteStructBodyItems(const std::vector<StructBodyItemAST> &items,
                              const PkgFileScope11 &scope,
                              std::vector<StructBodyItemAST> &out);
  StructDefAST rewriteStructDef(const StructDefAST &sd);
  ConstFuncDefAST rewriteConstFuncDef(const ConstFuncDefAST &fn,
                                      const PkgFileScope11 &outerScope,
                                      const std::string &canonName);

  PortDeclAST rewritePortDecl(const PortDeclAST &p,
                              const PkgFileScope11 &scope);
  ControlPortDeclAST rewriteControlPort(const ControlPortDeclAST &cp,
                                        PkgFileScope11 &scope);
  ParamDeclAST rewriteParamDecl(const ParamDeclAST &pr,
                                PkgFileScope11 &scope,
                                const std::string &canonName);
  void rewriteDeclareItems(const std::vector<DeclareBodyItemAST> &items,
                           PkgFileScope11 &scope,
                           std::vector<DeclareBodyItemAST> &out);
  DeclareAST rewriteDeclare(const DeclareAST &d);
  void collectInheritedDeclareShadowNames(const ModuleAST &m,
                                          PkgFileScope11 &scope) const;
  ModuleAST rewriteModule(const ModuleAST &m);

  void rewriteRegDeclList(const std::vector<RegDeclAST> &src,
                          PkgFileScope11 &scope, std::vector<RegDeclAST> &dst);
  void rewriteMemDeclList(const std::vector<MemDeclAST> &src,
                          PkgFileScope11 &scope, std::vector<MemDeclAST> &dst);
  void rewriteStructVarDecl(const StructVarDeclAST &sv, PkgFileScope11 &scope,
                            StructVarDeclAST &out);
  void rewriteSubmoduleDecl(const SubmodDeclAST &sm, PkgFileScope11 &scope,
                            SubmodDeclAST &out);
  void rewriteDeclItem(const DeclItemAST &di, PkgFileScope11 &scope,
                       DeclItemAST &out);

  std::unique_ptr<StmtAST> rewriteStmt(const StmtAST *st,
                                       PkgFileScope11 &scope);
  void rewriteStmtExprs(const StmtAST *st, const PkgFileScope11 &scope,
                        StmtAST &ns);
  void rewriteStmtChildren(const StmtAST *st, PkgFileScope11 &scope,
                           StmtAST &ns);

  std::unique_ptr<PatternAST> rewritePattern(const PatternAST *pat,
                                             const PkgFileScope11 &scope);
  std::unique_ptr<ExprAST> rewriteExpr(const ExprAST *e,
                                       const PkgFileScope11 &scope);
};

std::string Edition11PackageResolver::determineRootPackage() const {
  if (!unit_.imports.empty()) {
    std::unordered_set<std::string> importedPkgs;
    for (const auto &imp : unit_.imports) {
      if (!imp.targetPackage.empty())
        importedPkgs.insert(imp.targetPackage);
    }
    std::string unimportedImporter;
    std::string lastImporter;
    for (const auto &imp : unit_.imports) {
      if (imp.packageName.empty())
        continue;
      lastImporter = imp.packageName;
      if (importedPkgs.count(imp.packageName) == 0)
        unimportedImporter = imp.packageName;
    }
    if (!unimportedImporter.empty())
      return unimportedImporter;
    if (!lastImporter.empty())
      return lastImporter;
  }
  std::string lastPkg;
  for (const auto &[kind, idx] : unit_.order) {
    std::string pkg;
    if (itemHasNonEmptyPkg11(unit_, kind, idx, pkg))
      lastPkg = std::move(pkg);
  }
  return lastPkg.empty() ? std::string("root") : lastPkg;
}

void Edition11PackageResolver::registerGeneralSym(const std::string &pkg,
                                                  const std::string &name,
                                                  bool isPub,
                                                  const SourceLoc &loc) {
  if (name.empty() || name == "<invalid>")
    return;
  knownPkgs_.insert(pkg);
  auto &table = pkgSymbols_[pkg];
  auto [it, inserted] = table.emplace(name, PkgSymInfo11{});
  if (inserted) {
    it->second.pkg = pkg;
    it->second.origName = name;
    it->second.loc = loc;
  }
  it->second.isNonDeclMod = true;
  if (isPub)
    it->second.isPub = true;
}

void Edition11PackageResolver::registerDeclareSym(const DeclareAST &d) {
  if (d.name.empty() || d.name == "<invalid>")
    return;
  std::string pkg = normalizePkg11(d.packageName, rootPkg_);
  knownPkgs_.insert(pkg);
  auto &table = pkgSymbols_[pkg];
  auto [it, inserted] = table.emplace(d.name, PkgSymInfo11{});
  if (inserted) {
    it->second.pkg = pkg;
    it->second.origName = d.name;
    it->second.loc = d.loc;
  }
  it->second.hasDeclare = true;
  if (d.isPub)
    it->second.declareIsPub = true;
}

void Edition11PackageResolver::registerModuleSym(const ModuleAST &m) {
  if (m.name.empty() || m.name == "<invalid>")
    return;
  std::string pkg = normalizePkg11(m.packageName, rootPkg_);
  knownPkgs_.insert(pkg);
  auto &table = pkgSymbols_[pkg];
  auto [it, inserted] = table.emplace(m.name, PkgSymInfo11{});
  if (inserted) {
    it->second.pkg = pkg;
    it->second.origName = m.name;
    it->second.loc = m.loc;
  }
  it->second.hasModule = true;
  if (m.isPub)
    it->second.moduleIsPub = true;
}

void Edition11PackageResolver::finalizeOneSymVisibility(PkgSymInfo11 &info) {
  if (!info.isNonDeclMod)
    info.isPub = info.hasDeclare ? info.declareIsPub : info.moduleIsPub;
  if (info.isPub)
    addReq("NSX-8.10-002");
}

void Edition11PackageResolver::finalizeNonRootPackageSymbols(
    const std::string &pkg) {
  auto pit = pkgSymbols_.find(pkg);
  if (pit == pkgSymbols_.end())
    return;
  std::vector<std::string> symNames;
  symNames.reserve(pit->second.size());
  for (const auto &[sn, _] : pit->second)
    symNames.push_back(sn);
  std::sort(symNames.begin(), symNames.end());
  for (const auto &sn : symNames) {
    auto &info = pit->second.at(sn);
    finalizeOneSymVisibility(info);
    info.canonName = mangleNsl11Ident(pkg, sn, &usedCanonNames_);
  }
}

void Edition11PackageResolver::finalizePackageSymbolVisibilityAndMangling() {
  usedCanonNames_.insert(config_.clockName);
  usedCanonNames_.insert(config_.resetName);
  auto rootIt = pkgSymbols_.find(rootPkg_);
  if (rootIt != pkgSymbols_.end()) {
    for (auto &[symName, info] : rootIt->second) {
      finalizeOneSymVisibility(info);
      info.canonName = symName;
      usedCanonNames_.insert(symName);
    }
  }
  std::vector<std::string> sortedPkgs(knownPkgs_.begin(), knownPkgs_.end());
  std::sort(sortedPkgs.begin(), sortedPkgs.end());
  for (const auto &pkg : sortedPkgs) {
    if (pkg != rootPkg_)
      finalizeNonRootPackageSymbols(pkg);
  }
}

// @req NSX-8.10-001
void Edition11PackageResolver::indexAllPackagesAndSymbols() {
  addReq("NSX-8.10-001");
  rootPkg_ = determineRootPackage();
  knownPkgs_.insert(rootPkg_);
  for (const auto &imp : unit_.imports)
    knownPkgs_.insert(normalizePkg11(imp.packageName, rootPkg_));
  for (const auto &ed : unit_.enums) {
    registerGeneralSym(normalizePkg11(ed.packageName, rootPkg_), ed.name,
                       ed.isPub, ed.loc);
  }
  for (const auto &cd : unit_.topConsts) {
    registerGeneralSym(normalizePkg11(cd.packageName, rootPkg_), cd.name,
                       cd.isPub, cd.loc);
  }
  for (const auto &fn : unit_.constFuncs) {
    registerGeneralSym(normalizePkg11(fn.packageName, rootPkg_), fn.name,
                       fn.isPub, fn.loc);
  }
  for (const auto &sd : unit_.structs) {
    registerGeneralSym(normalizePkg11(sd.packageName, rootPkg_), sd.name,
                       sd.isPub, sd.loc);
  }
  for (const auto &pr : unit_.topParams) {
    registerGeneralSym(normalizePkg11(pr.packageName, rootPkg_), pr.name,
                       /*isPub=*/true, pr.loc);
  }
  for (const auto &d : unit_.declares)
    registerDeclareSym(d);
  for (const auto &m : unit_.modules)
    registerModuleSym(m);
  finalizePackageSymbolVisibilityAndMangling();
}

// @req NSX-8.10-002
// @req NSX-8.10-003
// @req NSX-8.10-004
bool Edition11PackageResolver::bindSingleImportedSymbol(
    const ImportDeclAST &imp, const std::string &ownPkg,
    const PkgSymInfo11 &targetSym, const SourceLoc &errLoc,
    std::unordered_map<std::string, ImportedBinding11> &fMap) {
  if (imp.targetPackage != ownPkg && !targetSym.isPub) {
    addReq("NSX-8.10-002");
    diag_.error("E4038", "sema", errLoc,
                "symbol '" + targetSym.origName + "' in package '" +
                    imp.targetPackage + "' is private (missing 'pub')",
                "NSX-8.10-002");
    return false;
  }
  if (imp.targetPackage == ownPkg) {
    addReq("NSX-8.10-004");
    return true;
  }
  auto ownPit = pkgSymbols_.find(ownPkg);
  if (ownPit != pkgSymbols_.end() &&
      ownPit->second.count(targetSym.origName) > 0) {
    addReq("NSX-8.10-004");
    diag_.error("E4038", "sema", errLoc,
                "imported symbol '" + imp.targetPackage +
                    "::" + targetSym.origName +
                    "' conflicts with top-level declaration in package '" +
                    ownPkg + "'",
                "NSX-8.10-004");
    return false;
  }
  auto [it, inserted] = fMap.emplace(
      targetSym.origName,
      ImportedBinding11{imp.targetPackage, targetSym.origName,
                        targetSym.canonName, errLoc});
  if (!inserted) {
    addReq("NSX-8.10-004");
    if (it->second.pkg != imp.targetPackage ||
        it->second.origName != targetSym.origName) {
      diag_.error("E4038", "sema", errLoc,
                  "imported symbol '" + imp.targetPackage +
                      "::" + targetSym.origName +
                      "' conflicts with imported symbol '" + it->second.pkg +
                      "::" + it->second.origName + "'",
                  "NSX-8.10-004");
      return false;
    }
  }
  return true;
}

void Edition11PackageResolver::resolveSingleOrGroupImport(
    const ImportDeclAST &imp, const std::string &ownPkg,
    const std::unordered_map<std::string, PkgSymInfo11> &targetTable,
    std::unordered_map<std::string, ImportedBinding11> &fMap) {
  for (size_t i = 0; i < imp.symbols.size(); ++i) {
    const std::string &sym = imp.symbols[i];
    if (sym.empty() || sym == "<invalid>")
      continue;
    const SourceLoc &sLoc =
        (i < imp.symbolLocs.size()) ? imp.symbolLocs[i] : imp.loc;
    auto sit = targetTable.find(sym);
    if (sit == targetTable.end()) {
      diag_.error("E4038", "sema", sLoc,
                  "package '" + imp.targetPackage + "' has no symbol '" + sym +
                      "'",
                  "NSX-8.10-003");
      continue;
    }
    (void)bindSingleImportedSymbol(imp, ownPkg, sit->second, sLoc, fMap);
  }
}

void Edition11PackageResolver::resolveGlobImport(
    const ImportDeclAST &imp, const std::string &ownPkg,
    const std::unordered_map<std::string, PkgSymInfo11> &targetTable,
    std::unordered_map<std::string, ImportedBinding11> &fMap) {
  std::vector<std::string> pubNames;
  for (const auto &[sn, info] : targetTable) {
    if (info.isPub)
      pubNames.push_back(sn);
  }
  std::sort(pubNames.begin(), pubNames.end());
  for (const auto &sn : pubNames) {
    (void)bindSingleImportedSymbol(imp, ownPkg, targetTable.at(sn), imp.loc,
                                   fMap);
  }
}

// @req NSX-8.10-003
void Edition11PackageResolver::resolveAllImports() {
  for (const auto &imp : unit_.imports) {
    addReq("NSX-8.10-003");
    if (imp.targetPackage.empty() || imp.targetPackage == "<invalid>")
      continue;
    if (knownPkgs_.count(imp.targetPackage) == 0) {
      diag_.error("E4038", "sema", imp.pkgLoc,
                  "unknown package '" + imp.targetPackage +
                      "' in 'import' declaration",
                  "NSX-8.10-003");
      continue;
    }
    std::string ownPkg = normalizePkg11(imp.packageName, rootPkg_);
    auto &fMap = fileImports_[imp.loc.file];
    const auto &targetTable = pkgSymbols_[imp.targetPackage];
    if (imp.isGlob)
      resolveGlobImport(imp, ownPkg, targetTable, fMap);
    else
      resolveSingleOrGroupImport(imp, ownPkg, targetTable, fMap);
  }
}

PkgFileScope11 Edition11PackageResolver::buildScope(
    const std::string &rawPkg, const std::string &file) const {
  PkgFileScope11 sc;
  sc.pkg = normalizePkg11(rawPkg, rootPkg_);
  sc.file = file;
  sc.shadowedNames.insert(config_.clockName);
  sc.shadowedNames.insert(config_.resetName);
  auto pit = pkgSymbols_.find(sc.pkg);
  if (pit != pkgSymbols_.end()) {
    for (const auto &[sn, info] : pit->second)
      sc.visibleMap[sn] = info.canonName;
  }
  auto fit = fileImports_.find(file);
  if (fit != fileImports_.end()) {
    for (const auto &[sn, bind] : fit->second)
      sc.visibleMap[sn] = bind.canonName;
  }
  return sc;
}

std::string Edition11PackageResolver::resolveRef(const std::string &ident,
                                                 const SourceLoc &loc,
                                                 const PkgFileScope11 &scope,
                                                 bool reportForeign) {
  if (ident.empty() || ident == "<invalid>" ||
      scope.shadowedNames.count(ident) > 0) {
    return ident;
  }
  auto vit = scope.visibleMap.find(ident);
  if (vit != scope.visibleMap.end())
    return vit->second;
  if (!reportForeign)
    return ident;

  std::vector<std::string> sortedPkgs(knownPkgs_.begin(), knownPkgs_.end());
  std::sort(sortedPkgs.begin(), sortedPkgs.end());
  for (const auto &otherPkg : sortedPkgs) {
    if (otherPkg == scope.pkg)
      continue;
    auto pit = pkgSymbols_.find(otherPkg);
    if (pit == pkgSymbols_.end())
      continue;
    auto sit = pit->second.find(ident);
    if (sit == pit->second.end())
      continue;
    if (!sit->second.isPub) {
      addReq("NSX-8.10-002");
      std::string msg = "symbol '";
      msg.append(ident);
      msg.append("' in package '");
      msg.append(otherPkg);
      msg.append("' is private (missing 'pub')");
      diag_.error("E4038", "sema", loc, msg, "NSX-8.10-002");
    } else {
      addReq("NSX-8.10-003");
      std::string msg = "symbol '";
      msg.append(ident);
      msg.append("' from package '");
      msg.append(otherPkg);
      msg.append("' is not imported in this file (add 'import ");
      msg.append(otherPkg);
      msg.append("::");
      msg.append(ident);
      msg.append(";)'");
      diag_.error("E4038", "sema", loc, msg, "NSX-8.10-003");
    }
    return ident;
  }
  return ident;
}

GenericArgAST Edition11PackageResolver::rewriteGenericArg(
    const GenericArgAST &arg, const PkgFileScope11 &scope) {
  GenericArgAST out;
  out.paramName = arg.paramName;
  out.loc = arg.loc;
  out.isBracketBits = arg.isBracketBits;
  if (arg.widthExpr)
    out.widthExpr = rewriteExpr(arg.widthExpr.get(), scope);
  if (!arg.targetName.empty()) {
    out.targetName =
        resolveRef(arg.targetName, arg.loc, scope, /*reportForeign=*/true);
  }
  out.subArgs = rewriteGenericArgs(arg.subArgs, scope);
  if (arg.expr) {
    out.expr = rewriteExpr(arg.expr.get(), scope);
    if (out.expr && out.expr->kind == ExprAST::Kind::Ident &&
        out.expr->genericArgs.empty()) {
      out.targetName = out.expr->name;
    }
  }
  return out;
}

std::vector<GenericArgAST> Edition11PackageResolver::rewriteGenericArgs(
    const std::vector<GenericArgAST> &args, const PkgFileScope11 &scope) {
  std::vector<GenericArgAST> out;
  out.reserve(args.size());
  for (const auto &a : args)
    out.push_back(rewriteGenericArg(a, scope));
  return out;
}

void Edition11PackageResolver::addGenericParamsToShadow(
    const std::vector<GenericParamAST> &gps, PkgFileScope11 &scope) {
  for (const auto &gp : gps)
    scope.shadowedNames.insert(gp.name);
}

std::vector<GenericParamAST> Edition11PackageResolver::rewriteGenericParams(
    const std::vector<GenericParamAST> &params, PkgFileScope11 &scope) {
  std::vector<GenericParamAST> out;
  out.reserve(params.size());
  for (const auto &gp : params) {
    GenericParamAST ngp;
    ngp.kind = gp.kind;
    ngp.name = gp.name;
    ngp.loc = gp.loc;
    ngp.protoLoc = gp.protoLoc;
    if (!gp.protoName.empty()) {
      ngp.protoName = resolveRef(gp.protoName, gp.protoLoc, scope,
                                 /*reportForeign=*/true);
    }
    ngp.protoArgs = rewriteGenericArgs(gp.protoArgs, scope);
    ngp.hasDefault = gp.hasDefault;
    ngp.defaultLoc = gp.defaultLoc;
    if (gp.hasDefault)
      ngp.defaultArg = rewriteGenericArg(gp.defaultArg, scope);
    scope.shadowedNames.insert(gp.name);
    out.push_back(std::move(ngp));
  }
  return out;
}

TypeSpec11AST Edition11PackageResolver::rewriteTypeSpec(
    const TypeSpec11AST &ts, const PkgFileScope11 &scope) {
  TypeSpec11AST out;
  out.isInteger = ts.isInteger;
  out.isBracketBits = ts.isBracketBits;
  out.loc = ts.loc;
  if (!ts.typeName.empty())
    out.typeName = resolveRef(ts.typeName, ts.loc, scope, true);
  out.genericArgs = rewriteGenericArgs(ts.genericArgs, scope);
  if (ts.widthExpr)
    out.widthExpr = rewriteExpr(ts.widthExpr.get(), scope);
  return out;
}

ConstDeclAST Edition11PackageResolver::rewriteConstDecl(
    const ConstDeclAST &cd, const PkgFileScope11 &scope,
    const std::string &canonName) {
  ConstDeclAST out;
  out.name = canonName;
  out.loc = cd.loc;
  out.isPub = cd.isPub;
  out.isIntegerType = cd.isIntegerType;
  out.hasExplicitWidth = cd.hasExplicitWidth;
  out.typeLoc = cd.typeLoc;
  out.widthLoc = cd.widthLoc;
  out.attrs = cd.attrs;
  if (!cd.typeName.empty())
    out.typeName = resolveRef(cd.typeName, cd.typeLoc, scope, true);
  out.typeGenericArgs = rewriteGenericArgs(cd.typeGenericArgs, scope);
  if (cd.widthExpr)
    out.widthExpr = rewriteExpr(cd.widthExpr.get(), scope);
  if (cd.valueExpr)
    out.valueExpr = rewriteExpr(cd.valueExpr.get(), scope);
  return out;
}

EnumDefAST Edition11PackageResolver::rewriteEnumDef(const EnumDefAST &ed) {
  std::string pkg = normalizePkg11(ed.packageName, rootPkg_);
  PkgFileScope11 sc = buildScope(pkg, ed.loc.file);
  EnumDefAST out;
  out.name = pkgSymbols_.at(pkg).at(ed.name).canonName;
  out.loc = ed.loc;
  out.isPub = ed.isPub;
  out.hasExplicitWidth = ed.hasExplicitWidth;
  out.widthLoc = ed.widthLoc;
  out.attrs = ed.attrs;
  out.hasParseError = ed.hasParseError;
  out.genericParams = rewriteGenericParams(ed.genericParams, sc);
  if (ed.widthExpr)
    out.widthExpr = rewriteExpr(ed.widthExpr.get(), sc);
  for (const auto &v : ed.variants) {
    EnumVariantAST nv;
    nv.name = v.name;
    nv.loc = v.loc;
    nv.hasExplicitValue = v.hasExplicitValue;
    if (v.valueExpr)
      nv.valueExpr = rewriteExpr(v.valueExpr.get(), sc);
    out.variants.push_back(std::move(nv));
  }
  return out;
}

StructMemberAST Edition11PackageResolver::rewriteStructMember(
    const StructMemberAST &m, const PkgFileScope11 &scope) {
  StructMemberAST out;
  out.name = m.name;
  out.loc = m.loc;
  out.typeLoc = m.typeLoc;
  out.hasPrefixWidth = m.hasPrefixWidth;
  out.widthLoc = m.widthLoc;
  out.arrayCountLoc = m.arrayCountLoc;
  if (!m.typeName.empty())
    out.typeName = resolveRef(m.typeName, m.typeLoc, scope, true);
  out.typeGenericArgs = rewriteGenericArgs(m.typeGenericArgs, scope);
  if (m.widthExpr)
    out.widthExpr = rewriteExpr(m.widthExpr.get(), scope);
  if (m.arrayCountExpr)
    out.arrayCountExpr = rewriteExpr(m.arrayCountExpr.get(), scope);
  return out;
}

void Edition11PackageResolver::rewriteStructBodyItems(
    const std::vector<StructBodyItemAST> &items, const PkgFileScope11 &scope,
    std::vector<StructBodyItemAST> &out) {
  for (const auto &it : items) {
    StructBodyItemAST nit;
    nit.isConstIf = it.isConstIf;
    if (!it.isConstIf || !it.constIf) {
      nit.member = rewriteStructMember(it.member, scope);
      out.push_back(std::move(nit));
      continue;
    }
    nit.constIf = std::make_unique<ConstIfStructAST>();
    nit.constIf->loc = it.constIf->loc;
    nit.constIf->cond = rewriteExpr(it.constIf->cond.get(), scope);
    rewriteStructBodyItems(it.constIf->thenItems, scope,
                           nit.constIf->thenItems);
    rewriteStructBodyItems(it.constIf->elseItems, scope,
                           nit.constIf->elseItems);
    out.push_back(std::move(nit));
  }
}

StructDefAST
Edition11PackageResolver::rewriteStructDef(const StructDefAST &sd) {
  std::string pkg = normalizePkg11(sd.packageName, rootPkg_);
  PkgFileScope11 sc = buildScope(pkg, sd.loc.file);
  StructDefAST out;
  out.name = pkgSymbols_.at(pkg).at(sd.name).canonName;
  out.loc = sd.loc;
  out.isPub = sd.isPub;
  out.attrs = sd.attrs;
  out.poisonedNames = sd.poisonedNames;
  out.hasParseError = sd.hasParseError;
  out.genericParams = rewriteGenericParams(sd.genericParams, sc);
  for (const auto &m : sd.members)
    out.members.push_back(rewriteStructMember(m, sc));
  rewriteStructBodyItems(sd.bodyItems, sc, out.bodyItems);
  return out;
}

ConstFuncDefAST Edition11PackageResolver::rewriteConstFuncDef(
    const ConstFuncDefAST &fn, const PkgFileScope11 &outerScope,
    const std::string &canonName) {
  PkgFileScope11 sc = outerScope;
  ConstFuncDefAST out;
  out.name = canonName;
  out.loc = fn.loc;
  out.isPub = fn.isPub;
  out.attrs = fn.attrs;
  out.hasParseError = fn.hasParseError;
  out.genericParams = rewriteGenericParams(fn.genericParams, sc);
  for (const auto &prm : fn.params) {
    ConstFuncParamAST np;
    np.name = prm.name;
    np.loc = prm.loc;
    np.type = rewriteTypeSpec(prm.type, sc);
    out.params.push_back(std::move(np));
  }
  out.returnType = rewriteTypeSpec(fn.returnType, sc);
  for (const auto &prm : fn.params)
    sc.shadowedNames.insert(prm.name);
  for (const auto &st : fn.stmts)
    out.stmts.push_back(rewriteStmt(st.get(), sc));
  return out;
}

PortDeclAST Edition11PackageResolver::rewritePortDecl(
    const PortDeclAST &p, const PkgFileScope11 &scope) {
  PortDeclAST out;
  out.dir = p.dir;
  out.typeLoc = p.typeLoc;
  out.hasPrefixWidth = p.hasPrefixWidth;
  out.prefixWidthLoc = p.prefixWidthLoc;
  if (!p.typeName.empty())
    out.typeName = resolveRef(p.typeName, p.typeLoc, scope, true);
  out.typeGenericArgs = rewriteGenericArgs(p.typeGenericArgs, scope);
  if (p.prefixWidthExpr)
    out.prefixWidthExpr = rewriteExpr(p.prefixWidthExpr.get(), scope);
  for (const auto &s : p.signals) {
    out.signals.push_back(copySignalDeclMeta11(
        s, s.widthExpr ? rewriteExpr(s.widthExpr.get(), scope) : nullptr,
        s.arrayCountExpr ? rewriteExpr(s.arrayCountExpr.get(), scope)
                         : nullptr));
  }
  return out;
}

ControlPortDeclAST Edition11PackageResolver::rewriteControlPort(
    const ControlPortDeclAST &cp, PkgFileScope11 &scope) {
  ControlPortDeclAST out = cp;
  if (cp.arrayCountExpr) {
    auto te = rewriteExpr(cp.arrayCountExpr.get(), scope);
    out.arrayCountExpr = std::shared_ptr<ExprAST>(std::move(te));
  }
  scope.shadowedNames.insert(cp.name);
  return out;
}

ParamDeclAST Edition11PackageResolver::rewriteParamDecl(
    const ParamDeclAST &pr, PkgFileScope11 &scope,
    const std::string &canonName) {
  ParamDeclAST out;
  out.isString = pr.isString;
  out.name = canonName;
  out.loc = pr.loc;
  out.hasDefault = pr.hasDefault;
  out.defaultStr = pr.defaultStr;
  out.defaultLoc = pr.defaultLoc;
  if (pr.defaultIntExpr)
    out.defaultIntExpr = rewriteExpr(pr.defaultIntExpr.get(), scope);
  scope.shadowedNames.insert(pr.name);
  return out;
}

void Edition11PackageResolver::rewriteDeclareItems(
    const std::vector<DeclareBodyItemAST> &items, PkgFileScope11 &scope,
    std::vector<DeclareBodyItemAST> &out) {
  for (const auto &bi : items) {
    DeclareBodyItemAST nbi;
    nbi.kind = bi.kind;
    if (bi.kind == DeclareBodyItemAST::Kind::Port) {
      nbi.port = rewritePortDecl(bi.port, scope);
      for (const auto &s : bi.port.signals)
        scope.shadowedNames.insert(s.name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::ControlPort) {
      for (const auto &cp : bi.controlPorts)
        nbi.controlPorts.push_back(rewriteControlPort(cp, scope));
    } else if (bi.kind == DeclareBodyItemAST::Kind::Param) {
      for (const auto &pr : bi.params)
        nbi.params.push_back(rewriteParamDecl(pr, scope, pr.name));
    } else if (bi.kind == DeclareBodyItemAST::Kind::Const) {
      nbi.constDecl =
          rewriteConstDecl(bi.constDecl, scope, bi.constDecl.name);
      scope.shadowedNames.insert(bi.constDecl.name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::ConstFunc && bi.constFunc) {
      nbi.constFunc = std::make_unique<ConstFuncDefAST>(
          rewriteConstFuncDef(*bi.constFunc, scope, bi.constFunc->name));
      scope.shadowedNames.insert(bi.constFunc->name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::ConstIf && bi.constIf) {
      nbi.constIf = std::make_unique<ConstIfDeclareAST>();
      nbi.constIf->loc = bi.constIf->loc;
      nbi.constIf->cond = rewriteExpr(bi.constIf->cond.get(), scope);
      rewriteDeclareItems(bi.constIf->thenItems, scope,
                          nbi.constIf->thenItems);
      rewriteDeclareItems(bi.constIf->elseItems, scope,
                          nbi.constIf->elseItems);
    }
    out.push_back(std::move(nbi));
  }
}

DeclareAST Edition11PackageResolver::rewriteDeclare(const DeclareAST &d) {
  std::string pkg = normalizePkg11(d.packageName, rootPkg_);
  PkgFileScope11 sc = buildScope(pkg, d.loc.file);
  std::string cname = (d.name == "<invalid>")
                          ? d.name
                          : pkgSymbols_.at(pkg).at(d.name).canonName;
  DeclareAST out = copyDeclareHeader11(d, cname);
  out.genericParams = rewriteGenericParams(d.genericParams, sc);
  for (const auto &pr : d.params)
    out.params.push_back(rewriteParamDecl(pr, sc, pr.name));
  for (const auto &p : d.ports) {
    out.ports.push_back(rewritePortDecl(p, sc));
    for (const auto &s : p.signals)
      sc.shadowedNames.insert(s.name);
  }
  for (const auto &cp : d.controlPorts)
    out.controlPorts.push_back(rewriteControlPort(cp, sc));
  rewriteDeclareItems(d.bodyItems, sc, out.bodyItems);
  return out;
}

namespace {

void collectShadowNamesFromDeclareItems11(
    const std::vector<DeclareBodyItemAST> &items,
    std::unordered_set<std::string> &out) {
  for (const auto &bi : items) {
    if (bi.kind == DeclareBodyItemAST::Kind::Port) {
      for (const auto &s : bi.port.signals)
        out.insert(s.name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::ControlPort) {
      for (const auto &cp : bi.controlPorts)
        out.insert(cp.name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::Param) {
      for (const auto &pr : bi.params)
        out.insert(pr.name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::Const) {
      out.insert(bi.constDecl.name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::ConstFunc && bi.constFunc) {
      out.insert(bi.constFunc->name);
    } else if (bi.kind == DeclareBodyItemAST::Kind::ConstIf && bi.constIf) {
      collectShadowNamesFromDeclareItems11(bi.constIf->thenItems, out);
      collectShadowNamesFromDeclareItems11(bi.constIf->elseItems, out);
    }
  }
}

void insertAllDeclareShadowNames11(const DeclareAST &d,
                                   std::unordered_set<std::string> &out) {
  for (const auto &gp : d.genericParams)
    out.insert(gp.name);
  for (const auto &pr : d.params)
    out.insert(pr.name);
  for (const auto &p : d.ports) {
    for (const auto &s : p.signals)
      out.insert(s.name);
  }
  for (const auto &cp : d.controlPorts)
    out.insert(cp.name);
  collectShadowNamesFromDeclareItems11(d.bodyItems, out);
}

} // namespace

void Edition11PackageResolver::collectInheritedDeclareShadowNames(
    const ModuleAST &m, PkgFileScope11 &scope) const {
  std::string targetCanon;
  if (!m.protoName.empty()) {
    auto it = scope.visibleMap.find(m.protoName);
    if (it != scope.visibleMap.end())
      targetCanon = it->second;
  } else if (auto pit = pkgSymbols_.find(scope.pkg); pit != pkgSymbols_.end()) {
    if (auto sit = pit->second.find(m.name); sit != pit->second.end())
      targetCanon = sit->second.canonName;
  }
  if (targetCanon.empty())
    return;
  for (const auto &d : unit_.declares) {
    std::string dpkg = normalizePkg11(d.packageName, rootPkg_);
    auto pit = pkgSymbols_.find(dpkg);
    if (pit == pkgSymbols_.end())
      continue;
    auto sit = pit->second.find(d.name);
    if (sit != pit->second.end() && sit->second.canonName == targetCanon) {
      insertAllDeclareShadowNames11(d, scope.shadowedNames);
      return;
    }
  }
}

ModuleAST Edition11PackageResolver::rewriteModule(const ModuleAST &m) {
  std::string pkg = normalizePkg11(m.packageName, rootPkg_);
  PkgFileScope11 sc = buildScope(pkg, m.loc.file);
  ModuleAST out;
  out.name = (m.name == "<invalid>")
                 ? m.name
                 : pkgSymbols_.at(pkg).at(m.name).canonName;
  out.loc = m.loc;
  out.endLoc = m.endLoc;
  out.isPub = m.isPub;
  out.attrs = m.attrs;
  out.protoLoc = m.protoLoc;
  out.poisonedNames = m.poisonedNames;
  out.hasParseError = m.hasParseError;
  out.hasCloseBrace = m.hasCloseBrace;
  out.isEdition11 = m.isEdition11;
  out.genericParams = rewriteGenericParams(m.genericParams, sc);
  if (!m.protoName.empty()) {
    out.protoName =
        resolveRef(m.protoName, m.protoLoc, sc, /*reportForeign=*/true);
    out.protoArgs = rewriteGenericArgs(m.protoArgs, sc);
  }
  collectInheritedDeclareShadowNames(m, sc);
  addGenericParamsToShadow(out.genericParams, sc);
  for (const auto &di : m.decls) {
    DeclItemAST ndi;
    rewriteDeclItem(di, sc, ndi);
    out.decls.push_back(std::move(ndi));
  }
  for (const auto &st : m.stmts)
    out.stmts.push_back(rewriteStmt(st.get(), sc));
  return out;
}

void Edition11PackageResolver::rewriteRegDeclList(
    const std::vector<RegDeclAST> &src, PkgFileScope11 &scope,
    std::vector<RegDeclAST> &dst) {
  for (const auto &r : src) {
    RegDeclAST nr;
    nr.sig = copySignalDeclMeta11(
        r.sig,
        r.sig.widthExpr ? rewriteExpr(r.sig.widthExpr.get(), scope) : nullptr,
        r.sig.arrayCountExpr ? rewriteExpr(r.sig.arrayCountExpr.get(), scope)
                             : nullptr);
    nr.hasInit = r.hasInit;
    nr.hasMemberInitList = r.hasMemberInitList;
    nr.initLoc = r.initLoc;
    if (r.initExpr)
      nr.initExpr = rewriteExpr(r.initExpr.get(), scope);
    for (const auto &iv : r.initVals)
      nr.initVals.push_back(rewriteExpr(iv.get(), scope));
    scope.shadowedNames.insert(r.sig.name);
    dst.push_back(std::move(nr));
  }
}

void Edition11PackageResolver::rewriteMemDeclList(
    const std::vector<MemDeclAST> &src, PkgFileScope11 &scope,
    std::vector<MemDeclAST> &dst) {
  for (const auto &m : src) {
    MemDeclAST nm;
    nm.name = m.name;
    nm.loc = m.loc;
    nm.elemTypeLoc = m.elemTypeLoc;
    nm.hasPrefixWidth = m.hasPrefixWidth;
    nm.prefixWidthLoc = m.prefixWidthLoc;
    nm.depthLoc = m.depthLoc;
    nm.widthLoc = m.widthLoc;
    nm.hasInit = m.hasInit;
    nm.initLoc = m.initLoc;
    if (!m.elemTypeName.empty())
      nm.elemTypeName = resolveRef(m.elemTypeName, m.elemTypeLoc, scope, true);
    nm.elemTypeGenericArgs = rewriteGenericArgs(m.elemTypeGenericArgs, scope);
    if (m.prefixWidthExpr)
      nm.prefixWidthExpr = rewriteExpr(m.prefixWidthExpr.get(), scope);
    if (m.depthExpr)
      nm.depthExpr = rewriteExpr(m.depthExpr.get(), scope);
    if (m.widthExpr)
      nm.widthExpr = rewriteExpr(m.widthExpr.get(), scope);
    for (const auto &iv : m.initVals)
      nm.initVals.push_back(rewriteExpr(iv.get(), scope));
    scope.shadowedNames.insert(m.name);
    dst.push_back(std::move(nm));
  }
}

void Edition11PackageResolver::rewriteStructVarDecl(
    const StructVarDeclAST &sv, PkgFileScope11 &scope, StructVarDeclAST &out) {
  out.typeLoc = sv.typeLoc;
  out.hasPrefixWidth = sv.hasPrefixWidth;
  out.prefixWidthLoc = sv.prefixWidthLoc;
  out.isReg = sv.isReg;
  out.isVariable = sv.isVariable;
  if (!sv.structName.empty())
    out.structName = resolveRef(sv.structName, sv.typeLoc, scope, true);
  out.typeGenericArgs = rewriteGenericArgs(sv.typeGenericArgs, scope);
  if (sv.prefixWidthExpr)
    out.prefixWidthExpr = rewriteExpr(sv.prefixWidthExpr.get(), scope);
  for (const auto &v : sv.vars) {
    StructVarItemAST nv;
    nv.name = v.name;
    nv.loc = v.loc;
    nv.countLoc = v.countLoc;
    nv.hasInit = v.hasInit;
    nv.hasMemberInitList = v.hasMemberInitList;
    nv.initLoc = v.initLoc;
    if (v.countExpr)
      nv.countExpr = rewriteExpr(v.countExpr.get(), scope);
    if (v.initExpr)
      nv.initExpr = rewriteExpr(v.initExpr.get(), scope);
    for (const auto &iv : v.initVals)
      nv.initVals.push_back(rewriteExpr(iv.get(), scope));
    scope.shadowedNames.insert(v.name);
    out.vars.push_back(std::move(nv));
  }
}

void Edition11PackageResolver::rewriteSubmoduleDecl(const SubmodDeclAST &sm,
                                                    PkgFileScope11 &scope,
                                                    SubmodDeclAST &out) {
  out.typeLoc = sm.typeLoc;
  out.moduleName = resolveRef(sm.moduleName, sm.typeLoc, scope, true);
  out.moduleGenericArgs = rewriteGenericArgs(sm.moduleGenericArgs, scope);
  for (const auto &inst : sm.instances) {
    SubmodInstItemAST ni;
    ni.name = inst.name;
    ni.loc = inst.loc;
    ni.countLoc = inst.countLoc;
    ni.hasParams = inst.hasParams;
    if (inst.countExpr)
      ni.countExpr = rewriteExpr(inst.countExpr.get(), scope);
    for (const auto &pa : inst.params) {
      SubmodArgAST npa;
      npa.paramName = pa.paramName;
      npa.loc = pa.loc;
      npa.isString = pa.isString;
      npa.strVal = pa.strVal;
      if (pa.intExpr)
        npa.intExpr = rewriteExpr(pa.intExpr.get(), scope);
      ni.params.push_back(std::move(npa));
    }
    scope.shadowedNames.insert(inst.name);
    out.instances.push_back(std::move(ni));
  }
}

void Edition11PackageResolver::rewriteDeclItem(const DeclItemAST &di,
                                               PkgFileScope11 &scope,
                                               DeclItemAST &out) {
  out.kind = di.kind;
  switch (di.kind) {
  case DeclItemAST::Kind::Wire:
  case DeclItemAST::Kind::Variable:
    for (const auto &w : di.wires) {
      scope.shadowedNames.insert(w.name);
      out.wires.push_back(copySignalDeclMeta11(
          w, w.widthExpr ? rewriteExpr(w.widthExpr.get(), scope) : nullptr,
          w.arrayCountExpr ? rewriteExpr(w.arrayCountExpr.get(), scope)
                           : nullptr));
    }
    return;
  case DeclItemAST::Kind::Reg:
    rewriteRegDeclList(di.regs, scope, out.regs);
    return;
  case DeclItemAST::Kind::Mem:
    rewriteMemDeclList(di.mems, scope, out.mems);
    return;
  case DeclItemAST::Kind::FuncSelf:
    for (const auto &fs : di.funcSelfs)
      out.funcSelfs.push_back(rewriteControlPort(fs, scope));
    return;
  case DeclItemAST::Kind::StructVar:
    rewriteStructVarDecl(di.structVar, scope, out.structVar);
    return;
  case DeclItemAST::Kind::Submodule:
    rewriteSubmoduleDecl(di.submodule, scope, out.submodule);
    return;
  case DeclItemAST::Kind::ProcName:
    for (const auto &p : di.procDecls)
      out.procDecls.push_back(rewriteControlPort(p, scope));
    return;
  case DeclItemAST::Kind::StateName:
  case DeclItemAST::Kind::FirstState:
  case DeclItemAST::Kind::LabelName:
  case DeclItemAST::Kind::Integer:
    for (const auto &nd : di.nameDecls) {
      SignalDeclAST nnd;
      nnd.name = nd.name;
      nnd.loc = nd.loc;
      nnd.width = nd.width;
      nnd.hasExplicitWidth = nd.hasExplicitWidth;
      nnd.widthLoc = nd.widthLoc;
      if (nd.widthExpr)
        nnd.widthExpr = rewriteExpr(nd.widthExpr.get(), scope);
      scope.shadowedNames.insert(nd.name);
      out.nameDecls.push_back(std::move(nnd));
    }
    return;
  case DeclItemAST::Kind::Const:
    if (di.constDecl) {
      out.constDecl = std::make_unique<ConstDeclAST>(
          rewriteConstDecl(*di.constDecl, scope, di.constDecl->name));
      scope.shadowedNames.insert(di.constDecl->name);
    }
    return;
  case DeclItemAST::Kind::ConstFunc:
    if (di.constFunc) {
      out.constFunc = std::make_unique<ConstFuncDefAST>(
          rewriteConstFuncDef(*di.constFunc, scope, di.constFunc->name));
      scope.shadowedNames.insert(di.constFunc->name);
    }
    return;
  }
}

void Edition11PackageResolver::rewriteStmtExprs(const StmtAST *st,
                                                const PkgFileScope11 &scope,
                                                StmtAST &ns) {
  if (st->lhsExpr)
    ns.lhsExpr = rewriteExpr(st->lhsExpr.get(), scope);
  if (st->lhsIndex)
    ns.lhsIndex = rewriteExpr(st->lhsIndex.get(), scope);
  if (st->rhs)
    ns.rhs = rewriteExpr(st->rhs.get(), scope);
  if (st->cond)
    ns.cond = rewriteExpr(st->cond.get(), scope);
  if (st->funcInstIndexExpr)
    ns.funcInstIndexExpr = rewriteExpr(st->funcInstIndexExpr.get(), scope);
  if (st->funcPortIndexExpr)
    ns.funcPortIndexExpr = rewriteExpr(st->funcPortIndexExpr.get(), scope);
  if (st->incDecExpr)
    ns.incDecExpr = rewriteExpr(st->incDecExpr.get(), scope);
  if (st->callExpr)
    ns.callExpr = rewriteExpr(st->callExpr.get(), scope);
  for (const auto &ut : st->lhsUnpackTargets)
    ns.lhsUnpackTargets.push_back(rewriteExpr(ut.get(), scope));
  for (const auto &sa : st->simArgs)
    ns.simArgs.push_back(rewriteExpr(sa.get(), scope));
  for (const auto &mt : st->matchTargets)
    ns.matchTargets.push_back(rewriteExpr(mt.get(), scope));
}

void Edition11PackageResolver::rewriteStmtChildren(const StmtAST *st,
                                                   PkgFileScope11 &scope,
                                                   StmtAST &ns) {
  PkgFileScope11 forScope = scope;
  for (const auto &fi : st->forInits) {
    ForInitItemAST nfi;
    nfi.isAssign = fi.isAssign;
    nfi.name = fi.name;
    nfi.loc = fi.loc;
    if (fi.expr)
      nfi.expr = rewriteExpr(fi.expr.get(), forScope);
    if (!fi.isAssign)
      forScope.shadowedNames.insert(fi.name);
    ns.forInits.push_back(std::move(nfi));
  }
  if (st->kind == StmtAST::Kind::For && st->cond)
    ns.cond = rewriteExpr(st->cond.get(), forScope);
  if (st->forUpdateStmt)
    ns.forUpdateStmt = rewriteStmt(st->forUpdateStmt.get(), forScope);
  if (st->thenBranch) {
    PkgFileScope11 &brSc =
        (st->kind == StmtAST::Kind::For) ? forScope : scope;
    ns.thenBranch = rewriteStmt(st->thenBranch.get(), brSc);
  }
  if (st->elseBranch)
    ns.elseBranch = rewriteStmt(st->elseBranch.get(), scope);
  for (const auto &br : st->branches) {
    GuardedBranchAST nbr;
    nbr.loc = br.loc;
    nbr.cond = rewriteExpr(br.cond.get(), scope);
    nbr.body = rewriteStmt(br.body.get(), scope);
    ns.branches.push_back(std::move(nbr));
  }
  for (const auto &arm : st->matchArms) {
    MatchStmtArmAST narm;
    narm.loc = arm.loc;
    narm.pattern = rewritePattern(arm.pattern.get(), scope);
    narm.body = rewriteStmt(arm.body.get(), scope);
    ns.matchArms.push_back(std::move(narm));
  }
  PkgFileScope11 blockSc = scope;
  if (st->kind == StmtAST::Kind::ConstFor)
    blockSc.shadowedNames.insert(st->lhsName);
  PkgFileScope11 &childSc = (st->kind == StmtAST::Kind::Block ||
                             st->kind == StmtAST::Kind::Seq ||
                             st->kind == StmtAST::Kind::ConstFor ||
                             st->kind == StmtAST::Kind::ConstIf)
                                ? blockSc
                                : scope;
  for (const auto &ch : st->stmts)
    ns.stmts.push_back(rewriteStmt(ch.get(), childSc));
  PkgFileScope11 elseSc = scope;
  for (const auto &ech : st->elseStmts)
    ns.elseStmts.push_back(rewriteStmt(ech.get(), elseSc));
}

std::unique_ptr<StmtAST>
Edition11PackageResolver::rewriteStmt(const StmtAST *st,
                                      PkgFileScope11 &scope) {
  if (!st)
    return nullptr;
  auto ns = makeStmtShell11(*st);
  if (st->kind == StmtAST::Kind::Decl) {
    rewriteDeclItem(st->declItem, scope, ns->declItem);
    return ns;
  }
  rewriteStmtExprs(st, scope, *ns);
  rewriteStmtChildren(st, scope, *ns);
  return ns;
}

std::unique_ptr<PatternAST> Edition11PackageResolver::rewritePattern(
    const PatternAST *pat, const PkgFileScope11 &scope) {
  if (!pat)
    return nullptr;
  auto np = std::make_unique<PatternAST>();
  np->kind = pat->kind;
  np->loc = pat->loc;
  np->typeName = pat->typeName;
  np->variantName = pat->variantName;
  if (pat->kind == PatternAST::Kind::EnumVariant) {
    np->typeName = resolveRef(pat->typeName, pat->loc, scope, true);
    np->typeGenericArgs = rewriteGenericArgs(pat->typeGenericArgs, scope);
  }
  if (pat->litExpr)
    np->litExpr = rewriteExpr(pat->litExpr.get(), scope);
  if (pat->rangeLo)
    np->rangeLo = rewritePattern(pat->rangeLo.get(), scope);
  if (pat->rangeHi)
    np->rangeHi = rewritePattern(pat->rangeHi.get(), scope);
  for (const auto &it : pat->items)
    np->items.push_back(rewritePattern(it.get(), scope));
  return np;
}

std::unique_ptr<ExprAST>
Edition11PackageResolver::rewriteExpr(const ExprAST *e,
                                      const PkgFileScope11 &scope) {
  if (!e)
    return nullptr;
  auto ne = makeExprShell11(*e);
  ne->genericArgs = rewriteGenericArgs(e->genericArgs, scope);

  if (e->kind == ExprAST::Kind::Ident || e->kind == ExprAST::Kind::PathRef ||
      e->kind == ExprAST::Kind::StructLit ||
      (e->kind == ExprAST::Kind::WidthOf && !e->name.empty())) {
    ne->name = resolveRef(e->name, e->loc, scope, /*reportForeign=*/true);
  }
  if (e->callee)
    ne->callee = rewriteExpr(e->callee.get(), scope);
  for (const auto &ca : e->callArgs) {
    CallArgAST nca;
    nca.paramName = ca.paramName;
    nca.loc = ca.loc;
    nca.expr = rewriteExpr(ca.expr.get(), scope);
    ne->callArgs.push_back(std::move(nca));
  }
  for (const auto &arm : e->matchArms) {
    MatchExprArmAST na;
    na.loc = arm.loc;
    na.pattern = rewritePattern(arm.pattern.get(), scope);
    na.body = rewriteExpr(arm.body.get(), scope);
    ne->matchArms.push_back(std::move(na));
  }
  for (const auto &ch : e->children)
    ne->children.push_back(rewriteExpr(ch.get(), scope));
  return ne;
}

void Edition11PackageResolver::emitTopItemByKey(
    SourceUnitAST::TopItemKind kind, size_t idx, SourceUnitAST &out) {
  switch (kind) {
  case SourceUnitAST::TopItemKind::Import:
    return;
  case SourceUnitAST::TopItemKind::Enum: {
    size_t oidx = out.enums.size();
    out.enums.push_back(rewriteEnumDef(unit_.enums[idx]));
    out.order.emplace_back(kind, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Const: {
    const auto &cd = unit_.topConsts[idx];
    std::string pkg = normalizePkg11(cd.packageName, rootPkg_);
    PkgFileScope11 sc = buildScope(pkg, cd.loc.file);
    std::string cname = (cd.name == "<invalid>")
                            ? cd.name
                            : pkgSymbols_.at(pkg).at(cd.name).canonName;
    size_t oidx = out.topConsts.size();
    out.topConsts.push_back(rewriteConstDecl(cd, sc, cname));
    out.order.emplace_back(kind, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::ConstFunc: {
    const auto &fn = unit_.constFuncs[idx];
    std::string pkg = normalizePkg11(fn.packageName, rootPkg_);
    PkgFileScope11 sc = buildScope(pkg, fn.loc.file);
    std::string cname = (fn.name == "<invalid>")
                            ? fn.name
                            : pkgSymbols_.at(pkg).at(fn.name).canonName;
    size_t oidx = out.constFuncs.size();
    out.constFuncs.push_back(rewriteConstFuncDef(fn, sc, cname));
    out.order.emplace_back(kind, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Struct: {
    size_t oidx = out.structs.size();
    out.structs.push_back(rewriteStructDef(unit_.structs[idx]));
    out.order.emplace_back(kind, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Param: {
    const auto &pr = unit_.topParams[idx];
    std::string pkg = normalizePkg11(pr.packageName, rootPkg_);
    PkgFileScope11 sc = buildScope(pkg, pr.loc.file);
    std::string cname = (pr.name == "<invalid>")
                            ? pr.name
                            : pkgSymbols_.at(pkg).at(pr.name).canonName;
    size_t oidx = out.topParams.size();
    out.topParams.push_back(rewriteParamDecl(pr, sc, cname));
    out.order.emplace_back(kind, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Declare: {
    size_t oidx = out.declares.size();
    out.declares.push_back(rewriteDeclare(unit_.declares[idx]));
    out.order.emplace_back(kind, oidx);
    return;
  }
  case SourceUnitAST::TopItemKind::Module: {
    size_t oidx = out.modules.size();
    out.modules.push_back(rewriteModule(unit_.modules[idx]));
    out.order.emplace_back(kind, oidx);
    return;
  }
  }
}

SourceUnitAST Edition11PackageResolver::run() {
  SourceUnitAST out;
  out.edition = unit_.edition;
  out.poisonedStructs = unit_.poisonedStructs;
  out.poisonedDeclares = unit_.poisonedDeclares;
  out.includedFiles = unit_.includedFiles;

  indexAllPackagesAndSymbols();
  resolveAllImports();
  if (diag_.hasError)
    return out;

  auto isValueTypeOrConstKind = [](SourceUnitAST::TopItemKind k) {
    return k == SourceUnitAST::TopItemKind::Enum ||
           k == SourceUnitAST::TopItemKind::Struct ||
           k == SourceUnitAST::TopItemKind::Const ||
           k == SourceUnitAST::TopItemKind::ConstFunc ||
           k == SourceUnitAST::TopItemKind::Param;
  };
  // Pass A: Non-root package types/consts/funcs so root modules/types can use them
  for (const auto &[kind, idx] : unit_.order) {
    std::string pkg;
    (void)itemHasNonEmptyPkg11(unit_, kind, idx, pkg);
    if (normalizePkg11(pkg, rootPkg_) != rootPkg_ &&
        isValueTypeOrConstKind(kind)) {
      emitTopItemByKey(kind, idx, out);
    }
  }
  // Pass B: Root package types/consts/funcs across all root-package files
  for (const auto &[kind, idx] : unit_.order) {
    std::string pkg;
    (void)itemHasNonEmptyPkg11(unit_, kind, idx, pkg);
    if (normalizePkg11(pkg, rootPkg_) == rootPkg_ &&
        isValueTypeOrConstKind(kind)) {
      emitTopItemByKey(kind, idx, out);
    }
  }
  // Pass C: All non-root declares/modules, then all root declares/modules
  for (const auto &[kind, idx] : unit_.order) {
    if (kind != SourceUnitAST::TopItemKind::Declare &&
        kind != SourceUnitAST::TopItemKind::Module) {
      continue;
    }
    std::string pkg;
    (void)itemHasNonEmptyPkg11(unit_, kind, idx, pkg);
    if (normalizePkg11(pkg, rootPkg_) != rootPkg_)
      emitTopItemByKey(kind, idx, out);
  }
  for (const auto &[kind, idx] : unit_.order) {
    if (kind != SourceUnitAST::TopItemKind::Declare &&
        kind != SourceUnitAST::TopItemKind::Module) {
      continue;
    }
    std::string pkg;
    (void)itemHasNonEmptyPkg11(unit_, kind, idx, pkg);
    if (normalizePkg11(pkg, rootPkg_) == rootPkg_)
      emitTopItemByKey(kind, idx, out);
  }
  return out;
}

} // namespace

bool needsEdition11PackageResolution(const SourceUnitAST &unit) {
  if (!unit.imports.empty())
    return true;
  std::string firstPkg;
  for (const auto &[kind, idx] : unit.order) {
    std::string pkg;
    if (!itemHasNonEmptyPkg11(unit, kind, idx, pkg))
      continue;
    if (firstPkg.empty())
      firstPkg = std::move(pkg);
    else if (pkg != firstPkg)
      return true;
  }
  return false;
}

SourceUnitAST resolveEdition11Packages(const SourceUnitAST &unit,
                                       const CompileConfig &config,
                                       DiagnosticEngine &diag,
                                       std::vector<std::string> &reqIds) {
  Edition11PackageResolver resolver(unit, config, diag, reqIds);
  return resolver.run();
}

} // namespace nsx::fe::ed11_detail
