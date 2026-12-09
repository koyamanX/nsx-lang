// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

#include <cmath>
#include <filesystem>
#include <fstream>

namespace nsx::fe::sema_detail {

std::optional<PureConstVal>
evalPureConstExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, std::optional<int32_t>> *params) {
  if (!e)
    return std::nullopt;
  auto toDouble = [](const PureConstVal &v) -> double {
    return v.isReal ? v.realVal : v.intVal.signedRoundToDouble();
  };
  switch (e->kind) {
  case ExprAST::Kind::UIntLit: {
    llvm::APInt val(256, 0);
    for (char c : e->uintText)
      val = val * 10 + static_cast<uint64_t>(c - '0');
    return PureConstVal{false, val, 0.0};
  }
  case ExprAST::Kind::RealLit:
    if (!std::isfinite(e->realVal))
      return std::nullopt;
    return PureConstVal{true, llvm::APInt(256, 0), e->realVal};
  case ExprAST::Kind::Ident:
    if (params) {
      auto it = params->find(e->name);
      if (it != params->end() && it->second.has_value()) {
        return PureConstVal{
            false,
            llvm::APInt(256, static_cast<uint64_t>(static_cast<int64_t>(*it->second)),
                        /*isSigned=*/true),
            0.0};
      }
    }
    return std::nullopt;
  case ExprAST::Kind::Call: {
    if (!e->callee || e->callee->kind != ExprAST::Kind::Ident)
      return std::nullopt;
    const std::string &bn = e->callee->name;
    if (bn != "_int" && bn != "_real" && bn != "_sqrt" && bn != "_pow" &&
        bn != "_log10")
      return std::nullopt;
    size_t expArgs = (bn == "_pow") ? 2 : 1;
    if (e->callArgs.size() != expArgs)
      return std::nullopt;
    std::vector<double> args;
    args.reserve(expArgs);
    for (const auto &ca : e->callArgs) {
      if (!ca.paramName.empty())
        return std::nullopt;
      auto av = evalPureConstExpr(ca.expr.get(), params);
      if (!av)
        return std::nullopt;
      args.push_back(toDouble(*av));
    }
    double d0 = args[0];
    double d1 = (args.size() > 1) ? args[1] : 0.0;
    if (bn == "_real") {
      if (!std::isfinite(d0))
        return std::nullopt;
      return PureConstVal{true, llvm::APInt(256, 0), d0};
    }
    if (bn == "_sqrt") {
      double sr = std::sqrt(d0);
      if (d0 < 0.0 || !std::isfinite(sr))
        return std::nullopt;
      return PureConstVal{true, llvm::APInt(256, 0), sr};
    }
    if (bn == "_pow") {
      double pr = std::pow(d0, d1);
      if (!std::isfinite(pr))
        return std::nullopt;
      return PureConstVal{true, llvm::APInt(256, 0), pr};
    }
    if (bn == "_log10") {
      double lr = std::log10(d0);
      if (d0 <= 0.0 || !std::isfinite(lr))
        return std::nullopt;
      return PureConstVal{true, llvm::APInt(256, 0), lr};
    }
    double tr = std::trunc(d0);
    if (!std::isfinite(tr) || tr < -9.22e18 || tr > 9.22e18)
      return std::nullopt;
    return PureConstVal{
        false,
        llvm::APInt(256, static_cast<uint64_t>(static_cast<int64_t>(tr)),
                    /*isSigned=*/true),
        0.0};
  }
  case ExprAST::Kind::Unary: {
    auto s = evalPureConstExpr(e->children[0].get(), params);
    if (!s)
      return std::nullopt;
    if (s->isReal) {
      if (e->unaryOp == UnaryOpKind::Negate)
        return PureConstVal{true, llvm::APInt(256, 0), -s->realVal};
      if (e->unaryOp == UnaryOpKind::Plus)
        return *s;
      return std::nullopt;
    }
    if (e->unaryOp == UnaryOpKind::Negate)
      return PureConstVal{false, -(s->intVal), 0.0};
    if (e->unaryOp == UnaryOpKind::Plus)
      return *s;
    if (e->unaryOp == UnaryOpKind::Not)
      return PureConstVal{false, llvm::APInt(256, s->intVal.isZero() ? 1 : 0), 0.0};
    return std::nullopt;
  }
  case ExprAST::Kind::Binary: {
    auto l = evalPureConstExpr(e->children[0].get(), params);
    auto r = evalPureConstExpr(e->children[1].get(), params);
    if (!l || !r)
      return std::nullopt;
    if (l->isReal || r->isReal) {
      double ld = toDouble(*l);
      double rd = toDouble(*r);
      switch (e->binaryOp) {
      case BinaryOpKind::Add:
        if (!std::isfinite(ld + rd)) return std::nullopt;
        return PureConstVal{true, llvm::APInt(256, 0), ld + rd};
      case BinaryOpKind::Sub:
        if (!std::isfinite(ld - rd)) return std::nullopt;
        return PureConstVal{true, llvm::APInt(256, 0), ld - rd};
      case BinaryOpKind::Mul:
        if (!std::isfinite(ld * rd)) return std::nullopt;
        return PureConstVal{true, llvm::APInt(256, 0), ld * rd};
      case BinaryOpKind::Div:
        if (rd == 0.0 || !std::isfinite(ld / rd)) return std::nullopt;
        return PureConstVal{true, llvm::APInt(256, 0), ld / rd};
      case BinaryOpKind::Eq:
        return PureConstVal{false, llvm::APInt(256, ld == rd ? 1 : 0), 0.0};
      case BinaryOpKind::Ne:
        return PureConstVal{false, llvm::APInt(256, ld != rd ? 1 : 0), 0.0};
      case BinaryOpKind::Lt:
        return PureConstVal{false, llvm::APInt(256, ld < rd ? 1 : 0), 0.0};
      case BinaryOpKind::Le:
        return PureConstVal{false, llvm::APInt(256, ld <= rd ? 1 : 0), 0.0};
      case BinaryOpKind::Gt:
        return PureConstVal{false, llvm::APInt(256, ld > rd ? 1 : 0), 0.0};
      case BinaryOpKind::Ge:
        return PureConstVal{false, llvm::APInt(256, ld >= rd ? 1 : 0), 0.0};
      default:
        return std::nullopt;
      }
    }
    const llvm::APInt &li = l->intVal;
    const llvm::APInt &ri = r->intVal;
    auto intRes = [](const llvm::APInt &v) { return PureConstVal{false, v, 0.0}; };
    switch (e->binaryOp) {
    case BinaryOpKind::Add: return intRes(li + ri);
    case BinaryOpKind::Sub: return intRes(li - ri);
    case BinaryOpKind::Mul: return intRes(li * ri);
    case BinaryOpKind::Div:
      if (ri.isZero()) return std::nullopt;
      return intRes(li.sdiv(ri));
    case BinaryOpKind::Mod:
      if (ri.isZero()) return std::nullopt;
      return intRes(li.srem(ri));
    case BinaryOpKind::BitAnd: return intRes(li & ri);
    case BinaryOpKind::BitOr: return intRes(li | ri);
    case BinaryOpKind::BitXor: return intRes(li ^ ri);
    case BinaryOpKind::Shl:
      if (ri.isNegative()) return std::nullopt;
      return intRes(li.shl(ri.getActiveBits() > 16 ? 256 : static_cast<unsigned>(ri.getZExtValue())));
    case BinaryOpKind::Shr:
      if (ri.isNegative()) return std::nullopt;
      return intRes(li.lshr(ri.getActiveBits() > 16 ? 256 : static_cast<unsigned>(ri.getZExtValue())));
    case BinaryOpKind::Eq: return intRes(llvm::APInt(256, li == ri ? 1 : 0));
    case BinaryOpKind::Ne: return intRes(llvm::APInt(256, li != ri ? 1 : 0));
    case BinaryOpKind::Lt: return intRes(llvm::APInt(256, li.slt(ri) ? 1 : 0));
    case BinaryOpKind::Le: return intRes(llvm::APInt(256, li.sle(ri) ? 1 : 0));
    case BinaryOpKind::Gt: return intRes(llvm::APInt(256, li.sgt(ri) ? 1 : 0));
    case BinaryOpKind::Ge: return intRes(llvm::APInt(256, li.sge(ri) ? 1 : 0));
    case BinaryOpKind::LogAnd: return intRes(llvm::APInt(256, (!li.isZero() && !ri.isZero()) ? 1 : 0));
    case BinaryOpKind::LogOr: return intRes(llvm::APInt(256, (!li.isZero() || !ri.isZero()) ? 1 : 0));
    }
    return std::nullopt;
  }
  case ExprAST::Kind::Cond: {
    auto c = evalPureConstExpr(e->children[0].get(), params);
    if (!c)
      return std::nullopt;
    bool truth = c->isReal ? (c->realVal != 0.0) : !c->intVal.isZero();
    return evalPureConstExpr(e->children[truth ? 1 : 2].get(), params);
  }
  default:
    return std::nullopt;
  }
}

// @req NSX-2.2-009
// @req NSX-2.3-029
std::optional<llvm::APInt>
evalPureIntExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, std::optional<int32_t>> *params) {
  auto v = evalPureConstExpr(e, params);
  if (!v || v->isReal)
    return std::nullopt;
  return v->intVal;
}

void decodeNamedBitsDigits(unsigned rawWidth, int radix,
                                  const std::string &digits,
                                  std::string &hexVal, std::string &zMaskHex,
                                  bool &hasZ) {
  hasZ = false;
  if (radix == 10) {
    llvm::APInt val(rawWidth > 64 ? rawWidth + 64 : 128, 0);
    for (char c : digits)
      val = val * 10 + static_cast<uint64_t>(c - '0');
    val = val.zextOrTrunc(rawWidth);
    llvm::SmallString<64> h;
    val.toString(h, 16, /*Signed=*/false);
    hexVal = std::string(h);
    zMaskHex = "0";
    return;
  }
  unsigned bitsPerDigit = (radix == 2) ? 1 : (radix == 8 ? 3 : 4);
  unsigned parsedWidth = static_cast<unsigned>(digits.size()) * bitsPerDigit;
  unsigned workW = std::max(rawWidth, parsedWidth);
  llvm::APInt valBits(workW, 0);
  llvm::APInt zBits(workW, 0);
  bool topWasZ = false;
  for (size_t i = 0; i < digits.size(); ++i) {
    char ch = digits[i];
    bool isZ = (ch == 'z' || ch == 'Z');
    if (i == 0)
      topWasZ = isZ;
    uint64_t dv = 0;
    uint64_t dz = 0;
    if (isZ) {
      hasZ = true;
      dz = (1ULL << bitsPerDigit) - 1;
    } else if (ch >= '0' && ch <= '9') {
      dv = static_cast<uint64_t>(ch - '0');
    } else if (ch >= 'a' && ch <= 'f') {
      dv = static_cast<uint64_t>(ch - 'a' + 10);
    } else {
      dv = static_cast<uint64_t>(ch - 'A' + 10);
    }
    valBits = (valBits << bitsPerDigit) | dv;
    zBits = (zBits << bitsPerDigit) | dz;
  }
  if (rawWidth > parsedWidth && topWasZ) {
    for (unsigned b = parsedWidth; b < rawWidth; ++b)
      zBits.setBit(b);
  }
  valBits = valBits.zextOrTrunc(rawWidth);
  zBits = zBits.zextOrTrunc(rawWidth);
  llvm::SmallString<64> hVal, hZ;
  valBits.toString(hVal, 16, /*Signed=*/false);
  zBits.toString(hZ, 16, /*Signed=*/false);
  hexVal = std::string(hVal);
  zMaskHex = std::string(hZ);
}

std::optional<int64_t> ModuleElaborator::evalConstIntExpr(const ExprAST *e, unsigned scopeId,
                                        bool allowStmtInteger) {
  if (!e)
    return std::nullopt;
  bool prevForbid = forbidStmtInteger_;
  if (!allowStmtInteger)
    forbidStmtInteger_ = true;
  auto info = analyzeExpr(e, /*inConcat=*/false, scopeId);
  forbidStmtInteger_ = prevForbid;
  if (info.kind != ExprEvalInfo::Kind::UnsizedInt)
    return std::nullopt;
  if (info.intVal.getSignificantBits() > 64)
    return std::nullopt;
  return info.intVal.getSExtValue();
}

ExprEvalInfo ModuleElaborator::getCachedInfo(const ExprAST *e, unsigned scopeId) {
  auto it = exprCache_.find({scopeId, elabEpoch_, e});
  if (it != exprCache_.end())
    return it->second;
  return analyzeExpr(e, /*inConcat=*/false, scopeId);
}

std::optional<bool> ModuleElaborator::evalConstCondTruth(const ExprAST *e, unsigned scopeId,
                                       bool useLsb0) {
  if (!e)
    return std::nullopt;
  auto info = getCachedInfo(e, scopeId);
  if (info.kind == ExprEvalInfo::Kind::UnsizedInt)
    return useLsb0 ? info.intVal[0] : !info.intVal.isZero();
  if (e->kind == ExprAST::Kind::BitsLit && !e->hasZ) {
    llvm::APInt v(e->bitWidth, e->hexVal.empty() ? "0" : e->hexVal, 16);
    return useLsb0 ? v[0] : !v.isZero();
  }
  return std::nullopt;
}

bool ModuleElaborator::evalInitValue(const ExprAST *e, unsigned targetWidth, unsigned scopeId,
                   const SourceLoc &errLoc, const char *errMsg,
                   llvm::APInt &valOut, llvm::APInt &zOut, bool &hasZOut) {
  valOut = llvm::APInt(targetWidth, 0);
  zOut = llvm::APInt(targetWidth, 0);
  hasZOut = false;
  if (!e)
    return false;
  if (e->kind == ExprAST::Kind::BitsLit) {
    llvm::APInt v(std::max(e->bitWidth, targetWidth), e->hexVal, 16);
    llvm::APInt z(std::max(e->bitWidth, targetWidth), e->zMaskHex, 16);
    valOut = v.zextOrTrunc(targetWidth);
    zOut = z.zextOrTrunc(targetWidth);
    hasZOut = e->hasZ && !zOut.isZero();
    return true;
  }
  if (e->kind == ExprAST::Kind::NamedBitsLit) {
    auto ci = analyzeExpr(e, /*inConcat=*/false, scopeId);
    if (ci.kind == ExprEvalInfo::Kind::Invalid)
      return false;
    std::string hexVal, zMaskHex;
    bool hasZ = false;
    decodeNamedBitsDigits(ci.w.s, e->namedRadix, e->uintText, hexVal,
                          zMaskHex, hasZ);
    llvm::APInt v(std::max(ci.w.s, targetWidth), hexVal, 16);
    llvm::APInt z(std::max(ci.w.s, targetWidth), zMaskHex, 16);
    valOut = v.zextOrTrunc(targetWidth);
    zOut = z.zextOrTrunc(targetWidth);
    hasZOut = hasZ && !zOut.isZero();
    return true;
  }
  if (e->kind == ExprAST::Kind::UIntLit) {
    llvm::APInt initAp(std::max(targetWidth + 64, 256U), 0);
    for (char ch : e->uintText)
      initAp = initAp * 10 + static_cast<uint64_t>(ch - '0');
    valOut = initAp.zextOrTrunc(targetWidth);
    return true;
  }
  auto ci = analyzeExpr(e, /*inConcat=*/false, scopeId);
  if (ci.kind == ExprEvalInfo::Kind::Invalid)
    return false;
  if (ci.kind != ExprEvalInfo::Kind::UnsizedInt) {
    diag_.error("E4010", "sema", errLoc, errMsg);
    return false;
  }
  valOut = ci.intVal.sextOrTrunc(targetWidth);
  return true;
}

bool ModuleElaborator::loadReadMemFile(const std::string &fname, const std::string &sourceFile,
                     bool isBin, SymbolEntry &memSym, int64_t startIdx,
                     int64_t endIdx, const SourceLoc &loc) {
  namespace fs = std::filesystem;
  fs::path p(fname);
  fs::path resolved = p;
  if (p.is_relative() && !sourceFile.empty()) {
    fs::path cand = fs::path(sourceFile).parent_path() / p;
    if (fs::exists(cand))
      resolved = cand;
  }
  std::ifstream ifs(resolved);
  if (!ifs.is_open()) {
    diag_.error("E5003", "sema", loc,
                "cannot open memory initialization file '" + fname + "'");
    return false;
  }
  std::string raw((std::istreambuf_iterator<char>(ifs)),
                  std::istreambuf_iterator<char>());
  std::string stripped;
  stripped.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (i + 1 < raw.size() && raw[i] == '/' && raw[i + 1] == '/') {
      while (i < raw.size() && raw[i] != '\n')
        ++i;
      stripped.push_back('\n');
    } else if (i + 1 < raw.size() && raw[i] == '/' && raw[i + 1] == '*') {
      i += 2;
      while (i + 1 < raw.size() && !(raw[i] == '*' && raw[i + 1] == '/'))
        ++i;
      if (i + 1 < raw.size())
        ++i;
    } else {
      stripped.push_back(raw[i]);
    }
  }

  if (!memSym.regHasInit) {
    memSym.memInitHex.assign(memSym.memDepth, "0");
    memSym.memInitZMaskHex.assign(memSym.memDepth, "0");
    memSym.memInitHasZ.assign(memSym.memDepth, false);
  }
  memSym.regHasInit = true;
  memSym.hasReset = false;

  int64_t lo = std::max<int64_t>(0, startIdx);
  int64_t hi = (endIdx < 0)
                   ? static_cast<int64_t>(memSym.memDepth) - 1
                   : std::min<int64_t>(endIdx, static_cast<int64_t>(memSym.memDepth) - 1);
  int64_t addr = lo;

  size_t pos = 0;
  while (pos < stripped.size()) {
    while (pos < stripped.size() && std::isspace(static_cast<unsigned char>(stripped[pos])))
      ++pos;
    if (pos >= stripped.size())
      break;
    size_t start = pos;
    while (pos < stripped.size() && !std::isspace(static_cast<unsigned char>(stripped[pos])))
      ++pos;
    std::string tok = stripped.substr(start, pos - start);
    if (tok[0] == '@') {
      addr = static_cast<int64_t>(std::stoll(tok.substr(1), nullptr, 16));
      continue;
    }
    if (addr > hi || addr >= static_cast<int64_t>(memSym.memDepth))
      break;
    unsigned w = memSym.width;
    llvm::APInt vBits(std::max(w, 64U), 0);
    llvm::APInt zBits(std::max(w, 64U), 0);
    bool hasZ = false;
    unsigned bpd = isBin ? 1 : 4;
    for (char c : tok) {
      if (c == '_')
        continue;
      vBits <<= bpd;
      zBits <<= bpd;
      if (c == 'z' || c == 'Z') {
        hasZ = true;
        zBits |= (isBin ? 1ULL : 15ULL);
      } else if (c >= '0' && c <= '9') {
        vBits |= static_cast<uint64_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        vBits |= static_cast<uint64_t>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        vBits |= static_cast<uint64_t>(c - 'A' + 10);
      }
    }
    vBits = vBits.zextOrTrunc(w);
    zBits = zBits.zextOrTrunc(w);
    llvm::SmallString<64> hv, hz;
    vBits.toString(hv, 16, false);
    zBits.toString(hz, 16, false);
    memSym.memInitHex[static_cast<size_t>(addr)] = std::string(hv);
    memSym.memInitZMaskHex[static_cast<size_t>(addr)] = std::string(hz);
    memSym.memInitHasZ[static_cast<size_t>(addr)] = hasZ && !zBits.isZero();
    ++addr;
  }
  return true;
}

static bool exprStructurallyEqual(const ExprAST *a, const ExprAST *b) {
  if (a == b)
    return true;
  if (!a || !b)
    return false;
  if (a->kind != b->kind || a->name != b->name || a->uintText != b->uintText ||
      a->realVal != b->realVal || a->namedRadix != b->namedRadix ||
      a->bitWidth != b->bitWidth || a->hexVal != b->hexVal ||
      a->zMaskHex != b->zMaskHex || a->hasZ != b->hasZ ||
      a->castWidth != b->castWidth || a->isSignedCast != b->isSignedCast ||
      a->unaryOp != b->unaryOp || a->binaryOp != b->binaryOp ||
      a->incDecOp != b->incDecOp || a->children.size() != b->children.size() ||
      a->callArgs.size() != b->callArgs.size())
    return false;
  if (!exprStructurallyEqual(a->callee.get(), b->callee.get()))
    return false;
  for (size_t i = 0; i < a->children.size(); ++i) {
    if (!exprStructurallyEqual(a->children[i].get(), b->children[i].get()))
      return false;
  }
  for (size_t i = 0; i < a->callArgs.size(); ++i) {
    if (a->callArgs[i].paramName != b->callArgs[i].paramName ||
        !exprStructurallyEqual(a->callArgs[i].expr.get(),
                               b->callArgs[i].expr.get()))
      return false;
  }
  return true;
}

static bool exprEquiv(
    const ExprAST *a, const ExprAST *b,
    const std::unordered_map<std::string, std::optional<int32_t>> &params) {
  if (!a && !b)
    return true;
  if (!a || !b)
    return false;
  auto va = evalPureIntExpr(a, &params);
  auto vb = evalPureIntExpr(b, &params);
  if (va && vb)
    return *va == *vb;
  if (va || vb)
    return false;
  return exprStructurallyEqual(a, b);
}

static bool signalEquiv(
    const SignalDeclAST &a, const SignalDeclAST &b,
    const std::unordered_map<std::string, std::optional<int32_t>> &params) {
  if (a.name != b.name)
    return false;
  if (!a.hasExplicitWidth && !b.hasExplicitWidth)
    return true;
  if (!a.hasExplicitWidth || !b.hasExplicitWidth)
    return false;
  auto getW = [&](const SignalDeclAST &s) -> std::optional<llvm::APInt> {
    if (s.widthExpr)
      return evalPureIntExpr(s.widthExpr.get(), &params);
    return llvm::APInt(256, static_cast<uint64_t>(s.width), /*isSigned=*/true);
  };
  auto wa = getW(a);
  auto wb = getW(b);
  if (wa && wb)
    return *wa == *wb;
  if (wa || wb)
    return false;
  if (a.width != b.width)
    return false;
  return exprStructurallyEqual(a.widthExpr.get(), b.widthExpr.get());
}

bool declareAstEquals(
    const DeclareAST &a, const DeclareAST &b,
    const std::unordered_map<std::string, std::optional<int32_t>> &params) {
  if (a.isInterface != b.isInterface || a.isSimulation != b.isSimulation ||
      a.params.size() != b.params.size() ||
      a.controlPorts.size() != b.controlPorts.size())
    return false;
  for (size_t i = 0; i < a.params.size(); ++i) {
    const auto &pa = a.params[i];
    const auto &pb = b.params[i];
    if (pa.name != pb.name || pa.isString != pb.isString ||
        pa.hasDefault != pb.hasDefault)
      return false;
    if (pa.hasDefault) {
      if (pa.isString ? (pa.defaultStr != pb.defaultStr)
                      : !exprEquiv(pa.defaultIntExpr.get(),
                                   pb.defaultIntExpr.get(), params))
        return false;
    }
  }
  struct FlatPort {
    PortDeclAST::Dir dir;
    const SignalDeclAST *sig;
  };
  std::vector<FlatPort> pa, pb;
  for (const auto &pd : a.ports)
    for (const auto &s : pd.signals)
      pa.push_back({pd.dir, &s});
  for (const auto &pd : b.ports)
    for (const auto &s : pd.signals)
      pb.push_back({pd.dir, &s});
  if (pa.size() != pb.size())
    return false;
  for (size_t i = 0; i < pa.size(); ++i) {
    if (pa[i].dir != pb[i].dir || !signalEquiv(*pa[i].sig, *pb[i].sig, params))
      return false;
  }
  for (size_t i = 0; i < a.controlPorts.size(); ++i) {
    const auto &ca = a.controlPorts[i];
    const auto &cb = b.controlPorts[i];
    if (ca.kind != cb.kind || ca.name != cb.name ||
        ca.portsCountBefore != cb.portsCountBefore ||
        ca.paramNames != cb.paramNames || ca.returnName != cb.returnName)
      return false;
  }
  return true;
}

} // namespace nsx::fe::sema_detail
