// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_SIM_SIMWAVEFORM_H
#define NSX_SIM_SIMWAVEFORM_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Sim/SimEngine.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace nsx::sim {

enum class SimWaveFormat {
  Vcd,
  Json,
};

bool detectSimWaveFormat(const std::string &path, SimWaveFormat &fmtOut);

std::string jsonEscapeSimText(std::string_view text);

std::string renderSimWaveformVcd(const nsx::fe::CoreModule &mod,
                                 const SimRunResult &res);

std::string renderSimWaveformJson(const nsx::fe::CoreModule &mod,
                                  const SimRunResult &res);

std::string renderSimReportJson(const SimRunResult &res);

struct SimCliInvocation {
  uint64_t maxCycles = 100000;
  uint64_t resetCycles = 1;
  std::string stimulusText;
  bool hasStimulus = false;
  std::string wavePath;
  SimWaveFormat waveFmt = SimWaveFormat::Vcd;
  std::string reportJsonPath;
};

struct SimCliOutputs {
  SimRunResult result;
  std::string wavePayload;
  std::string reportJsonPayload;
};

bool executeSimSession(const nsx::fe::CoreModule &mod,
                       const SimCliInvocation &inv, SimCliOutputs &out,
                       std::string &errOut);

} // namespace nsx::sim

#endif // NSX_SIM_SIMWAVEFORM_H
