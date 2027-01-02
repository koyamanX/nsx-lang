// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/FrontendLowering.h"

#include "LoweringInternal.h"
#include "FrontendSupport.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::lowering_detail {

namespace {

FeAPInt parseHexVal256(const std::string &hexStr) {
  return parseHexToFeAPInt(256, hexStr);
}

ConstValue makeIntConstVal(const FeAPInt &v) {
  ConstValue cv;
  cv.intVal = v.sextOrTrunc(256);
  return cv;
}

ConstValue makeSizedConstVal(unsigned width, const FeAPInt &v,
                               std::string enumName = "") {
  ConstValue cv;
  cv.isSized = true;
  cv.width = width;
  cv.intVal = v.zextOrTrunc(width).zextOrTrunc(256);
  cv.enumType = std::move(enumName);
  return cv;
}

OptVal<ConstValue> evalConstMathBuiltin(const std::string &bn,
                                                 const std::vector<double> &a) {
  double d0 = a[0];
  auto wrapReal = [](double r) -> OptVal<ConstValue> {
    if (!std::isfinite(r))
      return OptVal<ConstValue>{};
    ConstValue cv;
    cv.isReal = true;
    cv.realVal = r;
    return cv;
  };
  if (bn == "_real")
    return wrapReal(d0);
  if (bn == "_sqrt")
    return (d0 < 0.0) ? OptVal<ConstValue>{} : wrapReal(std::sqrt(d0));
  if (bn == "_pow")
    return wrapReal(std::pow(d0, a[1]));
  if (bn == "_log10")
    return (d0 <= 0.0) ? OptVal<ConstValue>{} : wrapReal(std::log10(d0));
  if (bn == "_int") {
    double tr = std::trunc(d0);
    if (!std::isfinite(tr) || tr < -9.22e18 || tr > 9.22e18)
      return OptVal<ConstValue>{};
    auto sv = static_cast<uint64_t>(static_cast<int64_t>(tr));
    return makeIntConstVal(FeAPInt(256, sv, /*isSigned=*/true));
  }
  return OptVal<ConstValue>{};
}

OptVal<ConstValue> evalConstBinaryInt(BinaryOpKind op,
                                               const FeAPInt &li,
                                               const FeAPInt &ri) {
  auto bVal = [](bool b) { return makeIntConstVal(FeAPInt(256, b ? 1 : 0)); };
  unsigned sh =
      ri.getActiveBits() > 16 ? 256U : static_cast<unsigned>(ri.getZExtValue());
  switch (op) {
  case BinaryOpKind::Add:
    return makeIntConstVal(li + ri);
  case BinaryOpKind::Sub:
    return makeIntConstVal(li - ri);
  case BinaryOpKind::Mul:
    return makeIntConstVal(li * ri);
  case BinaryOpKind::Div:
    return ri.isZero() ? OptVal<ConstValue>{}
                       : makeIntConstVal(li.sdiv(ri));
  case BinaryOpKind::Mod:
    return ri.isZero() ? OptVal<ConstValue>{}
                       : makeIntConstVal(li.srem(ri));
  case BinaryOpKind::BitAnd:
    return makeIntConstVal(li & ri);
  case BinaryOpKind::BitOr:
    return makeIntConstVal(li | ri);
  case BinaryOpKind::BitXor:
    return makeIntConstVal(li ^ ri);
  case BinaryOpKind::Shl:
    return ri.isNegative() ? OptVal<ConstValue>{}
                           : makeIntConstVal(li.shl(sh));
  case BinaryOpKind::Shr:
    return ri.isNegative() ? OptVal<ConstValue>{}
                           : makeIntConstVal(li.lshr(sh));
  case BinaryOpKind::Eq:
    return bVal(li == ri);
  case BinaryOpKind::Ne:
    return bVal(li != ri);
  case BinaryOpKind::Lt:
    return bVal(li.slt(ri));
  case BinaryOpKind::Le:
    return bVal(li.sle(ri));
  case BinaryOpKind::Gt:
    return bVal(li.sgt(ri));
  case BinaryOpKind::Ge:
    return bVal(li.sge(ri));
  case BinaryOpKind::LogAnd:
    return bVal(!li.isZero() && !ri.isZero());
  case BinaryOpKind::LogOr:
    return bVal(!li.isZero() || !ri.isZero());
  }
  return OptVal<ConstValue>{};
}

OptVal<ConstValue> evalConstRealBinary(BinaryOpKind op, double ld,
                                                double rd) {
  auto wrapReal = [](double r) -> OptVal<ConstValue> {
    if (!std::isfinite(r))
      return OptVal<ConstValue>{};
    ConstValue cv;
    cv.isReal = true;
    cv.realVal = r;
    return cv;
  };
  auto bVal = [](bool b) { return makeIntConstVal(FeAPInt(256, b ? 1 : 0)); };
  switch (op) {
  case BinaryOpKind::Add:
    return wrapReal(ld + rd);
  case BinaryOpKind::Sub:
    return wrapReal(ld - rd);
  case BinaryOpKind::Mul:
    return wrapReal(ld * rd);
  case BinaryOpKind::Div:
    return (rd == 0.0) ? OptVal<ConstValue>{} : wrapReal(ld / rd);
  case BinaryOpKind::Eq:
    return bVal(ld == rd);
  case BinaryOpKind::Ne:
    return bVal(ld != rd);
  case BinaryOpKind::Lt:
    return bVal(ld < rd);
  case BinaryOpKind::Le:
    return bVal(ld <= rd);
  case BinaryOpKind::Gt:
    return bVal(ld > rd);
  case BinaryOpKind::Ge:
    return bVal(ld >= rd);
  default:
    return OptVal<ConstValue>{};
  }
}

std::unique_ptr<ExprAST> makeConstIntOrSignedExpr(const FeAPInt &val,
                                                  const SourceLoc &loc) {
  return FrontendLowerer::makeSignedIntExpr(val, loc);
}

// @req NSX-8.1-006
bool parseEnumEncodingAttrs(FrontendLowerer &low,
                            const std::vector<AttributeAST> &attrs,
                            EnumInfo::Encoding &encOut) {
  encOut = EnumInfo::Encoding::Binary;
  bool seenEncoding = false;
  bool ok = true;
  for (const auto &attr : attrs) {
    low.addReq("NSX-8.1-006");
    if (attr.name != "encoding") {
      low.diag().error("E4030", "sema", attr.loc,
                       "unsupported attribute '#[" + attr.name +
                           "]' on 'enum' (only '#[encoding(...)]' is supported)",
                       "NSX-8.1-006");
      ok = false;
      continue;
    }
    if (seenEncoding) {
      low.diag().error("E4030", "sema", attr.loc,
                       "duplicate '#[encoding(...)]' attribute on 'enum'",
                       "NSX-8.1-006");
      ok = false;
      continue;
    }
    seenEncoding = true;
    if (!attr.hasParens || attr.args.size() != 1) {
      low.diag().error("E4030", "sema", attr.loc,
                       "'#[encoding(...)]' requires exactly one argument "
                       "(binary, onehot, or gray)",
                       "NSX-8.1-006");
      ok = false;
      continue;
    }
    const std::string &arg = attr.args[0];
    if (arg == "binary") {
      encOut = EnumInfo::Encoding::Binary;
    } else if (arg == "onehot") {
      encOut = EnumInfo::Encoding::OneHot;
    } else if (arg == "gray") {
      encOut = EnumInfo::Encoding::Gray;
    } else {
      low.diag().error("E4030", "sema", attr.argLocs[0],
                       "unknown enum encoding '" + arg +
                           "' (expected 'binary', 'onehot', or 'gray')",
                       "NSX-8.1-006");
      ok = false;
    }
  }
  return ok;
}

} // namespace

std::unique_ptr<ExprAST>
FrontendLowerer::makeBitsLitExpr(unsigned width, const FeAPInt &val,
                                  const SourceLoc &loc) {
  auto e = std::make_unique<ExprAST>();
  e->kind = ExprAST::Kind::BitsLit;
  e->loc = loc;
  e->bitWidth = std::max(1U, width);
  e->hexVal = apIntToHex(val.zextOrTrunc(e->bitWidth));
  e->zMaskHex = "0";
  e->hasZ = false;
  return e;
}

std::unique_ptr<ExprAST>
FrontendLowerer::makeUIntLitExpr(uint64_t val, const SourceLoc &loc) {
  auto e = std::make_unique<ExprAST>();
  e->kind = ExprAST::Kind::UIntLit;
  e->loc = loc;
  e->uintText = std::to_string(val);
  return e;
}

std::unique_ptr<ExprAST>
FrontendLowerer::makeSignedIntExpr(const FeAPInt &val, const SourceLoc &loc) {
  if (!val.isNegative() && val.getActiveBits() <= 63U)
    return makeUIntLitExpr(val.getZExtValue(), loc);
  if (val.isNegative()) {
    FeAPInt mag = -val;
    if (!mag.isNegative() && mag.getActiveBits() <= 63U) {
      auto neg = std::make_unique<ExprAST>();
      neg->kind = ExprAST::Kind::Unary;
      neg->unaryOp = UnaryOpKind::Negate;
      neg->loc = loc;
      neg->children.push_back(makeUIntLitExpr(mag.getZExtValue(), loc));
      return neg;
    }
  }
  unsigned w = std::max(1U, val.getSignificantBits());
  return makeBitsLitExpr(w, val, loc);
}

std::unique_ptr<ExprAST>
FrontendLowerer::makeIdentExpr(const std::string &name, const SourceLoc &loc) {
  auto e = std::make_unique<ExprAST>();
  e->kind = ExprAST::Kind::Ident;
  e->loc = loc;
  e->name = name;
  return e;
}

std::unique_ptr<ExprAST> FrontendLowerer::cloneExprBasic(const ExprAST *e) {
  if (!e)
    return nullptr;
  auto c = std::make_unique<ExprAST>();
  c->kind = e->kind;
  c->loc = e->loc;
  c->parenthesized = e->parenthesized;
  c->name = e->name;
  c->memberName = e->memberName;
  c->idx1 = e->idx1;
  c->idx2 = e->idx2;
  c->idx1Loc = e->idx1Loc;
  c->idx2Loc = e->idx2Loc;
  if (e->callee)
    c->callee = cloneExprBasic(e->callee.get());
  for (const auto &ca : e->callArgs) {
    CallArgAST nca;
    nca.paramName = ca.paramName;
    nca.loc = ca.loc;
    nca.expr = cloneExprBasic(ca.expr.get());
    c->callArgs.push_back(std::move(nca));
  }
  c->uintText = e->uintText;
  c->realVal = e->realVal;
  c->namedRadix = e->namedRadix;
  c->bitWidth = e->bitWidth;
  c->hexVal = e->hexVal;
  c->zMaskHex = e->zMaskHex;
  c->hasZ = e->hasZ;
  c->castWidth = e->castWidth;
  c->isSignedCast = e->isSignedCast;
  c->isBracketWidthCast = e->isBracketWidthCast;
  c->unaryOp = e->unaryOp;
  c->binaryOp = e->binaryOp;
  c->incDecOp = e->incDecOp;
  c->attrs = e->attrs;
  c->genericArgs = cloneGenericArgsBasic(e->genericArgs);
  c->qMaskHex = e->qMaskHex;
  c->hasWildcardQ = e->hasWildcardQ;
  for (const auto &arm : e->matchArms) {
    MatchExprArmAST na;
    na.loc = arm.loc;
    na.pattern = clonePatternBasic(arm.pattern.get());
    na.body = cloneExprBasic(arm.body.get());
    c->matchArms.push_back(std::move(na));
  }
  for (const auto &ch : e->children)
    c->children.push_back(cloneExprBasic(ch.get()));
  return c;
}

GenericArgAST FrontendLowerer::cloneGenericArgBasic(const GenericArgAST &src) {
  GenericArgAST dst;
  dst.paramName = src.paramName;
  dst.loc = src.loc;
  dst.isBracketBits = src.isBracketBits;
  if (src.widthExpr)
    dst.widthExpr = cloneExprBasic(src.widthExpr.get());
  dst.targetName = src.targetName;
  dst.subArgs = cloneGenericArgsBasic(src.subArgs);
  if (src.expr)
    dst.expr = cloneExprBasic(src.expr.get());
  return dst;
}

std::vector<GenericArgAST> FrontendLowerer::cloneGenericArgsBasic(
    const std::vector<GenericArgAST> &src) {
  std::vector<GenericArgAST> out;
  out.reserve(src.size());
  for (const auto &a : src)
    out.push_back(cloneGenericArgBasic(a));
  return out;
}

std::unique_ptr<PatternAST>
FrontendLowerer::clonePatternBasic(const PatternAST *p) {
  if (!p)
    return nullptr;
  auto np = std::make_unique<PatternAST>();
  np->kind = p->kind;
  np->loc = p->loc;
  np->typeName = p->typeName;
  np->typeGenericArgs = cloneGenericArgsBasic(p->typeGenericArgs);
  np->variantName = p->variantName;
  if (p->litExpr)
    np->litExpr = cloneExprBasic(p->litExpr.get());
  if (p->rangeLo)
    np->rangeLo = clonePatternBasic(p->rangeLo.get());
  if (p->rangeHi)
    np->rangeHi = clonePatternBasic(p->rangeHi.get());
  for (const auto &it : p->items)
    np->items.push_back(clonePatternBasic(it.get()));
  return np;
}

// @req NSX-8.5-001
std::string FrontendLowerer::allocateHelperWire(ModuleLoweringEnv &env,
                                                 const std::string &stem,
                                                 unsigned width,
                                                 const SourceLoc &loc) {
  addReq("NSX-8.5-001");
  std::string cand;
  do {
    cand = stem + std::to_string(env.helperCounter++);
  } while (env.usedNames.count(cand) > 0 || env.consts.count(cand) > 0 ||
           env.sigs.count(cand) > 0 || isNslReservedWord40(cand));
  env.usedNames.insert(cand);
  unsigned w = std::max(1U, width);
  env.sigs[cand] = SigType{SigType::Kind::Bits, w, ""};
  SignalDeclAST sd;
  sd.name = cand;
  sd.loc = loc;
  sd.width = static_cast<int64_t>(w);
  sd.hasExplicitWidth = (w != 1U);
  sd.widthLoc = loc;
  env.helperWires.push_back(std::move(sd));
  return cand;
}

bool FrontendLowerer::validateNoInvalidAttrs(
    const std::vector<AttributeAST> &attrs, const char *targetKind) {
  if (attrs.empty())
    return true;
  addReq("NSX-8.1-006");
  diag_.error("E4030", "sema", attrs.front().loc,
              std::string("attributes are not permitted on ") + targetKind,
              "NSX-8.1-006");
  return false;
}

namespace {

OptVal<ConstValue> makeNamedTypeConstCast(
    FrontendLowerer &low, const std::string &tname, bool isSignedCast,
    const FeAPInt &intVal,
    const std::unordered_map<std::string, EnumInfo> &enums,
    const std::unordered_map<std::string, StructInfo> &structs) {
  if (auto eit = enums.find(tname); eit != enums.end()) {
    if (isSignedCast)
      return {};
    low.addReq("NSX-8.3-006");
    return makeSizedConstVal(eit->second.width, intVal, tname);
  }
  if (auto sit = structs.find(tname); sit != structs.end()) {
    if (isSignedCast)
      return {};
    ConstValue cv = makeSizedConstVal(sit->second.totalWidth, intVal);
    cv.structType = tname;
    return cv;
  }
  return {};
}

OptVal<ConstValue> extractConstStructField(
    const ConstValue &base, const std::string &fieldName,
    const std::unordered_map<std::string, StructInfo> &structs) {
  if (base.structType.empty())
    return {};
  auto sit = structs.find(base.structType);
  if (sit == structs.end())
    return {};
  for (const auto &f : sit->second.fields) {
    if (f.name != fieldName)
      continue;
    FeAPInt slice = base.intVal.lshr(f.lsb).zextOrTrunc(f.width);
    ConstValue res = makeSizedConstVal(f.width, slice);
    if (f.arrayCount == 0 && f.elemType.kind == SigType::Kind::Enum)
      res.enumType = f.elemType.typeName;
    else if (f.arrayCount == 0 && f.elemType.kind == SigType::Kind::Struct)
      res.structType = f.elemType.typeName;
    return res;
  }
  return {};
}

} // namespace

OptVal<ConstValue> FrontendLowerer::evalConstWidthCast(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (e->children.size() == 1) {
    auto sub = evalConstExpr(e->children[0].get(), constEnv, modEnv);
    if (!sub || sub->isReal)
      return OptVal<ConstValue>{};
    if (!sub->enumType.empty())
      addReq("NSX-8.3-006");
    FeAPInt v = e->isSignedCast ? sub->intVal.sextOrTrunc(e->castWidth)
                                : sub->intVal.zextOrTrunc(e->castWidth);
    return makeSizedConstVal(e->castWidth, v);
  }
  if (e->children.size() != 2)
    return OptVal<ConstValue>{};
  auto sub = evalConstExpr(e->children[1].get(), constEnv, modEnv);
  if (!sub || sub->isReal)
    return OptVal<ConstValue>{};
  if (!e->isBracketWidthCast && e->children[0]->kind == ExprAST::Kind::Ident) {
    if (auto named = makeNamedTypeConstCast(
            *this, e->children[0]->name, e->isSignedCast, sub->intVal, enums_,
            structs_)) {
      return named;
    }
  }
  auto wv = evalConstInt(e->children[0].get(), constEnv, modEnv);
  if (!wv || wv->isNegative() || wv->isZero() || wv->getActiveBits() > 16U)
    return OptVal<ConstValue>{};
  if (!sub->enumType.empty())
    addReq("NSX-8.3-006");
  auto tw = static_cast<unsigned>(wv->getZExtValue());
  FeAPInt v = e->isSignedCast ? sub->intVal.sextOrTrunc(tw)
                              : sub->intVal.zextOrTrunc(tw);
  return makeSizedConstVal(tw, v);
}

OptVal<ConstValue> FrontendLowerer::evalConstCallExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (!e->callee || e->callee->kind != ExprAST::Kind::Ident)
    return OptVal<ConstValue>{};
  if (auto cf = tryEvalConstFuncCall(e, constEnv, modEnv))
    return cf;
  const std::string &bn = e->callee->name;
  size_t expArgs = (bn == "_pow") ? 2 : 1;
  if (e->callArgs.size() != expArgs)
    return OptVal<ConstValue>{};
  std::vector<double> args;
  for (const auto &ca : e->callArgs) {
    if (!ca.paramName.empty())
      return OptVal<ConstValue>{};
    auto av = evalConstExpr(ca.expr.get(), constEnv, modEnv);
    if (!av || !av->enumType.empty() || !av->structType.empty())
      return OptVal<ConstValue>{};
    args.push_back(av->isReal ? av->realVal : apIntSignedToDouble(av->intVal));
  }
  return evalConstMathBuiltin(bn, args);
}

OptVal<ConstValue> FrontendLowerer::evalConstUnaryExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (e->children.empty())
    return OptVal<ConstValue>{};
  auto s = evalConstExpr(e->children[0].get(), constEnv, modEnv);
  if (!s || !s->enumType.empty() || !s->structType.empty())
    return OptVal<ConstValue>{};
  if (e->unaryOp == UnaryOpKind::Plus)
    return s;
  if (s->isReal) {
    if (e->unaryOp != UnaryOpKind::Negate)
      return OptVal<ConstValue>{};
    ConstValue cv = *s;
    cv.realVal = -cv.realVal;
    return cv;
  }
  if (e->unaryOp == UnaryOpKind::Negate)
    return makeIntConstVal(-(s->intVal));
  if (e->unaryOp == UnaryOpKind::Not)
    return makeIntConstVal(FeAPInt(256, s->intVal.isZero() ? 1 : 0));
  if (e->unaryOp == UnaryOpKind::BitNot && s->isSized)
    return makeSizedConstVal(s->width, ~(s->intVal.zextOrTrunc(s->width)));
  return OptVal<ConstValue>{};
}

OptVal<ConstValue> FrontendLowerer::evalConstBinaryExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (e->children.size() < 2)
    return OptVal<ConstValue>{};
  auto l = evalConstExpr(e->children[0].get(), constEnv, modEnv);
  auto r = evalConstExpr(e->children[1].get(), constEnv, modEnv);
  if (!l || !r)
    return OptVal<ConstValue>{};
  if (!l->enumType.empty() || !r->enumType.empty() || !l->structType.empty() ||
      !r->structType.empty()) {
    if ((e->binaryOp != BinaryOpKind::Eq && e->binaryOp != BinaryOpKind::Ne) ||
        l->enumType != r->enumType || l->structType != r->structType) {
      return OptVal<ConstValue>{};
    }
    bool eq = (l->intVal == r->intVal);
    bool res = (e->binaryOp == BinaryOpKind::Eq) ? eq : !eq;
    return makeIntConstVal(FeAPInt(256, res ? 1 : 0));
  }
  if (l->isReal || r->isReal) {
    double ld = l->isReal ? l->realVal : apIntSignedToDouble(l->intVal);
    double rd = r->isReal ? r->realVal : apIntSignedToDouble(r->intVal);
    return evalConstRealBinary(e->binaryOp, ld, rd);
  }
  return evalConstBinaryInt(e->binaryOp, l->intVal, r->intVal);
}

OptVal<ConstValue> FrontendLowerer::evalConstCompoundExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (e->kind == ExprAST::Kind::Unary)
    return evalConstUnaryExpr(e, constEnv, modEnv);
  if (e->kind == ExprAST::Kind::Binary)
    return evalConstBinaryExpr(e, constEnv, modEnv);
  if (e->kind == ExprAST::Kind::Cond) {
    if (e->children.size() < 3)
      return OptVal<ConstValue>{};
    auto c = evalConstExpr(e->children[0].get(), constEnv, modEnv);
    if (!c || !c->enumType.empty() || !c->structType.empty())
      return OptVal<ConstValue>{};
    bool truth = c->isReal ? (c->realVal != 0.0) : !c->intVal.isZero();
    return evalConstExpr(e->children[truth ? 1 : 2].get(), constEnv, modEnv);
  }
  return evalConstCallExpr(e, constEnv, modEnv);
}

OptVal<ConstValue> FrontendLowerer::evalConstConcatExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  FeAPInt acc(256, 0);
  unsigned totalW = 0;
  for (const auto &ch : e->children) {
    auto cv = evalConstExpr(ch.get(), constEnv, modEnv);
    if (!cv || !cv->isSized || cv->isReal || cv->width == 0 ||
        totalW + cv->width > 256U) {
      return OptVal<ConstValue>{};
    }
    acc = (acc << cv->width) |
          cv->intVal.zextOrTrunc(cv->width).zextOrTrunc(256);
    totalW += cv->width;
  }
  return (totalW > 0) ? makeSizedConstVal(totalW, acc)
                      : OptVal<ConstValue>{};
}

OptVal<ConstValue> FrontendLowerer::evalConstReplicateExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (e->children.size() != 2)
    return OptVal<ConstValue>{};
  if (e->children[0]->kind == ExprAST::Kind::Ident &&
      structs_.count(e->children[0]->name) &&
      e->children[1]->kind == ExprAST::Kind::Ident) {
    ExprAST synth;
    synth.kind = ExprAST::Kind::StructLit;
    synth.name = e->children[0]->name;
    synth.loc = e->loc;
    CallArgAST fa;
    fa.paramName = e->children[1]->name;
    fa.loc = e->children[1]->loc;
    fa.expr = cloneExprBasic(e->children[1].get());
    synth.callArgs.push_back(std::move(fa));
    return evalConstStructLit(&synth, constEnv, modEnv);
  }
  FeAPInt cntVal(256, 0);
  auto elem = evalConstExpr(e->children[1].get(), constEnv, modEnv);
  if (!evalConstIntVal(e->children[0].get(), constEnv, cntVal, modEnv) ||
      cntVal.isNegative() || cntVal.isZero() ||
      cntVal.ugt(FeAPInt(256, 256)) || !elem || !elem->isSized ||
      elem->isReal || elem->width == 0) {
    return OptVal<ConstValue>{};
  }
  auto cnt = static_cast<unsigned>(cntVal.getZExtValue());
  if (cnt * elem->width > 256U)
    return OptVal<ConstValue>{};
  FeAPInt acc(256, 0);
  FeAPInt unit = elem->intVal.zextOrTrunc(elem->width).zextOrTrunc(256);
  for (unsigned i = 0; i < cnt; ++i)
    acc = (acc << elem->width) | unit;
  return makeSizedConstVal(cnt * elem->width, acc);
}

OptVal<ConstValue> FrontendLowerer::evalConstExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  if (!e || e->kind == ExprAST::Kind::Error)
    return OptVal<ConstValue>{};
  switch (e->kind) {
  case ExprAST::Kind::UIntLit: {
    FeAPInt v(256, 0);
    for (char c : e->uintText)
      v = (v * 10) + static_cast<uint64_t>(c - '0');
    return makeIntConstVal(v);
  }
  case ExprAST::Kind::RealLit: {
    if (!std::isfinite(e->realVal))
      return OptVal<ConstValue>{};
    ConstValue cv;
    cv.isReal = true;
    cv.realVal = e->realVal;
    return cv;
  }
  case ExprAST::Kind::BitsLit:
    if (e->hasZ)
      return OptVal<ConstValue>{};
    return makeSizedConstVal(e->bitWidth, parseHexVal256(e->hexVal));
  case ExprAST::Kind::Ident: {
    auto it = constEnv.find(e->name);
    if (it == constEnv.end())
      return OptVal<ConstValue>{};
    if (it->second.isInheritedFromDeclare)
      addReq("NSX-8.2-002");
    return it->second;
  }
  case ExprAST::Kind::PathRef: {
    auto eit = enums_.find(e->name);
    if (eit == enums_.end())
      return OptVal<ConstValue>{};
    auto vit = eit->second.variantMap.find(e->memberName);
    if (vit == eit->second.variantMap.end())
      return OptVal<ConstValue>{};
    return makeSizedConstVal(eit->second.width, vit->second, eit->second.name);
  }
  case ExprAST::Kind::StructLit:
    return evalConstStructLit(e, constEnv, modEnv);
  case ExprAST::Kind::Concat:
    return evalConstConcatExpr(e, constEnv, modEnv);
  case ExprAST::Kind::MemberAccess: {
    if (e->children.empty())
      return OptVal<ConstValue>{};
    auto base = evalConstExpr(e->children[0].get(), constEnv, modEnv);
    return base ? extractConstStructField(*base, e->name, structs_)
                : OptVal<ConstValue>{};
  }
  case ExprAST::Kind::Replicate:
    return evalConstReplicateExpr(e, constEnv, modEnv);
  case ExprAST::Kind::WidthOf:
  case ExprAST::Kind::Clog2:
    return evalConstTypeQuery(e, constEnv, modEnv);
  case ExprAST::Kind::WidthCast:
    return evalConstWidthCast(e, constEnv, modEnv);
  case ExprAST::Kind::Unary:
  case ExprAST::Kind::Binary:
  case ExprAST::Kind::Cond:
  case ExprAST::Kind::Call:
    return evalConstCompoundExpr(e, constEnv, modEnv);
  default:
    return OptVal<ConstValue>{};
  }
}

OptVal<FeAPInt> FrontendLowerer::evalConstInt(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    const ModuleLoweringEnv *modEnv) {
  auto cv = evalConstExpr(e, constEnv, modEnv);
  if (!cv || cv->isReal || !cv->enumType.empty() || !cv->structType.empty())
    return OptVal<FeAPInt>{};
  return cv->intVal;
}

bool FrontendLowerer::evalConstIntVal(
    const ExprAST *e,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    FeAPInt &out, const ModuleLoweringEnv *modEnv) {
  auto cv = evalConstExpr(e, constEnv, modEnv);
  if (!cv || cv->isReal || !cv->enumType.empty() || !cv->structType.empty())
    return false;
  out = cv->intVal;
  return true;
}

// @req NSX-8.2-001
// @req NSX-8.3-006
// @req NSX-8.6-002
bool FrontendLowerer::evalConstDecl(
    const ConstDeclAST &cd,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    ConstValue &valOut, const ModuleLoweringEnv *modEnv) {
  addReq("NSX-8.2-001");
  validateNoInvalidAttrs(cd.attrs, "'const' declaration");
  if (cd.name == "<invalid>")
    return false;
  unsigned explicitW = 0;
  SigType namedT;
  if (cd.hasExplicitWidth) {
    FeAPInt wv(256, 0);
    if (!evalConstIntVal(cd.widthExpr.get(), constEnv, wv, modEnv) ||
        wv.isNegative() || wv.isZero() || wv.getActiveBits() > 16U) {
      diag_.error("E4011", "sema", cd.widthLoc,
                  "'const' bitwidth must be a positive compile-time integer",
                  "NSX-8.2-001");
      return false;
    }
    explicitW = static_cast<unsigned>(wv.getZExtValue());
  } else if (!cd.typeName.empty()) {
    if (!resolveNamedValueType(cd.typeName, cd.typeLoc, namedT,
                                 "NSX-8.6-002")) {
      return false;
    }
  }
  auto rhs = evalConstExpr(cd.valueExpr.get(), constEnv, modEnv);
  if (!rhs || rhs->isReal) {
    diag_.error("E4010", "sema", cd.valueExpr ? cd.valueExpr->loc : cd.loc,
                "'const' initializer for '" + cd.name +
                    "' must be a compile-time constant expression",
                "NSX-8.2-001");
    return false;
  }
  if ((cd.hasExplicitWidth || cd.isIntegerType) && !rhs->enumType.empty()) {
    addReq("NSX-8.3-006");
    diag_.error("E4031", "sema", cd.valueExpr->loc,
                "cannot initialize non-enum 'const " + cd.name +
                    "' with enum '" + rhs->enumType +
                    "' without explicit width cast",
                "NSX-8.3-006");
    return false;
  }
  if (!cd.typeName.empty()) {
    if (namedT.kind == SigType::Kind::Enum && rhs->enumType != cd.typeName) {
      addReq("NSX-8.3-006");
      diag_.error("E4031", "sema", cd.valueExpr->loc,
                  "expected enum '" + cd.typeName + "' in 'const " + cd.name +
                      "' initializer",
                  "NSX-8.3-006");
      return false;
    }
    if (namedT.kind == SigType::Kind::Struct &&
        rhs->structType != cd.typeName) {
      addReq("NSX-8.6-002");
      diag_.error("E4031", "sema", cd.valueExpr->loc,
                  "expected struct '" + cd.typeName + "' in 'const " + cd.name +
                      "' initializer",
                  "NSX-8.6-002");
      return false;
    }
  }
  valOut = *rhs;
  valOut.declLoc = cd.loc;
  if (cd.hasExplicitWidth) {
    valOut.isSized = true;
    valOut.width = explicitW;
    valOut.intVal = rhs->intVal.zextOrTrunc(explicitW).zextOrTrunc(256);
    valOut.enumType.clear();
    valOut.structType.clear();
  } else if (cd.isIntegerType) {
    valOut.isSized = false;
    valOut.width = 0;
    valOut.enumType.clear();
    valOut.structType.clear();
  }
  return true;
}

bool FrontendLowerer::populateEnumVariants(const EnumDefAST &ed,
                                            EnumInfo &info) {
  addReq("NSX-8.3-003");
  addReq("NSX-8.3-004");
  unsigned baseW = info.width;
  unsigned calcW = std::max(256U, baseW + 2U);
  FeAPInt nextBinaryVal(calcW, 0);
  std::unordered_set<std::string> usedValueHex;

  for (size_t i = 0; i < ed.variants.size(); ++i) {
    const auto &v = ed.variants[i];
    if (v.name == "<invalid>")
      continue;
    if (info.variantMap.count(v.name)) {
      diag_.error("E4020", "sema", v.loc,
                  "duplicate variant '" + v.name + "' in 'enum " + ed.name +
                      "'",
                  "NSX-8.3-001");
      return false;
    }
    FeAPInt curVal(calcW, 0);
    if (v.hasExplicitValue) {
      if (info.encoding != EnumInfo::Encoding::Binary) {
        diag_.error("E4031", "sema", v.loc,
                    "explicit variant value is not permitted with "
                    "'#[encoding(onehot)]' or '#[encoding(gray)]'",
                    "NSX-8.3-003");
        return false;
      }
      auto ev = evalConstInt(v.valueExpr.get(), topConsts_);
      if (!ev) {
        diag_.error("E4010", "sema", v.loc,
                    "enum variant '" + v.name +
                        "' value must be a compile-time integer",
                    "NSX-8.3-003");
        return false;
      }
      curVal = ev->sextOrTrunc(calcW);
    } else if (info.encoding == EnumInfo::Encoding::OneHot) {
      if (i >= baseW) {
        diag_.error("E4031", "sema", v.loc,
                    "onehot variant '" + v.name + "' exceeds " +
                        std::to_string(baseW) + "-bit enum width",
                    "NSX-8.3-004");
        return false;
      }
      curVal.setBit(static_cast<unsigned>(i));
    } else if (info.encoding == EnumInfo::Encoding::Gray) {
      uint64_t gi = static_cast<uint64_t>(i) ^ (static_cast<uint64_t>(i) >> 1U);
      curVal = FeAPInt(calcW, gi);
    } else {
      curVal = nextBinaryVal;
    }

    if (curVal.isNegative() || curVal.getActiveBits() > baseW) {
      diag_.error("E4031", "sema", v.loc,
                  "variant '" + ed.name + "::" + v.name +
                      "' value does not fit in " + std::to_string(baseW) +
                      "-bit enum width",
                  "NSX-8.3-004");
      return false;
    }
    FeAPInt stored = curVal.zextOrTrunc(baseW);
    std::string hexKey = apIntToHex(stored);
    if (!usedValueHex.insert(hexKey).second) {
      diag_.error("E4031", "sema", v.loc,
                  "duplicate discriminant value 0x" + hexKey + " in 'enum " +
                      ed.name + "'",
                  "NSX-8.3-004");
      return false;
    }
    info.variantMap[v.name] = stored;
    info.variants.emplace_back(v.name, stored);
    nextBinaryVal = curVal + FeAPInt(calcW, 1);
  }
  return true;
}

// @req NSX-8.3-001
// @req NSX-8.3-002
// @req NSX-8.3-003
// @req NSX-8.3-004
void FrontendLowerer::processTopEnum(const EnumDefAST &ed) {
  addReq("NSX-8.3-001");
  EnumInfo::Encoding enc = EnumInfo::Encoding::Binary;
  if (!parseEnumEncodingAttrs(*this, ed.attrs, enc) || ed.name == "<invalid>")
    return;
  if (enums_.count(ed.name) || structs_.count(ed.name)) {
    diag_.error("E4020", "sema", ed.loc,
                "duplicate type definition '" + ed.name + "'", "NSX-8.3-001");
    return;
  }
  if (ed.variants.empty()) {
    diag_.error("E4031", "sema", ed.loc,
                "'enum " + ed.name + "' must define at least one variant",
                "NSX-8.3-001");
    return;
  }

  unsigned baseW = 1;
  addReq("NSX-8.3-002");
  if (ed.hasExplicitWidth) {
    auto wv = evalConstInt(ed.widthExpr.get(), topConsts_);
    if (!wv || wv->isNegative() || wv->isZero() || wv->getActiveBits() > 16U) {
      diag_.error("E4011", "sema", ed.widthLoc,
                  "base width of 'enum " + ed.name +
                      "' must be a positive compile-time integer",
                  "NSX-8.3-002");
      return;
    }
    baseW = static_cast<unsigned>(wv->getZExtValue());
  } else {
    auto n = static_cast<uint32_t>(ed.variants.size());
    if (enc == EnumInfo::Encoding::OneHot)
      baseW = n;
    else
      baseW = (n <= 1U) ? 1U : log2Ceil32(n);
  }

  EnumInfo info;
  info.name = ed.name;
  info.loc = ed.loc;
  info.width = baseW;
  info.encoding = enc;
  if (populateEnumVariants(ed, info))
    enums_[ed.name] = std::move(info);
}

void FrontendLowerer::processTopConst(const ConstDeclAST &cd) {
  if (topConsts_.count(cd.name)) {
    diag_.error("E4020", "sema", cd.loc,
                "duplicate top-level constant '" + cd.name + "'",
                "NSX-8.2-001");
    return;
  }
  ConstValue cv;
  if (evalConstDecl(cd, topConsts_, cv))
    topConsts_[cd.name] = std::move(cv);
}

void FrontendLowerer::processTopConstFunc(const ConstFuncDefAST &fn) {
  registerConstFuncDef(fn, topConsts_, topConstFuncs_, /*isInherited=*/false);
}

void FrontendLowerer::processTopParam(const ParamDeclAST &pd) {
  if (pd.isString || !pd.hasDefault || !pd.defaultIntExpr)
    return;
  if (auto iv = evalConstInt(pd.defaultIntExpr.get(), topConsts_))
    topConsts_[pd.name] = makeIntConstVal(*iv);
}

// @req NSX-8.2-003
// @req NSX-8.2-004
void FrontendLowerer::expandStructItems(
    const std::vector<StructBodyItemAST> &items,
    const std::unordered_map<std::string, ConstValue> &constEnv,
    std::unordered_set<std::string> &usedLeafNames, StructDefAST &outSd,
    StructInfo &sInfo) {
  for (const auto &item : items) {
    if (item.isConstIf && item.constIf) {
      addReq("NSX-8.2-003");
      addReq("NSX-8.2-004");
      auto cv = evalConstInt(item.constIf->cond.get(), constEnv);
      if (!cv) {
        diag_.error("E4010", "sema", item.constIf->loc,
                    "'const if' condition in 'struct' must be a compile-time "
                    "integer",
                    "NSX-8.2-003");
        continue;
      }
      const auto &branch =
          !cv->isZero() ? item.constIf->thenItems : item.constIf->elseItems;
      expandStructItems(branch, constEnv, usedLeafNames, outSd, sInfo);
      continue;
    }
    appendFlattenedStructMember(item.member, constEnv, usedLeafNames, outSd,
                                  sInfo);
  }
}

void FrontendLowerer::processTopStruct(const StructDefAST &sd,
                                        SourceUnitAST &outUnit) {
  validateNoInvalidAttrs(sd.attrs, "'struct' definition");
  if (enums_.count(sd.name)) {
    diag_.error("E4020", "sema", sd.loc,
                "struct '" + sd.name + "' conflicts with enum of the same name",
                "NSX-8.3-001");
    return;
  }
  StructDefAST outSd;
  outSd.name = sd.name;
  outSd.loc = sd.loc;
  outSd.poisonedNames = sd.poisonedNames;
  outSd.hasParseError = sd.hasParseError;
  StructInfo sInfo;
  sInfo.name = sd.name;
  std::unordered_set<std::string> usedLeafNames;
  if (sd.bodyItems.empty() && !sd.members.empty()) {
    for (const auto &m : sd.members)
      appendFlattenedStructMember(m, topConsts_, usedLeafNames, outSd, sInfo);
  } else {
    expandStructItems(sd.bodyItems, topConsts_, usedLeafNames, outSd, sInfo);
  }
  if (outSd.members.empty() && !outSd.hasParseError && !diag_.hasError) {
    diag_.error("E4020", "sema", sd.loc,
                "struct '" + sd.name +
                    "' has no active members after 'const if' expansion");
  }
  finalizeStructLayout(sInfo);
  structs_[sd.name] = std::move(sInfo);
  size_t idx = outUnit.structs.size();
  outUnit.structs.push_back(std::move(outSd));
  outUnit.order.emplace_back(SourceUnitAST::TopItemKind::Struct, idx);
}

// @req NSX-8.3-005
// @req NSX-8.6-002
FrontendLowerer::PortPrefixType FrontendLowerer::resolvePortTypePrefix(
    const PortDeclAST &p,
    const std::unordered_map<std::string, ConstValue> &cEnv) {
  PortPrefixType pfx;
  if (p.hasPrefixWidth) {
    FeAPInt wv(256, 0);
    if (evalConstIntVal(p.prefixWidthExpr.get(), cEnv, wv)) {
      if (wv.isNegative() || wv.isZero() || wv.getActiveBits() > 16U) {
        // @req NSX-8.6-007
        addReq("NSX-8.6-007");
        diag_.error("E4011", "sema", p.prefixWidthLoc,
                    "port bitwidth must be at least 1", "NSX-8.6-007");
      } else {
        pfx.type = SigType{SigType::Kind::Bits,
                             static_cast<unsigned>(wv.getZExtValue()), ""};
        pfx.resolved = true;
      }
    }
    return pfx;
  }
  if (p.typeName.empty())
    return pfx;
  if (resolveNamedValueType(p.typeName, p.typeLoc, pfx.type, "NSX-8.6-002"))
    pfx.resolved = true;
  return pfx;
}

namespace {

void expandIoPortArraySignal(const SignalDeclAST &sig, unsigned cnt,
                               const SigType &elemT, DeclareInfo &dInfo,
                               std::vector<SignalDeclAST> &outSigs) {
  unsigned elemW = std::max(1U, elemT.width);
  ArrayInfo ai;
  ai.kind = ArrayInfo::Kind::IoPort;
  ai.elemType = elemT;
  ai.count = cnt;
  for (unsigned k = 0; k < cnt; ++k) {
    std::string elemName =
        mangleNslIdent(sig.name, std::to_string(k), &dInfo.usedDeclNames);
    ai.elemNames.push_back(elemName);
    dInfo.ports[elemName] = elemT;
    SignalDeclAST os;
    os.name = elemName;
    os.loc = sig.loc;
    os.widthLoc = sig.loc;
    os.hasExplicitWidth = (elemW != 1U);
    os.width = static_cast<int64_t>(elemW);
    if (elemW != 1U)
      os.widthExpr = FrontendLowerer::makeUIntLitExpr(elemW, sig.loc);
    outSigs.push_back(std::move(os));
  }
  dInfo.portArrays[sig.name] = std::move(ai);
}

unsigned populatePostfixPortSignalWidth(
    FrontendLowerer &low, const SignalDeclAST &sig,
    const std::unordered_map<std::string, ConstValue> &cEnv,
    SignalDeclAST &os) {
  if (!sig.hasExplicitWidth)
    return 1U;
  os.hasExplicitWidth = true;
  if (!sig.widthExpr) {
    os.width = sig.width;
    return (sig.width > 0) ? static_cast<unsigned>(sig.width) : 1U;
  }
  FeAPInt wv(256, 0);
  if (low.evalConstIntVal(sig.widthExpr.get(), cEnv, wv) && !wv.isNegative() &&
      !wv.isZero() && wv.getActiveBits() <= 16U) {
    auto sw = static_cast<unsigned>(wv.getZExtValue());
    os.width = static_cast<int64_t>(sw);
    os.widthExpr = FrontendLowerer::makeUIntLitExpr(sw, os.widthLoc);
    return sw;
  }
  os.widthExpr = FrontendLowerer::cloneExprBasic(sig.widthExpr.get());
  return 1U;
}

bool eval2DArrayDims(
    FrontendLowerer &low, const SignalDeclAST &sig,
    const std::unordered_map<std::string, ConstValue> &cEnv,
    const ModuleLoweringEnv *modEnv, unsigned &cntOut, unsigned &elemWOut) {
  low.addReq("NSX-8.7-001");
  FeAPInt cntVal(256, 0);
  if (!low.evalConstIntVal(sig.arrayCountExpr.get(), cEnv, cntVal, modEnv) ||
      cntVal.isNegative() || cntVal.isZero() ||
      cntVal.ugt(FeAPInt(256, 4096))) {
    low.diag().error("E4011", "sema", sig.arrayCountLoc,
                     "array element count on '" + sig.name +
                         "' must be a positive compile-time integer",
                     "NSX-8.7-001");
    return false;
  }
  FeAPInt wv(256, static_cast<uint64_t>(sig.width), /*isSigned=*/true);
  bool wOk =
      !sig.widthExpr || low.evalConstIntVal(sig.widthExpr.get(), cEnv, wv, modEnv);
  if (!wOk || wv.isNegative() || wv.isZero() || wv.getActiveBits() > 16U) {
    low.diag().error("E4011", "sema", sig.widthLoc,
                     "array element bitwidth on '" + sig.name +
                         "' must be a positive compile-time integer",
                     "NSX-8.7-001");
    return false;
  }
  cntOut = static_cast<unsigned>(cntVal.getZExtValue());
  elemWOut = static_cast<unsigned>(wv.getZExtValue());
  return true;
}

} // namespace

// @req NSX-8.7-001
void FrontendLowerer::appendLoweredPortSignal(
    const PortDeclAST &p, const SignalDeclAST &sig, const PortPrefixType &pfx,
    const std::unordered_map<std::string, ConstValue> &cEnv,
    DeclareInfo &dInfo, std::vector<SignalDeclAST> &outSigs) {
  bool hasPrefix = p.hasPrefixWidth || !p.typeName.empty();
  if (!hasPrefix && sig.arrayCountExpr) {
    unsigned cnt = 0;
    unsigned elemW = 0;
    if (!eval2DArrayDims(*this, sig, cEnv, nullptr, cnt, elemW))
      return;
    dInfo.portDirs[sig.name] = p.dir;
    expandIoPortArraySignal(sig, cnt,
                              SigType{SigType::Kind::Bits, elemW, ""},
                              dInfo, outSigs);
    return;
  }
  if (hasPrefix && sig.hasExplicitWidth) {
    addReq("NSX-8.7-001");
    FeAPInt cntVal(256, static_cast<uint64_t>(sig.width), /*isSigned=*/true);
    bool cntOk = !sig.widthExpr ||
                 evalConstIntVal(sig.widthExpr.get(), cEnv, cntVal);
    if (!cntOk || cntVal.isNegative() || cntVal.isZero() ||
        cntVal.ugt(FeAPInt(256, 4096))) {
      diag_.error("E4011", "sema", sig.widthLoc,
                  "port array count on '" + sig.name +
                      "' must be a positive compile-time integer",
                  "NSX-8.7-001");
      return;
    }
    SigType elemT =
        pfx.resolved ? pfx.type : SigType{SigType::Kind::Bits, 1U, ""};
    dInfo.portDirs[sig.name] = p.dir;
    expandIoPortArraySignal(
        sig, static_cast<unsigned>(cntVal.getZExtValue()), elemT, dInfo,
        outSigs);
    return;
  }

  SignalDeclAST os;
  os.name = sig.name;
  os.loc = sig.loc;
  os.widthLoc = sig.hasExplicitWidth ? sig.widthLoc : sig.loc;
  dInfo.usedDeclNames.insert(sig.name);
  dInfo.scalarPorts.insert(sig.name);
  dInfo.portDirs[sig.name] = p.dir;
  if (hasPrefix) {
    os.hasExplicitWidth = true;
    unsigned sw = pfx.resolved ? pfx.type.width : 1U;
    if (pfx.resolved) {
      os.width = static_cast<int64_t>(sw);
      os.widthExpr = makeUIntLitExpr(sw, os.widthLoc);
    } else if (p.prefixWidthExpr) {
      os.widthExpr = cloneExprBasic(p.prefixWidthExpr.get());
    }
    dInfo.ports[sig.name] =
        pfx.resolved ? pfx.type : SigType{SigType::Kind::Bits, sw, ""};
    outSigs.push_back(std::move(os));
    return;
  }
  unsigned sw = populatePostfixPortSignalWidth(*this, sig, cEnv, os);
  dInfo.ports[sig.name] = SigType{SigType::Kind::Bits, sw, ""};
  outSigs.push_back(std::move(os));
}

PortDeclAST FrontendLowerer::lowerPortDecl(
    const PortDeclAST &p,
    const std::unordered_map<std::string, ConstValue> &cEnv,
    DeclareInfo &dInfo) {
  PortDeclAST outP;
  outP.dir = p.dir;
  PortPrefixType pfx = resolvePortTypePrefix(p, cEnv);
  for (const auto &sig : p.signals)
    appendLoweredPortSignal(p, sig, pfx, cEnv, dInfo, outP.signals);
  return outP;
}

void FrontendLowerer::expandDeclareParamItems(
    const std::vector<ParamDeclAST> &params,
    std::unordered_map<std::string, ConstValue> &cEnv, DeclareAST &outDecl) {
  for (const auto &pr : params) {
    ParamDeclAST opr;
    opr.isString = pr.isString;
    opr.name = pr.name;
    opr.loc = pr.loc;
    opr.hasDefault = pr.hasDefault;
    opr.defaultStr = pr.defaultStr;
    opr.defaultLoc = pr.defaultLoc;
    if (!pr.isString && pr.hasDefault && pr.defaultIntExpr) {
      if (auto iv = evalConstInt(pr.defaultIntExpr.get(), cEnv)) {
        cEnv[pr.name] = makeIntConstVal(*iv);
        opr.defaultIntExpr = makeConstIntOrSignedExpr(*iv, pr.defaultLoc);
      } else {
        opr.defaultIntExpr = cloneExprBasic(pr.defaultIntExpr.get());
      }
    }
    outDecl.params.push_back(std::move(opr));
  }
}

void FrontendLowerer::expandDeclareConstItem(
    const ConstDeclAST &cd, const std::string &declName,
    std::unordered_map<std::string, ConstValue> &cEnv, DeclareInfo &dInfo) {
  if (dInfo.consts.count(cd.name) || dInfo.ports.count(cd.name) ||
      dInfo.portArrays.count(cd.name)) {
    diag_.error("E4020", "sema", cd.loc,
                "duplicate declaration '" + cd.name + "' in 'declare " +
                    declName + "'",
                "NSX-8.2-001");
    return;
  }
  ConstValue cv;
  if (evalConstDecl(cd, cEnv, cv)) {
    cv.isInheritedFromDeclare = true;
    cEnv[cd.name] = cv;
    dInfo.consts[cd.name] = std::move(cv);
  }
}

// @req NSX-8.2-002
// @req NSX-8.2-003
// @req NSX-8.2-004
void FrontendLowerer::expandDeclareItems(
    const std::vector<DeclareBodyItemAST> &items,
    std::unordered_map<std::string, ConstValue> &cEnv, DeclareAST &outDecl,
    DeclareInfo &dInfo) {
  for (const auto &item : items) {
    switch (item.kind) {
    case DeclareBodyItemAST::Kind::Param:
      expandDeclareParamItems(item.params, cEnv, outDecl);
      break;
    case DeclareBodyItemAST::Kind::Const:
      expandDeclareConstItem(item.constDecl, outDecl.name, cEnv, dInfo);
      break;
    case DeclareBodyItemAST::Kind::ConstFunc:
      if (item.constFunc) {
        registerConstFuncDef(*item.constFunc, cEnv, dInfo.constFuncs,
                               /*isInherited=*/true);
      }
      break;
    case DeclareBodyItemAST::Kind::Port:
      outDecl.ports.push_back(lowerPortDecl(item.port, cEnv, dInfo));
      break;
    case DeclareBodyItemAST::Kind::ControlPort:
      for (const auto &cp : item.controlPorts)
        expandControlPortDecl(cp, cEnv, outDecl, dInfo);
      break;
    case DeclareBodyItemAST::Kind::ConstIf:
      if (!item.constIf)
        break;
      addReq("NSX-8.2-003");
      addReq("NSX-8.2-004");
      if (auto cv = evalConstInt(item.constIf->cond.get(), cEnv)) {
        const auto &branch =
            !cv->isZero() ? item.constIf->thenItems : item.constIf->elseItems;
        expandDeclareItems(branch, cEnv, outDecl, dInfo);
      } else {
        diag_.error("E4010", "sema", item.constIf->loc,
                    "'const if' condition in 'declare' must be a "
                    "compile-time integer",
                    "NSX-8.2-003");
      }
      break;
    }
  }
}

void FrontendLowerer::processTopDeclare(const DeclareAST &d,
                                         SourceUnitAST &outUnit) {
  validateNoInvalidAttrs(d.attrs, "'declare'");
  DeclareAST outD;
  outD.name = d.name;
  outD.loc = d.loc;
  outD.endLoc = d.endLoc;
  outD.isInterface = d.isInterface;
  outD.isSimulation = d.isSimulation;
  outD.hasParseError = d.hasParseError;
  outD.failedOpenBrace = d.failedOpenBrace;
  outD.hasCloseBrace = d.hasCloseBrace;
  outD.poisonedNames = d.poisonedNames;

  DeclareInfo dInfo;
  dInfo.name = d.name;
  auto cEnv = topConsts_;
  if (d.bodyItems.empty() &&
      (!d.ports.empty() || !d.controlPorts.empty() || !d.params.empty())) {
    for (const auto &pr : d.params) {
      ParamDeclAST opr;
      opr.isString = pr.isString;
      opr.name = pr.name;
      opr.loc = pr.loc;
      opr.hasDefault = pr.hasDefault;
      opr.defaultStr = pr.defaultStr;
      opr.defaultLoc = pr.defaultLoc;
      if (pr.defaultIntExpr)
        opr.defaultIntExpr = cloneExprBasic(pr.defaultIntExpr.get());
      outD.params.push_back(std::move(opr));
    }
    for (const auto &p : d.ports)
      outD.ports.push_back(lowerPortDecl(p, cEnv, dInfo));
    for (const auto &cp : d.controlPorts) {
      dInfo.scalarCtrlPorts.insert(cp.name);
      dInfo.ctrlKinds[cp.name] = cp.kind;
      dInfo.ctrlParams[cp.name] = cp.paramNames;
      if (!cp.returnName.empty())
        dInfo.ctrlReturn[cp.name] = cp.returnName;
      outD.controlPorts.push_back(cp);
    }
  } else {
    expandDeclareItems(d.bodyItems, cEnv, outD, dInfo);
  }
  declares_[d.name] = std::move(dInfo);

  size_t idx = outUnit.declares.size();
  outUnit.declares.push_back(std::move(outD));
  outUnit.order.emplace_back(SourceUnitAST::TopItemKind::Declare, idx);
}

bool FrontendLowerer::checkTypeCompatibility(const SigType &expected,
                                              const SigType &actual,
                                              const SourceLoc &loc,
                                              const std::string &contextMsg) {
  if (expected.kind == SigType::Kind::Unknown ||
      actual.kind == SigType::Kind::Unknown) {
    return true;
  }
  bool expEnum = (expected.kind == SigType::Kind::Enum);
  bool actEnum = (actual.kind == SigType::Kind::Enum);
  bool expStruct = (expected.kind == SigType::Kind::Struct);
  bool actStruct = (actual.kind == SigType::Kind::Struct);
  if (expStruct && actStruct && expected.typeName != actual.typeName) {
    addReq("NSX-8.6-002");
    diag_.error("E4031", "sema", loc,
                "type mismatch " + contextMsg + ": expected struct '" +
                    expected.typeName + "', got struct '" + actual.typeName +
                    "'",
                "NSX-8.6-002");
    return false;
  }
  if ((expStruct && actEnum) || (expEnum && actStruct)) {
    addReq("NSX-8.6-002");
    diag_.error("E4031", "sema", loc,
                "type mismatch " + contextMsg +
                    ": cannot implicitly convert between struct and enum",
                "NSX-8.6-002");
    return false;
  }
  if (!expEnum && !actEnum)
    return true;
  if (expEnum && actEnum && expected.typeName == actual.typeName)
    return true;
  addReq("NSX-8.3-006");
  std::string expDesc = expEnum ? ("enum '" + expected.typeName + "'")
                                : "non-enum bit-vector/integer";
  std::string actDesc = actEnum ? ("enum '" + actual.typeName + "'")
                                : "non-enum bit-vector/integer";
  diag_.error("E4031", "sema", loc,
              "type mismatch " + contextMsg + ": expected " + expDesc +
                  ", got " + actDesc + " (use explicit cast)",
              "NSX-8.3-006");
  return false;
}

void FrontendLowerer::collectUsedNamesInStmt(
    const StmtAST *st, std::unordered_set<std::string> &names) {
  if (!st)
    return;
  if (st->kind == StmtAST::Kind::Decl) {
    const auto &di = st->declItem;
    for (const auto &w : di.wires)
      names.insert(w.name);
    for (const auto &r : di.regs)
      names.insert(r.sig.name);
    for (const auto &m : di.mems)
      names.insert(m.name);
    for (const auto &fs : di.funcSelfs)
      names.insert(fs.name);
    for (const auto &p : di.procDecls)
      names.insert(p.name);
    for (const auto &nd : di.nameDecls)
      names.insert(nd.name);
    for (const auto &sv : di.structVar.vars)
      names.insert(sv.name);
    for (const auto &inst : di.submodule.instances)
      names.insert(inst.name);
    if (di.constDecl)
      names.insert(di.constDecl->name);
    return;
  }
  if (!st->lhsName.empty())
    names.insert(st->lhsName);
  collectUsedNamesInStmt(st->thenBranch.get(), names);
  collectUsedNamesInStmt(st->elseBranch.get(), names);
  for (const auto &ch : st->stmts)
    collectUsedNamesInStmt(ch.get(), names);
  for (const auto &ech : st->elseStmts)
    collectUsedNamesInStmt(ech.get(), names);
  for (const auto &br : st->branches)
    collectUsedNamesInStmt(br.body.get(), names);
  for (const auto &arm : st->matchArms)
    collectUsedNamesInStmt(arm.body.get(), names);
}

SigType FrontendLowerer::lookupMemberBaseType(
    const std::string &baseName, const std::string &fieldName,
    const ModuleLoweringEnv &env) {
  auto sit = env.sigs.find(baseName);
  if (sit != env.sigs.end() && sit->second.kind == SigType::Kind::Struct) {
    auto stIt = structs_.find(sit->second.typeName);
    if (stIt != structs_.end()) {
      for (const auto &f : stIt->second.fields) {
        if (f.name == fieldName && f.arrayCount == 0)
          return f.elemType;
      }
    }
  }
  auto cit = env.childModules.find(baseName);
  if (cit == env.childModules.end())
    return {};
  auto dit = declares_.find(cit->second);
  if (dit == declares_.end())
    return {};
  auto pit = dit->second.ports.find(fieldName);
  return (pit != dit->second.ports.end()) ? pit->second : SigType{};
}

SigType FrontendLowerer::lookupLhsType(const ExprAST *lhs,
                                          const ModuleLoweringEnv &env) {
  if (!lhs)
    return {};
  if (lhs->kind == ExprAST::Kind::Ident) {
    auto it = env.sigs.find(lhs->name);
    return (it != env.sigs.end()) ? it->second : SigType{};
  }
  if (lhs->kind == ExprAST::Kind::MemberAccess && !lhs->children.empty()) {
    const ExprAST *base = lhs->children[0].get();
    if (base->kind == ExprAST::Kind::BitSelect && !base->children.empty())
      base = base->children[0].get();
    if (base->kind == ExprAST::Kind::Ident)
      return lookupMemberBaseType(base->name, lhs->name, env);
  }
  if (lhs->kind == ExprAST::Kind::BitSelect)
    return SigType{SigType::Kind::Bits, 1U, ""};
  return {};
}

bool FrontendLowerer::tryLowerNamedTypeCastExpr(const ExprAST *e,
                                                   ModuleLoweringEnv &env,
                                                   LoweredExprResult &out) {
  if (e->isBracketWidthCast || e->children[0]->kind != ExprAST::Kind::Ident)
    return false;
  const std::string &tname = e->children[0]->name;
  if (enums_.count(tname)) {
    addReq("NSX-8.3-006");
    const auto &ei = enums_.at(tname);
    if (e->isSignedCast) {
      diag_.error("E4031", "sema", e->loc,
                  "signed '#' cast cannot target enum '" + ei.name + "'",
                  "NSX-8.3-006");
    }
    auto sub = lowerExpr(e->children[1].get(), env);
    auto wc = std::make_unique<ExprAST>();
    wc->kind = ExprAST::Kind::WidthCast;
    wc->loc = e->loc;
    wc->castWidth = ei.width;
    wc->isSignedCast = false;
    wc->children.push_back(std::move(sub.expr));
    out = {std::move(wc),
           SigType{SigType::Kind::Enum, ei.width, ei.name}};
    return true;
  }
  if (!structs_.count(tname))
    return false;
  const auto &si = structs_.at(tname);
  if (e->isSignedCast) {
    diag_.error("E4031", "sema", e->loc,
                "signed '#' cast cannot target struct '" + si.name + "'");
  }
  auto sub = lowerExpr(e->children[1].get(), env);
  auto wc = std::make_unique<ExprAST>();
  wc->kind = ExprAST::Kind::WidthCast;
  wc->loc = e->loc;
  wc->castWidth = si.totalWidth;
  wc->isSignedCast = false;
  wc->children.push_back(std::move(sub.expr));
  out = {std::move(wc),
         SigType{SigType::Kind::Struct, si.totalWidth, si.name}};
  return true;
}

LoweredExprResult FrontendLowerer::lowerWidthCastExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  if (e->children.size() == 1) {
    auto sub = lowerExpr(e->children[0].get(), env);
    if (sub.type.kind == SigType::Kind::Enum)
      addReq("NSX-8.3-006");
    auto wc = std::make_unique<ExprAST>();
    wc->kind = ExprAST::Kind::WidthCast;
    wc->loc = e->loc;
    wc->castWidth = e->castWidth;
    wc->isSignedCast = e->isSignedCast;
    wc->children.push_back(std::move(sub.expr));
    return {std::move(wc), SigType{SigType::Kind::Bits, e->castWidth, ""}};
  }
  LoweredExprResult namedRes;
  if (tryLowerNamedTypeCastExpr(e, env, namedRes))
    return namedRes;
  auto wExpr = lowerExpr(e->children[0].get(), env);
  auto sub = lowerExpr(e->children[1].get(), env);
  if (sub.type.kind == SigType::Kind::Enum)
    addReq("NSX-8.3-006");
  if (auto wv = evalConstInt(e->children[0].get(), env.consts, &env)) {
    if (wv->isNegative() || wv->isZero() || wv->getActiveBits() > 16U) {
      if (e->isBracketWidthCast)
        addReq("NSX-8.6-007");
      diag_.error("E4011", "sema", e->loc,
                  "cast width must be a positive integer",
                  e->isBracketWidthCast ? "NSX-8.6-007" : "");
      return {makeIdentExpr("<invalid>", e->loc), {}};
    }
    auto tw = static_cast<unsigned>(wv->getZExtValue());
    auto wc = std::make_unique<ExprAST>();
    wc->kind = ExprAST::Kind::WidthCast;
    wc->loc = e->loc;
    wc->castWidth = tw;
    wc->isSignedCast = e->isSignedCast;
    wc->children.push_back(std::move(sub.expr));
    return {std::move(wc), SigType{SigType::Kind::Bits, tw, ""}};
  }
  if (e->isBracketWidthCast) {
    addReq("NSX-8.6-007");
    diag_.error("E4011", "sema", e->loc,
                "'bit<W>' cast width must be a positive compile-time integer",
                "NSX-8.6-007");
    return {makeIdentExpr("<invalid>", e->loc), {}};
  }
  auto wc = std::make_unique<ExprAST>();
  wc->kind = ExprAST::Kind::WidthCast;
  wc->loc = e->loc;
  wc->isSignedCast = e->isSignedCast;
  wc->children.push_back(std::move(wExpr.expr));
  wc->children.push_back(std::move(sub.expr));
  return {std::move(wc), {}};
}

namespace {

std::string extractChildInstIdent(const ExprAST *cBase) {
  if (!cBase)
    return "";
  if (cBase->kind == ExprAST::Kind::Ident)
    return cBase->name;
  if (cBase->kind == ExprAST::Kind::BitSelect && !cBase->children.empty() &&
      cBase->children[0]->kind == ExprAST::Kind::Ident) {
    return cBase->children[0]->name;
  }
  return "";
}

bool isBuiltinMathCallee(const ExprAST *callee) {
  if (!callee || callee->kind != ExprAST::Kind::Ident)
    return false;
  const std::string &n = callee->name;
  return n == "_int" || n == "_real" || n == "_sqrt" || n == "_pow" ||
         n == "_log10";
}

bool resolveCtrlArrayIndex(FrontendLowerer &low, const ModuleLoweringEnv &env,
                             const CtrlArrayInfo &cai, const ExprAST *idxE,
                             std::string &fnNameOut) {
  low.addReq("NSX-8.7-003");
  FeAPInt kv(256, 0);
  if (!low.evalConstIntVal(idxE, env.consts, kv, &env)) {
    low.diag().error("E4010", "sema", idxE->loc,
                     "control port array index must be a compile-time integer",
                     "NSX-8.7-003");
    return false;
  }
  if (kv.isNegative() || kv.uge(FeAPInt(256, cai.count))) {
    low.diag().error("E4012", "sema", idxE->loc,
                     "control port array index out of bounds", "NSX-8.7-003");
    return false;
  }
  fnNameOut = cai.elemNames[static_cast<size_t>(kv.getZExtValue())];
  return true;
}

struct IndexedCtrlCallResult {
  bool matched = false;
  bool ok = false;
};

IndexedCtrlCallResult tryResolveIndexedCtrlCall(
    FrontendLowerer &low, const ExprAST *callee, ModuleLoweringEnv &env,
    const DeclareInfo *&targetDecl, std::string &fnName,
    std::unique_ptr<ExprAST> &loweredCalleeOut) {
  const ExprAST *base0 = callee->children[0].get();
  if (base0->kind == ExprAST::Kind::Ident && env.ctrlArrays.count(base0->name)) {
    if (!resolveCtrlArrayIndex(low, env, env.ctrlArrays.at(base0->name),
                                 callee->children[1].get(), fnName)) {
      loweredCalleeOut = FrontendLowerer::makeIdentExpr("<invalid>", callee->loc);
      return {true, false};
    }
    loweredCalleeOut = FrontendLowerer::makeIdentExpr(fnName, callee->loc);
    return {true, true};
  }
  if (base0->kind != ExprAST::Kind::MemberAccess || base0->children.empty())
    return {false, false};
  std::string childInst = extractChildInstIdent(base0->children[0].get());
  auto cit = env.childModules.find(childInst);
  if (cit == env.childModules.end() || !low.declares().count(cit->second))
    return {false, false};
  targetDecl = &low.declares().at(cit->second);
  auto cait = targetDecl->ctrlArrays.find(base0->name);
  if (cait == targetDecl->ctrlArrays.end())
    return {false, false};
  if (!resolveCtrlArrayIndex(low, env, cait->second,
                               callee->children[1].get(), fnName)) {
    loweredCalleeOut = FrontendLowerer::makeIdentExpr("<invalid>", callee->loc);
    return {true, false};
  }
  auto newMa = std::make_unique<ExprAST>();
  newMa->kind = ExprAST::Kind::MemberAccess;
  newMa->loc = callee->loc;
  newMa->name = fnName;
  newMa->children.push_back(low.lowerExpr(base0->children[0].get(), env).expr);
  loweredCalleeOut = std::move(newMa);
  return {true, true};
}

} // namespace

bool FrontendLowerer::resolveCallTargetDecl(
    const ExprAST *callee, ModuleLoweringEnv &env,
    const DeclareInfo *&targetDecl, std::string &fnName,
    std::unique_ptr<ExprAST> &loweredCalleeOut) {
  targetDecl = nullptr;
  fnName.clear();
  if (!callee)
    return true;
  if (callee->kind == ExprAST::Kind::Ident) {
    if (env.ctrlArrays.count(callee->name)) {
      addReq("NSX-8.7-003");
      diag_.error("E4016", "sema", callee->loc,
                  "control port array '" + callee->name +
                      "' requires an element index",
                  "NSX-8.7-003");
      loweredCalleeOut = makeIdentExpr("<invalid>", callee->loc);
      return false;
    }
    fnName = callee->name;
    loweredCalleeOut = makeIdentExpr(fnName, callee->loc);
    return true;
  }
  if (callee->kind == ExprAST::Kind::BitSelect && callee->children.size() == 2) {
    auto res = tryResolveIndexedCtrlCall(*this, callee, env, targetDecl,
                                           fnName, loweredCalleeOut);
    if (res.matched)
      return res.ok;
  }

  auto lc = lowerExpr(callee, env);
  if (callee->kind == ExprAST::Kind::MemberAccess && !callee->children.empty()) {
    std::string childInst = extractChildInstIdent(callee->children[0].get());
    auto cit = env.childModules.find(childInst);
    if (!childInst.empty() && cit != env.childModules.end() &&
        declares_.count(cit->second)) {
      targetDecl = &declares_.at(cit->second);
    }
    fnName = callee->name;
    if (targetDecl && targetDecl->ctrlArrays.count(fnName)) {
      addReq("NSX-8.7-003");
      diag_.error("E4016", "sema", callee->loc,
                  "control port array '" + fnName +
                      "' requires an element index",
                  "NSX-8.7-003");
      loweredCalleeOut = makeIdentExpr("<invalid>", callee->loc);
      return false;
    }
  }
  loweredCalleeOut = std::move(lc.expr);
  return true;
}

LoweredExprResult FrontendLowerer::lowerCallExpr(const ExprAST *e,
                                                      ModuleLoweringEnv &env) {
  LoweredExprResult cfOut;
  if (tryInlineConstFuncCall(e, env, cfOut))
    return cfOut;

  if (env.inConstFuncInline && !isBuiltinMathCallee(e->callee.get())) {
    addReq("NSX-8.8-002");
    diag_.error("E4035", "sema", e->loc,
                "control port or procedure call is not permitted inside "
                "'const func'",
                "NSX-8.8-002");
    return {makeIdentExpr("<invalid>", e->loc), {}};
  }

  auto cl = std::make_unique<ExprAST>();
  cl->kind = ExprAST::Kind::Call;
  cl->loc = e->loc;
  cl->name = e->name;
  const DeclareInfo *targetDecl = nullptr;
  std::string fnName;
  if (!resolveCallTargetDecl(e->callee.get(), env, targetDecl, fnName,
                               cl->callee)) {
    return {makeIdentExpr("<invalid>", e->loc), {}};
  }
  if (!fnName.empty() && cl->callee &&
      cl->callee->kind == ExprAST::Kind::Ident) {
    cl->name = fnName;
  }

  const auto &ctrlMap = targetDecl ? targetDecl->ctrlParams : env.ctrlParams;
  auto pmIt = ctrlMap.find(fnName);
  const std::vector<std::string> *paramList =
      (pmIt != ctrlMap.end()) ? &pmIt->second : nullptr;
  const auto &portTypes = targetDecl ? targetDecl->ports : env.sigs;
  std::string argCtx = "in argument to '";
  argCtx.append(fnName).append("'");

  for (size_t i = 0; i < e->callArgs.size(); ++i) {
    CallArgAST nca;
    nca.paramName = e->callArgs[i].paramName;
    nca.loc = e->callArgs[i].loc;
    auto la = lowerExpr(e->callArgs[i].expr.get(), env);
    if (paramList != nullptr) {
      std::string pname =
          (!nca.paramName.empty() || i >= paramList->size())
              ? nca.paramName
              : (*paramList)[i];
      auto pit = portTypes.find(pname);
      if (pit != portTypes.end())
        checkTypeCompatibility(pit->second, la.type, nca.loc, argCtx);
    }
    nca.expr = std::move(la.expr);
    cl->callArgs.push_back(std::move(nca));
  }
  SigType retType{SigType::Kind::Bits, 1U, ""};
  const auto &retMap = targetDecl ? targetDecl->ctrlReturn : env.ctrlReturn;
  auto rit = retMap.find(fnName);
  if (rit != retMap.end()) {
    auto pit = portTypes.find(rit->second);
    if (pit != portTypes.end())
      retType = pit->second;
  }
  return {std::move(cl), retType};
}

LoweredExprResult FrontendLowerer::lowerConcatOrReplicateExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  if (e->kind == ExprAST::Kind::Concat) {
    auto cat = std::make_unique<ExprAST>();
    cat->kind = ExprAST::Kind::Concat;
    cat->loc = e->loc;
    unsigned totalW = 0;
    for (const auto &ch : e->children) {
      auto sub = lowerExpr(ch.get(), env);
      if (sub.type.kind == SigType::Kind::Enum) {
        addReq("NSX-8.3-006");
        diag_.error("E4031", "sema", ch->loc,
                    "cannot concatenate enum '" + sub.type.typeName +
                        "' without explicit width cast",
                    "NSX-8.3-006");
      }
      totalW += sub.type.width;
      cat->children.push_back(std::move(sub.expr));
    }
    return {std::move(cat), SigType{SigType::Kind::Bits, totalW, ""}};
  }
  if (e->children.size() == 2 && e->children[0]->kind == ExprAST::Kind::Ident &&
      structs_.count(e->children[0]->name) &&
      e->children[1]->kind == ExprAST::Kind::Ident) {
    return lowerOneFieldShorthandStructLit(
        e->children[0]->name, e->children[1].get(), e->loc, env);
  }
  auto cnt = lowerExpr(e->children[0].get(), env);
  auto elem = lowerExpr(e->children[1].get(), env);
  if (cnt.type.kind == SigType::Kind::Enum ||
      elem.type.kind == SigType::Kind::Enum) {
    addReq("NSX-8.3-006");
    diag_.error("E4031", "sema", e->loc,
                "cannot replicate enum without explicit width cast",
                "NSX-8.3-006");
  }
  unsigned totalW = 0;
  if (auto cv = evalConstInt(e->children[0].get(), env.consts)) {
    if (!cv->isNegative() && cv->getActiveBits() <= 16U)
      totalW = static_cast<unsigned>(cv->getZExtValue()) * elem.type.width;
  }
  auto rep = std::make_unique<ExprAST>();
  rep->kind = ExprAST::Kind::Replicate;
  rep->loc = e->loc;
  rep->children.push_back(std::move(cnt.expr));
  rep->children.push_back(std::move(elem.expr));
  return {std::move(rep), SigType{SigType::Kind::Bits, totalW, ""}};
}

LoweredExprResult FrontendLowerer::lowerUnaryOrBinaryExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  if (e->kind == ExprAST::Kind::Unary) {
    auto sub = lowerExpr(e->children[0].get(), env);
    if (sub.type.kind == SigType::Kind::Enum) {
      addReq("NSX-8.3-006");
      diag_.error("E4031", "sema", e->loc,
                  "cannot apply unary operator to enum '" + sub.type.typeName +
                      "' without explicit width cast",
                  "NSX-8.3-006");
    }
    auto un = std::make_unique<ExprAST>();
    un->kind = ExprAST::Kind::Unary;
    un->unaryOp = e->unaryOp;
    un->loc = e->loc;
    un->children.push_back(std::move(sub.expr));
    bool isOneBit = (e->unaryOp != UnaryOpKind::BitNot &&
                     e->unaryOp != UnaryOpKind::Negate &&
                     e->unaryOp != UnaryOpKind::Plus);
    return {std::move(un),
            isOneBit ? SigType{SigType::Kind::Bits, 1U, ""} : sub.type};
  }
  auto l = lowerExpr(e->children[0].get(), env);
  auto r = lowerExpr(e->children[1].get(), env);
  bool lEnum = (l.type.kind == SigType::Kind::Enum);
  bool rEnum = (r.type.kind == SigType::Kind::Enum);
  bool sameEnumEq =
      (e->binaryOp == BinaryOpKind::Eq || e->binaryOp == BinaryOpKind::Ne) &&
      lEnum && rEnum && l.type.typeName == r.type.typeName;
  if ((lEnum || rEnum) && !sameEnumEq) {
    addReq("NSX-8.3-006");
    diag_.error("E4031", "sema", e->loc,
                "cannot apply binary operator to enum without explicit cast",
                "NSX-8.3-006");
  }
  bool lStruct = (l.type.kind == SigType::Kind::Struct);
  bool rStruct = (r.type.kind == SigType::Kind::Struct);
  if ((lStruct && rStruct && l.type.typeName != r.type.typeName) ||
      (lStruct && rEnum) || (lEnum && rStruct)) {
    addReq("NSX-8.6-002");
    diag_.error("E4031", "sema", e->loc,
                "cannot compare incompatible composite types", "NSX-8.6-002");
  }
  auto bn = std::make_unique<ExprAST>();
  bn->kind = ExprAST::Kind::Binary;
  bn->binaryOp = e->binaryOp;
  bn->loc = e->loc;
  bn->children.push_back(std::move(l.expr));
  bn->children.push_back(std::move(r.expr));
  bool isBoolOp =
      (e->binaryOp == BinaryOpKind::Eq || e->binaryOp == BinaryOpKind::Ne ||
       e->binaryOp == BinaryOpKind::Lt || e->binaryOp == BinaryOpKind::Le ||
       e->binaryOp == BinaryOpKind::Gt || e->binaryOp == BinaryOpKind::Ge ||
       e->binaryOp == BinaryOpKind::LogAnd ||
       e->binaryOp == BinaryOpKind::LogOr);
  if (isBoolOp)
    return {std::move(bn), SigType{SigType::Kind::Bits, 1U, ""}};
  unsigned resW = std::max(l.type.width, r.type.width);
  return {std::move(bn),
          (resW > 0) ? SigType{SigType::Kind::Bits, resW, ""}
                     : SigType{SigType::Kind::UnsizedInt, 0, ""}};
}

LoweredExprResult FrontendLowerer::lowerSelectOrOperatorExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  if (e->kind == ExprAST::Kind::Concat || e->kind == ExprAST::Kind::Replicate)
    return lowerConcatOrReplicateExpr(e, env);
  if (e->kind == ExprAST::Kind::Unary || e->kind == ExprAST::Kind::Binary)
    return lowerUnaryOrBinaryExpr(e, env);
  auto c = lowerExpr(e->children[0].get(), env);
  if (c.type.kind == SigType::Kind::Enum) {
    addReq("NSX-8.3-006");
    diag_.error("E4031", "sema", e->children[0]->loc,
                "enum '" + c.type.typeName +
                    "' cannot be used as boolean condition without explicit "
                    "width cast",
                "NSX-8.3-006");
  }
  auto t = lowerExpr(e->children[1].get(), env);
  auto f = lowerExpr(e->children[2].get(), env);
  checkTypeCompatibility(t.type, f.type, e->loc,
                         "in conditional expression branches");
  auto cn = std::make_unique<ExprAST>();
  cn->kind = ExprAST::Kind::Cond;
  cn->loc = e->loc;
  cn->children.push_back(std::move(c.expr));
  cn->children.push_back(std::move(t.expr));
  cn->children.push_back(std::move(f.expr));
  SigType rType =
      (t.type.kind == SigType::Kind::UnsizedInt) ? f.type : t.type;
  rType.width = std::max(t.type.width, f.type.width);
  return {std::move(cn), rType};
}

LoweredExprResult FrontendLowerer::lowerNamedBitsLitExpr(
    const ExprAST *e, const ModuleLoweringEnv &env) {
  auto cit = env.consts.find(e->name);
  if (cit == env.consts.end() || cit->second.intVal.isNegative() ||
      cit->second.intVal.isZero() ||
      cit->second.intVal.getActiveBits() > 16U ||
      e->uintText.find('z') != std::string::npos ||
      e->uintText.find('Z') != std::string::npos) {
    return {cloneExprBasic(e), {}};
  }
  auto w = static_cast<unsigned>(cit->second.intVal.getZExtValue());
  unsigned bpd = bitsPerRadixDigit(e->namedRadix);
  FeAPInt val(std::max(256U, w + 4U), 0);
  for (char c : e->uintText) {
    if (e->namedRadix == 10)
      val = (val * 10) + static_cast<uint64_t>(c - '0');
    else
      val = (val << bpd) | hexCharToU64(c);
  }
  return {makeBitsLitExpr(w, val, e->loc),
          SigType{SigType::Kind::Bits, w, ""}};
}

LoweredExprResult FrontendLowerer::lowerNamedBitsOrIdentExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  if (e->kind == ExprAST::Kind::NamedBitsLit)
    return lowerNamedBitsLitExpr(e, env);
  auto ibIt = env.inlineLocalBindings.find(e->name);
  if (ibIt != env.inlineLocalBindings.end()) {
    return {cloneExprBasic(ibIt->second.expr.get()), ibIt->second.type};
  }
  auto cit = env.consts.find(e->name);
  if (cit != env.consts.end()) {
    addReq("NSX-8.2-001");
    if (cit->second.isInheritedFromDeclare)
      addReq("NSX-8.2-002");
    const auto &cv = cit->second;
    if (!cv.enumType.empty()) {
      return {makeBitsLitExpr(cv.width, cv.intVal, e->loc),
              SigType{SigType::Kind::Enum, cv.width, cv.enumType}};
    }
    if (!cv.structType.empty()) {
      return {makeBitsLitExpr(cv.width, cv.intVal, e->loc),
              SigType{SigType::Kind::Struct, cv.width, cv.structType}};
    }
    if (cv.isSized) {
      return {makeBitsLitExpr(cv.width, cv.intVal, e->loc),
              SigType{SigType::Kind::Bits, cv.width, ""}};
    }
    return {makeConstIntOrSignedExpr(cv.intVal, e->loc),
            SigType{SigType::Kind::UnsizedInt, 0, ""}};
  }
  if (env.arrays.count(e->name) || env.ctrlArrays.count(e->name)) {
    diag_.error("E4016", "sema", e->loc,
                "array '" + e->name + "' requires an element index");
    return {makeIdentExpr("<invalid>", e->loc), {}};
  }
  auto sit = env.sigs.find(e->name);
  return {makeIdentExpr(e->name, e->loc),
          (sit != env.sigs.end()) ? sit->second : SigType{}};
}

LoweredExprResult FrontendLowerer::lowerSelectOrSliceExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  auto base = lowerExpr(e->children[0].get(), env);
  auto i1 = lowerExpr(e->children[1].get(), env);
  if (base.type.kind == SigType::Kind::Enum ||
      i1.type.kind == SigType::Kind::Enum) {
    addReq("NSX-8.3-006");
    diag_.error("E4031", "sema", e->loc,
                "cannot index or slice enum without explicit width cast",
                "NSX-8.3-006");
  }
  auto node = std::make_unique<ExprAST>();
  node->kind = e->kind;
  node->loc = e->loc;
  node->idx1Loc = e->idx1Loc;
  node->idx2Loc = e->idx2Loc;
  node->children.push_back(std::move(base.expr));
  node->children.push_back(std::move(i1.expr));
  if (e->kind == ExprAST::Kind::BitSelect) {
    return {std::move(node),
            (base.type.kind == SigType::Kind::Struct)
                ? base.type
                : SigType{SigType::Kind::Bits, 1U, ""}};
  }
  auto i2 = lowerExpr(e->children[2].get(), env);
  node->children.push_back(std::move(i2.expr));
  unsigned sw = 0;
  auto hv = evalConstInt(e->children[1].get(), env.consts);
  auto lv = evalConstInt(e->children[2].get(), env.consts);
  if (hv && lv && hv->sge(*lv))
    sw = static_cast<unsigned>((*hv - *lv).getZExtValue()) + 1U;
  return {std::move(node), SigType{SigType::Kind::Bits, sw, ""}};
}

LoweredExprResult FrontendLowerer::lowerIncDecExpr(
    const ExprAST *e, ModuleLoweringEnv &env) {
  if (env.inConstFuncInline) {
    addReq("NSX-8.8-002");
    diag_.error("E4035", "sema", e->loc,
                "'++'/'--' is not permitted inside 'const func'",
                "NSX-8.8-002");
  }
  auto cit = env.consts.find(e->name);
  if (cit != env.consts.end()) {
    const char *req = cit->second.isLoopVar ? "NSX-8.2-005" : "NSX-8.2-001";
    addReq(req);
    diag_.error("E4015", "sema", e->loc,
                "cannot modify immutable constant '" + e->name + "'", req);
  }
  auto sit = env.sigs.find(e->name);
  if (sit != env.sigs.end() && sit->second.kind == SigType::Kind::Enum) {
    addReq("NSX-8.3-006");
    diag_.error("E4031", "sema", e->loc,
                "cannot increment/decrement enum '" + sit->second.typeName +
                    "'",
                "NSX-8.3-006");
  }
  return {cloneExprBasic(e),
          (sit != env.sigs.end()) ? sit->second : SigType{}};
}

LoweredExprResult FrontendLowerer::lowerExpr(const ExprAST *e,
                                                ModuleLoweringEnv &env) {
  if (!e)
    return {nullptr, {}};
  switch (e->kind) {
  case ExprAST::Kind::Error:
  case ExprAST::Kind::RealLit:
  case ExprAST::Kind::StringLit:
    return {cloneExprBasic(e), {}};
  case ExprAST::Kind::UIntLit:
    return {cloneExprBasic(e), SigType{SigType::Kind::UnsizedInt, 0, ""}};
  case ExprAST::Kind::BitsLit:
    return {cloneExprBasic(e),
            SigType{SigType::Kind::Bits, e->bitWidth, ""}};
  case ExprAST::Kind::NamedBitsLit:
  case ExprAST::Kind::Ident:
    return lowerNamedBitsOrIdentExpr(e, env);
  case ExprAST::Kind::PathRef: {
    addReq("NSX-8.3-001");
    auto eit = enums_.find(e->name);
    if (eit == enums_.end() || !eit->second.variantMap.count(e->memberName)) {
      diag_.error("E4021", "sema", e->loc,
                  "unknown enum variant '" + e->name + "::" + e->memberName +
                      "'",
                  "NSX-8.3-001");
      return {makeIdentExpr("<invalid>", e->loc), {}};
    }
    return {makeBitsLitExpr(eit->second.width,
                            eit->second.variantMap.at(e->memberName), e->loc),
            SigType{SigType::Kind::Enum, eit->second.width,
                      eit->second.name}};
  }
  case ExprAST::Kind::Match:
    return lowerMatchExpr(e, env);
  case ExprAST::Kind::StructLit:
    return lowerStructLitExpr(e, env);
  case ExprAST::Kind::WidthOf:
  case ExprAST::Kind::Clog2:
    return lowerTypeQueryExpr(e, env);
  case ExprAST::Kind::MemberAccess: {
    LoweredExprResult complexOut;
    if (tryLowerComplexAccessExpr(e, env, complexOut))
      return complexOut;
    auto base = lowerExpr(e->children[0].get(), env);
    auto ma = std::make_unique<ExprAST>();
    ma->kind = ExprAST::Kind::MemberAccess;
    ma->loc = e->loc;
    ma->name = e->name;
    ma->children.push_back(std::move(base.expr));
    return {std::move(ma), lookupLhsType(e, env)};
  }
  case ExprAST::Kind::BitSelect:
  case ExprAST::Kind::Slice: {
    LoweredExprResult complexOut;
    if (tryLowerComplexAccessExpr(e, env, complexOut))
      return complexOut;
    return lowerSelectOrSliceExpr(e, env);
  }
  case ExprAST::Kind::WidthCast:
    return lowerWidthCastExpr(e, env);
  case ExprAST::Kind::Call:
    return lowerCallExpr(e, env);
  case ExprAST::Kind::Concat:
  case ExprAST::Kind::Replicate:
  case ExprAST::Kind::Unary:
  case ExprAST::Kind::Binary:
  case ExprAST::Kind::Cond:
    return lowerSelectOrOperatorExpr(e, env);
  case ExprAST::Kind::IncDec:
    return lowerIncDecExpr(e, env);
  default:
    return {cloneExprBasic(e), {}};
  }
}

void FrontendLowerer::forwardStructVarDeclInto(
    const StructVarDeclAST &svd, const SourceLoc &loc, unsigned resolvedW,
    ModuleLoweringEnv &env, std::vector<std::unique_ptr<StmtAST>> &out) {
  auto dst = std::make_unique<StmtAST>();
  dst->kind = StmtAST::Kind::Decl;
  dst->loc = loc;
  dst->declItem.kind = DeclItemAST::Kind::StructVar;
  dst->declItem.structVar.structName = svd.structName;
  dst->declItem.structVar.typeLoc = svd.typeLoc;
  dst->declItem.structVar.isReg = svd.isReg;
  for (const auto &v : svd.vars) {
    env.sigs[v.name] =
        SigType{SigType::Kind::Struct, resolvedW, svd.structName};
    StructVarItemAST nv;
    nv.name = v.name;
    nv.loc = v.loc;
    nv.countLoc = v.countLoc;
    if (v.countExpr)
      nv.countExpr = lowerExpr(v.countExpr.get(), env).expr;
    nv.hasInit = v.hasInit;
    nv.hasMemberInitList = v.hasMemberInitList;
    nv.initLoc = v.initLoc;
    if (v.initExpr) {
      auto li = lowerExpr(v.initExpr.get(), env);
      checkTypeCompatibility(env.sigs[v.name], li.type, v.initLoc,
                             "in initializer of '" + v.name + "'");
      if (auto cv = evalConstExpr(v.initExpr.get(), env.consts, &env))
        nv.initExpr = makeBitsLitExpr(resolvedW, cv->intVal, v.initLoc);
      else
        nv.initExpr = std::move(li.expr);
    }
    for (const auto &iv : v.initVals)
      nv.initVals.push_back(lowerExpr(iv.get(), env).expr);
    dst->declItem.structVar.vars.push_back(std::move(nv));
  }
  out.push_back(std::move(dst));
}

const ExprAST *FrontendLowerer::resolveTypedVarInitExpr(
    const StructVarItemAST &v, const SigType &targetType,
    std::unique_ptr<ExprAST> &scratchOut) {
  scratchOut.reset();
  if (!v.hasInit)
    return nullptr;
  if (v.initExpr)
    return v.initExpr.get();
  if (!v.hasMemberInitList || v.initVals.empty())
    return nullptr;

  if (targetType.kind == SigType::Kind::Struct) {
    auto sit = structs_.find(targetType.typeName);
    if (sit == structs_.end())
      return nullptr;
    const auto &fields = sit->second.fields;
    addReq("NSX-1.5-024");
    if (v.initVals.size() != fields.size()) {
      addReq("NSX-1.5-025");
      diag_.error("E4010", "sema", v.initLoc,
                  "struct initializer element count does not match struct '" +
                      targetType.typeName + "'");
      return nullptr;
    }
    auto sl = std::make_unique<ExprAST>();
    sl->kind = ExprAST::Kind::StructLit;
    sl->name = targetType.typeName;
    sl->loc = v.initLoc;
    sl->callArgs.reserve(fields.size());
    for (size_t i = 0; i < fields.size(); ++i) {
      CallArgAST ca;
      ca.paramName = fields[i].name;
      ca.loc = v.initVals[i] ? v.initVals[i]->loc : v.initLoc;
      ca.expr = cloneExprBasic(v.initVals[i].get());
      sl->callArgs.push_back(std::move(ca));
    }
    scratchOut = std::move(sl);
    return scratchOut.get();
  }

  addReq("EBNF-049");
  addReq("EBNF-082");
  addReq("NSX-3.4-006");
  auto cat = std::make_unique<ExprAST>();
  cat->kind = ExprAST::Kind::Concat;
  cat->loc = v.initLoc;
  cat->children.reserve(v.initVals.size());
  for (const auto &iv : v.initVals)
    cat->children.push_back(cloneExprBasic(iv.get()));
  scratchOut = std::move(cat);
  return scratchOut.get();
}

void FrontendLowerer::lowerTypedRegVarsInto(const StructVarDeclAST &svd,
                                               const SigType &targetType,
                                               ModuleLoweringEnv &env,
                                               DeclItemAST &outDecl) {
  outDecl.kind = DeclItemAST::Kind::Reg;
  unsigned resolvedW = targetType.width;
  for (const auto &v : svd.vars) {
    if (v.countExpr) {
      diag_.error("E4011", "sema", v.countLoc,
                  "cannot combine prefix type and postfix '[W]' on '" + v.name +
                      "'");
    }
    env.sigs[v.name] = targetType;
    RegDeclAST rd;
    rd.sig.name = v.name;
    rd.sig.loc = v.loc;
    rd.sig.hasExplicitWidth = (resolvedW != 1U);
    rd.sig.width = static_cast<int64_t>(resolvedW);
    rd.sig.widthLoc = v.loc;
    std::unique_ptr<ExprAST> synthInit;
    if (const ExprAST *ie =
            resolveTypedVarInitExpr(v, targetType, synthInit)) {
      auto li = lowerExpr(ie, env);
      checkTypeCompatibility(targetType, li.type, v.initLoc,
                             "in initializer of '" + v.name + "'");
      rd.hasInit = true;
      rd.initLoc = v.initLoc;
      if (auto cv = evalConstExpr(ie, env.consts, &env))
        rd.initExpr = makeBitsLitExpr(resolvedW, cv->intVal, v.initLoc);
      else
        rd.initExpr = std::move(li.expr);
    }
    outDecl.regs.push_back(std::move(rd));
  }
}

void FrontendLowerer::lowerTypedWireOrVarInto(
    const StructVarDeclAST &svd, const SigType &targetType,
    ModuleLoweringEnv &env, DeclItemAST &outDecl,
    std::vector<std::unique_ptr<StmtAST>> &varInitAssigns) {
  outDecl.kind =
      svd.isVariable ? DeclItemAST::Kind::Variable : DeclItemAST::Kind::Wire;
  unsigned resolvedW = targetType.width;
  for (const auto &v : svd.vars) {
    if (v.countExpr) {
      diag_.error("E4011", "sema", v.countLoc,
                  "cannot combine prefix type and postfix '[W]' on '" + v.name +
                      "'");
    }
    env.sigs[v.name] = targetType;
    if (svd.isVariable && targetType.kind == SigType::Kind::Struct)
      env.flatStructVars.insert(v.name);
    SignalDeclAST sd;
    sd.name = v.name;
    sd.loc = v.loc;
    sd.hasExplicitWidth = (resolvedW != 1U);
    sd.width = static_cast<int64_t>(resolvedW);
    sd.widthLoc = v.loc;
    outDecl.wires.push_back(std::move(sd));
    if (svd.isVariable) {
      std::unique_ptr<ExprAST> synthInit;
      if (const ExprAST *ie =
              resolveTypedVarInitExpr(v, targetType, synthInit)) {
        auto li = lowerExpr(ie, env);
        checkTypeCompatibility(targetType, li.type, v.initLoc,
                               "in initializer of variable '" + v.name + "'");
        auto asn = std::make_unique<StmtAST>();
        asn->kind = StmtAST::Kind::Assign;
        asn->loc = v.initLoc;
        asn->lhsName = v.name;
        asn->lhsLoc = v.loc;
        asn->lhsExpr = makeIdentExpr(v.name, v.loc);
        asn->opLoc = v.initLoc;
        asn->isSync = false;
        asn->rhs = std::move(li.expr);
        varInitAssigns.push_back(std::move(asn));
      }
    }
  }
}

void FrontendLowerer::lowerTypedVarDeclInto(
    const StructVarDeclAST &svd, const SourceLoc &loc, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  unsigned resolvedW = 1U;
  bool isStruct = false;

  SigType targetType;
  if (svd.hasPrefixWidth) {
    FeAPInt wv(256, 0);
    if (!evalConstIntVal(svd.prefixWidthExpr.get(), env.consts, wv, &env) ||
        wv.isNegative() || wv.isZero() || wv.getActiveBits() > 16U) {
      // @req NSX-8.6-007
      addReq("NSX-8.6-007");
      diag_.error("E4011", "sema", svd.prefixWidthLoc,
                  "'bit<W>' bitwidth must be a positive compile-time integer",
                  "NSX-8.6-007");
      return;
    }
    resolvedW = static_cast<unsigned>(wv.getZExtValue());
    targetType = SigType{SigType::Kind::Bits, resolvedW, ""};
  } else if (enums_.count(svd.structName)) {
    addReq("NSX-8.3-005");
    const auto &ei = enums_.at(svd.structName);
    resolvedW = ei.width;
    targetType = SigType{SigType::Kind::Enum, resolvedW, ei.name};
  } else {
    isStruct = true;
    auto sit = structs_.find(svd.structName);
    if (sit != structs_.end())
      resolvedW = sit->second.totalWidth;
    targetType = SigType{SigType::Kind::Struct, resolvedW, svd.structName};
  }

  if (tryExpandTypedArrayVarDecl(svd, targetType, loc, env, out))
    return;

  if (isStruct && !svd.isVariable) {
    forwardStructVarDeclInto(svd, loc, resolvedW, env, out);
    return;
  }

  if (isStruct && svd.isVariable) {
    // Struct variable lowered as packed flat variable
    targetType = SigType{SigType::Kind::Struct, resolvedW, svd.structName};
  }
  auto dst = std::make_unique<StmtAST>();
  dst->kind = StmtAST::Kind::Decl;
  dst->loc = loc;
  std::vector<std::unique_ptr<StmtAST>> varInitAssigns;
  if (svd.isReg)
    lowerTypedRegVarsInto(svd, targetType, env, dst->declItem);
  else
    lowerTypedWireOrVarInto(svd, targetType, env, dst->declItem,
                              varInitAssigns);
  out.push_back(std::move(dst));
  for (auto &va : varInitAssigns)
    out.push_back(std::move(va));
}

SignalDeclAST FrontendLowerer::lowerOneSignalDecl(const SignalDeclAST &s,
                                                   ModuleLoweringEnv &env) {
  SignalDeclAST ns;
  ns.name = s.name;
  ns.loc = s.loc;
  ns.hasExplicitWidth = s.hasExplicitWidth;
  ns.width = s.width;
  ns.widthLoc = s.widthLoc;
  unsigned w = (s.width > 0) ? static_cast<unsigned>(s.width) : 1U;
  if (s.widthExpr) {
    if (auto wv = evalConstInt(s.widthExpr.get(), env.consts)) {
      if (!wv->isNegative() && !wv->isZero() && wv->getActiveBits() <= 16U) {
        w = static_cast<unsigned>(wv->getZExtValue());
        ns.width = static_cast<int64_t>(w);
        ns.widthExpr = makeUIntLitExpr(w, s.widthLoc);
      } else {
        ns.widthExpr = lowerExpr(s.widthExpr.get(), env).expr;
      }
    } else {
      ns.widthExpr = lowerExpr(s.widthExpr.get(), env).expr;
    }
  }
  env.sigs[s.name] = SigType{SigType::Kind::Bits, w, ""};
  return ns;
}

void FrontendLowerer::lowerSubmodDeclItem(const SubmodDeclAST &src,
                                           SubmodDeclAST &dest,
                                           ModuleLoweringEnv &env) {
  dest.moduleName = src.moduleName;
  dest.typeLoc = src.typeLoc;
  for (const auto &inst : src.instances) {
    env.childModules[inst.name] = src.moduleName;
    SubmodInstItemAST ni;
    ni.name = inst.name;
    ni.loc = inst.loc;
    ni.countLoc = inst.countLoc;
    if (inst.countExpr)
      ni.countExpr = lowerExpr(inst.countExpr.get(), env).expr;
    ni.hasParams = inst.hasParams;
    for (const auto &pa : inst.params) {
      SubmodArgAST npa;
      npa.paramName = pa.paramName;
      npa.loc = pa.loc;
      npa.isString = pa.isString;
      npa.strVal = pa.strVal;
      if (pa.intExpr)
        npa.intExpr = lowerExpr(pa.intExpr.get(), env).expr;
      ni.params.push_back(std::move(npa));
    }
    dest.instances.push_back(std::move(ni));
  }
}

void FrontendLowerer::lowerModuleConstDecl(const ConstDeclAST &cd,
                                              ModuleLoweringEnv &env) {
  const std::string &cname = cd.name;
  bool inherited =
      env.consts.count(cname) > 0 && env.consts[cname].isInheritedFromDeclare;
  if (env.localModuleConsts.count(cname) || inherited) {
    const char *reqTag = inherited ? "NSX-8.2-002" : "NSX-8.2-001";
    addReq(reqTag);
    diag_.error("E4020", "sema", cd.loc, "duplicate constant '" + cname + "'",
                reqTag);
    return;
  }
  ConstValue cv;
  if (evalConstDecl(cd, env.consts, cv)) {
    env.localModuleConsts.insert(cname);
    env.consts[cname] = std::move(cv);
  }
}

void FrontendLowerer::lowerModuleConstFuncDecl(const ConstFuncDefAST &fn,
                                                  ModuleLoweringEnv &env) {
  bool inherited = env.constFuncs.count(fn.name) > 0 &&
                   env.constFuncs.at(fn.name).isInheritedFromDeclare;
  if (env.localModuleConstFuncs.count(fn.name) || inherited) {
    addReq("NSX-8.8-001");
    diag_.error("E4020", "sema", fn.loc,
                "duplicate 'const func' definition '" + fn.name + "'",
                "NSX-8.8-001");
    return;
  }
  env.constFuncs.erase(fn.name);
  if (registerConstFuncDef(fn, env.consts, env.constFuncs,
                             /*isInherited=*/false)) {
    env.localModuleConstFuncs.insert(fn.name);
  }
}

void FrontendLowerer::lowerUntypedWireList(
    const std::vector<SignalDeclAST> &wires, bool isVariable,
    ModuleLoweringEnv &env, std::vector<SignalDeclAST> &outWires) {
  for (const auto &s : wires) {
    if (!s.arrayCountExpr) {
      outWires.push_back(lowerOneSignalDecl(s, env));
      continue;
    }
    if (isVariable) {
      addReq("NSX-8.7-001");
      diag_.error("E4011", "sema", s.arrayCountLoc,
                  "elaboration 'variable' cannot be declared as an array",
                  "NSX-8.7-001");
      continue;
    }
    unsigned cnt = 0;
    unsigned elemW = 0;
    if (!eval2DArrayDims(*this, s, env.consts, &env, cnt, elemW))
      continue;
    SigType elemType{SigType::Kind::Bits, elemW, ""};
    ArrayInfo ai;
    ai.kind = ArrayInfo::Kind::InternalWire;
    ai.elemType = elemType;
    ai.count = cnt;
    for (unsigned k = 0; k < cnt; ++k) {
      std::string elemName =
          mangleNslIdent(s.name, std::to_string(k), &env.usedNames);
      ai.elemNames.push_back(elemName);
      env.sigs[elemName] = elemType;
      SignalDeclAST sd;
      sd.name = elemName;
      sd.loc = s.loc;
      sd.hasExplicitWidth = (elemW != 1U);
      sd.width = static_cast<int64_t>(elemW);
      sd.widthLoc = s.loc;
      outWires.push_back(std::move(sd));
    }
    env.arrays[s.name] = std::move(ai);
  }
}

void FrontendLowerer::lowerRegDeclList(const std::vector<RegDeclAST> &regs,
                                          ModuleLoweringEnv &env,
                                          std::vector<RegDeclAST> &outRegs) {
  for (const auto &r : regs) {
    if (r.sig.arrayCountExpr) {
      unsigned cnt = 0;
      unsigned elemW = 0;
      if (!eval2DArrayDims(*this, r.sig, env.consts, &env, cnt, elemW))
        continue;
      SigType elemType{SigType::Kind::Bits, elemW, ""};
      std::unique_ptr<ExprAST> initTpl;
      if (r.hasInit && r.initExpr) {
        auto li = lowerExpr(r.initExpr.get(), env);
        checkTypeCompatibility(elemType, li.type, r.initLoc,
                               "in register initializer");
        auto constInit = evalConstExpr(r.initExpr.get(), env.consts, &env);
        initTpl = constInit
                      ? makeBitsLitExpr(elemW, constInit->intVal, r.initLoc)
                      : std::move(li.expr);
      }
      ArrayInfo ai;
      ai.kind = ArrayInfo::Kind::InternalReg;
      ai.elemType = elemType;
      ai.count = cnt;
      for (unsigned k = 0; k < cnt; ++k) {
        std::string elemName =
            mangleNslIdent(r.sig.name, std::to_string(k), &env.usedNames);
        ai.elemNames.push_back(elemName);
        env.sigs[elemName] = elemType;
        RegDeclAST nr;
        nr.sig.name = elemName;
        nr.sig.loc = r.sig.loc;
        nr.sig.hasExplicitWidth = (elemW != 1U);
        nr.sig.width = static_cast<int64_t>(elemW);
        nr.sig.widthLoc = r.sig.loc;
        if (r.hasInit && initTpl) {
          nr.hasInit = true;
          nr.initLoc = r.initLoc;
          nr.initExpr = cloneExprBasic(initTpl.get());
        }
        outRegs.push_back(std::move(nr));
      }
      env.arrays[r.sig.name] = std::move(ai);
      continue;
    }
    RegDeclAST nr;
    nr.sig = lowerOneSignalDecl(r.sig, env);
    nr.hasInit = r.hasInit;
    nr.initLoc = r.initLoc;
    if (r.initExpr) {
      auto li = lowerExpr(r.initExpr.get(), env);
      checkTypeCompatibility(env.sigs[nr.sig.name], li.type, r.initLoc,
                             "in register initializer");
      nr.initExpr = std::move(li.expr);
    }
    outRegs.push_back(std::move(nr));
  }
}

namespace {

SigType resolveMemWordType(FrontendLowerer &low, const MemDeclAST &m,
                               ModuleLoweringEnv &env, MemDeclAST &nm) {
  SigType wt{SigType::Kind::Bits, 1U, ""};
  if (m.hasPrefixWidth) {
    low.addReq("NSX-8.6-003");
    FeAPInt wv(256, 0);
    if (!low.evalConstIntVal(m.prefixWidthExpr.get(), env.consts, wv, &env) ||
        wv.isNegative() || wv.isZero() || wv.getActiveBits() > 16U) {
      low.diag().error("E4011", "sema", m.prefixWidthLoc,
                       "typed 'mem' bitwidth must be a positive compile-time "
                       "integer",
                       "NSX-8.6-003");
    } else {
      wt.width = static_cast<unsigned>(wv.getZExtValue());
    }
    if (wt.width != 1U)
      nm.widthExpr = FrontendLowerer::makeUIntLitExpr(wt.width, nm.widthLoc);
    return wt;
  }
  if (!m.elemTypeName.empty()) {
    low.addReq("NSX-8.6-003");
    if (low.resolveNamedValueType(m.elemTypeName, m.elemTypeLoc, wt,
                                    "NSX-8.6-003") &&
        wt.width != 1U) {
      nm.widthExpr = FrontendLowerer::makeUIntLitExpr(wt.width, nm.widthLoc);
    }
    return wt;
  }
  if (m.widthExpr) {
    FeAPInt wv(256, 0);
    if (low.evalConstIntVal(m.widthExpr.get(), env.consts, wv, &env) &&
        !wv.isNegative() && !wv.isZero() && wv.getActiveBits() <= 16U) {
      wt.width = static_cast<unsigned>(wv.getZExtValue());
    }
    nm.widthExpr = low.lowerExpr(m.widthExpr.get(), env).expr;
  }
  return wt;
}

} // namespace

// @req NSX-8.6-003
void FrontendLowerer::lowerMemDeclList(const std::vector<MemDeclAST> &mems,
                                          ModuleLoweringEnv &env,
                                          std::vector<MemDeclAST> &outMems) {
  for (const auto &m : mems) {
    MemDeclAST nm;
    nm.name = m.name;
    nm.loc = m.loc;
    nm.depthLoc = m.depthLoc;
    nm.widthLoc = m.widthLoc.file.empty() ? m.loc : m.widthLoc;
    unsigned depthVal = 1U;
    if (m.depthExpr) {
      FeAPInt dv(256, 0);
      if (evalConstIntVal(m.depthExpr.get(), env.consts, dv, &env) &&
          !dv.isNegative() && !dv.isZero() && dv.getActiveBits() <= 24U) {
        depthVal = static_cast<unsigned>(dv.getZExtValue());
      }
      nm.depthExpr = lowerExpr(m.depthExpr.get(), env).expr;
    }
    SigType wordType = resolveMemWordType(*this, m, env, nm);
    nm.hasInit = m.hasInit;
    nm.initLoc = m.initLoc;
    std::string initCtx = "in initializer of memory '";
    initCtx.append(m.name).append("'");
    for (const auto &iv : m.initVals) {
      auto liv = lowerExpr(iv.get(), env);
      checkTypeCompatibility(wordType, liv.type, iv->loc, initCtx);
      auto civ = evalConstExpr(iv.get(), env.consts, &env);
      nm.initVals.push_back(
          civ ? makeBitsLitExpr(wordType.width, civ->intVal, iv->loc)
              : std::move(liv.expr));
    }
    env.sigs[m.name] = wordType;
    env.mems[m.name] = MemInfo{wordType, depthVal};
    outMems.push_back(std::move(nm));
  }
}

void FrontendLowerer::lowerDeclItemInto(
    const DeclItemAST &di, const SourceLoc &loc, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (di.kind == DeclItemAST::Kind::Const && di.constDecl) {
    lowerModuleConstDecl(*di.constDecl, env);
    return;
  }
  if (di.kind == DeclItemAST::Kind::ConstFunc && di.constFunc) {
    lowerModuleConstFuncDecl(*di.constFunc, env);
    return;
  }
  if (di.kind == DeclItemAST::Kind::StructVar) {
    lowerTypedVarDeclInto(di.structVar, loc, env, out);
    return;
  }

  auto dst = std::make_unique<StmtAST>();
  dst->kind = StmtAST::Kind::Decl;
  dst->loc = loc;
  dst->declItem.kind = di.kind;

  switch (di.kind) {
  case DeclItemAST::Kind::Wire:
  case DeclItemAST::Kind::Variable:
    lowerUntypedWireList(di.wires, di.kind == DeclItemAST::Kind::Variable,
                           env, dst->declItem.wires);
    if (dst->declItem.wires.empty())
      return;
    break;
  case DeclItemAST::Kind::Reg:
    lowerRegDeclList(di.regs, env, dst->declItem.regs);
    if (dst->declItem.regs.empty())
      return;
    break;
  case DeclItemAST::Kind::Mem:
    lowerMemDeclList(di.mems, env, dst->declItem.mems);
    break;
  case DeclItemAST::Kind::FuncSelf:
    for (const auto &fs : di.funcSelfs)
      expandSelfControlPortDecl(fs, env, dst->declItem.funcSelfs);
    if (dst->declItem.funcSelfs.empty())
      return;
    break;
  case DeclItemAST::Kind::ProcName:
    dst->declItem.procDecls = di.procDecls;
    break;
  case DeclItemAST::Kind::Integer:
  case DeclItemAST::Kind::StateName:
  case DeclItemAST::Kind::FirstState:
  case DeclItemAST::Kind::LabelName:
    for (const auto &nd : di.nameDecls) {
      if (di.kind == DeclItemAST::Kind::Integer)
        env.sigs[nd.name] = SigType{SigType::Kind::UnsizedInt, 0, ""};
      SignalDeclAST nnd;
      nnd.name = nd.name;
      nnd.loc = nd.loc;
      dst->declItem.nameDecls.push_back(std::move(nnd));
    }
    break;
  case DeclItemAST::Kind::Submodule:
    lowerSubmodDeclItem(di.submodule, dst->declItem.submodule, env);
    break;
  default:
    break;
  }
  out.push_back(std::move(dst));
}

// @req NSX-8.2-003
// @req NSX-8.2-004
void FrontendLowerer::lowerConstIfStmt(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  addReq("NSX-8.2-003");
  addReq("NSX-8.2-004");
  validateNoInvalidAttrs(st->attrs, "'const if'");
  auto cv = evalConstInt(st->cond.get(), env.consts);
  if (!cv) {
    diag_.error("E4010", "sema", st->cond ? st->cond->loc : st->loc,
                "'const if' condition must be a compile-time integer",
                "NSX-8.2-003");
    return;
  }
  const auto &taken = !cv->isZero() ? st->stmts : st->elseStmts;
  for (const auto &child : taken)
    lowerStmtInto(child.get(), env, out);
}

// @req NSX-8.2-005
// @req NSX-8.2-006
void FrontendLowerer::lowerConstForStmt(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  addReq("NSX-8.2-005");
  addReq("NSX-8.2-006");
  validateNoInvalidAttrs(st->attrs, "'const for'");
  auto loOpt = evalConstInt(st->lhsExpr.get(), env.consts);
  auto hiOpt = evalConstInt(st->rhs.get(), env.consts);
  if (!loOpt || !hiOpt) {
    diag_.error("E4010", "sema", st->loc,
                "'const for' range bounds must be compile-time integers",
                "NSX-8.2-005");
    return;
  }
  const FeAPInt &lo = *loOpt;
  const FeAPInt &hi = *hiOpt;
  bool empty = st->constForInclusive ? lo.sgt(hi) : lo.sge(hi);
  if (empty)
    return;

  FeAPInt span = hi - lo;
  if (span.getActiveBits() > 16U) {
    diag_.error("E4010", "sema", st->loc,
                "'const for' iteration count exceeds maximum unroll limit",
                "NSX-8.2-005");
    return;
  }

  bool hadPrev = env.consts.count(st->lhsName) > 0;
  ConstValue prevVal;
  if (hadPrev)
    prevVal = env.consts[st->lhsName];

  std::vector<std::unique_ptr<StmtAST>> unrolled;
  for (FeAPInt cur = lo;; cur += FeAPInt(256, 1)) {
    ConstValue loopCv = makeIntConstVal(cur);
    loopCv.isLoopVar = true;
    loopCv.declLoc = st->lhsLoc;
    env.consts[st->lhsName] = loopCv;
    for (const auto &bodySt : st->stmts)
      lowerStmtInto(bodySt.get(), env, unrolled);
    if (st->constForInclusive ? (cur == hi)
                              : ((cur + FeAPInt(256, 1)).sge(hi))) {
      break;
    }
  }

  if (hadPrev)
    env.consts[st->lhsName] = prevVal;
  else
    env.consts.erase(st->lhsName);

  if (unrolled.empty())
    return;
  bool hasModuleLevelItem = std::any_of(
      unrolled.begin(), unrolled.end(), [](const std::unique_ptr<StmtAST> &s) {
        return s && (s->kind == StmtAST::Kind::Decl ||
                     s->kind == StmtAST::Kind::FuncBody ||
                     s->kind == StmtAST::Kind::ProcBody ||
                     s->kind == StmtAST::Kind::StateBody);
      });
  if (unrolled.size() == 1 || hasModuleLevelItem) {
    for (auto &u : unrolled)
      out.push_back(std::move(u));
    return;
  }
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = st->loc;
  blk->stmts = std::move(unrolled);
  out.push_back(std::move(blk));
}

void FrontendLowerer::lowerAssignStmt(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  validateNoInvalidAttrs(st->attrs, "assignment statement");
  if (!st->isLhsUnpack && !st->lhsName.empty()) {
    auto cit = env.consts.find(st->lhsName);
    if (cit != env.consts.end()) {
      const char *req =
          cit->second.isLoopVar ? "NSX-8.2-005" : "NSX-8.2-001";
      addReq(req);
      diag_.error("E4015", "sema", st->lhsLoc,
                  "cannot assign to immutable constant '" + st->lhsName + "'",
                  req);
      return;
    }
  }
  if (tryLowerComplexAssignStmt(st, env, out))
    return;

  std::vector<std::unique_ptr<StmtAST>> preBefore;
  std::swap(preBefore, env.pendingPreStmts);

  auto outSt = std::make_unique<StmtAST>();
  outSt->kind = StmtAST::Kind::Assign;
  outSt->loc = st->loc;
  outSt->lhsName = st->lhsName;
  outSt->lhsLoc = st->lhsLoc;
  outSt->opLoc = st->opLoc;
  outSt->isSync = st->isSync;
  outSt->isLhsUnpack = st->isLhsUnpack;
  outSt->lhsHasBitSelect = st->lhsHasBitSelect;
  outSt->lhsHasSingleIndex = st->lhsHasSingleIndex;

  if (st->isLhsUnpack) {
    for (const auto &t : st->lhsUnpackTargets)
      outSt->lhsUnpackTargets.push_back(lowerExpr(t.get(), env).expr);
  } else if (st->lhsExpr) {
    outSt->lhsExpr = lowerExpr(st->lhsExpr.get(), env).expr;
  }
  auto rhsRes = lowerExpr(st->rhs.get(), env);
  if (!st->isLhsUnpack) {
    SigType lhsType = lookupLhsType(st->lhsExpr.get(), env);
    checkTypeCompatibility(lhsType, rhsRes.type, st->opLoc,
                           "in assignment to '" + st->lhsName + "'");
  }
  outSt->rhs = std::move(rhsRes.expr);

  std::vector<std::unique_ptr<StmtAST>> localPre;
  std::swap(localPre, env.pendingPreStmts);
  std::swap(preBefore, env.pendingPreStmts);

  if (localPre.empty()) {
    out.push_back(std::move(outSt));
    return;
  }
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = st->loc;
  for (auto &ps : localPre)
    blk->stmts.push_back(std::move(ps));
  blk->stmts.push_back(std::move(outSt));
  out.push_back(std::move(blk));
}

std::unique_ptr<StmtAST>
FrontendLowerer::lowerSingleBranchStmt(const StmtAST *st,
                                        ModuleLoweringEnv &env) {
  if (!st)
    return nullptr;
  std::vector<std::unique_ptr<StmtAST>> list;
  lowerStmtInto(st, env, list);
  if (list.empty()) {
    auto blk = std::make_unique<StmtAST>();
    blk->kind = StmtAST::Kind::Block;
    blk->loc = st->loc;
    return blk;
  }
  if (list.size() == 1)
    return std::move(list[0]);
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = st->loc;
  blk->stmts = std::move(list);
  return blk;
}

void FrontendLowerer::lowerActionWithPreStmtsInto(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  validateNoInvalidAttrs(st->attrs, "statement");
  std::vector<std::unique_ptr<StmtAST>> preBefore;
  std::swap(preBefore, env.pendingPreStmts);
  auto ns = std::make_unique<StmtAST>();
  ns->kind = st->kind;
  ns->loc = st->loc;
  if (st->kind == StmtAST::Kind::Return) {
    auto rRes = lowerExpr(st->rhs.get(), env);
    if (env.currentFuncInst.empty() && !env.currentFuncName.empty()) {
      auto rit = env.ctrlReturn.find(env.currentFuncName);
      if (rit != env.ctrlReturn.end()) {
        auto pit = env.sigs.find(rit->second);
        if (pit != env.sigs.end()) {
          checkTypeCompatibility(pit->second, rRes.type, st->loc,
                                 "in 'return' of '" + env.currentFuncName + "'");
        }
      }
    }
    ns->rhs = std::move(rRes.expr);
  } else if (st->kind == StmtAST::Kind::Call) {
    ns->callExpr = lowerExpr(st->callExpr.get(), env).expr;
  } else if (st->kind == StmtAST::Kind::IncDec) {
    ns->incDecExpr = lowerExpr(st->incDecExpr.get(), env).expr;
  } else {
    ns->lhsName = st->lhsName;
    ns->simHasArgsParen = st->simHasArgsParen;
    for (const auto &sa : st->simArgs)
      ns->simArgs.push_back(lowerExpr(sa.get(), env).expr);
  }
  std::vector<std::unique_ptr<StmtAST>> localPre;
  std::swap(localPre, env.pendingPreStmts);
  std::swap(preBefore, env.pendingPreStmts);
  if (localPre.empty()) {
    out.push_back(std::move(ns));
    return;
  }
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = st->loc;
  for (auto &ps : localPre)
    blk->stmts.push_back(std::move(ps));
  blk->stmts.push_back(std::move(ns));
  out.push_back(std::move(blk));
}

void FrontendLowerer::lowerControlOrLoopStmtInto(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  validateNoInvalidAttrs(st->attrs, "statement");
  if (st->kind == StmtAST::Kind::While) {
    auto ws = std::make_unique<StmtAST>();
    ws->kind = StmtAST::Kind::While;
    ws->loc = st->loc;
    bool prevHoist = env.allowHoistMatchStmts;
    env.allowHoistMatchStmts = false;
    ws->cond = lowerExpr(st->cond.get(), env).expr;
    env.allowHoistMatchStmts = prevHoist;
    for (const auto &bs : st->stmts)
      lowerStmtInto(bs.get(), env, ws->stmts);
    out.push_back(std::move(ws));
    return;
  }
  if (st->kind == StmtAST::Kind::For) {
    auto fs = std::make_unique<StmtAST>();
    fs->kind = StmtAST::Kind::For;
    fs->loc = st->loc;
    fs->forHasSemicolons = st->forHasSemicolons;
    bool prevHoist = env.allowHoistMatchStmts;
    env.allowHoistMatchStmts = false;
    for (const auto &fi : st->forInits) {
      ForInitItemAST nfi;
      nfi.isAssign = fi.isAssign;
      nfi.name = fi.name;
      nfi.loc = fi.loc;
      if (fi.expr)
        nfi.expr = lowerExpr(fi.expr.get(), env).expr;
      fs->forInits.push_back(std::move(nfi));
    }
    if (st->cond)
      fs->cond = lowerExpr(st->cond.get(), env).expr;
    if (st->forUpdateStmt)
      fs->forUpdateStmt = lowerSingleBranchStmt(st->forUpdateStmt.get(), env);
    env.allowHoistMatchStmts = prevHoist;
    for (const auto &bs : st->stmts)
      lowerStmtInto(bs.get(), env, fs->stmts);
    out.push_back(std::move(fs));
    return;
  }
  if (st->kind == StmtAST::Kind::Generate) {
    auto gs = std::make_unique<StmtAST>();
    gs->kind = StmtAST::Kind::Generate;
    gs->loc = st->loc;
    gs->lhsName = st->lhsName;
    gs->lhsLoc = st->lhsLoc;
    if (st->rhs)
      gs->rhs = lowerExpr(st->rhs.get(), env).expr;
    if (st->cond)
      gs->cond = lowerExpr(st->cond.get(), env).expr;
    if (st->forUpdateStmt)
      gs->forUpdateStmt = lowerSingleBranchStmt(st->forUpdateStmt.get(), env);
    gs->thenBranch = lowerSingleBranchStmt(st->thenBranch.get(), env);
    out.push_back(std::move(gs));
    return;
  }
  auto s = std::make_unique<StmtAST>();
  s->kind = st->kind;
  s->loc = st->loc;
  if (st->kind == StmtAST::Kind::SimInit)
    s->thenBranch = lowerSingleBranchStmt(st->thenBranch.get(), env);
  else if (st->cond)
    s->cond = lowerExpr(st->cond.get(), env).expr;
  out.push_back(std::move(s));
}

void FrontendLowerer::lowerIfOrSelectionStmtInto(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (st->kind == StmtAST::Kind::If) {
    validateNoInvalidAttrs(st->attrs, "'if' statement");
    std::vector<std::unique_ptr<StmtAST>> preBefore;
    std::swap(preBefore, env.pendingPreStmts);
    auto cRes = lowerExpr(st->cond.get(), env);
    if (cRes.type.kind == SigType::Kind::Enum) {
      addReq("NSX-8.3-006");
      diag_.error("E4031", "sema", st->cond->loc,
                  "enum '" + cRes.type.typeName +
                      "' cannot be used as 'if' condition without explicit "
                      "width cast",
                  "NSX-8.3-006");
    }
    std::vector<std::unique_ptr<StmtAST>> condPre;
    std::swap(condPre, env.pendingPreStmts);
    std::swap(preBefore, env.pendingPreStmts);
    auto ifs = std::make_unique<StmtAST>();
    ifs->kind = StmtAST::Kind::If;
    ifs->loc = st->loc;
    ifs->cond = std::move(cRes.expr);
    ifs->thenBranch = lowerSingleBranchStmt(st->thenBranch.get(), env);
    if (st->elseBranch)
      ifs->elseBranch = lowerSingleBranchStmt(st->elseBranch.get(), env);
    if (condPre.empty()) {
      out.push_back(std::move(ifs));
      return;
    }
    auto blk = std::make_unique<StmtAST>();
    blk->kind = StmtAST::Kind::Block;
    blk->loc = st->loc;
    for (auto &ps : condPre)
      blk->stmts.push_back(std::move(ps));
    blk->stmts.push_back(std::move(ifs));
    out.push_back(std::move(blk));
    return;
  }
  validateNoInvalidAttrs(st->attrs, "selection statement");
  auto sel = std::make_unique<StmtAST>();
  sel->kind = st->kind;
  sel->loc = st->loc;
  bool prevHoist = env.allowHoistMatchStmts;
  for (const auto &br : st->branches) {
    GuardedBranchAST gb;
    gb.loc = br.loc;
    env.allowHoistMatchStmts = false;
    gb.cond = lowerExpr(br.cond.get(), env).expr;
    env.allowHoistMatchStmts = prevHoist;
    gb.body = lowerSingleBranchStmt(br.body.get(), env);
    sel->branches.push_back(std::move(gb));
  }
  if (st->elseBranch)
    sel->elseBranch = lowerSingleBranchStmt(st->elseBranch.get(), env);
  out.push_back(std::move(sel));
}

void FrontendLowerer::lowerStmtInto(
    const StmtAST *st, ModuleLoweringEnv &env,
    std::vector<std::unique_ptr<StmtAST>> &out) {
  if (!st)
    return;
  switch (st->kind) {
  case StmtAST::Kind::Decl:
    lowerDeclItemInto(st->declItem, st->loc, env, out);
    return;
  case StmtAST::Kind::ConstIf:
    lowerConstIfStmt(st, env, out);
    return;
  case StmtAST::Kind::ConstFor:
    lowerConstForStmt(st, env, out);
    return;
  case StmtAST::Kind::Match:
    lowerMatchStmt(st, env, out);
    return;
  case StmtAST::Kind::Assign:
    lowerAssignStmt(st, env, out);
    return;
  case StmtAST::Kind::EmptyStep:
  case StmtAST::Kind::LabelDef:
  case StmtAST::Kind::Goto:
  case StmtAST::Kind::Finish: {
    validateNoInvalidAttrs(st->attrs, "statement");
    auto ns = std::make_unique<StmtAST>();
    ns->kind = st->kind;
    ns->loc = st->loc;
    ns->lhsName = st->lhsName;
    ns->lhsLoc = st->lhsLoc;
    out.push_back(std::move(ns));
    return;
  }
  case StmtAST::Kind::Block:
  case StmtAST::Kind::Seq: {
    validateNoInvalidAttrs(st->attrs, "block statement");
    auto blk = std::make_unique<StmtAST>();
    blk->kind = st->kind;
    blk->loc = st->loc;
    std::vector<std::unique_ptr<StmtAST>> loweredChildren;
    for (const auto &ch : st->stmts)
      lowerStmtInto(ch.get(), env, loweredChildren);
    for (auto &lc : loweredChildren) {
      if (lc && lc->kind == StmtAST::Kind::Decl)
        blk->stmts.push_back(std::move(lc));
    }
    for (auto &lc : loweredChildren) {
      if (lc)
        blk->stmts.push_back(std::move(lc));
    }
    out.push_back(std::move(blk));
    return;
  }
  case StmtAST::Kind::If:
  case StmtAST::Kind::Alt:
  case StmtAST::Kind::Any:
    lowerIfOrSelectionStmtInto(st, env, out);
    return;
  case StmtAST::Kind::FuncBody: {
    validateNoInvalidAttrs(st->attrs, "'func' body");
    std::string resolvedFnName;
    if (!resolveFuncBodyTarget(st, env, resolvedFnName))
      return;
    auto fb = std::make_unique<StmtAST>();
    fb->kind = StmtAST::Kind::FuncBody;
    fb->loc = st->loc;
    fb->funcInstName = st->funcInstName;
    fb->funcInstLoc = st->funcInstLoc;
    if (st->funcInstIndexExpr)
      fb->funcInstIndexExpr = lowerExpr(st->funcInstIndexExpr.get(), env).expr;
    fb->funcName = resolvedFnName;
    fb->funcNameLoc = st->funcNameLoc;
    std::string prevFunc = env.currentFuncName;
    std::string prevInst = env.currentFuncInst;
    env.currentFuncName = resolvedFnName;
    env.currentFuncInst = st->funcInstName;
    fb->thenBranch = lowerSingleBranchStmt(st->thenBranch.get(), env);
    env.currentFuncName = std::move(prevFunc);
    env.currentFuncInst = std::move(prevInst);
    out.push_back(std::move(fb));
    return;
  }
  case StmtAST::Kind::ProcBody:
  case StmtAST::Kind::StateBody: {
    validateNoInvalidAttrs(st->attrs, "region body");
    auto rb = std::make_unique<StmtAST>();
    rb->kind = st->kind;
    rb->loc = st->loc;
    rb->lhsName = st->lhsName;
    rb->lhsLoc = st->lhsLoc;
    rb->thenBranch = lowerSingleBranchStmt(st->thenBranch.get(), env);
    out.push_back(std::move(rb));
    return;
  }
  case StmtAST::Kind::Return:
  case StmtAST::Kind::Call:
  case StmtAST::Kind::IncDec:
  case StmtAST::Kind::SimTask:
  case StmtAST::Kind::ReadMem:
    lowerActionWithPreStmtsInto(st, env, out);
    return;
  case StmtAST::Kind::While:
  case StmtAST::Kind::For:
  case StmtAST::Kind::Generate:
  case StmtAST::Kind::SimInit:
  case StmtAST::Kind::SimDelay:
    lowerControlOrLoopStmtInto(st, env, out);
    return;
  }
}

namespace {

void inheritDeclareInfoIntoModuleEnv(const DeclareInfo &di,
                                       ModuleLoweringEnv &env) {
  for (const auto &kv : di.consts) {
    env.consts[kv.first] = kv.second;
    env.usedNames.insert(kv.first);
  }
  for (const auto &kv : di.constFuncs)
    env.constFuncs[kv.first] = kv.second;
  for (const auto &kv : di.ports) {
    env.sigs[kv.first] = kv.second;
    env.usedNames.insert(kv.first);
  }
  for (const auto &kv : di.portArrays) {
    env.arrays[kv.first] = kv.second;
    env.usedNames.insert(kv.first);
  }
  for (const auto &kv : di.ctrlArrays) {
    env.ctrlArrays[kv.first] = kv.second;
    env.usedNames.insert(kv.first);
  }
  env.ctrlParams = di.ctrlParams;
  env.ctrlReturn = di.ctrlReturn;
  for (const auto &kv : di.ctrlParams) {
    env.sigs[kv.first] = SigType{SigType::Kind::Bits, 1U, ""};
    env.usedNames.insert(kv.first);
  }
}

} // namespace

void FrontendLowerer::initModuleLoweringEnv(const ModuleAST &m,
                                               const SourceUnitAST &outUnit,
                                               ModuleLoweringEnv &env) {
  env.moduleName = m.name;
  if (m.edition == LanguageEdition::V1_1)
    env.consts = topConsts_;
  env.usedNames.insert(config_.clockName);
  env.usedNames.insert(config_.resetName);

  auto dit = declares_.find(m.name);
  if (dit != declares_.end())
    inheritDeclareInfoIntoModuleEnv(dit->second, env);

  for (const auto &od : outUnit.declares) {
    if (od.name != m.name)
      continue;
    for (const auto &pr : od.params) {
      env.usedNames.insert(pr.name);
      if (!pr.isString && pr.hasDefault && pr.defaultIntExpr) {
        if (auto iv = evalConstInt(pr.defaultIntExpr.get(), env.consts))
          env.consts[pr.name] = makeIntConstVal(*iv);
      }
    }
    break;
  }
}

void FrontendLowerer::processTopModule(const ModuleAST &m,
                                        SourceUnitAST &outUnit) {
  validateNoInvalidAttrs(m.attrs, "'module'");
  ModuleLoweringEnv env;
  initModuleLoweringEnv(m, outUnit, env);

  for (const auto &st : m.stmts)
    collectUsedNamesInStmt(st.get(), env.usedNames);

  std::vector<std::unique_ptr<StmtAST>> loweredStmts;
  for (const auto &st : m.stmts)
    lowerStmtInto(st.get(), env, loweredStmts);

  ModuleAST outM;
  outM.name = m.name;
  outM.edition = m.edition;
  outM.loc = m.loc;
  outM.endLoc = m.endLoc;
  outM.hasParseError = m.hasParseError;
  outM.hasCloseBrace = m.hasCloseBrace;
  outM.poisonedNames = m.poisonedNames;

  // Partition internal declarations ahead of behavior statements in Edition 1.1
  if (m.edition == LanguageEdition::V1_1) {
    for (auto &ls : loweredStmts) {
      if (ls && ls->kind == StmtAST::Kind::Decl)
        outM.stmts.push_back(std::move(ls));
    }
  }
  if (!env.helperWires.empty()) {
    auto hwDecl = std::make_unique<StmtAST>();
    hwDecl->kind = StmtAST::Kind::Decl;
    hwDecl->loc = m.loc;
    hwDecl->declItem.kind = DeclItemAST::Kind::Wire;
    hwDecl->declItem.wires = std::move(env.helperWires);
    outM.stmts.push_back(std::move(hwDecl));
  }
  for (auto &ls : loweredStmts) {
    if (ls)
      outM.stmts.push_back(std::move(ls));
  }

  size_t idx = outUnit.modules.size();
  outUnit.modules.push_back(std::move(outM));
  outUnit.order.emplace_back(SourceUnitAST::TopItemKind::Module, idx);
}

SourceUnitAST FrontendLowerer::lowerUnit(const SourceUnitAST &rawUnit) {
  addReq("NSX-8.1-001");
  size_t diagsBefore = diag_.diags.size();
  SourceUnitAST pkgResolvedStorage;
  const SourceUnitAST *monoInput = &rawUnit;
  if (needsPackageResolution(rawUnit)) {
    pkgResolvedStorage =
        resolvePackages(rawUnit, config_, diag_, reqIds_);
    monoInput = &pkgResolvedStorage;
    if (diag_.hasError && diag_.diags.size() > diagsBefore) {
      SourceUnitAST errOut;
      errOut.edition = LanguageEdition::V1_0;
      errOut.poisonedStructs = rawUnit.poisonedStructs;
      errOut.poisonedDeclares = rawUnit.poisonedDeclares;
      errOut.includedFiles = rawUnit.includedFiles;
      return errOut;
    }
  }
  SourceUnitAST unit =
      monomorphizeSourceUnit(*monoInput, config_, diag_, reqIds_);
  SourceUnitAST out;
  out.edition = LanguageEdition::V1_0;
  out.poisonedStructs = unit.poisonedStructs;
  out.poisonedDeclares = unit.poisonedDeclares;
  out.includedFiles = unit.includedFiles;
  if (diag_.hasError && diag_.diags.size() > diagsBefore)
    return out;

  for (const auto &[kind, idx] : unit.order) {
    switch (kind) {
    case SourceUnitAST::TopItemKind::Import:
      break;
    case SourceUnitAST::TopItemKind::Enum:
      processTopEnum(unit.enums[idx]);
      break;
    case SourceUnitAST::TopItemKind::Const:
      processTopConst(unit.topConsts[idx]);
      break;
    case SourceUnitAST::TopItemKind::ConstFunc:
      processTopConstFunc(unit.constFuncs[idx]);
      break;
    case SourceUnitAST::TopItemKind::Param: {
      processTopParam(unit.topParams[idx]);
      ParamDeclAST np;
      np.isString = unit.topParams[idx].isString;
      np.name = unit.topParams[idx].name;
      np.loc = unit.topParams[idx].loc;
      np.hasDefault = unit.topParams[idx].hasDefault;
      np.defaultStr = unit.topParams[idx].defaultStr;
      np.defaultLoc = unit.topParams[idx].defaultLoc;
      if (!np.isString && np.hasDefault && unit.topParams[idx].defaultIntExpr) {
        if (auto iv = evalConstInt(unit.topParams[idx].defaultIntExpr.get(),
                                   topConsts_)) {
          np.defaultIntExpr = makeConstIntOrSignedExpr(*iv, np.defaultLoc);
        } else {
          np.defaultIntExpr =
              cloneExprBasic(unit.topParams[idx].defaultIntExpr.get());
        }
      }
      size_t pidx = out.topParams.size();
      out.topParams.push_back(std::move(np));
      out.order.emplace_back(SourceUnitAST::TopItemKind::Param, pidx);
      break;
    }
    case SourceUnitAST::TopItemKind::Struct:
      processTopStruct(unit.structs[idx], out);
      break;
    case SourceUnitAST::TopItemKind::Declare:
      processTopDeclare(unit.declares[idx], out);
      break;
    case SourceUnitAST::TopItemKind::Module:
      processTopModule(unit.modules[idx], out);
      break;
    }
  }
  return out;
}

} // namespace nsx::fe::lowering_detail

namespace nsx::fe {

SourceUnitAST lowerFrontendSourceUnit(const SourceUnitAST &unit,
                                       const CompileConfig &config,
                                       DiagnosticEngine &diag,
                                       std::vector<std::string> &reqIds) {
  if (unit.edition != LanguageEdition::V1_1 &&
      config.edition != LanguageEdition::V1_1) {
    return {};
  }
  lowering_detail::FrontendLowerer lowerer(config, diag, reqIds);
  return lowerer.lowerUnit(unit);
}

} // namespace nsx::fe
