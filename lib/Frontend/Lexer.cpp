// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Lexer.h"

#include "FrontendSupport.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Token.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nsx::fe {

namespace {

// All 271 reserved words from specs/reserved-words.csv (case-sensitive, sorted).
// @req NSX-A.2-004
constexpr std::array<const char *, 271> kReservedWords = {
    "accept_on", "alias", "alt", "always", "always_comb", "always_ff",
    "always_latch", "and", "any", "assert", "assign", "assume", "automatic",
    "before", "begin", "bind", "bins", "binsof", "bit", "break", "buf",
    "bufif0", "bufif1", "byte", "case", "casex", "casez", "cell", "chandle",
    "checker", "class", "clocking", "cmos", "config", "const", "constraint",
    "context", "continue", "cover", "covergroup", "coverpoint", "cross",
    "deassign", "declare", "default", "defparam", "design", "disable", "dist",
    "do", "edge", "else", "end", "endcase", "endchecker", "endclass",
    "endclocking", "endconfig", "endfunction", "endgenerate", "endgroup",
    "endinterface", "endmodule", "endpackage", "endprimitive", "endprogram",
    "endproperty", "endsequence", "endspecify", "endtable", "endtask", "enum",
    "event", "eventually", "expect", "export", "extends", "extern", "final",
    "finish", "first_match", "first_state", "for", "force", "foreach",
    "forever", "fork", "forkjoin", "func", "func_in", "func_out", "func_self",
    "function", "generate", "genvar", "global", "goto", "highz0", "highz1",
    "if", "iff", "ifnone", "ignore_bins", "illegal_bins", "implements",
    "implies", "import", "incdir", "include", "initial", "inout", "input",
    "inside", "instance", "int", "integer", "interconnect", "interface",
    "intersect", "invoke", "join", "join_any", "join_none", "label",
    "label_name", "large", "let", "liblist", "library", "local", "localparam",
    "logic", "longint", "macromodule", "matches", "medium", "mem", "modport",
    "module", "nand", "negedge", "nettype", "new", "nexttime", "nmos", "nor",
    "noshowcancelled", "not", "notif0", "notif1", "null", "or", "output",
    "package", "packed", "param_int", "param_str", "parameter", "pmos",
    "posedge", "primitive", "priority", "proc", "proc_name", "program",
    "property", "protected", "pull0", "pull1", "pulldown", "pullup",
    "pulsestyle_ondetect", "pulsestyle_onevent", "pure", "rand", "randc",
    "randcase", "randsequence", "rcmos", "real", "realtime", "ref", "reg",
    "reject_on", "release", "repeat", "restrict", "return", "rnmos", "rpmos",
    "rtran", "rtranif0", "rtranif1", "s_always", "s_eventually", "s_nexttime",
    "s_until", "s_until_with", "scalared", "seq", "sequence", "shortint",
    "shortreal", "showcancelled", "signed", "simulation", "small", "soft",
    "solve", "specify", "specparam", "state", "state_name", "static",
    "string", "strong", "strong0", "strong1", "struct", "super", "supply0",
    "supply1", "sync_accept_on", "sync_reject_on", "table", "tagged", "task",
    "this", "throughout", "time", "timeprecision", "timeunit", "tran",
    "tranif0", "tranif1", "tri", "tri0", "tri1", "triand", "trior", "trireg",
    "type", "typedef", "union", "unique", "unique0", "unsigned", "until",
    "until_with", "untyped", "use", "uwire", "var", "variable", "vectored",
    "virtual", "void", "wait", "wait_order", "wand", "weak", "weak0",
    "weak1", "while", "wildcard", "wire", "with", "within", "wor", "xnor",
    "xor",
};

struct KeywordEntry {
  std::string_view word;
  TokKind kind;
};

constexpr std::array<KeywordEntry, 37> kKeywords = {{
    {"declare", TokKind::KwDeclare},
    {"module", TokKind::KwModule},
    {"interface", TokKind::KwInterface},
    {"input", TokKind::KwInput},
    {"output", TokKind::KwOutput},
    {"wire", TokKind::KwWire},
    {"reg", TokKind::KwReg},
    {"if", TokKind::KwIf},
    {"else", TokKind::KwElse},
    {"alt", TokKind::KwAlt},
    {"any", TokKind::KwAny},
    {"mem", TokKind::KwMem},
    {"func_in", TokKind::KwFuncIn},
    {"func_out", TokKind::KwFuncOut},
    {"func_self", TokKind::KwFuncSelf},
    {"func", TokKind::KwFunc},
    {"return", TokKind::KwReturn},
    {"inout", TokKind::KwInout},
    {"struct", TokKind::KwStruct},
    {"param_int", TokKind::KwParamInt},
    {"param_str", TokKind::KwParamStr},
    {"simulation", TokKind::KwSimulation},
    {"seq", TokKind::KwSeq},
    {"while", TokKind::KwWhile},
    {"for", TokKind::KwFor},
    {"goto", TokKind::KwGoto},
    {"label_name", TokKind::KwLabelName},
    {"proc", TokKind::KwProc},
    {"proc_name", TokKind::KwProcName},
    {"finish", TokKind::KwFinish},
    {"invoke", TokKind::KwInvoke},
    {"state", TokKind::KwState},
    {"state_name", TokKind::KwStateName},
    {"first_state", TokKind::KwFirstState},
    {"integer", TokKind::KwInteger},
    {"variable", TokKind::KwVariable},
    {"generate", TokKind::KwGenerate},
}};

constexpr std::array<std::string_view, 16> kBuiltinUnderscores = {
    "_int",     "_real",    "_sqrt",     "_pow",      "_log10", "_display",
    "_write",   "_monitor", "_finish",   "_stop",     "_readmemb",
    "_readmemh", "_init",   "_delay",    "_time",     "_random",
};

struct TwoCharSym {
  unsigned char c0;
  unsigned char c1;
  TokKind kind;
  const char *text;
};

constexpr std::array<TwoCharSym, 14> kTwoCharSyms = {{
    {':', '=', TokKind::SyncAssign, ":="},
    {'+', '+', TokKind::PlusPlus, "++"},
    {'-', '-', TokKind::MinusMinus, "--"},
    {'~', '&', TokKind::TildeAmp, "~&"},
    {'~', '^', TokKind::TildeCaret, "~^"},
    {'~', '|', TokKind::TildePipe, "~|"},
    {'&', '&', TokKind::AndAnd, "&&"},
    {'|', '|', TokKind::OrOr, "||"},
    {'=', '=', TokKind::EqEq, "=="},
    {'!', '=', TokKind::BangEq, "!="},
    {'<', '=', TokKind::LtEq, "<="},
    {'>', '=', TokKind::GtEq, ">="},
    {'<', '<', TokKind::Shl, "<<"},
    {'>', '>', TokKind::Shr, ">>"},
}};

struct OneCharSym {
  unsigned char c0;
  TokKind kind;
  const char *text;
};

constexpr std::array<OneCharSym, 25> kOneCharSyms = {{
    {'{', TokKind::LBrace, "{"},       {'}', TokKind::RBrace, "}"},
    {'(', TokKind::LParen, "("},       {')', TokKind::RParen, ")"},
    {'[', TokKind::LBracket, "["},     {']', TokKind::RBracket, "]"},
    {',', TokKind::Comma, ","},        {';', TokKind::Semicolon, ";"},
    {':', TokKind::Colon, ":"},        {'.', TokKind::Dot, "."},
    {'=', TokKind::Assign, "="},       {'+', TokKind::Plus, "+"},
    {'-', TokKind::Minus, "-"},        {'*', TokKind::Star, "*"},
    {'/', TokKind::Slash, "/"},        {'%', TokKind::Percent, "%"},
    {'\'', TokKind::Apostrophe, "'"},  {'#', TokKind::Hash, "#"},
    {'!', TokKind::Bang, "!"},         {'~', TokKind::Tilde, "~"},
    {'&', TokKind::Amp, "&"},          {'^', TokKind::Caret, "^"},
    {'|', TokKind::Pipe, "|"},         {'<', TokKind::Lt, "<"},
    {'>', TokKind::Gt, ">"},
}};

constexpr std::array<KeywordEntry, 7> kEdition11Keywords = {{
    {"enum", TokKind::KwEnum},
    {"match", TokKind::KwMatch},
    {"const", TokKind::KwConst},
    {"pub", TokKind::KwPub},
    {"in", TokKind::KwIn},
    {"import", TokKind::KwImport},
    {"bit", TokKind::KwBit},
}};

std::optional<TokKind> lookupKeywordKind(std::string_view ident) {
  for (const auto &entry : kKeywords) {
    if (entry.word == ident)
      return entry.kind;
  }
  return std::nullopt;
}

std::optional<TokKind> lookupEdition11KeywordKind(std::string_view ident) {
  for (const auto &entry : kEdition11Keywords) {
    if (entry.word == ident)
      return entry.kind;
  }
  return std::nullopt;
}

bool isBuiltinUnderscore(std::string_view word, LanguageEdition edition) {
  if (edition == LanguageEdition::V1_1 &&
      (word == "_widthof" || word == "_clog2")) {
    return true;
  }
  return std::find(kBuiltinUnderscores.begin(), kBuiltinUnderscores.end(),
                   word) != kBuiltinUnderscores.end();
}

bool hasUtf8Bom(const std::string &src) {
  return src.size() >= 3 && static_cast<unsigned char>(src[0]) == 0xEF &&
         static_cast<unsigned char>(src[1]) == 0xBB &&
         static_cast<unsigned char>(src[2]) == 0xBF;
}

struct Utf8LeadInfo {
  size_t len;
  uint32_t cp;
  uint32_t minCp;
};

std::optional<Utf8LeadInfo> decodeUtf8Lead(unsigned char b0) {
  if ((b0 & 0xE0U) == 0xC0U)
    return Utf8LeadInfo{2, static_cast<uint32_t>(b0 & 0x1FU), 0x80U};
  if ((b0 & 0xF0U) == 0xE0U)
    return Utf8LeadInfo{3, static_cast<uint32_t>(b0 & 0x0FU), 0x800U};
  if ((b0 & 0xF8U) == 0xF0U)
    return Utf8LeadInfo{4, static_cast<uint32_t>(b0 & 0x07U), 0x10000U};
  return std::nullopt;
}

bool isValidUnicodeCodepoint(uint32_t cp, uint32_t minCp) {
  return cp >= minCp && cp <= 0x10FFFFU && (cp < 0xD800U || cp > 0xDFFFU);
}

bool validateMultiByteUtf8(const std::string &src, size_t pos,
                           const SourceLoc &errLoc, DiagnosticEngine &diag,
                           size_t &lenOut) {
  auto b0 = static_cast<unsigned char>(src[pos]);
  auto lead = decodeUtf8Lead(b0);
  if (!lead) {
    diag.error("E1001", "lex", errLoc, "invalid UTF-8 leading byte",
               "NSX-1.1-017");
    return false;
  }
  if (pos + lead->len > src.size()) {
    diag.error("E1001", "lex", errLoc, "truncated UTF-8 sequence",
               "NSX-1.1-017");
    return false;
  }
  uint32_t cp = lead->cp;
  for (size_t k = 1; k < lead->len; ++k) {
    auto bk = static_cast<unsigned char>(src[pos + k]);
    if ((bk & 0xC0U) != 0x80U) {
      diag.error("E1001", "lex", errLoc, "invalid UTF-8 continuation byte",
                 "NSX-1.1-017");
      return false;
    }
    cp = (cp << 6U) | static_cast<uint32_t>(bk & 0x3FU);
  }
  if (!isValidUnicodeCodepoint(cp, lead->minCp)) {
    diag.error("E1001", "lex", errLoc, "invalid Unicode codepoint in source",
               "NSX-1.1-017");
    return false;
  }
  lenOut = lead->len;
  return true;
}

// @req NSX-1.1-017
// @req NSX-1.1-018
bool isValidUtf8(const std::string &src, const std::string &filename,
                 DiagnosticEngine &diag) {
  size_t i = hasUtf8Bom(src) ? 3 : 0;
  int line = 1;
  int col = 1;
  while (i < src.size()) {
    auto b0 = static_cast<unsigned char>(src[i]);
    if (b0 == '\r') {
      ++i;
      if (i < src.size() && src[i] == '\n')
        ++i;
      ++line;
      col = 1;
      continue;
    }
    if (b0 == '\n') {
      ++i;
      ++line;
      col = 1;
      continue;
    }
    if (b0 < 0x80U) {
      ++i;
      ++col;
      continue;
    }
    size_t len = 0;
    if (!validateMultiByteUtf8(src, i, {filename, line, col}, diag, len))
      return false;
    i += len;
    ++col;
  }
  return true;
}

class Scanner {
public:
  Scanner(const std::string &filename, const std::string &src,
          DiagnosticEngine &diag, std::vector<std::string> &reqIds,
          CompatMode compatMode, LanguageEdition edition)
      : filename_(filename), src_(src), diag_(diag), reqIds_(reqIds),
        compatMode_(compatMode), edition_(edition) {
    // @req NSX-8.1-001
    if (edition_ == LanguageEdition::V1_1)
      addReq("NSX-8.1-001");
    // @req NSX-1.1-018
    if (hasUtf8Bom(src_)) {
      pos_ = 3;
      addReq("NSX-1.1-018");
    }
  }

  std::vector<Token> run() {
    std::vector<Token> tokens;
    // @req EBNF-099

    while (!atEnd()) {
      skipTrivia();
      if (atEnd())
        break;
      scanNextToken(tokens);
    }

    // @req NSX-A.2-001
    addReq("EBNF-099");
    addReq("NSX-A.2-001");
    SourceLoc eofLoc = loc();
    tokens.push_back(Token{TokKind::Eof, "", spanFrom(eofLoc)});
    return tokens;
  }

private:
  const std::string &filename_;
  const std::string &src_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
  CompatMode compatMode_ = CompatMode::Strict;
  LanguageEdition edition_ = LanguageEdition::V1_0;
  size_t pos_ = 0;
  int line_ = 1;
  int col_ = 1;
  bool seenWs_ = false;
  bool seenLineComment_ = false;
  bool seenBlockComment_ = false;
  bool seenNestedBlockComment_ = false;
  bool seenIdentStart_ = false;
  bool seenIdentCont_ = false;
  bool seenIdentRule_ = false;
  bool seenCaseSensitiveIdent_ = false;
  bool seenLongestMatch_ = false;
  bool seenUInt_ = false;

  void addReqOnce(bool &flag, const char *id) {
    if (!flag) {
      flag = true;
      reqIds_.emplace_back(id);
    }
  }

  struct SavedPos {
    size_t pos;
    int line;
    int col;
  };

  SavedPos save() const { return {pos_, line_, col_}; }
  void restore(SavedPos s) {
    pos_ = s.pos;
    line_ = s.line;
    col_ = s.col;
  }

  void addReq(const char *id) { reqIds_.emplace_back(id); }
  bool atEnd() const { return pos_ >= src_.size(); }
  unsigned char peekByte(size_t off = 0) const {
    return pos_ + off < src_.size()
               ? static_cast<unsigned char>(src_[pos_ + off])
               : 0;
  }
  SourceLoc loc() const { return {filename_, line_, col_}; }
  SourceLoc spanFrom(const SourceLoc &start) const {
    return {start.file, start.line, start.column, line_, col_};
  }

  static bool isAsciiAlpha(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  }
  static bool isDigit(unsigned char c) { return c >= '0' && c <= '9'; }
  static bool isIdentCont(unsigned char c) {
    return isAsciiAlpha(c) || isDigit(c) || c == '_';
  }
  static bool isWs(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\f' || c == '\r' || c == '\n';
  }

  static int parseBasedRadix(unsigned char rch) {
    if (rch == 'b' || rch == 'B')
      return 2;
    if (rch == 'o' || rch == 'O')
      return 8;
    if (rch == 'd' || rch == 'D')
      return 10;
    if (rch == 'h' || rch == 'H')
      return 16;
    return 0;
  }

  static int parseZeroPrefixRadix(unsigned char rch) {
    if (rch == 'b' || rch == 'B')
      return 2;
    if (rch == 'o' || rch == 'O')
      return 8;
    if (rch == 'x' || rch == 'X')
      return 16;
    return 0;
  }

  static unsigned radixBitsPerDigit(int radix) {
    switch (radix) {
    case 2:
      return 1;
    case 8:
      return 3;
    case 16:
      return 4;
    default:
      return 0;
    }
  }

  static uint64_t parseClampedWidth(const std::string &uintStr) {
    uint64_t widthVal = 0;
    for (char c : uintStr) {
      widthVal = (widthVal * 10ULL) + static_cast<uint64_t>(c - '0');
      if (widthVal > 65536ULL)
        break;
    }
    return widthVal;
  }

  unsigned char advanceByte() {
    auto c = static_cast<unsigned char>(src_[pos_++]);
    if (c == '\r') {
      if (!atEnd() && src_[pos_] == '\n')
        ++pos_;
      ++line_;
      col_ = 1;
    } else if (c == '\n') {
      ++line_;
      col_ = 1;
    } else if ((c & 0xC0U) != 0x80U) {
      ++col_;
    }
    return c;
  }

  void consumeUtf8Char() {
    if (atEnd())
      return;
    advanceByte();
    while (!atEnd() && (peekByte() & 0xC0U) == 0x80U)
      ++pos_;
  }

  void consumeInvalidTail() {
    while (!atEnd()) {
      unsigned char c = peekByte();
      if (isWs(c) || c == ';' || c == ',' || c == ')' || c == '}' ||
          c == ']')
        break;
      consumeUtf8Char();
    }
  }

  void scanNextToken(std::vector<Token> &tokens) {
    SourceLoc tokLoc = loc();
    unsigned char ch = peekByte();

    // @req EBNF-083
    // @req NSX-1.1-001
    // @req NSX-1.1-019
    if (isAsciiAlpha(ch)) {
      if (auto tok = scanAlphaToken(tokLoc))
        tokens.push_back(std::move(*tok));
      return;
    }

    // Leading underscore identifier (_a, _display): built-in / reserved prefix
    if (ch == '_') {
      if (auto tok = scanUnderscoreToken(tokLoc))
        tokens.push_back(std::move(*tok));
      return;
    }

    // Numbers: UINT or BITS or width casts UINT'( / UINT#(
    if (isDigit(ch)) {
      Token numTok = scanNumber(tokLoc);
      if (numTok.kind != TokKind::Eof)
        tokens.push_back(std::move(numTok));
      return;
    }

    // Double-quoted string literal
    // @req NSX-1.1-012
    if (ch == '"') {
      if (auto tok = scanStringLiteral(tokLoc))
        tokens.push_back(std::move(*tok));
      return;
    }

    // Multi-char and single-char punctuation/operators
    if (auto symTok = scanSymbol(tokLoc)) {
      tokens.push_back(std::move(*symTok));
      return;
    }

    // Non-ASCII identifier or unrecognized char
    addReq("NSX-A.2-002");
    consumeUtf8Char();
    diag_.error("E1002", "lex", spanFrom(tokLoc),
                "unexpected character outside comment", "NSX-A.2-002");
  }

  std::optional<Token> scanNamedBitsLiteral(const std::string &ident,
                                            const SourceLoc &tokLoc) {
    // @req EBNF-098
    // @req NSX-2.1-023
    addReq("EBNF-098");
    addReq("NSX-2.1-023");
    advanceByte(); // '\''
    unsigned char rch = advanceByte();
    int radix = parseBasedRadix(rch);
    std::string digits;
    if (!scanBasedDigits(radix, digits))
      return std::nullopt;
    Token nbt;
    nbt.kind = TokKind::NamedBitsLit;
    nbt.text.reserve(ident.size() + 2 + digits.size());
    nbt.text = ident;
    nbt.text.push_back('\'');
    nbt.text.push_back(static_cast<char>(rch));
    nbt.text.append(digits);
    nbt.loc = spanFrom(tokLoc);
    nbt.namedWidthIdent = ident;
    nbt.namedRadix = radix;
    nbt.namedDigits = digits;
    if (digits.find('?') != std::string::npos) {
      nbt.hasWildcardQ = true;
      addReq("NSX-8.1-005");
      addReq("EBNF-108");
    }
    return nbt;
  }

  std::optional<Token> classifyIdentifier(const std::string &ident,
                                          const SourceLoc &tokLoc) {
    if (auto kwKind = lookupKeywordKind(ident))
      return Token{*kwKind, ident, spanFrom(tokLoc)};
    if (edition_ == LanguageEdition::V1_1) {
      // @req NSX-8.1-001
      // @req NSX-8.1-002
      if (auto kw11 = lookupEdition11KeywordKind(ident)) {
        if (ident == "match" || ident == "pub" || ident == "in")
          addReq("NSX-8.1-002");
        return Token{*kw11, ident, spanFrom(tokLoc)};
      }
    }

    const bool isReserved = (compatMode_ == CompatMode::Nsl)
                                ? isNslReservedWord40(ident)
                                : isReservedWord271(ident);
    if (isReserved) {
      // @req NSX-1.1-006
      // @req NSX-1.1-020
      // @req NSX-A.1-002
      addReq("NSX-1.1-006");
      addReq("NSX-1.1-020");
      addReq("NSX-A.2-004");
      addReq("NSX-A.1-002");
      return Token{TokKind::ReservedUnsupported, ident, spanFrom(tokLoc)};
    }

    if (!atEnd() && peekByte() == '\'' && isBasedRadixTailAt(1))
      return scanNamedBitsLiteral(ident, tokLoc);

    // @req NSX-1.1-003
    addReqOnce(seenCaseSensitiveIdent_, "NSX-1.1-003");
    return Token{TokKind::Ident, ident, spanFrom(tokLoc)};
  }

  static std::string collapseDoubleUnderscores(const std::string &ident) {
    std::string out;
    out.reserve(ident.size());
    for (char c : ident) {
      if (c == '_' && !out.empty() && out.back() == '_')
        continue;
      out.push_back(c);
    }
    return out;
  }

  std::optional<Token> scanAlphaToken(const SourceLoc &tokLoc) {
    addReqOnce(seenIdentStart_, "NSX-1.1-001");
    addReqOnce(seenIdentStart_, "EBNF-083");
    std::string ident;
    // @req NSX-1.1-002
    while (!atEnd() && isIdentCont(peekByte())) {
      ident.push_back(static_cast<char>(advanceByte()));
    }
    if (ident.size() > 1) {
      addReqOnce(seenIdentCont_, "NSX-1.1-002");
      addReqOnce(seenLongestMatch_, "NSX-1.1-019");
    }
    // Check adjacent non-ASCII byte (e.g. a名)
    if (!atEnd() && (peekByte() >= 0x80U || peekByte() == '$')) {
      SourceLoc badCharLoc = loc();
      consumeInvalidTail();
      diag_.error("E1002", "lex", spanFrom(badCharLoc),
                  "invalid character in identifier '" + ident + "'",
                  "NSX-A.2-002");
      return std::nullopt;
    }
    // @req NSX-1.1-005
    // @req NSX-A.2-003
    if (ident.find("__") != std::string::npos) {
      addReq("NSX-1.1-005");
      addReq("NSX-A.2-003");
      SourceLoc idSpan = spanFrom(tokLoc);
      std::string suggested = collapseDoubleUnderscores(ident);
      std::vector<FixItEdit> fixits;
      if (!suggested.empty() && !isReservedWord271(suggested)) {
        fixits.push_back(FixItEdit::replace(
            idSpan, suggested, "replace consecutive '__' with '_'"));
      }
      diag_.error("E1003", "lex", idSpan,
                  "identifier '" + ident + "' must not contain '__'",
                  "NSX-1.1-005", std::move(fixits));
      return std::nullopt;
    }
    // @req NSX-A.2-002
    addReqOnce(seenIdentRule_, "NSX-A.2-002");
    return classifyIdentifier(ident, tokLoc);
  }

  std::optional<Token> scanUnderscoreToken(const SourceLoc &tokLoc) {
    std::string word;
    while (!atEnd() && isIdentCont(peekByte())) {
      word.push_back(static_cast<char>(advanceByte()));
    }
    if (edition_ == LanguageEdition::V1_1 && word == "_" &&
        (atEnd() || (peekByte() < 0x80U && peekByte() != '$'))) {
      // @req NSX-8.1-004
      addReq("NSX-8.1-004");
      return Token{TokKind::Underscore, "_", spanFrom(tokLoc)};
    }
    if (isBuiltinUnderscore(word, edition_) &&
        (atEnd() || (peekByte() < 0x80U && peekByte() != '$'))) {
      // @req NSX-1.1-007
      addReq("NSX-1.1-007");
      return Token{TokKind::BuiltinIdent, word, spanFrom(tokLoc)};
    }
    // @req NSX-1.1-004
    // @req NSX-A.2-006
    addReq("NSX-1.1-004");
    addReq("NSX-A.2-006");
    diag_.error("E1004", "lex", spanFrom(tokLoc),
                "identifier '" + word + "' cannot start with '_'",
                "NSX-1.1-004");
    return std::nullopt;
  }

  bool consumeStringEscape(std::string &strVal) {
    advanceByte(); // consume '\\'
    if (atEnd() || peekByte() == '\n' || peekByte() == '\r')
      return false;
    unsigned char esc = advanceByte();
    if (esc == 'n')
      strVal.push_back('\n');
    else if (esc == 't')
      strVal.push_back('\t');
    else
      strVal.push_back(static_cast<char>(esc));
    return true;
  }

  std::optional<Token> scanStringLiteral(const SourceLoc &tokLoc) {
    addReq("NSX-1.1-012");
    advanceByte(); // consume opening "
    std::string strVal;
    bool closed = false;
    while (!atEnd()) {
      unsigned char c = peekByte();
      if (c == '"') {
        advanceByte();
        closed = true;
        break;
      }
      if (c == '\n' || c == '\r')
        break;
      if (c == '\\') {
        if (!consumeStringEscape(strVal))
          break;
        continue;
      }
      strVal.push_back(static_cast<char>(advanceByte()));
    }
    if (!closed) {
      diag_.error("E1002", "lex", spanFrom(tokLoc),
                  "unterminated string literal", "NSX-1.1-012");
      return std::nullopt;
    }
    return Token{TokKind::StringLit, strVal, spanFrom(tokLoc)};
  }

  // @req NSX-1.1-010
  // @req NSX-1.1-011
  bool skipBlockComment() {
    SourceLoc startLoc = loc();
    addReqOnce(seenBlockComment_, "NSX-1.1-010");
    advanceByte(); // /
    advanceByte(); // *
    SourceLoc openSpan = spanFrom(startLoc);
    while (!atEnd()) {
      if (peekByte() == '/' && peekByte(1) == '*') {
        addReqOnce(seenNestedBlockComment_, "NSX-1.1-011");
      }
      if (peekByte() == '*' && peekByte(1) == '/') {
        advanceByte();
        advanceByte();
        return true;
      }
      consumeUtf8Char();
    }
    diag_.error("E1005", "lex", openSpan, "unterminated block comment",
                "NSX-1.1-010");
    return false;
  }

  void skipTrivia() {
    while (!atEnd()) {
      unsigned char c = peekByte();
      if (isWs(c)) {
        // @req NSX-1.1-008
        // @req NSX-A.2-013
        addReqOnce(seenWs_, "NSX-1.1-008");
        addReqOnce(seenWs_, "NSX-A.2-013");
        advanceByte();
        continue;
      }
      if (c == '/' && peekByte(1) == '/') {
        // @req NSX-1.1-009
        addReqOnce(seenLineComment_, "NSX-1.1-009");
        advanceByte();
        advanceByte();
        while (!atEnd() && peekByte() != '\n' && peekByte() != '\r')
          consumeUtf8Char();
        continue;
      }
      if (c == '/' && peekByte(1) == '*') {
        if (!skipBlockComment())
          return;
        continue;
      }
      break;
    }
  }

  bool isValidRadixDigit(unsigned char c, int radix) const {
    if (edition_ == LanguageEdition::V1_1 &&
        (radix == 2 || radix == 8 || radix == 16) && c == '?')
      return true;
    if (radix == 2)
      return c == '0' || c == '1' || c == 'z' || c == 'Z';
    if (radix == 8)
      return (c >= '0' && c <= '7') || c == 'z' || c == 'Z';
    if (radix == 10)
      return (c >= '0' && c <= '9');
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F') || c == 'z' || c == 'Z';
  }

  bool skipAdjacentBlockComments() {
    while (!atEnd() && peekByte() == '/' && peekByte(1) == '*') {
      if (!skipBlockComment())
        return false;
    }
    return true;
  }

  bool consumeBasedUnderscore(int radix, bool consumeTailOnError) {
    advanceByte(); // '_'
    if (!skipAdjacentBlockComments())
      return false;
    if (atEnd() || !isValidRadixDigit(peekByte(), radix)) {
      diag_.error("E1006", "lex", loc(),
                  "expected digit after '_' in based literal");
      if (consumeTailOnError)
        consumeInvalidTail();
      return false;
    }
    return true;
  }

  enum class BasedDigitStep { Continue, Stop, Error };

  BasedDigitStep scanBasedBlockComment(int radix) {
    SavedPos beforeComment = save();
    if (!skipBlockComment())
      return BasedDigitStep::Error;
    if (atEnd() ||
        (peekByte() != '_' && !isValidRadixDigit(peekByte(), radix))) {
      // Comment is not followed by digits: leave it as outer trivia after literal.
      restore(beforeComment);
      return BasedDigitStep::Stop;
    }
    addReq("NSX-A.2-014");
    if (peekByte() == '_' &&
        !consumeBasedUnderscore(radix, /*consumeTailOnError=*/false)) {
      return BasedDigitStep::Error;
    }
    return BasedDigitStep::Continue;
  }

  void reportInvalidRadixDigit(unsigned char c) {
    // @req NSX-2.1-017
    addReq("NSX-2.1-017");
    addReq("NSX-A.2-010");
    if (c == 'x' || c == 'X' || c == 'u' || c == 'U') {
      // @req NSX-2.1-007
      addReq("NSX-2.1-007");
    }
    diag_.error("E1006", "lex", loc(), "digit not valid for literal radix");
    consumeInvalidTail();
  }

  BasedDigitStep scanNextBasedChunk(int radix, std::string &digitsOut) {
    unsigned char c = peekByte();
    if (isValidRadixDigit(c, radix)) {
      digitsOut.push_back(static_cast<char>(advanceByte()));
      return BasedDigitStep::Continue;
    }
    if (c == '_') {
      // @req NSX-2.1-016
      addReq("NSX-2.1-016");
      addReq("NSX-A.2-009");
      return consumeBasedUnderscore(radix, /*consumeTailOnError=*/true)
                 ? BasedDigitStep::Continue
                 : BasedDigitStep::Error;
    }
    if (c == '/' && peekByte(1) == '*')
      return scanBasedBlockComment(radix);
    if (c == '?' && edition_ == LanguageEdition::V1_1) {
      addReq("NSX-8.1-005");
      diag_.error("E1006", "lex", loc(),
                  "wildcard '?' is only permitted in binary, octal, or hex "
                  "pattern literals",
                  "NSX-8.1-005");
      consumeInvalidTail();
      return BasedDigitStep::Error;
    }
    if (isAsciiAlpha(c) || isDigit(c)) {
      reportInvalidRadixDigit(c);
      return BasedDigitStep::Error;
    }
    return BasedDigitStep::Stop;
  }

  // Scan digits separated only by optional block comments / single underscores.
  // @req NSX-A.2-009
  // @req NSX-A.2-010
  // @req NSX-A.2-014
  bool scanBasedDigits(int radix, std::string &digitsOut) {
    digitsOut.clear();
    if (atEnd() || !isValidRadixDigit(peekByte(), radix)) {
      diag_.error("E1006", "lex", loc(),
                  "invalid or missing digit in based literal");
      consumeInvalidTail();
      return false;
    }

    while (!atEnd()) {
      BasedDigitStep step = scanNextBasedChunk(radix, digitsOut);
      if (step == BasedDigitStep::Error)
        return false;
      if (step == BasedDigitStep::Stop)
        break;
    }
    return true;
  }

  void recordImplicitBitsReqs(int radix, bool hasExplicitWidth,
                              const std::string &digits) {
    if (radix == 2 && !hasExplicitWidth) {
      // @req NSX-2.1-013
      addReq("NSX-2.1-013");
      if (!digits.empty() && digits[0] == '0') {
        // @req NSX-2.1-015
        addReq("NSX-2.1-015");
      }
    } else if (radix == 8) {
      // @req NSX-2.1-022
      addReq("NSX-2.1-022");
    } else if (radix == 16 && !hasExplicitWidth) {
      // @req NSX-2.1-014
      addReq("NSX-2.1-014");
      if (!digits.empty() && digits[0] == '0')
        addReq("NSX-2.1-015");
    }
  }

  void populateDecimalBitsToken(Token &tok, unsigned rawWidth,
                                const std::string &digits) {
    FeAPInt val(rawWidth > 64 ? rawWidth + 64 : 128, 0);
    for (char c : digits) {
      val = (val * 10) + static_cast<uint64_t>(c - '0');
    }
    if (val.getActiveBits() > rawWidth) {
      // @req NSX-2.1-020
      addReq("NSX-2.1-020");
    }
    val = val.zextOrTrunc(rawWidth);
    tok.hexVal = apIntToHex(val);
    tok.zMaskHex = "0";
    tok.hasZ = false;
  }

  static uint64_t decodeHexDigitValue(char ch) {
    if (ch >= '0' && ch <= '9')
      return static_cast<uint64_t>(ch - '0');
    if (ch >= 'a' && ch <= 'f')
      return static_cast<uint64_t>(ch - 'a') + 10ULL;
    return static_cast<uint64_t>(ch - 'A') + 10ULL;
  }

  void populateNonDecimalBitsToken(Token &tok, unsigned rawWidth,
                                   unsigned bitsPerDigit, bool hasExplicitWidth,
                                   const std::string &digits) {
    unsigned parsedWidth = static_cast<unsigned>(digits.size()) * bitsPerDigit;
    unsigned workW = std::max(rawWidth, parsedWidth);
    FeAPInt valBits(workW, 0);
    FeAPInt zBits(workW, 0);
    FeAPInt qBits(workW, 0);
    bool topWasZ = !digits.empty() && (digits[0] == 'z' || digits[0] == 'Z');
    bool topWasQ = !digits.empty() && digits[0] == '?';

    for (char ch : digits) {
      uint64_t dv = 0;
      uint64_t dz = 0;
      uint64_t dq = 0;
      if (ch == 'z' || ch == 'Z') {
        // @req NSX-2.1-019
        tok.hasZ = true;
        dz = (1ULL << bitsPerDigit) - 1ULL;
      } else if (ch == '?') {
        // @req NSX-8.1-005
        // @req EBNF-108
        tok.hasWildcardQ = true;
        dq = (1ULL << bitsPerDigit) - 1ULL;
      } else {
        dv = decodeHexDigitValue(ch);
      }
      valBits = (valBits << bitsPerDigit) | dv;
      zBits = (zBits << bitsPerDigit) | dz;
      qBits = (qBits << bitsPerDigit) | dq;
    }
    // @req NSX-2.1-004
    addReq("NSX-2.1-004");
    if (tok.hasZ)
      addReq("NSX-2.1-019");
    if (tok.hasWildcardQ) {
      addReq("NSX-8.1-005");
      addReq("EBNF-108");
      tok.kind = TokKind::PatternBitsLit;
    }

    if (rawWidth > parsedWidth) {
      // @req NSX-2.1-021
      addReq("NSX-2.1-021");
      if (topWasZ) {
        for (unsigned b = parsedWidth; b < rawWidth; ++b)
          zBits.setBit(b);
      }
      if (topWasQ) {
        for (unsigned b = parsedWidth; b < rawWidth; ++b)
          qBits.setBit(b);
      }
    } else if (hasExplicitWidth && rawWidth < parsedWidth && !tok.hasZ &&
               !tok.hasWildcardQ) {
      addReq("NSX-2.1-020");
    }
    valBits = valBits.zextOrTrunc(rawWidth);
    zBits = zBits.zextOrTrunc(rawWidth);
    qBits = qBits.zextOrTrunc(rawWidth);

    tok.hexVal = apIntToHex(valBits);
    tok.zMaskHex = apIntToHex(zBits);
    tok.qMaskHex = apIntToHex(qBits);
  }

  // @req EBNF-085
  Token buildBitsToken(const SourceLoc &litLoc, const std::string &text,
                       int radix, unsigned explicitWidth, bool hasExplicitWidth,
                       const std::string &digits) {
    addReq("EBNF-085");
    unsigned bitsPerDigit = radixBitsPerDigit(radix);
    recordImplicitBitsReqs(radix, hasExplicitWidth, digits);
    unsigned rawWidth =
        hasExplicitWidth
            ? explicitWidth
            : static_cast<unsigned>(digits.size() * bitsPerDigit);
    if (hasExplicitWidth && explicitWidth == 0) {
      // @req NSX-2.1-018
      // @req NSX-A.2-018
      addReq("NSX-2.1-018");
      addReq("NSX-A.2-018");
      diag_.error("E1007", "lex", spanFrom(litLoc),
                  "literal bitwidth must be at least 1", "NSX-2.1-018");
      return {};
    }
    if (hasExplicitWidth) {
      // @req NSX-2.1-011
      // @req NSX-2.1-012
      addReq("NSX-2.1-011");
      addReq("NSX-2.1-012");
    }

    Token tok;
    tok.kind = TokKind::BitsLit;
    tok.text = text;
    tok.loc = spanFrom(litLoc);
    tok.bitWidth = rawWidth;

    if (radix == 10) {
      populateDecimalBitsToken(tok, rawWidth, digits);
      return tok;
    }

    populateNonDecimalBitsToken(tok, rawWidth, bitsPerDigit, hasExplicitWidth,
                                digits);
    return tok;
  }

  std::optional<Token> tryScanZeroPrefixBased(const SourceLoc &tokLoc) {
    if (atEnd() || peekByte() != '0')
      return std::nullopt;
    unsigned char p1 = peekByte(1);
    int radix = parseZeroPrefixRadix(p1);
    if (radix == 0)
      return std::nullopt;

    addReq("NSX-A.2-008");
    advanceByte();
    advanceByte();
    std::string digits;
    if (!scanBasedDigits(radix, digits))
      return Token{};
    std::string litText = "0";
    litText.push_back(static_cast<char>(p1));
    litText.append(digits);
    return buildBitsToken(tokLoc, litText, radix, 0, false, digits);
  }

  bool hasRealIndicator() const {
    if (atEnd())
      return false;
    if (peekByte() == '.')
      return edition_ != LanguageEdition::V1_1 || peekByte(1) != '.';
    if (peekByte() != 'e' && peekByte() != 'E')
      return false;
    if (isDigit(peekByte(1)))
      return true;
    return (peekByte(1) == '+' || peekByte(1) == '-') && isDigit(peekByte(2));
  }

  bool consumeRealFraction(std::string &rStr) {
    rStr.push_back(static_cast<char>(advanceByte())); // '.'
    if (atEnd() || !isDigit(peekByte())) {
      diag_.error("E1008", "lex", loc(),
                  "expected fractional digits after '.' in real literal");
      consumeInvalidTail();
      return false;
    }
    while (!atEnd() && isDigit(peekByte()))
      rStr.push_back(static_cast<char>(advanceByte()));
    return true;
  }

  bool consumeRealExponent(std::string &rStr) {
    rStr.push_back(static_cast<char>(advanceByte())); // 'e' or 'E'
    if (!atEnd() && (peekByte() == '+' || peekByte() == '-'))
      rStr.push_back(static_cast<char>(advanceByte()));
    if (atEnd() || !isDigit(peekByte())) {
      diag_.error("E1008", "lex", loc(),
                  "expected exponent digits in real literal");
      consumeInvalidTail();
      return false;
    }
    while (!atEnd() && isDigit(peekByte()))
      rStr.push_back(static_cast<char>(advanceByte()));
    return true;
  }

  Token scanRealLiteral(const SourceLoc &tokLoc, const std::string &uintStr) {
    // @req EBNF-097
    // @req NSX-2.5-007
    addReq("EBNF-097");
    addReq("NSX-2.5-007");
    std::string rStr = uintStr;
    if (!atEnd() && peekByte() == '.' && !consumeRealFraction(rStr))
      return {};
    if (!atEnd() && (peekByte() == 'e' || peekByte() == 'E') &&
        !consumeRealExponent(rStr))
      return {};
    if (!atEnd() && (peekByte() == '_' || isAsciiAlpha(peekByte()))) {
      SourceLoc sfxLoc = loc();
      consumeInvalidTail();
      diag_.error("E1008", "lex", spanFrom(sfxLoc),
                  "invalid suffix on real literal '" + rStr + "'");
      return {};
    }
    return Token{TokKind::RealLit, rStr, spanFrom(tokLoc)};
  }

  bool isBasedRadixTailAt(size_t off) const {
    if (parseBasedRadix(peekByte(off)) == 0)
      return false;
    size_t idx = off + 1;
    while (peekByte(idx) == '/' && peekByte(idx + 1) == '*') {
      idx += 2;
      while (pos_ + idx < src_.size() &&
             (peekByte(idx) != '*' || peekByte(idx + 1) != '/')) {
        ++idx;
      }
      if (pos_ + idx >= src_.size())
        return false;
      idx += 2;
    }
    unsigned char after = peekByte(idx);
    return isIdentCont(after) || after == '?';
  }

  static bool canStartWidthCastOperand(unsigned char c) {
    return c == '(' || c == '{' || isAsciiAlpha(c) || c == '_' || isDigit(c);
  }

  Token scanApostropheAfterUInt(const SourceLoc &tokLoc,
                                const std::string &uintStr) {
    uint64_t widthVal = parseClampedWidth(uintStr);
    advanceByte(); // consume '
    SourceLoc castLoc = spanFrom(tokLoc);
    if (atEnd()) {
      diag_.error("E1009", "lex", loc(), "unexpected EOF after '\\''");
      return {};
    }
    unsigned char rch = peekByte();
    if (!isBasedRadixTailAt(0)) {
      if (!canStartWidthCastOperand(rch)) {
        // e.g. 4' b0011 (whitespace between ' and radix/operand) -> NSX-A.2-014
        // @req NSX-A.2-014
        addReq("NSX-A.2-014");
        diag_.error(
            "E1009", "lex", loc(),
            "expected radix literal or conversion operand immediately after '\\''",
            "NSX-A.2-014");
        consumeInvalidTail();
        return {};
      }
      // @req NSX-A.2-012
      addReq("NSX-A.2-012");
      if (widthVal == 0) {
        addReq("NSX-2.1-018");
        addReq("NSX-A.2-018");
        diag_.error("E1007", "lex", castLoc, "cast width must be at least 1",
                    "NSX-2.1-018");
        return {};
      }
      Token t;
      t.kind = TokKind::WidthCastUnsigned;
      t.text = uintStr + "'";
      t.loc = castLoc;
      t.castWidth = widthVal;
      return t;
    }

    int radix = parseBasedRadix(rch);
    // @req NSX-A.2-008
    addReq("NSX-A.2-008");
    if (widthVal == 4 && radix == 2) {
      // @req NSX-A.2-011
      addReq("NSX-A.2-011");
    }
    advanceByte(); // consume radix letter
    std::string digits;
    if (!scanBasedDigits(radix, digits))
      return {};
    std::string litText;
    litText.reserve(uintStr.size() + 2 + digits.size());
    litText = uintStr;
    litText.push_back('\'');
    litText.push_back(static_cast<char>(rch));
    litText.append(digits);
    return buildBitsToken(tokLoc, litText, radix,
                          static_cast<unsigned>(widthVal), true, digits);
  }

  Token scanHashCastAfterUInt(const SourceLoc &tokLoc,
                              const std::string &uintStr) {
    uint64_t widthVal = parseClampedWidth(uintStr);
    advanceByte(); // #
    SourceLoc castLoc = spanFrom(tokLoc);
    skipTrivia();
    if (atEnd() || !canStartWidthCastOperand(peekByte())) {
      diag_.error("E1009", "lex", loc(),
                  "expected conversion operand after '#'");
      return {};
    }
    if (widthVal == 0) {
      addReq("NSX-2.1-018");
      addReq("NSX-A.2-018");
      diag_.error("E1007", "lex", castLoc,
                  "signed cast width must be at least 1", "NSX-2.1-018");
      return {};
    }
    Token t;
    t.kind = TokKind::WidthCastSigned;
    t.text = uintStr + "#";
    t.loc = castLoc;
    t.castWidth = widthVal;
    return t;
  }

  Token scanNumber(const SourceLoc &tokLoc) {
    // Unsized based literal: 0b..., 0o..., 0x...
    if (auto zeroBased = tryScanZeroPrefixBased(tokLoc))
      return *zeroBased;

    // Unsigned decimal UINT or RealLit
    std::string uintStr;
    while (!atEnd() && isDigit(peekByte())) {
      uintStr.push_back(static_cast<char>(advanceByte()));
    }
    if (hasRealIndicator())
      return scanRealLiteral(tokLoc, uintStr);
    if (edition_ == LanguageEdition::V1_1 && !atEnd() && peekByte() == '.' &&
        peekByte(1) == '.') {
      // @req NSX-8.1-004
      addReq("NSX-8.1-004");
    }

    if (!atEnd() && (peekByte() == '_' || isAsciiAlpha(peekByte()))) {
      addReq(peekByte() == '_' ? "NSX-A.2-009" : "NSX-A.2-002");
      if (peekByte() == '_')
        addReq("NSX-2.1-016");
      diag_.error("E1008", "lex", loc(),
                  "invalid suffix or separator on unsigned decimal integer '" +
                      uintStr + "'");
      consumeInvalidTail();
      return {};
    }

    SavedPos afterUInt = save();
    skipTrivia();

    // Check UINT '(  or UINT 'b/o/d/h... or UINT #(
    if (!atEnd() && peekByte() == '\'')
      return scanApostropheAfterUInt(tokLoc, uintStr);

    if (!atEnd() && peekByte() == '#')
      return scanHashCastAfterUInt(tokLoc, uintStr);

    restore(afterUInt);
    // @req EBNF-084
    // @req NSX-2.1-009
    // @req NSX-A.2-007
    addReqOnce(seenUInt_, "EBNF-084");
    addReqOnce(seenUInt_, "NSX-2.1-009");
    addReqOnce(seenUInt_, "NSX-A.2-007");
    Token t;
    t.kind = TokKind::UInt;
    t.text = uintStr;
    t.loc = spanFrom(tokLoc);
    return t;
  }

  std::optional<Token> scanEdition11Symbol(const SourceLoc &tokLoc,
                                           unsigned char c0,
                                           unsigned char c1) {
    if (c0 == '.' && c1 == '.') {
      advanceByte();
      advanceByte();
      // @req NSX-8.1-004
      addReq("NSX-8.1-004");
      if (!atEnd() && peekByte() == '=') {
        advanceByte();
        return Token{TokKind::DotDotEq, "..=", spanFrom(tokLoc)};
      }
      return Token{TokKind::DotDot, "..", spanFrom(tokLoc)};
    }
    if (c0 == ':' && c1 == ':') {
      advanceByte();
      advanceByte();
      addReq("NSX-8.1-004");
      return Token{TokKind::ColonColon, "::", spanFrom(tokLoc)};
    }
    if (c0 == '=' && c1 == '>') {
      advanceByte();
      advanceByte();
      addReq("NSX-8.1-004");
      return Token{TokKind::FatArrow, "=>", spanFrom(tokLoc)};
    }
    if (c0 == '#' && c1 == '[') {
      advanceByte();
      advanceByte();
      addReq("NSX-8.1-004");
      return Token{TokKind::HashLBracket, "#[", spanFrom(tokLoc)};
    }
    return std::nullopt;
  }

  std::optional<Token> scanSymbol(const SourceLoc &tokLoc) {
    unsigned char c0 = peekByte();
    unsigned char c1 = peekByte(1);

    if (edition_ == LanguageEdition::V1_1) {
      if (auto ed11Tok = scanEdition11Symbol(tokLoc, c0, c1))
        return ed11Tok;
    }

    for (const auto &sym : kTwoCharSyms) {
      if (c0 == sym.c0 && c1 == sym.c1) {
        advanceByte();
        advanceByte();
        return Token{sym.kind, sym.text, spanFrom(tokLoc)};
      }
    }

    for (const auto &sym : kOneCharSyms) {
      if (c0 == sym.c0) {
        advanceByte();
        return Token{sym.kind, sym.text, spanFrom(tokLoc)};
      }
    }
    return std::nullopt;
  }
};

} // namespace

bool isReservedWord271(const std::string &word) {
  return std::binary_search(kReservedWords.begin(), kReservedWords.end(),
                            word.c_str(), [](const char *a, const char *b) {
                              return std::strcmp(a, b) < 0;
                            });
}

bool isNslReservedWord40(const std::string &word) {
  if (lookupKeywordKind(word).has_value())
    return true;
  return word == "function" || word == "label" || word == "parameter";
}

bool isNonNslReservedWord231(const std::string &word) {
  return isReservedWord271(word) && !isNslReservedWord40(word);
}

std::vector<Token> tokenize(const std::string &filename,
                            const std::string &source,
                            DiagnosticEngine &diag,
                            std::vector<std::string> &reqIds,
                            CompatMode compatMode,
                            LanguageEdition edition) {
  if (!isValidUtf8(source, filename, diag)) {
    return {Token{TokKind::Eof, "", {filename, 1, 1}}};
  }
  reqIds.emplace_back("NSX-1.1-017");
  Scanner scanner(filename, source, diag, reqIds, compatMode, edition);
  return scanner.run();
}

} // namespace nsx::fe
