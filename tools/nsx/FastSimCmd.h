// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TOOLS_NSX_FASTSIMCMD_H
#define NSX_TOOLS_NSX_FASTSIMCMD_H

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map> // IWYU pragma: export
#include <vector>

namespace nsx::cli {

struct FastSimToolchain {
  std::string nsxcExe;
  std::string firtoolExe;
  std::string verilatorExe;
};

struct FastSimBuildContext {
  const FastSimToolchain *toolchain = nullptr;
  std::filesystem::path compileBaseDir;
  std::filesystem::path cacheRootDir;
  std::filesystem::path precompiledSvPath;
  const std::vector<std::string> *compileSources = nullptr;
  const nsx::driver::FrontendCompileOptions *feOpts = nullptr;
  const nsx::driver::FrontendCompileResult *feRes = nullptr;
  unsigned buildJobs = 2;
};

struct FastSimRunRequest {
  uint64_t maxCycles = 100000;
  uint64_t resetCycles = 1;
  bool hasStimulus = false;
  std::string normalizedStim;
  std::filesystem::path waveAbsPath;
  bool emitWave = false;
  nsx::sim::SimWaveFormat waveFmt = nsx::sim::SimWaveFormat::Vcd;
  bool needStructuredEvents = false;
};

struct FastSimExecutionOutput {
  nsx::sim::SimRunResult result;
  std::string jsonWavePayload;
};

struct FastSimScopedDir {
  std::filesystem::path dir;

  FastSimScopedDir() = default;
  FastSimScopedDir(const FastSimScopedDir &) = delete;
  FastSimScopedDir &operator=(const FastSimScopedDir &) = delete;
  ~FastSimScopedDir();

  bool createTemp(const char *prefix, std::string &errOut);
  bool createInParent(const std::filesystem::path &parentDir,
                      const std::string &leafPrefix, std::string &errOut);
};

bool resolveFastSimToolchain(const char *argv0,
                             const std::filesystem::path &callerCwd,
                             const std::string &verilatorOverride,
                             FastSimToolchain &out, std::string &errOut);

std::filesystem::path
resolveFastSimCacheRoot(const std::filesystem::path &preferredBaseDir,
                        bool hasManifest);

bool validateAndNormalizeFastStimulus(const nsx::fe::CoreModule &mod,
                                      std::string_view stimText,
                                      std::string &normalizedOut,
                                      bool &requiresFourStateOut,
                                      std::string &errOut);

bool compileSharedFastSimUnitSv(const FastSimBuildContext &bctx,
                                const std::filesystem::path &svOutPath,
                                std::string &errOut);

std::string computeFastSimModuleCacheKey(const FastSimBuildContext &bctx,
                                         const nsx::fe::CoreModule &mod,
                                         std::string &errOut);

bool isFastSimCacheEntryReady(const std::filesystem::path &cacheRootDir,
                              const std::string &cacheKey,
                              std::filesystem::path &binPathOut);

bool ensureFastSimModuleBinary(const FastSimBuildContext &bctx,
                               const nsx::fe::CoreModule &mod,
                               const std::string &cacheKey,
                               std::filesystem::path &binPathOut,
                               std::string &errOut);

bool runFastSimBinarySession(const std::filesystem::path &binPath,
                             const nsx::fe::CoreModule &mod,
                             const FastSimRunRequest &req,
                             FastSimExecutionOutput &out, std::string &errOut);

} // namespace nsx::cli

#endif // NSX_TOOLS_NSX_FASTSIMCMD_H
