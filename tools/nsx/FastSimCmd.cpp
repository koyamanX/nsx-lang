// SPDX-License-Identifier: Apache-2.0
#include "FastSimCmd.h"
#include "LecCmd.h"

#include "nsx/Driver/SourceDriver.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Sim/FourState.h"
#include "nsx/Sim/SimCoverage.h" // IWYU pragma: keep
#include "nsx/Sim/SimEngine.h"
#include "nsx/Sim/SimWaveform.h"
#include "nsx/Version.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <ios> // IWYU pragma: keep
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map> // IWYU pragma: keep
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace nsx::cli {

using namespace nsx::driver;
using namespace nsx::fe;

namespace {

#ifdef _WIN32
constexpr const char *kFastSimBinName = "nsx_fast_sim.exe";
constexpr const char *kFastSimFirtoolName = "firtool.exe";
#else
constexpr const char *kFastSimBinName = "nsx_fast_sim";
constexpr const char *kFastSimFirtoolName = "firtool";
#endif

constexpr const char *kFastSimReadyMarker = "ready.ok";
constexpr const char *kFastSimCacheSchema = "nsx-fast-sim-cache-v3";

std::atomic<uint64_t> g_stagingCounter{1};

bool isExecutableRegularFile(const std::string &pathStr) {
  if (pathStr.empty())
    return false;
  if (llvm::sys::fs::is_directory(pathStr))
    return false;
  return llvm::sys::fs::can_execute(pathStr);
}

std::string canonicalNativePath(const fs::path &p) {
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(p, ec);
  if (ec || canon.empty())
    return p.lexically_normal().string();
  return canon.string();
}

bool isValidFastSimCacheKey(std::string_view key) {
  if (key.size() != 64U)
    return false;
  return std::all_of(key.begin(), key.end(), [](char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
  });
}

#ifndef _WIN32
bool isSafePosixOwnedMode(const fs::path &p, bool expectDir,
                          bool requireExec) {
  struct stat st {};
  if (::lstat(p.c_str(), &st) != 0 || S_ISLNK(st.st_mode))
    return false;
  if (expectDir ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))
    return false;
  if (st.st_uid != ::geteuid() || (st.st_mode & 0077) != 0)
    return false;
  return !requireExec || (st.st_mode & S_IXUSR) != 0;
}

bool isSafeDirectPrimaryBasePosix(const fs::path &baseDir) {
  struct stat st {};
  if (::lstat(baseDir.c_str(), &st) != 0 || S_ISLNK(st.st_mode) ||
      !S_ISDIR(st.st_mode)) {
    return false;
  }
  return st.st_uid == ::geteuid() && (st.st_mode & S_IWOTH) == 0;
}

bool ensurePrivatePosixCacheDir(const fs::path &dirPath) {
  std::error_code ec;
  fs::create_directories(dirPath, ec);
  if (ec)
    return false;
  struct stat st {};
  if (::lstat(dirPath.c_str(), &st) != 0 || S_ISLNK(st.st_mode) ||
      !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
    return false;
  }
  if ((st.st_mode & 0077) != 0 && ::chmod(dirPath.c_str(), S_IRWXU) != 0)
    return false;
  return isSafePosixOwnedMode(dirPath, true, true);
}
#endif

bool tryPrepareEnvCacheDir(const char *envName, const fs::path &subPath,
                           fs::path &outDir) {
  const char *raw = std::getenv(envName);
  if (raw == nullptr || raw[0] == '\0')
    return false;
  fs::path base(raw);
  if (!base.is_absolute())
    return false;
#ifndef _WIN32
  if (!isSafeDirectPrimaryBasePosix(base))
    return false;
  fs::path cand = base / subPath;
  if (!ensurePrivatePosixCacheDir(cand))
    return false;
#else
  std::error_code ec;
  fs::path cand = base / subPath;
  fs::create_directories(cand, ec);
  if (ec || !fs::is_directory(cand, ec))
    return false;
#endif
  outDir = std::move(cand);
  return true;
}

fs::path resolvePrivateFallbackCacheRoot(const fs::path &fallbackDefault) {
  fs::path chosen;
#ifdef _WIN32
  if (tryPrepareEnvCacheDir("LOCALAPPDATA", fs::path("nsx") / "fast-sim",
                            chosen) ||
      tryPrepareEnvCacheDir("USERPROFILE",
                            fs::path(".cache") / "nsx" / "fast-sim", chosen)) {
    return chosen;
  }
  std::error_code ec;
  fs::path tmpDir = fs::temp_directory_path(ec);
  return ec ? fallbackDefault : (tmpDir / "nsx-fast-sim-cache");
#else
  if (tryPrepareEnvCacheDir("XDG_CACHE_HOME", fs::path("nsx") / "fast-sim",
                            chosen) ||
      tryPrepareEnvCacheDir("HOME", fs::path(".cache") / "nsx" / "fast-sim",
                            chosen)) {
    return chosen;
  }
  std::error_code ec;
  fs::path tmpBase = fs::temp_directory_path(ec);
  if (ec)
    return fallbackDefault;
  fs::path uidFallback =
      tmpBase / ("nsx-fast-sim-cache-" +
                 std::to_string(static_cast<unsigned long long>(::geteuid())));
  (void)ensurePrivatePosixCacheDir(uidFallback);
  return uidFallback;
#endif
}

fs::path resolveRelative(const fs::path &baseDir, const std::string &raw) {
  fs::path p(raw);
  return p.is_absolute() ? p : (baseDir / p);
}

std::string canonicalPathKey(const fs::path &baseDir, const std::string &raw) {
  fs::path p = resolveRelative(baseDir, raw);
  std::error_code ec;
  fs::path canon = fs::weakly_canonical(p, ec);
  if (ec || canon.empty())
    return p.lexically_normal().generic_string();
  return canon.generic_string();
}

void hashTaggedField(llvm::SHA256 &sha, std::string_view tag,
                     std::string_view value) {
  sha.update(llvm::StringRef(tag.data(), tag.size()));
  sha.update(":");
  std::string lenStr = std::to_string(value.size());
  sha.update(lenStr);
  sha.update(":");
  sha.update(llvm::StringRef(value.data(), value.size()));
  sha.update("\n");
}

void hashExecutableIdentity(llvm::SHA256 &sha, std::string_view label,
                            const std::string &exePath) {
  if (exePath.empty()) {
    hashTaggedField(sha, label, "");
    return;
  }
  llvm::sys::fs::file_status st;
  if (llvm::sys::fs::status(exePath, st)) {
    hashTaggedField(sha, label, exePath);
    return;
  }
  const auto mtimeTicks =
      st.getLastModificationTime().time_since_epoch().count();
  std::string meta = exePath + "|" + std::to_string(st.getSize()) + "|" +
                     std::to_string(mtimeTicks);
  hashTaggedField(sha, label, meta);
}

bool hashDiskFileContents(llvm::SHA256 &sha, std::string_view tag,
                          const fs::path &baseDir, const std::string &rawPath,
                          std::string &errOut) {
  if (rawPath.empty())
    return true;
  fs::path absP = resolveRelative(baseDir, rawPath);
  std::string content;
  if (!readTextFile(absP, content, errOut))
    return false;
  hashTaggedField(sha, tag, canonicalPathKey(baseDir, rawPath));
  hashTaggedField(sha, tag, content);
  return true;
}

bool hashSortedFileSet(llvm::SHA256 &sha, std::string_view tag,
                       const fs::path &baseDir,
                       const std::vector<std::string> &files,
                       std::string &errOut) {
  std::map<std::string, std::string> byCanon;
  for (const auto &f : files) {
    if (!f.empty())
      byCanon.emplace(canonicalPathKey(baseDir, f), f);
  }
  for (const auto &[canon, raw] : byCanon) {
    (void)canon;
    if (!hashDiskFileContents(sha, tag, baseDir, raw, errOut))
      return false;
  }
  return true;
}

std::string formatMacroDefinePair(const std::string &name,
                                  const std::string &body) {
  std::string combined;
  combined.reserve(name.size() + 1U + body.size());
  combined.append(name);
  combined.push_back('=');
  combined.append(body);
  return combined;
}

void hashCompileConfiguration(llvm::SHA256 &sha,
                              const FrontendCompileOptions &feOpts) {
  const auto &cfg = feOpts.config;
  hashTaggedField(sha, "clk_edge",
                  cfg.clockEdge == ClockEdge::Rising ? "rising" : "falling");
  hashTaggedField(sha, "rst_pol",
                  cfg.resetPolarity == ResetPolarity::ActiveHigh ? "active-high"
                                                                 : "active-low");
  hashTaggedField(sha, "rst_mode",
                  cfg.resetMode == ResetMode::Async ? "async" : "sync");
  hashTaggedField(sha, "clk_name", cfg.clockName);
  hashTaggedField(sha, "rst_name", cfg.resetName);
  hashTaggedField(sha, "compat",
                  cfg.compatMode == CompatMode::Nsl ? "nsl" : "strict");
  hashTaggedField(sha, "edition",
                  cfg.edition == LanguageEdition::V1_1 ? "1.1" : "1.0");
  for (const auto &[src, edStr] :
       collectSortedFileEditionSpecs(feOpts.ppOpts.fileEditions)) {
    hashTaggedField(sha, "file_ed", formatMacroDefinePair(src, edStr));
  }
  for (const auto &[src, pkgNm] :
       collectSortedFilePackageSpecs(feOpts.ppOpts.filePackages)) {
    hashTaggedField(sha, "file_pkg", formatMacroDefinePair(src, pkgNm));
  }
  if (!feOpts.ppOpts.defaultPackageName.empty())
    hashTaggedField(sha, "default_pkg", feOpts.ppOpts.defaultPackageName);
  hashTaggedField(sha, "opt", optLevelToString(cfg.optLevel));
  hashTaggedField(sha, "debug", cfg.debugMode ? "1" : "0");
  for (const auto &[defName, defBody] : feOpts.ppOpts.defines)
    hashTaggedField(sha, "def", formatMacroDefinePair(defName, defBody));
  for (const auto &u : feOpts.ppOpts.undefs)
    hashTaggedField(sha, "undef", u);
}

std::string sha256DigestToHex(const std::array<uint8_t, 32> &digest) {
  static constexpr std::array<char, 16> kHex = {
      '0', '1', '2', '3', '4', '5', '6', '7',
      '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  std::string out;
  out.reserve(64U);
  for (uint8_t b : digest) {
    out.push_back(kHex[(b >> 4U) & 0xFU]);
    out.push_back(kHex[b & 0xFU]);
  }
  return out;
}

std::string trimAscii(std::string_view sv) {
  while (!sv.empty() &&
         std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() &&
         std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
    sv.remove_suffix(1);
  }
  return std::string(sv);
}

std::string stripStimCommentText(std::string raw) {
  size_t hPos = raw.find('#');
  if (hPos != std::string::npos)
    raw.erase(hPos);
  size_t cPos = raw.find("//");
  if (cPos != std::string::npos)
    raw.erase(cPos);
  return trimAscii(raw);
}

bool packTwoStateVec4ToWords(const nsx::sim::Vec4 &v,
                             std::vector<uint32_t> &wordsOut) {
  if (v.hasXZ())
    return false;
  const unsigned width = std::max(1U, v.width());
  const unsigned nw = (width + 31U) / 32U;
  wordsOut.assign(nw, 0U);
  for (unsigned bitIdx = 0; bitIdx < width; ++bitIdx) {
    if (v.bit(bitIdx) == nsx::sim::Bit4::B1)
      wordsOut[bitIdx / 32U] |= (1U << (bitIdx % 32U));
  }
  return true;
}

nsx::sim::Vec4 unpackWordsToVec4(unsigned width,
                                 const std::vector<uint32_t> &words) {
  const unsigned w = std::max(1U, width);
  std::vector<nsx::sim::Bit4> bits(w, nsx::sim::Bit4::B0);
  for (unsigned bitIdx = 0; bitIdx < w; ++bitIdx) {
    const unsigned wi = bitIdx / 32U;
    if (wi < words.size() && ((words[wi] >> (bitIdx % 32U)) & 1U) != 0U)
      bits[bitIdx] = nsx::sim::Bit4::B1;
  }
  return nsx::sim::Vec4(std::move(bits));
}

bool normalizeStimTickCmd(std::istringstream &ls, unsigned lineNo,
                          std::ostringstream &normOut, std::string &errOut) {
  uint64_t count = 1;
  std::string tok;
  if (ls >> tok) {
    std::string extra;
    if (ls >> extra) {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": unexpected trailing token '" + extra + "' after tick count";
      return false;
    }
    if (!nsx::sim::parseSimUint64(tok, count)) {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": invalid tick count '" + tok + "'";
      return false;
    }
  }
  normOut << "TICK " << count << "\n";
  return true;
}

struct DrivenStimItem {
  std::string port;
  std::vector<uint32_t> words;
};

struct StimDriveParseCtx {
  unsigned lineNo = 0;
  const std::unordered_map<std::string, unsigned> &inWidths;
  bool &requiresFourState;
};

bool parseSingleDriveToken(const std::string &kv, const StimDriveParseCtx &ctx,
                           std::vector<DrivenStimItem> &itemsOut,
                           std::string &errOut) {
  size_t eq = kv.find('=');
  if (eq == std::string::npos || eq == 0U || eq + 1U >= kv.size()) {
    errOut = "stimulus line " + std::to_string(ctx.lineNo) +
             ": expected NAME=VALUE in drive, got '" + kv + "'";
    return false;
  }
  std::string port = kv.substr(0, eq);
  auto wIt = ctx.inWidths.find(port);
  if (wIt == ctx.inWidths.end()) {
    errOut = "stimulus line " + std::to_string(ctx.lineNo) +
             ": unknown input/inout port '" + port + "'";
    return false;
  }
  nsx::sim::Vec4 parsed;
  if (!nsx::sim::Vec4::parseLiteral(wIt->second, kv.substr(eq + 1U), parsed)) {
    errOut = "stimulus line " + std::to_string(ctx.lineNo) +
             ": invalid 4-state literal '" + kv.substr(eq + 1U) +
             "' for port '" + port + "'";
    return false;
  }
  std::vector<uint32_t> words;
  if (!packTwoStateVec4ToWords(parsed, words)) {
    ctx.requiresFourState = true;
    words.assign(1U, 0U);
  }
  itemsOut.push_back({std::move(port), std::move(words)});
  return true;
}

bool normalizeStimDriveCmd(std::istringstream &ls,
                           const StimDriveParseCtx &ctx,
                           std::ostringstream &normOut, std::string &errOut) {
  std::vector<DrivenStimItem> items;
  std::string kv;
  while (ls >> kv) {
    if (!parseSingleDriveToken(kv, ctx, items, errOut))
      return false;
  }
  if (items.empty()) {
    errOut = "stimulus line " + std::to_string(ctx.lineNo) +
             ": 'drive' expects at least one NAME=VALUE";
    return false;
  }
  normOut << "DRIVE " << items.size();
  for (const auto &it : items) {
    normOut << " " << it.port << " " << it.words.size();
    for (uint32_t w : it.words)
      normOut << " " << std::hex << w << std::dec;
  }
  normOut << "\n";
  return true;
}

void normalizeStimSampleCmd(std::istringstream &ls, const CoreModule &mod,
                            std::ostringstream &normOut) {
  std::vector<std::string> sigs;
  std::string name;
  while (ls >> name)
    sigs.push_back(std::move(name));
  if (sigs.empty()) {
    for (const auto &o : mod.outputs)
      sigs.push_back(o.name);
    for (const auto &io : mod.inouts)
      sigs.push_back(io.name);
  }
  normOut << "SAMPLE " << sigs.size();
  for (const auto &s : sigs)
    normOut << " " << s;
  normOut << "\n";
}

int parseHexNibble(char ch) {
  if (ch >= '0' && ch <= '9')
    return ch - '0';
  if (ch >= 'a' && ch <= 'f')
    return 10 + (ch - 'a');
  if (ch >= 'A' && ch <= 'F')
    return 10 + (ch - 'A');
  return -1;
}

std::string decodeVerilatorIdent(std::string_view raw) {
  if (raw.rfind("__SYM__", 0) == 0)
    raw.remove_prefix(7);
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (i + 5U <= raw.size() && raw[i] == '_' && raw[i + 1U] == '_' &&
        raw[i + 2U] == '0') {
      int hi = parseHexNibble(raw[i + 3U]);
      int lo = parseHexNibble(raw[i + 4U]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 4U;
        continue;
      }
    }
    out.push_back(raw[i]);
  }
  return out;
}

struct VerilatorSignalMap {
  std::map<std::string, std::string> topPorts;
  std::map<std::string, std::string> rootInternals;
};

void parseVerilatorTopHeaderPorts(const std::string &hdrText,
                                  VerilatorSignalMap &out) {
  std::istringstream iss(hdrText);
  std::string rawLine;
  while (std::getline(iss, rawLine)) {
    std::string line = trimAscii(rawLine);
    if (line.rfind("VL_IN", 0) != 0 && line.rfind("VL_OUT", 0) != 0)
      continue;
    size_t amp = line.find("(&");
    if (amp == std::string::npos)
      continue;
    size_t comma = line.find(',', amp + 2U);
    if (comma == std::string::npos || comma <= amp + 2U)
      continue;
    std::string cppMem = line.substr(amp + 2U, comma - (amp + 2U));
    out.topPorts[decodeVerilatorIdent(cppMem)] = cppMem;
  }
}

void parseVerilatorRootHeaderSignals(const std::string &rootHdrText,
                                     VerilatorSignalMap &out) {
  std::istringstream iss(rootHdrText);
  std::string rawLine;
  while (std::getline(iss, rawLine)) {
    std::string line = trimAscii(rawLine);
    if (line.empty() || line.back() != ';' ||
        line.find("__DOT__") == std::string::npos ||
        line.find("VlUnpacked<") != std::string::npos ||
        line.find('(') != std::string::npos) {
      continue;
    }
    line.pop_back();
    size_t sep = line.find_last_of(" \t/");
    std::string fullMem =
        (sep == std::string::npos) ? line : line.substr(sep + 1U);
    if (fullMem.rfind("__V", 0) == 0)
      continue;
    size_t dotPos = fullMem.find("__DOT__");
    if (dotPos == std::string::npos ||
        fullMem.find("__DOT__", dotPos + 7U) != std::string::npos) {
      continue;
    }
    std::string decoded = decodeVerilatorIdent(fullMem.substr(dotPos + 7U));
    out.rootInternals.emplace(std::move(decoded), std::move(fullMem));
  }
}

std::string cStringEscape(std::string_view sv) {
  std::string out;
  out.reserve(sv.size() + 4U);
  for (unsigned char c : sv) {
    if (c == '\\' || c == '"') {
      out.push_back('\\');
      out.push_back(static_cast<char>(c));
    } else if (c == '\n') {
      out += "\\n";
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

struct BoundReadableSignal {
  std::string nsxName;
  std::string accessExpr;
  unsigned width = 1;
};

std::vector<BoundReadableSignal>
collectReadableSignals(const CoreModule &mod, const VerilatorSignalMap &vmap) {
  std::vector<BoundReadableSignal> list;
  std::set<std::string> seen;
  for (const auto &p : mod.ports) {
    auto it = vmap.topPorts.find(p.name);
    if (it != vmap.topPorts.end() && seen.insert(p.name).second) {
      list.push_back(
          {p.name, "top." + it->second, std::max(1U, p.width)});
    }
  }
  for (const auto &r : mod.registers) {
    auto it = vmap.rootInternals.find(r.name);
    if (it != vmap.rootInternals.end() && seen.insert(r.name).second) {
      list.push_back(
          {r.name, "top.rootp->" + it->second, std::max(1U, r.width)});
    }
  }
  for (const auto &w : mod.wires) {
    auto it = vmap.rootInternals.find(w.name);
    if (it != vmap.rootInternals.end() && seen.insert(w.name).second) {
      list.push_back(
          {w.name, "top.rootp->" + it->second, std::max(1U, w.width)});
    }
  }
  return list;
}

std::vector<std::string>
collectDistinctClockNames(const CoreModule &mod,
                          const std::set<std::string> &readableSet) {
  std::vector<std::string> clks;
  auto addClk = [&](const std::string &raw) {
    const std::string &c = raw.empty() ? mod.config.clockName : raw;
    if (!c.empty() && readableSet.count(c) > 0U &&
        std::find(clks.begin(), clks.end(), c) == clks.end()) {
      clks.push_back(c);
    }
  };
  addClk(mod.config.clockName);
  for (const auto &r : mod.registers)
    addClk(r.clockSignal);
  for (const auto &m : mod.memories)
    addClk(m.clockSignal);
  for (const auto &st : mod.simTasks)
    addClk(st.clockSignal);
  return clks;
}

std::vector<std::string>
collectFinalSampleNames(const CoreModule &mod,
                        const std::set<std::string> &readableSet) {
  std::vector<std::string> names;
  std::set<std::string> seen;
  for (const auto &p : mod.ports) {
    if ((p.dir == CorePort::Dir::Output || p.dir == CorePort::Dir::Inout) &&
        readableSet.count(p.name) > 0U && seen.insert(p.name).second) {
      names.push_back(p.name);
    }
  }
  for (const auto &r : mod.registers) {
    if (r.name.rfind("__sim_", 0) != 0 &&
        r.displayName.rfind("__sim_", 0) != 0 &&
        readableSet.count(r.name) > 0U && seen.insert(r.name).second) {
      names.push_back(r.name);
    }
  }
  return names;
}

void emitHarnessPreamble(std::ostringstream &os) {
  os << "// SPDX-License-Identifier: Apache-2.0\n"
     << "#include \"Vnsx_dut.h\"\n"
     << "#include \"Vnsx_dut___024root.h\"\n"
     << "#include \"verilated.h\"\n"
     << "#include \"verilated_vcd_c.h\"\n\n"
     << "#include <algorithm>\n"
     << "#include <cstddef>\n"
     << "#include <cstdint>\n"
     << "#include <cstdio>\n"
     << "#include <cstdlib>\n"
     << "#include <fstream>\n"
     << "#include <ios>\n"
     << "#include <memory>\n"
     << "#include <sstream>\n"
     << "#include <string>\n"
     << "#include <vector>\n\n"
     << "static bool g_nsxSawFinish = false;\n"
     << "static bool g_nsxSawStop = false;\n"
     << "static bool g_nsxMarkEvents = false;\n\n"
     << "extern \"C\" unsigned char nsx_dpi_fast_halted() {\n"
     << "  return (g_nsxSawStop || g_nsxSawFinish) ? 1U : 0U;\n"
     << "}\n\n"
     << "extern \"C\" void nsx_dpi_fast_ev_open(char kind) {\n"
     << "  if (g_nsxMarkEvents) {\n"
     << "    std::printf(\"\\x1d%c\\x02\", kind);\n"
     << "    std::fflush(stdout);\n"
     << "  }\n"
     << "}\n\n"
     << "extern \"C\" void nsx_dpi_fast_ev_close() {\n"
     << "  if (g_nsxMarkEvents) {\n"
     << "    std::printf(\"\\x03\");\n"
     << "    std::fflush(stdout);\n"
     << "  }\n"
     << "}\n\n"
     << "void vl_finish(const char *, int, const char *) VL_MT_UNSAFE {\n"
     << "  if (!g_nsxSawStop && !g_nsxSawFinish) g_nsxSawFinish = true;\n"
     << "  Verilated::threadContextp()->gotFinish(true);\n"
     << "}\n\n"
     << "void vl_stop(const char *, int, const char *) VL_MT_UNSAFE {\n"
     << "  if (g_nsxSawStop || g_nsxSawFinish) return;\n"
     << "  g_nsxSawStop = true;\n"
     << "  Verilated::threadContextp()->gotError(true);\n"
     << "  Verilated::threadContextp()->gotFinish(true);\n"
     << "}\n\n"
     << "namespace {\n\n"
     << "template <typename T>\n"
     << "void writeSigWords(T &dst, const std::vector<uint32_t> &words) {\n"
     << "  uint64_t v = words.empty() ? 0ULL : static_cast<uint64_t>(words[0]);\n"
     << "  if (words.size() > 1U) v |= (static_cast<uint64_t>(words[1]) << 32U);\n"
     << "  dst = static_cast<T>(v);\n"
     << "}\n\n"
     << "template <std::size_t N>\n"
     << "void writeSigWords(VlWide<N> &dst, const std::vector<uint32_t> &words) {\n"
     << "  for (std::size_t i = 0; i < N; ++i)\n"
     << "    dst[i] = (i < words.size()) ? words[i] : 0U;\n"
     << "}\n\n"
     << "template <typename T>\n"
     << "void readSigWords(const T &src, unsigned width, std::vector<uint32_t> &out) {\n"
     << "  const unsigned nw = std::max(1U, (width + 31U) / 32U);\n"
     << "  out.assign(nw, 0U);\n"
     << "  const uint64_t v = static_cast<uint64_t>(src);\n"
     << "  out[0] = static_cast<uint32_t>(v & 0xFFFFFFFFULL);\n"
     << "  if (nw > 1U) out[1] = static_cast<uint32_t>((v >> 32U) & 0xFFFFFFFFULL);\n"
     << "}\n\n"
     << "template <std::size_t N>\n"
     << "void readSigWords(const VlWide<N> &src, unsigned width, std::vector<uint32_t> &out) {\n"
     << "  const unsigned nw = std::max(1U, (width + 31U) / 32U);\n"
     << "  out.assign(nw, 0U);\n"
     << "  for (std::size_t i = 0; i < N && i < nw; ++i) out[i] = src[i];\n"
     << "}\n\n";
}

std::string findInputPortMember(const CoreModule &mod,
                                const VerilatorSignalMap &vmap,
                                const std::string &wantPort,
                                unsigned *widthOut = nullptr) {
  if (wantPort.empty())
    return "";
  for (const auto &p : mod.ports) {
    if (p.dir != CorePort::Dir::Input || p.name != wantPort)
      continue;
    auto it = vmap.topPorts.find(p.name);
    if (it != vmap.topPorts.end()) {
      if (widthOut != nullptr)
        *widthOut = std::max(1U, p.width);
      return it->second;
    }
  }
  return "";
}

void emitHarnessClockResetHelpers(std::ostringstream &os,
                                  const CoreModule &mod,
                                  const VerilatorSignalMap &vmap) {
  const bool rising = (mod.config.clockEdge == ClockEdge::Rising);
  const bool rstHigh = (mod.config.resetPolarity == ResetPolarity::ActiveHigh);
  unsigned clkWidth = 1U;
  const std::string clkMember =
      findInputPortMember(mod, vmap, mod.config.clockName, &clkWidth);
  const std::string rstMember =
      findInputPortMember(mod, vmap, mod.config.resetName);

  os << "constexpr uint32_t kEdgePrevBit = " << (rising ? "0U" : "1U") << ";\n"
     << "constexpr uint32_t kEdgeNextBit = " << (rising ? "1U" : "0U") << ";\n"
     << "constexpr uint32_t kActiveResetBit = " << (rstHigh ? "1U" : "0U") << ";\n"
     << "constexpr uint32_t kInactiveResetBit = " << (rstHigh ? "0U" : "1U") << ";\n"
     << "constexpr bool kHasClockPort = " << (!clkMember.empty() ? "true" : "false") << ";\n"
     << "constexpr bool kHasResetPort = " << (!rstMember.empty() ? "true" : "false") << ";\n\n";

  os << "void setClockLevel(Vnsx_dut &top, uint32_t bit) {\n";
  if (!clkMember.empty())
    os << "  writeSigWords(top." << clkMember << ", {bit});\n";
  else
    os << "  (void)top; (void)bit;\n";
  os << "}\n\nvoid saveClockPort(const Vnsx_dut &top, std::vector<uint32_t> &out) {\n";
  if (!clkMember.empty())
    os << "  readSigWords(top." << clkMember << ", " << clkWidth << "U, out);\n";
  else
    os << "  (void)top; out.assign(1U, 0U);\n";
  os << "}\n\nvoid restoreClockPort(Vnsx_dut &top, const std::vector<uint32_t> &words) {\n";
  if (!clkMember.empty())
    os << "  writeSigWords(top." << clkMember << ", words);\n";
  else
    os << "  (void)top; (void)words;\n";
  os << "}\n\nvoid setResetActive(Vnsx_dut &top, bool active) {\n";
  if (!rstMember.empty()) {
    os << "  writeSigWords(top." << rstMember
       << ", {active ? kActiveResetBit : kInactiveResetBit});\n";
  } else {
    os << "  (void)top; (void)active;\n";
  }
  os << "}\n\n";
}

void emitHarnessSignalTables(
    std::ostringstream &os, const CoreModule &mod,
    const VerilatorSignalMap &vmap,
    const std::vector<BoundReadableSignal> &readables) {
  emitHarnessClockResetHelpers(os, mod, vmap);
  os << "bool setDrivenPort(Vnsx_dut &top, const std::string &name, "
        "const std::vector<uint32_t> &words) {\n";
  for (const auto &p : mod.ports) {
    if (p.dir != CorePort::Dir::Input && p.dir != CorePort::Dir::Inout)
      continue;
    auto it = vmap.topPorts.find(p.name);
    if (it != vmap.topPorts.end()) {
      os << "  if (name == \"" << cStringEscape(p.name)
         << "\") { writeSigWords(top." << it->second
         << ", words); return true; }\n";
    }
  }
  os << "  (void)top; (void)name; (void)words;\n  return false;\n}\n\n";

  os << "bool readNamedSignal(const Vnsx_dut &top, const std::string &name, "
        "unsigned &widthOut, std::vector<uint32_t> &wordsOut) {\n";
  for (const auto &s : readables) {
    os << "  if (name == \"" << cStringEscape(s.nsxName)
       << "\") { widthOut = " << s.width << "U; readSigWords(" << s.accessExpr
       << ", " << s.width << "U, wordsOut); return true; }\n";
  }
  os << "  (void)top; (void)name; widthOut = 1U; wordsOut.assign(1U, 0U);\n"
     << "  return false;\n}\n\n";
}

void emitHarnessNameLists(std::ostringstream &os, const CoreModule &mod,
                          const std::vector<BoundReadableSignal> &readables) {
  std::set<std::string> readableSet;
  for (const auto &s : readables)
    readableSet.insert(s.nsxName);
  const auto clks = collectDistinctClockNames(mod, readableSet);
  const auto finals = collectFinalSampleNames(mod, readableSet);

  os << "const std::vector<std::string> &distinctClockSignals() {\n"
     << "  static const std::vector<std::string> kList = {";
  for (size_t i = 0; i < clks.size(); ++i) {
    if (i > 0U)
      os << ", ";
    os << "\"" << cStringEscape(clks[i]) << "\"";
  }
  os << "};\n  return kList;\n}\n\n"
     << "const std::vector<std::string> &finalSampleSignals() {\n"
     << "  static const std::vector<std::string> kList = {";
  for (size_t i = 0; i < finals.size(); ++i) {
    if (i > 0U)
      os << ", ";
    os << "\"" << cStringEscape(finals[i]) << "\"";
  }
  os << "};\n  return kList;\n}\n\n"
     << "const std::vector<std::string> &allReadableSignals() {\n"
     << "  static const std::vector<std::string> kList = {";
  for (size_t i = 0; i < readables.size(); ++i) {
    if (i > 0U)
      os << ", ";
    os << "\"" << cStringEscape(readables[i].nsxName) << "\"";
  }
  os << "};\n  return kList;\n}\n\n";
}

void emitHarnessSessionHeader(std::ostringstream &os) {
  os << R"CPP(uint32_t readClockTruth(const Vnsx_dut &top, const std::string &clkName) {
  unsigned w = 1U;
  std::vector<uint32_t> words;
  if (!readNamedSignal(top, clkName, w, words)) return 0U;
  for (uint32_t wd : words) {
    if (wd != 0U) return 1U;
  }
  return 0U;
}

void writeSignalRecord(std::ostream &out, const char *tag, const Vnsx_dut &top,
                       const std::string &sigName) {
  unsigned w = 1U;
  std::vector<uint32_t> words;
  (void)readNamedSignal(top, sigName, w, words);
  out << tag << " " << sigName << " " << w << " " << words.size();
  for (uint32_t wd : words)
    out << " " << std::hex << wd << std::dec;
  out << "\n";
}

struct HarnessSession {
  std::unique_ptr<VerilatedContext> ctx;
  std::unique_ptr<Vnsx_dut> top;
  std::unique_ptr<VerilatedVcdC> tfp;
  std::ofstream waveTraceOs;
  bool waveTraceActive = false;
  bool markCycles = false;
  bool hitMaxCycles = false;
  uint64_t maxCycles = 100000;
  uint64_t resetCycles = 1;
  uint64_t cyclesExecuted = 0;
  uint64_t vcdTime = 0;
  uint64_t waveStepsCount = 0;
  std::ostringstream scriptedSamplesBuf;

  void recordWaveStep(bool syntheticTopClock) {
    if (!waveTraceActive) return;
    ++waveStepsCount;
    const auto &sigs = allReadableSignals();
    waveTraceOs << "STEP " << (syntheticTopClock ? 1 : 0) << " " << sigs.size() << "\n";
    for (const auto &nm : sigs)
      writeSignalRecord(waveTraceOs, "SIG", *top, nm);
  }
)CPP";
}

void emitHarnessAutoMethods(std::ostringstream &os) {
  os << R"CPP(  bool doTick() {
    if (ctx->gotFinish()) return true;
    if (cyclesExecuted >= maxCycles) {
      hitMaxCycles = true;
      return false;
    }
    const uint64_t baseT = vcdTime;
    vcdTime += uint64_t{10};
    ++cyclesExecuted;
    recordWaveStep(true);
    std::vector<uint32_t> savedClk;
    if (kHasClockPort) {
      saveClockPort(*top, savedClk);
      setClockLevel(*top, kEdgePrevBit);
      top->eval();
      std::fflush(stdout);
    }
    if (markCycles) {
      std::printf("\x1e%llu\x1f", static_cast<unsigned long long>(cyclesExecuted));
      std::fflush(stdout);
    }
    ctx->time(baseT);
    if (kHasClockPort) setClockLevel(*top, kEdgeNextBit);
    top->eval();
    std::fflush(stdout);
    if (tfp) tfp->dump(baseT);
    if (!ctx->gotFinish()) {
      const uint64_t fallT = baseT + uint64_t{5};
      ctx->time(fallT);
      if (kHasClockPort) restoreClockPort(*top, savedClk);
      top->eval();
      std::fflush(stdout);
      if (tfp) tfp->dump(fallT);
    }
    return !ctx->gotFinish();
  }

  void runAuto() {
    if (maxCycles == uint64_t{0}) {
      hitMaxCycles = true;
      return;
    }
    if (resetCycles > uint64_t{0} && kHasResetPort) {
      setResetActive(*top, true);
      top->eval();
      std::fflush(stdout);
      for (uint64_t r = 0; r < resetCycles && !ctx->gotFinish(); ++r) {
        if (!doTick()) break;
      }
      if (!ctx->gotFinish() && !hitMaxCycles) {
        setResetActive(*top, false);
        top->eval();
        std::fflush(stdout);
      }
    }
    while (!ctx->gotFinish() && !hitMaxCycles) {
      if (cyclesExecuted >= maxCycles) {
        hitMaxCycles = true;
        break;
      }
      if (!doTick()) break;
    }
  }
)CPP";
}

void emitHarnessStimResetAndDrive(std::ostringstream &os) {
  os << R"CPP(  bool runStimulus(const std::string &stimPath) {
    std::ifstream in(stimPath);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
      if (line.empty()) continue;
      std::istringstream ls(line);
      std::string op;
      ls >> op;
      if (op == "RESET") {
        int active = 0;
        ls >> active;
        if (!ctx->gotFinish() && !hitMaxCycles) {
          setResetActive(*top, active != 0);
          ctx->time(vcdTime);
          top->eval();
          std::fflush(stdout);
          if (tfp) { tfp->dump(vcdTime); vcdTime += uint64_t{5}; }
        }
      } else if (op == "TICK") {
        uint64_t cnt = 0;
        ls >> cnt;
        for (uint64_t k = 0; k < cnt && !ctx->gotFinish() && !hitMaxCycles; ++k) {
          if (!doTick()) break;
        }
      } else if (op == "DRIVE") {
        size_t nItems = 0;
        ls >> nItems;
        std::vector<std::pair<std::string, std::vector<uint32_t>>> updates;
        updates.reserve(nItems);
        for (size_t i = 0; i < nItems; ++i) {
          std::string port;
          size_t nw = 0;
          ls >> port >> nw;
          std::vector<uint32_t> words(nw, 0U);
          for (size_t j = 0; j < nw; ++j)
            ls >> std::hex >> words[j] >> std::dec;
          updates.emplace_back(std::move(port), std::move(words));
        }
        if (ctx->gotFinish() || hitMaxCycles) continue;
        const auto &clks = distinctClockSignals();
        std::vector<uint32_t> preClks;
        preClks.reserve(clks.size());
        for (const auto &c : clks) preClks.push_back(readClockTruth(*top, c));
        bool directClkEdgeAtLimit = false;
        if (cyclesExecuted >= maxCycles) {
          for (size_t ci = 0; ci < clks.size(); ++ci) {
            if (preClks[ci] != kEdgePrevBit) continue;
            for (const auto &up : updates) {
              uint32_t nextB = (!up.second.empty() && up.second[0] != 0U) ? 1U : 0U;
              if (up.first == clks[ci] && nextB == kEdgeNextBit)
                directClkEdgeAtLimit = true;
            }
          }
        }
)CPP";
}

void emitHarnessStimCommitAndSample(std::ostringstream &os) {
  os << R"CPP(        if (directClkEdgeAtLimit) {
          hitMaxCycles = true;
          continue;
        }
        if (markCycles) {
          std::printf("\x1e?\x1f");
          std::fflush(stdout);
        }
        for (const auto &up : updates) (void)setDrivenPort(*top, up.first, up.second);
        ctx->time(vcdTime);
        top->eval();
        std::fflush(stdout);
        if (tfp) { tfp->dump(vcdTime); vcdTime += uint64_t{5}; }
        bool anyFired = false;
        for (size_t i = 0; i < clks.size(); ++i) {
          if (preClks[i] == kEdgePrevBit && readClockTruth(*top, clks[i]) == kEdgeNextBit)
            anyFired = true;
        }
        if (anyFired) {
          if (cyclesExecuted >= maxCycles) {
            hitMaxCycles = true;
          } else {
            ++cyclesExecuted;
            recordWaveStep(false);
          }
        }
        if (markCycles) {
          std::printf("\x1e=%llu\x1f", static_cast<unsigned long long>(cyclesExecuted));
          std::fflush(stdout);
        }
      } else if (op == "SAMPLE") {
        size_t nSigs = 0;
        ls >> nSigs;
        top->eval();
        std::fflush(stdout);
        scriptedSamplesBuf << "BATCH " << nSigs << "\n";
        for (size_t i = 0; i < nSigs; ++i) {
          std::string sName;
          ls >> sName;
          writeSignalRecord(scriptedSamplesBuf, "SAMPLE", *top, sName);
        }
      }
    }
    return true;
  }
};

} // namespace
)CPP";
}

void emitHarnessMainFunction(std::ostringstream &os) {
  os << R"CPP(
int main(int argc, char **argv) {
  HarnessSession sess;
  std::string stimPath;
  std::string vcdPath;
  std::string waveTracePath;
  std::string resultPath;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--max-cycles" && i + 1 < argc)
      sess.maxCycles = std::strtoull(argv[++i], nullptr, 10);
    else if (a == "--reset-cycles" && i + 1 < argc)
      sess.resetCycles = std::strtoull(argv[++i], nullptr, 10);
    else if (a == "--stim" && i + 1 < argc)
      stimPath = argv[++i];
    else if (a == "--vcd" && i + 1 < argc)
      vcdPath = argv[++i];
    else if (a == "--wave-trace" && i + 1 < argc)
      waveTracePath = argv[++i];
    else if (a == "--result" && i + 1 < argc)
      resultPath = argv[++i];
    else if (a == "--mark-cycles")
      sess.markCycles = true;
  }
  if (resultPath.empty()) return 2;
  g_nsxMarkEvents = sess.markCycles;

  sess.ctx = std::make_unique<VerilatedContext>();
  sess.ctx->fatalOnError(false);
  if (!vcdPath.empty()) sess.ctx->traceEverOn(true);
  sess.top = std::make_unique<Vnsx_dut>(sess.ctx.get(), "");
  if (!vcdPath.empty()) {
    sess.tfp = std::make_unique<VerilatedVcdC>();
    sess.top->trace(sess.tfp.get(), 99);
    sess.tfp->open(vcdPath.c_str());
  }
  if (!waveTracePath.empty()) {
    sess.waveTraceOs.open(waveTracePath, std::ios::binary | std::ios::trunc);
    if (!sess.waveTraceOs) return 2;
    sess.waveTraceActive = true;
  }
  if (kHasClockPort) setClockLevel(*sess.top, 0U);
  if (kHasResetPort) setResetActive(*sess.top, false);
  sess.ctx->time(0);
  sess.top->eval();
  std::fflush(stdout);

  const bool hasStim = !stimPath.empty();
  if (hasStim) {
    if (!sess.runStimulus(stimPath)) return 2;
  } else {
    sess.runAuto();
  }
  if (sess.waveStepsCount > 0ULL) sess.recordWaveStep(false);
  sess.top->final();
  if (sess.tfp) sess.tfp->close();
  if (sess.waveTraceActive) sess.waveTraceOs.close();

  const char *reason = "max_cycles";
  if (g_nsxSawStop || sess.ctx->gotError()) reason = "stop";
  else if (g_nsxSawFinish || sess.ctx->gotFinish()) reason = "finish";
  else if (sess.hitMaxCycles) reason = "max_cycles";
  else if (hasStim) reason = "stimulus_done";

  std::ofstream resOs(resultPath, std::ios::binary | std::ios::trunc);
  if (!resOs) return 2;
  resOs << "STOP_REASON " << reason << "\nCYCLES " << sess.cyclesExecuted << "\n";
  const auto &finals = finalSampleSignals();
  resOs << "FINALS " << finals.size() << "\n";
  for (const auto &nm : finals) writeSignalRecord(resOs, "FINAL", *sess.top, nm);
  resOs << sess.scriptedSamplesBuf.str();
  resOs.close();
  return resOs ? 0 : 2;
}
)CPP";
}

std::string generateVerilatorHarnessCpp(const CoreModule &mod,
                                        const VerilatorSignalMap &vmap) {
  const auto readables = collectReadableSignals(mod, vmap);
  std::ostringstream os;
  emitHarnessPreamble(os);
  emitHarnessSignalTables(os, mod, vmap, readables);
  emitHarnessNameLists(os, mod, readables);
  emitHarnessSessionHeader(os);
  emitHarnessAutoMethods(os);
  emitHarnessStimResetAndDrive(os);
  emitHarnessStimCommitAndSample(os);
  emitHarnessMainFunction(os);
  return os.str();
}

void buildNsxcSimCodegenArgs(const FastSimBuildContext &bctx,
                             const fs::path &svOutPath,
                             std::vector<std::string> &argsOut) {
  const auto &fe = *bctx.feOpts;
  const auto &cfg = fe.config;
  argsOut = {
      bctx.toolchain->nsxcExe,
      "--clock-edge",
      cfg.clockEdge == ClockEdge::Rising ? "rising" : "falling",
      "--reset-polarity",
      cfg.resetPolarity == ResetPolarity::ActiveHigh ? "active-high"
                                                     : "active-low",
      "--reset-mode",
      cfg.resetMode == ResetMode::Async ? "async" : "sync",
      "--clock-name",
      cfg.clockName,
      "--reset-name",
      cfg.resetName,
      "--target",
      "sim",
      "--compat",
      cfg.compatMode == CompatMode::Nsl ? "nsl" : "strict",
      std::string("-") + optLevelToString(cfg.optLevel),
  };
  if (cfg.edition == LanguageEdition::V1_1 || fe.usedEditionFlag) {
    argsOut.emplace_back("--edition");
    argsOut.emplace_back(cfg.edition == LanguageEdition::V1_1 ? "1.1" : "1.0");
  }
  for (const auto &[src, edStr] :
       collectSortedFileEditionSpecs(fe.ppOpts.fileEditions)) {
    argsOut.emplace_back("--file-edition");
    argsOut.push_back(formatMacroDefinePair(
        resolveRelative(bctx.compileBaseDir, src).string(), edStr));
  }
  for (const auto &[src, pkgNm] :
       collectSortedFilePackageSpecs(fe.ppOpts.filePackages)) {
    argsOut.emplace_back("--file-package");
    argsOut.push_back(formatMacroDefinePair(
        resolveRelative(bctx.compileBaseDir, src).string(), pkgNm));
  }
  if (!fe.ppOpts.defaultPackageName.empty()) {
    for (const auto &src : *bctx.compileSources) {
      if (fe.ppOpts.filePackages.find(src) == fe.ppOpts.filePackages.end()) {
        argsOut.emplace_back("--file-package");
        argsOut.push_back(formatMacroDefinePair(
            resolveRelative(bctx.compileBaseDir, src).string(),
            fe.ppOpts.defaultPackageName));
      }
    }
  }
  for (const auto &inc : fe.ppOpts.includeDirs) {
    argsOut.emplace_back("-I");
    argsOut.push_back(resolveRelative(bctx.compileBaseDir, inc).string());
  }
  for (const auto &[defName, defBody] : fe.ppOpts.defines) {
    argsOut.emplace_back("-D");
    argsOut.push_back(formatMacroDefinePair(defName, defBody));
  }
  for (const auto &u : fe.ppOpts.undefs) {
    argsOut.emplace_back("-U");
    argsOut.push_back(u);
  }
  if (!bctx.toolchain->firtoolExe.empty()) {
    argsOut.emplace_back("--firtool");
    argsOut.push_back(bctx.toolchain->firtoolExe);
  }
  argsOut.emplace_back("--output");
  argsOut.push_back(svOutPath.string());
  for (const auto &src : *bctx.compileSources)
    argsOut.push_back(resolveRelative(bctx.compileBaseDir, src).string());
}

std::string readFailureDiagLogs(const fs::path &outLog,
                                const fs::path &errLog) {
  std::string stderrContent;
  std::string stdoutContent;
  std::string ignoredErr;
  (void)readTextFile(errLog, stderrContent, ignoredErr);
  (void)readTextFile(outLog, stdoutContent, ignoredErr);
  const std::string &chosen =
      !stderrContent.empty() ? stderrContent : stdoutContent;
  return trimAscii(chosen);
}

std::string formatSubprocessFailureDetail(const std::string &detail,
                                          const std::string &execErr,
                                          std::string_view detailPrefix) {
  if (!detail.empty()) {
    std::string out(detailPrefix);
    out.append(detail);
    return out;
  }
  if (!execErr.empty())
    return ": " + execErr;
  return "";
}

bool runVerilatorHeaderGen(const FastSimBuildContext &bctx,
                           const CoreModule &mod, const fs::path &svPath,
                           const fs::path &stageDir, VerilatorSignalMap &vmap,
                           std::string &errOut) {
  fs::path objDir = stageDir / "obj";
  std::vector<std::string> args = {
      bctx.toolchain->verilatorExe,
      "--cc",
      "--trace",
      "--timescale",
      "1ns/1ns",
      "-sv",
      "--x-assign",
      "0",
      "--x-initial",
      "0",
      "-Wno-lint",
      "-Wno-fatal",
      "-Wno-SYMRSVDWORD",
      "--prefix",
      "Vnsx_dut",
      "--Mdir",
      objDir.string(),
      "--top-module",
      mod.name,
      svPath.string(),
  };
  fs::path outLog = stageDir / "verilator_cc_out.log";
  fs::path errLog = stageDir / "verilator_cc_err.log";
  std::string execErr;
  int rc = executeProgramCaptured(bctx.toolchain->verilatorExe, args, outLog,
                                  errLog, execErr);
  if (rc != 0) {
    std::string detail = readFailureDiagLogs(outLog, errLog);
    errOut = "verilator C++ generation failed for module '" + mod.name + "'" +
             formatSubprocessFailureDetail(detail, execErr, ":\n");
    return false;
  }
  std::string topHdr;
  std::string rootHdr;
  if (!readTextFile(objDir / "Vnsx_dut.h", topHdr, errOut) ||
      !readTextFile(objDir / "Vnsx_dut___024root.h", rootHdr, errOut)) {
    return false;
  }
  parseVerilatorTopHeaderPorts(topHdr, vmap);
  parseVerilatorRootHeaderSignals(rootHdr, vmap);
  return true;
}

bool runVerilatorExeBuild(const FastSimBuildContext &bctx,
                          const CoreModule &mod, const fs::path &svPath,
                          const fs::path &stageDir, const fs::path &mainCppPath,
                          std::string &errOut) {
  fs::path objDir = stageDir / "obj";
  const unsigned jobs = std::max(1U, std::min(2U, bctx.buildJobs));
  std::vector<std::string> args = {
      bctx.toolchain->verilatorExe,
      "--cc",
      "--trace",
      "--exe",
      "--build",
      "-j",
      std::to_string(jobs),
      "-CFLAGS",
      "-DVL_USER_FINISH -DVL_USER_STOP",
      "--timescale",
      "1ns/1ns",
      "-sv",
      "--x-assign",
      "0",
      "--x-initial",
      "0",
      "-Wno-lint",
      "-Wno-fatal",
      "-Wno-SYMRSVDWORD",
      "--prefix",
      "Vnsx_dut",
      "--Mdir",
      objDir.string(),
      "-o",
      kFastSimBinName,
      "--top-module",
      mod.name,
      svPath.string(),
      mainCppPath.string(),
  };
  fs::path outLog = stageDir / "verilator_bld_out.log";
  fs::path errLog = stageDir / "verilator_bld_err.log";
  std::string execErr;
  int rc = executeProgramCaptured(bctx.toolchain->verilatorExe, args, outLog,
                                  errLog, execErr);
  if (rc != 0 || !isExecutableRegularFile((objDir / kFastSimBinName).string())) {
    std::string detail = readFailureDiagLogs(outLog, errLog);
    errOut = "verilator native build failed for module '" + mod.name + "'" +
             formatSubprocessFailureDetail(detail, execErr, ":\n");
    return false;
  }
  return true;
}

struct FormattedTermKey {
  std::string modName;
  int line = 0;
  int col = 0;
  bool isStop = false;

  bool operator<(const FormattedTermKey &o) const {
    return std::tie(modName, line, col, isStop) <
           std::tie(o.modName, o.line, o.col, o.isStop);
  }
};

std::set<FormattedTermKey> collectFormattedTermKeys(const CoreProgram &prog) {
  std::set<FormattedTermKey> out;
  for (const auto &cm : prog.modules) {
    for (const auto &st : cm.simTasks) {
      if ((st.kind == "finish" || st.kind == "stop") && st.hasFormat) {
        out.insert({cm.name, st.loc.line, st.loc.column, st.kind == "stop"});
      }
    }
  }
  return out;
}

void splitSvCodeAndComment(std::string_view line, std::string_view &codeOut,
                           std::string_view &commentOut) {
  bool inStr = false;
  for (size_t i = 0; i < line.size(); ++i) {
    if (inStr) {
      if (line[i] == '\\' && i + 1U < line.size())
        ++i;
      else if (line[i] == '"')
        inStr = false;
      continue;
    }
    if (line[i] == '"') {
      inStr = true;
    } else if (i + 1U < line.size() && line[i] == '/' && line[i + 1U] == '/') {
      codeOut = line.substr(0, i);
      commentOut = line.substr(i);
      return;
    }
  }
  codeOut = line;
  commentOut = {};
}

int scanSvParenDelta(std::string_view code, bool &inStr) {
  int delta = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    if (inStr) {
      if (code[i] == '\\' && i + 1U < code.size())
        ++i;
      else if (code[i] == '"')
        inStr = false;
      continue;
    }
    if (code[i] == '"')
      inStr = true;
    else if (code[i] == '(')
      ++delta;
    else if (code[i] == ')')
      --delta;
  }
  return delta;
}

struct SvCallSpan {
  size_t endIdx = 0;
  std::string stmt;
  std::string trail;
};

bool collectSvSystemCallSpan(const std::vector<std::string> &lines,
                             size_t startIdx, SvCallSpan &out) {
  int depth = 0;
  bool sawOpen = false;
  bool inStr = false;
  std::string acc;
  for (size_t i = startIdx; i < lines.size(); ++i) {
    std::string_view code;
    std::string_view comment;
    splitSvCodeAndComment(lines[i], code, comment);
    if (code.find('(') != std::string_view::npos)
      sawOpen = true;
    depth += scanSvParenDelta(code, inStr);
    std::string piece = (i == startIdx) ? trimAscii(code) : std::string(code);
    if (!acc.empty())
      acc.push_back('\n');
    acc.append(trimAscii(piece));
    if (sawOpen && depth <= 0 && !acc.empty() && acc.back() == ';') {
      out = {i, std::move(acc), std::string(comment)};
      return true;
    }
  }
  return false;
}

bool parsePositiveDecimalAt(std::string_view sv, size_t &pos, int &valOut) {
  if (pos >= sv.size() || std::isdigit(static_cast<unsigned char>(sv[pos])) == 0)
    return false;
  uint64_t acc = 0;
  while (pos < sv.size() &&
         std::isdigit(static_cast<unsigned char>(sv[pos])) != 0) {
    acc = (acc * 10ULL) + static_cast<uint64_t>(sv[pos] - '0');
    if (acc > 0x7FFFFFFFULL)
      return false;
    ++pos;
  }
  valOut = static_cast<int>(acc);
  return true;
}

bool matchFormattedColsAt(std::string_view comment, size_t &pos, int lineNo,
                          const FormattedTermKey &proto,
                          const std::set<FormattedTermKey> &fmtTerms) {
  auto checkCol = [&](int colNo) {
    return fmtTerms.count({proto.modName, lineNo, colNo, proto.isStop}) > 0U;
  };
  if (pos < comment.size() && comment[pos] == '{') {
    ++pos;
    while (pos < comment.size()) {
      int colNo = 0;
      if (!parsePositiveDecimalAt(comment, pos, colNo))
        return false;
      if (checkCol(colNo))
        return true;
      if (pos < comment.size() && comment[pos] == ',') {
        ++pos;
        continue;
      }
      return false;
    }
    return false;
  }
  int colNo = 0;
  return parsePositiveDecimalAt(comment, pos, colNo) && checkCol(colNo);
}

bool commentMatchesFormattedTerm(std::string_view comment,
                                 const std::string &modName, bool isStop,
                                 const std::set<FormattedTermKey> &fmtTerms) {
  FormattedTermKey proto{modName, 0, 0, isStop};
  for (size_t i = 0; i < comment.size(); ++i) {
    if (comment[i] != ':')
      continue;
    size_t pos = i + 1U;
    int lineNo = 0;
    if (!parsePositiveDecimalAt(comment, pos, lineNo))
      continue;
    if (pos < comment.size() && comment[pos] == ':') {
      ++pos;
      if (matchFormattedColsAt(comment, pos, lineNo, proto, fmtTerms))
        return true;
    }
  }
  return false;
}

bool tryDetectSvTermLine(std::string_view line, bool &isStopOut,
                         std::string_view &commentOut) {
  std::string_view code;
  splitSvCodeAndComment(line, code, commentOut);
  std::string trimmed = trimAscii(code);
  if (trimmed == "$stop;") {
    isStopOut = true;
    return true;
  }
  if (trimmed == "$finish;") {
    isStopOut = false;
    return true;
  }
  return false;
}

std::string extractSvModuleDeclName(std::string_view trimmed) {
  if (trimmed.rfind("module ", 0) != 0)
    return "";
  size_t pos = 7U;
  while (pos < trimmed.size() &&
         std::isspace(static_cast<unsigned char>(trimmed[pos])) != 0) {
    ++pos;
  }
  size_t start = pos;
  while (pos < trimmed.size() && trimmed[pos] != '(' && trimmed[pos] != ';' &&
         trimmed[pos] != '#' &&
         std::isspace(static_cast<unsigned char>(trimmed[pos])) == 0) {
    ++pos;
  }
  return std::string(trimmed.substr(start, pos - start));
}

std::string formatWrappedSvTask(std::string_view indent, unsigned evKindByte,
                                std::string_view bodyCode,
                                std::string_view termStmt,
                                std::string_view trailComment) {
  std::ostringstream os;
  os << indent << "begin if (!nsx_dpi_fast_halted()) begin "
     << "nsx_dpi_fast_ev_open(8'd" << evKindByte << "); ";
  if (!bodyCode.empty())
    os << bodyCode << " ";
  os << "nsx_dpi_fast_ev_close();";
  if (!termStmt.empty())
    os << " " << termStmt;
  os << " end end";
  if (!trailComment.empty())
    os << " " << trailComment;
  return os.str();
}

struct SvInstScanState {
  const std::set<FormattedTermKey> &fmtTerms;
  std::string currentMod;
  bool nextDisplayIsMonitor = false;
  bool usedDpi = false;
};

bool tryRewriteMonitorControlLine(const std::string &line,
                                  std::string_view trimmed,
                                  SvInstScanState &st, std::string &outLine) {
  if (trimmed.rfind("always @(__nsx_mon_armed_", 0) == 0) {
    st.nextDisplayIsMonitor = true;
    outLine = line;
    return true;
  }
  auto replacePrefix = [&](std::string_view needle, std::string_view repl) {
    size_t pos = line.find(needle);
    if (pos == std::string::npos)
      return false;
    outLine = line.substr(0, pos) + std::string(repl) +
              line.substr(pos + needle.size());
    st.usedDpi = true;
    return true;
  };
  if (trimmed.rfind("if (!__nsx_mon_armed_", 0) == 0) {
    st.nextDisplayIsMonitor = true;
    return replacePrefix("if (!__nsx_mon_armed_",
                         "if (!nsx_dpi_fast_halted() && !__nsx_mon_armed_");
  }
  if (trimmed.rfind("if (__nsx_mon_armed_", 0) == 0) {
    return replacePrefix("if (__nsx_mon_armed_",
                         "if (!nsx_dpi_fast_halted() && __nsx_mon_armed_");
  }
  return false;
}

std::string rewriteDisplayOrWriteSpan(const std::vector<std::string> &lines,
                                      size_t &idx, std::string_view indent,
                                      bool isWrite, SvInstScanState &st) {
  SvCallSpan span;
  if (!collectSvSystemCallSpan(lines, idx, span))
    return lines[idx];
  idx = span.endIdx;
  st.usedDpi = true;
  if (isWrite)
    return formatWrappedSvTask(indent, 119U, span.stmt, "", span.trail);
  if (st.nextDisplayIsMonitor) {
    st.nextDisplayIsMonitor = false;
    return formatWrappedSvTask(indent, 109U, span.stmt, "", span.trail);
  }
  bool nextIsStop = false;
  std::string_view termComment;
  if (idx + 1U < lines.size() &&
      tryDetectSvTermLine(lines[idx + 1U], nextIsStop, termComment) &&
      commentMatchesFormattedTerm(termComment, st.currentMod, nextIsStop,
                                  st.fmtTerms)) {
    ++idx;
    return formatWrappedSvTask(indent, nextIsStop ? 115U : 102U, span.stmt,
                               nextIsStop ? "$stop;" : "$finish;", termComment);
  }
  return formatWrappedSvTask(indent, 100U, span.stmt, "", span.trail);
}

std::string instrumentFastSimUnitSv(const CoreProgram &prog,
                                    const std::string &svText) {
  std::vector<std::string> lines;
  std::istringstream iss(svText);
  std::string raw;
  while (std::getline(iss, raw))
    lines.push_back(std::move(raw));

  const auto fmtTerms = collectFormattedTermKeys(prog);
  SvInstScanState st{fmtTerms, "", false, false};
  std::ostringstream body;
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string &ln = lines[i];
    size_t firstNonWs = ln.find_first_not_of(" \t");
    std::string_view indent = (firstNonWs == std::string::npos)
                                  ? std::string_view{}
                                  : std::string_view(ln).substr(0, firstNonWs);
    std::string trimmed = trimAscii(ln);
    std::string modDecl = extractSvModuleDeclName(trimmed);
    if (!modDecl.empty())
      st.currentMod = std::move(modDecl);
    else if (trimmed.rfind("endmodule", 0) == 0)
      st.currentMod.clear();

    std::string monLine;
    bool isStop = false;
    std::string_view termComment;
    if (tryRewriteMonitorControlLine(ln, trimmed, st, monLine)) {
      body << monLine << "\n";
    } else if (trimmed.rfind("$write(", 0) == 0 ||
               trimmed.rfind("$display(", 0) == 0) {
      body << rewriteDisplayOrWriteSpan(lines, i, indent,
                                        trimmed.rfind("$write(", 0) == 0, st)
           << "\n";
    } else if (tryDetectSvTermLine(ln, isStop, termComment)) {
      st.usedDpi = true;
      body << formatWrappedSvTask(indent, isStop ? 115U : 102U, "",
                                  isStop ? "$stop;" : "$finish;", termComment)
           << "\n";
    } else {
      body << ln << "\n";
    }
  }
  if (!st.usedDpi)
    return svText;
  return "import \"DPI-C\" function bit nsx_dpi_fast_halted();\n"
         "import \"DPI-C\" function void nsx_dpi_fast_ev_open(input byte kind);\n"
         "import \"DPI-C\" function void nsx_dpi_fast_ev_close();\n\n" +
         body.str();
}

bool stageCompiledBinaryInPubDir(const fs::path &builtBin,
                                 const fs::path &pubDir, std::string &errOut) {
  std::error_code ec;
  fs::create_directories(pubDir, ec);
  if (ec) {
    errOut = "cannot create cache staging folder: " + ec.message();
    return false;
  }
  fs::path stagedBin = pubDir / kFastSimBinName;
  fs::rename(builtBin, stagedBin, ec);
  if (ec) {
    ec.clear();
    fs::copy_file(builtBin, stagedBin, fs::copy_options::overwrite_existing,
                  ec);
    if (ec) {
      errOut = "cannot stage compiled simulation binary: " + ec.message();
      return false;
    }
  }
  fs::path markerPath = pubDir / kFastSimReadyMarker;
  if (!writeTextFile(markerPath, "ok\n", errOut))
    return false;
#ifndef _WIN32
  if (::chmod(stagedBin.c_str(), S_IRWXU) != 0 ||
      ::chmod(markerPath.c_str(), S_IRUSR | S_IWUSR) != 0 ||
      ::chmod(pubDir.c_str(), S_IRWXU) != 0) {
    errOut = "cannot set private permissions on staged simulation cache entry";
    return false;
  }
#endif
  return true;
}

bool publishBuiltCacheBinary(const fs::path &stageDir,
                             const fs::path &entryDir, fs::path &binPathOut,
                             std::string &errOut) {
  fs::path pubDir = stageDir / "pub";
  if (!stageCompiledBinaryInPubDir(stageDir / "obj" / kFastSimBinName, pubDir,
                                   errOut)) {
    return false;
  }
  const fs::path cacheRoot = entryDir.parent_path();
#ifndef _WIN32
  if (!ensurePrivatePosixCacheDir(cacheRoot)) {
    errOut = "unsafe or inaccessible simulation cache directory: '" +
             cacheRoot.string() + "'";
    return false;
  }
#else
  std::error_code dirEc;
  fs::create_directories(cacheRoot, dirEc);
#endif
  std::error_code ec;
  fs::rename(pubDir, entryDir, ec);
  if (ec) {
    if (isFastSimCacheEntryReady(cacheRoot, entryDir.filename().string(),
                                 binPathOut)) {
      return true;
    }
    std::error_code rmEc;
    fs::remove_all(entryDir, rmEc);
    ec.clear();
    fs::rename(pubDir, entryDir, ec);
  }
  if (ec || !isFastSimCacheEntryReady(cacheRoot, entryDir.filename().string(),
                                      binPathOut)) {
    errOut = "cannot publish simulation cache directory '" +
             entryDir.string() + "'" + (ec ? (": " + ec.message()) : "");
    return false;
  }
  return true;
}

bool parseBracketedMeta(const std::string &msg, std::string &reqIdOut,
                        std::string &targetOut) {
  reqIdOut.clear();
  targetOut.clear();
  size_t lb = msg.find('[');
  size_t rb = (lb == std::string::npos) ? std::string::npos : msg.find(']', lb);
  if (lb != std::string::npos && rb != std::string::npos && rb > lb + 1U)
    reqIdOut = msg.substr(lb + 1U, rb - lb - 1U);
  size_t q1 = msg.find('\'');
  size_t q2 =
      (q1 == std::string::npos) ? std::string::npos : msg.find('\'', q1 + 1U);
  if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1U)
    targetOut = msg.substr(q1 + 1U, q2 - q1 - 1U);
  return !reqIdOut.empty();
}

bool tryConsumeRuntimeDiagnosticLine(uint64_t cycle, const std::string &clean,
                                     bool recordEvents,
                                     nsx::sim::SimRunResult &res,
                                     bool &sawMemHazardOut) {
  const size_t warnPos = clean.find("NSX runtime warning [");
  if (warnPos != std::string::npos &&
      clean.find("%Warning:") != std::string::npos) {
    std::string msg = clean.substr(warnPos);
    std::string reqId;
    std::string target;
    (void)parseBracketedMeta(msg, reqId, target);
    res.warnings.push_back(msg);
    if (recordEvents) {
      res.events.push_back(
          nsx::sim::SimEvent{cycle, "warning", reqId, target, msg});
    }
    return true;
  }

  const size_t errPos = clean.find("NSX runtime error [");
  if (errPos != std::string::npos &&
      clean.find("%Error:") != std::string::npos) {
    std::string msg = clean.substr(errPos);
    std::string reqId;
    std::string target;
    (void)parseBracketedMeta(msg, reqId, target);
    if (reqId == "NSX-5.3-032")
      sawMemHazardOut = true;
    res.errors.push_back(msg);
    if (recordEvents)
      res.events.push_back(nsx::sim::SimEvent{cycle, "error", reqId, target, msg});
    return true;
  }

  return !clean.empty() && clean.front() == '[' &&
         clean.find("] %Fatal:") != std::string::npos;
}

void processSingleCapturedLine(uint64_t cycle, std::string_view lineView,
                               bool hasNewline, bool recordEvents,
                               nsx::sim::SimRunResult &res,
                               bool &sawMemHazardOut) {
  std::string clean(lineView);
  if (!clean.empty() && clean.back() == '\r')
    clean.pop_back();
  if (tryConsumeRuntimeDiagnosticLine(cycle, clean, recordEvents, res,
                                      sawMemHazardOut)) {
    return;
  }

  res.stdoutText.append(lineView.data(), lineView.size());
  if (hasNewline)
    res.stdoutText.push_back('\n');
  if (recordEvents && (!lineView.empty() || hasNewline)) {
    std::string evText(lineView);
    if (hasNewline)
      evText.push_back('\n');
    res.events.push_back(nsx::sim::SimEvent{
        cycle, hasNewline ? "display" : "write", "", "", std::move(evText)});
  }
}

std::string normalizeCapturedCrlf(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '\r' && i + 1U < raw.size() && raw[i + 1U] == '\n')
      continue;
    out.push_back(raw[i]);
  }
  return out;
}

void processFramedTaskEvent(uint64_t cycle, char kindCode,
                            std::string_view rawPayload, bool recordEvents,
                            nsx::sim::SimRunResult &res) {
  std::string text = normalizeCapturedCrlf(rawPayload);
  res.stdoutText.append(text);
  if (!recordEvents)
    return;
  std::string kindStr = "display";
  if (kindCode == 'w')
    kindStr = "write";
  else if (kindCode == 'm')
    kindStr = "monitor";
  else if (kindCode == 'f')
    kindStr = "finish";
  else if (kindCode == 's')
    kindStr = "stop";
  if ((kindCode == 'f' || kindCode == 's') && !text.empty() &&
      text.back() == '\n') {
    text.pop_back();
  }
  res.events.push_back(
      nsx::sim::SimEvent{cycle, std::move(kindStr), "", "", std::move(text)});
}

void processUnframedStdoutSegment(uint64_t cycle, std::string_view chunk,
                                  bool recordEvents,
                                  nsx::sim::SimRunResult &res,
                                  bool &sawMemHazardOut) {
  size_t pos = 0;
  while (pos < chunk.size()) {
    size_t nl = chunk.find('\n', pos);
    if (nl == std::string_view::npos) {
      processSingleCapturedLine(cycle, chunk.substr(pos), false, recordEvents,
                                res, sawMemHazardOut);
      break;
    }
    processSingleCapturedLine(cycle, chunk.substr(pos, nl - pos), true,
                              recordEvents, res, sawMemHazardOut);
    pos = nl + 1U;
  }
}

void processCycleStdoutSegment(uint64_t cycle, std::string_view chunk,
                               bool recordEvents, nsx::sim::SimRunResult &res,
                               bool &sawMemHazardOut) {
  size_t pos = 0;
  while (pos < chunk.size()) {
    size_t openPos = chunk.find('\x1d', pos);
    if (openPos == std::string_view::npos) {
      processUnframedStdoutSegment(cycle, chunk.substr(pos), recordEvents, res,
                                   sawMemHazardOut);
      break;
    }
    if (openPos > pos) {
      processUnframedStdoutSegment(cycle, chunk.substr(pos, openPos - pos),
                                   recordEvents, res, sawMemHazardOut);
    }
    if (openPos + 2U >= chunk.size() || chunk[openPos + 2U] != '\x02')
      break;
    size_t closePos = chunk.find('\x03', openPos + 3U);
    if (closePos == std::string_view::npos)
      break;
    processFramedTaskEvent(
        cycle, chunk[openPos + 1U],
        chunk.substr(openPos + 3U, closePos - (openPos + 3U)), recordEvents,
        res);
    pos = closePos + 1U;
  }
}

bool tryConsumePendingDriveSegment(std::string_view fullView, size_t afterMark,
                                   uint64_t &curCycle, size_t &nextPosOut,
                                   std::string_view &driveChunkOut) {
  size_t resolveMark = fullView.find("\x1e=", afterMark);
  if (resolveMark == std::string_view::npos)
    return false;
  size_t endResolve = fullView.find('\x1f', resolveMark + 2U);
  if (endResolve == std::string_view::npos)
    return false;
  uint64_t resolvedCyc = curCycle;
  if (nsx::sim::parseSimUint64(
          fullView.substr(resolveMark + 2U, endResolve - (resolveMark + 2U)),
          resolvedCyc)) {
    curCycle = resolvedCyc;
  }
  driveChunkOut = fullView.substr(afterMark, resolveMark - afterMark);
  nextPosOut = endResolve + 1U;
  return true;
}

void parseCapturedHarnessStdout(const std::string &rawStdout, bool recordEvents,
                                nsx::sim::SimRunResult &res,
                                bool &sawMemHazardOut) {
  const std::string_view fullView(rawStdout);
  uint64_t curCycle = 0;
  size_t pos = 0;
  while (pos < fullView.size()) {
    size_t mark = fullView.find('\x1e', pos);
    if (mark == std::string_view::npos) {
      processCycleStdoutSegment(curCycle, fullView.substr(pos), recordEvents,
                                res, sawMemHazardOut);
      break;
    }
    if (mark > pos) {
      processCycleStdoutSegment(curCycle, fullView.substr(pos, mark - pos),
                                recordEvents, res, sawMemHazardOut);
    }
    size_t endMark = fullView.find('\x1f', mark + 1U);
    if (endMark == std::string_view::npos)
      break;
    std::string_view tag = fullView.substr(mark + 1U, endMark - mark - 1U);
    std::string_view driveChunk;
    size_t nextPos = endMark + 1U;
    if (tag == "?" && tryConsumePendingDriveSegment(
                          fullView, endMark + 1U, curCycle, nextPos,
                          driveChunk)) {
      processCycleStdoutSegment(curCycle, driveChunk, recordEvents, res,
                                sawMemHazardOut);
      pos = nextPos;
      continue;
    }
    uint64_t parsedCyc = 0;
    if (nsx::sim::parseSimUint64(tag, parsedCyc))
      curCycle = parsedCyc;
    pos = nextPos;
  }
}

void finalizeTerminationEvent(const CoreModule &mod,
                              nsx::sim::SimRunResult &res) {
  (void)mod;
  const bool isFinish = (res.stopReason == nsx::sim::SimStopReason::Finish);
  const bool isStop = (res.stopReason == nsx::sim::SimStopReason::Stop);
  if (!isFinish && !isStop)
    return;
  const std::string wantKind = isFinish ? "finish" : "stop";
  const bool alreadyRecorded =
      std::any_of(res.events.begin(), res.events.end(),
                  [&](const nsx::sim::SimEvent &ev) {
                    return ev.kind == wantKind;
                  });
  if (!alreadyRecorded) {
    res.events.push_back(
        nsx::sim::SimEvent{res.cyclesExecuted, wantKind, "", "", ""});
  }
}

nsx::sim::SimStopReason decodeStopReasonToken(const std::string &tok,
                                              bool sawMemHazard) {
  if (sawMemHazard)
    return nsx::sim::SimStopReason::MemHazard;
  if (tok == "finish")
    return nsx::sim::SimStopReason::Finish;
  if (tok == "stop")
    return nsx::sim::SimStopReason::Stop;
  if (tok == "stimulus_done")
    return nsx::sim::SimStopReason::StimulusDone;
  return nsx::sim::SimStopReason::MaxCycles;
}

bool readSignalRecordLine(std::istringstream &ls, std::string &nameOut,
                          nsx::sim::Vec4 &vecOut) {
  unsigned width = 1;
  size_t nw = 0;
  if (!(ls >> nameOut >> width >> nw))
    return false;
  std::vector<uint32_t> words(nw, 0U);
  for (size_t i = 0; i < nw; ++i) {
    if (!(ls >> std::hex >> words[i] >> std::dec))
      return false;
  }
  vecOut = unpackWordsToVec4(width, words);
  return true;
}

bool parseHarnessResultFile(const fs::path &resultPath, bool sawMemHazard,
                            nsx::sim::SimRunResult &res, std::string &errOut) {
  std::string text;
  if (!readTextFile(resultPath, text, errOut))
    return false;

  std::istringstream iss(text);
  std::string line;
  std::unordered_map<std::string, nsx::sim::Vec4> *activeBatch = nullptr;
  size_t remainingInBatch = 0;
  while (std::getline(iss, line)) {
    if (line.empty())
      continue;
    std::istringstream ls(line);
    std::string tag;
    ls >> tag;
    if (tag == "STOP_REASON") {
      std::string tok;
      ls >> tok;
      res.stopReason = decodeStopReasonToken(tok, sawMemHazard);
    } else if (tag == "CYCLES") {
      ls >> res.cyclesExecuted;
    } else if (tag == "FINAL") {
      std::string sig;
      nsx::sim::Vec4 val;
      if (readSignalRecordLine(ls, sig, val))
        res.finalSamples[std::move(sig)] = std::move(val);
    } else if (tag == "BATCH") {
      ls >> remainingInBatch;
      res.scriptedSamples.emplace_back();
      activeBatch = &res.scriptedSamples.back();
    } else if (tag == "SAMPLE" && activeBatch != nullptr &&
               remainingInBatch > 0U) {
      std::string sig;
      nsx::sim::Vec4 val;
      if (readSignalRecordLine(ls, sig, val)) {
        (*activeBatch)[std::move(sig)] = std::move(val);
        --remainingInBatch;
      }
    }
  }
  return true;
}

std::string lookupFsmLabel(const std::vector<std::string> &names,
                           const nsx::sim::Vec4 &v) {
  auto u = v.toUint64();
  if (!u.has_value() || *u >= names.size())
    return "X";
  return names[static_cast<size_t>(*u)];
}

void appendJsonWaveTraceStep(
    nsx::sim::SimTraceData &trace, bool synthClk,
    const std::unordered_map<std::string, nsx::sim::Vec4> &stepMap) {
  const uint64_t stepIdx = trace.numCycles++;
  trace.syntheticTopClockSteps.push_back(synthClk);
  nsx::sim::SimCycleControlSnapshot ctrlSnap;
  ctrlSnap.cycle = stepIdx;
  for (auto &sig : trace.signals) {
    nsx::sim::Vec4 v = nsx::sim::Vec4::allZero(sig.width);
    auto it = stepMap.find(sig.name);
    if (it != stepMap.end())
      v = it->second.resizeUnsigned(sig.width);
    if (synthClk && sig.kind == "clock")
      v = nsx::sim::Vec4::fromBool(trace.clockRisingEdge);
    sig.cycleBinValues.push_back(v.toBinString());
    sig.cycleHexValues.push_back(v.toHexString());
    if (sig.kind == "fsm")
      sig.cycleStateNames.push_back(lookupFsmLabel(sig.fsmEnum, v));
    if (sig.isControl && v.truth() == nsx::sim::Bit4::B1) {
      sig.firedCycles.push_back(stepIdx);
      ctrlSnap.firedControls.push_back(sig.displayName);
    }
  }
  trace.cycleControls.push_back(std::move(ctrlSnap));
}

bool populateJsonWaveTrace(const CoreModule &mod, const fs::path &waveTracePath,
                           nsx::sim::SimRunResult &res, std::string &errOut) {
  std::string raw;
  if (!readTextFile(waveTracePath, raw, errOut))
    return false;

  nsx::sim::SimConfig protoCfg;
  protoCfg.maxCycles = 0;
  protoCfg.resetCycles = 0;
  protoCfg.recordWaveform = true;
  protoCfg.enableRuntimeChecks = false;
  protoCfg.executeSimTasks = false;
  nsx::sim::SimEngine proto(mod, protoCfg);
  res.trace = proto.finalizeResult().trace;

  std::istringstream iss(raw);
  std::string line;
  std::unordered_map<std::string, nsx::sim::Vec4> stepMap;
  size_t remaining = 0;
  bool synthClk = false;
  while (std::getline(iss, line)) {
    if (line.empty())
      continue;
    std::istringstream ls(line);
    std::string tag;
    ls >> tag;
    if (tag == "STEP") {
      int synthInt = 0;
      ls >> synthInt >> remaining;
      synthClk = (synthInt != 0);
      stepMap.clear();
      if (remaining == 0U)
        appendJsonWaveTraceStep(res.trace, synthClk, stepMap);
    } else if (tag == "SIG" && remaining > 0U) {
      std::string sig;
      nsx::sim::Vec4 val;
      if (readSignalRecordLine(ls, sig, val)) {
        stepMap[std::move(sig)] = std::move(val);
        if (--remaining == 0U) {
          appendJsonWaveTraceStep(res.trace, synthClk, stepMap);
          stepMap.clear();
        }
      }
    }
  }
  return true;
}

} // namespace

FastSimScopedDir::~FastSimScopedDir() {
  if (!dir.empty()) {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
}

bool FastSimScopedDir::createTemp(const char *prefix, std::string &errOut) {
  llvm::SmallString<128> created;
  std::error_code ec = llvm::sys::fs::createUniqueDirectory(prefix, created);
  if (ec) {
    errOut = "failed creating temporary directory: " + ec.message();
    return false;
  }
  dir = fs::path(std::string(created.str()));
  return true;
}

bool FastSimScopedDir::createInParent(const fs::path &parentDir,
                                      const std::string &leafPrefix,
                                      std::string &errOut) {
#ifndef _WIN32
  if (!ensurePrivatePosixCacheDir(parentDir)) {
    errOut = "unsafe or inaccessible cache directory '" + parentDir.string() +
             "'";
    return false;
  }
#else
  std::error_code initEc;
  fs::create_directories(parentDir, initEc);
  if (initEc) {
    errOut = "cannot create cache directory '" + parentDir.string() +
             "': " + initEc.message();
    return false;
  }
#endif
  std::error_code ec;
  for (unsigned attempt = 0; attempt < 32U; ++attempt) {
    const uint64_t seq =
        g_stagingCounter.fetch_add(1U, std::memory_order_relaxed);
    const auto nowTicks =
        std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path cand = parentDir / (leafPrefix + "-" + std::to_string(nowTicks) +
                                 "-" + std::to_string(seq));
    if (fs::create_directory(cand, ec) && !ec) {
#ifndef _WIN32
      (void)::chmod(cand.c_str(), S_IRWXU);
#endif
      dir = std::move(cand);
      return true;
    }
    ec.clear();
  }
  errOut = "failed creating unique staging directory under '" +
           parentDir.string() + "'";
  return false;
}

namespace {

bool resolveEffectiveFirtoolForFastSim(const fs::path &callerCwd,
                                       const std::string &nsxcExe,
                                       std::string &firtoolOut,
                                       std::string &errOut) {
  if (const char *envFt = std::getenv("NSX_FIRTOOL");
      envFt != nullptr && envFt[0] != '\0') {
    fs::path fp = resolveAgainstCallerCwd(callerCwd, envFt);
    if (!isExecutableRegularFile(fp.string())) {
      errOut = "NSX_FIRTOOL executable not found or not executable: '" +
               std::string(envFt) + "'";
      return false;
    }
    firtoolOut = canonicalNativePath(fp);
    return true;
  }

  const std::array<fs::path, 2> nsxcBases = {
      fs::path(canonicalNativePath(fs::path(nsxcExe))), fs::path(nsxcExe)};
  for (const fs::path &nsxcBase : nsxcBases) {
    fs::path sibling = nsxcBase.parent_path() / kFastSimFirtoolName;
    if (isExecutableRegularFile(sibling.string())) {
      firtoolOut = canonicalNativePath(sibling);
      return true;
    }
  }
  if (auto found = llvm::sys::findProgramByName("firtool")) {
    if (isExecutableRegularFile(*found)) {
      firtoolOut = canonicalNativePath(fs::path(*found));
      return true;
    }
  }
#ifdef NSX_DEFAULT_FIRTOOL
  if (isExecutableRegularFile(NSX_DEFAULT_FIRTOOL)) {
    firtoolOut = canonicalNativePath(fs::path(NSX_DEFAULT_FIRTOOL));
    return true;
  }
#endif
  errOut = "could not locate 'firtool' executable required for --fast "
           "(install CIRCT firtool or set NSX_FIRTOOL)";
  return false;
}

} // namespace

// @req CLI-1.5-009
bool resolveFastSimToolchain(const char *argv0, const fs::path &callerCwd,
                             const std::string &verilatorOverride,
                             FastSimToolchain &out, std::string &errOut) {
  out = FastSimToolchain{};
  if (!verilatorOverride.empty()) {
    fs::path vp = resolveAgainstCallerCwd(callerCwd, verilatorOverride);
    if (!isExecutableRegularFile(vp.string())) {
      errOut = "specified --verilator executable not found or not executable: '" +
               verilatorOverride + "'";
      return false;
    }
    out.verilatorExe = canonicalNativePath(vp);
  } else if (const char *envV = std::getenv("NSX_VERILATOR");
             envV != nullptr && envV[0] != '\0') {
    fs::path vp = resolveAgainstCallerCwd(callerCwd, envV);
    if (!isExecutableRegularFile(vp.string())) {
      errOut = "NSX_VERILATOR executable not found or not executable: '" +
               std::string(envV) + "'";
      return false;
    }
    out.verilatorExe = canonicalNativePath(vp);
  } else if (auto found = llvm::sys::findProgramByName("verilator")) {
    out.verilatorExe = canonicalNativePath(fs::path(*found));
  } else {
    errOut = "could not locate 'verilator' executable on PATH for --fast "
             "(install Verilator or pass --verilator PATH)";
    return false;
  }

  std::string nsxc = findNsxcExecutable(argv0);
  if (nsxc.empty()) {
    errOut = "could not locate 'nsxc' executable required for --fast";
    return false;
  }
  fs::path nsxcPath = resolveAgainstCallerCwd(callerCwd, nsxc);
  if (!isExecutableRegularFile(nsxcPath.string())) {
    errOut = "located 'nsxc' path is not executable: '" + nsxcPath.string() +
             "'";
    return false;
  }
  out.nsxcExe = canonicalNativePath(nsxcPath);
  return resolveEffectiveFirtoolForFastSim(callerCwd, out.nsxcExe,
                                           out.firtoolExe, errOut);
}

// @req CLI-1.0-008
// @req CLI-1.5-009
fs::path resolveFastSimCacheRoot(const fs::path &preferredBaseDir,
                                 bool hasManifest) {
  fs::path primary = preferredBaseDir / "target" / ".cache" / "fast-sim";
  if (hasManifest) {
#ifndef _WIN32
    (void)ensurePrivatePosixCacheDir(primary);
#endif
    return primary;
  }
#ifndef _WIN32
  if (isSafeDirectPrimaryBasePosix(preferredBaseDir) &&
      ensurePrivatePosixCacheDir(primary)) {
    return primary;
  }
#else
  std::error_code ec;
  fs::create_directories(primary, ec);
  if (!ec && fs::is_directory(primary, ec))
    return primary;
#endif
  return resolvePrivateFallbackCacheRoot(primary);
}

bool validateAndNormalizeFastStimulus(const CoreModule &mod,
                                      std::string_view stimText,
                                      std::string &normalizedOut,
                                      bool &requiresFourStateOut,
                                      std::string &errOut) {
  requiresFourStateOut = false;
  std::unordered_map<std::string, unsigned> inWidths;
  for (const auto &p : mod.ports) {
    if (p.dir == CorePort::Dir::Input || p.dir == CorePort::Dir::Inout)
      inWidths[p.name] = std::max(1U, p.width);
  }

  std::istringstream iss{std::string(stimText)};
  std::ostringstream norm;
  std::string rawLine;
  unsigned lineNo = 0;
  while (std::getline(iss, rawLine)) {
    ++lineNo;
    std::string line = stripStimCommentText(std::move(rawLine));
    if (line.empty())
      continue;
    std::istringstream ls(line);
    std::string cmd;
    ls >> cmd;
    if (cmd == "reset_on") {
      norm << "RESET 1\n";
    } else if (cmd == "reset_off") {
      norm << "RESET 0\n";
    } else if (cmd == "tick") {
      if (!normalizeStimTickCmd(ls, lineNo, norm, errOut))
        return false;
    } else if (cmd == "drive") {
      StimDriveParseCtx dctx{lineNo, inWidths, requiresFourStateOut};
      if (!normalizeStimDriveCmd(ls, dctx, norm, errOut))
        return false;
    } else if (cmd == "sample") {
      normalizeStimSampleCmd(ls, mod, norm);
    } else {
      errOut = "stimulus line " + std::to_string(lineNo) +
               ": unknown command '" + cmd + "'";
      return false;
    }
  }
  normalizedOut = requiresFourStateOut ? std::string{} : norm.str();
  return true;
}

// @req CLI-1.5-009
bool compileSharedFastSimUnitSv(const FastSimBuildContext &bctx,
                                const fs::path &svOutPath,
                                std::string &errOut) {
  std::vector<std::string> args;
  buildNsxcSimCodegenArgs(bctx, svOutPath, args);
  fs::path logDir = svOutPath.parent_path();
  fs::path outLog = logDir / "nsxc_fast_out.log";
  fs::path errLog = logDir / "nsxc_fast_err.log";
  std::string execErr;
  int rc =
      executeProgramCaptured(bctx.toolchain->nsxcExe, args, outLog, errLog, execErr);
  if (rc != 0) {
    std::string detail = readFailureDiagLogs(outLog, errLog);
    errOut = "nsxc SystemVerilog generation failed for --fast" +
             formatSubprocessFailureDetail(detail, execErr, ":\n");
    return false;
  }
  if (bctx.feRes != nullptr) {
    std::string rawSv;
    if (!readTextFile(svOutPath, rawSv, errOut))
      return false;
    std::string instSv = instrumentFastSimUnitSv(bctx.feRes->program, rawSv);
    if (instSv != rawSv && !writeTextFile(svOutPath, instSv, errOut))
      return false;
  }
  return true;
}

// @req CLI-1.5-009
std::string computeFastSimModuleCacheKey(const FastSimBuildContext &bctx,
                                         const CoreModule &mod,
                                         std::string &errOut) {
  llvm::SHA256 sha;
  hashTaggedField(sha, "schema", kFastSimCacheSchema);
  hashTaggedField(sha, "nsx_ver", nsx::getNsxVersionString());
  hashExecutableIdentity(sha, "nsxc", bctx.toolchain->nsxcExe);
  hashExecutableIdentity(sha, "firtool", bctx.toolchain->firtoolExe);
  hashExecutableIdentity(sha, "verilator", bctx.toolchain->verilatorExe);
  hashTaggedField(sha, "top_mod", mod.name);
  hashCompileConfiguration(sha, *bctx.feOpts);

  for (const auto &src : *bctx.compileSources) {
    if (!hashDiskFileContents(sha, "src", bctx.compileBaseDir, src, errOut))
      return "";
  }
  if (!hashSortedFileSet(sha, "inc", bctx.compileBaseDir,
                         bctx.feRes->includedFiles, errOut) ||
      !hashSortedFileSet(sha, "mem", bctx.compileBaseDir,
                         bctx.feRes->readMemFiles, errOut)) {
    return "";
  }
  return sha256DigestToHex(sha.final());
}

bool isFastSimCacheEntryReady(const fs::path &cacheRootDir,
                              const std::string &cacheKey,
                              fs::path &binPathOut) {
  if (!isValidFastSimCacheKey(cacheKey))
    return false;
  fs::path entryDir = cacheRootDir / cacheKey;
  fs::path marker = entryDir / kFastSimReadyMarker;
  fs::path binPath = entryDir / kFastSimBinName;
#ifndef _WIN32
  if (!isSafePosixOwnedMode(cacheRootDir, true, true) ||
      !isSafePosixOwnedMode(entryDir, true, true) ||
      !isSafePosixOwnedMode(marker, false, false) ||
      !isSafePosixOwnedMode(binPath, false, true)) {
    return false;
  }
#endif
  std::error_code ec;
  if (!fs::is_regular_file(marker, ec) || ec)
    return false;
  if (!isExecutableRegularFile(binPath.string()))
    return false;
  binPathOut = std::move(binPath);
  return true;
}

// @req CLI-1.5-009
bool ensureFastSimModuleBinary(const FastSimBuildContext &bctx,
                               const CoreModule &mod,
                               const std::string &cacheKey,
                               fs::path &binPathOut, std::string &errOut) {
  if (isFastSimCacheEntryReady(bctx.cacheRootDir, cacheKey, binPathOut))
    return true;

  FastSimScopedDir stage;
  if (!stage.createInParent(bctx.cacheRootDir,
                            ".build-" + cacheKey.substr(0, 12U), errOut)) {
    return false;
  }

  fs::path svPath = bctx.precompiledSvPath;
  if (svPath.empty()) {
    svPath = stage.dir / "unit.sv";
    if (!compileSharedFastSimUnitSv(bctx, svPath, errOut))
      return false;
  }

  VerilatorSignalMap vmap;
  if (!runVerilatorHeaderGen(bctx, mod, svPath, stage.dir, vmap, errOut))
    return false;

  fs::path mainCppPath = stage.dir / "sim_main.cpp";
  std::string harnessCpp = generateVerilatorHarnessCpp(mod, vmap);
  if (!writeTextFile(mainCppPath, harnessCpp, errOut))
    return false;

  if (!runVerilatorExeBuild(bctx, mod, svPath, stage.dir, mainCppPath, errOut))
    return false;

  return publishBuiltCacheBinary(stage.dir, bctx.cacheRootDir / cacheKey,
                                 binPathOut, errOut);
}

namespace {

bool writePayloadCreatingParents(const fs::path &targetPath,
                                 const std::string &payload,
                                 std::string &errOut) {
  if (targetPath.has_parent_path()) {
    std::error_code ec;
    fs::create_directories(targetPath.parent_path(), ec);
  }
  return writeTextFile(targetPath, payload, errOut);
}

bool finalizeFastWaveOutputs(const CoreModule &mod,
                             const FastSimRunRequest &req,
                             const fs::path &stagedVcd,
                             const fs::path &waveTraceFile,
                             FastSimExecutionOutput &out,
                             std::string &errOut) {
  if (!req.emitWave)
    return true;
  if (req.waveFmt == nsx::sim::SimWaveFormat::Vcd) {
    std::string vcdPayload;
    if (!readTextFile(stagedVcd, vcdPayload, errOut))
      return false;
    return writePayloadCreatingParents(req.waveAbsPath, vcdPayload, errOut);
  }
  if (!populateJsonWaveTrace(mod, waveTraceFile, out.result, errOut))
    return false;
  out.jsonWavePayload = nsx::sim::renderSimWaveformJson(mod, out.result);
  return writePayloadCreatingParents(req.waveAbsPath, out.jsonWavePayload,
                                     errOut);
}

bool verifySafeCachedBinaryPath(const fs::path &binPath, std::string &errOut) {
#ifndef _WIN32
  const fs::path entryDir = binPath.parent_path();
  const fs::path rootDir = entryDir.parent_path();
  if (!isSafePosixOwnedMode(rootDir, true, true) ||
      !isSafePosixOwnedMode(entryDir, true, true) ||
      !isSafePosixOwnedMode(binPath, false, true)) {
    errOut = "refusing to execute unsafe cached simulation binary: '" +
             binPath.string() + "'";
    return false;
  }
#else
  (void)binPath;
  (void)errOut;
#endif
  return true;
}

} // namespace

// @req CLI-1.5-009
bool runFastSimBinarySession(const fs::path &binPath, const CoreModule &mod,
                             const FastSimRunRequest &req,
                             FastSimExecutionOutput &out, std::string &errOut) {
  out = FastSimExecutionOutput{};
  out.result.moduleName = mod.name;
  if (!verifySafeCachedBinaryPath(binPath, errOut))
    return false;

  FastSimScopedDir runTmp;
  if (!runTmp.createTemp("nsx_fast_run", errOut))
    return false;

  fs::path resultPath = runTmp.dir / "result.txt";
  fs::path outLog = runTmp.dir / "stdout.log";
  fs::path errLog = runTmp.dir / "stderr.log";
  fs::path stagedVcd = runTmp.dir / "wave.vcd";
  fs::path waveTraceFile = runTmp.dir / "wave_trace.txt";
  std::vector<std::string> args = {
      binPath.string(),
      "--max-cycles",
      std::to_string(req.maxCycles),
      "--reset-cycles",
      std::to_string(req.resetCycles),
      "--result",
      resultPath.string(),
  };

  if (req.hasStimulus) {
    fs::path stimFile = runTmp.dir / "norm.stim";
    if (!writeTextFile(stimFile, req.normalizedStim, errOut))
      return false;
    args.emplace_back("--stim");
    args.push_back(stimFile.string());
  }

  const bool wantVcd =
      req.emitWave && (req.waveFmt == nsx::sim::SimWaveFormat::Vcd);
  const bool wantJsonWave =
      req.emitWave && (req.waveFmt == nsx::sim::SimWaveFormat::Json);
  if (wantVcd) {
    args.emplace_back("--vcd");
    args.push_back(stagedVcd.string());
  }
  if (wantJsonWave) {
    args.emplace_back("--wave-trace");
    args.push_back(waveTraceFile.string());
  }
  const bool markCycles = req.needStructuredEvents || wantJsonWave;
  if (markCycles)
    args.emplace_back("--mark-cycles");

  std::string execErr;
  int rc =
      executeProgramCaptured(binPath.string(), args, outLog, errLog, execErr);
  if (rc != 0) {
    std::string detail = readFailureDiagLogs(outLog, errLog);
    errOut = "fast simulation harness execution failed for module '" +
             mod.name + "'" +
             formatSubprocessFailureDetail(detail, execErr, ": ");
    return false;
  }

  std::string rawStdout;
  if (!readTextFile(outLog, rawStdout, errOut))
    return false;
  bool sawMemHazard = false;
  parseCapturedHarnessStdout(rawStdout, markCycles, out.result, sawMemHazard);
  if (!parseHarnessResultFile(resultPath, sawMemHazard, out.result, errOut))
    return false;
  if (markCycles)
    finalizeTerminationEvent(mod, out.result);
  return finalizeFastWaveOutputs(mod, req, stagedVcd, waveTraceFile, out,
                                 errOut);
}

} // namespace nsx::cli
