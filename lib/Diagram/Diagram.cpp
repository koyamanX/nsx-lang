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

std::string joinGuards(const std::vector<std::string> &guards) {
  std::string out;
  for (const auto &g : guards) {
    if (g.empty())
      continue;
    if (!out.empty())
      out += " && ";
    out += g;
  }
  return out;
}

std::string negateGuard(const std::string &cond) {
  if (cond.empty())
    return "!cond";
  return "!(" + cond + ")";
}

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

  std::unordered_map<std::string, unsigned> internalSigWidths_;
  std::unordered_map<std::string, std::vector<SignalDriverLink>> sigDrivers_;
  std::unordered_map<std::string, const StructuredFuncDef *> funcSelfDefs_;
  std::set<std::tuple<std::string, std::string, std::string>> seenEdgeKeys_;

  bool hasModuleCtrlNode_ = false;
  EndpointRef moduleCtrlRef_;
  size_t moduleCtrlInsertPos_ = 0;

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
      if (!p.isImplicit && p.dir != StructuredPort::Dir::Output)
        addBoundaryDataNode(p, /*isLeft=*/true);
    }
    for (const auto &cp : mod_.controlPorts) {
      if (cp.kind == StructuredControlPort::Kind::FuncIn)
        addBoundaryControlNode(cp, /*isFuncIn=*/true);
    }
  }

  void createRightBoundaryNodes() {
    for (const auto &p : mod_.ports) {
      if (!p.isImplicit && p.dir == StructuredPort::Dir::Output)
        addBoundaryDataNode(p, /*isLeft=*/false);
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
      internalSigWidths_[sig.name] = sig.width;
    for (const auto &fd : mod_.funcDefs) {
      if (fd.kind == StructuredFuncDef::Kind::FuncSelf)
        funcSelfDefs_[fd.name] = &fd;
    }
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

  void collectExprEndpointRefs(const StructuredExpr *e,
                               std::vector<SignalDriverLink> &out) const {
    if (e == nullptr)
      return;
    if (e->kind == StructuredExpr::Kind::SignalRef) {
      auto bit = boundDataIn_.find(e->name);
      if (bit != boundDataIn_.end()) {
        SignalDriverLink link;
        link.isDirectEndpoint = true;
        link.endpoint = bit->second;
        link.width = bit->second.bitWidth;
        link.loc = ensureLoc(e->loc, bit->second.loc);
        out.push_back(std::move(link));
        return;
      }
      if (internalSigWidths_.count(e->name) > 0U) {
        SignalDriverLink link;
        link.isDirectEndpoint = false;
        link.upstreamSignal = e->name;
        link.width = internalSigWidths_.at(e->name);
        link.loc = ensureLoc(e->loc, modLoc_);
        out.push_back(std::move(link));
      }
      return;
    }
    if (e->kind == StructuredExpr::Kind::SubmodulePortRef &&
        !e->isControlPort) {
      tryPushInstDataOutLink(e->instanceName, e->memberName, e->loc, out);
      return;
    }
    if (e->kind == StructuredExpr::Kind::Call &&
        e->callKind == StructuredExpr::CallKind::SubmoduleFuncIn &&
        !e->returnSignalName.empty()) {
      tryPushInstDataOutLink(e->instanceName, e->returnSignalName, e->loc, out);
    }
    for (const auto &ch : e->args)
      collectExprEndpointRefs(ch.get(), out);
    for (const auto &ca : e->callArgs)
      collectExprEndpointRefs(ca.expr.get(), out);
  }

  void recordAssignDriversForTarget(const StructuredAssignTarget &tgt,
                                    const StructuredExpr *rhs) {
    bool isInternal =
        (tgt.kind == StructuredAssignTarget::Kind::Signal ||
         tgt.kind == StructuredAssignTarget::Kind::StructMember ||
         tgt.kind == StructuredAssignTarget::Kind::WholeStruct ||
         tgt.kind == StructuredAssignTarget::Kind::MemWord ||
         tgt.kind == StructuredAssignTarget::Kind::VariableBitSelect ||
         tgt.kind == StructuredAssignTarget::Kind::VariableSlice) &&
        internalSigWidths_.count(tgt.name) > 0U;
    if (!isInternal)
      return;
    collectExprEndpointRefs(rhs, sigDrivers_[tgt.name]);
  }

  void walkSeqStagesPass1(const std::vector<StructuredSeqStage> &stages) {
    for (const auto &stg : stages) {
      for (const auto &s : stg.initStmts)
        walkStmtPass1(s.get());
      for (const auto &s : stg.updateStmts)
        walkStmtPass1(s.get());
      for (const auto &s : stg.body)
        walkStmtPass1(s.get());
      walkSeqStagesPass1(stg.subStages);
    }
  }

  void walkStmtPass1(const StructuredStmt *st) {
    if (st == nullptr)
      return;
    switch (st->kind) {
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
      if (st->isUnpack) {
        for (const auto &ut : st->unpackTargets)
          recordAssignDriversForTarget(ut, st->rhs.get());
      } else {
        recordAssignDriversForTarget(st->target, st->rhs.get());
      }
      return;
    case StructuredStmt::Kind::IfStmt:
      for (const auto &s : st->thenBody)
        walkStmtPass1(s.get());
      for (const auto &s : st->elseBody)
        walkStmtPass1(s.get());
      return;
    case StructuredStmt::Kind::AltStmt:
    case StructuredStmt::Kind::AnyStmt:
      for (const auto &br : st->branches) {
        for (const auto &s : br.body)
          walkStmtPass1(s.get());
      }
      for (const auto &s : st->elseBody)
        walkStmtPass1(s.get());
      return;
    case StructuredStmt::Kind::BlockStmt:
    case StructuredStmt::Kind::StateBlockStmt:
      for (const auto &s : st->stmts)
        walkStmtPass1(s.get());
      return;
    case StructuredStmt::Kind::SeqBlock:
      walkSeqStagesPass1(st->seqStages);
      return;
    default:
      return;
    }
  }

  void collectSignalDriversAllRegions() {
    for (const auto &s : mod_.topStmts)
      walkStmtPass1(s.get());
    for (const auto &fd : mod_.funcDefs) {
      for (const auto &s : fd.body)
        walkStmtPass1(s.get());
    }
    for (const auto &pd : mod_.procDefs) {
      for (const auto &s : pd.body)
        walkStmtPass1(s.get());
    }
    for (const auto &sb : mod_.stateBlocks) {
      for (const auto &s : sb.body)
        walkStmtPass1(s.get());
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
    EndpointRef sourceRef;
    std::unordered_set<std::string> activeFuncSelfs;
    size_t emittedControlCount = 0;
  };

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
      auto bit = boundCtrlOut_.find(call.calleeName);
      if (bit != boundCtrlOut_.end()) {
        EndpointRef src = activeControlSource(ctx);
        addBlockEdge(src, bit->second,
                     {"control", "func_out", call.calleeName, 0, call.loc});
        ++ctx.emittedControlCount;
      }
      return;
    }
    if (call.target == CalleeCallSpec::Target::FuncSelf &&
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

  void walkStmtPass2(const StructuredStmt *st, ControlTraceContext &ctx,
                     bool emitData) {
    if (st == nullptr)
      return;
    switch (st->kind) {
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
    case StructuredStmt::Kind::ReturnStmt:
      handleAssignStmtPass2(*st, ctx, emitData);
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
    ControlTraceContext ctx;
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
    } else {
      ctx.activeFuncSelfs.insert(fd.name);
    }

    bool traceCtrlHere = (fd.kind != StructuredFuncDef::Kind::FuncSelf);
    for (const auto &s : fd.body) {
      if (traceCtrlHere) {
        walkStmtPass2(s.get(), ctx, /*emitData=*/true);
      } else {
        ControlTraceContext dataOnlyCtx;
        dataOnlyCtx.activeFuncSelfs = modFuncSelfNames();
        walkStmtPass2(s.get(), dataOnlyCtx, /*emitData=*/true);
      }
    }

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
    collectAllStateBodies();
    createFsmNodes();
    emitStateTransitions();
    emitExternalTransitions();
    detail::computeDiagramLayout(graph_);
    return std::move(graph_);
  }

private:
  const StructuredModule &mod_;
  SourceLoc modLoc_;
  DiagramGraph graph_;
  std::vector<CollectedStateBody> stateBodies_;
  std::unordered_map<std::string, SourceLoc> stateLocByKey_;
  std::unordered_map<std::string, std::string> stateNodeIdByKey_;
  std::unordered_map<std::string, std::string> stateNodeIdByName_;
  std::unordered_map<std::string, std::string> triggerNodeByKey_;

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

  void scanExprStateTransitions(const StructuredExpr *e,
                                const std::string &srcNodeId,
                                const std::string &fsmName,
                                const std::vector<std::string> &guards) {
    if (e == nullptr)
      return;
    if (e->kind == StructuredExpr::Kind::Call &&
        e->callKind == StructuredExpr::CallKind::StateTransition) {
      std::string dst = resolveStateNodeId(fsmName, e->name);
      addTransitionEdge(srcNodeId, dst, joinGuards(guards), e->loc);
    }
    for (const auto &ch : e->args)
      scanExprStateTransitions(ch.get(), srcNodeId, fsmName, guards);
    for (const auto &ca : e->callArgs)
      scanExprStateTransitions(ca.expr.get(), srcNodeId, fsmName, guards);
  }

  void walkStateStmtList(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      const std::string &srcNodeId, const std::string &fsmName,
      std::vector<std::string> &guards, bool skipNestedStateBlocks) {
    for (const auto &sp : stmts) {
      if (!sp)
        continue;
      walkSingleStateStmt(*sp, srcNodeId, fsmName, guards,
                          skipNestedStateBlocks);
    }
  }

  void walkSingleStateStmt(const StructuredStmt &st,
                           const std::string &srcNodeId,
                           const std::string &fsmName,
                           std::vector<std::string> &guards,
                           bool skipNestedStateBlocks) {
    switch (st.kind) {
    case StructuredStmt::Kind::GotoStmt:
      if (!st.isSeqLabel) {
        std::string effFsm = st.fsmName.empty() ? fsmName : st.fsmName;
        std::string dst = resolveStateNodeId(effFsm, st.targetName);
        addTransitionEdge(srcNodeId, dst, joinGuards(guards), st.loc);
      }
      return;
    case StructuredStmt::Kind::InvokeStmt:
      if (st.invokeKind == StructuredStmt::InvokeKind::StateCall) {
        std::string dst = resolveStateNodeId(fsmName, st.calleeName);
        addTransitionEdge(srcNodeId, dst, joinGuards(guards), st.loc);
      }
      for (const auto &ca : st.callArgs)
        scanExprStateTransitions(ca.expr.get(), srcNodeId, fsmName, guards);
      return;
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
    case StructuredStmt::Kind::ReturnStmt:
      scanExprStateTransitions(st.rhs.get(), srcNodeId, fsmName, guards);
      return;
    case StructuredStmt::Kind::IfStmt: {
      std::string cText = detail::formatDiagramExpr(st.cond.get());
      guards.push_back(cText);
      walkStateStmtList(st.thenBody, srcNodeId, fsmName, guards,
                        skipNestedStateBlocks);
      guards.pop_back();
      if (!st.elseBody.empty()) {
        guards.push_back(negateGuard(cText));
        walkStateStmtList(st.elseBody, srcNodeId, fsmName, guards,
                          skipNestedStateBlocks);
        guards.pop_back();
      }
      return;
    }
    case StructuredStmt::Kind::AltStmt:
    case StructuredStmt::Kind::AnyStmt:
      for (const auto &br : st.branches) {
        guards.push_back(detail::formatDiagramExpr(br.cond.get()));
        walkStateStmtList(br.body, srcNodeId, fsmName, guards,
                          skipNestedStateBlocks);
        guards.pop_back();
      }
      if (!st.elseBody.empty()) {
        guards.emplace_back("else");
        walkStateStmtList(st.elseBody, srcNodeId, fsmName, guards,
                          skipNestedStateBlocks);
        guards.pop_back();
      }
      return;
    case StructuredStmt::Kind::BlockStmt:
      walkStateStmtList(st.stmts, srcNodeId, fsmName, guards,
                        skipNestedStateBlocks);
      return;
    case StructuredStmt::Kind::StateBlockStmt:
      if (!skipNestedStateBlocks) {
        walkStateStmtList(st.stmts, srcNodeId, fsmName, guards,
                          skipNestedStateBlocks);
      }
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
      std::vector<std::string> guards;
      walkStateStmtList(*sb.stmts, srcId, sb.fsmName, guards,
                        /*skipNestedStateBlocks=*/true);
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

  static bool regionHasExternalStateJump(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts) {
    for (const auto &sp : stmts) {
      if (!sp || sp->kind == StructuredStmt::Kind::StateBlockStmt)
        continue;
      if (sp->kind == StructuredStmt::Kind::GotoStmt && !sp->isSeqLabel)
        return true;
      if (sp->kind == StructuredStmt::Kind::InvokeStmt &&
          sp->invokeKind == StructuredStmt::InvokeKind::StateCall) {
        return true;
      }
      if (regionHasExternalStateJump(sp->thenBody) ||
          regionHasExternalStateJump(sp->elseBody) ||
          regionHasExternalStateJump(sp->stmts)) {
        return true;
      }
      for (const auto &br : sp->branches) {
        if (regionHasExternalStateJump(br.body))
          return true;
      }
    }
    return false;
  }

  void scanExternalRegion(
      const std::string &ownerKind, const std::string &ownerName,
      const SourceLoc &ownerLoc,
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts) {
    if (mod_.fsmStates.empty() || !regionHasExternalStateJump(stmts))
      return;
    std::string srcId =
        getOrCreateExternalTriggerNode(ownerKind, ownerName, ownerLoc);
    std::vector<std::string> guards;
    walkStateStmtList(stmts, srcId, "", guards,
                      /*skipNestedStateBlocks=*/true);
  }

  void emitExternalTransitions() {
    scanExternalRegion("module", graph_.moduleName, modLoc_, mod_.topStmts);
    for (const auto &fd : mod_.funcDefs)
      scanExternalRegion("func", fd.name, fd.loc, fd.body);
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
  std::unordered_map<std::string, unsigned> labelToStageIdx;
  std::unordered_map<unsigned, std::string> stageIdxToNodeId;
  std::vector<SeqPendingJump> pendingLabelJumps;
};

struct FlowCallerContext {
  std::string ownerKind;
  std::string ownerName;
  std::string fixedNodeId; // Non-empty when inside a `proc` or `seq_stage`
  std::string currentProcName;
  SourceLoc ownerLoc;
  SeqBuildEnv *seqEnv = nullptr;
  unsigned seqStageIdx = 0;
  bool *unconditionalSeqGoto = nullptr;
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
    createDeclaredProcNodes();
    scanRegionsForFlow();
    detail::computeDiagramLayout(graph_);
    return std::move(graph_);
  }

private:
  const StructuredModule &mod_;
  SourceLoc modLoc_;
  DiagramGraph graph_;
  std::unordered_map<std::string, std::string> procNodeByName_;
  std::unordered_map<std::string, std::string> triggerNodeByKey_;
  std::unordered_map<std::string, std::string> finishNodeByProc_;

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
    std::string key = procName.empty() ? "__anon" : procName;
    auto it = finishNodeByProc_.find(key);
    if (it != finishNodeByProc_.end())
      return it->second;
    DiagramNode node;
    node.id = "finish_" + detail::sanitizeDiagramId(key);
    node.label = procName.empty() ? "finish" : ("finish (" + procName + ")");
    node.kind = "proc_finish";
    node.loc = ensureLoc(loc, modLoc_);
    node.properties.push_back({"target_proc", procName});
    finishNodeByProc_[key] = node.id;
    std::string id = node.id;
    graph_.nodes.push_back(std::move(node));
    return id;
  }

  void addFlowEdge(const std::string &srcId, const std::string &dstId,
                   const std::string &style, const std::string &label,
                   const SourceLoc &loc) {
    if (srcId.empty() || dstId.empty())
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

  void recordProcActivation(const std::string &calleeProc,
                            const FlowCallerContext &ctx,
                            const std::vector<std::string> &guards,
                            const SourceLoc &callLoc) {
    auto pit = procNodeByName_.find(calleeProc);
    if (pit == procNodeByName_.end())
      return;
    std::string srcId = ensureCallerNode(ctx);
    addFlowEdge(srcId, pit->second, "solid", joinGuards(guards), callLoc);
  }

  void scanExprForProcCalls(const StructuredExpr *e,
                            const FlowCallerContext &ctx,
                            const std::vector<std::string> &guards) {
    if (e == nullptr)
      return;
    if (e->kind == StructuredExpr::Kind::Call &&
        (e->callKind == StructuredExpr::CallKind::ProcInvoke ||
         e->callKind == StructuredExpr::CallKind::ProcCall)) {
      recordProcActivation(e->name, ctx, guards, e->loc);
    }
    for (const auto &ch : e->args)
      scanExprForProcCalls(ch.get(), ctx, guards);
    for (const auto &ca : e->callArgs)
      scanExprForProcCalls(ca.expr.get(), ctx, guards);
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
    node.id = detail::sanitizeDiagramId(seqId) + "_stage_" +
              std::to_string(stg.stageIndex);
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
    bool uncondJump = false;
    FlowCallerContext stgCtx{"seq_stage",          stageNodeId,
                             stageNodeId,          env.currentProcName,
                             modLoc_,              &env,
                             stageIdx,             &uncondJump};
    std::vector<std::string> localGuards;
    walkFlowStmtList(stmts, stgCtx, localGuards);
    return uncondJump;
  }

  void connectSeqLoopStage(const StructuredSeqStage &stg,
                           const std::string &nodeId, SeqBuildEnv &env) {
    std::string condLbl = detail::formatDiagramExpr(stg.cond.get());
    std::string edgeLbl = condLbl.empty() ? "loop" : condLbl;
    if (stg.subStages.empty()) {
      addFlowEdge(nodeId, nodeId, "dashed",
                  condLbl.empty() ? "loop_back" : condLbl, stg.loc);
      return;
    }
    BuiltSeqSpan bodySpan = buildSeqStageSequence(stg.subStages, env);
    if (!bodySpan.entryNodeId.empty())
      addFlowEdge(nodeId, bodySpan.entryNodeId, "solid", edgeLbl, stg.loc);
    for (const auto &be : bodySpan.openExits)
      addFlowEdge(be, nodeId, "dashed", "loop_back", stg.loc);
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
        connectSeqLoopStage(stg, nodeId, env);
        prevExits.push_back(nodeId);
        continue;
      }

      if (!scanSeqStageBody(stg.body, nodeId, stg.stageIndex, env))
        prevExits.push_back(nodeId);
    }
    span.openExits = std::move(prevExits);
    return span;
  }

  void handleSeqBlockStmt(const StructuredStmt &st,
                          const FlowCallerContext &ctx,
                          const std::vector<std::string> &guards) {
    if (st.seqStages.empty())
      return;
    SeqBuildEnv env;
    env.seqId = st.seqMeta.seqId.empty() ? "__seq" : st.seqMeta.seqId;
    env.currentProcName = ctx.currentProcName;
    for (const auto &[lbl, sIdx] : st.seqMeta.labelStages)
      env.labelToStageIdx[lbl] = sIdx;

    std::string entryCallerId = ctx.fixedNodeId;
    if (entryCallerId.empty()) {
      DiagramNode entryNode;
      entryNode.id = "seq_entry_" + detail::sanitizeDiagramId(env.seqId);
      entryNode.label =
          ctx.ownerKind + " " + ctx.ownerName + " (" + env.seqId + ")";
      entryNode.kind = "seq_entry";
      entryNode.loc = ensureLoc(st.loc, modLoc_);
      entryNode.properties.push_back({"seq_id", env.seqId});
      entryNode.properties.push_back({"owner_kind", ctx.ownerKind});
      entryNode.properties.push_back({"owner_name", ctx.ownerName});
      entryCallerId = entryNode.id;
      graph_.nodes.push_back(std::move(entryNode));
    }

    BuiltSeqSpan span = buildSeqStageSequence(st.seqStages, env);
    if (!span.entryNodeId.empty()) {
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

  void walkFlowStmtList(
      const std::vector<std::shared_ptr<StructuredStmt>> &stmts,
      const FlowCallerContext &ctx, std::vector<std::string> &guards) {
    for (const auto &sp : stmts) {
      if (sp)
        walkSingleFlowStmt(*sp, ctx, guards);
    }
  }

  void walkSingleFlowStmt(const StructuredStmt &st,
                          const FlowCallerContext &ctx,
                          std::vector<std::string> &guards) {
    switch (st.kind) {
    case StructuredStmt::Kind::GotoStmt:
      if (st.isSeqLabel && ctx.seqEnv != nullptr) {
        ctx.seqEnv->pendingLabelJumps.push_back(
            {ctx.fixedNodeId, ctx.seqStageIdx, st.targetName,
             joinGuards(guards), st.loc});
        if (guards.empty() && ctx.unconditionalSeqGoto != nullptr)
          *ctx.unconditionalSeqGoto = true;
      }
      return;
    case StructuredStmt::Kind::InvokeStmt:
      for (const auto &ca : st.callArgs)
        scanExprForProcCalls(ca.expr.get(), ctx, guards);
      if (st.invokeKind == StructuredStmt::InvokeKind::ProcInvoke ||
          st.invokeKind == StructuredStmt::InvokeKind::ProcCall) {
        recordProcActivation(st.calleeName, ctx, guards, st.loc);
      }
      return;
    case StructuredStmt::Kind::FinishStmt: {
      std::string targetProc =
          st.targetName.empty() ? ctx.currentProcName : st.targetName;
      std::string srcId = ensureCallerNode(ctx);
      std::string finId = ensureFinishNode(targetProc, st.loc);
      addFlowEdge(srcId, finId, "solid", joinGuards(guards), st.loc);
      return;
    }
    case StructuredStmt::Kind::SeqBlock:
      handleSeqBlockStmt(st, ctx, guards);
      return;
    case StructuredStmt::Kind::ContinuousAssign:
    case StructuredStmt::Kind::RegAssign:
    case StructuredStmt::Kind::VarAssign:
    case StructuredStmt::Kind::ReturnStmt:
      scanExprForProcCalls(st.rhs.get(), ctx, guards);
      return;
    case StructuredStmt::Kind::IfStmt: {
      scanExprForProcCalls(st.cond.get(), ctx, guards);
      std::string cText = detail::formatDiagramExpr(st.cond.get());
      guards.push_back(cText);
      walkFlowStmtList(st.thenBody, ctx, guards);
      guards.pop_back();
      if (!st.elseBody.empty()) {
        guards.push_back(negateGuard(cText));
        walkFlowStmtList(st.elseBody, ctx, guards);
        guards.pop_back();
      }
      return;
    }
    case StructuredStmt::Kind::AltStmt:
    case StructuredStmt::Kind::AnyStmt:
      for (const auto &br : st.branches) {
        scanExprForProcCalls(br.cond.get(), ctx, guards);
        guards.push_back(detail::formatDiagramExpr(br.cond.get()));
        walkFlowStmtList(br.body, ctx, guards);
        guards.pop_back();
      }
      if (!st.elseBody.empty()) {
        guards.emplace_back("else");
        walkFlowStmtList(st.elseBody, ctx, guards);
        guards.pop_back();
      }
      return;
    case StructuredStmt::Kind::BlockStmt:
      walkFlowStmtList(st.stmts, ctx, guards);
      return;
    case StructuredStmt::Kind::StateBlockStmt: {
      FlowCallerContext sbCtx{"state", st.stateName, "", ctx.currentProcName,
                              ensureLoc(st.loc, ctx.ownerLoc)};
      walkFlowStmtList(st.stmts, sbCtx, guards);
      return;
    }
    default:
      return;
    }
  }

  void scanRegionsForFlow() {
    std::vector<std::string> guards;
    FlowCallerContext topCtx{"module", graph_.moduleName, "", "", modLoc_};
    walkFlowStmtList(mod_.topStmts, topCtx, guards);

    for (const auto &fd : mod_.funcDefs) {
      guards.clear();
      FlowCallerContext fnCtx{"func", fd.name, "", "",
                              ensureLoc(fd.loc, modLoc_)};
      walkFlowStmtList(fd.body, fnCtx, guards);
    }
    for (const auto &sb : mod_.stateBlocks) {
      guards.clear();
      FlowCallerContext sbCtx{"state", sb.stateName, "", "",
                              ensureLoc(sb.loc, modLoc_)};
      walkFlowStmtList(sb.body, sbCtx, guards);
    }
    for (const auto &pd : mod_.procDefs) {
      guards.clear();
      std::string procId = procNodeByName_.at(pd.name);
      FlowCallerContext pdCtx{"proc", pd.name, procId, pd.name,
                              ensureLoc(pd.loc, modLoc_)};
      walkFlowStmtList(pd.body, pdCtx, guards);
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

void placeLayeredCoordinates(DiagramGraph &graph) {
  std::map<int, std::vector<size_t>> layers;
  for (size_t i = 0; i < graph.nodes.size(); ++i) {
    graph.nodes[i].order = static_cast<int>(layers[graph.nodes[i].layer].size());
    layers[graph.nodes[i].layer].push_back(i);
  }

  constexpr double kLeftPad = 36.0;
  constexpr double kTopHeader = 54.0;
  constexpr double kHGap = 92.0;
  constexpr double kVGap = 24.0;

  double maxColHeight = 0.0;
  std::map<int, double> colWidths;
  std::map<int, double> colHeights;
  for (const auto &[lyr, idxs] : layers) {
    double cw = 0.0;
    double ch = 0.0;
    for (size_t k = 0; k < idxs.size(); ++k) {
      const auto &n = graph.nodes[idxs[k]];
      cw = std::max(cw, n.width);
      ch += n.height + (k > 0U ? kVGap : 0.0);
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
}

} // namespace

namespace detail {

std::string sanitizeDiagramId(std::string_view raw) {
  if (raw.empty())
    return "item";
  std::string out;
  out.reserve(raw.size());
  for (unsigned char ch : raw) {
    if (std::isalnum(ch) != 0 || ch == '_')
      out.push_back(static_cast<char>(ch));
    else
      out.push_back('_');
  }
  if (std::isdigit(static_cast<unsigned char>(out.front())) != 0)
    out.insert(out.begin(), 'n');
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
  placeLayeredCoordinates(graph);
}

} // namespace detail

bool resolveDiagramOutputFormat(bool hasExplicitFormat,
                                DiagramFormat explicitFormat,
                                std::string_view outputPath,
                                DiagramFormat &resolvedOut,
                                std::string &errOut) {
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
           "' (expected .json, .svg, .mmd, or .mermaid, or pass --format)";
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
