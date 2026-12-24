// SPDX-License-Identifier: Apache-2.0
#include "FormatRangeTests.h"

#include "nsx/Format/Format.h"

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

using namespace nsx::format;

namespace nsx::test {

namespace {

struct CheckRecorder {
  int failures = 0;

  void check(bool cond, const char *expr, int line) {
    if (!cond) {
      std::cerr << __FILE__ << ":" << line << ": check failed: " << expr
                << "\n";
      ++failures;
    }
  }

  bool passed() const { return failures == 0; }
};

#define FMT_EXPECT(rec, cond)                                                  \
  (rec).check(static_cast<bool>(cond), #cond, __LINE__)

int countLines(const std::string &s) {
  if (s.empty())
    return 0;
  int lines = 0;
  for (char c : s) {
    if (c == '\n')
      ++lines;
  }
  if (s.back() != '\n')
    ++lines;
  return lines;
}

void verifySourceIdempotentAndContains(
    CheckRecorder &rec, const std::string &raw,
    const std::vector<const char *> &mustContain) {
  std::string once = formatNsxSource(raw);
  std::string twice = formatNsxSource(once);
  FMT_EXPECT(rec, !once.empty());
  FMT_EXPECT(rec, once == twice);

  int total = countLines(raw);
  FMT_EXPECT(rec, formatNsxRange(raw, 1, total) == once);
  FMT_EXPECT(rec, !computeNsxRangeEdit(once, 1, countLines(once)).hasChange);

  std::size_t prevPos = 0;
  for (const char *needle : mustContain) {
    FMT_EXPECT(rec, once.find(needle) != std::string::npos);
    std::size_t pos = once.find(needle, prevPos);
    FMT_EXPECT(rec, pos != std::string::npos);
    if (pos != std::string::npos)
      prevPos = pos + 1;
  }
}

void testNestedRangeAndOuterByteInvariance(CheckRecorder &rec) {
  // Lines 1..4 and 8..10 contain deliberate tabs, extra spaces, trailing spaces,
  // unformatted operators, and CRLF line endings that MUST stay 100% untouched.
  const std::string prefix =
      "declare   Nested{\tinput  a[8],b[4];   output  y[8];   }\r\n"
      "module  Nested {\r\n"
      "\tfunc   do_work  {  /* ugly outer */   \r\n"
      "  if(a==8'h9a){\r\n";
  const std::string targetMid =
      "y=8'{b,4'b0011};\n"
      "}else{\n"
      "y=a+8'd1; // inner note\n";
  const std::string suffix =
      "  }\t// untouched outer end  \r\n"
      "\t}\r\n"
      "}   \r\n";

  const std::string raw = prefix + targetMid + suffix;

  // Format only lines 5..7 (3 levels deep: module -> func -> if/else)
  FormatTextEdit edit = computeNsxRangeEdit(raw, 5, 7);
  FMT_EXPECT(rec, edit.hasChange);
  FMT_EXPECT(rec, edit.startLine == 5);
  FMT_EXPECT(rec, edit.endLine == 7);
  FMT_EXPECT(rec, edit.startOffset == prefix.size());
  FMT_EXPECT(rec, edit.endOffset == prefix.size() + targetMid.size());

  const std::string expectedMid =
      "            y = 8'{ b, 4'b0011 };\n"
      "        } else {\n"
      "            y = a + 8'd1; // inner note\n";
  FMT_EXPECT(rec, edit.replacement == expectedMid);

  std::string formatted = formatNsxRange(raw, 5, 7);
  FMT_EXPECT(rec, formatted == prefix + expectedMid + suffix);

  // Strict idempotence on the formatted range
  FormatTextEdit secondEdit = computeNsxRangeEdit(formatted, 5, 7);
  FMT_EXPECT(rec, !secondEdit.hasChange);
  FMT_EXPECT(rec, formatNsxRange(formatted, 5, 7) == formatted);
}

void testSingleLineExpansionAndAdjustedRangeIdempotence(CheckRecorder &rec) {
  const std::string before =
      "declare M{input c;output y[4];}\n"
      "module M{\n";
  const std::string packedLine =
      "reg r[4]=4'd0;if(c){r:=4'd1;y=r;}else{y=4'd2;}\n";
  const std::string after =
      "// untouched tail   \n"
      "}\n";
  const std::string raw = before + packedLine + after;

  // Format only line 3, which expands from 1 line into 7 lines (lines 3..9)
  std::string pass1 = formatNsxRange(raw, 3, 3);
  FMT_EXPECT(rec, pass1.compare(0, before.size(), before) == 0);
  FMT_EXPECT(rec,
             pass1.compare(pass1.size() - after.size(), after.size(), after) ==
                 0);

  const std::string expectedExpanded =
      "    reg r[4] = 4'd0;\n"
      "    if (c) {\n"
      "        r := 4'd1;\n"
      "        y = r;\n"
      "    } else {\n"
      "        y = 4'd2;\n"
      "    }\n";
  FMT_EXPECT(rec, pass1 == before + expectedExpanded + after);

  // Re-formatting the expanded range [3, 9] and sub-ranges must yield zero diff
  FMT_EXPECT(rec, formatNsxRange(pass1, 3, 9) == pass1);
  FMT_EXPECT(rec, formatNsxRange(pass1, 4, 6) == pass1);
  FMT_EXPECT(rec, !computeNsxRangeEdit(pass1, 3, 9).hasChange);
}

void testRangeBoundariesClampingAndMultilineSpans(CheckRecorder &rec) {
  FMT_EXPECT(rec, formatNsxRange("", 1, 5).empty());
  FMT_EXPECT(rec, !computeNsxRangeEdit("", 1, 1).hasChange);

  const std::string sample =
      "declare B{input a;output y;}\n"
      "module B{\n"
      "y=a;\n"
      "}\n";
  // Invalid or completely out-of-bounds ranges return rawInput unchanged
  FMT_EXPECT(rec, formatNsxRange(sample, 3, 2) == sample);
  FMT_EXPECT(rec, formatNsxRange(sample, 0, 0) == sample);
  FMT_EXPECT(rec, formatNsxRange(sample, -4, -1) == sample);
  FMT_EXPECT(rec, formatNsxRange(sample, 5, 10) == sample);

  // Partial overlap clamps to [1, 2] and preserves lines 3..4 + trailing newline
  std::string clampedHead = formatNsxRange(sample, -3, 2);
  const std::string expectedHead =
      "declare B {\n"
      "    input a;\n"
      "    output y;\n"
      "}\n"
      "module B {\n"
      "y=a;\n"
      "}\n";
  FMT_EXPECT(rec, clampedHead == expectedHead);

  // Partial overlap at tail clamps to [3, 4] and leaves lines 1..2 untouched
  std::string clampedTail = formatNsxRange(sample, 3, 99);
  const std::string expectedTail =
      "declare B{input a;output y;}\n"
      "module B{\n"
      "    y = a;\n"
      "}\n";
  FMT_EXPECT(rec, clampedTail == expectedTail);

  // Multi-line block comment & multi-line #define straddling range boundaries
  const std::string straddleSrc =
      "module S {\n"
      "  a=1; /* multi-line comment head\n"
      "     comment tail */ b=2;\n"
      "  #define ADD1(x) \\\n"
      "    ((x)+1)\n"
      "  y=ADD1(b);\n"
      "}\n";
  std::string midStraddle = formatNsxRange(straddleSrc, 3, 4);
  const std::string expectedStraddle =
      "module S {\n"
      "  a=1; /* multi-line comment head\n"
      "     comment tail */ b = 2;\n"
      "#define ADD1(x) \\\n"
      "    ((x)+1)\n"
      "  y=ADD1(b);\n"
      "}\n";
  FMT_EXPECT(rec, midStraddle == expectedStraddle);
  FMT_EXPECT(rec, formatNsxRange(midStraddle, 3, 4) == midStraddle);
}

void testBlockTrailingCommentsAndPreprocessorEdgeCases(CheckRecorder &rec) {
  const std::string commentAndPp =
      "#include \"defs.nh\"\n"
      "#define MAKE_MASK(w) /* keep\\\n"
      "  multiline comment in macro */ \\\n"
      "  ((w) + 8'h01)\n"
      "struct Pair { hi[4]; lo[4]; }; /* end struct */\n"
      "declare Edge { param_int W = 4; input a[8], sel; output y[8]; }\n"
      "module Edge {\n"
      "#ifdef USE_ALT\n"
      "if (sel) { /* then open */\n"
      "y = { W'h3, 4'b0011 }; /* stmt end */\n"
      "} // end then\n"
      "else if (a == 0x9a) {\n"
      "y = 8'a ^ 8#a;\n"
      "} /* end else-if */\n"
      "else {\n"
      "y = MAKE_MASK(a);\n"
      "} /* end else */\n"
      "#else\n"
      "y =\n"
      "#ifdef INVERT_OUT\n"
      "a\n"
      "#else\n"
      "-a\n"
      "#endif\n"
      ";\n"
      "#endif\n"
      "} // end module\n";

  verifySourceIdempotentAndContains(
      rec, commentAndPp,
      {
          "#include \"defs.nh\"",
          "#define MAKE_MASK(w)",
          "}; /* end struct */",
          "if (sel) { /* then open */",
          "y = { W'h3, 4'b0011 }; /* stmt end */",
          "} // end then\n    else if (a == 0x9a) {",
          "y = 8'a ^ 8#a;",
          "} /* end else-if */\n    else {",
          "} /* end else */",
          "#else\n        -a\n#endif",
          "} // end module",
      });
}

void testLongConcatenationsAndConditionalExpressions(CheckRecorder &rec) {
  const std::string exprSrc =
      "declare ExprMod {\n"
      "    input s0, s1, s2;\n"
      "    input byte0[4], byte1[4], byte2[4], byte3[4], byte4[4], byte5[4], byte6[4], byte7[4];\n"
      "    output wide_out[64], mux_out[8], cond_out[8];\n"
      "}\n"
      "module ExprMod {\n"
      "    wire hi[4], lo[4];\n"
      "    {\n"
      "    hi,\n"
      "    lo\n"
      "    } = { byte0, byte1 };\n"
      "    wide_out = { byte0, byte1, byte2, byte3, byte4, byte5, byte6, byte7, byte0, byte1, byte2, byte3, byte4, byte5, byte6, byte7 };\n"
      "    mux_out = s0 ? { byte0[3:0], byte1[3:0] } : s1 ? (s2 ? { byte2[3:0], byte3[3:0] } : { byte4[3:0], byte5[3:0] }) : { byte6[3:0], byte7[3:0] };\n"
      "    cond_out = if (s0) { hi, lo } else { lo, hi };\n"
      "}\n";

  verifySourceIdempotentAndContains(
      rec, exprSrc,
      {
          "    {\n        hi,\n        lo\n    } = { byte0, byte1 };",
          "wide_out = {",
          "\n        byte",
          "mux_out = s0 ? { byte0[3 : 0], byte1[3 : 0] } :",
          "cond_out = if (s0) { hi, lo } else { lo, hi };",
      });

  std::string formatted = formatNsxSource(exprSrc);
  std::size_t pos = 0;
  while (pos < formatted.size()) {
    std::size_t nl = formatted.find('\n', pos);
    std::size_t len =
        (nl == std::string::npos) ? (formatted.size() - pos) : (nl - pos);
    FMT_EXPECT(rec, len <= 100U);
    if (nl == std::string::npos)
      break;
    pos = nl + 1;
  }

  // Range formatting only the long concatenation & mux lines is also idempotent
  std::string partial = formatNsxRange(exprSrc, 12, 14);
  FMT_EXPECT(rec, partial != exprSrc);
  int adjEnd = 14 + (countLines(partial) - countLines(exprSrc));
  FMT_EXPECT(rec, formatNsxRange(partial, 12, adjEnd) == partial);
}

} // namespace

bool runFormatRangeTests() {
  CheckRecorder rec;
  testNestedRangeAndOuterByteInvariance(rec);
  testSingleLineExpansionAndAdjustedRangeIdempotence(rec);
  testRangeBoundariesClampingAndMultilineSpans(rec);
  testBlockTrailingCommentsAndPreprocessorEdgeCases(rec);
  testLongConcatenationsAndConditionalExpressions(rec);
  return rec.passed();
}

#undef FMT_EXPECT

} // namespace nsx::test
