// SPDX-License-Identifier: Apache-2.0
#include "nsx/Diagram/Diagram.h"

#include "DiagramInternal.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::diagram {

using namespace nsx::fe;

bool parseDiagramKind(std::string_view text, DiagramKind &out) {
  if (text == "block") {
    out = DiagramKind::Block;
    return true;
  }
  if (text == "fsm") {
    out = DiagramKind::Fsm;
    return true;
  }
  if (text == "flow") {
    out = DiagramKind::Flow;
    return true;
  }
  return false;
}

const char *diagramKindToString(DiagramKind kind) {
  switch (kind) {
  case DiagramKind::Block:
    return "block";
  case DiagramKind::Fsm:
    return "fsm";
  case DiagramKind::Flow:
    return "flow";
  }
  return "block";
}

bool parseDiagramFormat(std::string_view text, DiagramFormat &out) {
  if (text == "json") {
    out = DiagramFormat::Json;
    return true;
  }
  if (text == "svg") {
    out = DiagramFormat::Svg;
    return true;
  }
  if (text == "mermaid") {
    out = DiagramFormat::Mermaid;
    return true;
  }
  return false;
}

const char *diagramFormatToString(DiagramFormat format) {
  switch (format) {
  case DiagramFormat::Json:
    return "json";
  case DiagramFormat::Svg:
    return "svg";
  case DiagramFormat::Mermaid:
    return "mermaid";
  }
  return "json";
}

namespace {

std::string asciiLowerExt(std::string_view path) {
  size_t slash = path.find_last_of("/\\");
  std::string_view base =
      (slash == std::string_view::npos) ? path : path.substr(slash + 1U);
  size_t dot = base.rfind('.');
  if (dot == std::string_view::npos || dot == 0U)
    return {};
  std::string ext;
  ext.reserve(base.size() - dot);
  for (unsigned char ch : base.substr(dot))
    ext.push_back(static_cast<char>(std::tolower(ch)));
  return ext;
}

SourceLoc ensureLoc(const SourceLoc &primary, const SourceLoc &fallback) {
  if (!primary.file.empty() && primary.line > 0)
    return primary;
  if (!fallback.file.empty() && fallback.line > 0)
    return fallback;
  return SourceLoc{"<module>", 1, 1};
}

SourceLoc moduleBestLoc(const StructuredModule &mod) {
  if (!mod.loc.file.empty() && mod.loc.line > 0)
    return mod.loc;
  return ensureLoc(mod.declareLoc, SourceLoc{"<module>", 1, 1});
}

bool guardNeedsParensForAnd(std::string_view g) {
  int depth = 0;
  for (size_t i = 0; i < g.size(); ++i) {
    char c = g[i];
    if (c == '(' || c == '[' || c == '{') {
      ++depth;
    } else if (c == ')' || c == ']' || c == '}') {
      depth = std::max(0, depth - 1);
    } else if (depth == 0) {
      if (c == '?')
        return true;
      if (c == '|' && i + 1U < g.size() && g[i + 1U] == '|')
        return true;
    }
  }
  return false;
}

std::string joinGuards(const std::vector<std::string> &guards) {
  size_t count = 0;
  for (const auto &g : guards) {
    if (!g.empty())
      ++count;
  }
  std::string out;
  for (const auto &g : guards) {
    if (g.empty())
      continue;
    if (!out.empty())
      out += " && ";
    if (count > 1U && guardNeedsParensForAnd(g))
      out += "(" + g + ")";
    else
      out += g;
  }
  return out;
}

std::string negateGuard(const std::string &cond) {
  if (cond.empty())
    return "!cond";
  return "!(" + cond + ")";
}

std::unordered_map<std::string, const StructuredFuncDef *>
collectFuncSelfDefs(const StructuredModule &mod) {
  std::unordered_map<std::string, const StructuredFuncDef *> out;
  for (const auto &fd : mod.funcDefs) {
    if (fd.kind == StructuredFuncDef::Kind::FuncSelf)
      out[fd.name] = &fd;
  }
  return out;
}

struct HelperExpansionTracker {
  using MemoKey = std::tuple<std::string, std::string, std::string>;
  std::unordered_set<std::string> active;
  std::set<MemoKey> completed;
  size_t cycleCount = 0;

  bool begin(const MemoKey &key, const std::string &helperName,
             size_t &savedCyclesOut) {
    if (!active.insert(helperName).second) {
      ++cycleCount;
      return false;
    }
    if (completed.count(key) > 0U) {
      active.erase(helperName);
      return false;
    }
    savedCyclesOut = cycleCount;
    return true;
  }

  void end(MemoKey key, const std::string &helperName, size_t savedCycles) {
    active.erase(helperName);
    if (cycleCount == savedCycles)
      completed.insert(std::move(key));
  }
};

struct BinaryOpMeta {
  BinaryOpKind op;
  const char *symbol;
  int prec;
};

constexpr std::array<BinaryOpMeta, 21> kBinaryOps = {{
    {BinaryOpKind::LogOr, "||", 2},  {BinaryOpKind::LogAnd, "&&", 3},
    {BinaryOpKind::BitOr, "|", 4},   {BinaryOpKind::BitXor, "^", 5},
    {BinaryOpKind::BitAnd, "&", 6},  {BinaryOpKind::Eq, "==", 7},
    {BinaryOpKind::Ne, "!=", 7},     {BinaryOpKind::Lt, "<", 8},
    {BinaryOpKind::Le, "<=", 8},     {BinaryOpKind::Gt, ">", 8},
    {BinaryOpKind::Ge, ">=", 8},     {BinaryOpKind::Shl, "<<", 9},
    {BinaryOpKind::Shr, ">>", 9},    {BinaryOpKind::Add, "+", 10},
    {BinaryOpKind::Sub, "-", 10},    {BinaryOpKind::Mul, "*", 11},
    {BinaryOpKind::Div, "/", 11},    {BinaryOpKind::Mod, "%", 11},
}};

BinaryOpMeta lookupBinaryMeta(BinaryOpKind op) {
  for (const auto &entry : kBinaryOps) {
    if (entry.op == op && entry.symbol != nullptr)
      return entry;
  }
  return {op, "+", 10};
}

const char *lookupUnarySym(UnaryOpKind op) {
  struct UnaryEntry {
    UnaryOpKind kind;
    const char *sym;
  };
  static constexpr std::array<UnaryEntry, 10> kTable = {{
      {UnaryOpKind::Plus, "+"},     {UnaryOpKind::Not, "!"},
      {UnaryOpKind::BitNot, "~"},   {UnaryOpKind::RedAnd, "&"},
      {UnaryOpKind::RedXor, "^"},   {UnaryOpKind::RedOr, "|"},
      {UnaryOpKind::RedNand, "~&"}, {UnaryOpKind::RedXnor, "~^"},
      {UnaryOpKind::RedNor, "~|"},  {UnaryOpKind::Negate, "-"},
  }};
  for (const auto &item : kTable) {
    if (item.kind == op)
      return item.sym;
  }
  return "!";
}

std::string formatExprImpl(const StructuredExpr *e, int parentPrec);

std::string formatConstNode(const StructuredExpr &e) {
  if (e.isUnsized)
    return e.rawText.empty() ? std::to_string(e.intVal) : e.rawText;
  if (e.radix == 16) {
    const std::string &digits = e.rawText.empty() ? e.hexVal : e.rawText;
    return std::to_string(e.width) + "'h" + (digits.empty() ? "0" : digits);
  }
  if (e.radix == 2 && !e.rawText.empty())
    return std::to_string(e.width) + "'b" + e.rawText;
  if (e.radix == 8 && !e.rawText.empty())
    return std::to_string(e.width) + "'o" + e.rawText;
  if (!e.rawText.empty())
    return std::to_string(e.width) + "'d" + e.rawText;
  return std::to_string(e.intVal);
}

std::string formatCallNode(const StructuredExpr &e) {
  std::string head = e.instanceName.empty()
                         ? e.name
                         : (e.instanceName + "." + e.name);
  head.push_back('(');
  if (!e.callArgs.empty()) {
    for (size_t i = 0; i < e.callArgs.size(); ++i) {
      if (i > 0U)
        head += ", ";
      head += formatExprImpl(e.callArgs[i].expr.get(), 0);
    }
  } else {
    for (size_t i = 0; i < e.args.size(); ++i) {
      if (i > 0U)
        head += ", ";
      head += formatExprImpl(e.args[i].get(), 0);
    }
  }
  head.push_back(')');
  return head;
}

std::string formatPrimaryBaseExpr(const StructuredExpr &e) {
  return e.args.empty() ? e.name : formatExprImpl(e.args[0].get(), 14);
}

std::string formatAccessNode(const StructuredExpr &e) {
  if (e.kind == StructuredExpr::Kind::StructMember)
    return formatPrimaryBaseExpr(e) + "." + e.memberName;
  if (e.kind == StructuredExpr::Kind::SubmodulePortRef)
    return e.instanceName + "." + e.memberName;
  if (e.kind == StructuredExpr::Kind::Slice) {
    return formatPrimaryBaseExpr(e) + "[" + std::to_string(e.leftIdx) + ":" +
           std::to_string(e.rightIdx) + "]";
  }
  bool isMem = (e.kind == StructuredExpr::Kind::MemRead);
  std::string base = isMem ? e.name : formatPrimaryBaseExpr(e);
  size_t idxPos = isMem ? 0U : 1U;
  std::string idx = (idxPos < e.args.size())
                        ? formatExprImpl(e.args[idxPos].get(), 0)
                        : std::to_string(e.constIndex);
  return base + "[" + idx + "]";
}

std::string formatCastOrGroupNode(const StructuredExpr &e) {
  if (e.kind == StructuredExpr::Kind::WidthCast) {
    std::string inner =
        e.args.empty() ? "0" : formatExprImpl(e.args[0].get(), 0);
    return std::to_string(e.width) + (e.isSigned ? "s#(" : "#(") + inner + ")";
  }
  if (e.kind == StructuredExpr::Kind::Replicate) {
    std::string inner =
        e.args.empty() ? "0" : formatExprImpl(e.args[0].get(), 0);
    return std::to_string(e.replicateCount) + "{" + inner + "}";
  }
  std::string out = "{";
  for (size_t i = 0; i < e.args.size(); ++i) {
    if (i > 0U)
      out += ", ";
    out += formatExprImpl(e.args[i].get(), 0);
  }
  out.push_back('}');
  return out;
}

std::string formatAccessOrGroupNode(const StructuredExpr &e) {
  if (e.kind == StructuredExpr::Kind::StructMember ||
      e.kind == StructuredExpr::Kind::SubmodulePortRef ||
      e.kind == StructuredExpr::Kind::MemRead ||
      e.kind == StructuredExpr::Kind::BitSelect ||
      e.kind == StructuredExpr::Kind::Slice) {
    return formatAccessNode(e);
  }
  return formatCastOrGroupNode(e);
}

std::string formatIncDecNode(const StructuredExpr &e) {
  switch (e.incDecOp) {
  case IncDecKind::PreInc:
    return "++" + e.name;
  case IncDecKind::PostInc:
    return e.name + "++";
  case IncDecKind::PreDec:
    return "--" + e.name;
  case IncDecKind::PostDec:
    return e.name + "--";
  }
  return e.name;
}

std::string formatExprImpl(const StructuredExpr *e, int parentPrec) {
  if (e == nullptr)
    return "";
  switch (e->kind) {
  case StructuredExpr::Kind::Const:
    return formatConstNode(*e);
  case StructuredExpr::Kind::SignalRef:
  case StructuredExpr::Kind::ParamRef:
    if (e->arrayIndex >= 0)
      return e->name + "[" + std::to_string(e->arrayIndex) + "]";
    return e->name;
  case StructuredExpr::Kind::Call:
    return formatCallNode(*e);
  case StructuredExpr::Kind::Unary: {
    std::string body = std::string(lookupUnarySym(e->unaryOp)) +
                       (e->args.empty() ? "" : formatExprImpl(e->args[0].get(), 13));
    return (parentPrec > 13) ? ("(" + body + ")") : body;
  }
  case StructuredExpr::Kind::Binary: {
    BinaryOpMeta meta = lookupBinaryMeta(e->binaryOp);
    std::string lhs = e->args.empty() ? "" : formatExprImpl(e->args[0].get(), meta.prec);
    std::string rhs = (e->args.size() > 1U)
                          ? formatExprImpl(e->args[1].get(), meta.prec + 1)
                          : "";
    std::string joined = lhs + " " + meta.symbol + " " + rhs;
    return (meta.prec < parentPrec) ? ("(" + joined + ")") : joined;
  }
  case StructuredExpr::Kind::Ternary: {
    std::string c = e->args.empty() ? "" : formatExprImpl(e->args[0].get(), 1);
    std::string t = (e->args.size() > 1U) ? formatExprImpl(e->args[1].get(), 1) : "";
    std::string f = (e->args.size() > 2U) ? formatExprImpl(e->args[2].get(), 1) : "";
    std::string body = c + " ? " + t + " : " + f;
    return (parentPrec > 1) ? ("(" + body + ")") : body;
  }
  case StructuredExpr::Kind::IncDec:
    return formatIncDecNode(*e);
  default:
    return formatAccessOrGroupNode(*e);
  }
}

// ============================================================================
// Block Diagram Builder (`--kind block`)
// ============================================================================

struct EndpointRef {
  std::string nodeId;
  std::string portId;
  unsigned bitWidth = 1;
  SourceLoc loc;
};

struct SignalDriverLink {
  bool isDirectEndpoint = false;
  EndpointRef endpoint;
  std::string upstreamSignal;
  unsigned width = 1;
  SourceLoc loc;
};

class BlockDiagramBuilder {
public:
  explicit BlockDiagramBuilder(const StructuredModule &mod)
      : mod_(mod), modLoc_(moduleBestLoc(mod)) {
    graph_.kind = DiagramKind::Block;
    graph_.moduleName = mod.specializedName.empty() ? mod.baseModuleName
                                                    : mod.specializedName;
    graph_.baseModuleName = mod.baseModuleName;
    graph_.loc = modLoc_;
  }

  DiagramGraph build() {
    createLeftBoundaryNodes();
    createInstanceNodes();
    createRightBoundaryNodes();
    indexFuncMetadata();
    collectSignalDriversAllRegions();
    emitConnectionsAllRegions();
    detail::computeDiagramLayout(graph_);
    return std::move(graph_);
  }

private:
  const StructuredModule &mod_;
  SourceLoc modLoc_;
  DiagramGraph graph_;

  std::unordered_map<std::string, EndpointRef> boundDataIn_;
  std::unordered_map<std::string, EndpointRef> boundDataOut_;
  std::unordered_map<std::string, EndpointRef> boundCtrlIn_;
  std::unordered_map<std::string, EndpointRef> boundCtrlOut_;
  std::unordered_map<std::string, std::unordered_map<std::string, EndpointRef>>
      instDataIn_;
  std::unordered_map<std::string, std::unordered_map<std::string, EndpointRef>>
      instDataOut_;
  std::unordered_map<std::string, std::unordered_map<std::string, EndpointRef>>
      instCtrlIn_;
  std::unordered_map<std::string, std::unordered_map<std::string, EndpointRef>>
      instCtrlOut_;

  std::unordered_map<std::string, unsigned> traceableSigWidths_;
  std::unordered_map<std::string, std::vector<SignalDriverLink>> sigDrivers_;
  std::unordered_map<std::string, const StructuredFuncDef *> funcSelfDefs_;
  std::set<std::tuple<std::string, std::string, std::string>> seenEdgeKeys_;

  bool hasModuleCtrlNode_ = false;
  EndpointRef moduleCtrlRef_;
  size_t moduleCtrlInsertPos_ = 0;

  static bool isControlRolePort(const StructuredPort &p) {
    return p.role == "func_in" || p.role == "func_out";
  }

  void addBoundaryDataNode(const StructuredPort &p, bool isLeft) {
    DiagramNode node;
    node.id = "port_" + detail::sanitizeDiagramId(p.name);
    node.label = p.name + detail::formatPortWidthSuffix(p.width);
    if (p.dir == StructuredPort::Dir::Inout)
      node.kind = "boundary_inout";
    else
      node.kind = isLeft ? "boundary_input" : "boundary_output";
    node.loc = ensureLoc(p.loc, modLoc_);
    node.properties.push_back({"port_name", p.name});
    node.properties.push_back({"port_kind", "data"});

    DiagramPort dp;
    dp.id = node.id + (isLeft ? ".out" : ".in");
    dp.name = p.name;
    dp.label = node.label;
    dp.portKind = "data";
    if (p.dir == StructuredPort::Dir::Inout)
      dp.direction = "inout";
    else
      dp.direction = isLeft ? "output" : "input";
    dp.side = isLeft ? "EAST" : "WEST";
    dp.bitWidth = p.width;
    dp.isSigned = p.isSigned;
    dp.loc = node.loc;

    EndpointRef ref{node.id, dp.id, p.width, node.loc};
    if (isLeft)
      boundDataIn_[p.name] = ref;
    if (!isLeft || p.dir == StructuredPort::Dir::Inout)
      boundDataOut_[p.name] = ref;

    node.ports.push_back(std::move(dp));
    graph_.nodes.push_back(std::move(node));
  }

  void addBoundaryControlNode(const StructuredControlPort &cp, bool isFuncIn) {
    DiagramNode node;
    node.id = (isFuncIn ? "ctrl_in_" : "ctrl_out_") +
              detail::sanitizeDiagramId(cp.name);
    node.label = (isFuncIn ? "func_in " : "func_out ") + cp.name;
    node.kind = isFuncIn ? "boundary_control_in" : "boundary_control_out";
    node.loc = ensureLoc(cp.loc, modLoc_);
    node.properties.push_back({"port_name", cp.name});
    node.properties.push_back({"port_kind", "control"});
    node.properties.push_back(
        {"control_kind", isFuncIn ? "func_in" : "func_out"});

    DiagramPort dp;
    dp.id = node.id + (isFuncIn ? ".out" : ".in");
    dp.name = cp.name;
    dp.label = cp.name;
    dp.portKind = "control";
    dp.controlKind = isFuncIn ? "func_in" : "func_out";
    dp.direction = isFuncIn ? "output" : "input";
    dp.side = isFuncIn ? "EAST" : "WEST";
    dp.bitWidth = cp.returnWidth;
    dp.loc = node.loc;

    EndpointRef ref{node.id, dp.id, cp.returnWidth, node.loc};
    if (isFuncIn)
      boundCtrlIn_[cp.name] = ref;
    else
      boundCtrlOut_[cp.name] = ref;

    node.ports.push_back(std::move(dp));
    graph_.nodes.push_back(std::move(node));
  }

  void createLeftBoundaryNodes() {
    for (const auto &p : mod_.ports) {
      if (!p.isImplicit && !isControlRolePort(p) &&
          p.dir != StructuredPort::Dir::Output) {
        addBoundaryDataNode(p, /*isLeft=*/true);
      }
    }
    for (const auto &cp : mod_.controlPorts) {
      if (cp.kind == StructuredControlPort::Kind::FuncIn)
        addBoundaryControlNode(cp, /*isFuncIn=*/true);
    }
  }

  void createRightBoundaryNodes() {
    for (const auto &p : mod_.ports) {
      if (!p.isImplicit && !isControlRolePort(p) &&
          p.dir == StructuredPort::Dir::Output) {
        addBoundaryDataNode(p, /*isLeft=*/false);
      }
    }
    for (const auto &cp : mod_.controlPorts) {
      if (cp.kind == StructuredControlPort::Kind::FuncOut)
        addBoundaryControlNode(cp, /*isFuncIn=*/false);
    }
  }

  void populateInstanceControlPort(const StructuredInstance &inst,
                                   const StructuredInstancePort &ip,
                                   const std::string &nodeId, DiagramPort &dp) {
    bool isFout =
        (ip.role == "func_out" || ip.dir == StructuredPort::Dir::Output);
    dp.portKind = "control";
    dp.controlKind = isFout ? "func_out" : "func_in";
    dp.label = dp.controlKind + " " + ip.name;
    dp.direction = isFout ? "output" : "input";
    dp.side = isFout ? "EAST" : "WEST";
    EndpointRef ref{nodeId, dp.id, ip.width, dp.loc};
    if (isFout)
      instCtrlOut_[inst.instanceName][ip.name] = ref;
    else
      instCtrlIn_[inst.instanceName][ip.name] = ref;
  }

  void populateInstanceDataPort(const StructuredInstance &inst,
                                const StructuredInstancePort &ip,
                                const std::string &nodeId, DiagramPort &dp) {
    bool isOut = (ip.dir == StructuredPort::Dir::Output);
    dp.portKind = "data";
    dp.label = ip.name + detail::formatPortWidthSuffix(ip.width);
    if (ip.dir == StructuredPort::Dir::Inout)
      dp.direction = "inout";
    else
      dp.direction = isOut ? "output" : "input";
    dp.side = isOut ? "EAST" : "WEST";
    EndpointRef ref{nodeId, dp.id, ip.width, dp.loc};
    if (!isOut)
      instDataIn_[inst.instanceName][ip.name] = ref;
    if (isOut || ip.dir == StructuredPort::Dir::Inout)
      instDataOut_[inst.instanceName][ip.name] = ref;
  }

  void addInstancePort(const StructuredInstance &inst,
                       const StructuredInstancePort &ip, DiagramNode &node) {
    if (ip.isImplicit)
      return;
    DiagramPort dp;
    dp.id = node.id + ".port." + detail::sanitizeDiagramId(ip.name);
    dp.name = ip.name;
    dp.loc = ensureLoc(ip.loc, node.loc);
    dp.bitWidth = ip.width;
    dp.isSigned = ip.isSigned;
    if (ip.isControl)
      populateInstanceControlPort(inst, ip, node.id, dp);
    else
      populateInstanceDataPort(inst, ip, node.id, dp);
    node.ports.push_back(std::move(dp));
  }

  void createInstanceNodes() {
    for (const auto &inst : mod_.instances) {
      DiagramNode node;
      node.id = "inst_" + detail::sanitizeDiagramId(inst.instanceName);
      std::string modType = inst.targetModuleName.empty()
                                ? inst.declareName
                                : inst.targetModuleName;
      node.label = inst.instanceName + " : " + modType;
      node.kind = "instance";
      node.loc = ensureLoc(inst.loc, modLoc_);
      node.properties.push_back({"instance_name", inst.instanceName});
      node.properties.push_back({"declare_name", inst.declareName});
      node.properties.push_back({"target_module_name", modType});
      for (const auto &ip : inst.ports)
        addInstancePort(inst, ip, node);
      graph_.nodes.push_back(std::move(node));
    }
    moduleCtrlInsertPos_ = graph_.nodes.size();
  }

  EndpointRef getOrCreateModuleCtrlEndpoint() {
    if (hasModuleCtrlNode_)
      return moduleCtrlRef_;
    DiagramNode node;
    node.id = "ctrl_module";
    node.label = graph_.moduleName + " control";
    node.kind = "control_logic";
    node.loc = modLoc_;
    node.properties.push_back({"role", "module_control"});

    DiagramPort outP;
    outP.id = "ctrl_module.ctrl";
    outP.name = "ctrl";
    outP.label = "ctrl";
    outP.portKind = "control";
    outP.controlKind = "func_in";
    outP.direction = "inout";
    outP.side = "EAST";
    outP.bitWidth = 0;
    outP.loc = modLoc_;
    node.ports.push_back(outP);

    moduleCtrlRef_ = EndpointRef{node.id, outP.id, 0, modLoc_};
    hasModuleCtrlNode_ = true;
    auto it = graph_.nodes.begin() +
              static_cast<std::ptrdiff_t>(moduleCtrlInsertPos_);
    graph_.nodes.insert(it, std::move(node));
    return moduleCtrlRef_;
  }

  void indexFuncMetadata() {
    for (const auto &sig : mod_.signals)
      traceableSigWidths_[sig.name] = sig.width;
    for (const auto &p : mod_.ports) {
      if (!p.isImplicit && !isControlRolePort(p) &&
          p.dir == StructuredPort::Dir::Output) {
        traceableSigWidths_[p.name] = p.width;
      }
    }
    funcSelfDefs_ = collectFuncSelfDefs(mod_);
  }

  void tryPushInstDataOutLink(const std::string &instName,
                              const std::string &portName,
                              const SourceLoc &exprLoc,
                              std::vector<SignalDriverLink> &out) const {
    auto iit = instDataOut_.find(instName);
    if (iit == instDataOut_.end())
      return;
    auto pit = iit->second.find(portName);
    if (pit == iit->second.end())
      return;
    SignalDriverLink link;
    link.isDirectEndpoint = true;
    link.endpoint = pit->second;
    link.width = pit->second.bitWidth;
    link.loc = ensureLoc(exprLoc, pit->second.loc);
    out.push_back(std::move(link));
  }

  void tryPushTraceableSignalLink(const std::string &sigName,
                                  const SourceLoc &exprLoc,
                                  std::vector<SignalDriverLink> &out) const {
    auto tit = traceableSigWidths_.find(sigName);
    if (tit == traceableSigWidths_.end())
      return;
    SignalDriverLink link;
    link.isDirectEndpoint = false;
    link.upstreamSignal = sigName;
    link.width = tit->second;
    link.loc = ensureLoc(exprLoc, modLoc_);
    out.push_back(std::move(link));
  }

  void tryPushBoundDataInOrSignalLink(const std::string &sigName,
                                      const SourceLoc &exprLoc,
                                      std::vector<SignalDriverLink> &out) const {
    auto bit = boundDataIn_.find(sigName);
    if (bit != boundDataIn_.end()) {
      SignalDriverLink link;
      link.isDirectEndpoint = true;
      link.endpoint = bit->second;
      link.width = bit->second.bitWidth;
      link.loc = ensureLoc(exprLoc, bit->second.loc);
      out.push_back(std::move(link));
      return;
    }
    tryPushTraceableSignalLink(sigName, exprLoc, out);
  }

  void collectExprEndpointRefs(const StructuredExpr *e,
                               std::vector<SignalDriverLink> &out) const {
    if (e == nullptr)
      return;
    if (e->kind == StructuredExpr::Kind::SignalRef) {
      tryPushBoundDataInOrSignalLink(e->name, e->loc, out);
      return;
    }
    if (e->kind == StructuredExpr::Kind::SubmodulePortRef &&
        !e->isControlPort) {
      tryPushInstDataOutLink(e->instanceName, e->memberName, e->loc, out);
      return;
    }
    if (e->kind == StructuredExpr::Kind::Call &&
        !e->returnSignalName.empty()) {
      if (e->callKind == StructuredExpr::CallKind::SubmoduleFuncIn)
        tryPushInstDataOutLink(e->instanceName, e->returnSignalName, e->loc,
                               out);
      else if (e->callKind == StructuredExpr::CallKind::FuncSelf ||
               e->callKind == StructuredExpr::CallKind::FuncOut)
        tryPushBoundDataInOrSignalLink(e->returnSignalName, e->loc, out);
    }
    for (const auto &ch : e->args)
      collectExprEndpointRefs(ch.get(), out);
    for (const auto &ca : e->callArgs)
      collectExprEndpointRefs(ca.expr.get(), out);
  }

  void recordAssignDriversForTarget(const StructuredAssignTarget &tgt,
                                    const StructuredExpr *rhs) {
    bool isTraceableTarget =
        (tgt.kind == StructuredAssignTarget::Kind::Signal ||
         tgt.kind == StructuredAssignTarget::Kind::StructMember ||
         tgt.kind == StructuredAssignTarget::Kind::WholeStruct ||
         tgt.kind == StructuredAssignTarget::Kind::MemWord ||
         tgt.kind == StructuredAssignTarget::Kind::VariableBitSelect ||
         tgt.kind == StructuredAssignTarget::Kind::VariableSlice) &&
        traceableSigWidths_.count(tgt.name) > 0U;
    if (!isTraceableTarget)
      return;
    collectExprEndpointRefs(rhs, sigDrivers_[tgt.name]);
  }

  void recordBoundCallArgDrivers(const std::vector<StructuredCallArg> &callArgs) {
    for (const auto &ca : callArgs) {
      if (traceableSigWidths_.count(ca.paramName) > 0U)
        collectExprEndpointRefs(ca.expr.get(), sigDrivers_[ca.paramName]);
    }
  }

  void recordExprCallDriversPass1(const StructuredExpr *e) {
    if (e == nullptr)
      return;
    if (e->kind == StructuredExpr::Kind::Call &&
        (e->callKind == StructuredExpr::CallKind::FuncOut ||
         e->callKind == StructuredExpr::CallKind::FuncSelf)) {
      recordBoundCallArgDrivers(e->callArgs);
    }
    for (const auto &ch : e->args)
      recordExprCallDriversPass1(ch.get());
    for (const auto &ca : e->callArgs)
      recordExprCallDriversPass1(ca.expr.get());
  }

  void walkStmtListPass1(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      bool inChildFuncOut) {
    for (const auto &s : stmts)
      walkStmtPass1(s.get(), inChildFuncOut);
  }

  void walkSeqStagesPass1(const std::vector<StructuredSeqStage> &stages,
                          bool inChildFuncOut) {
    for (const auto &stg : stages) {
      recordExprCallDriversPass1(stg.cond.get());
      walkStmtListPass1(stg.initStmts, inChildFuncOut);
      walkStmtListPass1(stg.updateStmts, inChildFuncOut);
      walkStmtListPass1(stg.body, inChildFuncOut);
      walkSeqStagesPass1(stg.subStages, inChildFuncOut);
    }
  }

  void handleAssignStmtPass1(const StructuredStmt &st) {
    recordExprCallDriversPass1(st.rhs.get());
    if (st.isUnpack) {
      for (const auto &ut : st.unpackTargets)
        recordAssignDriversForTarget(ut, st.rhs.get());
    } else {
      recordAssignDriversForTarget(st.target, st.rhs.get());
    }
  }

  void handleInvokeStmtPass1(const StructuredStmt &st) {
    for (const auto &ca : st.callArgs)
      recordExprCallDriversPass1(ca.expr.get());
    if (st.invokeKind == StructuredStmt::InvokeKind::FuncOut ||
        st.invokeKind == StructuredStmt::InvokeKind::FuncSelf) {
      recordBoundCallArgDrivers(st.callArgs);
    }
  }

  void walkStmtPass1(const StructuredStmt *st, bool inChildFuncOut) {
    if (st == nullptr)
      return;
    switch (st->kind) {
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
      handleAssignStmtPass1(*st);
      return;
    case StructuredStmt::Kind::ReturnStmt:
      recordExprCallDriversPass1(st->rhs.get());
      if (!inChildFuncOut)
        recordAssignDriversForTarget(st->target, st->rhs.get());
      return;
    case StructuredStmt::Kind::InvokeStmt:
      handleInvokeStmtPass1(*st);
      return;
    case StructuredStmt::Kind::IfStmt:
      recordExprCallDriversPass1(st->cond.get());
      walkStmtListPass1(st->thenBody, inChildFuncOut);
      walkStmtListPass1(st->elseBody, inChildFuncOut);
      return;
    case StructuredStmt::Kind::AltStmt:
    case StructuredStmt::Kind::AnyStmt:
      for (const auto &br : st->branches) {
        recordExprCallDriversPass1(br.cond.get());
        walkStmtListPass1(br.body, inChildFuncOut);
      }
      walkStmtListPass1(st->elseBody, inChildFuncOut);
      return;
    case StructuredStmt::Kind::BlockStmt:
    case StructuredStmt::Kind::StateBlockStmt:
      walkStmtListPass1(st->stmts, inChildFuncOut);
      return;
    case StructuredStmt::Kind::SeqBlock:
      walkSeqStagesPass1(st->seqStages, inChildFuncOut);
      return;
    default:
      return;
    }
  }

  void collectSignalDriversAllRegions() {
    for (const auto &s : mod_.topStmts)
      walkStmtPass1(s.get(), /*inChildFuncOut=*/false);
    for (const auto &fd : mod_.funcDefs) {
      bool inChild = (fd.kind == StructuredFuncDef::Kind::ChildFuncOut);
      for (const auto &s : fd.body)
        walkStmtPass1(s.get(), inChild);
    }
    for (const auto &pd : mod_.procDefs) {
      for (const auto &s : pd.body)
        walkStmtPass1(s.get(), /*inChildFuncOut=*/false);
    }
    for (const auto &sb : mod_.stateBlocks) {
      for (const auto &s : sb.body)
        walkStmtPass1(s.get(), /*inChildFuncOut=*/false);
    }
  }

  void resolveSignalEndpoints(const std::string &sigName,
                              std::unordered_set<std::string> &visited,
                              std::vector<EndpointRef> &out) const {
    if (!visited.insert(sigName).second)
      return;
    auto it = sigDrivers_.find(sigName);
    if (it == sigDrivers_.end())
      return;
    for (const auto &lnk : it->second) {
      if (lnk.isDirectEndpoint)
        out.push_back(lnk.endpoint);
      else if (!lnk.upstreamSignal.empty())
        resolveSignalEndpoints(lnk.upstreamSignal, visited, out);
    }
  }

  struct BlockEdgeSpec {
    std::string edgeKind;
    std::string controlKind;
    std::string label;
    unsigned bitWidth = 0;
    SourceLoc loc;
  };

  void addBlockEdge(const EndpointRef &src, const EndpointRef &dst,
                    const BlockEdgeSpec &spec) {
    if (src.portId.empty() || dst.portId.empty())
      return;
    auto dedupKey = std::make_tuple(src.portId, dst.portId, spec.edgeKind);
    if (!seenEdgeKeys_.insert(dedupKey).second)
      return;
    DiagramEdge edge;
    edge.id = "e" + std::to_string(graph_.edges.size());
    edge.source = src.portId;
    edge.target = dst.portId;
    edge.sourceNode = src.nodeId;
    edge.sourcePort = src.portId;
    edge.targetNode = dst.nodeId;
    edge.targetPort = dst.portId;
    edge.edgeKind = spec.edgeKind;
    edge.controlKind = spec.controlKind;
    edge.style = (spec.edgeKind == "control") ? "dashed" : "solid";
    edge.label = spec.label;
    edge.bitWidth = spec.bitWidth;
    edge.loc = ensureLoc(spec.loc, modLoc_);
    graph_.edges.push_back(std::move(edge));
  }

  void connectExprToDataDestination(const StructuredExpr *rhs,
                                    const EndpointRef &dst,
                                    const SourceLoc &assignLoc) {
    std::vector<SignalDriverLink> links;
    collectExprEndpointRefs(rhs, links);
    for (const auto &lnk : links) {
      if (lnk.isDirectEndpoint) {
        unsigned w = std::min(lnk.endpoint.bitWidth, dst.bitWidth);
        if (w == 0U)
          w = dst.bitWidth;
        addBlockEdge(
            lnk.endpoint, dst,
            {"data", "", detail::formatPortWidthSuffix(w), w,
             ensureLoc(assignLoc, lnk.loc)});
      } else if (!lnk.upstreamSignal.empty()) {
        std::unordered_set<std::string> visited;
        std::vector<EndpointRef> resolved;
        resolveSignalEndpoints(lnk.upstreamSignal, visited, resolved);
        unsigned w = lnk.width > 0U ? lnk.width : dst.bitWidth;
        std::string wireLabel =
            lnk.upstreamSignal + detail::formatPortWidthSuffix(w);
        for (const auto &ep : resolved) {
          addBlockEdge(ep, dst,
                       {"data", "", wireLabel, w,
                        ensureLoc(assignLoc, lnk.loc)});
        }
      }
    }
  }

  bool lookupAssignDestination(const StructuredAssignTarget &tgt,
                               EndpointRef &dstOut) const {
    if (tgt.kind == StructuredAssignTarget::Kind::SubmodulePort) {
      auto iit = instDataIn_.find(tgt.instanceName);
      if (iit == instDataIn_.end())
        return false;
      auto pit = iit->second.find(tgt.memberName);
      if (pit == iit->second.end())
        return false;
      dstOut = pit->second;
      return true;
    }
    if (tgt.kind == StructuredAssignTarget::Kind::Signal) {
      auto bit = boundDataOut_.find(tgt.name);
      if (bit != boundDataOut_.end()) {
        dstOut = bit->second;
        return true;
      }
    }
    return false;
  }

  struct ControlTraceContext {
    bool hasExplicitSource = false;
    bool emitControlEdges = true;
    const StructuredFuncDef *enclosingFunc = nullptr;
    EndpointRef sourceRef;
    std::unordered_set<std::string> activeFuncSelfs;
    size_t emittedControlCount = 0;
  };

  bool lookupReturnDestination(const StructuredStmt &st,
                               const ControlTraceContext &ctx,
                               EndpointRef &dstOut) const {
    if (ctx.enclosingFunc != nullptr &&
        ctx.enclosingFunc->kind == StructuredFuncDef::Kind::ChildFuncOut) {
      auto iit = instDataIn_.find(ctx.enclosingFunc->instanceName);
      if (iit == instDataIn_.end())
        return false;
      const std::string &portName =
          ctx.enclosingFunc->returnPortName.empty()
              ? st.target.name
              : ctx.enclosingFunc->returnPortName;
      auto pit = iit->second.find(portName);
      if (pit == iit->second.end())
        return false;
      dstOut = pit->second;
      return true;
    }
    if (ctx.enclosingFunc != nullptr &&
        ctx.enclosingFunc->kind == StructuredFuncDef::Kind::FuncSelf) {
      return false;
    }
    const std::string &outName =
        (ctx.enclosingFunc != nullptr &&
         !ctx.enclosingFunc->returnPortName.empty())
            ? ctx.enclosingFunc->returnPortName
            : st.target.name;
    auto bit = boundDataOut_.find(outName);
    if (bit == boundDataOut_.end())
      return false;
    dstOut = bit->second;
    return true;
  }

  EndpointRef activeControlSource(const ControlTraceContext &ctx) {
    if (ctx.hasExplicitSource)
      return ctx.sourceRef;
    return getOrCreateModuleCtrlEndpoint();
  }

  void bindChildCallDataArgs(const std::string &instName,
                             const std::vector<StructuredCallArg> &callArgs,
                             const SourceLoc &fallbackLoc) {
    auto iit = instDataIn_.find(instName);
    if (iit == instDataIn_.end())
      return;
    for (const auto &ca : callArgs) {
      auto pit = iit->second.find(ca.paramName);
      if (pit != iit->second.end()) {
        connectExprToDataDestination(ca.expr.get(), pit->second,
                                     ensureLoc(ca.loc, fallbackLoc));
      }
    }
  }

  void bindParentFuncOutArgs(const std::vector<StructuredCallArg> &callArgs,
                             const SourceLoc &fallbackLoc) {
    for (const auto &ca : callArgs) {
      auto bit = boundDataOut_.find(ca.paramName);
      if (bit != boundDataOut_.end()) {
        connectExprToDataDestination(ca.expr.get(), bit->second,
                                     ensureLoc(ca.loc, fallbackLoc));
      }
    }
  }

  struct CalleeCallSpec {
    enum class Target { Other, ChildFuncIn, ParentFuncOut, FuncSelf };
    std::string instName;
    std::string calleeName;
    Target target = Target::Other;
    const std::vector<StructuredCallArg> *callArgs = nullptr;
    SourceLoc loc;
  };

  void traceControlToCallee(const CalleeCallSpec &call,
                            ControlTraceContext &ctx) {
    if (call.target == CalleeCallSpec::Target::ChildFuncIn) {
      if (call.callArgs != nullptr)
        bindChildCallDataArgs(call.instName, *call.callArgs, call.loc);
      if (!ctx.emitControlEdges)
        return;
      auto iit = instCtrlIn_.find(call.instName);
      if (iit != instCtrlIn_.end()) {
        auto pit = iit->second.find(call.calleeName);
        if (pit != iit->second.end()) {
          EndpointRef src = activeControlSource(ctx);
          addBlockEdge(src, pit->second,
                       {"control", "func_in", call.calleeName, 0, call.loc});
          ++ctx.emittedControlCount;
        }
      }
      return;
    }
    if (call.target == CalleeCallSpec::Target::ParentFuncOut) {
      if (call.callArgs != nullptr)
        bindParentFuncOutArgs(*call.callArgs, call.loc);
      if (!ctx.emitControlEdges)
        return;
      auto bit = boundCtrlOut_.find(call.calleeName);
      if (bit != boundCtrlOut_.end()) {
        EndpointRef src = activeControlSource(ctx);
        addBlockEdge(src, bit->second,
                     {"control", "func_out", call.calleeName, 0, call.loc});
        ++ctx.emittedControlCount;
      }
      return;
    }
    if (ctx.emitControlEdges &&
        call.target == CalleeCallSpec::Target::FuncSelf &&
        ctx.activeFuncSelfs.insert(call.calleeName).second) {
      auto fit = funcSelfDefs_.find(call.calleeName);
      if (fit != funcSelfDefs_.end()) {
        for (const auto &s : fit->second->body)
          walkStmtPass2(s.get(), ctx, /*emitData=*/false);
      }
      ctx.activeFuncSelfs.erase(call.calleeName);
    }
  }

  void traceExprCallsPass2(const StructuredExpr *e, ControlTraceContext &ctx) {
    if (e == nullptr)
      return;
    if (e->kind == StructuredExpr::Kind::Call) {
      CalleeCallSpec::Target tgt = CalleeCallSpec::Target::Other;
      if (e->callKind == StructuredExpr::CallKind::SubmoduleFuncIn)
        tgt = CalleeCallSpec::Target::ChildFuncIn;
      else if (e->callKind == StructuredExpr::CallKind::FuncOut)
        tgt = CalleeCallSpec::Target::ParentFuncOut;
      else if (e->callKind == StructuredExpr::CallKind::FuncSelf)
        tgt = CalleeCallSpec::Target::FuncSelf;
      traceControlToCallee({e->instanceName, e->name, tgt, &e->callArgs, e->loc},
                           ctx);
    }
    for (const auto &ch : e->args)
      traceExprCallsPass2(ch.get(), ctx);
    for (const auto &ca : e->callArgs)
      traceExprCallsPass2(ca.expr.get(), ctx);
  }

  void walkSeqStagesPass2(const std::vector<StructuredSeqStage> &stages,
                          ControlTraceContext &ctx, bool emitData) {
    for (const auto &stg : stages) {
      traceExprCallsPass2(stg.cond.get(), ctx);
      for (const auto &s : stg.initStmts)
        walkStmtPass2(s.get(), ctx, emitData);
      for (const auto &s : stg.updateStmts)
        walkStmtPass2(s.get(), ctx, emitData);
      for (const auto &s : stg.body)
        walkStmtPass2(s.get(), ctx, emitData);
      walkSeqStagesPass2(stg.subStages, ctx, emitData);
    }
  }

  void handleAssignStmtPass2(const StructuredStmt &st, ControlTraceContext &ctx,
                             bool emitData) {
    traceExprCallsPass2(st.rhs.get(), ctx);
    if (!emitData)
      return;
    if (st.isUnpack) {
      for (const auto &ut : st.unpackTargets) {
        EndpointRef dst;
        if (lookupAssignDestination(ut, dst))
          connectExprToDataDestination(st.rhs.get(), dst, st.loc);
      }
      return;
    }
    EndpointRef dst;
    if (lookupAssignDestination(st.target, dst))
      connectExprToDataDestination(st.rhs.get(), dst, st.loc);
  }

  void handleReturnStmtPass2(const StructuredStmt &st, ControlTraceContext &ctx,
                             bool emitData) {
    traceExprCallsPass2(st.rhs.get(), ctx);
    if (!emitData)
      return;
    EndpointRef dst;
    if (lookupReturnDestination(st, ctx, dst))
      connectExprToDataDestination(st.rhs.get(), dst, st.loc);
  }

  void walkStmtPass2(const StructuredStmt *st, ControlTraceContext &ctx,
                     bool emitData) {
    if (st == nullptr)
      return;
    switch (st->kind) {
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
      handleAssignStmtPass2(*st, ctx, emitData);
      return;
    case StructuredStmt::Kind::ReturnStmt:
      handleReturnStmtPass2(*st, ctx, emitData);
      return;
    case StructuredStmt::Kind::InvokeStmt: {
      for (const auto &ca : st->callArgs)
        traceExprCallsPass2(ca.expr.get(), ctx);
      CalleeCallSpec::Target tgt = CalleeCallSpec::Target::Other;
      if (st->invokeKind == StructuredStmt::InvokeKind::SubmoduleFuncIn)
        tgt = CalleeCallSpec::Target::ChildFuncIn;
      else if (st->invokeKind == StructuredStmt::InvokeKind::FuncOut)
        tgt = CalleeCallSpec::Target::ParentFuncOut;
      else if (st->invokeKind == StructuredStmt::InvokeKind::FuncSelf)
        tgt = CalleeCallSpec::Target::FuncSelf;
      traceControlToCallee({st->instanceName, st->calleeName, tgt,
                            &st->callArgs, st->loc},
                           ctx);
      return;
    }
    case StructuredStmt::Kind::IfStmt:
      traceExprCallsPass2(st->cond.get(), ctx);
      for (const auto &s : st->thenBody)
        walkStmtPass2(s.get(), ctx, emitData);
      for (const auto &s : st->elseBody)
        walkStmtPass2(s.get(), ctx, emitData);
      return;
    case StructuredStmt::Kind::AltStmt:
    case StructuredStmt::Kind::AnyStmt:
      for (const auto &br : st->branches) {
        traceExprCallsPass2(br.cond.get(), ctx);
        for (const auto &s : br.body)
          walkStmtPass2(s.get(), ctx, emitData);
      }
      for (const auto &s : st->elseBody)
        walkStmtPass2(s.get(), ctx, emitData);
      return;
    case StructuredStmt::Kind::BlockStmt:
    case StructuredStmt::Kind::StateBlockStmt:
      for (const auto &s : st->stmts)
        walkStmtPass2(s.get(), ctx, emitData);
      return;
    case StructuredStmt::Kind::SeqBlock:
      walkSeqStagesPass2(st->seqStages, ctx, emitData);
      return;
    default:
      return;
    }
  }

  void emitFuncDefConnections(const StructuredFuncDef &fd) {
    if (fd.kind == StructuredFuncDef::Kind::FuncSelf) {
      ControlTraceContext dataOnlyCtx;
      dataOnlyCtx.emitControlEdges = false;
      dataOnlyCtx.enclosingFunc = &fd;
      dataOnlyCtx.activeFuncSelfs = modFuncSelfNames();
      for (const auto &s : fd.body)
        walkStmtPass2(s.get(), dataOnlyCtx, /*emitData=*/true);
      return;
    }

    ControlTraceContext ctx;
    ctx.enclosingFunc = &fd;
    if (fd.kind == StructuredFuncDef::Kind::FuncIn) {
      auto bit = boundCtrlIn_.find(fd.name);
      if (bit != boundCtrlIn_.end()) {
        ctx.hasExplicitSource = true;
        ctx.sourceRef = bit->second;
      }
    } else if (fd.kind == StructuredFuncDef::Kind::ChildFuncOut) {
      auto iit = instCtrlOut_.find(fd.instanceName);
      if (iit != instCtrlOut_.end()) {
        auto pit = iit->second.find(fd.name);
        if (pit != iit->second.end()) {
          ctx.hasExplicitSource = true;
          ctx.sourceRef = pit->second;
        }
      }
    }

    for (const auto &s : fd.body)
      walkStmtPass2(s.get(), ctx, /*emitData=*/true);

    if (fd.kind == StructuredFuncDef::Kind::ChildFuncOut &&
        ctx.hasExplicitSource && ctx.emittedControlCount == 0U) {
      EndpointRef sink = getOrCreateModuleCtrlEndpoint();
      addBlockEdge(ctx.sourceRef, sink,
                   {"control", "func_out", fd.name, 0,
                    ensureLoc(fd.loc, modLoc_)});
    }
  }

  std::unordered_set<std::string> modFuncSelfNames() const {
    std::unordered_set<std::string> all;
    for (const auto &[nm, ptr] : funcSelfDefs_) {
      (void)ptr;
      all.insert(nm);
    }
    return all;
  }

  void emitConnectionsAllRegions() {
    ControlTraceContext topCtx;
    for (const auto &s : mod_.topStmts)
      walkStmtPass2(s.get(), topCtx, /*emitData=*/true);
    for (const auto &fd : mod_.funcDefs)
      emitFuncDefConnections(fd);
    for (const auto &pd : mod_.procDefs) {
      ControlTraceContext procCtx;
      for (const auto &s : pd.body)
        walkStmtPass2(s.get(), procCtx, /*emitData=*/true);
    }
    for (const auto &sb : mod_.stateBlocks) {
      ControlTraceContext sbCtx;
      for (const auto &s : sb.body)
        walkStmtPass2(s.get(), sbCtx, /*emitData=*/true);
    }
  }
};

// ============================================================================
// FSM Diagram Builder (`--kind fsm`)
// ============================================================================

struct CollectedStateBody {
  std::string fsmName;
  std::string stateName;
  bool isInitial = false;
  SourceLoc loc;
  const std::vector<std::shared_ptr<StructuredStmt>> *stmts = nullptr;
};

class FsmDiagramBuilder {
public:
  explicit FsmDiagramBuilder(const StructuredModule &mod)
      : mod_(mod), modLoc_(moduleBestLoc(mod)) {
    graph_.kind = DiagramKind::Fsm;
    graph_.moduleName = mod.specializedName.empty() ? mod.baseModuleName
                                                    : mod.specializedName;
    graph_.baseModuleName = mod.baseModuleName;
    graph_.loc = modLoc_;
  }

  DiagramGraph build() {
    funcSelfDefs_ = collectFuncSelfDefs(mod_);
    collectAllStateBodies();
    createFsmNodes();
    emitStateTransitions();
    emitExternalTransitions();
    detail::computeDiagramLayout(graph_);
    return std::move(graph_);
  }

private:
  struct FsmWalkContext {
    std::string srcNodeId;
    std::string fsmName;
    std::vector<std::string> guards;
    bool skipNestedStateBlocks = true;
  };

  const StructuredModule &mod_;
  SourceLoc modLoc_;
  DiagramGraph graph_;
  std::vector<CollectedStateBody> stateBodies_;
  std::unordered_map<std::string, const StructuredFuncDef *> funcSelfDefs_;
  std::unordered_map<std::string, SourceLoc> stateLocByKey_;
  std::unordered_map<std::string, std::string> stateNodeIdByKey_;
  std::unordered_map<std::string, std::string> stateNodeIdByName_;
  std::unordered_map<std::string, std::string> triggerNodeByKey_;
  std::set<std::tuple<std::string, std::string, std::string>> seenTransitions_;
  HelperExpansionTracker helperTracker_;

  static std::string makeStateKey(const std::string &fsmName,
                                  const std::string &stateName) {
    return fsmName + "::" + stateName;
  }

  void scanNestedStateBlocks(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts) {
    for (const auto &sp : stmts) {
      if (!sp)
        continue;
      if (sp->kind == StructuredStmt::Kind::StateBlockStmt) {
        std::string key = makeStateKey(sp->fsmName, sp->stateName);
        stateLocByKey_[key] = ensureLoc(sp->loc, modLoc_);
        stateBodies_.push_back({sp->fsmName, sp->stateName, sp->isInitialState,
                                ensureLoc(sp->loc, modLoc_), &sp->stmts});
        continue;
      }
      scanNestedStateBlocks(sp->thenBody);
      scanNestedStateBlocks(sp->elseBody);
      scanNestedStateBlocks(sp->stmts);
      for (const auto &br : sp->branches)
        scanNestedStateBlocks(br.body);
    }
  }

  void collectAllStateBodies() {
    for (const auto &sb : mod_.stateBlocks) {
      std::string key = makeStateKey(sb.fsmName, sb.stateName);
      SourceLoc loc = ensureLoc(sb.loc, modLoc_);
      stateLocByKey_[key] = loc;
      stateBodies_.push_back(
          {sb.fsmName, sb.stateName, sb.isInitial, loc, &sb.body});
    }
    scanNestedStateBlocks(mod_.topStmts);
    for (const auto &fd : mod_.funcDefs)
      scanNestedStateBlocks(fd.body);
    for (const auto &pd : mod_.procDefs)
      scanNestedStateBlocks(pd.body);
  }

  void createFsmNodes() {
    bool multiFsm = (mod_.fsmStates.size() > 1U);
    for (size_t fi = 0; fi < mod_.fsmStates.size(); ++fi) {
      const auto &fsm = mod_.fsmStates[fi];
      SourceLoc fsmLoc = ensureLoc(fsm.loc, modLoc_);
      std::string initNodeId =
          multiFsm ? ("fsm_init_" + std::to_string(fi)) : "fsm_init";
      DiagramNode initNode;
      initNode.id = initNodeId;
      initNode.label = "[*]";
      initNode.kind = "fsm_initial";
      initNode.isInitial = true;
      initNode.loc = fsmLoc;
      initNode.properties.push_back({"fsm_name", fsm.name});
      initNode.properties.push_back({"initial_state", fsm.initialState});
      graph_.nodes.push_back(std::move(initNode));

      for (const auto &stName : fsm.states) {
        std::string key = makeStateKey(fsm.name, stName);
        auto lit = stateLocByKey_.find(key);
        SourceLoc stLoc = (lit != stateLocByKey_.end()) ? lit->second : fsmLoc;
        std::string nodeId =
            multiFsm ? ("state_" + std::to_string(fi) + "_" +
                        detail::sanitizeDiagramId(stName))
                     : ("state_" + detail::sanitizeDiagramId(stName));
        DiagramNode stNode;
        stNode.id = nodeId;
        stNode.label = stName;
        stNode.kind = "fsm_state";
        stNode.isInitial = (stName == fsm.initialState);
        stNode.loc = stLoc;
        stNode.properties.push_back({"fsm_name", fsm.name});
        stNode.properties.push_back({"state_name", stName});
        stNode.properties.push_back({"owner_kind", fsm.ownerKind});
        stNode.properties.push_back({"owner_name", fsm.ownerName});
        stNode.properties.push_back(
            {"is_initial", stNode.isInitial ? "true" : "false"});
        stNode.properties.push_back(
            {"encoding_width", std::to_string(fsm.encodingWidth)});
        stateNodeIdByKey_[key] = nodeId;
        stateNodeIdByName_.try_emplace(stName, nodeId);
        graph_.nodes.push_back(std::move(stNode));
      }

      if (!fsm.initialState.empty()) {
        std::string initTarget = resolveStateNodeId(fsm.name, fsm.initialState);
        if (!initTarget.empty())
          addTransitionEdge(initNodeId, initTarget, "", fsmLoc);
      }
    }
  }

  std::string resolveStateNodeId(const std::string &fsmName,
                                 const std::string &stateName) const {
    auto kit = stateNodeIdByKey_.find(makeStateKey(fsmName, stateName));
    if (kit != stateNodeIdByKey_.end())
      return kit->second;
    auto nit = stateNodeIdByName_.find(stateName);
    if (nit != stateNodeIdByName_.end())
      return nit->second;
    return {};
  }

  void addTransitionEdge(const std::string &srcId, const std::string &dstId,
                         const std::string &condLabel, const SourceLoc &loc) {
    if (srcId.empty() || dstId.empty())
      return;
    if (!seenTransitions_.emplace(srcId, dstId, condLabel).second)
      return;
    DiagramEdge edge;
    edge.id = "e" + std::to_string(graph_.edges.size());
    edge.source = srcId;
    edge.target = dstId;
    edge.sourceNode = srcId;
    edge.targetNode = dstId;
    edge.edgeKind = "transition";
    edge.style = "solid";
    edge.label = condLabel;
    edge.loc = ensureLoc(loc, modLoc_);
    graph_.edges.push_back(std::move(edge));
  }

  void expandFuncSelfTransitions(const std::string &calleeName,
                                 FsmWalkContext &ctx) {
    auto fit = funcSelfDefs_.find(calleeName);
    if (fit == funcSelfDefs_.end())
      return;
    HelperExpansionTracker::MemoKey key{ctx.srcNodeId, calleeName,
                                        joinGuards(ctx.guards)};
    size_t savedCycles = 0;
    if (!helperTracker_.begin(key, calleeName, savedCycles))
      return;
    walkStateStmtList(fit->second->body, ctx);
    helperTracker_.end(std::move(key), calleeName, savedCycles);
  }

  void scanExprStateTransitions(const StructuredExpr *e, FsmWalkContext &ctx) {
    if (e == nullptr)
      return;
    if (e->kind == StructuredExpr::Kind::Call) {
      if (e->callKind == StructuredExpr::CallKind::StateTransition) {
        std::string dst = resolveStateNodeId(ctx.fsmName, e->name);
        addTransitionEdge(ctx.srcNodeId, dst, joinGuards(ctx.guards), e->loc);
      } else if (e->callKind == StructuredExpr::CallKind::FuncSelf) {
        expandFuncSelfTransitions(e->name, ctx);
      }
    }
    for (const auto &ch : e->args)
      scanExprStateTransitions(ch.get(), ctx);
    for (const auto &ca : e->callArgs)
      scanExprStateTransitions(ca.expr.get(), ctx);
  }

  void walkStateStmtList(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      FsmWalkContext &ctx) {
    for (const auto &sp : stmts) {
      if (!sp)
        continue;
      walkSingleStateStmt(*sp, ctx);
    }
  }

  void walkSingleStateStmt(const StructuredStmt &st, FsmWalkContext &ctx) {
    switch (st.kind) {
    case StructuredStmt::Kind::GotoStmt:
      if (!st.isSeqLabel) {
        std::string effFsm = st.fsmName.empty() ? ctx.fsmName : st.fsmName;
        std::string dst = resolveStateNodeId(effFsm, st.targetName);
        addTransitionEdge(ctx.srcNodeId, dst, joinGuards(ctx.guards), st.loc);
      }
      return;
    case StructuredStmt::Kind::InvokeStmt:
      for (const auto &ca : st.callArgs)
        scanExprStateTransitions(ca.expr.get(), ctx);
      if (st.invokeKind == StructuredStmt::InvokeKind::StateCall) {
        std::string dst = resolveStateNodeId(ctx.fsmName, st.calleeName);
        addTransitionEdge(ctx.srcNodeId, dst, joinGuards(ctx.guards), st.loc);
      } else if (st.invokeKind == StructuredStmt::InvokeKind::FuncSelf) {
        expandFuncSelfTransitions(st.calleeName, ctx);
      }
      return;
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
    case StructuredStmt::Kind::ReturnStmt:
      scanExprStateTransitions(st.rhs.get(), ctx);
      return;
    case StructuredStmt::Kind::IfStmt: {
      scanExprStateTransitions(st.cond.get(), ctx);
      std::string cText = detail::formatDiagramExpr(st.cond.get());
      ctx.guards.push_back(cText);
      walkStateStmtList(st.thenBody, ctx);
      ctx.guards.pop_back();
      if (!st.elseBody.empty()) {
        ctx.guards.push_back(negateGuard(cText));
        walkStateStmtList(st.elseBody, ctx);
        ctx.guards.pop_back();
      }
      return;
    }
    case StructuredStmt::Kind::AltStmt:
    case StructuredStmt::Kind::AnyStmt:
      for (const auto &br : st.branches) {
        scanExprStateTransitions(br.cond.get(), ctx);
        ctx.guards.push_back(detail::formatDiagramExpr(br.cond.get()));
        walkStateStmtList(br.body, ctx);
        ctx.guards.pop_back();
      }
      if (!st.elseBody.empty()) {
        ctx.guards.emplace_back("else");
        walkStateStmtList(st.elseBody, ctx);
        ctx.guards.pop_back();
      }
      return;
    case StructuredStmt::Kind::BlockStmt:
      walkStateStmtList(st.stmts, ctx);
      return;
    case StructuredStmt::Kind::StateBlockStmt:
      if (!ctx.skipNestedStateBlocks)
        walkStateStmtList(st.stmts, ctx);
      return;
    default:
      return;
    }
  }

  void emitStateTransitions() {
    for (const auto &sb : stateBodies_) {
      if (sb.stmts == nullptr)
        continue;
      std::string srcId = resolveStateNodeId(sb.fsmName, sb.stateName);
      if (srcId.empty())
        continue;
      FsmWalkContext ctx;
      ctx.srcNodeId = std::move(srcId);
      ctx.fsmName = sb.fsmName;
      ctx.skipNestedStateBlocks = true;
      walkStateStmtList(*sb.stmts, ctx);
    }
  }

  std::string getOrCreateExternalTriggerNode(const std::string &ownerKind,
                                             const std::string &ownerName,
                                             const SourceLoc &loc) {
    std::string key = ownerKind + ":" + ownerName;
    auto it = triggerNodeByKey_.find(key);
    if (it != triggerNodeByKey_.end())
      return it->second;
    DiagramNode node;
    node.id = "fsm_trigger_" + detail::sanitizeDiagramId(key);
    node.label = ownerKind + " " + ownerName;
    node.kind = "fsm_trigger";
    node.loc = ensureLoc(loc, modLoc_);
    triggerNodeByKey_[key] = node.id;
    std::string id = node.id;
    graph_.nodes.push_back(std::move(node));
    return id;
  }

  bool exprHasExternalStateJump(
      const StructuredExpr *e,
      std::unordered_set<std::string> &activeHelpers) const {
    if (e == nullptr)
      return false;
    if (e->kind == StructuredExpr::Kind::Call) {
      if (e->callKind == StructuredExpr::CallKind::StateTransition)
        return true;
      if (e->callKind == StructuredExpr::CallKind::FuncSelf &&
          funcSelfHasExternalStateJump(e->name, activeHelpers)) {
        return true;
      }
    }
    return std::any_of(e->args.begin(), e->args.end(),
                       [&](const auto &ch) {
                         return exprHasExternalStateJump(ch.get(),
                                                         activeHelpers);
                       }) ||
           std::any_of(e->callArgs.begin(), e->callArgs.end(),
                       [&](const StructuredCallArg &ca) {
                         return exprHasExternalStateJump(ca.expr.get(),
                                                         activeHelpers);
                       });
  }

  bool funcSelfHasExternalStateJump(
      const std::string &calleeName,
      std::unordered_set<std::string> &visitedHelpers) const {
    auto fit = funcSelfDefs_.find(calleeName);
    if (fit == funcSelfDefs_.end() || !visitedHelpers.insert(calleeName).second)
      return false;
    return regionHasExternalStateJump(fit->second->body, visitedHelpers);
  }

  bool stmtHasExternalStateJump(
      const StructuredStmt &st,
      std::unordered_set<std::string> &activeHelpers) const {
    if (st.kind == StructuredStmt::Kind::StateBlockStmt)
      return false;
    if (st.kind == StructuredStmt::Kind::GotoStmt && !st.isSeqLabel)
      return true;
    if (st.kind == StructuredStmt::Kind::InvokeStmt) {
      if (st.invokeKind == StructuredStmt::InvokeKind::StateCall)
        return true;
      if (st.invokeKind == StructuredStmt::InvokeKind::FuncSelf &&
          funcSelfHasExternalStateJump(st.calleeName, activeHelpers)) {
        return true;
      }
      for (const auto &ca : st.callArgs) {
        if (exprHasExternalStateJump(ca.expr.get(), activeHelpers))
          return true;
      }
    }
    if (exprHasExternalStateJump(st.rhs.get(), activeHelpers) ||
        exprHasExternalStateJump(st.cond.get(), activeHelpers)) {
      return true;
    }
    if (regionHasExternalStateJump(st.thenBody, activeHelpers) ||
        regionHasExternalStateJump(st.elseBody, activeHelpers) ||
        regionHasExternalStateJump(st.stmts, activeHelpers)) {
      return true;
    }
    return std::any_of(st.branches.begin(), st.branches.end(),
                       [&](const StructuredGuardedBranch &br) {
                         return exprHasExternalStateJump(br.cond.get(),
                                                         activeHelpers) ||
                                regionHasExternalStateJump(br.body,
                                                           activeHelpers);
                       });
  }

  bool regionHasExternalStateJump(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      std::unordered_set<std::string> &activeHelpers) const {
    return std::any_of(stmts.begin(), stmts.end(), [&](const auto &sp) {
      return sp && stmtHasExternalStateJump(*sp, activeHelpers);
    });
  }

  void scanExternalRegion(
      const std::string &ownerKind, const std::string &ownerName,
      const SourceLoc &ownerLoc,
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts) {
    std::unordered_set<std::string> probeHelpers;
    if (mod_.fsmStates.empty() ||
        !regionHasExternalStateJump(stmts, probeHelpers)) {
      return;
    }
    std::string srcId =
        getOrCreateExternalTriggerNode(ownerKind, ownerName, ownerLoc);
    FsmWalkContext ctx;
    ctx.srcNodeId = std::move(srcId);
    ctx.skipNestedStateBlocks = true;
    walkStateStmtList(stmts, ctx);
  }

  void emitExternalTransitions() {
    scanExternalRegion("module", graph_.moduleName, modLoc_, mod_.topStmts);
    for (const auto &fd : mod_.funcDefs) {
      if (fd.kind == StructuredFuncDef::Kind::FuncSelf)
        continue;
      std::string labelName =
          fd.instanceName.empty() ? fd.name : (fd.instanceName + "." + fd.name);
      scanExternalRegion("func", labelName, fd.loc, fd.body);
    }
    for (const auto &pd : mod_.procDefs)
      scanExternalRegion("proc", pd.name, pd.loc, pd.body);
  }
};

// ============================================================================
// Flow Diagram Builder (`--kind flow`)
// ============================================================================

struct SeqPendingJump {
  std::string srcNodeId;
  unsigned srcStageIdx = 0;
  std::string targetLabel;
  std::string condLabel;
  SourceLoc loc;
};

struct SeqBuildEnv {
  std::string seqId;
  std::string currentProcName;
  std::string lexicalProcName;
  std::unordered_map<std::string, unsigned> labelToStageIdx;
  std::unordered_map<unsigned, std::string> stageIdxToNodeId;
  std::vector<SeqPendingJump> pendingLabelJumps;
};

struct FlowCallerContext {
  std::string ownerKind;
  std::string ownerName;
  std::string fixedNodeId; // Non-empty when inside a `proc` or `seq_stage`
  std::string currentProcName;
  std::string lexicalProcName;
  SourceLoc ownerLoc;
  SeqBuildEnv *seqEnv = nullptr;
  unsigned seqStageIdx = 0;
  bool inHelperExpansion = false;
};

class FlowDiagramBuilder {
public:
  explicit FlowDiagramBuilder(const StructuredModule &mod)
      : mod_(mod), modLoc_(moduleBestLoc(mod)) {
    graph_.kind = DiagramKind::Flow;
    graph_.moduleName = mod.specializedName.empty() ? mod.baseModuleName
                                                    : mod.specializedName;
    graph_.baseModuleName = mod.baseModuleName;
    graph_.loc = modLoc_;
  }

  DiagramGraph build() {
    funcSelfDefs_ = collectFuncSelfDefs(mod_);
    createDeclaredProcNodes();
    scanRegionsForFlow();
    detail::computeDiagramLayout(graph_);
    return std::move(graph_);
  }

private:
  const StructuredModule &mod_;
  SourceLoc modLoc_;
  DiagramGraph graph_;
  std::unordered_map<std::string, const StructuredFuncDef *> funcSelfDefs_;
  std::unordered_map<std::string, std::string> procNodeByName_;
  std::unordered_map<std::string, std::string> triggerNodeByKey_;
  std::unordered_map<std::string, std::string> finishNodeByProc_;
  std::unordered_map<std::string, std::string> builtSeqEntryStageById_;
  std::map<HelperExpansionTracker::MemoKey, bool> helperStopCache_;
  std::set<std::tuple<std::string, std::string, std::string, std::string>>
      seenFlowEdges_;
  HelperExpansionTracker helperTracker_;
  unsigned nextAnonSeqIdx_ = 0;

  static std::string formatProcLabel(
      const std::string &name,
      const std::vector<StructuredFormalParam> &params) {
    if (params.empty())
      return "proc " + name;
    std::string out = "proc " + name + "(";
    for (size_t i = 0; i < params.size(); ++i) {
      if (i > 0U)
        out += ", ";
      out += params[i].name;
    }
    out.push_back(')');
    return out;
  }

  void createDeclaredProcNodes() {
    std::unordered_map<std::string, const StructuredProcDef *> defByName;
    for (const auto &pd : mod_.procDefs)
      defByName[pd.name] = &pd;

    for (const auto &cp : mod_.controlPorts) {
      if (cp.kind != StructuredControlPort::Kind::ProcName)
        continue;
      const StructuredProcDef *pd =
          defByName.count(cp.name) > 0U ? defByName.at(cp.name) : nullptr;
      DiagramNode node;
      node.id = "proc_" + detail::sanitizeDiagramId(cp.name);
      node.label = formatProcLabel(cp.name, pd ? pd->params : cp.params);
      node.kind = "proc";
      node.loc = ensureLoc(pd ? pd->loc : cp.loc, modLoc_);
      node.properties.push_back({"proc_name", cp.name});
      node.properties.push_back({"has_body", cp.hasBody ? "true" : "false"});
      procNodeByName_[cp.name] = node.id;
      graph_.nodes.push_back(std::move(node));
    }

    for (const auto &pd : mod_.procDefs) {
      if (procNodeByName_.count(pd.name) > 0U)
        continue;
      DiagramNode node;
      node.id = "proc_" + detail::sanitizeDiagramId(pd.name);
      node.label = formatProcLabel(pd.name, pd.params);
      node.kind = "proc";
      node.loc = ensureLoc(pd.loc, modLoc_);
      node.properties.push_back({"proc_name", pd.name});
      node.properties.push_back({"has_body", "true"});
      procNodeByName_[pd.name] = node.id;
      graph_.nodes.push_back(std::move(node));
    }
  }

  std::string ensureCallerNode(const FlowCallerContext &ctx) {
    if (!ctx.fixedNodeId.empty())
      return ctx.fixedNodeId;
    std::string key = ctx.ownerKind + ":" + ctx.ownerName;
    auto it = triggerNodeByKey_.find(key);
    if (it != triggerNodeByKey_.end())
      return it->second;
    DiagramNode node;
    node.id = "trigger_" + detail::sanitizeDiagramId(key);
    node.label = ctx.ownerKind + " " + ctx.ownerName;
    node.kind = "proc_trigger";
    node.loc = ensureLoc(ctx.ownerLoc, modLoc_);
    node.properties.push_back({"owner_kind", ctx.ownerKind});
    node.properties.push_back({"owner_name", ctx.ownerName});
    triggerNodeByKey_[key] = node.id;
    std::string id = node.id;
    graph_.nodes.push_back(std::move(node));
    return id;
  }

  std::string ensureFinishNode(const std::string &procName,
                               const SourceLoc &loc) {
    std::string key = procName.empty() ? "__anon" : ("p:" + procName);
    auto it = finishNodeByProc_.find(key);
    if (it != finishNodeByProc_.end())
      return it->second;
    DiagramNode node;
    node.id = procName.empty()
                  ? std::string("finish__anon")
                  : ("finish_" + detail::sanitizeDiagramId(procName));
    node.label = procName.empty() ? "finish" : ("finish (" + procName + ")");
    node.kind = "proc_finish";
    node.loc = ensureLoc(loc, modLoc_);
    node.properties.push_back({"target_proc", procName});
    finishNodeByProc_[key] = node.id;
    std::string id = node.id;
    graph_.nodes.push_back(std::move(node));
    return id;
  }

  static std::string callerMemoId(const FlowCallerContext &ctx) {
    if (!ctx.fixedNodeId.empty())
      return ctx.fixedNodeId;
    return "trigger_" +
           detail::sanitizeDiagramId(ctx.ownerKind + ":" + ctx.ownerName);
  }

  void addFlowEdge(const std::string &srcId, const std::string &dstId,
                   const std::string &style, const std::string &label,
                   const SourceLoc &loc) {
    if (srcId.empty() || dstId.empty())
      return;
    if (!seenFlowEdges_.emplace(srcId, dstId, style, label).second)
      return;
    DiagramEdge edge;
    edge.id = "e" + std::to_string(graph_.edges.size());
    edge.source = srcId;
    edge.target = dstId;
    edge.sourceNode = srcId;
    edge.targetNode = dstId;
    edge.edgeKind = "flow";
    edge.style = style;
    edge.label = label;
    edge.loc = ensureLoc(loc, modLoc_);
    graph_.edges.push_back(std::move(edge));
  }

  bool recordProcActivation(const std::string &calleeProc, bool isHandoff,
                            const FlowCallerContext &ctx,
                            const std::vector<std::string> &guards,
                            const SourceLoc &callLoc) {
    auto pit = procNodeByName_.find(calleeProc);
    if (pit == procNodeByName_.end())
      return false;
    std::string srcId = ensureCallerNode(ctx);
    addFlowEdge(srcId, pit->second, "solid", joinGuards(guards), callLoc);
    return isHandoff && !ctx.lexicalProcName.empty();
  }

  bool expandFuncSelfFlow(const std::string &calleeName,
                          const FlowCallerContext &ctx,
                          std::vector<std::string> &guards) {
    auto fit = funcSelfDefs_.find(calleeName);
    if (fit == funcSelfDefs_.end())
      return false;
    HelperExpansionTracker::MemoKey key{callerMemoId(ctx), calleeName,
                                        joinGuards(guards)};
    size_t savedCycles = 0;
    if (!helperTracker_.begin(key, calleeName, savedCycles)) {
      auto cit = helperStopCache_.find(key);
      return cit != helperStopCache_.end() ? cit->second : false;
    }
    FlowCallerContext helperCtx = ctx;
    helperCtx.lexicalProcName.clear();
    helperCtx.seqEnv = nullptr;
    helperCtx.seqStageIdx = 0;
    helperCtx.inHelperExpansion = true;
    bool stops = walkFlowStmtList(fit->second->body, helperCtx, guards);
    if (helperTracker_.cycleCount == savedCycles)
      helperStopCache_[key] = stops;
    helperTracker_.end(std::move(key), calleeName, savedCycles);
    return stops;
  }

  bool dispatchFlowFuncSelfOrProcFallback(const std::string &instName,
                                          const std::string &calleeName,
                                          const FlowCallerContext &ctx,
                                          std::vector<std::string> &guards,
                                          const SourceLoc &callLoc) {
    if (!instName.empty())
      return false;
    if (funcSelfDefs_.count(calleeName) > 0U)
      return expandFuncSelfFlow(calleeName, ctx, guards);
    if (procNodeByName_.count(calleeName) > 0U) {
      return recordProcActivation(calleeName, /*isHandoff=*/false, ctx, guards,
                                  callLoc);
    }
    return false;
  }

  bool scanShortCircuitBinaryForProcCalls(const StructuredExpr &e,
                                          const FlowCallerContext &ctx,
                                          std::vector<std::string> &guards) {
    bool lhsStops = scanExprForProcCalls(e.args[0].get(), ctx, guards);
    std::string cText = detail::formatDiagramExpr(e.args[0].get());
    std::string rhsGuard =
        (e.binaryOp == BinaryOpKind::LogAnd) ? cText : negateGuard(cText);
    guards.push_back(std::move(rhsGuard));
    (void)scanExprForProcCalls(e.args[1].get(), ctx, guards);
    guards.pop_back();
    return lhsStops;
  }

  bool scanCallExprForProcCalls(const StructuredExpr &e,
                                const FlowCallerContext &ctx,
                                std::vector<std::string> &guards) {
    bool stops = false;
    for (const auto &ch : e.args)
      stops = scanExprForProcCalls(ch.get(), ctx, guards) || stops;
    for (const auto &ca : e.callArgs)
      stops = scanExprForProcCalls(ca.expr.get(), ctx, guards) || stops;
    if (e.callKind == StructuredExpr::CallKind::ProcCall ||
        e.callKind == StructuredExpr::CallKind::ProcInvoke) {
      bool callStops = recordProcActivation(
          e.name, e.callKind == StructuredExpr::CallKind::ProcCall, ctx,
          guards, e.loc);
      return stops || callStops;
    }
    if (e.callKind == StructuredExpr::CallKind::FuncSelf) {
      bool callStops = dispatchFlowFuncSelfOrProcFallback(
          e.instanceName, e.name, ctx, guards, e.loc);
      return stops || callStops;
    }
    return stops;
  }

  bool scanExprForProcCalls(const StructuredExpr *e,
                            const FlowCallerContext &ctx,
                            std::vector<std::string> &guards) {
    if (e == nullptr)
      return false;
    if (e->kind == StructuredExpr::Kind::Ternary && e->args.size() >= 3U) {
      bool condStops = scanExprForProcCalls(e->args[0].get(), ctx, guards);
      std::string cText = detail::formatDiagramExpr(e->args[0].get());
      guards.push_back(cText);
      bool thenStops = scanExprForProcCalls(e->args[1].get(), ctx, guards);
      guards.pop_back();
      guards.push_back(negateGuard(cText));
      bool elseStops = scanExprForProcCalls(e->args[2].get(), ctx, guards);
      guards.pop_back();
      return condStops || (thenStops && elseStops);
    }
    if (e->kind == StructuredExpr::Kind::Binary && e->args.size() >= 2U &&
        (e->binaryOp == BinaryOpKind::LogAnd ||
         e->binaryOp == BinaryOpKind::LogOr)) {
      return scanShortCircuitBinaryForProcCalls(*e, ctx, guards);
    }
    if (e->kind == StructuredExpr::Kind::Call)
      return scanCallExprForProcCalls(*e, ctx, guards);
    bool stops = false;
    for (const auto &ch : e->args)
      stops = scanExprForProcCalls(ch.get(), ctx, guards) || stops;
    for (const auto &ca : e->callArgs)
      stops = scanExprForProcCalls(ca.expr.get(), ctx, guards) || stops;
    return stops;
  }

  struct BuiltSeqSpan {
    std::string entryNodeId;
    std::vector<std::string> openExits;
  };

  static const char *seqStageKindStr(StructuredSeqStage::Kind kind) {
    switch (kind) {
    case StructuredSeqStage::Kind::Step:
      return "step";
    case StructuredSeqStage::Kind::While:
      return "while";
    case StructuredSeqStage::Kind::For:
      return "for";
    case StructuredSeqStage::Kind::Delay:
      return "delay";
    case StructuredSeqStage::Kind::Empty:
      return "empty";
    }
    return "step";
  }

  static std::string buildSeqStageLabel(const StructuredSeqStage &stg) {
    std::string lbl = "stage " + std::to_string(stg.stageIndex);
    if (!stg.labels.empty()) {
      lbl += " [";
      for (size_t i = 0; i < stg.labels.size(); ++i) {
        if (i > 0U)
          lbl.push_back(',');
        lbl += stg.labels[i];
      }
      lbl.push_back(']');
    }
    if (stg.kind == StructuredSeqStage::Kind::Delay) {
      lbl += " (delay " + std::to_string(stg.delayCycles) + ")";
    } else if (stg.kind == StructuredSeqStage::Kind::Empty) {
      lbl += " (nop)";
    } else if (stg.kind == StructuredSeqStage::Kind::While ||
               stg.kind == StructuredSeqStage::Kind::For) {
      std::string kw =
          (stg.kind == StructuredSeqStage::Kind::While) ? "while " : "for ";
      std::string c = detail::formatDiagramExpr(stg.cond.get());
      lbl += " (" + kw + (c.empty() ? "true" : c) + ")";
    } else if (stg.waitsForProc && !stg.waitedProcName.empty()) {
      lbl += " (wait " + stg.waitedProcName + ")";
    }
    return lbl;
  }

  std::string createSeqStageNode(const std::string &seqId,
                                 const StructuredSeqStage &stg) {
    DiagramNode node;
    node.id = "seq_stage_" + std::to_string(stg.stageIndex) + "_" +
              detail::sanitizeDiagramId(seqId);
    node.label = buildSeqStageLabel(stg);
    node.kind = "seq_stage";
    node.loc = ensureLoc(stg.loc, modLoc_);
    node.properties.push_back({"seq_id", seqId});
    node.properties.push_back(
        {"stage_index", std::to_string(stg.stageIndex)});
    node.properties.push_back({"stage_kind", seqStageKindStr(stg.kind)});
    if (stg.kind == StructuredSeqStage::Kind::Delay) {
      node.properties.push_back(
          {"delay_cycles", std::to_string(stg.delayCycles)});
    }
    if (stg.waitsForProc && !stg.waitedProcName.empty())
      node.properties.push_back({"waits_for_proc", stg.waitedProcName});
    std::string id = node.id;
    graph_.nodes.push_back(std::move(node));
    return id;
  }

  bool scanSeqStageBody(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      const std::string &stageNodeId, unsigned stageIdx, SeqBuildEnv &env) {
    FlowCallerContext stgCtx{"seq_stage",          stageNodeId,
                             stageNodeId,          env.currentProcName,
                             env.lexicalProcName,  modLoc_,
                             &env,                 stageIdx};
    std::vector<std::string> localGuards;
    return walkFlowStmtList(stmts, stgCtx, localGuards);
  }

  bool scanSeqLoopHeader(const StructuredSeqStage &stg,
                         const std::string &nodeId, SeqBuildEnv &env) {
    FlowCallerContext hdrCtx{"seq_stage",
                             nodeId,
                             nodeId,
                             env.currentProcName,
                             env.lexicalProcName,
                             ensureLoc(stg.loc, modLoc_),
                             &env,
                             stg.stageIndex};
    std::vector<std::string> localGuards;
    bool initStops = walkFlowStmtList(stg.initStmts, hdrCtx, localGuards);
    bool condStops = scanExprForProcCalls(stg.cond.get(), hdrCtx, localGuards);
    std::string condText = detail::formatDiagramExpr(stg.cond.get());
    if (!condText.empty())
      localGuards.push_back(condText);
    (void)walkFlowStmtList(stg.updateStmts, hdrCtx, localGuards);
    if (!condText.empty())
      localGuards.pop_back();
    return initStops || condStops;
  }

  bool connectSeqLoopStage(const StructuredSeqStage &stg,
                           const std::string &nodeId, SeqBuildEnv &env) {
    bool hdrStops = scanSeqLoopHeader(stg, nodeId, env);
    std::string condLbl = detail::formatDiagramExpr(stg.cond.get());
    std::string edgeLbl = condLbl.empty() ? "loop" : condLbl;
    if (stg.subStages.empty()) {
      addFlowEdge(nodeId, nodeId, "dashed",
                  condLbl.empty() ? "loop_back" : condLbl, stg.loc);
      return hdrStops;
    }
    BuiltSeqSpan bodySpan = buildSeqStageSequence(stg.subStages, env);
    if (!bodySpan.entryNodeId.empty())
      addFlowEdge(nodeId, bodySpan.entryNodeId, "solid", edgeLbl, stg.loc);
    for (const auto &be : bodySpan.openExits)
      addFlowEdge(be, nodeId, "dashed", "loop_back", stg.loc);
    return hdrStops;
  }

  void attachSeqWaitEdge(const StructuredSeqStage &stg,
                         const std::string &nodeId) {
    if (!stg.waitsForProc || stg.waitedProcName.empty())
      return;
    auto pit = procNodeByName_.find(stg.waitedProcName);
    if (pit != procNodeByName_.end()) {
      addFlowEdge(nodeId, pit->second, "dashed", "wait " + stg.waitedProcName,
                  stg.loc);
    }
  }

  BuiltSeqSpan buildSeqStageSequence(
      const std::vector<StructuredSeqStage> &stages, SeqBuildEnv &env) {
    BuiltSeqSpan span;
    std::vector<std::string> prevExits;
    for (const auto &stg : stages) {
      std::string nodeId = createSeqStageNode(env.seqId, stg);
      env.stageIdxToNodeId[stg.stageIndex] = nodeId;
      if (span.entryNodeId.empty())
        span.entryNodeId = nodeId;
      for (const auto &pe : prevExits)
        addFlowEdge(pe, nodeId, "solid", "", stg.loc);
      prevExits.clear();

      attachSeqWaitEdge(stg, nodeId);
      if (stg.kind == StructuredSeqStage::Kind::While ||
          stg.kind == StructuredSeqStage::Kind::For) {
        if (!connectSeqLoopStage(stg, nodeId, env))
          prevExits.push_back(nodeId);
        continue;
      }

      if (!scanSeqStageBody(stg.body, nodeId, stg.stageIndex, env))
        prevExits.push_back(nodeId);
    }
    span.openExits = std::move(prevExits);
    return span;
  }

  std::string resolveSeqEntryCallerId(const StructuredStmt &st,
                                      const FlowCallerContext &ctx,
                                      const std::string &seqId) {
    if (!ctx.fixedNodeId.empty())
      return ctx.fixedNodeId;
    if (ctx.inHelperExpansion)
      return ensureCallerNode(ctx);
    DiagramNode entryNode;
    entryNode.id = "seq_entry_" + detail::sanitizeDiagramId(seqId);
    entryNode.label = ctx.ownerKind + " " + ctx.ownerName + " (" + seqId + ")";
    entryNode.kind = "seq_entry";
    entryNode.loc = ensureLoc(st.loc, modLoc_);
    entryNode.properties.push_back({"seq_id", seqId});
    entryNode.properties.push_back({"owner_kind", ctx.ownerKind});
    entryNode.properties.push_back({"owner_name", ctx.ownerName});
    std::string id = entryNode.id;
    graph_.nodes.push_back(std::move(entryNode));
    return id;
  }

  void handleSeqBlockStmt(const StructuredStmt &st,
                          const FlowCallerContext &ctx,
                          const std::vector<std::string> &guards) {
    if (st.seqStages.empty())
      return;
    std::string seqId = st.seqMeta.seqId.empty()
                            ? ("__seq_anon_" + std::to_string(nextAnonSeqIdx_++))
                            : st.seqMeta.seqId;
    auto existingIt = builtSeqEntryStageById_.find(seqId);
    if (existingIt != builtSeqEntryStageById_.end()) {
      std::string callerId = resolveSeqEntryCallerId(st, ctx, seqId);
      addFlowEdge(callerId, existingIt->second, "solid", joinGuards(guards),
                  st.loc);
      return;
    }

    SeqBuildEnv env;
    env.seqId = std::move(seqId);
    if (st.seqMeta.ownerKind == "proc") {
      env.currentProcName = st.seqMeta.ownerName;
      env.lexicalProcName = st.seqMeta.ownerName;
    } else {
      env.currentProcName = ctx.lexicalProcName;
      env.lexicalProcName = ctx.lexicalProcName;
    }
    for (const auto &[lbl, sIdx] : st.seqMeta.labelStages)
      env.labelToStageIdx[lbl] = sIdx;

    std::string entryCallerId = resolveSeqEntryCallerId(st, ctx, env.seqId);
    BuiltSeqSpan span = buildSeqStageSequence(st.seqStages, env);
    if (!span.entryNodeId.empty()) {
      builtSeqEntryStageById_[env.seqId] = span.entryNodeId;
      addFlowEdge(entryCallerId, span.entryNodeId, "solid", joinGuards(guards),
                  st.loc);
    }

    for (const auto &jmp : env.pendingLabelJumps) {
      auto lit = env.labelToStageIdx.find(jmp.targetLabel);
      if (lit == env.labelToStageIdx.end())
        continue;
      auto nit = env.stageIdxToNodeId.find(lit->second);
      if (nit == env.stageIdxToNodeId.end())
        continue;
      std::string style = (lit->second <= jmp.srcStageIdx) ? "dashed" : "solid";
      addFlowEdge(jmp.srcNodeId, nit->second, style, jmp.condLabel, jmp.loc);
    }
  }

  bool walkFlowStmtList(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      const FlowCallerContext &ctx, std::vector<std::string> &guards) {
    bool stops = false;
    for (const auto &sp : stmts) {
      if (sp)
        stops = walkSingleFlowStmt(*sp, ctx, guards) || stops;
    }
    return stops;
  }

  bool handleFlowFinishStmt(const StructuredStmt &st,
                            const FlowCallerContext &ctx,
                            const std::vector<std::string> &guards) {
    std::string targetProc =
        st.targetName.empty() ? ctx.currentProcName : st.targetName;
    std::string srcId = ensureCallerNode(ctx);
    std::string finId = ensureFinishNode(targetProc, st.loc);
    addFlowEdge(srcId, finId, "solid", joinGuards(guards), st.loc);
    return !ctx.currentProcName.empty() &&
           (!st.hasExplicitTarget || st.targetName == ctx.currentProcName);
  }

  bool handleFlowInvokeStmt(const StructuredStmt &st,
                            const FlowCallerContext &ctx,
                            std::vector<std::string> &guards) {
    bool stops = false;
    for (const auto &ca : st.callArgs)
      stops = scanExprForProcCalls(ca.expr.get(), ctx, guards) || stops;
    if (st.invokeKind == StructuredStmt::InvokeKind::ProcCall ||
        st.invokeKind == StructuredStmt::InvokeKind::ProcInvoke) {
      bool callStops = recordProcActivation(
          st.calleeName, st.invokeKind == StructuredStmt::InvokeKind::ProcCall,
          ctx, guards, st.loc);
      return stops || callStops;
    }
    if (st.invokeKind == StructuredStmt::InvokeKind::FuncSelf) {
      bool callStops = dispatchFlowFuncSelfOrProcFallback(
          st.instanceName, st.calleeName, ctx, guards, st.loc);
      return stops || callStops;
    }
    return stops;
  }

  bool handleFlowIfStmt(const StructuredStmt &st, const FlowCallerContext &ctx,
                        std::vector<std::string> &guards) {
    bool condStops = scanExprForProcCalls(st.cond.get(), ctx, guards);
    std::string cText = detail::formatDiagramExpr(st.cond.get());
    guards.push_back(cText);
    bool thenStops = walkFlowStmtList(st.thenBody, ctx, guards);
    guards.pop_back();
    bool elseStops = false;
    if (st.hasElse && !st.elseBody.empty()) {
      guards.push_back(negateGuard(cText));
      elseStops = walkFlowStmtList(st.elseBody, ctx, guards);
      guards.pop_back();
    }
    return condStops || (st.hasElse && thenStops && elseStops);
  }

  bool handleFlowSelectStmt(const StructuredStmt &st,
                            const FlowCallerContext &ctx,
                            std::vector<std::string> &guards) {
    bool uncondCondStops = false;
    bool allBranchesStop = !st.branches.empty();
    for (size_t i = 0; i < st.branches.size(); ++i) {
      const auto &br = st.branches[i];
      bool cStops = scanExprForProcCalls(br.cond.get(), ctx, guards);
      if (st.kind == StructuredStmt::Kind::AnyStmt || i == 0U)
        uncondCondStops = uncondCondStops || cStops;
      guards.push_back(detail::formatDiagramExpr(br.cond.get()));
      bool bodyStops = walkFlowStmtList(br.body, ctx, guards);
      guards.pop_back();
      allBranchesStop = allBranchesStop && bodyStops;
    }
    bool elseStops = false;
    if (st.hasElse && !st.elseBody.empty()) {
      guards.emplace_back("else");
      elseStops = walkFlowStmtList(st.elseBody, ctx, guards);
      guards.pop_back();
    }
    return uncondCondStops || (st.hasElse && allBranchesStop && elseStops);
  }

  bool walkSingleFlowStmt(const StructuredStmt &st,
                          const FlowCallerContext &ctx,
                          std::vector<std::string> &guards) {
    switch (st.kind) {
    case StructuredStmt::Kind::GotoStmt:
      if (st.isSeqLabel && ctx.seqEnv != nullptr) {
        ctx.seqEnv->pendingLabelJumps.push_back(
            {ctx.fixedNodeId, ctx.seqStageIdx, st.targetName,
             joinGuards(guards), st.loc});
        return true;
      }
      return false;
    case StructuredStmt::Kind::InvokeStmt:
      return handleFlowInvokeStmt(st, ctx, guards);
    case StructuredStmt::Kind::FinishStmt:
      return handleFlowFinishStmt(st, ctx, guards);
    case StructuredStmt::Kind::SeqBlock:
      handleSeqBlockStmt(st, ctx, guards);
      return false;
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
    case StructuredStmt::Kind::ReturnStmt:
      return scanExprForProcCalls(st.rhs.get(), ctx, guards);
    case StructuredStmt::Kind::IfStmt:
      return handleFlowIfStmt(st, ctx, guards);
    case StructuredStmt::Kind::AltStmt:
    case StructuredStmt::Kind::AnyStmt:
      return handleFlowSelectStmt(st, ctx, guards);
    case StructuredStmt::Kind::BlockStmt:
      return walkFlowStmtList(st.stmts, ctx, guards);
    case StructuredStmt::Kind::StateBlockStmt: {
      FlowCallerContext sbCtx{"state",
                              st.stateName,
                              "",
                              ctx.currentProcName,
                              ctx.lexicalProcName,
                              ensureLoc(st.loc, ctx.ownerLoc),
                              nullptr,
                              0,
                              ctx.inHelperExpansion};
      (void)walkFlowStmtList(st.stmts, sbCtx, guards);
      return false;
    }
    default:
      return false;
    }
  }

  void scanRegionsForFlow() {
    std::vector<std::string> guards;
    FlowCallerContext topCtx{"module", graph_.moduleName, "", "", "", modLoc_};
    (void)walkFlowStmtList(mod_.topStmts, topCtx, guards);

    for (const auto &fd : mod_.funcDefs) {
      if (fd.kind == StructuredFuncDef::Kind::FuncSelf)
        continue;
      guards.clear();
      std::string fnName =
          fd.instanceName.empty() ? fd.name : (fd.instanceName + "." + fd.name);
      FlowCallerContext fnCtx{"func", fnName, "", "", "",
                              ensureLoc(fd.loc, modLoc_)};
      (void)walkFlowStmtList(fd.body, fnCtx, guards);
    }
    for (const auto &sb : mod_.stateBlocks) {
      guards.clear();
      FlowCallerContext sbCtx{"state", sb.stateName, "", "", "",
                              ensureLoc(sb.loc, modLoc_)};
      (void)walkFlowStmtList(sb.body, sbCtx, guards);
    }
    for (const auto &pd : mod_.procDefs) {
      guards.clear();
      std::string procId = procNodeByName_.at(pd.name);
      FlowCallerContext pdCtx{"proc", pd.name, procId, pd.name, pd.name,
                              ensureLoc(pd.loc, modLoc_)};
      (void)walkFlowStmtList(pd.body, pdCtx, guards);
    }
  }
};

// ============================================================================
// Deterministic Layered Layout
// ============================================================================

bool isLeftBoundaryKind(std::string_view kind) {
  return kind == "boundary_input" || kind == "boundary_inout" ||
         kind == "boundary_control_in";
}

bool isRightBoundaryKind(std::string_view kind) {
  return kind == "boundary_output" || kind == "boundary_control_out";
}

void sizeSingleNode(DiagramNode &node) {
  if (node.kind == "fsm_initial") {
    node.width = 36.0;
    node.height = 36.0;
    return;
  }
  size_t westCount = 0;
  size_t eastCount = 0;
  size_t maxWestChars = 0;
  size_t maxEastChars = 0;
  for (const auto &p : node.ports) {
    if (p.side == "WEST") {
      ++westCount;
      maxWestChars = std::max(maxWestChars, p.label.size());
    } else {
      ++eastCount;
      maxEastChars = std::max(maxEastChars, p.label.size());
    }
  }
  double titleW = (static_cast<double>(node.label.size()) * 7.6) + 32.0;
  if (node.kind == "instance") {
    double portsW =
        (static_cast<double>(maxWestChars + maxEastChars) * 7.2) + 56.0;
    auto rows = std::max<size_t>({1U, westCount, eastCount});
    node.width = std::max({168.0, titleW, portsW});
    node.height = 36.0 + (static_cast<double>(rows) * 22.0) + 10.0;
  } else if (isLeftBoundaryKind(node.kind) || isRightBoundaryKind(node.kind)) {
    node.width = std::max(124.0, titleW);
    node.height = 36.0;
  } else {
    node.width = std::max(140.0, titleW);
    node.height = 46.0;
  }
}

void layoutNodePorts(DiagramNode &node) {
  std::vector<size_t> westIdx;
  std::vector<size_t> eastIdx;
  for (size_t i = 0; i < node.ports.size(); ++i) {
    if (node.ports[i].side == "WEST")
      westIdx.push_back(i);
    else
      eastIdx.push_back(i);
  }
  double topOffset = (node.kind == "instance") ? 36.0 : 0.0;
  double availH = std::max(20.0, node.height - topOffset);

  for (size_t k = 0; k < westIdx.size(); ++k) {
    auto &p = node.ports[westIdx[k]];
    p.x = 0.0;
    p.y = topOffset + ((availH * (static_cast<double>(k) + 0.5)) /
                       static_cast<double>(westIdx.size()));
  }
  for (size_t k = 0; k < eastIdx.size(); ++k) {
    auto &p = node.ports[eastIdx[k]];
    p.x = node.width;
    p.y = topOffset + ((availH * (static_cast<double>(k) + 0.5)) /
                       static_cast<double>(eastIdx.size()));
  }
}

void assignBlockLayers(DiagramGraph &graph,
                       const std::unordered_map<std::string, size_t> &byId) {
  bool hasInternal = false;
  for (auto &n : graph.nodes) {
    if (isLeftBoundaryKind(n.kind)) {
      n.layer = 0;
    } else if (!isRightBoundaryKind(n.kind)) {
      n.layer = 1;
      hasInternal = true;
    }
  }
  size_t maxPass = std::min<size_t>(graph.nodes.size(), 16U);
  for (size_t pass = 0; pass < maxPass; ++pass) {
    for (const auto &e : graph.edges) {
      auto sit = byId.find(e.sourceNode);
      auto tit = byId.find(e.targetNode);
      if (sit == byId.end() || tit == byId.end() || sit->second >= tit->second)
        continue;
      const auto &sn = graph.nodes[sit->second];
      auto &tn = graph.nodes[tit->second];
      if (!isRightBoundaryKind(tn.kind) && !isLeftBoundaryKind(tn.kind))
        tn.layer = std::max(tn.layer, sn.layer + 1);
    }
  }
  int maxInternal = hasInternal ? 1 : 0;
  for (const auto &n : graph.nodes) {
    if (!isLeftBoundaryKind(n.kind) && !isRightBoundaryKind(n.kind))
      maxInternal = std::max(maxInternal, n.layer);
  }
  int rightLayer = maxInternal + 1;
  for (auto &n : graph.nodes) {
    if (isRightBoundaryKind(n.kind))
      n.layer = rightLayer;
  }
}

void assignDirectedLayers(DiagramGraph &graph,
                          const std::unordered_map<std::string, size_t> &byId) {
  for (auto &n : graph.nodes)
    n.layer = (n.kind == "fsm_initial" || n.kind == "proc_trigger" ||
               n.kind == "seq_entry" || n.kind == "fsm_trigger")
                  ? 0
                  : 1;
  bool anyZero = std::any_of(graph.nodes.begin(), graph.nodes.end(),
                             [](const DiagramNode &n) { return n.layer == 0; });
  if (!anyZero && !graph.nodes.empty())
    graph.nodes.front().layer = 0;

  size_t maxPass = std::min<size_t>(graph.nodes.size(), 24U);
  for (size_t pass = 0; pass < maxPass; ++pass) {
    for (const auto &e : graph.edges) {
      if (e.style == "dashed")
        continue;
      auto sit = byId.find(e.sourceNode);
      auto tit = byId.find(e.targetNode);
      if (sit == byId.end() || tit == byId.end())
        continue;
      if (sit->second < tit->second) {
        graph.nodes[tit->second].layer =
            std::max(graph.nodes[tit->second].layer,
                     graph.nodes[sit->second].layer + 1);
      }
    }
  }
}

void adjustCanvasForSelfLoops(
    DiagramGraph &graph,
    const std::unordered_map<std::string, size_t> &byId) {
  double shiftX = 0.0;
  double shiftY = 0.0;
  double maxRight = 0.0;
  double maxBottom = 0.0;
  for (const auto &e : graph.edges) {
    if (e.sourceNode != e.targetNode)
      continue;
    auto it = byId.find(e.sourceNode);
    if (it == byId.end())
      continue;
    const auto &sn = graph.nodes[it->second];
    double midX = sn.x + (sn.width * 0.5);
    double labelHalfW =
        e.label.empty() ? 0.0
                        : ((static_cast<double>(e.label.size()) * 3.6) + 12.0);
    double reqMinX = std::min(sn.x - 32.0, midX - labelHalfW);
    double reqTopY = sn.y - (e.label.empty() ? 42.0 : 52.0);
    if (reqMinX < 16.0)
      shiftX = std::max(shiftX, 16.0 - reqMinX);
    if (reqTopY < 32.0)
      shiftY = std::max(shiftY, 32.0 - reqTopY);
    maxRight =
        std::max({maxRight, sn.x + sn.width + 52.0, midX + labelHalfW + 20.0});
    maxBottom = std::max(maxBottom, sn.y + sn.height + 24.0);
  }
  if (shiftX > 0.0 || shiftY > 0.0) {
    for (auto &n : graph.nodes) {
      n.x += shiftX;
      n.y += shiftY;
    }
    graph.width += shiftX;
    graph.height += shiftY;
  }
  if (maxRight > 0.0) {
    graph.width = std::max(graph.width, maxRight + shiftX);
    graph.height = std::max(graph.height, maxBottom + shiftY);
  }
}

std::unordered_set<std::string>
collectSelfLoopNodeIds(const DiagramGraph &graph) {
  std::unordered_set<std::string> ids;
  for (const auto &e : graph.edges) {
    if (e.sourceNode == e.targetNode)
      ids.insert(e.sourceNode);
  }
  return ids;
}

void placeLayeredCoordinates(
    DiagramGraph &graph,
    const std::unordered_map<std::string, size_t> &byId) {
  std::unordered_set<std::string> selfLoopNodes = collectSelfLoopNodeIds(graph);
  std::map<int, std::vector<size_t>> layers;
  for (size_t i = 0; i < graph.nodes.size(); ++i) {
    graph.nodes[i].order = static_cast<int>(layers[graph.nodes[i].layer].size());
    layers[graph.nodes[i].layer].push_back(i);
  }

  constexpr double kLeftPad = 36.0;
  constexpr double kTopHeader = 54.0;
  constexpr double kHGap = 92.0;
  constexpr double kVGap = 24.0;
  constexpr double kSelfLoopTopExtra = 48.0;

  double maxColHeight = 0.0;
  std::map<int, double> colWidths;
  std::map<int, double> colHeights;
  for (const auto &[lyr, idxs] : layers) {
    double cw = 0.0;
    double ch = 0.0;
    for (size_t k = 0; k < idxs.size(); ++k) {
      const auto &n = graph.nodes[idxs[k]];
      cw = std::max(cw, n.width);
      double extraTop =
          (selfLoopNodes.count(n.id) > 0U) ? kSelfLoopTopExtra : 0.0;
      ch += extraTop + n.height + (k > 0U ? kVGap : 0.0);
    }
    colWidths[lyr] = cw;
    colHeights[lyr] = ch;
    maxColHeight = std::max(maxColHeight, ch);
  }

  double curX = kLeftPad;
  for (const auto &[lyr, idxs] : layers) {
    double curY = kTopHeader + ((maxColHeight - colHeights[lyr]) * 0.5);
    for (size_t idx : idxs) {
      auto &n = graph.nodes[idx];
      if (selfLoopNodes.count(n.id) > 0U)
        curY += kSelfLoopTopExtra;
      n.x = curX + ((colWidths[lyr] - n.width) * 0.5);
      n.y = curY;
      layoutNodePorts(n);
      curY += n.height + kVGap;
    }
    curX += colWidths[lyr] + kHGap;
  }

  double totalW = layers.empty() ? 360.0 : (curX - kHGap + kLeftPad);
  double totalH = kTopHeader + maxColHeight + 36.0;
  graph.width = std::max(360.0, totalW);
  graph.height = std::max(180.0, totalH);
  adjustCanvasForSelfLoops(graph, byId);
}

bool isDiagramAsciiAlpha(unsigned char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool isDiagramAsciiAlnum(unsigned char ch) {
  return isDiagramAsciiAlpha(ch) || (ch >= '0' && ch <= '9');
}

void appendDiagramHexEscape(std::string &out, unsigned char ch) {
  static constexpr std::array<char, 16> kHex = {
      '0', '1', '2', '3', '4', '5', '6', '7',
      '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  out += "__";
  out.push_back(kHex[(ch >> 4U) & 0x0FU]);
  out.push_back(kHex[ch & 0x0FU]);
}

} // namespace

namespace detail {

std::string sanitizeDiagramId(std::string_view raw) {
  if (raw.empty())
    return "__empty";
  std::string out;
  out.reserve(raw.size() + 8U);
  for (size_t i = 0; i < raw.size(); ++i) {
    auto ch = static_cast<unsigned char>(raw[i]);
    if (i == 0U) {
      if (isDiagramAsciiAlpha(ch))
        out.push_back(static_cast<char>(ch));
      else
        appendDiagramHexEscape(out, ch);
      continue;
    }
    if (isDiagramAsciiAlnum(ch)) {
      out.push_back(static_cast<char>(ch));
      continue;
    }
    bool isolatedUnderscore =
        (ch == '_') &&
        (i > 1U || isDiagramAsciiAlpha(static_cast<unsigned char>(raw[0]))) &&
        isDiagramAsciiAlnum(static_cast<unsigned char>(raw[i - 1U])) &&
        (i + 1U < raw.size()) &&
        isDiagramAsciiAlnum(static_cast<unsigned char>(raw[i + 1U]));
    if (isolatedUnderscore)
      out.push_back('_');
    else
      appendDiagramHexEscape(out, ch);
  }
  return out;
}

std::string formatPortWidthSuffix(unsigned width) {
  return (width > 1U) ? ("[" + std::to_string(width) + "]") : std::string();
}

std::string formatDiagramExpr(const StructuredExpr *expr) {
  return formatExprImpl(expr, 0);
}

void computeDiagramLayout(DiagramGraph &graph) {
  std::unordered_map<std::string, size_t> byId;
  for (size_t i = 0; i < graph.nodes.size(); ++i) {
    sizeSingleNode(graph.nodes[i]);
    byId[graph.nodes[i].id] = i;
  }
  if (graph.kind == DiagramKind::Block)
    assignBlockLayers(graph, byId);
  else
    assignDirectedLayers(graph, byId);
  placeLayeredCoordinates(graph, byId);
}

} // namespace detail

bool resolveDiagramOutputFormat(bool hasExplicitFormat,
                                DiagramFormat explicitFormat,
                                std::string_view outputPath,
                                DiagramFormat &resolvedOut,
                                std::string &errOut,
                                std::string_view formatFlagName) {
  if (hasExplicitFormat) {
    resolvedOut = explicitFormat;
    return true;
  }
  if (outputPath.empty() || outputPath == "-") {
    resolvedOut = DiagramFormat::Json;
    return true;
  }
  std::string ext = asciiLowerExt(outputPath);
  if (ext == ".json") {
    resolvedOut = DiagramFormat::Json;
    return true;
  }
  if (ext == ".svg") {
    resolvedOut = DiagramFormat::Svg;
    return true;
  }
  if (ext == ".mmd" || ext == ".mermaid") {
    resolvedOut = DiagramFormat::Mermaid;
    return true;
  }
  errOut = "cannot infer diagram format from output path '" +
           std::string(outputPath) +
           "' (expected .json, .svg, .mmd, or .mermaid, or pass " +
           std::string(formatFlagName) + ")";
  return false;
}

const StructuredModule *
selectDiagramModule(const StructuredProgram &program,
                    std::string_view topName) {
  if (!topName.empty()) {
    for (const auto &m : program.modules) {
      if (m.specializedName == topName)
        return &m;
    }
    const StructuredModule *byBase = nullptr;
    for (const auto &m : program.modules) {
      if (m.baseModuleName == topName)
        byBase = &m;
    }
    return byBase;
  }
  if (!program.topModule.empty()) {
    for (const auto &m : program.modules) {
      if (m.specializedName == program.topModule ||
          m.baseModuleName == program.topModule) {
        return &m;
      }
    }
  }
  for (const auto &m : program.modules) {
    if (m.isTop)
      return &m;
  }
  return program.modules.empty() ? nullptr : &program.modules.back();
}

DiagramGraph buildModuleDiagram(const StructuredModule &mod, DiagramKind kind) {
  switch (kind) {
  case DiagramKind::Block:
    return BlockDiagramBuilder(mod).build();
  case DiagramKind::Fsm:
    return FsmDiagramBuilder(mod).build();
  case DiagramKind::Flow:
    return FlowDiagramBuilder(mod).build();
  }
  return BlockDiagramBuilder(mod).build();
}

bool buildProgramDiagram(const StructuredProgram &program,
                         std::string_view topName, DiagramKind kind,
                         DiagramGraph &out, std::string &errOut) {
  const StructuredModule *target = selectDiagramModule(program, topName);
  if (target == nullptr) {
    if (!topName.empty()) {
      errOut = "top module '" + std::string(topName) + "' not found";
    } else {
      errOut = "no module available to generate diagram";
    }
    return false;
  }
  out = buildModuleDiagram(*target, kind);
  return true;
}

} // namespace nsx::diagram
