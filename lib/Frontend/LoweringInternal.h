// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_LOWERINGINTERNAL_H
#define NSX_FRONTEND_LOWERINGINTERNAL_H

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

namespace nsx::fe::lowering_detail {

template <typename T> struct OptVal {
  bool has = false;
  T val{};
  OptVal() = default;
  // cppcheck-suppress noExplicitConstructor
  OptVal(T v) : has(true), val(std::move(v)) {} // NOLINT(*-explicit-conversions)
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

inline unsigned bitsPerRadixDigit(int radix) {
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
makeSimpleAssignStmt(std::unique_ptr<ExprAST> lhs, const std::string &lhsName,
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
copySignalDeclMeta(const SignalDeclAST &s,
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

inline DeclareAST copyDeclareHeader(const DeclareAST &d,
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

inline std::unique_ptr<StmtAST> makeStmtShell(const StmtAST &st) {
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

inline std::unique_ptr<ExprAST> makeExprShell(const ExprAST &e) {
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

std::string mangleNslIdent(const std::string &base, const std::string &suffix,
                             std::unordered_set<std::string> *used = nullptr);

struct SigType {
  enum class Kind { Unknown, UnsizedInt, Bits, Enum, Struct };
  Kind kind = Kind::Unknown;
  unsigned width = 0;
  std::string typeName;
};

struct ConstValue {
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

struct EnumInfo {
  enum class Encoding { Binary, OneHot, Gray };
  std::string name;
  SourceLoc loc;
  unsigned width = 1;
  Encoding encoding = Encoding::Binary;
  std::vector<std::pair<std::string, FeAPInt>> variants;
  std::unordered_map<std::string, FeAPInt> variantMap;
};

struct StructLeafInfo {
  std::string flatName;
  unsigned width = 1;
  unsigned msb = 0;
  unsigned lsb = 0;
};

struct StructFieldInfo {
  std::string name;
  SigType elemType;
  unsigned arrayCount = 0; // 0 = scalar, >= 1 = member array
  unsigned width = 1;      // total bitwidth of this field (elemType.width * max(1, arrayCount))
  unsigned msb = 0;
  unsigned lsb = 0;
  std::string enumType;
  size_t leafOffset = 0;
  size_t leafCount = 1;
};

struct StructInfo {
  std::string name;
  unsigned totalWidth = 0;
  std::vector<StructFieldInfo> fields;
  std::vector<StructLeafInfo> leaves;
};

struct ArrayInfo {
  enum class Kind {
    IoPort,
    InternalWire,
    InternalReg,
    StructVarWire,
    StructVarReg,
  };
  Kind kind = Kind::InternalWire;
  SigType elemType;
  unsigned count = 1;
  std::vector<std::string> elemNames;
};

struct CtrlArrayInfo {
  unsigned count = 1;
  std::vector<std::string> elemNames;
  std::vector<std::string> baseParamNames;
  std::string baseReturnName;
};

struct MemInfo {
  SigType wordType;
  unsigned depth = 1;
};

struct ConstFuncInfo {
  const ConstFuncDefAST *ast = nullptr;
  std::vector<std::pair<std::string, SigType>> params;
  SigType returnType;
  std::unordered_map<std::string, ConstValue> capturedConsts;
  bool isInheritedFromDeclare = false;
  bool isValid = false;
};

struct DeclareInfo {
  std::string name;
  std::unordered_map<std::string, ConstValue> consts;
  std::unordered_map<std::string, SigType> ports;
  std::unordered_set<std::string> scalarPorts;
  std::unordered_map<std::string, PortDeclAST::Dir> portDirs;
  std::unordered_map<std::string, ArrayInfo> portArrays;
  std::unordered_map<std::string, CtrlArrayInfo> ctrlArrays;
  std::unordered_set<std::string> scalarCtrlPorts;
  std::unordered_map<std::string, ControlPortDeclAST::Kind> ctrlKinds;
  std::unordered_map<std::string, std::vector<std::string>> ctrlParams;
  std::unordered_map<std::string, std::string> ctrlReturn;
  std::unordered_map<std::string, ConstFuncInfo> constFuncs;
  std::unordered_set<std::string> usedDeclNames;
};

struct TernaryCube {
  unsigned width = 1;
  FeAPInt val = FeAPInt(1, 0);
  FeAPInt mask = FeAPInt(1, 0);
};

struct LoweredExprResult {
  std::unique_ptr<ExprAST> expr;
  SigType type;
};

struct ModuleLoweringEnv {
  std::string moduleName;
  std::unordered_map<std::string, ConstValue> consts;
  std::unordered_set<std::string> localModuleConsts;
  std::unordered_map<std::string, SigType> sigs;
  std::unordered_map<std::string, ArrayInfo> arrays;
  std::unordered_map<std::string, CtrlArrayInfo> ctrlArrays;
  std::unordered_map<std::string, MemInfo> mems;
  std::unordered_map<std::string, ConstFuncInfo> constFuncs;
  std::unordered_set<std::string> localModuleConstFuncs;
  std::unordered_map<std::string, LoweredExprResult> inlineLocalBindings;
  std::unordered_map<std::string, std::string> childModules;
  std::unordered_map<std::string, std::vector<std::string>> ctrlParams;
  std::unordered_map<std::string, std::string> ctrlReturn;
  std::unordered_set<std::string> usedNames;
  std::unordered_set<std::string> flatStructVars;
  std::vector<SignalDeclAST> helperWires;
  std::vector<std::unique_ptr<StmtAST>> pendingPreStmts;
  std::string currentFuncName;
  std::string currentFuncInst;
  bool allowHoistMatchStmts = true;
  bool inConstFuncInline = false;
  unsigned helperCounter = 0;
};

class FrontendLowerer {
public:
  FrontendLowerer(const CompileConfig &config, DiagnosticEngine &diag,
                   std::vector<std::string> &reqIds)
      : config_(config), diag_(diag), reqIds_(reqIds) {}

  SourceUnitAST lowerUnit(const SourceUnitAST &unit);

  void addReq(const char *id) { reqIds_.emplace_back(id); }
  DiagnosticEngine &diag() { return diag_; }
  const std::unordered_map<std::string, EnumInfo> &enums() const {
    return enums_;
  }
  const std::unordered_map<std::string, StructInfo> &structs() const {
    return structs_;
  }
  const std::unordered_map<std::string, DeclareInfo> &declares() const {
    return declares_;
  }
  const std::unordered_map<std::string, ConstValue> &topConsts() const {
    return topConsts_;
  }

  void processTopEnum(const EnumDefAST &ed);
  void processTopConst(const ConstDeclAST &cd);
  void processTopConstFunc(const ConstFuncDefAST &fn);
  void processTopParam(const ParamDeclAST &pd);
  void processTopStruct(const StructDefAST &sd, SourceUnitAST &outUnit);
  void processTopDeclare(const DeclareAST &d, SourceUnitAST &outUnit);

  OptVal<ConstValue> evalConstConcatExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv = nullptr);
  OptVal<ConstValue> evalConstReplicateExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv = nullptr);
  OptVal<ConstValue> evalConstExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv = nullptr);
  OptVal<FeAPInt> evalConstInt(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv = nullptr);
  bool evalConstIntVal(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      FeAPInt &out, const ModuleLoweringEnv *modEnv = nullptr);

  std::string allocateHelperWire(ModuleLoweringEnv &env,
                                 const std::string &stem, unsigned width,
                                 const SourceLoc &loc);
  std::string bindExprToHelperWire(ModuleLoweringEnv &env,
                                   std::unique_ptr<ExprAST> expr,
                                   unsigned width, const SourceLoc &loc,
                                   const char *stem = "nsx_tmp");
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

  LoweredExprResult lowerExpr(const ExprAST *e, ModuleLoweringEnv &env);
  void lowerStmtInto(const StmtAST *st, ModuleLoweringEnv &env,
                     std::vector<std::unique_ptr<StmtAST>> &out);
  std::unique_ptr<StmtAST> lowerSingleBranchStmt(const StmtAST *st,
                                                 ModuleLoweringEnv &env);
  bool checkTypeCompatibility(const SigType &expected,
                              const SigType &actual, const SourceLoc &loc,
                              const std::string &contextMsg);
  bool resolveTypeSpec(
      const TypeSpecAST &ts,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      SigType &outType, const ModuleLoweringEnv *modEnv = nullptr);
  bool resolveNamedValueType(const std::string &typeName,
                               const SourceLoc &loc, SigType &outType,
                               const char *reqTag);
  bool validateNoInvalidAttrs(const std::vector<AttributeAST> &attrs,
                              const char *targetKind);
  const ExprAST *
  resolveTypedVarInitExpr(const StructVarItemAST &v, const SigType &targetType,
                          std::unique_ptr<ExprAST> &scratchOut);

  // Match lowering (MatchLowering.cpp)
  LoweredExprResult lowerMatchExpr(const ExprAST *e,
                                     ModuleLoweringEnv &env);
  void lowerMatchStmt(const StmtAST *st, ModuleLoweringEnv &env,
                      std::vector<std::unique_ptr<StmtAST>> &out);

  // Structs, arrays, dynamic indexing, type queries (ArraysAndStructs.cpp)
  OptVal<ConstValue> evalConstStructLit(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  OptVal<ConstValue> evalConstTypeQuery(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  LoweredExprResult lowerTypeQueryExpr(const ExprAST *e,
                                           ModuleLoweringEnv &env);
  LoweredExprResult lowerStructLitExpr(const ExprAST *e,
                                           ModuleLoweringEnv &env);
  LoweredExprResult lowerOneFieldShorthandStructLit(
      const std::string &structName, const ExprAST *fieldIdent,
      const SourceLoc &loc, ModuleLoweringEnv &env);
  bool tryLowerComplexAccessExpr(const ExprAST *e, ModuleLoweringEnv &env,
                                   LoweredExprResult &out);
  bool tryLowerComplexAssignStmt(
      const StmtAST *st, ModuleLoweringEnv &env,
      std::vector<std::unique_ptr<StmtAST>> &out);
  void appendFlattenedStructMember(
      const StructMemberAST &m,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      std::unordered_set<std::string> &usedLeafNames, StructDefAST &outSd,
      StructInfo &sInfo);
  static void finalizeStructLayout(StructInfo &sInfo);
  void expandControlPortDecl(
      const ControlPortDeclAST &cp,
      const std::unordered_map<std::string, ConstValue> &cEnv,
      DeclareAST &outDecl, DeclareInfo &dInfo);
  void expandSelfControlPortDecl(
      const ControlPortDeclAST &cp, ModuleLoweringEnv &env,
      std::vector<ControlPortDeclAST> &outFuncSelfs);
  bool resolveFuncBodyTarget(const StmtAST *st, ModuleLoweringEnv &env,
                               std::string &resolvedFuncNameOut);
  bool tryExpandTypedArrayVarDecl(
      const StructVarDeclAST &svd, const SigType &elemType,
      const SourceLoc &loc, ModuleLoweringEnv &env,
      std::vector<std::unique_ptr<StmtAST>> &out);

  // Pure const func registration, constant eval, and SSA inliner (ConstFunc.cpp)
  bool registerConstFuncDef(
      const ConstFuncDefAST &fn,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      std::unordered_map<std::string, ConstFuncInfo> &destMap,
      bool isInherited = false);
  const ConstFuncInfo *lookupConstFunc(
      const std::string &name, const ModuleLoweringEnv *modEnv) const;
  OptVal<ConstValue> tryEvalConstFuncCall(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  bool tryInlineConstFuncCall(const ExprAST *e, ModuleLoweringEnv &env,
                                LoweredExprResult &out);

  bool evalConstDecl(
      const ConstDeclAST &cd,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      ConstValue &valOut, const ModuleLoweringEnv *modEnv = nullptr);

private:
  const CompileConfig &config_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;

  std::unordered_map<std::string, ConstValue> topConsts_;
  std::unordered_map<std::string, ConstFuncInfo> topConstFuncs_;
  std::unordered_map<std::string, EnumInfo> enums_;
  std::unordered_map<std::string, StructInfo> structs_;
  std::unordered_map<std::string, DeclareInfo> declares_;
  std::vector<std::string> activeConstFuncStack_;

  void processTopModule(const ModuleAST &m, SourceUnitAST &outUnit);

  struct PortPrefixType {
    SigType type;
    bool resolved = false;
  };

  void expandStructItems(
      const std::vector<StructBodyItemAST> &items,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      std::unordered_set<std::string> &usedLeafNames, StructDefAST &outSd,
      StructInfo &sInfo);
  void expandDeclareParamItems(
      const std::vector<ParamDeclAST> &params,
      std::unordered_map<std::string, ConstValue> &cEnv, DeclareAST &outDecl);
  void expandDeclareConstItem(
      const ConstDeclAST &cd, const std::string &declName,
      std::unordered_map<std::string, ConstValue> &cEnv,
      DeclareInfo &dInfo);
  void expandDeclareItems(const std::vector<DeclareBodyItemAST> &items,
                          std::unordered_map<std::string, ConstValue> &cEnv,
                          DeclareAST &outDecl, DeclareInfo &dInfo);
  PortPrefixType resolvePortTypePrefix(
      const PortDeclAST &p,
      const std::unordered_map<std::string, ConstValue> &cEnv);
  void appendLoweredPortSignal(
      const PortDeclAST &p, const SignalDeclAST &sig,
      const PortPrefixType &pfx,
      const std::unordered_map<std::string, ConstValue> &cEnv,
      DeclareInfo &dInfo, std::vector<SignalDeclAST> &outSigs);
  PortDeclAST lowerPortDecl(
      const PortDeclAST &p,
      const std::unordered_map<std::string, ConstValue> &cEnv,
      DeclareInfo &dInfo);

  static void collectUsedNamesInStmt(const StmtAST *st,
                                     std::unordered_set<std::string> &names);
  void initModuleLoweringEnv(const ModuleAST &m, const SourceUnitAST &outUnit,
                               ModuleLoweringEnv &env);
  void lowerModuleConstDecl(const ConstDeclAST &cd, ModuleLoweringEnv &env);
  void lowerModuleConstFuncDecl(const ConstFuncDefAST &fn,
                                  ModuleLoweringEnv &env);
  void lowerUntypedWireList(const std::vector<SignalDeclAST> &wires,
                              bool isVariable, ModuleLoweringEnv &env,
                              std::vector<SignalDeclAST> &outWires);
  void lowerRegDeclList(const std::vector<RegDeclAST> &regs,
                          ModuleLoweringEnv &env,
                          std::vector<RegDeclAST> &outRegs);
  void lowerMemDeclList(const std::vector<MemDeclAST> &mems,
                          ModuleLoweringEnv &env,
                          std::vector<MemDeclAST> &outMems);
  void lowerDeclItemInto(const DeclItemAST &di, const SourceLoc &loc,
                         ModuleLoweringEnv &env,
                         std::vector<std::unique_ptr<StmtAST>> &out);
  SignalDeclAST lowerOneSignalDecl(const SignalDeclAST &s,
                                   ModuleLoweringEnv &env);
  void lowerSubmodDeclItem(const SubmodDeclAST &src, SubmodDeclAST &dest,
                           ModuleLoweringEnv &env);
  void lowerTypedRegVarsInto(const StructVarDeclAST &svd,
                               const SigType &targetType,
                               ModuleLoweringEnv &env, DeclItemAST &outDecl);
  void lowerTypedWireOrVarInto(
      const StructVarDeclAST &svd, const SigType &targetType,
      ModuleLoweringEnv &env, DeclItemAST &outDecl,
      std::vector<std::unique_ptr<StmtAST>> &varInitAssigns);
  void lowerTypedVarDeclInto(const StructVarDeclAST &svd, const SourceLoc &loc,
                             ModuleLoweringEnv &env,
                             std::vector<std::unique_ptr<StmtAST>> &out);
  void forwardStructVarDeclInto(const StructVarDeclAST &svd,
                                const SourceLoc &loc, unsigned resolvedW,
                                ModuleLoweringEnv &env,
                                std::vector<std::unique_ptr<StmtAST>> &out);
  static LoweredExprResult
  lowerNamedBitsLitExpr(const ExprAST *e, const ModuleLoweringEnv &env);
  LoweredExprResult lowerNamedBitsOrIdentExpr(const ExprAST *e,
                                                  ModuleLoweringEnv &env);
  bool tryLowerNamedTypeCastExpr(const ExprAST *e, ModuleLoweringEnv &env,
                                   LoweredExprResult &out);
  LoweredExprResult lowerWidthCastExpr(const ExprAST *e,
                                           ModuleLoweringEnv &env);
  bool resolveCallTargetDecl(const ExprAST *callee, ModuleLoweringEnv &env,
                               const DeclareInfo *&targetDecl,
                               std::string &fnName,
                               std::unique_ptr<ExprAST> &loweredCalleeOut);
  LoweredExprResult lowerCallExpr(const ExprAST *e,
                                      ModuleLoweringEnv &env);
  LoweredExprResult lowerSelectOrSliceExpr(const ExprAST *e,
                                               ModuleLoweringEnv &env);
  LoweredExprResult lowerIncDecExpr(const ExprAST *e,
                                        ModuleLoweringEnv &env);
  LoweredExprResult lowerConcatOrReplicateExpr(const ExprAST *e,
                                                   ModuleLoweringEnv &env);
  LoweredExprResult lowerUnaryOrBinaryExpr(const ExprAST *e,
                                               ModuleLoweringEnv &env);
  LoweredExprResult lowerSelectOrOperatorExpr(const ExprAST *e,
                                                  ModuleLoweringEnv &env);
  void lowerIfOrSelectionStmtInto(const StmtAST *st, ModuleLoweringEnv &env,
                                  std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerControlOrLoopStmtInto(const StmtAST *st, ModuleLoweringEnv &env,
                                  std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerActionWithPreStmtsInto(const StmtAST *st, ModuleLoweringEnv &env,
                                   std::vector<std::unique_ptr<StmtAST>> &out);
  OptVal<ConstValue> evalConstWidthCast(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  OptVal<ConstValue> evalConstUnaryExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  OptVal<ConstValue> evalConstBinaryExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  OptVal<ConstValue> evalConstCompoundExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  OptVal<ConstValue> evalConstCallExpr(
      const ExprAST *e,
      const std::unordered_map<std::string, ConstValue> &constEnv,
      const ModuleLoweringEnv *modEnv);
  bool populateEnumVariants(const EnumDefAST &ed, EnumInfo &info);
  void lowerConstIfStmt(const StmtAST *st, ModuleLoweringEnv &env,
                        std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerConstForStmt(const StmtAST *st, ModuleLoweringEnv &env,
                         std::vector<std::unique_ptr<StmtAST>> &out);
  void lowerAssignStmt(const StmtAST *st, ModuleLoweringEnv &env,
                       std::vector<std::unique_ptr<StmtAST>> &out);
  SigType lookupMemberBaseType(const std::string &baseName,
                                   const std::string &fieldName,
                                   const ModuleLoweringEnv &env);
  SigType lookupLhsType(const ExprAST *lhs, const ModuleLoweringEnv &env);
};

SourceUnitAST monomorphizeSourceUnit(const SourceUnitAST &unit,
                                        const CompileConfig &config,
                                        DiagnosticEngine &diag,
                                        std::vector<std::string> &reqIds);

bool needsPackageResolution(const SourceUnitAST &unit);

SourceUnitAST resolvePackages(const SourceUnitAST &unit,
                                       const CompileConfig &config,
                                       DiagnosticEngine &diag,
                                       std::vector<std::string> &reqIds);

} // namespace nsx::fe::lowering_detail

#endif // NSX_FRONTEND_EDITION11INTERNAL_H
