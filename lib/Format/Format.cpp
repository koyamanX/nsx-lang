// SPDX-License-Identifier: Apache-2.0
#include "nsx/Format/Format.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace nsx::format {

namespace {

constexpr std::size_t kSoftWrapColumnLimit = 100;

struct FmtTok {
  enum class Kind {
    Newline,
    Directive,
    LineComment,
    BlockComment,
    StringLit,
    PercentMacro,
    Word,
    Punct,
  };
  Kind kind = Kind::Word;
  std::string text;
  bool spaceBefore = false; // only used for BlockComment exact adjacency
  bool spaceAfter = false;  // only used for BlockComment exact adjacency
  int startLine = 1;
  int endLine = 1;
  bool isGenericAngle = false;
};

struct PhysicalLineSpan {
  std::size_t beginOffset = 0;
  std::size_t endOffset = 0;
};

bool isIdentStart(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentCont(unsigned char c) {
  return isIdentStart(c) || (c >= '0' && c <= '9');
}

bool isWordTokChar(unsigned char c) { return isIdentCont(c) || c == '$'; }

bool isHorizSpace(char c) { return c == ' ' || c == '\t'; }

bool isSpaceOrNewline(char c) { return isHorizSpace(c) || c == '\n'; }

void trimTrailingHorizSpace(std::string &s) {
  while (!s.empty() && isHorizSpace(s.back()))
    s.pop_back();
}

bool isRadixBaseChar(char c) {
  return c == 'b' || c == 'B' || c == 'o' || c == 'O' || c == 'd' || c == 'D' ||
         c == 'h' || c == 'H';
}

struct FormatLexer {
  const std::string &srcNorm;
  size_t n = 0;
  size_t i = 0;
  int curLine = 1;
  bool atLineStart = true;
  std::vector<FmtTok> toks;

  explicit FormatLexer(const std::string &src)
      : srcNorm(src), n(src.size()) {}

  void pushTokSpan(FmtTok::Kind k, std::string txt, int sLine, int eLine) {
    toks.push_back(FmtTok{k, std::move(txt), false, false, sLine, eLine});
    atLineStart = false;
  }

  void pushTok(FmtTok::Kind k, std::string txt) {
    pushTokSpan(k, std::move(txt), curLine, curLine);
  }

  void skipStringInDirective() {
    ++i;
    while (i < n) {
      if (srcNorm[i] == '\\' && i + 1 < n) {
        if (srcNorm[i + 1] == '\n')
          ++curLine;
        i += 2;
        continue;
      }
      if (srcNorm[i] == '\n')
        return;
      if (srcNorm[i] == '"') {
        ++i;
        return;
      }
      ++i;
    }
  }

  void skipLineCommentInDirective() {
    i += 2;
    while (i < n) {
      if (srcNorm[i] == '\\' && i + 1 < n && srcNorm[i + 1] == '\n') {
        ++curLine;
        i += 2;
        continue;
      }
      if (srcNorm[i] == '\n')
        return;
      ++i;
    }
  }

  void skipBlockCommentInDirective() {
    i += 2;
    while (i + 1 < n && (srcNorm[i] != '*' || srcNorm[i + 1] != '/')) {
      if (srcNorm[i] == '\n')
        ++curLine;
      ++i;
    }
    i = (i + 1 < n) ? (i + 2) : n;
  }

  void lexDirective() {
    int sLine = curLine;
    size_t start = i;
    while (i < n) {
      if (srcNorm[i] == '\\' && i + 1 < n && srcNorm[i + 1] == '\n') {
        ++curLine;
        i += 2;
        continue;
      }
      if (srcNorm[i] == '"') {
        skipStringInDirective();
        continue;
      }
      if (srcNorm[i] == '/' && i + 1 < n && srcNorm[i + 1] == '/') {
        skipLineCommentInDirective();
        continue;
      }
      if (srcNorm[i] == '/' && i + 1 < n && srcNorm[i + 1] == '*') {
        skipBlockCommentInDirective();
        continue;
      }
      if (srcNorm[i] == '\n')
        break;
      ++i;
    }
    std::string dir = srcNorm.substr(start, i - start);
    trimTrailingHorizSpace(dir);
    pushTokSpan(FmtTok::Kind::Directive, std::move(dir), sLine, curLine);
  }

  void lexLineComment() {
    size_t start = i;
    i += 2;
    while (i < n && srcNorm[i] != '\n')
      ++i;
    std::string lc = srcNorm.substr(start, i - start);
    trimTrailingHorizSpace(lc);
    pushTok(FmtTok::Kind::LineComment, std::move(lc));
  }

  void lexBlockComment() {
    int sLine = curLine;
    bool spBefore = (i > 0 && isSpaceOrNewline(srcNorm[i - 1]));
    size_t start = i;
    i += 2;
    while (i + 1 < n && (srcNorm[i] != '*' || srcNorm[i + 1] != '/')) {
      if (srcNorm[i] == '\n')
        ++curLine;
      ++i;
    }
    i = (i + 1 < n) ? (i + 2) : n;
    bool spAfter = (i < n && isSpaceOrNewline(srcNorm[i]));
    toks.push_back(FmtTok{FmtTok::Kind::BlockComment,
                          srcNorm.substr(start, i - start), spBefore, spAfter,
                          sLine, curLine});
    atLineStart = false;
  }

  void lexStringLiteral() {
    int sLine = curLine;
    size_t start = i++;
    while (i < n) {
      if (srcNorm[i] == '\\' && i + 1 < n) {
        if (srcNorm[i + 1] == '\n')
          ++curLine;
        i += 2;
        continue;
      }
      if (srcNorm[i] == '\n')
        break;
      if (srcNorm[i] == '"') {
        ++i;
        break;
      }
      ++i;
    }
    pushTokSpan(FmtTok::Kind::StringLit, srcNorm.substr(start, i - start),
                sLine, curLine);
  }

  bool tryLexPercentMacro() {
    if (i + 1 >= n || !isIdentStart(static_cast<unsigned char>(srcNorm[i + 1])))
      return false;
    size_t j = i + 2;
    while (j < n && isIdentCont(static_cast<unsigned char>(srcNorm[j])))
      ++j;
    if (j >= n || srcNorm[j] != '%')
      return false;
    pushTok(FmtTok::Kind::PercentMacro, srcNorm.substr(i, j - i + 1));
    i = j + 1;
    return true;
  }

  void tryConsumeExponent() {
    if (i >= n || (srcNorm[i] != 'e' && srcNorm[i] != 'E'))
      return;
    size_t ePos = i++;
    if (i < n && (srcNorm[i] == '+' || srcNorm[i] == '-'))
      ++i;
    if (i >= n || !std::isdigit(static_cast<unsigned char>(srcNorm[i]))) {
      i = ePos;
      return;
    }
    while (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i])))
      ++i;
  }

  bool tryConsumeFloatTail() {
    if (i + 1 >= n || srcNorm[i] != '.' ||
        !std::isdigit(static_cast<unsigned char>(srcNorm[i + 1])))
      return false;
    ++i;
    while (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i])))
      ++i;
    tryConsumeExponent();
    return true;
  }

  void tryConsumeBasedTail() {
    if (i + 1 >= n || srcNorm[i] != '\'' || srcNorm[i + 1] == '(' ||
        srcNorm[i + 1] == '{')
      return;
    size_t qPos = i + 1;
    if (srcNorm[qPos] == 's' || srcNorm[qPos] == 'S')
      ++qPos;
    if (qPos + 1 >= n || !isRadixBaseChar(srcNorm[qPos]) ||
        (!isWordTokChar(static_cast<unsigned char>(srcNorm[qPos + 1])) &&
         srcNorm[qPos + 1] != '?'))
      return;
    i = qPos + 1;
    while (i < n && (isWordTokChar(static_cast<unsigned char>(srcNorm[i])) ||
                     srcNorm[i] == '?'))
      ++i;
  }

  void lexNumericLiteral() {
    size_t start = i;
    while (i < n && isWordTokChar(static_cast<unsigned char>(srcNorm[i])))
      ++i;
    if (!tryConsumeFloatTail())
      tryConsumeBasedTail();
    pushTok(FmtTok::Kind::Word, srcNorm.substr(start, i - start));
  }

  void lexIdentifierOrBased() {
    size_t start = i++;
    while (i < n && isWordTokChar(static_cast<unsigned char>(srcNorm[i])))
      ++i;
    // Named width based literal e.g. W'h3
    tryConsumeBasedTail();
    pushTok(FmtTok::Kind::Word, srcNorm.substr(start, i - start));
  }

  bool tryLexMultiCharPunct() {
    if (i + 2 < n && srcNorm[i] == '.' && srcNorm[i + 1] == '.' &&
        srcNorm[i + 2] == '=') {
      pushTok(FmtTok::Kind::Punct, "..=");
      i += 3;
      return true;
    }
    static constexpr std::array<const char *, 17> kOps = {
        ":=", "++", "--", "==", "!=", "<=", ">=", "<<", ">>",
        "&&", "||", "~&", "~|", "~^", "::", "..", "#["};
    if (i + 1 >= n)
      return false;
    auto it = std::find_if(kOps.begin(), kOps.end(), [&](const char *op) {
      return srcNorm[i] == op[0] && srcNorm[i + 1] == op[1];
    });
    if (it == kOps.end())
      return false;
    pushTok(FmtTok::Kind::Punct, *it);
    i += 2;
    return true;
  }

  void step() {
    auto c = static_cast<unsigned char>(srcNorm[i]);
    if (c == '\n') {
      toks.push_back(
          FmtTok{FmtTok::Kind::Newline, "\n", false, false, curLine, curLine});
      ++i;
      ++curLine;
      atLineStart = true;
      return;
    }
    if (isHorizSpace(static_cast<char>(c))) {
      if (!toks.empty() && toks.back().kind == FmtTok::Kind::BlockComment)
        toks.back().spaceAfter = true;
      ++i;
      return;
    }
    if (atLineStart && c == '#') {
      if (i + 1 < n && srcNorm[i + 1] == '[') {
        pushTok(FmtTok::Kind::Punct, "#[");
        i += 2;
        return;
      }
      lexDirective();
      return;
    }
    if (c == '/' && i + 1 < n && srcNorm[i + 1] == '/') {
      lexLineComment();
      return;
    }
    if (c == '/' && i + 1 < n && srcNorm[i + 1] == '*') {
      lexBlockComment();
      return;
    }
    if (c == '"') {
      lexStringLiteral();
      return;
    }
    if (c == '%' && tryLexPercentMacro())
      return;
    if (std::isdigit(c)) {
      lexNumericLiteral();
      return;
    }
    if (isIdentStart(c) || c == '$') {
      lexIdentifierOrBased();
      return;
    }
    if (tryLexMultiCharPunct())
      return;
    pushTok(FmtTok::Kind::Punct, std::string(1, srcNorm[i++]));
  }
};

bool isNonTypeKeywordForGenericFmt(const std::string &w) {
  return w == "if" || w == "for" || w == "while" || w == "match" ||
         w == "return" || w == "alt" || w == "any" || w == "seq" ||
         w == "else" || w == "goto" || w == "generate";
}

bool isGenericDefKeywordFmt(const FmtTok *t) {
  if (!t || t->kind != FmtTok::Kind::Word)
    return false;
  return t->text == "enum" || t->text == "struct" || t->text == "declare" ||
         t->text == "module" || t->text == "func";
}

bool isGenericDeclLeadFmt(const FmtTok *t) {
  if (!t)
    return true;
  if (t->kind == FmtTok::Kind::Punct)
    return t->text == "{" || t->text == "}" || t->text == ";";
  if (t->kind == FmtTok::Kind::Word) {
    return t->text == "pub" || t->text == "input" || t->text == "output" ||
           t->text == "inout" || t->text == "const";
  }
  return false;
}

bool isDisallowedTopGenericOpFmt(const std::string &p) {
  return p == "&&" || p == "||" || p == "==" || p == "!=" || p == "<=" ||
         p == ":=" || p == ";" || p == "{" || p == "}";
}

bool stepGenericDelimFmt(const std::string &p, int &paren, int &bracket,
                         bool &handled) {
  handled = true;
  if (p == "(") {
    ++paren;
    return true;
  }
  if (p == ")")
    return paren > 0 ? (--paren, true) : false;
  if (p == "[" || p == "#[") {
    ++bracket;
    return true;
  }
  if (p == "]")
    return bracket > 0 ? (--bracket, true) : false;
  handled = false;
  return true;
}

bool stepGenericScanPunctFmt(const std::string &p, bool insideOuter,
                             int &angle, int &paren, int &bracket) {
  bool handled = false;
  if (!stepGenericDelimFmt(p, paren, bracket, handled))
    return false;
  if (handled)
    return true;
  if (paren > 0 || bracket > 0)
    return p != ";" && p != "{" && p != "}";
  if (isDisallowedTopGenericOpFmt(p))
    return false;
  if (p == "<") {
    ++angle;
    return true;
  }
  if (p == ">") {
    --angle;
    return true;
  }
  if (p == ">=") {
    if (angle == 1 && insideOuter) {
      angle = 0;
      return true;
    }
    return angle > 1 ? (--angle, true) : false;
  }
  if (p == ">>") {
    if (angle == 1 && insideOuter) {
      angle = 0;
      return true;
    }
    if (angle < 2)
      return false;
    angle -= 2;
  }
  return true;
}

const FmtTok *findTokAfterGenericCloseFmt(const std::vector<FmtTok> &toks,
                                          size_t ltIdx, bool insideOuter,
                                          bool &validClose) {
  validClose = false;
  int angle = 0;
  int paren = 0;
  int bracket = 0;
  for (size_t i = ltIdx; i < toks.size(); ++i) {
    const FmtTok &t = toks[i];
    if (t.kind == FmtTok::Kind::Newline ||
        t.kind == FmtTok::Kind::LineComment ||
        t.kind == FmtTok::Kind::BlockComment ||
        t.kind == FmtTok::Kind::Directive) {
      continue;
    }
    if (t.kind != FmtTok::Kind::Punct)
      continue;
    if (!stepGenericScanPunctFmt(t.text, insideOuter, angle, paren, bracket))
      return nullptr;
    if (paren == 0 && bracket == 0 && angle == 0) {
      validClose = true;
      for (size_t j = i + 1; j < toks.size(); ++j) {
        if (toks[j].kind != FmtTok::Kind::Newline &&
            toks[j].kind != FmtTok::Kind::LineComment &&
            toks[j].kind != FmtTok::Kind::BlockComment &&
            toks[j].kind != FmtTok::Kind::Directive) {
          return &toks[j];
        }
      }
      return nullptr;
    }
  }
  return nullptr;
}

struct GenericMarkerStateFmt {
  std::vector<int> openParenDepths;
  std::vector<int> openBracketDepths;
  int parenDepth = 0;
  int bracketDepth = 0;
  bool pendingFuncParams = false;
  int funcParamParenDepth = -1;
  int prev1Idx = -1;
  int prev2Idx = -1;
  int prev3Idx = -1;

  int genericDepth() const {
    return static_cast<int>(openParenDepths.size());
  }

  bool atCurrentGenericLevel() const {
    return !openParenDepths.empty() &&
           openParenDepths.back() == parenDepth &&
           openBracketDepths.back() == bracketDepth;
  }

  static const FmtTok *tokAt(const std::vector<FmtTok> &toks, int idx) {
    if (idx < 0 || static_cast<size_t>(idx) >= toks.size())
      return nullptr;
    return &toks[static_cast<size_t>(idx)];
  }

  bool shouldOpenGeneric(const std::vector<FmtTok> &toks, size_t idx) const {
    const FmtTok *p1 = tokAt(toks, prev1Idx);
    const FmtTok *p2 = tokAt(toks, prev2Idx);
    const FmtTok *p3 = tokAt(toks, prev3Idx);
    if (!p1)
      return false;
    bool validClose = false;
    const FmtTok *after = findTokAfterGenericCloseFmt(
        toks, idx, genericDepth() > 0, validClose);
    if (!validClose)
      return false;
    if (p1->kind == FmtTok::Kind::Punct && p1->text == "::")
      return true;
    if (p1->kind == FmtTok::Kind::Word && p1->text == "bit")
      return true;
    if (p1->kind != FmtTok::Kind::Word ||
        isNonTypeKeywordForGenericFmt(p1->text)) {
      return false;
    }
    if (genericDepth() > 0)
      return true;
    if (isGenericDefKeywordFmt(p2))
      return true;
    if (p2 && p2->kind == FmtTok::Kind::Punct && p2->text == ":" && after &&
        after->kind == FmtTok::Kind::Punct && after->text == "{") {
      return true;
    }
    if (p2 && p2->kind == FmtTok::Kind::Punct && p2->text == "(" && p3 &&
        p3->kind == FmtTok::Kind::Word && p3->text == "_widthof" && after &&
        after->kind == FmtTok::Kind::Punct && after->text == ")") {
      return true;
    }
    if (funcParamParenDepth == parenDepth && p2 &&
        p2->kind == FmtTok::Kind::Punct &&
        (p2->text == "(" || p2->text == ",") && after &&
        after->kind == FmtTok::Kind::Word) {
      return true;
    }
    return isGenericDeclLeadFmt(p2) && after &&
           after->kind == FmtTok::Kind::Word;
  }
};

void updateGenericMarkerNonAngleFmt(const FmtTok &t,
                                    GenericMarkerStateFmt &st) {
  if (t.kind == FmtTok::Kind::Word && t.text == "func") {
    st.pendingFuncParams = true;
    return;
  }
  if (t.kind != FmtTok::Kind::Punct)
    return;
  if (t.text == "(") {
    ++st.parenDepth;
    if (st.pendingFuncParams && st.genericDepth() == 0) {
      st.funcParamParenDepth = st.parenDepth;
      st.pendingFuncParams = false;
    }
  } else if (t.text == ")") {
    if (st.funcParamParenDepth == st.parenDepth)
      st.funcParamParenDepth = -1;
    st.parenDepth = std::max(0, st.parenDepth - 1);
  } else if (t.text == "[" || t.text == "#[") {
    ++st.bracketDepth;
  } else if (t.text == "]") {
    st.bracketDepth = std::max(0, st.bracketDepth - 1);
  } else if (t.text == "{" || t.text == ";") {
    st.pendingFuncParams = false;
    st.funcParamParenDepth = -1;
  }
}

void markGenericAngleTokens(std::vector<FmtTok> &toks) {
  GenericMarkerStateFmt st;
  for (size_t i = 0; i < toks.size(); ++i) {
    FmtTok &t = toks[i];
    if (t.kind == FmtTok::Kind::Newline ||
        t.kind == FmtTok::Kind::LineComment ||
        t.kind == FmtTok::Kind::BlockComment ||
        t.kind == FmtTok::Kind::Directive) {
      continue;
    }
    if (t.kind == FmtTok::Kind::Punct && t.text == "<" &&
        st.shouldOpenGeneric(toks, i)) {
      t.isGenericAngle = true;
      st.openParenDepths.push_back(st.parenDepth);
      st.openBracketDepths.push_back(st.bracketDepth);
    } else if (t.kind == FmtTok::Kind::Punct && t.text == ">" &&
               st.atCurrentGenericLevel()) {
      t.isGenericAngle = true;
      st.openParenDepths.pop_back();
      st.openBracketDepths.pop_back();
    } else if (t.kind == FmtTok::Kind::Punct && t.text == ">>" &&
               st.atCurrentGenericLevel()) {
      t.text = ">";
      t.isGenericAngle = true;
      st.openParenDepths.pop_back();
      st.openBracketDepths.pop_back();
      FmtTok secondGt = t;
      secondGt.isGenericAngle = false;
      toks.insert(toks.begin() + static_cast<std::ptrdiff_t>(i + 1), secondGt);
    } else if (t.kind == FmtTok::Kind::Punct && t.text == ">=" &&
               st.atCurrentGenericLevel()) {
      t.text = ">";
      t.isGenericAngle = true;
      st.openParenDepths.pop_back();
      st.openBracketDepths.pop_back();
      FmtTok eqTok = t;
      eqTok.text = "=";
      eqTok.isGenericAngle = false;
      toks.insert(toks.begin() + static_cast<std::ptrdiff_t>(i + 1), eqTok);
    } else {
      updateGenericMarkerNonAngleFmt(t, st);
    }
    st.prev3Idx = st.prev2Idx;
    st.prev2Idx = st.prev1Idx;
    st.prev1Idx = static_cast<int>(i);
  }
}

std::vector<FmtTok> lexForFormat(const std::string &srcNorm) {
  FormatLexer lexer(srcNorm);
  while (lexer.i < lexer.n)
    lexer.step();
  markGenericAngleTokens(lexer.toks);
  return std::move(lexer.toks);
}

bool isBinaryOrAssignOp(const std::string &p) {
  return p == "=" || p == ":=" || p == "+" || p == "-" ||
         p == "*" || p == "/" || p == "%" || p == "&" || p == "|" ||
         p == "^" || p == "<<" || p == ">>" || p == "<" || p == "<=" ||
         p == ">" || p == ">=" || p == "==" || p == "!=" || p == "&&" ||
         p == "||" || p == "~&" || p == "~|" || p == "~^" || p == "?";
}

bool isSoftWrapBinaryOp(const std::string &p) {
  return p == "||" || p == "&&" || p == "?" || p == "|" || p == "^" ||
         p == "&" || p == "==" || p == "!=" || p == "+" || p == "-";
}

bool isUnaryOp(const std::string &p) {
  return p == "~" || p == "!" || p == "~&" || p == "~|" || p == "~^";
}

bool isWordLike(const FmtTok &t) {
  return t.kind == FmtTok::Kind::Word || t.kind == FmtTok::Kind::StringLit ||
         t.kind == FmtTok::Kind::PercentMacro;
}

bool isPunct(const FmtTok &t, const char *text) {
  return t.kind == FmtTok::Kind::Punct && t.text == text;
}

bool isTrailingCommentAnchor(const FmtTok &t) {
  return t.kind == FmtTok::Kind::Punct &&
         (t.text == "}" || t.text == ";" || t.text == "{");
}

bool isValueEndToken(const FmtTok &t) {
  if (isWordLike(t))
    return true;
  if (t.kind == FmtTok::Kind::Punct &&
      (t.text == ")" || t.text == "]" || t.text == "}" || t.text == "++" ||
       t.text == "--"))
    return true;
  return false;
}

bool isKeywordNeedingParenSpace(const std::string &w) {
  return w == "if" || w == "for" || w == "while" || w == "generate" ||
         w == "match";
}

bool isBlockHeaderKeyword(const std::string &w) {
  return w == "declare" || w == "module" || w == "interface" || w == "struct" ||
         w == "enum" || w == "match" || w == "func" || w == "proc" ||
         w == "state" || w == "seq" || w == "_init" || w == "alt" ||
         w == "any" || w == "else" || w == "if" || w == "for" ||
         w == "while" || w == "generate" || w == "const";
}

enum class SpaceDecision { Undecided, NoSpace, Space };

SpaceDecision decideNonCodeSpace(const FmtTok &prev, const FmtTok &cur) {
  if (cur.kind == FmtTok::Kind::LineComment)
    return SpaceDecision::Space;
  if (cur.kind == FmtTok::Kind::BlockComment)
    return cur.spaceBefore ? SpaceDecision::Space : SpaceDecision::NoSpace;
  if (prev.kind == FmtTok::Kind::BlockComment)
    return prev.spaceAfter ? SpaceDecision::Space : SpaceDecision::NoSpace;
  if (prev.kind == FmtTok::Kind::Directive ||
      cur.kind == FmtTok::Kind::Directive)
    return SpaceDecision::Space;
  return SpaceDecision::Undecided;
}

bool isCastOrReplicationTightPair(const FmtTok &prev, const FmtTok &cur) {
  // Cast prefixes: 4'(x), 4#(x), [8]'(x), Box::<[8]>'(x), (W+1)'in
  if ((prev.kind == FmtTok::Kind::Word || isPunct(prev, ")") ||
       isPunct(prev, "]") || (prev.isGenericAngle && isPunct(prev, ">"))) &&
      (isPunct(cur, "'") || isPunct(cur, "#")))
    return true;
  if ((isPunct(prev, "'") || isPunct(prev, "#")) &&
      (isPunct(cur, "(") || isPunct(cur, "{") || isWordLike(cur)))
    return true;
  // Concat replication: N{x} when prev is digits and cur is '{' (inline)
  if (prev.kind == FmtTok::Kind::Word && !prev.text.empty() &&
      std::isdigit(static_cast<unsigned char>(prev.text[0])) &&
      isPunct(cur, "{"))
    return true;
  return false;
}

bool isCurClosingOrPostfixTight(const FmtTok &cur) {
  return cur.kind == FmtTok::Kind::Punct &&
         (cur.text == ")" || cur.text == "]" || cur.text == ";" ||
          cur.text == "," || cur.text == "++" || cur.text == "--" ||
          (cur.isGenericAngle && cur.text == ">"));
}

SpaceDecision decideOpenParenSpace(const FmtTok &prev) {
  if (prev.isGenericAngle && isPunct(prev, ">"))
    return SpaceDecision::NoSpace;
  if (prev.kind == FmtTok::Kind::Punct &&
      (isBinaryOrAssignOp(prev.text) || prev.text == ":"))
    return SpaceDecision::Undecided;
  bool sp = prev.kind == FmtTok::Kind::Word &&
            (isKeywordNeedingParenSpace(prev.text) || prev.text == "return");
  return sp ? SpaceDecision::Space : SpaceDecision::NoSpace;
}

SpaceDecision decideOpenBracketSpace(const FmtTok &prev) {
  if (prev.kind == FmtTok::Kind::Word) {
    bool isPrefixKw =
        (prev.text == "input" || prev.text == "output" ||
         prev.text == "inout" || prev.text == "const" ||
         prev.text == "return" || prev.text == "pub");
    return isPrefixKw ? SpaceDecision::Space : SpaceDecision::NoSpace;
  }
  if (isPunct(prev, "]") || isPunct(prev, ")") || isPunct(prev, "."))
    return SpaceDecision::NoSpace;
  if (prev.kind == FmtTok::Kind::Punct &&
      (isBinaryOrAssignOp(prev.text) || prev.text == ":" || prev.text == "," ||
       prev.text == ";")) {
    return SpaceDecision::Space;
  }
  return SpaceDecision::NoSpace;
}

SpaceDecision decideDelimiterSpace(const FmtTok &prev, const FmtTok &cur,
                                   const FmtTok *prevPrev,
                                   bool colonIsLabelOrPortOrBranch) {
  if (isPunct(prev, ".") || isPunct(cur, ".") || isPunct(prev, "::") ||
      isPunct(cur, "::") || isPunct(prev, "..") || isPunct(cur, "..") ||
      isPunct(prev, "..=") || isPunct(cur, "..=")) {
    return SpaceDecision::NoSpace;
  }
  if ((prev.isGenericAngle && isPunct(prev, "<")) ||
      (cur.isGenericAngle && isPunct(cur, "<"))) {
    return SpaceDecision::NoSpace;
  }
  if (isPunct(prev, "(") || isPunct(prev, "[") || isPunct(prev, "#["))
    return SpaceDecision::NoSpace;
  if (isCurClosingOrPostfixTight(cur))
    return SpaceDecision::NoSpace;
  if (isPunct(prev, ",") || isPunct(prev, ";"))
    return SpaceDecision::Space;
  if (isPunct(cur, "("))
    return decideOpenParenSpace(prev);
  if (isPunct(cur, "["))
    return decideOpenBracketSpace(prev);
  if (prev.isGenericAngle && isPunct(prev, ">"))
    return SpaceDecision::Space;
  if (isPunct(prev, ":")) {
    bool sp = colonIsLabelOrPortOrBranch ||
              (prevPrev && (isValueEndToken(*prevPrev) ||
                            prevPrev->kind == FmtTok::Kind::Punct));
    return sp ? SpaceDecision::Space : SpaceDecision::NoSpace;
  }
  if (isPunct(cur, ":")) {
    // Label `lbl:` stays attached to `lbl`; ternary `? a : b` and `func_in f(x) : y` have space
    return !colonIsLabelOrPortOrBranch ? SpaceDecision::Space
                                       : SpaceDecision::NoSpace;
  }
  return SpaceDecision::Undecided;
}

bool isOpenDelimPunct(const FmtTok &t) {
  return t.kind == FmtTok::Kind::Punct &&
         (t.text == "(" || t.text == "[" || t.text == "{");
}

SpaceDecision decideOperatorSpace(const FmtTok &prev, const FmtTok &cur,
                                  bool prevIsWordLike, bool unarySign) {
  if (cur.kind == FmtTok::Kind::Punct && isBinaryOrAssignOp(cur.text)) {
    if ((cur.text == "+" || cur.text == "-") && unarySign)
      return !isOpenDelimPunct(prev) ? SpaceDecision::Space
                                     : SpaceDecision::NoSpace;
    return SpaceDecision::Space;
  }
  if (prev.kind == FmtTok::Kind::Punct && isBinaryOrAssignOp(prev.text)) {
    bool noSp = (prev.text == "+" || prev.text == "-") && unarySign;
    return noSp ? SpaceDecision::NoSpace : SpaceDecision::Space;
  }
  if (prev.kind == FmtTok::Kind::Punct && isUnaryOp(prev.text))
    return SpaceDecision::NoSpace;
  if (cur.kind == FmtTok::Kind::Punct && isUnaryOp(cur.text)) {
    bool sp = prevIsWordLike || isPunct(prev, "=");
    return sp ? SpaceDecision::Space : SpaceDecision::NoSpace;
  }
  return SpaceDecision::Undecided;
}

SpaceDecision decideBraceSpace(const FmtTok &prev, const FmtTok &cur) {
  if (isPunct(cur, "{"))
    return SpaceDecision::Space;
  if (isPunct(cur, "}"))
    return !isPunct(prev, "{") ? SpaceDecision::Space : SpaceDecision::NoSpace;
  if (isPunct(prev, "{"))
    return SpaceDecision::Space;
  if (isPunct(prev, "}"))
    return !isPunct(cur, ";") ? SpaceDecision::Space : SpaceDecision::NoSpace;
  return SpaceDecision::Undecided;
}

bool needsSpaceBetween(const FmtTok &prev, const FmtTok &cur,
                       const FmtTok *prevPrev, bool colonIsLabelOrPortOrBranch,
                       bool unarySign) {
  SpaceDecision d = decideNonCodeSpace(prev, cur);
  if (d != SpaceDecision::Undecided)
    return d == SpaceDecision::Space;

  bool prevIsWordLike = isWordLike(prev);
  bool curIsWordLike = isWordLike(cur);
  if (prevIsWordLike && curIsWordLike)
    return true;

  if (isCastOrReplicationTightPair(prev, cur))
    return false;

  d = decideDelimiterSpace(prev, cur, prevPrev, colonIsLabelOrPortOrBranch);
  if (d != SpaceDecision::Undecided)
    return d == SpaceDecision::Space;

  d = decideOperatorSpace(prev, cur, prevIsWordLike, unarySign);
  if (d != SpaceDecision::Undecided)
    return d == SpaceDecision::Space;

  d = decideBraceSpace(prev, cur);
  if (d != SpaceDecision::Undecided)
    return d == SpaceDecision::Space;

  return true;
}

std::string normalizeLineEndings(const std::string &rawInput) {
  std::string norm;
  norm.reserve(rawInput.size());
  for (size_t i = 0; i < rawInput.size(); ++i) {
    if (rawInput[i] == '\r') {
      if (i + 1 < rawInput.size() && rawInput[i + 1] == '\n')
        ++i;
      norm.push_back('\n');
    } else {
      norm.push_back(rawInput[i]);
    }
  }
  return norm;
}

std::vector<PhysicalLineSpan> splitPhysicalLines(const std::string &rawInput) {
  std::vector<PhysicalLineSpan> lines;
  if (rawInput.empty())
    return lines;
  std::size_t lineStart = 0;
  for (std::size_t i = 0; i < rawInput.size(); ++i) {
    if (rawInput[i] == '\r') {
      if (i + 1 < rawInput.size() && rawInput[i + 1] == '\n')
        ++i;
      lines.push_back(PhysicalLineSpan{lineStart, i + 1});
      lineStart = i + 1;
    } else if (rawInput[i] == '\n') {
      lines.push_back(PhysicalLineSpan{lineStart, i + 1});
      lineStart = i + 1;
    }
  }
  if (lineStart < rawInput.size())
    lines.push_back(PhysicalLineSpan{lineStart, rawInput.size()});
  return lines;
}

void trimLeadingAndTrailingNewlines(std::vector<FmtTok> &toks) {
  while (!toks.empty() && toks.back().kind == FmtTok::Kind::Newline)
    toks.pop_back();
  size_t firstNonNl = 0;
  while (firstNonNl < toks.size() &&
         toks[firstNonNl].kind == FmtTok::Kind::Newline)
    ++firstNonNl;
  if (firstNonNl > 0)
    toks.erase(toks.begin(),
               toks.begin() + static_cast<std::ptrdiff_t>(firstNonNl));
}

bool isCodeToken(const FmtTok &t) {
  return t.kind != FmtTok::Kind::Newline &&
         t.kind != FmtTok::Kind::LineComment &&
         t.kind != FmtTok::Kind::BlockComment &&
         t.kind != FmtTok::Kind::Directive;
}

std::string parseDirectiveKeyword(const std::string &dirText) {
  size_t p = 0;
  if (p < dirText.size() && dirText[p] == '#')
    ++p;
  while (p < dirText.size() && isHorizSpace(dirText[p]))
    ++p;
  size_t start = p;
  while (p < dirText.size() && isIdentCont(static_cast<unsigned char>(dirText[p])))
    ++p;
  return dirText.substr(start, p - start);
}

std::string indentStr(int depth) {
  return std::string(static_cast<size_t>(std::max(0, depth) * 4), ' ');
}

std::vector<unsigned char>
computeTrailingCommentToEolFlags(const std::vector<FmtTok> &toks) {
  std::vector<unsigned char> flags(toks.size(), 0);
  bool onlyCommentsToEol = true;
  for (size_t k = toks.size(); k > 0; --k) {
    const FmtTok &t = toks[k - 1];
    if (t.kind == FmtTok::Kind::Newline) {
      onlyCommentsToEol = true;
    } else if (t.kind == FmtTok::Kind::LineComment ||
               t.kind == FmtTok::Kind::BlockComment) {
      flags[k - 1] = onlyCommentsToEol ? 1U : 0U;
    } else {
      onlyCommentsToEol = false;
    }
  }
  return flags;
}

struct FormatBuffer {
  std::string full;
  std::vector<std::string> byLine;
  int activeLine = 1;
  std::size_t currentCol = 0;

  void init(std::size_t reserveBytes, int totalLines) {
    full.clear();
    full.reserve(reserveBytes);
    if (totalLines > 0)
      byLine.assign(static_cast<std::size_t>(totalLines) + 1, std::string{});
    activeLine = 1;
    currentCol = 0;
  }

  bool empty() const { return full.empty(); }
  char back() const { return full.back(); }

  void pushChar(char c) {
    full.push_back(c);
    if (!byLine.empty() && activeLine >= 1 &&
        static_cast<std::size_t>(activeLine) < byLine.size()) {
      byLine[static_cast<std::size_t>(activeLine)].push_back(c);
    }
    currentCol = (c == '\n') ? 0 : (currentCol + 1);
  }

  void append(const std::string &s) {
    for (char c : s)
      pushChar(c);
  }

  void appendSpanningText(const std::string &s, int startLine) {
    activeLine = startLine;
    for (char c : s) {
      pushChar(c);
      if (c == '\n')
        ++activeLine;
    }
  }
};

struct FormatEmitter {
  enum class BraceKind {
    NormalBlock,
    StructBlock,
    EnumOrMatchBlock,
    SelectionBlock,
    Inline
  };
  enum class ParenOwner { None, Header };

  struct BraceEntry {
    BraceKind kind = BraceKind::NormalBlock;
    int savedTernaryDepth = 0;
    bool savedInExpr = false;
    int openLineIndent = 0;
  };

  struct ParenEntry {
    ParenOwner owner = ParenOwner::None;
    int savedTernaryDepth = 0;
  };

  struct NestingSnapshot {
    std::vector<BraceEntry> braceStack;
    std::vector<ParenEntry> parenStack;
    std::vector<int> bracketTernaryStack;
    int inlineBraceDepth = 0;
    int genericAngleDepth = 0;
    int ternaryDepth = 0;
    bool inExpr = false;
    std::string stmtHeadWord;
    std::string prevCodeWord;
    const FmtTok *lastCodeTok = nullptr;
    const FmtTok *prevLastCodeTok = nullptr;
  };

  const std::vector<FmtTok> &toks;
  std::vector<unsigned char> trailingCommentFlags;
  std::vector<BraceEntry> braceStack;
  std::vector<ParenEntry> parenStack;
  std::vector<int> bracketTernaryStack;
  std::vector<NestingSnapshot> condDirectiveStack;
  int inlineBraceDepth = 0;
  int genericAngleDepth = 0;
  int ternaryDepth = 0;
  bool inExpr = false;
  std::string stmtHeadWord;
  std::string prevCodeWord;

  FormatBuffer buf;
  int rangeStartLine = 1;
  int rangeEndLine = 0;
  bool hasRangeFilter = false;
  int currentLineIndent = 0;
  bool atLineStart = true;
  bool pendingNewline = false;
  bool canSoftWrapAfterLast = false;
  bool lastTokWasUnarySign = false;
  int consecutiveBlankLines = 0;
  const FmtTok *lastCodeTok = nullptr;
  const FmtTok *prevLastCodeTok = nullptr;
  const FmtTok *lastLineTok = nullptr;

  FormatEmitter(const std::vector<FmtTok> &tokens, size_t reserveHint,
                int totalLines = 0)
      : toks(tokens),
        trailingCommentFlags(computeTrailingCommentToEolFlags(tokens)) {
    buf.init(reserveHint, totalLines);
  }

  void setSoftWrapRangeFilter(int sLine, int eLine) {
    rangeStartLine = sLine;
    rangeEndLine = eLine;
    hasRangeFilter = true;
  }

  bool isSoftWrapAllowedOnLine(int line) const {
    return !hasRangeFilter || (line >= rangeStartLine && line <= rangeEndLine);
  }

  int bracketDepth() const {
    return static_cast<int>(bracketTernaryStack.size());
  }

  int currentBlockDepth() const {
    int d = 0;
    for (const auto &b : braceStack) {
      if (b.kind != BraceKind::Inline)
        ++d;
    }
    return d;
  }

  int currentInlineOpenIndent() const {
    for (auto it = braceStack.rbegin(); it != braceStack.rend(); ++it) {
      if (it->kind == BraceKind::Inline)
        return it->openLineIndent;
    }
    return currentBlockDepth();
  }

  int computeContinuationIndent(bool isClosingSemi) const {
    if (inlineBraceDepth > 0)
      return currentInlineOpenIndent() + 1;
    if ((inExpr || !parenStack.empty() || bracketDepth() > 0) && !isClosingSemi)
      return currentBlockDepth() + 1;
    return currentBlockDepth();
  }

  NestingSnapshot captureSnapshot() const {
    return NestingSnapshot{braceStack,          parenStack,
                           bracketTernaryStack, inlineBraceDepth,
                           genericAngleDepth,   ternaryDepth,
                           inExpr,              stmtHeadWord,
                           prevCodeWord,        lastCodeTok,
                           prevLastCodeTok};
  }

  void restoreSnapshot(const NestingSnapshot &snap) {
    braceStack = snap.braceStack;
    parenStack = snap.parenStack;
    bracketTernaryStack = snap.bracketTernaryStack;
    inlineBraceDepth = snap.inlineBraceDepth;
    genericAngleDepth = snap.genericAngleDepth;
    ternaryDepth = snap.ternaryDepth;
    inExpr = snap.inExpr;
    stmtHeadWord = snap.stmtHeadWord;
    prevCodeWord = snap.prevCodeWord;
    lastCodeTok = snap.lastCodeTok;
    prevLastCodeTok = snap.prevLastCodeTok;
  }

  void updateCondDirectiveNesting(const std::string &dirText) {
    std::string kw = parseDirectiveKeyword(dirText);
    if (kw == "if" || kw == "ifdef" || kw == "ifndef") {
      condDirectiveStack.push_back(captureSnapshot());
    } else if ((kw == "elif" || kw == "else") && !condDirectiveStack.empty()) {
      restoreSnapshot(condDirectiveStack.back());
    } else if (kw == "endif" && !condDirectiveStack.empty()) {
      condDirectiveStack.pop_back();
    }
  }

  void flushLineBreak(bool blank) {
    if (!buf.empty() && buf.back() != '\n')
      buf.pushChar('\n');
    if (blank) {
      if (consecutiveBlankLines < 1 && !buf.empty()) {
        buf.pushChar('\n');
        ++consecutiveBlankLines;
      }
    } else {
      consecutiveBlankLines = 0;
    }
    atLineStart = true;
    canSoftWrapAfterLast = false;
    lastTokWasUnarySign = false;
    lastLineTok = nullptr;
  }

  void flushPendingNewline() {
    if (pendingNewline) {
      flushLineBreak(false);
      pendingNewline = false;
    }
  }

  size_t nextCodeIndex(size_t from) const {
    for (size_t k = from; k < toks.size(); ++k) {
      if (isCodeToken(toks[k]))
        return k;
    }
    return toks.size();
  }

  bool isTrailingCommentToEol(size_t idx) const {
    return idx < trailingCommentFlags.size() && trailingCommentFlags[idx] != 0;
  }

  size_t findMatchingRBrace(size_t lbraceIdx) const {
    int depth = 1;
    for (size_t k = lbraceIdx + 1; k < toks.size(); ++k) {
      if (toks[k].kind != FmtTok::Kind::Punct)
        continue;
      if (toks[k].text == "{") {
        ++depth;
      } else if (toks[k].text == "}") {
        --depth;
        if (depth == 0)
          return k;
      }
    }
    return toks.size();
  }

  BraceKind classifyLBrace(size_t idx) const {
    if (!parenStack.empty() || bracketDepth() > 0 || inlineBraceDepth > 0)
      return BraceKind::Inline;
    if (lastCodeTok &&
        (isPunct(*lastCodeTok, ".") || isPunct(*lastCodeTok, "'") ||
         isPunct(*lastCodeTok, "#") || isPunct(*lastCodeTok, "::")))
      return BraceKind::Inline;
    if (inExpr)
      return BraceKind::Inline;
    if (!braceStack.empty() &&
        braceStack.back().kind == BraceKind::EnumOrMatchBlock && lastCodeTok &&
        lastCodeTok->kind == FmtTok::Kind::Word &&
        !isBlockHeaderKeyword(lastCodeTok->text)) {
      return BraceKind::Inline;
    }
    if (stmtHeadWord == "struct")
      return BraceKind::StructBlock;
    if (stmtHeadWord == "enum" || stmtHeadWord == "match")
      return BraceKind::EnumOrMatchBlock;
    if (stmtHeadWord == "alt" || stmtHeadWord == "any")
      return BraceKind::SelectionBlock;
    if (!stmtHeadWord.empty() && isBlockHeaderKeyword(stmtHeadWord))
      return BraceKind::NormalBlock;
    // At statement start inside a block: { a, b } = expr; vs { stmt1; stmt2; }
    size_t ridx = findMatchingRBrace(idx);
    size_t after = nextCodeIndex(ridx + 1);
    if (after < toks.size() &&
        (isPunct(toks[after], "=") || isPunct(toks[after], ":=")))
      return BraceKind::Inline;
    return BraceKind::NormalBlock;
  }

  void recordCodeToken(const FmtTok &tok) {
    prevLastCodeTok = lastCodeTok;
    lastCodeTok = &tok;
  }

  void handleNewline() {
    if (pendingNewline) {
      bool blankAfterContinuation = !buf.empty() && buf.back() == '\n';
      if (blankAfterContinuation)
        buf.pushChar('\n');
      flushLineBreak(false);
      if (blankAfterContinuation)
        consecutiveBlankLines = 1;
      pendingNewline = false;
      return;
    }
    if (!atLineStart) {
      flushLineBreak(false);
      return;
    }
    // Explicit blank line present in input: preserve up to 1 blank line.
    if (!buf.empty() && consecutiveBlankLines < 1) {
      buf.pushChar('\n');
      ++consecutiveBlankLines;
    }
  }

  void handleDirective(const FmtTok &tok) {
    if (!atLineStart || pendingNewline) {
      flushLineBreak(false);
      pendingNewline = false;
    }
    currentLineIndent = 0;
    buf.appendSpanningText(tok.text, tok.startLine);
    updateCondDirectiveNesting(tok.text);
    atLineStart = false;
    pendingNewline = true;
    canSoftWrapAfterLast = false;
    lastLineTok = &tok;
    lastTokWasUnarySign = false;
    consecutiveBlankLines = 0;
  }

  void handleLineComment(const FmtTok &tok) {
    if (atLineStart) {
      int ind = currentBlockDepth();
      currentLineIndent = ind;
      buf.append(indentStr(ind));
      buf.append(tok.text);
    } else {
      buf.pushChar(' ');
      buf.append(tok.text);
    }
    atLineStart = false;
    pendingNewline = true;
    canSoftWrapAfterLast = false;
    lastLineTok = &tok;
    lastTokWasUnarySign = false;
    consecutiveBlankLines = 0;
  }

  void handleBlockComment(size_t idx, const FmtTok &tok) {
    bool keepTrailing =
        pendingNewline && !atLineStart && isTrailingCommentToEol(idx);
    if (!keepTrailing)
      flushPendingNewline();

    if (atLineStart) {
      int ind = currentBlockDepth();
      currentLineIndent = ind;
      buf.append(indentStr(ind));
      buf.appendSpanningText(tok.text, tok.startLine);
    } else {
      if (lastLineTok &&
          (tok.spaceBefore || isTrailingCommentAnchor(*lastLineTok)))
        buf.pushChar(' ');
      buf.appendSpanningText(tok.text, tok.startLine);
    }
    atLineStart = false;
    canSoftWrapAfterLast = false;
    lastLineTok = &tok;
    lastTokWasUnarySign = false;
    consecutiveBlankLines = 0;
  }

  bool hasNonNewlineBetween(size_t from, size_t to) const {
    for (size_t k = from; k < to; ++k) {
      if (toks[k].kind != FmtTok::Kind::Newline)
        return true;
    }
    return false;
  }

  std::size_t unbreakableChunkWidth(size_t idx) const {
    std::size_t width = toks[idx].text.size();
    int localBracket = isPunct(toks[idx], "[") ? 1 : 0;
    for (size_t k = idx + 1; k < toks.size() && width <= kSoftWrapColumnLimit;
         ++k) {
      const FmtTok &prev = toks[k - 1];
      const FmtTok &cur = toks[k];
      if (!isCodeToken(cur))
        break;
      if (localBracket == 0 && cur.kind == FmtTok::Kind::Word &&
          cur.text == "else") {
        break;
      }
      if (localBracket == 0 && prev.kind == FmtTok::Kind::Punct &&
          (prev.text == "," || prev.text == ";" || prev.text == ":" ||
           isSoftWrapBinaryOp(prev.text))) {
        break;
      }
      if (isPunct(cur, "["))
        ++localBracket;
      else if (isPunct(cur, "]") && localBracket > 0)
        --localBracket;
      bool sp = needsSpaceBetween(prev, cur, (k >= 2 ? &toks[k - 2] : nullptr),
                                  false, false);
      width += (sp ? 1U : 0U) + cur.text.size();
    }
    return width;
  }

  bool isExprElseBreakToken(const FmtTok &tok) const {
    return tok.kind == FmtTok::Kind::Word && tok.text == "else" &&
           (inExpr || !parenStack.empty() || inlineBraceDepth > 0) &&
           bracketDepth() == 0;
  }

  void maybeSoftWrapBefore(size_t idx, const FmtTok &tok, bool colonSpecial,
                           bool isUnarySign) {
    bool allowBreak = canSoftWrapAfterLast || isExprElseBreakToken(tok);
    if (atLineStart || !allowBreak || !lastLineTok ||
        !isSoftWrapAllowedOnLine(tok.startLine))
      return;
    if (isCurClosingOrPostfixTight(tok) || isPunct(tok, "}") ||
        isPunct(tok, "#") || isPunct(tok, "'"))
      return;
    bool needSp = needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok,
                                    colonSpecial,
                                    isUnarySign || lastTokWasUnarySign);
    std::size_t projected =
        buf.currentCol + (needSp ? 1U : 0U) + unbreakableChunkWidth(idx);
    if (projected > kSoftWrapColumnLimit)
      flushLineBreak(false);
  }

  void emitInlineTokenText(const FmtTok &tok, int lineIndent, bool colonSpecial,
                           bool isUnarySign) {
    if (atLineStart) {
      currentLineIndent = lineIndent;
      buf.append(indentStr(lineIndent));
    } else if (lastLineTok &&
               needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok,
                                 colonSpecial,
                                 isUnarySign || lastTokWasUnarySign)) {
      buf.pushChar(' ');
    }
    if (tok.endLine > tok.startLine)
      buf.appendSpanningText(tok.text, tok.startLine);
    else
      buf.append(tok.text);
    atLineStart = false;
    lastLineTok = &tok;
    lastTokWasUnarySign = isUnarySign;
    consecutiveBlankLines = 0;
  }

  void handleLBrace(size_t idx, const FmtTok &tok) {
    BraceKind bk = classifyLBrace(idx);
    flushPendingNewline();
    if (bk == BraceKind::Inline)
      maybeSoftWrapBefore(idx, tok, false, false);

    int lineIndent = (bk == BraceKind::Inline && atLineStart)
                         ? computeContinuationIndent(false)
                         : currentBlockDepth();
    emitInlineTokenText(tok, lineIndent, false, false);
    canSoftWrapAfterLast = false;

    braceStack.push_back(
        BraceEntry{bk, ternaryDepth, inExpr, currentLineIndent});
    ternaryDepth = 0;
    if (bk == BraceKind::Inline) {
      ++inlineBraceDepth;
      recordCodeToken(tok);
      return;
    }

    inExpr = false;
    stmtHeadWord.clear();
    // Check if empty block `{}` immediately closed by `}`
    size_t nxt = nextCodeIndex(idx + 1);
    if (nxt < toks.size() && isPunct(toks[nxt], "}"))
      pendingNewline = hasNonNewlineBetween(idx + 1, nxt);
    else
      pendingNewline = true;
    recordCodeToken(tok);
  }

  BraceEntry popBraceEntry() {
    if (braceStack.empty())
      return BraceEntry{};
    BraceEntry entry = braceStack.back();
    braceStack.pop_back();
    return entry;
  }

  void handleRBrace(size_t idx, const FmtTok &tok) {
    BraceEntry entry = popBraceEntry();
    ternaryDepth = entry.savedTernaryDepth;
    if (entry.kind == BraceKind::Inline) {
      inlineBraceDepth = std::max(0, inlineBraceDepth - 1);
      inExpr = entry.savedInExpr;
      flushPendingNewline();
      emitInlineTokenText(tok, entry.openLineIndent, false, false);
      canSoftWrapAfterLast = false;
      recordCodeToken(tok);
      return;
    }

    // Closing a block brace: check if directly paired `{}` on same line
    bool immediateEmpty = (lastLineTok && isPunct(*lastLineTok, "{"));
    if (!immediateEmpty && (!atLineStart || pendingNewline)) {
      flushLineBreak(false);
      pendingNewline = false;
    }
    if (atLineStart) {
      int ind = currentBlockDepth();
      currentLineIndent = ind;
      buf.append(indentStr(ind));
    }
    buf.pushChar('}');
    atLineStart = false;
    canSoftWrapAfterLast = false;
    lastLineTok = &tok;
    lastTokWasUnarySign = false;
    consecutiveBlankLines = 0;
    inExpr = false;
    stmtHeadWord.clear();

    // Struct/Enum closing `};` stays together; `else` after `}` stays on next/same check
    size_t nxt = nextCodeIndex(idx + 1);
    bool keepSemicolonTogether =
        ((entry.kind == BraceKind::StructBlock ||
          entry.kind == BraceKind::EnumOrMatchBlock) &&
         nxt < toks.size() && isPunct(toks[nxt], ";"));
    bool keepCommaTogether =
        (!braceStack.empty() &&
         braceStack.back().kind == BraceKind::EnumOrMatchBlock &&
         nxt < toks.size() &&
         (isPunct(toks[nxt], ",") || isPunct(toks[nxt], ";")));
    bool nextIsElse =
        (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Word &&
         toks[nxt].text == "else");
    if (!keepSemicolonTogether && !keepCommaTogether && !nextIsElse)
      pendingNewline = true;

    recordCodeToken(tok);
  }

  bool isAtTopStmtLevel() const {
    return parenStack.empty() && bracketDepth() == 0 && inlineBraceDepth == 0;
  }

  bool computeIsUnarySign(const FmtTok &tok) const {
    if (tok.kind != FmtTok::Kind::Punct ||
        (tok.text != "+" && tok.text != "-"))
      return false;
    if (!lastCodeTok)
      return true;
    if (lastCodeTok->kind == FmtTok::Kind::Punct &&
        !isValueEndToken(*lastCodeTok))
      return true;
    return lastCodeTok->kind == FmtTok::Kind::Word &&
           lastCodeTok->text == "return";
  }

  bool computeColonSpecial(const FmtTok &tok) const {
    bool involvesColon =
        isPunct(tok, ":") || (lastLineTok && isPunct(*lastLineTok, ":"));
    return involvesColon && ternaryDepth == 0 && isAtTopStmtLevel();
  }

  void updateWordState(size_t idx, const FmtTok &tok) {
    if (isAtTopStmtLevel() && !inExpr) {
      if (stmtHeadWord.empty() || stmtHeadWord == "pub")
        stmtHeadWord = tok.text;
    } else if (tok.text == "match" && isAtTopStmtLevel()) {
      size_t nxt = nextCodeIndex(idx + 1);
      if (nxt < toks.size() && isPunct(toks[nxt], "("))
        stmtHeadWord = "match";
    }
    if (tok.text == "return") {
      inExpr = true;
    } else if (tok.text == "else" && !inExpr && isAtTopStmtLevel()) {
      stmtHeadWord = "else";
    }
    prevCodeWord = tok.text;
  }

  void handleOpenParen() {
    bool hdr = parenStack.empty() && !prevCodeWord.empty() &&
               isKeywordNeedingParenSpace(prevCodeWord) &&
               (!inExpr || isKeywordNeedingParenSpace(stmtHeadWord));
    parenStack.push_back(
        ParenEntry{hdr ? ParenOwner::Header : ParenOwner::None, ternaryDepth});
    ternaryDepth = 0;
  }

  void handleCloseParen() {
    ParenOwner owner = ParenOwner::None;
    if (!parenStack.empty()) {
      owner = parenStack.back().owner;
      ternaryDepth = parenStack.back().savedTernaryDepth;
      parenStack.pop_back();
    }
    if (owner == ParenOwner::Header && parenStack.empty())
      inExpr = false;
  }

  void handleColonState() {
    if (ternaryDepth > 0) {
      --ternaryDepth;
      return;
    }
    if (isAtTopStmtLevel() && genericAngleDepth == 0) {
      inExpr = false;
      if (stmtHeadWord != "enum" && stmtHeadWord != "const" &&
          stmtHeadWord != "func" && stmtHeadWord != "module") {
        stmtHeadWord.clear();
      }
    }
  }

  void updateSoftWrapEligibility(const FmtTok &tok, bool wasTernaryColon,
                                 bool isUnarySign) {
    if (tok.kind != FmtTok::Kind::Punct || bracketDepth() > 0) {
      canSoftWrapAfterLast = false;
      return;
    }
    if (tok.text == ",") {
      canSoftWrapAfterLast = (inlineBraceDepth > 0 || !parenStack.empty());
      return;
    }
    bool inWrapContext =
        inExpr || inlineBraceDepth > 0 || !parenStack.empty();
    if (wasTernaryColon && inWrapContext) {
      canSoftWrapAfterLast = true;
      return;
    }
    if (inWrapContext && isSoftWrapBinaryOp(tok.text) && !isUnarySign) {
      canSoftWrapAfterLast = true;
      return;
    }
    canSoftWrapAfterLast = false;
  }

  void updatePunctState(const FmtTok &tok) {
    if (tok.text == "(") {
      handleOpenParen();
    } else if (tok.text == ")") {
      handleCloseParen();
    } else if (tok.text == "[" || tok.text == "#[") {
      bracketTernaryStack.push_back(ternaryDepth);
      ternaryDepth = 0;
    } else if (tok.text == "]") {
      if (!bracketTernaryStack.empty()) {
        ternaryDepth = bracketTernaryStack.back();
        bracketTernaryStack.pop_back();
      }
    } else if (tok.isGenericAngle && tok.text == "<") {
      ++genericAngleDepth;
    } else if (tok.isGenericAngle && tok.text == ">") {
      genericAngleDepth = std::max(0, genericAngleDepth - 1);
    } else if (tok.text == "=" || tok.text == ":=") {
      if (genericAngleDepth == 0)
        inExpr = true;
    } else if (tok.text == "?") {
      ++ternaryDepth;
    } else if (tok.text == ":") {
      handleColonState();
    } else if (tok.text == "," && isAtTopStmtLevel() && !braceStack.empty() &&
               braceStack.back().kind == BraceKind::EnumOrMatchBlock) {
      inExpr = false;
      ternaryDepth = 0;
      stmtHeadWord.clear();
      prevCodeWord.clear();
    } else if (tok.text == ";" && isAtTopStmtLevel()) {
      inExpr = false;
      ternaryDepth = 0;
      stmtHeadWord.clear();
      prevCodeWord.clear();
      pendingNewline = true;
    }
  }

  void handleGeneralCodeToken(size_t idx, const FmtTok &tok) {
    flushPendingNewline();

    bool isUnarySign = computeIsUnarySign(tok);
    bool colonSpecial = computeColonSpecial(tok);
    bool wasTernaryColon = isPunct(tok, ":") && ternaryDepth > 0;

    maybeSoftWrapBefore(idx, tok, colonSpecial, isUnarySign);

    bool closingSemi = (tok.kind == FmtTok::Kind::Punct && tok.text == ";");
    int lineIndent = atLineStart ? computeContinuationIndent(closingSemi)
                                 : currentBlockDepth();

    emitInlineTokenText(tok, lineIndent, colonSpecial, isUnarySign);

    if (tok.kind == FmtTok::Kind::Word)
      updateWordState(idx, tok);
    else if (tok.kind == FmtTok::Kind::Punct)
      updatePunctState(tok);

    updateSoftWrapEligibility(tok, wasTernaryColon, isUnarySign);
    recordCodeToken(tok);
  }

  void processToken(size_t idx) {
    const FmtTok &tok = toks[idx];
    buf.activeLine = tok.startLine;
    if (tok.kind == FmtTok::Kind::Newline) {
      handleNewline();
      return;
    }
    if (tok.kind == FmtTok::Kind::Directive) {
      handleDirective(tok);
      return;
    }
    if (tok.kind == FmtTok::Kind::LineComment) {
      handleLineComment(tok);
      return;
    }
    if (tok.kind == FmtTok::Kind::BlockComment) {
      handleBlockComment(idx, tok);
      return;
    }
    if (isPunct(tok, "{")) {
      handleLBrace(idx, tok);
      return;
    }
    if (isPunct(tok, "}")) {
      handleRBrace(idx, tok);
      return;
    }
    handleGeneralCodeToken(idx, tok);
  }

  void flushFinalEofNewline(int totalLines) {
    if (!buf.empty() && buf.back() != '\n') {
      if (totalLines > 0)
        buf.activeLine = totalLines;
      buf.pushChar('\n');
    }
  }

  std::string finalizeFullOutput() {
    flushFinalEofNewline(0);
    std::string &out = buf.full;
    while (out.size() >= 2 && out[out.size() - 1] == '\n' &&
           out[out.size() - 2] == '\n') {
      out.pop_back();
    }
    return std::move(out);
  }
};

bool isAllNewlines(const std::string &s) {
  return std::all_of(s.begin(), s.end(), [](char c) { return c == '\n'; });
}

void trimEofRangeReplacement(std::string &rep) {
  if (rep.empty())
    return;
  if (isAllNewlines(rep)) {
    rep.clear();
    return;
  }
  while (rep.size() >= 2 && rep[rep.size() - 1] == '\n' &&
         rep[rep.size() - 2] == '\n') {
    rep.pop_back();
  }
}

} // namespace

// @req CLI-1.2-001
// @req CLI-1.2-002
std::string formatNsxSource(const std::string &rawInput) {
  std::string norm = normalizeLineEndings(rawInput);
  std::vector<FmtTok> toks = lexForFormat(norm);
  trimLeadingAndTrailingNewlines(toks);
  if (toks.empty())
    return "";

  FormatEmitter emitter(toks, norm.size() + 64);
  for (size_t idx = 0; idx < toks.size(); ++idx)
    emitter.processToken(idx);
  return emitter.finalizeFullOutput();
}

FormatTextEdit computeNsxRangeEdit(const std::string &rawInput, int startLine,
                                   int endLine) {
  FormatTextEdit edit;
  if (rawInput.empty() || endLine < startLine)
    return edit;

  std::vector<PhysicalLineSpan> physLines = splitPhysicalLines(rawInput);
  int totalLines = static_cast<int>(physLines.size());
  if (totalLines == 0 || endLine < 1 || startLine > totalLines)
    return edit;

  int sLine = std::max(1, startLine);
  int eLine = std::min(totalLines, endLine);
  if (sLine > eLine)
    return edit;

  std::string norm = normalizeLineEndings(rawInput);
  std::vector<FmtTok> toks = lexForFormat(norm);

  FormatEmitter emitter(toks, norm.size() + 64, totalLines);
  emitter.setSoftWrapRangeFilter(sLine, eLine);
  for (size_t idx = 0; idx < toks.size(); ++idx)
    emitter.processToken(idx);
  emitter.flushFinalEofNewline(totalLines);

  std::string rep;
  for (int ln = sLine; ln <= eLine; ++ln)
    rep += emitter.buf.byLine[static_cast<std::size_t>(ln)];

  if (eLine == totalLines)
    trimEofRangeReplacement(rep);

  std::size_t startOff = physLines[static_cast<std::size_t>(sLine - 1)].beginOffset;
  std::size_t endOff = physLines[static_cast<std::size_t>(eLine - 1)].endOffset;

  edit.startLine = sLine;
  edit.endLine = eLine;
  edit.startOffset = startOff;
  edit.endOffset = endOff;
  if (rawInput.compare(startOff, endOff - startOff, rep) != 0) {
    edit.replacement = std::move(rep);
    edit.hasChange = true;
  }
  return edit;
}

std::string formatNsxRange(const std::string &rawInput, int startLine,
                           int endLine) {
  FormatTextEdit edit = computeNsxRangeEdit(rawInput, startLine, endLine);
  if (!edit.hasChange)
    return rawInput;

  std::string out;
  out.reserve(edit.startOffset + edit.replacement.size() +
              (rawInput.size() - edit.endOffset));
  out.append(rawInput, 0, edit.startOffset);
  out.append(edit.replacement);
  out.append(rawInput, edit.endOffset, rawInput.size() - edit.endOffset);
  return out;
}

} // namespace nsx::format
