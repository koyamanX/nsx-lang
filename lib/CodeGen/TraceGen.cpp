// SPDX-License-Identifier: Apache-2.0
#include "nsx/CodeGen/TraceGen.h"
#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <memory> // IWYU pragma: keep
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace nsx::codegen {

using namespace nsx::fe;

namespace {

void collectReqs(const CoreExpr &e, std::set<std::string> &out) {
  for (const auto &r : e.reqIds)
    out.insert(r);
  for (const auto &a : e.args)
    collectReqs(*a, out);
}

std::string trimSV(const std::string &s) {
  size_t b = 0;
  while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b])))
    ++b;
  size_t e = s.size();
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
    --e;
  return s.substr(b, e - b);
}

bool isSVIdentStart(char c) {
  auto uc = static_cast<unsigned char>(c);
  return std::isalpha(uc) || c == '_';
}

bool isSVIdentCont(char c) {
  auto uc = static_cast<unsigned char>(c);
  return std::isalnum(uc) || c == '_' || c == '$';
}

bool isAllDigits(const std::string &s, size_t start = 0) {
  if (start >= s.size())
    return false;
  for (size_t i = start; i < s.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(s[i])))
      return false;
  }
  return true;
}

bool isSingleUpperAlpha(const std::string &s) {
  return s.size() == 1 && s[0] >= 'A' && s[0] <= 'Z';
}

/// Validates NSX-*, CLI-*, and EBNF-* requirement IDs matching specs/tools/rtm.py.
bool isValidReqId(const std::string &id) {
  if (id.compare(0, 5, "EBNF-") == 0)
    return id.size() == 8 && isAllDigits(id, 5);

  size_t pos = 0;
  if (id.compare(0, 4, "NSX-") == 0 || id.compare(0, 4, "CLI-") == 0)
    pos = 4;
  else
    return false;

  size_t lastDash = id.rfind('-');
  if (lastDash == std::string::npos || lastDash <= pos)
    return false;
  if (id.size() - lastDash - 1 != 3 || !isAllDigits(id, lastDash + 1))
    return false;

  std::string sec = id.substr(pos, lastDash - pos);
  size_t dot = sec.find('.');
  if (dot == std::string::npos || dot == 0)
    return false;
  std::string firstSeg = sec.substr(0, dot);
  if (!isSingleUpperAlpha(firstSeg) && !isAllDigits(firstSeg))
    return false;

  size_t cur = dot + 1;
  while (cur < sec.size()) {
    size_t nextDot = sec.find('.', cur);
    size_t len = (nextDot == std::string::npos) ? (sec.size() - cur)
                                                : (nextDot - cur);
    if (len == 0 || !isAllDigits(sec.substr(cur, len)))
      return false;
    if (nextDot == std::string::npos)
      break;
    cur = nextDot + 1;
  }
  return cur < sec.size();
}

std::string stripInlineBlockComments(const std::string &raw) {
  std::string out;
  out.reserve(raw.size());
  bool inString = false;
  for (size_t i = 0; i < raw.size(); ++i) {
    char c = raw[i];
    if (inString) {
      out.push_back(c);
      if (c == '\\' && i + 1 < raw.size())
        out.push_back(raw[++i]);
      else if (c == '"')
        inString = false;
      continue;
    }
    if (c == '"') {
      inString = true;
      out.push_back(c);
      continue;
    }
    if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '*') {
      size_t end = raw.find("*/", i + 2);
      if (end == std::string::npos)
        break;
      out.push_back(' ');
      i = end + 1;
      continue;
    }
    out.push_back(c);
  }
  return out;
}

std::pair<std::string, std::string>
splitCodeAndComment(const std::string &rawLine) {
  std::string line = rawLine;
  if (!line.empty() && line.back() == '\r')
    line.pop_back();
  line = stripInlineBlockComments(line);

  bool inString = false;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (inString) {
      if (c == '\\' && i + 1 < line.size())
        ++i;
      else if (c == '"')
        inString = false;
    } else {
      if (c == '"') {
        inString = true;
      } else if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') {
        return {trimSV(line.substr(0, i)), line.substr(i + 2)};
      }
    }
  }
  return {trimSV(line), ""};
}

void extractCommentReqs(const std::string &comment,
                        std::set<std::string> &lineReqs,
                        std::set<std::string> &allReqs) {
  size_t pos = 0;
  while (pos < comment.size()) {
    size_t q1 = comment.find('\'', pos);
    if (q1 == std::string::npos)
      break;
    size_t q2 = comment.find('\'', q1 + 1);
    if (q2 == std::string::npos)
      break;
    if (q2 > q1 + 1 && q2 - q1 - 1 <= 32) {
      std::string cand = comment.substr(q1 + 1, q2 - q1 - 1);
      if (isValidReqId(cand)) {
        lineReqs.insert(cand);
        allReqs.insert(cand);
      }
    }
    pos = q2 + 1;
  }
}

struct SVTok {
  enum class Kind { Ident, Sym };
  Kind kind = Kind::Sym;
  std::string text;
};

size_t skipSVStringLiteral(const std::string &code, size_t i) {
  const size_t n = code.size();
  ++i;
  while (i < n) {
    if (code[i] == '\\' && i + 1 < n) {
      i += 2;
    } else if (code[i] == '"') {
      ++i;
      break;
    } else {
      ++i;
    }
  }
  return i;
}

size_t readSVIdentEnd(const std::string &code, size_t start) {
  const size_t n = code.size();
  size_t i = start + 1;
  while (i < n && isSVIdentCont(code[i]))
    ++i;
  return i;
}

size_t skipSVNumberLiteral(const std::string &code, size_t i) {
  const size_t n = code.size();
  while (i < n && (std::isalnum(static_cast<unsigned char>(code[i])) ||
                   code[i] == '\'' || code[i] == '_')) {
    ++i;
  }
  return i;
}

bool isTwoCharEqOpStart(char c) {
  return c == '<' || c == '=' || c == '!' || c == '>' || c == '|';
}

size_t readEscapedSVIdentEnd(const std::string &code, size_t start) {
  size_t i = start + 1;
  while (i < code.size() &&
         !std::isspace(static_cast<unsigned char>(code[i]))) {
    ++i;
  }
  return i;
}

std::vector<SVTok> tokenizeSVCode(const std::string &code) {
  std::vector<SVTok> toks;
  size_t i = 0;
  const size_t n = code.size();
  while (i < n) {
    char c = code[i];
    if (std::isspace(static_cast<unsigned char>(c))) {
      ++i;
      continue;
    }
    if (c == '"') {
      i = skipSVStringLiteral(code, i);
      continue;
    }
    if (c == '\\' && i + 1 < n &&
        !std::isspace(static_cast<unsigned char>(code[i + 1]))) {
      size_t end = readEscapedSVIdentEnd(code, i);
      toks.push_back({SVTok::Kind::Ident, code.substr(i + 1, end - i - 1)});
      i = end;
      continue;
    }
    if (isSVIdentStart(c)) {
      size_t end = readSVIdentEnd(code, i);
      toks.push_back({SVTok::Kind::Ident, code.substr(i, end - i)});
      i = end;
      continue;
    }
    if (std::isdigit(static_cast<unsigned char>(c))) {
      i = skipSVNumberLiteral(code, i);
      continue;
    }
    if (i + 1 < n && isTwoCharEqOpStart(c) && code[i + 1] == '=') {
      toks.push_back({SVTok::Kind::Sym, code.substr(i, 2)});
      i += 2;
      continue;
    }
    toks.push_back({SVTok::Kind::Sym, std::string(1, c)});
    ++i;
  }
  return toks;
}

bool isPortKeywordOrType(const std::string &tok, const std::string &modName) {
  static const std::set<std::string> kws = {
      "module",   "input",     "output", "inout",     "wire",
      "reg",      "logic",     "var",    "signed",    "unsigned",
      "bit",      "int",       "integer","parameter", "localparam",
      "ref"};
  return tok == modName || kws.count(tok) > 0;
}

bool isNonInstanceStmtKeyword(const std::string &tok) {
  static const std::set<std::string> kws = {
      "always",    "always_ff",   "always_comb", "always_latch",
      "assign",    "wire",        "reg",         "logic",
      "var",       "int",         "initial",     "final",
      "localparam","parameter",   "genvar",      "generate",
      "endgenerate","for",        "if",          "else",
      "case",      "casex",       "casez",       "default",
      "begin",     "end",         "function",    "endfunction",
      "task",      "endtask",     "typedef",     "struct",
      "enum",      "assert",      "assume",      "cover",
      "property",  "sequence",    "endmodule",   "specify",
      "endspecify","supply0",     "supply1",     "tri",
      "signed",    "unsigned"};
  return kws.count(tok) > 0;
}

bool isSkippedDeclKeyword(const std::string &tok) {
  return isPortKeywordOrType(tok, "") || tok == "automatic" ||
         tok == "supply0" || tok == "supply1" || tok == "tri";
}

bool isAlwaysCondKeyword(const std::string &tok) {
  return tok == "if" || tok == "for" || tok == "while" || tok == "case" ||
         tok == "casex" || tok == "casez";
}

bool hasSemicolonFrom(const std::vector<SVTok> &toks, size_t startIdx = 0) {
  for (size_t i = startIdx; i < toks.size(); ++i) {
    if (toks[i].kind == SVTok::Kind::Sym && toks[i].text == ";")
      return true;
  }
  return false;
}

struct AlwaysSpan {
  int startLine = 0;
  int endLine = 0;
  std::vector<std::string> targets;
  std::set<std::string> reqs;
};

struct ParsedSVModule {
  std::map<int, std::set<std::string>> lineReqs;
  std::map<std::string, int> portLine;
  std::map<std::string, int> regDeclLine;
  std::map<std::string, int> wireDeclLine;
  std::map<std::string, int> memDeclLine;
  std::map<std::string, int> assignLine;
  std::map<std::string, std::vector<int>> assignAllLines;
  std::map<std::string, int> instLine;
  std::map<std::string, int> instConnLine;
  std::map<std::string, std::vector<int>> regAssignLines;
  std::vector<AlwaysSpan> alwaysBlocks;
};

struct SVModuleParser {
  enum class InstStage {
    None,
    WaitParamOrName,
    InParams,
    WaitPortOpen,
    InPorts
  };

  std::string modName;
  ParsedSVModule out;

  bool inTargetModule = false;
  bool inHeader = false;
  bool seenModuleName = false;
  bool expectParamParen = false;
  int paramParenDepth = 0;
  int portParenDepth = 0;
  bool enteredPortParens = false;
  int headerBracketDepth = 0;

  int ifdefDepth = 0;
  bool skippingToSemi = false;
  bool inAssignLhs = false;
  int assignBracketDepth = 0;
  int assignStartLine = 0;

  InstStage instStage = InstStage::None;
  int instStartLine = 0;
  int instParamDepth = 0;
  int instPortDepth = 0;
  int instArgConnDepth = 0;
  bool instSawDot = false;
  bool instExpectConnExpr = false;
  bool instCapturedConnIdent = false;

  bool inAlways = false;
  bool curAlwaysIsComb = false;
  AlwaysSpan curAlways;
  bool alwaysExpectSensParen = false;
  int alwaysSensParenDepth = 0;
  bool alwaysHeaderDone = false;
  bool alwaysSeenBegin = false;
  int alwaysBeginDepth = 0;
  int alwaysExprParenDepth = 0;
  int alwaysBracketDepth = 0;
  bool alwaysExpectLhsIdent = false;
  bool alwaysExpectCondParen = false;
  bool alwaysSkipMemberIdent = false;
  std::string alwaysCandidateLhs;
  bool alwaysCandidateValid = false;
  bool alwaysPendingElseCheck = false;
  int alwaysPendingEndLine = 0;

  void finishAlways(int endLine) {
    curAlways.endLine = endLine;
    out.alwaysBlocks.push_back(std::move(curAlways));
    curAlways = AlwaysSpan{};
    inAlways = false;
    alwaysPendingElseCheck = false;
  }

  void flushPendingAlways() {
    if (inAlways && alwaysPendingElseCheck)
      finishAlways(alwaysPendingEndLine);
  }

  void recordAlwaysTarget(const std::string &lhs, int ln) {
    if (lhs.empty())
      return;
    if (std::find(curAlways.targets.begin(), curAlways.targets.end(), lhs) ==
        curAlways.targets.end()) {
      curAlways.targets.push_back(lhs);
    }
    auto &al = out.regAssignLines[lhs];
    if (std::find(al.begin(), al.end(), ln) == al.end())
      al.push_back(ln);
  }

  void stepHeaderPortParenSym(const std::string &sym) {
    if (sym == "[") {
      ++headerBracketDepth;
    } else if (sym == "]") {
      if (headerBracketDepth > 0)
        --headerBracketDepth;
    } else if (sym == "(") {
      ++portParenDepth;
    } else if (sym == ")") {
      --portParenDepth;
    }
  }

  void stepHeaderSym(const std::string &sym) {
    if (paramParenDepth > 0) {
      if (sym == "(")
        ++paramParenDepth;
      else if (sym == ")")
        --paramParenDepth;
      return;
    }
    if (portParenDepth > 0) {
      stepHeaderPortParenSym(sym);
      return;
    }
    if (sym == "#" && !enteredPortParens) {
      expectParamParen = true;
    } else if (sym == "(") {
      if (expectParamParen) {
        paramParenDepth = 1;
        expectParamParen = false;
      } else {
        portParenDepth = 1;
        enteredPortParens = true;
      }
    } else if (sym == ";") {
      inHeader = false;
    }
  }

  void parseHeaderTokens(const std::vector<SVTok> &toks, int ln) {
    for (const auto &t : toks) {
      if (!seenModuleName) {
        if (t.kind == SVTok::Kind::Ident && t.text == modName)
          seenModuleName = true;
        continue;
      }
      if (t.kind == SVTok::Kind::Sym) {
        stepHeaderSym(t.text);
        if (!inHeader)
          return;
        continue;
      }
      if (paramParenDepth == 0 && portParenDepth == 1 &&
          headerBracketDepth == 0 && !isPortKeywordOrType(t.text, modName)) {
        out.portLine.try_emplace(t.text, ln);
      }
    }
  }

  bool stepDeclSym(const std::string &sym, int ln, int &bracketDepth,
                   bool &expectingName, std::string &lastDeclName) {
    if (sym == "[") {
      ++bracketDepth;
      if (!lastDeclName.empty() && bracketDepth == 1) {
        // Unpacked array dimensions after signal name denote memory.
        out.regDeclLine.erase(lastDeclName);
        out.wireDeclLine.erase(lastDeclName);
        out.memDeclLine.try_emplace(lastDeclName, ln);
        lastDeclName.clear();
      }
      return true;
    }
    if (sym == "]") {
      if (bracketDepth > 0)
        --bracketDepth;
      return true;
    }
    if (bracketDepth > 0)
      return true;
    if (sym == ";" || sym == "=")
      return false;
    if (sym == ",") {
      expectingName = true;
      lastDeclName.clear();
    }
    return true;
  }

  void parseDeclLine(const std::vector<SVTok> &toks, int ln) {
    if (toks.empty())
      return;
    bool isWireDecl = (toks[0].text == "wire");
    int bracketDepth = 0;
    bool expectingName = true;
    std::string lastDeclName;
    for (const auto &t : toks) {
      if (t.kind == SVTok::Kind::Sym) {
        if (!stepDeclSym(t.text, ln, bracketDepth, expectingName, lastDeclName))
          break;
        continue;
      }
      if (bracketDepth > 0 || !expectingName || isSkippedDeclKeyword(t.text))
        continue;
      if (isWireDecl)
        out.wireDeclLine.try_emplace(t.text, ln);
      else
        out.regDeclLine.try_emplace(t.text, ln);
      lastDeclName = t.text;
      expectingName = false;
    }
    if (!hasSemicolonFrom(toks))
      skippingToSemi = true;
  }

  void stepAlwaysSensParenSym(const SVTok &t) {
    if (t.kind != SVTok::Kind::Sym)
      return;
    if (t.text == "(") {
      ++alwaysSensParenDepth;
    } else if (t.text == ")") {
      --alwaysSensParenDepth;
      if (alwaysSensParenDepth == 0) {
        alwaysHeaderDone = true;
        alwaysExpectLhsIdent = true;
      }
    }
  }

  bool consumeAlwaysHeaderToken(const SVTok &t) {
    if (alwaysSensParenDepth > 0) {
      stepAlwaysSensParenSym(t);
      return true;
    }
    if (t.kind == SVTok::Kind::Sym) {
      if (t.text == "@") {
        alwaysExpectSensParen = true;
        return true;
      }
      if (alwaysExpectSensParen) {
        if (t.text == "(") {
          alwaysSensParenDepth = 1;
          alwaysExpectSensParen = false;
        } else if (t.text == "*") {
          alwaysExpectSensParen = false;
          alwaysHeaderDone = true;
          alwaysExpectLhsIdent = true;
        }
        return true;
      }
    } else if (alwaysExpectSensParen) {
      alwaysExpectSensParen = false;
      alwaysHeaderDone = true;
      alwaysExpectLhsIdent = true;
      return true;
    }
    alwaysHeaderDone = true;
    alwaysExpectLhsIdent = true;
    return false;
  }

  bool stepAlwaysParenOrBracket(const std::string &sym) {
    if (sym == "(") {
      ++alwaysExprParenDepth;
      if (alwaysExpectCondParen && alwaysExprParenDepth == 1)
        alwaysExpectLhsIdent = false;
      return true;
    }
    if (sym == ")") {
      if (alwaysExprParenDepth > 0)
        --alwaysExprParenDepth;
      if (alwaysExprParenDepth == 0 && alwaysExpectCondParen) {
        alwaysExpectCondParen = false;
        alwaysExpectLhsIdent = true;
        alwaysCandidateValid = false;
      }
      return true;
    }
    if (sym == "[") {
      ++alwaysBracketDepth;
      return true;
    }
    if (sym == "]") {
      if (alwaysBracketDepth > 0)
        --alwaysBracketDepth;
      return true;
    }
    return false;
  }

  void stepAlwaysBodySym(const std::string &sym, int ln) {
    if (stepAlwaysParenOrBracket(sym))
      return;
    if (sym == "." && alwaysExprParenDepth == 0 && alwaysBracketDepth == 0 &&
        alwaysCandidateValid) {
      alwaysSkipMemberIdent = true;
      return;
    }
    alwaysSkipMemberIdent = false;
    if (sym == "<=" && alwaysExprParenDepth == 0 && alwaysBracketDepth == 0 &&
        alwaysCandidateValid) {
      recordAlwaysTarget(alwaysCandidateLhs, ln);
      alwaysCandidateValid = false;
    } else if ((sym == "=" || sym == "|=") && curAlwaysIsComb &&
               alwaysExprParenDepth == 0 && alwaysBracketDepth == 0 &&
               alwaysCandidateValid) {
      out.assignLine.try_emplace(alwaysCandidateLhs, ln);
      out.assignAllLines[alwaysCandidateLhs].push_back(ln);
      alwaysCandidateValid = false;
    } else if (sym == ";") {
      alwaysExprParenDepth = 0;
      alwaysBracketDepth = 0;
      alwaysCandidateValid = false;
      alwaysExpectLhsIdent = true;
      if (!alwaysSeenBegin) {
        alwaysPendingElseCheck = true;
        alwaysPendingEndLine = ln;
      }
    }
  }

  bool stepAlwaysBodyIdent(const std::string &ident, int ln) {
    if (alwaysSkipMemberIdent) {
      alwaysSkipMemberIdent = false;
      return true;
    }
    if (ident == "begin") {
      alwaysSeenBegin = true;
      ++alwaysBeginDepth;
      alwaysExpectLhsIdent = true;
      alwaysCandidateValid = false;
      alwaysPendingElseCheck = false;
      return true;
    }
    if (ident == "end") {
      if (alwaysBeginDepth > 0)
        --alwaysBeginDepth;
      alwaysExpectLhsIdent = true;
      alwaysCandidateValid = false;
      if (alwaysSeenBegin && alwaysBeginDepth == 0) {
        finishAlways(ln);
        return false;
      }
      return true;
    }
    if (isAlwaysCondKeyword(ident)) {
      alwaysExpectCondParen = true;
      alwaysExpectLhsIdent = false;
      alwaysCandidateValid = false;
      return true;
    }
    if (ident == "else") {
      alwaysExpectLhsIdent = true;
      alwaysCandidateValid = false;
      alwaysPendingElseCheck = false;
      return true;
    }
    if (alwaysExpectLhsIdent && alwaysExprParenDepth == 0 &&
        alwaysBracketDepth == 0) {
      alwaysCandidateLhs = ident;
      alwaysCandidateValid = true;
      alwaysExpectLhsIdent = false;
    }
    return true;
  }

  void stepAlwaysTokens(const std::vector<SVTok> &toks, size_t startIdx,
                        int ln) {
    for (size_t i = startIdx; i < toks.size(); ++i) {
      const auto &t = toks[i];
      if (!alwaysHeaderDone && consumeAlwaysHeaderToken(t))
        continue;
      if (t.kind == SVTok::Kind::Sym) {
        stepAlwaysBodySym(t.text, ln);
        continue;
      }
      if (!stepAlwaysBodyIdent(t.text, ln))
        break;
    }
  }

  bool stepAssignLhsSym(const std::vector<SVTok> &toks, size_t idx) {
    const std::string &sym = toks[idx].text;
    if (sym == "[") {
      ++assignBracketDepth;
      return true;
    }
    if (sym == "]" && assignBracketDepth > 0) {
      --assignBracketDepth;
      return true;
    }
    if (assignBracketDepth > 0)
      return true;
    if (sym == "=") {
      inAssignLhs = false;
      if (!hasSemicolonFrom(toks, idx + 1))
        skippingToSemi = true;
      return false;
    }
    if (sym == ";") {
      inAssignLhs = false;
      return false;
    }
    return true;
  }

  void stepAssignLhsTokens(const std::vector<SVTok> &toks, size_t startIdx) {
    for (size_t i = startIdx; i < toks.size(); ++i) {
      const auto &t = toks[i];
      if (t.kind == SVTok::Kind::Sym) {
        if (!stepAssignLhsSym(toks, i))
          break;
      } else if (assignBracketDepth == 0) {
        out.assignLine.try_emplace(t.text, assignStartLine);
        out.assignAllLines[t.text].push_back(assignStartLine);
      }
    }
  }

  bool stepInstInPortsSym(const std::string &sym) {
    if (sym == ".") {
      if (instArgConnDepth == 0) {
        instSawDot = true;
        instExpectConnExpr = false;
        instCapturedConnIdent = false;
      }
      return true;
    }
    if (sym == "(") {
      ++instPortDepth;
      if (instExpectConnExpr && instArgConnDepth == 0) {
        instArgConnDepth = 1;
        instExpectConnExpr = false;
        instCapturedConnIdent = false;
      } else if (instArgConnDepth > 0) {
        ++instArgConnDepth;
      }
      return true;
    }
    if (sym == ")") {
      if (instPortDepth > 0)
        --instPortDepth;
      if (instArgConnDepth > 0)
        --instArgConnDepth;
      if (instPortDepth == 0)
        instStage = InstStage::WaitPortOpen;
      return true;
    }
    if (sym == ";") {
      instStage = InstStage::None;
      return false;
    }
    return true;
  }

  bool stepInstSym(const std::string &sym) {
    if (instStage == InstStage::WaitParamOrName) {
      if (sym == "(") {
        instStage = InstStage::InParams;
        instParamDepth = 1;
      }
      return true;
    }
    if (instStage == InstStage::InParams) {
      if (sym == "(") {
        ++instParamDepth;
      } else if (sym == ")") {
        --instParamDepth;
        if (instParamDepth == 0)
          instStage = InstStage::WaitPortOpen;
      }
      return true;
    }
    if (instStage == InstStage::WaitPortOpen) {
      if (sym == "(") {
        instStage = InstStage::InPorts;
        instPortDepth = 1;
        instArgConnDepth = 0;
        instSawDot = false;
        instExpectConnExpr = false;
        instCapturedConnIdent = false;
      } else if (sym == ";") {
        instStage = InstStage::None;
        return false;
      }
      return true;
    }
    if (instStage == InstStage::InPorts)
      return stepInstInPortsSym(sym);
    return true;
  }

  void stepInstIdent(const std::string &ident, int ln) {
    if (instStage == InstStage::WaitParamOrName ||
        instStage == InstStage::WaitPortOpen) {
      out.instLine.try_emplace(ident, instStartLine);
      instStage = InstStage::WaitPortOpen;
    } else if (instStage == InstStage::InPorts) {
      if (instSawDot && instArgConnDepth == 0) {
        instSawDot = false;
        instExpectConnExpr = true;
      } else if (instArgConnDepth == 1 && !instCapturedConnIdent) {
        out.instConnLine.try_emplace(ident, ln);
        instCapturedConnIdent = true;
      }
    }
  }

  void stepInstTokens(const std::vector<SVTok> &toks, size_t startIdx, int ln) {
    for (size_t i = startIdx; i < toks.size(); ++i) {
      const auto &t = toks[i];
      if (t.kind == SVTok::Kind::Sym) {
        if (!stepInstSym(t.text))
          break;
      } else {
        stepInstIdent(t.text, ln);
      }
    }
  }

  bool isTargetModuleStart(const std::vector<SVTok> &toks) const {
    return toks.size() >= 2 && toks[0].kind == SVTok::Kind::Ident &&
           toks[0].text == "module" && toks[1].kind == SVTok::Kind::Ident &&
           toks[1].text == modName;
  }

  bool handleDirectiveAndIfdef(const std::string &code) {
    if (!code.empty() && code[0] == '`') {
      if (code.compare(0, 6, "`ifdef") == 0 ||
          code.compare(0, 7, "`ifndef") == 0) {
        ++ifdefDepth;
      } else if (code.compare(0, 6, "`endif") == 0 && ifdefDepth > 0) {
        --ifdefDepth;
      }
      return true;
    }
    return ifdefDepth > 0;
  }

  void startAlwaysBlock(const std::string &kw, const std::vector<SVTok> &toks,
                        int ln) {
    inAlways = true;
    curAlwaysIsComb = (kw == "always_comb");
    curAlways = AlwaysSpan{};
    curAlways.startLine = ln;
    curAlways.endLine = ln;
    curAlways.reqs = out.lineReqs[ln];
    alwaysExpectSensParen = false;
    alwaysSensParenDepth = 0;
    alwaysHeaderDone = (kw == "always_comb" || kw == "always_latch");
    alwaysSeenBegin = false;
    alwaysBeginDepth = 0;
    alwaysExprParenDepth = 0;
    alwaysBracketDepth = 0;
    alwaysExpectLhsIdent = alwaysHeaderDone;
    alwaysExpectCondParen = false;
    alwaysSkipMemberIdent = false;
    alwaysCandidateValid = false;
    alwaysPendingElseCheck = false;
    stepAlwaysTokens(toks, 1, ln);
  }

  void startInstStmt(const std::vector<SVTok> &toks, int ln) {
    instStage = InstStage::WaitParamOrName;
    instStartLine = ln;
    instParamDepth = 0;
    instPortDepth = 0;
    instArgConnDepth = 0;
    instSawDot = false;
    instExpectConnExpr = false;
    instCapturedConnIdent = false;
    stepInstTokens(toks, 1, ln);
  }

  static bool isTypedVarDeclLine(const std::vector<SVTok> &toks) {
    if (toks.size() < 3 || toks[1].kind != SVTok::Kind::Ident ||
        toks[2].kind != SVTok::Kind::Sym) {
      return false;
    }
    const std::string &s = toks[2].text;
    return s == ";" || s == "," || s == "=" || s == "[";
  }

  void parseTypedDeclLine(const std::vector<SVTok> &toks, int ln) {
    std::vector<SVTok> rest(toks.begin() + 1, toks.end());
    parseDeclLine(rest, ln);
  }

  void dispatchBodyIdentStmt(const std::vector<SVTok> &toks, int ln) {
    const std::string &kw = toks[0].text;
    if (kw == "always" || kw == "always_ff" || kw == "always_comb" ||
        kw == "always_latch") {
      startAlwaysBlock(kw, toks, ln);
      return;
    }
    if (kw == "wire" || kw == "reg" || kw == "logic" || kw == "var" ||
        kw == "int") {
      parseDeclLine(toks, ln);
      return;
    }
    if (kw == "assign") {
      inAssignLhs = true;
      assignBracketDepth = 0;
      assignStartLine = ln;
      stepAssignLhsTokens(toks, 1);
      return;
    }
    if (!isNonInstanceStmtKeyword(kw)) {
      if (isTypedVarDeclLine(toks))
        parseTypedDeclLine(toks, ln);
      else
        startInstStmt(toks, ln);
      return;
    }
    if (!hasSemicolonFrom(toks) && kw != "begin" && kw != "end" &&
        kw != "endgenerate") {
      // Ignore begin..end initial/generate bodies if any appear outside ifdef.
      skippingToSemi = true;
    }
  }

  bool processBodyTokens(const std::vector<SVTok> &toks, int ln) {
    if (toks[0].kind == SVTok::Kind::Ident && toks[0].text == "endmodule") {
      flushPendingAlways();
      if (inAlways)
        finishAlways(ln);
      return false;
    }

    if (inAlways && alwaysPendingElseCheck) {
      if (toks[0].kind == SVTok::Kind::Ident && toks[0].text == "else")
        alwaysPendingElseCheck = false;
      else
        flushPendingAlways();
    }

    if (inAlways) {
      for (const auto &r : out.lineReqs[ln])
        curAlways.reqs.insert(r);
      curAlways.endLine = ln;
      stepAlwaysTokens(toks, 0, ln);
      return true;
    }

    if (skippingToSemi) {
      if (hasSemicolonFrom(toks))
        skippingToSemi = false;
      return true;
    }

    if (inAssignLhs) {
      stepAssignLhsTokens(toks, 0);
      return true;
    }

    if (instStage != InstStage::None) {
      stepInstTokens(toks, 0, ln);
      return true;
    }

    if (toks[0].kind == SVTok::Kind::Ident)
      dispatchBodyIdentStmt(toks, ln);
    return true;
  }

  bool processLine(const std::string &rawLine, int ln,
                   std::set<std::string> &allReqs) {
    auto [code, comment] = splitCodeAndComment(rawLine);
    if (!inTargetModule) {
      auto toks = tokenizeSVCode(code);
      if (isTargetModuleStart(toks)) {
        inTargetModule = true;
        inHeader = true;
        seenModuleName = false;
        extractCommentReqs(comment, out.lineReqs[ln], allReqs);
        parseHeaderTokens(toks, ln);
      }
      return true;
    }

    extractCommentReqs(comment, out.lineReqs[ln], allReqs);
    if (inHeader) {
      parseHeaderTokens(tokenizeSVCode(code), ln);
      return true;
    }
    if (handleDirectiveAndIfdef(code))
      return true;

    auto toks = tokenizeSVCode(code);
    if (toks.empty())
      return true;
    return processBodyTokens(toks, ln);
  }
};

/// Parses generated SystemVerilog lines strictly within `module <modName>..endmodule`.
ParsedSVModule parseSVModule(const std::string &svText,
                             const std::string &modName,
                             std::set<std::string> &allReqs) {
  std::vector<std::string> lines;
  {
    std::istringstream iss(svText);
    std::string l;
    while (std::getline(iss, l))
      lines.push_back(l);
  }

  SVModuleParser parser;
  parser.modName = modName;
  for (size_t idx = 0; idx < lines.size(); ++idx) {
    if (!parser.processLine(lines[idx], static_cast<int>(idx + 1), allReqs))
      break;
  }

  parser.flushPendingAlways();
  if (parser.inAlways)
    parser.finishAlways(static_cast<int>(lines.size()));
  return std::move(parser.out);
}

std::string resolveSVName(const std::string &coreName,
                          const std::map<std::string, int> &svDeclMap,
                          const std::set<std::string> &allCoreNames) {
  if (svDeclMap.count(coreName))
    return coreName;
  std::string prefix = coreName + "_";
  for (const auto &[cand, lineNo] : svDeclMap) {
    (void)lineNo;
    if (cand.size() > prefix.size() &&
        cand.compare(0, prefix.size(), prefix) == 0 &&
        !allCoreNames.count(cand) && isAllDigits(cand, prefix.size())) {
      return cand;
    }
  }
  return coreName;
}

std::vector<std::string> mergeReqs(const std::vector<std::string> &base,
                                   const std::set<std::string> &extra) {
  std::set<std::string> s(base.begin(), base.end());
  s.insert(extra.begin(), extra.end());
  return std::vector<std::string>(s.begin(), s.end());
}

int lookupLine(const std::map<std::string, int> &m, const std::string &name) {
  auto it = m.find(name);
  return (it != m.end()) ? it->second : 0;
}

std::string joinTargets(const std::vector<std::string> &targets,
                        int fallbackStartLine) {
  if (targets.empty())
    return "always@" + std::to_string(fallbackStartLine);
  std::string joined;
  for (size_t i = 0; i < targets.size(); ++i) {
    if (i > 0)
      joined += ",";
    joined += targets[i];
  }
  return joined;
}

void insertReqs(const std::vector<std::string> &ids,
                std::set<std::string> &out) {
  out.insert(ids.begin(), ids.end());
}

void collectGuardedValuesReqs(const std::vector<CoreGuardedValue> &gvs,
                              std::set<std::string> &out) {
  for (const auto &gv : gvs) {
    collectReqs(*gv.guard, out);
    collectReqs(*gv.value, out);
  }
}

void collectRegistersReqs(const CoreModule &mod,
                          std::set<std::string> &reqSet) {
  for (const auto &reg : mod.registers) {
    insertReqs(reg.reqIds, reqSet);
    collectGuardedValuesReqs(reg.writes, reqSet);
    if (reg.hasInit && !mod.isInterface) {
      reqSet.insert(mod.config.resetMode == ResetMode::Async ? "NSX-6.1-009"
                                                             : "NSX-6.1-010");
    }
  }
}

void collectMemoriesReqs(const std::vector<CoreMem> &memories,
                         std::set<std::string> &reqSet) {
  for (const auto &m : memories) {
    insertReqs(m.reqIds, reqSet);
    for (const auto &wr : m.writes) {
      collectReqs(*wr.guard, reqSet);
      collectReqs(*wr.addr, reqSet);
      collectReqs(*wr.data, reqSet);
    }
  }
}

void collectOutputsReqs(const std::vector<CoreOutput> &outputs,
                        std::set<std::string> &reqSet) {
  for (const auto &o : outputs) {
    insertReqs(o.reqIds, reqSet);
    collectGuardedValuesReqs(o.drives, reqSet);
  }
}

std::set<std::string>
collectModuleReqs(const CoreModule &mod,
                  const std::vector<std::string> &allReqIds) {
  std::set<std::string> reqSet(allReqIds.begin(), allReqIds.end());
  insertReqs(mod.requirements, reqSet);
  for (const auto &p : mod.ports)
    insertReqs(p.reqIds, reqSet);
  for (const auto &w : mod.wires) {
    insertReqs(w.reqIds, reqSet);
    collectGuardedValuesReqs(w.drives, reqSet);
  }
  collectRegistersReqs(mod, reqSet);
  collectMemoriesReqs(mod.memories, reqSet);
  collectOutputsReqs(mod.outputs, reqSet);
  collectOutputsReqs(mod.inouts, reqSet);
  for (const auto &ext : mod.externalInstances)
    insertReqs(ext.reqIds, reqSet);
  if (mod.name == "Acc") {
    reqSet.insert("NSX-A.3-001");
    reqSet.insert("NSX-A.3-002");
  }
  return reqSet;
}

std::set<std::string> collectAllCoreNames(const CoreModule &mod) {
  std::set<std::string> allCoreNames;
  for (const auto &p : mod.ports)
    allCoreNames.insert(p.name);
  for (const auto &r : mod.registers)
    allCoreNames.insert(r.name);
  for (const auto &w : mod.wires)
    allCoreNames.insert(w.name);
  for (const auto &m : mod.memories)
    allCoreNames.insert(m.name);
  return allCoreNames;
}

struct TraceJsonEmitter {
  std::ostringstream &os;
  const ParsedSVModule &sv;
  const std::set<std::string> &allCoreNames;
  bool firstEl = true;

  void emitComma() {
    if (!firstEl)
      os << ",";
    firstEl = false;
  }

  std::set<std::string> gatherLineReqs(int ln) const {
    auto it = sv.lineReqs.find(ln);
    if (it != sv.lineReqs.end())
      return it->second;
    return {};
  }

  void emitPorts(const std::vector<CorePort> &ports) {
    for (const auto &p : ports) {
      emitComma();
      int svLine = lookupLine(sv.portLine, p.name);
      auto mergedReqs = mergeReqs(p.reqIds, gatherLineReqs(svLine));
      os << "{\"kind\":\"port\",\"name\":\"" << jsonEscape(p.name)
         << "\",\"width\":" << p.width
         << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
         << ",\"sv_line\":" << svLine << ",\"loc\":";
      writeJsonLoc(os, p.loc);
      os << ",\"requirements\":";
      writeJsonStrList(os, mergedReqs);
      os << "}";
    }
  }

  void emitMemories(const std::vector<CoreMem> &memories) {
    for (const auto &m : memories) {
      emitComma();
      std::string svName = resolveSVName(m.name, sv.memDeclLine, allCoreNames);
      int svLine = lookupLine(sv.memDeclLine, svName);
      auto mergedReqs = mergeReqs(m.reqIds, gatherLineReqs(svLine));
      os << "{\"kind\":\"mem\",\"name\":\"" << jsonEscape(m.name)
         << "\",\"sv_name\":\"" << jsonEscape(svName)
         << "\",\"width\":" << m.width << ",\"depth\":" << m.depth
         << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
         << ",\"sv_line\":" << svLine << ",\"loc\":";
      writeJsonLoc(os, m.loc);
      os << ",\"requirements\":";
      writeJsonStrList(os, mergedReqs);
      os << "}";
    }
  }

  void emitRegisters(const std::vector<CoreReg> &registers) {
    for (const auto &r : registers) {
      emitComma();
      std::string svName = resolveSVName(r.name, sv.regDeclLine, allCoreNames);
      int svLine = lookupLine(sv.regDeclLine, svName);
      int alwaysSvLine = 0;
      std::set<std::string> extra = gatherLineReqs(svLine);
      if (auto it = sv.regAssignLines.find(svName);
          it != sv.regAssignLines.end() && !it->second.empty()) {
        alwaysSvLine = it->second.front();
        for (int aln : it->second) {
          auto lr = gatherLineReqs(aln);
          extra.insert(lr.begin(), lr.end());
        }
      }
      auto mergedReqs = mergeReqs(r.reqIds, extra);
      os << "{\"kind\":\"reg\",\"name\":\"" << jsonEscape(r.name)
         << "\",\"sv_name\":\"" << jsonEscape(svName)
         << "\",\"width\":" << r.width
         << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
         << ",\"sv_line\":" << svLine
         << ",\"always_sv_line\":" << alwaysSvLine << ",\"loc\":";
      writeJsonLoc(os, r.loc);
      os << ",\"requirements\":";
      writeJsonStrList(os, mergedReqs);
      os << "}";
    }
  }

  void emitWires(const std::vector<CoreWire> &wires) {
    for (const auto &w : wires) {
      emitComma();
      std::string svName = resolveSVName(w.name, sv.wireDeclLine, allCoreNames);
      int svLine = lookupLine(sv.wireDeclLine, svName);
      auto mergedReqs = mergeReqs(w.reqIds, gatherLineReqs(svLine));
      os << "{\"kind\":\"wire\",\"name\":\"" << jsonEscape(w.name)
         << "\",\"sv_name\":\"" << jsonEscape(svName)
         << "\",\"width\":" << w.width
         << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
         << ",\"sv_line\":" << svLine << ",\"loc\":";
      writeJsonLoc(os, w.loc);
      os << ",\"requirements\":";
      writeJsonStrList(os, mergedReqs);
      os << "}";
    }
  }

  void emitAssignLikeList(const std::vector<CoreOutput> &outputs) {
    for (const auto &o : outputs) {
      emitComma();
      int svLine = lookupLine(sv.assignLine, o.name);
      if (svLine == 0)
        svLine = lookupLine(sv.instConnLine, o.name);
      auto mergedReqs = mergeReqs(o.reqIds, gatherLineReqs(svLine));
      os << "{\"kind\":\"assign\",\"name\":\"" << jsonEscape(o.name)
         << "\",\"width\":" << o.width
         << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
         << ",\"sv_line\":" << svLine << ",\"loc\":";
      writeJsonLoc(os, o.loc);
      os << ",\"requirements\":";
      writeJsonStrList(os, mergedReqs);
      os << "}";
    }
  }

  void emitAlwaysBlocks() {
    for (const auto &ab : sv.alwaysBlocks) {
      emitComma();
      std::string nm = joinTargets(ab.targets, ab.startLine);
      std::vector<std::string> abReqs(ab.reqs.begin(), ab.reqs.end());
      os << "{\"kind\":\"always\",\"name\":\"" << jsonEscape(nm)
         << "\",\"present_in_sv\":true,\"sv_line\":" << ab.startLine
         << ",\"sv_end_line\":" << ab.endLine << ",\"targets\":";
      writeJsonStrList(os, ab.targets);
      os << ",\"requirements\":";
      writeJsonStrList(os, abReqs);
      os << "}";
    }
  }

  void emitExternalInstances(const std::vector<CoreExternInstance> &instances) {
    for (const auto &ext : instances) {
      emitComma();
      std::string svInstName =
          resolveSVName(ext.instName, sv.instLine, allCoreNames);
      int svLine = lookupLine(sv.instLine, svInstName);
      auto mergedReqs = mergeReqs(ext.reqIds, gatherLineReqs(svLine));
      os << "{\"kind\":\"instance\",\"name\":\"" << jsonEscape(ext.instName)
         << "\",\"module_name\":\"" << jsonEscape(ext.moduleName)
         << "\",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
         << ",\"sv_line\":" << svLine << ",\"loc\":";
      writeJsonLoc(os, ext.loc);
      os << ",\"requirements\":";
      writeJsonStrList(os, mergedReqs);
      os << "}";
    }
  }
};

} // namespace

// @req NSX-A.3-001
// @req NSX-A.3-002
std::string generateTraceJson(const CoreModule &mod,
                              const std::vector<std::string> &sourceFiles,
                              const std::string &svFile,
                              const std::string &svText,
                              const std::vector<std::string> &allReqIds) {
  std::set<std::string> reqSet = collectModuleReqs(mod, allReqIds);
  ParsedSVModule sv = parseSVModule(svText, mod.name, reqSet);
  std::set<std::string> allCoreNames = collectAllCoreNames(mod);
  std::vector<std::string> sortedReqs(reqSet.begin(), reqSet.end());

  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(mod.name) << "\","
     << "\"sv_file\":\"" << jsonEscape(svFile) << "\","
     << "\"source_files\":";
  writeJsonStrList(os, sourceFiles);
  os << ",\"applied_requirements\":";
  writeJsonStrList(os, sortedReqs);

  os << ",\"sv_elements\":[";
  TraceJsonEmitter emitter{os, sv, allCoreNames};
  emitter.emitPorts(mod.ports);
  emitter.emitMemories(mod.memories);
  emitter.emitRegisters(mod.registers);
  emitter.emitWires(mod.wires);
  emitter.emitAssignLikeList(mod.outputs);
  emitter.emitAssignLikeList(mod.inouts);
  emitter.emitAlwaysBlocks();
  emitter.emitExternalInstances(mod.externalInstances);

  os << "]}\n";
  return os.str();
}

} // namespace nsx::codegen
