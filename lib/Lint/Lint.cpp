// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/FrontendLowering.h"
#include "nsx/Lint/Lint.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/SemanticIndex.h"

#include <algorithm>
#include <cctype>
#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::lint {

using namespace nsx::fe;

namespace {

enum class LintSymKind {
  Input,
  Output,
  Inout,
  FuncIn,
  FuncOut,
  ParamInt,
  ParamStr,
  Wire,
  Reg,
  Mem,
  FuncSelf,
  ProcName,
  StateName,
  StructVar,
  Submodule,
  Integer,
  Variable,
  LabelName,
};

enum class LintSignKind {
  Unsigned,
  Signed,
  Neutral,
};

struct LintExprType {
  unsigned t = 1;
  unsigned v = 1;
  unsigned s = 1;
  LintSignKind sign = LintSignKind::Unsigned;
  bool valid = false;
  bool isUnsized = false;
  bool isExplicitCast = false;
  unsigned maxActiveBits = 0;

  unsigned effectiveActiveBits() const {
    return (maxActiveBits > 0U && maxActiveBits < t) ? maxActiveBits : t;
  }
};

struct SymRecord {
  std::string name;
  std::string typeName;
  std::string returnName;
  std::vector<std::string> paramNames;
  std::unordered_map<std::string, int64_t> instanceParams;
  SourceLoc declLoc;
  int64_t constIntVal = 0;
  unsigned width = 1;
  unsigned fsmId = 0;
  LintSymKind kind = LintSymKind::Wire;
  bool hasConstInt = false;
  bool isStructReg = false;
  bool isArray = false;
  bool isRead = false;
  bool isDriven = false;
  bool isSyncWritten = false;
};

enum class LintFsmOwner {
  Module,
  Func,
  Proc,
  Block,
};

struct FsmStateEntry {
  std::string name;
  SourceLoc declLoc;
  size_t symIdx = 0;
  bool hasBody = false;
  bool hasDirectExit = false;
};

struct FsmRegionRecord {
  std::string firstStateName;
  std::vector<FsmStateEntry> states;
  std::unordered_map<std::string, size_t> stateIdxByName;
  std::map<size_t, std::set<size_t>> stateTransitions;
  std::map<size_t, std::set<std::string>> stateCalledFuncs;
  std::set<size_t> commonTransitions;
  std::set<std::string> commonCalledFuncs;
  std::set<size_t> allIncomingTargets;
  LintFsmOwner owner = LintFsmOwner::Module;
  bool hasFirstState = false;
  bool isProcOwned = false;
  bool commonHasExit = false;
};

struct StructTypeInfo {
  std::unordered_map<std::string, unsigned> memberWidths;
  unsigned totalWidth = 1;
};

struct UnitLintEnv {
  const SourceUnitAST &ast;
  const SemanticIndex &index;
  const CoreProgram &core;
  const LintOptions &options;
  DiagnosticEngine &diag;
  std::unordered_map<std::string, StructTypeInfo> structs;
  std::unordered_map<std::string, const DeclareAST *> declares;
  std::unordered_map<std::string, const CoreModule *> coreModules;
  std::unordered_map<std::string, int64_t> topParamInts;
  std::unordered_set<std::string> definedModules;
  std::unordered_set<std::string> filesWithE4030;
  std::unordered_set<std::string> emittedWarningKeys;
  bool isLoweredAst = false;
};

SourceLoc makeIdentSpanLoc(const SourceLoc &raw, const std::string &ident) {
  if (raw.endLine > 0 && raw.endColumn > 0)
    return raw.normalized();
  int len = ident.empty() ? 1 : static_cast<int>(ident.size());
  return SourceLoc{raw.file, raw.line, raw.column, raw.line, raw.column + len};
}

bool isAllowedDiagLoc(const SourceLoc &loc, const LintOptions &opts) {
  if (opts.allowedFiles.empty())
    return true;
  return opts.allowedFiles.count(loc.file) > 0;
}

// @req CLI-1.3-001
// @req CLI-1.3-002
void emitLintWarning(UnitLintEnv &env, const std::string &code,
                     const SourceLoc &loc, const std::string &reason) {
  if (!isAllowedDiagLoc(loc, env.options))
    return;
  SourceLoc norm = loc.normalized();
  std::string key = code + "|" + norm.file + ":" + std::to_string(norm.line) +
                    ":" + std::to_string(norm.column) + ":" +
                    std::to_string(norm.endLine) + ":" +
                    std::to_string(norm.endColumn) + "|" + reason;
  if (!env.emittedWarningKeys.insert(std::move(key)).second)
    return;
  env.diag.warning(code, "lint", norm, reason);
}

unsigned requiredUnsignedBits(uint64_t v) {
  unsigned bits = 1;
  uint64_t cur = v >> 1U;
  while (cur != 0) {
    ++bits;
    cur >>= 1U;
  }
  return bits;
}

unsigned requiredSignedBits(int64_t v) {
  if (v >= 0)
    return requiredUnsignedBits(static_cast<uint64_t>(v)) + 1U;
  auto inv = static_cast<uint64_t>(-(v + 1));
  if (inv == 0)
    return 1U;
  return requiredUnsignedBits(inv) + 1U;
}

unsigned decimalTextActiveBits(std::string_view text) {
  std::vector<uint32_t> limbs;
  for (char ch : text) {
    if (ch < '0' || ch > '9')
      continue;
    auto carry = static_cast<uint64_t>(ch - '0');
    for (uint32_t &limb : limbs) {
      uint64_t cur = (static_cast<uint64_t>(limb) * 10ULL) + carry;
      limb = static_cast<uint32_t>(cur & 0xFFFFFFFFULL);
      carry = cur >> 32U;
    }
    if (carry != 0)
      limbs.push_back(static_cast<uint32_t>(carry));
  }
  if (limbs.empty())
    return 1U;
  uint32_t top = limbs.back();
  return (static_cast<unsigned>(limbs.size() - 1U) * 32U) +
         requiredUnsignedBits(top);
}

int64_t storedInt32Value(int64_t v) {
  auto low32 = static_cast<uint32_t>(static_cast<uint64_t>(v));
  if ((low32 & 0x80000000U) == 0U)
    return static_cast<int64_t>(low32);
  return -static_cast<int64_t>((~low32) + 1U);
}

std::optional<int64_t> checkedAdd64(int64_t a, int64_t b) {
  if ((b > 0 && a > std::numeric_limits<int64_t>::max() - b) ||
      (b < 0 && a < std::numeric_limits<int64_t>::min() - b)) {
    return std::nullopt;
  }
  return a + b;
}

std::optional<int64_t> checkedSub64(int64_t a, int64_t b) {
  if ((b < 0 && a > std::numeric_limits<int64_t>::max() + b) ||
      (b > 0 && a < std::numeric_limits<int64_t>::min() + b)) {
    return std::nullopt;
  }
  return a - b;
}

std::optional<int64_t> checkedMul64(int64_t a, int64_t b) {
  if (a == 0 || b == 0)
    return 0;
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
  if ((a == -1 && b == kMin) || (b == -1 && a == kMin))
    return std::nullopt;
  if (a > 0) {
    if (b > 0 && a > (kMax / b))
      return std::nullopt;
    if (b < 0 && b < (kMin / a))
      return std::nullopt;
  } else {
    if (b > 0 && a < (kMin / b))
      return std::nullopt;
    if (b < 0 && a < (kMax / b))
      return std::nullopt;
  }
  return a * b;
}

std::optional<unsigned> computeConstSliceWidth(int64_t hi, int64_t lo) {
  int64_t high = std::max(hi, lo);
  int64_t low = std::min(hi, lo);
  auto diff = checkedSub64(high, low);
  if (!diff.has_value() || *diff < 0 || *diff >= 65535)
    return std::nullopt;
  return static_cast<unsigned>(*diff + 1);
}

std::optional<int64_t>
evalPureBinaryConst(BinaryOpKind op, int64_t lv, int64_t rv) {
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
  switch (op) {
  case BinaryOpKind::Add:
    return checkedAdd64(lv, rv);
  case BinaryOpKind::Sub:
    return checkedSub64(lv, rv);
  case BinaryOpKind::Mul:
    return checkedMul64(lv, rv);
  case BinaryOpKind::Div:
    if (rv == 0 || (lv == kMin && rv == -1))
      return std::nullopt;
    return lv / rv;
  case BinaryOpKind::Mod:
    if (rv == 0 || (lv == kMin && rv == -1))
      return std::nullopt;
    return lv % rv;
  case BinaryOpKind::BitAnd:
    return static_cast<int64_t>(static_cast<uint64_t>(lv) &
                                static_cast<uint64_t>(rv));
  case BinaryOpKind::BitOr:
    return static_cast<int64_t>(static_cast<uint64_t>(lv) |
                                static_cast<uint64_t>(rv));
  case BinaryOpKind::BitXor:
    return static_cast<int64_t>(static_cast<uint64_t>(lv) ^
                                static_cast<uint64_t>(rv));
  case BinaryOpKind::Shl: {
    if (rv < 0 || rv >= 61)
      return std::nullopt;
    int64_t bound = (1LL << (61 - rv));
    if (lv <= -bound || lv >= bound)
      return std::nullopt;
    return static_cast<int64_t>(static_cast<uint64_t>(lv)
                                << static_cast<unsigned>(rv));
  }
  case BinaryOpKind::Shr:
    if (rv < 0 || rv >= 62)
      return 0;
    return lv >> static_cast<unsigned>(rv);
  case BinaryOpKind::Eq:
    return static_cast<int64_t>(lv == rv);
  case BinaryOpKind::Ne:
    return static_cast<int64_t>(lv != rv);
  case BinaryOpKind::Lt:
    return static_cast<int64_t>(lv < rv);
  case BinaryOpKind::Le:
    return static_cast<int64_t>(lv <= rv);
  case BinaryOpKind::Gt:
    return static_cast<int64_t>(lv > rv);
  case BinaryOpKind::Ge:
    return static_cast<int64_t>(lv >= rv);
  case BinaryOpKind::LogAnd:
    return static_cast<int64_t>((lv != 0) && (rv != 0));
  case BinaryOpKind::LogOr:
    return static_cast<int64_t>((lv != 0) || (rv != 0));
  }
  return std::nullopt;
}

std::optional<int64_t> parseSmallUIntText(std::string_view text) {
  if (text.empty())
    return std::nullopt;
  uint64_t acc = 0;
  constexpr uint64_t kMax = (1ULL << 61);
  for (char c : text) {
    if (c < '0' || c > '9')
      return std::nullopt;
    acc = (acc * 10ULL) + static_cast<uint64_t>(c - '0');
    if (acc >= kMax)
      return std::nullopt;
  }
  return static_cast<int64_t>(acc);
}

std::optional<int64_t> parseSmallHexBits(const ExprAST *e) {
  if (e->hasZ || e->bitWidth > 61)
    return std::nullopt;
  uint64_t acc = 0;
  for (char c : e->hexVal) {
    acc <<= 4U;
    if (c >= '0' && c <= '9')
      acc |= static_cast<uint64_t>(c - '0');
    else if (c >= 'a' && c <= 'f')
      acc |= static_cast<uint64_t>(c - 'a') + 10ULL;
    else if (c >= 'A' && c <= 'F')
      acc |= static_cast<uint64_t>(c - 'A') + 10ULL;
    else
      return std::nullopt;
  }
  return static_cast<int64_t>(acc);
}

std::optional<int64_t> evalPureUnaryConst(UnaryOpKind op, int64_t val) {
  if (op == UnaryOpKind::Plus)
    return val;
  if (op == UnaryOpKind::Negate) {
    if (val == std::numeric_limits<int64_t>::min())
      return std::nullopt;
    return -val;
  }
  if (op == UnaryOpKind::Not)
    return static_cast<int64_t>(val == 0);
  if (op == UnaryOpKind::BitNot)
    return static_cast<int64_t>(~static_cast<uint64_t>(val));
  return std::nullopt;
}

std::optional<int64_t>
tryEvalConstInt(const ExprAST *e,
                const std::unordered_map<std::string, int64_t> &env) {
  if (!e)
    return std::nullopt;
  switch (e->kind) {
  case ExprAST::Kind::UIntLit:
    return parseSmallUIntText(e->uintText);
  case ExprAST::Kind::BitsLit:
    return parseSmallHexBits(e);
  case ExprAST::Kind::Ident: {
    auto it = env.find(e->name);
    return (it != env.end()) ? std::optional<int64_t>(it->second)
                             : std::nullopt;
  }
  case ExprAST::Kind::Unary: {
    if (e->children.empty())
      return std::nullopt;
    auto sub = tryEvalConstInt(e->children[0].get(), env);
    return sub.has_value() ? evalPureUnaryConst(e->unaryOp, *sub)
                           : std::nullopt;
  }
  case ExprAST::Kind::Binary: {
    if (e->children.size() != 2)
      return std::nullopt;
    auto lv = tryEvalConstInt(e->children[0].get(), env);
    auto rv = tryEvalConstInt(e->children[1].get(), env);
    if (!lv.has_value() || !rv.has_value())
      return std::nullopt;
    return evalPureBinaryConst(e->binaryOp, *lv, *rv);
  }
  case ExprAST::Kind::Cond: {
    if (e->children.size() != 3)
      return std::nullopt;
    auto cv = tryEvalConstInt(e->children[0].get(), env);
    if (!cv.has_value())
      return std::nullopt;
    return tryEvalConstInt(
        (*cv != 0) ? e->children[1].get() : e->children[2].get(), env);
  }
  default:
    return std::nullopt;
  }
}

bool isClockLikePortName(std::string_view portName,
                         std::string_view configuredClock) {
  if (!configuredClock.empty() && portName == configuredClock)
    return true;
  std::string lower;
  lower.reserve(portName.size());
  for (char c : portName)
    lower.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  if (lower == "clk" || lower == "clock" || lower == "m_clock")
    return true;
  return lower.find("clk") != std::string::npos ||
         lower.find("clock") != std::string::npos;
}

bool isCombinationalExternDeclare(const DeclareAST &decl,
                                  std::string_view configuredClock) {
  if (!decl.isInterface)
    return false;
  for (const auto &pg : decl.ports) {
    if (pg.dir != PortDeclAST::Dir::Input)
      continue;
    for (const auto &sig : pg.signals) {
      if (isClockLikePortName(sig.name, configuredClock))
        return false;
    }
  }
  return true;
}

bool isCombinationalCoreExtern(const CoreExternInstance &ext,
                               std::string_view configuredClock) {
  if (!ext.isInterface)
    return false;
  return std::none_of(ext.ports.begin(), ext.ports.end(),
                      [&](const CorePort &pt) {
                        return pt.dir == CorePort::Dir::Input &&
                               isClockLikePortName(pt.name, configuredClock);
                      });
}

bool blockStartsWithLocalFsm(
    const std::vector<std::unique_ptr<StmtAST>> &stmts) {
  for (const auto &s : stmts) {
    if (!s || s->kind != StmtAST::Kind::Decl)
      break;
    if (s->declItem.kind == DeclItemAST::Kind::StateName ||
        s->declItem.kind == DeclItemAST::Kind::FirstState) {
      return true;
    }
  }
  return false;
}

void collectCoreExprWires(const CoreExpr *e, std::set<std::string> &out) {
  if (!e)
    return;
  if (e->kind == CoreExpr::Kind::Wire && !e->name.empty()) {
    out.insert(e->name);
    return;
  }
  for (const auto &arg : e->args)
    collectCoreExprWires(arg.get(), out);
}

struct CombGraph {
  std::vector<std::string> nodes;
  std::unordered_map<std::string, size_t> nodeId;
  std::vector<SourceLoc> nodeLoc;
  std::vector<std::set<size_t>> adj;

  size_t ensureNode(const std::string &name, const SourceLoc &loc) {
    auto it = nodeId.find(name);
    if (it != nodeId.end()) {
      if (nodeLoc[it->second].file.empty() && !loc.file.empty())
        nodeLoc[it->second] = loc;
      return it->second;
    }
    size_t id = nodes.size();
    nodes.push_back(name);
    nodeId[name] = id;
    nodeLoc.push_back(loc);
    adj.emplace_back();
    return id;
  }

  void addEdge(size_t from, size_t to) {
    if (from < adj.size() && to < adj.size())
      adj[from].insert(to);
  }
};

struct TarjanState {
  const CombGraph &g;
  std::vector<int> disc;
  std::vector<int> low;
  std::vector<size_t> stack;
  std::vector<bool> onStack;
  std::vector<std::vector<size_t>> cyclicSccs;
  int timer = 0;

  explicit TarjanState(const CombGraph &graph)
      : g(graph), disc(graph.nodes.size(), -1), low(graph.nodes.size(), -1),
        onStack(graph.nodes.size(), false) {}

  void dfs(size_t u) {
    disc[u] = timer;
    low[u] = timer;
    ++timer;
    stack.push_back(u);
    onStack[u] = true;

    for (size_t v : g.adj[u]) {
      if (disc[v] < 0) {
        dfs(v);
        low[u] = std::min(low[u], low[v]);
      } else if (onStack[v]) {
        low[u] = std::min(low[u], disc[v]);
      }
    }

    if (low[u] != disc[u])
      return;

    std::vector<size_t> comp;
    while (!stack.empty()) {
      size_t w = stack.back();
      stack.pop_back();
      onStack[w] = false;
      comp.push_back(w);
      if (w == u)
        break;
    }
    if (comp.size() >= 2 || (comp.size() == 1 && g.adj[u].count(u) > 0))
      cyclicSccs.push_back(std::move(comp));
  }
};

std::vector<std::vector<size_t>> findCombCycles(const CombGraph &graph) {
  TarjanState st(graph);
  for (size_t i = 0; i < graph.nodes.size(); ++i) {
    if (st.disc[i] < 0)
      st.dfs(i);
  }
  return st.cyclicSccs;
}

std::string cleanDisplayNodeName(std::string_view raw) {
  if (raw.rfind("__out_", 0) == 0)
    return std::string(raw.substr(6));
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (i + 5 <= raw.size() && raw.substr(i, 5) == "__m__") {
      out.push_back('.');
      i += 4;
    } else if (i + 2 <= raw.size() && raw.substr(i, 2) == "__") {
      out.push_back('.');
      ++i;
    } else {
      out.push_back(raw[i]);
    }
  }
  return out;
}

bool isInternalSynthCtrlWire(std::string_view name) {
  return name.rfind("__nsx_", 0) == 0 || name.rfind("__var", 0) == 0 ||
         name.rfind("__unpack", 0) == 0;
}

class ModuleLintAnalyzer {
public:
  ModuleLintAnalyzer(UnitLintEnv &env, const DeclareAST &decl,
                     const ModuleAST &mod, const CoreModule *coreMod)
      : env_(env), decl_(decl), mod_(mod), coreMod_(coreMod),
        constInts_(env.topParamInts) {}

  void run() {
    if (mod_.hasParseError || decl_.hasParseError || decl_.failedOpenBrace)
      return;

    pushLexScope();
    registerDeclareItems();
    for (const auto &di : mod_.decls)
      processDeclItem(di);

    for (const auto &st : mod_.stmts)
      walkStmt(st.get());

    emitUnusedAndUndrivenWarnings();
    emitFsmWarnings();
    emitCombCycleWarnings();
    popLexScope();
  }

private:
  UnitLintEnv &env_;
  const DeclareAST &decl_;
  const ModuleAST &mod_;
  const CoreModule *coreMod_ = nullptr;

  std::vector<SymRecord> syms_;
  std::vector<std::unordered_map<std::string, size_t>> scopeStack_;
  std::unordered_map<std::string, int64_t> constInts_;
  std::vector<FsmRegionRecord> fsms_;
  CombGraph astCombGraph_;
  std::map<std::string, std::set<size_t>> funcTransitiveGotos_;
  std::map<std::string, std::set<std::string>> funcCalleeEdges_;
  std::set<std::string> funcHasExitTask_;

  std::vector<std::string> activeGuardDeps_;
  std::vector<std::unordered_set<std::string>> seqLabelStack_;
  std::string currentFuncName_;
  std::string currentProcName_;
  int currentFsmId_ = -1;
  int currentStateIdx_ = -1;
  LintFsmOwner currentRegionOwner_ = LintFsmOwner::Module;

  void pushLexScope() { scopeStack_.emplace_back(); }
  void popLexScope() {
    if (!scopeStack_.empty())
      scopeStack_.pop_back();
  }

  SymRecord *findSym(const std::string &name) {
    for (auto it = scopeStack_.rbegin(); it != scopeStack_.rend(); ++it) {
      auto found = it->find(name);
      if (found != it->end())
        return &syms_[found->second];
    }
    return nullptr;
  }

  const SymRecord *findSymConst(const std::string &name) const {
    for (auto it = scopeStack_.rbegin(); it != scopeStack_.rend(); ++it) {
      auto found = it->find(name);
      if (found != it->end())
        return &syms_[found->second];
    }
    return nullptr;
  }

  size_t addSym(SymRecord rec) {
    size_t idx = syms_.size();
    if (!scopeStack_.empty() && !rec.name.empty() && rec.name != "<invalid>")
      scopeStack_.back()[rec.name] = idx;
    syms_.push_back(std::move(rec));
    return idx;
  }

  unsigned resolveIndexedOrAstWidth(const SourceLoc &loc,
                                    const ExprAST *widthExpr,
                                    int64_t fallbackWidth) const {
    if (widthExpr) {
      if (auto ev = tryEvalConstInt(widthExpr, constInts_)) {
        if (*ev >= 1 && *ev <= 65535)
          return static_cast<unsigned>(*ev);
      }
    }
    if (env_.isLoweredAst)
      return (fallbackWidth >= 1) ? static_cast<unsigned>(fallbackWidth) : 1U;
    if (const auto *sem =
            env_.index.findDeclarationAt(loc.file, loc.line, loc.column)) {
      if (sem->widthResolved && sem->width.t >= 1)
        return sem->width.t;
    }
    return (fallbackWidth >= 1) ? static_cast<unsigned>(fallbackWidth) : 1U;
  }

  void registerDeclarePorts() {
    for (const auto &pg : decl_.ports) {
      LintSymKind pk = LintSymKind::Input;
      if (pg.dir == PortDeclAST::Dir::Output)
        pk = LintSymKind::Output;
      else if (pg.dir == PortDeclAST::Dir::Inout)
        pk = LintSymKind::Inout;
      for (const auto &s : pg.signals) {
        if (s.name == "<invalid>")
          continue;
        if (s.widthExpr)
          (void)analyzeExpr(s.widthExpr.get(), /*asValueUsed=*/true, nullptr);
        SymRecord rec;
        rec.name = s.name;
        rec.declLoc = makeIdentSpanLoc(s.loc, s.name);
        rec.width = resolveIndexedOrAstWidth(s.loc, s.widthExpr.get(), s.width);
        rec.kind = pk;
        addSym(std::move(rec));
      }
    }
  }

  void registerTopAndLocalParams() {
    for (const auto &pr : env_.ast.topParams) {
      if (pr.name == "<invalid>" || findSym(pr.name))
        continue;
      SymRecord rec;
      rec.name = pr.name;
      rec.declLoc = makeIdentSpanLoc(pr.loc, pr.name);
      rec.width = pr.isString ? 0U : 32U;
      rec.kind = pr.isString ? LintSymKind::ParamStr : LintSymKind::ParamInt;
      auto it = constInts_.find(pr.name);
      if (it != constInts_.end()) {
        rec.constIntVal = it->second;
        rec.hasConstInt = true;
      }
      addSym(std::move(rec));
    }
  }

  void registerModuleParams() {
    for (const auto &pr : decl_.params) {
      if (pr.name == "<invalid>")
        continue;
      SymRecord rec;
      rec.name = pr.name;
      rec.declLoc = makeIdentSpanLoc(pr.loc, pr.name);
      rec.width = pr.isString ? 0U : 32U;
      rec.kind = pr.isString ? LintSymKind::ParamStr : LintSymKind::ParamInt;
      if (!pr.isString && pr.defaultIntExpr) {
        if (auto ev = tryEvalConstInt(pr.defaultIntExpr.get(), constInts_)) {
          int64_t sv = storedInt32Value(*ev);
          rec.constIntVal = sv;
          rec.hasConstInt = true;
          constInts_[pr.name] = sv;
        }
      }
      addSym(std::move(rec));
    }
  }

  void registerDeclareItems() {
    registerTopAndLocalParams();
    registerModuleParams();
    registerDeclarePorts();

    for (const auto &cp : decl_.controlPorts) {
      if (cp.name == "<invalid>")
        continue;
      SymRecord rec;
      rec.name = cp.name;
      rec.returnName = cp.returnName;
      rec.paramNames = cp.paramNames;
      rec.declLoc = makeIdentSpanLoc(cp.loc, cp.name);
      rec.width = 1U;
      rec.kind = (cp.kind == ControlPortDeclAST::Kind::FuncIn)
                     ? LintSymKind::FuncIn
                     : LintSymKind::FuncOut;
      addSym(std::move(rec));
    }
  }

  unsigned ensureActiveFsm(bool procOwned) {
    if (currentFsmId_ >= 0 &&
        fsms_[static_cast<size_t>(currentFsmId_)].owner ==
            currentRegionOwner_) {
      return static_cast<unsigned>(currentFsmId_);
    }
    FsmRegionRecord fsm;
    fsm.owner = currentRegionOwner_;
    fsm.isProcOwned = procOwned;
    fsms_.push_back(std::move(fsm));
    currentFsmId_ = static_cast<int>(fsms_.size() - 1);
    return static_cast<unsigned>(currentFsmId_);
  }

  bool isInsideFuncSelfBody() const {
    if (currentFuncName_.empty())
      return false;
    const SymRecord *fnSym = findSymConst(currentFuncName_);
    return fnSym != nullptr && fnSym->kind == LintSymKind::FuncSelf;
  }

  void processWireAndRegDecls(const DeclItemAST &di) {
    if (di.kind == DeclItemAST::Kind::Wire) {
      for (const auto &w : di.wires) {
        if (w.name == "<invalid>")
          continue;
        if (w.widthExpr)
          (void)analyzeExpr(w.widthExpr.get(), /*asValueUsed=*/true, nullptr);
        SymRecord rec;
        rec.name = w.name;
        rec.declLoc = makeIdentSpanLoc(w.loc, w.name);
        rec.width = resolveIndexedOrAstWidth(w.loc, w.widthExpr.get(), w.width);
        rec.kind = LintSymKind::Wire;
        addSym(std::move(rec));
      }
      return;
    }
    for (const auto &r : di.regs) {
      if (r.sig.name == "<invalid>")
        continue;
      if (r.sig.widthExpr)
        (void)analyzeExpr(r.sig.widthExpr.get(), /*asValueUsed=*/true, nullptr);
      unsigned rw =
          resolveIndexedOrAstWidth(r.sig.loc, r.sig.widthExpr.get(), r.sig.width);
      SymRecord rec;
      rec.name = r.sig.name;
      rec.declLoc = makeIdentSpanLoc(r.sig.loc, r.sig.name);
      rec.width = rw;
      rec.kind = LintSymKind::Reg;
      addSym(std::move(rec));
      if (r.hasInit && r.initExpr) {
        LintExprType initTy =
            analyzeExpr(r.initExpr.get(), /*asValueUsed=*/true, nullptr);
        checkValueTransfer(r.initExpr.get(), initTy, rw);
      }
      for (const auto &iv : r.initVals)
        (void)analyzeExpr(iv.get(), /*asValueUsed=*/true, nullptr);
    }
  }

  void processMemDecls(const DeclItemAST &di) {
    for (const auto &m : di.mems) {
      if (m.name == "<invalid>")
        continue;
      if (m.depthExpr)
        (void)analyzeExpr(m.depthExpr.get(), /*asValueUsed=*/true, nullptr);
      if (m.widthExpr)
        (void)analyzeExpr(m.widthExpr.get(), /*asValueUsed=*/true, nullptr);
      unsigned mw = resolveIndexedOrAstWidth(m.loc, m.widthExpr.get(), 1);
      SymRecord rec;
      rec.name = m.name;
      rec.declLoc = makeIdentSpanLoc(m.loc, m.name);
      rec.width = mw;
      rec.kind = LintSymKind::Mem;
      addSym(std::move(rec));
      for (const auto &iv : m.initVals) {
        LintExprType ivTy =
            analyzeExpr(iv.get(), /*asValueUsed=*/true, nullptr);
        checkValueTransfer(iv.get(), ivTy, mw);
      }
    }
  }

  void processStructVarDecls(const StructVarDeclAST &sv) {
    unsigned sw = 1U;
    auto sit = env_.structs.find(sv.structName);
    if (sit != env_.structs.end())
      sw = sit->second.totalWidth;
    for (const auto &item : sv.vars) {
      if (item.name == "<invalid>")
        continue;
      if (item.countExpr)
        (void)analyzeExpr(item.countExpr.get(), /*asValueUsed=*/true, nullptr);
      unsigned itemW = resolveIndexedOrAstWidth(item.loc, nullptr, sw);
      SymRecord rec;
      rec.name = item.name;
      rec.typeName = sv.structName;
      rec.declLoc = makeIdentSpanLoc(item.loc, item.name);
      rec.width = itemW;
      rec.kind = LintSymKind::StructVar;
      rec.isStructReg = sv.isReg;
      rec.isArray = (item.countExpr != nullptr);
      addSym(std::move(rec));
      if (item.hasInit && item.initExpr) {
        LintExprType itTy =
            analyzeExpr(item.initExpr.get(), /*asValueUsed=*/true, nullptr);
        checkValueTransfer(item.initExpr.get(), itTy, itemW);
      }
      for (const auto &iv : item.initVals)
        (void)analyzeExpr(iv.get(), /*asValueUsed=*/true, nullptr);
    }
  }

  void processSubmoduleDecls(const SubmodDeclAST &sm) {
    for (const auto &inst : sm.instances) {
      if (inst.name == "<invalid>")
        continue;
      if (inst.countExpr)
        (void)analyzeExpr(inst.countExpr.get(), /*asValueUsed=*/true, nullptr);
      for (const auto &pa : inst.params) {
        if (!pa.isString && pa.intExpr)
          (void)analyzeExpr(pa.intExpr.get(), /*asValueUsed=*/true, nullptr);
      }
      SymRecord rec;
      rec.name = inst.name;
      rec.typeName = sm.moduleName;
      rec.instanceParams = buildChildInstanceParams(sm.moduleName, inst);
      rec.declLoc = makeIdentSpanLoc(inst.loc, inst.name);
      rec.width = 0U;
      rec.kind = LintSymKind::Submodule;
      rec.isArray = (inst.countExpr != nullptr);
      addSym(std::move(rec));
      wireCombExternSubmodEdges(inst.name, sm.moduleName, inst.loc);
    }
  }

  void wireCombExternSubmodEdges(const std::string &instName,
                                 const std::string &modName,
                                 const SourceLoc &instLoc) {
    if (env_.definedModules.count(modName) > 0)
      return;
    auto dit = env_.declares.find(modName);
    if (dit == env_.declares.end())
      return;
    std::string clkName = coreMod_ ? coreMod_->config.clockName : "m_clock";
    if (!isCombinationalExternDeclare(*dit->second, clkName))
      return;

    std::vector<size_t> inNodes;
    std::vector<size_t> outNodes;
    for (const auto &pg : dit->second->ports) {
      for (const auto &sig : pg.signals) {
        if (sig.name == "<invalid>")
          continue;
        size_t nid =
            astCombGraph_.ensureNode(instName + "." + sig.name, instLoc);
        if (pg.dir == PortDeclAST::Dir::Input ||
            pg.dir == PortDeclAST::Dir::Inout) {
          inNodes.push_back(nid);
        }
        if (pg.dir == PortDeclAST::Dir::Output ||
            pg.dir == PortDeclAST::Dir::Inout) {
          outNodes.push_back(nid);
        }
      }
    }
    for (size_t outN : outNodes) {
      for (size_t inN : inNodes) {
        if (outN != inN)
          astCombGraph_.addEdge(outN, inN);
      }
    }
  }

  void processFsmDecls(const DeclItemAST &di) {
    unsigned fid = ensureActiveFsm(!currentProcName_.empty());
    auto &fsm = fsms_[fid];
    if (di.kind == DeclItemAST::Kind::FirstState) {
      if (!di.nameDecls.empty() && di.nameDecls[0].name != "<invalid>") {
        fsm.hasFirstState = true;
        fsm.firstStateName = di.nameDecls[0].name;
      }
      return;
    }
    for (const auto &sd : di.nameDecls) {
      if (sd.name == "<invalid>" || fsm.stateIdxByName.count(sd.name) > 0)
        continue;
      SymRecord rec;
      rec.name = sd.name;
      rec.declLoc = makeIdentSpanLoc(sd.loc, sd.name);
      rec.width = 1U;
      rec.fsmId = fid;
      rec.kind = LintSymKind::StateName;
      size_t symIdx = addSym(std::move(rec));

      size_t sIdx = fsm.states.size();
      fsm.stateIdxByName[sd.name] = sIdx;
      fsm.states.push_back(
          FsmStateEntry{sd.name, syms_[symIdx].declLoc, symIdx, false, false});
    }
  }

  void processControlDeclList(const std::vector<ControlPortDeclAST> &items,
                              LintSymKind kind) {
    for (const auto &cp : items) {
      if (cp.name == "<invalid>")
        continue;
      SymRecord rec;
      rec.name = cp.name;
      rec.returnName = cp.returnName;
      rec.paramNames = cp.paramNames;
      rec.declLoc = makeIdentSpanLoc(cp.loc, cp.name);
      rec.width = 1U;
      rec.kind = kind;
      addSym(std::move(rec));
    }
  }

  void processSimpleNameDecls(const std::vector<SignalDeclAST> &items,
                              LintSymKind kind, unsigned defaultWidth,
                              bool trackSeqLabels) {
    for (const auto &nd : items) {
      if (nd.name == "<invalid>")
        continue;
      if (trackSeqLabels && !seqLabelStack_.empty())
        seqLabelStack_.back().insert(nd.name);
      SymRecord rec;
      rec.name = nd.name;
      rec.declLoc = makeIdentSpanLoc(nd.loc, nd.name);
      rec.width = defaultWidth;
      rec.kind = kind;
      addSym(std::move(rec));
    }
  }

  void processVariableDecls(const std::vector<SignalDeclAST> &items) {
    for (const auto &vd : items) {
      if (vd.name == "<invalid>")
        continue;
      if (vd.widthExpr)
        (void)analyzeExpr(vd.widthExpr.get(), /*asValueUsed=*/true, nullptr);
      SymRecord rec;
      rec.name = vd.name;
      rec.declLoc = makeIdentSpanLoc(vd.loc, vd.name);
      rec.width =
          resolveIndexedOrAstWidth(vd.loc, vd.widthExpr.get(), vd.width);
      rec.kind = LintSymKind::Variable;
      addSym(std::move(rec));
    }
  }

  void processDeclItem(const DeclItemAST &di) {
    switch (di.kind) {
    case DeclItemAST::Kind::Wire:
    case DeclItemAST::Kind::Reg:
      processWireAndRegDecls(di);
      return;
    case DeclItemAST::Kind::Mem:
      processMemDecls(di);
      return;
    case DeclItemAST::Kind::FuncSelf:
      processControlDeclList(di.funcSelfs, LintSymKind::FuncSelf);
      return;
    case DeclItemAST::Kind::ProcName:
      processControlDeclList(di.procDecls, LintSymKind::ProcName);
      return;
    case DeclItemAST::Kind::StructVar:
      processStructVarDecls(di.structVar);
      return;
    case DeclItemAST::Kind::Submodule:
      processSubmoduleDecls(di.submodule);
      return;
    case DeclItemAST::Kind::StateName:
    case DeclItemAST::Kind::FirstState:
      processFsmDecls(di);
      return;
    case DeclItemAST::Kind::LabelName:
      processSimpleNameDecls(di.nameDecls, LintSymKind::LabelName, 1U, true);
      return;
    case DeclItemAST::Kind::Integer:
      processSimpleNameDecls(di.nameDecls, LintSymKind::Integer, 32U, false);
      return;
    case DeclItemAST::Kind::Variable:
      processVariableDecls(di.wires);
      return;
    default:
      return;
    }
  }

  std::unordered_map<std::string, int64_t>
  buildChildInstanceParams(const std::string &childModName,
                           const SubmodInstItemAST &inst) const {
    std::unordered_map<std::string, int64_t> childParams = env_.topParamInts;
    auto dit = env_.declares.find(childModName);
    if (dit == env_.declares.end())
      return childParams;
    const DeclareAST &childDecl = *dit->second;

    std::unordered_map<std::string, int64_t> overrides;
    for (size_t i = 0; i < inst.params.size(); ++i) {
      const auto &pa = inst.params[i];
      if (pa.isString || !pa.intExpr)
        continue;
      std::string targetName = pa.paramName;
      if (targetName.empty() && i < childDecl.params.size())
        targetName = childDecl.params[i].name;
      if (targetName.empty() || targetName == "<invalid>")
        continue;
      if (auto ev = tryEvalConstInt(pa.intExpr.get(), constInts_))
        overrides[targetName] = storedInt32Value(*ev);
    }

    for (const auto &pr : childDecl.params) {
      if (pr.isString || pr.name == "<invalid>")
        continue;
      auto oit = overrides.find(pr.name);
      if (oit != overrides.end()) {
        childParams[pr.name] = oit->second;
      } else if (pr.defaultIntExpr) {
        if (auto ev = tryEvalConstInt(pr.defaultIntExpr.get(), childParams))
          childParams[pr.name] = storedInt32Value(*ev);
      }
    }
    return childParams;
  }

  static unsigned evalChildPortSigWidth(
      const SignalDeclAST &s,
      const std::unordered_map<std::string, int64_t> &childParams) {
    if (s.widthExpr) {
      if (auto ev = tryEvalConstInt(s.widthExpr.get(), childParams)) {
        if (*ev >= 1 && *ev <= 65535)
          return static_cast<unsigned>(*ev);
      }
      return 0U;
    }
    return (s.width >= 1) ? static_cast<unsigned>(s.width) : 1U;
  }

  unsigned lookupChildPortWidth(const SymRecord &subSym,
                                const std::string &portName) const {
    auto dit = env_.declares.find(subSym.typeName);
    if (dit == env_.declares.end())
      return 0U;
    for (const auto &pg : dit->second->ports) {
      for (const auto &s : pg.signals) {
        if (s.name == portName)
          return evalChildPortSigWidth(s, subSym.instanceParams);
      }
    }
    return 0U;
  }

  const ControlPortDeclAST *
  findChildControlPort(const std::string &childModName,
                       const std::string &ctrlName) const {
    auto dit = env_.declares.find(childModName);
    if (dit == env_.declares.end())
      return nullptr;
    for (const auto &cp : dit->second->controlPorts) {
      if (cp.name == ctrlName)
        return &cp;
    }
    return nullptr;
  }

  static bool isAstCombSymKind(LintSymKind kind) {
    return kind == LintSymKind::Wire || kind == LintSymKind::Output ||
           kind == LintSymKind::Inout || kind == LintSymKind::FuncOut ||
           kind == LintSymKind::FuncSelf || kind == LintSymKind::Variable;
  }

  void recordAstCombDep(const SymRecord &sym,
                        std::set<std::string> *combDepsOut) {
    if (!combDepsOut)
      return;
    if (isAstCombSymKind(sym.kind) ||
        (sym.kind == LintSymKind::StructVar && !sym.isStructReg)) {
      combDepsOut->insert(sym.name);
      astCombGraph_.ensureNode(sym.name, sym.declLoc);
    }
  }

  void addAstCombEdges(const std::string &targetName,
                       const SourceLoc &targetLoc,
                       const std::set<std::string> &rhsDeps) {
    size_t lhsId = astCombGraph_.ensureNode(targetName, targetLoc);
    for (const auto &dep : rhsDeps) {
      size_t depId = astCombGraph_.ensureNode(dep, targetLoc);
      astCombGraph_.addEdge(lhsId, depId);
    }
    for (const auto &gdep : activeGuardDeps_) {
      size_t gId = astCombGraph_.ensureNode(gdep, targetLoc);
      astCombGraph_.addEdge(lhsId, gId);
    }
  }

  void checkValueTransfer(const ExprAST *rhs, const LintExprType &rhsTy,
                          unsigned targetWidth) {
    if (!rhs || !rhsTy.valid || targetWidth == 0)
      return;
    if (rhs->kind == ExprAST::Kind::Cond && rhs->children.size() == 3) {
      LintExprType tTy =
          analyzeExpr(rhs->children[1].get(), /*asValueUsed=*/false, nullptr);
      LintExprType fTy =
          analyzeExpr(rhs->children[2].get(), /*asValueUsed=*/false, nullptr);
      checkValueTransfer(rhs->children[1].get(), tTy, targetWidth);
      checkValueTransfer(rhs->children[2].get(), fTy, targetWidth);
      return;
    }

    bool truncated = false;
    if (!rhsTy.isUnsized) {
      unsigned effWidth = (rhsTy.sign == LintSignKind::Signed)
                              ? rhsTy.t
                              : rhsTy.effectiveActiveBits();
      if (effWidth > targetWidth && !rhsTy.isExplicitCast) {
        emitLintWarning(env_, "W5003", rhs->loc,
                        "implicit bit-width truncation from " +
                            std::to_string(effWidth) + " bits to " +
                            std::to_string(targetWidth) + " bits");
        truncated = true;
      }
    } else if (rhsTy.t > targetWidth) {
      emitLintWarning(env_, "W5003", rhs->loc,
                      "implicit bit-width truncation: integer value requires " +
                          std::to_string(rhsTy.t) + " bits for " +
                          std::to_string(targetWidth) + "-bit target");
      truncated = true;
    }

    if (!truncated && rhsTy.isUnsized && rhsTy.sign == LintSignKind::Signed) {
      emitLintWarning(
          env_, "W5003", rhs->loc,
          "implicit conversion of negative signed integer to unsigned " +
              std::to_string(targetWidth) + "-bit target");
    }
  }

  static LintExprType makeUnsizedConstExprType(int64_t val) {
    if (val < 0) {
      unsigned b = requiredSignedBits(val);
      return LintExprType{b, b, b, LintSignKind::Signed, true, true, false};
    }
    unsigned b = requiredUnsignedBits(static_cast<uint64_t>(val));
    return LintExprType{b, b, b, LintSignKind::Neutral, true, true, false};
  }

  std::optional<LintExprType>
  tryResolveUnsizedExprType(const ExprAST *e) const {
    if (auto ev = tryEvalConstInt(e, constInts_))
      return makeUnsizedConstExprType(*ev);
    if (env_.isLoweredAst)
      return std::nullopt;
    if (const auto *ei =
            env_.index.findExprAt(e->loc.file, e->loc.line, e->loc.column)) {
      if (ei->widthResolved) {
        unsigned w = std::max(1U, ei->width.t);
        LintSignKind sign =
            ei->isSigned ? LintSignKind::Signed : LintSignKind::Neutral;
        return LintExprType{w, w, w, sign, true, true, false};
      }
    }
    return std::nullopt;
  }

  LintExprType analyzeIdentExpr(const ExprAST *e, bool asValueUsed,
                                std::set<std::string> *combDepsOut) {
    LintExprType res;
    SymRecord *sym = findSym(e->name);
    if (!sym)
      return res;
    if (asValueUsed)
      sym->isRead = true;
    recordAstCombDep(*sym, combDepsOut);

    if (sym->kind == LintSymKind::ParamInt ||
        sym->kind == LintSymKind::Integer) {
      if (sym->hasConstInt)
        return makeUnsizedConstExprType(sym->constIntVal);
      return LintExprType{1, 1, 1, LintSignKind::Neutral, true, true, false};
    }
    if (sym->kind == LintSymKind::ParamStr ||
        sym->kind == LintSymKind::Submodule) {
      return res;
    }
    unsigned w = std::max(1U, sym->width);
    res.t = w;
    res.v = w;
    res.s = w;
    res.sign = LintSignKind::Unsigned;
    res.valid = true;
    return res;
  }

  const SymRecord *resolveBaseSym(const ExprAST *base, bool asValueUsed,
                                  std::set<std::string> *combDepsOut) {
    if (!base)
      return nullptr;
    if (base->kind == ExprAST::Kind::Ident)
      return findSym(base->name);
    if (base->kind == ExprAST::Kind::BitSelect && base->children.size() == 2 &&
        base->children[0]->kind == ExprAST::Kind::Ident) {
      (void)analyzeExpr(base->children[1].get(), asValueUsed, combDepsOut);
      return findSym(base->children[0]->name);
    }
    return nullptr;
  }

  LintExprType resolveKnownBaseMemberAccess(const ExprAST *e,
                                            const SymRecord &bSym,
                                            bool asValueUsed,
                                            std::set<std::string> *combDepsOut) {
    LintExprType res;
    if (asValueUsed) {
      if (SymRecord *mutSym = findSym(bSym.name))
        mutSym->isRead = true;
    }
    if (bSym.kind == LintSymKind::StructVar) {
      if (combDepsOut && !bSym.isStructReg) {
        std::string node = bSym.name + "." + e->name;
        combDepsOut->insert(node);
        astCombGraph_.ensureNode(node, e->loc);
      }
      auto sit = env_.structs.find(bSym.typeName);
      if (sit == env_.structs.end())
        return res;
      auto mit = sit->second.memberWidths.find(e->name);
      if (mit != sit->second.memberWidths.end()) {
        res.t = mit->second;
        res.v = mit->second;
        res.s = mit->second;
        res.valid = true;
      }
      return res;
    }
    if (bSym.kind == LintSymKind::Submodule) {
      if (combDepsOut) {
        std::string node = bSym.name + "." + e->name;
        combDepsOut->insert(node);
        astCombGraph_.ensureNode(node, e->loc);
      }
      unsigned pw = lookupChildPortWidth(bSym, e->name);
      if (pw >= 1) {
        res.t = pw;
        res.v = pw;
        res.s = pw;
        res.valid = true;
      }
    }
    return res;
  }

  LintExprType analyzeMemberAccessExpr(const ExprAST *e, bool asValueUsed,
                                       std::set<std::string> *combDepsOut) {
    LintExprType res;
    if (e->children.empty())
      return res;
    const ExprAST *base = e->children[0].get();
    if (const SymRecord *bSym = resolveBaseSym(base, asValueUsed, combDepsOut)) {
      if (bSym->kind == LintSymKind::StructVar ||
          bSym->kind == LintSymKind::Submodule) {
        return resolveKnownBaseMemberAccess(e, *bSym, asValueUsed, combDepsOut);
      }
    }

    // Fallback for NSL-compat `(Struct)(expr).member` or `fn(x).sig`.
    (void)analyzeExpr(base, asValueUsed, combDepsOut);
    if (const auto *ei =
            env_.index.findExprAt(e->loc.file, e->loc.line, e->loc.column)) {
      if (ei->widthResolved && ei->width.t >= 1) {
        res.t = ei->width.t;
        res.v = ei->width.v;
        res.s = ei->width.s;
        res.valid = true;
      }
    }
    return res;
  }

  LintExprType analyzeBitSelectOrSlice(const ExprAST *e, bool asValueUsed,
                                       std::set<std::string> *combDepsOut) {
    LintExprType res;
    if (e->kind == ExprAST::Kind::BitSelect && e->children.size() == 2) {
      (void)analyzeExpr(e->children[1].get(), asValueUsed, combDepsOut);
      if (e->children[0]->kind == ExprAST::Kind::Ident) {
        if (SymRecord *sym = findSym(e->children[0]->name)) {
          if (asValueUsed)
            sym->isRead = true;
          recordAstCombDep(*sym, combDepsOut);
          if (sym->kind == LintSymKind::Mem ||
              (sym->kind == LintSymKind::StructVar && sym->isArray)) {
            unsigned w = std::max(1U, sym->width);
            res.t = w;
            res.v = w;
            res.s = w;
            res.valid = true;
            return res;
          }
        }
      }
      (void)analyzeExpr(e->children[0].get(), asValueUsed, combDepsOut);
      res.valid = true;
      return res;
    }

    if (e->kind == ExprAST::Kind::Slice && e->children.size() == 3) {
      (void)analyzeExpr(e->children[0].get(), asValueUsed, combDepsOut);
      (void)analyzeExpr(e->children[1].get(), asValueUsed, combDepsOut);
      (void)analyzeExpr(e->children[2].get(), asValueUsed, combDepsOut);
      auto hi = tryEvalConstInt(e->children[1].get(), constInts_);
      auto lo = tryEvalConstInt(e->children[2].get(), constInts_);
      if (hi.has_value() && lo.has_value()) {
        if (auto w = computeConstSliceWidth(*hi, *lo)) {
          res.t = *w;
          res.v = *w;
          res.s = *w;
          res.valid = true;
        }
      }
    }
    return res;
  }

  void checkWideningCastSelfTruncation(const ExprAST *valAst,
                                       const LintExprType &subTy, unsigned cw) {
    if (!valAst || !subTy.valid || subTy.isUnsized || subTy.isExplicitCast)
      return;
    unsigned subActive = (subTy.sign == LintSignKind::Signed)
                             ? subTy.t
                             : subTy.effectiveActiveBits();
    if (subActive > subTy.s && cw > subTy.s) {
      emitLintWarning(
          env_, "W5003", valAst->loc,
          "widening cast (" + std::to_string(cw) +
              " bits) evaluates operand in " + std::to_string(subTy.s) +
              "-bit self-determined context, losing upper " +
              std::to_string(subActive - subTy.s) + " bits of " +
              std::to_string(subActive) +
              "-bit result (widen operands before '*')");
    }
  }

  LintExprType analyzeWidthCast(const ExprAST *e, bool asValueUsed,
                                std::set<std::string> *combDepsOut) {
    LintExprType res;
    unsigned cw = e->castWidth;
    const ExprAST *valAst =
        e->children.empty() ? nullptr : e->children[0].get();
    if (e->children.size() == 2) {
      (void)analyzeExpr(e->children[0].get(), asValueUsed, combDepsOut);
      if (auto ev = tryEvalConstInt(e->children[0].get(), constInts_)) {
        if (*ev >= 1 && *ev <= 65535)
          cw = static_cast<unsigned>(*ev);
      }
      valAst = e->children[1].get();
    }
    LintExprType subTy;
    if (valAst)
      subTy = analyzeExpr(valAst, asValueUsed, combDepsOut);
    cw = std::max(1U, cw);
    if (asValueUsed)
      checkWideningCastSelfTruncation(valAst, subTy, cw);
    res.t = cw;
    res.v = cw;
    res.s = cw;
    res.sign = e->isSignedCast ? LintSignKind::Signed : LintSignKind::Unsigned;
    res.valid = true;
    res.isExplicitCast = true;
    if (!e->isSignedCast && subTy.valid && subTy.sign != LintSignKind::Signed) {
      unsigned subAct = subTy.isUnsized ? subTy.t : subTy.effectiveActiveBits();
      res.maxActiveBits = std::min(cw, std::max(1U, subAct));
    }
    return res;
  }

  LintExprType analyzeConcatOrReplicate(const ExprAST *e, bool asValueUsed,
                                        std::set<std::string> *combDepsOut) {
    LintExprType res;
    if (e->kind == ExprAST::Kind::Concat) {
      unsigned sumT = 0;
      unsigned sumS = 0;
      for (const auto &ch : e->children) {
        LintExprType ct = analyzeExpr(ch.get(), asValueUsed, combDepsOut);
        if (!ct.valid || ct.isUnsized)
          return LintExprType{};
        unsigned ctAct = (ct.sign == LintSignKind::Signed)
                             ? ct.t
                             : ct.effectiveActiveBits();
        if (asValueUsed && ctAct > ct.s && !ct.isExplicitCast) {
          emitLintWarning(env_, "W5003", ch->loc,
                          "implicit bit-width truncation from " +
                              std::to_string(ctAct) + " bits to " +
                              std::to_string(ct.s) +
                              " bits inside concatenation");
        }
        sumT += ct.t;
        sumS += ct.s;
      }
      res.t = std::max(1U, sumT);
      res.v = std::max(1U, sumS);
      res.s = std::max(1U, sumS);
      res.valid = true;
      return res;
    }

    if (e->children.size() != 2)
      return res;
    (void)analyzeExpr(e->children[0].get(), asValueUsed, combDepsOut);
    LintExprType elemTy =
        analyzeExpr(e->children[1].get(), asValueUsed, combDepsOut);
    auto cnt = tryEvalConstInt(e->children[0].get(), constInts_);
    if (!cnt.has_value() || *cnt < 1 || *cnt > 65535 || !elemTy.valid ||
        elemTy.isUnsized) {
      return res;
    }
    unsigned elemAct = (elemTy.sign == LintSignKind::Signed)
                           ? elemTy.t
                           : elemTy.effectiveActiveBits();
    if (asValueUsed && elemAct > elemTy.s && !elemTy.isExplicitCast) {
      emitLintWarning(env_, "W5003", e->children[1]->loc,
                      "implicit bit-width truncation from " +
                          std::to_string(elemAct) + " bits to " +
                          std::to_string(elemTy.s) +
                          " bits inside replication");
    }
    auto n = static_cast<unsigned>(*cnt);
    res.t = n * elemTy.t;
    res.v = n * elemTy.s;
    res.s = n * elemTy.s;
    res.valid = true;
    return res;
  }

  void checkFormalCallArgs(const ExprAST *callE,
                           const std::vector<std::string> &formalNames,
                           bool isProcSync, bool checkEffects,
                           std::set<std::string> *combDepsOut) {
    for (size_t i = 0; i < callE->callArgs.size(); ++i) {
      const auto &ca = callE->callArgs[i];
      std::set<std::string> argDeps;
      LintExprType argTy = analyzeExpr(
          ca.expr.get(), /*asValueUsed=*/checkEffects,
          combDepsOut ? &argDeps : nullptr);
      if (combDepsOut)
        combDepsOut->insert(argDeps.begin(), argDeps.end());

      std::string pname;
      if (!ca.paramName.empty())
        pname = ca.paramName;
      else if (i < formalNames.size())
        pname = formalNames[i];
      if (pname.empty())
        continue;

      SymRecord *pSym = findSym(pname);
      if (!pSym)
        continue;
      if (checkEffects) {
        if (isProcSync) {
          pSym->isSyncWritten = true;
        } else {
          pSym->isDriven = true;
          addAstCombEdges(pSym->name, callE->loc, argDeps);
        }
        checkValueTransfer(ca.expr.get(), argTy, pSym->width);
      }
    }
  }

  void recordFsmTransitionTarget(const std::string &targetState) {
    if (currentFsmId_ < 0)
      return;
    auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
    auto it = fsm.stateIdxByName.find(targetState);
    if (it == fsm.stateIdxByName.end())
      return;
    fsm.allIncomingTargets.insert(it->second);
    if (!currentFuncName_.empty() && fsm.owner != LintFsmOwner::Func)
      funcTransitiveGotos_[currentFuncName_].insert(it->second);
    if (isInsideFuncSelfBody() && fsm.owner != LintFsmOwner::Func)
      return;
    if (currentStateIdx_ >= 0)
      fsm.stateTransitions[static_cast<size_t>(currentStateIdx_)].insert(
          it->second);
    else
      fsm.commonTransitions.insert(it->second);
  }

  void recordProcExitEffect() {
    if (!currentFuncName_.empty())
      funcHasExitTask_.insert(currentFuncName_);
    if (currentFsmId_ >= 0 &&
        fsms_[static_cast<size_t>(currentFsmId_)].isProcOwned) {
      auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
      if (isInsideFuncSelfBody() && fsm.owner != LintFsmOwner::Func)
        return;
      if (currentStateIdx_ >= 0)
        fsm.states[static_cast<size_t>(currentStateIdx_)].hasDirectExit = true;
      else
        fsm.commonHasExit = true;
    }
  }

  LintExprType analyzeSubmodMemberCall(const ExprAST *e, const ExprAST *ma,
                                       const SymRecord &bSym, bool checkEffects,
                                       std::set<std::string> *combDepsOut) {
    LintExprType res;
    res.valid = true;
    if (checkEffects) {
      if (SymRecord *mutSub = findSym(bSym.name))
        mutSub->isRead = true;
    }
    const ControlPortDeclAST *cp =
        findChildControlPort(bSym.typeName, ma->name);
    for (size_t i = 0; i < e->callArgs.size(); ++i) {
      const auto &ca = e->callArgs[i];
      LintExprType aTy = analyzeExpr(ca.expr.get(), checkEffects, combDepsOut);
      if (!checkEffects || !cp)
        continue;
      std::string pname;
      if (!ca.paramName.empty())
        pname = ca.paramName;
      else if (i < cp->paramNames.size())
        pname = cp->paramNames[i];
      if (!pname.empty()) {
        unsigned pw = lookupChildPortWidth(bSym, pname);
        if (pw >= 1)
          checkValueTransfer(ca.expr.get(), aTy, pw);
      }
    }
    if (cp && !cp->returnName.empty()) {
      unsigned rw = lookupChildPortWidth(bSym, cp->returnName);
      if (rw >= 1) {
        res.t = rw;
        res.v = rw;
        res.s = rw;
      }
    }
    return res;
  }

  LintExprType analyzeMemberCallExpr(const ExprAST *e, const ExprAST *ma,
                                     bool checkEffects,
                                     std::set<std::string> *combDepsOut) {
    LintExprType res;
    res.valid = true;
    if (ma->children.empty())
      return res;
    const SymRecord *bSym =
        resolveBaseSym(ma->children[0].get(), checkEffects, combDepsOut);
    if (!bSym)
      return res;

    if (bSym->kind == LintSymKind::ProcName) {
      if (ma->name == "invoke") {
        if (checkEffects) {
          if (SymRecord *mutP = findSym(bSym->name))
            mutP->isRead = true;
        }
        checkFormalCallArgs(e, bSym->paramNames, /*isProcSync=*/true,
                            checkEffects, combDepsOut);
      } else if (ma->name == "finish" && checkEffects) {
        recordProcExitEffect();
      }
      return res;
    }

    if (bSym->kind == LintSymKind::Submodule) {
      return analyzeSubmodMemberCall(e, ma, *bSym, checkEffects, combDepsOut);
    }
    return res;
  }

  static bool isBuiltinCallName(std::string_view fnName) {
    return fnName == "_time" || fnName == "_random" || fnName == "_int" ||
           fnName == "_real" || fnName == "_sqrt" || fnName == "_pow" ||
           fnName == "_log10";
  }

  static LintExprType evalBuiltinCallType(std::string_view fnName) {
    if (fnName == "_time")
      return LintExprType{64, 64, 64, LintSignKind::Unsigned, true, false,
                          false};
    if (fnName == "_random")
      return LintExprType{32, 32, 32, LintSignKind::Unsigned, true, false,
                          false};
    if (fnName == "_int")
      return LintExprType{1, 1, 1, LintSignKind::Neutral, true, true, false};
    return LintExprType{};
  }

  void recordFuncControlCallEffects(const ExprAST *e, SymRecord &callee,
                                    bool checkEffects,
                                    std::set<std::string> *combDepsOut) {
    if (checkEffects) {
      callee.isRead = true;
      if (callee.kind == LintSymKind::FuncSelf) {
        if (!currentFuncName_.empty())
          funcCalleeEdges_[currentFuncName_].insert(callee.name);
        if (currentFsmId_ >= 0) {
          auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
          if (!isInsideFuncSelfBody() || fsm.owner == LintFsmOwner::Func) {
            if (currentStateIdx_ >= 0) {
              fsm.stateCalledFuncs[static_cast<size_t>(currentStateIdx_)]
                  .insert(callee.name);
            } else {
              fsm.commonCalledFuncs.insert(callee.name);
            }
          }
        }
        addAstCombEdges(callee.name, e->loc, {});
      }
    }
    if (combDepsOut && (callee.kind == LintSymKind::FuncSelf ||
                        callee.kind == LintSymKind::FuncOut)) {
      combDepsOut->insert(callee.name);
      astCombGraph_.ensureNode(callee.name, callee.declLoc);
    }
  }

  unsigned resolveCallReturnWidth(const std::string &retName, bool asValueUsed,
                                  bool checkEffects,
                                  std::set<std::string> *combDepsOut) {
    if (retName.empty())
      return 1U;
    SymRecord *rSym = findSym(retName);
    if (!rSym)
      return 1U;
    if (asValueUsed && checkEffects)
      rSym->isRead = true;
    if (combDepsOut) {
      combDepsOut->insert(rSym->name);
      astCombGraph_.ensureNode(rSym->name, rSym->declLoc);
    }
    return std::max(1U, rSym->width);
  }

  LintExprType analyzeCallExpr(const ExprAST *e, bool asValueUsed,
                               bool checkEffects,
                               std::set<std::string> *combDepsOut) {
    if (e->callee && e->callee->kind == ExprAST::Kind::MemberAccess) {
      return analyzeMemberCallExpr(e, e->callee.get(), checkEffects,
                                   combDepsOut);
    }

    std::string fnName = e->callee ? e->callee->name : e->name;
    if (isBuiltinCallName(fnName)) {
      for (const auto &ca : e->callArgs)
        (void)analyzeExpr(ca.expr.get(), checkEffects, combDepsOut);
      return evalBuiltinCallType(fnName);
    }

    SymRecord *callee = findSym(fnName);
    if (!callee) {
      for (const auto &ca : e->callArgs)
        (void)analyzeExpr(ca.expr.get(), checkEffects, combDepsOut);
      return LintExprType{};
    }

    if (callee->kind == LintSymKind::StateName && e->callArgs.empty()) {
      if (checkEffects)
        recordFsmTransitionTarget(callee->name);
      return LintExprType{1, 1, 1, LintSignKind::Unsigned, true, false, false};
    }

    if (callee->kind == LintSymKind::ProcName) {
      if (checkEffects) {
        callee->isRead = true;
        if (!currentProcName_.empty())
          recordProcExitEffect();
      }
      checkFormalCallArgs(e, callee->paramNames, /*isProcSync=*/true,
                          checkEffects, combDepsOut);
      return LintExprType{1, 1, 1, LintSignKind::Unsigned, true, false, false};
    }

    recordFuncControlCallEffects(e, *callee, checkEffects, combDepsOut);
    std::vector<std::string> paramCopy = callee->paramNames;
    std::string retNameCopy = callee->returnName;
    checkFormalCallArgs(e, paramCopy, /*isProcSync=*/false, checkEffects,
                        combDepsOut);
    unsigned retW = resolveCallReturnWidth(retNameCopy, asValueUsed,
                                           checkEffects, combDepsOut);
    return LintExprType{retW, retW, retW, LintSignKind::Unsigned, true, false,
                        false};
  }

  LintExprType analyzeUnaryExpr(const ExprAST *e, bool asValueUsed,
                                std::set<std::string> *combDepsOut) {
    if (e->children.empty())
      return LintExprType{};
    LintExprType sub =
        analyzeExpr(e->children[0].get(), asValueUsed, combDepsOut);
    if (!sub.valid)
      return LintExprType{};

    if (sub.isUnsized) {
      if (auto resolved = tryResolveUnsizedExprType(e))
        return *resolved;
      LintSignKind sign = (e->unaryOp == UnaryOpKind::Negate)
                              ? LintSignKind::Signed
                              : LintSignKind::Neutral;
      return LintExprType{sub.t, sub.v, sub.s, sign, true, true, false};
    }

    if (e->unaryOp == UnaryOpKind::Plus || e->unaryOp == UnaryOpKind::Negate) {
      return LintExprType{sub.t, sub.v, sub.v, sub.sign, true, false, false};
    }
    if (e->unaryOp == UnaryOpKind::BitNot) {
      return LintExprType{sub.t, sub.v, sub.v, LintSignKind::Unsigned, true,
                          false, false};
    }
    return LintExprType{1, 1, 1, LintSignKind::Unsigned, true, false, false};
  }

  void checkBinarySignMixing(const ExprAST *e, const LintExprType &lhs,
                             const LintExprType &rhs) {
    BinaryOpKind op = e->binaryOp;
    if (op == BinaryOpKind::LogAnd || op == BinaryOpKind::LogOr)
      return;
    if (op == BinaryOpKind::Shl || op == BinaryOpKind::Shr) {
      if (rhs.sign == LintSignKind::Signed) {
        emitLintWarning(env_, "W5003", e->loc,
                        "signed shift amount mixed with shift expression");
      } else if (op == BinaryOpKind::Shr && lhs.sign == LintSignKind::Signed) {
        emitLintWarning(
            env_, "W5003", e->loc,
            "logical unsigned right shift '>>' applied to signed operand");
      }
      return;
    }

    bool mixedSign = (lhs.sign == LintSignKind::Signed &&
                      rhs.sign == LintSignKind::Unsigned) ||
                     (lhs.sign == LintSignKind::Unsigned &&
                      rhs.sign == LintSignKind::Signed);
    if (mixedSign) {
      emitLintWarning(env_, "W5003", e->loc,
                      "mixing signed and unsigned operands in binary operator");
      return;
    }

    bool isRel = (op == BinaryOpKind::Lt || op == BinaryOpKind::Le ||
                  op == BinaryOpKind::Gt || op == BinaryOpKind::Ge);
    if (isRel && lhs.sign == LintSignKind::Signed &&
        rhs.sign == LintSignKind::Signed) {
      emitLintWarning(env_, "W5003", e->loc,
                      "relational comparison evaluates signed operands as "
                      "unsigned vectors");
    }
  }

  LintExprType evalUnsizedBinaryType(const ExprAST *e) const {
    if (auto resolved = tryResolveUnsizedExprType(e))
      return *resolved;
    return LintExprType{1, 1, 1, LintSignKind::Unsigned, true, true, false};
  }

  static bool areBothOperandsNonSigned(const LintExprType &lhs,
                                       const LintExprType &rhs) {
    return lhs.sign != LintSignKind::Signed && rhs.sign != LintSignKind::Signed;
  }

  static LintExprType evalAddSubBinaryType(BinaryOpKind op,
                                           const LintExprType &lhs,
                                           const LintExprType &rhs) {
    bool propSigned =
        (lhs.sign == LintSignKind::Signed &&
         (rhs.sign == LintSignKind::Signed || rhs.sign == LintSignKind::Neutral));
    unsigned rt = rhs.isUnsized ? lhs.s : rhs.t;
    unsigned rv = rhs.isUnsized ? lhs.s : rhs.v;
    unsigned mt = std::max(lhs.t, rt);
    unsigned mv = std::max(lhs.v, rv);
    unsigned act = mt;
    if (op == BinaryOpKind::Add && !propSigned &&
        areBothOperandsNonSigned(lhs, rhs)) {
      unsigned lAct =
          lhs.isUnsized ? std::min(mt, lhs.t) : lhs.effectiveActiveBits();
      unsigned rAct =
          rhs.isUnsized ? std::min(lhs.s, rhs.t) : rhs.effectiveActiveBits();
      act = std::min(mt, std::max(lAct, rAct) + 1U);
    }
    return LintExprType{mt, mv, mt,
                        propSigned ? LintSignKind::Signed
                                   : LintSignKind::Unsigned,
                        true, false, false, act};
  }

  static LintExprType evalMulBinaryType(const LintExprType &lhs,
                                        const LintExprType &rhs) {
    unsigned rt = rhs.isUnsized ? lhs.v : rhs.t;
    unsigned rv = rhs.isUnsized ? lhs.v : rhs.v;
    unsigned mv = std::max(lhs.v, rv);
    unsigned fullT = lhs.t + rt;
    unsigned act = fullT;
    if (areBothOperandsNonSigned(lhs, rhs)) {
      unsigned lAct = lhs.isUnsized ? lhs.t : lhs.effectiveActiveBits();
      unsigned rAct =
          rhs.isUnsized ? std::min(lhs.v, rhs.t) : rhs.effectiveActiveBits();
      act = std::min(fullT, lAct + rAct);
    }
    return LintExprType{fullT, mv, mv, LintSignKind::Unsigned, true, false,
                        false, act};
  }

  static LintExprType evalBitwiseBinaryType(BinaryOpKind op,
                                            const LintExprType &lhs,
                                            const LintExprType &rhs) {
    unsigned rt = rhs.isUnsized ? lhs.v : rhs.t;
    unsigned rv = rhs.isUnsized ? lhs.v : rhs.v;
    unsigned mt = std::max(lhs.t, rt);
    unsigned mv = std::max(lhs.v, rv);
    unsigned act = mt;
    if (areBothOperandsNonSigned(lhs, rhs)) {
      unsigned lAct =
          lhs.isUnsized ? std::min(mt, lhs.t) : lhs.effectiveActiveBits();
      unsigned rAct =
          rhs.isUnsized ? std::min(lhs.v, rhs.t) : rhs.effectiveActiveBits();
      act = (op == BinaryOpKind::BitAnd) ? std::min(lAct, rAct)
                                         : std::max(lAct, rAct);
      act = std::min(mt, std::max(1U, act));
    }
    return LintExprType{mt, mv, mv, LintSignKind::Unsigned, true, false, false,
                        act};
  }

  LintExprType analyzeBinaryExpr(const ExprAST *e, bool asValueUsed,
                                 std::set<std::string> *combDepsOut) {
    if (e->children.size() != 2)
      return LintExprType{};
    LintExprType lhs =
        analyzeExpr(e->children[0].get(), asValueUsed, combDepsOut);
    LintExprType rhs =
        analyzeExpr(e->children[1].get(), asValueUsed, combDepsOut);
    if (!lhs.valid || !rhs.valid)
      return LintExprType{};

    if (lhs.isUnsized && rhs.isUnsized)
      return evalUnsizedBinaryType(e);

    if (asValueUsed)
      checkBinarySignMixing(e, lhs, rhs);

    switch (e->binaryOp) {
    case BinaryOpKind::Add:
    case BinaryOpKind::Sub:
      return evalAddSubBinaryType(e->binaryOp, lhs, rhs);
    case BinaryOpKind::Mul:
      return evalMulBinaryType(lhs, rhs);
    case BinaryOpKind::BitAnd:
    case BinaryOpKind::BitOr:
    case BinaryOpKind::BitXor:
      return evalBitwiseBinaryType(e->binaryOp, lhs, rhs);
    case BinaryOpKind::Shl:
    case BinaryOpKind::Shr: {
      unsigned sv = rhs.isUnsized ? lhs.t : lhs.v;
      return LintExprType{lhs.t, sv, sv, LintSignKind::Unsigned, true, false,
                          false};
    }
    default:
      return LintExprType{1, 1, 1, LintSignKind::Unsigned, true, false, false};
    }
  }

  LintExprType analyzeCondExpr(const ExprAST *e, bool asValueUsed,
                               std::set<std::string> *combDepsOut) {
    if (e->children.size() != 3)
      return LintExprType{};
    (void)analyzeExpr(e->children[0].get(), asValueUsed, combDepsOut);
    LintExprType ti =
        analyzeExpr(e->children[1].get(), asValueUsed, combDepsOut);
    LintExprType fi =
        analyzeExpr(e->children[2].get(), asValueUsed, combDepsOut);
    if (!ti.valid || !fi.valid)
      return LintExprType{};
    if (ti.isUnsized && fi.isUnsized)
      return evalUnsizedBinaryType(e);

    bool mixed =
        (ti.sign == LintSignKind::Signed && fi.sign == LintSignKind::Unsigned) ||
        (ti.sign == LintSignKind::Unsigned && fi.sign == LintSignKind::Signed);
    if (asValueUsed && mixed) {
      emitLintWarning(
          env_, "W5003", e->loc,
          "mixing signed and unsigned branches in conditional expression");
    }
    unsigned w = !ti.isUnsized ? ti.t : fi.t;
    bool resSigned =
        (ti.sign == LintSignKind::Signed &&
         (fi.sign == LintSignKind::Signed || fi.sign == LintSignKind::Neutral)) ||
        (fi.sign == LintSignKind::Signed && ti.sign == LintSignKind::Neutral);
    return LintExprType{
        w, w, w, resSigned ? LintSignKind::Signed : LintSignKind::Unsigned,
        true, false, false};
  }

  LintExprType analyzeExpr(const ExprAST *e, bool asValueUsed,
                           std::set<std::string> *combDepsOut) {
    if (!e)
      return LintExprType{};
    switch (e->kind) {
    case ExprAST::Kind::Ident:
      return analyzeIdentExpr(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::MemberAccess:
      return analyzeMemberAccessExpr(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::BitSelect:
    case ExprAST::Kind::Slice:
      return analyzeBitSelectOrSlice(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::UIntLit: {
      unsigned b = decimalTextActiveBits(e->uintText);
      return LintExprType{b, b, b, LintSignKind::Neutral, true, true, false};
    }
    case ExprAST::Kind::BitsLit: {
      unsigned w = std::max(1U, e->bitWidth);
      return LintExprType{w, w, w, LintSignKind::Unsigned, true, false, false};
    }
    case ExprAST::Kind::NamedBitsLit: {
      unsigned w = 1U;
      if (SymRecord *sym = findSym(e->name)) {
        if (asValueUsed)
          sym->isRead = true;
        if (sym->hasConstInt && sym->constIntVal >= 1 &&
            sym->constIntVal <= 65535) {
          w = static_cast<unsigned>(sym->constIntVal);
        }
      }
      return LintExprType{w, w, w, LintSignKind::Unsigned, true, false, false};
    }
    case ExprAST::Kind::WidthCast:
      return analyzeWidthCast(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::Concat:
    case ExprAST::Kind::Replicate:
      return analyzeConcatOrReplicate(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::IncDec: {
      if (SymRecord *sym = findSym(e->name)) {
        if (asValueUsed) {
          sym->isRead = true;
          if (sym->kind == LintSymKind::Integer)
            applyIntegerIncDec(*sym, e->incDecOp);
          else
            sym->isSyncWritten = true;
        }
        unsigned w = std::max(1U, sym->width);
        return LintExprType{w, w, w, LintSignKind::Unsigned, true, false,
                            false};
      }
      return LintExprType{};
    }
    case ExprAST::Kind::Call:
      return analyzeCallExpr(e, asValueUsed, /*checkEffects=*/asValueUsed,
                             combDepsOut);
    case ExprAST::Kind::Unary:
      return analyzeUnaryExpr(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::Binary:
      return analyzeBinaryExpr(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::Cond:
      return analyzeCondExpr(e, asValueUsed, combDepsOut);
    case ExprAST::Kind::RealLit:
    case ExprAST::Kind::StringLit:
    case ExprAST::Kind::Error:
    default:
      return LintExprType{};
    }
    return LintExprType{};
  }

  unsigned markMemberAccessLhs(const ExprAST *lhs, bool isSync,
                               std::string &combNodeOut) {
    const SymRecord *bSym =
        resolveBaseSym(lhs->children[0].get(), /*asValueUsed=*/true, nullptr);
    if (!bSym)
      return 0U;
    SymRecord *mutSym = findSym(bSym->name);
    if (bSym->kind == LintSymKind::StructVar) {
      if (mutSym) {
        if (isSync)
          mutSym->isSyncWritten = true;
        else
          mutSym->isDriven = true;
      }
      if (!isSync && !bSym->isStructReg)
        combNodeOut = bSym->name + "." + lhs->name;
      auto sit = env_.structs.find(bSym->typeName);
      if (sit == env_.structs.end())
        return 0U;
      auto mit = sit->second.memberWidths.find(lhs->name);
      return (mit != sit->second.memberWidths.end()) ? mit->second : 0U;
    }
    if (bSym->kind == LintSymKind::Submodule) {
      if (mutSym)
        mutSym->isRead = true;
      if (!isSync)
        combNodeOut = bSym->name + "." + lhs->name;
      return lookupChildPortWidth(*bSym, lhs->name);
    }
    return 0U;
  }

  unsigned markIndexedOrSliceLhs(const ExprAST *lhs, bool isSync,
                                 std::string &combNodeOut) {
    if (lhs->kind == ExprAST::Kind::BitSelect && lhs->children.size() == 2 &&
        lhs->children[0]->kind == ExprAST::Kind::Ident) {
      (void)analyzeExpr(lhs->children[1].get(), /*asValueUsed=*/true, nullptr);
      SymRecord *sym = findSym(lhs->children[0]->name);
      if (!sym)
        return 0U;
      if (sym->kind == LintSymKind::Mem) {
        sym->isSyncWritten = true;
        return sym->width;
      }
      if (sym->kind == LintSymKind::Variable) {
        sym->isDriven = true;
        combNodeOut = sym->name;
        return 1U;
      }
      if (sym->kind == LintSymKind::StructVar) {
        if (isSync)
          sym->isSyncWritten = true;
        else
          sym->isDriven = true;
        return sym->width;
      }
      return 0U;
    }

    if (lhs->kind == ExprAST::Kind::Slice && lhs->children.size() == 3 &&
        lhs->children[0]->kind == ExprAST::Kind::Ident) {
      (void)analyzeExpr(lhs->children[1].get(), /*asValueUsed=*/true, nullptr);
      (void)analyzeExpr(lhs->children[2].get(), /*asValueUsed=*/true, nullptr);
      SymRecord *sym = findSym(lhs->children[0]->name);
      if (!sym)
        return 0U;
      sym->isDriven = true;
      combNodeOut = sym->name;
      auto hi = tryEvalConstInt(lhs->children[1].get(), constInts_);
      auto lo = tryEvalConstInt(lhs->children[2].get(), constInts_);
      if (hi.has_value() && lo.has_value()) {
        if (auto w = computeConstSliceWidth(*hi, *lo))
          return *w;
      }
    }
    return 0U;
  }

  unsigned markSingleLhsTarget(const ExprAST *lhs, const std::string &fallback,
                               bool isSync, const SourceLoc &fallbackLoc,
                               std::string &combNodeOut) {
    (void)fallbackLoc;
    combNodeOut.clear();
    if (!lhs || lhs->kind == ExprAST::Kind::Ident) {
      std::string nm = lhs ? lhs->name : fallback;
      SymRecord *sym = findSym(nm);
      if (!sym)
        return 0U;
      if (isSync) {
        sym->isSyncWritten = true;
      } else {
        sym->isDriven = true;
        if (isAstCombSymKind(sym->kind) ||
            (sym->kind == LintSymKind::StructVar && !sym->isStructReg)) {
          combNodeOut = sym->name;
        }
      }
      return (sym->kind == LintSymKind::Integer) ? 0U : sym->width;
    }

    if (lhs->kind == ExprAST::Kind::MemberAccess && !lhs->children.empty())
      return markMemberAccessLhs(lhs, isSync, combNodeOut);
    return markIndexedOrSliceLhs(lhs, isSync, combNodeOut);
  }

  void walkUnpackAssignStmt(const StmtAST *st, const LintExprType &rhsTy,
                            const std::set<std::string> &rhsDeps) {
    unsigned sumW = 0;
    bool allKnown = true;
    for (const auto &te : st->lhsUnpackTargets) {
      std::string node;
      unsigned tw = markSingleLhsTarget(te.get(), "", st->isSync, st->loc, node);
      if (tw == 0)
        allKnown = false;
      else
        sumW += tw;
      if (!st->isSync && !node.empty())
        addAstCombEdges(node, te->loc, rhsDeps);
    }
    if (allKnown && sumW > 0)
      checkValueTransfer(st->rhs.get(), rhsTy, sumW);
  }

  bool tryUpdateIntegerAssign(const StmtAST *st) {
    if (st->isSync ||
        (st->lhsExpr && st->lhsExpr->kind != ExprAST::Kind::Ident)) {
      return false;
    }
    std::string nm = st->lhsExpr ? st->lhsExpr->name : st->lhsName;
    SymRecord *sym = findSym(nm);
    if (!sym || sym->kind != LintSymKind::Integer)
      return false;
    sym->isDriven = true;
    if (auto ev = tryEvalConstInt(st->rhs.get(), constInts_)) {
      int64_t sv = storedInt32Value(*ev);
      sym->constIntVal = sv;
      sym->hasConstInt = true;
      constInts_[nm] = sv;
    } else {
      sym->hasConstInt = false;
      constInts_.erase(nm);
    }
    return true;
  }

  void walkAssignStmt(const StmtAST *st) {
    std::set<std::string> rhsDeps;
    LintExprType rhsTy =
        analyzeExpr(st->rhs.get(), /*asValueUsed=*/true, &rhsDeps);
    if (st->isLhsUnpack) {
      walkUnpackAssignStmt(st, rhsTy, rhsDeps);
      return;
    }
    if (tryUpdateIntegerAssign(st))
      return;

    std::string combNode;
    SourceLoc lhsLoc = st->lhsExpr ? st->lhsExpr->loc : st->lhsLoc;
    unsigned targetW = markSingleLhsTarget(st->lhsExpr.get(), st->lhsName,
                                           st->isSync, lhsLoc, combNode);
    if (!st->isSync && !combNode.empty())
      addAstCombEdges(combNode, lhsLoc, rhsDeps);
    if (targetW > 0)
      checkValueTransfer(st->rhs.get(), rhsTy, targetW);
  }

  void walkGuardedBody(const ExprAST *cond, const StmtAST *body) {
    std::set<std::string> cDeps;
    (void)analyzeExpr(cond, /*asValueUsed=*/true, &cDeps);
    size_t prevLen = activeGuardDeps_.size();
    for (const auto &d : cDeps)
      activeGuardDeps_.push_back(d);
    walkStmt(body);
    activeGuardDeps_.resize(prevLen);
  }

  void walkSelectionBranchesStmt(const StmtAST *st) {
    const bool isAlt = (st->kind == StmtAST::Kind::Alt);
    const size_t baseLen = activeGuardDeps_.size();
    std::set<std::string> allCondDeps;
    for (const auto &br : st->branches) {
      std::set<std::string> cDeps;
      (void)analyzeExpr(br.cond.get(), /*asValueUsed=*/true, &cDeps);
      const size_t armPrevLen = activeGuardDeps_.size();
      for (const auto &d : cDeps) {
        activeGuardDeps_.push_back(d);
        allCondDeps.insert(d);
      }
      walkStmt(br.body.get());
      if (!isAlt)
        activeGuardDeps_.resize(armPrevLen);
    }
    if (st->elseBranch) {
      if (!isAlt) {
        for (const auto &d : allCondDeps)
          activeGuardDeps_.push_back(d);
      }
      walkStmt(st->elseBranch.get());
    }
    activeGuardDeps_.resize(baseLen);
  }

  void walkIfOrBranchStmt(const StmtAST *st) {
    if (st->kind == StmtAST::Kind::If) {
      std::set<std::string> cDeps;
      (void)analyzeExpr(st->cond.get(), /*asValueUsed=*/true, &cDeps);
      size_t prevLen = activeGuardDeps_.size();
      for (const auto &d : cDeps)
        activeGuardDeps_.push_back(d);
      walkStmt(st->thenBranch.get());
      walkStmt(st->elseBranch.get());
      activeGuardDeps_.resize(prevLen);
      return;
    }
    walkSelectionBranchesStmt(st);
  }

  void walkBlockOrSeqStmt(const StmtAST *st) {
    pushLexScope();
    int prevFsm = currentFsmId_;
    int prevState = currentStateIdx_;
    LintFsmOwner prevOwner = currentRegionOwner_;
    if (st->kind == StmtAST::Kind::Block &&
        blockStartsWithLocalFsm(st->stmts)) {
      currentFsmId_ = -1;
      currentStateIdx_ = -1;
      currentRegionOwner_ = LintFsmOwner::Block;
    }
    if (st->kind == StmtAST::Kind::Seq)
      seqLabelStack_.emplace_back();

    for (const auto &ch : st->stmts)
      walkStmt(ch.get());

    if (st->kind == StmtAST::Kind::Seq)
      seqLabelStack_.pop_back();
    currentFsmId_ = prevFsm;
    currentStateIdx_ = prevState;
    currentRegionOwner_ = prevOwner;
    popLexScope();
  }

  void applyIntegerIncDec(SymRecord &sym, IncDecKind op) {
    sym.isDriven = true;
    if (!sym.hasConstInt)
      return;
    int64_t delta =
        (op == IncDecKind::PreDec || op == IncDecKind::PostDec) ? -1 : 1;
    auto next = checkedAdd64(sym.constIntVal, delta);
    int64_t sv = storedInt32Value(next.value_or(0));
    sym.constIntVal = sv;
    constInts_[sym.name] = sv;
  }

  bool applyGenerateUpdateStmt(const StmtAST *upd) {
    if (!upd)
      return false;
    if (upd->kind == StmtAST::Kind::IncDec && upd->incDecExpr) {
      SymRecord *sym = findSym(upd->incDecExpr->name);
      if (!sym || sym->kind != LintSymKind::Integer || !sym->hasConstInt)
        return false;
      sym->isRead = true;
      applyIntegerIncDec(*sym, upd->incDecExpr->incDecOp);
      return true;
    }
    if (upd->kind == StmtAST::Kind::Assign) {
      std::string nm = upd->lhsExpr ? upd->lhsExpr->name : upd->lhsName;
      SymRecord *sym = findSym(nm);
      if (!sym || sym->kind != LintSymKind::Integer)
        return false;
      (void)analyzeExpr(upd->rhs.get(), /*asValueUsed=*/true, nullptr);
      auto ev = tryEvalConstInt(upd->rhs.get(), constInts_);
      if (!ev.has_value())
        return false;
      int64_t sv = storedInt32Value(*ev);
      sym->isDriven = true;
      sym->constIntVal = sv;
      sym->hasConstInt = true;
      constInts_[nm] = sv;
      return true;
    }
    return false;
  }

  void walkGenerateStmt(const StmtAST *st) {
    (void)analyzeExpr(st->rhs.get(), /*asValueUsed=*/true, nullptr);
    SymRecord *idxSym = findSym(st->lhsName);
    if (!idxSym || idxSym->kind != LintSymKind::Integer)
      return;
    idxSym->isDriven = true;
    auto initEv = tryEvalConstInt(st->rhs.get(), constInts_);
    if (!initEv.has_value()) {
      idxSym->hasConstInt = false;
      constInts_.erase(st->lhsName);
      if (st->cond)
        (void)analyzeExpr(st->cond.get(), /*asValueUsed=*/true, nullptr);
      return;
    }
    int64_t initVal = storedInt32Value(*initEv);
    idxSym->constIntVal = initVal;
    idxSym->hasConstInt = true;
    constInts_[st->lhsName] = initVal;

    constexpr unsigned kMaxGenIters = 10000;
    for (unsigned iter = 0; iter < kMaxGenIters; ++iter) {
      (void)analyzeExpr(st->cond.get(), /*asValueUsed=*/true, nullptr);
      auto condEv = tryEvalConstInt(st->cond.get(), constInts_);
      if (!condEv.has_value() || *condEv == 0)
        break;
      pushLexScope();
      walkStmt(st->thenBranch.get());
      popLexScope();
      if (!applyGenerateUpdateStmt(st->forUpdateStmt.get()))
        break;
    }
  }

  void walkForStmt(const StmtAST *st) {
    pushLexScope();
    for (const auto &fi : st->forInits) {
      LintExprType initTy =
          analyzeExpr(fi.expr.get(), /*asValueUsed=*/true, nullptr);
      if (fi.isAssign && !fi.name.empty() && fi.name != "<invalid>") {
        if (SymRecord *sym = findSym(fi.name)) {
          if (sym->kind == LintSymKind::Reg) {
            sym->isSyncWritten = true;
            if (!st->forHasSemicolons)
              sym->isRead = true;
            checkValueTransfer(fi.expr.get(), initTy, sym->width);
          } else if (sym->kind == LintSymKind::Integer) {
            sym->isDriven = true;
            if (auto ev = tryEvalConstInt(fi.expr.get(), constInts_)) {
              int64_t sv = storedInt32Value(*ev);
              sym->constIntVal = sv;
              sym->hasConstInt = true;
              constInts_[fi.name] = sv;
            }
          }
        }
      }
    }
    if (st->cond)
      (void)analyzeExpr(st->cond.get(), /*asValueUsed=*/true, nullptr);
    walkStmt(st->forUpdateStmt.get());
    walkStmt(st->thenBranch.get());
    popLexScope();
  }

  void walkFuncBodyStmt(const StmtAST *st) {
    if (st->funcInstIndexExpr)
      (void)analyzeExpr(st->funcInstIndexExpr.get(), /*asValueUsed=*/true,
                        nullptr);
    if (!st->funcInstName.empty()) {
      if (SymRecord *sub = findSym(st->funcInstName))
        sub->isRead = true;
      pushLexScope();
      walkStmt(st->thenBranch.get());
      popLexScope();
      return;
    }

    std::string prevFunc = currentFuncName_;
    std::string prevProc = currentProcName_;
    int prevFsm = currentFsmId_;
    int prevState = currentStateIdx_;
    LintFsmOwner prevOwner = currentRegionOwner_;
    currentFuncName_ = st->funcName;
    currentProcName_.clear();
    currentFsmId_ = (prevOwner == LintFsmOwner::Module) ? prevFsm : -1;
    currentStateIdx_ = -1;
    currentRegionOwner_ = LintFsmOwner::Func;

    size_t prevGuardLen = activeGuardDeps_.size();
    if (const SymRecord *fnSym = findSymConst(st->funcName)) {
      if (fnSym->kind == LintSymKind::FuncSelf)
        activeGuardDeps_.push_back(fnSym->name);
    }

    pushLexScope();
    walkStmt(st->thenBranch.get());
    popLexScope();

    activeGuardDeps_.resize(prevGuardLen);
    currentFuncName_ = prevFunc;
    currentProcName_ = prevProc;
    currentFsmId_ = prevFsm;
    currentStateIdx_ = prevState;
    currentRegionOwner_ = prevOwner;
  }

  void walkProcOrStateStmt(const StmtAST *st) {
    if (st->kind == StmtAST::Kind::ProcBody) {
      std::string prevProc = currentProcName_;
      int prevFsm = currentFsmId_;
      int prevState = currentStateIdx_;
      LintFsmOwner prevOwner = currentRegionOwner_;
      currentProcName_ = st->lhsName;
      currentFsmId_ = -1;
      currentStateIdx_ = -1;
      currentRegionOwner_ = LintFsmOwner::Proc;
      pushLexScope();
      walkStmt(st->thenBranch.get());
      popLexScope();
      currentProcName_ = prevProc;
      currentFsmId_ = prevFsm;
      currentStateIdx_ = prevState;
      currentRegionOwner_ = prevOwner;
      return;
    }

    // StateBody
    int prevState = currentStateIdx_;
    if (currentFsmId_ >= 0) {
      auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
      auto it = fsm.stateIdxByName.find(st->lhsName);
      if (it != fsm.stateIdxByName.end()) {
        fsm.states[it->second].hasBody = true;
        currentStateIdx_ = static_cast<int>(it->second);
      }
    }
    pushLexScope();
    walkStmt(st->thenBranch.get());
    popLexScope();
    currentStateIdx_ = prevState;
  }

  void walkGotoOrFinishStmt(const StmtAST *st) {
    if (st->kind == StmtAST::Kind::Finish) {
      recordProcExitEffect();
      return;
    }
    // Goto: check if target is an active `seq` label first.
    for (auto it = seqLabelStack_.rbegin(); it != seqLabelStack_.rend(); ++it) {
      if (it->count(st->lhsName) > 0)
        return;
    }
    recordFsmTransitionTarget(st->lhsName);
  }

  void walkReadMemStmt(const StmtAST *st) {
    if (!st->simArgs.empty())
      (void)analyzeExpr(st->simArgs[0].get(), /*asValueUsed=*/true, nullptr);
    if (st->simArgs.size() >= 2 &&
        st->simArgs[1]->kind == ExprAST::Kind::Ident) {
      if (SymRecord *mSym = findSym(st->simArgs[1]->name))
        mSym->isSyncWritten = true;
    }
    for (size_t i = 2; i < st->simArgs.size(); ++i)
      (void)analyzeExpr(st->simArgs[i].get(), /*asValueUsed=*/true, nullptr);
  }

  void walkSimTaskStmt(const StmtAST *st) {
    for (const auto &arg : st->simArgs)
      (void)analyzeExpr(arg.get(), /*asValueUsed=*/true, nullptr);
    if (!decl_.isSimulation ||
        (st->lhsName != "finish" && st->lhsName != "stop")) {
      return;
    }
    if (!currentFuncName_.empty())
      funcHasExitTask_.insert(currentFuncName_);
    if (currentFsmId_ >= 0) {
      auto &fsm = fsms_[static_cast<size_t>(currentFsmId_)];
      if (isInsideFuncSelfBody() && fsm.owner != LintFsmOwner::Func)
        return;
      if (currentStateIdx_ >= 0)
        fsm.states[static_cast<size_t>(currentStateIdx_)].hasDirectExit = true;
      else
        fsm.commonHasExit = true;
    }
  }

  void walkSimStmt(const StmtAST *st) {
    if (st->kind == StmtAST::Kind::SimInit) {
      walkStmt(st->thenBranch.get());
      return;
    }
    if (st->kind == StmtAST::Kind::SimDelay) {
      if (st->rhs)
        (void)analyzeExpr(st->rhs.get(), /*asValueUsed=*/true, nullptr);
      if (st->cond)
        (void)analyzeExpr(st->cond.get(), /*asValueUsed=*/true, nullptr);
      walkStmt(st->thenBranch.get());
      return;
    }
    if (st->kind == StmtAST::Kind::ReadMem) {
      walkReadMemStmt(st);
      return;
    }
    walkSimTaskStmt(st);
  }

  void walkIncDecStmt(const StmtAST *st) {
    if (!st->incDecExpr)
      return;
    SymRecord *sym = findSym(st->incDecExpr->name);
    if (!sym)
      return;
    if (sym->kind == LintSymKind::Integer)
      applyIntegerIncDec(*sym, st->incDecExpr->incDecOp);
    else
      sym->isSyncWritten = true;
  }

  void walkReturnStmt(const StmtAST *st) {
    std::set<std::string> rDeps;
    LintExprType rTy =
        analyzeExpr(st->rhs.get(), /*asValueUsed=*/true, &rDeps);
    if (currentFuncName_.empty())
      return;
    const SymRecord *fnSym = findSymConst(currentFuncName_);
    if (!fnSym || fnSym->returnName.empty())
      return;
    SymRecord *retSym = findSym(fnSym->returnName);
    if (!retSym)
      return;
    retSym->isDriven = true;
    addAstCombEdges(retSym->name, st->loc, rDeps);
    checkValueTransfer(st->rhs.get(), rTy, retSym->width);
  }

  void walkStmt(const StmtAST *st) {
    if (!st)
      return;
    switch (st->kind) {
    case StmtAST::Kind::Decl:
      processDeclItem(st->declItem);
      return;
    case StmtAST::Kind::Assign:
      walkAssignStmt(st);
      return;
    case StmtAST::Kind::If:
    case StmtAST::Kind::Alt:
    case StmtAST::Kind::Any:
      walkIfOrBranchStmt(st);
      return;
    case StmtAST::Kind::Block:
    case StmtAST::Kind::Seq:
      walkBlockOrSeqStmt(st);
      return;
    case StmtAST::Kind::EmptyStep:
    case StmtAST::Kind::LabelDef:
      return;
    case StmtAST::Kind::IncDec:
      walkIncDecStmt(st);
      return;
    case StmtAST::Kind::FuncBody:
      walkFuncBodyStmt(st);
      return;
    case StmtAST::Kind::Return:
      walkReturnStmt(st);
      return;
    case StmtAST::Kind::Call:
      if (st->callExpr) {
        (void)analyzeCallExpr(st->callExpr.get(), /*asValueUsed=*/false,
                              /*checkEffects=*/true, nullptr);
      }
      return;
    case StmtAST::Kind::While:
      walkGuardedBody(st->cond.get(), st->thenBranch.get());
      return;
    case StmtAST::Kind::For:
      walkForStmt(st);
      return;
    case StmtAST::Kind::Generate:
      walkGenerateStmt(st);
      return;
    case StmtAST::Kind::ProcBody:
    case StmtAST::Kind::StateBody:
      walkProcOrStateStmt(st);
      return;
    case StmtAST::Kind::Goto:
    case StmtAST::Kind::Finish:
      walkGotoOrFinishStmt(st);
      return;
    case StmtAST::Kind::SimInit:
    case StmtAST::Kind::SimDelay:
    case StmtAST::Kind::SimTask:
    case StmtAST::Kind::ReadMem:
      walkSimStmt(st);
      return;
    default:
      return;
    }
  }

  bool isCoreOutputDriven(const std::string &outName) const {
    if (!coreMod_)
      return false;
    std::string shadowName = "__out_" + outName;
    for (const auto &cw : coreMod_->wires) {
      if (cw.name == shadowName)
        return !cw.drives.empty();
    }
    for (const auto &co : coreMod_->outputs) {
      if (co.name == outName)
        return !co.drives.empty();
    }
    return false;
  }

  void emitUnusedAndUndrivenWarnings() {
    for (const auto &sym : syms_) {
      switch (sym.kind) {
      case LintSymKind::Wire:
        if (!sym.isRead) {
          emitLintWarning(env_, "W5001", sym.declLoc,
                          "unused wire '" + sym.name + "'");
        } else if (!sym.isDriven) {
          emitLintWarning(env_, "W5002", sym.declLoc,
                          "undriven wire '" + sym.name + "'");
        }
        break;
      case LintSymKind::Reg:
        if (!sym.isRead) {
          emitLintWarning(env_, "W5001", sym.declLoc,
                          "unused reg '" + sym.name + "'");
        } else if (!sym.isSyncWritten) {
          emitLintWarning(env_, "W5002", sym.declLoc,
                          "register '" + sym.name +
                              "' is never written via ':='");
        }
        break;
      case LintSymKind::Mem:
        if (!sym.isRead) {
          emitLintWarning(env_, "W5001", sym.declLoc,
                          "unused mem '" + sym.name + "'");
        }
        break;
      case LintSymKind::FuncSelf:
        if (!sym.isRead) {
          emitLintWarning(env_, "W5001", sym.declLoc,
                          "unused func_self '" + sym.name + "'");
        }
        break;
      case LintSymKind::ProcName:
        if (!sym.isRead) {
          emitLintWarning(env_, "W5001", sym.declLoc,
                          "unused proc_name '" + sym.name + "'");
        }
        break;
      case LintSymKind::Output:
        if (!sym.isDriven && !isCoreOutputDriven(sym.name)) {
          emitLintWarning(env_, "W5002", sym.declLoc,
                          "undriven output '" + sym.name + "'");
        }
        break;
      default:
        break;
      }
    }
  }

  bool mergeCalleeFsmEffects(const std::string &caller,
                             const std::string &callee) {
    bool updated = false;
    auto gIt = funcTransitiveGotos_.find(callee);
    if (gIt != funcTransitiveGotos_.end()) {
      auto &callerGotos = funcTransitiveGotos_[caller];
      for (size_t stIdx : gIt->second) {
        if (callerGotos.insert(stIdx).second)
          updated = true;
      }
    }
    if (funcHasExitTask_.count(callee) > 0 &&
        funcHasExitTask_.insert(caller).second) {
      updated = true;
    }
    return updated;
  }

  void propagateTransitiveFuncFsmEffects() {
    bool changed = true;
    while (changed) {
      changed = false;
      for (const auto &[caller, callees] : funcCalleeEdges_) {
        for (const auto &callee : callees) {
          if (mergeCalleeFsmEffects(caller, callee))
            changed = true;
        }
      }
    }
  }

  bool isEntireFsmUnused(const FsmRegionRecord &fsm) const {
    if (fsm.hasFirstState || !fsm.allIncomingTargets.empty())
      return false;
    return std::none_of(fsm.states.begin(), fsm.states.end(),
                        [&](const FsmStateEntry &st) {
                          return st.hasBody || syms_[st.symIdx].isRead;
                        });
  }

  void applyFuncSetFsmEffects(const std::set<std::string> &funcs,
                              std::set<size_t> &transOut, bool &exitOut) const {
    for (const auto &fn : funcs) {
      if (funcHasExitTask_.count(fn) > 0)
        exitOut = true;
      auto git = funcTransitiveGotos_.find(fn);
      if (git != funcTransitiveGotos_.end())
        transOut.insert(git->second.begin(), git->second.end());
    }
  }

  void buildFsmOutTransitions(const FsmRegionRecord &fsm,
                              std::vector<std::set<size_t>> &outTrans,
                              std::vector<bool> &canExit) const {
    std::set<size_t> baseTrans = fsm.commonTransitions;
    bool baseExit = fsm.commonHasExit;
    applyFuncSetFsmEffects(fsm.commonCalledFuncs, baseTrans, baseExit);

    const size_t n = fsm.states.size();
    outTrans.assign(n, baseTrans);
    canExit.assign(n, baseExit);

    for (size_t i = 0; i < n; ++i) {
      if (fsm.states[i].hasDirectExit)
        canExit[i] = true;
      auto tit = fsm.stateTransitions.find(i);
      if (tit != fsm.stateTransitions.end())
        outTrans[i].insert(tit->second.begin(), tit->second.end());
      auto fit = fsm.stateCalledFuncs.find(i);
      if (fit != fsm.stateCalledFuncs.end()) {
        bool stateExit = canExit[i];
        applyFuncSetFsmEffects(fit->second, outTrans[i], stateExit);
        canExit[i] = stateExit;
      }
    }
  }

  static std::vector<bool>
  computeFsmReachability(size_t n, size_t entryIdx,
                         const std::vector<std::set<size_t>> &outTrans) {
    std::vector<bool> reachable(n, false);
    std::deque<size_t> q;
    reachable[entryIdx] = true;
    q.push_back(entryIdx);
    while (!q.empty()) {
      size_t u = q.front();
      q.pop_front();
      for (size_t v : outTrans[u]) {
        if (v < n && !reachable[v]) {
          reachable[v] = true;
          q.push_back(v);
        }
      }
    }
    return reachable;
  }

  void analyzeOneFsmRegion(const FsmRegionRecord &fsm) {
    if (fsm.states.empty())
      return;
    if (isEntireFsmUnused(fsm)) {
      for (const auto &st : fsm.states) {
        emitLintWarning(env_, "W5001", st.declLoc,
                        "unused state_name '" + st.name + "'");
      }
      return;
    }

    size_t entryIdx = 0;
    if (fsm.hasFirstState) {
      auto fit = fsm.stateIdxByName.find(fsm.firstStateName);
      if (fit != fsm.stateIdxByName.end())
        entryIdx = fit->second;
    }

    std::vector<std::set<size_t>> outTrans;
    std::vector<bool> canExit;
    buildFsmOutTransitions(fsm, outTrans, canExit);

    const size_t n = fsm.states.size();
    std::vector<bool> flaggedUnused(n, false);
    for (size_t i = 0; i < n; ++i) {
      const auto &st = fsm.states[i];
      if (i != entryIdx && !st.hasBody &&
          fsm.allIncomingTargets.count(i) == 0 && !syms_[st.symIdx].isRead) {
        emitLintWarning(env_, "W5001", st.declLoc,
                        "unused state_name '" + st.name + "'");
        flaggedUnused[i] = true;
      }
    }

    std::vector<bool> reachable = computeFsmReachability(n, entryIdx, outTrans);
    for (size_t i = 0; i < n; ++i) {
      if (flaggedUnused[i])
        continue;
      const auto &st = fsm.states[i];
      if (!reachable[i]) {
        emitLintWarning(env_, "W5004", st.declLoc,
                        "unreachable FSM state '" + st.name +
                            "' from initial state '" +
                            fsm.states[entryIdx].name + "'");
        continue;
      }
      bool leavesState =
          canExit[i] ||
          std::any_of(outTrans[i].begin(), outTrans[i].end(),
                      [i](size_t dst) { return dst != i; });
      if (!leavesState) {
        emitLintWarning(env_, "W5004", st.declLoc,
                        "inescapable deadlock FSM state '" + st.name +
                            "' has no outgoing transition to another state");
      }
    }
  }

  void emitFsmWarnings() {
    propagateTransitiveFuncFsmEffects();
    for (const auto &fsm : fsms_)
      analyzeOneFsmRegion(fsm);
  }

  static void addCoreGuardedEdges(CombGraph &g, const std::string &targetName,
                                  const SourceLoc &loc,
                                  const std::vector<CoreGuardedValue> &drives) {
    size_t uid = g.ensureNode(targetName, loc);
    std::set<std::string> deps;
    for (const auto &drv : drives) {
      collectCoreExprWires(drv.guard.get(), deps);
      collectCoreExprWires(drv.value.get(), deps);
    }
    for (const auto &d : deps)
      g.addEdge(uid, g.ensureNode(d, loc));
  }

  void addCoreExternCombEdges(CombGraph &g,
                              const CoreExternInstance &ext) const {
    if (!isCombinationalCoreExtern(ext, coreMod_->config.clockName))
      return;
    std::vector<size_t> inPortIds;
    for (const auto &[portName, drives] : ext.inputDrives) {
      std::string inName = ext.instName + "__" + portName;
      addCoreGuardedEdges(g, inName, ext.loc, drives);
      inPortIds.push_back(g.ensureNode(inName, ext.loc));
    }
    for (const auto &[outPort, outWire] : ext.outputWires) {
      (void)outPort;
      size_t outId = g.ensureNode(outWire, ext.loc);
      for (size_t inId : inPortIds)
        g.addEdge(outId, inId);
    }
  }

  CombGraph buildCoreCombGraph() const {
    CombGraph g;
    if (!coreMod_)
      return g;
    for (const auto &cw : coreMod_->wires)
      addCoreGuardedEdges(g, cw.name, cw.loc, cw.drives);
    for (const auto &co : coreMod_->outputs)
      addCoreGuardedEdges(g, co.name, co.loc, co.drives);
    for (const auto &ext : coreMod_->externalInstances)
      addCoreExternCombEdges(g, ext);
    return g;
  }

  void reportGraphCycles(const CombGraph &g,
                         std::set<std::string> &reportedKeys) {
    auto sccs = findCombCycles(g);
    for (const auto &comp : sccs) {
      std::vector<std::string> names;
      SourceLoc bestLoc = makeIdentSpanLoc(mod_.loc, mod_.name);
      bool foundLoc = false;
      for (size_t idx : comp) {
        const std::string &raw = g.nodes[idx];
        if (isInternalSynthCtrlWire(raw))
          continue;
        std::string disp = cleanDisplayNodeName(raw);
        if (std::find(names.begin(), names.end(), disp) == names.end())
          names.push_back(disp);
        if (!foundLoc && !g.nodeLoc[idx].file.empty()) {
          bestLoc = g.nodeLoc[idx];
          foundLoc = true;
        }
      }
      if (names.empty())
        names.push_back(cleanDisplayNodeName(g.nodes[comp.front()]));
      std::sort(names.begin(), names.end());

      std::string key;
      for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0)
          key += " -> ";
        key += names[i];
      }
      if (!reportedKeys.insert(key).second)
        continue;

      SourceLoc spanLoc =
          (bestLoc.endLine > 0 && bestLoc.endColumn > 0)
              ? bestLoc
              : makeIdentSpanLoc(bestLoc, names.front());
      emitLintWarning(env_, "W5005", spanLoc,
                      "intra-module combinational logic cycle in '" +
                          mod_.name + "' involving: " + key);
    }
  }

  void emitCombCycleWarnings() {
    if (env_.filesWithE4030.count(mod_.loc.file) > 0)
      return;
    std::set<std::string> reportedKeys;
    if (coreMod_) {
      CombGraph coreG = buildCoreCombGraph();
      reportGraphCycles(coreG, reportedKeys);
      return;
    }
    reportGraphCycles(astCombGraph_, reportedKeys);
  }
};

void populateSingleStructInfo(const StructDefAST &sd, UnitLintEnv &env) {
  if (sd.name == "<invalid>" || env.structs.count(sd.name) > 0)
    return;
  StructTypeInfo info;
  unsigned sumW = 0;
  for (const auto &m : sd.members) {
    if (m.name == "<invalid>")
      continue;
    unsigned mw = 1U;
    if (m.widthExpr) {
      if (auto ev = tryEvalConstInt(m.widthExpr.get(), env.topParamInts)) {
        if (*ev >= 1 && *ev <= 65535)
          mw = static_cast<unsigned>(*ev);
      }
    }
    info.memberWidths[m.name] = mw;
    sumW += mw;
  }
  info.totalWidth = std::max(1U, sumW);
  env.structs[sd.name] = std::move(info);
}

void populateUnitLintEnv(UnitLintEnv &env) {
  for (const auto &d : env.diag.diags) {
    if (d.code == "E4030" && !d.loc.file.empty())
      env.filesWithE4030.insert(d.loc.file);
  }

  for (const auto &pr : env.ast.topParams) {
    if (!pr.isString && pr.hasDefault && pr.defaultIntExpr) {
      if (auto ev = tryEvalConstInt(pr.defaultIntExpr.get(), env.topParamInts))
        env.topParamInts[pr.name] = storedInt32Value(*ev);
    }
  }

  for (const auto &sd : env.ast.structs)
    populateSingleStructInfo(sd, env);

  for (const auto &decl : env.ast.declares) {
    if (decl.name != "<invalid>" && env.declares.count(decl.name) == 0)
      env.declares[decl.name] = &decl;
  }
  for (const auto &mod : env.ast.modules) {
    if (mod.name != "<invalid>")
      env.definedModules.insert(mod.name);
  }
  for (const auto &cm : env.core.modules)
    env.coreModules[cm.name] = &cm;
}

} // namespace

void runLintChecks(const SourceUnitAST &rawAst, const SemanticIndex &index,
                   const CoreProgram &core, DiagnosticEngine &diag,
                   const LintOptions &options) {
  SourceUnitAST loweredStorage;
  const SourceUnitAST *astPtr = &rawAst;
  bool isLoweredAst = false;
  if (rawAst.edition == LanguageEdition::V1_1) {
    CompileConfig scratchCfg;
    scratchCfg.edition = LanguageEdition::V1_1;
    DiagnosticEngine scratchDiag;
    std::vector<std::string> scratchReqs;
    loweredStorage =
        lowerFrontendSourceUnit(rawAst, scratchCfg, scratchDiag, scratchReqs);
    if (!scratchDiag.hasError) {
      astPtr = &loweredStorage;
      isLoweredAst = true;
    }
  }
  const SourceUnitAST &ast = *astPtr;
  UnitLintEnv env{
      ast, index, core, options, diag, {}, {}, {}, {}, {}, {}, {}, isLoweredAst};
  populateUnitLintEnv(env);

  std::unordered_set<std::string> seenModules;
  for (const auto &mod : ast.modules) {
    if (mod.name == "<invalid>" || !seenModules.insert(mod.name).second)
      continue;
    auto dit = env.declares.find(mod.name);
    if (dit == env.declares.end())
      continue;
    const CoreModule *cm = nullptr;
    auto cit = env.coreModules.find(mod.name);
    if (cit != env.coreModules.end())
      cm = cit->second;
    ModuleLintAnalyzer analyzer(env, *dit->second, mod, cm);
    analyzer.run();
  }
}

FrontendAnalysisResult
lintSourceBuffer(const std::string &filename, const std::string &source,
                 const FrontendAnalysisOptions &feOptions,
                 const LintOptions &lintOptions) {
  return lintSourceBuffers({{filename, source}}, feOptions, lintOptions);
}

FrontendAnalysisResult lintSourceBuffers(
    const std::vector<std::pair<std::string, std::string>> &sources,
    const FrontendAnalysisOptions &feOptions, const LintOptions &lintOptions) {
  FrontendAnalysisResult res = analyzeSourceBuffers(sources, feOptions);
  if (!res.diag.hasError)
    runLintChecks(res.ast, res.index, res.core, res.diag, lintOptions);
  return res;
}

} // namespace nsx::lint
