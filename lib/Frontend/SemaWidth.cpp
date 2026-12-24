// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

#include <cmath>
#include <cstdlib>

namespace nsx::fe::sema_detail {

namespace {

ExprEvalInfo makeSizedSigInfo(WidthTriple w) {
  ExprEvalInfo res;
  res.kind = ExprEvalInfo::Kind::SizedSig;
  res.w = w;
  return res;
}

ExprEvalInfo makeUniformSizedSigInfo(unsigned w) {
  return makeSizedSigInfo({w, w, w});
}

llvm::APInt makeSignedInt256(int64_t val) {
  return llvm::APInt(256, static_cast<uint64_t>(val), /*isSigned=*/true);
}

bool isConstMathBuiltin(const std::string &bn) {
  return bn == "_int" || bn == "_real" || bn == "_sqrt" || bn == "_pow" ||
         bn == "_log10";
}

bool toConstMathDouble(DiagnosticEngine &diag, const std::string &bn,
                       const ExprEvalInfo &ai, const SourceLoc &aloc,
                       double &outD) {
  if (ai.kind == ExprEvalInfo::Kind::ConstReal) {
    outD = ai.realVal;
    return true;
  }
  if (ai.kind == ExprEvalInfo::Kind::UnsizedInt) {
    outD = ai.intVal.signedRoundToDouble();
    return true;
  }
  diag.error("E4010", "sema", aloc,
             "argument to constant math function '" + bn +
                 "' must be an elaboration-time numeric value");
  return false;
}

std::string stripScopePrefix(const std::string &pfq,
                             const std::string &prefix) {
  if (pfq.size() > prefix.size() &&
      pfq.compare(0, prefix.size(), prefix) == 0) {
    return pfq.substr(prefix.size());
  }
  return pfq;
}

bool validateNamedControlArgs(DiagnosticEngine &diag, const ExprAST *e,
                              const std::vector<std::string> &params,
                              const std::string &prefix,
                              const std::string &callDisplayName) {
  std::set<std::string> seenParams;
  std::vector<std::string> rawParams;
  rawParams.reserve(params.size());
  for (const auto &pfq : params)
    rawParams.push_back(stripScopePrefix(pfq, prefix));

  for (const auto &ca : e->callArgs) {
    if (std::find(rawParams.begin(), rawParams.end(), ca.paramName) ==
        rawParams.end()) {
      diag.error("E4014", "sema", ca.loc,
                 "unknown parameter '" + ca.paramName + "' in call to '" +
                     callDisplayName + "'");
      break;
    }
    if (!seenParams.insert(ca.paramName).second) {
      diag.error("E4014", "sema", ca.loc,
                 "duplicate argument for parameter '" + ca.paramName + "'");
      break;
    }
  }
  if (seenParams.size() != rawParams.size()) {
    diag.error("E4014", "sema", e->loc,
               "wrong number of named arguments in call to '" +
                   callDisplayName + "'");
    return false;
  }
  return true;
}

bool validateControlCallArgs(DiagnosticEngine &diag, const ExprAST *e,
                             const std::vector<std::string> &params,
                             const std::string &prefix,
                             const std::string &callDisplayName,
                             bool nslCompat) {
  bool hasNamed = false;
  bool hasPositional = false;
  for (const auto &ca : e->callArgs) {
    if (!ca.paramName.empty())
      hasNamed = true;
    else
      hasPositional = true;
  }
  if (hasNamed && hasPositional) {
    diag.error("E4014", "sema", e->loc,
               "cannot mix named and positional arguments in call to '" +
                   callDisplayName + "'");
    return false;
  }
  if (hasNamed)
    return validateNamedControlArgs(diag, e, params, prefix, callDisplayName);

  if (e->callArgs.size() != params.size()) {
    if (nslCompat && (e->callArgs.empty() || params.empty()))
      return true;
    diag.error("E4014", "sema", e->loc,
               "expected " + std::to_string(params.size()) +
                   " argument(s) for control port '" + callDisplayName +
                   "', got " + std::to_string(e->callArgs.size()));
    return false;
  }
  return true;
}

ExprEvalInfo evalUIntLitExpr(const ExprAST *e) {
  ExprEvalInfo res;
  res.kind = ExprEvalInfo::Kind::UnsizedInt;
  res.intVal = llvm::APInt(256, 0);
  for (char c : e->uintText)
    res.intVal = res.intVal * 10 + static_cast<uint64_t>(c - '0');
  return res;
}

ExprEvalInfo evalRealUnaryExpr(DiagnosticEngine &diag, const ExprAST *e,
                               double val) {
  ExprEvalInfo res;
  if (e->unaryOp == UnaryOpKind::Negate) {
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = -val;
    return res;
  }
  if (e->unaryOp == UnaryOpKind::Plus) {
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = val;
    return res;
  }
  diag.error("E4016", "sema", e->loc,
             "unary operator is not permitted on real value");
  return res;
}

ExprEvalInfo evalUnsizedIntUnaryExpr(DiagnosticEngine &diag, const ExprAST *e,
                                     const llvm::APInt &val) {
  ExprEvalInfo res;
  if (e->unaryOp == UnaryOpKind::Negate) {
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = -val;
    return res;
  }
  if (e->unaryOp == UnaryOpKind::Plus) {
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = val;
    return res;
  }
  if (e->unaryOp == UnaryOpKind::Not) {
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(val.isZero()));
    return res;
  }
  diag.error("E4016", "sema", e->loc,
             "bitwise unary/reduction requires a sized signal");
  return res;
}

ExprEvalInfo evalRealBinaryArithOrCmp(DiagnosticEngine &diag, BinaryOpKind op,
                                      double ld, double rd,
                                      const SourceLoc &loc) {
  ExprEvalInfo res;
  switch (op) {
  case BinaryOpKind::Add:
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = ld + rd;
    break;
  case BinaryOpKind::Sub:
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = ld - rd;
    break;
  case BinaryOpKind::Mul:
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = ld * rd;
    break;
  case BinaryOpKind::Div:
    if (rd == 0.0) {
      diag.error("E4019", "sema", loc, "division by zero in real expression");
      return {};
    }
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = ld / rd;
    break;
  case BinaryOpKind::Eq:
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(ld == rd));
    break;
  case BinaryOpKind::Ne:
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(ld != rd));
    break;
  case BinaryOpKind::Lt:
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(ld < rd));
    break;
  case BinaryOpKind::Le:
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(ld <= rd));
    break;
  case BinaryOpKind::Gt:
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(ld > rd));
    break;
  case BinaryOpKind::Ge:
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(ld >= rd));
    break;
  default:
    diag.error("E4016", "sema", loc,
               "operator is not valid on real operands");
    return {};
  }
  if (res.kind == ExprEvalInfo::Kind::ConstReal && !std::isfinite(res.realVal)) {
    diag.error("E4019", "sema", loc, "non-finite real result");
    return {};
  }
  return res;
}

ExprEvalInfo evalRealBinaryExpr(DiagnosticEngine &diag, const ExprAST *e,
                                const ExprEvalInfo &lhs,
                                const ExprEvalInfo &rhs) {
  if (lhs.kind == ExprEvalInfo::Kind::SizedSig ||
      rhs.kind == ExprEvalInfo::Kind::SizedSig) {
    diag.error("E4016", "sema", e->loc,
               "real operand cannot be combined with runtime signal");
    return {};
  }
  double ld = (lhs.kind == ExprEvalInfo::Kind::ConstReal)
                  ? lhs.realVal
                  : lhs.intVal.signedRoundToDouble();
  double rd = (rhs.kind == ExprEvalInfo::Kind::ConstReal)
                  ? rhs.realVal
                  : rhs.intVal.signedRoundToDouble();
  return evalRealBinaryArithOrCmp(diag, e->binaryOp, ld, rd, e->loc);
}

unsigned clampConstShiftAmount(const llvm::APInt &rv) {
  return rv.getActiveBits() > 16 ? 256U : static_cast<unsigned>(rv.getZExtValue());
}

ExprEvalInfo evalUnsizedIntBinaryOp(DiagnosticEngine &diag, BinaryOpKind op,
                                    const llvm::APInt &lv,
                                    const llvm::APInt &rv,
                                    const SourceLoc &loc) {
  ExprEvalInfo res;
  res.kind = ExprEvalInfo::Kind::UnsizedInt;
  switch (op) {
  case BinaryOpKind::Add:
    res.intVal = lv + rv;
    break;
  case BinaryOpKind::Sub:
    res.intVal = lv - rv;
    break;
  case BinaryOpKind::Mul:
    res.intVal = lv * rv;
    break;
  case BinaryOpKind::Div:
    if (rv.isZero()) {
      diag.error("E4019", "sema", loc,
                 "division by zero in constant expression");
      return {};
    }
    res.intVal = lv.sdiv(rv);
    break;
  case BinaryOpKind::Mod:
    if (rv.isZero()) {
      diag.error("E4019", "sema", loc,
                 "modulo by zero in constant expression");
      return {};
    }
    res.intVal = lv.srem(rv);
    break;
  case BinaryOpKind::BitAnd:
    res.intVal = lv & rv;
    break;
  case BinaryOpKind::BitOr:
    res.intVal = lv | rv;
    break;
  case BinaryOpKind::BitXor:
    res.intVal = lv ^ rv;
    break;
  case BinaryOpKind::Shl:
    if (rv.isNegative()) {
      diag.error("E4019", "sema", loc,
                 "negative constant shift amount is not allowed");
      return {};
    }
    res.intVal = lv.shl(clampConstShiftAmount(rv));
    break;
  case BinaryOpKind::Shr:
    if (rv.isNegative()) {
      diag.error("E4019", "sema", loc,
                 "negative constant shift amount is not allowed");
      return {};
    }
    res.intVal = lv.lshr(clampConstShiftAmount(rv));
    break;
  case BinaryOpKind::Eq:
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(lv == rv));
    break;
  case BinaryOpKind::Ne:
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(lv != rv));
    break;
  case BinaryOpKind::Lt:
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(lv.slt(rv)));
    break;
  case BinaryOpKind::Le:
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(lv.sle(rv)));
    break;
  case BinaryOpKind::Gt:
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(lv.sgt(rv)));
    break;
  case BinaryOpKind::Ge:
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(lv.sge(rv)));
    break;
  case BinaryOpKind::LogAnd: {
    bool truth = !lv.isZero() && !rv.isZero();
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(truth));
    break;
  }
  case BinaryOpKind::LogOr: {
    bool truth = !lv.isZero() || !rv.isZero();
    res.intVal = llvm::APInt(256, static_cast<uint64_t>(truth));
    break;
  }
  }
  return res;
}

bool isRelOrEqBinaryOp(BinaryOpKind op) {
  return op == BinaryOpKind::Eq || op == BinaryOpKind::Ne ||
         op == BinaryOpKind::Lt || op == BinaryOpKind::Le ||
         op == BinaryOpKind::Gt || op == BinaryOpKind::Ge;
}

ExprEvalInfo evalRealCondExpr(DiagnosticEngine &diag, const ExprAST *e,
                              const ExprEvalInfo &ci, const ExprEvalInfo &ti,
                              const ExprEvalInfo &fi) {
  if (ci.kind == ExprEvalInfo::Kind::SizedSig ||
      ti.kind == ExprEvalInfo::Kind::SizedSig ||
      fi.kind == ExprEvalInfo::Kind::SizedSig) {
    diag.error("E4016", "sema", e->loc,
               "real conditional expression requires constant operands");
    return {};
  }
  bool ct = (ci.kind == ExprEvalInfo::Kind::ConstReal) ? (ci.realVal != 0.0)
                                                       : !ci.intVal.isZero();
  const auto &ch = ct ? ti : fi;
  ExprEvalInfo res;
  res.kind = ch.kind;
  res.intVal = ch.intVal;
  res.realVal = ch.realVal;
  return res;
}

} // namespace

bool ModuleElaborator::rejectInvalidConcatOperand(const ExprAST *e,
                                                  const ExprEvalInfo &info) {
  if (info.kind != ExprEvalInfo::Kind::UnsizedInt &&
      info.kind != ExprEvalInfo::Kind::ConstReal)
    return false;
  addReq("EBNF-049");
  diag_.error("E4014", "sema", e->loc,
              info.kind == ExprEvalInfo::Kind::ConstReal
                  ? "real expression cannot be used directly in concatenation"
                  : "unsized integer cannot be used directly in concatenation");
  return true;
}

ExprEvalInfo ModuleElaborator::analyzeUnregisteredIdentExpr(const ExprAST *e,
                                                            unsigned scopeId) {
  auto psit = scopes_[scopeId].paramStrs.find(e->name);
  if (psit != scopes_[scopeId].paramStrs.end()) {
    recordSymbolRef(
        scopeId, {lookupParamSymbolId(scopeId, e->name), e->loc, e->name, 0, false});
    addReq("NSX-1.5-010");
    diag_.error("E4012", "sema", e->loc,
                "string parameter '" + e->name +
                    "' cannot be used in an expression");
    return {};
  }
  auto pit = scopes_[scopeId].paramInts.find(e->name);
  if (pit != scopes_[scopeId].paramInts.end()) {
    const std::optional<int32_t> paramVal = pit->second;
    recordSymbolRef(scopeId,
                    {lookupParamSymbolId(scopeId, e->name), e->loc, e->name, 32,
                     false});
    if (!paramVal.has_value()) {
      // @req NSX-1.5-012
      // @req NSX-1.5-014
      // @req NSX-1.5-015
      addReq("NSX-1.5-014");
      addReq("NSX-1.5-015");
      diag_.error("E4010", "sema", e->loc,
                  "unset integer parameter '" + e->name + "'");
      return {};
    }
    addReq("NSX-1.5-012");
    ExprEvalInfo res;
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = makeSignedInt256(static_cast<int64_t>(*paramVal));
    return res;
  }
  // @req NSX-1.2-008
  // @req NSX-1.2-014
  // @req NSX-1.2-015
  // @req NSX-5.3-005
  // @req NSX-5.3-030
  addReq("NSX-5.3-005");
  addReq("NSX-5.3-030");
  addReq("NSX-A.2-019");
  diag_.error("E4021", "sema", e->loc,
              "undeclared identifier '" + e->name + "'");
  return {};
}

void ModuleElaborator::recordIdentSignalReqs(const std::string &fq,
                                             const SymbolEntry &sym) {
  if (sym.kind == SymbolEntry::Kind::Output ||
      sym.kind == SymbolEntry::Kind::FuncOut)
    referencedOutputs_.insert(fq);
  if (sym.kind == SymbolEntry::Kind::Input || sym.role == "child_output") {
    // @req NSX-3.1-015
    addReqOnce("NSX-3.1-015");
  }
  if (sym.kind == SymbolEntry::Kind::FuncIn ||
      sym.kind == SymbolEntry::Kind::FuncOut ||
      sym.kind == SymbolEntry::Kind::FuncSelf) {
    // @req NSX-1.3-022
    // @req NSX-4.1-003
    addReqOnce("NSX-1.3-022");
    addReqOnce("NSX-4.1-003");
    if (sym.kind == SymbolEntry::Kind::FuncIn) {
      // @req NSX-4.1-004
      addReqOnce("NSX-4.1-004");
    }
  }
  // @req NSX-2.2-003
  // @req NSX-2.2-023
  addReqOnce("NSX-2.2-003");
  addReqOnce("NSX-2.2-023");
}

ExprEvalInfo ModuleElaborator::analyzeSymbolIdentExpr(const ExprAST *e,
                                                      const std::string &fq,
                                                      const SymbolEntry &sym) {
  if (sym.isPoisoned || sym.kind == SymbolEntry::Kind::PoisonedInstance)
    return {};
  if (sym.kind == SymbolEntry::Kind::Integer) {
    // @req NSX-2.1-001
    // @req NSX-5.1-001
    // @req NSX-5.1-008
    if (forbidStmtInteger_ && sym.intAssignedByStmt) {
      addReq("NSX-5.1-018");
      diag_.error("E4010", "sema", e->loc,
                  "statement-assigned 'integer' '" + e->name +
                      "' cannot be used in static width or array count");
      return {};
    }
    if (!sym.intHasVal) {
      // @req NSX-5.3-013
      addReq("NSX-5.1-006");
      addReq("NSX-5.3-013");
      addReq("NSX-5.3-024");
      diag_.error("E3016", "sema", e->loc,
                  "reading unset 'integer' '" + e->name + "'");
      return {};
    }
    addReqOnce("NSX-2.1-001");
    addReq("NSX-5.1-001");
    addReq("NSX-5.1-002");
    addReqOnce("NSX-5.1-008");
    ExprEvalInfo res;
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    res.intVal = makeSignedInt256(static_cast<int64_t>(sym.intVal));
    return res;
  }
  if (sym.kind == SymbolEntry::Kind::Variable) {
    if (!sym.varBinding) {
      addReq("NSX-5.2-005");
      diag_.error("E4013", "sema", e->loc,
                  "reading unassigned 'variable' '" + e->name + "'");
      return {};
    }
    addReq("NSX-5.2-001");
    addReq("NSX-5.2-003");
    return makeUniformSizedSigInfo(sym.width);
  }
  if (sym.kind == SymbolEntry::Kind::Mem) {
    diag_.error("E4016", "sema", e->loc,
                "memory '" + e->name + "' requires an address index");
    return {};
  }
  if (sym.kind == SymbolEntry::Kind::StructVar && sym.structArrayLen > 0) {
    diag_.error("E4016", "sema", e->loc,
                "struct array '" + e->name + "' requires an index");
    return {};
  }
  recordIdentSignalReqs(fq, sym);
  return makeUniformSizedSigInfo(sym.width);
}

ExprEvalInfo ModuleElaborator::analyzeIdentExpr(const ExprAST *e,
                                                unsigned scopeId) {
  if (e->name == "_time") {
    // @req NSX-6.2-012
    // @req NSX-6.3-017
    // @req NSX-6.3-018
    // @req NSX-6.3-027
    // @req NSX-6.3-032
    addReqOnce("NSX-6.2-012");
    addReq("NSX-6.3-017");
    addReq("NSX-6.3-018");
    addReq("NSX-6.3-027");
    if (!scopes_[scopeId].decl->isSimulation) {
      addReq("NSX-6.3-032");
      diag_.error("E5001", "sema", e->loc,
                  "'_time' requires 'declare ... simulation'");
      return {};
    }
    return makeUniformSizedSigInfo(64);
  }
  if (e->name == "_random") {
    // @req NSX-6.3-019
    // @req NSX-6.3-020
    addReq("NSX-6.3-019");
    addReq("NSX-6.3-020");
    addReq("NSX-6.3-027");
    if (!scopes_[scopeId].decl->isSimulation) {
      addReq("NSX-6.3-032");
      diag_.error("E5001", "sema", e->loc,
                  "'_random' requires 'declare ... simulation'");
      return {};
    }
    return makeUniformSizedSigInfo(32);
  }
  std::string rawFq = qualify(scopeId, e->name);
  std::string fq = resolveIdentReadFq(scopeId, e->name);
  if (fq != rawFq) {
    // @req NSX-1.2-018
    addReq("NSX-1.2-018");
  }
  auto it = syms_.find(fq);
  if (it == syms_.end())
    return analyzeUnregisteredIdentExpr(e, scopeId);
  recordSymbolRef(scopeId,
                  {it->second.symbolId, e->loc, e->name, it->second.width,
                   false});
  return analyzeSymbolIdentExpr(e, fq, it->second);
}

ExprEvalInfo ModuleElaborator::analyzeMemberAccessExpr(const ExprAST *e,
                                                       unsigned scopeId) {
  if (!e->children.empty()) {
    const ExprAST *base = e->children[0].get();
    if (const auto *layout = tryGetCompatStructCast(base)) {
      auto baseInfo = analyzeExpr(base, /*inConcat=*/false, scopeId);
      if (baseInfo.kind == ExprEvalInfo::Kind::Invalid)
        return {};
      const auto *ml = layout->findMember(e->name);
      if (!ml) {
        if (!layout->hasParseError && !layout->poisonedMembers.count(e->name)) {
          addReq("NSX-1.2-012");
          addReq("NSX-5.3-008");
          diag_.error("E4021", "sema", e->loc,
                      "struct '" + layout->name + "' has no member '" +
                          e->name + "'");
        }
        return {};
      }
      recordSymbolRef(scopeId, {ml->symbolId, e->loc, e->name, ml->width, false});
      if (ml->isPoisoned)
        return {};
      return makeUniformSizedSigInfo(ml->width);
    }
    if (config_.compatMode == CompatMode::Nsl &&
        base->kind == ExprAST::Kind::Call) {
      auto baseInfo = analyzeExpr(base, /*inConcat=*/false, scopeId);
      if (baseInfo.kind == ExprEvalInfo::Kind::Invalid)
        return {};
    }
  }
  auto fqOpt = resolveMemberAccessFq(e, scopeId, /*emitDiag=*/true);
  if (!fqOpt)
    return {};
  const auto &sym = syms_.at(*fqOpt);
  if (sym.isPoisoned)
    return {};
  return makeUniformSizedSigInfo(sym.width);
}

ExprEvalInfo ModuleElaborator::analyzeTimeBuiltinCall(const ExprAST *e,
                                                      unsigned scopeId) {
  // @req NSX-6.3-036
  addReqOnce("NSX-6.2-012");
  addReq("NSX-6.3-017");
  addReq("NSX-6.3-018");
  addReq("NSX-6.3-027");
  addReq("NSX-6.3-036");
  if (!scopes_[scopeId].decl->isSimulation) {
    addReq("NSX-6.3-032");
    diag_.error("E5001", "sema", e->loc,
                "'_time()' requires 'declare ... simulation'");
    return {};
  }
  if (!e->callArgs.empty()) {
    diag_.error("E4014", "sema", e->loc, "'_time()' takes no arguments");
    return {};
  }
  return makeUniformSizedSigInfo(64);
}

ExprEvalInfo ModuleElaborator::evalConstMathBuiltinValue(const ExprAST *e,
                                                         const std::string &bn,
                                                         double d0, double d1) {
  ExprEvalInfo res;
  if (bn == "_real") {
    if (!std::isfinite(d0)) {
      diag_.error("E4019", "sema", e->loc, "non-finite real value in '_real'");
      return {};
    }
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = d0;
    return res;
  }
  if (bn == "_sqrt") {
    if (d0 < 0.0 || !std::isfinite(std::sqrt(d0))) {
      diag_.error("E4019", "sema", e->loc,
                  "invalid domain argument to '_sqrt'");
      return {};
    }
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = std::sqrt(d0);
    return res;
  }
  if (bn == "_pow") {
    double pr = std::pow(d0, d1);
    if (!std::isfinite(pr)) {
      diag_.error("E4019", "sema", e->loc,
                  "invalid domain or overflow in '_pow'");
      return {};
    }
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = pr;
    return res;
  }
  if (bn == "_log10") {
    // @req NSX-2.5-011
    // @req NSX-2.5-012
    addReq("NSX-2.5-011");
    if (d0 <= 0.0 || !std::isfinite(std::log10(d0))) {
      addReq("NSX-2.5-012");
      diag_.error("E4019", "sema", e->loc,
                  "invalid domain argument to '_log10'");
      return {};
    }
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = std::log10(d0);
    return res;
  }
  double tr = std::trunc(d0);
  if (!std::isfinite(tr) || tr < -9.22e18 || tr > 9.22e18) {
    diag_.error("E4019", "sema", e->loc,
                "value out of integer range in '_int'");
    return {};
  }
  res.kind = ExprEvalInfo::Kind::UnsizedInt;
  res.intVal = makeSignedInt256(static_cast<int64_t>(tr));
  return res;
}

ExprEvalInfo ModuleElaborator::analyzeConstMathBuiltinCall(
    const ExprAST *e, const std::string &bn, unsigned scopeId) {
  // @req NSX-2.5-008
  // @req NSX-2.5-009
  // @req NSX-2.5-010
  addReq("EBNF-074");
  addReq("NSX-2.5-007");
  addReq("NSX-2.5-008");
  addReq("NSX-2.5-009");
  addReq("NSX-2.5-010");
  size_t expArgs = (bn == "_pow") ? 2 : 1;
  bool hadNamedArg = false;
  for (const auto &ca : e->callArgs) {
    if (!ca.paramName.empty()) {
      diag_.error("E4014", "sema", ca.loc,
                  "'" + bn + "' does not accept named arguments");
      hadNamedArg = true;
      break;
    }
  }
  if (hadNamedArg && !e->callArgs.empty() && !e->callArgs[0].paramName.empty())
    return {};
  if (e->callArgs.size() != expArgs) {
    diag_.error("E4014", "sema", e->loc,
                "expected " + std::to_string(expArgs) + " argument(s) for '" +
                    bn + "'");
    return {};
  }
  std::vector<ExprEvalInfo> aInfos;
  aInfos.reserve(e->callArgs.size());
  bool badArg = false;
  for (const auto &ca : e->callArgs) {
    auto ai = analyzeExpr(ca.expr.get(), /*inConcat=*/false, scopeId);
    if (ai.kind == ExprEvalInfo::Kind::Invalid)
      badArg = true;
    aInfos.push_back(std::move(ai));
  }
  if (badArg)
    return {};

  double d0 = 0.0;
  double d1 = 0.0;
  if (!toConstMathDouble(diag_, bn, aInfos[0], e->callArgs[0].loc, d0))
    return {};
  if (bn == "_pow" &&
      !toConstMathDouble(diag_, bn, aInfos[1], e->callArgs[1].loc, d1))
    return {};
  return evalConstMathBuiltinValue(e, bn, d0, d1);
}

ExprEvalInfo ModuleElaborator::analyzeNonFuncCallExpr(
    const ExprAST *e, unsigned scopeId, const NonFuncCallInfo &nfc,
    bool &shouldCache) {
  if (nfc.kind == NonFuncCallInfo::Kind::StateCall) {
    if (currentFsmId_ >= 0) {
      const auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
      auto sit = fsm.stateSymbolIds.find(nfc.target);
      if (sit != fsm.stateSymbolIds.end()) {
        const SourceLoc &sloc = e->callee ? e->callee->loc : e->loc;
        recordSymbolRef(scopeId, {sit->second, sloc, nfc.target, 0, false});
      }
    }
    // @req NSX-4.3-013
    if (!e->callArgs.empty()) {
      diag_.error("E4014", "sema", e->loc,
                  "state call '" + nfc.target + "()' takes no arguments");
      shouldCache = false;
      return {};
    }
    addReq("NSX-4.3-013");
    return makeUniformSizedSigInfo(1);
  }
  // @req NSX-4.2-003
  // @req NSX-4.2-030
  if (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke)
    addReq("NSX-4.2-030");
  const auto &pSym = syms_.at(nfc.target);
  SourceLoc ploc = e->callee ? e->callee->loc : e->loc;
  if (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke && e->callee &&
      !e->callee->children.empty()) {
    ploc = e->callee->children[0]->loc;
  }
  recordSymbolRef(
      scopeId, {pSym.symbolId, ploc, pSym.displayName, pSym.width, false});
  if (pSym.isPoisoned)
    return {};
  size_t fCnt = pSym.procFormalRegs.size();
  for (const auto &ca : e->callArgs) {
    if (!ca.paramName.empty()) {
      diag_.error("E4014", "sema", ca.loc,
                  "procedure call does not accept named arguments");
      shouldCache = false;
      return {};
    }
  }
  if (!e->callArgs.empty() && e->callArgs.size() != fCnt) {
    addReq("NSX-4.2-003");
    diag_.error("E4014", "sema", e->loc,
                "expected 0 or " + std::to_string(fCnt) +
                    " argument(s) for procedure '" + pSym.displayName + "'");
    shouldCache = false;
    return {};
  }
  if (e->callArgs.empty() && fCnt > 0)
    addReq("NSX-4.2-003");
  return makeUniformSizedSigInfo(1);
}

void ModuleElaborator::recordNamedControlCallArgRefs(unsigned scopeId,
                                                     const ExprAST *e,
                                                     unsigned declScopeId) {
  for (const auto &ca : e->callArgs) {
    if (ca.paramName.empty())
      continue;
    auto pit = syms_.find(qualify(declScopeId, ca.paramName));
    if (pit != syms_.end()) {
      recordSymbolRef(scopeId,
                      {pit->second.symbolId, ca.loc, ca.paramName,
                       pit->second.width, true});
    }
  }
}

ExprEvalInfo ModuleElaborator::analyzeCallExpr(const ExprAST *e,
                                               unsigned scopeId,
                                               bool &shouldCache) {
  if (const auto *layout = tryGetCompatStructCast(e)) {
    recordSymbolRef(scopeId,
                    {layout->symbolId, e->callee->loc, layout->name,
                     layout->totalWidth, false});
    if (e->callArgs.size() != 1 || !e->callArgs[0].paramName.empty()) {
      diag_.error("E4014", "sema", e->loc,
                  "struct cast '(" + layout->name + ")(expr)' expects 1 value");
      shouldCache = false;
      return {};
    }
    auto sub =
        analyzeExpr(e->callArgs[0].expr.get(), /*inConcat=*/false, scopeId);
    if (sub.kind == ExprEvalInfo::Kind::Invalid)
      return {};
    if (sub.kind == ExprEvalInfo::Kind::ConstReal) {
      diag_.error(
          "E4012", "sema", e->loc,
          "real value must be converted with '_int(...)' before struct cast");
      return {};
    }
    return makeUniformSizedSigInfo(layout->totalWidth);
  }
  if (e->callee && e->callee->kind == ExprAST::Kind::Ident) {
    const std::string &bn = e->callee->name;
    if (bn == "_time")
      return analyzeTimeBuiltinCall(e, scopeId);
    if (isConstMathBuiltin(bn))
      return analyzeConstMathBuiltinCall(e, bn, scopeId);
  }
  for (const auto &ca : e->callArgs)
    analyzeExpr(ca.expr.get(), /*inConcat=*/false, scopeId);
  auto nfc = classifyNonFuncCall(e, scopeId);
  if (nfc.kind != NonFuncCallInfo::Kind::None)
    return analyzeNonFuncCallExpr(e, scopeId, nfc, shouldCache);

  auto fqOpt = resolveCalleeFq(e, scopeId, /*emitDiag=*/true);
  if (!fqOpt)
    return {};
  const auto &sym = syms_.at(*fqOpt);
  recordNamedControlCallArgRefs(scopeId, e, sym.declScopeId);
  if (sym.isPoisoned)
    return {};
  const auto &params = sym.funcParams;
  std::string prefix = scopes_[sym.declScopeId].prefix;
  std::string callDisplayName = e->callee ? e->callee->name : e->name;
  if (!validateControlCallArgs(diag_, e, params, prefix, callDisplayName,
                               config_.compatMode == CompatMode::Nsl))
    return {};

  if (sym.funcReturn.empty())
    return makeUniformSizedSigInfo(1);

  auto rIt = syms_.find(sym.funcReturn);
  if (rIt == syms_.end() || rIt->second.isPoisoned)
    return {};
  if (rIt->second.kind == SymbolEntry::Kind::Output)
    referencedOutputs_.insert(sym.funcReturn);
  return makeUniformSizedSigInfo(rIt->second.width);
}

ExprEvalInfo ModuleElaborator::analyzeIncDecExpr(const ExprAST *e,
                                                 unsigned scopeId) {
  // @req NSX-2.5-002
  // @req NSX-2.5-003
  // @req NSX-2.5-004
  // @req NSX-2.5-005
  std::string fq = qualify(scopeId, e->name);
  auto it = syms_.find(fq);
  if (it == syms_.end()) {
    addReq("NSX-A.2-019");
    diag_.error("E4021", "sema", e->loc,
                "undeclared identifier '" + e->name + "'");
    return {};
  }
  const SourceLoc &idLoc = e->idx1Loc.file.empty() ? e->loc : e->idx1Loc;
  recordSymbolRef(
      scopeId, {it->second.symbolId, idLoc, e->name, it->second.width, true});
  if (it->second.isPoisoned)
    return {};
  bool isStructReg = (it->second.kind == SymbolEntry::Kind::StructVar &&
                      it->second.structIsReg &&
                      it->second.structArrayLen == 0);
  if (it->second.kind != SymbolEntry::Kind::Reg && !isStructReg) {
    diag_.error("E4012", "sema", e->loc,
                "increment/decrement target '" + e->name +
                    "' must be a register");
    return {};
  }
  addReq("NSX-2.5-004");
  if (e->incDecOp == IncDecKind::PostInc ||
      e->incDecOp == IncDecKind::PostDec) {
    // @req NSX-3.1-032
    addReqOnce(e->incDecOp == IncDecKind::PostInc ? "NSX-2.5-003"
                                                  : "NSX-2.5-005");
    addReqOnce("NSX-3.1-032");
  } else {
    // @req NSX-3.1-033
    addReqOnce(e->incDecOp == IncDecKind::PreInc ? "NSX-2.5-002"
                                                 : "NSX-2.5-005");
    addReqOnce("NSX-3.1-033");
  }
  // @req NSX-3.1-034
  addReqOnce("NSX-3.1-034");
  return makeUniformSizedSigInfo(it->second.width);
}

bool ModuleElaborator::tryAnalyzeSpecialBitSelect(const ExprAST *e,
                                                  unsigned scopeId,
                                                  ExprEvalInfo &out) {
  if (e->children[0]->kind == ExprAST::Kind::Ident) {
    std::string fq = qualify(scopeId, e->children[0]->name);
    auto mit = syms_.find(fq);
    if (mit != syms_.end() && mit->second.kind == SymbolEntry::Kind::Mem) {
      recordSymbolRef(scopeId,
                      {mit->second.symbolId, e->children[0]->loc,
                       e->children[0]->name, mit->second.width, false});
      auto idxInfo =
          analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
      if (mit->second.isPoisoned ||
          idxInfo.kind == ExprEvalInfo::Kind::Invalid) {
        out = {};
        return true;
      }
      // @req NSX-1.4-009
      // @req NSX-2.2-002
      // @req NSX-3.1-013
      // @req NSX-3.1-014
      addReq("NSX-1.4-009");
      addReq("NSX-2.2-002");
      addReq("NSX-3.1-013");
      out = makeUniformSizedSigInfo(mit->second.width);
      return true;
    }
  }
  auto rs = tryResolveStructElem(e, scopeId, /*emitDiag=*/true);
  if (!rs.matched)
    return false;
  out = rs.valid ? makeUniformSizedSigInfo(rs.layout->totalWidth)
                 : ExprEvalInfo{};
  return true;
}

ExprEvalInfo ModuleElaborator::analyzeBitSelectExpr(const ExprAST *e,
                                                    unsigned scopeId) {
  ExprEvalInfo special;
  if (tryAnalyzeSpecialBitSelect(e, scopeId, special))
    return special;

  auto baseInfo =
      analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
  auto idxInfo =
      analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
  if (baseInfo.kind == ExprEvalInfo::Kind::Invalid ||
      idxInfo.kind == ExprEvalInfo::Kind::Invalid)
    return {};
  if (baseInfo.kind == ExprEvalInfo::Kind::UnsizedInt ||
      baseInfo.kind == ExprEvalInfo::Kind::ConstReal) {
    diag_.error("E4016", "sema", e->loc,
                baseInfo.kind == ExprEvalInfo::Kind::ConstReal
                    ? "cannot bit-select from real value"
                    : "cannot bit-select from unsized integer");
    return {};
  }
  if (idxInfo.kind == ExprEvalInfo::Kind::ConstReal) {
    diag_.error("E4016", "sema", e->idx1Loc,
                "bit-select index cannot be a real value");
    return {};
  }
  unsigned baseW = baseInfo.w.s;
  // @req NSX-2.1-003
  // @req NSX-2.4-001
  // @req NSX-2.4-002
  addReqOnce("NSX-2.1-003");
  addReqOnce("NSX-2.4-001");
  addReqOnce("NSX-2.4-002");
  if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt) {
    // @req NSX-2.4-003
    // @req NSX-2.4-021
    addReqOnce("NSX-2.4-003");
    addReqOnce("NSX-2.4-021");
    if (!idxInfo.intVal.isNegative() && idxInfo.intVal.uge(baseW)) {
      diag_.error("E4015", "sema", e->idx1Loc,
                  "bit index out of range for width " + std::to_string(baseW));
      return {};
    }
  } else {
    // @req NSX-2.4-022
    // @req NSX-2.4-023
    addReq("NSX-2.4-022");
    addReq("NSX-2.4-023");
  }
  return makeUniformSizedSigInfo(1);
}

ExprEvalInfo ModuleElaborator::analyzeSliceExpr(const ExprAST *e,
                                                unsigned scopeId) {
  if (e->children[0]->kind == ExprAST::Kind::Ident) {
    std::string fq = qualify(scopeId, e->children[0]->name);
    auto mit = syms_.find(fq);
    if (mit != syms_.end() && mit->second.kind == SymbolEntry::Kind::Mem) {
      recordSymbolRef(scopeId,
                      {mit->second.symbolId, e->children[0]->loc,
                       e->children[0]->name, mit->second.width, false});
      if (!mit->second.isPoisoned) {
        diag_.error("E4015", "sema", e->loc,
                    "cannot slice memory '" + e->children[0]->name +
                        "' directly without word address");
      }
      return {};
    }
  }
  auto baseInfo =
      analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
  auto i1Info = analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
  auto i2Info = analyzeExpr(e->children[2].get(), /*inConcat=*/false, scopeId);
  if (baseInfo.kind == ExprEvalInfo::Kind::Invalid ||
      i1Info.kind == ExprEvalInfo::Kind::Invalid ||
      i2Info.kind == ExprEvalInfo::Kind::Invalid)
    return {};
  if (baseInfo.kind == ExprEvalInfo::Kind::UnsizedInt ||
      baseInfo.kind == ExprEvalInfo::Kind::ConstReal) {
    diag_.error("E4016", "sema", e->loc,
                baseInfo.kind == ExprEvalInfo::Kind::ConstReal
                    ? "cannot slice real value"
                    : "cannot slice unsized integer");
    return {};
  }
  if (i1Info.kind != ExprEvalInfo::Kind::UnsizedInt ||
      i2Info.kind != ExprEvalInfo::Kind::UnsizedInt) {
    // @req NSX-2.4-004
    addReq("NSX-2.4-004");
    diag_.error("E4015", "sema", e->idx1Loc,
                "slice bounds must be elaboration-time constant integers");
    return {};
  }
  // @req NSX-2.4-005
  // @req NSX-2.4-006
  addReqOnce("NSX-2.4-005");
  addReqOnce("NSX-2.4-006");
  unsigned baseW = baseInfo.w.s;
  long long i1 = i1Info.intVal.getSExtValue();
  long long i2 = i2Info.intVal.getSExtValue();
  if (i1 >= static_cast<long long>(baseW) ||
      i2 >= static_cast<long long>(baseW)) {
    diag_.error("E4015", "sema", e->idx1Loc,
                "slice bounds out of range for width " + std::to_string(baseW));
    return {};
  }
  addReq("NSX-2.4-007");
  auto outW = static_cast<unsigned>(std::llabs(i1 - i2) + 1);
  return makeUniformSizedSigInfo(outW);
}

std::optional<int64_t>
ModuleElaborator::resolveNamedBitsWidth(const ExprAST *e, unsigned scopeId) {
  std::string fq = qualify(scopeId, e->name);
  if (!syms_.count(fq)) {
    auto pit = scopes_[scopeId].paramInts.find(e->name);
    if (pit != scopes_[scopeId].paramInts.end()) {
      const std::optional<int32_t> paramVal = pit->second;
      recordSymbolRef(scopeId,
                      {lookupParamSymbolId(scopeId, e->name), e->loc, e->name,
                       32, false});
      if (!paramVal.has_value()) {
        addReq("NSX-1.5-015");
        diag_.error("E4010", "sema", e->loc,
                    "unset parameter '" + e->name + "' used as literal width");
        return std::nullopt;
      }
      return static_cast<int64_t>(*paramVal);
    }
  }
  auto sit = syms_.find(fq);
  if (sit == syms_.end()) {
    diag_.error("E4021", "sema", e->loc,
                "undeclared identifier '" + e->name +
                    "' used as literal width");
    return std::nullopt;
  }
  recordSymbolRef(scopeId,
                  {sit->second.symbolId, e->loc, e->name, sit->second.width,
                   false});
  if (sit->second.isPoisoned)
    return std::nullopt;
  if (sit->second.kind != SymbolEntry::Kind::Integer) {
    diag_.error("E4010", "sema", e->loc,
                "named literal width '" + e->name +
                    "' must be an integer or parameter");
    return std::nullopt;
  }
  if (forbidStmtInteger_ && sit->second.intAssignedByStmt) {
    addReq("NSX-5.1-018");
    diag_.error("E4010", "sema", e->loc,
                "statement-assigned 'integer' '" + e->name +
                    "' cannot be used as literal width here");
    return std::nullopt;
  }
  if (!sit->second.intHasVal) {
    diag_.error("E3016", "sema", e->loc,
                "reading unset 'integer' '" + e->name + "'");
    return std::nullopt;
  }
  return static_cast<int64_t>(sit->second.intVal);
}

ExprEvalInfo ModuleElaborator::analyzeNamedBitsLitExpr(const ExprAST *e,
                                                       unsigned scopeId) {
  addReq("EBNF-098");
  addReq("NSX-2.1-023");
  auto nw = resolveNamedBitsWidth(e, scopeId);
  if (!nw.has_value())
    return {};
  if (*nw < 1 || *nw > 65535) {
    addReq("NSX-A.2-018");
    diag_.error("E4010", "sema", e->loc,
                "literal bitwidth '" + e->name + "' must be positive");
    return {};
  }
  auto w = static_cast<unsigned>(*nw);
  return makeUniformSizedSigInfo(w);
}

ExprEvalInfo ModuleElaborator::analyzeWidthCastExpr(const ExprAST *e,
                                                    unsigned scopeId) {
  unsigned cw = e->castWidth;
  const ExprAST *valAst = e->children[0].get();
  if (e->children.size() == 2) {
    auto wInfo =
        analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
    if (wInfo.kind == ExprEvalInfo::Kind::Invalid)
      return {};
    if (wInfo.kind != ExprEvalInfo::Kind::UnsizedInt ||
        wInfo.intVal.sle(0) || wInfo.intVal.uge(65536)) {
      addReq("NSX-A.2-018");
      diag_.error("E4010", "sema", e->children[0]->loc,
                  "cast width must be a positive elaboration-time integer");
      return {};
    }
    cw = static_cast<unsigned>(wInfo.intVal.getZExtValue());
    valAst = e->children[1].get();
  } else if (cw < 1) {
    addReq("NSX-A.2-018");
    diag_.error("E4010", "sema", e->loc, "cast width must be at least 1");
    return {};
  }
  auto sub = analyzeExpr(valAst, /*inConcat=*/false, scopeId);
  if (sub.kind == ExprEvalInfo::Kind::Invalid)
    return {};
  if (sub.kind == ExprEvalInfo::Kind::ConstReal) {
    diag_.error("E4012", "sema", e->loc,
                "real value must be converted with '_int(...)' before width cast");
    return {};
  }
  addReq(e->isSignedCast ? "NSX-2.4-016" : "NSX-2.4-014");
  addReq(e->isSignedCast ? "NSX-2.4-017" : "NSX-2.4-015");
  return makeUniformSizedSigInfo(cw);
}

ExprEvalInfo ModuleElaborator::analyzeConcatExpr(const ExprAST *e,
                                                 unsigned scopeId) {
  // @req NSX-2.2-001
  // @req NSX-2.2-031
  // @req NSX-2.4-009
  addReqOnce("NSX-2.2-001");
  addReqOnce("NSX-2.2-031");
  addReq("NSX-2.4-008");
  addReqOnce("NSX-2.4-009");
  if (e->children.size() == 1) {
    // @req NSX-2.4-024
    addReq("NSX-2.4-024");
  }
  unsigned sumT = 0;
  unsigned sumS = 0;
  bool bad = false;
  for (const auto &ch : e->children) {
    auto ci = analyzeExpr(ch.get(), /*inConcat=*/true, scopeId);
    if (ci.kind == ExprEvalInfo::Kind::Invalid ||
        ci.kind == ExprEvalInfo::Kind::UnsizedInt ||
        ci.kind == ExprEvalInfo::Kind::ConstReal) {
      bad = true;
      continue;
    }
    sumT += ci.w.t;
    sumS += ci.w.s;
  }
  if (bad)
    return {};
  return makeSizedSigInfo({sumT, sumS, sumS});
}

ExprEvalInfo ModuleElaborator::analyzeReplicateExpr(const ExprAST *e,
                                                    unsigned scopeId) {
  auto nInfo = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
  auto elemInfo =
      analyzeExpr(e->children[1].get(), /*inConcat=*/true, scopeId);
  if (nInfo.kind == ExprEvalInfo::Kind::Invalid ||
      elemInfo.kind == ExprEvalInfo::Kind::Invalid ||
      elemInfo.kind == ExprEvalInfo::Kind::ConstReal ||
      elemInfo.kind == ExprEvalInfo::Kind::UnsizedInt)
    return {};
  if (nInfo.kind != ExprEvalInfo::Kind::UnsizedInt || nInfo.intVal.sle(0) ||
      nInfo.intVal.uge(65536)) {
    // @req NSX-2.4-012
    addReq("NSX-2.4-012");
    diag_.error("E4010", "sema", e->children[0]->loc,
                "replication count must be a positive elaboration-time integer");
    return {};
  }
  // @req NSX-2.4-013
  addReq("NSX-2.4-011");
  addReq("NSX-2.4-013");
  auto count = static_cast<unsigned>(nInfo.intVal.getZExtValue());
  return makeSizedSigInfo(
      {count * elemInfo.w.t, count * elemInfo.w.s, count * elemInfo.w.s});
}

ExprEvalInfo ModuleElaborator::analyzeUnaryExpr(const ExprAST *e,
                                                unsigned scopeId) {
  auto sub = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
  if (sub.kind == ExprEvalInfo::Kind::Invalid)
    return {};
  if (sub.kind == ExprEvalInfo::Kind::ConstReal)
    return evalRealUnaryExpr(diag_, e, sub.realVal);
  if (sub.kind == ExprEvalInfo::Kind::UnsizedInt)
    return evalUnsizedIntUnaryExpr(diag_, e, sub.intVal);

  // @req EBNF-096
  if (e->unaryOp == UnaryOpKind::Negate) {
    addReq("EBNF-096");
    return makeSizedSigInfo({sub.w.t, sub.w.v, sub.w.v});
  }
  if (e->unaryOp == UnaryOpKind::Plus)
    return makeSizedSigInfo({sub.w.t, sub.w.v, sub.w.v});
  if (e->unaryOp == UnaryOpKind::BitNot) {
    // @req NSX-2.2-027
    // @req NSX-2.3-034
    addReq("NSX-2.3-007");
    addReqOnce("NSX-2.2-027");
    addReqOnce("NSX-2.3-034");
    return makeSizedSigInfo({sub.w.t, sub.w.v, sub.w.v});
  }
  if (e->unaryOp == UnaryOpKind::Not) {
    // @req NSX-2.2-029
    addReqOnce("NSX-2.2-029");
    addReqOnce("NSX-2.3-018");
    addReqOnce("NSX-2.3-019");
    return makeUniformSizedSigInfo(1);
  }
  // @req NSX-2.3-010
  addReqOnce("NSX-2.2-029");
  addReqOnce("NSX-2.3-010");
  if (sub.w.s < 2) {
    diag_.error("E4017", "sema", e->loc,
                "reduction operator requires signal width of at least 2");
    return {};
  }
  if (e->unaryOp == UnaryOpKind::RedNand ||
      e->unaryOp == UnaryOpKind::RedNor ||
      e->unaryOp == UnaryOpKind::RedXnor) {
    // @req NSX-2.3-012
    // @req NSX-2.3-032
    addReqOnce("NSX-2.3-012");
    addReqOnce("NSX-2.3-032");
  } else {
    // @req NSX-2.3-011
    addReqOnce("NSX-2.3-011");
  }
  return makeUniformSizedSigInfo(1);
}

ExprEvalInfo ModuleElaborator::analyzeSignalShiftOp(const ExprAST *e,
                                                    WidthTriple lw,
                                                    const ExprEvalInfo &rhs,
                                                    bool rInt) {
  // @req NSX-2.2-027
  // @req NSX-2.2-028
  // @req NSX-2.3-013
  // @req NSX-2.3-014
  // @req NSX-2.3-015
  WidthTriple outW = {lw.t, lw.v, lw.v};
  if (rInt) {
    addReqOnce("NSX-2.2-028");
    if (e->binaryOp == BinaryOpKind::Shl && rhs.intVal.isNegative()) {
      addReq("NSX-2.3-013");
      diag_.error("E4019", "sema", e->loc,
                  "negative shift amount is not permitted in '<<'");
      return {};
    }
    if (rhs.intVal.isNegative())
      addReqOnce("NSX-2.3-013");
    outW = {lw.t, lw.t, lw.t};
  } else {
    addReqOnce("NSX-2.2-027");
  }
  addReqOnce("NSX-2.3-014");
  addReqOnce("NSX-2.3-015");
  return makeSizedSigInfo(outW);
}

ExprEvalInfo ModuleElaborator::analyzeSignalBinaryOp(const ExprAST *e,
                                                     const ExprEvalInfo &lhs,
                                                     const ExprEvalInfo &rhs) {
  WidthTriple lw = lhs.w;
  bool rInt = (rhs.kind == ExprEvalInfo::Kind::UnsizedInt);
  switch (e->binaryOp) {
  case BinaryOpKind::Add:
  case BinaryOpKind::Sub: {
    // @req NSX-2.2-024
    addReq("NSX-2.3-004");
    addReq("NSX-2.3-005");
    addReqOnce("NSX-2.2-024");
    WidthTriple rw = rhs.w;
    if (rInt) {
      // @req NSX-2.2-007
      addReqOnce("NSX-2.2-007");
      rw = {lw.s, lw.s, lw.s};
    }
    unsigned mt = std::max(lw.t, rw.t);
    unsigned mv = std::max(lw.v, rw.v);
    return makeSizedSigInfo({mt, mv, mt});
  }
  case BinaryOpKind::Mul: {
    // @req NSX-2.2-025
    // @req NSX-2.3-001
    // @req NSX-2.3-002
    // @req NSX-2.3-003
    // @req NSX-2.3-006
    addReqOnce("NSX-2.2-025");
    addReqOnce("NSX-2.3-001");
    addReqOnce("NSX-2.3-002");
    addReqOnce("NSX-2.3-003");
    addReqOnce("NSX-2.3-006");
    WidthTriple rw = rInt ? WidthTriple{lw.v, lw.v, lw.v} : rhs.w;
    unsigned mv = std::max(lw.v, rw.v);
    return makeSizedSigInfo({lw.t + rw.t, mv, mv});
  }
  case BinaryOpKind::BitAnd:
  case BinaryOpKind::BitOr:
  case BinaryOpKind::BitXor: {
    // @req NSX-2.2-026
    // @req NSX-2.3-009
    addReq("NSX-2.3-008");
    addReqOnce("NSX-2.2-026");
    WidthTriple rw = rhs.w;
    if (rInt) {
      addReqOnce("NSX-2.2-007");
      addReqOnce("NSX-2.3-009");
      rw = {lw.v, lw.v, lw.v};
    }
    unsigned mt = std::max(lw.t, rw.t);
    unsigned mv = std::max(lw.v, rw.v);
    return makeSizedSigInfo({mt, mv, mv});
  }
  case BinaryOpKind::Shl:
  case BinaryOpKind::Shr:
    return analyzeSignalShiftOp(e, lw, rhs, rInt);
  case BinaryOpKind::Div:
  case BinaryOpKind::Mod:
    // @req NSX-2.3-023
    addReq("NSX-2.3-023");
    diag_.error("E4016", "sema", e->loc,
                "division and modulo are not allowed on runtime signals");
    return {};
  default:
    // @req NSX-2.2-029
    addReqOnce("NSX-2.2-029");
    if (isRelOrEqBinaryOp(e->binaryOp)) {
      addReqOnce("NSX-2.3-016");
      addReqOnce("NSX-2.3-017");
      if (e->binaryOp != BinaryOpKind::Eq && e->binaryOp != BinaryOpKind::Ne)
        addReqOnce("NSX-2.3-002");
    } else if (e->binaryOp == BinaryOpKind::LogAnd ||
               e->binaryOp == BinaryOpKind::LogOr) {
      addReqOnce("NSX-2.3-018");
      addReqOnce("NSX-2.3-019");
      addReqOnce("NSX-2.3-024");
    }
    return makeUniformSizedSigInfo(1);
  }
}

ExprEvalInfo ModuleElaborator::analyzeBinaryExpr(const ExprAST *e,
                                                 unsigned scopeId) {
  auto lhs = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
  auto rhs = analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
  if (lhs.kind == ExprEvalInfo::Kind::Invalid ||
      rhs.kind == ExprEvalInfo::Kind::Invalid)
    return {};

  if (lhs.kind == ExprEvalInfo::Kind::ConstReal ||
      rhs.kind == ExprEvalInfo::Kind::ConstReal)
    return evalRealBinaryExpr(diag_, e, lhs, rhs);

  if (lhs.kind == ExprEvalInfo::Kind::UnsizedInt &&
      rhs.kind == ExprEvalInfo::Kind::SizedSig) {
    if (e->binaryOp == BinaryOpKind::Div || e->binaryOp == BinaryOpKind::Mod) {
      addReq("NSX-2.3-023");
      diag_.error("E4016", "sema", e->loc,
                  "division and modulo are not allowed on runtime signals");
    } else {
      // @req NSX-2.2-008
      addReq("NSX-2.2-008");
      diag_.error("E4018", "sema", e->loc,
                  "unsized integer left operand cannot be inferred from right signal");
    }
    return {};
  }

  if (lhs.kind == ExprEvalInfo::Kind::UnsizedInt &&
      rhs.kind == ExprEvalInfo::Kind::UnsizedInt) {
    // @req NSX-2.2-009
    // @req NSX-2.2-010
    addReq("NSX-A.2-028");
    addReqOnce("NSX-2.2-009");
    addReqOnce("NSX-2.2-010");
    return evalUnsizedIntBinaryOp(diag_, e->binaryOp, lhs.intVal, rhs.intVal,
                                  e->loc);
  }

  return analyzeSignalBinaryOp(e, lhs, rhs);
}

ExprEvalInfo ModuleElaborator::analyzeCondExpr(const ExprAST *e,
                                               unsigned scopeId) {
  // @req NSX-2.2-011
  // @req NSX-2.2-012
  // @req NSX-2.2-020
  // @req NSX-2.2-021
  // @req NSX-2.2-022
  // @req NSX-2.2-030
  addReqOnce("NSX-2.2-011");
  addReqOnce("NSX-2.2-012");
  addReqOnce("NSX-2.2-020");
  addReqOnce("NSX-2.2-021");
  addReqOnce("NSX-2.2-022");
  addReqOnce("NSX-2.2-030");
  // Conditional evaluation & branch-only side effects
  // @req NSX-2.3-020
  // @req NSX-2.3-021
  // @req NSX-2.3-022
  // @req NSX-2.3-025
  // @req NSX-2.3-026
  // @req NSX-2.3-027
  // @req NSX-2.3-035
  // @req NSX-2.3-036
  addReqOnce("NSX-2.3-020");
  addReqOnce("NSX-2.3-021");
  addReqOnce("NSX-2.3-022");
  addReqOnce("NSX-2.3-025");
  addReqOnce("NSX-2.3-026");
  addReqOnce("NSX-2.3-027");
  addReqOnce("NSX-2.3-035");
  addReqOnce("NSX-2.3-036");
  auto ci = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
  auto ti = analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
  auto fi = analyzeExpr(e->children[2].get(), /*inConcat=*/false, scopeId);
  if (ci.kind == ExprEvalInfo::Kind::Invalid ||
      ti.kind == ExprEvalInfo::Kind::Invalid ||
      fi.kind == ExprEvalInfo::Kind::Invalid)
    return {};

  if (ti.kind == ExprEvalInfo::Kind::ConstReal ||
      fi.kind == ExprEvalInfo::Kind::ConstReal)
    return evalRealCondExpr(diag_, e, ci, ti, fi);

  if (ti.kind == ExprEvalInfo::Kind::UnsizedInt &&
      fi.kind == ExprEvalInfo::Kind::UnsizedInt) {
    ExprEvalInfo res;
    res.kind = ExprEvalInfo::Kind::UnsizedInt;
    if (ci.kind == ExprEvalInfo::Kind::UnsizedInt)
      res.intVal = !ci.intVal.isZero() ? ti.intVal : fi.intVal;
    else
      res.intVal = ti.intVal;
    return res;
  }
  if (ti.kind == ExprEvalInfo::Kind::SizedSig)
    return makeUniformSizedSigInfo(ti.w.t);
  return makeUniformSizedSigInfo(fi.w.t);
}

ExprEvalInfo ModuleElaborator::analyzeUncachedExpr(const ExprAST *e,
                                                   unsigned scopeId,
                                                   bool &shouldCache) {
  switch (e->kind) {
  case ExprAST::Kind::Error:
    return {};
  case ExprAST::Kind::Ident:
    return analyzeIdentExpr(e, scopeId);
  case ExprAST::Kind::MemberAccess:
    return analyzeMemberAccessExpr(e, scopeId);
  case ExprAST::Kind::Call:
    return analyzeCallExpr(e, scopeId, shouldCache);
  case ExprAST::Kind::IncDec:
    return analyzeIncDecExpr(e, scopeId);
  case ExprAST::Kind::BitSelect:
    return analyzeBitSelectExpr(e, scopeId);
  case ExprAST::Kind::Slice:
    return analyzeSliceExpr(e, scopeId);
  case ExprAST::Kind::UIntLit:
    return evalUIntLitExpr(e);
  case ExprAST::Kind::StringLit:
    return {};
  case ExprAST::Kind::BitsLit:
    addReqOnce("NSX-2.2-003");
    addReqOnce("NSX-2.2-023");
    return makeUniformSizedSigInfo(e->bitWidth);
  case ExprAST::Kind::RealLit: {
    // @req NSX-2.1-002
    addReq("EBNF-097");
    addReq("NSX-2.1-001");
    addReq("NSX-2.1-002");
    ExprEvalInfo res;
    res.kind = ExprEvalInfo::Kind::ConstReal;
    res.realVal = e->realVal;
    return res;
  }
  case ExprAST::Kind::NamedBitsLit:
    return analyzeNamedBitsLitExpr(e, scopeId);
  case ExprAST::Kind::WidthCast:
    return analyzeWidthCastExpr(e, scopeId);
  case ExprAST::Kind::Concat:
    return analyzeConcatExpr(e, scopeId);
  case ExprAST::Kind::Replicate:
    return analyzeReplicateExpr(e, scopeId);
  case ExprAST::Kind::Unary:
    return analyzeUnaryExpr(e, scopeId);
  case ExprAST::Kind::Binary:
    return analyzeBinaryExpr(e, scopeId);
  case ExprAST::Kind::Cond:
    return analyzeCondExpr(e, scopeId);
  }
  return {};
}

ExprEvalInfo ModuleElaborator::analyzeExpr(const ExprAST *e, bool inConcat,
                                           unsigned scopeId) {
  if (!e)
    return {};
  auto cacheIt = exprCache_.find({scopeId, elabEpoch_, e});
  if (cacheIt != exprCache_.end()) {
    if (inConcat && rejectInvalidConcatOperand(e, cacheIt->second))
      return {};
    return cacheIt->second;
  }

  bool shouldCache = true;
  ExprEvalInfo res = analyzeUncachedExpr(e, scopeId, shouldCache);
  recordExprEval(scopeId, e, res);
  if (!shouldCache)
    return res;

  exprCache_[{scopeId, elabEpoch_, e}] = res;
  if (inConcat && rejectInvalidConcatOperand(e, res))
    return {};
  return res;
}

} // namespace nsx::fe::sema_detail
