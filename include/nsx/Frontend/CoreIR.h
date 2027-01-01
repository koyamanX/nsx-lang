// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_COREIR_H
#define NSX_FRONTEND_COREIR_H

#include "nsx/Frontend/Diagnostic.h"

#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::fe {

enum class ClockEdge { Rising, Falling };
enum class ResetPolarity { ActiveHigh, ActiveLow };
enum class ResetMode { Async, Sync };
enum class CompileTarget { Synth, Sim };
enum class OptLevel { O0, O1, O2 };

const char *optLevelToString(OptLevel level);

struct ReadMemSnapshotEntry {
  bool exists = false;
  std::string contents;
};
using ReadMemSnapshotCache =
    std::unordered_map<std::string, ReadMemSnapshotEntry>;

struct CompileConfig {
  ClockEdge clockEdge = ClockEdge::Rising;
  ResetPolarity resetPolarity = ResetPolarity::ActiveHigh;
  ResetMode resetMode = ResetMode::Async;
  CompileTarget target = CompileTarget::Synth;
  CompatMode compatMode = CompatMode::Strict;
  LanguageEdition edition = LanguageEdition::V1_0;
  OptLevel optLevel = OptLevel::O2;
  bool debugMode = false;
  bool elaborateSpecializations = false;
  std::string emitDebugMapPath;
  std::string clockName = "m_clock";
  std::string resetName = "p_reset";
  ReadMemSnapshotCache *readMemCache = nullptr;
};

bool isWireSymbolPreservedInSv(const CompileConfig &cfg,
                               const std::string &wireName);

struct CoreExpr {
  enum class Kind {
    Const,
    Input,
    Wire,
    Reg,
    Resize,
    Slice,
    BitSelect,
    Concat,
    Add,
    Sub,
    Mul,
    And,
    Or,
    Xor,
    Not,
    Shl,
    Shr,
    Cmp,
    Reduce,
    Mux,
    MemRead,
    Resolve,
  };

  Kind kind = Kind::Const;
  unsigned width = 1;
  SourceLoc loc;
  std::vector<std::string> reqIds;

  // Const
  std::string hexVal;
  std::string zMaskHex;
  bool hasZ = false;
  std::string xMaskHex = "0";
  bool hasX = false;

  // Input / Wire / Reg / Cmp / Reduce
  std::string name;
  std::string opAttr; // cmp pred or reduce kind

  // Resize / Slice
  bool isSigned = false;
  unsigned msbIdx = 0;
  unsigned lsbIdx = 0;

  std::vector<std::shared_ptr<CoreExpr>> args;
};

struct CoreGuardedValue {
  std::shared_ptr<CoreExpr> guard; // 1-bit expression
  std::shared_ptr<CoreExpr> value; // same width as target
  std::shared_ptr<CoreExpr> coverageGuard;
  SourceLoc loc;
};

struct CorePort {
  enum class Dir { Input, Output, Inout };
  std::string name;
  Dir dir = Dir::Input;
  unsigned width = 1;
  bool isImplicit = false;
  std::string role; // "", "clock", "reset"
  SourceLoc loc;
  std::vector<std::string> reqIds;
};

struct CoreWire {
  std::string name;
  unsigned width = 1;
  std::vector<CoreGuardedValue> drives;
  std::vector<CoreGuardedValue> resolvedInoutDrivers;
  SourceLoc loc;
  std::vector<std::string> reqIds;
};

struct CoreReg {
  std::string name;
  unsigned width = 1;
  bool hasInit = false;
  std::string initHexVal;
  std::string initZMaskHex;
  bool initHasZ = false;
  bool powerOnZero = false;
  bool isFsmState = false;
  bool isProcActive = false;
  bool isProcFormalReg = false;
  std::string displayName;
  std::string clockSignal;
  std::string resetSignal;
  bool hasReset = true;
  std::vector<CoreGuardedValue> writes;
  std::vector<std::string> fsmStateNames;
  std::vector<CoreGuardedValue> rawFsmTransitions;
  std::vector<CoreGuardedValue> deadFsmTransitions;
  SourceLoc loc;
  std::vector<std::string> reqIds;
};

struct CoreOutput {
  std::string name;
  unsigned width = 1;
  std::vector<CoreGuardedValue> drives;
  SourceLoc loc;
  std::vector<std::string> reqIds;
};

struct CoreSimTask {
  std::string kind; // "display", "write", "monitor", "finish", "stop"
  bool hasFormat = false;
  std::string formatStr;
  std::string clockSignal;
  std::shared_ptr<CoreExpr> guard;
  std::vector<std::shared_ptr<CoreExpr>> args;
  SourceLoc loc;
  std::vector<std::string> reqIds;
};

struct CoreMemWrite {
  std::shared_ptr<CoreExpr> guard; // 1-bit expression
  std::shared_ptr<CoreExpr> addr;  // address expression
  std::shared_ptr<CoreExpr> data;  // word width expression
  SourceLoc loc;
};

struct CoreMem {
  std::string name;
  unsigned depth = 1;
  unsigned width = 1;
  bool hasInit = false;
  std::vector<std::string> initHexVals;
  std::vector<std::string> initZMaskHexVals;
  std::vector<bool> initHasZVals;
  std::string clockSignal;
  std::string resetSignal;
  bool hasReset = true;
  bool hasSimReset = true;
  std::vector<CoreMemWrite> writes;
  SourceLoc loc;
  std::vector<std::string> reqIds;
};

struct CoreExternParam {
  std::string name;
  bool isString = false;
  int64_t intVal = 0;
  std::string strVal;
};

struct CoreExternInstance {
  std::string moduleName;
  std::string instName;
  bool isInterface = false;
  std::vector<CoreExternParam> params;
  std::vector<CorePort> ports;
  std::vector<std::pair<std::string, std::vector<CoreGuardedValue>>> inputDrives;
  std::vector<std::pair<std::string, std::string>> outputWires;
  std::vector<std::string> reqIds;
  SourceLoc loc;
};

struct CoreModule {
  std::string name;
  bool isInterface = false;
  bool isSimulation = false;
  CompileConfig config;
  std::vector<CorePort> ports;
  std::vector<CoreWire> wires;     // Topologically ordered
  std::vector<CoreReg> registers;
  std::vector<CoreMem> memories;
  std::vector<CoreOutput> outputs;
  std::vector<CoreOutput> inouts;
  std::vector<CoreExternInstance> externalInstances;
  std::vector<CoreSimTask> simTasks;
  std::vector<std::string> requirements;
};

struct CoreProgram {
  std::vector<CoreModule> modules;
};

void writeJsonLoc(std::ostream &os, const SourceLoc &loc);
void writeJsonStrList(std::ostream &os, const std::vector<std::string> &v);
std::string coreModuleToJson(const CoreModule &mod);
std::string coreProgramToJson(const CoreProgram &prog);
std::string coreModuleToDebugMapJson(const CoreModule &mod);

} // namespace nsx::fe

#endif // NSX_FRONTEND_COREIR_H
