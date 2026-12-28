// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_DEBUGSVINTERNAL_H
#define NSX_FRONTEND_DEBUGSVINTERNAL_H

#include "nsx/Frontend/DebugSVGen.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include <cstddef>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::fe::debug_sv_detail {

struct EmittedStructRecord {
  std::string svTypeName;
  StructuredStructDef def;
};

using ModuleStructTypeMap =
    std::unordered_map<std::string,
                       std::unordered_map<std::string, std::string>>;

struct StructRegistry {
  std::vector<EmittedStructRecord> orderedDefs;
  std::unordered_map<std::string, size_t> byTypeName;
  ModuleStructTypeMap perModuleMap;

  std::string resolveType(std::string_view modName,
                          std::string_view logicalStructName) const;
};

struct EmittedPortSpec {
  std::string logicalName;
  std::string svIdent;
  StructuredPort::Dir dir = StructuredPort::Dir::Input;
  unsigned width = 1;
  bool isSigned = false;
  bool isImplicit = false;
  std::string role;
  std::string structTypeName;
};

struct EmittedSignalSpec {
  std::string logicalName;
  std::string svIdent;
  StructuredSignal::Kind kind = StructuredSignal::Kind::Wire;
  unsigned width = 1;
  bool isSigned = false;
  unsigned depth = 0;
  std::string structTypeName;
  bool isInoutNet = false;
  bool isChildPortNet = false;
  StructuredPort::Dir childPortDir = StructuredPort::Dir::Input;
  std::string trailingComment;
};

struct EmittedFsmSpec {
  std::string fsmName;
  std::string enumTypeIdent;
  std::string stateVarIdent;
  unsigned encodingWidth = 1;
  std::string initialStateIdent;
  std::vector<std::string> stateEnumIdents;
  std::unordered_map<std::string, std::string> logicalToSvState;
};

struct EmittedInstanceBinding {
  std::string childPortSvIdent;
  std::string parentExprText;
};

struct EmittedInstanceSpec {
  std::string targetModuleName;
  std::string externalDeclaredName;
  bool isExternal = false;
  std::string instanceSvIdent;
  std::vector<StructuredParam> paramOverrides;
  std::vector<EmittedInstanceBinding> bindings;
};

struct ResolvedModulePlan {
  DebugSVModuleSymbols symbols;
  std::vector<EmittedPortSpec> ports;
  std::vector<EmittedFsmSpec> fsms;
  std::vector<EmittedSignalSpec> signals;
  std::vector<EmittedSignalSpec> interconnectNets;
  std::vector<EmittedInstanceSpec> instances;
  std::unordered_set<std::string> usedIdents;
};

using ChildPortMap =
    std::unordered_map<std::string, std::vector<EmittedPortSpec>>;

struct ProcLoweringPlan {
  std::string logicalName;
  std::string activeRegSv;
  std::string startWireSv;
  std::string finishWireSv;
  std::vector<std::string> formalParamNames;
};

struct SeqWireSpec {
  std::string svIdent;
  std::vector<std::string> orTermExprs;
  SourceLoc loc;
};

struct SeqFFSpec {
  std::string svIdent;
  unsigned width = 1;
  std::string clockLogical;
  std::string resetLogical;
  bool hasReset = true;
  bool isProcOwned = false;
  bool isProcEntryStep = false;
  std::string ownerProcLogical;
  std::vector<std::string> nextTermExprs;
  std::string directNextExpr;
  std::string directWriteEnExpr;
  SourceLoc loc;
};

struct SeqLoweringBundle {
  std::vector<EmittedSignalSpec> extraSignals;
  std::unordered_map<std::string, ProcLoweringPlan> procs;
  std::vector<SeqWireSpec> combWires;
  std::vector<SeqFFSpec> seqFFs;
  std::unordered_set<std::string> synthActiveWireSvs;
  bool hasSimInitWarmup = false;
  std::string initPre0Sv;
  std::string initPre1Sv;
  std::string initS0Sv;
  std::string initClockLogical;
};

struct BehaviorSymInfo {
  std::string logicalName;
  std::string svIdent;
  unsigned width = 1;
  unsigned depth = 0;
  bool isSigned = false;
  bool isPort = false;
  bool isInout = false;
  bool isVariable = false;
  bool isReg = false;
  bool isMem = false;
  bool isCombDriven = false;
  bool hasReset = false;
  bool hasInit = false;
  std::string structSvType;
  std::string clockLogical;
  std::string resetLogical;
  std::string initLiteral;
  std::vector<std::string> memInitLiterals;
};

struct BehaviorSymTable {
  std::string modName;
  std::string defaultClockLogical;
  std::string defaultResetLogical;
  bool defaultHasReset = false;
  std::string unconnectedClockWireSv;
  std::string simTimeRegSv;
  std::string simRandRegSv;
  std::unordered_map<std::string, BehaviorSymInfo> byLogical;
  std::unordered_map<std::string, BehaviorSymInfo> bySv;
  std::unordered_map<std::string, std::string> childPortToNetSv;
  std::unordered_map<std::string, std::string> controlEnableSv;
  std::unordered_map<std::string, std::string> controlReturnSv;
  std::unordered_map<std::string, std::vector<StructuredFormalParam>>
      controlParams;
  std::unordered_map<std::string, EmittedFsmSpec> fsmsByName;
  std::unordered_map<std::string, std::string> stateToOwnerFsm;
  std::unordered_map<std::string, StructuredStructDef> structDefsBySv;
};

std::string effectiveModuleName(const StructuredModule &mod);
std::string effectiveInstanceKey(const StructuredInstance &inst);
std::string effectiveInstanceTarget(const StructuredInstance &inst);
void appendSepSpaceIfNeeded(std::string &buf);
std::string joinTwoParts(std::string_view lhs, std::string_view sep,
                         std::string_view rhs);
std::string allocateUniqueIdent(std::string_view preferred,
                                std::unordered_set<std::string> &used,
                                std::string_view altFallback = {});

std::vector<StructuredStructMember>
sortedMembersMsbToLsb(const StructuredStructDef &sd);
std::vector<const StructuredModule *>
collectOrderedModules(const StructuredProgram &prog,
                      std::vector<StructuredModule> &synthExternalStubs,
                      bool filterSynthOnly = false);
StructRegistry buildProgramStructRegistry(
    const std::vector<const StructuredModule *> &ordered);
ResolvedModulePlan buildModulePlan(const StructuredModule &mod,
                                   const StructRegistry &structs,
                                   const ChildPortMap *childPortMap);

std::string formatFourStateLiteral(unsigned width, std::string_view valHex,
                                   std::string_view zMaskHex, bool hasZ,
                                   std::string_view xMaskHex = {},
                                   bool hasX = false);
std::string formatPackedLogicType(const char *storageKw, bool isSigned,
                                  unsigned width);
std::string formatStructOrLogicType(std::string_view resolvedStructType,
                                    bool isInoutNet, bool isSigned,
                                    unsigned width);
std::string formatSignalDeclLine(const EmittedSignalSpec &s,
                                 bool emitInitComments,
                                 bool emitVisibilityAttrs = false);
std::string formatSourceLocComment(const SourceLoc &loc,
                                   const DebugSVOptions &opts);

void writeModuleOpenHeader(std::ostringstream &os, const StructuredModule &mod,
                           const ResolvedModulePlan &plan,
                           bool emitVisibilityAttrs = false);
void writeModuleCloseFooter(std::ostringstream &os,
                            const ResolvedModulePlan &plan);
void writeFsmDeclarations(std::ostringstream &os,
                          const std::vector<EmittedFsmSpec> &fsms,
                          bool emitInitComments,
                          bool emitVisibilityAttrs = false);
void writeChildInstances(std::ostringstream &os,
                         const std::vector<EmittedInstanceSpec> &instances,
                         bool emitExternalStubs = true);

std::string formatPureExpr(const StructuredExpr &e,
                           const BehaviorSymTable &syms);
std::string formatPureBoolExpr(const StructuredExpr &e,
                               const BehaviorSymTable &syms, bool useLsb0);

struct RewrittenModuleRegions {
  std::vector<std::shared_ptr<StructuredStmt>> topStmts;
  std::vector<StructuredStateBlock> stateBlocks;
  std::vector<StructuredFuncDef> funcDefs;
  std::vector<StructuredProcDef> procDefs;
};

struct MonitorTaskSpec {
  int monitorIdx = 0;
  unsigned totalWidth = 1;
  std::string curWireSv;
  std::string armedRegSv;
  std::string seededRegSv;
  std::string initRegSv;
  std::string prevRegSv;
  std::string packExprText;
  std::string displayStmtText;
};

struct InoutHelperDrive {
  std::string targetIoSv;
  unsigned width = 1;
  std::string oeWireSv;
  std::string outWireSv;
  SourceLoc loc;
};

struct WriteStats {
  std::unordered_map<std::string, unsigned> combMaxSimul;
  std::unordered_map<std::string, unsigned> regMaxSimul;
  std::unordered_map<std::string, unsigned> fsmMaxSimul;
  std::unordered_map<std::string, unsigned> memMaxSimul;
  std::unordered_map<std::string, unsigned> memTotalSites;
  std::unordered_map<std::string, unsigned> memMaxAddrWidth;
  std::unordered_map<std::string, unsigned> inoutSiteCount;
  unsigned maxUnpackWidthComb = 0;
  unsigned maxUnpackWidthSeq = 0;
};

struct BehaviorEmitEnv {
  const StructuredModule &mod;
  const ResolvedModulePlan &plan;
  const StructRegistry &structs;
  const DebugSVOptions &opts;
  BehaviorSymTable syms;
  SeqLoweringBundle seqBundle;
  RewrittenModuleRegions regions;
  WriteStats stats;
  std::vector<InoutHelperDrive> inoutHelpers;
  std::unordered_map<const StructuredStmt *, size_t> stmtToInoutIdx;
  std::unordered_map<const StructuredExpr *, size_t> callArgExprToInoutIdx;
  std::vector<MonitorTaskSpec> monitors;
  std::unordered_map<const StructuredStmt *, size_t> stmtToMonitorIdx;
  std::string combUnpackTmpSv;
  std::string seqUnpackTmpSv;
  std::unordered_map<std::string, std::string> regWcntSv;
  std::unordered_map<std::string, std::pair<std::string, std::string>>
      fsmConflictLocals;
  std::unordered_map<std::string, std::pair<std::string, std::string>>
      memHazardLocals;
};

std::string escapeSVStringLiteral(std::string_view raw);
std::string castExprToWidth(const std::string &exprText, unsigned srcWidth,
                            unsigned dstWidth);
std::string castExprToTargetType(const std::string &exprText, unsigned srcWidth,
                                 unsigned dstWidth,
                                 std::string_view dstStructSvType);
std::string resolveChildNetSv(const BehaviorSymTable &syms,
                              std::string_view instName,
                              std::string_view portName,
                              std::string_view fallbackPortName = {});
std::string resolveLocalParamSv(const BehaviorSymTable &syms,
                                std::string_view ctrlName,
                                std::string_view paramName);
std::string resolveTargetBaseSv(const StructuredAssignTarget &t,
                                const BehaviorSymTable &syms, bool &isInoutOut,
                                bool &isVariableOut);
std::string resolveAssignWriteKey(const StructuredAssignTarget &t,
                                  const BehaviorSymTable &syms, bool isComb);
std::vector<std::string>
resolveSymbolRegLeafWriteKeys(const BehaviorSymInfo &info,
                              const BehaviorSymTable &syms);
std::vector<std::string>
resolveRegLeafWriteKeys(const StructuredAssignTarget &t,
                        const BehaviorSymTable &syms);
StructuredExpr::CallKind invokeKindToCallKind(StructuredStmt::InvokeKind ik);

void prepareBehaviorEmitEnv(std::unordered_set<std::string> &usedIdents,
                            BehaviorEmitEnv &env);

void lowerProcsAndSeqsForModule(const StructuredModule &mod,
                                const DebugSVOptions &opts,
                                BehaviorSymTable &syms,
                                std::unordered_set<std::string> &usedIdents,
                                SeqLoweringBundle &out,
                                RewrittenModuleRegions &rewritten);

void writeModuleBehavioral(std::ostringstream &os, const StructuredModule &mod,
                           const ResolvedModulePlan &plan,
                           const StructRegistry &structs,
                           const DebugSVOptions &opts);

} // namespace nsx::fe::debug_sv_detail

#endif // NSX_FRONTEND_DEBUGSVINTERNAL_H
