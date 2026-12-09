// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Sema.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace nsx::fe {

namespace {

struct WidthTriple {
  unsigned t = 1;
  unsigned v = 1;
  unsigned s = 1;
};

struct ExprEvalInfo {
  enum class Kind { Invalid, UnsizedInt, SizedSig, ConstReal };
  Kind kind = Kind::Invalid;
  WidthTriple w;
  llvm::APInt intVal = llvm::APInt(256, 0);
  double realVal = 0.0;
};

struct StructMemberLayout {
  std::string name;
  unsigned width = 1;
  unsigned msb = 0;
  unsigned lsb = 0;
  SourceLoc loc;
};

struct StructLayout {
  std::string name;
  unsigned totalWidth = 1;
  SourceLoc loc;
  std::vector<StructMemberLayout> members;

  const StructMemberLayout *findMember(const std::string &nm) const {
    for (const auto &m : members)
      if (m.name == nm)
        return &m;
    return nullptr;
  }
};

struct SymbolEntry {
  enum class Kind {
    Input,
    Output,
    Inout,
    Wire,
    Reg,
    Mem,
    FuncIn,
    FuncOut,
    FuncSelf,
    StructVar,
    Submodule,
    PoisonedInstance,
    ProcName,
    StateName,
    Integer,
    Variable,
  };
  Kind kind = Kind::Input;
  unsigned width = 1;
  unsigned memDepth = 1;
  size_t portGroupIdx = 0;
  SourceLoc loc;
  bool isImplicit = false;
  std::string role;
  std::string displayName;
  bool isInoutWire = false;
  bool isChildControl = false;
  bool isExtOutput = false;
  std::string resolvedWire;

  bool regHasInit = false;
  std::string initHex;
  std::string initZMaskHex;
  bool initHasZ = false;
  std::string clockSignal;
  std::string resetSignal;
  bool hasReset = true;
  bool powerOnZero = false;
  bool isFsmState = false;

  std::vector<std::string> memInitHex;
  std::vector<std::string> memInitZMaskHex;
  std::vector<bool> memInitHasZ;

  std::vector<std::string> funcParams;
  std::string funcReturn;
  bool funcHasBody = false;

  // ProcName
  std::string procActiveRegFq;
  std::string procStartWireFq;
  std::string procFinishWireFq;
  std::vector<std::string> procFormalRegs;
  bool procHasBody = false;

  // StateName
  int fsmId = -1;
  unsigned stateIndex = 0;
  bool stateHasBody = false;

  // Integer / Variable (elaboration-time)
  bool intHasVal = false;
  int32_t intVal = 0;
  bool intAssignedByStmt = false;
  std::shared_ptr<CoreExpr> varBinding;
  unsigned varDeclCondDepth = 0;

  // StructVar
  std::string structName;
  bool structIsReg = false;
  unsigned structArrayLen = 0; // 0 = scalar, >= 1 = array

  // Submodule
  const DeclareAST *subDecl = nullptr;
  unsigned subArrayLen = 0; // 0 = scalar, >= 1 = array
  std::string subInstPrefix;
  bool subIsExternal = false;
  unsigned declScopeId = 0;
};

struct CondTerm {
  const ExprAST *expr = nullptr;
  unsigned scopeId = 0;
  std::string directWireFq;
  bool invert = false;
  bool useLsb0 = false;
  std::shared_ptr<CoreExpr> preLoweredCond;
};

using GuardPathKey = std::vector<std::pair<unsigned, unsigned>>;

struct RawGuardedStmt {
  std::vector<CondTerm> conds;
  GuardPathKey pathKey;
  bool dead = false;
  const ExprAST *rhs = nullptr;
  unsigned rhsScopeId = 0;
  SourceLoc loc;
  int incDecDelta = 0;
  std::string incDecTarget;
  unsigned incDecWidth = 1;
  int sliceMsb = -1;
  int sliceLsb = -1;
  unsigned sliceSrcW = 0;
  std::shared_ptr<CoreExpr> preLoweredRhs;
};

struct RawMemWrite {
  std::vector<CondTerm> conds;
  GuardPathKey pathKey;
  bool dead = false;
  const ExprAST *addr = nullptr;
  unsigned addrScopeId = 0;
  bool hasConstAddr = false;
  llvm::APInt constAddr = llvm::APInt(256, 0);
  const ExprAST *rhs = nullptr;
  unsigned rhsScopeId = 0;
  SourceLoc loc;
  std::shared_ptr<CoreExpr> preLoweredAddr;
  std::shared_ptr<CoreExpr> preLoweredRhs;
};

struct RawSimTask {
  std::string kind;
  bool hasFormat = false;
  std::string formatStr;
  std::vector<CondTerm> conds;
  std::vector<const ExprAST *> argAsts;
  std::vector<std::shared_ptr<CoreExpr>> preLoweredArgs;
  unsigned scopeId = 0;
  SourceLoc loc;
};

struct RawFuncInvoke {
  std::vector<CondTerm> conds;
  SourceLoc loc;
};

struct ModuleLexicalEnv {
  std::unordered_set<std::string> visibleStructs;
  std::unordered_set<std::string> visibleDeclares;
  std::unordered_map<std::string, std::optional<int32_t>> visibleTopParamInts;
  std::unordered_map<std::string, std::optional<std::string>> visibleTopParamStrs;
};

struct ScopeInfo {
  unsigned id = 0;
  std::string prefix;
  const DeclareAST *decl = nullptr;
  const ModuleAST *mod = nullptr;
  std::string clockSignal;
  std::string resetSignal;
  bool hasReset = true;
  bool powerOnZero = false;
  bool isFsmState = false;
  std::unordered_map<std::string, std::optional<int32_t>> paramInts;
  std::unordered_map<std::string, std::optional<std::string>> paramStrs;
};

struct ResolvedChild {
  bool valid = false;
  bool poisoned = false;
  const DeclareAST *decl = nullptr;
  std::string instPrefix;
  bool isExternal = false;
};

struct PureConstVal {
  bool isReal = false;
  llvm::APInt intVal = llvm::APInt(256, 0);
  double realVal = 0.0;
};

static std::optional<PureConstVal>
evalPureConstExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, std::optional<int32_t>> *params = nullptr) {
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
static std::optional<llvm::APInt>
evalPureIntExpr(
    const ExprAST *e,
    const std::unordered_map<std::string, std::optional<int32_t>> *params = nullptr) {
  auto v = evalPureConstExpr(e, params);
  if (!v || v->isReal)
    return std::nullopt;
  return v->intVal;
}

static std::shared_ptr<CoreExpr> makeConst(unsigned width,
                                           const llvm::APInt &val,
                                           const SourceLoc &loc,
                                           std::vector<std::string> reqs = {}) {
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Const;
  e->width = width;
  e->loc = loc;
  e->reqIds = std::move(reqs);
  llvm::APInt trunc = val.sextOrTrunc(width);
  llvm::SmallString<64> hex;
  trunc.toString(hex, 16, /*Signed=*/false);
  e->hexVal = std::string(hex);
  e->zMaskHex = "0";
  e->hasZ = false;
  e->xMaskHex = "0";
  e->hasX = false;
  return e;
}

static std::shared_ptr<CoreExpr> makeXConst(unsigned width,
                                            const SourceLoc &loc,
                                            std::vector<std::string> reqs = {}) {
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Const;
  e->width = width;
  e->loc = loc;
  e->reqIds = std::move(reqs);
  e->hexVal = "0";
  e->zMaskHex = "0";
  e->hasZ = false;
  llvm::APInt allOnes = llvm::APInt::getAllOnes(width);
  llvm::SmallString<64> xh;
  allOnes.toString(xh, 16, /*Signed=*/false);
  e->xMaskHex = std::string(xh);
  e->hasX = true;
  return e;
}

static std::shared_ptr<CoreExpr> makeZConst(unsigned width,
                                            const SourceLoc &loc,
                                            std::vector<std::string> reqs = {}) {
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Const;
  e->width = width;
  e->loc = loc;
  e->reqIds = std::move(reqs);
  e->hexVal = "0";
  llvm::APInt allOnes = llvm::APInt::getAllOnes(width);
  llvm::SmallString<64> zh;
  allOnes.toString(zh, 16, /*Signed=*/false);
  e->zMaskHex = std::string(zh);
  e->hasZ = true;
  e->xMaskHex = "0";
  e->hasX = false;
  return e;
}

static std::shared_ptr<CoreExpr> makeBitsConst(unsigned width,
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

static std::shared_ptr<CoreExpr> makeResize(std::shared_ptr<CoreExpr> arg,
                                            unsigned targetW, bool isSigned,
                                            const SourceLoc &loc,
                                            std::vector<std::string> reqs = {}) {
  if (arg->width == targetW)
    return arg;
  auto e = std::make_shared<CoreExpr>();
  e->kind = CoreExpr::Kind::Resize;
  e->width = targetW;
  e->isSigned = isSigned;
  e->loc = loc;
  e->reqIds = std::move(reqs);
  if (targetW > arg->width) {
    e->reqIds.push_back(isSigned ? "NSX-2.4-016" : "NSX-2.2-014");
    if (!isSigned)
      e->reqIds.push_back("NSX-2.4-014");
  } else {
    e->reqIds.push_back("NSX-2.2-017");
    e->reqIds.push_back(isSigned ? "NSX-2.4-017" : "NSX-2.4-015");
  }
  e->args.push_back(std::move(arg));
  return e;
}

static std::shared_ptr<CoreExpr> toBool1(std::shared_ptr<CoreExpr> arg,
                                         const SourceLoc &loc) {
  if (arg->width == 1)
    return arg;
  auto cmp = std::make_shared<CoreExpr>();
  cmp->kind = CoreExpr::Kind::Cmp;
  cmp->width = 1;
  cmp->opAttr = "ne";
  cmp->loc = loc;
  cmp->args.push_back(arg);
  cmp->args.push_back(makeConst(arg->width, llvm::APInt(256, 0), loc));
  return cmp;
}

static void decodeNamedBitsDigits(unsigned rawWidth, int radix,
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

class ModuleElaborator {
public:
  ModuleElaborator(
      const DeclareAST &decl, const ModuleAST &mod, const CompileConfig &config,
      DiagnosticEngine &diag, std::vector<std::string> &reqIds,
      const std::unordered_map<std::string, StructLayout> &structDefs,
      const std::unordered_map<std::string, const DeclareAST *> &availDeclares,
      const std::unordered_map<std::string, const ModuleAST *> &allModules,
      const std::unordered_map<const ModuleAST *, ModuleLexicalEnv> &moduleEnvs)
      : decl_(decl), mod_(mod), config_(config), diag_(diag), reqIds_(reqIds),
        structDefs_(structDefs), availDeclares_(availDeclares),
        allModules_(allModules), moduleEnvs_(moduleEnvs) {}

  CoreModule run() {
    CoreModule out;
    out.name = mod_.name;
    out.isInterface = decl_.isInterface;
    out.isSimulation = decl_.isSimulation;
    out.config = config_;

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
        if (pr.hasDefault)
          topScope.paramStrs[pr.name] = pr.defaultStr;
        else
          topScope.paramStrs[pr.name] = std::nullopt;
      } else {
        if (pr.hasDefault && pr.defaultIntExpr) {
          if (auto pv = evalPureIntExpr(pr.defaultIntExpr.get(), &topScope.paramInts)) {
            if (pv->getSignificantBits() <= 64)
              topScope.paramInts[pr.name] = static_cast<int32_t>(pv->getSExtValue());
            else
              topScope.paramInts[pr.name] = std::nullopt;
          } else {
            topScope.paramInts[pr.name] = std::nullopt;
          }
        } else {
          topScope.paramInts[pr.name] = std::nullopt;
        }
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
      for (const auto &s : p.signals) {
        if (s.name == "<invalid>")
          continue;
        if (!decl_.isInterface &&
            (s.name == config_.clockName || s.name == config_.resetName)) {
          // @req NSX-1.2-016
          // @req NSX-A.2-005
          addReq("NSX-A.2-005");
          diag_.error("E4020", "sema", s.loc,
                      "cannot declare implicit signal '" + s.name +
                          "' in non-interface module");
          continue;
        }
        int64_t sigW = 1;
        if (s.hasExplicitWidth) {
          // @req NSX-A.2-017
          if (s.widthExpr) {
            auto ev = evalConstIntExpr(s.widthExpr.get(), 0);
            if (!ev) {
              diag_.error("E4010", "sema", s.widthLoc,
                          "signal width must be an elaboration-time integer");
              continue;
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
            continue;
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
          continue;
        }
        SymbolEntry entry;
        CorePort::Dir cdir = CorePort::Dir::Input;
        if (p.dir == PortDeclAST::Dir::Input) {
          entry.kind = SymbolEntry::Kind::Input;
          cdir = CorePort::Dir::Input;
        } else if (p.dir == PortDeclAST::Dir::Output) {
          entry.kind = SymbolEntry::Kind::Output;
          cdir = CorePort::Dir::Output;
        } else {
          entry.kind = SymbolEntry::Kind::Inout;
          cdir = CorePort::Dir::Inout;
          entry.resolvedWire = s.name + "__resolved";
        }
        entry.width = static_cast<unsigned>(sigW);
        entry.portGroupIdx = pIdx;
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
        if (cdir == CorePort::Dir::Output)
          outputNames_.push_back(cp.name);
        else if (cdir == CorePort::Dir::Inout) {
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
    }

    // 1.5 Register control ports from top declare (func_in / func_out)
    registerControlPorts(decl_, 0, "", /*isChild=*/false, &out.ports);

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
    } else {
      // @req NSX-1.2-019
      // @req NSX-1.2-020
      // @req NSX-1.2-021
      // @req NSX-6.1-004
      addReq("NSX-1.2-019");
      addReq("NSX-1.2-020");
      addReq("NSX-1.2-021");
      addReq("NSX-6.1-004");
      scopes_[0].clockSignal = syms_.count(config_.clockName) ? config_.clockName : "";
      scopes_[0].resetSignal = syms_.count(config_.resetName) ? config_.resetName : "";
      scopes_[0].hasReset = syms_.count(config_.resetName) > 0;
    }

    // 2 & 3. Elaborate top module declarations and statements
    activeModules_.insert(mod_.name);
    elaborateModuleBody(mod_, /*scopeId=*/0, /*reportParseDeclOrder=*/true);
    activeModules_.erase(mod_.name);

    finalizeControlHardware();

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

    if (diag_.hasError)
      return out;

    // Precompute CoreIR drives for FuncOut / FuncSelf / child FuncIn control ports
    std::unordered_map<std::string, std::vector<CoreGuardedValue>> funcDrives;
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
      gv.guard = makeConst(1, llvm::APInt(256, 1), sym.loc);
      const auto &invs = funcInvocations_[fnName];
      if (invs.empty()) {
        // @req NSX-1.3-010
        // @req NSX-4.1-001
        addReqOnce("NSX-1.3-010");
        addReqOnce("NSX-4.1-001");
        gv.value = makeConst(1, llvm::APInt(256, 0), sym.loc,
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

    // Combinational cycle check + topological sort for wires
    std::vector<std::string> topoWires;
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

    if (diag_.hasError)
      return out;

    // 5. Lower topologically ordered wires (excluding external instance outputs,
    // which are driven by CoreExternInstance)
    for (const auto &wName : topoWires) {
      const auto &sym = syms_.at(wName);
      if (sym.isExtOutput)
        continue;
      CoreWire cw;
      cw.name = wName;
      cw.width = sym.width;
      cw.loc = sym.loc;
      cw.reqIds = {"NSX-3.1-005"};
      if (sym.isInoutWire) {
        // Build resolved inout wire expression
        std::string rawIoName =
            (wName.size() > 10 &&
             wName.compare(wName.size() - 10, 10, "__resolved") == 0)
                ? wName.substr(0, wName.size() - 10)
                : wName;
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
          resNode->args.push_back(buildInoutDriverExpr(ws, sym.width));
        }
        CoreGuardedValue gv;
        gv.loc = sym.loc;
        gv.guard = makeConst(1, llvm::APInt(256, 1), sym.loc);
        gv.value = std::move(resNode);
        cw.drives.push_back(std::move(gv));
      } else if (funcDrives.count(wName)) {
        cw.drives = funcDrives.at(wName);
      } else {
        // @req NSX-1.4-003
        // @req NSX-3.1-007
        if (combWrites_[wName].empty()) {
          addReqOnce("NSX-1.4-003");
          addReqOnce("NSX-3.1-007");
        }
        for (const auto &ws : combWrites_[wName]) {
          cw.drives.push_back(buildGuardedValue(ws, sym.width));
        }
      }
      out.wires.push_back(std::move(cw));
    }

    size_t emittedRegIdx = 0;
    auto flushRegsToCore = [&]() {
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
        cr.displayName = sym.displayName;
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
    };
    flushRegsToCore();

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
          std::max(1U, llvm::Log2_32_Ceil(std::max(2U, sym.memDepth)));
      CoreMem cm;
      cm.name = mName;
      cm.depth = sym.memDepth;
      cm.width = sym.width;
      cm.hasInit = sym.regHasInit;
      cm.clockSignal = sym.clockSignal;
      cm.resetSignal = sym.resetSignal;
      cm.hasReset = sym.hasReset;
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
        if (mw.preLoweredAddr) {
          cmw.addr = mw.preLoweredAddr;
        } else {
          auto ai = getCachedInfo(mw.addr, mw.addrScopeId);
          if (ai.kind == ExprEvalInfo::Kind::UnsizedInt) {
            if (ai.intVal.isNegative()) {
              cmw.addr = makeXConst(std::max(minAddrW + 1, 2U), mw.addr->loc);
            } else {
              unsigned aw =
                  std::max(minAddrW, std::max(1U, ai.intVal.getActiveBits()));
              cmw.addr = lowerExpr(mw.addr, mw.addrScopeId, aw);
            }
          } else {
            cmw.addr = lowerExpr(mw.addr, mw.addrScopeId, ai.w.s);
          }
        }
        cmw.data = mw.preLoweredRhs ? mw.preLoweredRhs
                                    : lowerExpr(mw.rhs, mw.rhsScopeId, sym.width);
        cm.writes.push_back(std::move(cmw));
      }
      out.memories.push_back(std::move(cm));
    }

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
        gv.guard = makeConst(1, llvm::APInt(256, 1), sym.loc);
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
        gv.guard = makeConst(1, llvm::APInt(256, 1), ws.loc);
        gv.value = buildInoutDriverExpr(ws, sym.width);
        cio.drives.push_back(std::move(gv));
      }
      out.inouts.push_back(std::move(cio));
    }

    for (auto &ext : externInstances_) {
      for (const auto &ep : ext.ports) {
        if (ep.dir == CorePort::Dir::Input) {
          std::string fq = ext.instName + "__" + ep.name;
          std::vector<CoreGuardedValue> drvs;
          for (const auto &ws : combWrites_[fq])
            drvs.push_back(buildGuardedValue(ws, ep.width));
          ext.inputDrives.push_back({ep.name, std::move(drvs)});
        } else if (ep.dir == CorePort::Dir::Output) {
          ext.outputWires.push_back({ep.name, ext.instName + "__" + ep.name});
        }
      }
      out.externalInstances.push_back(std::move(ext));
    }

    if (config_.target == CompileTarget::Sim) {
      for (const auto &rst : simTasks_) {
        CoreSimTask cst;
        cst.kind = rst.kind;
        cst.hasFormat = rst.hasFormat;
        cst.formatStr = rst.formatStr;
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
    } else if (!simTasks_.empty()) {
      // @req NSX-6.3-003
      addReq("NSX-6.3-003");
    }

    flushRegsToCore();
    remapOutputShadowInModule(out);

    out.requirements = reqIds_;
    std::sort(out.requirements.begin(), out.requirements.end());
    out.requirements.erase(
        std::unique(out.requirements.begin(), out.requirements.end()),
        out.requirements.end());
    return out;
  }

private:
  const DeclareAST &decl_;
  const ModuleAST &mod_;
  const CompileConfig &config_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
  const std::unordered_map<std::string, StructLayout> &structDefs_;
  const std::unordered_map<std::string, const DeclareAST *> &availDeclares_;
  const std::unordered_map<std::string, const ModuleAST *> &allModules_;
  const std::unordered_map<const ModuleAST *, ModuleLexicalEnv> &moduleEnvs_;
  ModuleLexicalEnv emptyEnv_;

  const ModuleLexicalEnv &envFor(const ModuleAST *m) const {
    if (m) {
      auto it = moduleEnvs_.find(m);
      if (it != moduleEnvs_.end())
        return it->second;
    }
    auto selfIt = moduleEnvs_.find(&mod_);
    if (selfIt != moduleEnvs_.end())
      return selfIt->second;
    return emptyEnv_;
  }

  std::vector<ScopeInfo> scopes_;
  std::unordered_map<std::string, SymbolEntry> syms_;
  std::vector<std::string> wireOrder_;
  std::vector<std::string> regOrder_;
  std::vector<std::string> memOrder_;
  std::vector<std::string> controlPortOrder_;
  std::vector<std::string> outputNames_;
  std::vector<std::string> topInoutNames_;
  std::vector<CoreExternInstance> externInstances_;
  std::set<std::string> referencedOutputs_;
  std::unordered_map<std::string, std::string> outputShadow_;
  std::set<std::string> activeModules_;

  std::map<std::string, std::vector<RawGuardedStmt>> combWrites_;
  std::map<std::string, std::vector<RawGuardedStmt>> inoutDrives_;
  std::map<std::string, std::vector<RawGuardedStmt>> regWrites_;
  std::map<std::string, std::vector<RawMemWrite>> memWrites_;
  std::map<std::string, std::vector<RawFuncInvoke>> funcInvocations_;
  std::vector<RawSimTask> simTasks_;
  std::map<std::string, std::set<std::string>> combDeps_;
  uint64_t elabEpoch_ = 0;
  unsigned currentCondDepth_ = 0;
  bool forbidStmtInteger_ = false;
  bool inSimInit_ = false;
  std::string simTimeRegFq_;
  std::string simRandomRegFq_;
  std::map<std::tuple<unsigned, uint64_t, const ExprAST *>, ExprEvalInfo> exprCache_;
  std::string currentFuncFq_;
  std::string currentProcFq_;
  bool inProcCond_ = false;
  int inSeqDepth_ = 0;
  bool inNonFuncState_ = false;
  unsigned nextStmtId_ = 1;
  unsigned nextCtrlUid_ = 1;
  std::set<unsigned> mutexStmtIds_;

  enum class FsmOwner { Module, Func, Proc, ParBlock };
  struct FsmTransition {
    std::vector<CondTerm> conds;
    GuardPathKey pathKey;
    bool dead = false;
    unsigned targetIdx = 0;
    SourceLoc loc;
  };
  struct FsmInfo {
    unsigned id = 0;
    unsigned scopeId = 0;
    FsmOwner owner = FsmOwner::Module;
    unsigned dispatchSid = 0;
    std::vector<std::string> stateNames;
    std::unordered_map<std::string, unsigned> stateIndex;
    std::set<std::string> definedStates;
    bool hasFirstState = false;
    std::string firstStateName;
    SourceLoc firstStateLoc;
    unsigned initIdx = 0;
    unsigned width = 1;
    std::string regName;
    SourceLoc loc;
    bool finalizedInit = false;
    std::vector<FsmTransition> transitions;
  };
  struct ProcRuntimeInfo {
    std::string fq;
    unsigned scopeId = 0;
    SourceLoc loc;
    std::string activeRegFq;
    std::string startWireFq;
    std::string finishWireFq;
    std::vector<RawFuncInvoke> startReqs;
    std::vector<RawFuncInvoke> finishReqs;
  };
  struct SeqStepFFInfo {
    std::string ffRegFq;
    std::string ownerProcFq;
    bool isEntryStep = false;
    std::vector<std::shared_ptr<CoreExpr>> nextExprs;
    SourceLoc loc;
  };
  struct ProcWaitFFInfo {
    std::string ffRegFq;
    std::string calleeProcFq;
    std::shared_ptr<CoreExpr> enterExpr;
    SourceLoc loc;
  };
  struct SeqScopeCtx {
    unsigned scopeId = 0;
    std::string ownerProcFq;
    bool isProcOwned = false;
    std::vector<std::string> declaredLabels;
    std::unordered_map<std::string, SourceLoc> labelDeclLocs;
    std::unordered_map<std::string, std::string> labelStepWire;
    std::unordered_map<std::string, std::vector<std::shared_ptr<CoreExpr>>> labelIncoming;
    std::set<std::string> definedLabels;
    std::string currentStepBaseWireFq;
    std::vector<std::shared_ptr<CoreExpr>> currentStepExitGotos;
    bool currentStepUncondGoto = false;
    bool currentStepHasProcWait = false;
    std::shared_ptr<CoreExpr> currentStepProcWaitGuard;
    std::string currentStepProcCalleeFq;
    bool isSimInit = false;
  };

  std::vector<FsmInfo> fsms_;
  std::map<unsigned, int> scopeRegionFsm_; // scopeId -> module-level fsmId
  int currentFsmId_ = -1;
  FsmOwner currentRegionOwner_ = FsmOwner::Module;
  std::map<std::string, ProcRuntimeInfo> procs_;
  std::vector<std::string> procOrder_;
  std::vector<SeqStepFFInfo> seqStepFFs_;
  std::vector<ProcWaitFFInfo> procWaitFFs_;
  SeqScopeCtx *activeSeqCtx_ = nullptr;
  std::unordered_set<std::string> seenReqs_;

  void addReq(const char *id) { reqIds_.push_back(id); }
  void addReqOnce(const char *id) {
    if (seenReqs_.insert(id).second)
      reqIds_.push_back(id);
  }

  std::string qualify(unsigned scopeId, const std::string &nm) const {
    return scopes_[scopeId].prefix + nm;
  }

  std::string resolveIdentReadFq(unsigned scopeId,
                                 const std::string &nm) const {
    std::string fq = qualify(scopeId, nm);
    if (!syms_.count(fq) && scopeId < scopes_.size() &&
        scopes_[scopeId].decl && !scopes_[scopeId].decl->isInterface) {
      if (nm == config_.clockName && !scopes_[scopeId].clockSignal.empty())
        return scopes_[scopeId].clockSignal;
      if (nm == config_.resetName && !scopes_[scopeId].resetSignal.empty())
        return scopes_[scopeId].resetSignal;
    }
    return fq;
  }

  std::string displayNameFor(const std::string &fq) const {
    auto it = syms_.find(fq);
    if (it != syms_.end() && !it->second.displayName.empty())
      return it->second.displayName;
    return fq;
  }

  std::optional<int64_t> evalConstIntExpr(const ExprAST *e, unsigned scopeId,
                                          bool allowStmtInteger = true) {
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

  ExprEvalInfo getCachedInfo(const ExprAST *e, unsigned scopeId) {
    auto it = exprCache_.find({scopeId, elabEpoch_, e});
    if (it != exprCache_.end())
      return it->second;
    return analyzeExpr(e, /*inConcat=*/false, scopeId);
  }

  void remapCoreExpr(const std::shared_ptr<CoreExpr> &e) {
    if (!e)
      return;
    if (e->kind == CoreExpr::Kind::Wire && outputShadow_.count(e->name))
      e->name = outputShadow_.at(e->name);
    for (const auto &a : e->args)
      remapCoreExpr(a);
  }

  void remapOutputShadowInModule(CoreModule &out) {
    if (outputShadow_.empty())
      return;
    for (auto &w : out.wires)
      for (auto &d : w.drives) {
        remapCoreExpr(d.guard);
        remapCoreExpr(d.value);
      }
    for (auto &r : out.registers)
      for (auto &w : r.writes) {
        remapCoreExpr(w.guard);
        remapCoreExpr(w.value);
      }
    for (auto &m : out.memories)
      for (auto &w : m.writes) {
        remapCoreExpr(w.guard);
        remapCoreExpr(w.addr);
        remapCoreExpr(w.data);
      }
    for (auto &o : out.outputs)
      for (auto &d : o.drives) {
        remapCoreExpr(d.guard);
        remapCoreExpr(d.value);
      }
    for (auto &io : out.inouts)
      for (auto &d : io.drives) {
        remapCoreExpr(d.guard);
        remapCoreExpr(d.value);
      }
    for (auto &ei : out.externalInstances)
      for (auto &idrv : ei.inputDrives)
        for (auto &d : idrv.second) {
          remapCoreExpr(d.guard);
          remapCoreExpr(d.value);
        }
    for (auto &st : out.simTasks) {
      remapCoreExpr(st.guard);
      for (auto &a : st.args)
        remapCoreExpr(a);
    }
  }

  std::optional<bool> evalConstCondTruth(const ExprAST *e, unsigned scopeId,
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

  void registerControlPorts(const DeclareAST &decl, unsigned scopeId,
                            const std::string &prefix, bool isChild,
                            std::vector<CorePort> *topOutPorts) {
    for (const auto &cp : decl.controlPorts) {
      if (cp.name == "<invalid>")
        continue;
      std::string cpFq = prefix + cp.name;
      if (!decl.isInterface && !isChild &&
          (cp.name == config_.clockName || cp.name == config_.resetName)) {
        addReq("NSX-A.2-005");
        diag_.error("E4020", "sema", cp.loc,
                    "cannot declare implicit signal '" + cp.name + "'");
        continue;
      }
      if (syms_.count(cpFq)) {
        // @req NSX-1.2-013
        addReq("NSX-1.2-013");
        diag_.error("E4020", "sema", cp.loc,
                    "duplicate declaration of control port '" + cp.name + "'");
        continue;
      }
      bool isIn = (cp.kind == ControlPortDeclAST::Kind::FuncIn);
      // @req NSX-1.3-005
      // @req NSX-1.3-013
      // @req NSX-1.3-016
      addReq(isIn ? "NSX-1.3-013" : "NSX-1.3-016");
      addReq("NSX-1.3-005");
      std::vector<std::string> paramFqs;
      for (size_t k = 0; k < cp.paramNames.size(); ++k) {
        const auto &pn = cp.paramNames[k];
        const auto &ploc = (k < cp.paramLocs.size()) ? cp.paramLocs[k] : cp.loc;
        if (pn == "<invalid>")
          continue;
        std::string pnFq = prefix + pn;
        auto it = syms_.find(pnFq);
        if (it == syms_.end()) {
          if (!isChild)
            diag_.error("E4021", "sema", ploc,
                        "undeclared parameter signal '" + pn +
                            "' in control port '" + cp.name + "'");
        } else {
          auto pk = it->second.kind;
          bool okIn = (pk == SymbolEntry::Kind::Input ||
                       pk == SymbolEntry::Kind::Inout ||
                       (isChild && (it->second.isInoutWire ||
                                    it->second.role == "child_input")));
          bool okOut = (pk == SymbolEntry::Kind::Output ||
                        pk == SymbolEntry::Kind::Inout ||
                        (isChild && (it->second.isInoutWire ||
                                     it->second.role == "child_output")));
          if (isIn && !okIn) {
            if (!isChild)
              diag_.error("E4012", "sema", ploc,
                          "'func_in' parameter '" + pn +
                              "' must be an 'input' or 'inout' port");
          } else if (!isIn && !okOut) {
            if (!isChild)
              diag_.error("E4012", "sema", ploc,
                          "'func_out' parameter '" + pn +
                              "' must be an 'output' or 'inout' port");
          }
          if (pk == SymbolEntry::Kind::Inout || it->second.isInoutWire)
            // @req NSX-1.3-024
            // @req NSX-1.3-025
            addReq(isIn ? "NSX-1.3-024" : "NSX-1.3-025");
        }
        paramFqs.push_back(pnFq);
      }

      std::string retFq;
      if (!cp.returnName.empty() && cp.returnName != "<invalid>") {
        // @req NSX-1.3-006
        // @req NSX-1.3-007
        // @req NSX-1.3-014
        // @req NSX-1.3-017
        addReq("NSX-1.3-006");
        addReq("NSX-1.3-007");
        retFq = prefix + cp.returnName;
        auto it = syms_.find(retFq);
        if (it == syms_.end()) {
          if (!isChild)
            diag_.error("E4021", "sema", cp.returnLoc,
                        "undeclared return port '" + cp.returnName + "'");
        } else if (!isChild && it->second.portGroupIdx >= cp.portsCountBefore) {
          diag_.error("E4021", "sema", cp.returnLoc,
                      "return port '" + cp.returnName +
                          "' must be declared before control port '" + cp.name +
                          "'");
        } else {
          auto rk = it->second.kind;
          bool okRetIn = (rk == SymbolEntry::Kind::Output ||
                          rk == SymbolEntry::Kind::Inout ||
                          (isChild && (it->second.isInoutWire ||
                                       it->second.role == "child_output")));
          bool okRetOut = (rk == SymbolEntry::Kind::Input ||
                           rk == SymbolEntry::Kind::Inout ||
                           (isChild && (it->second.isInoutWire ||
                                        it->second.role == "child_input")));
          if (isIn && !okRetIn) {
            addReq("NSX-1.3-014");
            if (!isChild)
              diag_.error("E4012", "sema", cp.returnLoc,
                          "'func_in' return port '" + cp.returnName +
                              "' must be an 'output' or 'inout' port");
          } else if (!isIn && !okRetOut) {
            addReq("NSX-1.3-017");
            if (!isChild)
              diag_.error("E4012", "sema", cp.returnLoc,
                          "'func_out' return port '" + cp.returnName +
                              "' must be an 'input' or 'inout' port");
          }
          if (rk == SymbolEntry::Kind::Inout || it->second.isInoutWire)
            addReq(isIn ? "NSX-1.3-024" : "NSX-1.3-025");
        }
      }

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
  }

  std::string allocCtrlWire(const std::string &display, const SourceLoc &loc,
                            unsigned scopeId, unsigned width = 1) {
    std::string fq = "__nsx_ctl_" + std::to_string(nextCtrlUid_++) + "_w";
    SymbolEntry se;
    se.kind = SymbolEntry::Kind::Wire;
    se.width = width;
    se.loc = loc;
    se.displayName = display;
    se.declScopeId = scopeId;
    syms_[fq] = std::move(se);
    wireOrder_.push_back(fq);
    return fq;
  }

  std::string allocCtrlReg(const std::string &display, const SourceLoc &loc,
                           unsigned scopeId, unsigned width = 1,
                           const std::string &initHex = "0",
                           bool hasInit = true, bool forceNoReset = false) {
    std::string fq = "__nsx_ctl_" + std::to_string(nextCtrlUid_++) + "_r";
    SymbolEntry se;
    se.kind = SymbolEntry::Kind::Reg;
    se.width = width;
    se.loc = loc;
    se.displayName = display;
    se.declScopeId = scopeId;
    se.clockSignal = scopes_[scopeId].clockSignal;
    se.resetSignal = scopes_[scopeId].resetSignal;
    se.hasReset = forceNoReset ? false : scopes_[scopeId].hasReset;
    se.regHasInit = forceNoReset ? false : hasInit;
    se.powerOnZero = forceNoReset;
    se.initHex = initHex;
    se.initZMaskHex = "0";
    se.initHasZ = false;
    syms_[fq] = std::move(se);
    regOrder_.push_back(fq);
    return fq;
  }

  std::shared_ptr<CoreExpr> makeWireRef(const std::string &fq, const SourceLoc &loc,
                                        unsigned width = 1) {
    auto e = std::make_shared<CoreExpr>();
    e->kind = CoreExpr::Kind::Wire;
    e->width = width;
    e->name = fq;
    e->loc = loc;
    return e;
  }

  std::shared_ptr<CoreExpr> makeRegRef(const std::string &fq, const SourceLoc &loc,
                                       unsigned width = 1) {
    auto e = std::make_shared<CoreExpr>();
    e->kind = CoreExpr::Kind::Reg;
    e->width = width;
    e->name = fq;
    e->loc = loc;
    return e;
  }

  std::shared_ptr<CoreExpr> makeLogicNot(std::shared_ptr<CoreExpr> a,
                                         const SourceLoc &loc) {
    auto n = std::make_shared<CoreExpr>();
    n->kind = CoreExpr::Kind::Not;
    n->width = 1;
    n->loc = loc;
    n->args.push_back(std::move(a));
    return n;
  }

  std::shared_ptr<CoreExpr> makeLogicAnd(std::shared_ptr<CoreExpr> a,
                                         std::shared_ptr<CoreExpr> b,
                                         const SourceLoc &loc) {
    if (!a) return b;
    if (!b) return a;
    auto n = std::make_shared<CoreExpr>();
    n->kind = CoreExpr::Kind::And;
    n->width = 1;
    n->loc = loc;
    n->args = {std::move(a), std::move(b)};
    return n;
  }

  std::shared_ptr<CoreExpr> makeLogicOr(std::shared_ptr<CoreExpr> a,
                                        std::shared_ptr<CoreExpr> b,
                                        const SourceLoc &loc) {
    if (!a) return b;
    if (!b) return a;
    auto n = std::make_shared<CoreExpr>();
    n->kind = CoreExpr::Kind::Or;
    n->width = 1;
    n->loc = loc;
    n->args = {std::move(a), std::move(b)};
    return n;
  }

  std::shared_ptr<CoreExpr> makeOrList(const std::vector<std::shared_ptr<CoreExpr>> &xs,
                                       const SourceLoc &loc) {
    if (xs.empty())
      return makeConst(1, llvm::APInt(256, 0), loc);
    std::shared_ptr<CoreExpr> acc = xs[0];
    for (size_t i = 1; i < xs.size(); ++i)
      acc = makeLogicOr(acc, xs[i], loc);
    return acc;
  }

  std::shared_ptr<CoreExpr> cloneWithRegIncDecSubst(const std::shared_ptr<CoreExpr> &e,
                                                    const std::string &regFq,
                                                    int delta, unsigned regW) {
    if (!e)
      return nullptr;
    if (e->kind == CoreExpr::Kind::Reg && e->name == regFq) {
      auto op = std::make_shared<CoreExpr>();
      op->kind = (delta > 0) ? CoreExpr::Kind::Add : CoreExpr::Kind::Sub;
      op->width = regW;
      op->loc = e->loc;
      op->args = {e, makeConst(regW, llvm::APInt(256, 1), e->loc)};
      return op;
    }
    auto copy = std::make_shared<CoreExpr>(*e);
    copy->args.clear();
    for (const auto &a : e->args)
      copy->args.push_back(cloneWithRegIncDecSubst(a, regFq, delta, regW));
    return copy;
  }

  void collectCoreExprDeps(const CoreExpr *e, std::set<std::string> &deps) {
    if (!e)
      return;
    if (e->kind == CoreExpr::Kind::Wire && !e->name.empty()) {
      deps.insert(e->name);
      return;
    }
    for (const auto &a : e->args)
      collectCoreExprDeps(a.get(), deps);
  }

  bool arePathKeysMutex(const GuardPathKey &a, const GuardPathKey &b) const {
    size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
      if (a[i].first == b[i].first && a[i].second != b[i].second &&
          mutexStmtIds_.count(a[i].first))
        return true;
    }
    return false;
  }

  int ensureRegionFsm(int existingFsmId, unsigned scopeId, FsmOwner owner,
                      const SourceLoc &loc) {
    if (existingFsmId >= 0)
      return existingFsmId;
    FsmInfo fsm;
    fsm.id = static_cast<unsigned>(fsms_.size());
    fsm.scopeId = scopeId;
    fsm.owner = owner;
    fsm.dispatchSid = nextStmtId_++;
    mutexStmtIds_.insert(fsm.dispatchSid);
    fsm.loc = loc;
    fsms_.push_back(std::move(fsm));
    return static_cast<int>(fsms_.size() - 1);
  }

  void finalizeFsmInit(FsmInfo &fsm) {
    if (fsm.finalizedInit)
      return;
    fsm.finalizedInit = true;
    unsigned n = static_cast<unsigned>(fsm.stateNames.size());
    fsm.width = (n <= 2) ? 1U : llvm::Log2_32_Ceil(n);
    if (fsm.hasFirstState) {
      auto it = fsm.stateIndex.find(fsm.firstStateName);
      if (it == fsm.stateIndex.end()) {
        addReq("NSX-4.3-004");
        diag_.error("E4021", "sema", fsm.firstStateLoc,
                    "unknown initial state '" + fsm.firstStateName + "'");
        fsm.initIdx = 0;
      } else {
        fsm.initIdx = it->second;
      }
    } else {
      fsm.initIdx = 0;
    }
    llvm::APInt iv(fsm.width, fsm.initIdx);
    llvm::SmallString<32> hx;
    iv.toString(hx, 16, false);
    fsm.regName = allocCtrlReg("__fsm_" + std::to_string(fsm.id), fsm.loc,
                               fsm.scopeId, fsm.width, std::string(hx), true);
    syms_[fsm.regName].isFsmState = true;
  }

  void addDirectCombWrite(const std::string &wireFq,
                          std::shared_ptr<CoreExpr> valExpr,
                          const SourceLoc &loc) {
    RawGuardedStmt gs;
    gs.loc = loc;
    gs.preLoweredRhs = std::move(valExpr);
    addCombOrInoutWrite(wireFq, std::move(gs));
  }

  void addUncondCtrlRegWrite(const std::string &regFq,
                             std::shared_ptr<CoreExpr> valExpr,
                             const SourceLoc &loc) {
    RawGuardedStmt gs;
    gs.loc = loc;
    gs.preLoweredRhs = std::move(valExpr);
    combDeps_.try_emplace(regFq);
    regWrites_[regFq].push_back(std::move(gs));
  }

  void finalizeControlHardware() {
    // 1. Finalize procedures (starting/finishing wires and active FF)
    // Compliance scenarios: procedure calls, invoke/finish handoff & priority (068-086)
    // @req NSX-6.4-068
    // @req NSX-6.4-069
    // @req NSX-6.4-070
    // @req NSX-6.4-071
    // @req NSX-6.4-072
    // Procedure sequential & resume behavior
    // @req NSX-6.4-073
    // @req NSX-6.4-074
    // @req NSX-6.4-075
    // @req NSX-6.4-076
    // @req NSX-6.4-077
    // Procedure finish & restart semantics
    // @req NSX-6.4-078
    // @req NSX-6.4-079
    // @req NSX-6.4-080
    // @req NSX-6.4-081
    // @req NSX-6.4-082
    // State machines inside procs & funcs
    // @req NSX-6.4-083
    // @req NSX-6.4-084
    // @req NSX-6.4-085
    // @req NSX-6.4-086
    for (const auto &pFq : procOrder_) {
      // @req NSX-4.2-008
      addReqOnce("NSX-4.2-008");
      if (scopes_[procs_.at(pFq).scopeId].hasReset) {
        // @req NSX-6.1-015
        addReqOnce("NSX-6.1-015");
      }
      auto &pr = procs_.at(pFq);
      std::vector<std::shared_ptr<CoreExpr>> sConds;
      for (const auto &r : pr.startReqs)
        sConds.push_back(buildGuardExpr(r.conds, r.loc));
      addDirectCombWrite(pr.startWireFq, makeOrList(sConds, pr.loc), pr.loc);
      if (!pr.startReqs.empty()) {
        // @req NSX-4.2-012
        // @req NSX-4.2-013
        addReqOnce("NSX-4.2-012");
        addReqOnce("NSX-4.2-013");
        if (!pr.finishReqs.empty()) {
          // @req NSX-4.2-026
          // @req NSX-4.2-027
          // @req NSX-4.2-031
          addReqOnce("NSX-4.2-026");
          addReqOnce("NSX-4.2-027");
          addReqOnce("NSX-4.2-031");
        }
      }

      std::vector<std::shared_ptr<CoreExpr>> fConds;
      for (const auto &r : pr.finishReqs)
        fConds.push_back(buildGuardExpr(r.conds, r.loc));
      addDirectCombWrite(pr.finishWireFq, makeOrList(fConds, pr.loc), pr.loc);

      auto startW = makeWireRef(pr.startWireFq, pr.loc, 1);
      auto finW = makeWireRef(pr.finishWireFq, pr.loc, 1);
      auto actR = makeRegRef(pr.activeRegFq, pr.loc, 1);
      auto one = makeConst(1, llvm::APInt(256, 1), pr.loc);
      auto zero = makeConst(1, llvm::APInt(256, 0), pr.loc);

      auto muxFin = std::make_shared<CoreExpr>();
      muxFin->kind = CoreExpr::Kind::Mux;
      muxFin->width = 1;
      muxFin->loc = pr.loc;
      muxFin->args = {finW, zero, actR};

      // @req NSX-4.2-018
      // @req NSX-4.2-029
      // Start overrides simultaneous finish when re-invoked
      auto muxStart = std::make_shared<CoreExpr>();
      muxStart->kind = CoreExpr::Kind::Mux;
      muxStart->width = 1;
      muxStart->loc = pr.loc;
      muxStart->args = {startW, one, muxFin};

      addUncondCtrlRegWrite(pr.activeRegFq, std::move(muxStart), pr.loc);
    }

    // 2. Finalize proc-wait FFs inside func seq
    // @req NSX-4.2-020
    // @req NSX-4.2-021
    for (const auto &pw : procWaitFFs_) {
      const auto &pr = procs_.at(pw.calleeProcFq);
      auto curR = makeRegRef(pw.ffRegFq, pw.loc, 1);
      auto notFin = makeLogicNot(makeWireRef(pr.finishWireFq, pw.loc, 1), pw.loc);
      auto holdWait = makeLogicAnd(curR, notFin, pw.loc);
      addUncondCtrlRegWrite(pw.ffRegFq, makeLogicOr(pw.enterExpr, holdWait, pw.loc),
                            pw.loc);
    }

    // 3. Finalize seq step FFs (including proc seq restart & finish override)
    if (!seqStepFFs_.empty()) {
      // @req NSX-3.3-001
      // @req NSX-3.3-002
      // @req NSX-3.3-005
      addReqOnce("NSX-3.3-001");
      addReqOnce("NSX-3.3-002");
      addReqOnce("NSX-3.3-005");
    }
    for (const auto &sf : seqStepFFs_) {
      auto normNext = makeOrList(sf.nextExprs, sf.loc);
      if (sf.ownerProcFq.empty()) {
        addUncondCtrlRegWrite(sf.ffRegFq, std::move(normNext), sf.loc);
      } else {
        // @req NSX-4.2-010
        // @req NSX-4.2-011
        // @req NSX-4.2-023
        // @req NSX-4.2-024
        // @req NSX-4.2-025
        // @req NSX-4.2-032
        addReqOnce("NSX-4.2-010");
        addReqOnce("NSX-4.2-011");
        addReqOnce("NSX-4.2-023");
        addReqOnce("NSX-4.2-024");
        addReqOnce("NSX-4.2-025");
        addReqOnce("NSX-4.2-032");
        const auto &pr = procs_.at(sf.ownerProcFq);
        auto keepOld = makeLogicAnd(
            makeRegRef(pr.activeRegFq, sf.loc, 1),
            makeLogicNot(makeWireRef(pr.finishWireFq, sf.loc, 1), sf.loc),
            sf.loc);
        auto advOld = makeLogicAnd(keepOld, normNext, sf.loc);
        auto nxt = sf.isEntryStep
                       ? makeLogicOr(makeWireRef(pr.startWireFq, sf.loc, 1),
                                     advOld, sf.loc)
                       : advOld;
        addUncondCtrlRegWrite(sf.ffRegFq, std::move(nxt), sf.loc);
      }
    }

    // 4. Finalize FSM initial state and state transition writes
    for (auto &fsm : fsms_) {
      // @req NSX-4.3-005
      // @req NSX-4.3-008
      addReqOnce("NSX-4.3-005");
      addReqOnce("NSX-4.3-008");
      if (fsm.owner == FsmOwner::Proc) {
        // @req NSX-4.3-010
        addReqOnce("NSX-4.3-010");
      }
      finalizeFsmInit(fsm);
      std::map<GuardPathKey, std::pair<unsigned, SourceLoc>> seenKeys;
      std::vector<FsmTransition> activeTrans;
      for (const auto &t : fsm.transitions) {
        if (t.dead)
          continue;
        auto it = seenKeys.find(t.pathKey);
        if (it != seenKeys.end()) {
          if (it->second.first != t.targetIdx) {
            // @req NSX-4.3-014
            addReq("NSX-4.3-014");
            diag_.error("E4032", "sema", t.loc,
                        "unconditional simultaneous transitions to different states in FSM");
            break;
          }
          continue;
        }
        seenKeys[t.pathKey] = {t.targetIdx, t.loc};
        activeTrans.push_back(t);
      }
      if (activeTrans.size() > 1) {
        // @req NSX-4.3-015
        addReqOnce("NSX-4.3-015");
      }
      if (activeTrans.empty())
        continue;
      bool allMutex = true;
      for (size_t i = 0; i < activeTrans.size() && allMutex; ++i) {
        for (size_t j = i + 1; j < activeTrans.size(); ++j) {
          if (activeTrans[i].targetIdx != activeTrans[j].targetIdx &&
              !arePathKeysMutex(activeTrans[i].pathKey, activeTrans[j].pathKey)) {
            allMutex = false;
            break;
          }
        }
      }
      if (allMutex) {
        std::vector<std::shared_ptr<CoreExpr>> guards;
        for (const auto &t : activeTrans)
          guards.push_back(buildGuardExpr(t.conds, t.loc));
        auto anyGuard = makeOrList(guards, activeTrans[0].loc);
        auto valExpr = makeConst(fsm.width,
                                 llvm::APInt(256, activeTrans.back().targetIdx),
                                 activeTrans.back().loc);
        for (size_t i = activeTrans.size() - 1; i > 0; --i) {
          size_t idx = i - 1;
          auto mx = std::make_shared<CoreExpr>();
          mx->kind = CoreExpr::Kind::Mux;
          mx->width = fsm.width;
          mx->loc = activeTrans[idx].loc;
          mx->args = {
              guards[idx],
              makeConst(fsm.width, llvm::APInt(256, activeTrans[idx].targetIdx),
                        activeTrans[idx].loc),
              valExpr};
          valExpr = std::move(mx);
        }
        RawGuardedStmt gs;
        gs.loc = fsm.loc;
        gs.conds.push_back(CondTerm{nullptr, fsm.scopeId, "", false, false, anyGuard});
        gs.preLoweredRhs = std::move(valExpr);
        combDeps_.try_emplace(fsm.regName);
        regWrites_[fsm.regName].push_back(std::move(gs));
      } else {
        std::vector<unsigned> targetOrder;
        std::unordered_map<unsigned, std::vector<const FsmTransition *>> byTarget;
        for (const auto &t : activeTrans) {
          if (!byTarget.count(t.targetIdx))
            targetOrder.push_back(t.targetIdx);
          byTarget[t.targetIdx].push_back(&t);
        }
        for (unsigned targetIdx : targetOrder) {
          const auto &group = byTarget.at(targetIdx);
          if (group.size() == 1) {
            const auto &t = *group[0];
            RawGuardedStmt gs;
            gs.conds = t.conds;
            gs.pathKey = t.pathKey;
            gs.loc = t.loc;
            gs.preLoweredRhs =
                makeConst(fsm.width, llvm::APInt(256, targetIdx), t.loc);
            combDeps_.try_emplace(fsm.regName);
            regWrites_[fsm.regName].push_back(std::move(gs));
          } else {
            std::vector<std::shared_ptr<CoreExpr>> tGuards;
            tGuards.reserve(group.size());
            for (const auto *tp : group)
              tGuards.push_back(buildGuardExpr(tp->conds, tp->loc));
            const SourceLoc &gLoc = group[0]->loc;
            RawGuardedStmt gs;
            gs.loc = gLoc;
            gs.pathKey.push_back({nextStmtId_++, targetIdx});
            gs.conds.push_back(CondTerm{nullptr, fsm.scopeId, "", false, false,
                                        makeOrList(tGuards, gLoc)});
            gs.preLoweredRhs =
                makeConst(fsm.width, llvm::APInt(256, targetIdx), gLoc);
            combDeps_.try_emplace(fsm.regName);
            regWrites_[fsm.regName].push_back(std::move(gs));
          }
        }
      }
    }
  }

  void elaborateModuleBody(const ModuleAST &m, unsigned scopeId,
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
          diag_.error("E2001", "parse", st->loc,
                      "internal declaration must appear before statements in module");
        }
        registerDeclItem(st->declItem, scopeId);
      } else {
        if (!seenStmtInModule && currentFsmId_ >= 0)
          finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
        seenStmtInModule = true;
        collectStmt(st.get(), scopeId, condStack, pathKey, /*isDeadBranch=*/false,
                    /*allowFunc=*/true);
      }
    }
    if (!seenStmtInModule && currentFsmId_ >= 0)
      finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);

    currentFsmId_ = prevFsm;
    currentRegionOwner_ = prevOwner;
  }

  void flattenChildInstance(const DeclareAST *cDecl, const ModuleAST *cMod,
                            const std::string &instPrefix, unsigned parentScopeId,
                            const std::vector<SubmodArgAST> &paramArgs,
                            const SourceLoc &instLoc) {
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
        cs.paramStrs[pr.name] = pr.hasDefault ? std::optional<std::string>(pr.defaultStr) : std::nullopt;
      } else {
        // @req NSX-1.5-009
        addReqOnce("NSX-1.5-009");
        if (pr.hasDefault && pr.defaultIntExpr) {
          if (auto pv = evalPureIntExpr(pr.defaultIntExpr.get(), &cs.paramInts)) {
            if (pv->getSignificantBits() <= 64)
              cs.paramInts[pr.name] = static_cast<int32_t>(pv->getSExtValue());
            else
              cs.paramInts[pr.name] = std::nullopt;
          } else {
            cs.paramInts[pr.name] = std::nullopt;
          }
        } else {
          cs.paramInts[pr.name] = std::nullopt;
        }
      }
    }

    // Check parameter overrides
    std::vector<CoreExternParam> extParams;
    if (!paramArgs.empty()) {
      addReq("NSX-1.5-011");
      addReq("NSX-1.5-012");
      bool isNamed = !paramArgs[0].paramName.empty();
      std::set<std::string> seenP;
      for (size_t idx = 0; idx < paramArgs.size(); ++idx) {
        const auto &arg = paramArgs[idx];
        const ParamDeclAST *targetP = nullptr;
        if (isNamed) {
          for (const auto &dp : cDecl->params) {
            if (dp.name == arg.paramName) {
              targetP = &dp;
              break;
            }
          }
          if (!targetP) {
            diag_.error("E4021", "sema", arg.loc,
                        "unknown parameter '" + arg.paramName + "' for module '" +
                            cDecl->name + "'");
            continue;
          }
          if (!seenP.insert(arg.paramName).second) {
            diag_.error("E4020", "sema", arg.loc,
                        "duplicate parameter override '" + arg.paramName + "'");
            continue;
          }
        } else {
          if (idx >= cDecl->params.size()) {
            diag_.error("E4014", "sema", arg.loc,
                        "too many positional parameter arguments for '" +
                            cDecl->name + "'");
            continue;
          }
          targetP = &cDecl->params[idx];
        }
        if (targetP->isString != arg.isString) {
          // @req NSX-1.5-010
          addReq("NSX-1.5-010");
          diag_.error("E4012", "sema", arg.loc,
                      "parameter type mismatch for '" + targetP->name + "'");
          continue;
        }
        // @req NSX-1.5-011
        if (cDecl->isInterface)
          addReqOnce("NSX-1.5-011");
        CoreExternParam cep;
        cep.name = targetP->name;
        cep.isString = arg.isString;
        if (arg.isString) {
          addReqOnce("NSX-1.5-010");
          cep.strVal = arg.strVal;
          cs.paramStrs[targetP->name] = arg.strVal;
        } else {
          auto iv = evalConstIntExpr(arg.intExpr.get(), parentScopeId);
          if (!iv) {
            diag_.error("E4010", "sema", arg.loc,
                        "parameter override '" + targetP->name +
                            "' must be a constant integer");
            continue;
          }
          cep.intVal = static_cast<int32_t>(*iv);
          cs.paramInts[targetP->name] = static_cast<int32_t>(*iv);
        }
        extParams.push_back(std::move(cep));
      }
    }

    unsigned childScopeId = cs.id;
    scopes_.push_back(cs);

    std::vector<CorePort> extPorts;
    bool childHasClkPort = false;
    bool childHasRstPort = false;
    for (const auto &p : cDecl->ports) {
      for (const auto &s : p.signals) {
        if (s.name == "<invalid>")
          continue;
        int64_t w = 1;
        if (s.hasExplicitWidth) {
          if (s.widthExpr) {
            auto ev = evalConstIntExpr(s.widthExpr.get(), childScopeId);
            if (!ev) {
              diag_.error("E4010", "sema", s.widthLoc,
                          "child port width must be constant");
              w = 1;
            } else {
              w = *ev;
            }
          } else {
            w = s.width;
          }
          if (w < 1) {
            diag_.error("E4010", "sema", s.widthLoc,
                        "child port width must be at least 1");
            w = 1;
          }
        }
        std::string fq = cs.prefix + s.name;
        SymbolEntry entry;
        entry.kind = SymbolEntry::Kind::Wire;
        entry.width = static_cast<unsigned>(w);
        entry.loc = s.loc;
        entry.displayName = instPrefix + "." + s.name;
        entry.declScopeId = childScopeId;
        if (p.dir == PortDeclAST::Dir::Input) {
          entry.role = "child_input";
        } else if (p.dir == PortDeclAST::Dir::Output) {
          entry.role = "child_output";
          if (!cMod)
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

        if (!cMod) {
          CorePort cp;
          cp.name = s.name;
          cp.width = entry.width;
          cp.dir = (p.dir == PortDeclAST::Dir::Input)
                       ? CorePort::Dir::Input
                       : (p.dir == PortDeclAST::Dir::Output
                              ? CorePort::Dir::Output
                              : CorePort::Dir::Inout);
          cp.loc = s.loc;
          extPorts.push_back(cp);
        }
      }
    }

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

    if (cMod) {
      // @req NSX-1.5-004
      // @req NSX-1.5-006
      // @req NSX-1.5-007
      addReqOnce("NSX-1.5-004");
      addReqOnce("NSX-1.5-006");
      addReqOnce("NSX-1.5-007");
      if (activeModules_.count(cDecl->name)) {
        diag_.error("E4012", "sema", instLoc,
                    "recursive instantiation of module '" + cDecl->name + "'");
        return;
      }
      activeModules_.insert(cDecl->name);
      elaborateModuleBody(*cMod, childScopeId, /*reportParseDeclOrder=*/false);
      activeModules_.erase(cDecl->name);
    } else {
      // @req NSX-1.2-007
      // @req NSX-1.5-008
      addReq("NSX-1.2-007");
      addReq("NSX-1.5-008");
      if (!cDecl->isInterface) {
        if (!scopes_[parentScopeId].clockSignal.empty()) {
          CorePort ckp;
          ckp.name = config_.clockName;
          ckp.dir = CorePort::Dir::Input;
          ckp.width = 1;
          extPorts.push_back(ckp);
          std::string fq = cs.prefix + config_.clockName;
          combWrites_[fq]; // leave to external binding if needed
        }
      }
      CoreExternInstance ei;
      ei.moduleName = cDecl->name;
      ei.instName = instPrefix;
      ei.isInterface = cDecl->isInterface;
      ei.params = std::move(extParams);
      ei.ports = std::move(extPorts);
      ei.loc = instLoc;
      externInstances_.push_back(std::move(ei));
    }
  }

  void registerDeclItem(const DeclItemAST &d, unsigned scopeId) {
    if (d.kind == DeclItemAST::Kind::Wire) {
      for (const auto &w : d.wires) {
        if (w.name == "<invalid>")
          continue;
        std::string fq = qualify(scopeId, w.name);
        if (!scopes_[scopeId].decl->isInterface &&
            (w.name == config_.clockName || w.name == config_.resetName)) {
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
    } else if (d.kind == DeclItemAST::Kind::Mem) {
      // @req NSX-1.4-007
      // @req NSX-1.4-008
      addReq("NSX-1.4-007");
      for (const auto &m : d.mems) {
        if (m.name == "<invalid>")
          continue;
        std::string fq = qualify(scopeId, m.name);
        if (!scopes_[scopeId].decl->isInterface &&
            (m.name == config_.clockName || m.name == config_.resetName)) {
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
        unsigned depth = static_cast<unsigned>(*dVal);
        unsigned wordW = 1;
        if (m.widthExpr) {
          auto wVal = evalConstIntExpr(m.widthExpr.get(), scopeId);
          if (!wVal || *wVal < 1 || *wVal > 65535) {
            diag_.error("E4010", "sema", m.widthLoc,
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
        if (m.hasInit) {
          // @req NSX-1.4-017
          // @req NSX-1.4-018
          // @req NSX-1.4-019
          addReq("NSX-1.4-017");
          addReq("NSX-1.4-018");
          addReq("NSX-1.4-019");
          if (m.initVals.size() > depth) {
            diag_.error("E4010", "sema", m.initLoc,
                        "too many initializers for memory '" + m.name + "'");
          } else {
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
                llvm::SmallString<64> hv, hz;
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
        }
        syms_[fq] = std::move(entry);
        memOrder_.push_back(fq);
      }
    } else if (d.kind == DeclItemAST::Kind::ProcName) {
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
        if (!scopes_[scopeId].decl->isInterface &&
            (pr.name == config_.clockName || pr.name == config_.resetName)) {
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
                        "undeclared formal parameter '" + pn +
                            "' in 'proc_name " + pr.name + "'");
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
        std::string actReg = allocCtrlReg("__proc_" + pr.name + "_active",
                                          pr.loc, scopeId, 1, "0", true);
        std::string startW = allocCtrlWire("__proc_" + pr.name + "_start",
                                           pr.loc, scopeId, 1);
        std::string finishW = allocCtrlWire("__proc_" + pr.name + "_finish",
                                            pr.loc, scopeId, 1);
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
    } else if (d.kind == DeclItemAST::Kind::StateName) {
      // @req NSX-1.2-011
      // @req NSX-1.4-013
      // @req NSX-4.3-001
      // @req NSX-4.3-003
      addReq("NSX-1.2-011");
      addReq("NSX-1.4-013");
      addReq("NSX-4.3-001");
      addReq("NSX-4.3-003");
      SourceLoc firstLoc = d.nameDecls.empty() ? mod_.loc : d.nameDecls[0].loc;
      currentFsmId_ = ensureRegionFsm(currentFsmId_, scopeId,
                                      currentRegionOwner_, firstLoc);
      auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
      for (const auto &sd : d.nameDecls) {
        if (sd.name == "<invalid>")
          continue;
        if (syms_.count(qualify(scopeId, sd.name))) {
          diag_.error("E4020", "sema", sd.loc,
                      "state name '" + sd.name + "' conflicts with declared signal");
          continue;
        }
        if (fsm.stateIndex.count(sd.name)) {
          diag_.error("E4020", "sema", sd.loc,
                      "duplicate state name '" + sd.name + "' in FSM");
          continue;
        }
        unsigned idx = static_cast<unsigned>(fsm.stateNames.size());
        fsm.stateNames.push_back(sd.name);
        fsm.stateIndex[sd.name] = idx;
      }
    } else if (d.kind == DeclItemAST::Kind::FirstState) {
      // @req NSX-1.4-014
      // @req NSX-4.3-012
      addReq("NSX-1.4-014");
      addReq("NSX-4.3-012");
      if (!d.nameDecls.empty() && d.nameDecls[0].name != "<invalid>") {
        currentFsmId_ = ensureRegionFsm(currentFsmId_, scopeId,
                                        currentRegionOwner_, d.nameDecls[0].loc);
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
    } else if (d.kind == DeclItemAST::Kind::LabelName) {
      // @req NSX-3.3-019
      addReq("NSX-3.3-019");
      if (!activeSeqCtx_) {
        // @req NSX-5.3-026
        addReq("NSX-5.3-026");
        SourceLoc lloc = d.nameDecls.empty() ? mod_.loc : d.nameDecls[0].loc;
        diag_.error("E4012", "sema", lloc,
                    "'label_name' is only permitted inside a 'seq' block");
      } else {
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
    } else if (d.kind == DeclItemAST::Kind::Integer) {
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
    } else if (d.kind == DeclItemAST::Kind::Variable) {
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
    } else if (d.kind == DeclItemAST::Kind::FuncSelf) {
      addReq("NSX-1.3-018");
      addReq("NSX-1.3-019");
      for (const auto &fs : d.funcSelfs) {
        if (fs.name == "<invalid>")
          continue;
        std::string fq = qualify(scopeId, fs.name);
        if (!scopes_[scopeId].decl->isInterface &&
            (fs.name == config_.clockName || fs.name == config_.resetName)) {
          addReq("NSX-A.2-005");
          diag_.error("E4020", "sema", fs.loc,
                      "cannot redeclare implicit signal '" + fs.name + "'");
          continue;
        }
        if (syms_.count(fq)) {
          addReq("NSX-1.2-013");
          diag_.error("E4020", "sema", fs.loc,
                      "duplicate declaration of '" + fs.name + "'");
          continue;
        }
        std::vector<std::string> paramFqs;
        for (size_t k = 0; k < fs.paramNames.size(); ++k) {
          const auto &pn = fs.paramNames[k];
          std::string pnFq = qualify(scopeId, pn);
          const auto &ploc =
              (k < fs.paramLocs.size()) ? fs.paramLocs[k] : fs.loc;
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
    } else if (d.kind == DeclItemAST::Kind::StructVar) {
      // @req NSX-1.5-019
      // @req NSX-1.5-020
      addReq("NSX-1.5-019");
      addReq("NSX-1.5-020");
      const auto &sv = d.structVar;
      const auto &sEnv = envFor(scopes_[scopeId].mod);
      auto sit = structDefs_.find(sv.structName);
      if (sit == structDefs_.end() ||
          !sEnv.visibleStructs.count(sv.structName)) {
        diag_.error("E4021", "sema", sv.typeLoc,
                    "undeclared struct type '" + sv.structName + "'");
        return;
      }
      const StructLayout &layout = sit->second;
      for (const auto &item : sv.vars) {
        if (item.name == "<invalid>")
          continue;
        std::string fq = qualify(scopeId, item.name);
        if (!scopes_[scopeId].decl->isInterface &&
            (item.name == config_.clockName || item.name == config_.resetName)) {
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

        llvm::APInt initVal(layout.totalWidth, 0);
        llvm::APInt initZ(layout.totalWidth, 0);
        bool initHasZ = false;
        if (item.hasInit) {
          if (item.hasMemberInitList) {
            // @req NSX-1.5-024
            // @req NSX-1.5-025
            addReq("NSX-1.5-024");
            if (item.initVals.size() != layout.members.size()) {
              addReq("NSX-1.5-025");
              diag_.error("E4010", "sema", item.initLoc,
                          "struct initializer element count does not match struct '" +
                              sv.structName + "'");
            } else {
              for (size_t mi = 0; mi < layout.members.size(); ++mi) {
                const auto &ml = layout.members[mi];
                llvm::APInt mv, mz;
                bool mhz = false;
                if (evalInitValue(item.initVals[mi].get(), ml.width, scopeId,
                                  item.initVals[mi] ? item.initVals[mi]->loc
                                                    : item.initLoc,
                                  "struct member initializer must be constant",
                                  mv, mz, mhz)) {
                  initVal.insertBits(mv, ml.lsb);
                  initZ.insertBits(mz, ml.lsb);
                  if (mhz)
                    initHasZ = true;
                }
              }
            }
          } else {
            evalInitValue(item.initExpr.get(), layout.totalWidth, scopeId,
                          item.initLoc,
                          "struct register initializer must be constant",
                          initVal, initZ, initHasZ);
          }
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

        for (unsigned elem = 0; elem < arrCount; ++elem) {
          std::string elemPrefix = isArr ? (fq + "__" + std::to_string(elem)) : fq;
          for (const auto &ml : layout.members) {
            std::string memFq = elemPrefix + "__m__" + ml.name;
            SymbolEntry me;
            me.kind = sv.isReg ? SymbolEntry::Kind::Reg : SymbolEntry::Kind::Wire;
            me.width = ml.width;
            me.loc = item.loc;
            me.displayName = item.name +
                             (isArr ? ("[" + std::to_string(elem) + "]") : "") +
                             "." + ml.name;
            me.declScopeId = scopeId;
            if (sv.isReg) {
              me.clockSignal = scopes_[scopeId].clockSignal;
              me.resetSignal = scopes_[scopeId].resetSignal;
              me.hasReset = scopes_[scopeId].hasReset;
              me.regHasInit = item.hasInit;
              if (item.hasInit) {
                llvm::APInt mv = initVal.extractBits(ml.width, ml.lsb);
                llvm::APInt mz = initZ.extractBits(ml.width, ml.lsb);
                llvm::SmallString<64> h, zh;
                mv.toString(h, 16, false);
                mz.toString(zh, 16, false);
                me.initHex = std::string(h);
                me.initZMaskHex = std::string(zh);
                me.initHasZ = initHasZ && !mz.isZero();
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
    } else if (d.kind == DeclItemAST::Kind::Submodule) {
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

      for (const auto &inst : sm.instances) {
        if (inst.name == "<invalid>")
          continue;
        std::string fq = qualify(scopeId, inst.name);
        if (!scopes_[scopeId].decl->isInterface &&
            (inst.name == config_.clockName || inst.name == config_.resetName)) {
          addReq("NSX-A.2-005");
          diag_.error("E4020", "sema", inst.loc,
                      "cannot use implicit signal name '" + inst.name +
                          "' for submodule instance");
          continue;
        }
        if (syms_.count(fq)) {
          addReq("NSX-1.2-013");
          diag_.error("E4020", "sema", inst.loc,
                      "duplicate declaration of '" + inst.name + "'");
          continue;
        }
        if (inst.countExpr) {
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
            continue;
          }
          unsigned n = static_cast<unsigned>(*cv);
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
            flattenChildInstance(cDecl, cMod, fq + "__" + std::to_string(k),
                                 scopeId, inst.params, inst.loc);
          }
        } else {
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
        }
      }
    } else {
      for (const auto &r : d.regs) {
        const auto &s = r.sig;
        if (s.name == "<invalid>")
          continue;
        std::string fq = qualify(scopeId, s.name);
        if (!scopes_[scopeId].decl->isInterface &&
            (s.name == config_.clockName || s.name == config_.resetName)) {
          addReq("NSX-A.2-005");
          diag_.error("E4020", "sema", s.loc,
                      "cannot redeclare implicit signal '" + s.name + "'");
          continue;
        }
        int64_t rw = s.width;
        if (s.hasExplicitWidth && s.widthExpr) {
          auto ev = evalConstIntExpr(s.widthExpr.get(), scopeId,
                                     /*allowStmtInteger=*/false);
          if (!ev) {
            diag_.error("E4010", "sema", s.widthLoc,
                        "register width must be constant");
            continue;
          }
          rw = *ev;
        }
        if (s.hasExplicitWidth && (rw < 1 || rw > 65535)) {
          addReq("NSX-A.2-018");
          diag_.error("E4010", "sema", s.widthLoc,
                      "register width must be at least 1");
          continue;
        }
        if (syms_.count(fq)) {
          addReq("NSX-A.2-016");
          addReq("NSX-A.2-020");
          diag_.error("E4020", "sema", s.loc,
                      "duplicate declaration of '" + s.name + "'");
          continue;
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
          llvm::APInt v, z;
          bool hz = false;
          if (evalInitValue(r.initExpr.get(), entry.width, scopeId, r.initLoc,
                            "register initializer must be an integer "
                            "expression or bit-string literal",
                            v, z, hz)) {
            llvm::SmallString<64> hv, hzStr;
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
    }
  }

  bool evalInitValue(const ExprAST *e, unsigned targetWidth, unsigned scopeId,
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

  // Resolve a child instance expression (`u` or `u[k]`)
  ResolvedChild tryResolveChildExpr(const ExprAST *base, unsigned scopeId,
                                    bool emitDiag) {
    ResolvedChild rc;
    if (!base)
      return rc;
    if (base->kind == ExprAST::Kind::Ident) {
      std::string fq = qualify(scopeId, base->name);
      auto it = syms_.find(fq);
      if (it == syms_.end())
        return rc;
      if (it->second.kind == SymbolEntry::Kind::PoisonedInstance) {
        rc.poisoned = true;
        return rc;
      }
      if (it->second.kind != SymbolEntry::Kind::Submodule)
        return rc;
      if (it->second.subArrayLen > 0) {
        if (emitDiag) {
          addReq("NSX-1.5-004");
          diag_.error("E4016", "sema", base->loc,
                      "submodule array '" + base->name + "' requires an index");
        }
        rc.poisoned = true;
        return rc;
      }
      rc.valid = true;
      rc.decl = it->second.subDecl;
      rc.instPrefix = it->second.subInstPrefix;
      rc.isExternal = it->second.subIsExternal;
      return rc;
    }
    if (base->kind == ExprAST::Kind::BitSelect &&
        base->children.size() == 2 &&
        base->children[0]->kind == ExprAST::Kind::Ident) {
      std::string fq = qualify(scopeId, base->children[0]->name);
      auto it = syms_.find(fq);
      if (it == syms_.end())
        return rc;
      if (it->second.kind == SymbolEntry::Kind::PoisonedInstance) {
        rc.poisoned = true;
        return rc;
      }
      if (it->second.kind != SymbolEntry::Kind::Submodule)
        return rc;
      if (it->second.subArrayLen == 0) {
        if (emitDiag)
          diag_.error("E4016", "sema", base->loc,
                      "submodule '" + base->children[0]->name + "' is not an array");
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
      if (*idxOpt < 0 ||
          static_cast<uint64_t>(*idxOpt) >= it->second.subArrayLen) {
        if (emitDiag) {
          addReq("NSX-1.5-006");
          diag_.error("E4015", "sema", base->idx1Loc,
                      "submodule instance index out of bounds [0.." +
                          std::to_string(it->second.subArrayLen - 1) + "]");
        }
        rc.poisoned = true;
        return rc;
      }
      rc.valid = true;
      rc.decl = it->second.subDecl;
      rc.instPrefix =
          it->second.subInstPrefix + "__" + std::to_string(*idxOpt);
      rc.isExternal = it->second.subIsExternal;
      return rc;
    }
    return rc;
  }

  struct ResolvedStructElem {
    bool matched = false;
    bool valid = false;
    std::string elemFq;
    const StructLayout *layout = nullptr;
    bool isReg = false;
  };

  ResolvedStructElem tryResolveStructElem(const ExprAST *base, unsigned scopeId,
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
    if (base->kind == ExprAST::Kind::BitSelect &&
        base->children.size() == 2 &&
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
  std::optional<std::string> resolveMemberAccessFq(const ExprAST *e,
                                                   unsigned scopeId,
                                                   bool emitDiag) {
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
                      "child module '" + rc.decl->name +
                          "' has no member '" + e->name + "'");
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

    if (emitDiag) {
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
    }
    return std::nullopt;
  }

  struct NonFuncCallInfo {
    enum class Kind { None, ProcCall, ProcInvoke, StateCall };
    Kind kind = Kind::None;
    std::string target;
    unsigned stateIdx = 0;
  };

  NonFuncCallInfo classifyNonFuncCall(const ExprAST *callE, unsigned scopeId) const {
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

  std::optional<std::string> resolveCalleeFq(const ExprAST *callE,
                                             unsigned scopeId, bool emitDiag) {
    if (!callE)
      return std::nullopt;
    if (callE->callee &&
        callE->callee->kind == ExprAST::Kind::MemberAccess) {
      const auto *ma = callE->callee.get();
      auto rc = tryResolveChildExpr(ma->children[0].get(), scopeId, emitDiag);
      if (rc.poisoned)
        return std::nullopt;
      if (!rc.valid) {
        if (emitDiag)
          diag_.error("E4021", "sema", ma->loc,
                      "undeclared child instance for control call '" +
                          ma->name + "'");
        return std::nullopt;
      }
      std::string fq = rc.instPrefix + "__" + ma->name;
      auto it = syms_.find(fq);
      if (it == syms_.end() ||
          it->second.kind != SymbolEntry::Kind::FuncIn) {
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

  void collectDeps(const ExprAST *e, unsigned scopeId,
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

  void addCombOrInoutWrite(const std::string &targetFq, RawGuardedStmt gs) {
    auto it = syms_.find(targetFq);
    if (it == syms_.end())
      return;
    if (it->second.kind == SymbolEntry::Kind::Inout || it->second.isInoutWire) {
      for (const auto &ct : gs.conds) {
        if (ct.preLoweredCond)
          collectCoreExprDeps(
              ct.preLoweredCond.get(),
              combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                            ? it->second.resolvedWire
                            : targetFq]);
        else if (!ct.directWireFq.empty())
          combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                        ? it->second.resolvedWire
                        : targetFq]
              .insert(ct.directWireFq);
        else
          collectDeps(ct.expr, ct.scopeId,
                      combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                                    ? it->second.resolvedWire
                                    : targetFq]);
      }
      if (gs.preLoweredRhs)
        collectCoreExprDeps(
            gs.preLoweredRhs.get(),
            combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                          ? it->second.resolvedWire
                          : targetFq]);
      else
        collectDeps(gs.rhs, gs.rhsScopeId,
                    combDeps_[it->second.kind == SymbolEntry::Kind::Inout
                                  ? it->second.resolvedWire
                                  : targetFq]);
      inoutDrives_[targetFq].push_back(std::move(gs));
    } else {
      for (const auto &ct : gs.conds) {
        if (ct.preLoweredCond)
          collectCoreExprDeps(ct.preLoweredCond.get(), combDeps_[targetFq]);
        else if (!ct.directWireFq.empty())
          combDeps_[targetFq].insert(ct.directWireFq);
        else
          collectDeps(ct.expr, ct.scopeId, combDeps_[targetFq]);
      }
      if (gs.preLoweredRhs)
        collectCoreExprDeps(gs.preLoweredRhs.get(), combDeps_[targetFq]);
      else
        collectDeps(gs.rhs, gs.rhsScopeId, combDeps_[targetFq]);
      combWrites_[targetFq].push_back(std::move(gs));
    }
  }

  std::shared_ptr<CoreExpr> ensureSimTimeReg(const SourceLoc &loc) {
    if (simTimeRegFq_.empty()) {
      simTimeRegFq_ = allocCtrlReg("__sim_time", loc, 0, 64, "0",
                                   /*hasInit=*/false, /*forceNoReset=*/true);
      auto addNode = std::make_shared<CoreExpr>();
      addNode->kind = CoreExpr::Kind::Add;
      addNode->width = 64;
      addNode->loc = loc;
      addNode->args = {makeRegRef(simTimeRegFq_, loc, 64),
                       makeConst(64, llvm::APInt(256, 1), loc)};
      addUncondCtrlRegWrite(simTimeRegFq_, std::move(addNode), loc);
    }
    return makeRegRef(simTimeRegFq_, loc, 64);
  }

  std::shared_ptr<CoreExpr> ensureSimRandomReg(const SourceLoc &loc) {
    if (simRandomRegFq_.empty()) {
      simRandomRegFq_ = allocCtrlReg("__sim_rand", loc, 0, 32, "0",
                                     /*hasInit=*/false, /*forceNoReset=*/true);
      auto mulNode = std::make_shared<CoreExpr>();
      mulNode->kind = CoreExpr::Kind::Mul;
      mulNode->width = 32;
      mulNode->loc = loc;
      mulNode->args = {makeRegRef(simRandomRegFq_, loc, 32),
                       makeConst(32, llvm::APInt(256, 1664525), loc)};
      auto addNode = std::make_shared<CoreExpr>();
      addNode->kind = CoreExpr::Kind::Add;
      addNode->width = 32;
      addNode->loc = loc;
      addNode->args = {std::move(mulNode),
                       makeConst(32, llvm::APInt(256, 1013904223), loc)};
      addUncondCtrlRegWrite(simRandomRegFq_, std::move(addNode), loc);
    }
    return makeRegRef(simRandomRegFq_, loc, 32);
  }

  void freezeCondStack(std::vector<CondTerm> &conds, const SourceLoc &loc) {
    if (elabEpoch_ == 0 && !inSimInit_)
      return;
    for (auto &ct : conds) {
      if (ct.preLoweredCond || !ct.directWireFq.empty() || !ct.expr)
        continue;
      auto ci = getCachedInfo(ct.expr, ct.scopeId);
      if (ci.kind == ExprEvalInfo::Kind::Invalid)
        continue;
      unsigned cw = (ci.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : ci.w.s;
      auto cVal = lowerExpr(ct.expr, ct.scopeId, cw);
      if (ct.useLsb0) {
        if (cVal->width == 1) {
          ct.preLoweredCond = std::move(cVal);
        } else {
          auto sl = std::make_shared<CoreExpr>();
          sl->kind = CoreExpr::Kind::Slice;
          sl->width = 1;
          sl->msbIdx = 0;
          sl->lsbIdx = 0;
          sl->loc = ct.expr->loc;
          sl->args.push_back(std::move(cVal));
          ct.preLoweredCond = std::move(sl);
        }
      } else {
        ct.preLoweredCond = toBool1(std::move(cVal), ct.expr->loc);
      }
      ct.expr = nullptr;
    }
    (void)loc;
  }

  std::shared_ptr<CoreExpr> makeVarSliceSplice(
      const std::shared_ptr<CoreExpr> &oldVal, unsigned varW,
      unsigned hi, unsigned lo, const std::shared_ptr<CoreExpr> &newPart,
      const SourceLoc &loc) {
    std::vector<std::shared_ptr<CoreExpr>> parts;
    if (hi + 1 < varW) {
      auto hiSlice = std::make_shared<CoreExpr>();
      hiSlice->kind = CoreExpr::Kind::Slice;
      hiSlice->width = varW - (hi + 1);
      hiSlice->msbIdx = varW - 1;
      hiSlice->lsbIdx = hi + 1;
      hiSlice->loc = loc;
      hiSlice->args.push_back(oldVal);
      parts.push_back(std::move(hiSlice));
    }
    unsigned partW = hi - lo + 1;
    parts.push_back(makeResize(newPart, partW, false, loc));
    if (lo > 0) {
      auto loSlice = std::make_shared<CoreExpr>();
      loSlice->kind = CoreExpr::Kind::Slice;
      loSlice->width = lo;
      loSlice->msbIdx = lo - 1;
      loSlice->lsbIdx = 0;
      loSlice->loc = loc;
      loSlice->args.push_back(oldVal);
      parts.push_back(std::move(loSlice));
    }
    if (parts.size() == 1)
      return parts[0];
    auto cat = std::make_shared<CoreExpr>();
    cat->kind = CoreExpr::Kind::Concat;
    cat->width = varW;
    cat->loc = loc;
    cat->args = std::move(parts);
    return cat;
  }

  void prepareGuardedStmt(RawGuardedStmt &gs, unsigned targetW) {
    if (elabEpoch_ == 0 && !inSimInit_)
      return;
    freezeCondStack(gs.conds, gs.loc);
    if (gs.rhs && !gs.preLoweredRhs) {
      auto ri = getCachedInfo(gs.rhs, gs.rhsScopeId);
      if (ri.kind != ExprEvalInfo::Kind::Invalid &&
          ri.kind != ExprEvalInfo::Kind::ConstReal) {
        if (gs.sliceMsb >= 0) {
          auto full = lowerExpr(gs.rhs, gs.rhsScopeId, gs.sliceSrcW);
          auto sl = std::make_shared<CoreExpr>();
          sl->kind = CoreExpr::Kind::Slice;
          sl->width = targetW;
          sl->msbIdx = static_cast<unsigned>(gs.sliceMsb);
          sl->lsbIdx = static_cast<unsigned>(gs.sliceLsb);
          sl->loc = gs.loc;
          sl->args.push_back(std::move(full));
          gs.preLoweredRhs = std::move(sl);
        } else {
          gs.preLoweredRhs = lowerExpr(gs.rhs, gs.rhsScopeId, targetW);
        }
      }
    }
  }

  bool condStackHasRuntimeBranch(const std::vector<CondTerm> &conds,
                                 size_t declDepth) {
    for (size_t i = declDepth; i < conds.size(); ++i) {
      const auto &ct = conds[i];
      if (ct.preLoweredCond || !ct.directWireFq.empty() || !ct.expr)
        return true;
      auto cv = evalConstCondTruth(ct.expr, ct.scopeId, ct.useLsb0);
      if (!cv.has_value())
        return true;
    }
    return false;
  }

  void bindVariableValue(const std::string &fq,
                         const std::shared_ptr<CoreExpr> &valExpr,
                         const std::vector<CondTerm> &condStack,
                         const GuardPathKey &pathKey, unsigned scopeId,
                         const SourceLoc &loc) {
    auto &sym = syms_.at(fq);
    if (condStackHasRuntimeBranch(condStack, sym.varDeclCondDepth)) {
      // @req NSX-5.1-019
      // @req NSX-5.1-020
      // @req NSX-5.1-021
      addReq("NSX-5.1-019");
      addReq("NSX-5.1-020");
      addReq("NSX-5.1-021");
      std::string vw = allocCtrlWire("__var_" + sym.displayName, loc, scopeId, sym.width);
      RawGuardedStmt gs;
      gs.conds = condStack;
      freezeCondStack(gs.conds, loc);
      gs.pathKey = pathKey;
      gs.preLoweredRhs = valExpr;
      gs.loc = loc;
      addCombOrInoutWrite(vw, std::move(gs));
      sym.varBinding = makeWireRef(vw, loc, sym.width);
    } else {
      sym.varBinding = valExpr;
    }
    ++elabEpoch_;
  }

  // @req NSX-5.1-022
  void bindVariableSlice(const std::string &fq, unsigned hi, unsigned lo,
                         const std::shared_ptr<CoreExpr> &partV,
                         const std::vector<CondTerm> &condStack,
                         unsigned scopeId, const SourceLoc &loc) {
    auto &sym = syms_.at(fq);
    auto oldV = sym.varBinding
                    ? sym.varBinding
                    : makeConst(sym.width, llvm::APInt(256, 0), loc);
    if (!condStackHasRuntimeBranch(condStack, sym.varDeclCondDepth)) {
      sym.varBinding =
          makeVarSliceSplice(oldV, sym.width, hi, lo, partV, loc);
      ++elabEpoch_;
      return;
    }
    addReq("NSX-5.1-022");
    std::vector<CondTerm> branchConds;
    for (size_t i = sym.varDeclCondDepth; i < condStack.size(); ++i) {
      const auto &ct = condStack[i];
      if (!ct.preLoweredCond && ct.directWireFq.empty() && ct.expr) {
        auto cv = evalConstCondTruth(ct.expr, ct.scopeId, ct.useLsb0);
        if (cv.has_value() && *cv)
          continue;
      }
      branchConds.push_back(ct);
    }
    auto guardExpr = buildGuardExpr(branchConds, loc);
    unsigned sliceW = hi - lo + 1;
    std::shared_ptr<CoreExpr> oldSlice;
    if (hi + 1 == sym.width && lo == 0) {
      oldSlice = oldV;
    } else {
      auto sl = std::make_shared<CoreExpr>();
      sl->kind = CoreExpr::Kind::Slice;
      sl->width = sliceW;
      sl->msbIdx = hi;
      sl->lsbIdx = lo;
      sl->loc = loc;
      sl->args.push_back(oldV);
      oldSlice = std::move(sl);
    }
    auto mux = std::make_shared<CoreExpr>();
    mux->kind = CoreExpr::Kind::Mux;
    mux->width = sliceW;
    mux->loc = loc;
    mux->args = {std::move(guardExpr), makeResize(partV, sliceW, false, loc),
                 std::move(oldSlice)};
    auto nextV = makeVarSliceSplice(oldV, sym.width, hi, lo, mux, loc);
    std::string vw =
        allocCtrlWire("__varslice_" + sym.displayName, loc, scopeId, sym.width);
    addDirectCombWrite(vw, nextV, loc);
    collectCoreExprDeps(nextV.get(), combDeps_[vw]);
    sym.varBinding = makeWireRef(vw, loc, sym.width);
    ++elabEpoch_;
  }

  bool loadReadMemFile(const std::string &fname, const std::string &sourceFile,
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

  void makeGuardedExprWrite(const std::string &targetFq, bool isSync,
                            const RawGuardedStmt &gsIn, unsigned targetW) {
    RawGuardedStmt gs = gsIn;
    prepareGuardedStmt(gs, targetW);
    const auto &it = syms_.find(targetFq);
    if (it != syms_.end() && !it->second.funcHasBody &&
        (it->second.kind == SymbolEntry::Kind::FuncIn ||
         it->second.kind == SymbolEntry::Kind::FuncSelf)) {
      // @req NSX-4.1-010
      addReqOnce("NSX-4.1-010");
    }
    if (!isSync) {
      if (gs.rhs) {
        auto ri = getCachedInfo(gs.rhs, gs.rhsScopeId);
        if (ri.kind == ExprEvalInfo::Kind::UnsizedInt) {
          // @req NSX-2.1-010
          // @req NSX-2.2-004
          // @req NSX-5.3-015
          addReqOnce("NSX-2.1-010");
          addReqOnce("NSX-2.2-004");
          addReqOnce("NSX-5.3-015");
        } else if (ri.kind == ExprEvalInfo::Kind::SizedSig) {
          // @req NSX-5.3-014
          addReqOnce("NSX-5.3-014");
          if (ri.w.s > targetW) {
            // @req NSX-5.3-016
            addReqOnce("NSX-5.3-016");
          }
        }
      }
      addReq("NSX-3.1-005");
      addCombOrInoutWrite(targetFq, std::move(gs));
    } else {
      if (gs.rhs) {
        auto ri = getCachedInfo(gs.rhs, gs.rhsScopeId);
        if (ri.kind == ExprEvalInfo::Kind::UnsizedInt) {
          addReqOnce("NSX-2.1-010");
          addReqOnce("NSX-2.2-004");
          addReqOnce("NSX-5.3-015");
        } else if (ri.kind == ExprEvalInfo::Kind::SizedSig) {
          addReqOnce("NSX-5.3-014");
          if (ri.w.s > targetW)
            addReqOnce("NSX-5.3-016");
        }
      }
      combDeps_.try_emplace(targetFq);
      regWrites_[targetFq].push_back(std::move(gs));
    }
  }

  void recordCallEffects(const ExprAST *callE, unsigned scopeId,
                         std::vector<CondTerm> &condStack,
                         const GuardPathKey &pathKey, bool isDeadBranch) {
    auto nfc = classifyNonFuncCall(callE, scopeId);
    if (nfc.kind == NonFuncCallInfo::Kind::ProcCall ||
        nfc.kind == NonFuncCallInfo::Kind::ProcInvoke) {
      bool isInvoke = (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke);
      if (inSimInit_ && !isDeadBranch) {
        // @req NSX-6.3-033
        addReq("NSX-6.3-033");
        diag_.error("E5002", "sema", callE->loc,
                    "cannot transfer control to procedure '" +
                        syms_.at(nfc.target).displayName + "' inside '_init'");
        return;
      }
      // @req NSX-4.1-005
    // @req NSX-4.1-006
    // @req NSX-4.1-007
    // @req NSX-4.1-008
    // @req NSX-4.1-013
    for (const auto &ca : callE->callArgs)
        collectExprSideEffects(ca.expr.get(), scopeId, condStack, pathKey,
                               isDeadBranch);
      const auto &pSym = syms_.at(nfc.target);
      const auto &fRegs = pSym.procFormalRegs;
      if (callE->callArgs.size() == fRegs.size() && !fRegs.empty()) {
        // @req NSX-4.2-005
        // @req NSX-4.2-006
        // @req NSX-4.2-007
        // @req NSX-4.2-022
        addReq("NSX-4.2-005");
        addReqOnce("NSX-4.2-006");
        addReqOnce("NSX-4.2-007");
        addReqOnce("NSX-4.2-022");
        for (size_t i = 0; i < fRegs.size(); ++i) {
          const std::string &rFq = fRegs[i];
          auto rit = syms_.find(rFq);
          if (rit == syms_.end())
            continue;
          const ExprAST *argE = callE->callArgs[i].expr.get();
          if (rit->second.kind == SymbolEntry::Kind::StructVar &&
              rit->second.structIsReg && rit->second.structArrayLen == 0) {
            const auto &layout = structDefs_.at(rit->second.structName);
            for (const auto &ml : layout.members) {
              RawGuardedStmt gs;
              gs.conds = condStack;
              gs.pathKey = pathKey;
              gs.dead = isDeadBranch;
              gs.rhs = argE;
              gs.rhsScopeId = scopeId;
              gs.loc = callE->loc;
              gs.sliceMsb = static_cast<int>(ml.msb);
              gs.sliceLsb = static_cast<int>(ml.lsb);
              gs.sliceSrcW = layout.totalWidth;
              std::string mFq = rFq + "__m__" + ml.name;
              combDeps_.try_emplace(mFq);
              prepareGuardedStmt(gs, ml.width);
              regWrites_[mFq].push_back(std::move(gs));
            }
          } else if (rit->second.kind == SymbolEntry::Kind::Reg) {
            RawGuardedStmt gs;
            gs.conds = condStack;
            gs.pathKey = pathKey;
            gs.dead = isDeadBranch;
            gs.rhs = argE;
            gs.rhsScopeId = scopeId;
            gs.loc = callE->loc;
            combDeps_.try_emplace(rFq);
            prepareGuardedStmt(gs, rit->second.width);
            regWrites_[rFq].push_back(std::move(gs));
          }
        }
      }
      RawFuncInvoke inv;
      inv.conds = condStack;
      inv.loc = callE->loc;
      procs_[nfc.target].startReqs.push_back(std::move(inv));
      if (!isInvoke && !currentProcFq_.empty()) {
        // Handoff from active proc P to Q: P finishes at end of cycle N
        // @req NSX-4.2-014
        // @req NSX-4.2-015
        // @req NSX-4.2-019
        addReqOnce("NSX-4.2-014");
        addReqOnce("NSX-4.2-015");
        addReqOnce("NSX-4.2-019");
        RawFuncInvoke finv;
        finv.conds = condStack;
        finv.loc = callE->loc;
        procs_[currentProcFq_].finishReqs.push_back(std::move(finv));
      } else if (isInvoke && !currentProcFq_.empty()) {
        // @req NSX-4.2-016
        // @req NSX-4.2-017
        addReqOnce("NSX-4.2-016");
        addReqOnce("NSX-4.2-017");
      } else if (!isInvoke && activeSeqCtx_ && !activeSeqCtx_->isProcOwned &&
                 !activeSeqCtx_->currentStepBaseWireFq.empty() &&
                 !isDeadBranch) {
        // Direct proc call inside func seq waits until Q finishes
        // @req NSX-4.2-020
        // @req NSX-4.2-021
        addReq("NSX-4.2-020");
        addReq("NSX-4.2-021");
        size_t baseLen = 0;
        for (size_t i = 0; i < condStack.size(); ++i) {
          if (condStack[i].directWireFq == activeSeqCtx_->currentStepBaseWireFq) {
            baseLen = i + 1;
            break;
          }
        }
        std::vector<CondTerm> localConds(condStack.begin() + baseLen, condStack.end());
        activeSeqCtx_->currentStepHasProcWait = true;
        activeSeqCtx_->currentStepProcCalleeFq = nfc.target;
        activeSeqCtx_->currentStepProcWaitGuard = buildGuardExpr(localConds, callE->loc);
      }
      return;
    }
    if (nfc.kind == NonFuncCallInfo::Kind::StateCall) {
      addReq("NSX-4.3-013");
      if (currentFsmId_ >= 0) {
        FsmTransition tr;
        tr.conds = condStack;
        tr.pathKey = pathKey;
        tr.dead = isDeadBranch;
        tr.targetIdx = nfc.stateIdx;
        tr.loc = callE->loc;
        fsms_[static_cast<size_t>(currentFsmId_)].transitions.push_back(std::move(tr));
      }
      return;
    }
    auto fqOpt = resolveCalleeFq(callE, scopeId, /*emitDiag=*/false);
    if (!fqOpt)
      return;
    const auto &it = syms_.at(*fqOpt);
    const auto &params = it.funcParams;
    std::vector<std::pair<std::string, const ExprAST *>> bound;
    bool hasNamed = false;
    for (const auto &a : callE->callArgs) {
      if (!a.paramName.empty()) {
        hasNamed = true;
        break;
      }
    }
    if (hasNamed) {
      std::map<std::string, const ExprAST *> byName;
      for (const auto &a : callE->callArgs) {
        if (!a.paramName.empty() && !byName.count(a.paramName))
          byName[a.paramName] = a.expr.get();
      }
      std::string prefix = scopes_[it.declScopeId].prefix;
      for (const auto &pnFq : params) {
        std::string rawPn = (pnFq.size() > prefix.size() &&
                             pnFq.compare(0, prefix.size(), prefix) == 0)
                                ? pnFq.substr(prefix.size())
                                : pnFq;
        if (byName.count(rawPn))
          bound.push_back({pnFq, byName[rawPn]});
      }
    } else if (callE->callArgs.size() == params.size()) {
      for (size_t i = 0; i < params.size(); ++i)
        bound.push_back({params[i], callE->callArgs[i].expr.get()});
    }

    // @req NSX-4.1-005
    // @req NSX-4.1-006
    // @req NSX-4.1-013
    addReqOnce("NSX-4.1-005");
    addReqOnce("NSX-4.1-013");
    if (!params.empty()) {
      addReqOnce("NSX-4.1-006");
      // @req NSX-4.1-007
      // @req NSX-4.1-008
      addReqOnce(hasNamed ? "NSX-4.1-008" : "NSX-4.1-007");
    }
    for (const auto &ca : callE->callArgs)
      collectExprSideEffects(ca.expr.get(), scopeId, condStack, pathKey,
                             isDeadBranch);

    for (const auto &[pnameFq, argExpr] : bound) {
      // @req NSX-2.2-005
      // @req NSX-2.2-018
      addReqOnce("NSX-2.2-005");
      addReqOnce("NSX-2.2-018");
      RawGuardedStmt gs;
      gs.conds = condStack;
      gs.pathKey = pathKey;
      gs.dead = isDeadBranch;
      gs.rhs = argExpr;
      gs.rhsScopeId = scopeId;
      gs.loc = callE->loc;
      prepareGuardedStmt(gs, syms_.at(pnameFq).width);
      addCombOrInoutWrite(pnameFq, std::move(gs));
    }

    RawFuncInvoke inv;
    inv.conds = condStack;
    freezeCondStack(inv.conds, callE->loc);
    inv.loc = callE->loc;
    for (const auto &ct : inv.conds) {
      if (ct.preLoweredCond)
        collectCoreExprDeps(ct.preLoweredCond.get(), combDeps_[*fqOpt]);
      else if (!ct.directWireFq.empty())
        combDeps_[*fqOpt].insert(ct.directWireFq);
      else
        collectDeps(ct.expr, ct.scopeId, combDeps_[*fqOpt]);
    }
    funcInvocations_[*fqOpt].push_back(std::move(inv));
  }

  void collectExprSideEffects(const ExprAST *e, unsigned scopeId,
                              std::vector<CondTerm> &condStack,
                              const GuardPathKey &pathKey, bool isDeadBranch) {
    if (!e)
      return;
    if (e->kind == ExprAST::Kind::Cond && e->children.size() == 3) {
      collectExprSideEffects(e->children[0].get(), scopeId, condStack, pathKey,
                             isDeadBranch);
      unsigned cid = nextStmtId_++;
      GuardPathKey kT = pathKey;
      kT.push_back({cid, 0});
      condStack.push_back({e->children[0].get(), scopeId, "", false, false});
      collectExprSideEffects(e->children[1].get(), scopeId, condStack, kT,
                             isDeadBranch);
      condStack.pop_back();
      GuardPathKey kF = pathKey;
      kF.push_back({cid, 1});
      condStack.push_back({e->children[0].get(), scopeId, "", true, false});
      collectExprSideEffects(e->children[2].get(), scopeId, condStack, kF,
                             isDeadBranch);
      condStack.pop_back();
      return;
    }
    if (e->kind == ExprAST::Kind::IncDec) {
      std::string fq = qualify(scopeId, e->name);
      auto it = syms_.find(fq);
      if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Reg) {
        addReq("NSX-2.5-001");
        addReq("NSX-2.5-005");
        RawGuardedStmt gs;
        gs.conds = condStack;
        if (elabEpoch_ > 0 || inSimInit_)
          freezeCondStack(gs.conds, e->loc);
        gs.pathKey = pathKey;
        gs.dead = isDeadBranch;
        gs.loc = e->loc;
        gs.incDecDelta = (e->incDecOp == IncDecKind::PreInc ||
                          e->incDecOp == IncDecKind::PostInc)
                             ? 1
                             : -1;
        gs.incDecTarget = fq;
        gs.incDecWidth = it->second.width;
        regWrites_[fq].push_back(std::move(gs));
      } else if (it != syms_.end() &&
                 it->second.kind == SymbolEntry::Kind::StructVar &&
                 it->second.structIsReg && it->second.structArrayLen == 0) {
        addReq("NSX-1.5-020");
        addReq("NSX-2.5-001");
        addReq("NSX-2.5-005");
        const auto &layout = structDefs_.at(it->second.structName);
        auto regRef = makeScalarRefExpr(fq, layout.totalWidth, e->loc);
        auto wholeNext = std::make_shared<CoreExpr>();
        wholeNext->kind = (e->incDecOp == IncDecKind::PreInc ||
                           e->incDecOp == IncDecKind::PostInc)
                              ? CoreExpr::Kind::Add
                              : CoreExpr::Kind::Sub;
        wholeNext->width = layout.totalWidth;
        wholeNext->loc = e->loc;
        wholeNext->reqIds = {(wholeNext->kind == CoreExpr::Kind::Add)
                                 ? "NSX-2.5-001"
                                 : "NSX-2.5-005"};
        wholeNext->args = {
            std::move(regRef),
            makeConst(layout.totalWidth, llvm::APInt(256, 1), e->loc)};
        for (const auto &ml : layout.members) {
          std::string mFq = fq + "__m__" + ml.name;
          RawGuardedStmt gs;
          gs.conds = condStack;
          if (elabEpoch_ > 0 || inSimInit_)
            freezeCondStack(gs.conds, e->loc);
          gs.pathKey = pathKey;
          gs.dead = isDeadBranch;
          gs.loc = e->loc;
          auto sl = std::make_shared<CoreExpr>();
          sl->kind = CoreExpr::Kind::Slice;
          sl->width = ml.width;
          sl->msbIdx = ml.msb;
          sl->lsbIdx = ml.lsb;
          sl->loc = e->loc;
          sl->args.push_back(wholeNext);
          gs.preLoweredRhs = std::move(sl);
          regWrites_[mFq].push_back(std::move(gs));
        }
      }
      return;
    }
    if (e->kind == ExprAST::Kind::Call) {
      recordCallEffects(e, scopeId, condStack, pathKey, isDeadBranch);
      return;
    }
    for (const auto &ch : e->children)
      collectExprSideEffects(ch.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
  }

  bool stmtMayJumpSeqLabel(const StmtAST *st, const SeqScopeCtx &sctx) const {
    if (!st)
      return false;
    switch (st->kind) {
    case StmtAST::Kind::Goto:
      return sctx.labelDeclLocs.count(st->lhsName) > 0;
    case StmtAST::Kind::Block:
      for (const auto &s : st->stmts)
        if (stmtMayJumpSeqLabel(s.get(), sctx))
          return true;
      return false;
    case StmtAST::Kind::If:
      return stmtMayJumpSeqLabel(st->thenBranch.get(), sctx) ||
             stmtMayJumpSeqLabel(st->elseBranch.get(), sctx);
    case StmtAST::Kind::Alt:
    case StmtAST::Kind::Any:
      for (const auto &br : st->branches)
        if (stmtMayJumpSeqLabel(br.body.get(), sctx))
          return true;
      return stmtMayJumpSeqLabel(st->elseBranch.get(), sctx);
    default:
      return false;
    }
  }

  void collectExprRegReads(const ExprAST *e, unsigned scopeId,
                           std::set<std::string> &regsOut) {
    if (!e)
      return;
    if (e->kind == ExprAST::Kind::Ident) {
      std::string fq = qualify(scopeId, e->name);
      auto it = syms_.find(fq);
      if (it != syms_.end()) {
        if (it->second.kind == SymbolEntry::Kind::Reg)
          regsOut.insert(fq);
        else if (it->second.kind == SymbolEntry::Kind::StructVar &&
                 it->second.structIsReg && it->second.structArrayLen == 0) {
          for (const auto &ml : structDefs_.at(it->second.structName).members)
            regsOut.insert(fq + "__m__" + ml.name);
        }
      }
      return;
    }
    for (const auto &ch : e->children)
      collectExprRegReads(ch.get(), scopeId, regsOut);
    for (const auto &ca : e->callArgs)
      collectExprRegReads(ca.expr.get(), scopeId, regsOut);
  }

  bool stmtWritesAnyRegInSet(const StmtAST *st, unsigned scopeId,
                             const std::set<std::string> &regs) const {
    if (!st || regs.empty())
      return false;
    switch (st->kind) {
    case StmtAST::Kind::Assign:
      if (st->isSync && !st->lhsName.empty()) {
        std::string fq = qualify(scopeId, st->lhsName);
        if (regs.count(fq) > 0)
          return true;
        auto it = syms_.find(fq);
        if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::StructVar &&
            it->second.structIsReg && it->second.structArrayLen == 0) {
          for (const auto &ml : structDefs_.at(it->second.structName).members)
            if (regs.count(fq + "__m__" + ml.name) > 0)
              return true;
        }
      }
      return false;
    case StmtAST::Kind::Block:
      for (const auto &s : st->stmts)
        if (stmtWritesAnyRegInSet(s.get(), scopeId, regs))
          return true;
      return false;
    case StmtAST::Kind::If:
      return stmtWritesAnyRegInSet(st->thenBranch.get(), scopeId, regs) ||
             stmtWritesAnyRegInSet(st->elseBranch.get(), scopeId, regs);
    case StmtAST::Kind::Alt:
    case StmtAST::Kind::Any:
      for (const auto &br : st->branches)
        if (stmtWritesAnyRegInSet(br.body.get(), scopeId, regs))
          return true;
      return stmtWritesAnyRegInSet(st->elseBranch.get(), scopeId, regs);
    default:
      return false;
    }
  }

  // Execute a sequence of sequential items starting from initial combinational entryConds
  // and/or FF incoming transitions, returning fallthrough exit expressions.
  // Compliance scenarios: sequential steps & wait-free control flow (040-049)
  // @req NSX-6.4-040
  // @req NSX-6.4-041
  // @req NSX-6.4-042
  // @req NSX-6.4-043
  // @req NSX-6.4-044
  // @req NSX-6.4-045
  // @req NSX-6.4-046
  // @req NSX-6.4-047
  // @req NSX-6.4-048
  // @req NSX-6.4-049
  // Compliance scenarios: seq loops & nested sequential composition (050-059)
  // @req NSX-6.4-050
  // @req NSX-6.4-051
  // @req NSX-6.4-052
  // @req NSX-6.4-053
  // @req NSX-6.4-054
  // @req NSX-6.4-055
  // @req NSX-6.4-056
  // @req NSX-6.4-057
  // @req NSX-6.4-058
  // @req NSX-6.4-059
  // Compliance scenarios: labels/goto/finish in seq (060-067)
  // @req NSX-6.4-060
  // @req NSX-6.4-061
  // @req NSX-6.4-062
  // @req NSX-6.4-063
  // @req NSX-6.4-064
  // @req NSX-6.4-065
  // @req NSX-6.4-066
  // @req NSX-6.4-067
  // Compliance scenarios: reset/edge options & init behavior (6.5-001..006)
  // @req NSX-6.5-001
  // @req NSX-6.5-002
  // @req NSX-6.5-003
  // @req NSX-6.5-004
  // @req NSX-6.5-005
  // @req NSX-6.5-006
  std::vector<std::shared_ptr<CoreExpr>> buildSeqChain(
      const std::vector<const StmtAST *> &items, unsigned scopeId,
      const std::vector<CondTerm> &outerConds, const GuardPathKey &outerPath,
      bool isDeadBranch, SeqScopeCtx &sctx,
      std::vector<std::shared_ptr<CoreExpr>> combEntryConds,
      std::vector<std::shared_ptr<CoreExpr>> ffIncoming,
      bool isTopEntryChain) {
    for (size_t idx = 0; idx < items.size(); ++idx) {
      const StmtAST *st = items[idx];
      if (!st)
        continue;
      if (st->kind == StmtAST::Kind::Decl) {
        if (st->declItem.kind == DeclItemAST::Kind::LabelName) {
          addReq("NSX-3.3-006");
        }
        diag_.error("E2001", "parse", st->loc,
                    "internal declaration in 'seq' must appear before position labels and statements");
        registerDeclItem(st->declItem, scopeId);
        continue;
      }
      if (st->kind == StmtAST::Kind::LabelDef) {
        // @req NSX-3.3-006
        // @req NSX-3.3-020
        addReq("NSX-3.3-006");
        addReq("NSX-3.3-020");
        if (!sctx.labelDeclLocs.count(st->lhsName)) {
          diag_.error("E4021", "sema", st->loc,
                      "position label '" + st->lhsName +
                          "' must be declared with 'label_name' before definition");
        } else if (!sctx.definedLabels.insert(st->lhsName).second) {
          diag_.error("E4020", "sema", st->loc,
                      "duplicate position label definition '" + st->lhsName + "'");
        } else {
          // Attach this label name to the next step allocated in this chain
          sctx.labelStepWire[st->lhsName] = "__pending__";
        }
        continue;
      }

      std::vector<std::string> attachedLabels;
      for (const auto &lbl : sctx.declaredLabels) {
        auto it = sctx.labelStepWire.find(lbl);
        if (it != sctx.labelStepWire.end() && it->second == "__pending__")
          attachedLabels.push_back(lbl);
      }

      if (st->kind == StmtAST::Kind::While) {
        // @req NSX-3.3-022
        // @req NSX-3.3-024
        // @req NSX-3.3-026
        // @req NSX-3.3-027
        // @req NSX-3.3-028
        // @req NSX-3.3-029
        // @req NSX-3.3-030
        addReq("NSX-3.3-022");
        addReqOnce("NSX-3.3-024");
        addReq("NSX-3.3-026");
        addReq("NSX-3.3-027");
        addReq("NSX-3.3-028");
        addReq("NSX-3.3-029");
        addReq("NSX-3.3-030");

        std::string w0FF = allocCtrlReg("__seq_while_w0", st->loc, scopeId, 1, "0",
                                        !sctx.isSimInit, sctx.isSimInit);
        size_t w0FFIdx = seqStepFFs_.size();
        seqStepFFs_.push_back(SeqStepFFInfo{
            w0FF, sctx.ownerProcFq, isTopEntryChain && idx == 0 && sctx.isProcOwned,
            ffIncoming, st->loc});
        for (const auto &lbl : attachedLabels)
          sctx.labelStepWire[lbl] = std::to_string(w0FFIdx);

        std::string w0ActW = allocCtrlWire("__seq_while_act0", st->loc, scopeId, 1);
        std::vector<std::shared_ptr<CoreExpr>> w0Terms;
        w0Terms.push_back(makeRegRef(w0FF, st->loc, 1));
        for (const auto &ce : combEntryConds)
          w0Terms.push_back(ce);
        addDirectCombWrite(w0ActW, makeOrList(w0Terms, st->loc), st->loc);
        combEntryConds.clear();
        ffIncoming.clear();

        auto w0ActExpr = makeWireRef(w0ActW, st->loc, 1);
        analyzeExpr(st->cond.get(), /*inConcat=*/false, scopeId);
        // Side effects in condition happen whenever loop check is active? Eval condition value:
        auto cInfo = getCachedInfo(st->cond.get(), scopeId);
        unsigned cw = (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : cInfo.w.s;
        auto condBool = toBool1(lowerExpr(st->cond.get(), scopeId, cw), st->cond->loc);

        auto exitOnFalse = makeLogicAnd(w0ActExpr, makeLogicNot(condBool, st->loc), st->loc);
        auto enterBody0 = makeLogicAnd(w0ActExpr, condBool, st->loc);

        std::vector<const StmtAST *> bodyItems;
        for (const auto &bs : st->stmts)
          bodyItems.push_back(bs.get());

        if (bodyItems.size() <= 1) {
          // @req NSX-3.3-025
          addReqOnce("NSX-3.3-025");
          // Single-step while body: executes on enterBody0, loops back to w0FF
          std::vector<std::shared_ptr<CoreExpr>> b1Comb = {enterBody0};
          auto b1Exits = buildSeqChain(bodyItems, scopeId, outerConds, outerPath,
                                       isDeadBranch, sctx, b1Comb, {}, false);
          for (const auto &ex : b1Exits)
            seqStepFFs_[w0FFIdx].nextExprs.push_back(ex);
          ffIncoming = {exitOnFalse};
        } else {
          // Multi-step while body (B_0 .. B_{K-1})
          std::vector<const StmtAST *> headItem = {bodyItems[0]};
          auto afterB0 = buildSeqChain(headItem, scopeId, outerConds, outerPath,
                                       isDeadBranch, sctx, {enterBody0}, {}, false);
          std::vector<const StmtAST *> restItems(bodyItems.begin() + 1,
                                                 bodyItems.begin() + (bodyItems.size() - 1));
          auto beforeLast = buildSeqChain(restItems, scopeId, outerConds, outerPath,
                                          isDeadBranch, sctx, {}, afterB0, false);
          std::vector<const StmtAST *> lastItem = {bodyItems.back()};
          auto afterLast = buildSeqChain(lastItem, scopeId, outerConds, outerPath,
                                         isDeadBranch, sctx, {}, beforeLast, false);

          std::set<std::string> condRegs;
          collectExprRegReads(st->cond.get(), scopeId, condRegs);
          bool writesCondReg = stmtWritesAnyRegInSet(bodyItems.back(), scopeId, condRegs);

          std::vector<std::shared_ptr<CoreExpr>> nextExits = {exitOnFalse};
          if (!writesCondReg) {
            for (const auto &ex : afterLast) {
              seqStepFFs_[w0FFIdx].nextExprs.push_back(
                  makeLogicAnd(ex, condBool, st->loc));
              nextExits.push_back(
                  makeLogicAnd(ex, makeLogicNot(condBool, st->loc), st->loc));
            }
          } else {
            for (const auto &ex : afterLast)
              seqStepFFs_[w0FFIdx].nextExprs.push_back(ex);
          }
          ffIncoming = std::move(nextExits);
        }
        continue;
      }

      if (st->kind == StmtAST::Kind::For) {
        // Loop control sequencing:
        // @req NSX-3.3-022
        // @req NSX-3.3-031
        // @req NSX-3.3-032
        // Loop entry/exit & iteration steps:
        // @req NSX-3.3-033
        // @req NSX-3.3-034
        // @req NSX-3.3-035
        // Update & infinite-loop variants:
        // @req NSX-3.3-036
        // @req NSX-3.3-037
        // @req NSX-3.3-038
        // @req NSX-3.3-039
        // @req NSX-3.3-044
        addReq("NSX-3.3-031");
        addReq("NSX-3.3-032");
        addReq("NSX-3.3-033");
        addReqOnce("NSX-3.3-034");
        addReq("NSX-3.3-035");
        addReq("NSX-3.3-036");
        addReqOnce("NSX-3.3-044");

        // Step S_init (always 1 step)
        bool needInitFF = sctx.isProcOwned || !ffIncoming.empty() || !attachedLabels.empty() ||
                          !(isTopEntryChain && idx == 0);
        std::string initActW = allocCtrlWire("__seq_for_init", st->loc, scopeId, 1);
        if (needInitFF) {
          std::string initFF = allocCtrlReg("__seq_for_initff", st->loc, scopeId, 1, "0",
                                            !sctx.isSimInit, sctx.isSimInit);
          size_t initFFIdx = seqStepFFs_.size();
          seqStepFFs_.push_back(SeqStepFFInfo{
              initFF, sctx.ownerProcFq, isTopEntryChain && idx == 0 && sctx.isProcOwned,
              ffIncoming, st->loc});
          for (const auto &lbl : attachedLabels)
            sctx.labelStepWire[lbl] = std::to_string(initFFIdx);
          std::vector<std::shared_ptr<CoreExpr>> terms = {makeRegRef(initFF, st->loc, 1)};
          for (const auto &ce : combEntryConds)
            terms.push_back(ce);
          addDirectCombWrite(initActW, makeOrList(terms, st->loc), st->loc);
        } else {
          addDirectCombWrite(initActW, makeOrList(combEntryConds, st->loc), st->loc);
        }
        combEntryConds.clear();
        ffIncoming.clear();

        auto initActExpr = makeWireRef(initActW, st->loc, 1);
        // Elaborate for_initializers in parallel under initActW
        // @req NSX-3.3-040
        // @req NSX-3.3-041
        if (!st->forInits.empty()) {
          addReqOnce("NSX-3.3-040");
          addReqOnce("NSX-3.3-041");
        }
        {
          std::vector<CondTerm> ic = outerConds;
          ic.push_back(CondTerm{nullptr, scopeId, initActW, false, false, nullptr});
          GuardPathKey ik = outerPath;
          ik.push_back({nextStmtId_++, 0});
          for (const auto &fi : st->forInits) {
            if (!fi.isAssign) {
              // @req NSX-3.3-042
              // @req NSX-3.3-043
              addReqOnce("NSX-3.3-042");
              addReqOnce("NSX-3.3-043");
            }
            analyzeExpr(fi.expr.get(), /*inConcat=*/false, scopeId);
            collectExprSideEffects(fi.expr.get(), scopeId, ic, ik, isDeadBranch);
            if (fi.isAssign) {
              std::string rFq = qualify(scopeId, fi.name);
              auto rit = syms_.find(rFq);
              if (rit == syms_.end()) {
                diag_.error("E4021", "sema", fi.loc,
                            "undeclared loop variable '" + fi.name + "' in 'for' init");
              } else if (rit->second.kind != SymbolEntry::Kind::Reg) {
                diag_.error("E4012", "sema", fi.loc,
                            "'for' initializer target '" + fi.name + "' must be a register");
              } else {
                RawGuardedStmt gs;
                gs.conds = ic;
                gs.pathKey = ik;
                gs.dead = isDeadBranch;
                gs.rhs = fi.expr.get();
                gs.rhsScopeId = scopeId;
                gs.loc = fi.loc;
                combDeps_.try_emplace(rFq);
                regWrites_[rFq].push_back(std::move(gs));
              }
            }
          }
        }

        // Step S_loop_0 (condition check + entry to B_0)
        std::string loop0FF = allocCtrlReg("__seq_for_l0", st->loc, scopeId, 1, "0",
                                           !sctx.isSimInit, sctx.isSimInit);
        size_t loop0FFIdx = seqStepFFs_.size();
        seqStepFFs_.push_back(SeqStepFFInfo{loop0FF, sctx.ownerProcFq, false, {initActExpr}, st->loc});
        auto loop0ActExpr = makeRegRef(loop0FF, st->loc, 1);

        std::shared_ptr<CoreExpr> condExpr;
        if (st->cond) {
          analyzeExpr(st->cond.get(), /*inConcat=*/false, scopeId);
          auto cInfo = getCachedInfo(st->cond.get(), scopeId);
          unsigned cw = (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : cInfo.w.s;
          condExpr = toBool1(lowerExpr(st->cond.get(), scopeId, cw), st->cond->loc);
        } else {
          addReq("NSX-3.3-038");
          addReq("NSX-3.3-039");
          condExpr = makeConst(1, llvm::APInt(256, 1), st->loc);
        }

        auto exitFalseExpr = makeLogicAnd(loop0ActExpr, makeLogicNot(condExpr, st->loc), st->loc);
        auto bodyEnterExpr = makeLogicAnd(loop0ActExpr, condExpr, st->loc);

        std::vector<const StmtAST *> bodyItems;
        for (const auto &bs : st->stmts)
          bodyItems.push_back(bs.get());

        // Helper to emit update and compute post-update transitions
        auto emitUpdateAndLoopBack = [&](const std::vector<std::shared_ptr<CoreExpr>> &triggerExprs,
                                         std::vector<std::shared_ptr<CoreExpr>> &outExits) {
          auto trig = makeOrList(triggerExprs, st->loc);
          if (!st->forUpdateStmt) {
            seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
            return;
          }
          std::vector<CondTerm> uc = outerConds;
          uc.push_back(CondTerm{nullptr, scopeId, "", false, false, trig});
          GuardPathKey uk = outerPath;
          uk.push_back({nextStmtId_++, 0});
          collectStmt(st->forUpdateStmt.get(), scopeId, uc, uk, isDeadBranch, false);

          if (st->forUpdateStmt->kind == StmtAST::Kind::IncDec && st->cond) {
            const ExprAST *incE = st->forUpdateStmt->incDecExpr.get();
            std::string rFq = qualify(scopeId, incE->name);
            auto rit = syms_.find(rFq);
            if (rit != syms_.end() && rit->second.kind == SymbolEntry::Kind::Reg) {
              int delta = (incE->incDecOp == IncDecKind::PreInc ||
                           incE->incDecOp == IncDecKind::PostInc)
                              ? 1
                              : -1;
              auto nextCond = cloneWithRegIncDecSubst(condExpr, rFq, delta, rit->second.width);
              addReq("NSX-3.3-037");
              seqStepFFs_[loop0FFIdx].nextExprs.push_back(
                  makeLogicAnd(trig, nextCond, st->loc));
              outExits.push_back(
                  makeLogicAnd(trig, makeLogicNot(nextCond, st->loc), st->loc));
              return;
            }
          }
          seqStepFFs_[loop0FFIdx].nextExprs.push_back(trig);
        };

        std::vector<std::shared_ptr<CoreExpr>> loopExits;
        if (st->cond)
          loopExits.push_back(exitFalseExpr);

        bool lastHasGoto = !bodyItems.empty() && stmtMayJumpSeqLabel(bodyItems.back(), sctx);
        std::vector<std::shared_ptr<CoreExpr>> lastExits;
        if (bodyItems.size() <= 1) {
          lastExits = buildSeqChain(bodyItems, scopeId, outerConds, outerPath,
                                    isDeadBranch, sctx, {bodyEnterExpr}, {}, false);
        } else {
          std::vector<const StmtAST *> firstItem = {bodyItems[0]};
          auto afterB0 = buildSeqChain(firstItem, scopeId, outerConds, outerPath,
                                       isDeadBranch, sctx, {bodyEnterExpr}, {}, false);
          std::vector<const StmtAST *> midAndLast(bodyItems.begin() + 1, bodyItems.end());
          lastExits = buildSeqChain(midAndLast, scopeId, outerConds, outerPath,
                                    isDeadBranch, sctx, {}, afterB0, false);
        }

        if (!lastHasGoto) {
          emitUpdateAndLoopBack(lastExits, loopExits);
        } else {
          addReq("NSX-3.3-044");
          if (!st->forUpdateStmt) {
            for (const auto &ex : lastExits)
              seqStepFFs_[loop0FFIdx].nextExprs.push_back(ex);
          } else {
            // Dedicated S_update step when conditional goto in last step was not taken
            std::string updFF = allocCtrlReg("__seq_for_upd", st->loc, scopeId, 1, "0",
                                             !sctx.isSimInit, sctx.isSimInit);
            seqStepFFs_.push_back(SeqStepFFInfo{updFF, sctx.ownerProcFq, false, lastExits, st->loc});
            emitUpdateAndLoopBack({makeRegRef(updFF, st->loc, 1)}, loopExits);
          }
        }
        ffIncoming = std::move(loopExits);
        continue;
      }

      if (st->kind == StmtAST::Kind::SimDelay) {
        if (!decl_.isSimulation) {
          addReq("NSX-6.3-027");
          addReq("NSX-6.3-032");
          diag_.error("E5001", "sema", st->loc,
                      "'_delay' requires 'declare ... simulation'");
          continue;
        }
        // @req NSX-6.3-024
        // @req NSX-6.3-025
        // @req NSX-6.3-026
        addReq("NSX-6.3-024");
        addReq("NSX-6.3-025");
        addReq("NSX-6.3-026");
        auto dv = evalConstIntExpr(st->cond.get(), scopeId);
        if (!dv || *dv < 0 || *dv > 1000000) {
          diag_.error("E4010", "sema", st->loc,
                      "'_delay' argument must be a non-negative constant integer");
          continue;
        }
        int64_t nCyc = *dv;
        if (nCyc == 0)
          continue;
        std::vector<std::shared_ptr<CoreExpr>> delayIn = std::move(ffIncoming);
        for (const auto &ce : combEntryConds)
          delayIn.push_back(ce);
        ffIncoming.clear();
        combEntryConds.clear();
        if (nCyc <= 32) {
          for (int64_t k = 0; k < nCyc; ++k) {
            std::string dff = allocCtrlReg("__seq_delay", st->loc, scopeId, 1,
                                           "0", !sctx.isSimInit, sctx.isSimInit);
            seqStepFFs_.push_back(SeqStepFFInfo{
                dff, sctx.ownerProcFq, false, std::move(delayIn), st->loc});
            delayIn = {makeRegRef(dff, st->loc, 1)};
          }
          ffIncoming = std::move(delayIn);
        } else {
          std::string cntReg = allocCtrlReg("__seq_delay_cnt", st->loc, scopeId,
                                            32, "0", !sctx.isSimInit, sctx.isSimInit);
          auto cntRef = makeRegRef(cntReg, st->loc, 32);
          auto startE = makeOrList(delayIn, st->loc);
          auto oneC = makeConst(32, llvm::APInt(256, 1), st->loc);
          auto zeroC = makeConst(32, llvm::APInt(256, 0), st->loc);
          auto isZero = std::make_shared<CoreExpr>();
          isZero->kind = CoreExpr::Kind::Cmp;
          isZero->width = 1;
          isZero->opAttr = "eq";
          isZero->loc = st->loc;
          isZero->args = {cntRef, zeroC};
          auto isOne = std::make_shared<CoreExpr>();
          isOne->kind = CoreExpr::Kind::Cmp;
          isOne->width = 1;
          isOne->opAttr = "eq";
          isOne->loc = st->loc;
          isOne->args = {cntRef, oneC};
          auto decVal = std::make_shared<CoreExpr>();
          decVal->kind = CoreExpr::Kind::Sub;
          decVal->width = 32;
          decVal->loc = st->loc;
          decVal->args = {cntRef, oneC};
          auto loadVal = makeConst(32, llvm::APInt(256, static_cast<uint64_t>(nCyc)), st->loc);
          auto loadEn = makeLogicAnd(startE, isZero, st->loc);
          auto runEn = makeLogicNot(isZero, st->loc);
          auto nxtMux = std::make_shared<CoreExpr>();
          nxtMux->kind = CoreExpr::Kind::Mux;
          nxtMux->width = 32;
          nxtMux->loc = st->loc;
          nxtMux->args = {loadEn, loadVal, decVal};
          RawGuardedStmt gs;
          gs.loc = st->loc;
          gs.conds.push_back(CondTerm{nullptr, scopeId, "", false, false,
                                      makeLogicOr(loadEn, runEn, st->loc)});
          gs.preLoweredRhs = std::move(nxtMux);
          regWrites_[cntReg].push_back(std::move(gs));
          ffIncoming = {std::move(isOne)};
        }
        continue;
      }

      // Standard 1-step item inside seq
      // @req NSX-3.3-003
      // @req NSX-3.3-004
      // @req NSX-3.3-005
      addReq("NSX-3.3-003");
      addReq("NSX-3.3-004");
      addReq("NSX-3.3-005");
      if (st->kind == StmtAST::Kind::EmptyStep) {
        // @req NSX-3.3-018
        addReq("NSX-3.3-018");
      }
      if (st->kind == StmtAST::Kind::Block) {
        // @req NSX-3.3-007
        addReq("NSX-3.3-007");
      }
      if (st->kind == StmtAST::Kind::If) {
        // @req NSX-3.3-008
        addReqOnce("NSX-3.3-008");
      }
      if (st->kind == StmtAST::Kind::Alt || st->kind == StmtAST::Kind::Any) {
        // @req NSX-3.3-016
        // @req NSX-3.3-017
        addReq("NSX-3.3-016");
        addReq("NSX-3.3-017");
      }
      if (st->kind == StmtAST::Kind::Goto) {
        // @req NSX-3.3-021
        addReqOnce("NSX-3.3-021");
      }

      bool isPureEntry = (isTopEntryChain && idx == 0 && !sctx.isProcOwned &&
                          ffIncoming.empty() && attachedLabels.empty());
      std::string stepActW = allocCtrlWire("__seq_step", st->loc, scopeId, 1);
      if (isPureEntry) {
        addDirectCombWrite(stepActW, makeOrList(combEntryConds, st->loc), st->loc);
      } else {
        std::string stepFF = allocCtrlReg("__seq_stepff", st->loc, scopeId, 1, "0",
                                          !sctx.isSimInit, sctx.isSimInit);
        size_t ffIdx = seqStepFFs_.size();
        seqStepFFs_.push_back(SeqStepFFInfo{
            stepFF, sctx.ownerProcFq, isTopEntryChain && idx == 0 && sctx.isProcOwned,
            ffIncoming, st->loc});
        for (const auto &lbl : attachedLabels)
          sctx.labelStepWire[lbl] = std::to_string(ffIdx);
        std::vector<std::shared_ptr<CoreExpr>> terms = {makeRegRef(stepFF, st->loc, 1)};
        for (const auto &ce : combEntryConds)
          terms.push_back(ce);
        addDirectCombWrite(stepActW, makeOrList(terms, st->loc), st->loc);
      }
      combEntryConds.clear();
      ffIncoming.clear();

      std::string prevStepWire = sctx.currentStepBaseWireFq;
      auto prevExitGotos = std::move(sctx.currentStepExitGotos);
      bool prevUncondGoto = sctx.currentStepUncondGoto;
      bool prevHasWait = sctx.currentStepHasProcWait;
      auto prevWaitGuard = sctx.currentStepProcWaitGuard;
      std::string prevWaitCallee = std::move(sctx.currentStepProcCalleeFq);

      sctx.currentStepBaseWireFq = stepActW;
      sctx.currentStepExitGotos.clear();
      sctx.currentStepUncondGoto = false;
      sctx.currentStepHasProcWait = false;
      sctx.currentStepProcWaitGuard = nullptr;
      sctx.currentStepProcCalleeFq.clear();

      std::vector<CondTerm> stepConds = outerConds;
      stepConds.push_back(CondTerm{nullptr, scopeId, stepActW, false, false, nullptr});
      GuardPathKey stepPath = outerPath;
      stepPath.push_back({nextStmtId_++, 0});
      collectStmt(st, scopeId, stepConds, stepPath, isDeadBranch, /*allowFunc=*/false);

      if (sctx.currentStepHasProcWait && !sctx.currentStepProcCalleeFq.empty()) {
        auto actE = makeWireRef(stepActW, st->loc, 1);
        auto wGuard = sctx.currentStepProcWaitGuard
                          ? sctx.currentStepProcWaitGuard
                          : makeConst(1, llvm::APInt(256, 1), st->loc);
        auto enterWait = makeLogicAnd(actE, wGuard, st->loc);
        std::string waitFF = allocCtrlReg("__seq_pwait", st->loc, scopeId, 1, "0",
                                          !sctx.isSimInit, sctx.isSimInit);
        procWaitFFs_.push_back(
            ProcWaitFFInfo{waitFF, sctx.currentStepProcCalleeFq, enterWait, st->loc});
        const auto &calleePr = procs_.at(sctx.currentStepProcCalleeFq);
        auto resumeComb = makeLogicAnd(
            makeRegRef(waitFF, st->loc, 1),
            makeWireRef(calleePr.finishWireFq, st->loc, 1), st->loc);
        combEntryConds.push_back(std::move(resumeComb));
        if (!(sctx.currentStepProcWaitGuard &&
              sctx.currentStepProcWaitGuard->kind == CoreExpr::Kind::Const &&
              sctx.currentStepProcWaitGuard->hexVal == "1")) {
          ffIncoming.push_back(
              makeLogicAnd(actE, makeLogicNot(wGuard, st->loc), st->loc));
        }
      } else if (!sctx.currentStepUncondGoto) {
        auto actE = makeWireRef(stepActW, st->loc, 1);
        if (sctx.currentStepExitGotos.empty()) {
          ffIncoming.push_back(actE);
        } else {
          auto notAnyGoto =
              makeLogicNot(makeOrList(sctx.currentStepExitGotos, st->loc), st->loc);
          ffIncoming.push_back(makeLogicAnd(actE, notAnyGoto, st->loc));
        }
      }

      sctx.currentStepBaseWireFq = std::move(prevStepWire);
      sctx.currentStepExitGotos = std::move(prevExitGotos);
      sctx.currentStepUncondGoto = prevUncondGoto;
      sctx.currentStepHasProcWait = prevHasWait;
      sctx.currentStepProcWaitGuard = std::move(prevWaitGuard);
      sctx.currentStepProcCalleeFq = std::move(prevWaitCallee);
    }

    // Return combined outputs for the enclosing construct
    std::vector<std::shared_ptr<CoreExpr>> res = ffIncoming;
    for (const auto &ce : combEntryConds)
      res.push_back(ce);
    return res;
  }

  void collectStmt(const StmtAST *st, unsigned scopeId,
                   std::vector<CondTerm> &condStack, GuardPathKey &pathKey,
                   bool isDeadBranch, bool allowFunc, bool isRegionBody = false) {
    if (!st)
      return;
    if (st->kind == StmtAST::Kind::EmptyStep) {
      return;
    }
    if (st->kind == StmtAST::Kind::Generate) {
      // @req NSX-5.2-001
      // @req NSX-5.2-002
      // @req NSX-5.2-003
      addReq("NSX-5.2-001");
      addReq("NSX-5.2-002");
      addReq("NSX-5.2-003");
      // Compile-time unrolling & integer/variable carry-over
      // @req NSX-5.2-004
      // @req NSX-5.2-005
      // @req NSX-5.2-008
      // @req NSX-5.2-009
      addReq("NSX-5.2-004");
      addReq("NSX-5.2-005");
      addReqOnce("NSX-5.2-008");
      addReqOnce("NSX-5.2-009");
      std::string idxFq = qualify(scopeId, st->lhsName);
      auto it = syms_.find(idxFq);
      if (it == syms_.end()) {
        diag_.error("E4021", "sema", st->lhsLoc,
                    "undeclared index identifier '" + st->lhsName + "' in 'generate'");
        return;
      }
      if (it->second.kind != SymbolEntry::Kind::Integer) {
        diag_.error("E4012", "sema", st->lhsLoc,
                    "'generate' index variable '" + st->lhsName +
                        "' must be declared as 'integer'");
        return;
      }
      auto analyzeElabNoCascade = [&](const ExprAST *ex) {
        size_t baseDiag = diag_.diags.size();
        auto info = analyzeExpr(ex, /*inConcat=*/false, scopeId);
        if (info.kind != ExprEvalInfo::Kind::UnsizedInt &&
            diag_.diags.size() > baseDiag) {
          diag_.diags.erase(
              std::remove_if(diag_.diags.begin() + static_cast<ptrdiff_t>(baseDiag),
                             diag_.diags.end(),
                             [](const Diagnostic &d) {
                               return d.code == "E4018" || d.code == "E4016";
                             }),
              diag_.diags.end());
          diag_.hasError = !diag_.diags.empty();
        }
        return info;
      };
      auto &idxSym = it->second;
      auto initInfo = analyzeElabNoCascade(st->rhs.get());
      if (initInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
        // @req NSX-5.3-011
        addReq("NSX-5.3-011");
        diag_.error("E3002", "sema", st->rhs ? st->rhs->loc : st->loc,
                    "'generate' initializer must evaluate at elaboration time");
        return;
      }
      if (!isDeadBranch) {
        idxSym.intHasVal = true;
        idxSym.intAssignedByStmt = true;
        idxSym.intVal = static_cast<int32_t>(initInfo.intVal.trunc(32).getSExtValue());
        ++elabEpoch_;
      }
      const unsigned kMaxGenIters = 10000;
      unsigned iterCount = 0;
      while (true) {
        auto condInfo = analyzeElabNoCascade(st->cond.get());
        if (condInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
          addReq("NSX-5.3-011");
          diag_.error("E3002", "sema", st->cond ? st->cond->loc : st->loc,
                      "'generate' condition must be computable at elaboration time");
          return;
        }
        if (condInfo.intVal.isZero())
          break;
        if (iterCount >= kMaxGenIters) {
          // @req NSX-5.3-010
          addReq("NSX-5.3-010");
          diag_.error("E3001", "sema", st->loc,
                      "'generate' loop exceeded maximum iteration limit (10000)");
          return;
        }
        ++iterCount;
        // @req NSX-5.2-006
        // @req NSX-5.2-007
        addReqOnce("NSX-5.2-006");
        addReqOnce("NSX-5.2-007");
        collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                    isDeadBranch, allowFunc, isRegionBody);
        const StmtAST *upd = st->forUpdateStmt.get();
        if (upd && upd->kind == StmtAST::Kind::IncDec && upd->incDecExpr) {
          std::string uFq = qualify(scopeId, upd->incDecExpr->name);
          auto uit = syms_.find(uFq);
          if (uit == syms_.end() || uit->second.kind != SymbolEntry::Kind::Integer ||
              !uit->second.intHasVal) {
            diag_.error("E3002", "sema", upd->loc,
                        "invalid 'generate' increment/decrement update target");
            return;
          }
          if (!isDeadBranch) {
            int32_t delta = (upd->incDecExpr->incDecOp == IncDecKind::PreInc ||
                             upd->incDecExpr->incDecOp == IncDecKind::PostInc)
                                ? 1
                                : -1;
            uit->second.intVal = static_cast<int32_t>(
                static_cast<uint32_t>(uit->second.intVal) +
                static_cast<uint32_t>(delta));
            ++elabEpoch_;
          }
        } else if (upd && upd->kind == StmtAST::Kind::Assign) {
          std::string uFq = qualify(scopeId, upd->lhsName);
          auto uit = syms_.find(uFq);
          if (uit == syms_.end() || uit->second.kind != SymbolEntry::Kind::Integer) {
            diag_.error("E3002", "sema", upd->loc,
                        "'generate' update target must be declared 'integer'");
            return;
          }
          auto uInfo = analyzeElabNoCascade(upd->rhs.get());
          if (uInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
            diag_.error("E3002", "sema", upd->rhs ? upd->rhs->loc : upd->loc,
                        "'generate' update expression must be computable at elaboration time");
            return;
          }
          if (!isDeadBranch) {
            uit->second.intHasVal = true;
            uit->second.intAssignedByStmt = true;
            uit->second.intVal =
                static_cast<int32_t>(uInfo.intVal.trunc(32).getSExtValue());
            ++elabEpoch_;
          }
        } else {
          diag_.error("E3002", "sema", st->loc, "invalid 'generate' update clause");
          return;
        }
        if (isDeadBranch)
          break;
      }
      return;
    }
    if (st->kind == StmtAST::Kind::SimInit) {
      if (!decl_.isSimulation) {
        addReq("NSX-1.2-022");
        addReq("NSX-6.3-027");
        addReq("NSX-6.3-032");
        diag_.error("E5001", "sema", st->loc,
                    "'_init' requires 'declare ... simulation'");
        return;
      }
      // @req NSX-6.3-021
      // @req NSX-6.3-022
      // @req NSX-6.3-023
      addReq("NSX-6.3-021");
      addReq("NSX-6.3-022");
      addReq("NSX-6.3-023");
      if (!allowFunc || !currentFuncFq_.empty() || !currentProcFq_.empty() ||
          inSeqDepth_ > 0) {
        diag_.error("E4012", "sema", st->loc,
                    "'_init' is only permitted at module top level");
        return;
      }
      const StmtAST *blk = st->thenBranch.get();
      if (!blk || blk->stmts.empty())
        return;
      std::string pre0 = allocCtrlReg("__init_pre0", st->loc, scopeId, 1, "0", false, true);
      std::string pre1 = allocCtrlReg("__init_pre1", st->loc, scopeId, 1, "0", false, true);
      std::string step0 = allocCtrlReg("__init_s0", st->loc, scopeId, 1, "0", false, true);
      addUncondCtrlRegWrite(pre0, makeConst(1, llvm::APInt(256, 1), st->loc), st->loc);
      addUncondCtrlRegWrite(pre1, makeRegRef(pre0, st->loc, 1), st->loc);
      addUncondCtrlRegWrite(
          step0,
          makeLogicAnd(makeRegRef(pre0, st->loc, 1),
                       makeLogicNot(makeRegRef(pre1, st->loc, 1), st->loc),
                       st->loc),
          st->loc);

      SeqScopeCtx sctx;
      sctx.scopeId = scopeId;
      sctx.isSimInit = true;
      SeqScopeCtx *prevSeqCtx = activeSeqCtx_;
      activeSeqCtx_ = &sctx;
      bool prevInInit = inSimInit_;
      inSimInit_ = true;
      ++inSeqDepth_;
      std::vector<const StmtAST *> items;
      for (const auto &s : blk->stmts)
        items.push_back(s.get());
      buildSeqChain(items, scopeId, condStack, pathKey, isDeadBranch, sctx,
                    {makeRegRef(step0, st->loc, 1)}, {}, /*isTopEntryChain=*/true);
      --inSeqDepth_;
      inSimInit_ = prevInInit;
      activeSeqCtx_ = prevSeqCtx;
      return;
    }
    if (st->kind == StmtAST::Kind::SimDelay) {
      if (!decl_.isSimulation) {
        addReq("NSX-6.3-027");
        addReq("NSX-6.3-032");
        diag_.error("E5001", "sema", st->loc,
                    "'_delay' requires 'declare ... simulation'");
        return;
      }
      diag_.error("E4012", "sema", st->loc,
                  "'_delay' is only permitted inside '_init' or 'seq'");
      return;
    }
    if (st->kind == StmtAST::Kind::ReadMem) {
      // @req NSX-6.3-013
      // @req NSX-6.3-014
      // @req NSX-6.3-015
      // @req NSX-6.3-034
      addReq(st->lhsName == "readmemb" ? "NSX-6.3-013" : "NSX-6.3-014");
      if (st->simArgs.size() < 2)
        return;
      std::string fname;
      const ExprAST *fArg = st->simArgs[0].get();
      if (fArg->kind == ExprAST::Kind::StringLit) {
        fname = fArg->name;
      } else if (fArg->kind == ExprAST::Kind::Ident) {
        auto pit = scopes_[scopeId].paramStrs.find(fArg->name);
        if (pit != scopes_[scopeId].paramStrs.end() && pit->second.has_value()) {
          fname = *pit->second;
        } else {
          diag_.error("E5003", "sema", fArg->loc,
                      "expected memory file name string in '_" + st->lhsName + "'");
          return;
        }
      } else {
        diag_.error("E5003", "sema", fArg->loc,
                    "expected memory file name string in '_" + st->lhsName + "'");
        return;
      }
      const ExprAST *mArg = st->simArgs[1].get();
      if (mArg->kind != ExprAST::Kind::Ident) {
        addReq("NSX-6.3-015");
        addReq("NSX-6.3-034");
        diag_.error("E5003", "sema", mArg->loc,
                    "target of '_" + st->lhsName + "' must be a declared 'mem'");
        return;
      }
      std::string mFq = qualify(scopeId, mArg->name);
      auto mit = syms_.find(mFq);
      if (mit == syms_.end() || mit->second.kind != SymbolEntry::Kind::Mem) {
        addReq("NSX-6.3-015");
        addReq("NSX-6.3-034");
        diag_.error("E5003", "sema", mArg->loc,
                    "'" + mArg->name + "' is not a 'mem' in '_" + st->lhsName + "'");
        return;
      }
      int64_t startIdx = 0;
      int64_t endIdx = -1;
      if (st->simArgs.size() >= 3) {
        auto sv = evalConstIntExpr(st->simArgs[2].get(), scopeId);
        if (!sv || *sv < 0) {
          diag_.error("E4010", "sema", st->simArgs[2]->loc,
                      "invalid start index in '_" + st->lhsName + "'");
          return;
        }
        startIdx = *sv;
      }
      if (st->simArgs.size() >= 4) {
        auto ev = evalConstIntExpr(st->simArgs[3].get(), scopeId);
        if (!ev || *ev < startIdx) {
          diag_.error("E4010", "sema", st->simArgs[3]->loc,
                      "invalid end index in '_" + st->lhsName + "'");
          return;
        }
        endIdx = *ev;
      }
      if (!isDeadBranch) {
        // @req NSX-6.3-016
        addReq("NSX-6.3-016");
        loadReadMemFile(fname, st->loc.file, st->lhsName == "readmemb",
                        mit->second, startIdx, endIdx, st->loc);
      }
      return;
    }
    if (st->kind == StmtAST::Kind::SimTask) {
      // Simulation tasks on clock edge:
      // @req NSX-6.2-010
      // @req NSX-6.2-011
      // @req NSX-6.3-004
      addReq("NSX-6.2-010");
      addReqOnce("NSX-6.2-011");
      addReq("NSX-6.3-004");
      // Compliance scenarios: sim task formatting, _finish/_stop & ordering (102-107)
      // @req NSX-6.3-010
      // @req NSX-6.3-012
      // @req NSX-6.3-028
      // Order independence of simultaneous display/finish:
      // @req NSX-6.3-029
      // @req NSX-6.3-030
      // @req NSX-6.3-031
      // Simulation-only task conformance cases:
      // @req NSX-6.4-102
      // @req NSX-6.4-103
      // @req NSX-6.4-104
      // @req NSX-6.4-105
      // @req NSX-6.4-106
      // @req NSX-6.4-107
      if (st->lhsName == "display") {
        // @req NSX-6.3-005
        // @req NSX-6.3-037
        addReqOnce("NSX-6.3-005");
        if (!regOrder_.empty())
          addReqOnce("NSX-6.3-037");
      } else if (st->lhsName == "write") {
        // @req NSX-6.3-035
        addReqOnce("NSX-6.3-035");
      } else if (st->lhsName == "monitor") {
        // @req NSX-6.3-006
        addReqOnce("NSX-6.3-006");
      } else if (st->lhsName == "finish") {
        // @req NSX-6.3-008
        addReqOnce("NSX-6.3-008");
      } else if (st->lhsName == "stop") {
        // @req NSX-6.3-011
        addReqOnce("NSX-6.3-011");
      }
      RawSimTask task;
      task.kind = st->lhsName;
      task.scopeId = scopeId;
      task.loc = st->loc;
      task.conds = condStack;
      freezeCondStack(task.conds, st->loc);
      size_t firstExprIdx = 0;
      if (!st->simArgs.empty()) {
        task.hasFormat = true;
        if (st->lhsName == "finish") {
          // @req NSX-6.3-009
          addReqOnce("NSX-6.3-009");
        }
        const ExprAST *fmtE = st->simArgs[0].get();
        if (fmtE->kind == ExprAST::Kind::StringLit) {
          task.formatStr = fmtE->name;
        } else if (fmtE->kind == ExprAST::Kind::Ident &&
                   scopes_[scopeId].paramStrs.count(fmtE->name) &&
                   scopes_[scopeId].paramStrs.at(fmtE->name).has_value()) {
          task.formatStr = *scopes_[scopeId].paramStrs.at(fmtE->name);
        } else {
          diag_.error("E4012", "sema", fmtE->loc,
                      "expected string literal format in '_" + st->lhsName + "'");
          return;
        }
        if (task.formatStr.find("%b") != std::string::npos ||
            task.formatStr.find("%o") != std::string::npos ||
            task.formatStr.find("%d") != std::string::npos ||
            task.formatStr.find("%x") != std::string::npos ||
            task.formatStr.find("%c") != std::string::npos) {
          // @req NSX-6.3-007
          addReqOnce("NSX-6.3-007");
        }
        firstExprIdx = 1;
      }
      for (size_t i = firstExprIdx; i < st->simArgs.size(); ++i) {
        const ExprAST *argE = st->simArgs[i].get();
        auto ai = analyzeExpr(argE, /*inConcat=*/false, scopeId);
        if (ai.kind == ExprEvalInfo::Kind::ConstReal) {
          diag_.error("E4012", "sema", argE->loc,
                      "real expression cannot be passed directly to '_" +
                          st->lhsName + "'");
        }
        task.argAsts.push_back(argE);
        if (!isDeadBranch && ai.kind != ExprEvalInfo::Kind::Invalid &&
            ai.kind != ExprEvalInfo::Kind::ConstReal) {
          unsigned aw = (ai.kind == ExprEvalInfo::Kind::UnsizedInt) ? 32 : ai.w.s;
          task.preLoweredArgs.push_back(lowerExpr(argE, scopeId, aw));
        }
      }
      if (st->lhsName == "monitor" && task.argAsts.empty()) {
        diag_.error("E2001", "sema", st->loc,
                    "'_monitor' requires at least one value expression");
        return;
      }
      if (!isDeadBranch)
        simTasks_.push_back(std::move(task));
      return;
    }
    if (st->kind == StmtAST::Kind::Decl) {
      diag_.error("E2001", "parse", st->loc,
                  "internal declaration is only permitted at the start of a module or parallel block");
      registerDeclItem(st->declItem, scopeId);
      return;
    }
    if (st->kind == StmtAST::Kind::Block) {
      // @req NSX-1.2-010
      // @req NSX-3.2-001
      // @req NSX-3.2-002
      addReq("NSX-1.2-010");
      addReqOnce("NSX-3.2-001");
      addReqOnce("NSX-3.2-002");
      unsigned prevCD = currentCondDepth_;
      currentCondDepth_ = static_cast<unsigned>(condStack.size());
      int prevFsm = currentFsmId_;
      FsmOwner prevOwner = currentRegionOwner_;
      bool hasLocalFsmDecl = false;
      for (const auto &s : st->stmts) {
        if (s->kind != StmtAST::Kind::Decl)
          break;
        if (s->declItem.kind == DeclItemAST::Kind::StateName ||
            s->declItem.kind == DeclItemAST::Kind::FirstState) {
          hasLocalFsmDecl = true;
          break;
        }
      }
      if (hasLocalFsmDecl) {
        currentRegionOwner_ = isRegionBody ? prevOwner : FsmOwner::ParBlock;
        currentFsmId_ = -1;
      }

      bool seenStmtInBlock = false;
      for (const auto &s : st->stmts) {
        if (s->kind == StmtAST::Kind::Decl) {
          if (seenStmtInBlock && !diag_.hasError) {
            addReq("EBNF-012");
            diag_.error("E2001", "parse", s->loc,
                        "internal declaration must appear before statements in parallel block");
          }
          registerDeclItem(s->declItem, scopeId);
        } else {
          if (!seenStmtInBlock && hasLocalFsmDecl && currentFsmId_ >= 0)
            finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);
          seenStmtInBlock = true;
          collectStmt(s.get(), scopeId, condStack, pathKey, isDeadBranch,
                      /*allowFunc=*/false, /*isRegionBody=*/false);
        }
      }
      if (!seenStmtInBlock && hasLocalFsmDecl && currentFsmId_ >= 0)
        finalizeFsmInit(fsms_[static_cast<size_t>(currentFsmId_)]);

      currentFsmId_ = prevFsm;
      currentRegionOwner_ = prevOwner;
      currentCondDepth_ = prevCD;
      return;
    }
    if (st->kind == StmtAST::Kind::Seq) {
      // @req NSX-3.1-003
      // @req NSX-3.3-001
      // @req NSX-3.3-002
      // @req NSX-3.3-013
      // @req NSX-3.3-014
      // @req NSX-3.3-015
      addReq("NSX-3.1-003");
      addReq("NSX-3.3-001");
      addReq("NSX-3.3-002");
      addReq("NSX-3.3-013");
      addReq("NSX-3.3-014");
      addReq("NSX-3.3-015");
      if (!currentFuncFq_.empty()) {
        // Sequential func body handles overlapped calls cycle-by-cycle
        // @req NSX-4.1-014
        addReqOnce("NSX-4.1-014");
      }
      if (!currentProcFq_.empty() && (inSeqDepth_ > 0 || inProcCond_)) {
        // @req NSX-3.3-011
        // @req NSX-3.3-012
        addReq("NSX-3.3-011");
        addReq("NSX-3.3-012");
        diag_.error("E4012", "sema", st->loc,
                    "nested or conditional 'seq' is not permitted inside 'proc'");
        return;
      }
      if (inNonFuncState_) {
        // @req NSX-4.3-016
        addReq("NSX-4.3-016");
        diag_.error("E4012", "sema", st->loc,
                    "'seq' is not permitted inside a module- or procedure-owned state");
        return;
      }
      bool isProcSeq = !currentProcFq_.empty();
      std::string ownerProcFq = currentProcFq_;
      SeqScopeCtx sctx;
      sctx.scopeId = scopeId;
      sctx.isProcOwned = isProcSeq;
      sctx.ownerProcFq = ownerProcFq;
      sctx.isSimInit = inSimInit_;
      SeqScopeCtx *prevSeqCtx = activeSeqCtx_;
      activeSeqCtx_ = &sctx;
      ++inSeqDepth_;

      std::vector<const StmtAST *> items;
      bool seenNonDecl = false;
      for (const auto &sub : st->stmts) {
        if (!seenNonDecl && sub->kind == StmtAST::Kind::Decl) {
          registerDeclItem(sub->declItem, scopeId);
        } else {
          seenNonDecl = true;
          items.push_back(sub.get());
        }
      }

      std::vector<std::shared_ptr<CoreExpr>> entryComb;
      if (!isProcSeq)
        entryComb.push_back(buildGuardExpr(condStack, st->loc));

      std::vector<CondTerm> seqOuterConds;
      GuardPathKey seqOuterPath;
      buildSeqChain(items, scopeId, seqOuterConds, seqOuterPath, isDeadBranch,
                    sctx, std::move(entryComb), {}, /*isTopEntryChain=*/true);

      // Connect any pending `goto L;` edges to L's resolved target FF
      for (const auto &lbl : sctx.declaredLabels) {
        auto gtIt = sctx.labelIncoming.find(lbl);
        if (gtIt == sctx.labelIncoming.end() || gtIt->second.empty())
          continue;
        auto tgtIt = sctx.labelStepWire.find(lbl);
        if (tgtIt == sctx.labelStepWire.end() || tgtIt->second == "__pending__")
          continue;
        size_t ffIdx = static_cast<size_t>(std::stoul(tgtIt->second));
        for (const auto &ge : gtIt->second)
          seqStepFFs_[ffIdx].nextExprs.push_back(ge);
      }

      --inSeqDepth_;
      activeSeqCtx_ = prevSeqCtx;
      return;
    }
    if (st->kind == StmtAST::Kind::While || st->kind == StmtAST::Kind::For) {
      addReq("NSX-3.3-022");
      diag_.error("E4012", "sema", st->loc,
                  "loop statements ('while'/'for') are only permitted directly inside 'seq'");
      return;
    }
    if (st->kind == StmtAST::Kind::LabelDef) {
      diag_.error("E2001", "parse", st->loc,
                  "position label is only permitted inside 'seq'");
      return;
    }
    if (st->kind == StmtAST::Kind::ProcBody) {
      // @req NSX-1.2-009
      // @req NSX-4.2-009
      // @req NSX-4.2-010
      addReq("NSX-4.2-009");
      if (!allowFunc || !currentFuncFq_.empty() || !currentProcFq_.empty()) {
        diag_.error("E4012", "sema", st->loc,
                    "'proc' body is only permitted at module top level");
      }
      std::string pFq = qualify(scopeId, st->lhsName);
      auto it = syms_.find(pFq);
      if (it == syms_.end()) {
        diag_.error("E4021", "sema", st->lhsLoc,
                    "undeclared procedure '" + st->lhsName + "'");
        return;
      }
      if (it->second.kind != SymbolEntry::Kind::ProcName) {
        diag_.error("E4012", "sema", st->lhsLoc,
                    "'" + st->lhsName + "' is not a 'proc_name'");
        return;
      }
      if (it->second.procHasBody) {
        diag_.error("E4020", "sema", st->lhsLoc,
                    "duplicate body definition for procedure '" + st->lhsName + "'");
        return;
      }
      it->second.procHasBody = true;

      unsigned sid = nextStmtId_++;
      auto actRead = makeRegRef(it->second.procActiveRegFq, st->loc, 1);
      condStack.push_back(CondTerm{nullptr, scopeId, "", false, false, actRead});
      pathKey.push_back({sid, 0});

      std::string prevProc = currentProcFq_;
      bool prevProcCond = inProcCond_;
      int prevFsm = currentFsmId_;
      FsmOwner prevOwner = currentRegionOwner_;
      currentProcFq_ = pFq;
      inProcCond_ = false;
      currentFsmId_ = -1;
      currentRegionOwner_ = FsmOwner::Proc;
      collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                  isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/true);
      currentProcFq_ = prevProc;
      inProcCond_ = prevProcCond;
      currentFsmId_ = prevFsm;
      currentRegionOwner_ = prevOwner;

      pathKey.pop_back();
      condStack.pop_back();
      return;
    }
    if (st->kind == StmtAST::Kind::StateBody) {
      // @req NSX-4.3-002
      // @req NSX-4.3-006
      // @req NSX-4.3-009
      addReq("NSX-4.3-002");
      addReq("NSX-4.3-006");
      addReq("NSX-4.3-009");
      if (currentFsmId_ < 0) {
        diag_.error("E4021", "sema", st->lhsLoc,
                    "undeclared state '" + st->lhsName + "' in current region");
        return;
      }
      auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
      auto sit = fsm.stateIndex.find(st->lhsName);
      if (sit == fsm.stateIndex.end()) {
        diag_.error("E4021", "sema", st->lhsLoc,
                    "state '" + st->lhsName + "' does not belong to current FSM region");
        return;
      }
      if (!fsm.definedStates.insert(st->lhsName).second) {
        diag_.error("E4020", "sema", st->lhsLoc,
                    "duplicate body definition for state '" + st->lhsName + "'");
        return;
      }
      finalizeFsmInit(fsm);
      unsigned sIdx = sit->second;
      auto cmp = std::make_shared<CoreExpr>();
      cmp->kind = CoreExpr::Kind::Cmp;
      cmp->width = 1;
      cmp->opAttr = "eq";
      cmp->loc = st->loc;
      cmp->args = {
          makeRegRef(fsm.regName, st->loc, fsm.width),
          makeConst(fsm.width, llvm::APInt(256, sIdx), st->loc)};

      bool prevNonFunc = inNonFuncState_;
      if (fsm.owner != FsmOwner::Func) {
        // @req NSX-4.3-016
        inNonFuncState_ = true;
      } else {
        // @req NSX-4.3-017
        // @req NSX-4.3-018
        // @req NSX-4.3-019
        addReq("NSX-4.3-017");
        addReqOnce("NSX-4.3-018");
        addReqOnce("NSX-4.3-019");
      }

      condStack.push_back(CondTerm{nullptr, scopeId, "", false, false, std::move(cmp)});
      pathKey.push_back({fsm.dispatchSid, sIdx});
      collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                  isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/false);
      pathKey.pop_back();
      condStack.pop_back();
      inNonFuncState_ = prevNonFunc;
      return;
    }
    if (st->kind == StmtAST::Kind::Goto) {
      // @req NSX-3.4-010
      addReq("NSX-3.4-010");
      if (activeSeqCtx_ && activeSeqCtx_->labelDeclLocs.count(st->lhsName)) {
        // @req NSX-3.3-021
        addReq("NSX-3.3-021");
        if (!isDeadBranch) {
          auto fullJump = buildGuardExpr(condStack, st->loc);
          activeSeqCtx_->labelIncoming[st->lhsName].push_back(fullJump);
          size_t baseLen = 0;
          for (size_t i = 0; i < condStack.size(); ++i) {
            if (condStack[i].directWireFq == activeSeqCtx_->currentStepBaseWireFq) {
              baseLen = i + 1;
              break;
            }
          }
          if (condStack.size() == baseLen) {
            activeSeqCtx_->currentStepUncondGoto = true;
          } else {
            std::vector<CondTerm> localConds(condStack.begin() + baseLen, condStack.end());
            activeSeqCtx_->currentStepExitGotos.push_back(
                buildGuardExpr(localConds, st->loc));
          }
        }
        return;
      }
      if (currentFsmId_ >= 0) {
        auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
        auto sit = fsm.stateIndex.find(st->lhsName);
        if (sit != fsm.stateIndex.end()) {
          // @req NSX-4.3-004
          // @req NSX-4.3-007
          // @req NSX-4.3-011
          addReqOnce("NSX-4.3-004");
          addReq("NSX-4.3-007");
          addReqOnce("NSX-4.3-011");
          FsmTransition tr;
          tr.conds = condStack;
          tr.pathKey = pathKey;
          tr.dead = isDeadBranch;
          tr.targetIdx = sit->second;
          tr.loc = st->loc;
          fsm.transitions.push_back(std::move(tr));
          return;
        }
      }
      // @req NSX-5.3-009
      // @req NSX-5.3-028
      addReq("NSX-4.3-004");
      addReq("NSX-4.3-011");
      addReq("NSX-5.3-009");
      addReq("NSX-5.3-028");
      diag_.error("E4021", "sema", st->lhsLoc,
                  "undeclared or out-of-scope jump target '" + st->lhsName + "'");
      return;
    }
    if (st->kind == StmtAST::Kind::Finish) {
      // @req NSX-4.2-018
      // @req NSX-4.2-019
      // @req NSX-4.2-028
      addReq("NSX-4.2-018");
      if (st->lhsName.empty()) {
        if (currentProcFq_.empty()) {
          diag_.error("E4012", "sema", st->loc,
                      "'finish' without a procedure name is only permitted inside 'proc'");
          return;
        }
        RawFuncInvoke finv;
        finv.conds = condStack;
        finv.loc = st->loc;
        procs_[currentProcFq_].finishReqs.push_back(std::move(finv));
      } else {
        addReq("NSX-4.2-028");
        std::string pFq = qualify(scopeId, st->lhsName);
        auto it = syms_.find(pFq);
        if (it == syms_.end()) {
          diag_.error("E4021", "sema", st->lhsLoc,
                      "undeclared procedure '" + st->lhsName + "' in finish");
          return;
        }
        if (it->second.kind != SymbolEntry::Kind::ProcName) {
          diag_.error("E4012", "sema", st->lhsLoc,
                      "'" + st->lhsName + "' is not a 'proc_name'");
          return;
        }
        RawFuncInvoke finv;
        finv.conds = condStack;
        finv.loc = st->loc;
        procs_[pFq].finishReqs.push_back(std::move(finv));
      }
      return;
    }
    if (st->kind == StmtAST::Kind::If) {
      analyzeExpr(st->cond.get(), /*inConcat=*/false, scopeId);
      collectExprSideEffects(st->cond.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
      unsigned sid = nextStmtId_++;
      auto constT = evalConstCondTruth(st->cond.get(), scopeId, /*useLsb0=*/false);
      bool prevProcCond = inProcCond_;
      if (!currentProcFq_.empty() && inSeqDepth_ == 0)
        inProcCond_ = true;

      // @req NSX-3.2-003
      addReqOnce("NSX-3.2-003");
      if (st->elseBranch) {
        // @req NSX-3.2-004
        addReqOnce("NSX-3.2-004");
      } else {
        // @req NSX-3.2-005
        addReqOnce("NSX-3.2-005");
      }
      condStack.push_back({st->cond.get(), scopeId, "", false, false});
      if (!constT.has_value())
        freezeCondStack(condStack, st->loc);
      bool thenDead = isDeadBranch || (constT.has_value() && !*constT);
      bool pushThenKey = !constT.has_value();
      if (pushThenKey) {
        mutexStmtIds_.insert(sid);
        pathKey.push_back({sid, 0});
      }
      if (!thenDead || !constT.has_value()) {
        // Note: constant-false dead branches still run name/type checks cleanly (NSX-5.2-013)
      }
      if (constT.has_value() && !*constT) {
        // @req NSX-5.2-013
        addReq("NSX-5.2-013");
      }
      if (constT.has_value()) {
        // @req NSX-5.2-010
        // @req NSX-5.2-011
        addReq("NSX-5.2-010");
        addReq("NSX-5.2-011");
      } else {
        // @req NSX-5.2-012
        addReq("NSX-5.2-012");
      }
      collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey, thenDead,
                  false);
      if (pushThenKey)
        pathKey.pop_back();
      condStack.pop_back();

      if (st->elseBranch) {
        condStack.push_back({st->cond.get(), scopeId, "", true, false});
        bool elseDead = isDeadBranch || (constT.has_value() && *constT);
        bool pushElseKey = !constT.has_value();
        if (pushElseKey) {
          mutexStmtIds_.insert(sid);
          pathKey.push_back({sid, 1});
        }
        collectStmt(st->elseBranch.get(), scopeId, condStack, pathKey, elseDead,
                    false);
        if (pushElseKey)
          pathKey.pop_back();
        condStack.pop_back();
      }
      inProcCond_ = prevProcCond;
      return;
    }
    if (st->kind == StmtAST::Kind::Alt) {
      // @req NSX-3.2-006
      // @req NSX-3.2-010
      // @req NSX-3.2-013
      // @req NSX-3.2-015
      // @req NSX-3.2-016
      // @req NSX-5.3-020
      addReq("NSX-3.2-006");
      addReq("NSX-3.2-013");
      addReq("NSX-3.2-015");
      addReq("NSX-3.2-016");
      addReq("NSX-5.3-020");
      for (const auto &br : st->branches) {
        analyzeExpr(br.cond.get(), /*inConcat=*/false, scopeId);
        collectExprSideEffects(br.cond.get(), scopeId, condStack, pathKey,
                               isDeadBranch);
      }
      unsigned sid = nextStmtId_++;
      mutexStmtIds_.insert(sid);
      bool prevProcCond = inProcCond_;
      if (!currentProcFq_.empty() && inSeqDepth_ == 0)
        inProcCond_ = true;
      size_t origCondLen = condStack.size();
      bool priorAlwaysTrue = false;
      for (size_t k = 0; k < st->branches.size(); ++k) {
        for (size_t j = 0; j < k; ++j)
          condStack.push_back({st->branches[j].cond.get(), scopeId, "", true, true});
        condStack.push_back({st->branches[k].cond.get(), scopeId, "", false, true});

        auto constT = evalConstCondTruth(st->branches[k].cond.get(), scopeId,
                                         /*useLsb0=*/true);
        bool armDead =
            isDeadBranch || priorAlwaysTrue || (constT.has_value() && !*constT);
        bool unconditionalThis =
            !priorAlwaysTrue && constT.has_value() && *constT;
        if (unconditionalThis)
          priorAlwaysTrue = true;
        if (!unconditionalThis)
          pathKey.push_back({sid, static_cast<unsigned>(k)});
        collectStmt(st->branches[k].body.get(), scopeId, condStack, pathKey,
                    armDead, false);
        if (!unconditionalThis)
          pathKey.pop_back();
        condStack.resize(origCondLen);
      }
      if (st->elseBranch) {
        addReq("NSX-3.2-010");
        for (size_t j = 0; j < st->branches.size(); ++j)
          condStack.push_back({st->branches[j].cond.get(), scopeId, "", true, true});
        bool elseDead = isDeadBranch || priorAlwaysTrue;
        pathKey.push_back({sid, static_cast<unsigned>(st->branches.size())});
        collectStmt(st->elseBranch.get(), scopeId, condStack, pathKey, elseDead,
                    false);
        pathKey.pop_back();
        condStack.resize(origCondLen);
      }
      inProcCond_ = prevProcCond;
      return;
    }
    if (st->kind == StmtAST::Kind::Any) {
      // @req NSX-3.2-007
      // @req NSX-3.2-014
      // @req NSX-3.2-018
      // @req NSX-3.2-019
      addReq("NSX-3.2-007");
      addReq("NSX-3.2-014");
      addReq("NSX-3.2-015");
      addReq("NSX-3.2-016");
      addReq("NSX-5.3-021");
      if (st->branches.size() >= 2) {
        addReqOnce("NSX-3.2-018");
        addReqOnce("NSX-3.2-019");
      }
      for (const auto &br : st->branches) {
        analyzeExpr(br.cond.get(), /*inConcat=*/false, scopeId);
        collectExprSideEffects(br.cond.get(), scopeId, condStack, pathKey,
                               isDeadBranch);
      }
      unsigned sid = nextStmtId_++;
      size_t origCondLen = condStack.size();
      bool anyAlwaysTrue = false;
      for (size_t k = 0; k < st->branches.size(); ++k) {
        condStack.push_back({st->branches[k].cond.get(), scopeId, "", false, true});
        auto constT = evalConstCondTruth(st->branches[k].cond.get(), scopeId,
                                         /*useLsb0=*/true);
        bool armDead = isDeadBranch || (constT.has_value() && !*constT);
        bool unconditionalThis = constT.has_value() && *constT;
        if (unconditionalThis)
          anyAlwaysTrue = true;
        if (!unconditionalThis)
          pathKey.push_back({sid, static_cast<unsigned>(k)});
        collectStmt(st->branches[k].body.get(), scopeId, condStack, pathKey,
                    armDead, false);
        if (!unconditionalThis)
          pathKey.pop_back();
        condStack.resize(origCondLen);
      }
      if (st->elseBranch) {
        addReq("NSX-3.2-010");
        for (size_t j = 0; j < st->branches.size(); ++j)
          condStack.push_back({st->branches[j].cond.get(), scopeId, "", true, true});
        bool elseDead = isDeadBranch || anyAlwaysTrue;
        pathKey.push_back({sid, static_cast<unsigned>(st->branches.size())});
        collectStmt(st->elseBranch.get(), scopeId, condStack, pathKey, elseDead,
                    false);
        pathKey.pop_back();
        condStack.resize(origCondLen);
      }
      return;
    }
    if (st->kind == StmtAST::Kind::FuncBody) {
      // @req NSX-1.3-026
      // @req NSX-1.3-028
      // @req NSX-4.1-009
      // @req NSX-4.1-010
      addReq("NSX-1.3-026");
      addReq("NSX-1.3-028");
      addReq("NSX-4.1-009");
      if (!allowFunc || !currentFuncFq_.empty()) {
        diag_.error("E4012", "sema", st->loc,
                    "'func' body is only permitted at module top level");
      }
      std::string fnFq;
      if (st->funcInstName.empty()) {
        fnFq = qualify(scopeId, st->funcName);
        auto it = syms_.find(fnFq);
        if (it == syms_.end()) {
          diag_.error("E4021", "sema", st->funcNameLoc,
                      "undeclared control port '" + st->funcName + "'");
          return;
        }
        if (it->second.kind != SymbolEntry::Kind::FuncIn &&
            it->second.kind != SymbolEntry::Kind::FuncSelf) {
          diag_.error("E4012", "sema", st->funcNameLoc,
                      "'func' body target '" + st->funcName +
                          "' must be 'func_in' or 'func_self'");
          return;
        }
      } else {
        addReq("NSX-1.3-027");
        std::string instPrefix = qualify(scopeId, st->funcInstName);
        auto sit = syms_.find(instPrefix);
        if (sit == syms_.end() ||
            sit->second.kind == SymbolEntry::Kind::PoisonedInstance) {
          if (sit == syms_.end())
            diag_.error("E4021", "sema", st->funcInstLoc,
                        "undeclared child instance '" + st->funcInstName + "'");
          return;
        }
        if (sit->second.kind != SymbolEntry::Kind::Submodule) {
          diag_.error("E4016", "sema", st->funcInstLoc,
                      "'" + st->funcInstName + "' is not a child module instance");
          return;
        }
        if (st->funcInstIndexExpr) {
          auto idxOpt = evalConstIntExpr(st->funcInstIndexExpr.get(), scopeId);
          if (!idxOpt || *idxOpt < 0 ||
              static_cast<uint64_t>(*idxOpt) >= sit->second.subArrayLen) {
            diag_.error("E4015", "sema", st->funcInstLoc,
                        "child instance index out of range in 'func'");
            return;
          }
          instPrefix += "__" + std::to_string(*idxOpt);
        } else if (sit->second.subArrayLen > 0) {
          diag_.error("E4016", "sema", st->funcInstLoc,
                      "child array '" + st->funcInstName + "' requires an index");
          return;
        }
        fnFq = instPrefix + "__" + st->funcName;
        auto it = syms_.find(fnFq);
        if (it == syms_.end() ||
            it->second.kind != SymbolEntry::Kind::FuncOut) {
          diag_.error("E4021", "sema", st->funcNameLoc,
                      "child instance has no 'func_out' port '" +
                          st->funcName + "'");
          return;
        }
      }
      auto &fnSym = syms_.at(fnFq);
      if (fnSym.funcHasBody) {
        diag_.error("E4020", "sema", st->funcNameLoc,
                    "duplicate body definition for control port '" +
                        st->funcName + "'");
        return;
      }
      fnSym.funcHasBody = true;

      unsigned sid = nextStmtId_++;
      mutexStmtIds_.insert(sid);
      condStack.push_back({nullptr, scopeId, fnFq, false, false});
      pathKey.push_back({sid, 0});
      std::string prevFunc = currentFuncFq_;
      std::string prevProc = currentProcFq_;
      int prevFsm = currentFsmId_;
      FsmOwner prevOwner = currentRegionOwner_;
      currentFuncFq_ = fnFq;
      currentProcFq_.clear();
      currentFsmId_ = -1;
      currentRegionOwner_ = FsmOwner::Func;
      collectStmt(st->thenBranch.get(), scopeId, condStack, pathKey,
                  isDeadBranch, /*allowFunc=*/false, /*isRegionBody=*/true);
      currentFuncFq_ = prevFunc;
      currentProcFq_ = prevProc;
      currentFsmId_ = prevFsm;
      currentRegionOwner_ = prevOwner;
      pathKey.pop_back();
      condStack.pop_back();
      return;
    }
    if (st->kind == StmtAST::Kind::Return) {
      // @req NSX-4.1-011
      // @req NSX-4.1-012
      addReq("NSX-4.1-011");
      addReq("NSX-4.1-012");
      analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      if (currentFuncFq_.empty()) {
        diag_.error("E4012", "sema", st->loc,
                    "'return' is only permitted inside a 'func' body");
        return;
      }
      const auto &retName = syms_.at(currentFuncFq_).funcReturn;
      if (retName.empty()) {
        diag_.error("E4012", "sema", st->loc,
                    "control port has no return signal");
        return;
      }
      collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
      RawGuardedStmt gs;
      gs.conds = condStack;
      gs.pathKey = pathKey;
      gs.dead = isDeadBranch;
      gs.rhs = st->rhs.get();
      gs.rhsScopeId = scopeId;
      gs.loc = st->loc;
      prepareGuardedStmt(gs, syms_.at(retName).width);
      addCombOrInoutWrite(retName, std::move(gs));
      return;
    }
    if (st->kind == StmtAST::Kind::Call) {
      analyzeExpr(st->callExpr.get(), /*inConcat=*/false, scopeId);
      collectExprSideEffects(st->callExpr.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
      return;
    }
    if (st->kind == StmtAST::Kind::IncDec) {
      if (st->incDecExpr) {
        std::string fq = qualify(scopeId, st->incDecExpr->name);
        auto it = syms_.find(fq);
        if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Integer) {
          if (!it->second.intHasVal) {
            diag_.error("E3016", "sema", st->loc,
                        "unassigned 'integer' '" + st->incDecExpr->name + "'");
          } else if (!isDeadBranch) {
            int32_t d = (st->incDecExpr->incDecOp == IncDecKind::PreInc ||
                         st->incDecExpr->incDecOp == IncDecKind::PostInc)
                            ? 1
                            : -1;
            it->second.intVal = static_cast<int32_t>(
                static_cast<uint32_t>(it->second.intVal) +
                static_cast<uint32_t>(d));
            ++elabEpoch_;
          }
          return;
        }
        if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Variable) {
          if (!isDeadBranch) {
            auto oldV = it->second.varBinding
                            ? it->second.varBinding
                            : makeConst(it->second.width, llvm::APInt(256, 0), st->loc);
            auto op = std::make_shared<CoreExpr>();
            op->kind = (st->incDecExpr->incDecOp == IncDecKind::PreInc ||
                        st->incDecExpr->incDecOp == IncDecKind::PostInc)
                           ? CoreExpr::Kind::Add
                           : CoreExpr::Kind::Sub;
            op->width = it->second.width;
            op->loc = st->loc;
            op->args = {std::move(oldV),
                        makeConst(it->second.width, llvm::APInt(256, 1), st->loc)};
            bindVariableValue(fq, std::move(op), condStack, pathKey, scopeId, st->loc);
          }
          return;
        }
      }
      analyzeExpr(st->incDecExpr.get(), /*inConcat=*/false, scopeId);
      collectExprSideEffects(st->incDecExpr.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
      return;
    }

    // Assign
    if (st->isLhsUnpack) {
      // @req NSX-3.1-035
      // @req NSX-3.1-036
      addReq("NSX-3.1-035");
      addReq("NSX-3.1-036");
      struct UnpackLeafTarget {
        bool isVariable = false;
        std::string fq;
        unsigned width = 1;
        SourceLoc loc;
      };
      std::vector<UnpackLeafTarget> leaves;
      bool targetsOk = true;
      auto appendTargetExpr = [&](const ExprAST *te) -> bool {
        if (!te)
          return false;
        if (te->kind == ExprAST::Kind::Ident) {
          std::string fq = qualify(scopeId, te->name);
          auto it = syms_.find(fq);
          if (it == syms_.end()) {
            addReq("NSX-A.2-019");
            diag_.error("E4021", "sema", te->loc,
                        "undeclared target identifier '" + te->name + "'");
            return false;
          }
          if (it->second.kind == SymbolEntry::Kind::Mem) {
            addReq("NSX-3.1-020");
            diag_.error("E4011", "sema", te->loc,
                        "unindexed write to memory '" + te->name +
                            "' is not allowed");
            return false;
          }
          if (it->second.kind == SymbolEntry::Kind::StructVar) {
            if (it->second.structArrayLen > 0) {
              diag_.error("E4016", "sema", te->loc,
                          "struct array '" + te->name + "' requires an index");
              return false;
            }
            if (it->second.structIsReg) {
              diag_.error("E4012", "sema", st->opLoc,
                          "cannot use combinational '=' on struct reg '" +
                              te->name + "'");
              return false;
            }
            addReq("NSX-1.5-021");
            const auto &layout = structDefs_.at(it->second.structName);
            for (const auto &ml : layout.members)
              leaves.push_back({false, fq + "__m__" + ml.name, ml.width, te->loc});
            return true;
          }
          auto k = it->second.kind;
          if (k == SymbolEntry::Kind::Reg) {
            diag_.error("E4012", "sema", st->opLoc,
                        "cannot use combinational '=' on register '" +
                            te->name + "'");
            return false;
          }
          if (k == SymbolEntry::Kind::Input || k == SymbolEntry::Kind::FuncIn) {
            addReq("NSX-1.3-001");
            addReq("NSX-A.2-023");
            diag_.error("E4013", "sema", st->opLoc,
                        "cannot assign to input port '" + te->name + "'");
            return false;
          }
          if (k == SymbolEntry::Kind::FuncOut ||
              k == SymbolEntry::Kind::FuncSelf ||
              k == SymbolEntry::Kind::Integer) {
            diag_.error("E4012", "sema", te->loc,
                        "cannot use target '" + te->name + "' in '.{...} ='");
            return false;
          }
          if (k == SymbolEntry::Kind::Variable) {
            leaves.push_back({true, fq, it->second.width, te->loc});
            return true;
          }
          if (k == SymbolEntry::Kind::Wire || k == SymbolEntry::Kind::Output ||
              k == SymbolEntry::Kind::Inout) {
            leaves.push_back({false, fq, it->second.width, te->loc});
            return true;
          }
          diag_.error("E4012", "sema", te->loc,
                      "invalid target '" + te->name + "' in '.{...} ='");
          return false;
        }
        if (te->kind == ExprAST::Kind::MemberAccess && !te->children.empty()) {
          auto rc =
              tryResolveChildExpr(te->children[0].get(), scopeId, /*emitDiag=*/true);
          if (rc.poisoned)
            return false;
          if (rc.valid) {
            std::string childFq = rc.instPrefix + "__" + te->name;
            auto mit = syms_.find(childFq);
            if (mit == syms_.end()) {
              addReq("NSX-5.3-002");
              diag_.error("E4021", "sema", te->loc,
                          "child module '" + rc.decl->name + "' has no port '" +
                              te->name + "'");
              return false;
            }
            if (mit->second.role == "child_input" ||
                mit->second.role == "child_inout") {
              addReq("NSX-1.3-002");
              leaves.push_back({false, childFq, mit->second.width, te->loc});
              return true;
            }
            addReq("NSX-1.3-002");
            diag_.error("E4013", "sema", te->loc,
                        "cannot drive child module port '" + te->name + "'");
            return false;
          }
          auto rs = tryResolveStructElem(te->children[0].get(), scopeId,
                                         /*emitDiag=*/true);
          if (rs.matched) {
            if (!rs.valid)
              return false;
            const auto *ml = rs.layout->findMember(te->name);
            if (!ml) {
              // @req NSX-5.3-008
              addReq("NSX-1.2-012");
              addReq("NSX-5.3-008");
              diag_.error("E4021", "sema", te->loc,
                          "struct '" + rs.layout->name + "' has no member '" +
                              te->name + "'");
              return false;
            }
            if (rs.isReg) {
              diag_.error("E4012", "sema", st->opLoc,
                          "cannot use combinational '=' on struct reg member '" +
                              te->name + "'");
              return false;
            }
            addReq("NSX-1.5-022");
            addReq("NSX-2.4-019");
            addReq("NSX-3.1-022");
            leaves.push_back(
                {false, rs.elemFq + "__m__" + ml->name, ml->width, te->loc});
            return true;
          }
          diag_.error("E4016", "sema", te->loc,
                      "invalid member assignment target");
          return false;
        }
        addReq("NSX-2.4-018");
        addReq("NSX-A.2-024");
        addReq("NSX-3.1-020");
        diag_.error("E4011", "sema", te->loc,
                    "invalid target in '.{...} ='");
        return false;
      };

      for (const auto &te : st->lhsUnpackTargets) {
        if (!appendTargetExpr(te.get()))
          targetsOk = false;
      }

      auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
      collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                             isDeadBranch);
      if (rhsInfo.kind == ExprEvalInfo::Kind::ConstReal) {
        diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                    "real expression must be converted with '_int(...)' before assignment");
        return;
      }
      if (!targetsOk || leaves.empty() || rhsInfo.kind == ExprEvalInfo::Kind::Invalid)
        return;

      unsigned totalW = 0;
      for (const auto &lf : leaves)
        totalW += lf.width;
      if (totalW == 0)
        return;

      std::string unpackW = allocCtrlWire("__unpack", st->loc, scopeId, totalW);
      {
        RawGuardedStmt ugs;
        ugs.conds = condStack;
        ugs.pathKey = pathKey;
        ugs.dead = isDeadBranch;
        ugs.rhs = st->rhs.get();
        ugs.rhsScopeId = scopeId;
        ugs.loc = st->loc;
        prepareGuardedStmt(ugs, totalW);
        addCombOrInoutWrite(unpackW, std::move(ugs));
      }

      auto unpackRef = makeWireRef(unpackW, st->loc, totalW);
      unsigned curMsb = totalW;
      // @req NSX-2.4-010
      addReq("NSX-2.4-010");
      for (const auto &lf : leaves) {
        unsigned msb = curMsb - 1;
        unsigned lsb = curMsb - lf.width;
        curMsb -= lf.width;
        auto sl = std::make_shared<CoreExpr>();
        sl->kind = CoreExpr::Kind::Slice;
        sl->width = lf.width;
        sl->msbIdx = msb;
        sl->lsbIdx = lsb;
        sl->loc = lf.loc;
        sl->args.push_back(unpackRef);

        if (lf.isVariable) {
          if (!isDeadBranch)
            bindVariableValue(lf.fq, sl, condStack, pathKey, scopeId, lf.loc);
        } else {
          addReq("NSX-3.1-005");
          addReq("NSX-3.1-025");
          addReq("NSX-A.2-021");
          RawGuardedStmt lgs;
          lgs.conds = condStack;
          lgs.pathKey = pathKey;
          lgs.dead = isDeadBranch;
          lgs.preLoweredRhs = sl;
          lgs.loc = lf.loc;
          if (elabEpoch_ > 0 || inSimInit_)
            freezeCondStack(lgs.conds, lf.loc);
          addCombOrInoutWrite(lf.fq, std::move(lgs));
        }
      }
      return;
    }

    const ExprAST *lhs = st->lhsExpr.get();
    bool lhsOk = false;
    bool isMemTarget = false;
    bool isWholeStructTarget = false;
    std::string targetFq;
    std::string memTargetFq;
    const ExprAST *memAddrExpr = nullptr;
    const StructLayout *structLayout = nullptr;
    std::string structElemFq;
    bool structIsReg = false;

    if (lhs && lhs->kind == ExprAST::Kind::MemberAccess) {
      auto rc = tryResolveChildExpr(lhs->children[0].get(), scopeId,
                                    /*emitDiag=*/true);
      if (rc.poisoned) {
        analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
        return;
      }
      if (rc.valid) {
        std::string childFq = rc.instPrefix + "__" + lhs->name;
        auto mit = syms_.find(childFq);
        if (mit == syms_.end()) {
          addReq("NSX-5.3-002");
          diag_.error("E4021", "sema", lhs->loc,
                      "child module '" + rc.decl->name + "' has no port '" +
                          lhs->name + "'");
        } else if (mit->second.role == "child_input" ||
                   mit->second.role == "child_inout") {
          // @req NSX-1.3-002
          // @req NSX-3.1-004
          // @req NSX-3.1-015
          addReq("NSX-1.3-002");
          addReqOnce("NSX-3.1-004");
          addReqOnce("NSX-3.1-015");
          if (st->isSync) {
            diag_.error("E4012", "sema", st->opLoc,
                        "child port '" + lhs->name + "' must use '='");
          } else {
            lhsOk = true;
            targetFq = childFq;
          }
        } else {
          addReq("NSX-1.3-002");
          diag_.error("E4013", "sema", lhs->loc,
                      "cannot drive child module port '" + lhs->name + "'");
        }
      } else {
        auto rs = tryResolveStructElem(lhs->children[0].get(), scopeId,
                                       /*emitDiag=*/true);
        if (rs.matched) {
          if (rs.valid) {
            const auto *ml = rs.layout->findMember(lhs->name);
            if (!ml) {
              addReq("NSX-1.2-012");
              addReq("NSX-5.3-008");
              diag_.error("E4021", "sema", lhs->loc,
                          "struct '" + rs.layout->name + "' has no member '" +
                              lhs->name + "'");
            } else {
              // @req NSX-1.5-022
              // @req NSX-2.4-019
              // @req NSX-3.1-022
              addReq("NSX-1.5-022");
              addReq("NSX-2.4-019");
              addReq("NSX-3.1-022");
              targetFq = rs.elemFq + "__m__" + ml->name;
              if (!st->isSync && rs.isReg) {
                diag_.error("E4012", "sema", st->opLoc,
                            "cannot use combinational '=' on struct reg member '" +
                                lhs->name + "'; use ':='");
              } else if (st->isSync && !rs.isReg) {
                diag_.error("E4012", "sema", st->opLoc,
                            "cannot use synchronous ':=' on struct wire member '" +
                                lhs->name + "'; use '='");
              } else {
                lhsOk = true;
              }
            }
          }
        } else {
          diag_.error("E4016", "sema", lhs->loc,
                      "invalid member assignment target");
        }
      }
    } else if (lhs && lhs->kind == ExprAST::Kind::BitSelect &&
               lhs->children.size() == 2 &&
               lhs->children[0]->kind == ExprAST::Kind::Ident) {
      std::string baseFq = qualify(scopeId, lhs->children[0]->name);
      auto it = syms_.find(baseFq);
      if (it == syms_.end()) {
        addReq("NSX-A.2-019");
        diag_.error("E4021", "sema", lhs->children[0]->loc,
                    "undeclared target identifier '" + lhs->children[0]->name +
                        "'");
      } else if (it->second.kind == SymbolEntry::Kind::Mem) {
        isMemTarget = true;
        memTargetFq = baseFq;
        memAddrExpr = lhs->children[1].get();
        if (st->lhsHasBitSelect) {
          addReq("NSX-3.1-020");
          diag_.error("E4011", "sema", lhs->loc,
                      "partial bit write to memory word is not allowed");
        } else if (!st->isSync) {
          diag_.error("E4012", "sema", st->opLoc,
                      "memory write must use ':='");
        } else {
          lhsOk = true;
        }
      } else if (it->second.kind == SymbolEntry::Kind::StructVar &&
                 it->second.structArrayLen > 0) {
        auto rs = tryResolveStructElem(lhs, scopeId, /*emitDiag=*/true);
        if (rs.valid) {
          if (!st->isSync && rs.isReg) {
            diag_.error("E4012", "sema", st->opLoc,
                        "struct register array element write must use ':='");
          } else if (st->isSync && !rs.isReg) {
            diag_.error("E4012", "sema", st->opLoc,
                        "struct wire array element write must use '='");
          } else {
            lhsOk = true;
            isWholeStructTarget = true;
            structLayout = rs.layout;
            structElemFq = rs.elemFq;
            structIsReg = rs.isReg;
          }
        }
      } else if (it->second.kind == SymbolEntry::Kind::Variable) {
        // @req NSX-2.4-020
        // @req NSX-3.1-023
        // @req NSX-5.1-016
        addReq("NSX-2.4-020");
        addReq("NSX-3.1-023");
        addReq("NSX-5.1-016");
        if (st->isSync) {
          diag_.error("E4012", "sema", st->opLoc,
                      "variable bit assignment must use '='");
          return;
        }
        auto idxOpt = evalConstIntExpr(lhs->children[1].get(), scopeId);
        auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
        if (!idxOpt || *idxOpt < 0 ||
            static_cast<unsigned>(*idxOpt) >= it->second.width) {
          diag_.error("E4015", "sema", lhs->idx1Loc,
                      "variable bit index out of range");
          return;
        }
        if (!isDeadBranch && rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
            rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
          collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                                 isDeadBranch);
          unsigned bitIdx = static_cast<unsigned>(*idxOpt);
          auto partV = lowerExpr(st->rhs.get(), scopeId, 1);
          bindVariableSlice(baseFq, bitIdx, bitIdx, partV, condStack, scopeId,
                            st->loc);
        }
        return;
      } else {
        // @req NSX-2.4-018
        // @req NSX-A.2-024
        // @req NSX-3.1-020
        // @req NSX-3.1-021
        addReq("NSX-2.4-018");
        addReq("NSX-A.2-024");
        addReq("NSX-3.1-020");
        addReq("NSX-3.1-021");
        diag_.error("E4011", "sema", lhs->loc,
                    "partial bit write to '" + lhs->children[0]->name +
                        "' is not allowed");
      }
    } else if (lhs && lhs->kind == ExprAST::Kind::Slice &&
               lhs->children.size() == 3 &&
               lhs->children[0]->kind == ExprAST::Kind::Ident) {
      std::string baseFq = qualify(scopeId, lhs->children[0]->name);
      auto it = syms_.find(baseFq);
      if (it != syms_.end() && it->second.kind == SymbolEntry::Kind::Variable) {
        // @req NSX-2.4-020
        // @req NSX-3.1-023
        // @req NSX-5.1-016
        addReq("NSX-2.4-020");
        addReq("NSX-3.1-023");
        addReq("NSX-5.1-016");
        if (st->isSync) {
          diag_.error("E4012", "sema", st->opLoc,
                      "variable slice assignment must use '='");
          return;
        }
        auto i1Opt = evalConstIntExpr(lhs->children[1].get(), scopeId);
        auto i2Opt = evalConstIntExpr(lhs->children[2].get(), scopeId);
        auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
        if (!i1Opt || !i2Opt || *i1Opt < 0 || *i2Opt < 0 ||
            static_cast<unsigned>(*i1Opt) >= it->second.width ||
            static_cast<unsigned>(*i2Opt) >= it->second.width) {
          diag_.error("E4015", "sema", lhs->idx1Loc,
                      "variable slice bounds out of range");
          return;
        }
        if (!isDeadBranch && rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
            rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
          collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                                 isDeadBranch);
          unsigned b1 = static_cast<unsigned>(*i1Opt);
          unsigned b2 = static_cast<unsigned>(*i2Opt);
          unsigned hi = std::max(b1, b2);
          unsigned lo = std::min(b1, b2);
          unsigned sliceW = hi - lo + 1;
          auto partV = lowerExpr(st->rhs.get(), scopeId, sliceW);
          if (b1 < b2 && sliceW > 1) {
            auto rev = std::make_shared<CoreExpr>();
            rev->kind = CoreExpr::Kind::Concat;
            rev->width = sliceW;
            rev->loc = st->loc;
            for (unsigned k = 0; k < sliceW; ++k) {
              auto sl = std::make_shared<CoreExpr>();
              sl->kind = CoreExpr::Kind::Slice;
              sl->width = 1;
              sl->msbIdx = k;
              sl->lsbIdx = k;
              sl->loc = st->loc;
              sl->args.push_back(partV);
              rev->args.push_back(std::move(sl));
            }
            partV = std::move(rev);
          }
          bindVariableSlice(baseFq, hi, lo, partV, condStack, scopeId, st->loc);
        }
        return;
      }
      addReq("NSX-2.4-018");
      addReq("NSX-A.2-024");
      addReq("NSX-3.1-020");
      diag_.error("E4011", "sema", lhs->loc,
                  "partial bit or slice write is not allowed");
    } else if (lhs && lhs->kind != ExprAST::Kind::Ident) {
      addReq("NSX-2.4-018");
      addReq("NSX-A.2-024");
      addReq("NSX-3.1-020");
      diag_.error("E4011", "sema", lhs->loc,
                  "partial bit or slice write is not allowed");
    } else {
      std::string targetRaw = lhs ? lhs->name : st->lhsName;
      std::string fq = qualify(scopeId, targetRaw);
      auto it = syms_.find(fq);
      if (it == syms_.end()) {
        // @req NSX-A.2-019
        addReq("NSX-A.2-019");
        diag_.error("E4021", "sema", st->lhsLoc,
                    "undeclared target identifier '" + targetRaw + "'");
      } else if (it->second.kind == SymbolEntry::Kind::Mem) {
        addReq("NSX-3.1-020");
        diag_.error("E4011", "sema", st->lhsLoc,
                    "unindexed write to memory '" + targetRaw + "' is not allowed");
      } else if (it->second.kind == SymbolEntry::Kind::StructVar) {
        if (it->second.structArrayLen > 0) {
          diag_.error("E4016", "sema", st->lhsLoc,
                      "struct array '" + targetRaw + "' requires an index");
        } else if (!st->isSync && it->second.structIsReg) {
          diag_.error("E4012", "sema", st->opLoc,
                      "cannot use combinational '=' on struct reg '" +
                          targetRaw + "'; use ':='");
        } else if (st->isSync && !it->second.structIsReg) {
          diag_.error("E4012", "sema", st->opLoc,
                      "cannot use synchronous ':=' on struct wire '" +
                          targetRaw + "'; use '='");
        } else {
          // @req NSX-1.5-021
          addReq("NSX-1.5-021");
          lhsOk = true;
          isWholeStructTarget = true;
          structLayout = &structDefs_.at(it->second.structName);
          structElemFq = fq;
          structIsReg = it->second.structIsReg;
        }
      } else {
        auto kind = it->second.kind;
        if (!st->isSync) {
          // @req NSX-1.4-002
          // @req NSX-2.2-016
          // @req NSX-3.1-004
          // @req NSX-3.1-005
          // @req NSX-3.1-025
          // @req NSX-A.2-021
          addReq("NSX-A.2-021");
          if (kind == SymbolEntry::Kind::Reg) {
            // @req NSX-A.3-003
            // @req NSX-A.3-004
            addReq("NSX-A.3-003");
            addReq("NSX-A.3-004");
            diag_.error("E4012", "sema", st->opLoc,
                        "cannot use combinational '=' on register '" +
                            targetRaw + "'; use ':='");
          } else if (kind == SymbolEntry::Kind::Input ||
                     kind == SymbolEntry::Kind::FuncIn) {
            // @req NSX-A.2-023
            addReq("NSX-1.3-001");
            addReq("NSX-A.2-023");
            diag_.error("E4013", "sema", st->opLoc,
                        "cannot assign to input port '" + targetRaw + "'");
          } else if (kind == SymbolEntry::Kind::FuncOut ||
                     kind == SymbolEntry::Kind::FuncSelf) {
            diag_.error("E4012", "sema", st->opLoc,
                        "cannot directly assign control port '" + targetRaw +
                            "'");
          } else if (kind == SymbolEntry::Kind::Integer ||
                     kind == SymbolEntry::Kind::Variable) {
            auto rInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
            if (kind == SymbolEntry::Kind::Integer) {
              // @req NSX-5.1-002
              // @req NSX-5.1-006
              // @req NSX-5.1-009
              // @req NSX-5.1-010
              addReq("NSX-5.1-002");
              addReq("NSX-5.1-006");
              addReqOnce("NSX-5.1-009");
              addReqOnce("NSX-5.1-010");
              if (rInfo.kind == ExprEvalInfo::Kind::Invalid)
                return;
              if (rInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
                // @req NSX-5.1-007
                // @req NSX-5.3-012
                addReq("NSX-5.1-007");
                addReq("NSX-5.3-012");
                diag_.error("E3015", "sema", st->rhs ? st->rhs->loc : st->loc,
                            "right-hand side of 'integer' assignment must be an elaboration-time integer");
                if (!isDeadBranch) {
                  it->second.intHasVal = true;
                  it->second.intAssignedByStmt = true;
                  it->second.intVal = 0;
                  ++elabEpoch_;
                }
                return;
              }
              if (!isDeadBranch) {
                it->second.intHasVal = true;
                it->second.intAssignedByStmt = true;
                it->second.intVal =
                    static_cast<int32_t>(rInfo.intVal.trunc(32).getSExtValue());
                ++elabEpoch_;
              }
            } else {
              // @req NSX-5.1-014
              // @req NSX-5.1-015
              // @req NSX-5.1-017
              // @req NSX-5.1-018
              addReq("NSX-5.1-014");
              addReq("NSX-5.1-015");
              addReqOnce("NSX-5.1-017");
              if (rInfo.kind == ExprEvalInfo::Kind::Invalid)
                return;
              if (rInfo.kind == ExprEvalInfo::Kind::ConstReal) {
                diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                            "real value must be converted with '_int(...)' before assignment");
                return;
              }
              if (!isDeadBranch) {
                auto val = lowerExpr(st->rhs.get(), scopeId, it->second.width);
                bindVariableValue(fq, val, condStack, pathKey, scopeId, st->loc);
              }
            }
            return;
          } else {
            addReqOnce("NSX-1.4-002");
            addReqOnce("NSX-2.2-016");
            addReqOnce("NSX-3.1-004");
            addReqOnce("NSX-3.1-025");
            lhsOk = true;
            targetFq = fq;
          }
        } else {
          // @req NSX-2.2-015
          // @req NSX-3.1-008
          // @req NSX-A.2-022
          addReq("NSX-A.2-022");
          if (kind == SymbolEntry::Kind::Input ||
              kind == SymbolEntry::Kind::FuncIn) {
            addReq("NSX-A.2-023");
            diag_.error("E4013", "sema", st->opLoc,
                        "cannot write to input port '" + targetRaw + "'");
          } else if (kind != SymbolEntry::Kind::Reg) {
            diag_.error("E4012", "sema", st->opLoc,
                        "synchronous ':=' target '" + targetRaw +
                            "' must be a register or memory word");
          } else if (kind == SymbolEntry::Kind::Integer ||
                     kind == SymbolEntry::Kind::Variable) {
            auto rInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
            if (kind == SymbolEntry::Kind::Integer) {
              // @req NSX-5.1-002
              // @req NSX-5.1-006
              // @req NSX-5.1-009
              // @req NSX-5.1-010
              addReq("NSX-5.1-002");
              addReq("NSX-5.1-006");
              addReqOnce("NSX-5.1-009");
              addReqOnce("NSX-5.1-010");
              if (rInfo.kind == ExprEvalInfo::Kind::Invalid)
                return;
              if (rInfo.kind != ExprEvalInfo::Kind::UnsizedInt) {
                // @req NSX-5.1-007
                // @req NSX-5.3-012
                addReq("NSX-5.1-007");
                addReq("NSX-5.3-012");
                diag_.error("E3015", "sema", st->rhs ? st->rhs->loc : st->loc,
                            "right-hand side of 'integer' assignment must be an elaboration-time integer");
                if (!isDeadBranch) {
                  it->second.intHasVal = true;
                  it->second.intAssignedByStmt = true;
                  it->second.intVal = 0;
                  ++elabEpoch_;
                }
                return;
              }
              if (!isDeadBranch) {
                it->second.intHasVal = true;
                it->second.intAssignedByStmt = true;
                it->second.intVal =
                    static_cast<int32_t>(rInfo.intVal.trunc(32).getSExtValue());
                ++elabEpoch_;
              }
            } else {
              // @req NSX-5.1-014
              // @req NSX-5.1-015
              // @req NSX-5.1-017
              // @req NSX-5.1-018
              addReq("NSX-5.1-014");
              addReq("NSX-5.1-015");
              addReqOnce("NSX-5.1-017");
              if (rInfo.kind == ExprEvalInfo::Kind::Invalid)
                return;
              if (rInfo.kind == ExprEvalInfo::Kind::ConstReal) {
                diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                            "real value must be converted with '_int(...)' before assignment");
                return;
              }
              if (!isDeadBranch) {
                auto val = lowerExpr(st->rhs.get(), scopeId, it->second.width);
                bindVariableValue(fq, val, condStack, pathKey, scopeId, st->loc);
              }
            }
            return;
          } else {
            addReqOnce("NSX-2.2-015");
            addReqOnce("NSX-3.1-008");
            lhsOk = true;
            targetFq = fq;
          }
        }
      }
    }

    if (memAddrExpr)
      analyzeExpr(memAddrExpr, /*inConcat=*/false, scopeId);
    auto rhsInfo = analyzeExpr(st->rhs.get(), /*inConcat=*/false, scopeId);
    (void)rhsInfo;
    if (!lhsOk)
      return;

    if (memAddrExpr)
      collectExprSideEffects(memAddrExpr, scopeId, condStack, pathKey,
                             isDeadBranch);
    collectExprSideEffects(st->rhs.get(), scopeId, condStack, pathKey,
                           isDeadBranch);

    if (isMemTarget) {
      // @req NSX-1.4-010
      // @req NSX-3.1-012
      // @req NSX-3.1-028
      // @req NSX-3.1-029
      addReq("NSX-1.4-010");
      addReq("NSX-3.1-012");
      addReq("NSX-3.1-028");
      addReq("NSX-3.1-029");
      combDeps_.try_emplace(memTargetFq);
      RawMemWrite mw;
      mw.conds = condStack;
      mw.pathKey = pathKey;
      mw.dead = isDeadBranch;
      mw.addr = memAddrExpr;
      mw.addrScopeId = scopeId;
      mw.rhs = st->rhs.get();
      mw.rhsScopeId = scopeId;
      mw.loc = st->loc;
      const auto ai = getCachedInfo(memAddrExpr, scopeId);
      if (ai.kind == ExprEvalInfo::Kind::UnsizedInt) {
        mw.hasConstAddr = true;
        mw.constAddr = ai.intVal;
      } else if (memAddrExpr->kind == ExprAST::Kind::BitsLit &&
                 !memAddrExpr->hasZ) {
        mw.hasConstAddr = true;
        mw.constAddr = llvm::APInt(
            memAddrExpr->bitWidth,
            memAddrExpr->hexVal.empty() ? "0" : memAddrExpr->hexVal, 16);
      }
      if ((elabEpoch_ > 0 || inSimInit_) && !isDeadBranch) {
        freezeCondStack(mw.conds, st->loc);
        unsigned minAddrW = std::max(
            1U, llvm::Log2_32_Ceil(std::max(2U, syms_.at(memTargetFq).memDepth)));
        if (ai.kind == ExprEvalInfo::Kind::UnsizedInt && !ai.intVal.isNegative()) {
          unsigned aw = std::max(minAddrW, std::max(1U, ai.intVal.getActiveBits()));
          mw.preLoweredAddr = lowerExpr(memAddrExpr, scopeId, aw);
        } else if (ai.kind == ExprEvalInfo::Kind::SizedSig) {
          mw.preLoweredAddr = lowerExpr(memAddrExpr, scopeId, ai.w.s);
        }
        if (rhsInfo.kind != ExprEvalInfo::Kind::Invalid &&
            rhsInfo.kind != ExprEvalInfo::Kind::ConstReal) {
          mw.preLoweredRhs = lowerExpr(st->rhs.get(), scopeId, syms_.at(memTargetFq).width);
        }
      }
      memWrites_[memTargetFq].push_back(std::move(mw));
      return;
    }

    if (isWholeStructTarget && structLayout) {
      for (const auto &ml : structLayout->members) {
        std::string mFq = structElemFq + "__m__" + ml.name;
        RawGuardedStmt gs;
        gs.conds = condStack;
        gs.pathKey = pathKey;
        gs.dead = isDeadBranch;
        gs.rhs = st->rhs.get();
        gs.rhsScopeId = scopeId;
        gs.loc = st->loc;
        gs.sliceMsb = static_cast<int>(ml.msb);
        gs.sliceLsb = static_cast<int>(ml.lsb);
        gs.sliceSrcW = structLayout->totalWidth;
        prepareGuardedStmt(gs, ml.width);
        if (!structIsReg) {
          addReq("NSX-3.1-005");
          addCombOrInoutWrite(mFq, std::move(gs));
        } else {
          combDeps_.try_emplace(mFq);
          regWrites_[mFq].push_back(std::move(gs));
        }
      }
      return;
    }

    RawGuardedStmt gs;
    gs.conds = condStack;
    gs.pathKey = pathKey;
    gs.dead = isDeadBranch;
    gs.rhs = st->rhs.get();
    gs.rhsScopeId = scopeId;
    gs.loc = st->loc;

    if (rhsInfo.kind == ExprEvalInfo::Kind::ConstReal) {
      diag_.error("E4012", "sema", st->rhs ? st->rhs->loc : st->loc,
                  "real expression must be converted with '_int(...)' before assignment");
      return;
    }
    makeGuardedExprWrite(targetFq, st->isSync, gs, syms_.at(targetFq).width);
    return;
  }

  void dfsComb(const std::string &u, std::map<std::string, int> &color,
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

  ExprEvalInfo analyzeExpr(const ExprAST *e, bool inConcat, unsigned scopeId) {
    if (!e)
      return {};
    auto cacheIt = exprCache_.find({scopeId, elabEpoch_, e});
    if (cacheIt != exprCache_.end()) {
      if (inConcat && (cacheIt->second.kind == ExprEvalInfo::Kind::UnsizedInt ||
                       cacheIt->second.kind == ExprEvalInfo::Kind::ConstReal)) {
        addReq("EBNF-049");
        diag_.error("E4014", "sema", e->loc,
                    cacheIt->second.kind == ExprEvalInfo::Kind::ConstReal
                        ? "real expression cannot be used directly in concatenation"
                        : "unsized integer cannot be used directly in concatenation");
        return {};
      }
      return cacheIt->second;
    }

    ExprEvalInfo res;
    switch (e->kind) {
    case ExprAST::Kind::Ident: {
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
          res.kind = ExprEvalInfo::Kind::Invalid;
          break;
        }
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {64, 64, 64};
        break;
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
          res.kind = ExprEvalInfo::Kind::Invalid;
          break;
        }
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {32, 32, 32};
        break;
      }
      std::string rawFq = qualify(scopeId, e->name);
      std::string fq = resolveIdentReadFq(scopeId, e->name);
      if (fq != rawFq) {
        // @req NSX-1.2-018
        addReq("NSX-1.2-018");
      }
      if (!syms_.count(fq)) {
        auto psit = scopes_[scopeId].paramStrs.find(e->name);
        if (psit != scopes_[scopeId].paramStrs.end()) {
          addReq("NSX-1.5-010");
          diag_.error("E4012", "sema", e->loc,
                      "string parameter '" + e->name +
                          "' cannot be used in an expression");
          res.kind = ExprEvalInfo::Kind::Invalid;
          break;
        }
        auto pit = scopes_[scopeId].paramInts.find(e->name);
        if (pit != scopes_[scopeId].paramInts.end()) {
          if (!pit->second.has_value()) {
            // @req NSX-1.5-012
            // @req NSX-1.5-014
            // @req NSX-1.5-015
            addReq("NSX-1.5-014");
            addReq("NSX-1.5-015");
            diag_.error("E4010", "sema", e->loc,
                        "unset integer parameter '" + e->name + "'");
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          addReq("NSX-1.5-012");
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(
              256, static_cast<uint64_t>(static_cast<int64_t>(*pit->second)),
              /*isSigned=*/true);
          break;
        }
      }
      auto it = syms_.find(fq);
      if (it == syms_.end()) {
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
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
      }
      if (it->second.kind == SymbolEntry::Kind::Integer) {
        // @req NSX-2.1-001
        // @req NSX-5.1-001
        // @req NSX-5.1-008
        if (forbidStmtInteger_ && it->second.intAssignedByStmt) {
          addReq("NSX-5.1-018");
          diag_.error("E4010", "sema", e->loc,
                      "statement-assigned 'integer' '" + e->name +
                          "' cannot be used in static width or array count");
          res.kind = ExprEvalInfo::Kind::Invalid;
          break;
        }
        if (!it->second.intHasVal) {
          // @req NSX-5.3-013
          addReq("NSX-5.1-006");
          addReq("NSX-5.3-013");
          addReq("NSX-5.3-024");
          diag_.error("E3016", "sema", e->loc,
                      "reading unset 'integer' '" + e->name + "'");
          res.kind = ExprEvalInfo::Kind::Invalid;
          break;
        }
        addReqOnce("NSX-2.1-001");
        addReq("NSX-5.1-001");
        addReq("NSX-5.1-002");
        addReqOnce("NSX-5.1-008");
        res.kind = ExprEvalInfo::Kind::UnsizedInt;
        res.intVal = llvm::APInt(
            256, static_cast<uint64_t>(static_cast<int64_t>(it->second.intVal)),
            /*isSigned=*/true);
        break;
      }
      if (it->second.kind == SymbolEntry::Kind::Variable) {
        if (!it->second.varBinding) {
          addReq("NSX-5.2-005");
          diag_.error("E4013", "sema", e->loc,
                      "reading unassigned 'variable' '" + e->name + "'");
          res.kind = ExprEvalInfo::Kind::Invalid;
          break;
        }
        addReq("NSX-5.2-001");
        addReq("NSX-5.2-003");
        unsigned sigW = it->second.width;
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {sigW, sigW, sigW};
        break;
      }
      if (it->second.kind == SymbolEntry::Kind::Mem) {
        diag_.error("E4016", "sema", e->loc,
                    "memory '" + e->name + "' requires an address index");
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
      }
      if (it->second.kind == SymbolEntry::Kind::StructVar &&
          it->second.structArrayLen > 0) {
        diag_.error("E4016", "sema", e->loc,
                    "struct array '" + e->name + "' requires an index");
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
      }
      if (it->second.kind == SymbolEntry::Kind::Output ||
          it->second.kind == SymbolEntry::Kind::FuncOut)
        referencedOutputs_.insert(fq);
      if (it->second.kind == SymbolEntry::Kind::Input ||
          it->second.role == "child_output") {
        // @req NSX-3.1-015
        addReqOnce("NSX-3.1-015");
      }
      if (it->second.kind == SymbolEntry::Kind::FuncIn ||
          it->second.kind == SymbolEntry::Kind::FuncOut ||
          it->second.kind == SymbolEntry::Kind::FuncSelf) {
        // @req NSX-1.3-022
        // @req NSX-4.1-003
        addReqOnce("NSX-1.3-022");
        addReqOnce("NSX-4.1-003");
        if (it->second.kind == SymbolEntry::Kind::FuncIn) {
          // @req NSX-4.1-004
          addReqOnce("NSX-4.1-004");
        }
      }
      // @req NSX-2.2-003
      // @req NSX-2.2-023
      addReqOnce("NSX-2.2-003");
      addReqOnce("NSX-2.2-023");
      unsigned sigW = it->second.width;
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {sigW, sigW, sigW};
      break;
    }

    case ExprAST::Kind::MemberAccess: {
      auto fqOpt = resolveMemberAccessFq(e, scopeId, /*emitDiag=*/true);
      if (!fqOpt) {
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
      }
      const auto &sym = syms_.at(*fqOpt);
      unsigned sigW = sym.width;
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {sigW, sigW, sigW};
      break;
    }

    case ExprAST::Kind::Call: {
      if (e->callee && e->callee->kind == ExprAST::Kind::Ident) {
        const std::string &bn = e->callee->name;
        if (bn == "_time") {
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
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          if (!e->callArgs.empty()) {
            diag_.error("E4014", "sema", e->loc,
                        "'_time()' takes no arguments");
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          res.kind = ExprEvalInfo::Kind::SizedSig;
          res.w = {64, 64, 64};
          break;
        }
        if (bn == "_int" || bn == "_real" || bn == "_sqrt" || bn == "_pow" ||
            bn == "_log10") {
          // @req NSX-2.5-008
          // @req NSX-2.5-009
          // @req NSX-2.5-010
          addReq("EBNF-074");
          addReq("NSX-2.5-007");
          addReq("NSX-2.5-008");
          addReq("NSX-2.5-009");
          addReq("NSX-2.5-010");
          size_t expArgs = (bn == "_pow") ? 2 : 1;
          for (const auto &ca : e->callArgs) {
            if (!ca.paramName.empty()) {
              diag_.error("E4014", "sema", ca.loc,
                          "'" + bn + "' does not accept named arguments");
              res.kind = ExprEvalInfo::Kind::Invalid;
              break;
            }
          }
          if (res.kind == ExprEvalInfo::Kind::Invalid &&
              !e->callArgs.empty() && !e->callArgs[0].paramName.empty())
            break;
          if (e->callArgs.size() != expArgs) {
            diag_.error("E4014", "sema", e->loc,
                        "expected " + std::to_string(expArgs) +
                            " argument(s) for '" + bn + "'");
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          std::vector<ExprEvalInfo> aInfos;
          bool badArg = false;
          for (const auto &ca : e->callArgs) {
            auto ai = analyzeExpr(ca.expr.get(), /*inConcat=*/false, scopeId);
            if (ai.kind == ExprEvalInfo::Kind::Invalid)
              badArg = true;
            aInfos.push_back(std::move(ai));
          }
          if (badArg) {
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          auto toConstDouble = [&](const ExprEvalInfo &ai,
                                   const SourceLoc &aloc,
                                   double &outD) -> bool {
            if (ai.kind == ExprEvalInfo::Kind::ConstReal) {
              outD = ai.realVal;
              return true;
            }
            if (ai.kind == ExprEvalInfo::Kind::UnsizedInt) {
              outD = ai.intVal.signedRoundToDouble();
              return true;
            }
            diag_.error("E4010", "sema", aloc,
                        "argument to constant math function '" + bn +
                            "' must be an elaboration-time numeric value");
            return false;
          };
          double d0 = 0.0, d1 = 0.0;
          if (!toConstDouble(aInfos[0], e->callArgs[0].loc, d0)) {
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          if (bn == "_pow" &&
              !toConstDouble(aInfos[1], e->callArgs[1].loc, d1)) {
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          if (bn == "_real") {
            if (!std::isfinite(d0)) {
              diag_.error("E4019", "sema", e->loc,
                          "non-finite real value in '_real'");
              res.kind = ExprEvalInfo::Kind::Invalid;
              break;
            }
            res.kind = ExprEvalInfo::Kind::ConstReal;
            res.realVal = d0;
          } else if (bn == "_sqrt") {
            if (d0 < 0.0 || !std::isfinite(std::sqrt(d0))) {
              diag_.error("E4019", "sema", e->loc,
                          "invalid domain argument to '_sqrt'");
              res.kind = ExprEvalInfo::Kind::Invalid;
              break;
            }
            res.kind = ExprEvalInfo::Kind::ConstReal;
            res.realVal = std::sqrt(d0);
          } else if (bn == "_pow") {
            double pr = std::pow(d0, d1);
            if (!std::isfinite(pr)) {
              diag_.error("E4019", "sema", e->loc,
                          "invalid domain or overflow in '_pow'");
              res.kind = ExprEvalInfo::Kind::Invalid;
              break;
            }
            res.kind = ExprEvalInfo::Kind::ConstReal;
            res.realVal = pr;
          } else if (bn == "_log10") {
            // @req NSX-2.5-011
            // @req NSX-2.5-012
            addReq("NSX-2.5-011");
            if (d0 <= 0.0 || !std::isfinite(std::log10(d0))) {
              addReq("NSX-2.5-012");
              diag_.error("E4019", "sema", e->loc,
                          "invalid domain argument to '_log10'");
              res.kind = ExprEvalInfo::Kind::Invalid;
              break;
            }
            res.kind = ExprEvalInfo::Kind::ConstReal;
            res.realVal = std::log10(d0);
          } else {
            double tr = std::trunc(d0);
            if (!std::isfinite(tr) || tr < -9.22e18 || tr > 9.22e18) {
              diag_.error("E4019", "sema", e->loc,
                          "value out of integer range in '_int'");
              res.kind = ExprEvalInfo::Kind::Invalid;
              break;
            }
            res.kind = ExprEvalInfo::Kind::UnsizedInt;
            res.intVal = llvm::APInt(
                256, static_cast<uint64_t>(static_cast<int64_t>(tr)),
                /*isSigned=*/true);
          }
          break;
        }
      }
      for (const auto &ca : e->callArgs)
        analyzeExpr(ca.expr.get(), /*inConcat=*/false, scopeId);
      auto nfc = classifyNonFuncCall(e, scopeId);
      if (nfc.kind == NonFuncCallInfo::Kind::ProcCall ||
          nfc.kind == NonFuncCallInfo::Kind::ProcInvoke) {
        // @req NSX-4.2-003
        // @req NSX-4.2-030
        if (nfc.kind == NonFuncCallInfo::Kind::ProcInvoke)
          addReq("NSX-4.2-030");
        const auto &pSym = syms_.at(nfc.target);
        size_t fCnt = pSym.procFormalRegs.size();
        for (const auto &ca : e->callArgs) {
          if (!ca.paramName.empty()) {
            diag_.error("E4014", "sema", ca.loc,
                        "procedure call does not accept named arguments");
            return {};
          }
        }
        if (!e->callArgs.empty() && e->callArgs.size() != fCnt) {
          addReq("NSX-4.2-003");
          diag_.error("E4014", "sema", e->loc,
                      "expected 0 or " + std::to_string(fCnt) +
                          " argument(s) for procedure '" + pSym.displayName + "'");
          return {};
        }
        if (e->callArgs.empty() && fCnt > 0)
          addReq("NSX-4.2-003");
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {1, 1, 1};
        break;
      }
      if (nfc.kind == NonFuncCallInfo::Kind::StateCall) {
        // @req NSX-4.3-013
        if (!e->callArgs.empty()) {
          diag_.error("E4014", "sema", e->loc,
                      "state call '" + nfc.target + "()' takes no arguments");
          return {};
        }
        addReq("NSX-4.3-013");
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {1, 1, 1};
        break;
      }
      auto fqOpt = resolveCalleeFq(e, scopeId, /*emitDiag=*/true);
      if (!fqOpt) {
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
      }
      const auto &sym = syms_.at(*fqOpt);
      const auto &params = sym.funcParams;
      std::string prefix = scopes_[sym.declScopeId].prefix;
      std::string callDisplayName = e->callee ? (e->callee->kind == ExprAST::Kind::MemberAccess ? e->callee->name : e->callee->name) : e->name;

      bool hasNamed = false;
      bool hasPositional = false;
      for (const auto &ca : e->callArgs) {
        if (!ca.paramName.empty())
          hasNamed = true;
        else
          hasPositional = true;
      }
      if (hasNamed && hasPositional) {
        diag_.error("E4014", "sema", e->loc,
                    "cannot mix named and positional arguments in call to '" +
                        callDisplayName + "'");
        break;
      }
      if (hasNamed) {
        std::set<std::string> seenParams;
        std::vector<std::string> rawParams;
        for (const auto &pfq : params) {
          rawParams.push_back(
              (pfq.size() > prefix.size() &&
               pfq.compare(0, prefix.size(), prefix) == 0)
                  ? pfq.substr(prefix.size())
                  : pfq);
        }
        for (const auto &ca : e->callArgs) {
          if (std::find(rawParams.begin(), rawParams.end(), ca.paramName) ==
              rawParams.end()) {
            diag_.error("E4014", "sema", ca.loc,
                        "unknown parameter '" + ca.paramName + "' in call to '" +
                            callDisplayName + "'");
            break;
          }
          if (!seenParams.insert(ca.paramName).second) {
            diag_.error("E4014", "sema", ca.loc,
                        "duplicate argument for parameter '" + ca.paramName +
                            "'");
            break;
          }
        }
        if (seenParams.size() != rawParams.size()) {
          diag_.error("E4014", "sema", e->loc,
                      "wrong number of named arguments in call to '" +
                          callDisplayName + "'");
          break;
        }
      } else if (e->callArgs.size() != params.size()) {
        diag_.error("E4014", "sema", e->loc,
                    "expected " + std::to_string(params.size()) +
                        " argument(s) for control port '" + callDisplayName +
                        "', got " + std::to_string(e->callArgs.size()));
        break;
      }
      if (sym.funcReturn.empty()) {
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {1, 1, 1};
      } else {
        const auto &rSym = syms_.at(sym.funcReturn);
        if (rSym.kind == SymbolEntry::Kind::Output)
          referencedOutputs_.insert(sym.funcReturn);
        unsigned retW = rSym.width;
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {retW, retW, retW};
      }
      break;
    }

    case ExprAST::Kind::IncDec: {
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
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
      }
      bool isStructReg =
          (it->second.kind == SymbolEntry::Kind::StructVar &&
           it->second.structIsReg && it->second.structArrayLen == 0);
      if (it->second.kind != SymbolEntry::Kind::Reg && !isStructReg) {
        diag_.error("E4012", "sema", e->loc,
                    "increment/decrement target '" + e->name +
                        "' must be a register");
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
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
      unsigned sigW = it->second.width;
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {sigW, sigW, sigW};
      break;
    }

    case ExprAST::Kind::BitSelect: {
      if (e->children[0]->kind == ExprAST::Kind::Ident) {
        std::string fq = qualify(scopeId, e->children[0]->name);
        auto mit = syms_.find(fq);
        if (mit != syms_.end() && mit->second.kind == SymbolEntry::Kind::Mem) {
          auto idxInfo = analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
          if (idxInfo.kind == ExprEvalInfo::Kind::Invalid)
            break;
          // @req NSX-1.4-009
          // @req NSX-2.2-002
          // @req NSX-3.1-013
          // @req NSX-3.1-014
          addReq("NSX-1.4-009");
          addReq("NSX-2.2-002");
          addReq("NSX-3.1-013");
          unsigned memW = mit->second.width;
          res.kind = ExprEvalInfo::Kind::SizedSig;
          res.w = {memW, memW, memW};
          break;
        }
      }
      auto rs = tryResolveStructElem(e, scopeId, /*emitDiag=*/true);
      if (rs.matched) {
        if (rs.valid) {
          res.kind = ExprEvalInfo::Kind::SizedSig;
          res.w = {rs.layout->totalWidth, rs.layout->totalWidth,
                   rs.layout->totalWidth};
        }
        break;
      }
      auto baseInfo = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
      auto idxInfo = analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
      if (baseInfo.kind == ExprEvalInfo::Kind::Invalid ||
          idxInfo.kind == ExprEvalInfo::Kind::Invalid)
        break;
      if (baseInfo.kind == ExprEvalInfo::Kind::UnsizedInt ||
          baseInfo.kind == ExprEvalInfo::Kind::ConstReal) {
        diag_.error("E4016", "sema", e->loc,
                    baseInfo.kind == ExprEvalInfo::Kind::ConstReal
                        ? "cannot bit-select from real value"
                        : "cannot bit-select from unsized integer");
        break;
      }
      if (idxInfo.kind == ExprEvalInfo::Kind::ConstReal) {
        diag_.error("E4016", "sema", e->idx1Loc,
                    "bit-select index cannot be a real value");
        break;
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
          break;
        }
      } else {
        // @req NSX-2.4-022
        // @req NSX-2.4-023
        addReq("NSX-2.4-022");
        addReq("NSX-2.4-023");
      }
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {1, 1, 1};
      break;
    }

    case ExprAST::Kind::Slice: {
      if (e->children[0]->kind == ExprAST::Kind::Ident) {
        std::string fq = qualify(scopeId, e->children[0]->name);
        auto mit = syms_.find(fq);
        if (mit != syms_.end() && mit->second.kind == SymbolEntry::Kind::Mem) {
          diag_.error("E4015", "sema", e->loc,
                      "cannot slice memory '" + e->children[0]->name +
                          "' directly without word address");
          break;
        }
      }
      auto baseInfo = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
      auto i1Info = analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
      auto i2Info = analyzeExpr(e->children[2].get(), /*inConcat=*/false, scopeId);
      if (baseInfo.kind == ExprEvalInfo::Kind::Invalid ||
          i1Info.kind == ExprEvalInfo::Kind::Invalid ||
          i2Info.kind == ExprEvalInfo::Kind::Invalid)
        break;
      if (baseInfo.kind == ExprEvalInfo::Kind::UnsizedInt ||
          baseInfo.kind == ExprEvalInfo::Kind::ConstReal) {
        diag_.error("E4016", "sema", e->loc,
                    baseInfo.kind == ExprEvalInfo::Kind::ConstReal
                        ? "cannot slice real value"
                        : "cannot slice unsized integer");
        break;
      }
      if (i1Info.kind != ExprEvalInfo::Kind::UnsizedInt ||
          i2Info.kind != ExprEvalInfo::Kind::UnsizedInt) {
        // @req NSX-2.4-004
        addReq("NSX-2.4-004");
        diag_.error("E4015", "sema", e->idx1Loc,
                    "slice bounds must be elaboration-time constant integers");
        break;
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
                    "slice bounds out of range for width " +
                        std::to_string(baseW));
        break;
      }
      addReq("NSX-2.4-007");
      unsigned outW = static_cast<unsigned>(std::llabs(i1 - i2) + 1);
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {outW, outW, outW};
      break;
    }

    case ExprAST::Kind::UIntLit: {
      res.kind = ExprEvalInfo::Kind::UnsizedInt;
      res.intVal = llvm::APInt(256, 0);
      for (char c : e->uintText)
        res.intVal = res.intVal * 10 + static_cast<uint64_t>(c - '0');
      break;
    }

    case ExprAST::Kind::StringLit: {
      res.kind = ExprEvalInfo::Kind::Invalid;
      break;
    }

    case ExprAST::Kind::BitsLit: {
      addReqOnce("NSX-2.2-003");
      addReqOnce("NSX-2.2-023");
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {e->bitWidth, e->bitWidth, e->bitWidth};
      break;
    }

    case ExprAST::Kind::RealLit: {
      // @req NSX-2.1-002
      addReq("EBNF-097");
      addReq("NSX-2.1-001");
      addReq("NSX-2.1-002");
      res.kind = ExprEvalInfo::Kind::ConstReal;
      res.realVal = e->realVal;
      break;
    }

    case ExprAST::Kind::NamedBitsLit: {
      addReq("EBNF-098");
      addReq("NSX-2.1-023");
      std::string fq = qualify(scopeId, e->name);
      std::optional<int64_t> nw;
      if (!syms_.count(fq)) {
        auto pit = scopes_[scopeId].paramInts.find(e->name);
        if (pit != scopes_[scopeId].paramInts.end()) {
          if (!pit->second.has_value()) {
            addReq("NSX-1.5-015");
            diag_.error("E4010", "sema", e->loc,
                        "unset parameter '" + e->name +
                            "' used as literal width");
            break;
          }
          nw = static_cast<int64_t>(*pit->second);
        }
      }
      if (!nw) {
        auto sit = syms_.find(fq);
        if (sit == syms_.end()) {
          diag_.error("E4021", "sema", e->loc,
                      "undeclared identifier '" + e->name +
                          "' used as literal width");
          break;
        }
        if (sit->second.kind != SymbolEntry::Kind::Integer) {
          diag_.error("E4010", "sema", e->loc,
                      "named literal width '" + e->name +
                          "' must be an integer or parameter");
          break;
        }
        if (forbidStmtInteger_ && sit->second.intAssignedByStmt) {
          addReq("NSX-5.1-018");
          diag_.error("E4010", "sema", e->loc,
                      "statement-assigned 'integer' '" + e->name +
                          "' cannot be used as literal width here");
          break;
        }
        if (!sit->second.intHasVal) {
          diag_.error("E3016", "sema", e->loc,
                      "reading unset 'integer' '" + e->name + "'");
          break;
        }
        nw = static_cast<int64_t>(sit->second.intVal);
      }
      if (*nw < 1 || *nw > 65535) {
        addReq("NSX-A.2-018");
        diag_.error("E4010", "sema", e->loc,
                    "literal bitwidth '" + e->name + "' must be positive");
        break;
      }
      unsigned w = static_cast<unsigned>(*nw);
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {w, w, w};
      break;
    }

    case ExprAST::Kind::WidthCast: {
      unsigned cw = e->castWidth;
      const ExprAST *valAst = e->children[0].get();
      if (e->children.size() == 2) {
        auto wInfo = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
        if (wInfo.kind == ExprEvalInfo::Kind::Invalid)
          break;
        if (wInfo.kind != ExprEvalInfo::Kind::UnsizedInt ||
            wInfo.intVal.sle(0) || wInfo.intVal.uge(65536)) {
          addReq("NSX-A.2-018");
          diag_.error("E4010", "sema", e->children[0]->loc,
                      "cast width must be a positive elaboration-time integer");
          break;
        }
        cw = static_cast<unsigned>(wInfo.intVal.getZExtValue());
        valAst = e->children[1].get();
      } else if (cw < 1) {
        addReq("NSX-A.2-018");
        diag_.error("E4010", "sema", e->loc, "cast width must be at least 1");
        break;
      }
      auto sub = analyzeExpr(valAst, /*inConcat=*/false, scopeId);
      if (sub.kind == ExprEvalInfo::Kind::Invalid)
        break;
      if (sub.kind == ExprEvalInfo::Kind::ConstReal) {
        diag_.error("E4012", "sema", e->loc,
                    "real value must be converted with '_int(...)' before width cast");
        break;
      }
      addReq(e->isSignedCast ? "NSX-2.4-016" : "NSX-2.4-014");
      addReq(e->isSignedCast ? "NSX-2.4-017" : "NSX-2.4-015");
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {cw, cw, cw};
      break;
    }

    case ExprAST::Kind::Concat: {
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
      unsigned sumT = 0, sumS = 0;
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
      if (!bad) {
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {sumT, sumS, sumS};
      }
      break;
    }

    case ExprAST::Kind::Replicate: {
      auto nInfo = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
      auto elemInfo = analyzeExpr(e->children[1].get(), /*inConcat=*/true, scopeId);
      if (nInfo.kind == ExprEvalInfo::Kind::Invalid ||
          elemInfo.kind == ExprEvalInfo::Kind::Invalid ||
          elemInfo.kind == ExprEvalInfo::Kind::ConstReal ||
          elemInfo.kind == ExprEvalInfo::Kind::UnsizedInt)
        break;
      if (nInfo.kind != ExprEvalInfo::Kind::UnsizedInt ||
          nInfo.intVal.sle(0) || nInfo.intVal.uge(65536)) {
        // @req NSX-2.4-012
        addReq("NSX-2.4-012");
        diag_.error("E4010", "sema", e->children[0]->loc,
                    "replication count must be a positive elaboration-time integer");
        break;
      }
      // @req NSX-2.4-013
      addReq("NSX-2.4-011");
      addReq("NSX-2.4-013");
      unsigned count = static_cast<unsigned>(nInfo.intVal.getZExtValue());
      res.kind = ExprEvalInfo::Kind::SizedSig;
      res.w = {count * elemInfo.w.t, count * elemInfo.w.s, count * elemInfo.w.s};
      break;
    }

    case ExprAST::Kind::Unary: {
      auto sub = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
      if (sub.kind == ExprEvalInfo::Kind::Invalid)
        break;
      if (sub.kind == ExprEvalInfo::Kind::ConstReal) {
        if (e->unaryOp == UnaryOpKind::Negate) {
          res.kind = ExprEvalInfo::Kind::ConstReal;
          res.realVal = -sub.realVal;
        } else if (e->unaryOp == UnaryOpKind::Plus) {
          res.kind = ExprEvalInfo::Kind::ConstReal;
          res.realVal = sub.realVal;
        } else {
          diag_.error("E4016", "sema", e->loc,
                      "unary operator is not permitted on real value");
        }
        break;
      }
      // @req EBNF-096
      if (e->unaryOp == UnaryOpKind::Negate) {
        if (sub.kind == ExprEvalInfo::Kind::UnsizedInt) {
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = -sub.intVal;
        } else {
          addReq("EBNF-096");
          res.kind = ExprEvalInfo::Kind::SizedSig;
          res.w = {sub.w.t, sub.w.v, sub.w.v};
        }
        break;
      }
      if (e->unaryOp == UnaryOpKind::Plus) {
        if (sub.kind == ExprEvalInfo::Kind::UnsizedInt) {
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = sub.intVal;
        } else {
          res.kind = ExprEvalInfo::Kind::SizedSig;
          res.w = {sub.w.t, sub.w.v, sub.w.v};
        }
        break;
      }
      if (sub.kind == ExprEvalInfo::Kind::UnsizedInt) {
        if (e->unaryOp == UnaryOpKind::Not) {
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(256, sub.intVal.isZero() ? 1 : 0);
        } else {
          diag_.error("E4016", "sema", e->loc,
                      "bitwise unary/reduction requires a sized signal");
        }
        break;
      }
      if (e->unaryOp == UnaryOpKind::BitNot) {
        // @req NSX-2.2-027
        // @req NSX-2.3-034
        addReq("NSX-2.3-007");
        addReqOnce("NSX-2.2-027");
        addReqOnce("NSX-2.3-034");
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {sub.w.t, sub.w.v, sub.w.v};
      } else if (e->unaryOp == UnaryOpKind::Not) {
        // @req NSX-2.2-029
        addReqOnce("NSX-2.2-029");
        addReqOnce("NSX-2.3-018");
        addReqOnce("NSX-2.3-019");
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {1, 1, 1};
      } else {
        // @req NSX-2.3-010
        addReqOnce("NSX-2.2-029");
        addReqOnce("NSX-2.3-010");
        if (sub.w.s < 2) {
          diag_.error("E4017", "sema", e->loc,
                      "reduction operator requires signal width of at least 2");
          break;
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
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {1, 1, 1};
      }
      break;
    }

    case ExprAST::Kind::Binary: {
      auto lhs = analyzeExpr(e->children[0].get(), /*inConcat=*/false, scopeId);
      auto rhs = analyzeExpr(e->children[1].get(), /*inConcat=*/false, scopeId);
      if (lhs.kind == ExprEvalInfo::Kind::Invalid ||
          rhs.kind == ExprEvalInfo::Kind::Invalid)
        break;

      if (lhs.kind == ExprEvalInfo::Kind::ConstReal ||
          rhs.kind == ExprEvalInfo::Kind::ConstReal) {
        if (lhs.kind == ExprEvalInfo::Kind::SizedSig ||
            rhs.kind == ExprEvalInfo::Kind::SizedSig) {
          diag_.error("E4016", "sema", e->loc,
                      "real operand cannot be combined with runtime signal");
          break;
        }
        double ld = (lhs.kind == ExprEvalInfo::Kind::ConstReal)
                        ? lhs.realVal
                        : lhs.intVal.signedRoundToDouble();
        double rd = (rhs.kind == ExprEvalInfo::Kind::ConstReal)
                        ? rhs.realVal
                        : rhs.intVal.signedRoundToDouble();
        switch (e->binaryOp) {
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
            diag_.error("E4019", "sema", e->loc,
                        "division by zero in real expression");
          } else {
            res.kind = ExprEvalInfo::Kind::ConstReal;
            res.realVal = ld / rd;
          }
          break;
        case BinaryOpKind::Eq:
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(256, ld == rd ? 1 : 0);
          break;
        case BinaryOpKind::Ne:
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(256, ld != rd ? 1 : 0);
          break;
        case BinaryOpKind::Lt:
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(256, ld < rd ? 1 : 0);
          break;
        case BinaryOpKind::Le:
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(256, ld <= rd ? 1 : 0);
          break;
        case BinaryOpKind::Gt:
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(256, ld > rd ? 1 : 0);
          break;
        case BinaryOpKind::Ge:
          res.kind = ExprEvalInfo::Kind::UnsizedInt;
          res.intVal = llvm::APInt(256, ld >= rd ? 1 : 0);
          break;
        default:
          diag_.error("E4016", "sema", e->loc,
                      "operator is not valid on real operands");
          break;
        }
        if (res.kind == ExprEvalInfo::Kind::ConstReal &&
            !std::isfinite(res.realVal)) {
          diag_.error("E4019", "sema", e->loc, "non-finite real result");
          res.kind = ExprEvalInfo::Kind::Invalid;
        }
        break;
      }

      if (lhs.kind == ExprEvalInfo::Kind::UnsizedInt &&
          rhs.kind == ExprEvalInfo::Kind::SizedSig) {
        if (e->binaryOp == BinaryOpKind::Div ||
            e->binaryOp == BinaryOpKind::Mod) {
          addReq("NSX-2.3-023");
          diag_.error("E4016", "sema", e->loc,
                      "division and modulo are not allowed on runtime signals");
        } else {
          // @req NSX-2.2-008
          addReq("NSX-2.2-008");
          diag_.error("E4018", "sema", e->loc,
                      "unsized integer left operand cannot be inferred from right signal");
        }
        break;
      }

      if (lhs.kind == ExprEvalInfo::Kind::UnsizedInt &&
          rhs.kind == ExprEvalInfo::Kind::UnsizedInt) {
        // @req NSX-2.2-009
        // @req NSX-2.2-010
        addReq("NSX-A.2-028");
        addReqOnce("NSX-2.2-009");
        addReqOnce("NSX-2.2-010");
        res.kind = ExprEvalInfo::Kind::UnsizedInt;
        const auto &lv = lhs.intVal;
        const auto &rv = rhs.intVal;
        switch (e->binaryOp) {
        case BinaryOpKind::Add: res.intVal = lv + rv; break;
        case BinaryOpKind::Sub: res.intVal = lv - rv; break;
        case BinaryOpKind::Mul: res.intVal = lv * rv; break;
        case BinaryOpKind::Div:
          if (rv.isZero()) {
            diag_.error("E4019", "sema", e->loc,
                        "division by zero in constant expression");
            res.kind = ExprEvalInfo::Kind::Invalid;
          } else {
            res.intVal = lv.sdiv(rv);
          }
          break;
        case BinaryOpKind::Mod:
          if (rv.isZero()) {
            diag_.error("E4019", "sema", e->loc,
                        "modulo by zero in constant expression");
            res.kind = ExprEvalInfo::Kind::Invalid;
          } else {
            res.intVal = lv.srem(rv);
          }
          break;
        case BinaryOpKind::BitAnd: res.intVal = lv & rv; break;
        case BinaryOpKind::BitOr: res.intVal = lv | rv; break;
        case BinaryOpKind::BitXor: res.intVal = lv ^ rv; break;
        case BinaryOpKind::Shl:
          if (rv.isNegative()) {
            diag_.error("E4019", "sema", e->loc,
                        "negative constant shift amount is not allowed");
            res.kind = ExprEvalInfo::Kind::Invalid;
          } else {
            unsigned sh = rv.getActiveBits() > 16 ? 256 : static_cast<unsigned>(rv.getZExtValue());
            res.intVal = lv.shl(sh);
          }
          break;
        case BinaryOpKind::Shr:
          if (rv.isNegative()) {
            diag_.error("E4019", "sema", e->loc,
                        "negative constant shift amount is not allowed");
            res.kind = ExprEvalInfo::Kind::Invalid;
          } else {
            unsigned sh = rv.getActiveBits() > 16 ? 256 : static_cast<unsigned>(rv.getZExtValue());
            res.intVal = lv.lshr(sh);
          }
          break;
        case BinaryOpKind::Eq: res.intVal = llvm::APInt(256, lv == rv ? 1 : 0); break;
        case BinaryOpKind::Ne: res.intVal = llvm::APInt(256, lv != rv ? 1 : 0); break;
        case BinaryOpKind::Lt: res.intVal = llvm::APInt(256, lv.slt(rv) ? 1 : 0); break;
        case BinaryOpKind::Le: res.intVal = llvm::APInt(256, lv.sle(rv) ? 1 : 0); break;
        case BinaryOpKind::Gt: res.intVal = llvm::APInt(256, lv.sgt(rv) ? 1 : 0); break;
        case BinaryOpKind::Ge: res.intVal = llvm::APInt(256, lv.sge(rv) ? 1 : 0); break;
        case BinaryOpKind::LogAnd: res.intVal = llvm::APInt(256, (!lv.isZero() && !rv.isZero()) ? 1 : 0); break;
        case BinaryOpKind::LogOr: res.intVal = llvm::APInt(256, (!lv.isZero() || !rv.isZero()) ? 1 : 0); break;
        }
        break;
      }

      res.kind = ExprEvalInfo::Kind::SizedSig;
      WidthTriple lw = lhs.w;
      bool rInt = (rhs.kind == ExprEvalInfo::Kind::UnsizedInt);
      switch (e->binaryOp) {
      case BinaryOpKind::Add:
      case BinaryOpKind::Sub: {
        // @req NSX-2.2-024
        addReq("NSX-2.3-004");
        addReq("NSX-2.3-005");
        addReqOnce("NSX-2.2-024");
        if (rInt) {
          // @req NSX-2.2-007
          addReqOnce("NSX-2.2-007");
        }
        WidthTriple rw = rInt ? WidthTriple{lw.s, lw.s, lw.s} : rhs.w;
        unsigned mt = std::max(lw.t, rw.t);
        unsigned mv = std::max(lw.v, rw.v);
        res.w = {mt, mv, mt};
        break;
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
        res.w = {lw.t + rw.t, mv, mv};
        break;
      }
      case BinaryOpKind::BitAnd:
      case BinaryOpKind::BitOr:
      case BinaryOpKind::BitXor: {
        // @req NSX-2.2-026
        // @req NSX-2.3-009
        addReq("NSX-2.3-008");
        addReqOnce("NSX-2.2-026");
        if (rInt) {
          addReqOnce("NSX-2.2-007");
          addReqOnce("NSX-2.3-009");
        }
        WidthTriple rw = rInt ? WidthTriple{lw.v, lw.v, lw.v} : rhs.w;
        unsigned mt = std::max(lw.t, rw.t);
        unsigned mv = std::max(lw.v, rw.v);
        res.w = {mt, mv, mv};
        break;
      }
      case BinaryOpKind::Shl:
      case BinaryOpKind::Shr: {
        // @req NSX-2.2-027
        // @req NSX-2.2-028
        // @req NSX-2.3-013
        // @req NSX-2.3-014
        // @req NSX-2.3-015
        if (rInt) {
          addReqOnce("NSX-2.2-028");
          if (e->binaryOp == BinaryOpKind::Shl && rhs.intVal.isNegative()) {
            addReq("NSX-2.3-013");
            diag_.error("E4019", "sema", e->loc,
                        "negative shift amount is not permitted in '<<'");
            res.kind = ExprEvalInfo::Kind::Invalid;
            break;
          }
          if (rhs.intVal.isNegative())
            addReqOnce("NSX-2.3-013");
          res.w = {lw.t, lw.t, lw.t};
        } else {
          addReqOnce("NSX-2.2-027");
          res.w = {lw.t, lw.v, lw.v};
        }
        addReqOnce("NSX-2.3-014");
        addReqOnce("NSX-2.3-015");
        break;
      }
      case BinaryOpKind::Div:
      case BinaryOpKind::Mod:
        // @req NSX-2.3-023
        addReq("NSX-2.3-023");
        diag_.error("E4016", "sema", e->loc,
                    "division and modulo are not allowed on runtime signals");
        res.kind = ExprEvalInfo::Kind::Invalid;
        break;
      default:
        // @req NSX-2.2-029
        addReqOnce("NSX-2.2-029");
        if (e->binaryOp == BinaryOpKind::Eq || e->binaryOp == BinaryOpKind::Ne ||
            e->binaryOp == BinaryOpKind::Lt || e->binaryOp == BinaryOpKind::Le ||
            e->binaryOp == BinaryOpKind::Gt || e->binaryOp == BinaryOpKind::Ge) {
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
        res.w = {1, 1, 1};
        break;
      }
      break;
    }

    case ExprAST::Kind::Cond: {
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
        break;

      if (ti.kind == ExprEvalInfo::Kind::ConstReal ||
          fi.kind == ExprEvalInfo::Kind::ConstReal) {
        if (ci.kind == ExprEvalInfo::Kind::SizedSig ||
            ti.kind == ExprEvalInfo::Kind::SizedSig ||
            fi.kind == ExprEvalInfo::Kind::SizedSig) {
          diag_.error("E4016", "sema", e->loc,
                      "real conditional expression requires constant operands");
          break;
        }
        bool ct = (ci.kind == ExprEvalInfo::Kind::ConstReal)
                      ? (ci.realVal != 0.0)
                      : !ci.intVal.isZero();
        const auto &ch = ct ? ti : fi;
        res.kind = ch.kind;
        res.intVal = ch.intVal;
        res.realVal = ch.realVal;
      } else if (ti.kind == ExprEvalInfo::Kind::UnsizedInt &&
                 fi.kind == ExprEvalInfo::Kind::UnsizedInt) {
        res.kind = ExprEvalInfo::Kind::UnsizedInt;
        if (ci.kind == ExprEvalInfo::Kind::UnsizedInt)
          res.intVal = !ci.intVal.isZero() ? ti.intVal : fi.intVal;
        else
          res.intVal = ti.intVal;
      } else if (ti.kind == ExprEvalInfo::Kind::SizedSig) {
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {ti.w.t, ti.w.t, ti.w.t};
      } else {
        res.kind = ExprEvalInfo::Kind::SizedSig;
        res.w = {fi.w.t, fi.w.t, fi.w.t};
      }
      break;
    }
    }

    exprCache_[{scopeId, elabEpoch_, e}] = res;
    if (inConcat && (res.kind == ExprEvalInfo::Kind::UnsizedInt ||
                     res.kind == ExprEvalInfo::Kind::ConstReal)) {
      addReq("EBNF-049");
      diag_.error("E4014", "sema", e->loc,
                  res.kind == ExprEvalInfo::Kind::ConstReal
                      ? "real expression cannot be used directly in concatenation"
                      : "unsized integer cannot be used directly in concatenation");
      return {};
    }
    return res;
  }

  std::shared_ptr<CoreExpr> buildGuardExpr(const std::vector<CondTerm> &conds,
                                           const SourceLoc &loc) {
    if (conds.empty())
      return makeConst(1, llvm::APInt(256, 1), loc);
    std::shared_ptr<CoreExpr> cur;
    for (const auto &ct : conds) {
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
        unsigned cw = ci.kind == ExprEvalInfo::Kind::UnsizedInt ? 32 : ci.w.s;
        auto cVal = lowerExpr(ct.expr, ct.scopeId, cw);
        if (ct.useLsb0) {
          if (cVal->width == 1) {
            b1 = cVal;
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
        } else {
          b1 = toBool1(std::move(cVal), ct.expr->loc);
        }
      }
      if (ct.invert) {
        auto inv = std::make_shared<CoreExpr>();
        inv->kind = CoreExpr::Kind::Not;
        inv->width = 1;
        inv->loc = ct.expr ? ct.expr->loc : loc;
        inv->args.push_back(std::move(b1));
        b1 = std::move(inv);
      }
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

  std::shared_ptr<CoreExpr> buildInoutDriverExpr(const RawGuardedStmt &gs,
                                                 unsigned w) {
    auto val = gs.preLoweredRhs
                   ? (gs.preLoweredRhs->width == w
                          ? gs.preLoweredRhs
                          : makeResize(gs.preLoweredRhs, w, false, gs.loc))
                   : lowerExpr(gs.rhs, gs.rhsScopeId, w);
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

  CoreGuardedValue buildGuardedValue(const RawGuardedStmt &gs,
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
                  makeConst(targetW, llvm::APInt(256, 1), gs.loc)};
      gv.value = std::move(op);
    } else if (gs.sliceMsb >= 0) {
      auto full = lowerExpr(gs.rhs, gs.rhsScopeId, gs.sliceSrcW);
      auto sl = std::make_shared<CoreExpr>();
      sl->kind = CoreExpr::Kind::Slice;
      sl->width = targetW;
      sl->msbIdx = static_cast<unsigned>(gs.sliceMsb);
      sl->lsbIdx = static_cast<unsigned>(gs.sliceLsb);
      sl->loc = gs.loc;
      sl->args.push_back(std::move(full));
      gv.value = std::move(sl);
    } else {
      gv.value = lowerExpr(gs.rhs, gs.rhsScopeId, targetW);
    }
    return gv;
  }

  std::shared_ptr<CoreExpr> makeScalarRefExpr(const std::string &fq,
                                              unsigned reqW,
                                              const SourceLoc &loc) {
    auto sit = syms_.find(fq);
    if (sit == syms_.end())
      return makeConst(reqW, llvm::APInt(256, 0), loc);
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
                               : makeConst(sym.width, llvm::APInt(256, 0), loc);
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

  std::shared_ptr<CoreExpr> lowerExpr(const ExprAST *e, unsigned scopeId,
                                      unsigned reqW) {
    if (!e)
      return makeConst(reqW, llvm::APInt(256, 0), mod_.loc);
    const ExprEvalInfo info = getCachedInfo(e, scopeId);
    if (info.kind == ExprEvalInfo::Kind::Invalid)
      return makeConst(reqW, llvm::APInt(256, 0), e->loc);
    if (info.kind == ExprEvalInfo::Kind::UnsizedInt &&
        e->kind != ExprAST::Kind::Cond) {
      return makeConst(reqW, info.intVal, e->loc);
    }

    switch (e->kind) {
    case ExprAST::Kind::Ident:
      if (e->name == "_time")
        return makeResize(ensureSimTimeReg(e->loc), reqW, false, e->loc);
      if (e->name == "_random")
        return makeResize(ensureSimRandomReg(e->loc), reqW, false, e->loc);
      return makeScalarRefExpr(resolveIdentReadFq(scopeId, e->name), reqW,
                               e->loc);

    case ExprAST::Kind::MemberAccess: {
      auto fqOpt = resolveMemberAccessFq(e, scopeId, /*emitDiag=*/false);
      if (!fqOpt || !syms_.count(*fqOpt))
        return makeConst(reqW, llvm::APInt(256, 0), e->loc);
      return makeScalarRefExpr(*fqOpt, reqW, e->loc);
    }

    case ExprAST::Kind::Call: {
      if (e->callee && e->callee->kind == ExprAST::Kind::Ident &&
          e->callee->name == "_time")
        return makeResize(ensureSimTimeReg(e->loc), reqW, false, e->loc);
      auto fqOpt = resolveCalleeFq(e, scopeId, /*emitDiag=*/false);
      if (!fqOpt || !syms_.count(*fqOpt))
        return makeConst(reqW, llvm::APInt(256, 0), e->loc);
      const auto &sym = syms_.at(*fqOpt);
      if (sym.funcReturn.empty())
        return makeConst(reqW, llvm::APInt(256, 0), e->loc);
      return makeScalarRefExpr(sym.funcReturn, reqW, e->loc);
    }

    case ExprAST::Kind::IncDec: {
      std::string fq = qualify(scopeId, e->name);
      auto sit = syms_.find(fq);
      if (sit == syms_.end())
        return makeConst(reqW, llvm::APInt(256, 0), e->loc);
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
                  makeConst(sym.width, llvm::APInt(256, 1), e->loc)};
      return makeResize(op, reqW, false, e->loc);
    }

    case ExprAST::Kind::BitSelect: {
      if (e->children[0]->kind == ExprAST::Kind::Ident) {
        std::string fq = qualify(scopeId, e->children[0]->name);
        auto mit = syms_.find(fq);
        if (mit != syms_.end() && mit->second.kind == SymbolEntry::Kind::Mem) {
          const auto &sym = mit->second;
          const ExprEvalInfo idxInfo = getCachedInfo(e->children[1].get(), scopeId);
          unsigned minAddrW =
              std::max(1U, llvm::Log2_32_Ceil(std::max(2U, sym.memDepth)));
          if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt &&
              idxInfo.intVal.isNegative()) {
            return makeResize(makeXConst(sym.width, e->loc), reqW, false,
                              e->loc);
          }
          unsigned addrW = minAddrW;
          if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt)
            addrW = std::max(
                minAddrW, std::max(1U, idxInfo.intVal.getActiveBits()));
          else
            addrW = idxInfo.w.s;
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
          cat->args.push_back(makeScalarRefExpr(
              rs.elemFq + "__m__" + ml.name, ml.width, e->loc));
        return makeResize(cat, reqW, false, e->loc);
      }

      const ExprEvalInfo baseInfo = getCachedInfo(e->children[0].get(), scopeId);
      const ExprEvalInfo idxInfo = getCachedInfo(e->children[1].get(), scopeId);
      if (idxInfo.kind == ExprEvalInfo::Kind::UnsizedInt) {
        if (idxInfo.intVal.isNegative())
          return makeResize(makeXConst(1, e->loc), reqW, false, e->loc);
        unsigned idxVal = static_cast<unsigned>(idxInfo.intVal.getZExtValue());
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

    case ExprAST::Kind::Slice: {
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

    case ExprAST::Kind::UIntLit:
    case ExprAST::Kind::StringLit:
      return makeConst(reqW, info.intVal, e->loc);

    case ExprAST::Kind::BitsLit: {
      auto c = makeBitsConst(e->bitWidth, e->hexVal, e->zMaskHex, e->hasZ,
                             e->loc, {"NSX-A.2-008"});
      return makeResize(c, reqW, false, e->loc);
    }

    case ExprAST::Kind::RealLit:
      return makeConst(reqW, llvm::APInt(256, 0), e->loc);

    case ExprAST::Kind::NamedBitsLit: {
      std::string hexVal, zMaskHex;
      bool hasZ = false;
      decodeNamedBitsDigits(info.w.s, e->namedRadix, e->uintText, hexVal,
                            zMaskHex, hasZ);
      auto c = makeBitsConst(info.w.s, hexVal, zMaskHex, hasZ, e->loc,
                             {"EBNF-098", "NSX-2.1-023"});
      return makeResize(c, reqW, false, e->loc);
    }

    case ExprAST::Kind::WidthCast: {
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

    case ExprAST::Kind::Concat: {
      if (e->children.size() == 1) {
        const ExprEvalInfo ci = getCachedInfo(e->children[0].get(), scopeId);
        auto elem = lowerExpr(e->children[0].get(), scopeId, ci.w.s);
        elem->reqIds.push_back("NSX-2.4-024");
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

    case ExprAST::Kind::Replicate: {
      const ExprEvalInfo nInfo = getCachedInfo(e->children[0].get(), scopeId);
      const ExprEvalInfo elemInfo = getCachedInfo(e->children[1].get(), scopeId);
      unsigned count = static_cast<unsigned>(nInfo.intVal.getZExtValue());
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

    case ExprAST::Kind::Unary: {
      const auto *subAst = e->children[0].get();
      const ExprEvalInfo subInfo = getCachedInfo(subAst, scopeId);
      if (e->unaryOp == UnaryOpKind::Negate) {
        unsigned opW = std::max(reqW, info.w.s);
        auto node = std::make_shared<CoreExpr>();
        node->kind = CoreExpr::Kind::Sub;
        node->width = opW;
        node->loc = e->loc;
        node->reqIds = {"NSX-2.3-004", "NSX-2.3-005"};
        node->args.push_back(makeConst(opW, llvm::APInt(256, 0), e->loc));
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
        cmp->args.push_back(
            makeConst(subInfo.w.s, llvm::APInt(256, 0), e->loc));
        return makeResize(cmp, reqW, false, e->loc);
      }
      std::string k = "and";
      switch (e->unaryOp) {
      case UnaryOpKind::RedAnd: k = "and"; break;
      case UnaryOpKind::RedOr: k = "or"; break;
      case UnaryOpKind::RedXor: k = "xor"; break;
      case UnaryOpKind::RedNand: k = "nand"; break;
      case UnaryOpKind::RedNor: k = "nor"; break;
      case UnaryOpKind::RedXnor: k = "xnor"; break;
      default: break;
      }
      auto red = std::make_shared<CoreExpr>();
      red->kind = CoreExpr::Kind::Reduce;
      red->width = 1;
      red->opAttr = k;
      red->loc = e->loc;
      red->args.push_back(lowerExpr(subAst, scopeId, subInfo.w.s));
      return makeResize(red, reqW, false, e->loc);
    }

    case ExprAST::Kind::Binary: {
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
        switch (e->binaryOp) {
        case BinaryOpKind::Add:
          node->kind = CoreExpr::Kind::Add;
          node->reqIds = {"NSX-2.3-004", "NSX-2.3-005"};
          break;
        case BinaryOpKind::Sub:
          node->kind = CoreExpr::Kind::Sub;
          node->reqIds = {"NSX-2.3-004", "NSX-2.3-005"};
          break;
        case BinaryOpKind::Mul:
          node->kind = CoreExpr::Kind::Mul;
          break;
        case BinaryOpKind::BitAnd:
          node->kind = CoreExpr::Kind::And;
          node->reqIds = {"NSX-2.3-008"};
          break;
        case BinaryOpKind::BitOr:
          node->kind = CoreExpr::Kind::Or;
          node->reqIds = {"NSX-2.3-008"};
          break;
        case BinaryOpKind::BitXor:
          node->kind = CoreExpr::Kind::Xor;
          node->reqIds = {"NSX-2.3-008"};
          break;
        default:
          break;
        }
        node->args.push_back(lowerExpr(lAst, scopeId, opW));
        node->args.push_back(lowerExpr(rAst, scopeId, opW));
        return makeResize(node, reqW, false, e->loc);
      }

      case BinaryOpKind::Shl:
      case BinaryOpKind::Shr: {
        unsigned opW = rInt ? info.w.s : std::max(reqW, info.w.s);
        if (rInt && rInfo.intVal.isNegative())
          return makeConst(reqW, llvm::APInt(256, 0), e->loc);
        unsigned rhsW = rInt ? 32 : rInfo.w.s;
        if (rInt) {
          unsigned bitsNeeded = std::max(1U, rInfo.intVal.getActiveBits());
          rhsW = std::max(opW, bitsNeeded);
        }
        auto node = std::make_shared<CoreExpr>();
        node->kind = (e->binaryOp == BinaryOpKind::Shl) ? CoreExpr::Kind::Shl
                                                        : CoreExpr::Kind::Shr;
        node->width = opW;
        node->loc = e->loc;
        node->args.push_back(lowerExpr(lAst, scopeId, opW));
        node->args.push_back(lowerExpr(rAst, scopeId, rhsW));
        return makeResize(node, reqW, false, e->loc);
      }

      case BinaryOpKind::Eq:
      case BinaryOpKind::Ne:
      case BinaryOpKind::Lt:
      case BinaryOpKind::Le:
      case BinaryOpKind::Gt:
      case BinaryOpKind::Ge: {
        // @req NSX-2.3-016
        // @req NSX-2.3-017
        unsigned cmpW = rInt ? lInfo.w.s : std::max(lInfo.w.s, rInfo.w.s);
        std::string p = "eq";
        if (e->binaryOp == BinaryOpKind::Ne) p = "ne";
        else if (e->binaryOp == BinaryOpKind::Lt) p = "ult";
        else if (e->binaryOp == BinaryOpKind::Le) p = "ule";
        else if (e->binaryOp == BinaryOpKind::Gt) p = "ugt";
        else if (e->binaryOp == BinaryOpKind::Ge) p = "uge";
        auto cmp = std::make_shared<CoreExpr>();
        cmp->kind = CoreExpr::Kind::Cmp;
        cmp->width = 1;
        cmp->opAttr = p;
        cmp->loc = e->loc;
        cmp->args.push_back(makeResize(lowerExpr(lAst, scopeId, lInfo.w.s),
                                       cmpW, false, lAst->loc));
        auto rLower = rInt ? lowerExpr(rAst, scopeId, cmpW)
                           : makeResize(lowerExpr(rAst, scopeId, rInfo.w.s),
                                        cmpW, false, rAst->loc);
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
      break;
    }

    case ExprAST::Kind::Cond: {
      const auto *cAst = e->children[0].get();
      const auto *tAst = e->children[1].get();
      const auto *fAst = e->children[2].get();
      const ExprEvalInfo cInfo = getCachedInfo(cAst, scopeId);
      unsigned cw = (cInfo.kind == ExprEvalInfo::Kind::UnsizedInt) ? 1 : cInfo.w.s;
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
    }

    return makeConst(reqW, llvm::APInt(256, 0), e->loc);
  }
};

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

static bool declareAstEquals(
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

} // namespace

CoreProgram elaborateAndCheck(const SourceUnitAST &unit,
                              const CompileConfig &config,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds) {
  CoreProgram prog;
  // @req NSX-1.2-023
  reqIds.push_back("NSX-1.2-023");
  std::unordered_map<std::string, StructLayout> structDefs;
  std::unordered_map<std::string, size_t> declareByName;
  std::unordered_map<std::string, size_t> declareOrderPos;
  std::unordered_map<std::string, const DeclareAST *> availDeclares;
  std::unordered_map<std::string, const ModuleAST *> allModules;
  std::set<std::string> seenModules;
  std::set<std::string> seenTopParams;
  std::unordered_map<std::string, bool> topParamIsString;
  std::unordered_map<std::string, bool> topParamHasDefault;
  std::unordered_map<std::string, std::optional<int32_t>> topParamInts;
  std::unordered_map<std::string, std::optional<std::string>> topParamStrs;
  std::set<std::string> instantiatedModules;
  std::unordered_set<std::string> curVisibleStructs;
  std::unordered_set<std::string> curVisibleDeclares;
  std::unordered_map<const ModuleAST *, ModuleLexicalEnv> moduleEnvs;
  std::vector<std::pair<size_t, size_t>> modulesToElaborate;

  // Collect modules instantiated as children across the compilation unit
  std::function<void(const StmtAST *)> scanSubmodsInStmt =
      [&](const StmtAST *st) {
        if (!st)
          return;
        if (st->kind == StmtAST::Kind::Decl &&
            st->declItem.kind == DeclItemAST::Kind::Submodule)
          instantiatedModules.insert(st->declItem.submodule.moduleName);
        scanSubmodsInStmt(st->thenBranch.get());
        scanSubmodsInStmt(st->elseBranch.get());
        for (const auto &br : st->branches)
          scanSubmodsInStmt(br.body.get());
        for (const auto &ch : st->stmts)
          scanSubmodsInStmt(ch.get());
      };
  for (const auto &m : unit.modules) {
    for (const auto &d : m.decls) {
      if (d.kind == DeclItemAST::Kind::Submodule)
        instantiatedModules.insert(d.submodule.moduleName);
    }
    for (const auto &st : m.stmts)
      scanSubmodsInStmt(st.get());
  }

  // Pass 1: collect canonical top-level structs, params, declares, and per-module lexical envs
  for (size_t orderIdx = 0; orderIdx < unit.order.size(); ++orderIdx) {
    const auto &[kind, idx] = unit.order[orderIdx];
    if (kind == SourceUnitAST::TopItemKind::Struct) {
      const auto &sd = unit.structs[idx];
      if (sd.name == "<invalid>")
        continue;
      StructLayout sl;
      sl.name = sd.name;
      sl.loc = sd.loc;
      std::set<std::string> seenMems;
      unsigned totalW = 0;
      bool structErr = false;
      for (const auto &m : sd.members) {
        if (m.name == "<invalid>")
          continue;
        if (!seenMems.insert(m.name).second) {
          // @req NSX-1.2-012
          reqIds.push_back("NSX-1.2-012");
          diag.error("E4020", "sema", m.loc,
                     "duplicate member '" + m.name + "' in struct '" +
                         sd.name + "'");
          structErr = true;
          continue;
        }
        unsigned mw = 1;
        if (m.widthExpr) {
          auto ev = evalPureIntExpr(m.widthExpr.get());
          if (!ev || ev->sle(0) || ev->uge(65536)) {
            diag.error("E4010", "sema", m.widthLoc,
                        "struct member width must be a positive integer");
            structErr = true;
            continue;
          }
          mw = static_cast<unsigned>(ev->getZExtValue());
        }
        StructMemberLayout ml;
        ml.name = m.name;
        ml.width = mw;
        ml.loc = m.loc;
        sl.members.push_back(std::move(ml));
        totalW += mw;
      }
      auto prevStructIt = structDefs.find(sd.name);
      if (prevStructIt != structDefs.end()) {
        // @req NSX-1.2-025
        reqIds.push_back("NSX-1.2-025");
        bool sameStruct =
            !structErr &&
            sl.members.size() == prevStructIt->second.members.size();
        if (sameStruct) {
          for (size_t mi = 0; mi < sl.members.size(); ++mi) {
            if (sl.members[mi].name != prevStructIt->second.members[mi].name ||
                sl.members[mi].width != prevStructIt->second.members[mi].width) {
              sameStruct = false;
              break;
            }
          }
        }
        if (sameStruct) {
          curVisibleStructs.insert(sd.name);
          continue;
        }
        reqIds.push_back("NSX-1.2-013");
        diag.error("E4020", "sema", sd.loc,
                   "conflicting redeclaration of 'struct " + sd.name + "'");
        continue;
      }
      // @req NSX-1.5-018
      // @req NSX-1.5-023
      sl.totalWidth = std::max(1U, totalW);
      reqIds.push_back("NSX-1.5-018");
      reqIds.push_back("NSX-1.5-023");
      unsigned curMsb = sl.totalWidth;
      for (auto &ml : sl.members) {
        ml.msb = curMsb - 1;
        ml.lsb = curMsb - ml.width;
        curMsb -= ml.width;
      }
      structDefs[sd.name] = std::move(sl);
      curVisibleStructs.insert(sd.name);
    } else if (kind == SourceUnitAST::TopItemKind::Param) {
      const auto &pr = unit.topParams[idx];
      if (pr.name == "<invalid>")
        continue;
      // @req NSX-1.5-013
      reqIds.push_back("NSX-1.5-013");
      std::optional<int32_t> candInt;
      std::optional<std::string> candStr;
      if (pr.isString) {
        candStr = pr.hasDefault ? std::optional<std::string>(pr.defaultStr)
                                : std::nullopt;
      } else if (pr.hasDefault && pr.defaultIntExpr) {
        if (auto pv =
                evalPureIntExpr(pr.defaultIntExpr.get(), &topParamInts)) {
          if (pv->getSignificantBits() <= 64)
            candInt = static_cast<int32_t>(pv->getSExtValue());
        }
      }
      if (!seenTopParams.insert(pr.name).second) {
        // @req NSX-1.2-025
        reqIds.push_back("NSX-1.2-025");
        bool sameParam = (topParamIsString[pr.name] == pr.isString &&
                          topParamHasDefault[pr.name] == pr.hasDefault);
        if (sameParam && pr.hasDefault) {
          sameParam = pr.isString ? (topParamStrs[pr.name] == candStr)
                                  : (topParamInts[pr.name] == candInt);
        }
        if (sameParam)
          continue;
        reqIds.push_back("NSX-1.2-013");
        diag.error("E4020", "sema", pr.loc,
                   "conflicting redeclaration of top-level parameter '" +
                       pr.name + "'");
        continue;
      }
      topParamIsString[pr.name] = pr.isString;
      topParamHasDefault[pr.name] = pr.hasDefault;
      if (pr.isString) {
        topParamStrs[pr.name] = candStr;
      } else {
        topParamInts[pr.name] = candInt;
      }
    } else if (kind == SourceUnitAST::TopItemKind::Declare) {
      const auto &d = unit.declares[idx];
      if (d.name == "<invalid>")
        continue;
      // @req NSX-1.2-002
      reqIds.push_back("NSX-1.2-002");
      auto prevDeclIt = declareByName.find(d.name);
      if (prevDeclIt != declareByName.end()) {
        // @req NSX-1.2-025
        reqIds.push_back("NSX-1.2-025");
        if (declareAstEquals(unit.declares[prevDeclIt->second], d, topParamInts)) {
          curVisibleDeclares.insert(d.name);
          continue;
        }
        // @req NSX-A.2-020
        reqIds.push_back("NSX-1.2-013");
        reqIds.push_back("NSX-A.2-020");
        diag.error("E4020", "sema", d.loc,
                   "conflicting redeclaration of 'declare " + d.name + "'");
        continue;
      }
      declareByName[d.name] = idx;
      declareOrderPos[d.name] = orderIdx;
      availDeclares[d.name] = &d;
      curVisibleDeclares.insert(d.name);
    } else {
      const auto &m = unit.modules[idx];
      if (m.name == "<invalid>")
        continue;
      // @req NSX-1.2-003
      reqIds.push_back("NSX-1.2-003");
      auto declIt = declareByName.find(m.name);
      if (declIt == declareByName.end()) {
        // @req NSX-1.2-004
        // @req NSX-A.2-015
        reqIds.push_back("NSX-1.2-004");
        reqIds.push_back("NSX-A.2-015");
        diag.error("E4021", "sema", m.loc,
                   "'declare " + m.name + "' must precede 'module " + m.name +
                       "'");
        continue;
      }
      if (declareOrderPos[m.name] + 1 < orderIdx) {
        // @req NSX-1.2-005
        reqIds.push_back("NSX-1.2-005");
      }
      if (seenModules.count(m.name)) {
        diag.error("E4020", "sema", m.loc,
                   "duplicate 'module " + m.name + "'");
        continue;
      }
      seenModules.insert(m.name);
      allModules[m.name] = &m;
      moduleEnvs[&m] = ModuleLexicalEnv{curVisibleStructs, curVisibleDeclares,
                                        topParamInts, topParamStrs};
      modulesToElaborate.emplace_back(idx, declIt->second);
    }
  }

  // Pass 2: elaborate modules using their recorded lexical visibility environments
  // @req NSX-3.1-001
  // @req NSX-3.1-002
  if (!modulesToElaborate.empty()) {
    reqIds.push_back("NSX-3.1-001");
    reqIds.push_back("NSX-3.1-002");
  }
  for (const auto &[modIdx, declIdx] : modulesToElaborate) {
    const auto &m = unit.modules[modIdx];
    const DeclareAST &mDecl = unit.declares[declIdx];
    const auto &mEnv = moduleEnvs.at(&m);
    bool hasUnsetRequiredParam = false;
    for (const auto &pr : mDecl.params) {
      if (pr.hasDefault)
        continue;
      if (pr.isString) {
        auto it = mEnv.visibleTopParamStrs.find(pr.name);
        if (it == mEnv.visibleTopParamStrs.end() || !it->second.has_value())
          hasUnsetRequiredParam = true;
      } else {
        auto it = mEnv.visibleTopParamInts.find(pr.name);
        if (it == mEnv.visibleTopParamInts.end() || !it->second.has_value())
          hasUnsetRequiredParam = true;
      }
    }
    if (hasUnsetRequiredParam && instantiatedModules.count(m.name))
      continue;
    ModuleElaborator elab(mDecl, m, config, diag, reqIds, structDefs,
                          availDeclares, allModules, moduleEnvs);
    CoreModule cm = elab.run();
    if (!diag.hasError)
      prog.modules.push_back(std::move(cm));
  }

  return prog;
}

} // namespace nsx::fe
