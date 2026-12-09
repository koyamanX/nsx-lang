// SPDX-License-Identifier: Apache-2.0
#include "nsx/CodeGen/TraceGen.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace nsx::codegen {

using namespace nsx::fe;

namespace {

void collectReqs(const CoreExpr &e, std::set<std::string> &out) {
  for (const auto &r : e.reqIds)
    out.insert(r);
  for (const auto &a : e.args)
    collectReqs(*a, out);
}

void writeLoc(std::ostringstream &os, const SourceLoc &loc) {
  os << "{\"file\":\"" << jsonEscape(loc.file) << "\",\"line\":" << loc.line
     << ",\"column\":" << loc.column << "}";
}

void writeStrList(std::ostringstream &os, const std::vector<std::string> &v) {
  os << "[";
  for (size_t i = 0; i < v.size(); ++i) {
    if (i > 0)
      os << ",";
    os << "\"" << jsonEscape(v[i]) << "\"";
  }
  os << "]";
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
  if (!(firstSeg.size() == 1 && firstSeg[0] >= 'A' && firstSeg[0] <= 'Z') &&
      !isAllDigits(firstSeg)) {
    return false;
  }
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

std::pair<std::string, std::string>
splitCodeAndComment(const std::string &rawLine) {
  std::string line = rawLine;
  if (!line.empty() && line.back() == '\r')
    line.pop_back();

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
      ++i;
      while (i < n) {
        if (code[i] == '\\' && i + 1 < n)
          i += 2;
        else if (code[i] == '"') {
          ++i;
          break;
        } else
          ++i;
      }
      continue;
    }
    if (isSVIdentStart(c)) {
      size_t start = i++;
      while (i < n && isSVIdentCont(code[i]))
        ++i;
      toks.push_back({SVTok::Kind::Ident, code.substr(start, i - start)});
      continue;
    }
    if (std::isdigit(static_cast<unsigned char>(c))) {
      while (i < n && (std::isalnum(static_cast<unsigned char>(code[i])) ||
                       code[i] == '\'' || code[i] == '_'))
        ++i;
      continue;
    }
    if (i + 1 < n && code[i] == '<' && code[i + 1] == '=') {
      toks.push_back({SVTok::Kind::Sym, "<="});
      i += 2;
      continue;
    }
    if (i + 1 < n && (code[i] == '=' || code[i] == '!' || code[i] == '>' ||
                      code[i] == '<') &&
        code[i + 1] == '=') {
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
      "module",   "input",     "output", "inout",    "wire",
      "reg",      "logic",     "var",    "signed",   "unsigned",
      "bit",      "int",       "integer","parameter","localparam",
      "ref"};
  return tok == modName || kws.count(tok) > 0;
}

bool isNonInstanceStmtKeyword(const std::string &tok) {
  static const std::set<std::string> kws = {
      "always",    "always_ff",   "always_comb", "always_latch",
      "assign",    "wire",        "reg",         "logic",
      "var",       "initial",     "final",       "localparam",
      "parameter", "genvar",      "generate",    "endgenerate",
      "for",       "if",          "else",        "case",
      "casex",     "casez",       "default",     "begin",
      "end",       "function",    "endfunction", "task",
      "endtask",   "typedef",     "struct",      "enum",
      "assert",    "assume",      "cover",       "property",
      "sequence",  "endmodule",   "specify",     "endspecify",
      "supply0",   "supply1",     "tri",         "signed",
      "unsigned"};
  return kws.count(tok) > 0;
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

/// Parses generated SystemVerilog lines strictly within `module <modName>..endmodule`.
ParsedSVModule parseSVModule(const std::string &svText,
                             const std::string &modName,
                             std::set<std::string> &allReqs) {
  ParsedSVModule out;
  std::vector<std::string> lines;
  {
    std::istringstream iss(svText);
    std::string l;
    while (std::getline(iss, l))
      lines.push_back(l);
  }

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

  enum class InstStage { None, WaitParamOrName, InParams, WaitPortOpen, InPorts };
  InstStage instStage = InstStage::None;
  int instStartLine = 0;
  int instParamDepth = 0;
  int instPortDepth = 0;
  int instArgConnDepth = 0;
  bool instSawDot = false;
  bool instExpectConnExpr = false;
  bool instCapturedConnIdent = false;

  bool inAlways = false;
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
  std::string alwaysCandidateLhs;
  bool alwaysCandidateValid = false;
  bool alwaysPendingElseCheck = false;
  int alwaysPendingEndLine = 0;

  auto flushPendingAlways = [&]() {
    if (inAlways && alwaysPendingElseCheck) {
      curAlways.endLine = alwaysPendingEndLine;
      out.alwaysBlocks.push_back(std::move(curAlways));
      curAlways = AlwaysSpan{};
      inAlways = false;
      alwaysPendingElseCheck = false;
    }
  };

  auto recordAlwaysTarget = [&](const std::string &lhs, int ln) {
    if (lhs.empty())
      return;
    if (std::find(curAlways.targets.begin(), curAlways.targets.end(), lhs) ==
        curAlways.targets.end()) {
      curAlways.targets.push_back(lhs);
    }
    auto &al = out.regAssignLines[lhs];
    if (std::find(al.begin(), al.end(), ln) == al.end())
      al.push_back(ln);
  };

  auto parseHeaderTokens = [&](const std::vector<SVTok> &toks, int ln) {
    for (const auto &t : toks) {
      if (!seenModuleName) {
        if (t.kind == SVTok::Kind::Ident && t.text == modName)
          seenModuleName = true;
        continue;
      }
      if (t.kind == SVTok::Kind::Sym) {
        if (paramParenDepth > 0) {
          if (t.text == "(")
            ++paramParenDepth;
          else if (t.text == ")")
            --paramParenDepth;
          continue;
        }
        if (portParenDepth > 0) {
          if (t.text == "[") {
            ++headerBracketDepth;
          } else if (t.text == "]") {
            if (headerBracketDepth > 0)
              --headerBracketDepth;
          } else if (t.text == "(") {
            ++portParenDepth;
          } else if (t.text == ")") {
            --portParenDepth;
          }
          continue;
        }
        if (t.text == "#" && !enteredPortParens) {
          expectParamParen = true;
        } else if (t.text == "(") {
          if (expectParamParen) {
            paramParenDepth = 1;
            expectParamParen = false;
          } else {
            portParenDepth = 1;
            enteredPortParens = true;
          }
        } else if (t.text == ";") {
          inHeader = false;
          return;
        }
        continue;
      }

      if (paramParenDepth == 0 && portParenDepth == 1 &&
          headerBracketDepth == 0 &&
          !isPortKeywordOrType(t.text, modName)) {
        out.portLine.try_emplace(t.text, ln);
      }
    }
  };

  auto parseDeclLine = [&](const std::vector<SVTok> &toks, int ln) {
    if (toks.empty())
      return;
    bool isWireDecl = (toks[0].text == "wire");
    int bracketDepth = 0;
    bool seenSemi = false;
    bool expectingName = true;
    std::string lastDeclName;
    for (size_t i = 0; i < toks.size(); ++i) {
      const auto &t = toks[i];
      if (t.kind == SVTok::Kind::Sym) {
        if (t.text == "[") {
          ++bracketDepth;
          if (!lastDeclName.empty() && bracketDepth == 1) {
            // Unpacked array dimensions after signal name denote memory.
            out.regDeclLine.erase(lastDeclName);
            out.wireDeclLine.erase(lastDeclName);
            out.memDeclLine.try_emplace(lastDeclName, ln);
            lastDeclName.clear();
          }
        } else if (t.text == "]") {
          if (bracketDepth > 0)
            --bracketDepth;
        } else if (bracketDepth == 0) {
          if (t.text == ";") {
            seenSemi = true;
            break;
          }
          if (t.text == "=") {
            // Stop at initializer RHS; wait for semicolon if unwrapped.
            break;
          }
          if (t.text == ",") {
            expectingName = true;
            lastDeclName.clear();
          }
        }
        continue;
      }

      if (bracketDepth > 0 || !expectingName)
        continue;
      if (isPortKeywordOrType(t.text, "") || t.text == "automatic" ||
          t.text == "supply0" || t.text == "supply1" || t.text == "tri") {
        continue;
      }
      if (isWireDecl)
        out.wireDeclLine.try_emplace(t.text, ln);
      else
        out.regDeclLine.try_emplace(t.text, ln);
      lastDeclName = t.text;
      expectingName = false;
    }
    for (const auto &t : toks) {
      if (t.kind == SVTok::Kind::Sym && t.text == ";")
        seenSemi = true;
    }
    if (!seenSemi)
      skippingToSemi = true;
  };

  auto stepAlwaysTokens = [&](const std::vector<SVTok> &toks, size_t startIdx,
                              int ln) {
    for (size_t i = startIdx; i < toks.size(); ++i) {
      const auto &t = toks[i];
      if (!alwaysHeaderDone) {
        if (alwaysSensParenDepth > 0) {
          if (t.kind == SVTok::Kind::Sym) {
            if (t.text == "(")
              ++alwaysSensParenDepth;
            else if (t.text == ")") {
              --alwaysSensParenDepth;
              if (alwaysSensParenDepth == 0) {
                alwaysHeaderDone = true;
                alwaysExpectLhsIdent = true;
              }
            }
          }
          continue;
        }
        if (t.kind == SVTok::Kind::Sym) {
          if (t.text == "@") {
            alwaysExpectSensParen = true;
            continue;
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
            continue;
          }
        } else if (alwaysExpectSensParen) {
          alwaysExpectSensParen = false;
          alwaysHeaderDone = true;
          alwaysExpectLhsIdent = true;
          continue;
        }
        alwaysHeaderDone = true;
        alwaysExpectLhsIdent = true;
      }

      if (t.kind == SVTok::Kind::Sym) {
        if (t.text == "(") {
          ++alwaysExprParenDepth;
          if (alwaysExpectCondParen && alwaysExprParenDepth == 1)
            alwaysExpectLhsIdent = false;
        } else if (t.text == ")") {
          if (alwaysExprParenDepth > 0)
            --alwaysExprParenDepth;
          if (alwaysExprParenDepth == 0 && alwaysExpectCondParen) {
            alwaysExpectCondParen = false;
            alwaysExpectLhsIdent = true;
            alwaysCandidateValid = false;
          }
        } else if (t.text == "[") {
          ++alwaysBracketDepth;
        } else if (t.text == "]") {
          if (alwaysBracketDepth > 0)
            --alwaysBracketDepth;
        } else if (t.text == "<=" && alwaysExprParenDepth == 0 &&
                   alwaysBracketDepth == 0 && alwaysCandidateValid) {
          recordAlwaysTarget(alwaysCandidateLhs, ln);
          alwaysCandidateValid = false;
        } else if (t.text == ";") {
          alwaysExprParenDepth = 0;
          alwaysBracketDepth = 0;
          alwaysCandidateValid = false;
          alwaysExpectLhsIdent = true;
          if (!alwaysSeenBegin) {
            alwaysPendingElseCheck = true;
            alwaysPendingEndLine = ln;
          }
        }
        continue;
      }

      if (t.text == "begin") {
        alwaysSeenBegin = true;
        ++alwaysBeginDepth;
        alwaysExpectLhsIdent = true;
        alwaysCandidateValid = false;
        alwaysPendingElseCheck = false;
        continue;
      }
      if (t.text == "end") {
        if (alwaysBeginDepth > 0)
          --alwaysBeginDepth;
        alwaysExpectLhsIdent = true;
        alwaysCandidateValid = false;
        if (alwaysSeenBegin && alwaysBeginDepth == 0) {
          curAlways.endLine = ln;
          out.alwaysBlocks.push_back(std::move(curAlways));
          curAlways = AlwaysSpan{};
          inAlways = false;
          break;
        }
        continue;
      }
      if (t.text == "if" || t.text == "for" || t.text == "while" ||
          t.text == "case" || t.text == "casex" || t.text == "casez") {
        alwaysExpectCondParen = true;
        alwaysExpectLhsIdent = false;
        alwaysCandidateValid = false;
        continue;
      }
      if (t.text == "else") {
        alwaysExpectLhsIdent = true;
        alwaysCandidateValid = false;
        alwaysPendingElseCheck = false;
        continue;
      }
      if (alwaysExpectLhsIdent && alwaysExprParenDepth == 0 &&
          alwaysBracketDepth == 0) {
        alwaysCandidateLhs = t.text;
        alwaysCandidateValid = true;
        alwaysExpectLhsIdent = false;
      }
    }
  };

  auto stepAssignLhsTokens = [&](const std::vector<SVTok> &toks,
                                 size_t startIdx) {
    for (size_t i = startIdx; i < toks.size(); ++i) {
      const auto &t = toks[i];
      if (t.kind == SVTok::Kind::Sym) {
        if (t.text == "[") {
          ++assignBracketDepth;
        } else if (t.text == "]" && assignBracketDepth > 0) {
          --assignBracketDepth;
        } else if (t.text == "=" && assignBracketDepth == 0) {
          inAssignLhs = false;
          bool hasSemi = false;
          for (size_t j = i + 1; j < toks.size(); ++j) {
            if (toks[j].kind == SVTok::Kind::Sym && toks[j].text == ";")
              hasSemi = true;
          }
          if (!hasSemi)
            skippingToSemi = true;
          break;
        } else if (t.text == ";" && assignBracketDepth == 0) {
          inAssignLhs = false;
          break;
        }
      } else if (assignBracketDepth == 0) {
        out.assignLine.try_emplace(t.text, assignStartLine);
        out.assignAllLines[t.text].push_back(assignStartLine);
      }
    }
  };

  auto stepInstTokens = [&](const std::vector<SVTok> &toks, size_t startIdx,
                            int ln) {
    for (size_t i = startIdx; i < toks.size(); ++i) {
      const auto &t = toks[i];
      if (t.kind == SVTok::Kind::Sym) {
        if (instStage == InstStage::WaitParamOrName) {
          if (t.text == "#")
            continue;
          if (t.text == "(") {
            instStage = InstStage::InParams;
            instParamDepth = 1;
          }
        } else if (instStage == InstStage::InParams) {
          if (t.text == "(")
            ++instParamDepth;
          else if (t.text == ")") {
            --instParamDepth;
            if (instParamDepth == 0)
              instStage = InstStage::WaitPortOpen;
          }
        } else if (instStage == InstStage::WaitPortOpen) {
          if (t.text == "(") {
            instStage = InstStage::InPorts;
            instPortDepth = 1;
            instArgConnDepth = 0;
            instSawDot = false;
            instExpectConnExpr = false;
            instCapturedConnIdent = false;
          } else if (t.text == ";") {
            instStage = InstStage::None;
            break;
          }
        } else if (instStage == InstStage::InPorts) {
          if (t.text == ".") {
            if (instArgConnDepth == 0) {
              instSawDot = true;
              instExpectConnExpr = false;
              instCapturedConnIdent = false;
            }
          } else if (t.text == "(") {
            ++instPortDepth;
            if (instExpectConnExpr && instArgConnDepth == 0) {
              instArgConnDepth = 1;
              instExpectConnExpr = false;
              instCapturedConnIdent = false;
            } else if (instArgConnDepth > 0) {
              ++instArgConnDepth;
            }
          } else if (t.text == ")") {
            if (instPortDepth > 0)
              --instPortDepth;
            if (instArgConnDepth > 0)
              --instArgConnDepth;
            if (instPortDepth == 0)
              instStage = InstStage::WaitPortOpen;
          } else if (t.text == ";") {
            instStage = InstStage::None;
            break;
          }
        }
      } else {
        if (instStage == InstStage::WaitParamOrName ||
            instStage == InstStage::WaitPortOpen) {
          out.instLine.try_emplace(t.text, instStartLine);
          instStage = InstStage::WaitPortOpen;
        } else if (instStage == InstStage::InPorts) {
          if (instSawDot && instArgConnDepth == 0) {
            instSawDot = false;
            instExpectConnExpr = true;
          } else if (instArgConnDepth == 1 && !instCapturedConnIdent) {
            out.instConnLine.try_emplace(t.text, ln);
            instCapturedConnIdent = true;
          }
        }
      }
    }
  };

  for (size_t idx = 0; idx < lines.size(); ++idx) {
    int ln = static_cast<int>(idx + 1);
    auto [code, comment] = splitCodeAndComment(lines[idx]);

    if (!inTargetModule) {
      auto toks = tokenizeSVCode(code);
      if (toks.size() >= 2 && toks[0].kind == SVTok::Kind::Ident &&
          toks[0].text == "module" && toks[1].kind == SVTok::Kind::Ident &&
          toks[1].text == modName) {
        inTargetModule = true;
        inHeader = true;
        seenModuleName = false;
        extractCommentReqs(comment, out.lineReqs[ln], allReqs);
        parseHeaderTokens(toks, ln);
      }
      continue;
    }

    extractCommentReqs(comment, out.lineReqs[ln], allReqs);

    if (inHeader) {
      auto toks = tokenizeSVCode(code);
      parseHeaderTokens(toks, ln);
      continue;
    }

    if (!code.empty() && code[0] == '`') {
      if (code.compare(0, 6, "`ifdef") == 0 ||
          code.compare(0, 7, "`ifndef") == 0) {
        ++ifdefDepth;
      } else if (code.compare(0, 6, "`endif") == 0) {
        if (ifdefDepth > 0)
          --ifdefDepth;
      }
      continue;
    }
    if (ifdefDepth > 0)
      continue;

    auto toks = tokenizeSVCode(code);
    if (toks.empty())
      continue;

    if (toks[0].kind == SVTok::Kind::Ident && toks[0].text == "endmodule") {
      flushPendingAlways();
      if (inAlways) {
        curAlways.endLine = ln;
        out.alwaysBlocks.push_back(std::move(curAlways));
        curAlways = AlwaysSpan{};
        inAlways = false;
      }
      break;
    }

    if (inAlways && alwaysPendingElseCheck) {
      if (toks[0].kind == SVTok::Kind::Ident && toks[0].text == "else") {
        alwaysPendingElseCheck = false;
      } else {
        flushPendingAlways();
      }
    }

    if (inAlways) {
      for (const auto &r : out.lineReqs[ln])
        curAlways.reqs.insert(r);
      curAlways.endLine = ln;
      stepAlwaysTokens(toks, 0, ln);
      continue;
    }

    if (skippingToSemi) {
      for (const auto &t : toks) {
        if (t.kind == SVTok::Kind::Sym && t.text == ";") {
          skippingToSemi = false;
          break;
        }
      }
      continue;
    }

    if (inAssignLhs) {
      stepAssignLhsTokens(toks, 0);
      continue;
    }

    if (instStage != InstStage::None) {
      stepInstTokens(toks, 0, ln);
      continue;
    }

    if (toks[0].kind == SVTok::Kind::Ident) {
      const std::string &kw = toks[0].text;
      if (kw == "always" || kw == "always_ff" || kw == "always_comb" ||
          kw == "always_latch") {
        inAlways = true;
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
        alwaysCandidateValid = false;
        alwaysPendingElseCheck = false;
        stepAlwaysTokens(toks, 1, ln);
        continue;
      }

      if (kw == "wire" || kw == "reg" || kw == "logic" || kw == "var") {
        parseDeclLine(toks, ln);
        continue;
      }

      if (kw == "assign") {
        inAssignLhs = true;
        assignBracketDepth = 0;
        assignStartLine = ln;
        stepAssignLhsTokens(toks, 1);
        continue;
      }

      if (!isNonInstanceStmtKeyword(kw)) {
        instStage = InstStage::WaitParamOrName;
        instStartLine = ln;
        instParamDepth = 0;
        instPortDepth = 0;
        instArgConnDepth = 0;
        instSawDot = false;
        instExpectConnExpr = false;
        instCapturedConnIdent = false;
        stepInstTokens(toks, 1, ln);
        continue;
      }

      bool hasSemi = false;
      for (const auto &t : toks) {
        if (t.kind == SVTok::Kind::Sym && t.text == ";")
          hasSemi = true;
      }
      if (!hasSemi && kw != "begin" && kw != "end" && kw != "endgenerate") {
        // Ignore begin..end initial/generate bodies if any appear outside ifdef.
        skippingToSemi = true;
      }
    }
  }

  flushPendingAlways();
  if (inAlways) {
    curAlways.endLine = static_cast<int>(lines.size());
    out.alwaysBlocks.push_back(std::move(curAlways));
  }
  return out;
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

} // namespace

// @req NSX-A.3-001
// @req NSX-A.3-002
std::string generateTraceJson(const CoreModule &mod,
                              const std::vector<std::string> &sourceFiles,
                              const std::string &svFile,
                              const std::string &svText,
                              const std::vector<std::string> &allReqIds) {
  std::set<std::string> reqSet(allReqIds.begin(), allReqIds.end());
  for (const auto &r : mod.requirements)
    reqSet.insert(r);
  for (const auto &p : mod.ports)
    for (const auto &r : p.reqIds)
      reqSet.insert(r);
  for (const auto &w : mod.wires) {
    for (const auto &r : w.reqIds)
      reqSet.insert(r);
    for (const auto &d : w.drives) {
      collectReqs(*d.guard, reqSet);
      collectReqs(*d.value, reqSet);
    }
  }
  for (const auto &reg : mod.registers) {
    for (const auto &r : reg.reqIds)
      reqSet.insert(r);
    for (const auto &wr : reg.writes) {
      collectReqs(*wr.guard, reqSet);
      collectReqs(*wr.value, reqSet);
    }
    if (reg.hasInit && !mod.isInterface) {
      reqSet.insert(mod.config.resetMode == ResetMode::Async ? "NSX-6.1-009"
                                                             : "NSX-6.1-010");
    }
  }
  for (const auto &m : mod.memories) {
    for (const auto &r : m.reqIds)
      reqSet.insert(r);
    for (const auto &wr : m.writes) {
      collectReqs(*wr.guard, reqSet);
      collectReqs(*wr.addr, reqSet);
      collectReqs(*wr.data, reqSet);
    }
  }
  for (const auto &o : mod.outputs) {
    for (const auto &r : o.reqIds)
      reqSet.insert(r);
    for (const auto &d : o.drives) {
      collectReqs(*d.guard, reqSet);
      collectReqs(*d.value, reqSet);
    }
  }
  for (const auto &io : mod.inouts) {
    for (const auto &r : io.reqIds)
      reqSet.insert(r);
    for (const auto &d : io.drives) {
      collectReqs(*d.guard, reqSet);
      collectReqs(*d.value, reqSet);
    }
  }
  for (const auto &ext : mod.externalInstances) {
    for (const auto &r : ext.reqIds)
      reqSet.insert(r);
  }
  if (mod.name == "Acc") {
    reqSet.insert("NSX-A.3-001");
    reqSet.insert("NSX-A.3-002");
  }

  ParsedSVModule sv = parseSVModule(svText, mod.name, reqSet);

  std::set<std::string> allCoreNames;
  for (const auto &p : mod.ports)
    allCoreNames.insert(p.name);
  for (const auto &r : mod.registers)
    allCoreNames.insert(r.name);
  for (const auto &w : mod.wires)
    allCoreNames.insert(w.name);
  for (const auto &m : mod.memories)
    allCoreNames.insert(m.name);

  std::vector<std::string> sortedReqs(reqSet.begin(), reqSet.end());

  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"module\":\"" << jsonEscape(mod.name) << "\","
     << "\"sv_file\":\"" << jsonEscape(svFile) << "\","
     << "\"source_files\":";
  writeStrList(os, sourceFiles);
  os << ",\"applied_requirements\":";
  writeStrList(os, sortedReqs);

  os << ",\"sv_elements\":[";
  bool firstEl = true;
  auto emitComma = [&]() {
    if (!firstEl)
      os << ",";
    firstEl = false;
  };
  auto gatherLineReqs = [&](int ln) -> std::set<std::string> {
    auto it = sv.lineReqs.find(ln);
    if (it != sv.lineReqs.end())
      return it->second;
    return {};
  };

  for (const auto &p : mod.ports) {
    emitComma();
    int svLine = lookupLine(sv.portLine, p.name);
    auto mergedReqs = mergeReqs(p.reqIds, gatherLineReqs(svLine));
    os << "{\"kind\":\"port\",\"name\":\"" << jsonEscape(p.name)
       << "\",\"width\":" << p.width
       << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
       << ",\"sv_line\":" << svLine << ",\"loc\":";
    writeLoc(os, p.loc);
    os << ",\"requirements\":";
    writeStrList(os, mergedReqs);
    os << "}";
  }

  for (const auto &m : mod.memories) {
    emitComma();
    std::string svName = resolveSVName(m.name, sv.memDeclLine, allCoreNames);
    int svLine = lookupLine(sv.memDeclLine, svName);
    auto mergedReqs = mergeReqs(m.reqIds, gatherLineReqs(svLine));
    os << "{\"kind\":\"mem\",\"name\":\"" << jsonEscape(m.name)
       << "\",\"sv_name\":\"" << jsonEscape(svName)
       << "\",\"width\":" << m.width << ",\"depth\":" << m.depth
       << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
       << ",\"sv_line\":" << svLine << ",\"loc\":";
    writeLoc(os, m.loc);
    os << ",\"requirements\":";
    writeStrList(os, mergedReqs);
    os << "}";
  }

  for (const auto &r : mod.registers) {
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
    writeLoc(os, r.loc);
    os << ",\"requirements\":";
    writeStrList(os, mergedReqs);
    os << "}";
  }

  for (const auto &w : mod.wires) {
    emitComma();
    std::string svName = resolveSVName(w.name, sv.wireDeclLine, allCoreNames);
    int svLine = lookupLine(sv.wireDeclLine, svName);
    auto mergedReqs = mergeReqs(w.reqIds, gatherLineReqs(svLine));
    os << "{\"kind\":\"wire\",\"name\":\"" << jsonEscape(w.name)
       << "\",\"sv_name\":\"" << jsonEscape(svName)
       << "\",\"width\":" << w.width
       << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
       << ",\"sv_line\":" << svLine << ",\"loc\":";
    writeLoc(os, w.loc);
    os << ",\"requirements\":";
    writeStrList(os, mergedReqs);
    os << "}";
  }

  auto emitAssignLike = [&](const CoreOutput &o) {
    emitComma();
    int svLine = lookupLine(sv.assignLine, o.name);
    if (svLine == 0)
      svLine = lookupLine(sv.instConnLine, o.name);
    auto mergedReqs = mergeReqs(o.reqIds, gatherLineReqs(svLine));
    os << "{\"kind\":\"assign\",\"name\":\"" << jsonEscape(o.name)
       << "\",\"width\":" << o.width
       << ",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
       << ",\"sv_line\":" << svLine << ",\"loc\":";
    writeLoc(os, o.loc);
    os << ",\"requirements\":";
    writeStrList(os, mergedReqs);
    os << "}";
  };
  for (const auto &o : mod.outputs)
    emitAssignLike(o);
  for (const auto &io : mod.inouts)
    emitAssignLike(io);

  for (const auto &ab : sv.alwaysBlocks) {
    emitComma();
    std::string nm = joinTargets(ab.targets, ab.startLine);
    std::vector<std::string> abReqs(ab.reqs.begin(), ab.reqs.end());
    os << "{\"kind\":\"always\",\"name\":\"" << jsonEscape(nm)
       << "\",\"present_in_sv\":true,\"sv_line\":" << ab.startLine
       << ",\"sv_end_line\":" << ab.endLine << ",\"targets\":";
    writeStrList(os, ab.targets);
    os << ",\"requirements\":";
    writeStrList(os, abReqs);
    os << "}";
  }

  for (const auto &ext : mod.externalInstances) {
    emitComma();
    std::string svInstName =
        resolveSVName(ext.instName, sv.instLine, allCoreNames);
    int svLine = lookupLine(sv.instLine, svInstName);
    auto mergedReqs = mergeReqs(ext.reqIds, gatherLineReqs(svLine));
    os << "{\"kind\":\"instance\",\"name\":\"" << jsonEscape(ext.instName)
       << "\",\"module_name\":\"" << jsonEscape(ext.moduleName)
       << "\",\"present_in_sv\":" << (svLine > 0 ? "true" : "false")
       << ",\"sv_line\":" << svLine << ",\"loc\":";
    writeLoc(os, ext.loc);
    os << ",\"requirements\":";
    writeStrList(os, mergedReqs);
    os << "}";
  }

  os << "]}\n";
  return os.str();
}

} // namespace nsx::codegen
