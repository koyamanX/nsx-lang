// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_DEBUGSVGEN_H
#define NSX_FRONTEND_DEBUGSVGEN_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/StructuredIR.h"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nsx::fe {

struct DebugSVOptions {
  bool emitHeaderComment = true;
  bool emitInitComments = true;
  bool emitSourceLocComments = true;
  bool emitVisibilityAttrs = false;
  bool emitExternalStubs = true;
  std::string rootModule;
  std::optional<ClockEdge> clockEdge;
  std::optional<ResetPolarity> resetPolarity;
  std::optional<ResetMode> resetMode;
  CompileTarget target = CompileTarget::Synth;
  CompatMode compatMode = CompatMode::Strict;
};

/// Builds `DebugSVOptions` from a frontend `CompileConfig`.
DebugSVOptions makeDebugSVOptions(const CompileConfig &cfg);

struct DebugSVFsmNaming {
  std::string fsmName;
  std::string enumTypeName;
  std::string stateVarName;
  std::vector<std::pair<std::string, std::string>> stateEnumNames;
};

struct DebugSVModuleSymbols {
  std::string moduleName;
  std::unordered_map<std::string, std::string> portNames;
  std::unordered_map<std::string, std::string> signalNames;
  std::unordered_map<std::string, std::string> controlEnableNames;
  std::unordered_map<std::string, std::string> controlReturnNames;
  std::unordered_map<std::string, std::string> instanceNames;
  std::unordered_map<std::string, std::string> instancePortNets;
  std::vector<DebugSVFsmNaming> fsms;
};

/// Returns true if `ident` is an IEEE 1800-2017 reserved keyword.
bool isSystemVerilogKeyword(std::string_view ident);

/// Formats `ident` for SystemVerilog-2012 emission, escaping IEEE 1800-2017
/// reserved keywords and non-simple identifiers as `\ident ` (trailing space).
std::string formatDebugSVIdent(std::string_view ident);

/// Computes the canonical unescaped SV child instance identifier stem
/// (e.g. "rob" for scalar instance, "lane_0" for array element 0).
std::string defaultDebugSVInstanceName(const StructuredInstance &inst);

/// Computes the canonical unescaped parent interconnect net identifier for
/// a child port connection (`<instSvName>__<portName>`).
std::string defaultDebugSVInstancePortNetName(std::string_view instSvName,
                                              std::string_view portName);

/// Computes the canonical unescaped synthesized parameter port/net name when
/// a control port formal parameter is not separately declared (`<ctrl>_<param>`).
std::string defaultDebugSVControlParamName(std::string_view ctrlName,
                                           std::string_view paramName);

/// Computes the canonical unescaped return port/net name for a control port
/// (`returnPortName` when non-empty, else `<ctrl>_ret`).
std::string defaultDebugSVControlReturnName(std::string_view ctrlName,
                                            std::string_view returnPortName);

/// Resolves deterministic, collision-free unescaped SV symbol mappings for `mod`.
DebugSVModuleSymbols
resolveDebugSVModuleSymbols(const StructuredModule &mod,
                            const StructuredProgram *prog = nullptr);

/// Emits 1:1 SystemVerilog-2012 declaration and hierarchy skeleton for `mod`.
std::string emitDebugSVModuleDeclarations(
    const StructuredModule &mod, const DebugSVOptions &opts = {},
    const StructuredProgram *prog = nullptr);

/// Emits deterministic, CIRCT-free 1:1 SystemVerilog-2012 struct typedefs,
/// blackbox stubs, module hierarchies, ports, signals, and FSM state enums.
std::string emitDebugSVDeclarations(const StructuredProgram &prog,
                                    const DebugSVOptions &opts = {});

/// Emits 1:1 behavioral SystemVerilog-2012 (declarations, hierarchy,
/// `always_comb`, `always_ff`, and 4-state conflict guards) for `mod`.
std::string emitDebugSVModule(const StructuredModule &mod,
                              const DebugSVOptions &opts = {},
                              const StructuredProgram *prog = nullptr);

/// Emits deterministic, CIRCT-free 1:1 behavioral SystemVerilog-2012 for all
/// modules in `prog`.
std::string emitDebugSV(const StructuredProgram &prog,
                        const DebugSVOptions &opts = {});

/// Emits the StructuredProgram-aware hierarchical `.debug.json` symbol map
/// for the target top module and all descendant instances.
std::string emitDebugSymbolMapJson(const StructuredProgram &prog,
                                   const CoreModule *flatCore,
                                   const CompileConfig &cfg,
                                   bool includeBehavioralHelpers = true);

} // namespace nsx::fe

#endif // NSX_FRONTEND_DEBUGSVGEN_H
