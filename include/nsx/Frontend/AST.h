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

inline const char *unaryOpSymbol(UnaryOpKind op) {
  switch (op) {
  case UnaryOpKind::Plus:
    return "+";
  case UnaryOpKind::Not:
    return "!";
  case UnaryOpKind::BitNot:
    return "~";
  case UnaryOpKind::RedAnd:
    return "&";
  case UnaryOpKind::RedXor:
    return "^";
  case UnaryOpKind::RedOr:
    return "|";
  case UnaryOpKind::RedNand:
    return "~&";
  case UnaryOpKind::RedXnor:
    return "~^";
  case UnaryOpKind::RedNor:
    return "~|";
  case UnaryOpKind::Negate:
    return "-";
  }
  return "!";
}

inline const char *binaryOpSymbol(BinaryOpKind op) {
  switch (op) {
  case BinaryOpKind::LogOr:
    return "||";
  case BinaryOpKind::LogAnd:
    return "&&";
  case BinaryOpKind::BitOr:
    return "|";
  case BinaryOpKind::BitAnd:
    return "&";
  case BinaryOpKind::BitXor:
    return "^";
  case BinaryOpKind::Eq:
    return "==";
  case BinaryOpKind::Ne:
    return "!=";
  case BinaryOpKind::Lt:
    return "<";
  case BinaryOpKind::Le:
    return "<=";
  case BinaryOpKind::Gt:
    return ">";
  case BinaryOpKind::Ge:
    return ">=";
  case BinaryOpKind::Shl:
    return "<<";
  case BinaryOpKind::Shr:
    return ">>";
  case BinaryOpKind::Add:
    return "+";
  case BinaryOpKind::Sub:
    return "-";
  case BinaryOpKind::Mul:
    return "*";
  case BinaryOpKind::Div:
    return "/";
  case BinaryOpKind::Mod:
    return "%";
  }
  return "+";
}

enum class IncDecKind {
  PreInc,
  PostInc,
  PreDec,
  PostDec,
};

struct ExprAST;
struct StmtAST;

struct AttributeAST {
  std::string name;
  SourceLoc loc;
  bool hasParens = false;
  std::vector<std::string> args;
  std::vector<SourceLoc> argLocs;
};

struct ImportDeclAST {
  std::string targetPackage;
  SourceLoc loc;
  SourceLoc pkgLoc;
  bool isGlob = false;
  std::vector<std::string> symbols;
  std::vector<SourceLoc> symbolLocs;
  std::string packageName;
};

struct GenericArgAST {
  std::string paramName;
  SourceLoc loc;
  bool isBracketBits = false;
  std::unique_ptr<ExprAST> widthExpr;
  std::string targetName;
  std::vector<GenericArgAST> subArgs;
  std::unique_ptr<ExprAST> expr;
};

struct GenericParamAST {
  enum class Kind { Type, ConstInt, ModuleProto };
  Kind kind = Kind::Type;
  std::string name;
  SourceLoc loc;
  std::string protoName;
  SourceLoc protoLoc;
  std::vector<GenericArgAST> protoArgs;
  bool hasDefault = false;
  SourceLoc defaultLoc;
  GenericArgAST defaultArg;
};

struct PatternAST {
  enum class Kind {
    Wildcard,
    EnumVariant,
    Literal,
    Range,
    Or,
    Tuple,
    Error,
  };
  Kind kind = Kind::Error;
  SourceLoc loc;
  std::string typeName;
  std::vector<GenericArgAST> typeGenericArgs;
  std::string variantName;
  std::unique_ptr<ExprAST> litExpr;
  std::unique_ptr<PatternAST> rangeLo;
  std::unique_ptr<PatternAST> rangeHi;
  std::vector<std::unique_ptr<PatternAST>> items;
};

struct MatchExprArmAST {
  SourceLoc loc;
  std::unique_ptr<PatternAST> pattern;
  std::unique_ptr<ExprAST> body;
};

struct MatchStmtArmAST {
  SourceLoc loc;
  std::unique_ptr<PatternAST> pattern;
  std::unique_ptr<StmtAST> body;
};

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
    PathRef,
    Match,
    StructLit,
    WidthOf,
    Clog2,
    PatternBitsLit,
    Error,
  };

  Kind kind;
  SourceLoc loc;
  bool parenthesized = false;

  // Ident / MemberAccess / IncDec / Call / StringLit / PathRef
  std::string name;
  std::string memberName;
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

  // BitsLit / PatternBitsLit
  unsigned bitWidth = 1;
  std::string hexVal;
  std::string zMaskHex;
  bool hasZ = false;
  std::string qMaskHex;
  bool hasWildcardQ = false;

  // WidthCast
  unsigned castWidth = 1;
  bool isSignedCast = false;
  bool isBracketWidthCast = false;

  // Unary / Binary / Cond / Concat / Replicate / IncDec / BitSelect / Slice / Match
  UnaryOpKind unaryOp = UnaryOpKind::Not;
  BinaryOpKind binaryOp = BinaryOpKind::Add;
  IncDecKind incDecOp = IncDecKind::PostInc;
  std::vector<AttributeAST> attrs;
  std::vector<GenericArgAST> genericArgs;
  std::vector<MatchExprArmAST> matchArms;
  std::vector<std::unique_ptr<ExprAST>> children;
};

struct SignalDeclAST {
  std::string name;
  SourceLoc loc;
  int64_t width = 1;
  bool hasExplicitWidth = false;
  SourceLoc widthLoc;
  std::unique_ptr<ExprAST> widthExpr;
  std::unique_ptr<ExprAST> arrayCountExpr;
  SourceLoc arrayCountLoc;
};

struct PortDeclAST {
  enum class Dir { Input, Output, Inout };
  Dir dir = Dir::Input;
  std::string typeName;
  SourceLoc typeLoc;
  std::vector<GenericArgAST> typeGenericArgs;
  bool hasPrefixWidth = false;
  std::unique_ptr<ExprAST> prefixWidthExpr;
  SourceLoc prefixWidthLoc;
  std::vector<SignalDeclAST> signals;
};

struct ConstDeclAST {
  std::string name;
  SourceLoc loc;
  bool isPub = false;
  bool isIntegerType = false;
  bool hasExplicitWidth = false;
  std::string typeName;
  SourceLoc typeLoc;
  std::vector<GenericArgAST> typeGenericArgs;
  std::unique_ptr<ExprAST> widthExpr;
  SourceLoc widthLoc;
  std::unique_ptr<ExprAST> valueExpr;
  std::vector<AttributeAST> attrs;
  std::string packageName;
};

struct TypeSpecAST {
  bool isInteger = false;
  bool isBracketBits = false;
  std::string typeName;
  SourceLoc loc;
  std::vector<GenericArgAST> genericArgs;
  std::unique_ptr<ExprAST> widthExpr;
};

struct ConstFuncParamAST {
  TypeSpecAST type;
  std::string name;
  SourceLoc loc;
};

struct ConstFuncDefAST {
  std::string name;
  SourceLoc loc;
  bool isPub = false;
  std::vector<AttributeAST> attrs;
  std::vector<GenericParamAST> genericParams;
  std::vector<ConstFuncParamAST> params;
  TypeSpecAST returnType;
  std::vector<std::unique_ptr<StmtAST>> stmts;
  std::string packageName;
  bool hasParseError = false;
};

struct EnumVariantAST {
  std::string name;
  SourceLoc loc;
  bool hasExplicitValue = false;
  std::unique_ptr<ExprAST> valueExpr;
};

struct EnumDefAST {
  std::string name;
  SourceLoc loc;
  bool isPub = false;
  bool hasExplicitWidth = false;
  std::unique_ptr<ExprAST> widthExpr;
  SourceLoc widthLoc;
  std::vector<AttributeAST> attrs;
  std::vector<GenericParamAST> genericParams;
  std::vector<EnumVariantAST> variants;
  std::string packageName;
  bool hasParseError = false;
};

struct ParamDeclAST {
  bool isString = false;
  std::string name;
  SourceLoc loc;
  bool hasDefault = false;
  std::unique_ptr<ExprAST> defaultIntExpr;
  std::string defaultStr;
  SourceLoc defaultLoc;
  std::string packageName;
};

struct StructMemberAST {
  std::string name;
  SourceLoc loc;
  std::string typeName;
  SourceLoc typeLoc;
  std::vector<GenericArgAST> typeGenericArgs;
  bool hasPrefixWidth = false;
  std::unique_ptr<ExprAST> widthExpr;
  SourceLoc widthLoc;
  std::unique_ptr<ExprAST> arrayCountExpr;
  SourceLoc arrayCountLoc;
};

struct ConstIfStructAST;

struct StructBodyItemAST {
  bool isConstIf = false;
  StructMemberAST member;
  std::unique_ptr<ConstIfStructAST> constIf;
};

struct ConstIfStructAST {
  SourceLoc loc;
  std::unique_ptr<ExprAST> cond;
  std::vector<StructBodyItemAST> thenItems;
  std::vector<StructBodyItemAST> elseItems;
};

struct StructDefAST {
  std::string name;
  SourceLoc loc;
  bool isPub = false;
  std::vector<AttributeAST> attrs;
  std::vector<GenericParamAST> genericParams;
  std::vector<StructMemberAST> members;
  std::vector<StructBodyItemAST> bodyItems;
  std::vector<std::string> poisonedNames;
  std::string packageName;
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
  std::vector<GenericArgAST> typeGenericArgs;
  bool hasPrefixWidth = false;
  std::unique_ptr<ExprAST> prefixWidthExpr;
  SourceLoc prefixWidthLoc;
  bool isReg = false;
  bool isVariable = false;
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
  std::vector<GenericArgAST> moduleGenericArgs;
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
  std::shared_ptr<ExprAST> arrayCountExpr;
  SourceLoc arrayCountLoc;
  std::vector<std::string> paramNames;
  std::vector<SourceLoc> paramLocs;
  std::string returnName;
  SourceLoc returnLoc;
};

struct MemDeclAST {
  std::string name;
  SourceLoc loc;
  std::string elemTypeName;
  SourceLoc elemTypeLoc;
  std::vector<GenericArgAST> elemTypeGenericArgs;
  bool hasPrefixWidth = false;
  std::unique_ptr<ExprAST> prefixWidthExpr;
  SourceLoc prefixWidthLoc;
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
    Const,
    ConstFunc,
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
  std::unique_ptr<ConstDeclAST> constDecl;
  std::unique_ptr<ConstFuncDefAST> constFunc;
};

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
    ConstIf,
    ConstFor,
    Match,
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
  std::unique_ptr<ExprAST> funcPortIndexExpr;
  std::unique_ptr<StmtAST> forUpdateStmt;
  std::unique_ptr<ExprAST> incDecExpr;
  std::unique_ptr<ExprAST> callExpr;

  std::vector<std::unique_ptr<ExprAST>> lhsUnpackTargets;
  std::vector<GuardedBranchAST> branches;
  std::vector<std::unique_ptr<StmtAST>> stmts;
  std::vector<std::unique_ptr<StmtAST>> elseStmts;
  std::vector<ForInitItemAST> forInits;
  std::vector<std::unique_ptr<ExprAST>> simArgs;
  std::vector<AttributeAST> attrs;
  std::vector<std::unique_ptr<ExprAST>> matchTargets;
  std::vector<MatchStmtArmAST> matchArms;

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
  bool constForInclusive = false;
  bool constIfHasElse = false;
};

struct ConstIfDeclareAST;

struct DeclareBodyItemAST {
  enum class Kind { Port, ControlPort, Param, Const, ConstFunc, ConstIf };
  Kind kind = Kind::Port;
  PortDeclAST port;
  std::vector<ControlPortDeclAST> controlPorts;
  std::vector<ParamDeclAST> params;
  ConstDeclAST constDecl;
  std::unique_ptr<ConstFuncDefAST> constFunc;
  std::unique_ptr<ConstIfDeclareAST> constIf;
};

struct ConstIfDeclareAST {
  SourceLoc loc;
  std::unique_ptr<ExprAST> cond;
  std::vector<DeclareBodyItemAST> thenItems;
  std::vector<DeclareBodyItemAST> elseItems;
};

struct DeclareAST {
  std::string name;
  SourceLoc loc;
  SourceLoc endLoc;
  bool isPub = false;
  std::vector<AttributeAST> attrs;
  std::vector<GenericParamAST> genericParams;
  std::vector<PortDeclAST> ports;
  std::vector<ControlPortDeclAST> controlPorts;
  std::vector<ParamDeclAST> params;
  std::vector<DeclareBodyItemAST> bodyItems;
  std::vector<std::string> poisonedNames;
  std::string packageName;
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
  bool isPub = false;
  std::vector<AttributeAST> attrs;
  std::vector<GenericParamAST> genericParams;
  std::string protoName;
  SourceLoc protoLoc;
  std::vector<GenericArgAST> protoArgs;
  std::vector<DeclItemAST> decls;
  std::vector<std::unique_ptr<StmtAST>> stmts;
  std::vector<std::string> poisonedNames;
  std::string packageName;
  bool hasParseError = false;
  bool hasCloseBrace = false;
  LanguageEdition edition = LanguageEdition::V1_0;
};

struct SourceUnitAST {
  LanguageEdition edition = LanguageEdition::V1_0;
  std::vector<ImportDeclAST> imports;
  std::vector<EnumDefAST> enums;
  std::vector<ConstDeclAST> topConsts;
  std::vector<ConstFuncDefAST> constFuncs;
  std::vector<StructDefAST> structs;
  std::vector<ParamDeclAST> topParams;
  std::vector<DeclareAST> declares;
  std::vector<ModuleAST> modules;
  enum class TopItemKind {
    Import,
    Enum,
    Const,
    ConstFunc,
    Struct,
    Param,
    Declare,
    Module,
  };
  std::vector<std::pair<TopItemKind, size_t>> order;
  std::vector<std::string> poisonedStructs;
  std::vector<std::string> poisonedDeclares;
  std::vector<std::string> includedFiles;
};

} // namespace nsx::fe

#endif // NSX_FRONTEND_AST_H
