// SPDX-License-Identifier: Apache-2.0
#include "nsx/Format/Format.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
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

bool isWordTokChar(unsigned char c) {
  return isIdentCont(c) || c == '$';
}

std::vector<FmtTok> lexForFormat(const std::string &srcNorm) {
  std::vector<FmtTok> toks;
  size_t n = srcNorm.size();
  size_t i = 0;
  bool atLineStart = true;

  auto pushWithCommentSpaces = [&](FmtTok::Kind k, std::string txt) {
    toks.push_back(FmtTok{k, std::move(txt), false, false});
    atLineStart = false;
  };

  while (i < n) {
    unsigned char c = static_cast<unsigned char>(srcNorm[i]);
    if (c == '\n') {
      toks.push_back(FmtTok{FmtTok::Kind::Newline, "\n", false, false});
      ++i;
      atLineStart = true;
      continue;
    }
    if (c == ' ' || c == '\t') {
      if (!toks.empty() && toks.back().kind == FmtTok::Kind::BlockComment)
        toks.back().spaceAfter = true;
      ++i;
      continue;
    }

    // Preprocessor directive at start of logical line
    if (atLineStart && c == '#') {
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
      while (!dir.empty() && (dir.back() == ' ' || dir.back() == '\t'))
        dir.pop_back();
      pushWithCommentSpaces(FmtTok::Kind::Directive, std::move(dir));
      continue;
    }

    // Line comment
    if (c == '/' && i + 1 < n && srcNorm[i + 1] == '/') {
      size_t start = i;
      i += 2;
      while (i < n && srcNorm[i] != '\n')
        ++i;
      std::string lc = srcNorm.substr(start, i - start);
      while (!lc.empty() && (lc.back() == ' ' || lc.back() == '\t'))
        lc.pop_back();
      pushWithCommentSpaces(FmtTok::Kind::LineComment, std::move(lc));
      continue;
    }

    // Block comment
    if (c == '/' && i + 1 < n && srcNorm[i + 1] == '*') {
      bool spBefore = (i > 0 && (srcNorm[i - 1] == ' ' || srcNorm[i - 1] == '\t' ||
                                 srcNorm[i - 1] == '\n'));
      size_t start = i;
      i += 2;
      while (i + 1 < n && !(srcNorm[i] == '*' && srcNorm[i + 1] == '/'))
        ++i;
      if (i + 1 < n)
        i += 2;
      else
        i = n;
      bool spAfter = (i < n && (srcNorm[i] == ' ' || srcNorm[i] == '\t' ||
                                srcNorm[i] == '\n'));
      toks.push_back(FmtTok{FmtTok::Kind::BlockComment,
                            srcNorm.substr(start, i - start), spBefore, spAfter});
      atLineStart = false;
      continue;
    }

    // String literal
    if (c == '"') {
      size_t start = i++;
      while (i < n) {
        if (srcNorm[i] == '\\' && i + 1 < n) {
          i += 2;
          continue;
        }
        if (srcNorm[i] == '"' || srcNorm[i] == '\n') {
          if (srcNorm[i] == '"')
            ++i;
          break;
        }
        ++i;
      }
      pushWithCommentSpaces(FmtTok::Kind::StringLit,
                            srcNorm.substr(start, i - start));
      continue;
    }

    // %MACRO% expansion placeholder if closed on same line with identifier chars
    if (c == '%' && i + 1 < n && isIdentStart(static_cast<unsigned char>(srcNorm[i + 1]))) {
      size_t j = i + 2;
      while (j < n && isIdentCont(static_cast<unsigned char>(srcNorm[j])))
        ++j;
      if (j < n && srcNorm[j] == '%') {
        pushWithCommentSpaces(FmtTok::Kind::PercentMacro,
                              srcNorm.substr(i, j - i + 1));
        i = j + 1;
        continue;
      }
    }

    // Based/numeric/identifier literal (preserve 8'hA_5, W'h3, 1.5e-3, 0x1f intact)
    if (std::isdigit(c)) {
      size_t start = i;
      while (i < n && isWordTokChar(static_cast<unsigned char>(srcNorm[i])))
        ++i;
      if (i < n && srcNorm[i] == '.' && i + 1 < n &&
          std::isdigit(static_cast<unsigned char>(srcNorm[i + 1]))) {
        ++i;
        while (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i])))
          ++i;
        if (i < n && (srcNorm[i] == 'e' || srcNorm[i] == 'E')) {
          size_t ePos = i++;
          if (i < n && (srcNorm[i] == '+' || srcNorm[i] == '-'))
            ++i;
          if (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i]))) {
            while (i < n && std::isdigit(static_cast<unsigned char>(srcNorm[i])))
              ++i;
          } else {
            i = ePos;
          }
        }
      } else if (i < n && srcNorm[i] == '\'' && i + 1 < n &&
                 srcNorm[i + 1] != '(' && srcNorm[i + 1] != '{') {
        size_t qPos = i + 1;
        if (srcNorm[qPos] == 's' || srcNorm[qPos] == 'S')
          ++qPos;
        if (qPos < n &&
            (srcNorm[qPos] == 'b' || srcNorm[qPos] == 'B' ||
             srcNorm[qPos] == 'o' || srcNorm[qPos] == 'O' ||
             srcNorm[qPos] == 'd' || srcNorm[qPos] == 'D' ||
             srcNorm[qPos] == 'h' || srcNorm[qPos] == 'H')) {
          i = qPos + 1;
          while (i < n && (isWordTokChar(static_cast<unsigned char>(srcNorm[i])) ||
                           srcNorm[i] == '?'))
            ++i;
        }
      }
      pushWithCommentSpaces(FmtTok::Kind::Word, srcNorm.substr(start, i - start));
      continue;
    }

    if (isIdentStart(c) || c == '$') {
      size_t start = i++;
      while (i < n && isWordTokChar(static_cast<unsigned char>(srcNorm[i])))
        ++i;
      // Named width based literal e.g. W'h3
      if (i < n && srcNorm[i] == '\'' && i + 1 < n &&
          srcNorm[i + 1] != '(' && srcNorm[i + 1] != '{') {
        size_t qPos = i + 1;
        if (srcNorm[qPos] == 's' || srcNorm[qPos] == 'S')
          ++qPos;
        if (qPos < n &&
            (srcNorm[qPos] == 'b' || srcNorm[qPos] == 'B' ||
             srcNorm[qPos] == 'o' || srcNorm[qPos] == 'O' ||
             srcNorm[qPos] == 'd' || srcNorm[qPos] == 'D' ||
             srcNorm[qPos] == 'h' || srcNorm[qPos] == 'H')) {
          i = qPos + 1;
          while (i < n && (isWordTokChar(static_cast<unsigned char>(srcNorm[i])) ||
                           srcNorm[i] == '?'))
            ++i;
        }
      }
      pushWithCommentSpaces(FmtTok::Kind::Word, srcNorm.substr(start, i - start));
      continue;
    }

    // Multi-char operators
    auto match2 = [&](const char *op) {
      if (i + 1 < n && srcNorm[i] == op[0] && srcNorm[i + 1] == op[1]) {
        pushWithCommentSpaces(FmtTok::Kind::Punct, op);
        i += 2;
        return true;
      }
      return false;
    };
    if (match2(":=") || match2("++") || match2("--") || match2("==") ||
        match2("!=") || match2("<=") || match2(">=") || match2("<<") ||
        match2(">>") || match2("&&") || match2("||") || match2("~&") ||
        match2("~|") || match2("~^"))
      continue;

    pushWithCommentSpaces(FmtTok::Kind::Punct, std::string(1, srcNorm[i++]));
  }
  return toks;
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

bool isValueEndToken(const FmtTok &t) {
  if (t.kind == FmtTok::Kind::Word || t.kind == FmtTok::Kind::StringLit ||
      t.kind == FmtTok::Kind::PercentMacro)
    return true;
  if (t.kind == FmtTok::Kind::Punct &&
      (t.text == ")" || t.text == "]" || t.text == "}" ||
       t.text == "++" || t.text == "--"))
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

bool needsSpaceBetween(const FmtTok &prev, const FmtTok &cur,
                       const FmtTok *prevPrev, bool colonIsLabelOrPortOrBranch,
                       bool unarySign) {
  if (cur.kind == FmtTok::Kind::LineComment)
    return true;
  if (cur.kind == FmtTok::Kind::BlockComment)
    return cur.spaceBefore;
  if (prev.kind == FmtTok::Kind::BlockComment)
    return prev.spaceAfter;
  if (prev.kind == FmtTok::Kind::Directive || cur.kind == FmtTok::Kind::Directive)
    return true;

  auto prevIsWordLike =
      (prev.kind == FmtTok::Kind::Word || prev.kind == FmtTok::Kind::StringLit ||
       prev.kind == FmtTok::Kind::PercentMacro);
  auto curIsWordLike =
      (cur.kind == FmtTok::Kind::Word || cur.kind == FmtTok::Kind::StringLit ||
       cur.kind == FmtTok::Kind::PercentMacro);

  if (prevIsWordLike && curIsWordLike)
    return true;

  // Cast prefixes: 4'(x), 4#(x)
  if (prev.kind == FmtTok::Kind::Word && cur.kind == FmtTok::Kind::Punct &&
      (cur.text == "'" || cur.text == "#"))
    return false;
  if (prev.kind == FmtTok::Kind::Punct &&
      (prev.text == "'" || prev.text == "#") && cur.kind == FmtTok::Kind::Punct &&
      cur.text == "(")
    return false;

  // Concat replication: N{x} when prev is digits and cur is '{' (inline)
  if (prev.kind == FmtTok::Kind::Word && !prev.text.empty() &&
      std::isdigit(static_cast<unsigned char>(prev.text[0])) &&
      cur.kind == FmtTok::Kind::Punct && cur.text == "{")
    return false;

  if (prev.kind == FmtTok::Kind::Punct && prev.text == ".")
    return false;
  if (cur.kind == FmtTok::Kind::Punct && cur.text == ".")
    return false;

  if (prev.kind == FmtTok::Kind::Punct &&
      (prev.text == "(" || prev.text == "["))
    return false;
  if (cur.kind == FmtTok::Kind::Punct &&
      (cur.text == ")" || cur.text == "]" || cur.text == ";" ||
       cur.text == "," || cur.text == "++" || cur.text == "--"))
    return false;

  if (cur.kind == FmtTok::Kind::Punct && cur.text == "(")
    return prev.kind == FmtTok::Kind::Word &&
           (isKeywordNeedingParenSpace(prev.text) || prev.text == "return");
  if (cur.kind == FmtTok::Kind::Punct && cur.text == "[")
    return false;

  if (prev.kind == FmtTok::Kind::Punct && prev.text == ",")
    return true;
  if (prev.kind == FmtTok::Kind::Punct && prev.text == ";")
    return true;

  if (prev.kind == FmtTok::Kind::Punct && prev.text == ":")
    return colonIsLabelOrPortOrBranch || isValueEndToken(*prevPrev) ||
           (prevPrev && prevPrev->kind == FmtTok::Kind::Punct);

  if (cur.kind == FmtTok::Kind::Punct && cur.text == ":") {
    // Label `lbl:` stays attached to `lbl`; ternary `? a : b` and `func_in f(x) : y` have space
    return !colonIsLabelOrPortOrBranch;
  }

  if (cur.kind == FmtTok::Kind::Punct && isBinaryOrAssignOp(cur.text)) {
    if ((cur.text == "+" || cur.text == "-") && unarySign)
      return !(prev.kind == FmtTok::Kind::Punct &&
               (prev.text == "(" || prev.text == "[" || prev.text == "{"));
    return true;
  }
  if (prev.kind == FmtTok::Kind::Punct && isBinaryOrAssignOp(prev.text)) {
    if ((prev.text == "+" || prev.text == "-") && unarySign)
      return false;
    return true;
  }

  if (prev.kind == FmtTok::Kind::Punct && isUnaryOp(prev.text))
    return false;
  if (cur.kind == FmtTok::Kind::Punct && isUnaryOp(cur.text))
    return prevIsWordLike ||
           (prev.kind == FmtTok::Kind::Punct && prev.text == "=");

  if (cur.kind == FmtTok::Kind::Punct && cur.text == "{") {
    if (prev.kind == FmtTok::Kind::Punct && prev.text == "{")
      return true;
    return true;
  }
  if (cur.kind == FmtTok::Kind::Punct && cur.text == "}") {
    if (prev.kind == FmtTok::Kind::Punct && prev.text == "{")
      return false;
    return true;
  }
  if (prev.kind == FmtTok::Kind::Punct && prev.text == "{")
    return true;
  if (prev.kind == FmtTok::Kind::Punct && prev.text == "}")
    return cur.kind == FmtTok::Kind::Punct && cur.text == ";" ? false : true;

  return true;
}

} // namespace

// @req CLI-1.2-001
// @req CLI-1.2-002
std::string formatNsxSource(const std::string &rawInput) {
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

  std::vector<FmtTok> toks = lexForFormat(norm);

  // Strip trailing EOF blank lines first for clean boundary normalization.
  while (!toks.empty() && toks.back().kind == FmtTok::Kind::Newline)
    toks.pop_back();
  size_t firstNonNl = 0;
  while (firstNonNl < toks.size() && toks[firstNonNl].kind == FmtTok::Kind::Newline)
    ++firstNonNl;
  if (firstNonNl > 0)
    toks.erase(toks.begin(), toks.begin() + static_cast<std::ptrdiff_t>(firstNonNl));
  if (toks.empty())
    return "";

  enum class BraceKind { NormalBlock, StructBlock, SelectionBlock, Inline };
  enum class ParenOwner { None, Header };
  struct BraceEntry {
    BraceKind kind = BraceKind::NormalBlock;
    int savedParenDepth = 0;
    int savedBracketDepth = 0;
    int savedTernaryDepth = 0;
    bool savedInExpr = false;
  };

  std::vector<BraceEntry> braceStack;
  std::vector<ParenOwner> parenStack;
  int bracketDepth = 0;
  int inlineBraceDepth = 0;
  int ternaryDepth = 0;
  bool inExpr = false;
  std::string stmtHeadWord;
  std::string prevCodeWord;

  std::string out;
  out.reserve(norm.size() + 64);

  auto indentStr = [&](int depth) {
    return std::string(static_cast<size_t>(std::max(0, depth) * 4), ' ');
  };
  auto currentBlockDepth = [&]() -> int {
    int d = 0;
    for (const auto &b : braceStack) {
      if (b.kind != BraceKind::Inline)
        ++d;
    }
    return d;
  };

  bool atLineStart = true;
  bool pendingNewline = false;
  int consecutiveBlankLines = 0;
  const FmtTok *lastCodeTok = nullptr;
  const FmtTok *prevLastCodeTok = nullptr;
  const FmtTok *lastLineTok = nullptr;

  auto flushLineBreak = [&](bool blank) {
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
  };

  auto nextCodeIndex = [&](size_t from) -> size_t {
    for (size_t k = from; k < toks.size(); ++k) {
      if (toks[k].kind != FmtTok::Kind::Newline &&
          toks[k].kind != FmtTok::Kind::LineComment &&
          toks[k].kind != FmtTok::Kind::BlockComment &&
          toks[k].kind != FmtTok::Kind::Directive)
        return k;
    }
    return toks.size();
  };

  auto findMatchingRBrace = [&](size_t lbraceIdx) -> size_t {
    int depth = 1;
    for (size_t k = lbraceIdx + 1; k < toks.size(); ++k) {
      if (toks[k].kind == FmtTok::Kind::Punct) {
        if (toks[k].text == "{")
          ++depth;
        else if (toks[k].text == "}") {
          --depth;
          if (depth == 0)
            return k;
        }
      }
    }
    return toks.size();
  };

  auto classifyLBrace = [&](size_t idx) -> BraceKind {
    if (!parenStack.empty() || bracketDepth > 0 || inlineBraceDepth > 0 || inExpr)
      return BraceKind::Inline;
    if (lastCodeTok && lastCodeTok->kind == FmtTok::Kind::Punct &&
        lastCodeTok->text == ".")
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
    if (after < toks.size() && toks[after].kind == FmtTok::Kind::Punct &&
        (toks[after].text == "=" || toks[after].text == ":=")) {
      return BraceKind::Inline;
    }
    return BraceKind::NormalBlock;
  };

  for (size_t idx = 0; idx < toks.size(); ++idx) {
    const FmtTok &tok = toks[idx];

    if (tok.kind == FmtTok::Kind::Newline) {
      if (pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      } else if (!atLineStart) {
        flushLineBreak(false);
      } else {
        // Explicit blank line present in input: preserve up to 1 blank line.
        if (!out.empty() && consecutiveBlankLines < 1) {
          out.push_back('\n');
          ++consecutiveBlankLines;
        }
      }
      continue;
    }

    if (tok.kind == FmtTok::Kind::Directive) {
      if (!atLineStart || pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      }
      out += tok.text;
      atLineStart = false;
      pendingNewline = true;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;
      continue;
    }

    if (tok.kind == FmtTok::Kind::LineComment) {
      if (atLineStart) {
        // Check if this standalone comment precedes '}' and should match '}' indent
        size_t nxt = nextCodeIndex(idx + 1);
        int ind = currentBlockDepth();
        if (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Punct &&
            toks[nxt].text == "}" && !braceStack.empty() &&
            braceStack.back().kind != BraceKind::Inline) {
          // If the first non-newline token after this comment is '}' check:
          bool directlyBeforeClose = false;
          for (size_t k = idx + 1; k < toks.size(); ++k) {
            if (toks[k].kind == FmtTok::Kind::Newline ||
                toks[k].kind == FmtTok::Kind::LineComment ||
                toks[k].kind == FmtTok::Kind::BlockComment)
              continue;
            directlyBeforeClose =
                (toks[k].kind == FmtTok::Kind::Punct && toks[k].text == "}");
            break;
          }
          if (directlyBeforeClose && ind > 0 && idx == nxt - 1)
            --ind;
        }
        out += indentStr(ind);
        out += tok.text;
      } else {
        out += " ";
        out += tok.text;
      }
      atLineStart = false;
      pendingNewline = true;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;
      continue;
    }

    if (tok.kind == FmtTok::Kind::BlockComment) {
      if (pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      }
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
      continue;
    }

    // Handle code token
    if (tok.kind == FmtTok::Kind::Punct && tok.text == "{") {
      BraceKind bk = classifyLBrace(idx);
      if (pendingNewline) {
        flushLineBreak(false);
        pendingNewline = false;
      }
      if (atLineStart)
        out += indentStr(currentBlockDepth());
      else if (lastLineTok &&
               needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok, false, false))
        out += " ";
      out += "{";
      atLineStart = false;
      lastLineTok = &tok;
      consecutiveBlankLines = 0;

      braceStack.push_back(BraceEntry{bk, static_cast<int>(parenStack.size()),
                                      bracketDepth, ternaryDepth, inExpr});
      if (bk == BraceKind::Inline) {
        ++inlineBraceDepth;
      } else {
        inExpr = false;
        stmtHeadWord.clear();
        // Check if empty block `{}` immediately closed by `}`
        size_t nxt = nextCodeIndex(idx + 1);
        if (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Punct &&
            toks[nxt].text == "}") {
          // Allow `{}` or `{ ... }` to collapse cleanly only if empty
          bool hasCommentsBetween = false;
          for (size_t k = idx + 1; k < nxt; ++k) {
            if (toks[k].kind != FmtTok::Kind::Newline) {
              hasCommentsBetween = true;
              break;
            }
          }
          if (!hasCommentsBetween)
            pendingNewline = false;
          else
            pendingNewline = true;
        } else {
          pendingNewline = true;
        }
      }
      prevLastCodeTok = lastCodeTok;
      lastCodeTok = &tok;
      continue;
    }

    if (tok.kind == FmtTok::Kind::Punct && tok.text == "}") {
      BraceEntry entry;
      if (!braceStack.empty()) {
        entry = braceStack.back();
        braceStack.pop_back();
      } else {
        entry.kind = BraceKind::NormalBlock;
      }

      if (entry.kind == BraceKind::Inline) {
        inlineBraceDepth = std::max(0, inlineBraceDepth - 1);
        if (pendingNewline) {
          flushLineBreak(false);
          pendingNewline = false;
        }
        if (atLineStart)
          out += indentStr(currentBlockDepth());
        else if (lastLineTok &&
                 needsSpaceBetween(*lastLineTok, tok, prevLastCodeTok, false,
                                   false))
          out += " ";
        out += "}";
        atLineStart = false;
        lastLineTok = &tok;
        consecutiveBlankLines = 0;
        prevLastCodeTok = lastCodeTok;
        lastCodeTok = &tok;
        continue;
      }

      // Closing a block brace: check if directly paired `{}` on same line
      bool immediateEmpty =
          (lastLineTok && lastLineTok->kind == FmtTok::Kind::Punct &&
           lastLineTok->text == "{");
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
      bool keepSemicolonTogether =
          (entry.kind == BraceKind::StructBlock && nxt < toks.size() &&
           toks[nxt].kind == FmtTok::Kind::Punct && toks[nxt].text == ";");
      bool nextIsElse =
          (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Word &&
           toks[nxt].text == "else");
      if (!keepSemicolonTogether && !nextIsElse)
        pendingNewline = true;

      prevLastCodeTok = lastCodeTok;
      lastCodeTok = &tok;
      continue;
    }

    if (pendingNewline) {
      flushLineBreak(false);
      pendingNewline = false;
    }

    // Track punctuation state for colon & unary operators
    bool isUnarySign = false;
    if (tok.kind == FmtTok::Kind::Punct &&
        (tok.text == "+" || tok.text == "-")) {
      isUnarySign = (!lastCodeTok) ||
                    (lastCodeTok->kind == FmtTok::Kind::Punct &&
                     !isValueEndToken(*lastCodeTok)) ||
                    (lastCodeTok->kind == FmtTok::Kind::Word &&
                     lastCodeTok->text == "return");
    }

    bool colonSpecial = false;
    if ((tok.kind == FmtTok::Kind::Punct && tok.text == ":") ||
        (lastLineTok && lastLineTok->kind == FmtTok::Kind::Punct &&
         lastLineTok->text == ":")) {
      if (ternaryDepth == 0 && parenStack.empty() && bracketDepth == 0 &&
          inlineBraceDepth == 0) {
        colonSpecial = true; // label `lbl:` or alt/any branch `c:`
      }
    }

    // Continuation indent inside multi-line statements (e.g. `q =\n // note\n a;`)
    int lineIndent = currentBlockDepth();
    if (atLineStart && (inExpr || !parenStack.empty() || bracketDepth > 0) &&
        !(tok.kind == FmtTok::Kind::Punct && tok.text == ";")) {
      lineIndent += 1;
    }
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

    // Update syntax state machine after emitting `tok`
    if (tok.kind == FmtTok::Kind::Word) {
      if (stmtHeadWord.empty() && parenStack.empty() && bracketDepth == 0 &&
          inlineBraceDepth == 0 && !inExpr) {
        stmtHeadWord = tok.text;
      }
      if (tok.text == "return")
        inExpr = true;
      else if (tok.text == "else") {
        inExpr = false;
        stmtHeadWord = "else";
      }
      prevCodeWord = tok.text;
    } else if (tok.kind == FmtTok::Kind::Punct) {
      if (tok.text == "(") {
        bool hdr = parenStack.empty() && !prevCodeWord.empty() &&
                   isKeywordNeedingParenSpace(prevCodeWord) &&
                   (!inExpr || stmtHeadWord == "if" || stmtHeadWord == "for" ||
                    stmtHeadWord == "while" || stmtHeadWord == "generate");
        parenStack.push_back(hdr ? ParenOwner::Header : ParenOwner::None);
      } else if (tok.text == ")") {
        ParenOwner owner = ParenOwner::None;
        if (!parenStack.empty()) {
          owner = parenStack.back();
          parenStack.pop_back();
        }
        if (owner == ParenOwner::Header && parenStack.empty()) {
          inExpr = false;
        }
      } else if (tok.text == "[") {
        ++bracketDepth;
      } else if (tok.text == "]") {
        bracketDepth = std::max(0, bracketDepth - 1);
      } else if (tok.text == "=" || tok.text == ":=") {
        inExpr = true;
      } else if (tok.text == "?") {
        ++ternaryDepth;
      } else if (tok.text == ":") {
        if (ternaryDepth > 0) {
          --ternaryDepth;
        } else if (parenStack.empty() && bracketDepth == 0 &&
                   inlineBraceDepth == 0) {
          inExpr = false;
          stmtHeadWord.clear();
          if (!braceStack.empty() &&
              braceStack.back().kind == BraceKind::SelectionBlock) {
            // Keep `cond: stmt;` on same line unless next is comment/newline/{
            size_t nxt = nextCodeIndex(idx + 1);
            if (nxt < toks.size() && toks[nxt].kind == FmtTok::Kind::Punct &&
                toks[nxt].text == "{") {
              // block branch will open on this line or indented lines
            }
          }
        }
      } else if (tok.text == ";" && parenStack.empty() && bracketDepth == 0 &&
                 inlineBraceDepth == 0) {
        inExpr = false;
        ternaryDepth = 0;
        stmtHeadWord.clear();
        prevCodeWord.clear();
        pendingNewline = true;
      }
    }

    prevLastCodeTok = lastCodeTok;
    lastCodeTok = &tok;
  }

  if (!out.empty() && out.back() != '\n')
    out.push_back('\n');
  // Strip trailing blank lines at EOF while keeping final newline
  while (out.size() >= 2 && out[out.size() - 1] == '\n' &&
         out[out.size() - 2] == '\n') {
    out.pop_back();
  }
  return out;
}

} // namespace nsx::format
