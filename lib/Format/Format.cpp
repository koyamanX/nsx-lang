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
  bool atLineStart = true;
  std::vector<FmtTok> toks;

  explicit FormatLexer(const std::string &src)
      : srcNorm(src), n(src.size()) {}

  void pushTok(FmtTok::Kind k, std::string txt) {
    toks.push_back(FmtTok{k, std::move(txt), false, false});
    atLineStart = false;
  }

  void lexDirective() {
    size_t start = i;
    while (i < n) {
      if (srcNorm[i] == '\\' && i + 1 < n && srcNorm[i + 1] == '\n') {
        i += 2;
        continue;
      }
      if (srcNorm[i] == '\n')
        break;
      ++i;
    }
    std::string dir = srcNorm.substr(start, i - start);
    trimTrailingHorizSpace(dir);
    pushTok(FmtTok::Kind::Directive, std::move(dir));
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
    bool spBefore = (i > 0 && isSpaceOrNewline(srcNorm[i - 1]));
    size_t start = i;
    i += 2;
    while (i + 1 < n && (srcNorm[i] != '*' || srcNorm[i + 1] != '/'))
      ++i;
    i = (i + 1 < n) ? (i + 2) : n;
    bool spAfter = (i < n && isSpaceOrNewline(srcNorm[i]));
    toks.push_back(FmtTok{FmtTok::Kind::BlockComment,
                          srcNorm.substr(start, i - start), spBefore, spAfter});
    atLineStart = false;
  }

  void lexStringLiteral() {
    size_t start = i++;
    while (i < n) {
      if (srcNorm[i] == '\\' && i + 1 < n) {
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
    pushTok(FmtTok::Kind::StringLit, srcNorm.substr(start, i - start));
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

  bool tryLexTwoCharPunct() {
    static constexpr std::array<const char *, 14> kOps = {
        ":=", "++", "--", "==", "!=", "<=", ">=",
        "<<", ">>", "&&", "||", "~&", "~|", "~^"};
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
      toks.push_back(FmtTok{FmtTok::Kind::Newline, "\n", false, false});
      ++i;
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
    if (tryLexTwoCharPunct())
      return;
    pushTok(FmtTok::Kind::Punct, std::string(1, srcNorm[i++]));
  }
};

std::vector<FmtTok> lexForFormat(const std::string &srcNorm) {
  FormatLexer lexer(srcNorm);
  while (lexer.i < lexer.n)
    lexer.step();
  return std::move(lexer.toks);
}

bool isBinaryOrAssignOp(const std::string &p) {
  return p == "=" || p == ":=" || p == "+" || p == "-" || p == "*" ||
         p == "/" || p == "%" || p == "&" || p == "|" || p == "^" ||
         p == "<<" || p == ">>" || p == "<" || p == "<=" || p == ">" ||
         p == ">=" || p == "==" || p == "!=" || p == "&&" || p == "||" ||
         p == "~&" || p == "~|" || p == "~^" || p == "?";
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
  return w == "if" || w == "for" || w == "while" || w == "generate";
}

bool isBlockHeaderKeyword(const std::string &w) {
  return w == "declare" || w == "module" || w == "struct" || w == "func" ||
         w == "proc" || w == "state" || w == "seq" || w == "_init" ||
         w == "alt" || w == "any" || w == "else" || w == "if" || w == "for" ||
         w == "while" || w == "generate";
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
  // Cast prefixes: 4'(x), 4#(x), 17'in, 17#in, 16'{opreg}, (W+1)'in
  if ((prev.kind == FmtTok::Kind::Word || isPunct(prev, ")")) &&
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
          cur.text == "," || cur.text == "++" || cur.text == "--");
}

SpaceDecision decideDelimiterSpace(const FmtTok &prev, const FmtTok &cur,
                                   const FmtTok *prevPrev,
                                   bool colonIsLabelOrPortOrBranch) {
  if (isPunct(prev, ".") || isPunct(cur, "."))
    return SpaceDecision::NoSpace;
  if (isPunct(prev, "(") || isPunct(prev, "["))
    return SpaceDecision::NoSpace;
  if (isCurClosingOrPostfixTight(cur))
    return SpaceDecision::NoSpace;
  if (isPunct(cur, "(")) {
    bool sp = prev.kind == FmtTok::Kind::Word &&
              (isKeywordNeedingParenSpace(prev.text) || prev.text == "return");
    return sp ? SpaceDecision::Space : SpaceDecision::NoSpace;
  }
  if (isPunct(cur, "["))
    return SpaceDecision::NoSpace;
  if (isPunct(prev, ",") || isPunct(prev, ";"))
    return SpaceDecision::Space;
  if (isPunct(prev, ":")) {
    bool sp = colonIsLabelOrPortOrBranch || isValueEndToken(*prevPrev) ||
              (prevPrev && prevPrev->kind == FmtTok::Kind::Punct);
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

std::string indentStr(int depth) {
  return std::string(static_cast<size_t>(std::max(0, depth) * 4), ' ');
}

struct FormatEmitter {
  enum class BraceKind { NormalBlock, StructBlock, SelectionBlock, Inline };
  enum class ParenOwner { None, Header };
  struct BraceEntry {
    BraceKind kind = BraceKind::NormalBlock;
    int savedParenDepth = 0;
    int savedBracketDepth = 0;
    int savedTernaryDepth = 0;
    bool savedInExpr = false;
  };

  const std::vector<FmtTok> &toks;
  std::vector<BraceEntry> braceStack;
  std::vector<ParenOwner> parenStack;
  int bracketDepth = 0;
  int inlineBraceDepth = 0;
  int ternaryDepth = 0;
  bool inExpr = false;
  std::string stmtHeadWord;
  std::string prevCodeWord;

  std::string out;
  bool atLineStart = true;
  bool pendingNewline = false;
  int consecutiveBlankLines = 0;
  const FmtTok *lastCodeTok = nullptr;
  const FmtTok *prevLastCodeTok = nullptr;
  const FmtTok *lastLineTok = nullptr;

  FormatEmitter(const std::vector<FmtTok> &tokens, size_t reserveHint)
      : toks(tokens) {
    out.reserve(reserveHint);
  }

  int currentBlockDepth() const {
    int d = 0;
    for (const auto &b : braceStack) {
      if (b.kind != BraceKind::Inline)
        ++d;
    }
    return d;
  }

  void flushLineBreak(bool blank) {
    if (!out.empty() && out.back() != '\n')
      out.push_back('\n');
    if (blank) {
      if (consecutiveBlankLines < 1 && !out.empty()) {
        out.push_back('\n');
        ++consecutiveBlankLines;
      }
    } else {
      consecutiveBlankLines = 0;
    }
    atLineStart = true;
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
    if (!parenStack.empty() || bracketDepth > 0 || inlineBraceDepth > 0 ||
        inExpr)
      return BraceKind::Inline;
    if (lastCodeTok &&
        (isPunct(*lastCodeTok, ".") || isPunct(*lastCodeTok, "'") ||
         isPunct(*lastCodeTok, "#")))
      return BraceKind::Inline;
    if (stmtHeadWord == "struct")
      return BraceKind::StructBlock;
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
      flushLineBreak(false);
      pendingNewline = false;
      return;
    }
    if (!atLineStart) {
      flushLineBreak(false);
      return;
    }
    // Explicit blank line present in input: preserve up to 1 blank line.
    if (!out.empty() && consecutiveBlankLines < 1) {
      out.push_back('\n');
      ++consecutiveBlankLines;
    }
  }

  void handleDirective(const FmtTok &tok) {
    if (!atLineStart || pendingNewline)
      flushLineBreak(false);
    out += tok.text;
    atLineStart = false;
    pendingNewline = true;
    lastLineTok = &tok;
    consecutiveBlankLines = 0;
  }

  bool isDirectlyBeforeClosingBrace(size_t idx, size_t nxt) const {
    for (size_t k = idx + 1; k < toks.size(); ++k) {
      if (toks[k].kind == FmtTok::Kind::Newline ||
          toks[k].kind == FmtTok::Kind::LineComment ||
          toks[k].kind == FmtTok::Kind::BlockComment)
        continue;
      return isPunct(toks[k], "}") && idx == nxt - 1;
    }
    return false;
  }

  int computeLineCommentIndent(size_t idx) const {
    size_t nxt = nextCodeIndex(idx + 1);
    int ind = currentBlockDepth();
    if (nxt < toks.size() && isPunct(toks[nxt], "}") && !braceStack.empty() &&
        braceStack.back().kind != BraceKind::Inline) {
      if (ind > 0 && isDirectlyBeforeClosingBrace(idx, nxt))
        --ind;
    }
    return ind;
  }

  void handleLineComment(size_t idx, const FmtTok &tok) {
    if (atLineStart) {
      out += indentStr(computeLineCommentIndent(idx));
      out += tok.text;
    } else {
      out += " ";
      out += tok.text;
    }
    atLineStart = false;
    pendingNewline = true;
    lastLineTok = &tok;
    consecutiveBlankLines = 0;
  }

  void handleBlockComment(const FmtTok &tok) {
    flushPendingNewline();
    if (atLineStart) {
      out += indentStr(currentBlockDepth());
      out += tok.text;
    } else {
      if (lastLineTok && tok.spaceBefore)
        out += " ";
      out += tok.text;
    }
    atLineStart = false;
    lastLineTok = &tok;
    consecutiveBlankLines = 0;
  }

  bool hasNonNewlineBetween(size_t from, size_t to) const {
    for (size_t k = from; k < to; ++k) {
      if (toks[k].kind != FmtTok::Kind::Newline)
        return true;
    }
    return false;
  }

  void emitInlineTokenText(const FmtTok &tok, int lineIndent, bool colonSpecial,
                           bool isUnarySign) {
    if (atLineStart)
      out += indentStr(lineIndent);
    else if (lastLineTok &&
             needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok, colonSpecial,
                               isUnarySign))
      out += " ";
    out += tok.text;
    atLineStart = false;
    lastLineTok = &tok;
    consecutiveBlankLines = 0;
  }

  void handleLBrace(size_t idx, const FmtTok &tok) {
    BraceKind bk = classifyLBrace(idx);
    flushPendingNewline();
    emitInlineTokenText(tok, currentBlockDepth(), false, false);

    braceStack.push_back(BraceEntry{bk, static_cast<int>(parenStack.size()),
                                    bracketDepth, ternaryDepth, inExpr});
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
    if (entry.kind == BraceKind::Inline) {
      inlineBraceDepth = std::max(0, inlineBraceDepth - 1);
      flushPendingNewline();
      emitInlineTokenText(tok, currentBlockDepth(), false, false);
      recordCodeToken(tok);
      return;
    }

    // Closing a block brace: check if directly paired `{}` on same line
    bool immediateEmpty = (lastLineTok && isPunct(*lastLineTok, "{"));
    if (!immediateEmpty && (!atLineStart || pendingNewline)) {
      flushLineBreak(false);
      pendingNewline = false;
    }
    if (atLineStart)
      out += indentStr(currentBlockDepth());
    out += "}";
    atLineStart = false;
    lastLineTok = &tok;
    consecutiveBlankLines = 0;
    inExpr = false;
    stmtHeadWord.clear();

    // Struct closing `};` stays together; `else` after `}` stays on next/same check
    size_t nxt = nextCodeIndex(idx + 1);
    bool keepSemicolonTogether = (entry.kind == BraceKind::StructBlock &&
                                  nxt < toks.size() && isPunct(toks[nxt], ";"));
    bool nextIsElse = (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Word &&
                       toks[nxt].text == "else");
    if (!keepSemicolonTogether && !nextIsElse)
      pendingNewline = true;

    recordCodeToken(tok);
  }

  bool isAtTopStmtLevel() const {
    return parenStack.empty() && bracketDepth == 0 && inlineBraceDepth == 0;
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

  void updateWordState(const FmtTok &tok) {
    if (stmtHeadWord.empty() && isAtTopStmtLevel() && !inExpr)
      stmtHeadWord = tok.text;
    if (tok.text == "return") {
      inExpr = true;
    } else if (tok.text == "else") {
      inExpr = false;
      stmtHeadWord = "else";
    }
    prevCodeWord = tok.text;
  }

  void handleOpenParen() {
    bool hdr = parenStack.empty() && !prevCodeWord.empty() &&
               isKeywordNeedingParenSpace(prevCodeWord) &&
               (!inExpr || isKeywordNeedingParenSpace(stmtHeadWord));
    parenStack.push_back(hdr ? ParenOwner::Header : ParenOwner::None);
  }

  void handleCloseParen() {
    ParenOwner owner = ParenOwner::None;
    if (!parenStack.empty()) {
      owner = parenStack.back();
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
    if (isAtTopStmtLevel()) {
      inExpr = false;
      stmtHeadWord.clear();
    }
  }

  void updatePunctState(const FmtTok &tok) {
    if (tok.text == "(") {
      handleOpenParen();
    } else if (tok.text == ")") {
      handleCloseParen();
    } else if (tok.text == "[") {
      ++bracketDepth;
    } else if (tok.text == "]") {
      bracketDepth = std::max(0, bracketDepth - 1);
    } else if (tok.text == "=" || tok.text == ":=") {
      inExpr = true;
    } else if (tok.text == "?") {
      ++ternaryDepth;
    } else if (tok.text == ":") {
      handleColonState();
    } else if (tok.text == ";" && isAtTopStmtLevel()) {
      inExpr = false;
      ternaryDepth = 0;
      stmtHeadWord.clear();
      prevCodeWord.clear();
      pendingNewline = true;
    }
  }

  void handleGeneralCodeToken(const FmtTok &tok) {
    flushPendingNewline();

    bool isUnarySign = computeIsUnarySign(tok);
    bool colonSpecial = computeColonSpecial(tok);

    // Continuation indent inside multi-line statements (e.g. `q =\n // note\n a;`)
    int lineIndent = currentBlockDepth();
    if (atLineStart && (inExpr || !parenStack.empty() || bracketDepth > 0) &&
        (tok.kind != FmtTok::Kind::Punct || tok.text != ";")) {
      lineIndent += 1;
    }

    emitInlineTokenText(tok, lineIndent, colonSpecial, isUnarySign);

    if (tok.kind == FmtTok::Kind::Word)
      updateWordState(tok);
    else if (tok.kind == FmtTok::Kind::Punct)
      updatePunctState(tok);

    recordCodeToken(tok);
  }

  void processToken(size_t idx) {
    const FmtTok &tok = toks[idx];
    if (tok.kind == FmtTok::Kind::Newline) {
      handleNewline();
      return;
    }
    if (tok.kind == FmtTok::Kind::Directive) {
      handleDirective(tok);
      return;
    }
    if (tok.kind == FmtTok::Kind::LineComment) {
      handleLineComment(idx, tok);
      return;
    }
    if (tok.kind == FmtTok::Kind::BlockComment) {
      handleBlockComment(tok);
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
    handleGeneralCodeToken(tok);
  }

  std::string finalizeOutput() {
    if (!out.empty() && out.back() != '\n')
      out.push_back('\n');
    // Strip trailing blank lines at EOF while keeping final newline
    while (out.size() >= 2 && out[out.size() - 1] == '\n' &&
           out[out.size() - 2] == '\n') {
      out.pop_back();
    }
    return std::move(out);
  }
};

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
  return emitter.finalizeOutput();
}

} // namespace nsx::format
