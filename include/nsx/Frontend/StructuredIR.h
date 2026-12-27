// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_STRUCTUREDIR_H
#define NSX_FRONTEND_STRUCTUREDIR_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nsx::fe {

struct StructuredParam {
  std::string name;
  bool isString = false;
  int64_t intVal = 0;
  std::string strVal;
  bool isOverridden = false;
  SourceLoc loc;
};

struct StructuredStructMember {
  std::string name;
  unsigned width = 1;
  unsigned msb = 0;
  unsigned lsb = 0;
  SourceLoc loc;
};

struct StructuredStructDef {
  std::string name;
  unsigned totalWidth = 1;
  std::vector<StructuredStructMember> members;
  SourceLoc loc;
};

struct StructuredPort {
  enum class Dir { Input, Output, Inout };
  std::string name;
  Dir dir = Dir::Input;
  unsigned width = 1;
  bool isSigned = false;
  bool isImplicit = false;
  std::string role;
  std::string structTypeName;
  SourceLoc loc;
};

struct StructuredSignal {
  enum class Kind { Wire, Reg, Mem, Variable, StructWire, StructReg };
  std::string name;
  Kind kind = Kind::Wire;
  unsigned width = 1;
  bool isSigned = false;
  unsigned depth = 0;
  std::string structTypeName;
  std::string clockSignal;
  std::string resetSignal;
  bool hasReset = false;
  ResetMode resetMode = ResetMode::Async;
  bool hasInit = false;
  std::string initHex;
  std::string initZMaskHex;
  bool initHasZ = false;
  std::vector<std::string> memInitHex;
  std::vector<std::string> memInitZMaskHex;
  std::vector<bool> memInitHasZ;
  SourceLoc loc;
};

struct StructuredFormalParam {
  std::string name;
  unsigned width = 1;
  bool isSigned = false;
  std::string structTypeName;
  SourceLoc loc;
};

struct StructuredControlPort {
  enum class Kind { FuncIn, FuncOut, FuncSelf, ProcName };
  std::string name;
  Kind kind = Kind::FuncIn;
  std::vector<StructuredFormalParam> params;
  std::string returnPortName;
  unsigned returnWidth = 0;
  bool hasBody = false;
  SourceLoc loc;
};

struct StructuredFsmDef {
  std::string name;
  std::string ownerKind;
  std::string ownerName;
  std::string initialState;
  unsigned initialStateIndex = 0;
  unsigned encodingWidth = 1;
  std::vector<std::string> states;
  SourceLoc loc;
};

struct StructuredInstancePort {
  std::string name;
  StructuredPort::Dir dir = StructuredPort::Dir::Input;
  unsigned width = 1;
  bool isSigned = false;
  bool isControl = false;
  bool isImplicit = false;
  std::string role;
  SourceLoc loc;
};

struct StructuredInstance {
  std::string instanceName;
  std::string baseInstanceName;
  unsigned arrayLength = 0;
  int arrayIndex = -1;
  std::string declareName;
  std::string targetModuleName;
  bool isInterface = false;
  bool isExternal = false;
  std::string clockBinding;
  std::string resetBinding;
  std::vector<StructuredParam> paramOverrides;
  std::vector<StructuredInstancePort> ports;
  std::vector<std::string> accessedPorts;
  std::vector<std::string> invokedMethods;
  SourceLoc loc;
};

struct StructuredExpr;

struct StructuredCallArg {
  std::string paramName;
  unsigned paramWidth = 1;
  std::shared_ptr<StructuredExpr> expr;
  SourceLoc loc;
};

struct StructuredExpr {
  enum class Kind {
    Const,
    SignalRef,
    ParamRef,
    StructMember,
    SubmodulePortRef,
    MemRead,
    BitSelect,
    Slice,
    WidthCast,
    Concat,
    Replicate,
    Unary,
    Binary,
    Ternary,
    Call,
    IncDec,
  };

  enum class RefKind {
    Port,
    Wire,
    Reg,
    Variable,
    StructWire,
    StructReg,
    ControlPort,
    SimBuiltin,
  };

  enum class CallKind {
    FuncIn,
    FuncOut,
    FuncSelf,
    SubmoduleFuncIn,
    ProcCall,
    ProcInvoke,
    StateTransition,
    StructCast,
    BuiltinTime,
  };

  std::vector<std::shared_ptr<StructuredExpr>> args;
  std::vector<StructuredCallArg> callArgs;

  std::string rawText;
  std::string hexVal;
  std::string zMaskHex = "0";
  std::string xMaskHex = "0";
  std::string name;
  std::string instanceName;
  std::string memberName;
  std::string structTypeName;
  std::string returnSignalName;
  SourceLoc loc;

  int64_t intVal = 0;
  unsigned width = 1;
  int radix = 10;
  int arrayIndex = -1;
  unsigned constIndex = 0;
  unsigned msb = 0;
  unsigned lsb = 0;
  unsigned leftIdx = 0;
  unsigned rightIdx = 0;
  unsigned replicateCount = 1;

  Kind kind = Kind::Const;
  RefKind refKind = RefKind::Wire;
  CallKind callKind = CallKind::FuncSelf;
  UnaryOpKind unaryOp = UnaryOpKind::Not;
  BinaryOpKind binaryOp = BinaryOpKind::Add;
  IncDecKind incDecOp = IncDecKind::PostInc;

  bool isSigned = false;
  bool isUnsized = false;
  bool hasZ = false;
  bool hasX = false;
  bool isControlPort = false;
  bool hasConstIndex = false;
  bool isReversed = false;
};

struct StructuredAssignTarget {
  enum class Kind {
    Signal,
    SubmodulePort,
    StructMember,
    WholeStruct,
    MemWord,
    VariableBitSelect,
    VariableSlice,
  };

  std::shared_ptr<StructuredExpr> indexExpr;
  std::string name;
  std::string instanceName;
  std::string structTypeName;
  std::string memberName;
  SourceLoc loc;

  int arrayIndex = -1;
  unsigned width = 1;
  unsigned msb = 0;
  unsigned lsb = 0;
  Kind kind = Kind::Signal;
  bool isSigned = false;
  bool isReversedSlice = false;
};

struct StructuredStmt;

struct StructuredGuardedBranch {
  std::shared_ptr<StructuredExpr> cond;
  std::vector<std::shared_ptr<StructuredStmt>> body;
  SourceLoc loc;
};

struct StructuredSeqStage {
  enum class Kind { Step, While, For, Delay, Empty };

  std::shared_ptr<StructuredExpr> cond;
  std::vector<std::string> labels;
  std::vector<std::shared_ptr<StructuredStmt>> body;
  std::vector<std::shared_ptr<StructuredStmt>> initStmts;
  std::vector<std::shared_ptr<StructuredStmt>> updateStmts;
  std::vector<StructuredSeqStage> subStages;
  std::string waitedProcName;
  SourceLoc loc;

  uint64_t delayCycles = 0;
  unsigned stageIndex = 0;
  Kind kind = Kind::Step;
  bool waitsForProc = false;
};

struct StructuredSeqMetadata {
  std::string seqId;
  std::string ownerKind;
  std::string ownerName;
  std::string clockSignal;
  std::string resetSignal;
  std::vector<std::string> declaredLabels;
  std::vector<std::pair<std::string, unsigned>> labelStages;
  unsigned totalStages = 1;
  unsigned stageCounterWidth = 1;
  bool hasReset = true;
};

struct StructuredStmt {
  enum class Kind {
    ContinuousAssign,
    RegAssign,
    VarAssign,
    ReturnStmt,
    IfStmt,
    AltStmt,
    AnyStmt,
    InvokeStmt,
    GotoStmt,
    FinishStmt,
    SeqBlock,
    SimTaskStmt,
    BlockStmt,
    StateBlockStmt,
  };

  enum class InvokeKind {
    FuncIn,
    FuncOut,
    FuncSelf,
    SubmoduleFuncIn,
    ProcCall,
    ProcInvoke,
    StateCall,
  };

  StructuredAssignTarget target;
  std::vector<StructuredAssignTarget> unpackTargets;
  std::shared_ptr<StructuredExpr> rhs;
  std::shared_ptr<StructuredExpr> cond;
  std::vector<std::shared_ptr<StructuredStmt>> thenBody;
  std::vector<std::shared_ptr<StructuredStmt>> elseBody;
  std::vector<StructuredGuardedBranch> branches;
  std::vector<StructuredCallArg> callArgs;
  StructuredSeqMetadata seqMeta;
  std::vector<StructuredSeqStage> seqStages;
  std::vector<std::shared_ptr<StructuredExpr>> simArgs;
  std::vector<std::shared_ptr<StructuredStmt>> stmts;

  std::string instanceName;
  std::string calleeName;
  std::string targetName;
  std::string fsmName;
  std::string simTaskName;
  std::string formatStr;
  std::string clockSignal;
  std::string stateName;
  SourceLoc loc;

  Kind kind = Kind::BlockStmt;
  InvokeKind invokeKind = InvokeKind::FuncSelf;
  bool isUnpack = false;
  bool isIncDec = false;
  bool hasElse = false;
  bool isSeqLabel = false;
  bool hasExplicitTarget = false;
  bool isSimInit = false;
  bool hasFormat = false;
  bool isInitialState = false;
};

struct StructuredFuncDef {
  enum class Kind { FuncIn, FuncSelf, ChildFuncOut };
  std::string name;
  Kind kind = Kind::FuncIn;
  std::string instanceName;
  std::vector<StructuredFormalParam> params;
  std::string returnPortName;
  unsigned returnTypeWidth = 0;
  std::vector<std::shared_ptr<StructuredStmt>> body;
  SourceLoc loc;
};

struct StructuredProcDef {
  std::string name;
  std::vector<StructuredFormalParam> params;
  std::vector<std::shared_ptr<StructuredStmt>> body;
  SourceLoc loc;
};

struct StructuredStateBlock {
  std::string stateName;
  std::string fsmName;
  bool isInitial = false;
  std::vector<std::shared_ptr<StructuredStmt>> body;
  SourceLoc loc;
};

struct StructuredModule {
  std::string baseModuleName;
  std::string specializedName;
  std::string clockName = "m_clock";
  std::string resetName = "p_reset";
  SourceLoc loc;
  SourceLoc declareLoc;

  std::vector<StructuredParam> resolvedParams;
  std::vector<StructuredStructDef> structs;
  std::vector<StructuredPort> ports;
  std::vector<StructuredSignal> signals;
  std::vector<StructuredControlPort> controlPorts;
  std::vector<StructuredFsmDef> fsmStates;
  std::vector<StructuredInstance> instances;
  std::vector<std::shared_ptr<StructuredStmt>> topStmts;
  std::vector<StructuredFuncDef> funcDefs;
  std::vector<StructuredProcDef> procDefs;
  std::vector<StructuredStateBlock> stateBlocks;

  ResetMode resetMode = ResetMode::Async;
  bool isTop = false;
  bool isSimulation = false;
  bool isInterface = false;
  bool isExternal = false;
  bool clockPositive = true;
  bool resetPositive = true;
};

struct StructuredProgram {
  std::string topModule;
  std::vector<StructuredModule> modules;
};

std::string structuredModuleToJson(const StructuredModule &mod);
std::string structuredProgramToJson(const StructuredProgram &prog);

} // namespace nsx::fe

#endif // NSX_FRONTEND_STRUCTUREDIR_H
