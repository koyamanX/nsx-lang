// SPDX-License-Identifier: Apache-2.0
#include "nsx/Conversion/NSXToCIRCT/LowerNSXToCIRCT.h"
#include "nsx/Dialect/NSX/NSXDialect.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Lexer.h"
#include "nsx/Frontend/MLIRGen.h"
#include "nsx/Frontend/Parser.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Sema.h"
#include "nsx/Frontend/TraceGen.h"

#include "circt/Dialect/Comb/CombDialect.h"
#include "circt/Dialect/HW/HWDialect.h"
#include "circt/Dialect/Seq/SeqDialect.h"

#include "mlir/IR/AsmState.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Pass/PassManager.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace nsx::fe;

namespace {

void printHelp() {
  std::cout
      << "Usage: nsxc [OPTIONS] FILE...\n\n"
      << "Options:\n"
      << "  --output FILE                Output SystemVerilog file path\n"
      << "  --check                      Run syntax and semantic checks only\n"
      << "  -E                           Run preprocessor only and emit preprocessed source\n"
      << "  -I DIR                       Add preprocessor include search directory\n"
      << "  -D NAME[=VALUE]              Define preprocessor macro (default VALUE: 1)\n"
      << "  -U NAME                      Undefine preprocessor macro\n"
      << "  --clock-edge rising|falling  Active clock edge (default: rising)\n"
      << "  --reset-polarity active-high|active-low  Reset polarity (default: active-high)\n"
      << "  --reset-mode async|sync      Reset mode (default: async)\n"
      << "  --clock-name NAME            Implicit clock port name (default: m_clock)\n"
      << "  --reset-name NAME            Implicit reset port name (default: p_reset)\n"
      << "  --top NAME                   Top module name for --emit-core-ir/--emit-trace\n"
      << "  --target synth|sim           Compilation target mode (default: synth)\n"
      << "  --emit-core-ir FILE          Emit finalized CoreIR JSON\n"
      << "  --emit-mlir FILE             Emit pre-lowering NSX MLIR\n"
      << "  --emit-hw-mlir FILE          Emit lowered CIRCT HW/Comb/Seq MLIR\n"
      << "  --emit-trace FILE            Emit requirement traceability JSON\n"
      << "  --diagnostics-json FILE      Write diagnostics JSON array\n"
      << "  --firtool PATH               Path to firtool executable\n"
      << "  --help                       Show this help message\n"
      << "  --version                    Show version information\n";
}

bool writeTextFile(const std::string &path, const std::string &content,
                   std::string &errOut) {
  std::ofstream os(path, std::ios::binary | std::ios::trunc);
  if (!os) {
    errOut = "cannot open file for writing: " + path;
    return false;
  }
  os.write(content.data(), static_cast<std::streamsize>(content.size()));
  if (!os) {
    errOut = "failed writing file: " + path;
    return false;
  }
  return true;
}

bool readTextFile(const std::string &path, std::string &out,
                  std::string &errOut) {
  std::ifstream is(path, std::ios::binary);
  if (!is) {
    errOut = "cannot open input file: " + path;
    return false;
  }
  std::ostringstream ss;
  ss << is.rdbuf();
  out = ss.str();
  return true;
}

bool isValidIdentifier(const std::string &s) {
  if (s.empty())
    return false;
  unsigned char c0 = static_cast<unsigned char>(s[0]);
  if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z')))
    return false;
  for (size_t i = 1; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_'))
      return false;
  }
  return s.find("__") == std::string::npos && !isReservedWord271(s);
}

std::string findFirtool(const std::string &overridePath) {
  if (!overridePath.empty())
    return overridePath;
  if (auto found = llvm::sys::findProgramByName("firtool"))
    return *found;
#ifdef NSX_DEFAULT_FIRTOOL
  if (llvm::sys::fs::exists(NSX_DEFAULT_FIRTOOL))
    return NSX_DEFAULT_FIRTOOL;
#endif
  return "";
}

} // namespace

int main(int argc, char **argv) {
  CompileConfig config;
  PreprocessorOptions ppOpts;
  std::string outputPath;
  bool hasOutputFlag = false;
  bool checkOnly = false;
  bool preprocessOnly = false;
  bool usedClockResetFlag = false;
  bool usedResetPolarityFlag = false;
  bool usedCustomClkRstNames = false;
  bool usedTargetFlag = false;
  bool usedTopFlag = false;
  bool usedEmitFlag = false;
  std::string topName;
  std::string emitCoreIRPath;
  std::string emitMLIRPath;
  std::string emitHWMLIRPath;
  std::string emitTracePath;
  std::string diagJsonPath;
  std::string firtoolOverride;
  std::vector<std::string> inputFiles;

  auto needArg = [&](int &i, const std::string &opt) -> const char * {
    if (i + 1 >= argc) {
      std::cerr << "nsxc: option '" << opt << "' requires an argument\n";
      return nullptr;
    }
    return argv[++i];
  };

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--help") {
      // @req CLI-2.0-010
      // @req CLI-3.0-003
      printHelp();
      return 0;
    }
    if (arg == "--version") {
      // @req CLI-2.0-010
      std::cout << "nsxc 0.1.0\n";
      return 0;
    }
    if (arg == "--check") {
      // @req CLI-2.0-003
      checkOnly = true;
    } else if (arg == "-E") {
      // @req CLI-2.0-004
      preprocessOnly = true;
    } else if (arg == "-I") {
      // @req CLI-2.0-005
      const char *v = needArg(i, arg);
      if (!v) return 1;
      ppOpts.includeDirs.emplace_back(v);
    } else if (arg.rfind("-I", 0) == 0 && arg.size() > 2) {
      ppOpts.includeDirs.emplace_back(arg.substr(2));
    } else if (arg == "-D") {
      // @req CLI-2.0-005
      const char *v = needArg(i, arg);
      if (!v) return 1;
      std::string def(v);
      size_t eq = def.find('=');
      if (eq == std::string::npos)
        ppOpts.defines.emplace_back(def, "1");
      else
        ppOpts.defines.emplace_back(def.substr(0, eq), def.substr(eq + 1));
    } else if (arg.rfind("-D", 0) == 0 && arg.size() > 2) {
      std::string def = arg.substr(2);
      size_t eq = def.find('=');
      if (eq == std::string::npos)
        ppOpts.defines.emplace_back(def, "1");
      else
        ppOpts.defines.emplace_back(def.substr(0, eq), def.substr(eq + 1));
    } else if (arg == "-U") {
      // @req CLI-2.0-005
      const char *v = needArg(i, arg);
      if (!v) return 1;
      ppOpts.undefs.emplace_back(v);
    } else if (arg.rfind("-U", 0) == 0 && arg.size() > 2) {
      ppOpts.undefs.emplace_back(arg.substr(2));
    } else if (arg == "--output") {
      // @req CLI-2.0-002
      const char *v = needArg(i, arg);
      if (!v) return 1;
      outputPath = v;
      hasOutputFlag = true;
    } else if (arg == "--clock-edge") {
      // @req CLI-2.0-008
      // @req NSX-6.1-013
      usedClockResetFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      if (std::string(v) == "rising")
        config.clockEdge = ClockEdge::Rising;
      else if (std::string(v) == "falling")
        config.clockEdge = ClockEdge::Falling;
      else {
        std::cerr << "nsxc: invalid --clock-edge '" << v << "'\n";
        return 1;
      }
    } else if (arg == "--reset-polarity") {
      // @req CLI-2.0-008
      // @req NSX-6.1-006
      usedClockResetFlag = true;
      usedResetPolarityFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      if (std::string(v) == "active-high")
        config.resetPolarity = ResetPolarity::ActiveHigh;
      else if (std::string(v) == "active-low")
        config.resetPolarity = ResetPolarity::ActiveLow;
      else {
        std::cerr << "nsxc: invalid --reset-polarity '" << v << "'\n";
        return 1;
      }
    } else if (arg == "--reset-mode") {
      // @req CLI-2.0-008
      usedClockResetFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      if (std::string(v) == "async")
        config.resetMode = ResetMode::Async;
      else if (std::string(v) == "sync")
        config.resetMode = ResetMode::Sync;
      else {
        std::cerr << "nsxc: invalid --reset-mode '" << v << "'\n";
        return 1;
      }
    } else if (arg == "--target") {
      // @req CLI-2.0-007
      usedTargetFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      if (std::string(v) == "synth")
        config.target = CompileTarget::Synth;
      else if (std::string(v) == "sim")
        config.target = CompileTarget::Sim;
      else {
        std::cerr << "nsxc: invalid --target '" << v << "'\n";
        return 1;
      }
    } else if (arg == "--clock-name") {
      // @req CLI-2.0-008
      // @req NSX-6.1-003
      usedClockResetFlag = true;
      usedCustomClkRstNames = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      config.clockName = v;
      if (!isValidIdentifier(config.clockName)) {
        std::cerr << "nsxc: invalid --clock-name identifier '" << v << "'\n";
        return 1;
      }
    } else if (arg == "--reset-name") {
      // @req CLI-2.0-008
      usedClockResetFlag = true;
      usedCustomClkRstNames = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      config.resetName = v;
      if (!isValidIdentifier(config.resetName)) {
        std::cerr << "nsxc: invalid --reset-name identifier '" << v << "'\n";
        return 1;
      }
    } else if (arg == "--top") {
      // @req CLI-2.0-006
      usedTopFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      topName = v;
    } else if (arg == "--emit-core-ir") {
      // @req CLI-2.0-009
      usedEmitFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      emitCoreIRPath = v;
    } else if (arg == "--emit-mlir") {
      // @req CLI-2.0-009
      usedEmitFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      emitMLIRPath = v;
    } else if (arg == "--emit-hw-mlir") {
      // @req CLI-2.0-009
      usedEmitFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      emitHWMLIRPath = v;
    } else if (arg == "--emit-trace") {
      // @req CLI-2.0-009
      usedEmitFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      emitTracePath = v;
    } else if (arg == "--diagnostics-json") {
      // @req CLI-2.0-009
      usedEmitFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      diagJsonPath = v;
    } else if (arg == "--firtool") {
      // @req CLI-2.0-009
      usedEmitFlag = true;
      const char *v = needArg(i, arg);
      if (!v) return 1;
      firtoolOverride = v;
    } else if (!arg.empty() && arg[0] == '-') {
      // @req CLI-3.0-002
      std::cerr << "nsxc: unknown option '" << arg << "'\n";
      return 1;
    } else {
      inputFiles.push_back(arg);
    }
  }

  if (inputFiles.empty()) {
    std::cerr << "nsxc: no input files\n";
    return 1;
  }
  if (checkOnly && hasOutputFlag) {
    std::cerr << "nsxc: --check cannot be combined with --output\n";
    return 1;
  }
  if (!checkOnly && !preprocessOnly && !hasOutputFlag) {
    if (inputFiles.size() > 1) {
      std::cerr << "nsxc: --output is required when compiling multiple files\n";
      return 1;
    }
    llvm::SmallString<128> outBuf(inputFiles[0]);
    llvm::sys::path::replace_extension(outBuf, ".sv");
    outputPath = std::string(outBuf);
  }

  DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  std::vector<Token> combinedTokens;
  std::string preprocessedBundle;

  // @req CLI-2.0-001
  // @req NSX-0.1-001
  // @req NSX-1.2-024
  reqIds.push_back("NSX-0.1-001");
  reqIds.push_back("CLI-2.0-001");
  if (!ppOpts.includeDirs.empty() || !ppOpts.defines.empty() ||
      !ppOpts.undefs.empty())
    reqIds.push_back("CLI-2.0-005");
  if (usedTargetFlag || config.target == CompileTarget::Synth)
    reqIds.push_back("CLI-2.0-007");
  if (usedClockResetFlag) {
    reqIds.push_back("CLI-2.0-008");
    reqIds.push_back("NSX-6.1-013");
  }
  if (usedResetPolarityFlag)
    reqIds.push_back("NSX-6.1-006");
  if (usedCustomClkRstNames)
    reqIds.push_back("NSX-6.1-003");
  // @req NSX-6.4-004
  if (config.clockEdge == ClockEdge::Rising)
    reqIds.push_back("NSX-6.4-004");
  // @req NSX-6.4-005
  if (config.resetPolarity == ResetPolarity::ActiveHigh)
    reqIds.push_back("NSX-6.4-005");
  if (usedEmitFlag)
    reqIds.push_back("CLI-2.0-009");
  if (inputFiles.size() > 1)
    reqIds.push_back("NSX-1.2-024");
  for (const auto &inFile : inputFiles) {
    std::string text, err;
    if (!readTextFile(inFile, text, err)) {
      std::cerr << "nsxc: " << err << "\n";
      return 1;
    }
    auto pp = preprocessSource(inFile, text, ppOpts, diag, reqIds);
    if (preprocessOnly) {
      preprocessedBundle += pp.text;
      continue;
    }
    size_t prevDiags = diag.diags.size();
    auto fileToks = tokenize(inFile, pp.used ? pp.text : text, diag, reqIds);
    auto remapLoc = [&](SourceLoc &loc) {
      if (!pp.used || pp.lineOrigins.empty())
        return;
      if (loc.line >= 1 &&
          static_cast<size_t>(loc.line) <= pp.lineOrigins.size()) {
        const auto &orig = pp.lineOrigins[static_cast<size_t>(loc.line) - 1];
        loc.file = orig.file;
        loc.line = orig.line;
      }
    };
    for (size_t di = prevDiags; di < diag.diags.size(); ++di)
      remapLoc(diag.diags[di].loc);
    for (size_t k = 0; k + 1 < fileToks.size(); ++k) {
      remapLoc(fileToks[k].loc);
      combinedTokens.push_back(std::move(fileToks[k]));
    }
  }
  if (preprocessOnly) {
    if (diag.hasError) {
      if (!diagJsonPath.empty()) {
        std::string err;
        if (!writeTextFile(diagJsonPath, diagnosticsToJson(diag.diags) + "\n", err))
          std::cerr << "nsxc: " << err << "\n";
      }
      for (const auto &d : diag.diags) {
        std::cerr << d.loc.file << ":" << d.loc.line << ":" << d.loc.column
                  << ": error [" << d.code << "]: " << d.reason << "\n";
      }
      return 1;
    }
    if (hasOutputFlag) {
      std::string err;
      if (!writeTextFile(outputPath, preprocessedBundle, err)) {
        std::cerr << "nsxc: " << err << "\n";
        return 1;
      }
    } else {
      std::cout << preprocessedBundle;
    }
    return 0;
  }
  combinedTokens.push_back(
      Token{TokKind::Eof, "", {inputFiles.back(), 1, 1}});

  auto ast = parseSourceUnit(combinedTokens, diag, reqIds);
  CoreProgram prog;
  if (!diag.hasError) {
    prog = elaborateAndCheck(ast, config, diag, reqIds);
  }

  if (!diag.hasError && !checkOnly && config.target == CompileTarget::Synth) {
    // @req NSX-1.2-022
    // @req NSX-6.3-001
    // @req NSX-6.3-003
    bool topWasSim = false;
    bool filteredAnySim = false;
    std::vector<CoreModule> kept;
    kept.reserve(prog.modules.size());
    for (auto &m : prog.modules) {
      if (m.isSimulation) {
        filteredAnySim = true;
        if (!topName.empty() && m.name == topName)
          topWasSim = true;
        continue;
      }
      kept.push_back(std::move(m));
    }
    if (filteredAnySim) {
      reqIds.push_back("NSX-1.2-022");
      reqIds.push_back("NSX-6.3-001");
      reqIds.push_back("NSX-6.3-003");
    }
    prog.modules = std::move(kept);
    if (!topName.empty() && topWasSim) {
      diag.error("E5001", "sema", {inputFiles.front(), 1, 1},
                 "top module '" + topName +
                     "' is declared 'simulation' and excluded under '--target synth' (use '--target sim')");
    } else if (prog.modules.empty() && !ast.modules.empty()) {
      diag.error("E5001", "sema", {inputFiles.front(), 1, 1},
                 "no synthesizable modules to emit under '--target synth' (use '--target sim')");
    }
  }

  if (!diag.hasError && !topName.empty()) {
    bool found = false;
    for (const auto &m : prog.modules) {
      if (m.name == topName) {
        found = true;
        break;
      }
    }
    if (!found) {
      diag.error("E4021", "sema", {inputFiles.front(), 1, 1},
                 "top module '" + topName + "' not found");
    }
  }

  auto flushDiagnostics = [&]() {
    // Harness compliance compilation & result collation:
    // @req NSX-6.4-001
    // @req NSX-6.4-002
    if (!diagJsonPath.empty()) {
      std::string err;
      if (!writeTextFile(diagJsonPath, diagnosticsToJson(diag.diags) + "\n", err))
        std::cerr << "nsxc: " << err << "\n";
    }
    // @req CLI-3.0-001
    for (const auto &d : diag.diags) {
      std::cerr << d.loc.file << ":" << d.loc.line << ":" << d.loc.column
                << ": error [" << d.code << "]: " << d.reason << "\n";
    }
  };

  // @req CLI-3.0-004
  if (diag.hasError) {
    flushDiagnostics();
    return 1;
  }

  const CoreModule *selectedMod = nullptr;
  if (!prog.modules.empty()) {
    if (!topName.empty()) {
      for (const auto &m : prog.modules)
        if (m.name == topName)
          selectedMod = &m;
    } else {
      selectedMod = &prog.modules.back();
    }
  }
  if (usedTopFlag || selectedMod)
    reqIds.push_back("CLI-2.0-006");

  if (!emitCoreIRPath.empty() && selectedMod) {
    std::string err;
    if (!writeTextFile(emitCoreIRPath, coreModuleToJson(*selectedMod), err)) {
      std::cerr << "nsxc: " << err << "\n";
      return 1;
    }
  }

  if (checkOnly)
    reqIds.push_back("CLI-2.0-003");
  if (checkOnly && emitMLIRPath.empty() && emitHWMLIRPath.empty() &&
      emitTracePath.empty()) {
    flushDiagnostics();
    return 0;
  }

  // Generate MLIR and lower to CIRCT
  mlir::MLIRContext ctx;
  auto modOp = generateNSXMLIR(ctx, prog, &reqIds);
  if (mlir::failed(mlir::verify(*modOp))) {
    std::cerr << "nsxc: internal error: generated NSX MLIR failed verification\n";
    return 1;
  }

  if (!emitMLIRPath.empty()) {
    std::string err;
    std::string mlirStr;
    llvm::raw_string_ostream rso(mlirStr);
    modOp->print(rso);
    if (!writeTextFile(emitMLIRPath, rso.str(), err)) {
      std::cerr << "nsxc: " << err << "\n";
      return 1;
    }
  }

  // @req NSX-0.1-007
  reqIds.push_back("NSX-0.1-007");
  mlir::PassManager pm(&ctx);
  pm.addPass(nsx::createLowerNSXToCIRCTPass());
  if (mlir::failed(pm.run(*modOp))) {
    std::cerr << "nsxc: failed lowering NSX MLIR to CIRCT\n";
    return 1;
  }

  std::string hwMlirStr;
  {
    llvm::raw_string_ostream rso(hwMlirStr);
    modOp->print(rso);
  }
  if (!emitHWMLIRPath.empty()) {
    std::string err;
    if (!writeTextFile(emitHWMLIRPath, hwMlirStr, err)) {
      std::cerr << "nsxc: " << err << "\n";
      return 1;
    }
  }

  std::string svText;
  if (!checkOnly) {
    // @req NSX-0.1-002
    reqIds.push_back("CLI-2.0-002");
    reqIds.push_back("NSX-0.1-002");
    std::string firtool = findFirtool(firtoolOverride);
    if (firtool.empty()) {
      std::cerr << "nsxc: could not locate firtool executable\n";
      return 1;
    }

    int tmpFd = -1;
    llvm::SmallString<128> tmpHwMlir;
    if (llvm::sys::fs::createTemporaryFile("nsxc_hw", "mlir", tmpFd,
                                           tmpHwMlir)) {
      std::cerr << "nsxc: failed creating temporary MLIR file\n";
      return 1;
    }
    {
      // CIRCT's printModuleSignatureNew consults a default-constructed
      // OpPrintingFlags() rather than p.getPrinterFlags(), so enable global
      // --mlir-print-debuginfo before serializing HW MLIR for firtool.
      mlir::registerAsmPrinterCLOptions();
      static const char *clArgs[] = {"nsxc", "--mlir-print-debuginfo"};
      llvm::cl::ParseCommandLineOptions(2, clArgs, "", &llvm::nulls());
      llvm::raw_fd_ostream outFd(tmpFd, /*shouldClose=*/true);
      modOp->print(outFd, mlir::OpPrintingFlags().enableDebugInfo());
    }

    int svFd = -1;
    llvm::SmallString<128> tmpSv;
    if (llvm::sys::fs::createTemporaryFile("nsxc_out", "sv", svFd, tmpSv)) {
      llvm::sys::fs::remove(tmpHwMlir);
      std::cerr << "nsxc: failed creating temporary SV file\n";
      return 1;
    }
    {
      llvm::raw_fd_ostream closeTmp(svFd, /*shouldClose=*/true);
    }

    std::string firErr;
    llvm::SmallVector<llvm::StringRef> args = {
        firtool,
        "--format=mlir",
        "--verilog",
        "--disable-all-randomization",
        "--lowering-options=disallowLocalVariables",
        tmpHwMlir,
        "-o",
        tmpSv,
    };
    int rc = llvm::sys::ExecuteAndWait(firtool, args, std::nullopt, {}, 0, 0,
                                       &firErr);
    llvm::sys::fs::remove(tmpHwMlir);
    if (rc != 0) {
      llvm::sys::fs::remove(tmpSv);
      std::cerr << "nsxc: firtool failed (exit " << rc << "): " << firErr
                << "\n";
      return 1;
    }

    std::string readErr;
    if (!readTextFile(std::string(tmpSv), svText, readErr)) {
      llvm::sys::fs::remove(tmpSv);
      std::cerr << "nsxc: " << readErr << "\n";
      return 1;
    }
    llvm::sys::fs::remove(tmpSv);

    std::string writeErr;
    if (!writeTextFile(outputPath, svText, writeErr)) {
      std::cerr << "nsxc: " << writeErr << "\n";
      return 1;
    }
  }

  if (!diagJsonPath.empty() || !diag.diags.empty())
    reqIds.push_back("NSX-5.3-001");
  if (diag.diags.size() > 1) {
    reqIds.push_back("NSX-5.3-003");
    reqIds.push_back("NSX-5.3-029");
  }

  // Harness compatibility & verification protocol rules (trace / reference tool comparison):
  // Default reset sequence & cycle stimulus rules:
  // @req NSX-6.4-006
  // @req NSX-6.4-007
  // @req NSX-6.4-008
  // @req NSX-6.4-009
  // @req NSX-6.4-108
  // Reference-system comparison & version recording:
  // @req NSX-0.1-006
  // @req NSX-6.4-003
  // @req NSX-7.1-001
  // @req NSX-7.1-002
  // @req NSX-7.1-003
  // @req NSX-7.1-006
  // @req NSX-7.1-007
  // @req NSX-7.1-008
  // @req NSX-7.1-009
  if (!emitTracePath.empty() && selectedMod) {
    // @req NSX-6.4-010
    // @req NSX-7.1-004
    // @req NSX-7.1-005
    reqIds.push_back("NSX-6.4-010");
    reqIds.push_back("NSX-7.1-004");
    reqIds.push_back("NSX-7.1-005");
    std::string err;
    if (!writeTextFile(emitTracePath,
                       generateTraceJson(*selectedMod, inputFiles, outputPath,
                                         svText, reqIds),
                       err)) {
      std::cerr << "nsxc: " << err << "\n";
      return 1;
    }
  }

  flushDiagnostics();
  return 0;
}
