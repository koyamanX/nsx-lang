// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_PPAANALYSIS_H
#define NSX_TOOLS_NSX_PPAANALYSIS_H

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/StructuredIR.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace nsx::cli {

struct PpaEndpointInfo {
  std::string nsxName;
  std::string svName;
  int bit = 0;
  std::string kind;
  std::string file;
  int line = 0;
};

struct PpaCriticalPath {
  uint64_t logicDepth = 0;
  PpaEndpointInfo startpoint;
  PpaEndpointInfo endpoint;
};

struct PpaModuleMetrics {
  std::string moduleName;
  uint64_t gateCells = 0;
  uint64_t combCells = 0;
  uint64_t dspCells = 0;
  uint64_t ffBits = 0;
  uint64_t memoryBits = 0;
  uint64_t maxLogicDepth = 0;
};

struct PpaReport {
  std::string topModule;
  std::string yosysVersion;
  bool keepDsp = false;
  PpaModuleMetrics summary;
  PpaCriticalPath criticalPath;
  std::vector<PpaModuleMetrics> modules;
};

struct PpaTargetModule {
  std::string moduleName;
  const nsx::fe::StructuredModule *structMod = nullptr;
  const nsx::fe::CoreModule *coreMod = nullptr;
};

std::vector<PpaTargetModule>
collectReachablePpaModules(const nsx::fe::CoreProgram &coreProg,
                           const nsx::fe::StructuredProgram &structProg,
                           const nsx::fe::CoreModule &topMod);

std::string buildYosysDspBlackboxSv();

std::string
buildYosysPpaScript(const std::vector<PpaTargetModule> &targetModules,
                    bool keepDsp = false);

bool extractYosysPpaReport(const std::filesystem::path &workDir,
                           const std::vector<PpaTargetModule> &targetModules,
                           const nsx::fe::StructuredProgram &structProg,
                           const nsx::fe::CoreModule &topMod,
                           PpaReport &reportOut, std::string &errOut);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_PPAANALYSIS_H
