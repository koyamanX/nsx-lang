// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_VERIFY_EQUIVCHECK_H
#define NSX_VERIFY_EQUIVCHECK_H

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Verify/Verifier.h"
#include "nsx/Verify/Waveform.h"

#include <string>
#include <vector>

namespace nsx::verify {

enum class EquivStatus {
  Equivalent,
  Proved,
  NotEquivalent,
  Inconclusive,
  PortMismatch,
};

struct EquivOptions {
  unsigned bound = 20;
  bool prove = false;
};

struct EquivDivergedOutput {
  std::string name;
  unsigned width = 1;
  std::string lhsBin;
  std::string lhsHex;
  std::string rhsBin;
  std::string rhsHex;
};

struct EquivCounterexample {
  unsigned numCycles = 0;
  bool hasPostEdge = false;
  std::string clockName = "m_clock";
  std::string resetName = "p_reset";
  bool clockRisingEdge = true;
  bool resetActiveHigh = true;
  std::vector<std::string> miterDiffBits;
  std::string postEdgeMiterDiff;
  std::vector<CounterexampleSignalTrace> sharedInputs;
  std::vector<CounterexampleSignalTrace> lhsSignals;
  std::vector<CounterexampleSignalTrace> rhsSignals;
};

struct EquivCheckResult {
  std::string lhsModuleName;
  std::string rhsModuleName;
  bool proveMode = false;
  unsigned bound = 20;
  EquivStatus status = EquivStatus::Equivalent;
  unsigned boundChecked = 0;
  unsigned inductionDepth = 0;
  unsigned violationCycle = 0;
  std::vector<EquivDivergedOutput> divergedOutputs;
  EquivCounterexample cex;
  std::vector<nsx::fe::Diagnostic> diagnostics;

  bool passed() const {
    return status == EquivStatus::Equivalent || status == EquivStatus::Proved;
  }
};

struct EquivCliRequest {
  const char *toolName = "nsxc";
  nsx::driver::FrontendCompileOptions rhsFe;
  std::vector<std::string> rhsFiles;
  std::string lhsTopFallback;
  std::string equivJsonPath;
  std::string wavePath;
  WaveformFormat waveFmt = WaveformFormat::Vcd;
  EquivOptions equivOpts;
};

struct PreparedEquivCliRhs {
  nsx::driver::FrontendCompileResult rhsCompile;
  const nsx::fe::CoreModule *rhsMod = nullptr;
};

struct EquivCliOutcome {
  bool ok = false;
  bool hadFatalError = false;
  EquivCheckResult result;
};

const char *equivStatusToString(EquivStatus status);

EquivCheckResult checkCoreModuleEquivalence(const nsx::fe::CoreModule &lhsMod,
                                            const nsx::fe::CoreModule &rhsMod,
                                            const EquivOptions &opts = {});

std::string renderEquivCounterexampleVcd(const EquivCheckResult &res);
std::string renderEquivResultJson(const EquivCheckResult &res);
bool renderEquivWaveform(const EquivCheckResult &res, WaveformFormat fmt,
                         std::string &outText, std::string &errOut);
std::string formatEquivSummaryLine(const char *toolPrefix,
                                   const EquivCheckResult &res);

std::vector<std::string>
discoverEquivRhsIncludedFiles(const EquivCliRequest &req);

bool prepareEquivCliRhs(const EquivCliRequest &req,
                        const nsx::fe::CoreModule *lhsMod,
                        PreparedEquivCliRhs &preparedOut,
                        nsx::fe::DiagnosticEngine &diag);

EquivCliOutcome executePreparedEquivCliFlow(const EquivCliRequest &req,
                                            const nsx::fe::CoreModule *lhsMod,
                                            const PreparedEquivCliRhs &prepared,
                                            nsx::fe::DiagnosticEngine &diag);

EquivCliOutcome runEquivCliFlow(const EquivCliRequest &req,
                                const nsx::fe::CoreModule *lhsMod,
                                nsx::fe::DiagnosticEngine &diag);

} // namespace nsx::verify

#endif // NSX_VERIFY_EQUIVCHECK_H
