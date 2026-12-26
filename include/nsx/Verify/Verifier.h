// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_VERIFY_VERIFIER_H
#define NSX_VERIFY_VERIFIER_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nsx::verify {

enum class SafetyPropertyKind {
  RegWriteConflict,
  FsmTransitionConflict,
  MemWriteHazard,
  MemOutOfBounds,
  MultiDriverConflict,
};

enum class PropertyStatus {
  SafeBounded,
  Proved,
  Inconclusive,
  Violated,
};

enum class OverallVerifyStatus {
  SafeBounded,
  Proved,
  Inconclusive,
  Violated,
};

struct VerifyOptions {
  unsigned bound = 20;
  bool prove = false;
  bool emitSmt2 = false;
};

struct CounterexampleSignalTrace {
  std::string name;
  std::string displayName;
  std::string kind; // "clock", "reset", "input", "output", "inout", "wire", "reg", "fsm"
  unsigned width = 1;
  std::vector<std::string> cycleBinValues;
  std::vector<std::string> cycleHexValues;
  std::vector<std::string> fsmStateNames; // per-cycle state symbol when kind == "fsm"
  std::string postEdgeBinValue;
  std::string postEdgeFsmState;
};

struct CounterexampleMemWrite {
  unsigned cycle = 0;
  unsigned writeIndex = 0;
  std::string memName;
  unsigned addrWidth = 1;
  unsigned dataWidth = 1;
  std::string addrBin;
  std::string addrHex;
  std::string dataBin;
  std::string dataHex;
  nsx::fe::SourceLoc loc;
};

struct CounterexampleTrace {
  unsigned numCycles = 0;
  std::string clockName = "m_clock";
  std::string resetName = "p_reset";
  bool clockRisingEdge = true;
  bool resetActiveHigh = true;
  std::vector<CounterexampleSignalTrace> signals;
  std::vector<CounterexampleMemWrite> memWrites;
  std::vector<CounterexampleMemWrite> attemptedOobWrites;
};

struct PropertyVerificationResult {
  SafetyPropertyKind kind = SafetyPropertyKind::RegWriteConflict;
  std::string reqId;
  std::string diagCode;
  std::string rawTargetName;
  std::string targetName;
  std::string description;
  nsx::fe::SourceLoc primaryLoc;
  nsx::fe::SourceLoc secondaryLoc;
  bool hasSecondaryLoc = false;
  int primaryWriteIndex = -1;
  int secondaryWriteIndex = -1;

  PropertyStatus status = PropertyStatus::SafeBounded;
  unsigned boundChecked = 0;
  unsigned inductionDepth = 0;
  unsigned violationCycle = 0;
  CounterexampleTrace cex;
};

struct ModuleVerificationResult {
  std::string moduleName;
  bool proveMode = false;
  unsigned bound = 20;
  OverallVerifyStatus overallStatus = OverallVerifyStatus::SafeBounded;
  std::vector<PropertyVerificationResult> properties;
  std::vector<nsx::fe::Diagnostic> diagnostics;
  std::string smt2;

  bool passed() const {
    return overallStatus == OverallVerifyStatus::SafeBounded ||
           overallStatus == OverallVerifyStatus::Proved;
  }
};

const char *safetyPropertyKindToString(SafetyPropertyKind kind);
const char *propertyStatusToString(PropertyStatus status);
const char *overallVerifyStatusToString(OverallVerifyStatus status);
std::string formatVerifyDisplayName(const std::string &raw,
                                    const std::string &explicitDisplay = "");
std::string binToLowerHexString(const std::string &binStr);
uint64_t binToUint64Value(const std::string &binStr);

ModuleVerificationResult verifyCoreModule(const nsx::fe::CoreModule &mod,
                                          const VerifyOptions &opts = {});

std::string verificationResultToJson(const ModuleVerificationResult &res);

} // namespace nsx::verify

#endif // NSX_VERIFY_VERIFIER_H
