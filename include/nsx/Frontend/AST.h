// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_AST_H
#define NSX_FRONTEND_AST_H

#include "nsx/Frontend/Diagnostic.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nsx::fe {

enum class UnaryOpKind {
  Plus,
  Not,
  BitNot,
  RedAnd,
  RedXor,
  RedOr,
  RedNand,
  RedXnor,
  RedNor,
  Negate,
};

enum class BinaryOpKind {
  LogOr,
  LogAnd,
  BitOr,
  BitAnd,
  BitXor,
  Eq,
  Ne,
  Lt,
  Le,
  Gt,
  Ge,
  Shl,
  Shr,
  Add,
  Sub,
  Mul,
  Div,
  Mod,
};

enum class IncDecKind {
  PreInc,
  PostInc,
  PreDec,
  PostDec,
};

struct ExprAST;

struct CallArgAST {
  std::string paramName;
  SourceLoc loc;
  std::unique_ptr<ExprAST> expr;
};

struct ExprAST {
  enum class Kind {
    Ident,
    MemberAccess,
    BitSelect,
    Slice,
    UIntLit,
    RealLit,
    NamedBitsLit,
    StringLit,
    BitsLit,
    WidthCast,
    Concat,
    Replicate,
    Unary,
    Binary,
    Cond,
    IncDec,
    Call,
    Error,
  };

  Kind kind;
  SourceLoc loc;
  bool parenthesized = false;

  // Ident / MemberAccess / IncDec / Call / StringLit
  std::string name;
  uint64_t idx1 = 0;
  uint64_t idx2 = 0;
  SourceLoc idx1Loc;
  SourceLoc idx2Loc;
  std::unique_ptr<ExprAST> callee;
  std::vector<CallArgAST> callArgs;

  // UIntLit / RealLit / NamedBitsLit
  std::string uintText;
  double realVal = 0.0;
  int namedRadix = 0;

  // BitsLit
  unsigned bitWidth = 1;
  std::string hexVal;
  std::string zMaskHex;
  bool hasZ = false;

  // WidthCast
  unsigned castWidth = 1;
  bool isSignedCast = false;

  // Unary / Binary / Cond / Concat / Replicate / IncDec / BitSelect / Slice
  UnaryOpKind unaryOp = UnaryOpKind::Not;
  BinaryOpKind binaryOp = BinaryOpKind::Add;
  IncDecKind incDecOp = IncDecKind::PostInc;
  std::vector<std::unique_ptr<ExprAST>> children;
};

struct SignalDeclAST {
  std::string name;
  SourceLoc loc;
  int64_t width = 1;
  bool hasExplicitWidth = false;
  SourceLoc widthLoc;
  std::unique_ptr<ExprAST> widthExpr;
};

struct PortDeclAST {
  enum class Dir { Input, Output, Inout };
  Dir dir = Dir::Input;
  std::vector<SignalDeclAST> signals;
};

struct ParamDeclAST {
  bool isString = false;
  std::string name;
  SourceLoc loc;
  bool hasDefault = false;
  std::unique_ptr<ExprAST> defaultIntExpr;
  std::string defaultStr;
  SourceLoc defaultLoc;
};

struct StructMemberAST {
  std::string name;
  SourceLoc loc;
  std::unique_ptr<ExprAST> widthExpr;
  SourceLoc widthLoc;
};

struct StructDefAST {
  std::string name;
  SourceLoc loc;
  std::vector<StructMemberAST> members;
  std::vector<std::string> poisonedNames;
  bool hasParseError = false;
};

struct StructVarItemAST {
  std::string name;
  SourceLoc loc;
  std::unique_ptr<ExprAST> countExpr;
  SourceLoc countLoc;
  bool hasInit = false;
  bool hasMemberInitList = false;
  std::unique_ptr<ExprAST> initExpr;
  std::vector<std::unique_ptr<ExprAST>> initVals;
  SourceLoc initLoc;
};

struct StructVarDeclAST {
  std::string structName;
  SourceLoc typeLoc;
  bool isReg = false;
  std::vector<StructVarItemAST> vars;
};

struct SubmodArgAST {
  std::string paramName;
  SourceLoc loc;
  bool isString = false;
  std::string strVal;
  std::unique_ptr<ExprAST> intExpr;
};

struct SubmodInstItemAST {
  std::string name;
  SourceLoc loc;
  std::unique_ptr<ExprAST> countExpr;
  SourceLoc countLoc;
  bool hasParams = false;
  std::vector<SubmodArgAST> params;
};

struct SubmodDeclAST {
  std::string moduleName;
  SourceLoc typeLoc;
  std::vector<SubmodInstItemAST> instances;
};

struct RegDeclAST {
  SignalDeclAST sig;
  bool hasInit = false;
  bool hasMemberInitList = false;
  std::unique_ptr<ExprAST> initExpr;
  std::vector<std::unique_ptr<ExprAST>> initVals;
  SourceLoc initLoc;
};

struct ControlPortDeclAST {
  enum class Kind { FuncIn, FuncOut, FuncSelf };
  Kind kind = Kind::FuncIn;
  std::string name;
  SourceLoc loc;
  size_t portsCountBefore = 0;
  std::vector<std::string> paramNames;
  std::vector<SourceLoc> paramLocs;
  std::string returnName;
  SourceLoc returnLoc;
};

struct MemDeclAST {
  std::string name;
  SourceLoc loc;
  std::unique_ptr<ExprAST> depthExpr;
  SourceLoc depthLoc;
  std::unique_ptr<ExprAST> widthExpr;
  SourceLoc widthLoc;
  bool hasInit = false;
  SourceLoc initLoc;
  std::vector<std::unique_ptr<ExprAST>> initVals;
};

struct DeclItemAST {
  enum class Kind {
    Wire,
    Reg,
    Mem,
    FuncSelf,
    StructVar,
    Submodule,
    ProcName,
    StateName,
    FirstState,
    LabelName,
    Integer,
    Variable,
  };
  Kind kind = Kind::Wire;
  std::vector<SignalDeclAST> wires;
  std::vector<RegDeclAST> regs;
  std::vector<MemDeclAST> mems;
  std::vector<ControlPortDeclAST> funcSelfs;
  StructVarDeclAST structVar;
  SubmodDeclAST submodule;
  std::vector<ControlPortDeclAST> procDecls;
  std::vector<SignalDeclAST> nameDecls;
};

struct StmtAST;

struct GuardedBranchAST {
  std::unique_ptr<ExprAST> cond;
  SourceLoc loc;
  std::unique_ptr<StmtAST> body;
};

struct ForInitItemAST {
  bool isAssign = false;
  std::string name;
  SourceLoc loc;
  std::unique_ptr<ExprAST> expr;
};

struct StmtAST {
  enum class Kind {
    Decl,
    Assign,
    If,
    Block,
    EmptyStep,
    IncDec,
    Alt,
    Any,
    FuncBody,
    Return,
    Call,
    Seq,
    While,
    For,
    LabelDef,
    ProcBody,
    StateBody,
    Goto,
    Finish,
    Generate,
    SimInit,
    SimDelay,
    SimTask,
    ReadMem,
  };

  // Pointer and container fields (8-byte aligned) grouped ahead of narrow
  // enums and booleans to minimize per-node struct padding.
  std::unique_ptr<ExprAST> lhsExpr;
  std::unique_ptr<ExprAST> lhsIndex;
  std::unique_ptr<ExprAST> rhs;
  std::unique_ptr<ExprAST> cond;
  std::unique_ptr<StmtAST> thenBranch;
  std::unique_ptr<StmtAST> elseBranch;
  std::unique_ptr<ExprAST> funcInstIndexExpr;
  std::unique_ptr<StmtAST> forUpdateStmt;
  std::unique_ptr<ExprAST> incDecExpr;
  std::unique_ptr<ExprAST> callExpr;

  std::vector<std::unique_ptr<ExprAST>> lhsUnpackTargets;
  std::vector<GuardedBranchAST> branches;
  std::vector<std::unique_ptr<StmtAST>> stmts;
  std::vector<ForInitItemAST> forInits;
  std::vector<std::unique_ptr<ExprAST>> simArgs;

  std::string lhsName;
  std::string funcInstName;
  std::string funcName;

  SourceLoc loc;
  SourceLoc lhsLoc;
  SourceLoc opLoc;
  SourceLoc funcInstLoc;
  SourceLoc funcNameLoc;

  DeclItemAST declItem;

  Kind kind;
  bool lhsHasBitSelect = false;
  bool lhsHasSingleIndex = false;
  bool isLhsUnpack = false;
  bool isSync = false;
  bool forHasSemicolons = false;
  bool simHasArgsParen = false;
};

struct DeclareAST {
  std::string name;
  SourceLoc loc;
  SourceLoc endLoc;
  std::vector<PortDeclAST> ports;
  std::vector<ControlPortDeclAST> controlPorts;
  std::vector<ParamDeclAST> params;
  std::vector<std::string> poisonedNames;
  bool isInterface = false;
  bool isSimulation = false;
  bool hasParseError = false;
  bool failedOpenBrace = false;
  bool hasCloseBrace = false;
};

struct ModuleAST {
  std::string name;
  SourceLoc loc;
  SourceLoc endLoc;
  std::vector<DeclItemAST> decls;
  std::vector<std::unique_ptr<StmtAST>> stmts;
  std::vector<std::string> poisonedNames;
  bool hasParseError = false;
  bool hasCloseBrace = false;
};

struct SourceUnitAST {
  std::vector<StructDefAST> structs;
  std::vector<ParamDeclAST> topParams;
  std::vector<DeclareAST> declares;
  std::vector<ModuleAST> modules;
  enum class TopItemKind { Struct, Param, Declare, Module };
  std::vector<std::pair<TopItemKind, size_t>> order;
  std::vector<std::string> poisonedStructs;
  std::vector<std::string> poisonedDeclares;
  std::vector<std::string> includedFiles;
};

} // namespace nsx::fe

#endif // NSX_FRONTEND_AST_H
