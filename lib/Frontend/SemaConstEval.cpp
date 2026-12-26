// SPDX-License-Identifier: Apache-2.0
#include "SemaInternal.h"

#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace nsx::fe::sema_detail {

namespace {

using PureParamMap = std::unordered_map<std::string, std::optional<int32_t>>;

double pureConstToDouble(const PureConstVal &v) {
  return v.isReal ? v.realVal : apIntSignedToDouble(v.intVal);
}

PureConstVal makePureIntVal(const FeAPInt &v) {
  return PureConstVal{false, v, 0.0};
}

PureConstVal makePureBoolVal(bool b) {
  return PureConstVal{false, FeAPInt(256, b ? 1 : 0), 0.0};
}

std::optional<PureConstVal> makeFinitePureRealVal(double d) {
  if (!std::isfinite(d))
    return std::nullopt;
  return PureConstVal{true, FeAPInt(256, 0), d};
}

std::optional<PureConstVal> evalPureIdentExpr(const ExprAST *e,
                                              const PureParamMap *params) {
  if (!params)
    return std::nullopt;
  auto it = params->find(e->name);
  if (it == params->end())
    return std::nullopt;
  const std::optional<int32_t> &paramOpt = it->second;
  if (!paramOpt.has_value())
    return std::nullopt;
  auto widened = static_cast<uint64_t>(static_cast<int64_t>(*paramOpt));
  return makePureIntVal(FeAPInt(256, widened, /*isSigned=*/true));
}

bool isSupportedPureBuiltin(const std::string &bn) {
  return bn == "_int" || bn == "_real" || bn == "_sqrt" || bn == "_pow" ||
         bn == "_log10";
}

std::optional<PureConstVal>
applyPureBuiltinCall(const std::string &bn, const std::vector<double> &args) {
  double d0 = args[0];
  if (bn == "_real")
    return makeFinitePureRealVal(d0);
  if (bn == "_sqrt") {
    if (d0 < 0.0)
      return std::nullopt;
    return makeFinitePureRealVal(std::sqrt(d0));
  }
  if (bn == "_pow")
    return makeFinitePureRealVal(std::pow(d0, args[1]));
  if (bn == "_log10") {
    if (d0 <= 0.0)
      return std::nullopt;
    return makeFinitePureRealVal(std::log10(d0));
  }
  double tr = std::trunc(d0);
  if (!std::isfinite(tr) || tr < -9.22e18 || tr > 9.22e18)
    return std::nullopt;
  auto widened = static_cast<uint64_t>(static_cast<int64_t>(tr));
  return makePureIntVal(FeAPInt(256, widened, /*isSigned=*/true));
}

std::optional<PureConstVal> evalPureCallExpr(const ExprAST *e,
                                             const PureParamMap *params) {
  if (!e->callee || e->callee->kind != ExprAST::Kind::Ident)
    return std::nullopt;
  const std::string &bn = e->callee->name;
  if (!isSupportedPureBuiltin(bn))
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
    args.push_back(pureConstToDouble(*av));
  }
  return applyPureBuiltinCall(bn, args);
}

std::optional<PureConstVal> evalPureUnaryExpr(const ExprAST *e,
                                              const PureParamMap *params) {
  if (e->children.empty())
    return std::nullopt;
  auto s = evalPureConstExpr(e->children[0].get(), params);
  if (!s)
    return std::nullopt;
  if (e->unaryOp == UnaryOpKind::Plus)
    return s;
  if (s->isReal) {
    if (e->unaryOp == UnaryOpKind::Negate)
      return PureConstVal{true, FeAPInt(256, 0), -s->realVal};
    return std::nullopt;
  }
  if (e->unaryOp == UnaryOpKind::Negate)
    return makePureIntVal(-(s->intVal));
  if (e->unaryOp == UnaryOpKind::Not)
    return makePureBoolVal(s->intVal.isZero());
  return std::nullopt;
}

std::optional<PureConstVal> evalPureRealBinaryOp(BinaryOpKind op, double ld,
                                                 double rd) {
  switch (op) {
  case BinaryOpKind::Add:
    return makeFinitePureRealVal(ld + rd);
  case BinaryOpKind::Sub:
    return makeFinitePureRealVal(ld - rd);
  case BinaryOpKind::Mul:
    return makeFinitePureRealVal(ld * rd);
  case BinaryOpKind::Div:
    if (rd == 0.0)
      return std::nullopt;
    return makeFinitePureRealVal(ld / rd);
  case BinaryOpKind::Eq:
    return makePureBoolVal(ld == rd);
  case BinaryOpKind::Ne:
    return makePureBoolVal(ld != rd);
  case BinaryOpKind::Lt:
    return makePureBoolVal(ld < rd);
  case BinaryOpKind::Le:
    return makePureBoolVal(ld <= rd);
  case BinaryOpKind::Gt:
    return makePureBoolVal(ld > rd);
  case BinaryOpKind::Ge:
    return makePureBoolVal(ld >= rd);
  default:
    return std::nullopt;
  }
}

unsigned clampPureShiftAmount(const FeAPInt &ri) {
  return ri.getActiveBits() > 16 ? 256U
                                 : static_cast<unsigned>(ri.getZExtValue());
}

std::optional<PureConstVal> evalPureIntBinaryOp(BinaryOpKind op,
                                                const FeAPInt &li,
                                                const FeAPInt &ri) {
  switch (op) {
  case BinaryOpKind::Add:
    return makePureIntVal(li + ri);
  case BinaryOpKind::Sub:
    return makePureIntVal(li - ri);
  case BinaryOpKind::Mul:
    return makePureIntVal(li * ri);
  case BinaryOpKind::Div:
    if (ri.isZero())
      return std::nullopt;
    return makePureIntVal(li.sdiv(ri));
  case BinaryOpKind::Mod:
    if (ri.isZero())
      return std::nullopt;
    return makePureIntVal(li.srem(ri));
  case BinaryOpKind::BitAnd:
    return makePureIntVal(li & ri);
  case BinaryOpKind::BitOr:
    return makePureIntVal(li | ri);
  case BinaryOpKind::BitXor:
    return makePureIntVal(li ^ ri);
  case BinaryOpKind::Shl:
    if (ri.isNegative())
      return std::nullopt;
    return makePureIntVal(li.shl(clampPureShiftAmount(ri)));
  case BinaryOpKind::Shr:
    if (ri.isNegative())
      return std::nullopt;
    return makePureIntVal(li.lshr(clampPureShiftAmount(ri)));
  case BinaryOpKind::Eq:
    return makePureBoolVal(li == ri);
  case BinaryOpKind::Ne:
    return makePureBoolVal(li != ri);
  case BinaryOpKind::Lt:
    return makePureBoolVal(li.slt(ri));
  case BinaryOpKind::Le:
    return makePureBoolVal(li.sle(ri));
  case BinaryOpKind::Gt:
    return makePureBoolVal(li.sgt(ri));
  case BinaryOpKind::Ge:
    return makePureBoolVal(li.sge(ri));
  case BinaryOpKind::LogAnd:
    return makePureBoolVal(!li.isZero() && !ri.isZero());
  case BinaryOpKind::LogOr:
    return makePureBoolVal(!li.isZero() || !ri.isZero());
  }
  return std::nullopt;
}

std::optional<PureConstVal> evalPureBinaryExpr(const ExprAST *e,
                                               const PureParamMap *params) {
  if (e->children.size() < 2)
    return std::nullopt;
  auto l = evalPureConstExpr(e->children[0].get(), params);
  auto r = evalPureConstExpr(e->children[1].get(), params);
  if (!l || !r)
    return std::nullopt;
  if (l->isReal || r->isReal)
    return evalPureRealBinaryOp(e->binaryOp, pureConstToDouble(*l),
                                pureConstToDouble(*r));
  return evalPureIntBinaryOp(e->binaryOp, l->intVal, r->intVal);
}

std::optional<PureConstVal> evalPureCondExpr(const ExprAST *e,
                                             const PureParamMap *params) {
  if (e->children.size() < 3)
    return std::nullopt;
  auto c = evalPureConstExpr(e->children[0].get(), params);
  if (!c)
    return std::nullopt;
  bool truth = c->isReal ? (c->realVal != 0.0) : !c->intVal.isZero();
  return evalPureConstExpr(e->children[truth ? 1 : 2].get(), params);
}

unsigned radixBitsPerDigit(int radix) {
  if (radix == 2)
    return 1;
  if (radix == 8)
    return 3;
  return 4;
}

uint64_t decodeRadixDigitVal(char ch) {
  if (ch >= '0' && ch <= '9')
    return static_cast<uint64_t>(ch - '0');
  if (ch >= 'a' && ch <= 'f')
    return static_cast<uint64_t>(ch - 'a') + 10ULL;
  return static_cast<uint64_t>(ch - 'A') + 10ULL;
}

std::filesystem::path resolveReadMemPath(const std::string &fname,
                                         const std::string &sourceFile) {
  namespace fs = std::filesystem;
  fs::path p(fname);
  if (p.is_relative() && !sourceFile.empty()) {
    fs::path cand = fs::path(sourceFile).parent_path() / p;
    if (fs::exists(cand))
      return cand;
  }
  return p;
}

bool readReadMemRawText(const CompileConfig &cfg, const std::string &fname,
                        const std::string &sourceFile, std::string &rawOut) {
  std::string cacheKey;
  if (cfg.readMemCache != nullptr) {
    cacheKey = sourceFile;
    cacheKey.push_back('\0');
    cacheKey += fname;
    auto it = cfg.readMemCache->find(cacheKey);
    if (it != cfg.readMemCache->end()) {
      if (!it->second.exists)
        return false;
      rawOut = it->second.contents;
      return true;
    }
  }
  std::ifstream ifs(resolveReadMemPath(fname, sourceFile));
  if (!ifs.is_open()) {
    if (cfg.readMemCache != nullptr)
      (*cfg.readMemCache)[cacheKey] = ReadMemSnapshotEntry{false, ""};
    return false;
  }
  rawOut.assign((std::istreambuf_iterator<char>(ifs)),
                std::istreambuf_iterator<char>());
  if (cfg.readMemCache != nullptr)
    (*cfg.readMemCache)[cacheKey] = ReadMemSnapshotEntry{true, rawOut};
  return true;
}

size_t skipLineComment(const std::string &raw, size_t i) {
  while (i < raw.size() && raw[i] != '\n')
    ++i;
  return i;
}

size_t skipBlockComment(const std::string &raw, size_t i) {
  i += 2;
  while (i + 1 < raw.size() && (raw[i] != '*' || raw[i + 1] != '/'))
    ++i;
  if (i + 1 < raw.size())
    ++i;
  return i;
}

std::string stripMemFileComments(const std::string &raw) {
  std::string stripped;
  stripped.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (i + 1 < raw.size() && raw[i] == '/' && raw[i + 1] == '/') {
      i = skipLineComment(raw, i);
      stripped.push_back('\n');
      continue;
    }
    if (i + 1 < raw.size() && raw[i] == '/' && raw[i + 1] == '*') {
      i = skipBlockComment(raw, i);
      continue;
    }
    stripped.push_back(raw[i]);
  }
  return stripped;
}

std::optional<std::string> nextMemFileToken(const std::string &stripped,
                                            size_t &pos) {
  while (pos < stripped.size() &&
         std::isspace(static_cast<unsigned char>(stripped[pos])))
    ++pos;
  if (pos >= stripped.size())
    return std::nullopt;
  size_t start = pos;
  while (pos < stripped.size() &&
         !std::isspace(static_cast<unsigned char>(stripped[pos])))
    ++pos;
  return stripped.substr(start, pos - start);
}

void decodeAndStoreMemWord(const std::string &tok, bool isBin,
                           SymbolEntry &memSym, size_t idx) {
  unsigned w = memSym.width;
  FeAPInt vBits(std::max(w, 64U), 0);
  FeAPInt zBits(std::max(w, 64U), 0);
  bool hasZ = false;
  unsigned bpd = isBin ? 1 : 4;
  uint64_t zDigitMask = isBin ? 1ULL : 15ULL;
  for (char c : tok) {
    if (c == '_')
      continue;
    vBits <<= bpd;
    zBits <<= bpd;
    if (c == 'z' || c == 'Z') {
      hasZ = true;
      zBits |= zDigitMask;
    } else if (c >= '0' && c <= '9') {
      vBits |= static_cast<uint64_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      vBits |= static_cast<uint64_t>(c - 'a') + 10ULL;
    } else if (c >= 'A' && c <= 'F') {
      vBits |= static_cast<uint64_t>(c - 'A') + 10ULL;
    }
  }
  vBits = vBits.zextOrTrunc(w);
  zBits = zBits.zextOrTrunc(w);
  memSym.memInitHex[idx] = apIntToHex(vBits);
  memSym.memInitZMaskHex[idx] = apIntToHex(zBits);
  memSym.memInitHasZ[idx] = hasZ && !zBits.isZero();
}

bool isMalformedExprArity(const ExprAST *e) {
  if (e->kind == ExprAST::Kind::Cond)
    return e->children.size() < 3;
  if (e->kind == ExprAST::Kind::Binary)
    return e->children.size() < 2;
  if (e->kind == ExprAST::Kind::Unary)
    return e->children.empty();
  return false;
}

template <typename Pred> bool anyExprNodeMatches(const ExprAST *e, Pred pred) {
  if (!e)
    return false;
  if (pred(e) || anyExprNodeMatches(e->callee.get(), pred))
    return true;
  if (std::any_of(e->children.begin(), e->children.end(), [&](const auto &ch) {
        return anyExprNodeMatches(ch.get(), pred);
      })) {
    return true;
  }
  return std::any_of(
      e->callArgs.begin(), e->callArgs.end(), [&](const CallArgAST &ca) {
        return anyExprNodeMatches(ca.expr.get(), pred);
      });
}

} // namespace

bool exprHasParseError(const ExprAST *e) {
  return anyExprNodeMatches(e, [](const ExprAST *node) {
    return node->kind == ExprAST::Kind::Error || isMalformedExprArity(node);
  });
}

bool exprContainsStringLit(const ExprAST *e) {
  return anyExprNodeMatches(e, [](const ExprAST *node) {
    return node->kind == ExprAST::Kind::StringLit;
  });
}

std::optional<PureConstVal> evalPureConstExpr(const ExprAST *e,
                                              const PureParamMap *params) {
  if (!e)
    return std::nullopt;
  switch (e->kind) {
  case ExprAST::Kind::UIntLit: {
    FeAPInt val(256, 0);
    for (char c : e->uintText)
      val = val * 10 + static_cast<uint64_t>(c - '0');
    return makePureIntVal(val);
  }
  case ExprAST::Kind::RealLit:
    return makeFinitePureRealVal(e->realVal);
  case ExprAST::Kind::Ident:
    return evalPureIdentExpr(e, params);
  case ExprAST::Kind::Call:
    return evalPureCallExpr(e, params);
  case ExprAST::Kind::Unary:
    return evalPureUnaryExpr(e, params);
  case ExprAST::Kind::Binary:
    return evalPureBinaryExpr(e, params);
  case ExprAST::Kind::Cond:
    return evalPureCondExpr(e, params);
  default:
    return std::nullopt;
  }
}

// @req NSX-2.2-009
// @req NSX-2.3-029
std::optional<FeAPInt> evalPureIntExpr(const ExprAST *e,
                                           const PureParamMap *params) {
  auto v = evalPureConstExpr(e, params);
  if (!v || v->isReal)
    return std::nullopt;
  return v->intVal;
}

void decodeNamedBitsDigits(unsigned rawWidth, int radix,
                           const std::string &digits, std::string &hexVal,
                           std::string &zMaskHex, bool &hasZ) {
  hasZ = false;
  if (radix == 10) {
    FeAPInt val(rawWidth > 64 ? rawWidth + 64 : 128, 0);
    for (char c : digits)
      val = val * 10 + static_cast<uint64_t>(c - '0');
    val = val.zextOrTrunc(rawWidth);
    hexVal = apIntToHex(val);
    zMaskHex = "0";
    return;
  }
  unsigned bitsPerDigit = radixBitsPerDigit(radix);
  auto parsedWidth = static_cast<unsigned>(digits.size()) * bitsPerDigit;
  unsigned workW = std::max(rawWidth, parsedWidth);
  FeAPInt valBits(workW, 0);
  FeAPInt zBits(workW, 0);
  bool topWasZ = false;
  uint64_t zDigitMask = (1ULL << bitsPerDigit) - 1;
  for (size_t i = 0; i < digits.size(); ++i) {
    char ch = digits[i];
    bool isZ = (ch == 'z' || ch == 'Z');
    if (i == 0)
      topWasZ = isZ;
    uint64_t dv = 0;
    uint64_t dz = 0;
    if (isZ) {
      hasZ = true;
      dz = zDigitMask;
    } else {
      dv = decodeRadixDigitVal(ch);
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
  hexVal = apIntToHex(valBits);
  zMaskHex = apIntToHex(zBits);
}

std::optional<int64_t>
ModuleElaborator::evalConstIntExpr(const ExprAST *e, unsigned scopeId,
                                   bool allowStmtInteger) {
  if (!e || e->kind == ExprAST::Kind::Error)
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

std::optional<int64_t>
ModuleElaborator::evalConstIntExprChecked(const ExprAST *e, unsigned scopeId,
                                          bool allowStmtInteger,
                                          bool &hadSubError) {
  hadSubError = exprHasParseError(e);
  if (!e || hadSubError)
    return std::nullopt;
  size_t prevDiags = diag_.diags.size();
  auto res = evalConstIntExpr(e, scopeId, allowStmtInteger);
  if (diag_.diags.size() > prevDiags)
    hadSubError = true;
  return res;
}

ExprEvalInfo ModuleElaborator::getCachedInfo(const ExprAST *e,
                                             unsigned scopeId) {
  auto it = exprCache_.find({scopeId, elabEpoch_, e});
  if (it != exprCache_.end())
    return it->second;
  return analyzeExpr(e, /*inConcat=*/false, scopeId);
}

std::optional<bool> ModuleElaborator::evalConstCondTruth(const ExprAST *e,
                                                         unsigned scopeId,
                                                         bool useLsb0) {
  if (!e)
    return std::nullopt;
  auto info = getCachedInfo(e, scopeId);
  if (info.kind == ExprEvalInfo::Kind::UnsizedInt)
    return useLsb0 ? info.intVal[0] : !info.intVal.isZero();
  if (e->kind == ExprAST::Kind::BitsLit && !e->hasZ) {
    FeAPInt v(e->bitWidth, e->hexVal.empty() ? "0" : e->hexVal, 16);
    return useLsb0 ? v[0] : !v.isZero();
  }
  return std::nullopt;
}

bool ModuleElaborator::evalInitValue(const InitEvalQuery &q,
                                     FeAPInt &valOut, FeAPInt &zOut,
                                     bool &hasZOut) {
  valOut = FeAPInt(q.targetWidth, 0);
  zOut = FeAPInt(q.targetWidth, 0);
  hasZOut = false;
  if (!q.expr)
    return false;
  if (q.expr->kind == ExprAST::Kind::BitsLit) {
    FeAPInt v(std::max(q.expr->bitWidth, q.targetWidth), q.expr->hexVal,
                  16);
    FeAPInt z(std::max(q.expr->bitWidth, q.targetWidth), q.expr->zMaskHex,
                  16);
    valOut = v.zextOrTrunc(q.targetWidth);
    zOut = z.zextOrTrunc(q.targetWidth);
    hasZOut = q.expr->hasZ && !zOut.isZero();
    return true;
  }
  if (q.expr->kind == ExprAST::Kind::NamedBitsLit) {
    auto ci = analyzeExpr(q.expr, /*inConcat=*/false, q.scopeId);
    if (ci.kind == ExprEvalInfo::Kind::Invalid)
      return false;
    std::string hexVal;
    std::string zMaskHex;
    bool hasZ = false;
    decodeNamedBitsDigits(ci.w.s, q.expr->namedRadix, q.expr->uintText, hexVal,
                          zMaskHex, hasZ);
    FeAPInt v(std::max(ci.w.s, q.targetWidth), hexVal, 16);
    FeAPInt z(std::max(ci.w.s, q.targetWidth), zMaskHex, 16);
    valOut = v.zextOrTrunc(q.targetWidth);
    zOut = z.zextOrTrunc(q.targetWidth);
    hasZOut = hasZ && !zOut.isZero();
    return true;
  }
  if (q.expr->kind == ExprAST::Kind::UIntLit) {
    FeAPInt initAp(std::max(q.targetWidth + 64, 256U), 0);
    for (char ch : q.expr->uintText)
      initAp = initAp * 10 + static_cast<uint64_t>(ch - '0');
    valOut = initAp.zextOrTrunc(q.targetWidth);
    return true;
  }
  auto ci = analyzeExpr(q.expr, /*inConcat=*/false, q.scopeId);
  if (ci.kind == ExprEvalInfo::Kind::Invalid)
    return false;
  if (ci.kind == ExprEvalInfo::Kind::ConstReal) {
    if (q.targetWidth != 32 && q.targetWidth != 64) {
      diag_.error("E4010", "sema", q.errLoc, q.errMsg);
      return false;
    }
    if (!std::isfinite(ci.realVal)) {
      diag_.error("E4019", "sema", q.errLoc, "non-finite real initializer");
      return false;
    }
    if (q.targetWidth == 32) {
      auto f = static_cast<float>(ci.realVal);
      if (!std::isfinite(f)) {
        diag_.error("E4019", "sema", q.errLoc,
                    "real initializer overflows 32-bit IEEE-754 range");
        return false;
      }
      valOut = FeAPInt::floatToBits(f);
      return true;
    }
    valOut = FeAPInt::doubleToBits(ci.realVal);
    return true;
  }
  if (ci.kind != ExprEvalInfo::Kind::UnsizedInt) {
    diag_.error("E4010", "sema", q.errLoc, q.errMsg);
    return false;
  }
  valOut = ci.intVal.sextOrTrunc(q.targetWidth);
  return true;
}

bool ModuleElaborator::loadReadMemFile(const ReadMemRequest &req,
                                       SymbolEntry &memSym) {
  std::string raw;
  if (!readReadMemRawText(config_, req.fname, req.sourceFile, raw)) {
    diag_.error("E5003", "sema", req.loc,
                "cannot open memory initialization file '" + req.fname + "'");
    return false;
  }
  std::string stripped = stripMemFileComments(raw);

  if (!memSym.regHasInit) {
    memSym.memInitHex.assign(memSym.memDepth, "0");
    memSym.memInitZMaskHex.assign(memSym.memDepth, "0");
    memSym.memInitHasZ.assign(memSym.memDepth, false);
  }
  memSym.regHasInit = true;
  memSym.hasReset = false;

  auto maxIdx = static_cast<int64_t>(memSym.memDepth) - 1;
  int64_t lo = std::max<int64_t>(0, req.startIdx);
  int64_t hi = (req.endIdx < 0) ? maxIdx : std::min<int64_t>(req.endIdx, maxIdx);
  int64_t addr = lo;

  size_t pos = 0;
  while (auto tok = nextMemFileToken(stripped, pos)) {
    if ((*tok)[0] == '@') {
      addr = static_cast<int64_t>(std::stoll(tok->substr(1), nullptr, 16));
      continue;
    }
    if (addr > hi || addr >= static_cast<int64_t>(memSym.memDepth))
      break;
    decodeAndStoreMemWord(*tok, req.isBin, memSym, static_cast<size_t>(addr));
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

static bool exprEquiv(const ExprAST *a, const ExprAST *b,
                      const PureParamMap &params) {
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

static bool signalEquiv(const SignalDeclAST &a, const SignalDeclAST &b,
                        const PureParamMap &params) {
  if (a.name != b.name)
    return false;
  if (!a.hasExplicitWidth && !b.hasExplicitWidth)
    return true;
  if (!a.hasExplicitWidth || !b.hasExplicitWidth)
    return false;
  auto getW = [&](const SignalDeclAST &s) -> std::optional<FeAPInt> {
    if (s.widthExpr)
      return evalPureIntExpr(s.widthExpr.get(), &params);
    return FeAPInt(256, static_cast<uint64_t>(s.width), /*isSigned=*/true);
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

namespace {

struct FlatPort {
  PortDeclAST::Dir dir;
  const SignalDeclAST *sig;
};

bool paramDeclEquals(const ParamDeclAST &pa, const ParamDeclAST &pb,
                     const PureParamMap &params) {
  if (pa.name != pb.name || pa.isString != pb.isString ||
      pa.hasDefault != pb.hasDefault)
    return false;
  if (!pa.hasDefault)
    return true;
  if (pa.isString)
    return pa.defaultStr == pb.defaultStr;
  return exprEquiv(pa.defaultIntExpr.get(), pb.defaultIntExpr.get(), params);
}

std::vector<FlatPort>
flattenDeclarePorts(const std::vector<PortDeclAST> &ports) {
  std::vector<FlatPort> flat;
  for (const auto &pd : ports) {
    for (const auto &s : pd.signals)
      flat.push_back({pd.dir, &s});
  }
  return flat;
}

bool controlPortDeclEquals(const ControlPortDeclAST &ca,
                           const ControlPortDeclAST &cb) {
  return ca.kind == cb.kind && ca.name == cb.name &&
         ca.portsCountBefore == cb.portsCountBefore &&
         ca.paramNames == cb.paramNames && ca.returnName == cb.returnName;
}

} // namespace

bool declareAstEquals(const DeclareAST &a, const DeclareAST &b,
                      const PureParamMap &params) {
  if (a.isInterface != b.isInterface || a.isSimulation != b.isSimulation ||
      a.params.size() != b.params.size() ||
      a.controlPorts.size() != b.controlPorts.size())
    return false;
  for (size_t i = 0; i < a.params.size(); ++i) {
    if (!paramDeclEquals(a.params[i], b.params[i], params))
      return false;
  }
  std::vector<FlatPort> pa = flattenDeclarePorts(a.ports);
  std::vector<FlatPort> pb = flattenDeclarePorts(b.ports);
  if (pa.size() != pb.size())
    return false;
  for (size_t i = 0; i < pa.size(); ++i) {
    if (pa[i].dir != pb[i].dir || !signalEquiv(*pa[i].sig, *pb[i].sig, params))
      return false;
  }
  for (size_t i = 0; i < a.controlPorts.size(); ++i) {
    if (!controlPortDeclEquals(a.controlPorts[i], b.controlPorts[i]))
      return false;
  }
  return true;
}

} // namespace nsx::fe::sema_detail
