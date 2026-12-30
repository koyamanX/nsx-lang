// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/NSLEmit.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Edition11Lowering.h"

#include <cstddef>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace nsx::fe {

namespace {

class NSLPrinter {
public:
  std::string emitUnit(const SourceUnitAST &u) {
    for (size_t i = 0; i < u.order.size(); ++i) {
      if (i > 0)
        os_ << "\n";
      const std::pair<SourceUnitAST::TopItemKind, size_t> &entry = u.order[i];
      const auto kind = entry.first;
      const size_t idx = entry.second;
      switch (kind) {
      case SourceUnitAST::TopItemKind::Struct:
        emitStruct(u.structs[idx]);
        break;
      case SourceUnitAST::TopItemKind::Param:
        emitParamDecl(u.topParams[idx], 0);
        break;
      case SourceUnitAST::TopItemKind::Declare:
        emitDeclare(u.declares[idx]);
        break;
      case SourceUnitAST::TopItemKind::Module:
        emitModule(u.modules[idx]);
        break;
      default:
        break;
      }
    }
    return os_.str();
  }

private:
  std::ostringstream os_;

  void indent(unsigned depth) {
    for (unsigned i = 0; i < depth; ++i)
      os_ << "    ";
  }

  static std::string escapeString(const std::string &s) {
    std::string out = "\"";
    for (char c : s) {
      if (c == '\\')
        out += "\\\\";
      else if (c == '"')
        out += "\\\"";
      else if (c == '\n')
        out += "\\n";
      else if (c == '\t')
        out += "\\t";
      else
        out.push_back(c);
    }
    out.push_back('"');
    return out;
  }

  static const char *unaryOpText(UnaryOpKind op) { return unaryOpSymbol(op); }

  static const char *binaryOpText(BinaryOpKind op) {
    return binaryOpSymbol(op);
  }

  static char namedRadixChar(int radix) {
    if (radix == 2)
      return 'b';
    if (radix == 8)
      return 'o';
    if (radix == 10)
      return 'd';
    return 'h';
  }

  void emitBitsLit(const ExprAST &e) {
    if (!e.hasZ) {
      os_ << e.bitWidth << "'h" << e.hexVal;
      return;
    }
    os_ << e.bitWidth << "'b";
    auto hexNib = [](char c) -> unsigned {
      if (c >= '0' && c <= '9')
        return static_cast<unsigned>(c - '0');
      if (c >= 'a' && c <= 'f')
        return static_cast<unsigned>(c - 'a') + 10U;
      if (c >= 'A' && c <= 'F')
        return static_cast<unsigned>(c - 'A') + 10U;
      return 0U;
    };
    auto bitAt = [&](const std::string &hex, unsigned bitIdx) -> bool {
      unsigned nibIdx = bitIdx / 4U;
      if (nibIdx >= hex.size())
        return false;
      unsigned nib = hexNib(hex[hex.size() - 1U - nibIdx]);
      return ((nib >> (bitIdx % 4U)) & 1U) != 0U;
    };
    for (unsigned rem = e.bitWidth; rem > 0; --rem) {
      unsigned b = rem - 1U;
      if (bitAt(e.zMaskHex, b))
        os_ << 'z';
      else
        os_ << (bitAt(e.hexVal, b) ? '1' : '0');
    }
  }

  void emitCallOrWidthCastExpr(const ExprAST &e) {
    if (e.kind == ExprAST::Kind::Call) {
      if (e.callee)
        emitExpr(e.callee.get());
      else
        os_ << e.name;
      os_ << "(";
      for (size_t i = 0; i < e.callArgs.size(); ++i) {
        if (i > 0)
          os_ << ", ";
        if (!e.callArgs[i].paramName.empty())
          os_ << e.callArgs[i].paramName << "=";
        emitExpr(e.callArgs[i].expr.get());
      }
      os_ << ")";
      return;
    }
    char opCh = e.isSignedCast ? '#' : '\'';
    if (e.children.size() == 1) {
      os_ << e.castWidth << opCh << "(";
      emitExpr(e.children[0].get());
      os_ << ")";
      return;
    }
    if (e.children.size() >= 2) {
      bool wrapW = (e.children[0]->kind != ExprAST::Kind::Ident &&
                    e.children[0]->kind != ExprAST::Kind::UIntLit);
      if (wrapW)
        os_ << "(";
      emitExpr(e.children[0].get());
      if (wrapW)
        os_ << ")";
      os_ << opCh << "(";
      emitExpr(e.children[1].get());
      os_ << ")";
    }
  }

  void emitExpr(const ExprAST *e, bool wrapComplex = false) {
    if (!e)
      return;
    bool needWrap =
        e->parenthesized ||
        (wrapComplex &&
         (e->kind == ExprAST::Kind::Binary || e->kind == ExprAST::Kind::Cond ||
          e->kind == ExprAST::Kind::Unary));
    if (needWrap)
      os_ << "(";
    switch (e->kind) {
    case ExprAST::Kind::Ident:
      os_ << e->name;
      break;
    case ExprAST::Kind::UIntLit:
    case ExprAST::Kind::RealLit:
      os_ << e->uintText;
      break;
    case ExprAST::Kind::StringLit:
      os_ << escapeString(e->name);
      break;
    case ExprAST::Kind::BitsLit:
      emitBitsLit(*e);
      break;
    case ExprAST::Kind::NamedBitsLit:
      os_ << e->name << "'" << namedRadixChar(e->namedRadix) << e->uintText;
      break;
    case ExprAST::Kind::MemberAccess:
      emitExpr(e->children[0].get(), true);
      os_ << "." << e->name;
      break;
    case ExprAST::Kind::BitSelect:
      emitExpr(e->children[0].get(), true);
      os_ << "[";
      emitExpr(e->children[1].get());
      os_ << "]";
      break;
    case ExprAST::Kind::Slice:
      emitExpr(e->children[0].get(), true);
      os_ << "[";
      emitExpr(e->children[1].get());
      os_ << ":";
      emitExpr(e->children[2].get());
      os_ << "]";
      break;
    case ExprAST::Kind::WidthCast:
    case ExprAST::Kind::Call:
      emitCallOrWidthCastExpr(*e);
      break;
    case ExprAST::Kind::Concat:
      os_ << "{";
      for (size_t i = 0; i < e->children.size(); ++i) {
        if (i > 0)
          os_ << ", ";
        emitExpr(e->children[i].get());
      }
      os_ << "}";
      break;
    case ExprAST::Kind::Replicate: {
      bool wrapCnt = (e->children[0]->kind != ExprAST::Kind::Ident &&
                      e->children[0]->kind != ExprAST::Kind::UIntLit);
      if (wrapCnt)
        os_ << "(";
      emitExpr(e->children[0].get());
      if (wrapCnt)
        os_ << ")";
      os_ << "{";
      emitExpr(e->children[1].get());
      os_ << "}";
      break;
    }
    case ExprAST::Kind::Unary:
      os_ << unaryOpText(e->unaryOp);
      emitExpr(e->children[0].get(), true);
      break;
    case ExprAST::Kind::Binary:
      emitExpr(e->children[0].get(), true);
      os_ << " " << binaryOpText(e->binaryOp) << " ";
      emitExpr(e->children[1].get(), true);
      break;
    case ExprAST::Kind::Cond:
      os_ << "if (";
      emitExpr(e->children[0].get());
      os_ << ") ";
      emitExpr(e->children[1].get(), true);
      os_ << " else ";
      emitExpr(e->children[2].get(), true);
      break;
    case ExprAST::Kind::IncDec:
      if (e->incDecOp == IncDecKind::PreInc)
        os_ << "++" << e->name;
      else if (e->incDecOp == IncDecKind::PreDec)
        os_ << "--" << e->name;
      else if (e->incDecOp == IncDecKind::PostInc)
        os_ << e->name << "++";
      else
        os_ << e->name << "--";
      break;
    default:
      os_ << "0";
      break;
    }
    if (needWrap)
      os_ << ")";
  }

  void emitSig(const SignalDeclAST &s) {
    os_ << s.name;
    if (s.hasExplicitWidth) {
      os_ << "[";
      if (s.widthExpr)
        emitExpr(s.widthExpr.get());
      else
        os_ << s.width;
      os_ << "]";
    }
  }

  void emitParamDecl(const ParamDeclAST &p, unsigned depth) {
    indent(depth);
    os_ << (p.isString ? "param_str " : "param_int ") << p.name;
    if (p.hasDefault) {
      os_ << " = ";
      if (p.isString)
        os_ << escapeString(p.defaultStr);
      else
        emitExpr(p.defaultIntExpr.get());
    }
    os_ << ";\n";
  }

  void emitStruct(const StructDefAST &sd) {
    os_ << "struct " << sd.name << " {\n";
    for (const auto &m : sd.members) {
      indent(1);
      os_ << m.name;
      if (m.widthExpr) {
        os_ << "[";
        emitExpr(m.widthExpr.get());
        os_ << "]";
      }
      os_ << ";\n";
    }
    os_ << "};\n";
  }

  void emitControlPortLine(const ControlPortDeclAST &cp, unsigned depth) {
    indent(depth);
    if (cp.kind == ControlPortDeclAST::Kind::FuncIn)
      os_ << "func_in ";
    else if (cp.kind == ControlPortDeclAST::Kind::FuncOut)
      os_ << "func_out ";
    else
      os_ << "func_self ";
    os_ << cp.name;
    if (!cp.paramNames.empty()) {
      os_ << "(";
      for (size_t i = 0; i < cp.paramNames.size(); ++i) {
        if (i > 0)
          os_ << ", ";
        os_ << cp.paramNames[i];
      }
      os_ << ")";
    } else {
      os_ << "()";
    }
    if (!cp.returnName.empty())
      os_ << " : " << cp.returnName;
    os_ << ";\n";
  }

  void emitPortDecl(const PortDeclAST &p, unsigned depth) {
    indent(depth);
    if (p.dir == PortDeclAST::Dir::Input)
      os_ << "input ";
    else if (p.dir == PortDeclAST::Dir::Output)
      os_ << "output ";
    else
      os_ << "inout ";
    for (size_t i = 0; i < p.signals.size(); ++i) {
      if (i > 0)
        os_ << ", ";
      emitSig(p.signals[i]);
    }
    os_ << ";\n";
  }

  void emitDeclare(const DeclareAST &d) {
    os_ << "declare " << d.name;
    if (d.isInterface)
      os_ << " interface";
    else if (d.isSimulation)
      os_ << " simulation";
    os_ << " {\n";
    for (const auto &pr : d.params)
      emitParamDecl(pr, 1);
    size_t cpIdx = 0;
    for (size_t pIdx = 0; pIdx < d.ports.size(); ++pIdx) {
      while (cpIdx < d.controlPorts.size() &&
             d.controlPorts[cpIdx].portsCountBefore <= pIdx) {
        emitControlPortLine(d.controlPorts[cpIdx++], 1);
      }
      emitPortDecl(d.ports[pIdx], 1);
    }
    while (cpIdx < d.controlPorts.size())
      emitControlPortLine(d.controlPorts[cpIdx++], 1);
    os_ << "}\n";
  }

  void emitExprList(const std::vector<std::unique_ptr<ExprAST>> &vals) {
    for (size_t j = 0; j < vals.size(); ++j) {
      if (j > 0)
        os_ << ", ";
      emitExpr(vals[j].get());
    }
  }

  void emitOneStructVarItem(const StructVarItemAST &v) {
    os_ << v.name;
    if (v.countExpr) {
      os_ << "[";
      emitExpr(v.countExpr.get());
      os_ << "]";
    }
    if (!v.hasInit)
      return;
    os_ << " = ";
    if (v.hasMemberInitList) {
      os_ << "{";
      emitExprList(v.initVals);
      os_ << "}";
    } else {
      emitExpr(v.initExpr.get());
    }
  }

  void emitOneSubmodInstItem(const SubmodInstItemAST &inst) {
    os_ << inst.name;
    if (inst.countExpr) {
      os_ << "[";
      emitExpr(inst.countExpr.get());
      os_ << "]";
      return;
    }
    if (!inst.hasParams)
      return;
    os_ << "(";
    for (size_t j = 0; j < inst.params.size(); ++j) {
      if (j > 0)
        os_ << ", ";
      if (!inst.params[j].paramName.empty())
        os_ << inst.params[j].paramName << "=";
      if (inst.params[j].isString)
        os_ << escapeString(inst.params[j].strVal);
      else
        emitExpr(inst.params[j].intExpr.get());
    }
    os_ << ")";
  }

  void emitStructOrSubmodDecl(const DeclItemAST &di, unsigned depth) {
    indent(depth);
    if (di.kind == DeclItemAST::Kind::StructVar) {
      os_ << di.structVar.structName << (di.structVar.isReg ? " reg " : " wire ");
      for (size_t i = 0; i < di.structVar.vars.size(); ++i) {
        if (i > 0)
          os_ << ", ";
        emitOneStructVarItem(di.structVar.vars[i]);
      }
      os_ << ";\n";
      return;
    }
    os_ << di.submodule.moduleName << " ";
    for (size_t i = 0; i < di.submodule.instances.size(); ++i) {
      if (i > 0)
        os_ << ", ";
      emitOneSubmodInstItem(di.submodule.instances[i]);
    }
    os_ << ";\n";
  }

  void emitRegDeclLine(const std::vector<RegDeclAST> &regs, unsigned depth) {
    indent(depth);
    os_ << "reg ";
    for (size_t i = 0; i < regs.size(); ++i) {
      if (i > 0)
        os_ << ", ";
      emitSig(regs[i].sig);
      if (regs[i].hasInit && regs[i].initExpr) {
        os_ << " = ";
        emitExpr(regs[i].initExpr.get());
      }
    }
    os_ << ";\n";
  }

  void emitMemDeclLine(const std::vector<MemDeclAST> &mems, unsigned depth) {
    indent(depth);
    os_ << "mem ";
    for (size_t i = 0; i < mems.size(); ++i) {
      if (i > 0)
        os_ << ", ";
      const auto &m = mems[i];
      os_ << m.name << "[";
      emitExpr(m.depthExpr.get());
      os_ << "]";
      if (m.widthExpr) {
        os_ << "[";
        emitExpr(m.widthExpr.get());
        os_ << "]";
      }
      if (m.hasInit) {
        os_ << " = {";
        emitExprList(m.initVals);
        os_ << "}";
      }
    }
    os_ << ";\n";
  }

  void emitProcNameDeclLine(const std::vector<ControlPortDeclAST> &procs,
                            unsigned depth) {
    indent(depth);
    os_ << "proc_name ";
    for (size_t i = 0; i < procs.size(); ++i) {
      if (i > 0)
        os_ << ", ";
      os_ << procs[i].name;
      if (!procs[i].paramNames.empty()) {
        os_ << "(";
        for (size_t j = 0; j < procs[i].paramNames.size(); ++j) {
          if (j > 0)
            os_ << ", ";
          os_ << procs[i].paramNames[j];
        }
        os_ << ")";
      }
    }
    os_ << ";\n";
  }

  void emitSimpleNameDeclLine(DeclItemAST::Kind kind,
                              const std::vector<SignalDeclAST> &names,
                              unsigned depth) {
    indent(depth);
    const char *kw = "integer ";
    if (kind == DeclItemAST::Kind::StateName)
      kw = "state_name ";
    else if (kind == DeclItemAST::Kind::FirstState)
      kw = "first_state ";
    else if (kind == DeclItemAST::Kind::LabelName)
      kw = "label_name ";
    os_ << kw;
    for (size_t i = 0; i < names.size(); ++i) {
      if (i > 0)
        os_ << ", ";
      os_ << names[i].name;
    }
    os_ << ";\n";
  }

  void emitDeclItem(const DeclItemAST &di, unsigned depth) {
    switch (di.kind) {
    case DeclItemAST::Kind::Wire:
    case DeclItemAST::Kind::Variable:
      indent(depth);
      os_ << (di.kind == DeclItemAST::Kind::Variable ? "variable " : "wire ");
      for (size_t i = 0; i < di.wires.size(); ++i) {
        if (i > 0)
          os_ << ", ";
        emitSig(di.wires[i]);
      }
      os_ << ";\n";
      return;
    case DeclItemAST::Kind::Reg:
      emitRegDeclLine(di.regs, depth);
      return;
    case DeclItemAST::Kind::Mem:
      emitMemDeclLine(di.mems, depth);
      return;
    case DeclItemAST::Kind::FuncSelf:
      for (const auto &fs : di.funcSelfs)
        emitControlPortLine(fs, depth);
      return;
    case DeclItemAST::Kind::ProcName:
      emitProcNameDeclLine(di.procDecls, depth);
      return;
    case DeclItemAST::Kind::StateName:
    case DeclItemAST::Kind::FirstState:
    case DeclItemAST::Kind::LabelName:
    case DeclItemAST::Kind::Integer:
      emitSimpleNameDeclLine(di.kind, di.nameDecls, depth);
      return;
    case DeclItemAST::Kind::StructVar:
    case DeclItemAST::Kind::Submodule:
      emitStructOrSubmodDecl(di, depth);
      return;
    default:
      return;
    }
  }

  void emitLoopUpdateClause(const StmtAST *upd, const char *assignOp) {
    if (!upd)
      return;
    if (upd->kind == StmtAST::Kind::IncDec) {
      emitExpr(upd->incDecExpr.get());
    } else if (upd->kind == StmtAST::Kind::Assign) {
      os_ << upd->lhsName << assignOp;
      emitExpr(upd->rhs.get());
    }
  }

  void emitForHeader(const StmtAST &st) {
    for (size_t i = 0; i < st.forInits.size(); ++i) {
      if (i > 0)
        os_ << ", ";
      if (st.forInits[i].isAssign)
        os_ << st.forInits[i].name << " := ";
      emitExpr(st.forInits[i].expr.get());
    }
    if (!st.forHasSemicolons)
      return;
    os_ << "; ";
    if (st.cond)
      emitExpr(st.cond.get());
    os_ << "; ";
    emitLoopUpdateClause(st.forUpdateStmt.get(), " := ");
  }

  void emitLoopOrGenStmt(const StmtAST &st, unsigned depth) {
    indent(depth);
    if (st.kind == StmtAST::Kind::While) {
      os_ << "while (";
      emitExpr(st.cond.get());
      os_ << ") {\n";
      for (const auto &ch : st.stmts)
        emitStmt(ch.get(), depth + 1);
      indent(depth);
      os_ << "}\n";
      return;
    }
    if (st.kind == StmtAST::Kind::For) {
      os_ << "for (";
      emitForHeader(st);
      os_ << ") {\n";
      for (const auto &ch : st.stmts)
        emitStmt(ch.get(), depth + 1);
      indent(depth);
      os_ << "}\n";
      return;
    }
    os_ << "generate (" << st.lhsName << " = ";
    emitExpr(st.rhs.get());
    os_ << "; ";
    emitExpr(st.cond.get());
    os_ << "; ";
    emitLoopUpdateClause(st.forUpdateStmt.get(), " = ");
    os_ << ")\n";
    emitStmt(st.thenBranch.get(), depth + 1);
  }

  void emitAssignStmtLine(const StmtAST &st, unsigned depth) {
    indent(depth);
    if (st.isLhsUnpack) {
      os_ << ".{";
      emitExprList(st.lhsUnpackTargets);
      os_ << "}";
    } else {
      emitExpr(st.lhsExpr.get());
    }
    os_ << (st.isSync ? " := " : " = ");
    emitExpr(st.rhs.get());
    os_ << ";\n";
  }

  void emitSimpleStmt(const StmtAST &st, unsigned depth) {
    switch (st.kind) {
    case StmtAST::Kind::EmptyStep:
      indent(depth);
      os_ << ";\n";
      return;
    case StmtAST::Kind::LabelDef:
      indent(depth > 0 ? depth - 1 : 0);
      os_ << st.lhsName << ":\n";
      return;
    case StmtAST::Kind::Assign:
      emitAssignStmtLine(st, depth);
      return;
    case StmtAST::Kind::IncDec:
      indent(depth);
      emitExpr(st.incDecExpr.get());
      os_ << ";\n";
      return;
    case StmtAST::Kind::Call:
      indent(depth);
      emitExpr(st.callExpr.get());
      os_ << ";\n";
      return;
    case StmtAST::Kind::Return:
      indent(depth);
      os_ << "return ";
      emitExpr(st.rhs.get());
      os_ << ";\n";
      return;
    case StmtAST::Kind::Goto:
      indent(depth);
      os_ << "goto " << st.lhsName << ";\n";
      return;
    case StmtAST::Kind::Finish:
      indent(depth);
      if (!st.lhsName.empty())
        os_ << "finish " << st.lhsName << ";\n";
      else
        os_ << "finish;\n";
      return;
    case StmtAST::Kind::SimInit:
      indent(depth);
      os_ << "_init\n";
      emitStmt(st.thenBranch.get(), depth);
      return;
    case StmtAST::Kind::SimDelay:
      indent(depth);
      os_ << "_delay(";
      emitExpr(st.cond.get());
      os_ << ");\n";
      return;
    case StmtAST::Kind::SimTask:
    case StmtAST::Kind::ReadMem:
      indent(depth);
      os_ << "_" << st.lhsName;
      if (st.kind == StmtAST::Kind::ReadMem || st.simHasArgsParen ||
          !st.simArgs.empty()) {
        os_ << "(";
        for (size_t i = 0; i < st.simArgs.size(); ++i) {
          if (i > 0)
            os_ << ", ";
          emitExpr(st.simArgs[i].get());
        }
        os_ << ")";
      }
      os_ << ";\n";
      return;
    default:
      return;
    }
  }

  void emitStmt(const StmtAST *st, unsigned depth) {
    if (!st)
      return;
    switch (st->kind) {
    case StmtAST::Kind::Decl:
      emitDeclItem(st->declItem, depth);
      return;
    case StmtAST::Kind::EmptyStep:
    case StmtAST::Kind::LabelDef:
    case StmtAST::Kind::Assign:
    case StmtAST::Kind::IncDec:
    case StmtAST::Kind::Call:
    case StmtAST::Kind::Return:
    case StmtAST::Kind::Goto:
    case StmtAST::Kind::Finish:
    case StmtAST::Kind::SimInit:
    case StmtAST::Kind::SimDelay:
    case StmtAST::Kind::SimTask:
    case StmtAST::Kind::ReadMem:
      emitSimpleStmt(*st, depth);
      return;
    case StmtAST::Kind::Block:
    case StmtAST::Kind::Seq:
      indent(depth);
      if (st->kind == StmtAST::Kind::Seq)
        os_ << "seq ";
      os_ << "{\n";
      for (const auto &ch : st->stmts)
        emitStmt(ch.get(), depth + 1);
      indent(depth);
      os_ << "}\n";
      return;
    case StmtAST::Kind::If:
      indent(depth);
      os_ << "if (";
      emitExpr(st->cond.get());
      os_ << ")\n";
      emitStmt(st->thenBranch.get(), depth + 1);
      if (st->elseBranch) {
        indent(depth);
        os_ << "else\n";
        emitStmt(st->elseBranch.get(), depth + 1);
      }
      return;
    case StmtAST::Kind::Alt:
    case StmtAST::Kind::Any:
      indent(depth);
      os_ << (st->kind == StmtAST::Kind::Alt ? "alt {\n" : "any {\n");
      for (const auto &br : st->branches) {
        indent(depth + 1);
        emitExpr(br.cond.get());
        os_ << ":\n";
        emitStmt(br.body.get(), depth + 2);
      }
      if (st->elseBranch) {
        indent(depth + 1);
        os_ << "else:\n";
        emitStmt(st->elseBranch.get(), depth + 2);
      }
      indent(depth);
      os_ << "}\n";
      return;
    case StmtAST::Kind::FuncBody:
      indent(depth);
      os_ << "func ";
      if (!st->funcInstName.empty()) {
        os_ << st->funcInstName;
        if (st->funcInstIndexExpr) {
          os_ << "[";
          emitExpr(st->funcInstIndexExpr.get());
          os_ << "]";
        }
        os_ << ".";
      }
      os_ << st->funcName << "\n";
      emitStmt(st->thenBranch.get(), depth + 1);
      return;
    case StmtAST::Kind::ProcBody:
    case StmtAST::Kind::StateBody:
      indent(depth);
      os_ << (st->kind == StmtAST::Kind::ProcBody ? "proc " : "state ")
          << st->lhsName << "\n";
      emitStmt(st->thenBranch.get(), depth + 1);
      return;
    case StmtAST::Kind::While:
    case StmtAST::Kind::For:
    case StmtAST::Kind::Generate:
      emitLoopOrGenStmt(*st, depth);
      return;
    default:
      return;
    }
  }

  void emitModule(const ModuleAST &m) {
    os_ << "module " << m.name << " {\n";
    for (const auto &st : m.stmts)
      emitStmt(st.get(), 1);
    os_ << "}\n";
  }
};

} // namespace

// @req NSX-8.5-001
std::string emitPureNSL(const SourceUnitAST &loweredUnit) {
  NSLPrinter printer;
  return printer.emitUnit(loweredUnit);
}

// @req NSX-8.5-001
std::string lowerAndEmitPureNSL(const SourceUnitAST &unit,
                                const CompileConfig &config,
                                DiagnosticEngine &diag,
                                std::vector<std::string> &reqIds) {
  reqIds.emplace_back("NSX-8.5-001");
  if (unit.edition == LanguageEdition::V1_1 ||
      config.edition == LanguageEdition::V1_1) {
    SourceUnitAST lowered =
        lowerEdition11SourceUnit(unit, config, diag, reqIds);
    if (diag.hasError)
      return {};
    return emitPureNSL(lowered);
  }
  if (diag.hasError)
    return {};
  return emitPureNSL(unit);
}

} // namespace nsx::fe
