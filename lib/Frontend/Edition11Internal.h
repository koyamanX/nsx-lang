// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_EDITION11INTERNAL_H
#define NSX_FRONTEND_EDITION11INTERNAL_H

#include "FrontendSupport.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::ed11_detail {

template <typename T> struct OptVal11 {
  bool has = false;
  T val{};
  OptVal11() = default;
  OptVal11(T v) : has(true), val(std::move(v)) {} // NOLINT(*-explicit-conversions)
  explicit operator bool() const { return has; }
  const T *operator->() const { return &val; }
  T *operator->() { return &val; }
  const T &operator*() const { return val; }
  T &operator*() { return val; }
};

inline uint64_t hexCharToU64(char c) {
  if (c >= '0' && c <= '9')
    return static_cast<uint64_t>(c - '0');
  if (c >= 'a' && c <= 'f')
    return static_cast<uint64_t>(c - 'a') + 10ULL;
  if (c >= 'A' && c <= 'F')
    return static_cast<uint64_t>(c - 'A') + 10ULL;
  return 0ULL;
}

inline unsigned bitsPerRadixDigit11(int radix) {
  if (radix == 2)
    return 1U;
  if (radix == 8)
    return 3U;
  return 4U;
}

inline FeAPInt parseHexToFeAPInt(unsigned width, const std::string &hexStr) {
  FeAPInt out(width, 0);
  for (char c : hexStr)
    out = (out << 4U) | FeAPInt(width, hexCharToU64(c));
  return out;
}

inline std::unique_ptr<StmtAST>
makeSimpleAssignStmt11(std::unique_ptr<ExprAST> lhs, const std::string &lhsName,
                       std::unique_ptr<ExprAST> rhs, bool isSync,
                       const SourceLoc &loc) {
  auto asn = std::make_unique<StmtAST>();
  asn->kind = StmtAST::Kind::Assign;
  asn->loc = loc;
  asn->lhsName = lhsName;
  asn->lhsLoc = loc;
  asn->lhsExpr = std::move(lhs);
  asn->opLoc = loc;
  asn->isSync = isSync;
  asn->rhs = std::move(rhs);
  return asn;
}

inline SignalDeclAST
copySignalDeclMeta11(const SignalDeclAST &s,
                     std::unique_ptr<ExprAST> newWidthExpr = nullptr,
                     std::unique_ptr<ExprAST> newArrayCountExpr = nullptr) {
  SignalDeclAST ns;
  ns.name = s.name;
  ns.loc = s.loc;
  ns.width = s.width;
  ns.hasExplicitWidth = s.hasExplicitWidth;
  ns.widthLoc = s.widthLoc;
  ns.widthExpr = std::move(newWidthExpr);
  ns.arrayCountExpr = std::move(newArrayCountExpr);
  ns.arrayCountLoc = s.arrayCountLoc;
  return ns;
}

inline DeclareAST copyDeclareHeader11(const DeclareAST &d,
                                      const std::string &newName) {
  DeclareAST out;
  out.name = newName;
  out.loc = d.loc;
  out.endLoc = d.endLoc;
  out.isPub = d.isPub;
  out.attrs = d.attrs;
  out.poisonedNames = d.poisonedNames;
  out.isInterface = d.isInterface;
  out.isSimulation = d.isSimulation;
  out.hasParseError = d.hasParseError;
  out.failedOpenBrace = d.failedOpenBrace;
  out.hasCloseBrace = d.hasCloseBrace;
  return out;
}

inline std::unique_ptr<StmtAST> makeStmtShell11(const StmtAST &st) {
  auto ns = std::make_unique<StmtAST>();
  ns->kind = st.kind;
  ns->loc = st.loc;
  ns->lhsName = st.lhsName;
  ns->lhsLoc = st.lhsLoc;
  ns->opLoc = st.opLoc;
  ns->funcInstName = st.funcInstName;
  ns->funcInstLoc = st.funcInstLoc;
  ns->funcName = st.funcName;
  ns->funcNameLoc = st.funcNameLoc;
  ns->attrs = st.attrs;
  ns->lhsHasBitSelect = st.lhsHasBitSelect;
  ns->lhsHasSingleIndex = st.lhsHasSingleIndex;
  ns->isLhsUnpack = st.isLhsUnpack;
  ns->isSync = st.isSync;
  ns->forHasSemicolons = st.forHasSemicolons;
  ns->simHasArgsParen = st.simHasArgsParen;
  ns->constForInclusive = st.constForInclusive;
  ns->constIfHasElse = st.constIfHasElse;
  return ns;
}

inline std::unique_ptr<ExprAST> makeExprShell11(const ExprAST &e) {
  auto ne = std::make_unique<ExprAST>();
  ne->kind = e.kind;
  ne->loc = e.loc;
  ne->parenthesized = e.parenthesized;
  ne->name = e.name;
  ne->memberName = e.memberName;
  ne->idx1 = e.idx1;
  ne->idx2 = e.idx2;
  ne->idx1Loc = e.idx1Loc;
  ne->idx2Loc = e.idx2Loc;
  ne->uintText = e.uintText;
  ne->realVal = e.realVal;
  ne->namedRadix = e.namedRadix;
  ne->bitWidth = e.bitWidth;
  ne->hexVal = e.hexVal;
  ne->zMaskHex = e.zMaskHex;
  ne->hasZ = e.hasZ;
  ne->qMaskHex = e.qMaskHex;
  ne->hasWildcardQ = e.hasWildcardQ;
  ne->castWidth = e.castWidth;
  ne->isSignedCast = e.isSignedCast;
  ne->isBracketWidthCast = e.isBracketWidthCast;
  ne->unaryOp = e.unaryOp;
  ne->binaryOp = e.binaryOp;
  ne->incDecOp = e.incDecOp;
  ne->attrs = e.attrs;
  return ne;
}

std::string mangleNsl11Ident(const std::string &base, const std::string &suffix,
                             std::unordered_set<std::string> *used = nullptr);

struct SigType11 {
  enum class Kind { Unknown, UnsizedInt, Bits, Enum, Struct };
  Kind kind = Kind::Unknown;
  unsigned width = 0;
  std::string typeName;
};

struct ConstValue11 {
  bool isSized = false;
  bool isReal = false;
  bool isLoopVar = false;
  bool isInheritedFromDeclare = false;
  unsigned width = 0;
  FeAPInt intVal = FeAPInt(256, 0);
  double realVal = 0.0;
  std::string enumType;
  std::string structType;
  SourceLoc declLoc;
};

struct EnumInfo11 {
  enum class Encoding { Binary, OneHot, Gray };
  std::string name;
  SourceLoc loc;
  unsigned width = 1;
  Encoding encoding = Encoding::Binary;
  std::vector<std::pair<std::string, FeAPInt>> variants;
  std::unordered_map<std::string, FeAPInt> variantMap;
};

struct StructLeafInfo11 {
  std::string flatName;
  unsigned width = 1;
  unsigned msb = 0;
  unsigned lsb = 0;
};

struct StructFieldInfo11 {
  std::string name;
  SigType11 elemType;
  unsigned arrayCount = 0; // 0 = scalar, >= 1 = member array
  unsigned width = 1;      // total bitwidth of this field (elemType.width * max(1, arrayCount))
  unsigned msb = 0;
  unsigned lsb = 0;
  std::string enumType;
  size_t leafOffset = 0;
  size_t leafCount = 1;
};

struct StructInfo11 {
  std::string name;
  unsigned totalWidth = 0;
  std::vector<StructFieldInfo11> fields;
  std::vector<StructLeafInfo11> leaves;
};

struct ArrayInfo11 {
  enum class Kind {
    IoPort,
    InternalWire,
    InternalReg,
    StructVarWire,
    StructVarReg,
  };
  Kind kind = Kind::InternalWire;
  SigType11 elemType;
  unsigned count = 1;
  std::vector<std::string> elemNames;
};

struct CtrlArrayInfo11 {
  unsigned count = 1;
  std::vector<std::string> elemNames;
  std::vector<std::string> baseParamNames;
  std::string baseReturnName;
};

struct MemInfo11 {
  SigType11 wordType;
  unsigned depth = 1;
};

struct ConstFuncInfo11 {
  const ConstFuncDefAST *ast = nullptr;
  std::vector<std::pair<std::string, SigType11>> params;
  SigType11 returnType;
  std::unordered_map<std::string, ConstValue11> capturedConsts;
  bool isInheritedFromDeclare = false;
  bool isValid = false;
};

struct DeclareInfo11 {
  std::string name;
  std::unordered_map<std::string, ConstValue11> consts;
  std::unordered_map<std::string, SigType11> ports;
  std::unordered_set<std::string> scalarPorts;
  std::unordered_map<std::string, PortDeclAST::Dir> portDirs;
  std::unordered_map<std::string, ArrayInfo11> portArrays;
  std::unordered_map<std::string, CtrlArrayInfo11> ctrlArrays;
  std::unordered_set<std::string> scalarCtrlPorts;
  std::unordered_map<std::string, ControlPortDeclAST::Kind> ctrlKinds;
  std::unordered_map<std::string, std::vector<std::string>> ctrlParams;
  std::unordered_map<std::string, std::string> ctrlReturn;
  std::unordered_map<std::string, ConstFuncInfo11> constFuncs;
  std::unordered_set<std::string> usedDeclNames;
};

struct TernaryCube11 {
  unsigned width = 1;
  FeAPInt val = FeAPInt(1, 0);
  FeAPInt mask = FeAPInt(1, 0);
};

struct LoweredExprResult11 {
  std::unique_ptr<ExprAST> expr;
  SigType11 type;
};

struct ModuleLoweringEnv11 {
  std::string moduleName;
  std::unordered_map<std::string, ConstValue11> consts;
  std::unordered_set<std::string> localModuleConsts;
  std::unordered_map<std::string, SigType11> sigs;
  std::unordered_map<std::string, ArrayInfo11> arrays;
  std::unordered_map<std::string, CtrlArrayInfo11> ctrlArrays;
  std::unordered_map<std::string, MemInfo11> mems;
  std::unordered_map<std::string, ConstFuncInfo11> constFuncs;
  std::unordered_set<std::string> localModuleConstFuncs;
  std::unordered_map<std::string, LoweredExprResult11> inlineLocalBindings;
  std::unordered_map<std::string, std::string> childModules;
  std::unordered_map<std::string, std::vector<std::string>> ctrlParams;
  std::unordered_map<std::string, std::string> ctrlReturn;
  std::unordered_set<std::string> usedNames;
  std::vector<SignalDeclAST> helperWires;
  std::vector<std::unique_ptr<StmtAST>> pendingPreStmts;
  std::string currentFuncName;
  std::string currentFuncInst;
  bool allowHoistMatchStmts = true;
  bool inConstFuncInline = false;
  unsigned helperCounter = 0;
};

class Edition11Lowerer {
public:
  Edition11Lowerer(const CompileConfig &config, DiagnosticEngine &diag,
                   std::vector<std::string> &reqIds)
      : config_(config), diag_(diag), reqIds_(reqIds) {}

  SourceUnitAST lowerUnit(const SourceUnitAST &unit);

  void addReq(const char *id) { reqIds_.emplace_back(id); }
  DiagnosticEngine &diag() { return diag_; }
  const std::unordered_map<std::string, EnumInfo11> &enums() const {
    return enums_;
  }
  const std::unordered_map<std::string, StructInfo11> &structs() const {
    return structs_;
  }
  const std::unordered_map<std::string, DeclareInfo11> &declares() const {
    return declares_;
  }
  const std::unordered_map<std::string, ConstValue11> &topConsts() const {
    return topConsts_;
  }

  void processTopEnum(const EnumDefAST &ed);
  void processTopConst(const ConstDeclAST &cd);
  void processTopConstFunc(const ConstFuncDefAST &fn);
  void processTopParam(const ParamDeclAST &pd);
  void processTopStruct(const StructDefAST &sd, SourceUnitAST &outUnit);
  void processTopDeclare(const DeclareAST &d, SourceUnitAST &outUnit);

  OptVal11<ConstValue11> evalConstExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv = nullptr);
  OptVal11<FeAPInt> evalConstInt(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv = nullptr);
  bool evalConstIntVal(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      FeAPInt &out, const ModuleLoweringEnv11 *modEnv = nullptr);

  std::string allocateHelperWire(ModuleLoweringEnv11 &env,
                                 const std::string &stem, unsigned width,
                                 const SourceLoc &loc);
  std::string bindExprToHelperWire(ModuleLoweringEnv11 &env,
                                   std::unique_ptr<ExprAST> expr,
                                   unsigned width, const SourceLoc &loc,
                                   const char *stem = "nsx11_tmp");
  static std::unique_ptr<ExprAST> makeBitsLitExpr(unsigned width,
                                                  const FeAPInt &val,
                                                  const SourceLoc &loc);
  static std::unique_ptr<ExprAST> makeUIntLitExpr(uint64_t val,
                                                  const SourceLoc &loc);
  static std::unique_ptr<ExprAST> makeSignedIntExpr(const FeAPInt &val,
                                                    const SourceLoc &loc);
  static std::unique_ptr<ExprAST> makeIdentExpr(const std::string &name,
                                                const SourceLoc &loc);
  static std::unique_ptr<ExprAST> makeSliceOrBitExpr(
      std::unique_ptr<ExprAST> base, unsigned msb, unsigned lsb,
      const SourceLoc &loc);
  static std::unique_ptr<ExprAST> cloneExprBasic(const ExprAST *e);
  static GenericArgAST cloneGenericArgBasic(const GenericArgAST &src);
  static std::vector<GenericArgAST>
  cloneGenericArgsBasic(const std::vector<GenericArgAST> &src);
  static std::unique_ptr<PatternAST> clonePatternBasic(const PatternAST *p);

  LoweredExprResult11 lowerExpr(const ExprAST *e, ModuleLoweringEnv11 &env);
  void lowerStmtInto(const StmtAST *st, ModuleLoweringEnv11 &env,
                     std::vector<std::unique_ptr<StmtAST>> &out);
  std::unique_ptr<StmtAST> lowerSingleBranchStmt(const StmtAST *st,
                                                 ModuleLoweringEnv11 &env);
  bool checkTypeCompatibility(const SigType11 &expected,
                              const SigType11 &actual, const SourceLoc &loc,
                              const std::string &contextMsg);
  bool resolveTypeSpec11(
      const TypeSpec11AST &ts,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      SigType11 &outType, const ModuleLoweringEnv11 *modEnv = nullptr);
  bool resolveNamedValueType11(const std::string &typeName,
                               const SourceLoc &loc, SigType11 &outType,
                               const char *reqTag);
  bool validateNoInvalidAttrs(const std::vector<AttributeAST> &attrs,
                              const char *targetKind);

  // Match lowering (Edition11Match.cpp)
  LoweredExprResult11 lowerMatchExpr(const ExprAST *e,
                                     ModuleLoweringEnv11 &env);
  void lowerMatchStmt(const StmtAST *st, ModuleLoweringEnv11 &env,
                      std::vector<std::unique_ptr<StmtAST>> &out);

  // Structs, arrays, dynamic indexing, type queries (Edition11ArraysAndStructs.cpp)
  OptVal11<ConstValue11> evalConstStructLit(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  OptVal11<ConstValue11> evalConstTypeQuery(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  LoweredExprResult11 lowerTypeQueryExpr11(const ExprAST *e,
                                           ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerStructLitExpr11(const ExprAST *e,
                                           ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerOneFieldShorthandStructLit11(
      const std::string &structName, const ExprAST *fieldIdent,
      const SourceLoc &loc, ModuleLoweringEnv11 &env);
  bool tryLowerComplexAccessExpr11(const ExprAST *e, ModuleLoweringEnv11 &env,
                                   LoweredExprResult11 &out);
  bool tryLowerComplexAssignStmt11(
      const StmtAST *st, ModuleLoweringEnv11 &env,
      std::vector<std::unique_ptr<StmtAST>> &out);
  void appendFlattenedStructMember11(
      const StructMemberAST &m,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      std::unordered_set<std::string> &usedLeafNames, StructDefAST &outSd,
      StructInfo11 &sInfo);
  void finalizeStructLayout11(StructInfo11 &sInfo);
  void expandControlPortDecl11(
      const ControlPortDeclAST &cp,
      const std::unordered_map<std::string, ConstValue11> &cEnv,
      DeclareAST &outDecl, DeclareInfo11 &dInfo);
  void expandSelfControlPortDecl11(
      const ControlPortDeclAST &cp, ModuleLoweringEnv11 &env,
      std::vector<ControlPortDeclAST> &outFuncSelfs);
  bool resolveFuncBodyTarget11(const StmtAST *st, ModuleLoweringEnv11 &env,
                               std::string &resolvedFuncNameOut);
  bool tryExpandTypedArrayVarDecl11(
      const StructVarDeclAST &svd, const SigType11 &elemType,
      const SourceLoc &loc, ModuleLoweringEnv11 &env,
      std::vector<std::unique_ptr<StmtAST>> &out);

  // Pure const func registration, constant eval, and SSA inliner (Edition11ConstFunc.cpp)
  bool registerConstFuncDef11(
      const ConstFuncDefAST &fn,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      std::unordered_map<std::string, ConstFuncInfo11> &destMap,
      bool isInherited = false);
  const ConstFuncInfo11 *lookupConstFunc11(
      const std::string &name, const ModuleLoweringEnv11 *modEnv) const;
  OptVal11<ConstValue11> tryEvalConstFuncCall11(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  bool tryInlineConstFuncCall11(const ExprAST *e, ModuleLoweringEnv11 &env,
                                LoweredExprResult11 &out);

  bool evalConstDecl(
      const ConstDeclAST &cd,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      ConstValue11 &valOut, const ModuleLoweringEnv11 *modEnv = nullptr);

private:
  const CompileConfig &config_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;

  std::unordered_map<std::string, ConstValue11> topConsts_;
  std::unordered_map<std::string, ConstFuncInfo11> topConstFuncs_;
  std::unordered_map<std::string, EnumInfo11> enums_;
  std::unordered_map<std::string, StructInfo11> structs_;
  std::unordered_map<std::string, DeclareInfo11> declares_;
  std::vector<std::string> activeConstFuncStack_;

  void processTopModule(const ModuleAST &m, SourceUnitAST &outUnit);

  struct PortPrefixType11 {
    SigType11 type;
    bool resolved = false;
  };

  void expandStructItems(
      const std::vector<StructBodyItemAST> &items,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      std::unordered_set<std::string> &usedLeafNames, StructDefAST &outSd,
      StructInfo11 &sInfo);
  void expandDeclareParamItems11(
      const std::vector<ParamDeclAST> &params,
      std::unordered_map<std::string, ConstValue11> &cEnv, DeclareAST &outDecl);
  void expandDeclareConstItem11(
      const ConstDeclAST &cd, const std::string &declName,
      std::unordered_map<std::string, ConstValue11> &cEnv,
      DeclareInfo11 &dInfo);
  void expandDeclareItems(const std::vector<DeclareBodyItemAST> &items,
                          std::unordered_map<std::string, ConstValue11> &cEnv,
                          DeclareAST &outDecl, DeclareInfo11 &dInfo);
  PortPrefixType11 resolvePortTypePrefix11(
      const PortDeclAST &p,
      const std::unordered_map<std::string, ConstValue11> &cEnv);
  void appendLoweredPortSignal11(
      const PortDeclAST &p, const SignalDeclAST &sig,
      const PortPrefixType11 &pfx,
      const std::unordered_map<std::string, ConstValue11> &cEnv,
      DeclareInfo11 &dInfo, std::vector<SignalDeclAST> &outSigs);
  PortDeclAST lowerPortDecl(
      const PortDeclAST &p,
      const std::unordered_map<std::string, ConstValue11> &cEnv,
      DeclareInfo11 &dInfo);

  void collectUsedNamesInStmt(const StmtAST *st,
                              std::unordered_set<std::string> &names);
  void initModuleLoweringEnv11(const ModuleAST &m, const SourceUnitAST &outUnit,
                               ModuleLoweringEnv11 &env);
  void lowerModuleConstDecl11(const ConstDeclAST &cd, ModuleLoweringEnv11 &env);
  void lowerModuleConstFuncDecl11(const ConstFuncDefAST &fn,
                                  ModuleLoweringEnv11 &env);
  void lowerUntypedWireList11(const std::vector<SignalDeclAST> &wires,
                              bool isVariable, ModuleLoweringEnv11 &env,
                              std::vector<SignalDeclAST> &outWires);
  void lowerRegDeclList11(const std::vector<RegDeclAST> &regs,
                          ModuleLoweringEnv11 &env,
                          std::vector<RegDeclAST> &outRegs);
  void lowerMemDeclList11(const std::vector<MemDeclAST> &mems,
                          ModuleLoweringEnv11 &env,
                          std::vector<MemDeclAST> &outMems);
  void lowerDeclItemInto(const DeclItemAST &di, const SourceLoc &loc,
                         ModuleLoweringEnv11 &env,
                         std::vector<std::unique_ptr<StmtAST>> &out);
  SignalDeclAST lowerOneSignalDecl(const SignalDeclAST &s,
                                   ModuleLoweringEnv11 &env);
  void lowerSubmodDeclItem(const SubmodDeclAST &src, SubmodDeclAST &dest,
                           ModuleLoweringEnv11 &env);
  void lowerTypedRegVarsInto11(const StructVarDeclAST &svd,
                               const SigType11 &targetType,
                               ModuleLoweringEnv11 &env, DeclItemAST &outDecl);
  void lowerTypedWireOrVarInto11(
      const StructVarDeclAST &svd, const SigType11 &targetType,
      ModuleLoweringEnv11 &env, DeclItemAST &outDecl,
      std::vector<std::unique_ptr<StmtAST>> &varInitAssigns);
  void lowerTypedVarDeclInto(const StructVarDeclAST &svd, const SourceLoc &loc,
                             ModuleLoweringEnv11 &env,
                             std::vector<std::unique_ptr<StmtAST>> &out);
  void forwardStructVarDeclInto(const StructVarDeclAST &svd,
                                const SourceLoc &loc, unsigned resolvedW,
                                ModuleLoweringEnv11 &env,
                                std::vector<std::unique_ptr<StmtAST>> &out);
  LoweredExprResult11 lowerNamedBitsLitExpr11(const ExprAST *e,
                                              ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerNamedBitsOrIdentExpr11(const ExprAST *e,
                                                  ModuleLoweringEnv11 &env);
  bool tryLowerNamedTypeCastExpr11(const ExprAST *e, ModuleLoweringEnv11 &env,
                                   LoweredExprResult11 &out);
  LoweredExprResult11 lowerWidthCastExpr11(const ExprAST *e,
                                           ModuleLoweringEnv11 &env);
  bool resolveCallTargetDecl11(const ExprAST *callee, ModuleLoweringEnv11 &env,
                               const DeclareInfo11 *&targetDecl,
                               std::string &fnName,
                               std::unique_ptr<ExprAST> &loweredCalleeOut);
  LoweredExprResult11 lowerCallExpr11(const ExprAST *e,
                                      ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerSelectOrSliceExpr11(const ExprAST *e,
                                               ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerIncDecExpr11(const ExprAST *e,
                                        ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerConcatOrReplicateExpr11(const ExprAST *e,
                                                   ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerUnaryOrBinaryExpr11(const ExprAST *e,
                                               ModuleLoweringEnv11 &env);
  LoweredExprResult11 lowerSelectOrOperatorExpr11(const ExprAST *e,
                                                  ModuleLoweringEnv11 &env);
  void lowerIfOrSelectionStmtInto(const StmtAST *st, ModuleLoweringEnv11 &env,
                                  std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerControlOrLoopStmtInto(const StmtAST *st, ModuleLoweringEnv11 &env,
                                  std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerActionWithPreStmtsInto(const StmtAST *st, ModuleLoweringEnv11 &env,
                                   std::vector<std::unique_ptr<StmtAST>> &out);
  OptVal11<ConstValue11> evalConstWidthCast(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  OptVal11<ConstValue11> evalConstUnaryExpr11(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  OptVal11<ConstValue11> evalConstBinaryExpr11(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  OptVal11<ConstValue11> evalConstCompoundExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  OptVal11<ConstValue11> evalConstCallExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue11> &constEnv,
      const ModuleLoweringEnv11 *modEnv);
  bool populateEnumVariants(const EnumDefAST &ed, EnumInfo11 &info);
  void lowerConstIfStmt(const StmtAST *st, ModuleLoweringEnv11 &env,
                        std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerConstForStmt(const StmtAST *st, ModuleLoweringEnv11 &env,
                         std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerAssignStmt(const StmtAST *st, ModuleLoweringEnv11 &env,
                       std::vector<std::unique_ptr<StmtAST>> &out);
  SigType11 lookupMemberBaseType11(const std::string &baseName,
                                   const std::string &fieldName,
                                   const ModuleLoweringEnv11 &env);
  SigType11 lookupLhsType(const ExprAST *lhs, const ModuleLoweringEnv11 &env);
};

SourceUnitAST monomorphizeEdition11Unit(const SourceUnitAST &unit,
                                        const CompileConfig &config,
                                        DiagnosticEngine &diag,
                                        std::vector<std::string> &reqIds);

bool needsEdition11PackageResolution(const SourceUnitAST &unit);

SourceUnitAST resolveEdition11Packages(const SourceUnitAST &unit,
                                       const CompileConfig &config,
                                       DiagnosticEngine &diag,
                                       std::vector<std::string> &reqIds);

} // namespace nsx::fe::ed11_detail

#endif // NSX_FRONTEND_EDITION11INTERNAL_H
