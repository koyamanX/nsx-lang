// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_VERIFY_WAVEFORM_H
#define NSX_VERIFY_WAVEFORM_H

#include "nsx/Verify/Verifier.h"

#include <cstddef>
#include <iosfwd>
#include <string>
#include <vector>

namespace nsx::verify {

enum class WaveformFormat {
  Vcd,
  Json,
};

struct VcdSignalItem {
  std::string id;
  std::string vcdType; // "wire", "reg", "string"
  std::string name;
  unsigned width = 1;
  bool isClock = false;
  bool sampledClock = false;
  bool isString = false;
  std::vector<std::string> cycleValues;
};

std::string makeVcdIdentifierCode(size_t index);
std::string sanitizeVcdIdentifier(const std::string &raw);
void writeVcdVarDecl(std::ostream &os, const VcdSignalItem &item);
void writeVcdValueTimeline(std::ostream &os, bool clockRisingEdge,
                           unsigned totalCycles,
                           const std::vector<VcdSignalItem> &items);
void writeCounterexampleSignalJson(std::ostream &os,
                                   const CounterexampleSignalTrace &sig);

/// Determines `.vcd` or `.json` waveform format from `path` extension.
bool detectWaveformFormat(const std::string &path, WaveformFormat &fmtOut);

/// Selects the violated property with the shortest `violationCycle`, or nullptr.
const PropertyVerificationResult *
selectShortestViolatedProperty(const ModuleVerificationResult &res);

/// Renders an IEEE-1364 `.vcd` waveform for the shortest counterexample in `res`.
std::string renderCounterexampleVcd(const ModuleVerificationResult &res);

/// Renders a schema-1.0 `.json` counterexample waveform report for `res`.
std::string renderCounterexampleJson(const ModuleVerificationResult &res);

/// Renders a counterexample waveform in `fmt` (`Vcd` or `Json`).
bool renderCounterexampleWaveform(const ModuleVerificationResult &res,
                                  WaveformFormat fmt, std::string &outText,
                                  std::string &errOut);

/// Removes a pre-existing stale `--wave` file when verification has no violation.
/// No-op when `path` is empty, `"-"`, or resolves to a discard device.
bool removeStaleWaveformFile(const std::string &path, std::string &errOut);

/// Returns true when `path` identifies the platform discard device
/// (`/dev/null` or a link resolving to it on POSIX; `NUL` on Windows).
bool isDiscardDevicePath(const std::string &path);

/// Returns true when `pathA` and `pathB` are non-empty file paths (not `"-"`
/// and not a platform discard device), and resolve to the same filesystem
/// destination.
bool areSameOutputFilePath(const std::string &pathA, const std::string &pathB);

enum class StdoutClaim {
  None,
  Always,
  OnSuccessOnly,
  OnErrorOnly,
};

struct OutputDestinationEntry {
  std::string label;
  std::string path;
  StdoutClaim stdoutClaim = StdoutClaim::None;
  StdoutClaim fileClaim = StdoutClaim::Always;
};

struct InputSourceEntry {
  std::string label;
  std::string path;
};

/// Builds an `OutputDestinationEntry` where `"-"` denotes `dashClaim` stdout
/// and non-empty file paths carry `dashClaim` as their write condition.
OutputDestinationEntry
makeStdoutCapableDestination(std::string label, const std::string &dest,
                             StdoutClaim dashClaim = StdoutClaim::Always);

/// Validates that no two active output destinations conflict on stdout (`"-"`)
/// or alias the same non-discard filesystem object.
bool validateDistinctOutputDestinations(
    const std::vector<OutputDestinationEntry> &entries, std::string &errOut);

/// Validates that no active filesystem output destination aliases any input
/// source file (LHS or `--equiv-rhs`).
bool validateOutputsDoNotAliasInputs(
    const std::vector<OutputDestinationEntry> &outputs,
    const std::vector<InputSourceEntry> &inputs, std::string &errOut);

/// Validates that no active filesystem output destination aliases any resolved
/// `#include` header file read during preprocessing.
bool validateOutputsDoNotAliasIncludedFiles(
    const std::vector<OutputDestinationEntry> &outputs,
    const std::vector<std::string> &includedFiles,
    const std::string &inputLabel, std::string &errOut);

/// Formats a one-line verification status summary (`SAFE_BOUNDED`/`PROVED`/etc.).
std::string formatVerificationSummaryLine(const char *toolPrefix,
                                          const ModuleVerificationResult &res);

} // namespace nsx::verify

#endif // NSX_VERIFY_WAVEFORM_H
