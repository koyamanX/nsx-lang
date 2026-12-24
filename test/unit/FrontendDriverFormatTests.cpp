// SPDX-License-Identifier: Apache-2.0
#include "FormatRangeTests.h"

#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Sema.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;
using namespace nsx::driver;
using namespace nsx::fe;
using namespace nsx::format;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #cond     \
                << "\n";                                                       \
      return false;                                                            \
    }                                                                          \
  } while (false)

namespace {

fs::path makeTempDirPath(const std::string &name) {
  std::error_code ec;
  return fs::temp_directory_path(ec) / name;
}

struct TempDirGuard {
  fs::path dir;
  explicit TempDirGuard(const std::string &name) : dir(makeTempDirPath(name)) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
  }
  ~TempDirGuard() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

bool hasDiagCode(const DiagnosticEngine &diag, const std::string &code) {
  return std::any_of(diag.diags.begin(), diag.diags.end(),
                     [&code](const auto &d) { return d.code == code; });
}

bool testIncludeLocationRemapping(const fs::path &dir,
                                  const PreprocessorOptions &ppOpts) {
  // Verify location remapping across #include back to main file line.
  std::string err;
  std::string badSrc =
      "#include \"defs.h\"\n"
      "declare M {\n"
      "    input a[WIDTH];\n"
      "}\n"
      "/* unterminated\n";
  fs::path badPath = dir / "bad.nsx";
  CHECK(writeTextFile(badPath, badSrc, err));

  DiagnosticEngine badDiag;
  std::vector<std::string> reqIds;
  (void)preprocessAndTokenizeSource(badPath.string(), badSrc, ppOpts, badDiag,
                                    reqIds);
  CHECK(badDiag.hasError);
  CHECK(!badDiag.diags.empty());
  CHECK(badDiag.diags.front().loc.file == badPath.string());
  CHECK(badDiag.diags.front().loc.line == 5);
  return true;
}

bool testMultiFileParsingAndMacroIsolation(const fs::path &dir,
                                           const PreprocessorOptions &ppOpts) {
  // Verify multi-file parsing and macro isolation across translation units.
  std::string err;
  std::string unitA =
      "#define LOCAL_MACRO 1\n"
      "#include \"defs.h\"\n"
      "declare Leaf { input a[WIDTH]; output y[WIDTH]; }\n"
      "module Leaf { y = a; }\n";
  std::string unitB =
      "#ifdef LOCAL_MACRO\n"
      "#include \"missing_should_not_trigger.h\"\n"
      "#endif\n"
      "#include \"defs.h\"\n"
      "declare Top { input a[WIDTH]; output y[WIDTH]; }\n"
      "module Top { Leaf u; u.a = a; y = u.y; }\n";
  fs::path pA = dir / "leaf.nsx";
  fs::path pB = dir / "top.nsx";
  CHECK(writeTextFile(pA, unitA, err));
  CHECK(writeTextFile(pB, unitB, err));

  DiagnosticEngine okDiag;
  std::vector<std::string> reqIds;
  SourceUnitAST ast;
  CHECK(parseSourceFiles({pA.string(), pB.string()}, ppOpts, okDiag, reqIds,
                         ast, err));
  CHECK(!okDiag.hasError);
  CHECK(ast.declares.size() == 2);
  CHECK(ast.modules.size() == 2);
  return true;
}

bool testPreprocessorAndDriver() {
  TempDirGuard tmp("nsx_unit_pp_driver");
  std::string err;
  CHECK(writeTextFile(tmp.dir / "defs.h", "#define WIDTH 8\n", err));

  PreprocessorOptions ppOpts;
  ppOpts.includeDirs.push_back(tmp.dir.string());
  CHECK(testIncludeLocationRemapping(tmp.dir, ppOpts));
  CHECK(testMultiFileParsingAndMacroIsolation(tmp.dir, ppOpts));
  return true;
}

bool testSemaWidthHierarchyAndControl() {
  // 1. Width inference, hierarchy param override, and control automata.
  std::string goodSrc =
      "declare Child {\n"
      "    param_int W = 4;\n"
      "    input x[W];\n"
      "    output y[W];\n"
      "}\n"
      "module Child {\n"
      "    y = x + 1;\n"
      "}\n"
      "declare Parent {\n"
      "    input go;\n"
      "    input din[8];\n"
      "    output dout[8];\n"
      "    output st[2];\n"
      "    func_in kick(din);\n"
      "    func_in reset_call();\n"
      "}\n"
      "module Parent {\n"
      "    Child c(W=8);\n"
      "    reg acc[8] = 8'd0;\n"
      "    state_name S0, S1, S2;\n"
      "    first_state S0;\n"
      "    c.x = din;\n"
      "    dout = acc + c.y;\n"
      "    func kick { acc := din; goto S1; }\n"
      "    func reset_call { S0(); }\n"
      "    state S0 {\n"
      "        st = 2'd0;\n"
      "        if (go) { acc := din; goto S2; }\n"
      "    }\n"
      "    state S1 {\n"
      "        st = 2'd1;\n"
      "        goto S2;\n"
      "    }\n"
      "    state S2 {\n"
      "        st = 2'd2;\n"
      "        goto S0;\n"
      "    }\n"
      "}\n";
  DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  PreprocessorOptions ppOpts;
  SourceUnitAST ast =
      parseSingleSourceSyntax("good.nsx", goodSrc, ppOpts, diag, reqIds);
  CHECK(!diag.hasError);

  CompileConfig cfg;
  CoreProgram prog = elaborateAndCheck(ast, cfg, diag, reqIds);
  CHECK(!diag.hasError);
  CHECK(prog.modules.size() == 2);
  const CoreModule &parent = prog.modules.back();
  auto fsmIt = std::find_if(parent.registers.begin(), parent.registers.end(),
                            [](const CoreReg &r) { return r.isFsmState; });
  std::string json = coreModuleToJson(parent);
  const bool parentOk = parent.name == "Parent" &&
                        fsmIt != parent.registers.end() &&
                        fsmIt->writes.size() == 3 &&
                        json.find("\"Parent\"") != std::string::npos;
  CHECK(parentOk);

  const std::vector<std::string> badFsmCases = {
      "declare M { func_in f(); }\n"
      "module M { state_name S0, S1; state S0 {} state S1 {}\n"
      "  func f { state_name F0; state F0 { goto S0; } } }\n",
      "declare M { func_in f(); }\n"
      "module M { proc_name p(); proc p { state_name P0; state P0 {} }\n"
      "  func f { goto P0; } }\n",
      "declare M { func_in f(); func_in g(); }\n"
      "module M { func f { state_name F0; state F0 {} }\n"
      "  func g { goto F0; } }\n",
      "declare M { func_in f(); }\n"
      "module M { state_name S0, S1; state S0 {}\n"
      "  func f { state S1 {} } }\n",
  };
  const bool allRejected = std::all_of(
      badFsmCases.begin(), badFsmCases.end(), [&](const std::string &badSrc) {
        DiagnosticEngine badFsmDiag;
        std::vector<std::string> badReqs;
        SourceUnitAST badAst = parseSingleSourceSyntax(
            "bad_fsm.nsx", badSrc, ppOpts, badFsmDiag, badReqs);
        if (badFsmDiag.hasError)
          return false;
        (void)elaborateAndCheck(badAst, cfg, badFsmDiag, badReqs);
        return badFsmDiag.hasError && hasDiagCode(badFsmDiag, "E4021");
      });
  CHECK(allRejected);
  return true;
}

bool expectSemaDiagnosticCode(const std::string &fileName,
                              const std::string &src,
                              const std::string &expectedCode) {
  DiagnosticEngine diag;
  std::vector<std::string> reqIds;
  PreprocessorOptions ppOpts;
  CompileConfig cfg;
  SourceUnitAST ast =
      parseSingleSourceSyntax(fileName, src, ppOpts, diag, reqIds);
  CHECK(!diag.hasError);
  (void)elaborateAndCheck(ast, cfg, diag, reqIds);
  CHECK(diag.hasError);
  CHECK(hasDiagCode(diag, expectedCode));
  return true;
}

bool testSemaWidthHierarchyControlAndChecks() {
  CHECK(testSemaWidthHierarchyAndControl());

  // 2. Combinational feedback loop (E4030).
  std::string loopSrc =
      "declare Loop { output y[4]; }\n"
      "module Loop { wire a[4], b[4]; a = b; b = a; y = a; }\n";
  CHECK(expectSemaDiagnosticCode("loop.nsx", loopSrc, "E4030"));

  // 3. Combinational multi-driver conflict (E4031).
  std::string combConfSrc =
      "declare CombConf { input a, b; output y; }\n"
      "module CombConf { y = a; y = b; }\n";
  CHECK(expectSemaDiagnosticCode("comb.nsx", combConfSrc, "E4031"));

  // 4. Unconditional parallel register write conflict (E4032).
  std::string regConfSrc =
      "declare RegConf { input a, b; output y; }\n"
      "module RegConf { reg r = 1'b0; r := a; r := b; y = r; }\n";
  CHECK(expectSemaDiagnosticCode("reg.nsx", regConfSrc, "E4032"));

  // 5. IEEE-754 32/64-bit constant real folding in struct/reg initializers.
  {
    const std::string realInitSrc =
        "#define A 1.5\n"
        "#define B 2.0\n"
        "struct Fp32 { sign[1]; exp[8]; frac[23]; };\n"
        "struct Fp64 { sign[1]; exp[11]; frac[52]; };\n"
        "declare RealInit { output y32[32]; output y64[64]; }\n"
        "module RealInit {\n"
        "  Fp32 reg rLit = A, rNeg = -A, rPos = +B,\n"
        "           rAdd = (A + B), rSub = (B - A),\n"
        "           rMul = (A * B), rDiv = (A / B),\n"
        "           rMix = (A * 4 - 1);\n"
        "  Fp64 reg rDp = (-A * B);\n"
        "  y32 = rLit ^ rNeg ^ rPos ^ rAdd ^ rSub ^ rMul ^ rDiv ^ rMix;\n"
        "  y64 = rDp;\n"
        "}\n";
    DiagnosticEngine realDiag;
    std::vector<std::string> realReqs;
    PreprocessorOptions realPp;
    CompileConfig realCfg;
    SourceUnitAST realAst = parseSingleSourceSyntax(
        "real_init.nsx", realInitSrc, realPp, realDiag, realReqs);
    CoreProgram realProg =
        elaborateAndCheck(realAst, realCfg, realDiag, realReqs);

    struct ExpectedReg {
      const char *disp;
      const char *hex;
    };
    const std::vector<ExpectedReg> expected = {
        {"rLit.sign", "0"},
        {"rLit.exp", "7F"},
        {"rLit.frac", "400000"},
        {"rNeg.sign", "1"},
        {"rNeg.exp", "7F"},
        {"rNeg.frac", "400000"},
        {"rPos.sign", "0"},
        {"rPos.exp", "80"},
        {"rPos.frac", "0"},
        {"rAdd.exp", "80"},
        {"rAdd.frac", "600000"},
        {"rSub.exp", "7E"},
        {"rSub.frac", "0"},
        {"rMul.exp", "80"},
        {"rMul.frac", "400000"},
        {"rDiv.exp", "7E"},
        {"rDiv.frac", "400000"},
        {"rMix.exp", "81"},
        {"rMix.frac", "200000"},
        {"rDp.sign", "1"},
        {"rDp.exp", "400"},
        {"rDp.frac", "8000000000000"},
    };
    const bool realInitOk =
        !realDiag.hasError && realProg.modules.size() == 1 &&
        std::all_of(
            expected.begin(), expected.end(), [&](const ExpectedReg &item) {
              const auto &regs = realProg.modules.front().registers;
              return std::any_of(regs.begin(), regs.end(),
                                 [&](const CoreReg &r) {
                                   return r.displayName == item.disp &&
                                          r.hasInit && r.initHexVal == item.hex;
                                 });
            });
    CHECK(realInitOk);
  }
  CHECK(expectSemaDiagnosticCode(
      "real_div0.nsx",
      "struct Fp32 { s[1]; e[8]; m[23]; };\n"
      "declare D0 { output y[32]; }\n"
      "module D0 { Fp32 reg r = (1.5 / 0.0); y = r; }\n",
      "E4019"));
  CHECK(expectSemaDiagnosticCode(
      "real_badw.nsx",
      "declare BadW { output y[8]; }\n"
      "module BadW { reg r[8] = (1.5 * 2.0); y = r; }\n",
      "E4010"));

  return true;
}

bool testManifestParsing() {
  Manifest m;
  std::string err;
  std::string goodToml =
      "# comment\n"
      "[package]\n"
      "name = \"uart_tx\"\n"
      "[build]\n"
      "sources = [\"src/a.nsx\", \"src/b.nsx\"]\n"
      "options = [\"--reset-polarity\", \"active-low\", \"--target\", \"synth\", \"--compat\", \"nsl\"]\n";
  CHECK(parseManifestToml(goodToml, m, err));
  CHECK(m.packageName == "uart_tx");
  CHECK(m.sources.size() == 2);
  CHECK(m.options.size() == 6);

  std::string svBuf = "input __nsx_svkw_do,\nwire __nsx_svkw_int = (__nsx_svkw_do);\n";
  unescapeCompatSvKeywords(svBuf);
  CHECK(svBuf == "input \\do ,\nwire \\int = (\\do );\n");

  Manifest badM;
  std::string badOptsToml =
      "[package]\nname = \"p\"\n"
      "[build]\nsources = [\"a.nsx\"]\n"
      "options = [\"--output\", \"bad.sv\"]\n";
  CHECK(!parseManifestToml(badOptsToml, badM, err));

  std::string badTableToml =
      "[package]\nname = \"p\"\n[build]\nsources = [\"a.nsx\"]\n[unknown]\n";
  CHECK(!parseManifestToml(badTableToml, badM, err));
  return true;
}

bool testFormatterIdempotenceAndPreservation() {
  std::string messy =
      "#include \"common.h\"\n"
      "// leading note\n"
      "declare   F{input   a[8],b[4] ;output y[8],z[8];}\n"
      "module F{\n"
      "reg r[8]=8'hA5;\n"
      "if(a==8'h00){r:=8'b + 8#b;}else{r:=8'{b,4'h5};}\n"
      "y=r;\n"
      "z=8#0b1;\n"
      "}\n";
  std::string once = formatNsxSource(messy);
  std::string twice = formatNsxSource(once);
  CHECK(!once.empty());
  CHECK(once == twice);
  CHECK(once.find("#include \"common.h\"") != std::string::npos);
  CHECK(once.find("// leading note") != std::string::npos);
  CHECK(once.find("8'hA5") != std::string::npos);
  CHECK(once.find("8'b + 8#b") != std::string::npos);
  CHECK(once.find("8'{ b, 4'h5 }") != std::string::npos);
  CHECK(once.find("8#0b1") != std::string::npos);
  return true;
}

bool checkRangeForMode(CompatMode mode, bool expectStrictTag,
                       unsigned expectedWrites) {
  const std::string src =
      "declare R { func_in start(); output y[4]; }\n"
      "module R {\n"
      "  reg i[4] = 4'd0;\n"
      "  y = i;\n"
      "  func start seq { for (i := 0, 15) { ; } }\n"
      "}\n";
  PreprocessorOptions ppOpts;
  DiagnosticEngine diag;
  std::vector<std::string> reqs;
  CompileConfig cfg;
  cfg.compatMode = mode;
  SourceUnitAST ast =
      parseSingleSourceSyntax("range_for.nsx", src, ppOpts, diag, reqs);
  if (diag.hasError)
    return false;
  CoreProgram prog = elaborateAndCheck(ast, cfg, diag, reqs);
  if (diag.hasError || prog.modules.empty())
    return false;
  const bool hasStrictTag =
      std::find(reqs.begin(), reqs.end(), "NSX-3.3-042") != reqs.end();
  if (hasStrictTag != expectStrictTag)
    return false;
  const auto &regs = prog.modules.front().registers;
  auto it = std::find_if(regs.begin(), regs.end(),
                         [](const CoreReg &r) { return r.displayName == "i"; });
  return it != regs.end() && it->writes.size() == expectedWrites;
}

bool testCompatNslRangeFor() {
  CHECK(checkRangeForMode(CompatMode::Strict, true, 1));
  CHECK(checkRangeForMode(CompatMode::Nsl, false, 2));
  return true;
}

} // namespace

int main() {
  if (!testPreprocessorAndDriver())
    return 1;
  if (!testSemaWidthHierarchyControlAndChecks())
    return 1;
  if (!testManifestParsing())
    return 1;
  if (!testFormatterIdempotenceAndPreservation())
    return 1;
  if (!nsx::test::runFormatRangeTests())
    return 1;
  if (!testCompatNslRangeFor())
    return 1;
  std::cout << "nsx-unit-tests: all checks passed\n";
  return 0;
}
