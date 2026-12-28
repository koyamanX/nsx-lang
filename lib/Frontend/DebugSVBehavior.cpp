// SPDX-License-Identifier: Apache-2.0
#include "DebugSVInternal.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/DebugSVGen.h"
#include "nsx/Frontend/Diagnostic.h" // IWYU pragma: keep
#include "nsx/Frontend/StructuredIR.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::debug_sv_detail {

std::string escapeSVStringLiteral(std::string_view raw) {
  std::string out;
  out.reserve(raw.size() + 4U);
  for (unsigned char c : raw) {
    switch (c) {
    case '\\':
      out += "\\\\";
      break;
    case '"':
      out += "\\\"";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      out.push_back(static_cast<char>(c));
      break;
    }
  }
  return out;
}

std::string castExprToWidth(const std::string &exprText, unsigned srcWidth,
                            unsigned dstWidth) {
  const unsigned dstW = std::max(1U, dstWidth);
  if (srcWidth == dstW)
    return exprText;
  return std::to_string(dstW) + "'(" + exprText + ")";
}

std::string castExprToTargetType(const std::string &exprText, unsigned srcWidth,
                                 unsigned dstWidth,
                                 std::string_view dstStructSvType) {
  (void)dstStructSvType;
  return castExprToWidth(exprText, srcWidth, dstWidth);
}

std::string resolveChildNetSv(const BehaviorSymTable &syms,
                              std::string_view instName,
                              std::string_view portName,
                              std::string_view fallbackPortName) {
  std::string key = joinTwoParts(instName, ".", portName);
  auto it = syms.childPortToNetSv.find(key);
  if (it != syms.childPortToNetSv.end())
    return it->second;
  if (!fallbackPortName.empty()) {
    std::string fbKey = joinTwoParts(instName, ".", fallbackPortName);
    auto fit = syms.childPortToNetSv.find(fbKey);
    if (fit != syms.childPortToNetSv.end())
      return fit->second;
  }
  return {};
}

std::string resolveLocalParamSv(const BehaviorSymTable &syms,
                                std::string_view ctrlName,
                                std::string_view paramName) {
  auto it = syms.byLogical.find(std::string(paramName));
  if (it != syms.byLogical.end())
    return it->second.svIdent;
  std::string synth = defaultDebugSVControlParamName(ctrlName, paramName);
  auto sit = syms.byLogical.find(synth);
  if (sit != syms.byLogical.end())
    return sit->second.svIdent;
  return std::string(paramName);
}

std::string resolveTargetBaseSv(const StructuredAssignTarget &t,
                                const BehaviorSymTable &syms, bool &isInoutOut,
                                bool &isVariableOut) {
  isInoutOut = false;
  isVariableOut = false;
  if (t.kind == StructuredAssignTarget::Kind::SubmodulePort) {
    std::string netSv = resolveChildNetSv(syms, t.instanceName, t.memberName);
    auto it = syms.bySv.find(netSv);
    if (it != syms.bySv.end())
      isInoutOut = it->second.isInout;
    return netSv;
  }
  auto it = syms.byLogical.find(t.name);
  if (it != syms.byLogical.end()) {
    isInoutOut = it->second.isInout;
    isVariableOut = it->second.isVariable;
    return it->second.svIdent;
  }
  return t.name;
}

std::string resolveAssignWriteKey(const StructuredAssignTarget &t,
                                  const BehaviorSymTable &syms, bool isComb) {
  bool isIo = false;
  bool isVar = false;
  std::string baseSv = resolveTargetBaseSv(t, syms, isIo, isVar);
  if (isIo || isVar || baseSv.empty())
    return {};
  if (t.arrayIndex >= 0)
    baseSv += "[" + std::to_string(t.arrayIndex) + "]";
  if ((isComb || t.kind == StructuredAssignTarget::Kind::StructMember) &&
      !t.memberName.empty()) {
    baseSv += "." + t.memberName;
  }
  return baseSv;
}

namespace {

void appendStructElemLeafKeys(const std::string &elemPrefix,
                              const std::string &structSvType,
                              const BehaviorSymTable &syms,
                              std::vector<std::string> &out) {
  auto sit = syms.structDefsBySv.find(structSvType);
  if (sit == syms.structDefsBySv.end() || sit->second.members.empty()) {
    out.push_back(elemPrefix);
    return;
  }
  for (const auto &m : sit->second.members)
    out.push_back(elemPrefix + "." + m.name);
}

} // namespace

std::vector<std::string>
resolveSymbolRegLeafWriteKeys(const BehaviorSymInfo &info,
                              const BehaviorSymTable &syms) {
  std::vector<std::string> out;
  if (!info.isReg || info.svIdent.empty())
    return out;
  if (info.structSvType.empty()) {
    out.push_back(info.svIdent);
    return out;
  }
  if (info.depth > 0U) {
    for (unsigned k = 0; k < info.depth; ++k) {
      appendStructElemLeafKeys(info.svIdent + "[" + std::to_string(k) + "]",
                               info.structSvType, syms, out);
    }
    return out;
  }
  appendStructElemLeafKeys(info.svIdent, info.structSvType, syms, out);
  return out;
}

std::vector<std::string>
resolveRegLeafWriteKeys(const StructuredAssignTarget &t,
                        const BehaviorSymTable &syms) {
  bool isIo = false;
  bool isVar = false;
  std::string baseSv = resolveTargetBaseSv(t, syms, isIo, isVar);
  if (isIo || isVar || baseSv.empty())
    return {};
  std::string elemPrefix = baseSv;
  if (t.arrayIndex >= 0)
    elemPrefix += "[" + std::to_string(t.arrayIndex) + "]";
  if (t.kind == StructuredAssignTarget::Kind::StructMember &&
      !t.memberName.empty()) {
    return {elemPrefix + "." + t.memberName};
  }
  auto it = syms.bySv.find(baseSv);
  if (it != syms.bySv.end() && !it->second.structSvType.empty()) {
    std::vector<std::string> out;
    if (t.arrayIndex < 0 && it->second.depth > 0U)
      return resolveSymbolRegLeafWriteKeys(it->second, syms);
    appendStructElemLeafKeys(elemPrefix, it->second.structSvType, syms, out);
    return out;
  }
  return {elemPrefix};
}

StructuredExpr::CallKind invokeKindToCallKind(StructuredStmt::InvokeKind ik) {
  switch (ik) {
  case StructuredStmt::InvokeKind::FuncIn:
    return StructuredExpr::CallKind::FuncIn;
  case StructuredStmt::InvokeKind::FuncOut:
    return StructuredExpr::CallKind::FuncOut;
  case StructuredStmt::InvokeKind::SubmoduleFuncIn:
    return StructuredExpr::CallKind::SubmoduleFuncIn;
  case StructuredStmt::InvokeKind::ProcCall:
    return StructuredExpr::CallKind::ProcCall;
  case StructuredStmt::InvokeKind::ProcInvoke:
    return StructuredExpr::CallKind::ProcInvoke;
  case StructuredStmt::InvokeKind::StateCall:
    return StructuredExpr::CallKind::StateTransition;
  case StructuredStmt::InvokeKind::FuncSelf:
    return StructuredExpr::CallKind::FuncSelf;
  }
  return StructuredExpr::CallKind::FuncSelf;
}

namespace {

const char *unaryOpToken(UnaryOpKind op) {
  static constexpr std::array<std::pair<UnaryOpKind, const char *>, 10> kTable =
      {{{UnaryOpKind::Plus, "+"},     {UnaryOpKind::Not, "!"},
        {UnaryOpKind::BitNot, "~"},   {UnaryOpKind::RedAnd, "&"},
        {UnaryOpKind::RedXor, "^"},   {UnaryOpKind::RedOr, "|"},
        {UnaryOpKind::RedNand, "~&"}, {UnaryOpKind::RedXnor, "~^"},
        {UnaryOpKind::RedNor, "~|"},  {UnaryOpKind::Negate, "-"}}};
  for (const auto &entry : kTable) {
    if (entry.first == op)
      return entry.second;
  }
  return "!";
}

bool isReductionUnary(UnaryOpKind op) {
  return op == UnaryOpKind::RedAnd || op == UnaryOpKind::RedOr ||
         op == UnaryOpKind::RedXor || op == UnaryOpKind::RedNand ||
         op == UnaryOpKind::RedNor || op == UnaryOpKind::RedXnor;
}

const char *binaryOpToken(BinaryOpKind op) {
  static constexpr std::array<std::pair<BinaryOpKind, const char *>, 18>
      kTable = {{{BinaryOpKind::LogOr, "||"}, {BinaryOpKind::LogAnd, "&&"},
                 {BinaryOpKind::BitOr, "|"},  {BinaryOpKind::BitAnd, "&"},
                 {BinaryOpKind::BitXor, "^"}, {BinaryOpKind::Eq, "=="},
                 {BinaryOpKind::Ne, "!="},    {BinaryOpKind::Lt, "<"},
                 {BinaryOpKind::Le, "<="},    {BinaryOpKind::Gt, ">"},
                 {BinaryOpKind::Ge, ">="},    {BinaryOpKind::Shl, "<<"},
                 {BinaryOpKind::Shr, ">>"},   {BinaryOpKind::Add, "+"},
                 {BinaryOpKind::Sub, "-"},    {BinaryOpKind::Mul, "*"},
                 {BinaryOpKind::Div, "/"},    {BinaryOpKind::Mod, "%"}}};
  for (const auto &entry : kTable) {
    if (entry.first == op)
      return entry.second;
  }
  return "+";
}

bool isComparisonBinary(BinaryOpKind op) {
  return op == BinaryOpKind::Eq || op == BinaryOpKind::Ne ||
         op == BinaryOpKind::Lt || op == BinaryOpKind::Le ||
         op == BinaryOpKind::Gt || op == BinaryOpKind::Ge;
}

bool isArithOrBitwiseBinary(BinaryOpKind op) {
  return op == BinaryOpKind::Add || op == BinaryOpKind::Sub ||
         op == BinaryOpKind::Mul || op == BinaryOpKind::Div ||
         op == BinaryOpKind::Mod || op == BinaryOpKind::BitAnd ||
         op == BinaryOpKind::BitOr || op == BinaryOpKind::BitXor;
}

bool isDirectVectorSignalRef(const StructuredExpr &base,
                             const BehaviorSymTable &syms) {
  if (base.kind == StructuredExpr::Kind::SubmodulePortRef)
    return base.width > 1U;
  if (base.kind != StructuredExpr::Kind::SignalRef || base.width <= 1U)
    return false;
  auto it = syms.byLogical.find(base.name);
  return it != syms.byLogical.end() && it->second.structSvType.empty();
}

std::string formatSignalRefExpr(const StructuredExpr &e,
                                const BehaviorSymTable &syms) {
  if (e.refKind == StructuredExpr::RefKind::SimBuiltin) {
    if (e.name == "_time" && !syms.simTimeRegSv.empty()) {
      return castExprToWidth(formatDebugSVIdent(syms.simTimeRegSv), 64U,
                             e.width);
    }
    if (e.name == "_random" && !syms.simRandRegSv.empty()) {
      return castExprToWidth(formatDebugSVIdent(syms.simRandRegSv), 32U,
                             e.width);
    }
    return std::to_string(std::max(1U, e.width)) + "'h0";
  }
  if (e.refKind == StructuredExpr::RefKind::ControlPort) {
    auto cit = syms.controlEnableSv.find(e.name);
    if (cit != syms.controlEnableSv.end())
      return formatDebugSVIdent(cit->second);
  }
  auto it = syms.byLogical.find(e.name);
  std::string ident =
      formatDebugSVIdent(it != syms.byLogical.end() ? it->second.svIdent
                                                    : e.name);
  if (e.arrayIndex >= 0)
    ident += "[" + std::to_string(e.arrayIndex) + "]";
  return ident;
}

std::string formatSliceOrBitExtract(const std::string &baseText,
                                    unsigned baseWidth, unsigned msb,
                                    unsigned lsb, bool directSlice) {
  const unsigned sliceW = (msb >= lsb) ? (msb - lsb + 1U) : 1U;
  if (baseWidth <= 1U && msb == 0U && lsb == 0U)
    return castExprToWidth(baseText, baseWidth, 1U);
  if (directSlice) {
    if (msb == lsb)
      return baseText + "[" + std::to_string(lsb) + "]";
    return baseText + "[" + std::to_string(msb) + ":" + std::to_string(lsb) +
           "]";
  }
  if (lsb == 0U)
    return std::to_string(sliceW) + "'(" + baseText + ")";
  return std::to_string(sliceW) + "'((" + baseText + ") >> " +
         std::to_string(lsb) + ")";
}

std::string formatStructMemberExpr(const StructuredExpr &e,
                                   const BehaviorSymTable &syms) {
  if (e.args.empty() || !e.args[0])
    return std::to_string(std::max(1U, e.width)) + "'h0";
  const StructuredExpr &base = *e.args[0];
  std::string baseText = formatPureExpr(base, syms);
  if (base.kind == StructuredExpr::Kind::SignalRef) {
    auto it = syms.byLogical.find(base.name);
    if (it != syms.byLogical.end() && !it->second.structSvType.empty())
      return baseText + "." + formatDebugSVIdent(e.memberName);
  }
  return formatSliceOrBitExtract(baseText, base.width, e.msb, e.lsb, false);
}

std::string formatBitSelectExpr(const StructuredExpr &e,
                                const BehaviorSymTable &syms) {
  if (e.args.size() < 2U || !e.args[0] || !e.args[1])
    return "1'b0";
  const StructuredExpr &base = *e.args[0];
  const StructuredExpr &idx = *e.args[1];
  std::string baseText = formatPureExpr(base, syms);
  if (e.hasConstIndex) {
    if (e.constIndex >= std::max(1U, base.width))
      return "1'bx";
    return formatSliceOrBitExtract(baseText, base.width, e.constIndex,
                                   e.constIndex,
                                   isDirectVectorSignalRef(base, syms));
  }
  std::string idxText = formatPureExpr(idx, syms);
  if (isDirectVectorSignalRef(base, syms))
    return baseText + "[" + idxText + "]";
  const unsigned bw = std::max(1U, base.width);
  return "(((" + idxText + ") < " + std::to_string(std::max(bw, idx.width)) +
         "'d" + std::to_string(bw) + ") ? 1'((" + baseText + ") >> (" +
         idxText + ")) : 1'bx)";
}

std::string formatSliceExpr(const StructuredExpr &e,
                            const BehaviorSymTable &syms) {
  if (e.args.empty() || !e.args[0])
    return std::to_string(std::max(1U, e.width)) + "'h0";
  const StructuredExpr &base = *e.args[0];
  std::string baseText = formatPureExpr(base, syms);
  const bool direct = isDirectVectorSignalRef(base, syms);
  if (!e.isReversed)
    return formatSliceOrBitExtract(baseText, base.width, e.msb, e.lsb, direct);

  std::string cat = "{";
  for (unsigned bit = e.lsb; bit <= e.msb; ++bit) {
    if (bit > e.lsb)
      cat += ", ";
    cat += formatSliceOrBitExtract(baseText, base.width, bit, bit, direct);
  }
  cat.push_back('}');
  return cat;
}

std::string formatWidthCastExpr(const StructuredExpr &e,
                                const BehaviorSymTable &syms) {
  if (e.args.empty() || !e.args[0])
    return std::to_string(std::max(1U, e.width)) + "'h0";
  const StructuredExpr &sub = *e.args[0];
  const unsigned dstW = std::max(1U, e.width);
  const unsigned srcW = std::max(1U, sub.width);
  std::string selfSized =
      std::to_string(srcW) + "'(" + formatPureExpr(sub, syms) + ")";
  if (dstW <= srcW)
    return std::to_string(dstW) + "'(" + selfSized + ")";
  if (e.isSigned) {
    return "$unsigned(" + std::to_string(dstW) + "'($signed(" + selfSized +
           ")))";
  }
  return std::to_string(dstW) + "'(" + selfSized + ")";
}

std::string resolveStructCastSvType(const StructuredExpr &e,
                                    const BehaviorSymTable &syms) {
  if (syms.structDefsBySv.count(e.structTypeName) > 0)
    return e.structTypeName;
  for (const auto &[svType, sd] : syms.structDefsBySv) {
    if (sd.name == e.structTypeName)
      return svType;
  }
  return e.structTypeName;
}

std::string formatCallValueExpr(const StructuredExpr &e,
                                const BehaviorSymTable &syms) {
  if (e.callKind == StructuredExpr::CallKind::StructCast) {
    if (e.args.empty() || !e.args[0])
      return std::to_string(std::max(1U, e.width)) + "'h0";
    std::string inner = formatPureExpr(*e.args[0], syms);
    return castExprToTargetType(inner, e.args[0]->width, e.width,
                                resolveStructCastSvType(e, syms));
  }
  if (e.callKind == StructuredExpr::CallKind::BuiltinTime) {
    if (!syms.simTimeRegSv.empty()) {
      return castExprToWidth(formatDebugSVIdent(syms.simTimeRegSv), 64U,
                             e.width);
    }
    return std::to_string(std::max(1U, e.width)) + "'h0";
  }
  if (e.callKind == StructuredExpr::CallKind::SubmoduleFuncIn) {
    std::string retPort =
        defaultDebugSVControlReturnName(e.name, e.returnSignalName);
    std::string netSv = resolveChildNetSv(syms, e.instanceName, retPort);
    return netSv.empty() ? (std::to_string(std::max(1U, e.width)) + "'h0")
                         : formatDebugSVIdent(netSv);
  }
  auto rit = syms.controlReturnSv.find(e.name);
  if (rit != syms.controlReturnSv.end())
    return formatDebugSVIdent(rit->second);
  if (!e.returnSignalName.empty()) {
    auto sit = syms.byLogical.find(e.returnSignalName);
    if (sit != syms.byLogical.end())
      return formatDebugSVIdent(sit->second.svIdent);
  }
  return std::to_string(std::max(1U, e.width)) + "'h0";
}

std::string formatUnaryExpr(const StructuredExpr &e,
                            const BehaviorSymTable &syms) {
  if (e.args.empty() || !e.args[0])
    return std::to_string(std::max(1U, e.width)) + "'h0";
  const StructuredExpr &sub = *e.args[0];
  std::string subText = formatPureExpr(sub, syms);
  if (e.unaryOp == UnaryOpKind::Plus)
    return castExprToWidth(subText, sub.width, e.width);
  if (e.unaryOp == UnaryOpKind::Not) {
    std::string b = (sub.width > 1U) ? ("(|(" + subText + "))") : subText;
    return castExprToWidth("(!" + b + ")", 1U, e.width);
  }
  if (isReductionUnary(e.unaryOp)) {
    std::string sized =
        std::to_string(std::max(1U, sub.width)) + "'(" + subText + ")";
    return castExprToWidth(
        "(" + std::string(unaryOpToken(e.unaryOp)) + sized + ")", 1U, e.width);
  }
  std::string sized = castExprToWidth(subText, sub.width, e.width);
  return "(" + std::string(unaryOpToken(e.unaryOp)) + sized + ")";
}

std::string formatBinaryExpr(const StructuredExpr &e,
                             const BehaviorSymTable &syms) {
  if (e.args.size() < 2U || !e.args[0] || !e.args[1])
    return std::to_string(std::max(1U, e.width)) + "'h0";
  const StructuredExpr &lhs = *e.args[0];
  const StructuredExpr &rhs = *e.args[1];
  std::string lText = formatPureExpr(lhs, syms);
  std::string rText = formatPureExpr(rhs, syms);

  if (e.binaryOp == BinaryOpKind::LogAnd || e.binaryOp == BinaryOpKind::LogOr) {
    std::string lb = formatPureBoolExpr(lhs, syms, false);
    std::string rb = formatPureBoolExpr(rhs, syms, false);
    return castExprToWidth(
        "((" + lb + ") " + binaryOpToken(e.binaryOp) + " (" + rb + "))", 1U,
        e.width);
  }
  if (isComparisonBinary(e.binaryOp)) {
    const unsigned cmpW = std::max({1U, lhs.width, rhs.width});
    std::string lc = castExprToWidth(lText, lhs.width, cmpW);
    std::string rc = castExprToWidth(rText, rhs.width, cmpW);
    return castExprToWidth(
        "((" + lc + ") " + binaryOpToken(e.binaryOp) + " (" + rc + "))", 1U,
        e.width);
  }
  const unsigned opW = std::max(1U, e.width);
  std::string lc = castExprToWidth(lText, lhs.width, opW);
  std::string rc = isArithOrBitwiseBinary(e.binaryOp)
                       ? castExprToWidth(rText, rhs.width, opW)
                       : rText;
  return std::to_string(opW) + "'((" + lc + ") " + binaryOpToken(e.binaryOp) +
         " (" + rc + "))";
}

std::string formatIncDecValueExpr(const StructuredExpr &e,
                                  const BehaviorSymTable &syms) {
  auto it = syms.byLogical.find(e.name);
  std::string ident =
      formatDebugSVIdent(it != syms.byLogical.end() ? it->second.svIdent
                                                    : e.name);
  const unsigned w =
      std::max(1U, it != syms.byLogical.end() ? it->second.width : e.width);
  if (it != syms.byLogical.end() && it->second.isVariable)
    return castExprToWidth(ident, w, e.width);
  if (e.incDecOp == IncDecKind::PostInc || e.incDecOp == IncDecKind::PostDec)
    return castExprToWidth(ident, w, e.width);
  const char *op = (e.incDecOp == IncDecKind::PreInc) ? " + " : " - ";
  std::string stepped =
      std::to_string(w) + "'(" + ident + op + std::to_string(w) + "'d1)";
  return castExprToWidth(stepped, w, e.width);
}

std::string formatConcatOrReplicate(const StructuredExpr &e,
                                    const BehaviorSymTable &syms) {
  if (e.args.empty() || !e.args[0])
    return std::to_string(std::max(1U, e.width)) + "'h0";
  if (e.kind == StructuredExpr::Kind::Replicate) {
    return "{" + std::to_string(std::max(1U, e.replicateCount)) + "{" +
           formatPureExpr(*e.args[0], syms) + "}}";
  }
  std::string out = "{";
  for (size_t i = 0; i < e.args.size(); ++i) {
    if (i > 0U)
      out += ", ";
    out += formatPureExpr(*e.args[i], syms);
  }
  out.push_back('}');
  return out;
}

std::string formatTernaryExpr(const StructuredExpr &e,
                              const BehaviorSymTable &syms) {
  if (e.args.size() < 3U || !e.args[0] || !e.args[1] || !e.args[2])
    return std::to_string(std::max(1U, e.width)) + "'h0";
  std::string c = formatPureBoolExpr(*e.args[0], syms, false);
  std::string t =
      castExprToWidth(formatPureExpr(*e.args[1], syms), e.args[1]->width,
                      e.width);
  std::string f =
      castExprToWidth(formatPureExpr(*e.args[2], syms), e.args[2]->width,
                      e.width);
  return "((" + c + ") ? (" + t + ") : (" + f + "))";
}

} // namespace

std::string formatPureExpr(const StructuredExpr &e,
                           const BehaviorSymTable &syms) {
  switch (e.kind) {
  case StructuredExpr::Kind::Const:
  case StructuredExpr::Kind::ParamRef:
    return formatFourStateLiteral(
        e.width, e.hexVal.empty() ? std::string_view("0") : e.hexVal,
        e.zMaskHex, e.hasZ, e.xMaskHex, e.hasX);
  case StructuredExpr::Kind::SignalRef:
    return formatSignalRefExpr(e, syms);
  case StructuredExpr::Kind::StructMember:
    return formatStructMemberExpr(e, syms);
  case StructuredExpr::Kind::SubmodulePortRef: {
    std::string netSv = resolveChildNetSv(syms, e.instanceName, e.memberName);
    return netSv.empty() ? (std::to_string(std::max(1U, e.width)) + "'h0")
                         : formatDebugSVIdent(netSv);
  }
  case StructuredExpr::Kind::MemRead: {
    if (e.args.empty() || !e.args[0])
      return std::to_string(std::max(1U, e.width)) + "'h0";
    auto it = syms.byLogical.find(e.name);
    std::string mId = formatDebugSVIdent(
        it != syms.byLogical.end() ? it->second.svIdent : e.name);
    return mId + "[" + formatPureExpr(*e.args[0], syms) + "]";
  }
  case StructuredExpr::Kind::BitSelect:
    return formatBitSelectExpr(e, syms);
  case StructuredExpr::Kind::Slice:
    return formatSliceExpr(e, syms);
  case StructuredExpr::Kind::WidthCast:
    return formatWidthCastExpr(e, syms);
  case StructuredExpr::Kind::Concat:
  case StructuredExpr::Kind::Replicate:
    return formatConcatOrReplicate(e, syms);
  case StructuredExpr::Kind::Unary:
    return formatUnaryExpr(e, syms);
  case StructuredExpr::Kind::Binary:
    return formatBinaryExpr(e, syms);
  case StructuredExpr::Kind::Ternary:
    return formatTernaryExpr(e, syms);
  case StructuredExpr::Kind::Call:
    return formatCallValueExpr(e, syms);
  case StructuredExpr::Kind::IncDec:
    return formatIncDecValueExpr(e, syms);
  }
  return std::to_string(std::max(1U, e.width)) + "'h0";
}

std::string formatPureBoolExpr(const StructuredExpr &e,
                               const BehaviorSymTable &syms, bool useLsb0) {
  std::string raw = formatPureExpr(e, syms);
  if (e.width <= 1U)
    return raw;
  if (useLsb0) {
    return formatSliceOrBitExtract(raw, e.width, 0U, 0U,
                                   isDirectVectorSignalRef(e, syms));
  }
  return "(|(" + raw + "))";
}

namespace {

bool moduleHasUnboundSeqClock(const StructuredModule &mod) {
  if (!mod.fsmStates.empty() || !mod.procDefs.empty())
    return true;
  for (const auto &cp : mod.controlPorts) {
    if (cp.kind == StructuredControlPort::Kind::ProcName)
      return true;
  }
  return std::any_of(mod.signals.begin(), mod.signals.end(),
                     [](const StructuredSignal &s) {
                       return (s.kind == StructuredSignal::Kind::Reg ||
                               s.kind == StructuredSignal::Kind::StructReg ||
                               s.kind == StructuredSignal::Kind::Mem) &&
                              s.clockSignal.empty();
                     });
}

void initDefaultModuleClockReset(const StructuredModule &mod,
                                 std::unordered_set<std::string> &usedIdents,
                                 BehaviorSymTable &syms) {
  if (syms.byLogical.count(mod.clockName) > 0)
    syms.defaultClockLogical = mod.clockName;
  if (syms.byLogical.count(mod.resetName) > 0) {
    syms.defaultResetLogical = mod.resetName;
    syms.defaultHasReset = true;
  }
  if (!syms.defaultClockLogical.empty())
    return;
  for (const auto &s : mod.signals) {
    if (!s.clockSignal.empty()) {
      syms.defaultClockLogical = s.clockSignal;
      syms.defaultResetLogical = s.resetSignal;
      syms.defaultHasReset = s.hasReset && !s.resetSignal.empty();
      return;
    }
  }
  if (moduleHasUnboundSeqClock(mod)) {
    std::string tieSv = allocateUniqueIdent("__nsx_unconnected_clk", usedIdents);
    syms.unconnectedClockWireSv = tieSv;
    syms.defaultClockLogical = tieSv;
    BehaviorSymInfo info;
    info.logicalName = tieSv;
    info.svIdent = tieSv;
    info.width = 1U;
    syms.byLogical[tieSv] = info;
    syms.bySv[tieSv] = std::move(info);
  }
}

void attachRawSignalMetadata(const StructuredSignal &rs,
                             BehaviorSymInfo &info) {
  info.clockLogical = rs.clockSignal;
  info.resetLogical = rs.resetSignal;
  info.hasReset = rs.hasReset;
  info.hasInit = rs.hasInit;
  if (!rs.hasInit)
    return;
  if (!info.isMem) {
    std::string rawLit = formatFourStateLiteral(
        info.width, rs.initHex.empty() ? std::string_view("0") : rs.initHex,
        rs.initZMaskHex, rs.initHasZ);
    info.initLiteral = castExprToTargetType(rawLit, info.width, info.width,
                                            info.structSvType);
    return;
  }
  for (size_t k = 0; k < rs.memInitHex.size(); ++k) {
    std::string_view zHex = (k < rs.memInitZMaskHex.size())
                                ? std::string_view(rs.memInitZMaskHex[k])
                                : std::string_view{};
    const bool hz = (k < rs.memInitHasZ.size()) && rs.memInitHasZ[k];
    info.memInitLiterals.push_back(
        formatFourStateLiteral(info.width, rs.memInitHex[k], zHex, hz));
  }
}

void populatePortsAndSignals(const StructuredModule &mod,
                             const ResolvedModulePlan &plan,
                             BehaviorSymTable &syms) {
  std::unordered_map<std::string, const StructuredSignal *> rawSigMap;
  for (const auto &s : mod.signals)
    rawSigMap[s.name] = &s;

  for (const auto &p : plan.ports) {
    BehaviorSymInfo info;
    info.logicalName = p.logicalName;
    info.svIdent = p.svIdent;
    info.width = std::max(1U, p.width);
    info.isSigned = p.isSigned;
    info.isPort = true;
    info.isInout = (p.dir == StructuredPort::Dir::Inout);
    info.isCombDriven = (p.dir == StructuredPort::Dir::Output);
    info.structSvType = p.structTypeName;
    syms.byLogical[p.logicalName] = info;
    syms.bySv[p.svIdent] = std::move(info);
  }

  for (const auto &es : plan.signals) {
    BehaviorSymInfo info;
    info.logicalName = es.logicalName;
    info.svIdent = es.svIdent;
    info.width = std::max(1U, es.width);
    info.depth = es.depth;
    info.isSigned = es.isSigned;
    info.isInout = es.isInoutNet;
    info.isVariable = (es.kind == StructuredSignal::Kind::Variable);
    info.isReg = (es.kind == StructuredSignal::Kind::Reg ||
                  es.kind == StructuredSignal::Kind::StructReg);
    info.isMem = (es.kind == StructuredSignal::Kind::Mem);
    info.isCombDriven = (es.kind == StructuredSignal::Kind::Wire ||
                         es.kind == StructuredSignal::Kind::StructWire ||
                         es.kind == StructuredSignal::Kind::Variable);
    info.structSvType = es.structTypeName;
    auto rit = rawSigMap.find(es.logicalName);
    if (rit != rawSigMap.end())
      attachRawSignalMetadata(*rit->second, info);
    syms.byLogical[es.logicalName] = info;
    syms.bySv[es.svIdent] = std::move(info);
  }
}

void populateControlAndChildSymbols(const StructuredModule &mod,
                                    const ResolvedModulePlan &plan,
                                    const StructRegistry &structs,
                                    std::unordered_set<std::string> &usedIdents,
                                    BehaviorSymTable &syms) {
  syms.modName = plan.symbols.moduleName;
  for (const auto &rec : structs.orderedDefs)
    syms.structDefsBySv[rec.svTypeName] = rec.def;

  populatePortsAndSignals(mod, plan, syms);
  initDefaultModuleClockReset(mod, usedIdents, syms);

  for (const auto &cp : mod.controlPorts) {
    syms.controlParams[cp.name] = cp.params;
    if (cp.kind != StructuredControlPort::Kind::ProcName)
      continue;
    auto enIt = plan.symbols.controlEnableNames.find(cp.name);
    if (enIt == plan.symbols.controlEnableNames.end())
      continue;
    auto bit = syms.bySv.find(enIt->second);
    if (bit != syms.bySv.end()) {
      bit->second.clockLogical = syms.defaultClockLogical;
      bit->second.resetLogical = syms.defaultResetLogical;
      bit->second.hasReset = syms.defaultHasReset;
      bit->second.hasInit = true;
      bit->second.initLiteral = "1'b0";
      syms.byLogical[bit->second.logicalName] = bit->second;
    }
  }

  for (const auto &net : plan.interconnectNets) {
    syms.childPortToNetSv[net.logicalName] = net.svIdent;
    BehaviorSymInfo info;
    info.logicalName = net.logicalName;
    info.svIdent = net.svIdent;
    info.width = std::max(1U, net.width);
    info.isSigned = net.isSigned;
    info.isInout = net.isInoutNet;
    info.isCombDriven =
        net.isChildPortNet && (net.childPortDir == StructuredPort::Dir::Input);
    info.structSvType = net.structTypeName;
    syms.byLogical[net.logicalName] = info;
    syms.bySv[net.svIdent] = std::move(info);
  }

  syms.controlEnableSv = plan.symbols.controlEnableNames;
  syms.controlReturnSv = plan.symbols.controlReturnNames;
  for (const auto &fsm : plan.fsms) {
    syms.fsmsByName[fsm.fsmName] = fsm;
    for (const auto &[logSt, svSt] : fsm.logicalToSvState) {
      (void)svSt;
      syms.stateToOwnerFsm.emplace(logSt, fsm.fsmName);
    }
  }
}

void scanExprForSimBuiltins(const StructuredExpr *e, bool &usesTime,
                            bool &usesRand) {
  if (e == nullptr)
    return;
  if (e->kind == StructuredExpr::Kind::SignalRef &&
      e->refKind == StructuredExpr::RefKind::SimBuiltin) {
    if (e->name == "_time")
      usesTime = true;
    else if (e->name == "_random")
      usesRand = true;
  } else if (e->kind == StructuredExpr::Kind::Call &&
             e->callKind == StructuredExpr::CallKind::BuiltinTime) {
    usesTime = true;
  }
  for (const auto &a : e->args)
    scanExprForSimBuiltins(a.get(), usesTime, usesRand);
  for (const auto &ca : e->callArgs)
    scanExprForSimBuiltins(ca.expr.get(), usesTime, usesRand);
}

void scanStmtForSimBuiltins(const StructuredStmt *st, bool &usesTime,
                            bool &usesRand);

void scanSeqStageForSimBuiltins(const StructuredSeqStage &stg, bool &usesTime,
                                bool &usesRand) {
  scanExprForSimBuiltins(stg.cond.get(), usesTime, usesRand);
  for (const auto &s : stg.initStmts)
    scanStmtForSimBuiltins(s.get(), usesTime, usesRand);
  for (const auto &s : stg.updateStmts)
    scanStmtForSimBuiltins(s.get(), usesTime, usesRand);
  for (const auto &s : stg.body)
    scanStmtForSimBuiltins(s.get(), usesTime, usesRand);
  for (const auto &sub : stg.subStages)
    scanSeqStageForSimBuiltins(sub, usesTime, usesRand);
}

void scanStmtForSimBuiltins(const StructuredStmt *st, bool &usesTime,
                            bool &usesRand) {
  if (st == nullptr)
    return;
  scanExprForSimBuiltins(st->target.indexExpr.get(), usesTime, usesRand);
  scanExprForSimBuiltins(st->rhs.get(), usesTime, usesRand);
  scanExprForSimBuiltins(st->cond.get(), usesTime, usesRand);
  for (const auto &ca : st->callArgs)
    scanExprForSimBuiltins(ca.expr.get(), usesTime, usesRand);
  for (const auto &sa : st->simArgs)
    scanExprForSimBuiltins(sa.get(), usesTime, usesRand);
  for (const auto &s : st->thenBody)
    scanStmtForSimBuiltins(s.get(), usesTime, usesRand);
  for (const auto &s : st->elseBody)
    scanStmtForSimBuiltins(s.get(), usesTime, usesRand);
  for (const auto &br : st->branches) {
    scanExprForSimBuiltins(br.cond.get(), usesTime, usesRand);
    for (const auto &s : br.body)
      scanStmtForSimBuiltins(s.get(), usesTime, usesRand);
  }
  for (const auto &s : st->stmts)
    scanStmtForSimBuiltins(s.get(), usesTime, usesRand);
  for (const auto &stg : st->seqStages)
    scanSeqStageForSimBuiltins(stg, usesTime, usesRand);
}

void registerSimBuiltinsIfNeeded(std::unordered_set<std::string> &usedIdents,
                                 BehaviorEmitEnv &env) {
  if (env.opts.target != CompileTarget::Sim)
    return;
  bool usesTime = false;
  bool usesRand = false;
  for (const auto &st : env.mod.topStmts)
    scanStmtForSimBuiltins(st.get(), usesTime, usesRand);
  for (const auto &fd : env.mod.funcDefs) {
    for (const auto &st : fd.body)
      scanStmtForSimBuiltins(st.get(), usesTime, usesRand);
  }
  for (const auto &pd : env.mod.procDefs) {
    for (const auto &st : pd.body)
      scanStmtForSimBuiltins(st.get(), usesTime, usesRand);
  }
  for (const auto &sb : env.mod.stateBlocks) {
    for (const auto &st : sb.body)
      scanStmtForSimBuiltins(st.get(), usesTime, usesRand);
  }

  if (usesTime) {
    env.syms.simTimeRegSv = allocateUniqueIdent("__nsx_sim_time", usedIdents);
    env.seqBundle.extraSignals.push_back(EmittedSignalSpec{
        env.syms.simTimeRegSv, env.syms.simTimeRegSv,
        StructuredSignal::Kind::Reg, 64U});
  }
  if (usesRand) {
    env.syms.simRandRegSv = allocateUniqueIdent("__nsx_sim_rand", usedIdents);
    env.seqBundle.extraSignals.push_back(EmittedSignalSpec{
        env.syms.simRandRegSv, env.syms.simRandRegSv,
        StructuredSignal::Kind::Reg, 32U});
  }
}

using CountMap = std::unordered_map<std::string, unsigned>;

void addToCountMap(CountMap &dst, const std::string &key, unsigned delta = 1U) {
  if (!key.empty())
    dst[key] += delta;
}

void mergeSumCounts(CountMap &dst, const CountMap &src) {
  for (const auto &[k, v] : src)
    dst[k] += v;
}

void mergeMaxCounts(CountMap &dst, const CountMap &src) {
  for (const auto &[k, v] : src) {
    auto it = dst.find(k);
    if (it == dst.end() || v > it->second)
      dst[k] = v;
  }
}

struct SubtreeCounts {
  CountMap comb;
  CountMap reg;
  std::unordered_set<std::string> directReg;
  CountMap fsm;
  CountMap mem;

  void recordDirectRegKeys(const std::vector<std::string> &keys) {
    for (const auto &k : keys) {
      if (!k.empty())
        directReg.insert(k);
    }
  }
  void sealRegPath() {
    for (const auto &k : directReg)
      reg[k] += 1U;
    directReg.clear();
  }
  void addSeqPathSum(const SubtreeCounts &o) {
    mergeSumCounts(comb, o.comb);
    mergeSumCounts(reg, o.reg);
    directReg.insert(o.directReg.begin(), o.directReg.end());
    mergeSumCounts(fsm, o.fsm);
    mergeSumCounts(mem, o.mem);
  }
  void addSum(SubtreeCounts o) {
    o.sealRegPath();
    mergeSumCounts(comb, o.comb);
    mergeSumCounts(reg, o.reg);
    mergeSumCounts(fsm, o.fsm);
    mergeSumCounts(mem, o.mem);
  }
  void addMax(SubtreeCounts o) {
    o.sealRegPath();
    sealRegPath();
    mergeMaxCounts(comb, o.comb);
    mergeMaxCounts(reg, o.reg);
    mergeMaxCounts(fsm, o.fsm);
    mergeMaxCounts(mem, o.mem);
  }
};

struct WalkScopeCtx {
  std::string activeProc;
  std::string activeFsm;
  std::unordered_set<std::string> &usedIdents;
};

struct CallDescriptor {
  StructuredExpr::CallKind kind = StructuredExpr::CallKind::FuncSelf;
  std::string instanceName;
  std::string calleeName;
  const std::vector<StructuredCallArg> *args = nullptr;
};

void recordProcCallWriteCounts(const CallDescriptor &call,
                               const WalkScopeCtx &scope,
                               const BehaviorEmitEnv &env, SubtreeCounts &out) {
  auto pit = env.seqBundle.procs.find(call.calleeName);
  if (pit != env.seqBundle.procs.end()) {
    addToCountMap(out.comb, pit->second.startWireSv);
    if (call.args != nullptr) {
      for (const auto &ca : *call.args) {
        auto rit = env.syms.byLogical.find(ca.paramName);
        if (rit != env.syms.byLogical.end()) {
          out.recordDirectRegKeys(
              resolveSymbolRegLeafWriteKeys(rit->second, env.syms));
        }
      }
    }
  }
  if (call.kind == StructuredExpr::CallKind::ProcCall &&
      !scope.activeProc.empty()) {
    auto curIt = env.seqBundle.procs.find(scope.activeProc);
    if (curIt != env.seqBundle.procs.end())
      addToCountMap(out.comb, curIt->second.finishWireSv);
  }
}

size_t allocateInoutDriveHelper(const std::string &ioSv, unsigned width,
                                const SourceLoc &loc,
                                std::unordered_set<std::string> &usedIdents,
                                BehaviorEmitEnv &env) {
  unsigned siteNo = env.stats.inoutSiteCount[ioSv]++;
  std::string stem =
      (siteNo == 0U) ? ioSv : (ioSv + "_" + std::to_string(siteNo));
  std::string oeSv = allocateUniqueIdent(stem + "_oe", usedIdents);
  std::string outSv = allocateUniqueIdent(stem + "_out", usedIdents);
  const unsigned w = std::max(1U, width);
  env.seqBundle.extraSignals.push_back(
      EmittedSignalSpec{oeSv, oeSv, StructuredSignal::Kind::Wire, 1U});
  env.seqBundle.extraSignals.push_back(
      EmittedSignalSpec{outSv, outSv, StructuredSignal::Kind::Wire, w});

  BehaviorSymInfo oeInfo{oeSv, oeSv, 1U};
  oeInfo.isCombDriven = true;
  BehaviorSymInfo outInfo{outSv, outSv, w};
  outInfo.isCombDriven = true;
  env.syms.byLogical[oeSv] = oeInfo;
  env.syms.bySv[oeSv] = std::move(oeInfo);
  env.syms.byLogical[outSv] = outInfo;
  env.syms.bySv[outSv] = std::move(outInfo);

  size_t idx = env.inoutHelpers.size();
  env.inoutHelpers.push_back({ioSv, w, oeSv, outSv, loc});
  return idx;
}

void recordFuncCallParamDrive(const std::string &pSv,
                              const StructuredCallArg &ca,
                              std::unordered_set<std::string> &usedIdents,
                              BehaviorEmitEnv &env, SubtreeCounts &out) {
  if (pSv.empty())
    return;
  auto bit = env.syms.bySv.find(pSv);
  if (bit != env.syms.bySv.end() && bit->second.isInout && ca.expr) {
    auto [it, inserted] =
        env.callArgExprToInoutIdx.try_emplace(ca.expr.get(), 0U);
    if (inserted) {
      it->second = allocateInoutDriveHelper(
          pSv, bit->second.width, ca.loc, usedIdents, env);
    }
    const auto &ioh = env.inoutHelpers[it->second];
    addToCountMap(out.comb, ioh.oeWireSv);
    addToCountMap(out.comb, ioh.outWireSv);
    return;
  }
  addToCountMap(out.comb, pSv);
}

void recordFuncCallWriteCounts(const CallDescriptor &call,
                               std::unordered_set<std::string> &usedIdents,
                               BehaviorEmitEnv &env, SubtreeCounts &out) {
  if (call.kind == StructuredExpr::CallKind::SubmoduleFuncIn) {
    addToCountMap(out.comb,
                  resolveChildNetSv(env.syms, call.instanceName, call.calleeName));
    if (call.args == nullptr)
      return;
    for (const auto &ca : *call.args) {
      std::string synth =
          defaultDebugSVControlParamName(call.calleeName, ca.paramName);
      std::string pSv = resolveChildNetSv(env.syms, call.instanceName,
                                          ca.paramName, synth);
      recordFuncCallParamDrive(pSv, ca, usedIdents, env, out);
    }
    return;
  }
  auto enIt = env.syms.controlEnableSv.find(call.calleeName);
  if (enIt != env.syms.controlEnableSv.end())
    addToCountMap(out.comb, enIt->second);
  if (call.args == nullptr)
    return;
  for (const auto &ca : *call.args) {
    std::string pSv =
        resolveLocalParamSv(env.syms, call.calleeName, ca.paramName);
    recordFuncCallParamDrive(pSv, ca, usedIdents, env, out);
  }
}

void recordCallWriteCounts(const CallDescriptor &call,
                           const WalkScopeCtx &scope, BehaviorEmitEnv &env,
                           SubtreeCounts &out) {
  if (call.kind == StructuredExpr::CallKind::StructCast ||
      call.kind == StructuredExpr::CallKind::BuiltinTime) {
    return;
  }
  if (call.kind == StructuredExpr::CallKind::StateTransition) {
    std::string fsm = scope.activeFsm;
    if (fsm.empty()) {
      auto fit = env.syms.stateToOwnerFsm.find(call.calleeName);
      if (fit != env.syms.stateToOwnerFsm.end())
        fsm = fit->second;
    }
    addToCountMap(out.fsm, fsm);
    return;
  }
  if (call.kind == StructuredExpr::CallKind::ProcCall ||
      call.kind == StructuredExpr::CallKind::ProcInvoke) {
    recordProcCallWriteCounts(call, scope, env, out);
    return;
  }
  recordFuncCallWriteCounts(call, scope.usedIdents, env, out);
}

void collectExprSideWriteCounts(const StructuredExpr *e,
                                const WalkScopeCtx &scope,
                                BehaviorEmitEnv &env, SubtreeCounts &out) {
  if (e == nullptr)
    return;
  if (e->kind == StructuredExpr::Kind::Ternary && e->args.size() >= 3U) {
    collectExprSideWriteCounts(e->args[0].get(), scope, env, out);
    SubtreeCounts tArm;
    SubtreeCounts fArm;
    collectExprSideWriteCounts(e->args[1].get(), scope, env, tArm);
    collectExprSideWriteCounts(e->args[2].get(), scope, env, fArm);
    tArm.addMax(std::move(fArm));
    out.addSum(std::move(tArm));
    return;
  }
  if (e->kind == StructuredExpr::Kind::IncDec) {
    auto it = env.syms.byLogical.find(e->name);
    if (it != env.syms.byLogical.end() && it->second.isReg) {
      out.recordDirectRegKeys(
          resolveSymbolRegLeafWriteKeys(it->second, env.syms));
    }
  } else if (e->kind == StructuredExpr::Kind::Call) {
    recordCallWriteCounts({e->callKind, e->instanceName, e->name, &e->callArgs},
                          scope, env, out);
  }
  for (const auto &a : e->args)
    collectExprSideWriteCounts(a.get(), scope, env, out);
  for (const auto &ca : e->callArgs)
    collectExprSideWriteCounts(ca.expr.get(), scope, env, out);
}

void registerInoutHelperIfNeeded(const StructuredStmt &st,
                                 std::unordered_set<std::string> &usedIdents,
                                 BehaviorEmitEnv &env) {
  if ((st.kind != StructuredStmt::Kind::ContinuousAssign &&
       st.kind != StructuredStmt::Kind::ReturnStmt) ||
      st.isUnpack) {
    return;
  }
  bool isIo = false;
  bool isVar = false;
  std::string ioSv = resolveTargetBaseSv(st.target, env.syms, isIo, isVar);
  if (!isIo || ioSv.empty())
    return;

  env.stmtToInoutIdx[&st] = allocateInoutDriveHelper(
      ioSv, st.target.width, st.loc, usedIdents, env);
}

void registerMonitorHelperIfNeeded(const StructuredStmt &st,
                                   std::unordered_set<std::string> &usedIdents,
                                   BehaviorEmitEnv &env) {
  if (st.kind != StructuredStmt::Kind::SimTaskStmt ||
      env.opts.target != CompileTarget::Sim || st.simTaskName != "monitor" ||
      st.simArgs.empty()) {
    return;
  }
  const int mIdx = static_cast<int>(env.monitors.size());
  unsigned totalW = 0U;
  std::string packText;
  for (size_t i = 0; i < st.simArgs.size(); ++i) {
    totalW += std::max(1U, st.simArgs[i]->width);
    if (i > 0U)
      packText += ", ";
    packText += formatPureExpr(*st.simArgs[i], env.syms);
  }
  if (st.simArgs.size() > 1U)
    packText = "{" + packText + "}";
  totalW = std::max(1U, totalW);

  MonitorTaskSpec ms;
  ms.monitorIdx = mIdx;
  ms.totalWidth = totalW;
  std::string pfx = "__nsx_mon" + std::to_string(mIdx);
  ms.curWireSv = allocateUniqueIdent(pfx + "_cur", usedIdents);
  ms.armedRegSv = allocateUniqueIdent(pfx + "_armed", usedIdents);
  ms.seededRegSv = allocateUniqueIdent(pfx + "_seeded", usedIdents);
  ms.initRegSv = allocateUniqueIdent(pfx + "_init", usedIdents);
  ms.prevRegSv = allocateUniqueIdent(pfx + "_prev", usedIdents);
  ms.packExprText = std::move(packText);

  std::string disp = "$display(";
  if (st.hasFormat) {
    disp += "\"" + escapeSVStringLiteral(st.formatStr) + "\"";
    for (const auto &arg : st.simArgs)
      disp += ", " + formatPureExpr(*arg, env.syms);
  }
  disp += ");";
  ms.displayStmtText = std::move(disp);

  env.seqBundle.extraSignals.push_back(EmittedSignalSpec{
      ms.curWireSv, ms.curWireSv, StructuredSignal::Kind::Wire, totalW});
  env.seqBundle.extraSignals.push_back(EmittedSignalSpec{
      ms.armedRegSv, ms.armedRegSv, StructuredSignal::Kind::Reg, 1U});
  env.seqBundle.extraSignals.push_back(EmittedSignalSpec{
      ms.seededRegSv, ms.seededRegSv, StructuredSignal::Kind::Reg, 1U});
  env.seqBundle.extraSignals.push_back(EmittedSignalSpec{
      ms.initRegSv, ms.initRegSv, StructuredSignal::Kind::Reg, totalW});
  env.seqBundle.extraSignals.push_back(EmittedSignalSpec{
      ms.prevRegSv, ms.prevRegSv, StructuredSignal::Kind::Reg, totalW});

  env.stmtToMonitorIdx[&st] = env.monitors.size();
  env.monitors.push_back(std::move(ms));
}

SubtreeCounts analyzeStmtListCounts(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const WalkScopeCtx &scope, BehaviorEmitEnv &env);

void analyzeRegAssignCounts(const StructuredStmt &st, BehaviorEmitEnv &env,
                            SubtreeCounts &res) {
  if (st.isUnpack) {
    unsigned sumW = 0;
    for (const auto &ut : st.unpackTargets) {
      sumW += std::max(1U, ut.width);
      res.recordDirectRegKeys(resolveRegLeafWriteKeys(ut, env.syms));
    }
    env.stats.maxUnpackWidthSeq = std::max(env.stats.maxUnpackWidthSeq, sumW);
    return;
  }
  if (st.target.kind == StructuredAssignTarget::Kind::MemWord) {
    auto mit = env.syms.byLogical.find(st.target.name);
    std::string mSv =
        (mit != env.syms.byLogical.end()) ? mit->second.svIdent : st.target.name;
    addToCountMap(res.mem, mSv);
    env.stats.memTotalSites[mSv] += 1U;
    unsigned aw = st.target.indexExpr ? st.target.indexExpr->width : 1U;
    env.stats.memMaxAddrWidth[mSv] = std::max(env.stats.memMaxAddrWidth[mSv], aw);
    return;
  }
  res.recordDirectRegKeys(resolveRegLeafWriteKeys(st.target, env.syms));
}

void analyzeLeafStmtCounts(const StructuredStmt &st, const WalkScopeCtx &scope,
                           BehaviorEmitEnv &env, SubtreeCounts &res) {
  if (st.kind == StructuredStmt::Kind::ContinuousAssign) {
    if (st.isUnpack) {
      unsigned sumW = 0;
      for (const auto &ut : st.unpackTargets) {
        sumW += std::max(1U, ut.width);
        addToCountMap(res.comb, resolveAssignWriteKey(ut, env.syms, true));
      }
      env.stats.maxUnpackWidthComb =
          std::max(env.stats.maxUnpackWidthComb, sumW);
    } else if (env.stmtToInoutIdx.count(&st) == 0) {
      addToCountMap(res.comb, resolveAssignWriteKey(st.target, env.syms, true));
    }
    return;
  }
  if (st.kind == StructuredStmt::Kind::ReturnStmt) {
    if (env.stmtToInoutIdx.count(&st) == 0)
      addToCountMap(res.comb, resolveAssignWriteKey(st.target, env.syms, true));
    return;
  }
  if (st.kind == StructuredStmt::Kind::RegAssign) {
    analyzeRegAssignCounts(st, env, res);
    return;
  }
  if (st.kind == StructuredStmt::Kind::InvokeStmt) {
    for (const auto &ca : st.callArgs)
      collectExprSideWriteCounts(ca.expr.get(), scope, env, res);
    recordCallWriteCounts({invokeKindToCallKind(st.invokeKind), st.instanceName,
                           st.calleeName, &st.callArgs},
                          scope, env, res);
    return;
  }
  if (st.kind == StructuredStmt::Kind::GotoStmt && !st.isSeqLabel) {
    addToCountMap(res.fsm, st.fsmName.empty() ? scope.activeFsm : st.fsmName);
  } else if (st.kind == StructuredStmt::Kind::FinishStmt) {
    std::string pName = st.targetName.empty() ? scope.activeProc : st.targetName;
    auto pit = env.seqBundle.procs.find(pName);
    if (pit != env.seqBundle.procs.end())
      addToCountMap(res.comb, pit->second.finishWireSv);
  }
}

SubtreeCounts analyzeSingleStmtCounts(const StructuredStmt &st,
                                      const WalkScopeCtx &scope,
                                      BehaviorEmitEnv &env) {
  SubtreeCounts res;
  registerInoutHelperIfNeeded(st, scope.usedIdents, env);
  registerMonitorHelperIfNeeded(st, scope.usedIdents, env);
  collectExprSideWriteCounts(st.target.indexExpr.get(), scope, env, res);
  collectExprSideWriteCounts(st.rhs.get(), scope, env, res);
  collectExprSideWriteCounts(st.cond.get(), scope, env, res);
  for (const auto &sa : st.simArgs)
    collectExprSideWriteCounts(sa.get(), scope, env, res);

  if (st.kind == StructuredStmt::Kind::IfStmt) {
    SubtreeCounts tCnt = analyzeStmtListCounts(st.thenBody, scope, env);
    tCnt.addMax(analyzeStmtListCounts(st.elseBody, scope, env));
    res.addSum(tCnt);
    return res;
  }
  if (st.kind == StructuredStmt::Kind::AltStmt ||
      st.kind == StructuredStmt::Kind::AnyStmt) {
    const bool isAlt = (st.kind == StructuredStmt::Kind::AltStmt);
    SubtreeCounts arms;
    for (const auto &br : st.branches) {
      collectExprSideWriteCounts(br.cond.get(), scope, env, res);
      SubtreeCounts bCnt = analyzeStmtListCounts(br.body, scope, env);
      if (isAlt)
        arms.addMax(bCnt);
      else
        arms.addSum(bCnt);
    }
    if (st.hasElse)
      arms.addMax(analyzeStmtListCounts(st.elseBody, scope, env));
    res.addSum(arms);
    return res;
  }
  if (st.kind == StructuredStmt::Kind::BlockStmt) {
    res.addSeqPathSum(analyzeStmtListCounts(st.stmts, scope, env));
    return res;
  }
  if (st.kind == StructuredStmt::Kind::StateBlockStmt) {
    WalkScopeCtx subScope{scope.activeProc, st.fsmName, scope.usedIdents};
    res.addSum(analyzeStmtListCounts(st.stmts, subScope, env));
    return res;
  }
  analyzeLeafStmtCounts(st, scope, env, res);
  return res;
}

SubtreeCounts analyzeStmtListCounts(
    const std::vector<std::shared_ptr<StructuredStmt>> &list,
    const WalkScopeCtx &scope, BehaviorEmitEnv &env) {
  SubtreeCounts total;
  size_t i = 0;
  while (i < list.size()) {
    const auto &st = list[i];
    if (!st) {
      ++i;
      continue;
    }
    if (st->kind == StructuredStmt::Kind::StateBlockStmt) {
      const std::string &fsm = st->fsmName;
      SubtreeCounts caseMax;
      WalkScopeCtx stScope{scope.activeProc, fsm, scope.usedIdents};
      while (i < list.size() && list[i] &&
             list[i]->kind == StructuredStmt::Kind::StateBlockStmt &&
             list[i]->fsmName == fsm) {
        caseMax.addMax(analyzeStmtListCounts(list[i]->stmts, stScope, env));
        ++i;
      }
      total.addSum(std::move(caseMax));
      continue;
    }
    total.addSeqPathSum(analyzeSingleStmtCounts(*st, scope, env));
    ++i;
  }
  return total;
}

void allocateConflictAndUnpackLocals(std::unordered_set<std::string> &used,
                                     BehaviorEmitEnv &env) {
  if (env.stats.maxUnpackWidthComb > 0U)
    env.combUnpackTmpSv = allocateUniqueIdent("__nsx_unpack_comb", used);
  if (env.stats.maxUnpackWidthSeq > 0U)
    env.seqUnpackTmpSv = allocateUniqueIdent("__nsx_unpack_seq", used);

  for (const auto &[regKey, cnt] : env.stats.regMaxSimul) {
    if (cnt < 2U)
      continue;
    std::string stem = regKey;
    for (char &ch : stem) {
      if (ch == '[' || ch == ']' || ch == '.')
        ch = '_';
    }
    env.regWcntSv[regKey] = allocateUniqueIdent(stem + "_wcnt", used);
  }
  for (const auto &[fsmName, cnt] : env.stats.fsmMaxSimul) {
    auto fit = env.syms.fsmsByName.find(fsmName);
    if (cnt >= 2U && fit != env.syms.fsmsByName.end() &&
        fit->second.stateEnumIdents.size() >= 2U) {
      const std::string &svSt = fit->second.stateVarIdent;
      std::string wcnt = allocateUniqueIdent(svSt + "_wcnt", used);
      std::string wtgt = allocateUniqueIdent(svSt + "_wtgt", used);
      env.fsmConflictLocals[fsmName] = {std::move(wcnt), std::move(wtgt)};
    }
  }
  if (env.opts.target == CompileTarget::Sim) {
    for (const auto &[mSv, cnt] : env.stats.memMaxSimul) {
      if (cnt >= 2U) {
        std::string wcnt = allocateUniqueIdent(mSv + "_wcnt", used);
        std::string waddrs = allocateUniqueIdent(mSv + "_waddrs", used);
        env.memHazardLocals[mSv] = {std::move(wcnt), std::move(waddrs)};
      }
    }
  }
}

void analyzeModuleWriteStats(std::unordered_set<std::string> &usedIdents,
                             BehaviorEmitEnv &env) {
  SubtreeCounts total;
  total.addSum(
      analyzeStmtListCounts(env.regions.topStmts, {{}, {}, usedIdents}, env));

  std::unordered_map<std::string, SubtreeCounts> byTopFsm;
  std::vector<std::string> fsmOrder;
  for (const auto &sb : env.regions.stateBlocks) {
    if (byTopFsm.count(sb.fsmName) == 0)
      fsmOrder.push_back(sb.fsmName);
    WalkScopeCtx sbScope{{}, sb.fsmName, usedIdents};
    byTopFsm[sb.fsmName].addMax(analyzeStmtListCounts(sb.body, sbScope, env));
  }
  for (const auto &fn : fsmOrder)
    total.addSum(byTopFsm[fn]);

  for (const auto &pd : env.regions.procDefs)
    total.addSum(analyzeStmtListCounts(pd.body, {pd.name, {}, usedIdents}, env));
  for (const auto &fd : env.regions.funcDefs)
    total.addSum(analyzeStmtListCounts(fd.body, {{}, {}, usedIdents}, env));

  env.stats.combMaxSimul = std::move(total.comb);
  env.stats.regMaxSimul = std::move(total.reg);
  env.stats.fsmMaxSimul = std::move(total.fsm);
  env.stats.memMaxSimul = std::move(total.mem);
  allocateConflictAndUnpackLocals(usedIdents, env);
}

} // namespace

void prepareBehaviorEmitEnv(std::unordered_set<std::string> &usedIdents,
                            BehaviorEmitEnv &env) {
  populateControlAndChildSymbols(env.mod, env.plan, env.structs, usedIdents,
                                 env.syms);
  registerSimBuiltinsIfNeeded(usedIdents, env);
  lowerProcsAndSeqsForModule(env.mod, env.opts, env.syms, usedIdents,
                             env.seqBundle, env.regions);
  analyzeModuleWriteStats(usedIdents, env);
}

} // namespace nsx::fe::debug_sv_detail
