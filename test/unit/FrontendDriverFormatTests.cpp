// SPDX-License-Identifier: Apache-2.0
#include "nsx/Driver/Manifest.h"
#include "nsx/Driver/SourceDriver.h"
#include "nsx/Format/Format.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/NSLEmit.h"
#include "nsx/Frontend/Parser.h"
#include "nsx/Frontend/Preprocessor.h"
#include "nsx/Frontend/Sema.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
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

bool testExtendedFormatIdempotence(std::string &formattedOut) {
  Manifest manifest;
  std::string err;
  CHECK(parseManifestToml(
      "[package]\nname = \"pkg_ext\"\nedition = \"1.1\"\n"
      "[build]\nsources = [\"src/a.nsx\"]\noptions = [\"--edition=1.1\"]\n",
      manifest, err));
  CHECK(manifest.packageEdition == "1.1");

  const std::string messySrc =
      "#[encoding(gray)]\n"
      "enum   Phase{P0,P1,P2,P3}\n"
      "const   W=4;\n"
      "declare TopMod{input Phase p;input bit<W> a;output y[W];}\n"
      "module TopMod{\n"
      "bit<W> variable acc;\n"
      "wire tmp[W];\n"
      "acc=4'd0;\n"
      "const for(i in 0..W){if(a[i]){acc=acc|(4'd1<<i);}}\n"
      "tmp=acc;\n"
      "#[exhaustive]\n"
      "y=match(p,tmp){\n"
      "(Phase::P0,4'b10?" "?):bit<W>'(2'd1),\n"
      "(Phase::P0,0..=7|12..=15):4'd2,\n"
      "(Phase::P1|Phase::P2|Phase::P3,0..=15):tmp,\n"
      "_:4'd0,\n"
      "};\n"
      "}\n";
  formattedOut = formatNsxSource(messySrc);
  std::string fmt2 = formatNsxSource(formattedOut);
  CHECK(!formattedOut.empty());
  CHECK(formattedOut == fmt2);
  CHECK(formattedOut.find("input bit<W> a;") != std::string::npos);
  CHECK(formattedOut.find("bit<W>'(2'd1)") != std::string::npos);
  CHECK(formattedOut.find("0..=7 | 12..=15") != std::string::npos);
  return true;
}

bool testPureNslRecompile(const std::string &pureNsl,
                          size_t expectedModules = 1) {
  PreprocessorOptions ppNsl;
  ppNsl.compatMode = CompatMode::Nsl;
  ppNsl.edition = LanguageEdition::V1_0;
  DiagnosticEngine diagNsl;
  std::vector<std::string> reqsNsl;
  SourceUnitAST astNsl =
      parseSingleSourceSyntax("top.nsl", pureNsl, ppNsl, diagNsl, reqsNsl);
  CHECK(!diagNsl.hasError);
  CompileConfig cfgNsl;
  cfgNsl.compatMode = CompatMode::Nsl;
  CoreProgram progNsl = elaborateAndCheck(astNsl, cfgNsl, diagNsl, reqsNsl);
  CHECK(!diagNsl.hasError);
  CHECK(progNsl.modules.size() == expectedModules);
  return true;
}

bool verifyExtendedCompileAndPureNslRoundTrip(const char *fileName,
                                              const std::string &src,
                                              size_t expectedModules = 1) {
  PreprocessorOptions pp;
  pp.edition = LanguageEdition::V1_1;
  DiagnosticEngine diag;
  std::vector<std::string> reqs;
  SourceUnitAST ast =
      parseSingleSourceSyntax(fileName, src, pp, diag, reqs);
  CHECK(!diag.hasError);

  CompileConfig cfg;
  cfg.edition = LanguageEdition::V1_1;
  CoreProgram prog = elaborateAndCheck(ast, cfg, diag, reqs);
  CHECK(!diag.hasError);
  CHECK(prog.modules.size() == expectedModules);

  std::string pureNsl = lowerAndEmitPureNSL(ast, cfg, diag, reqs);
  CHECK(!diag.hasError);
  CHECK(!pureNsl.empty());
  CHECK(pureNsl.find("__") == std::string::npos);
  return testPureNslRecompile(pureNsl, expectedModules);
}

bool testExtendedFormatAndEmitNslRoundTrip() {
  std::string fmt1;
  if (!testExtendedFormatIdempotence(fmt1))
    return false;
  return verifyExtendedCompileAndPureNslRoundTrip("top.nsx", fmt1);
}

bool testStructsArraysAndConstFunc() {
  const std::string src =
      "struct Hdr{tag[4];flags[4];};\n"
      "struct Pkt{Hdr hdr;data[2][8];};\n"
      "const PW=_widthof(Pkt);\n"
      "const IW=_clog2(4);\n"
      "const func next_tag(bit<4> x):bit<4>{\n"
      "wire t[4];\n"
      "t=x+4'd1;\n"
      "if(t==4'd0){return 4'd1;}\n"
      "return t;\n"
      "}\n"
      "declare P2Mod{\n"
      "input Pkt pin;output Pkt pout;\n"
      "input ain[2][8];input idx[IW];\n"
      "input pval[2][8];output pret[2][8];\n"
      "func_in push[2](pval):pret;\n"
      "output raw[PW];\n"
      "}\n"
      "module P2Mod{\n"
      "Pkt reg cur=0;\n"
      "Pkt mem tbl[4]={0};\n"
      "reg slots[4][8]=0;\n"
      "const for(k in 0..2){\n"
      "func push[k]{slots[2'(k)]:=pval[k];return pval[k]+ain[k];}\n"
      "}\n"
      "Hdr wire h;\n"
      "h=Hdr{tag=next_tag(pin.hdr.tag),flags=pin.hdr.flags};\n"
      "cur.hdr:=h;\n"
      "cur.data[0]:=slots[idx];\n"
      "cur.data[1]:=ain[1];\n"
      "tbl[idx]:=pin;\n"
      "pout=Pkt{hdr=h,data=cur.data};\n"
      "raw=PW'(tbl[idx]);\n"
      "}\n";

  std::string fmt1 = formatNsxSource(src);
  std::string fmt2 = formatNsxSource(fmt1);
  CHECK(!fmt1.empty());
  CHECK(fmt1 == fmt2);
  CHECK(fmt1.find("const func next_tag") != std::string::npos);
  CHECK(fmt1.find("Pkt mem tbl[4]") != std::string::npos);
  CHECK(fmt1.find("reg slots[4][8]") != std::string::npos);
  return verifyExtendedCompileAndPureNslRoundTrip("p2.nsx", fmt1);
}

bool testGenericsAndProtocols() {
  const std::string src =
      "enum Resp<const W=2>:bit<W>{Idle=0,Ok=1,Err=(1<<W)-1,}\n"
      "struct Box<T,const TW=4>{tag[TW];T val;};\n"
      "const func wrap<T,const TW=4>(bit<TW> t,T v):Box<T,TW>{\n"
      "return Box::<T,TW>{tag=t,val=v};\n"
      "}\n"
      "declare StoreProto<T,const D>{\n"
      "const AW=_clog2(D);\n"
      "input addr[AW];input T wdata;output T rdata;\n"
      "func_in wr(addr,wdata);func_in rd(addr):rdata;\n"
      "}\n"
      "module RegStore<T,const D>:StoreProto<T,D>{\n"
      "T reg cells[D]=0;\n"
      "func wr{cells[addr]:=wdata;}\n"
      "func rd{return cells[addr];}\n"
      "}\n"
      "declare Holder<T,const D,Bank:StoreProto<T,D>=RegStore<T,D>>{\n"
      "const AW=_clog2(D);\n"
      "input idx[AW];input T din;input we;output T dout;\n"
      "}\n"
      "module Holder<T,const D,Bank:StoreProto<T,D>=RegStore<T,D>>{\n"
      "Bank b;\n"
      "if(we){b.wr(idx,din);}\n"
      "dout=b.rd(idx);\n"
      "}\n"
      "declare P3Top{\n"
      "input a[2];input v[8];input we;output y[8];output nw[4];\n"
      "}\n"
      "module P3Top{\n"
      "Holder<Box<bit<8>,4>,4> h;\n"
      "Box<Box<bit<4>,2>,4> wire nested;\n"
      "nested=wrap::<Box<bit<4>,2>,4>(4'd1,Box::<bit<4>,2>{tag=2'd1,val=4'd9});\n"
      "h.idx=a;h.din=wrap::<bit<8>,4>(4'd3,v);h.we=we;\n"
      "y=match(Resp::<3>::Ok){Resp::<3>::Ok:h.dout.val,_:8'd0};\n"
      "nw=nested.val.val+4'(_widthof(Box<bit<4>,2>)-6);\n"
      "}\n";

  std::string fmt1 = formatNsxSource(src);
  std::string fmt2 = formatNsxSource(fmt1);
  CHECK(!fmt1.empty());
  CHECK(fmt1 == fmt2);
  CHECK(fmt1.find("Box<Box<bit<4>, 2>, 4> wire nested;") != std::string::npos);
  CHECK(fmt1.find("wrap::<Box<bit<4>, 2>, 4>(") != std::string::npos);
  CHECK(fmt1.find("_widthof(Box<bit<4>, 2>)") != std::string::npos);
  return verifyExtendedCompileAndPureNslRoundTrip("p3.nsx", fmt1, 3);
}

bool testPackageImportFormatting() {
  const std::string rawImport =
      "import math_pkg::{Op,Pair,apply};\n"
      "import pipe_pkg::*;\n"
      "declare T{input a[8];output y[8];}\n"
      "module T{y=a;}\n";
  std::string fmt1 = formatNsxSource(rawImport);
  std::string fmt2 = formatNsxSource(fmt1);
  CHECK(!fmt1.empty());
  CHECK(fmt1 == fmt2);
  CHECK(fmt1.find("import math_pkg::{ Op, Pair, apply };") !=
        std::string::npos);
  CHECK(fmt1.find("import pipe_pkg::*;") != std::string::npos);
  return true;
}

bool testPackagesAndImports() {
  if (!testPackageImportFormatting())
    return false;

  PreprocessorOptions pp;
  pp.edition = LanguageEdition::V1_1;
  pp.filePackages["math.nsx"] = "math_pkg";
  pp.filePackages["helper.nsx"] = "root_pkg";
  pp.filePackages["top.nsx"] = "root_pkg";
  DiagnosticEngine diag;
  std::vector<std::string> reqs;
  SourceUnitAST uMath = parseSingleSourceSyntax(
      "math.nsx",
      "const PRIV = 8'd4;\n"
      "pub const BIAS = 8'd3;\n"
      "pub const func add_bias(bit<8> v) : bit<8> { return v + PRIV + BIAS; }\n",
      pp, diag, reqs);
  SourceUnitAST uHelper = parseSingleSourceSyntax(
      "helper.nsx",
      "const PRIV = 8'd10;\n"
      "const func local_inc(bit<8> v) : bit<8> { return v + PRIV; }\n",
      pp, diag, reqs);
  SourceUnitAST uTop = parseSingleSourceSyntax(
      "top.nsx",
      "import math_pkg::{ BIAS, add_bias };\n"
      "declare RootMod { input x[8]; output y[8]; }\n"
      "module RootMod { y = local_inc(add_bias(x)) + BIAS; }\n",
      pp, diag, reqs);
  CHECK(!diag.hasError);
  SourceUnitAST merged;
  mergeSourceUnitInto(merged, std::move(uMath));
  mergeSourceUnitInto(merged, std::move(uHelper));
  mergeSourceUnitInto(merged, std::move(uTop));

  CompileConfig cfg;
  cfg.edition = LanguageEdition::V1_1;
  CoreProgram prog = elaborateAndCheck(merged, cfg, diag, reqs);
  CHECK(!diag.hasError);
  CHECK(prog.modules.size() == 1);
  CHECK(prog.modules[0].name == "RootMod");

  std::string pureNsl = lowerAndEmitPureNSL(merged, cfg, diag, reqs);
  CHECK(!diag.hasError);
  CHECK(pureNsl.find("__") == std::string::npos);
  return testPureNslRecompile(pureNsl, 1);
}

bool testMultiHopPackageRootInference() {
  PreprocessorOptions pp;
  pp.edition = LanguageEdition::V1_1;
  pp.filePackages["leaf.nsx"] = "leaf_pkg";
  pp.filePackages["mid.nsx"] = "mid_pkg";
  pp.filePackages["top.nsx"] = "top_pkg";
  DiagnosticEngine diag;
  std::vector<std::string> reqs;
  SourceUnitAST uLeaf = parseSingleSourceSyntax(
      "leaf.nsx", "pub const BASE = 8'd5;\n", pp, diag, reqs);
  SourceUnitAST uMid = parseSingleSourceSyntax(
      "mid.nsx",
      "import leaf_pkg::BASE;\n"
      "pub const MID_VAL = BASE + 8'd2;\n",
      pp, diag, reqs);
  SourceUnitAST uTop = parseSingleSourceSyntax(
      "top.nsx",
      "import mid_pkg::MID_VAL;\n"
      "declare TopGeneric<const BIAS = 1> { input x[8]; output y[8]; }\n"
      "module TopGeneric<const BIAS = 1> { y = x + MID_VAL + 8'(BIAS); }\n",
      pp, diag, reqs);
  CHECK(!diag.hasError);
  SourceUnitAST merged;
  mergeSourceUnitInto(merged, std::move(uLeaf));
  mergeSourceUnitInto(merged, std::move(uMid));
  mergeSourceUnitInto(merged, std::move(uTop));

  CompileConfig cfg;
  cfg.edition = LanguageEdition::V1_1;
  CoreProgram prog = elaborateAndCheck(merged, cfg, diag, reqs);
  CHECK(!diag.hasError);
  CHECK(prog.modules.size() == 1);
  CHECK(prog.modules[0].name == "TopGeneric");
  return true;
}

bool testFuncSelfStructWireSupport() {
  const std::string okSrc =
      "struct Hdr { tag[4]; };\n"
      "struct Pkt { Hdr hdr; data[8]; };\n"
      "declare SfsMod { input Pkt pin; output Pkt pout; }\n"
      "module SfsMod {\n"
      "  Pkt wire arg_w;\n"
      "  Pkt wire ret_w;\n"
      "  func_self bump(arg_w) : ret_w;\n"
      "  func bump {\n"
      "    return Pkt { hdr = Hdr { tag = arg_w.hdr.tag + 4'd1 }, data = arg_w.data };\n"
      "  }\n"
      "  pout = bump(pin);\n"
      "}\n";
  if (!verifyExtendedCompileAndPureNslRoundTrip("sfs_ok.nsx", okSrc, 1))
    return false;

  auto expectReject = [](const char *name, const std::string &src,
                         const char *expectedCode) {
    PreprocessorOptions pp;
    pp.edition = LanguageEdition::V1_1;
    DiagnosticEngine diag;
    std::vector<std::string> reqs;
    SourceUnitAST ast = parseSingleSourceSyntax(name, src, pp, diag, reqs);
    CompileConfig cfg;
    cfg.edition = LanguageEdition::V1_1;
    (void)elaborateAndCheck(ast, cfg, diag, reqs);
    if (!diag.hasError)
      return false;
    return std::any_of(diag.diags.begin(), diag.diags.end(),
                       [&](const auto &d) { return d.code == expectedCode; });
  };

  // Struct reg must still be rejected as func_self parameter (NSX-1.3-019)
  CHECK(expectReject(
      "sfs_reg_reject.nsx",
      "struct Pkt { tag[4]; data[8]; };\n"
      "declare BadReg { input Pkt pin; output Pkt pout; }\n"
      "module BadReg {\n"
      "  Pkt reg bad_r = 0;\n"
      "  Pkt wire ret_w;\n"
      "  func_self f(bad_r) : ret_w;\n"
      "  func f { return bad_r; }\n"
      "  pout = f(pin);\n"
      "}\n",
      "E4012"));

  // Mismatched struct type passed to func_self must be rejected (NSX-8.6-002)
  CHECK(expectReject(
      "sfs_mismatch_reject.nsx",
      "struct Pkt { tag[4]; data[8]; };\n"
      "struct Other { a[4]; b[8]; };\n"
      "declare BadType { input Other oin; output Pkt pout; }\n"
      "module BadType {\n"
      "  Pkt wire arg_w;\n"
      "  Pkt wire ret_w;\n"
      "  func_self f(arg_w) : ret_w;\n"
      "  func f { return arg_w; }\n"
      "  pout = f(oin);\n"
      "}\n",
      "E4031"));
  return true;
}

const CoreModule *findCoreModuleByName(const CoreProgram &prog,
                                       const std::string &name) {
  for (const auto &m : prog.modules) {
    if (m.name == name)
      return &m;
  }
  return nullptr;
}

std::string lookupCoreRegInitHex(const CoreModule &m,
                                 const std::string &rname) {
  for (const auto &r : m.registers) {
    if (r.name == rname && r.hasInit)
      return r.initHexVal;
  }
  return "";
}

bool testTypedVarBraceInitializers() {
  const std::string cleanSrc =
      "struct Pair { hi[4]; lo[4]; };\n"
      "const func pack_rgb565(bit<5> r, bit<6> g, bit<5> b) : bit<16> {\n"
      "  bit<16> variable px = { r, g, b };\n"
      "  return px;\n"
      "}\n"
      "const func pack_gen<T>(bit<4> a, bit<4> b) : T {\n"
      "  T variable acc = { a, b };\n"
      "  return acc;\n"
      "}\n"
      "const func pack_pair_ct(bit<4> a, bit<4> b) : bit<8> {\n"
      "  Pair variable p = { a, b };\n"
      "  return { p.hi, p.lo };\n"
      "}\n"
      "declare GenInitChild<T> { input x[4], y[4]; output q[8], r_out[8]; }\n"
      "module GenInitChild<T> {\n"
      "  T reg r_init = { 4'hC, 4'h3 };\n"
      "  T variable v_cat = { x, y };\n"
      "  q = v_cat;\n"
      "  r_out = r_init;\n"
      "}\n"
      "declare BraceInitTop {\n"
      "  input r[5], g[6], b[5], x[4], y[4];\n"
      "  output px_hw[16], gen_hw[8], child_q[8], child_r[8], mod_var[8], reg_sum[16];\n"
      "}\n"
      "module BraceInitTop {\n"
      "  GenInitChild<bit<8>> u_child;\n"
      "  bit<16> reg r_explicit = { 8'hAA, 8'h55 };\n"
      "  bit<16> reg r_ct_rgb = pack_rgb565(5'h15, 6'h2A, 5'h0F);\n"
      "  bit<8> reg r_ct_gen = pack_gen::<bit<8>>(4'h9, 4'h6);\n"
      "  bit<8> reg r_ct_pair = pack_pair_ct(4'hE, 4'h1);\n"
      "  bit<8> variable mv = { x, y } ^ 8'h0F;\n"
      "  Pair variable mp = { x, y };\n"
      "  u_child.x = mp.hi;\n"
      "  u_child.y = mp.lo;\n"
      "  px_hw = pack_rgb565(r, g, b);\n"
      "  gen_hw = pack_gen::<bit<8>>(x, y);\n"
      "  child_q = u_child.q;\n"
      "  child_r = u_child.r_out;\n"
      "  mod_var = mv;\n"
      "  reg_sum = r_explicit ^ r_ct_rgb ^ { r_ct_gen, r_ct_pair };\n"
      "}\n";
  if (!verifyExtendedCompileAndPureNslRoundTrip("brace_init.nsx", cleanSrc, 2))
    return false;

  PreprocessorOptions pp;
  pp.edition = LanguageEdition::V1_1;
  DiagnosticEngine diag;
  std::vector<std::string> reqs;
  SourceUnitAST ast =
      parseSingleSourceSyntax("brace_init.nsx", cleanSrc, pp, diag, reqs);
  CompileConfig cfg;
  cfg.edition = LanguageEdition::V1_1;
  CoreProgram prog = elaborateAndCheck(ast, cfg, diag, reqs);
  const CoreModule *top = findCoreModuleByName(prog, "BraceInitTop");
  if (diag.hasError || top == nullptr)
    return false;
  // 5'h15 (10101), 6'h2A (101010), 5'h0F (01111) -> 1010_1101_0100_1111 = 0xAD4F
  return lookupCoreRegInitHex(*top, "r_explicit") == "AA55" &&
         lookupCoreRegInitHex(*top, "r_ct_rgb") == "AD4F" &&
         lookupCoreRegInitHex(*top, "r_ct_gen") == "96" &&
         lookupCoreRegInitHex(*top, "r_ct_pair") == "E1" &&
         lookupCoreRegInitHex(*top, "u_child__r_init") == "C3";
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
  if (!testCompatNslRangeFor())
    return 1;
  if (!testExtendedFormatAndEmitNslRoundTrip())
    return 1;
  if (!testStructsArraysAndConstFunc())
    return 1;
  if (!testGenericsAndProtocols())
    return 1;
  if (!testPackagesAndImports())
    return 1;
  if (!testMultiHopPackageRootInference())
    return 1;
  if (!testFuncSelfStructWireSupport())
    return 1;
  if (!testTypedVarBraceInitializers())
    return 1;
  std::cout << "nsx-unit-tests: all checks passed\n";
  return 0;
}
