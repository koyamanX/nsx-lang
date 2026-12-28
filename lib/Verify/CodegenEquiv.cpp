// SPDX-License-Identifier: Apache-2.0
#include "nsx/Verify/CodegenEquiv.h"

#include "nsx/Frontend/CoreIR.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Verify/Verifier.h"

#include <bitwuzla/cpp/bitwuzla.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional> // IWYU pragma: keep
#include <initializer_list> // IWYU pragma: keep
#include <memory>
#include <optional>
#include <ostream> // IWYU pragma: keep
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nsx::verify {

using namespace nsx::fe;

namespace {

unsigned ceilLog2Depth(unsigned depth) {
  unsigned v = std::max(2U, depth) - 1U;
  unsigned bits = 0U;
  while (v > 0U) {
    v >>= 1U;
    ++bits;
  }
  return std::max(1U, bits);
}

unsigned decodeHexChar(char c) {
  static constexpr std::string_view kLower = "0123456789abcdef";
  char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  size_t pos = kLower.find(lc);
  return (pos != std::string_view::npos) ? static_cast<unsigned>(pos) : 0U;
}

std::string hexStrToExactBin(unsigned width, std::string_view hexStr) {
  static constexpr std::array<std::string_view, 16> kQuad = {
      "0000", "0001", "0010", "0011", "0100", "0101", "0110", "0111",
      "1000", "1001", "1010", "1011", "1100", "1101", "1110", "1111"};
  unsigned w = std::max(1U, width);
  std::string raw;
  raw.reserve(hexStr.size() * 4U);
  for (char c : hexStr) {
    if (c != '_')
      raw.append(kQuad[decodeHexChar(c)]);
  }
  if (raw.size() >= w)
    return raw.substr(raw.size() - w, w);
  return std::string(w - raw.size(), '0') + raw;
}

std::string uint64ToBinWidth(unsigned width, uint64_t val) {
  unsigned w = std::max(1U, width);
  std::string out(w, '0');
  for (unsigned i = 0; i < w && i < 64U; ++i) {
    if (((val >> i) & uint64_t{1}) != 0U)
      out[w - 1U - i] = '1';
  }
  return out;
}

std::string decimalDigitsToBinary(std::string_view rawDigits) {
  std::string dec;
  dec.reserve(rawDigits.size());
  for (char c : rawDigits) {
    if (c >= '0' && c <= '9')
      dec.push_back(c);
  }
  size_t firstNonZero = dec.find_first_not_of('0');
  if (firstNonZero == std::string::npos)
    return "0";
  dec.erase(0, firstNonZero);

  std::string revBits;
  while (!dec.empty()) {
    unsigned rem = 0U;
    std::string nextDec;
    nextDec.reserve(dec.size());
    for (char c : dec) {
      unsigned cur = (rem * 10U) + static_cast<unsigned>(c - '0');
      unsigned q = cur / 2U;
      rem = cur % 2U;
      if (!nextDec.empty() || q != 0U)
        nextDec.push_back(static_cast<char>('0' + q));
    }
    revBits.push_back(rem != 0U ? '1' : '0');
    dec = std::move(nextDec);
  }
  std::reverse(revBits.begin(), revBits.end());
  return revBits.empty() ? "0" : revBits;
}

bool binToSmallNat(std::string_view bin, unsigned &out) {
  uint64_t acc = 0;
  for (char c : bin) {
    acc <<= 1U;
    if (c == '1')
      acc |= 1U;
    if (acc > 1000000ULL)
      return false;
  }
  out = static_cast<unsigned>(acc);
  return true;
}

std::string fitBinToWidth(const std::string &bits, unsigned targetW,
                          char padChar = '0') {
  unsigned w = std::max(1U, targetW);
  if (bits.size() == w)
    return bits;
  if (bits.size() > w)
    return bits.substr(bits.size() - w, w);
  return std::string(w - bits.size(), padChar) + bits;
}

// ============================================================================
// SystemVerilog Subset Lexer & AST
// ============================================================================

struct SVLitData {
  bool hasWidth = false;
  unsigned width = 32;
  bool isSigned = false;
  bool isUnbasedFill = false;
  char fillBit = '0';
  std::string valBin = "0";
  std::string zBin = "0";
  std::string xBin = "0";
};

struct SVTok {
  enum class Kind { Eof, Ident, Num, Str, Sym };
  Kind kind = Kind::Eof;
  std::string text;
  SVLitData lit;
};

bool isSvIdentStart(char c) {
  auto uc = static_cast<unsigned char>(c);
  return std::isalpha(uc) != 0 || c == '_' || c == '$';
}

bool isSvIdentCont(char c) {
  auto uc = static_cast<unsigned char>(c);
  return std::isalnum(uc) != 0 || c == '_' || c == '$';
}

SVLitData buildDecimalBasedLit(std::optional<unsigned> widthOpt, bool isSigned,
                               std::string_view digits) {
  SVLitData out;
  out.hasWidth = widthOpt.has_value();
  out.width = widthOpt.value_or(32U);
  out.isSigned = isSigned;
  unsigned w = std::max(1U, out.width);
  bool hasZ = false;
  bool hasX = false;
  for (char c : digits) {
    if (c == 'z' || c == 'Z' || c == '?')
      hasZ = true;
    else if (c == 'x' || c == 'X')
      hasX = true;
  }
  out.valBin.assign(w, '0');
  out.zBin.assign(w, hasZ && !hasX ? '1' : '0');
  out.xBin.assign(w, hasX ? '1' : '0');
  if (!hasZ && !hasX)
    out.valBin = fitBinToWidth(decimalDigitsToBinary(digits), w, '0');
  return out;
}

void appendRadixDigitBits(char ch, unsigned bpd, std::string &vBits,
                          std::string &zBits, std::string &xBits) {
  if (ch == 'z' || ch == 'Z' || ch == '?') {
    vBits.append(bpd, '0');
    zBits.append(bpd, '1');
    xBits.append(bpd, '0');
    return;
  }
  if (ch == 'x' || ch == 'X') {
    vBits.append(bpd, '0');
    zBits.append(bpd, '0');
    xBits.append(bpd, '1');
    return;
  }
  unsigned nib = decodeHexChar(ch);
  for (unsigned bit = bpd; bit-- > 0U;) {
    vBits.push_back(((nib >> bit) & 1U) != 0U ? '1' : '0');
    zBits.push_back('0');
    xBits.push_back('0');
  }
}

bool isValidDigitForRadix(char ch, char lowerRadix) {
  if (ch == '_' || ch == 'x' || ch == 'X' || ch == 'z' || ch == 'Z' ||
      ch == '?') {
    return true;
  }
  if (lowerRadix == 'b')
    return ch == '0' || ch == '1';
  if (lowerRadix == 'o')
    return ch >= '0' && ch <= '7';
  if (lowerRadix == 'd')
    return ch >= '0' && ch <= '9';
  if (lowerRadix == 'h')
    return std::isxdigit(static_cast<unsigned char>(ch)) != 0;
  return false;
}

bool isUnbasedFillChar(char ch) {
  char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return lc == '0' || lc == '1' || lc == 'x' || lc == 'z' || lc == '?';
}

bool isSvBasedDigitChar(char ch) {
  return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' ||
         ch == '?';
}

struct BasedLitSpec {
  std::optional<unsigned> widthOpt;
  bool isSigned = false;
  char radix = 'd';
  std::string_view digits;
};

bool parseBasedLiteral(const BasedLitSpec &spec, SVLitData &out,
                       std::string &errOut) {
  char lr =
      static_cast<char>(std::tolower(static_cast<unsigned char>(spec.radix)));
  if (lr != 'b' && lr != 'o' && lr != 'd' && lr != 'h') {
    errOut = std::string("invalid SV literal radix '") + spec.radix + "'";
    return false;
  }
  std::string clean;
  for (char c : spec.digits) {
    if (!isValidDigitForRadix(c, lr)) {
      errOut = "invalid digit in SV based literal";
      return false;
    }
    if (c != '_')
      clean.push_back(c);
  }
  if (clean.empty()) {
    errOut = "empty digits in SV based literal";
    return false;
  }
  if (lr == 'd') {
    out = buildDecimalBasedLit(spec.widthOpt, spec.isSigned, clean);
    return true;
  }
  unsigned bpd = 4U;
  if (lr == 'b')
    bpd = 1U;
  else if (lr == 'o')
    bpd = 3U;
  std::string vBits;
  std::string zBits;
  std::string xBits;
  for (char c : clean)
    appendRadixDigitBits(c, bpd, vBits, zBits, xBits);

  unsigned parsedW = std::max(1U, static_cast<unsigned>(vBits.size()));
  out.hasWidth = spec.widthOpt.has_value();
  out.width = spec.widthOpt.value_or(std::max(32U, parsedW));
  unsigned targetW = std::max(1U, out.width);
  char topZ = (!zBits.empty() && zBits.front() == '1') ? '1' : '0';
  char topX = (!xBits.empty() && xBits.front() == '1') ? '1' : '0';
  out.isSigned = spec.isSigned;
  out.valBin = fitBinToWidth(vBits, targetW, '0');
  out.zBin = fitBinToWidth(zBits, targetW, topZ);
  out.xBin = fitBinToWidth(xBits, targetW, topX);
  return true;
}

struct SVLexer {
  std::string_view src;
  size_t pos = 0;
  unsigned skipDepth = 0;

  char peek(size_t off = 0) const {
    return (pos + off < src.size()) ? src[pos + off] : '\0';
  }

  void skipLineComment() {
    pos += 2U;
    while (pos < src.size() && src[pos] != '\n')
      ++pos;
  }

  bool skipBlockComment(std::string &errOut) {
    pos += 2U;
    while (pos + 1U < src.size()) {
      if (src[pos] == '*' && src[pos + 1U] == '/') {
        pos += 2U;
        return true;
      }
      ++pos;
    }
    errOut = "unterminated /* ... */ comment in SV";
    return false;
  }

  bool skipAttribute(std::string &errOut) {
    pos += 2U;
    while (pos + 1U < src.size()) {
      if (src[pos] == '*' && src[pos + 1U] == ')') {
        pos += 2U;
        return true;
      }
      ++pos;
    }
    errOut = "unterminated (* ... *) attribute in SV";
    return false;
  }

  void handleDirective() {
    ++pos;
    std::string dir;
    while (pos < src.size() && isSvIdentCont(src[pos]))
      dir.push_back(src[pos++]);
    while (pos < src.size() && src[pos] != '\n') {
      if (src[pos] == '\\' && peek(1U) == '\n')
        pos += 2U;
      else if (src[pos] == '\\' && peek(1U) == '\r' && peek(2U) == '\n')
        pos += 3U;
      else
        ++pos;
    }
    if (dir == "ifdef" || dir == "ifndef") {
      ++skipDepth;
    } else if (dir == "endif" && skipDepth > 0U) {
      --skipDepth;
    }
  }

  bool lexString(SVTok &tokOut, std::string &errOut) {
    ++pos;
    std::string s;
    while (pos < src.size() && src[pos] != '"') {
      if (src[pos] == '\\' && pos + 1U < src.size()) {
        char esc = src[pos + 1U];
        char decoded = esc;
        if (esc == 'n')
          decoded = '\n';
        else if (esc == 't')
          decoded = '\t';
        s.push_back(decoded);
        pos += 2U;
      } else {
        s.push_back(src[pos++]);
      }
    }
    if (pos >= src.size() || src[pos] != '"') {
      errOut = "unterminated string literal in SV";
      return false;
    }
    ++pos;
    tokOut.kind = SVTok::Kind::Str;
    tokOut.text = std::move(s);
    return true;
  }

  SVTok lexEscapedIdent() {
    ++pos;
    std::string id;
    while (pos < src.size() &&
           std::isspace(static_cast<unsigned char>(src[pos])) == 0) {
      id.push_back(src[pos++]);
    }
    SVTok tok;
    tok.kind = SVTok::Kind::Ident;
    tok.text = std::move(id);
    return tok;
  }

  bool lexApostropheLit(std::optional<unsigned> widthOpt, SVTok &tokOut,
                        std::string &errOut) {
    ++pos; // consume '\''
    char ch = peek();
    if (!widthOpt.has_value() && isUnbasedFillChar(ch)) {
      ++pos;
      tokOut.kind = SVTok::Kind::Num;
      tokOut.lit.isUnbasedFill = true;
      char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      tokOut.lit.fillBit = (lc == '?') ? 'z' : lc;
      tokOut.lit.width = 1U;
      return true;
    }
    bool isSigned = (ch == 's' || ch == 'S');
    if (isSigned)
      ++pos;
    if (pos >= src.size()) {
      errOut = "unexpected end of file in SV based literal";
      return false;
    }
    char radix = src[pos++];
    while (pos < src.size() && (src[pos] == ' ' || src[pos] == '\t'))
      ++pos;
    std::string digits;
    while (pos < src.size() && isSvBasedDigitChar(src[pos]))
      digits.push_back(src[pos++]);
    tokOut.kind = SVTok::Kind::Num;
    return parseBasedLiteral({widthOpt, isSigned, radix, digits}, tokOut.lit,
                             errOut);
  }

  bool lexNumber(SVTok &tokOut, std::string &errOut) {
    std::string dec;
    while (pos < src.size() &&
           (std::isdigit(static_cast<unsigned char>(src[pos])) != 0 ||
            src[pos] == '_')) {
      if (src[pos] != '_')
        dec.push_back(src[pos]);
      ++pos;
    }
    size_t look = pos;
    while (look < src.size() && (src[look] == ' ' || src[look] == '\t'))
      ++look;
    if (look < src.size() && src[look] == '\'') {
      unsigned wVal = 0;
      if (!binToSmallNat(decimalDigitsToBinary(dec), wVal) || wVal == 0U) {
        errOut = "invalid bit-width prefix '" + dec + "' in SV literal";
        return false;
      }
      pos = look;
      return lexApostropheLit(wVal, tokOut, errOut);
    }
    tokOut.kind = SVTok::Kind::Num;
    tokOut.lit.hasWidth = false;
    tokOut.lit.width = 32U;
    tokOut.lit.isSigned = true;
    std::string bin = decimalDigitsToBinary(dec);
    tokOut.lit.width = std::max(32U, static_cast<unsigned>(bin.size()));
    tokOut.lit.valBin = fitBinToWidth(bin, tokOut.lit.width, '0');
    tokOut.lit.zBin.assign(tokOut.lit.width, '0');
    tokOut.lit.xBin.assign(tokOut.lit.width, '0');
    return true;
  }

  SVTok lexSymbol() {
    std::string_view rem = src.substr(pos);
    for (std::string_view tri : {"===", "!==", "<<<", ">>>"}) {
      if (rem.size() >= 3U && rem.substr(0, 3U) == tri) {
        pos += 3U;
        return {SVTok::Kind::Sym, std::string(tri), {}};
      }
    }
    for (std::string_view duo : {"==", "!=", "<=", ">=", "<<", ">>", "&&",
                                 "||", "~&", "~|", "~^", "^~", "+:", "-:"}) {
      if (rem.size() >= 2U && rem.substr(0, 2U) == duo) {
        pos += 2U;
        return {SVTok::Kind::Sym, std::string(duo), {}};
      }
    }
    char ch = src[pos++];
    return {SVTok::Kind::Sym, std::string(1U, ch), {}};
  }
  bool skipTrivia(bool &skipped, std::string &errOut) {
    skipped = true;
    char c = peek();
    if (std::isspace(static_cast<unsigned char>(c)) != 0) {
      ++pos;
      return true;
    }
    if (c == '/' && peek(1U) == '/') {
      skipLineComment();
      return true;
    }
    if (c == '/' && peek(1U) == '*')
      return skipBlockComment(errOut);
    if (c == '`') {
      handleDirective();
      return true;
    }
    if (skipDepth > 0U) {
      ++pos;
      return true;
    }
    if (c == '(' && peek(1U) == '*' && peek(2U) != ')')
      return skipAttribute(errOut);
    skipped = false;
    return true;
  }

  bool lexNextToken(SVTok &tokOut, std::string &errOut) {
    char c = peek();
    if (c == '"')
      return lexString(tokOut, errOut);
    if (c == '\\') {
      tokOut = lexEscapedIdent();
      return true;
    }
    if (isSvIdentStart(c)) {
      std::string id;
      while (pos < src.size() && isSvIdentCont(src[pos]))
        id.push_back(src[pos++]);
      tokOut = {SVTok::Kind::Ident, std::move(id), {}};
      return true;
    }
    if (std::isdigit(static_cast<unsigned char>(c)) != 0)
      return lexNumber(tokOut, errOut);
    if (c == '\'')
      return lexApostropheLit(std::nullopt, tokOut, errOut);
    tokOut = lexSymbol();
    return true;
  }
};

bool tokenizeSV(std::string_view src, std::vector<SVTok> &out,
                std::string &errOut) {
  SVLexer lex{src, 0U, 0U};
  while (lex.pos < lex.src.size()) {
    bool skipped = false;
    if (!lex.skipTrivia(skipped, errOut))
      return false;
    if (skipped)
      continue;
    SVTok tok;
    if (!lex.lexNextToken(tok, errOut))
      return false;
    out.push_back(std::move(tok));
  }
  out.push_back({SVTok::Kind::Eof, "", {}});
  return true;
}

// ============================================================================
// SystemVerilog Subset Parser
// ============================================================================

struct SVExpr {
  enum class Kind {
    Lit,
    Ident,
    CastSigned,
    CastUnsigned,
    BitSel,
    DynBitSel,
    Slice,
    IdxPartPlus,
    IdxPartMinus,
    Concat,
    Rep,
    Unary,
    Bin,
    Ternary,
  };
  Kind kind = Kind::Lit;
  SVLitData lit;
  std::string name;
  std::string op;
  unsigned hi = 0;
  unsigned lo = 0;
  unsigned count = 0;
  std::vector<std::shared_ptr<SVExpr>> args;
};

using SVExprPtr = std::shared_ptr<SVExpr>;

struct SVStmt {
  enum class Kind {
    Noop,
    Block,
    IfElse,
    Nonblock,
    Blocking,
    MemNonblock,
    MemBlocking,
  };
  Kind kind = Kind::Noop;
  std::string target;
  SVExprPtr cond;
  SVExprPtr addr;
  SVExprPtr rhs;
  std::vector<std::shared_ptr<SVStmt>> stmts;
  std::shared_ptr<SVStmt> thenStmt;
  std::shared_ptr<SVStmt> elseStmt;
};

using SVStmtPtr = std::shared_ptr<SVStmt>;

enum class SVEdgeKind { Posedge, Negedge };

struct SVSensItem {
  SVEdgeKind edge = SVEdgeKind::Posedge;
  SVExprPtr sig;
};

struct SVAlwaysBlock {
  bool isComb = false;
  std::vector<SVSensItem> sens;
  SVStmtPtr body;
};

struct SVPortDecl {
  std::string name;
  CorePort::Dir dir = CorePort::Dir::Input;
  unsigned width = 1;
  bool isSigned = false;
};

struct SVNetDecl {
  std::string name;
  unsigned width = 1;
  bool isSigned = false;
  SVExprPtr initExpr;
};

struct SVMemDecl {
  std::string name;
  unsigned depth = 1;
  unsigned width = 1;
  bool isSigned = false;
};

struct SVAssignDecl {
  std::string target;
  SVExprPtr expr;
};

struct SVModuleAst {
  std::string name;
  std::vector<SVPortDecl> ports;
  std::vector<SVNetDecl> wires;
  std::vector<SVNetDecl> regs;
  std::vector<SVNetDecl> localParams;
  std::vector<SVMemDecl> mems;
  std::vector<SVAssignDecl> assigns;
  std::vector<SVAlwaysBlock> alwaysBlocks;
  std::vector<SVStmtPtr> initialBlocks;
  bool hasSubmoduleInstances = false;
};

bool isSvComparisonOp(std::string_view op) {
  static constexpr std::array<std::string_view, 8> kOps = {
      "==", "!=", "===", "!==", "<", "<=", ">", ">="};
  return std::any_of(kOps.begin(), kOps.end(),
                     [&](std::string_view k) { return op == k; });
}

bool isSvShiftOp(std::string_view op) {
  return op == "<<" || op == ">>" || op == "<<<" || op == ">>>";
}

bool isSvLogicalOp(std::string_view op) {
  return op == "&&" || op == "||";
}

bool isSvContextArithBitOp(std::string_view op) {
  static constexpr std::array<std::string_view, 8> kOps = {
      "+", "-", "*", "&", "|", "^", "~^", "^~"};
  return std::any_of(kOps.begin(), kOps.end(),
                     [&](std::string_view k) { return op == k; });
}

bool isSvUnaryOpToken(std::string_view op) {
  static constexpr std::array<std::string_view, 11> kOps = {
      "!", "~", "+", "-", "&", "|", "^", "~&", "~|", "~^", "^~"};
  return std::any_of(kOps.begin(), kOps.end(),
                     [&](std::string_view k) { return op == k; });
}

bool isSvSignPreservingUnary(std::string_view op) {
  return op == "+" || op == "-" || op == "~";
}

SVExprPtr makeSvUnary(std::string op, SVExprPtr arg) {
  auto n = std::make_shared<SVExpr>();
  n->kind = SVExpr::Kind::Unary;
  n->op = std::move(op);
  n->args.push_back(std::move(arg));
  return n;
}

SVExprPtr makeSvBin(std::string op, SVExprPtr lhs, SVExprPtr rhs) {
  auto n = std::make_shared<SVExpr>();
  n->kind = SVExpr::Kind::Bin;
  n->op = std::move(op);
  n->args.push_back(std::move(lhs));
  n->args.push_back(std::move(rhs));
  return n;
}

struct SVParser {
  const std::vector<SVTok> &toks;
  size_t pos = 0;
  std::string err;

  const SVTok &peek(size_t off = 0) const {
    return (pos + off < toks.size()) ? toks[pos + off] : toks.back();
  }

  const SVTok &advance() {
    const SVTok &t = peek();
    if (pos + 1U < toks.size())
      ++pos;
    return t;
  }

  bool isSym(std::string_view s, size_t off = 0) const {
    const SVTok &t = peek(off);
    return t.kind == SVTok::Kind::Sym && t.text == s;
  }

  bool isIdent(std::string_view s, size_t off = 0) const {
    const SVTok &t = peek(off);
    return t.kind == SVTok::Kind::Ident && t.text == s;
  }

  bool expectSym(std::string_view s) {
    if (!isSym(s)) {
      err = "expected '" + std::string(s) + "', got '" + peek().text + "'";
      return false;
    }
    advance();
    return true;
  }

  bool expectIdent(std::string &out) {
    if (peek().kind != SVTok::Kind::Ident) {
      err = "expected SV identifier, got '" + peek().text + "'";
      return false;
    }
    out = advance().text;
    return true;
  }

  bool parseConstNat(unsigned &out) {
    bool neg = false;
    if (isSym("+")) {
      advance();
    } else if (isSym("-")) {
      neg = true;
      advance();
    }
    if (peek().kind != SVTok::Kind::Num) {
      err = "expected integer constant in SV range/index";
      return false;
    }
    const SVTok &nt = advance();
    unsigned val = 0;
    if (!binToSmallNat(nt.lit.valBin, val) || (neg && val != 0U)) {
      err = "unsupported negative or oversized SV range bound";
      return false;
    }
    out = val;
    return true;
  }

  bool parseOptionalSignAndRange(bool &isSignedOut, unsigned &widthOut) {
    isSignedOut = false;
    widthOut = 1U;
    if (isIdent("signed")) {
      isSignedOut = true;
      advance();
    } else if (isIdent("unsigned")) {
      advance();
    }
    if (!isSym("["))
      return true;
    advance();
    unsigned hi = 0;
    unsigned lo = 0;
    if (!parseConstNat(hi) || !expectSym(":") || !parseConstNat(lo) ||
        !expectSym("]")) {
      return false;
    }
    widthOut = (hi >= lo) ? (hi - lo + 1U) : (lo - hi + 1U);
    return true;
  }

  bool parseUnpackedDepth(unsigned &depthOut) {
    if (!expectSym("["))
      return false;
    unsigned first = 0;
    if (!parseConstNat(first))
      return false;
    if (isSym("]")) {
      advance();
      depthOut = std::max(1U, first);
      return true;
    }
    unsigned second = 0;
    if (!expectSym(":") || !parseConstNat(second) || !expectSym("]"))
      return false;
    depthOut = (first >= second) ? (first - second + 1U)
                                 : (second - first + 1U);
    return true;
  }

  SVExprPtr parseConcatTail() {
    std::vector<SVExprPtr> elems;
    SVExprPtr first = parseExpr();
    if (!first)
      return nullptr;
    elems.push_back(std::move(first));
    while (isSym(",")) {
      advance();
      SVExprPtr next = parseExpr();
      if (!next)
        return nullptr;
      elems.push_back(std::move(next));
    }
    if (!expectSym("}"))
      return nullptr;
    auto node = std::make_shared<SVExpr>();
    node->kind = SVExpr::Kind::Concat;
    node->args = std::move(elems);
    return node;
  }

  SVExprPtr parseBraceExpr() {
    advance(); // consume '{'
    if (peek().kind == SVTok::Kind::Num && isSym("{", 1U)) {
      unsigned repCnt = 0;
      if (!binToSmallNat(advance().lit.valBin, repCnt) || !expectSym("{"))
        return nullptr;
      SVExprPtr body = parseConcatTail();
      if (!body || !expectSym("}"))
        return nullptr;
      auto rep = std::make_shared<SVExpr>();
      rep->kind = SVExpr::Kind::Rep;
      rep->count = repCnt;
      rep->args.push_back(
          (body->kind == SVExpr::Kind::Concat && body->args.size() == 1U)
              ? body->args[0]
              : body);
      return rep;
    }
    return parseConcatTail();
  }

  SVExprPtr parsePrimary() {
    if (peek().kind == SVTok::Kind::Ident) {
      std::string nm = advance().text;
      if (nm == "$signed" || nm == "$unsigned") {
        if (!expectSym("("))
          return nullptr;
        SVExprPtr inner = parseExpr();
        if (!inner || !expectSym(")"))
          return nullptr;
        auto castNode = std::make_shared<SVExpr>();
        castNode->kind = (nm == "$signed") ? SVExpr::Kind::CastSigned
                                           : SVExpr::Kind::CastUnsigned;
        castNode->args.push_back(std::move(inner));
        return castNode;
      }
      auto idNode = std::make_shared<SVExpr>();
      idNode->kind = SVExpr::Kind::Ident;
      idNode->name = std::move(nm);
      return idNode;
    }
    if (peek().kind == SVTok::Kind::Num) {
      auto litNode = std::make_shared<SVExpr>();
      litNode->kind = SVExpr::Kind::Lit;
      litNode->lit = advance().lit;
      return litNode;
    }
    if (isSym("(")) {
      advance();
      SVExprPtr e = parseExpr();
      return (e && expectSym(")")) ? e : nullptr;
    }
    if (isSym("{"))
      return parseBraceExpr();
    err = "unexpected token '" + peek().text + "' in SV expression";
    return nullptr;
  }

  SVExprPtr parseConstBracketSelect(SVExprPtr base) {
    if (isSym(":", 1U)) {
      unsigned hi = 0;
      unsigned lo = 0;
      if (!parseConstNat(hi) || !expectSym(":") || !parseConstNat(lo) ||
          !expectSym("]")) {
        return nullptr;
      }
      auto sl = std::make_shared<SVExpr>();
      sl->kind = SVExpr::Kind::Slice;
      sl->hi = hi;
      sl->lo = lo;
      sl->args.push_back(std::move(base));
      return sl;
    }
    unsigned idx = 0;
    if (!parseConstNat(idx) || !expectSym("]"))
      return nullptr;
    auto bs = std::make_shared<SVExpr>();
    bs->kind = SVExpr::Kind::BitSel;
    bs->lo = idx;
    bs->args.push_back(std::move(base));
    return bs;
  }

  SVExprPtr parseBracketSelect(SVExprPtr base) {
    advance(); // consume '['
    if (peek().kind == SVTok::Kind::Num &&
        (isSym(":", 1U) || isSym("]", 1U))) {
      return parseConstBracketSelect(std::move(base));
    }
    SVExprPtr idxExpr = parseExpr();
    if (!idxExpr)
      return nullptr;
    if (isSym("+:") || isSym("-:")) {
      bool isPlus = isSym("+:");
      advance();
      unsigned width = 0;
      if (!parseConstNat(width) || width == 0U || !expectSym("]"))
        return nullptr;
      auto ips = std::make_shared<SVExpr>();
      ips->kind =
          isPlus ? SVExpr::Kind::IdxPartPlus : SVExpr::Kind::IdxPartMinus;
      ips->count = width;
      ips->args = {std::move(base), std::move(idxExpr)};
      return ips;
    }
    if (!expectSym("]"))
      return nullptr;
    auto dbs = std::make_shared<SVExpr>();
    dbs->kind = SVExpr::Kind::DynBitSel;
    dbs->args = {std::move(base), std::move(idxExpr)};
    return dbs;
  }

  SVExprPtr parsePostfix() {
    SVExprPtr cur = parsePrimary();
    while (cur && isSym("["))
      cur = parseBracketSelect(std::move(cur));
    return cur;
  }

  SVExprPtr parseUnary() {
    if (peek().kind == SVTok::Kind::Sym && isSvUnaryOpToken(peek().text)) {
      std::string saved = advance().text;
      SVExprPtr sub = parseUnary();
      return sub ? makeSvUnary(std::move(saved), std::move(sub)) : nullptr;
    }
    return parsePostfix();
  }

  static int binOpPrecedence(const SVTok &t) {
    if (t.kind != SVTok::Kind::Sym)
      return -1;
    static constexpr std::array<std::pair<std::string_view, int>, 22>
        kPrecTable = {{
            {"*", 10},  {"+", 9},   {"-", 9},   {"<<", 8},  {">>", 8},
            {"<<<", 8}, {">>>", 8}, {"<", 7},   {"<=", 7},  {">", 7},
            {">=", 7},  {"==", 6},  {"!=", 6},  {"===", 6}, {"!==", 6},
            {"&", 5},   {"^", 4},   {"~^", 4},  {"^~", 4},  {"|", 3},
            {"&&", 2},  {"||", 1},
        }};
    for (const auto &[sym, prec] : kPrecTable) {
      if (t.text == sym)
        return prec;
    }
    return -1;
  }

  SVExprPtr parseBinaryPrec(int minPrec) {
    SVExprPtr lhs = parseUnary();
    if (!lhs)
      return nullptr;
    while (true) {
      int prec = binOpPrecedence(peek());
      if (prec < minPrec)
        break;
      std::string op = advance().text;
      SVExprPtr rhs = parseBinaryPrec(prec + 1);
      if (!rhs)
        return nullptr;
      lhs = makeSvBin(std::move(op), std::move(lhs), std::move(rhs));
    }
    return lhs;
  }

  SVExprPtr parseExpr() {
    SVExprPtr cond = parseBinaryPrec(1);
    if (!cond || !isSym("?"))
      return cond;
    advance();
    SVExprPtr tExpr = parseExpr();
    if (!tExpr || !expectSym(":"))
      return nullptr;
    SVExprPtr fExpr = parseExpr();
    if (!fExpr)
      return nullptr;
    auto tern = std::make_shared<SVExpr>();
    tern->kind = SVExpr::Kind::Ternary;
    tern->args = {std::move(cond), std::move(tExpr), std::move(fExpr)};
    return tern;
  }

  SVStmtPtr skipSystemTaskCall() {
    if (isSym("(")) {
      advance();
      unsigned depth = 1U;
      while (depth > 0U && peek().kind != SVTok::Kind::Eof) {
        if (isSym("("))
          ++depth;
        else if (isSym(")"))
          --depth;
        advance();
      }
    }
    if (!expectSym(";"))
      return nullptr;
    return std::make_shared<SVStmt>();
  }

  SVExprPtr buildCaseMatchCond(const std::string &caseKw, const SVExprPtr &sel,
                               const SVExprPtr &pat) {
    if ((caseKw == "casez" || caseKw == "casex") &&
        pat->kind == SVExpr::Kind::Lit) {
      unsigned w = std::max(1U, pat->lit.width);
      std::string maskBits(w, '1');
      for (unsigned i = 0; i < w && i < pat->lit.zBin.size(); ++i) {
        if (pat->lit.zBin[i] == '1' ||
            (caseKw == "casex" && pat->lit.xBin[i] == '1')) {
          maskBits[i] = '0';
        }
      }
      auto maskExpr = std::make_shared<SVExpr>();
      maskExpr->kind = SVExpr::Kind::Lit;
      maskExpr->lit.hasWidth = true;
      maskExpr->lit.width = w;
      maskExpr->lit.valBin = maskBits;
      maskExpr->lit.zBin.assign(w, '0');
      maskExpr->lit.xBin.assign(w, '0');

      auto zeroExpr = std::make_shared<SVExpr>(*maskExpr);
      zeroExpr->lit.valBin.assign(w, '0');

      auto patClean = std::make_shared<SVExpr>(*maskExpr);
      patClean->lit.valBin = pat->lit.valBin;

      SVExprPtr xored = makeSvBin("^", sel, patClean);
      SVExprPtr masked = makeSvBin("&", xored, maskExpr);
      return makeSvBin("==", masked, zeroExpr);
    }
    return makeSvBin("==", sel, pat);
  }

  bool parseSingleCaseArm(SVModuleAst &mod, const std::string &caseKw,
                          const SVExprPtr &sel, SVExprPtr &armCondOut,
                          SVStmtPtr &bodyOut) {
    while (true) {
      SVExprPtr pat = parseExpr();
      if (!pat)
        return false;
      SVExprPtr eq = buildCaseMatchCond(caseKw, sel, pat);
      armCondOut = armCondOut ? makeSvBin("||", armCondOut, eq) : eq;
      if (!isSym(","))
        break;
      advance();
    }
    if (!expectSym(":"))
      return false;
    bodyOut = parseStmt(mod);
    return bodyOut != nullptr;
  }

  SVStmtPtr parseCaseStmt(SVModuleAst &mod) {
    std::string caseKw = advance().text;
    if (!expectSym("("))
      return nullptr;
    SVExprPtr sel = parseExpr();
    if (!sel || !expectSym(")"))
      return nullptr;

    std::vector<std::pair<SVExprPtr, SVStmtPtr>> arms;
    SVStmtPtr defaultBody;
    while (!isIdent("endcase") && peek().kind != SVTok::Kind::Eof) {
      if (isIdent("default")) {
        advance();
        if (isSym(":"))
          advance();
        defaultBody = parseStmt(mod);
        if (!defaultBody)
          return nullptr;
        continue;
      }
      SVExprPtr armCond;
      SVStmtPtr body;
      if (!parseSingleCaseArm(mod, caseKw, sel, armCond, body))
        return nullptr;
      arms.emplace_back(std::move(armCond), std::move(body));
    }
    if (!isIdent("endcase")) {
      err = "unterminated SV case statement";
      return nullptr;
    }
    advance();

    SVStmtPtr acc = defaultBody ? defaultBody : std::make_shared<SVStmt>();
    for (size_t i = arms.size(); i-- > 0U;) {
      auto ifNode = std::make_shared<SVStmt>();
      ifNode->kind = SVStmt::Kind::IfElse;
      ifNode->cond = std::move(arms[i].first);
      ifNode->thenStmt = std::move(arms[i].second);
      ifNode->elseStmt = std::move(acc);
      acc = std::move(ifNode);
    }
    return acc;
  }

  bool isLocalBlockDeclStart() const {
    return isIdent("automatic") || isIdent("var") || isIdent("logic") ||
           isIdent("reg") || isIdent("integer");
  }

  bool parseLocalBlockDecl(SVModuleAst &mod,
                           std::vector<SVStmtPtr> &outStmts) {
    if (isIdent("automatic"))
      advance();
    if (isIdent("var"))
      advance();
    bool isInt = isIdent("integer");
    if (isIdent("logic") || isIdent("reg") || isIdent("integer"))
      advance();
    bool isSigned = isInt;
    unsigned w = isInt ? 32U : 1U;
    if (!isInt && !parseOptionalSignAndRange(isSigned, w))
      return false;

    while (true) {
      std::string vname;
      if (!expectIdent(vname))
        return false;
      mod.regs.push_back({vname, w, isSigned, nullptr});
      if (isSym("=")) {
        advance();
        SVExprPtr rhs = parseExpr();
        if (!rhs)
          return false;
        auto assignSt = std::make_shared<SVStmt>();
        assignSt->kind = SVStmt::Kind::Blocking;
        assignSt->target = vname;
        assignSt->rhs = std::move(rhs);
        outStmts.push_back(std::move(assignSt));
      }
      if (!isSym(","))
        break;
      advance();
    }
    return expectSym(";");
  }

  SVStmtPtr parseBeginBlock(SVModuleAst &mod) {
    advance(); // consume 'begin'
    if (isSym(":")) {
      advance();
      std::string lbl;
      if (!expectIdent(lbl))
        return nullptr;
    }
    auto blk = std::make_shared<SVStmt>();
    blk->kind = SVStmt::Kind::Block;
    while (!isIdent("end") && peek().kind != SVTok::Kind::Eof) {
      if (isLocalBlockDeclStart()) {
        if (!parseLocalBlockDecl(mod, blk->stmts))
          return nullptr;
        continue;
      }
      SVStmtPtr sub = parseStmt(mod);
      if (!sub)
        return nullptr;
      blk->stmts.push_back(std::move(sub));
    }
    if (!isIdent("end")) {
      err = "expected 'end' to close SV 'begin' block";
      return nullptr;
    }
    advance();
    if (isSym(":")) {
      advance();
      std::string endLbl;
      if (!expectIdent(endLbl))
        return nullptr;
    }
    return blk;
  }

  SVStmtPtr parseTargetAssignStmt() {
    std::string target = advance().text;
    if (!target.empty() && target[0] == '$')
      return skipSystemTaskCall();

    SVExprPtr addrExpr;
    if (isSym("[")) {
      advance();
      addrExpr = parseExpr();
      if (!addrExpr || !expectSym("]"))
        return nullptr;
    }
    if (!isSym("<=") && !isSym("=")) {
      err = "expected '<=' or '=' in SV procedural statement for '" + target +
            "'";
      return nullptr;
    }
    bool isNonblock = isSym("<=");
    advance();
    SVExprPtr rhs = parseExpr();
    if (!rhs || !expectSym(";"))
      return nullptr;

    auto st = std::make_shared<SVStmt>();
    if (addrExpr) {
      st->kind =
          isNonblock ? SVStmt::Kind::MemNonblock : SVStmt::Kind::MemBlocking;
      st->addr = std::move(addrExpr);
    } else {
      st->kind = isNonblock ? SVStmt::Kind::Nonblock : SVStmt::Kind::Blocking;
    }
    st->target = std::move(target);
    st->rhs = std::move(rhs);
    return st;
  }

  SVStmtPtr parseIfStmt(SVModuleAst &mod) {
    advance(); // consume 'if'
    if (!expectSym("("))
      return nullptr;
    SVExprPtr cond = parseExpr();
    if (!cond || !expectSym(")"))
      return nullptr;
    SVStmtPtr tStmt = parseStmt(mod);
    if (!tStmt)
      return nullptr;
    SVStmtPtr fStmt;
    if (isIdent("else")) {
      advance();
      fStmt = parseStmt(mod);
      if (!fStmt)
        return nullptr;
    }
    auto node = std::make_shared<SVStmt>();
    node->kind = SVStmt::Kind::IfElse;
    node->cond = std::move(cond);
    node->thenStmt = std::move(tStmt);
    node->elseStmt = std::move(fStmt);
    return node;
  }

  SVStmtPtr parseStmt(SVModuleAst &mod) {
    if (isSym(";")) {
      advance();
      return std::make_shared<SVStmt>();
    }
    if (isIdent("unique") || isIdent("unique0") || isIdent("priority"))
      advance();
    if (isIdent("begin"))
      return parseBeginBlock(mod);
    if (isIdent("if"))
      return parseIfStmt(mod);
    if (isIdent("case") || isIdent("casez") || isIdent("casex"))
      return parseCaseStmt(mod);
    if (peek().kind == SVTok::Kind::Ident)
      return parseTargetAssignStmt();
    err = "unexpected token '" + peek().text + "' in SV statement";
    return nullptr;
  }

  bool parseSensList(SVAlwaysBlock &ab) {
    if (!expectSym("@"))
      return false;
    if (isSym("*")) {
      advance();
      ab.isComb = true;
      return true;
    }
    if (!expectSym("("))
      return false;
    if (isSym("*")) {
      advance();
      ab.isComb = true;
      return expectSym(")");
    }
    while (true) {
      if (isIdent("posedge") || isIdent("negedge")) {
        SVEdgeKind ek =
            isIdent("negedge") ? SVEdgeKind::Negedge : SVEdgeKind::Posedge;
        advance();
        SVExprPtr sig = parseExpr();
        if (!sig)
          return false;
        ab.sens.push_back({ek, std::move(sig)});
      } else {
        if (!parseExpr())
          return false;
      }
      if (!isIdent("or") && !isSym(","))
        break;
      advance();
    }
    ab.isComb = ab.sens.empty();
    return expectSym(")");
  }

  bool skipParenBalanced() {
    if (!expectSym("("))
      return false;
    unsigned depth = 1U;
    while (depth > 0U && peek().kind != SVTok::Kind::Eof) {
      if (isSym("("))
        ++depth;
      else if (isSym(")"))
        --depth;
      advance();
    }
    return depth == 0U;
  }

  struct PortParseState {
    CorePort::Dir dir = CorePort::Dir::Input;
    unsigned width = 1U;
    bool isSigned = false;
    bool isReg = false;
  };

  bool parsePortDirectionHeader(PortParseState &st) {
    std::string dirKw = advance().text;
    st.dir = CorePort::Dir::Input;
    if (dirKw == "output")
      st.dir = CorePort::Dir::Output;
    else if (dirKw == "inout")
      st.dir = CorePort::Dir::Inout;
    st.isReg = false;
    if (isIdent("var"))
      advance();
    if (isIdent("wire") || isIdent("logic") || isIdent("reg")) {
      st.isReg = isIdent("reg");
      advance();
    }
    return parseOptionalSignAndRange(st.isSigned, st.width);
  }

  bool parseModulePorts(SVModuleAst &mod) {
    if (isSym("#")) {
      advance();
      if (!skipParenBalanced())
        return false;
    }
    if (!isSym("("))
      return true;
    advance();

    PortParseState st;
    while (!isSym(")") && peek().kind != SVTok::Kind::Eof) {
      if (isIdent("input") || isIdent("output") || isIdent("inout")) {
        if (!parsePortDirectionHeader(st))
          return false;
      } else if (isSym("[")) {
        bool tmpSign = false;
        if (!parseOptionalSignAndRange(tmpSign, st.width))
          return false;
      }
      std::string pname;
      if (!expectIdent(pname))
        return false;
      mod.ports.push_back({pname, st.dir, st.width, st.isSigned});
      if (st.isReg)
        mod.regs.push_back({pname, st.width, st.isSigned, nullptr});
      if (isSym(","))
        advance();
    }
    return expectSym(")");
  }

  bool parseWireOrParamDecls(std::vector<SVNetDecl> &dest) {
    advance(); // consume wire / tri / localparam / parameter
    if (isIdent("logic") || isIdent("integer"))
      advance();
    bool isSigned = false;
    unsigned w = 1U;
    bool hadExplicitRange = isSym("[") || isIdent("signed", 0U);
    if (!parseOptionalSignAndRange(isSigned, w))
      return false;
    while (true) {
      std::string nm;
      if (!expectIdent(nm))
        return false;
      SVExprPtr initE;
      if (isSym("=")) {
        advance();
        initE = parseExpr();
        if (!initE)
          return false;
      }
      unsigned effW = w;
      if (!hadExplicitRange && initE && initE->kind == SVExpr::Kind::Lit)
        effW = initE->lit.width;
      dest.push_back({std::move(nm), effW, isSigned, std::move(initE)});
      if (!isSym(","))
        break;
      advance();
    }
    return expectSym(";");
  }

  bool parseRegOrLogicDecls(SVModuleAst &mod) {
    if (isIdent("automatic"))
      advance();
    if (isIdent("var"))
      advance();
    if (isIdent("reg") || isIdent("logic"))
      advance();
    bool isSigned = false;
    unsigned w = 1U;
    if (!parseOptionalSignAndRange(isSigned, w))
      return false;
    while (true) {
      std::string nm;
      if (!expectIdent(nm))
        return false;
      if (isSym("[")) {
        unsigned depth = 1U;
        if (!parseUnpackedDepth(depth))
          return false;
        mod.mems.push_back({std::move(nm), depth, w, isSigned});
      } else {
        SVExprPtr initE;
        if (isSym("=")) {
          advance();
          initE = parseExpr();
          if (!initE)
            return false;
        }
        mod.regs.push_back({std::move(nm), w, isSigned, std::move(initE)});
      }
      if (!isSym(","))
        break;
      advance();
    }
    return expectSym(";");
  }

  bool parseContinuousAssign(SVModuleAst &mod) {
    advance(); // consume 'assign'
    std::string target;
    if (!expectIdent(target) || !expectSym("="))
      return false;
    SVExprPtr expr = parseExpr();
    if (!expr || !expectSym(";"))
      return false;
    mod.assigns.push_back({std::move(target), std::move(expr)});
    return true;
  }

  bool parseAlwaysItem(SVModuleAst &mod, bool isCombOnly) {
    advance();
    SVAlwaysBlock ab;
    ab.isComb = isCombOnly;
    if (!isCombOnly && !parseSensList(ab))
      return false;
    ab.body = parseStmt(mod);
    if (!ab.body)
      return false;
    mod.alwaysBlocks.push_back(std::move(ab));
    return true;
  }

  bool parseSubmoduleInst(SVModuleAst &mod) {
    advance(); // module type name
    if (isSym("#")) {
      advance();
      if (!skipParenBalanced())
        return false;
    }
    std::string instName;
    if (!expectIdent(instName) || !skipParenBalanced() || !expectSym(";"))
      return false;
    mod.hasSubmoduleInstances = true;
    return true;
  }

  bool parseModuleBodyItem(SVModuleAst &mod) {
    if (isSym(";")) {
      advance();
      return true;
    }
    if (isIdent("wire") || isIdent("tri"))
      return parseWireOrParamDecls(mod.wires);
    if (isIdent("localparam") || isIdent("parameter"))
      return parseWireOrParamDecls(mod.localParams);
    if (isIdent("var") || isIdent("reg") || isIdent("logic") ||
        isIdent("automatic")) {
      return parseRegOrLogicDecls(mod);
    }
    if (isIdent("assign"))
      return parseContinuousAssign(mod);
    if (isIdent("always") || isIdent("always_ff"))
      return parseAlwaysItem(mod, false);
    if (isIdent("always_comb"))
      return parseAlwaysItem(mod, true);
    if (isIdent("initial")) {
      advance();
      SVStmtPtr ist = parseStmt(mod);
      if (!ist)
        return false;
      mod.initialBlocks.push_back(std::move(ist));
      return true;
    }
    if (peek().kind == SVTok::Kind::Ident)
      return parseSubmoduleInst(mod);
    err = "unexpected token '" + peek().text + "' in SV module body";
    return false;
  }

  bool parseAllModules(std::vector<SVModuleAst> &modsOut) {
    while (peek().kind != SVTok::Kind::Eof) {
      std::string kw;
      if (!expectIdent(kw) || kw != "module") {
        if (err.empty())
          err = "expected 'module', got '" + kw + "'";
        return false;
      }
      SVModuleAst mod;
      if (!expectIdent(mod.name) || !parseModulePorts(mod) || !expectSym(";"))
        return false;
      while (!isIdent("endmodule") && peek().kind != SVTok::Kind::Eof) {
        if (!parseModuleBodyItem(mod))
          return false;
      }
      if (!isIdent("endmodule")) {
        err = "expected 'endmodule' for module '" + mod.name + "'";
        return false;
      }
      advance();
      if (isSym(":")) {
        advance();
        std::string endModLbl;
        if (!expectIdent(endModLbl))
          return false;
      }
      modsOut.push_back(std::move(mod));
    }
    return true;
  }
};

// ============================================================================
// Bitwuzla SMT Helper & 1-Cycle Equivalence Engine
// ============================================================================

struct BvVal {
  bitwuzla::Term term;
  unsigned width = 1;
  bool isSigned = false;
};

struct TriVal {
  BvVal val;
  bitwuzla::Term driven; // 1 = driven, 0 = high-Z
};

struct SmtOps {
  bitwuzla::TermManager &tm;
  uint64_t nextUid = 0;

  explicit SmtOps(bitwuzla::TermManager &mgr) : tm(mgr) {}

  BvVal mkConstBin(const std::string &bin, bool isSigned = false) {
    unsigned w = std::max(1U, static_cast<unsigned>(bin.size()));
    return {tm.mk_bv_value(tm.mk_bv_sort(w), bin, 2), w, isSigned};
  }

  BvVal mkConstHex(unsigned width, std::string_view hexStr) {
    return mkConstBin(hexStrToExactBin(width, hexStr), false);
  }

  BvVal mkZero(unsigned width, bool isSigned = false) {
    unsigned w = std::max(1U, width);
    return {tm.mk_bv_zero(tm.mk_bv_sort(w)), w, isSigned};
  }

  bitwuzla::Term mkAllOnesTerm(unsigned width) {
    return tm.mk_bv_ones(tm.mk_bv_sort(std::max(1U, width)));
  }

  BvVal mkFreshSym(const std::string &prefix, unsigned width,
                   bool isSigned = false) {
    unsigned w = std::max(1U, width);
    std::string sym = prefix + "_" + std::to_string(nextUid++);
    return {tm.mk_const(tm.mk_bv_sort(w), sym), w, isSigned};
  }

  bitwuzla::Term mkFreshArray(const std::string &prefix, unsigned addrW,
                              unsigned dataW) {
    auto sort = tm.mk_array_sort(tm.mk_bv_sort(std::max(1U, addrW)),
                                 tm.mk_bv_sort(std::max(1U, dataW)));
    return tm.mk_const(sort, prefix + "_" + std::to_string(nextUid++));
  }

  BvVal mkLitWithMasks(unsigned width, const std::string &vBin,
                       const std::string &zBin, const std::string &xBin,
                       bool isSigned = false) {
    unsigned w = std::max(1U, width);
    std::string vb = fitBinToWidth(vBin, w, '0');
    std::string zb = fitBinToWidth(zBin, w, '0');
    std::string xb = fitBinToWidth(xBin, w, '0');
    bool anyUnk = false;
    for (unsigned i = 0; i < w; ++i) {
      if (zb[i] == '1' || xb[i] == '1') {
        anyUnk = true;
        break;
      }
    }
    if (!anyUnk)
      return mkConstBin(vb, isSigned);

    std::vector<bitwuzla::Term> parts;
    size_t idx = 0;
    while (idx < w) {
      bool unk = (zb[idx] == '1' || xb[idx] == '1');
      size_t end = idx + 1U;
      while (end < w && ((zb[end] == '1' || xb[end] == '1') == unk))
        ++end;
      auto runW = static_cast<unsigned>(end - idx);
      if (unk)
        parts.push_back(mkFreshSym("sv_xz", runW).term);
      else
        parts.push_back(mkConstBin(vb.substr(idx, runW)).term);
      idx = end;
    }
    bitwuzla::Term cur = parts[0];
    for (size_t i = 1U; i < parts.size(); ++i)
      cur = tm.mk_term(bitwuzla::Kind::BV_CONCAT, {cur, parts[i]});
    return {cur, w, isSigned};
  }

  BvVal extract(const BvVal &in, unsigned hi, unsigned lo) {
    return {tm.mk_term(bitwuzla::Kind::BV_EXTRACT, {in.term}, {hi, lo}),
            hi - lo + 1U, false};
  }

  BvVal concat(const std::vector<BvVal> &parts) {
    if (parts.empty())
      return mkZero(1U);
    bitwuzla::Term acc = parts[0].term;
    unsigned totalW = parts[0].width;
    for (size_t i = 1U; i < parts.size(); ++i) {
      acc = tm.mk_term(bitwuzla::Kind::BV_CONCAT, {acc, parts[i].term});
      totalW += parts[i].width;
    }
    return {acc, totalW, false};
  }

  BvVal resize(const BvVal &in, unsigned targetW, bool signExt) {
    unsigned w = std::max(1U, targetW);
    if (in.width == w)
      return {in.term, w, in.isSigned};
    if (in.width > w)
      return {extract(in, w - 1U, 0U).term, w, in.isSigned};
    unsigned pad = w - in.width;
    bitwuzla::Kind extK =
        signExt ? bitwuzla::Kind::BV_SIGN_EXTEND : bitwuzla::Kind::BV_ZERO_EXTEND;
    return {tm.mk_term(extK, {in.term}, {pad}), w, in.isSigned};
  }

  bitwuzla::Term toTruthBool(const BvVal &v) {
    BvVal z = mkZero(v.width);
    return tm.mk_term(bitwuzla::Kind::DISTINCT, {v.term, z.term});
  }

  BvVal boolToBv1(const bitwuzla::Term &b) {
    return {tm.mk_term(bitwuzla::Kind::ITE,
                       {b, mkConstBin("1").term, mkConstBin("0").term}),
            1U, false};
  }

  BvVal iteBv(const bitwuzla::Term &cond, const BvVal &tVal,
              const BvVal &fVal) {
    unsigned w = std::max(tVal.width, fVal.width);
    BvVal tv = resize(tVal, w, false);
    BvVal fv = resize(fVal, w, false);
    return {tm.mk_term(bitwuzla::Kind::ITE, {cond, tv.term, fv.term}), w,
            tVal.isSigned && fVal.isSigned};
  }

  BvVal dynBitSelect(const BvVal &base, const BvVal &idx) {
    unsigned sw = std::max(base.width, idx.width);
    BvVal bExt = resize(base, sw, false);
    BvVal iExt = resize(idx, sw, false);
    BvVal sh{tm.mk_term(bitwuzla::Kind::BV_SHR, {bExt.term, iExt.term}), sw,
             false};
    return (sw == 1U) ? sh : extract(sh, 0U, 0U);
  }

  BvVal reduceParity(const BvVal &arg, bool invert) {
    BvVal acc = extract(arg, 0U, 0U);
    for (unsigned i = 1U; i < arg.width; ++i) {
      BvVal bi = extract(arg, i, i);
      acc.term = tm.mk_term(bitwuzla::Kind::BV_XOR, {acc.term, bi.term});
    }
    if (invert)
      acc.term = tm.mk_term(bitwuzla::Kind::BV_NOT, {acc.term});
    return acc;
  }

  BvVal reduceOp(std::string_view kind, const BvVal &arg) {
    const bool isNand = (kind == "nand" || kind == "~&");
    if (isNand || kind == "and" || kind == "&") {
      bitwuzla::Term eq = tm.mk_term(
          bitwuzla::Kind::EQUAL, {arg.term, mkAllOnesTerm(arg.width)});
      return boolToBv1(isNand ? tm.mk_term(bitwuzla::Kind::NOT, {eq}) : eq);
    }
    const bool isNor = (kind == "nor" || kind == "~|");
    if (isNor || kind == "or" || kind == "|") {
      bitwuzla::Term ne = toTruthBool(arg);
      return boolToBv1(isNor ? tm.mk_term(bitwuzla::Kind::NOT, {ne}) : ne);
    }
    const bool isXnor = (kind == "xnor" || kind == "~^" || kind == "^~");
    return reduceParity(arg, isXnor);
  }

  bitwuzla::Term makeInBoundsBool(const BvVal &addr, unsigned depth,
                                  unsigned addrIdxW) {
    unsigned cmpW = std::max(addr.width, addrIdxW + 1U);
    BvVal addrExt = resize(addr, cmpW, false);
    BvVal depthBv = mkConstBin(uint64ToBinWidth(cmpW, depth));
    return tm.mk_term(bitwuzla::Kind::BV_ULT, {addrExt.term, depthBv.term});
  }
};

// ============================================================================
// SV Module Symbolic Evaluator
// ============================================================================

struct SVNetInfo {
  unsigned width = 1;
  bool isSigned = false;
  bool isMem = false;
  unsigned memDepth = 1;
  unsigned memAddrW = 1;
};

struct SVExecEnv {
  std::unordered_map<std::string, BvVal> vars;
  std::unordered_map<std::string, BvVal> regNext;
  std::unordered_map<std::string, bitwuzla::Term> memVars;
  std::unordered_map<std::string, bitwuzla::Term> memNext;
};

class SVModuleSmtModel {
public:
  SVModuleSmtModel(const SVModuleAst &mod, SmtOps &ops)
      : mod_(mod), ops_(ops) {
    indexDeclarations();
  }

  void bindSignal(const std::string &name, const BvVal &val) {
    combCache_[name] = ops_.resize(val, widthOf(name), signedOf(name));
  }

  void bindMemory(const std::string &name, const bitwuzla::Term &arr) {
    memEnv_[name] = arr;
  }

  void bindSharedFloatSym(const std::string &name, const BvVal &sym) {
    sharedFloatSyms_[name] = sym;
  }

  bool hasError() const { return !error_.empty(); }
  const std::string &error() const { return error_; }

  unsigned widthOf(const std::string &name) const {
    auto it = infoMap_.find(name);
    return (it != infoMap_.end()) ? it->second.width : 1U;
  }

  bool signedOf(const std::string &name) const {
    auto it = infoMap_.find(name);
    return (it != infoMap_.end()) && it->second.isSigned;
  }

  bool isMem(const std::string &name) const {
    auto it = infoMap_.find(name);
    return (it != infoMap_.end()) && it->second.isMem;
  }

  bool evaluateCombinational() {
    // Execute combinational always_comb / always @(*) blocks first if present
    for (const auto &ab : mod_.alwaysBlocks) {
      if (!ab.isComb)
        continue;
      SVExecEnv env;
      execStmt(*ab.body, env);
      if (hasError())
        return false;
      for (const auto &[nm, val] : env.vars)
        combCache_[nm] = ops_.resize(val, widthOf(nm), signedOf(nm));
      for (const auto &[nm, val] : env.regNext)
        combCache_[nm] = ops_.resize(val, widthOf(nm), signedOf(nm));
    }
    for (const auto &p : mod_.ports) {
      if (p.dir == CorePort::Dir::Output)
        (void)resolveNet(p.name);
    }
    for (const auto &w : mod_.wires)
      (void)resolveNet(w.name);
    for (const auto &a : mod_.assigns)
      (void)resolveNet(a.target);
    return !hasError();
  }

  BvVal resolveNet(const std::string &name) {
    auto it = combCache_.find(name);
    if (it != combCache_.end())
      return it->second;
    if (!visiting_.insert(name).second) {
      error_ = "combinational cycle detected on SV signal '" + name + "'";
      return ops_.mkZero(widthOf(name));
    }

    BvVal computed = computeNetUncached(name);
    visiting_.erase(name);
    BvVal fitted = ops_.resize(computed, widthOf(name), signedOf(name));
    combCache_[name] = fitted;
    return fitted;
  }

  std::pair<bitwuzla::Term, bitwuzla::Term>
  computeInoutMasks(const std::string &portName, unsigned width) {
    bitwuzla::Term ones = ops_.mkZero(width).term;
    bitwuzla::Term zeros = ops_.mkZero(width).term;
    auto drvIt = driversByTarget_.find(portName);
    if (drvIt == driversByTarget_.end())
      return {ones, zeros};
    for (const auto &drvExpr : drvIt->second) {
      TriVal tv = evalTriExpr(*drvExpr, width);
      BvVal dv = ops_.resize(tv.val, width, false);
      BvVal dm = ops_.resize({tv.driven, tv.val.width, false}, width, false);
      bitwuzla::Term dOnes =
          ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {dm.term, dv.term});
      bitwuzla::Term invV =
          ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {dv.term});
      bitwuzla::Term dZeros =
          ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {dm.term, invV});
      ones = ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {ones, dOnes});
      zeros = ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {zeros, dZeros});
    }
    return {ones, zeros};
  }

  unsigned selfWidthBin(const SVExpr &e) const {
    if (isSvComparisonOp(e.op) || isSvLogicalOp(e.op))
      return 1U;
    if (isSvShiftOp(e.op))
      return selfWidth(*e.args[0]);
    return std::max(selfWidth(*e.args[0]), selfWidth(*e.args[1]));
  }

  unsigned selfWidth(const SVExpr &e) const {
    switch (e.kind) {
    case SVExpr::Kind::Lit:
      return e.lit.isUnbasedFill ? 1U : std::max(1U, e.lit.width);
    case SVExpr::Kind::Ident:
      return widthOf(e.name);
    case SVExpr::Kind::CastSigned:
    case SVExpr::Kind::CastUnsigned:
      return selfWidth(*e.args[0]);
    case SVExpr::Kind::BitSel:
    case SVExpr::Kind::DynBitSel:
      if (e.args[0]->kind == SVExpr::Kind::Ident && isMem(e.args[0]->name))
        return widthOf(e.args[0]->name);
      return 1U;
    case SVExpr::Kind::Slice:
      return (e.hi >= e.lo) ? (e.hi - e.lo + 1U) : (e.lo - e.hi + 1U);
    case SVExpr::Kind::IdxPartPlus:
    case SVExpr::Kind::IdxPartMinus:
      return std::max(1U, e.count);
    case SVExpr::Kind::Concat: {
      unsigned sum = 0U;
      for (const auto &sub : e.args)
        sum += selfWidth(*sub);
      return std::max(1U, sum);
    }
    case SVExpr::Kind::Rep:
      return std::max(1U, e.count * selfWidth(*e.args[0]));
    case SVExpr::Kind::Unary:
      return isSvSignPreservingUnary(e.op) ? selfWidth(*e.args[0]) : 1U;
    case SVExpr::Kind::Bin:
      return selfWidthBin(e);
    case SVExpr::Kind::Ternary:
      return std::max(selfWidth(*e.args[1]), selfWidth(*e.args[2]));
    }
    return 1U;
  }

  bool exprIsSigned(const SVExpr &e) const {
    switch (e.kind) {
    case SVExpr::Kind::Lit:
      return e.lit.isSigned;
    case SVExpr::Kind::Ident:
      return signedOf(e.name);
    case SVExpr::Kind::CastSigned:
      return true;
    case SVExpr::Kind::CastUnsigned:
      return false;
    case SVExpr::Kind::Unary:
      return isSvSignPreservingUnary(e.op) && exprIsSigned(*e.args[0]);
    case SVExpr::Kind::Bin:
      if (isSvShiftOp(e.op))
        return exprIsSigned(*e.args[0]);
      return isSvContextArithBitOp(e.op) && exprIsSigned(*e.args[0]) &&
             exprIsSigned(*e.args[1]);
    case SVExpr::Kind::Ternary:
      return exprIsSigned(*e.args[1]) && exprIsSigned(*e.args[2]);
    default:
      return false;
    }
  }

  BvVal evalExpr(const SVExpr &e, unsigned ctxW,
                 const SVExecEnv *localEnv = nullptr) {
    switch (e.kind) {
    case SVExpr::Kind::Lit:
      return evalLit(e.lit, ctxW);
    case SVExpr::Kind::Ident: {
      BvVal v = lookupIdent(e.name, localEnv);
      unsigned w = std::max(ctxW, v.width);
      return ops_.resize(v, w, v.isSigned);
    }
    case SVExpr::Kind::CastSigned: {
      unsigned sw = selfWidth(*e.args[0]);
      BvVal v = ops_.resize(evalExpr(*e.args[0], sw, localEnv), sw, false);
      v.isSigned = true;
      return ops_.resize(v, std::max(ctxW, sw), true);
    }
    case SVExpr::Kind::CastUnsigned: {
      unsigned sw = selfWidth(*e.args[0]);
      BvVal v = ops_.resize(evalExpr(*e.args[0], sw, localEnv), sw, false);
      v.isSigned = false;
      return ops_.resize(v, std::max(ctxW, sw), false);
    }
    case SVExpr::Kind::BitSel:
    case SVExpr::Kind::DynBitSel:
      return evalSelectExpr(e, ctxW, localEnv);
    case SVExpr::Kind::Slice:
      return evalSliceExpr(e, ctxW, localEnv);
    case SVExpr::Kind::IdxPartPlus:
    case SVExpr::Kind::IdxPartMinus:
      return evalIndexedPartSelect(e, ctxW, localEnv);
    case SVExpr::Kind::Concat:
      return evalConcatExpr(e, ctxW, localEnv);
    case SVExpr::Kind::Rep:
      return evalRepExpr(e, ctxW, localEnv);
    case SVExpr::Kind::Unary:
      return evalUnaryExpr(e, ctxW, localEnv);
    case SVExpr::Kind::Bin:
      return evalBinExpr(e, ctxW, localEnv);
    case SVExpr::Kind::Ternary: {
      unsigned w =
          std::max({ctxW, selfWidth(*e.args[1]), selfWidth(*e.args[2])});
      bool sgn = exprIsSigned(e);
      BvVal cv = evalExpr(*e.args[0], selfWidth(*e.args[0]), localEnv);
      BvVal tv = ops_.resize(evalExpr(*e.args[1], w, localEnv), w, sgn);
      BvVal fv = ops_.resize(evalExpr(*e.args[2], w, localEnv), w, sgn);
      BvVal res = ops_.iteBv(ops_.toTruthBool(cv), tv, fv);
      res.isSigned = sgn;
      return res;
    }
    }
    return ops_.mkZero(std::max(1U, ctxW));
  }

  void execStmt(const SVStmt &st, SVExecEnv &env) {
    switch (st.kind) {
    case SVStmt::Kind::Noop:
      return;
    case SVStmt::Kind::Block:
      for (const auto &sub : st.stmts)
        execStmt(*sub, env);
      return;
    case SVStmt::Kind::Nonblock: {
      unsigned tw = widthOf(st.target);
      BvVal v = ops_.resize(evalExpr(*st.rhs, tw, &env), tw, false);
      env.regNext[st.target] = v;
      return;
    }
    case SVStmt::Kind::Blocking: {
      unsigned tw = widthOf(st.target);
      BvVal v = ops_.resize(evalExpr(*st.rhs, tw, &env), tw, signedOf(st.target));
      env.vars[st.target] = v;
      if (regNames_.count(st.target) > 0U)
        env.regNext[st.target] = v;
      return;
    }
    case SVStmt::Kind::MemNonblock:
    case SVStmt::Kind::MemBlocking:
      execMemWriteStmt(st, env);
      return;
    case SVStmt::Kind::IfElse: {
      BvVal cv = evalExpr(*st.cond, selfWidth(*st.cond), &env);
      bitwuzla::Term cBool = ops_.toTruthBool(cv);
      SVExecEnv thenEnv = env;
      execStmt(*st.thenStmt, thenEnv);
      SVExecEnv elseEnv = env;
      if (st.elseStmt)
        execStmt(*st.elseStmt, elseEnv);
      mergeExecEnvs(cBool, thenEnv, elseEnv, env);
      return;
    }
    }
  }

  bitwuzla::Term lookupMemActiveArray(const std::string &name,
                                      const SVExecEnv *localEnv) const {
    if (localEnv != nullptr) {
      auto it = localEnv->memVars.find(name);
      if (it != localEnv->memVars.end())
        return it->second;
    }
    return memEnv_.at(name);
  }

  bitwuzla::Term lookupMemNextArray(const std::string &name,
                                    const SVExecEnv *localEnv) const {
    if (localEnv != nullptr) {
      auto it = localEnv->memNext.find(name);
      if (it != localEnv->memNext.end())
        return it->second;
      auto vIt = localEnv->memVars.find(name);
      if (vIt != localEnv->memVars.end())
        return vIt->second;
    }
    return memEnv_.at(name);
  }

  static void collectWrittenTargets(const SVStmt &st,
                                    std::unordered_set<std::string> &regsOut,
                                    std::unordered_set<std::string> &memsOut) {
    if (st.kind == SVStmt::Kind::Nonblock ||
        st.kind == SVStmt::Kind::Blocking) {
      regsOut.insert(st.target);
    } else if (st.kind == SVStmt::Kind::MemNonblock ||
               st.kind == SVStmt::Kind::MemBlocking) {
      memsOut.insert(st.target);
    } else if (st.kind == SVStmt::Kind::Block) {
      for (const auto &sub : st.stmts)
        collectWrittenTargets(*sub, regsOut, memsOut);
    } else if (st.kind == SVStmt::Kind::IfElse) {
      if (st.thenStmt)
        collectWrittenTargets(*st.thenStmt, regsOut, memsOut);
      if (st.elseStmt)
        collectWrittenTargets(*st.elseStmt, regsOut, memsOut);
    }
  }

private:
  void indexDeclarations() {
    for (const auto &p : mod_.ports) {
      infoMap_[p.name] = {p.width, p.isSigned, false, 1U, 1U};
      if (p.dir == CorePort::Dir::Inout)
        inoutPorts_.insert(p.name);
    }
    for (const auto &lp : mod_.localParams) {
      infoMap_[lp.name] = {lp.width, lp.isSigned, false, 1U, 1U};
      if (lp.initExpr)
        driversByTarget_[lp.name].push_back(lp.initExpr);
    }
    for (const auto &w : mod_.wires) {
      infoMap_[w.name] = {w.width, w.isSigned, false, 1U, 1U};
      if (w.initExpr)
        driversByTarget_[w.name].push_back(w.initExpr);
    }
    for (const auto &r : mod_.regs) {
      infoMap_[r.name] = {r.width, r.isSigned, false, 1U, 1U};
      regNames_.insert(r.name);
      if (r.initExpr)
        regInitExprs_[r.name] = r.initExpr;
    }
    for (const auto &m : mod_.mems) {
      infoMap_[m.name] = {m.width, m.isSigned, true, m.depth,
                          ceilLog2Depth(m.depth)};
    }
    for (const auto &a : mod_.assigns)
      driversByTarget_[a.target].push_back(a.expr);
  }

  BvVal computeNetUncached(const std::string &name) {
    unsigned w = widthOf(name);
    auto drvIt = driversByTarget_.find(name);
    if (drvIt == driversByTarget_.end() || drvIt->second.empty()) {
      auto rInitIt = regInitExprs_.find(name);
      if (rInitIt != regInitExprs_.end() && rInitIt->second)
        return evalExpr(*rInitIt->second, w);
      return ops_.mkFreshSym("sv_undriven_" + name, w);
    }
    const auto &drvs = drvIt->second;
    if (drvs.size() == 1U && inoutPorts_.count(name) == 0U)
      return evalExpr(*drvs[0], w);

    auto [ones, zeros] = computeInoutMasks(name, w);
    bitwuzla::Term anyDrv =
        ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {ones, zeros});
    bitwuzla::Term conflict =
        ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {ones, zeros});
    bitwuzla::Term floatMask =
        ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {anyDrv});
    bitwuzla::Term undet =
        ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {floatMask, conflict});
    auto symIt = sharedFloatSyms_.find(name);
    BvVal unk = (symIt != sharedFloatSyms_.end())
                    ? ops_.resize(symIt->second, w, false)
                    : ops_.mkFreshSym("sv_tri_" + name, w);
    bitwuzla::Term defOnes = ops_.tm.mk_term(
        bitwuzla::Kind::BV_AND,
        {ones, ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {conflict})});
    bitwuzla::Term unkPart =
        ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {undet, unk.term});
    return {ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {defOnes, unkPart}), w,
            signedOf(name)};
  }

  TriVal evalTriExpr(const SVExpr &e, unsigned ctxW) {
    unsigned w = std::max(1U, ctxW);
    if (e.kind == SVExpr::Kind::Lit) {
      BvVal val = evalLit(e.lit, w);
      std::string zb = e.lit.isUnbasedFill
                           ? std::string(val.width,
                                         e.lit.fillBit == 'z' ? '1' : '0')
                           : fitBinToWidth(e.lit.zBin, val.width, '0');
      std::string xb = e.lit.isUnbasedFill
                           ? std::string(val.width,
                                         e.lit.fillBit == 'x' ? '1' : '0')
                           : fitBinToWidth(e.lit.xBin, val.width, '0');
      std::string drvBits(val.width, '1');
      for (unsigned i = 0; i < val.width; ++i) {
        if (zb[i] == '1' && xb[i] == '0')
          drvBits[i] = '0';
      }
      return {val, ops_.mkConstBin(drvBits).term};
    }
    if (e.kind == SVExpr::Kind::Ternary) {
      unsigned tw =
          std::max({w, selfWidth(*e.args[1]), selfWidth(*e.args[2])});
      bitwuzla::Term cBool =
          ops_.toTruthBool(evalExpr(*e.args[0], selfWidth(*e.args[0])));
      TriVal tTri = evalTriExpr(*e.args[1], tw);
      TriVal fTri = evalTriExpr(*e.args[2], tw);
      BvVal mVal = ops_.iteBv(cBool, tTri.val, fTri.val);
      BvVal mDrv = ops_.iteBv(cBool, {tTri.driven, tTri.val.width, false},
                              {fTri.driven, fTri.val.width, false});
      return {mVal, mDrv.term};
    }
    if (e.kind == SVExpr::Kind::Concat && !e.args.empty()) {
      std::vector<BvVal> vParts;
      std::vector<BvVal> dParts;
      for (const auto &sub : e.args) {
        unsigned sw = selfWidth(*sub);
        TriVal st = evalTriExpr(*sub, sw);
        vParts.push_back(ops_.resize(st.val, sw, false));
        dParts.push_back(ops_.resize({st.driven, st.val.width, false}, sw, false));
      }
      BvVal cv = ops_.concat(vParts);
      BvVal cd = ops_.concat(dParts);
      if (w > cv.width) {
        unsigned pad = w - cv.width;
        cv = ops_.resize(cv, w, false);
        cd = ops_.concat({{ops_.mkAllOnesTerm(pad), pad, false}, cd});
      }
      return {cv, cd.term};
    }
    BvVal val = evalExpr(e, w);
    return {val, ops_.mkAllOnesTerm(val.width)};
  }

  BvVal evalLit(const SVLitData &lit, unsigned ctxW) {
    if (lit.isUnbasedFill) {
      unsigned w = std::max(1U, ctxW);
      std::string v(w, lit.fillBit == '1' ? '1' : '0');
      std::string z(w, lit.fillBit == 'z' ? '1' : '0');
      std::string x(w, lit.fillBit == 'x' ? '1' : '0');
      return ops_.mkLitWithMasks(w, v, z, x, false);
    }
    unsigned w =
        lit.hasWidth ? std::max(1U, lit.width) : std::max({1U, ctxW, lit.width});
    BvVal base =
        ops_.mkLitWithMasks(lit.width, lit.valBin, lit.zBin, lit.xBin,
                            lit.isSigned);
    return ops_.resize(base, std::max(ctxW, w), lit.isSigned);
  }

  BvVal lookupIdent(const std::string &name, const SVExecEnv *localEnv) {
    if (localEnv != nullptr) {
      auto it = localEnv->vars.find(name);
      if (it != localEnv->vars.end())
        return it->second;
    }
    return resolveNet(name);
  }

  BvVal evalMemRead(const std::string &memName, const BvVal &addrVal,
                    unsigned ctxW, const SVExecEnv *localEnv) {
    const auto &info = infoMap_.at(memName);
    bitwuzla::Term arr = lookupMemActiveArray(memName, localEnv);
    BvVal idx = ops_.resize(addrVal, info.memAddrW, false);
    BvVal word{ops_.tm.mk_term(bitwuzla::Kind::ARRAY_SELECT, {arr, idx.term}),
               info.width, info.isSigned};
    return ops_.resize(word, std::max(ctxW, info.width), info.isSigned);
  }

  BvVal evalSelectExpr(const SVExpr &e, unsigned ctxW,
                       const SVExecEnv *localEnv) {
    if (e.args[0]->kind == SVExpr::Kind::Ident && isMem(e.args[0]->name)) {
      BvVal addr = (e.kind == SVExpr::Kind::BitSel)
                       ? ops_.mkConstBin(uint64ToBinWidth(32U, e.lo))
                       : evalExpr(*e.args[1], selfWidth(*e.args[1]), localEnv);
      return evalMemRead(e.args[0]->name, addr, ctxW, localEnv);
    }
    unsigned bw = selfWidth(*e.args[0]);
    BvVal base = ops_.resize(evalExpr(*e.args[0], bw, localEnv), bw, false);
    BvVal bit;
    if (e.kind == SVExpr::Kind::BitSel) {
      bit = (e.lo < base.width) ? ops_.extract(base, e.lo, e.lo)
                                : ops_.mkFreshSym("sv_oob_bsel", 1U);
    } else {
      BvVal idx = evalExpr(*e.args[1], selfWidth(*e.args[1]), localEnv);
      bit = ops_.dynBitSelect(base, idx);
    }
    return (ctxW > 1U) ? ops_.resize(bit, ctxW, false) : bit;
  }

  BvVal evalSliceExpr(const SVExpr &e, unsigned ctxW,
                      const SVExecEnv *localEnv) {
    unsigned bw = selfWidth(*e.args[0]);
    BvVal base = ops_.resize(evalExpr(*e.args[0], bw, localEnv), bw, false);
    auto safeBit = [&](unsigned i) -> BvVal {
      return (i < base.width) ? ops_.extract(base, i, i)
                              : ops_.mkFreshSym("sv_oob_sl", 1U);
    };
    BvVal sl;
    if (e.hi >= e.lo && e.hi < base.width) {
      sl = ops_.extract(base, e.hi, e.lo);
    } else if (e.hi >= e.lo) {
      std::vector<BvVal> bits;
      for (unsigned i = e.hi;; --i) {
        bits.push_back(safeBit(i));
        if (i == e.lo)
          break;
      }
      sl = ops_.concat(bits);
    } else {
      std::vector<BvVal> bits;
      for (unsigned i = e.hi; i <= e.lo; ++i)
        bits.push_back(safeBit(i));
      sl = ops_.concat(bits);
    }
    return ops_.resize(sl, std::max(ctxW, sl.width), false);
  }

  BvVal evalIndexedPartSelect(const SVExpr &e, unsigned ctxW,
                              const SVExecEnv *localEnv) {
    unsigned bw = selfWidth(*e.args[0]);
    unsigned len = std::max(1U, e.count);
    BvVal base = ops_.resize(evalExpr(*e.args[0], bw, localEnv), bw, false);
    BvVal idx = evalExpr(*e.args[1], selfWidth(*e.args[1]), localEnv);
    BvVal work = base;
    if (e.kind == SVExpr::Kind::IdxPartMinus && len > 1U)
      work = ops_.concat({base, ops_.mkZero(len - 1U)});
    unsigned sw = std::max({work.width, idx.width, len});
    BvVal wExt = ops_.resize(work, sw, false);
    BvVal iExt = ops_.resize(idx, sw, false);
    BvVal sh{ops_.tm.mk_term(bitwuzla::Kind::BV_SHR, {wExt.term, iExt.term}),
             sw, false};
    BvVal part = ops_.extract(sh, len - 1U, 0U);
    return ops_.resize(part, std::max(ctxW, len), false);
  }

  BvVal evalConcatExpr(const SVExpr &e, unsigned ctxW,
                       const SVExecEnv *localEnv) {
    std::vector<BvVal> parts;
    parts.reserve(e.args.size());
    for (const auto &sub : e.args) {
      unsigned sw = selfWidth(*sub);
      parts.push_back(ops_.resize(evalExpr(*sub, sw, localEnv), sw, false));
    }
    BvVal cat = ops_.concat(parts);
    return ops_.resize(cat, std::max(ctxW, cat.width), false);
  }

  BvVal evalRepExpr(const SVExpr &e, unsigned ctxW,
                    const SVExecEnv *localEnv) {
    if (e.count == 0U)
      return ops_.mkZero(std::max(1U, ctxW));
    unsigned sw = selfWidth(*e.args[0]);
    BvVal elem = ops_.resize(evalExpr(*e.args[0], sw, localEnv), sw, false);
    std::vector<BvVal> copies(e.count, elem);
    BvVal cat = ops_.concat(copies);
    return ops_.resize(cat, std::max(ctxW, cat.width), false);
  }

  BvVal evalUnaryExpr(const SVExpr &e, unsigned ctxW,
                      const SVExecEnv *localEnv) {
    unsigned sw = selfWidth(*e.args[0]);
    if (e.op == "+")
      return evalExpr(*e.args[0], std::max(ctxW, sw), localEnv);
    if (e.op == "~" || e.op == "-") {
      unsigned w = std::max(ctxW, sw);
      bool sgn = exprIsSigned(*e.args[0]);
      BvVal v = ops_.resize(evalExpr(*e.args[0], w, localEnv), w, sgn);
      bitwuzla::Kind k =
          (e.op == "~") ? bitwuzla::Kind::BV_NOT : bitwuzla::Kind::BV_NEG;
      return {ops_.tm.mk_term(k, {v.term}), w, sgn};
    }
    BvVal v = ops_.resize(evalExpr(*e.args[0], sw, localEnv), sw, false);
    BvVal b1 = (e.op == "!")
                   ? ops_.boolToBv1(
                         ops_.tm.mk_term(bitwuzla::Kind::NOT,
                                         {ops_.toTruthBool(v)}))
                   : ops_.reduceOp(e.op, v);
    return (ctxW > 1U) ? ops_.resize(b1, ctxW, false) : b1;
  }

  BvVal evalCmpBinExpr(const SVExpr &e, unsigned ctxW,
                       const SVExecEnv *localEnv) {
    unsigned cmpW = std::max(selfWidth(*e.args[0]), selfWidth(*e.args[1]));
    bool sgn = exprIsSigned(*e.args[0]) && exprIsSigned(*e.args[1]);
    BvVal lv = ops_.resize(evalExpr(*e.args[0], cmpW, localEnv), cmpW, sgn);
    BvVal rv = ops_.resize(evalExpr(*e.args[1], cmpW, localEnv), cmpW, sgn);
    bitwuzla::Term res;
    if (e.op == "==" || e.op == "===") {
      res = ops_.tm.mk_term(bitwuzla::Kind::EQUAL, {lv.term, rv.term});
    } else if (e.op == "!=" || e.op == "!==") {
      res = ops_.tm.mk_term(bitwuzla::Kind::DISTINCT, {lv.term, rv.term});
    } else if (e.op == "<") {
      res = ops_.tm.mk_term(
          sgn ? bitwuzla::Kind::BV_SLT : bitwuzla::Kind::BV_ULT,
          {lv.term, rv.term});
    } else if (e.op == "<=") {
      res = ops_.tm.mk_term(
          sgn ? bitwuzla::Kind::BV_SLE : bitwuzla::Kind::BV_ULE,
          {lv.term, rv.term});
    } else if (e.op == ">") {
      res = ops_.tm.mk_term(
          sgn ? bitwuzla::Kind::BV_SGT : bitwuzla::Kind::BV_UGT,
          {lv.term, rv.term});
    } else {
      res = ops_.tm.mk_term(
          sgn ? bitwuzla::Kind::BV_SGE : bitwuzla::Kind::BV_UGE,
          {lv.term, rv.term});
    }
    BvVal b1 = ops_.boolToBv1(res);
    return (ctxW > 1U) ? ops_.resize(b1, ctxW, false) : b1;
  }

  BvVal evalShiftBinExpr(const SVExpr &e, unsigned ctxW,
                         const SVExecEnv *localEnv) {
    unsigned lw = std::max(ctxW, selfWidth(*e.args[0]));
    unsigned rw = selfWidth(*e.args[1]);
    bool sgnL = exprIsSigned(*e.args[0]);
    bool arithR = (e.op == ">>>") && sgnL;
    BvVal lv = ops_.resize(evalExpr(*e.args[0], lw, localEnv), lw, sgnL);
    BvVal rv = ops_.resize(evalExpr(*e.args[1], rw, localEnv), rw, false);
    unsigned m = std::max(lw, rw);
    BvVal lx = ops_.resize(lv, m, arithR);
    BvVal rx = ops_.resize(rv, m, false);
    bitwuzla::Kind sk =
        arithR ? bitwuzla::Kind::BV_ASHR : bitwuzla::Kind::BV_SHR;
    if (e.op == "<<" || e.op == "<<<")
      sk = bitwuzla::Kind::BV_SHL;
    BvVal sh{ops_.tm.mk_term(sk, {lx.term, rx.term}), m, sgnL};
    BvVal out = ops_.resize(sh, lw, false);
    out.isSigned = sgnL;
    return out;
  }

  static bitwuzla::Kind svArithBitKind(std::string_view op) {
    if (op == "-")
      return bitwuzla::Kind::BV_SUB;
    if (op == "*")
      return bitwuzla::Kind::BV_MUL;
    if (op == "&")
      return bitwuzla::Kind::BV_AND;
    if (op == "|")
      return bitwuzla::Kind::BV_OR;
    if (op == "^")
      return bitwuzla::Kind::BV_XOR;
    return bitwuzla::Kind::BV_ADD;
  }

  BvVal evalBinExpr(const SVExpr &e, unsigned ctxW,
                    const SVExecEnv *localEnv) {
    if (isSvComparisonOp(e.op))
      return evalCmpBinExpr(e, ctxW, localEnv);
    if (isSvLogicalOp(e.op)) {
      BvVal lv = evalExpr(*e.args[0], selfWidth(*e.args[0]), localEnv);
      BvVal rv = evalExpr(*e.args[1], selfWidth(*e.args[1]), localEnv);
      bitwuzla::Kind lk =
          (e.op == "&&") ? bitwuzla::Kind::AND : bitwuzla::Kind::OR;
      BvVal b1 = ops_.boolToBv1(ops_.tm.mk_term(
          lk, {ops_.toTruthBool(lv), ops_.toTruthBool(rv)}));
      return (ctxW > 1U) ? ops_.resize(b1, ctxW, false) : b1;
    }
    if (isSvShiftOp(e.op))
      return evalShiftBinExpr(e, ctxW, localEnv);

    unsigned w =
        std::max({ctxW, selfWidth(*e.args[0]), selfWidth(*e.args[1])});
    bool sgn = exprIsSigned(e);
    BvVal lv = ops_.resize(evalExpr(*e.args[0], w, localEnv), w, sgn);
    BvVal rv = ops_.resize(evalExpr(*e.args[1], w, localEnv), w, sgn);
    if (e.op == "~^" || e.op == "^~") {
      bitwuzla::Term x =
          ops_.tm.mk_term(bitwuzla::Kind::BV_XOR, {lv.term, rv.term});
      return {ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {x}), w, sgn};
    }
    return {ops_.tm.mk_term(svArithBitKind(e.op), {lv.term, rv.term}), w, sgn};
  }

  void execMemWriteStmt(const SVStmt &st, SVExecEnv &env) {
    auto it = infoMap_.find(st.target);
    if (it == infoMap_.end() || !it->second.isMem) {
      error_ = "indexed write to unknown SV memory '" + st.target + "'";
      return;
    }
    const auto &info = it->second;
    BvVal addr = evalExpr(*st.addr, selfWidth(*st.addr), &env);
    BvVal data =
        ops_.resize(evalExpr(*st.rhs, info.width, &env), info.width, false);
    const bool isBlocking = (st.kind == SVStmt::Kind::MemBlocking);
    bitwuzla::Term inB =
        ops_.makeInBoundsBool(addr, info.memDepth, info.memAddrW);
    BvVal idx = ops_.resize(addr, info.memAddrW, false);
    auto applyBoundedStore = [&](const bitwuzla::Term &baseArr) {
      bitwuzla::Term stored = ops_.tm.mk_term(bitwuzla::Kind::ARRAY_STORE,
                                              {baseArr, idx.term, data.term});
      return ops_.tm.mk_term(bitwuzla::Kind::ITE, {inB, stored, baseArr});
    };
    if (isBlocking)
      env.memVars[st.target] =
          applyBoundedStore(lookupMemActiveArray(st.target, &env));
    env.memNext[st.target] =
        applyBoundedStore(lookupMemNextArray(st.target, &env));
  }

  void mergeMemEnvMaps(const bitwuzla::Term &cBool, const SVExecEnv &thenEnv,
                       const SVExecEnv &elseEnv, SVExecEnv &dest) {
    std::unordered_set<std::string> varKeys;
    for (const auto &kv : thenEnv.memVars)
      varKeys.insert(kv.first);
    for (const auto &kv : elseEnv.memVars)
      varKeys.insert(kv.first);
    for (const auto &k : varKeys) {
      bitwuzla::Term ta = lookupMemActiveArray(k, &thenEnv);
      bitwuzla::Term fa = lookupMemActiveArray(k, &elseEnv);
      dest.memVars[k] = ops_.tm.mk_term(bitwuzla::Kind::ITE, {cBool, ta, fa});
    }

    std::unordered_set<std::string> nextKeys;
    for (const auto &kv : thenEnv.memNext)
      nextKeys.insert(kv.first);
    for (const auto &kv : elseEnv.memNext)
      nextKeys.insert(kv.first);
    for (const auto &k : nextKeys) {
      bitwuzla::Term ta = lookupMemNextArray(k, &thenEnv);
      bitwuzla::Term fa = lookupMemNextArray(k, &elseEnv);
      dest.memNext[k] = ops_.tm.mk_term(bitwuzla::Kind::ITE, {cBool, ta, fa});
    }
  }

  void mergeExecEnvs(const bitwuzla::Term &cBool, const SVExecEnv &thenEnv,
                     const SVExecEnv &elseEnv, SVExecEnv &dest) {
    std::unordered_set<std::string> varKeys;
    for (const auto &kv : thenEnv.vars)
      varKeys.insert(kv.first);
    for (const auto &kv : elseEnv.vars)
      varKeys.insert(kv.first);
    for (const auto &k : varKeys) {
      BvVal tv = thenEnv.vars.count(k) > 0U ? thenEnv.vars.at(k)
                                            : lookupIdent(k, &dest);
      BvVal fv = elseEnv.vars.count(k) > 0U ? elseEnv.vars.at(k)
                                            : lookupIdent(k, &dest);
      dest.vars[k] = ops_.iteBv(cBool, tv, fv);
    }

    std::unordered_set<std::string> regKeys;
    for (const auto &kv : thenEnv.regNext)
      regKeys.insert(kv.first);
    for (const auto &kv : elseEnv.regNext)
      regKeys.insert(kv.first);
    for (const auto &k : regKeys) {
      BvVal tv = thenEnv.regNext.count(k) > 0U ? thenEnv.regNext.at(k)
                                               : resolveNet(k);
      BvVal fv = elseEnv.regNext.count(k) > 0U ? elseEnv.regNext.at(k)
                                               : resolveNet(k);
      dest.regNext[k] = ops_.iteBv(cBool, tv, fv);
    }
    mergeMemEnvMaps(cBool, thenEnv, elseEnv, dest);
  }

  const SVModuleAst &mod_;
  SmtOps &ops_;
  std::string error_;
  std::unordered_map<std::string, SVNetInfo> infoMap_;
  std::unordered_set<std::string> regNames_;
  std::unordered_set<std::string> inoutPorts_;
  std::unordered_map<std::string, std::vector<SVExprPtr>> driversByTarget_;
  std::unordered_map<std::string, SVExprPtr> regInitExprs_;
  std::unordered_map<std::string, BvVal> combCache_;
  std::unordered_map<std::string, bitwuzla::Term> memEnv_;
  std::unordered_map<std::string, BvVal> sharedFloatSyms_;
  std::unordered_set<std::string> visiting_;
};

// ============================================================================
// CoreModule 1-Cycle Symbolic Evaluator
// ============================================================================

class CoreModuleSmtModel {
public:
  CoreModuleSmtModel(const CoreModule &mod, SmtOps &ops)
      : mod_(mod), ops_(ops) {
    for (const auto &p : mod_.ports) {
      if (p.dir == CorePort::Dir::Inout)
        inoutPorts_.insert(p.name);
    }
    for (const auto &m : mod_.memories)
      memMeta_[m.name] = {&m, ceilLog2Depth(m.depth), std::max(1U, m.width)};
  }

  void bindSignal(const std::string &name, const BvVal &val) {
    sigEnv_[name] = val;
  }

  void bindInoutExtOe(const std::string &name, const BvVal &oe) {
    inoutExtOe_[name] = oe;
  }

  void bindMemory(const std::string &name, const bitwuzla::Term &arr) {
    memEnv_[name] = arr;
  }

  void evaluateWiresAndOutputs() {
    for (const auto &w : mod_.wires)
      sigEnv_[w.name] = evalGuardedList(w.drives, w.width);
    for (const auto &o : mod_.outputs)
      outEnv_[o.name] = evalGuardedList(o.drives, o.width);
  }

  BvVal getSignal(const std::string &name) const { return sigEnv_.at(name); }
  BvVal getOutput(const std::string &name) const { return outEnv_.at(name); }

  bitwuzla::Term getResetActive(const std::string &resetSig) {
    const std::string &eff =
        resetSig.empty() ? mod_.config.resetName : resetSig;
    auto it = sigEnv_.find(eff);
    if (it == sigEnv_.end())
      return ops_.tm.mk_false();
    BvVal bit = ops_.resize(it->second, 1U, false);
    BvVal actLit = ops_.mkConstBin(
        mod_.config.resetPolarity == ResetPolarity::ActiveHigh ? "1" : "0");
    return ops_.tm.mk_term(bitwuzla::Kind::EQUAL, {bit.term, actLit.term});
  }

  std::pair<BvVal, bitwuzla::Term> computeRegNextAndDefined(const CoreReg &r) {
    BvVal cur = sigEnv_.at(r.name);
    BvVal step = cur;
    std::vector<bitwuzla::Term> guards;
    guards.reserve(r.writes.size());
    std::vector<BvVal> vals;
    vals.reserve(r.writes.size());
    for (const auto &wr : r.writes) {
      guards.push_back(ops_.toTruthBool(evalExpr(*wr.guard)));
      vals.push_back(ops_.resize(evalExpr(*wr.value), r.width, false));
    }
    for (size_t i = r.writes.size(); i-- > 0U;)
      step = ops_.iteBv(guards[i], vals[i], step);

    bitwuzla::Term conflict = ops_.tm.mk_false();
    for (size_t i = 0; i < guards.size(); ++i) {
      for (size_t j = i + 1U; j < guards.size(); ++j) {
        bitwuzla::Term both =
            ops_.tm.mk_term(bitwuzla::Kind::AND, {guards[i], guards[j]});
        conflict = ops_.tm.mk_term(bitwuzla::Kind::OR, {conflict, both});
      }
    }
    bitwuzla::Term defined =
        ops_.tm.mk_term(bitwuzla::Kind::NOT, {conflict});

    if (r.hasInit && r.hasReset) {
      const std::string &rstName =
          r.resetSignal.empty() ? mod_.config.resetName : r.resetSignal;
      if (sigEnv_.count(rstName) > 0U) {
        bitwuzla::Term rstAct = getResetActive(rstName);
        BvVal initVal = ops_.mkLitWithMasks(
            r.width, hexStrToExactBin(r.width, r.initHexVal),
            r.initHasZ ? hexStrToExactBin(r.width, r.initZMaskHex) : "0", "0");
        step = ops_.iteBv(rstAct, initVal, step);
        defined = ops_.tm.mk_term(bitwuzla::Kind::OR, {rstAct, defined});
      }
    }
    return {step, defined};
  }

  bitwuzla::Term computeMemInitArray(const CoreMem &m,
                                     const bitwuzla::Term &baseArr) {
    const auto &meta = memMeta_.at(m.name);
    bitwuzla::Term cur = baseArr;
    size_t cnt = std::min<size_t>(m.depth, m.initHexVals.size());
    for (size_t k = 0; k < cnt; ++k) {
      BvVal idx =
          ops_.mkConstBin(uint64ToBinWidth(meta.addrW, static_cast<uint64_t>(k)));
      bool hasZ = k < m.initHasZVals.size() && m.initHasZVals[k];
      std::string zHex =
          (hasZ && k < m.initZMaskHexVals.size()) ? m.initZMaskHexVals[k] : "0";
      BvVal word = ops_.mkLitWithMasks(
          meta.dataW, hexStrToExactBin(meta.dataW, m.initHexVals[k]),
          hasZ ? hexStrToExactBin(meta.dataW, zHex) : "0", "0");
      cur = ops_.tm.mk_term(bitwuzla::Kind::ARRAY_STORE,
                            {cur, idx.term, word.term});
    }
    return cur;
  }

  bitwuzla::Term computeMemNextArray(const CoreMem &m) {
    const auto &meta = memMeta_.at(m.name);
    bitwuzla::Term cur = memEnv_.at(m.name);
    if (m.writes.empty())
      return cur;
    bitwuzla::Term notRst =
        m.hasReset
            ? ops_.tm.mk_term(bitwuzla::Kind::NOT,
                              {getResetActive(m.resetSignal)})
            : ops_.tm.mk_true();
    for (const auto &wr : m.writes) {
      bitwuzla::Term g = ops_.tm.mk_term(
          bitwuzla::Kind::AND, {notRst, ops_.toTruthBool(evalExpr(*wr.guard))});
      BvVal addr = evalExpr(*wr.addr);
      BvVal data = ops_.resize(evalExpr(*wr.data), meta.dataW, false);
      bitwuzla::Term inB = ops_.makeInBoundsBool(addr, m.depth, meta.addrW);
      bitwuzla::Term eff = ops_.tm.mk_term(bitwuzla::Kind::AND, {g, inB});
      BvVal idx = ops_.resize(addr, meta.addrW, false);
      bitwuzla::Term stored = ops_.tm.mk_term(bitwuzla::Kind::ARRAY_STORE,
                                              {cur, idx.term, data.term});
      cur = ops_.tm.mk_term(bitwuzla::Kind::ITE, {eff, stored, cur});
    }
    return cur;
  }

  std::pair<bitwuzla::Term, bitwuzla::Term>
  computeInoutMasks(const CoreOutput &io) {
    unsigned w = std::max(1U, io.width);
    bitwuzla::Term ones = ops_.mkZero(w).term;
    bitwuzla::Term zeros = ops_.mkZero(w).term;
    for (const auto &drv : io.drives) {
      TriVal tv = evalTriDriver(*drv.value);
      BvVal dv = ops_.resize(tv.val, w, false);
      BvVal dm = ops_.resize({tv.driven, tv.val.width, false}, w, false);
      bool isConstTrueGuard = (drv.guard->kind == CoreExpr::Kind::Const &&
                               !drv.guard->hasZ && !drv.guard->hasX &&
                               drv.guard->hexVal == "1");
      if (!isConstTrueGuard) {
        bitwuzla::Term gBool = ops_.toTruthBool(evalExpr(*drv.guard));
        dm = ops_.iteBv(gBool, dm, ops_.mkZero(w));
      }
      bitwuzla::Term dOnes =
          ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {dm.term, dv.term});
      bitwuzla::Term dZeros = ops_.tm.mk_term(
          bitwuzla::Kind::BV_AND,
          {dm.term, ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {dv.term})});
      ones = ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {ones, dOnes});
      zeros = ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {zeros, dZeros});
    }
    return {ones, zeros};
  }

  BvVal evalGuardedList(const std::vector<CoreGuardedValue> &list,
                        unsigned width) {
    if (list.empty())
      return ops_.mkZero(width);
    if (list.size() == 1U && list[0].guard->kind == CoreExpr::Kind::Const &&
        list[0].guard->hexVal == "1" && !list[0].guard->hasZ &&
        !list[0].guard->hasX) {
      return ops_.resize(evalExpr(*list[0].value), width, false);
    }
    BvVal acc = ops_.mkZero(width);
    for (size_t i = list.size(); i-- > 0U;) {
      bitwuzla::Term g = ops_.toTruthBool(evalExpr(*list[i].guard));
      BvVal v = ops_.resize(evalExpr(*list[i].value), width, false);
      acc = ops_.iteBv(g, v, acc);
    }
    return acc;
  }

  BvVal evalExpr(const CoreExpr &e) {
    auto it = exprCache_.find(&e);
    if (it != exprCache_.end())
      return it->second;
    BvVal res = evalExprUncached(e);
    exprCache_.emplace(&e, res);
    return res;
  }

private:
  struct CoreMemInfo {
    const CoreMem *mem = nullptr;
    unsigned addrW = 1;
    unsigned dataW = 1;
  };

  TriVal evalTriDriver(const CoreExpr &drv) {
    unsigned w = std::max(1U, drv.width);
    if (drv.kind == CoreExpr::Kind::Const) {
      BvVal val = evalExpr(drv);
      std::string zb =
          drv.hasZ ? hexStrToExactBin(w, drv.zMaskHex) : std::string(w, '0');
      std::string xb =
          drv.hasX ? hexStrToExactBin(w, drv.xMaskHex) : std::string(w, '0');
      std::string drvBits(w, '1');
      for (unsigned i = 0; i < w; ++i) {
        if (zb[i] == '1' && xb[i] == '0')
          drvBits[i] = '0';
      }
      return {val, ops_.mkConstBin(drvBits).term};
    }
    if (drv.kind == CoreExpr::Kind::Mux) {
      bitwuzla::Term cBool = ops_.toTruthBool(evalExpr(*drv.args[0]));
      TriVal tTri = evalTriDriver(*drv.args[1]);
      TriVal fTri = evalTriDriver(*drv.args[2]);
      return {ops_.iteBv(cBool, ops_.resize(tTri.val, w, false),
                         ops_.resize(fTri.val, w, false)),
              ops_.iteBv(cBool,
                         ops_.resize({tTri.driven, tTri.val.width, false}, w,
                                     false),
                         ops_.resize({fTri.driven, fTri.val.width, false}, w,
                                     false))
                  .term};
    }
    if (drv.kind == CoreExpr::Kind::Concat && !drv.args.empty()) {
      std::vector<BvVal> vParts;
      std::vector<BvVal> dParts;
      for (const auto &a : drv.args) {
        TriVal sub = evalTriDriver(*a);
        vParts.push_back(sub.val);
        dParts.push_back({sub.driven, sub.val.width, false});
      }
      BvVal cv = ops_.resize(ops_.concat(vParts), w, false);
      BvVal cd = ops_.resize(ops_.concat(dParts), w, false);
      return {cv, cd.term};
    }
    if (drv.kind == CoreExpr::Kind::Input && inoutPorts_.count(drv.name) > 0U) {
      BvVal val = ops_.resize(evalExpr(drv), w, false);
      BvVal oe = ops_.resize(inoutExtOe_.at(drv.name), w, false);
      return {val, oe.term};
    }
    return {ops_.resize(evalExpr(drv), w, false), ops_.mkAllOnesTerm(w)};
  }

  BvVal evalResolve(const CoreExpr &e) {
    unsigned w = std::max(1U, e.width);
    bitwuzla::Term ones = ops_.mkZero(w).term;
    bitwuzla::Term zeros = ops_.mkZero(w).term;
    for (const auto &a : e.args) {
      TriVal d = evalTriDriver(*a);
      BvVal dv = ops_.resize(d.val, w, false);
      BvVal dm = ops_.resize({d.driven, d.val.width, false}, w, false);
      ones = ops_.tm.mk_term(
          bitwuzla::Kind::BV_OR,
          {ones, ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {dm.term, dv.term})});
      zeros = ops_.tm.mk_term(
          bitwuzla::Kind::BV_OR,
          {zeros,
           ops_.tm.mk_term(bitwuzla::Kind::BV_AND,
                           {dm.term, ops_.tm.mk_term(bitwuzla::Kind::BV_NOT,
                                                     {dv.term})})});
    }
    bitwuzla::Term anyDrv =
        ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {ones, zeros});
    bitwuzla::Term conflict =
        ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {ones, zeros});
    bitwuzla::Term floatMask =
        ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {anyDrv});
    bitwuzla::Term undet =
        ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {floatMask, conflict});
    BvVal unk = ops_.mkFreshSym("core_res", w);
    bitwuzla::Term defOnes = ops_.tm.mk_term(
        bitwuzla::Kind::BV_AND,
        {ones, ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {conflict})});
    bitwuzla::Term unkPart =
        ops_.tm.mk_term(bitwuzla::Kind::BV_AND, {undet, unk.term});
    return {ops_.tm.mk_term(bitwuzla::Kind::BV_OR, {defOnes, unkPart}), w,
            false};
  }

  BvVal evalCoreSlice(const CoreExpr &e) {
    BvVal base = evalExpr(*e.args[0]);
    auto safeBit = [&](unsigned idx) -> BvVal {
      return (idx < base.width) ? ops_.extract(base, idx, idx)
                                : ops_.mkFreshSym("core_oob_sl", 1U);
    };
    if (e.msbIdx >= e.lsbIdx && e.msbIdx < base.width)
      return ops_.resize(ops_.extract(base, e.msbIdx, e.lsbIdx), e.width, false);
    std::vector<BvVal> bits;
    if (e.msbIdx >= e.lsbIdx) {
      for (unsigned idx = e.msbIdx;; --idx) {
        bits.push_back(safeBit(idx));
        if (idx == e.lsbIdx)
          break;
      }
    } else {
      for (unsigned idx = e.msbIdx; idx <= e.lsbIdx; ++idx)
        bits.push_back(safeBit(idx));
    }
    return ops_.resize(ops_.concat(bits), e.width, false);
  }

  BvVal evalCoreCmp(const CoreExpr &e) {
    BvVal lv = evalExpr(*e.args[0]);
    BvVal rv = evalExpr(*e.args[1]);
    unsigned cmpW = std::max(lv.width, rv.width);
    const std::string &p = e.opAttr;
    bool sgn = (p == "slt" || p == "sle" || p == "sgt" || p == "sge");
    lv = ops_.resize(lv, cmpW, sgn);
    rv = ops_.resize(rv, cmpW, sgn);
    bitwuzla::Kind k = bitwuzla::Kind::EQUAL;
    if (p == "ne")
      k = bitwuzla::Kind::DISTINCT;
    else if (p == "ult")
      k = bitwuzla::Kind::BV_ULT;
    else if (p == "ule")
      k = bitwuzla::Kind::BV_ULE;
    else if (p == "ugt")
      k = bitwuzla::Kind::BV_UGT;
    else if (p == "uge")
      k = bitwuzla::Kind::BV_UGE;
    else if (p == "slt")
      k = bitwuzla::Kind::BV_SLT;
    else if (p == "sle")
      k = bitwuzla::Kind::BV_SLE;
    else if (p == "sgt")
      k = bitwuzla::Kind::BV_SGT;
    else if (p == "sge")
      k = bitwuzla::Kind::BV_SGE;
    return ops_.resize(ops_.boolToBv1(ops_.tm.mk_term(k, {lv.term, rv.term})),
                       e.width, false);
  }

  static bitwuzla::Kind coreBinKind(CoreExpr::Kind k) {
    if (k == CoreExpr::Kind::Sub)
      return bitwuzla::Kind::BV_SUB;
    if (k == CoreExpr::Kind::Mul)
      return bitwuzla::Kind::BV_MUL;
    if (k == CoreExpr::Kind::And)
      return bitwuzla::Kind::BV_AND;
    if (k == CoreExpr::Kind::Or)
      return bitwuzla::Kind::BV_OR;
    if (k == CoreExpr::Kind::Xor)
      return bitwuzla::Kind::BV_XOR;
    return bitwuzla::Kind::BV_ADD;
  }

  BvVal evalCoreShift(const CoreExpr &e) {
    BvVal lv = evalExpr(*e.args[0]);
    BvVal rv = evalExpr(*e.args[1]);
    unsigned m = std::max({lv.width, rv.width, e.width});
    bool arith = (e.kind == CoreExpr::Kind::Shr) && e.isSigned;
    BvVal lx = ops_.resize(lv, m, arith);
    BvVal rx = ops_.resize(rv, m, false);
    bitwuzla::Kind sk =
        arith ? bitwuzla::Kind::BV_ASHR : bitwuzla::Kind::BV_SHR;
    if (e.kind == CoreExpr::Kind::Shl)
      sk = bitwuzla::Kind::BV_SHL;
    return ops_.resize({ops_.tm.mk_term(sk, {lx.term, rx.term}), m, false},
                       e.width, false);
  }

  BvVal evalCoreConcat(const CoreExpr &e) {
    std::vector<BvVal> parts;
    parts.reserve(e.args.size());
    for (const auto &a : e.args)
      parts.push_back(evalExpr(*a));
    return ops_.resize(ops_.concat(parts), e.width, false);
  }

  BvVal evalCoreMemRead(const CoreExpr &e) {
    const auto &meta = memMeta_.at(e.name);
    BvVal idx = ops_.resize(evalExpr(*e.args[0]), meta.addrW, false);
    BvVal word{ops_.tm.mk_term(bitwuzla::Kind::ARRAY_SELECT,
                               {memEnv_.at(e.name), idx.term}),
               meta.dataW, false};
    return ops_.resize(word, e.width, false);
  }

  BvVal evalCoreArithOrBitOp(const CoreExpr &e) {
    if (e.kind == CoreExpr::Kind::Not) {
      BvVal v = ops_.resize(evalExpr(*e.args[0]), e.width, false);
      return {ops_.tm.mk_term(bitwuzla::Kind::BV_NOT, {v.term}), e.width,
              false};
    }
    if (e.kind == CoreExpr::Kind::Shl || e.kind == CoreExpr::Kind::Shr)
      return evalCoreShift(e);
    BvVal lv = ops_.resize(evalExpr(*e.args[0]), e.width, false);
    BvVal rv = ops_.resize(evalExpr(*e.args[1]), e.width, false);
    return {ops_.tm.mk_term(coreBinKind(e.kind), {lv.term, rv.term}), e.width,
            false};
  }

  BvVal evalExprUncached(const CoreExpr &e) {
    switch (e.kind) {
    case CoreExpr::Kind::Const:
      return ops_.mkLitWithMasks(
          e.width, hexStrToExactBin(e.width, e.hexVal),
          e.hasZ ? hexStrToExactBin(e.width, e.zMaskHex) : "0",
          e.hasX ? hexStrToExactBin(e.width, e.xMaskHex) : "0");
    case CoreExpr::Kind::Input:
    case CoreExpr::Kind::Wire:
    case CoreExpr::Kind::Reg:
      return ops_.resize(sigEnv_.at(e.name), e.width, false);
    case CoreExpr::Kind::Resize:
      return ops_.resize(evalExpr(*e.args[0]), e.width, e.isSigned);
    case CoreExpr::Kind::Slice:
      return evalCoreSlice(e);
    case CoreExpr::Kind::BitSelect:
      return ops_.resize(
          ops_.dynBitSelect(evalExpr(*e.args[0]), evalExpr(*e.args[1])),
          e.width, false);
    case CoreExpr::Kind::Concat:
      return evalCoreConcat(e);
    case CoreExpr::Kind::Cmp:
      return evalCoreCmp(e);
    case CoreExpr::Kind::Reduce:
      return ops_.resize(ops_.reduceOp(e.opAttr, evalExpr(*e.args[0])), e.width,
                         false);
    case CoreExpr::Kind::Mux:
      return ops_.iteBv(ops_.toTruthBool(evalExpr(*e.args[0])),
                        ops_.resize(evalExpr(*e.args[1]), e.width, false),
                        ops_.resize(evalExpr(*e.args[2]), e.width, false));
    case CoreExpr::Kind::MemRead:
      return evalCoreMemRead(e);
    case CoreExpr::Kind::Resolve:
      return evalResolve(e);
    default:
      return evalCoreArithOrBitOp(e);
    }
  }

  const CoreModule &mod_;
  SmtOps &ops_;
  std::unordered_set<std::string> inoutPorts_;
  std::unordered_map<std::string, CoreMemInfo> memMeta_;
  std::unordered_map<std::string, BvVal> sigEnv_;
  std::unordered_map<std::string, BvVal> inoutExtOe_;
  std::unordered_map<std::string, BvVal> outEnv_;
  std::unordered_map<std::string, bitwuzla::Term> memEnv_;
  std::unordered_map<const CoreExpr *, BvVal> exprCache_;
};

// ============================================================================
// Cone-of-Influence, Register/Memory Matching, and Equivalence Driver
// ============================================================================

struct CoreCoiRefs {
  std::unordered_set<std::string> wires;
  std::unordered_set<std::string> regs;
  std::unordered_set<std::string> mems;
};

void collectCoreExprRefs(const CoreExpr &e, CoreCoiRefs &refs) {
  if (e.kind == CoreExpr::Kind::Wire)
    refs.wires.insert(e.name);
  else if (e.kind == CoreExpr::Kind::Reg)
    refs.regs.insert(e.name);
  else if (e.kind == CoreExpr::Kind::MemRead)
    refs.mems.insert(e.name);
  for (const auto &ch : e.args) {
    if (ch)
      collectCoreExprRefs(*ch, refs);
  }
}

void collectGuardedListRefs(const std::vector<CoreGuardedValue> &list,
                            CoreCoiRefs &refs) {
  for (const auto &gv : list) {
    if (gv.guard)
      collectCoreExprRefs(*gv.guard, refs);
    if (gv.value)
      collectCoreExprRefs(*gv.value, refs);
  }
}

bool isDisambiguatedSuffix(std::string_view svName, std::string_view coreName) {
  if (svName.size() <= coreName.size() + 1U)
    return false;
  if (svName.substr(0, coreName.size()) != coreName ||
      svName[coreName.size()] != '_') {
    return false;
  }
  std::string_view suffix = svName.substr(coreName.size() + 1U);
  return std::all_of(suffix.begin(), suffix.end(), [](char c) {
    return std::isdigit(static_cast<unsigned char>(c)) != 0;
  });
}

struct MatchedReg {
  const CoreReg *core = nullptr;
  std::string svName;
};

struct MatchedMem {
  const CoreMem *core = nullptr;
  std::string svName;
};

struct RegMatchPlan {
  std::vector<MatchedReg> surviving;
  std::vector<const CoreReg *> elidedActive;
  std::vector<const CoreReg *> elidedDead;
  std::vector<MatchedMem> memories;
};

std::string findMatchingSvReg(
    const CoreReg &cr, const std::vector<SVNetDecl> &svRegs,
    const std::unordered_set<std::string> &allCoreRegs,
    const std::unordered_set<std::string> &claimed) {
  for (const auto &sr : svRegs) {
    if (sr.name == cr.name && sr.width == cr.width &&
        claimed.count(sr.name) == 0U) {
      return sr.name;
    }
  }
  for (const auto &sr : svRegs) {
    if (sr.width == cr.width && claimed.count(sr.name) == 0U &&
        allCoreRegs.count(sr.name) == 0U &&
        isDisambiguatedSuffix(sr.name, cr.name)) {
      return sr.name;
    }
  }
  return "";
}

void collectMemoryWriteRefs(const CoreMem &cm, CoreCoiRefs &coi) {
  if (!cm.writes.empty())
    coi.mems.insert(cm.name);
  for (const auto &wr : cm.writes) {
    if (wr.guard)
      collectCoreExprRefs(*wr.guard, coi);
    if (wr.addr)
      collectCoreExprRefs(*wr.addr, coi);
    if (wr.data)
      collectCoreExprRefs(*wr.data, coi);
  }
}

void computeModuleCoi(const CoreModule &coreMod,
                      const std::vector<MatchedReg> &surviving,
                      const std::vector<const CoreReg *> &elided,
                      CoreCoiRefs &coi) {
  for (const auto &o : coreMod.outputs)
    collectGuardedListRefs(o.drives, coi);
  for (const auto &io : coreMod.inouts)
    collectGuardedListRefs(io.drives, coi);
  for (const auto &sr : surviving)
    collectGuardedListRefs(sr.core->writes, coi);
  for (const auto &cm : coreMod.memories)
    collectMemoryWriteRefs(cm, coi);

  size_t maxIter = coreMod.wires.size() + elided.size() + 1U;
  for (size_t iter = 0; iter < maxIter; ++iter) {
    size_t prevTotal = coi.wires.size() + coi.regs.size() + coi.mems.size();
    for (const auto &w : coreMod.wires) {
      if (coi.wires.count(w.name) > 0U)
        collectGuardedListRefs(w.drives, coi);
    }
    for (const auto *er : elided) {
      if (coi.regs.count(er->name) > 0U)
        collectGuardedListRefs(er->writes, coi);
    }
    if (coi.wires.size() + coi.regs.size() + coi.mems.size() == prevTotal)
      break;
  }
}

void matchRegistersAndMemories(const CoreModule &coreMod,
                               const SVModuleAst &svMod, RegMatchPlan &plan,
                               CoreCoiRefs &coi) {
  std::unordered_set<std::string> allCoreRegs;
  for (const auto &r : coreMod.registers)
    allCoreRegs.insert(r.name);

  std::unordered_set<std::string> claimedSvRegs;
  std::vector<const CoreReg *> elided;
  for (const auto &cr : coreMod.registers) {
    std::string chosen =
        findMatchingSvReg(cr, svMod.regs, allCoreRegs, claimedSvRegs);
    if (!chosen.empty()) {
      claimedSvRegs.insert(chosen);
      plan.surviving.push_back({&cr, std::move(chosen)});
    } else {
      elided.push_back(&cr);
    }
  }

  computeModuleCoi(coreMod, plan.surviving, elided, coi);
  for (const auto *er : elided) {
    if (coi.regs.count(er->name) > 0U)
      plan.elidedActive.push_back(er);
    else
      plan.elidedDead.push_back(er);
  }
}

std::string findMatchingSvMem(
    const CoreMem &cm, const std::vector<SVMemDecl> &svMems,
    const std::unordered_set<std::string> &allCoreMems,
    const std::unordered_set<std::string> &claimed) {
  for (const auto &sm : svMems) {
    if (sm.name == cm.name && sm.width == cm.width && sm.depth == cm.depth &&
        claimed.count(sm.name) == 0U) {
      return sm.name;
    }
  }
  for (const auto &sm : svMems) {
    if (sm.width == cm.width && sm.depth == cm.depth &&
        claimed.count(sm.name) == 0U && allCoreMems.count(sm.name) == 0U &&
        isDisambiguatedSuffix(sm.name, cm.name)) {
      return sm.name;
    }
  }
  return "";
}

bool matchMemoriesAgainstSv(const CoreModule &coreMod, const SVModuleAst &svMod,
                            const CoreCoiRefs &coi, RegMatchPlan &plan,
                            CodegenEquivResult &res) {
  std::unordered_set<std::string> allCoreMems;
  for (const auto &cm : coreMod.memories)
    allCoreMems.insert(cm.name);

  std::unordered_set<std::string> claimed;
  for (const auto &cm : coreMod.memories) {
    std::string chosen =
        findMatchingSvMem(cm, svMod.mems, allCoreMems, claimed);
    if (!chosen.empty()) {
      claimed.insert(chosen);
      plan.memories.push_back({&cm, std::move(chosen)});
    } else if (coi.mems.count(cm.name) > 0U) {
      DiagnosticEngine eng;
      eng.error("V6203", "verify", cm.loc,
                "active memory '" + cm.name +
                    "' is missing or has mismatched dimensions in generated SV");
      for (auto &d : eng.diags)
        res.diagnostics.push_back(std::move(d));
      res.mismatches.push_back(
          {"memory", cm.name, cm.width, "", "", "", "", {}});
      res.status = CodegenEquivStatus::NotEquivalent;
      return false;
    }
  }
  return true;
}

const char *dirName(CorePort::Dir d) {
  if (d == CorePort::Dir::Input)
    return "input";
  if (d == CorePort::Dir::Output)
    return "output";
  return "inout";
}

SourceLoc fallbackModuleLoc(const CoreModule &coreMod) {
  for (const auto &p : coreMod.ports) {
    if (!p.loc.file.empty())
      return p.loc;
  }
  for (const auto &r : coreMod.registers) {
    if (!r.loc.file.empty())
      return r.loc;
  }
  return {};
}

bool verifyPortsMatch(const CoreModule &coreMod, const SVModuleAst &svMod,
                      CodegenEquivResult &res) {
  std::unordered_map<std::string, const SVPortDecl *> svMap;
  for (const auto &sp : svMod.ports)
    svMap[sp.name] = &sp;

  DiagnosticEngine eng;
  for (const auto &cp : coreMod.ports) {
    auto it = svMap.find(cp.name);
    if (it == svMap.end()) {
      eng.error("V6201", "verify", cp.loc,
                "port '" + cp.name + "' missing in generated SV module '" +
                    svMod.name + "'");
      res.mismatches.push_back({"port", cp.name, cp.width, "", "", "", "", {}});
      continue;
    }
    const SVPortDecl *sp = it->second;
    if (sp->dir != cp.dir || sp->width != cp.width) {
      eng.error("V6201", "verify", cp.loc,
                "port '" + cp.name + "' mismatch between CoreIR (" +
                    dirName(cp.dir) + ", " + std::to_string(cp.width) +
                    ") and generated SV (" + dirName(sp->dir) + ", " +
                    std::to_string(sp->width) + ")");
      res.mismatches.push_back({"port", cp.name, cp.width, "", "", "", "", {}});
    }
  }
  std::unordered_set<std::string> corePortNames;
  for (const auto &cp : coreMod.ports)
    corePortNames.insert(cp.name);
  for (const auto &sp : svMod.ports) {
    if (corePortNames.count(sp.name) == 0U) {
      eng.error("V6201", "verify", fallbackModuleLoc(coreMod),
                "unexpected extra port '" + sp.name +
                    "' in generated SV module '" + svMod.name + "'");
      res.mismatches.push_back({"port", sp.name, sp.width, "", "", "", "", {}});
    }
  }
  if (!res.mismatches.empty()) {
    for (auto &d : eng.diags)
      res.diagnostics.push_back(std::move(d));
    res.status = CodegenEquivStatus::NotEquivalent;
    return false;
  }
  return true;
}

bool resolvesToModuleClock(
    const CoreModule &mod, const std::string &clkSig,
    const std::unordered_map<std::string, const CoreWire *> &wires) {
  if (clkSig.empty() || clkSig == mod.config.clockName)
    return true;
  std::string cur = clkSig;
  for (unsigned depth = 0; depth < 16U; ++depth) {
    auto it = wires.find(cur);
    if (it == wires.end() || it->second->drives.size() != 1U)
      return false;
    const auto &drv = it->second->drives.front();
    if (!drv.guard || !drv.value || drv.guard->kind != CoreExpr::Kind::Const ||
        drv.guard->hexVal != "1") {
      return false;
    }
    if (drv.value->kind == CoreExpr::Kind::Input)
      return drv.value->name == mod.config.clockName;
    if (drv.value->kind != CoreExpr::Kind::Wire)
      return false;
    cur = drv.value->name;
  }
  return false;
}

bool verifyModelableDomain(const CoreModule &coreMod, const SVModuleAst &svMod,
                           CodegenEquivResult &res) {
  DiagnosticEngine eng;
  if (!coreMod.externalInstances.empty() || svMod.hasSubmoduleInstances) {
    eng.warning("V6100", "verify", fallbackModuleLoc(coreMod),
                "external blackbox module instance has unmodeled behavior in "
                "SMT codegen translation validation");
    for (auto &d : eng.diags)
      res.diagnostics.push_back(std::move(d));
    res.status = CodegenEquivStatus::Inconclusive;
    return false;
  }
  std::unordered_map<std::string, const CoreWire *> wires;
  for (const auto &w : coreMod.wires)
    wires[w.name] = &w;
  for (const auto &r : coreMod.registers) {
    if (!resolvesToModuleClock(coreMod, r.clockSignal, wires)) {
      eng.warning("V6100", "verify", r.loc,
                  "derived/multi-clock domain '" + r.clockSignal +
                      "' is not modeled by single-clock codegen checker");
      for (auto &d : eng.diags)
        res.diagnostics.push_back(std::move(d));
      res.status = CodegenEquivStatus::Inconclusive;
      return false;
    }
  }
  for (const auto &m : coreMod.memories) {
    if (!resolvesToModuleClock(coreMod, m.clockSignal, wires)) {
      eng.warning("V6100", "verify", m.loc,
                  "derived/multi-clock domain '" + m.clockSignal +
                      "' is not modeled by single-clock codegen checker");
      for (auto &d : eng.diags)
        res.diagnostics.push_back(std::move(d));
      res.status = CodegenEquivStatus::Inconclusive;
      return false;
    }
  }
  return true;
}

struct WitnessBinding {
  std::string label;
  bitwuzla::Term term;
};

std::vector<std::pair<std::string, std::string>>
extractWitnessHex(bitwuzla::Bitwuzla &solver,
                  const std::vector<WitnessBinding> &bindings) {
  std::vector<std::pair<std::string, std::string>> out;
  out.reserve(bindings.size());
  for (const auto &wb : bindings) {
    std::string bin = solver.get_value(wb.term).value<std::string>(2);
    out.emplace_back(wb.label, "0x" + binToLowerHexString(bin));
  }
  return out;
}

struct MismatchReportSpec {
  const char *kind = "";
  std::string name;
  unsigned width = 1;
  SourceLoc loc;
  bitwuzla::Term coreTerm;
  bitwuzla::Term svTerm;
};

void recordBvMismatch(const MismatchReportSpec &spec,
                      bitwuzla::Bitwuzla &solver,
                      const std::vector<WitnessBinding> &witnesses,
                      CodegenEquivResult &res) {
  std::string cBin = solver.get_value(spec.coreTerm).value<std::string>(2);
  std::string sBin = solver.get_value(spec.svTerm).value<std::string>(2);
  std::string cHex = binToLowerHexString(cBin);
  std::string sHex = binToLowerHexString(sBin);

  CodegenMismatchEntry entry;
  entry.kind = spec.kind;
  entry.name = spec.name;
  entry.width = spec.width;
  entry.coreBin = std::move(cBin);
  entry.coreHex = cHex;
  entry.svBin = std::move(sBin);
  entry.svHex = sHex;
  entry.witnessHex = extractWitnessHex(solver, witnesses);
  res.mismatches.push_back(std::move(entry));

  DiagnosticEngine eng;
  const char *code = (std::string_view(spec.kind) == "output" ||
                      std::string_view(spec.kind) == "inout")
                         ? "V6202"
                         : "V6203";
  eng.error(code, "verify", spec.loc,
            std::string("generated SystemVerilog ") + spec.kind + " '" +
                spec.name + "' disagrees with CoreIR (core=0x" + cHex +
                ", sv=0x" + sHex + ")");
  for (auto &d : eng.diags)
    res.diagnostics.push_back(std::move(d));
  res.status = CodegenEquivStatus::NotEquivalent;
}

struct CodegenSolverCtx {
  const CoreModule &coreMod;
  const SVModuleAst &svMod;
  bitwuzla::TermManager tm;
  SmtOps ops;
  CoreModuleSmtModel core;
  SVModuleSmtModel sv;
  std::vector<WitnessBinding> witnesses;
  std::unordered_map<std::string, BvVal> inputSyms;
  std::unordered_map<std::string, BvVal> survRegSyms;
  std::unordered_map<std::string, bitwuzla::Term> memBaseSyms;

  CodegenSolverCtx(const CoreModule &cm, const SVModuleAst &sm)
      : coreMod(cm), svMod(sm), ops(tm), core(cm, ops), sv(sm, ops) {}
};

void bindPrimaryInputsAndState(const RegMatchPlan &plan,
                               CodegenSolverCtx &ctx) {
  for (const auto &p : ctx.coreMod.ports) {
    if (p.dir == CorePort::Dir::Input) {
      BvVal sym = ctx.ops.mkFreshSym("in_" + p.name, p.width);
      ctx.inputSyms[p.name] = sym;
      ctx.core.bindSignal(p.name, sym);
      ctx.sv.bindSignal(p.name, sym);
      ctx.witnesses.push_back({p.name, sym.term});
    } else if (p.dir == CorePort::Dir::Inout) {
      BvVal extVal = ctx.ops.mkFreshSym("io_ext_" + p.name, p.width);
      BvVal extOe = ctx.ops.mkFreshSym("io_oe_" + p.name, p.width);
      ctx.core.bindSignal(p.name, extVal);
      ctx.core.bindInoutExtOe(p.name, extOe);
      ctx.sv.bindSharedFloatSym(p.name, extVal);
    }
  }
  for (const auto &sr : plan.surviving) {
    BvVal sym = ctx.ops.mkFreshSym("reg_" + sr.core->name, sr.core->width);
    ctx.survRegSyms[sr.core->name] = sym;
    ctx.core.bindSignal(sr.core->name, sym);
    ctx.sv.bindSignal(sr.svName, sym);
    ctx.witnesses.push_back({sr.core->name, sym.term});
  }
  for (const auto *dr : plan.elidedDead) {
    BvVal sym = ctx.ops.mkFreshSym("dead_reg_" + dr->name, dr->width);
    ctx.core.bindSignal(dr->name, sym);
  }
  for (const auto &mm : plan.memories) {
    unsigned addrW = ceilLog2Depth(mm.core->depth);
    bitwuzla::Term arr =
        ctx.ops.mkFreshArray("mem_" + mm.core->name, addrW, mm.core->width);
    ctx.memBaseSyms[mm.core->name] = arr;
    ctx.core.bindMemory(mm.core->name, arr);
    ctx.sv.bindMemory(mm.svName, arr);
  }
  for (const auto &cm : ctx.coreMod.memories) {
    if (ctx.memBaseSyms.count(cm.name) == 0U) {
      bitwuzla::Term arr = ctx.ops.mkFreshArray(
          "dead_mem_" + cm.name, ceilLog2Depth(cm.depth), cm.width);
      ctx.core.bindMemory(cm.name, arr);
    }
  }
}

bool tryBindElidedActiveRegisters(
    const RegMatchPlan &plan, CodegenSolverCtx &ctx,
    std::vector<std::pair<const CoreReg *, BvVal>> &boundTargets,
    CodegenEquivResult &res) {
  for (const auto *er : plan.elidedActive) {
    if (!er->hasInit || er->initHasZ) {
      DiagnosticEngine eng;
      eng.error("V6203", "verify", er->loc,
                "active non-reset register '" + er->name +
                    "' missing in generated SV module '" + ctx.svMod.name +
                    "'");
      for (auto &d : eng.diags)
        res.diagnostics.push_back(std::move(d));
      res.mismatches.push_back(
          {"register", er->name, er->width, "", "", "", "", {}});
      res.status = CodegenEquivStatus::NotEquivalent;
      return false;
    }
    BvVal initVal = ctx.ops.mkConstHex(er->width, er->initHexVal);
    ctx.core.bindSignal(er->name, initVal);
    boundTargets.emplace_back(er, initVal);
  }
  return true;
}

bool verifyElidedRegistersInvariant(
    const RegMatchPlan &plan, CodegenSolverCtx &ctx,
    std::vector<std::pair<const CoreReg *, BvVal>> &elidedTargets,
    bitwuzla::Bitwuzla &solver, CodegenEquivResult &res) {
  for (auto &[er, targetVal] : elidedTargets) {
    auto [nextVal, defined] = ctx.core.computeRegNextAndDefined(*er);
    bitwuzla::Term bad = ctx.tm.mk_term(
        bitwuzla::Kind::AND,
        {defined,
         ctx.tm.mk_term(bitwuzla::Kind::DISTINCT,
                        {nextVal.term, targetVal.term})});
    if (solver.check_sat({bad}) != bitwuzla::Result::SAT) {
      ++res.checkedRegisters;
      continue;
    }

    // Check if firtool merged duplicate register `er` with an identical
    // surviving register of the same width and reset value.
    bool mergedOk = false;
    for (const auto &sr : plan.surviving) {
      if (sr.core->width != er->width || sr.core->hasInit != er->hasInit ||
          sr.core->hasReset != er->hasReset ||
          sr.core->initHexVal != er->initHexVal) {
        continue;
      }
      CodegenSolverCtx mergeCtx(ctx.coreMod, ctx.svMod);
      bindPrimaryInputsAndState(plan, mergeCtx);
      for (const auto &[otherEr, otherVal] : elidedTargets) {
        mergeCtx.core.bindSignal(
            otherEr->name,
            otherEr == er ? mergeCtx.survRegSyms.at(sr.core->name)
                          : mergeCtx.ops.mkConstHex(otherEr->width,
                                                    otherEr->initHexVal));
      }
      mergeCtx.core.evaluateWiresAndOutputs();
      auto [erNext, erDef] = mergeCtx.core.computeRegNextAndDefined(*er);
      auto [srNext, srDef] = mergeCtx.core.computeRegNextAndDefined(*sr.core);
      bitwuzla::Options mOpts;
      bitwuzla::Bitwuzla mSolver(mergeCtx.tm, mOpts);
      bitwuzla::Term diff = mergeCtx.tm.mk_term(
          bitwuzla::Kind::AND,
          {erDef, srDef,
           mergeCtx.tm.mk_term(bitwuzla::Kind::DISTINCT,
                               {erNext.term, srNext.term})});
      if (mSolver.check_sat({diff}) != bitwuzla::Result::SAT) {
        targetVal = ctx.survRegSyms.at(sr.core->name);
        ctx.core.bindSignal(er->name, targetVal);
        mergedOk = true;
        ++res.checkedRegisters;
        break;
      }
    }
    if (!mergedOk) {
      solver.check_sat({bad});
      recordBvMismatch({"const_register", er->name, er->width, er->loc,
                        nextVal.term, targetVal.term},
                       solver, ctx.witnesses, res);
      return false;
    }
  }
  return true;
}

std::string resolveEffectiveClockName(const CoreModule &coreMod) {
  for (const auto &p : coreMod.ports) {
    if (p.role == "clock" && p.width == 1U)
      return p.name;
  }
  return coreMod.config.clockName;
}

void populateClockProbeModel(const RegMatchPlan &plan,
                             const std::string &clkName,
                             const BvVal &fixedClkVal,
                             const CodegenSolverCtx &ctx,
                             SVModuleSmtModel &model) {
  for (const auto &[nm, sym] : ctx.inputSyms)
    model.bindSignal(nm, (nm == clkName) ? fixedClkVal : sym);
  for (const auto &sr : plan.surviving)
    model.bindSignal(sr.svName, ctx.survRegSyms.at(sr.core->name));
  for (const auto &mm : plan.memories)
    model.bindMemory(mm.svName, ctx.memBaseSyms.at(mm.core->name));
}

bool evaluateClockEdgeFire(const RegMatchPlan &plan, const SVSensItem &clkSens,
                           CodegenSolverCtx &ctx,
                           bitwuzla::Term &firesBoolOut) {
  std::string clkName = resolveEffectiveClockName(ctx.coreMod);
  if (ctx.inputSyms.count(clkName) == 0U) {
    firesBoolOut = ctx.tm.mk_false();
    return true;
  }
  SVModuleSmtModel svLow(ctx.svMod, ctx.ops);
  SVModuleSmtModel svHigh(ctx.svMod, ctx.ops);
  const bool rising = (ctx.coreMod.config.clockEdge == ClockEdge::Rising);
  populateClockProbeModel(plan, clkName,
                          ctx.ops.mkConstBin(rising ? "0" : "1"), ctx, svLow);
  populateClockProbeModel(plan, clkName,
                          ctx.ops.mkConstBin(rising ? "1" : "0"), ctx, svHigh);
  if (!svLow.evaluateCombinational() || !svHigh.evaluateCombinational())
    return false;
  unsigned sw = svLow.selfWidth(*clkSens.sig);
  bitwuzla::Term b0 = ctx.ops.toTruthBool(svLow.evalExpr(*clkSens.sig, sw));
  bitwuzla::Term b1 = ctx.ops.toTruthBool(svHigh.evalExpr(*clkSens.sig, sw));
  firesBoolOut = (clkSens.edge == SVEdgeKind::Posedge)
                     ? ctx.tm.mk_term(bitwuzla::Kind::AND,
                                      {ctx.tm.mk_term(bitwuzla::Kind::NOT, {b0}),
                                       b1})
                     : ctx.tm.mk_term(
                           bitwuzla::Kind::AND,
                           {b0, ctx.tm.mk_term(bitwuzla::Kind::NOT, {b1})});
  return true;
}

bool checkAsyncResetSensitivity(const MatchedReg &mr, const SVAlwaysBlock &ab,
                                CodegenSolverCtx &ctx,
                                bitwuzla::Bitwuzla &solver,
                                CodegenEquivResult &res) {
  const CoreReg &cr = *mr.core;
  const bool expectAsync =
      cr.hasInit && cr.hasReset &&
      ctx.coreMod.config.resetMode == ResetMode::Async &&
      ctx.inputSyms.count(
          cr.resetSignal.empty() ? ctx.coreMod.config.resetName
                                 : cr.resetSignal) > 0U;
  const bool hasSvAsync = ab.sens.size() >= 2U;
  if (expectAsync != hasSvAsync) {
    DiagnosticEngine eng;
    eng.error("V6203", "verify", cr.loc,
              "reset mode sensitivity mismatch on register '" + cr.name +
                  "' in generated SV");
    for (auto &d : eng.diags)
      res.diagnostics.push_back(std::move(d));
    res.mismatches.push_back(
        {"register", cr.name, cr.width, "", "", "", "", {}});
    res.status = CodegenEquivStatus::NotEquivalent;
    return false;
  }
  if (!expectAsync)
    return true;

  bitwuzla::Term svRstFire = ctx.tm.mk_false();
  for (size_t idx = 1U; idx < ab.sens.size(); ++idx) {
    unsigned sw = ctx.sv.selfWidth(*ab.sens[idx].sig);
    bitwuzla::Term sigTrue =
        ctx.ops.toTruthBool(ctx.sv.evalExpr(*ab.sens[idx].sig, sw));
    bitwuzla::Term trig =
        (ab.sens[idx].edge == SVEdgeKind::Posedge)
            ? sigTrue
            : ctx.tm.mk_term(bitwuzla::Kind::NOT, {sigTrue});
    svRstFire = ctx.tm.mk_term(bitwuzla::Kind::OR, {svRstFire, trig});
  }
  bitwuzla::Term coreRst = ctx.core.getResetActive(cr.resetSignal);
  bitwuzla::Term rstDiff =
      ctx.tm.mk_term(bitwuzla::Kind::DISTINCT, {coreRst, svRstFire});
  if (solver.check_sat({rstDiff}) == bitwuzla::Result::SAT) {
    recordBvMismatch({"register", cr.name, 1U, cr.loc,
                      ctx.ops.boolToBv1(coreRst).term,
                      ctx.ops.boolToBv1(svRstFire).term},
                     solver, ctx.witnesses, res);
    return false;
  }
  return true;
}

bool executeSvSequentialStep(const RegMatchPlan &plan, CodegenSolverCtx &ctx,
                             bitwuzla::Bitwuzla &solver, SVExecEnv &seqOut,
                             CodegenEquivResult &res) {
  for (const auto &sr : plan.surviving)
    seqOut.regNext[sr.svName] = ctx.survRegSyms.at(sr.core->name);
  for (const auto &mm : plan.memories)
    seqOut.memNext[mm.svName] = ctx.memBaseSyms.at(mm.core->name);

  std::unordered_map<std::string, const MatchedReg *> svToReg;
  for (const auto &sr : plan.surviving)
    svToReg[sr.svName] = &sr;

  for (const auto &ab : ctx.svMod.alwaysBlocks) {
    if (ab.isComb || ab.sens.empty())
      continue;
    std::unordered_set<std::string> writtenRegs;
    std::unordered_set<std::string> writtenMems;
    SVModuleSmtModel::collectWrittenTargets(*ab.body, writtenRegs, writtenMems);
    for (const auto &rName : writtenRegs) {
      auto it = svToReg.find(rName);
      if (it != svToReg.end() &&
          !checkAsyncResetSensitivity(*it->second, ab, ctx, solver, res)) {
        return false;
      }
    }

    bitwuzla::Term fires;
    if (!evaluateClockEdgeFire(plan, ab.sens[0], ctx, fires)) {
      res.status = CodegenEquivStatus::ParseError;
      res.errorMessage = "failed evaluating SV clock sensitivity";
      return false;
    }
    SVExecEnv stepEnv;
    stepEnv.regNext = seqOut.regNext;
    stepEnv.memNext = seqOut.memNext;
    ctx.sv.execStmt(*ab.body, stepEnv);
    if (ctx.sv.hasError()) {
      res.status = CodegenEquivStatus::ParseError;
      res.errorMessage = ctx.sv.error();
      return false;
    }
    for (const auto &[rn, nextVal] : stepEnv.regNext) {
      BvVal prev = seqOut.regNext.count(rn) > 0U ? seqOut.regNext.at(rn)
                                                 : ctx.sv.resolveNet(rn);
      seqOut.regNext[rn] = ctx.ops.iteBv(fires, nextVal, prev);
    }
    for (const auto &[mn, nextArr] : stepEnv.memNext) {
      bitwuzla::Term prev = seqOut.memNext.at(mn);
      seqOut.memNext[mn] =
          ctx.tm.mk_term(bitwuzla::Kind::ITE, {fires, nextArr, prev});
    }
  }
  return true;
}

bool checkOutputsAndInouts(CodegenSolverCtx &ctx, bitwuzla::Bitwuzla &solver,
                           CodegenEquivResult &res) {
  std::unordered_map<std::string, SourceLoc> portLocs;
  for (const auto &p : ctx.coreMod.ports)
    portLocs[p.name] = p.loc;

  // Bind top-level inout resolved nets consistently when driver masks agree
  for (const auto &io : ctx.coreMod.inouts) {
    auto [cOnes, cZeros] = ctx.core.computeInoutMasks(io);
    auto [sOnes, sZeros] = ctx.sv.computeInoutMasks(io.name, io.width);
    bitwuzla::Term bad = ctx.tm.mk_term(
        bitwuzla::Kind::OR,
        {ctx.tm.mk_term(bitwuzla::Kind::DISTINCT, {cOnes, sOnes}),
         ctx.tm.mk_term(bitwuzla::Kind::DISTINCT, {cZeros, sZeros})});
    if (solver.check_sat({bad}) == bitwuzla::Result::SAT) {
      bitwuzla::Term cTerm = cOnes;
      bitwuzla::Term sTerm = sOnes;
      if (solver.get_value(cOnes) == solver.get_value(sOnes)) {
        cTerm = cZeros;
        sTerm = sZeros;
      }
      recordBvMismatch({"inout", io.name, io.width, portLocs[io.name], cTerm,
                        sTerm},
                       solver, ctx.witnesses, res);
      return false;
    }
    std::string resWire = io.name + "__resolved";
    if (std::any_of(ctx.coreMod.wires.begin(), ctx.coreMod.wires.end(),
                    [&](const CoreWire &w) { return w.name == resWire; })) {
      solver.assert_formula(ctx.tm.mk_term(
          bitwuzla::Kind::EQUAL,
          {ctx.core.getSignal(resWire).term, ctx.sv.resolveNet(io.name).term}));
    }
    ++res.checkedOutputs;
  }

  for (const auto &o : ctx.coreMod.outputs) {
    BvVal cOut = ctx.core.getOutput(o.name);
    BvVal sOut =
        ctx.ops.resize(ctx.sv.resolveNet(o.name), o.width, false);
    bitwuzla::Term diff =
        ctx.tm.mk_term(bitwuzla::Kind::DISTINCT, {cOut.term, sOut.term});
    if (solver.check_sat({diff}) == bitwuzla::Result::SAT) {
      recordBvMismatch({"output", o.name, o.width,
                        portLocs.count(o.name) > 0U ? portLocs[o.name] : o.loc,
                        cOut.term, sOut.term},
                       solver, ctx.witnesses, res);
      return false;
    }
    ++res.checkedOutputs;
  }
  return true;
}

bool checkRegistersAndMemories(const RegMatchPlan &plan,
                               const SVExecEnv &svSeq, CodegenSolverCtx &ctx,
                               bitwuzla::Bitwuzla &solver,
                               CodegenEquivResult &res) {
  for (const auto &sr : plan.surviving) {
    auto [cNext, defined] = ctx.core.computeRegNextAndDefined(*sr.core);
    BvVal sNext = ctx.ops.resize(svSeq.regNext.at(sr.svName), sr.core->width,
                                 false);
    bitwuzla::Term bad = ctx.tm.mk_term(
        bitwuzla::Kind::AND,
        {defined,
         ctx.tm.mk_term(bitwuzla::Kind::DISTINCT, {cNext.term, sNext.term})});
    if (solver.check_sat({bad}) == bitwuzla::Result::SAT) {
      recordBvMismatch({"register", sr.core->name, sr.core->width,
                        sr.core->loc, cNext.term, sNext.term},
                       solver, ctx.witnesses, res);
      return false;
    }
    ++res.checkedRegisters;
  }

  for (const auto &mm : plan.memories) {
    const CoreMem &cm = *mm.core;
    unsigned addrW = ceilLog2Depth(cm.depth);
    BvVal probe = ctx.ops.mkFreshSym("mem_probe_" + cm.name, addrW);
    bitwuzla::Term probeInB =
        ctx.ops.makeInBoundsBool(probe, cm.depth, addrW);

    if (cm.hasInit) {
      bool anyInitZ =
          std::any_of(cm.initHasZVals.begin(), cm.initHasZVals.end(),
                      [](bool b) { return b; });
      if (!anyInitZ) {
        bitwuzla::Term initBase =
            ctx.ops.mkFreshArray("init_base_" + cm.name, addrW, cm.width);
        bitwuzla::Term cInit = ctx.core.computeMemInitArray(cm, initBase);
        SVExecEnv initEnv;
        initEnv.memVars[mm.svName] = initBase;
        initEnv.memNext[mm.svName] = initBase;
        for (const auto &ist : ctx.svMod.initialBlocks)
          ctx.sv.execStmt(*ist, initEnv);
        bitwuzla::Term sInit = initEnv.memNext.at(mm.svName);
        bitwuzla::Term cWord = ctx.tm.mk_term(bitwuzla::Kind::ARRAY_SELECT,
                                              {cInit, probe.term});
        bitwuzla::Term sWord = ctx.tm.mk_term(bitwuzla::Kind::ARRAY_SELECT,
                                              {sInit, probe.term});
        bitwuzla::Term initBad = ctx.tm.mk_term(
            bitwuzla::Kind::AND,
            {probeInB,
             ctx.tm.mk_term(bitwuzla::Kind::DISTINCT, {cWord, sWord})});
        if (solver.check_sat({initBad}) == bitwuzla::Result::SAT) {
          recordBvMismatch({"memory", cm.name, cm.width, cm.loc, cWord, sWord},
                           solver, ctx.witnesses, res);
          return false;
        }
      }
    }

    bitwuzla::Term cNextArr = ctx.core.computeMemNextArray(cm);
    bitwuzla::Term sNextArr = svSeq.memNext.at(mm.svName);
    bitwuzla::Term cSel = ctx.tm.mk_term(bitwuzla::Kind::ARRAY_SELECT,
                                         {cNextArr, probe.term});
    bitwuzla::Term sSel = ctx.tm.mk_term(bitwuzla::Kind::ARRAY_SELECT,
                                         {sNextArr, probe.term});
    bitwuzla::Term memBad = ctx.tm.mk_term(
        bitwuzla::Kind::AND,
        {probeInB, ctx.tm.mk_term(bitwuzla::Kind::DISTINCT, {cSel, sSel})});
    if (solver.check_sat({memBad}) == bitwuzla::Result::SAT) {
      ctx.witnesses.push_back({cm.name + "_addr", probe.term});
      recordBvMismatch({"memory", cm.name, cm.width, cm.loc, cSel, sSel},
                       solver, ctx.witnesses, res);
      return false;
    }
    ++res.checkedMemories;
  }
  return true;
}

void writeMismatchesJson(std::ostream &os,
                         const std::vector<CodegenMismatchEntry> &list) {
  os << "[";
  for (size_t i = 0; i < list.size(); ++i) {
    if (i > 0U)
      os << ",";
    const auto &m = list[i];
    os << "{"
       << "\"kind\":\"" << jsonEscape(m.kind) << "\","
       << "\"name\":\"" << jsonEscape(m.name) << "\","
       << "\"width\":" << m.width << ","
       << "\"core_bin\":\"" << jsonEscape(m.coreBin) << "\","
       << "\"core_hex\":\"" << jsonEscape(m.coreHex) << "\","
       << "\"sv_bin\":\"" << jsonEscape(m.svBin) << "\","
       << "\"sv_hex\":\"" << jsonEscape(m.svHex) << "\","
       << "\"witness\":{";
    for (size_t w = 0; w < m.witnessHex.size(); ++w) {
      if (w > 0U)
        os << ",";
      os << "\"" << jsonEscape(m.witnessHex[w].first) << "\":\""
         << jsonEscape(m.witnessHex[w].second) << "\"";
    }
    os << "}}";
  }
  os << "]";
}

} // namespace

const char *codegenEquivStatusToString(CodegenEquivStatus status) {
  switch (status) {
  case CodegenEquivStatus::Proved:
    return "PROVED";
  case CodegenEquivStatus::NotEquivalent:
    return "NOT_EQUIVALENT";
  case CodegenEquivStatus::Inconclusive:
    return "INCONCLUSIVE";
  case CodegenEquivStatus::ParseError:
    return "PARSE_ERROR";
  }
  return "PROVED";
}

// @req CLI-1.6-003
// @req CLI-1.6-004
// @req CLI-1.6-005
CodegenEquivResult checkCodegenEquivalence(const CoreModule &coreMod,
                                           std::string_view svText) {
  CodegenEquivResult res;
  res.moduleName = coreMod.name;
  res.backend = "smt";

  std::vector<SVTok> toks;
  std::string parseErr;
  if (!tokenizeSV(svText, toks, parseErr)) {
    res.status = CodegenEquivStatus::ParseError;
    res.errorMessage = parseErr;
    return res;
  }

  SVParser parser{toks, 0U, ""};
  std::vector<SVModuleAst> svMods;
  if (!parser.parseAllModules(svMods)) {
    res.status = CodegenEquivStatus::ParseError;
    res.errorMessage = parser.err;
    return res;
  }

  const SVModuleAst *targetSv = nullptr;
  for (const auto &m : svMods) {
    if (m.name == coreMod.name) {
      targetSv = &m;
      break;
    }
  }
  if (targetSv == nullptr) {
    DiagnosticEngine eng;
    eng.error("V6201", "verify", fallbackModuleLoc(coreMod),
              "module '" + coreMod.name +
                  "' not found in generated SystemVerilog");
    for (auto &d : eng.diags)
      res.diagnostics.push_back(std::move(d));
    res.status = CodegenEquivStatus::NotEquivalent;
    res.errorMessage = "module '" + coreMod.name + "' not found in SV";
    return res;
  }

  if (!verifyPortsMatch(coreMod, *targetSv, res) ||
      !verifyModelableDomain(coreMod, *targetSv, res)) {
    return res;
  }

  RegMatchPlan plan;
  CoreCoiRefs coi;
  matchRegistersAndMemories(coreMod, *targetSv, plan, coi);
  if (!matchMemoriesAgainstSv(coreMod, *targetSv, coi, plan, res))
    return res;

  CodegenSolverCtx ctx(coreMod, *targetSv);
  bindPrimaryInputsAndState(plan, ctx);

  std::vector<std::pair<const CoreReg *, BvVal>> elidedTargets;
  if (!tryBindElidedActiveRegisters(plan, ctx, elidedTargets, res))
    return res;

  ctx.core.evaluateWiresAndOutputs();
  if (!ctx.sv.evaluateCombinational()) {
    res.status = CodegenEquivStatus::ParseError;
    res.errorMessage = ctx.sv.error();
    return res;
  }

  bitwuzla::Options bOpts;
  bOpts.set(bitwuzla::Option::PRODUCE_MODELS, 1);
  bitwuzla::Bitwuzla solver(ctx.tm, bOpts);

  if (!verifyElidedRegistersInvariant(plan, ctx, elidedTargets, solver, res))
    return res;
  ctx.core.evaluateWiresAndOutputs();

  SVExecEnv svSeq;
  if (!executeSvSequentialStep(plan, ctx, solver, svSeq, res))
    return res;

  if (!checkOutputsAndInouts(ctx, solver, res) ||
      !checkRegistersAndMemories(plan, svSeq, ctx, solver, res)) {
    return res;
  }

  res.status = CodegenEquivStatus::Proved;
  return res;
}

std::string renderCodegenEquivResultJson(const CodegenEquivResult &res) {
  std::ostringstream os;
  os << "{"
     << "\"schema_version\":\"1.0\","
     << "\"mode\":\"codegen\","
     << "\"backend\":\"" << jsonEscape(res.backend) << "\","
     << "\"module\":\"" << jsonEscape(res.moduleName) << "\","
     << "\"passed\":" << (res.passed() ? "true" : "false") << ","
     << "\"status\":\"" << codegenEquivStatusToString(res.status) << "\","
     << "\"checked_outputs\":" << res.checkedOutputs << ","
     << "\"checked_registers\":" << res.checkedRegisters << ","
     << "\"checked_memories\":" << res.checkedMemories;
  if (!res.errorMessage.empty())
    os << ",\"error\":\"" << jsonEscape(res.errorMessage) << "\"";
  os << ",\"mismatches\":";
  writeMismatchesJson(os, res.mismatches);
  os << ",\"diagnostics\":" << diagnosticsToJson(res.diagnostics) << "}\n";
  return os.str();
}

std::string formatCodegenEquivSummaryLine(const char *toolPrefix,
                                          const CodegenEquivResult &res) {
  std::ostringstream os;
  os << toolPrefix << ": codegen equivalence check '" << res.moduleName
     << "' (backend=" << res.backend
     << "): " << codegenEquivStatusToString(res.status) << " (outputs="
     << res.checkedOutputs << ", registers=" << res.checkedRegisters;
  if (res.checkedMemories > 0U)
    os << ", memories=" << res.checkedMemories;
  os << ")\n";
  return os.str();
}

} // namespace nsx::verify
