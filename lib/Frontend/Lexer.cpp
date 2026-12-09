// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Lexer.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallString.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <optional>
#include <set>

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

// @req NSX-1.1-017
// @req NSX-1.1-018
bool isValidUtf8(const std::string &src, const std::string &filename,
                 DiagnosticEngine &diag) {
  size_t i = 0;
  int line = 1;
  int col = 1;
  if (src.size() >= 3 &&
      static_cast<unsigned char>(src[0]) == 0xEF &&
      static_cast<unsigned char>(src[1]) == 0xBB &&
      static_cast<unsigned char>(src[2]) == 0xBF) {
    i = 3;
  }
  while (i < src.size()) {
    unsigned char b0 = static_cast<unsigned char>(src[i]);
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
    if (b0 < 0x80) {
      ++i;
      ++col;
      continue;
    }
    size_t len = 0;
    uint32_t cp = 0;
    uint32_t minCp = 0;
    if ((b0 & 0xE0) == 0xC0) {
      len = 2;
      cp = b0 & 0x1F;
      minCp = 0x80;
    } else if ((b0 & 0xF0) == 0xE0) {
      len = 3;
      cp = b0 & 0x0F;
      minCp = 0x800;
    } else if ((b0 & 0xF8) == 0xF0) {
      len = 4;
      cp = b0 & 0x07;
      minCp = 0x10000;
    } else {
      diag.error("E1001", "lex", {filename, line, col},
                 "invalid UTF-8 leading byte");
      return false;
    }
    if (i + len > src.size()) {
      diag.error("E1001", "lex", {filename, line, col},
                 "truncated UTF-8 sequence");
      return false;
    }
    for (size_t k = 1; k < len; ++k) {
      unsigned char bk = static_cast<unsigned char>(src[i + k]);
      if ((bk & 0xC0) != 0x80) {
        diag.error("E1001", "lex", {filename, line, col},
                   "invalid UTF-8 continuation byte");
        return false;
      }
      cp = (cp << 6) | (bk & 0x3F);
    }
    if (cp < minCp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
      diag.error("E1001", "lex", {filename, line, col},
                 "invalid Unicode codepoint in source");
      return false;
    }
    i += len;
    ++col;
  }
  return true;
}

class Scanner {
public:
  Scanner(const std::string &filename, const std::string &src,
          DiagnosticEngine &diag, std::vector<std::string> &reqIds)
      : filename_(filename), src_(src), diag_(diag), reqIds_(reqIds) {
    // @req NSX-1.1-018
    if (src_.size() >= 3 &&
        static_cast<unsigned char>(src_[0]) == 0xEF &&
        static_cast<unsigned char>(src_[1]) == 0xBB &&
        static_cast<unsigned char>(src_[2]) == 0xBF) {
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

      SourceLoc tokLoc = loc();
      unsigned char ch = peekByte();

      // @req EBNF-083
      // @req NSX-1.1-001
      // @req NSX-1.1-019
      if (isAsciiAlpha(ch)) {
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
        if (!atEnd() && (peekByte() >= 0x80 || peekByte() == '$')) {
          diag_.error("E1002", "lex", loc(),
                      "invalid character in identifier '" + ident + "'");
          consumeInvalidTail();
          continue;
        }
        // @req NSX-1.1-005
        // @req NSX-A.2-003
        if (ident.find("__") != std::string::npos) {
          addReq("NSX-1.1-005");
          addReq("NSX-A.2-003");
          diag_.error("E1003", "lex", tokLoc,
                      "identifier '" + ident + "' must not contain '__'");
          continue;
        }
        // @req NSX-A.2-002
        addReqOnce(seenIdentRule_, "NSX-A.2-002");
        if (ident == "declare") {
          tokens.push_back(Token{TokKind::KwDeclare, ident, tokLoc});
        } else if (ident == "module") {
          tokens.push_back(Token{TokKind::KwModule, ident, tokLoc});
        } else if (ident == "interface") {
          tokens.push_back(Token{TokKind::KwInterface, ident, tokLoc});
        } else if (ident == "input") {
          tokens.push_back(Token{TokKind::KwInput, ident, tokLoc});
        } else if (ident == "output") {
          tokens.push_back(Token{TokKind::KwOutput, ident, tokLoc});
        } else if (ident == "wire") {
          tokens.push_back(Token{TokKind::KwWire, ident, tokLoc});
        } else if (ident == "reg") {
          tokens.push_back(Token{TokKind::KwReg, ident, tokLoc});
        } else if (ident == "if") {
          tokens.push_back(Token{TokKind::KwIf, ident, tokLoc});
        } else if (ident == "else") {
          tokens.push_back(Token{TokKind::KwElse, ident, tokLoc});
        } else if (ident == "alt") {
          tokens.push_back(Token{TokKind::KwAlt, ident, tokLoc});
        } else if (ident == "any") {
          tokens.push_back(Token{TokKind::KwAny, ident, tokLoc});
        } else if (ident == "mem") {
          tokens.push_back(Token{TokKind::KwMem, ident, tokLoc});
        } else if (ident == "func_in") {
          tokens.push_back(Token{TokKind::KwFuncIn, ident, tokLoc});
        } else if (ident == "func_out") {
          tokens.push_back(Token{TokKind::KwFuncOut, ident, tokLoc});
        } else if (ident == "func_self") {
          tokens.push_back(Token{TokKind::KwFuncSelf, ident, tokLoc});
        } else if (ident == "func") {
          tokens.push_back(Token{TokKind::KwFunc, ident, tokLoc});
        } else if (ident == "return") {
          tokens.push_back(Token{TokKind::KwReturn, ident, tokLoc});
        } else if (ident == "inout") {
          tokens.push_back(Token{TokKind::KwInout, ident, tokLoc});
        } else if (ident == "struct") {
          tokens.push_back(Token{TokKind::KwStruct, ident, tokLoc});
        } else if (ident == "param_int") {
          tokens.push_back(Token{TokKind::KwParamInt, ident, tokLoc});
        } else if (ident == "param_str") {
          tokens.push_back(Token{TokKind::KwParamStr, ident, tokLoc});
        } else if (ident == "simulation") {
          tokens.push_back(Token{TokKind::KwSimulation, ident, tokLoc});
        } else if (ident == "seq") {
          tokens.push_back(Token{TokKind::KwSeq, ident, tokLoc});
        } else if (ident == "while") {
          tokens.push_back(Token{TokKind::KwWhile, ident, tokLoc});
        } else if (ident == "for") {
          tokens.push_back(Token{TokKind::KwFor, ident, tokLoc});
        } else if (ident == "goto") {
          tokens.push_back(Token{TokKind::KwGoto, ident, tokLoc});
        } else if (ident == "label_name") {
          tokens.push_back(Token{TokKind::KwLabelName, ident, tokLoc});
        } else if (ident == "proc") {
          tokens.push_back(Token{TokKind::KwProc, ident, tokLoc});
        } else if (ident == "proc_name") {
          tokens.push_back(Token{TokKind::KwProcName, ident, tokLoc});
        } else if (ident == "finish") {
          tokens.push_back(Token{TokKind::KwFinish, ident, tokLoc});
        } else if (ident == "invoke") {
          tokens.push_back(Token{TokKind::KwInvoke, ident, tokLoc});
        } else if (ident == "state") {
          tokens.push_back(Token{TokKind::KwState, ident, tokLoc});
        } else if (ident == "state_name") {
          tokens.push_back(Token{TokKind::KwStateName, ident, tokLoc});
        } else if (ident == "first_state") {
          tokens.push_back(Token{TokKind::KwFirstState, ident, tokLoc});
        } else if (ident == "integer") {
          tokens.push_back(Token{TokKind::KwInteger, ident, tokLoc});
        } else if (ident == "variable") {
          tokens.push_back(Token{TokKind::KwVariable, ident, tokLoc});
        } else if (ident == "generate") {
          tokens.push_back(Token{TokKind::KwGenerate, ident, tokLoc});
        } else if (isReservedWord271(ident)) {
          // @req NSX-1.1-006
          // @req NSX-1.1-020
          // @req NSX-A.1-002
          addReq("NSX-1.1-006");
          addReq("NSX-1.1-020");
          addReq("NSX-A.2-004");
          addReq("NSX-A.1-002");
          tokens.push_back(Token{TokKind::ReservedUnsupported, ident, tokLoc});
        } else if (!atEnd() && peekByte() == '\'' &&
                   (peekByte(1) == 'b' || peekByte(1) == 'B' ||
                    peekByte(1) == 'o' || peekByte(1) == 'O' ||
                    peekByte(1) == 'd' || peekByte(1) == 'D' ||
                    peekByte(1) == 'h' || peekByte(1) == 'H')) {
          // @req EBNF-098
          // @req NSX-2.1-023
          addReq("EBNF-098");
          addReq("NSX-2.1-023");
          advanceByte(); // '\''
          unsigned char rch = advanceByte();
          int radix = 16;
          if (rch == 'b' || rch == 'B') radix = 2;
          else if (rch == 'o' || rch == 'O') radix = 8;
          else if (rch == 'd' || rch == 'D') radix = 10;
          std::string digits;
          if (!scanBasedDigits(radix, tokLoc, digits))
            continue;
          Token nbt;
          nbt.kind = TokKind::NamedBitsLit;
          nbt.text = ident + "'" + static_cast<char>(rch) + digits;
          nbt.loc = tokLoc;
          nbt.namedWidthIdent = ident;
          nbt.namedRadix = radix;
          nbt.namedDigits = digits;
          tokens.push_back(std::move(nbt));
        } else {
          // @req NSX-1.1-003
          addReqOnce(seenCaseSensitiveIdent_, "NSX-1.1-003");
          tokens.push_back(Token{TokKind::Ident, ident, tokLoc});
        }
        continue;
      }

      // Leading underscore identifier (_a, _display): built-in / reserved prefix
      if (ch == '_') {
        std::string word;
        while (!atEnd() && isIdentCont(peekByte())) {
          word.push_back(static_cast<char>(advanceByte()));
        }
        auto isBuiltinUnderscore = [](const std::string &w) -> bool {
          return w == "_int" || w == "_real" || w == "_sqrt" || w == "_pow" ||
                 w == "_log10" || w == "_display" || w == "_write" ||
                 w == "_monitor" || w == "_finish" || w == "_stop" ||
                 w == "_readmemb" || w == "_readmemh" || w == "_init" ||
                 w == "_delay" || w == "_time" || w == "_random";
        };
        if (isBuiltinUnderscore(word) &&
            (atEnd() || (peekByte() < 0x80 && peekByte() != '$'))) {
          // @req NSX-1.1-007
          addReq("NSX-1.1-007");
          tokens.push_back(Token{TokKind::BuiltinIdent, word, tokLoc});
          continue;
        }
        // @req NSX-1.1-004
        // @req NSX-A.2-006
        addReq("NSX-1.1-004");
        addReq("NSX-A.2-006");
        diag_.error("E1004", "lex", tokLoc,
                    "identifier '" + word + "' cannot start with '_'");
        continue;
      }

      // Numbers: UINT or BITS or width casts UINT'( / UINT#(
      if (isDigit(ch)) {
        Token numTok = scanNumber(tokLoc);
        if (!diag_.hasError || numTok.kind != TokKind::Eof) {
          if (numTok.kind != TokKind::Eof)
            tokens.push_back(std::move(numTok));
        }
        continue;
      }

      // Double-quoted string literal
      // @req NSX-1.1-012
      if (ch == '"') {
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
            advanceByte();
            if (atEnd() || peekByte() == '\n' || peekByte() == '\r')
              break;
            unsigned char esc = advanceByte();
            if (esc == 'n')
              strVal.push_back('\n');
            else if (esc == 't')
              strVal.push_back('\t');
            else
              strVal.push_back(static_cast<char>(esc));
            continue;
          }
          strVal.push_back(static_cast<char>(advanceByte()));
        }
        if (!closed) {
          diag_.error("E1002", "lex", tokLoc, "unterminated string literal");
          continue;
        }
        tokens.push_back(Token{TokKind::StringLit, strVal, tokLoc});
        continue;
      }

      // Multi-char and single-char punctuation/operators
      if (auto symTok = scanSymbol(tokLoc)) {
        tokens.push_back(std::move(*symTok));
        continue;
      }

      // Non-ASCII identifier or unrecognized char
      addReq("NSX-A.2-002");
      diag_.error("E1002", "lex", tokLoc, "unexpected character outside comment");
      consumeUtf8Char();
    }

    // @req NSX-A.2-001
    addReq("EBNF-099");
    addReq("NSX-A.2-001");
    tokens.push_back(Token{TokKind::Eof, "", loc()});
    return tokens;
  }

private:
  const std::string &filename_;
  const std::string &src_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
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
      reqIds_.push_back(id);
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

  void addReq(const char *id) { reqIds_.push_back(id); }
  bool atEnd() const { return pos_ >= src_.size(); }
  unsigned char peekByte(size_t off = 0) const {
    return pos_ + off < src_.size()
               ? static_cast<unsigned char>(src_[pos_ + off])
               : 0;
  }
  SourceLoc loc() const { return {filename_, line_, col_}; }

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

  unsigned char advanceByte() {
    unsigned char c = static_cast<unsigned char>(src_[pos_++]);
    if (c == '\r') {
      if (!atEnd() && src_[pos_] == '\n')
        ++pos_;
      ++line_;
      col_ = 1;
    } else if (c == '\n') {
      ++line_;
      col_ = 1;
    } else if ((c & 0xC0) != 0x80) {
      ++col_;
    }
    return c;
  }

  void consumeUtf8Char() {
    if (atEnd())
      return;
    advanceByte();
    while (!atEnd() && (peekByte() & 0xC0) == 0x80)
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

  // @req NSX-1.1-010
  // @req NSX-1.1-011
  bool skipBlockComment() {
    SourceLoc startLoc = loc();
    addReqOnce(seenBlockComment_, "NSX-1.1-010");
    advanceByte(); // /
    advanceByte(); // *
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
    diag_.error("E1005", "lex", startLoc, "unterminated block comment");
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

  static bool isValidRadixDigit(unsigned char c, int radix) {
    if (radix == 2)
      return c == '0' || c == '1' || c == 'z' || c == 'Z';
    if (radix == 8)
      return (c >= '0' && c <= '7') || c == 'z' || c == 'Z';
    if (radix == 10)
      return (c >= '0' && c <= '9');
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F') || c == 'z' || c == 'Z';
  }

  // Scan digits separated only by optional block comments / single underscores.
  // @req NSX-A.2-009
  // @req NSX-A.2-010
  // @req NSX-A.2-014
  bool scanBasedDigits(int radix, SourceLoc litLoc, std::string &digitsOut) {
    digitsOut.clear();
    if (atEnd() || !isValidRadixDigit(peekByte(), radix)) {
      diag_.error("E1006", "lex", loc(),
                  "invalid or missing digit in based literal");
      consumeInvalidTail();
      return false;
    }

    while (!atEnd()) {
      unsigned char c = peekByte();
      if (isValidRadixDigit(c, radix)) {
        digitsOut.push_back(static_cast<char>(advanceByte()));
        continue;
      }
      if (c == '_') {
        // @req NSX-2.1-016
        addReq("NSX-2.1-016");
        addReq("NSX-A.2-009");
        advanceByte();
        while (!atEnd() && peekByte() == '/' && peekByte(1) == '*') {
          if (!skipBlockComment())
            return false;
        }
        if (atEnd() || !isValidRadixDigit(peekByte(), radix)) {
          diag_.error("E1006", "lex", loc(),
                      "expected digit after '_' in based literal");
          consumeInvalidTail();
          return false;
        }
        continue;
      }
      if (c == '/' && peekByte(1) == '*') {
        SavedPos beforeComment = save();
        if (!skipBlockComment())
          return false;
        if (!atEnd() && (peekByte() == '_' || isValidRadixDigit(peekByte(), radix))) {
          addReq("NSX-A.2-014");
          if (peekByte() == '_') {
            advanceByte();
            while (!atEnd() && peekByte() == '/' && peekByte(1) == '*') {
              if (!skipBlockComment())
                return false;
            }
            if (atEnd() || !isValidRadixDigit(peekByte(), radix)) {
              diag_.error("E1006", "lex", loc(),
                          "expected digit after '_' in based literal");
              return false;
            }
          }
          continue;
        }
        // Comment is not followed by digits: leave it as outer trivia after literal.
        restore(beforeComment);
        break;
      }
      if (isAsciiAlpha(c) || isDigit(c)) {
        // @req NSX-2.1-017
        addReq("NSX-2.1-017");
        addReq("NSX-A.2-010");
        if (c == 'x' || c == 'X' || c == 'u' || c == 'U') {
          // @req NSX-2.1-007
          addReq("NSX-2.1-007");
        }
        diag_.error("E1006", "lex", loc(),
                    "digit not valid for literal radix");
        consumeInvalidTail();
        return false;
      }
      break;
    }
    return true;
  }

  // @req EBNF-085
  Token buildBitsToken(SourceLoc litLoc, const std::string &text, int radix,
                       unsigned explicitWidth, bool hasExplicitWidth,
                       const std::string &digits) {
    addReq("EBNF-085");
    unsigned bitsPerDigit = (radix == 2) ? 1 : (radix == 8 ? 3 : (radix == 16 ? 4 : 0));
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
    unsigned rawWidth =
        hasExplicitWidth ? explicitWidth : static_cast<unsigned>(digits.size() * bitsPerDigit);
    if (hasExplicitWidth && explicitWidth == 0) {
      // @req NSX-2.1-018
      // @req NSX-A.2-018
      addReq("NSX-2.1-018");
      addReq("NSX-A.2-018");
      diag_.error("E1007", "lex", litLoc, "literal bitwidth must be at least 1");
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
    tok.loc = litLoc;
    tok.bitWidth = rawWidth;

    if (radix == 10) {
      llvm::APInt val(rawWidth > 64 ? rawWidth + 64 : 128, 0);
      for (char c : digits) {
        val = val * 10 + static_cast<uint64_t>(c - '0');
      }
      if (val.getActiveBits() > rawWidth) {
        // @req NSX-2.1-020
        addReq("NSX-2.1-020");
      }
      val = val.zextOrTrunc(rawWidth);
      llvm::SmallString<64> hexStr;
      val.toString(hexStr, 16, /*Signed=*/false);
      tok.hexVal = std::string(hexStr);
      tok.zMaskHex = "0";
      tok.hasZ = false;
      return tok;
    }

    unsigned parsedWidth = static_cast<unsigned>(digits.size()) * bitsPerDigit;
    unsigned workW = std::max(rawWidth, parsedWidth);
    llvm::APInt valBits(workW, 0);
    llvm::APInt zBits(workW, 0);
    bool topWasZ = false;

    for (size_t i = 0; i < digits.size(); ++i) {
      char ch = digits[i];
      bool isZ = (ch == 'z' || ch == 'Z');
      if (i == 0)
        topWasZ = isZ;
      uint64_t dv = 0;
      uint64_t dz = 0;
      if (isZ) {
        // @req NSX-2.1-019
        tok.hasZ = true;
        dz = (1ULL << bitsPerDigit) - 1;
      } else if (ch >= '0' && ch <= '9') {
        dv = static_cast<uint64_t>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        dv = static_cast<uint64_t>(ch - 'a' + 10);
      } else {
        dv = static_cast<uint64_t>(ch - 'A' + 10);
      }
      valBits = (valBits << bitsPerDigit) | dv;
      zBits = (zBits << bitsPerDigit) | dz;
    }
    // @req NSX-2.1-004
    addReq("NSX-2.1-004");
    if (tok.hasZ)
      addReq("NSX-2.1-019");

    if (rawWidth > parsedWidth) {
      // @req NSX-2.1-021
      addReq("NSX-2.1-021");
      if (topWasZ) {
        for (unsigned b = parsedWidth; b < rawWidth; ++b)
          zBits.setBit(b);
      }
    } else if (hasExplicitWidth && rawWidth < parsedWidth && !tok.hasZ) {
      addReq("NSX-2.1-020");
    }
    valBits = valBits.zextOrTrunc(rawWidth);
    zBits = zBits.zextOrTrunc(rawWidth);

    llvm::SmallString<64> hVal, hZ;
    valBits.toString(hVal, 16, /*Signed=*/false);
    zBits.toString(hZ, 16, /*Signed=*/false);
    tok.hexVal = std::string(hVal);
    tok.zMaskHex = std::string(hZ);
    return tok;
  }

  Token scanNumber(SourceLoc tokLoc) {
    // Unsized based literal: 0b..., 0o..., 0x...
    if (peekByte() == '0' && !atEnd()) {
      unsigned char p1 = peekByte(1);
      int radix = 0;
      if (p1 == 'b' || p1 == 'B')
        radix = 2;
      else if (p1 == 'o' || p1 == 'O')
        radix = 8;
      else if (p1 == 'x' || p1 == 'X')
        radix = 16;

      if (radix != 0) {
        addReq("NSX-A.2-008");
        advanceByte();
        advanceByte();
        std::string digits;
        if (!scanBasedDigits(radix, tokLoc, digits))
          return {};
        return buildBitsToken(tokLoc, std::string("0") + static_cast<char>(p1) + digits,
                              radix, 0, false, digits);
      }
    }

    // Unsigned decimal UINT or RealLit
    std::string uintStr;
    while (!atEnd() && isDigit(peekByte())) {
      uintStr.push_back(static_cast<char>(advanceByte()));
    }
    if (!atEnd() && (peekByte() == '.' ||
                     ((peekByte() == 'e' || peekByte() == 'E') &&
                      (isDigit(peekByte(1)) ||
                       ((peekByte(1) == '+' || peekByte(1) == '-') &&
                        isDigit(peekByte(2))))))) {
      // @req EBNF-097
      // @req NSX-2.5-007
      addReq("EBNF-097");
      addReq("NSX-2.5-007");
      std::string rStr = uintStr;
      if (!atEnd() && peekByte() == '.') {
        rStr.push_back(static_cast<char>(advanceByte()));
        if (atEnd() || !isDigit(peekByte())) {
          diag_.error("E1008", "lex", loc(),
                      "expected fractional digits after '.' in real literal");
          consumeInvalidTail();
          return {};
        }
        while (!atEnd() && isDigit(peekByte()))
          rStr.push_back(static_cast<char>(advanceByte()));
      }
      if (!atEnd() && (peekByte() == 'e' || peekByte() == 'E')) {
        rStr.push_back(static_cast<char>(advanceByte()));
        if (!atEnd() && (peekByte() == '+' || peekByte() == '-'))
          rStr.push_back(static_cast<char>(advanceByte()));
        if (atEnd() || !isDigit(peekByte())) {
          diag_.error("E1008", "lex", loc(),
                      "expected exponent digits in real literal");
          consumeInvalidTail();
          return {};
        }
        while (!atEnd() && isDigit(peekByte()))
          rStr.push_back(static_cast<char>(advanceByte()));
      }
      if (!atEnd() && (peekByte() == '_' || isAsciiAlpha(peekByte()))) {
        diag_.error("E1008", "lex", loc(),
                    "invalid suffix on real literal '" + rStr + "'");
        consumeInvalidTail();
        return {};
      }
      return Token{TokKind::RealLit, rStr, tokLoc};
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
    if (!atEnd() && peekByte() == '\'') {
      uint64_t widthVal = 0;
      for (char c : uintStr) {
        widthVal = widthVal * 10 + static_cast<uint64_t>(c - '0');
        if (widthVal > 65536)
          break;
      }
      advanceByte(); // consume '
      if (atEnd()) {
        diag_.error("E1009", "lex", loc(), "unexpected EOF after '\\''");
        return {};
      }
      unsigned char rch = peekByte();
      if (rch == '(') {
        // @req NSX-A.2-012
        addReq("NSX-A.2-012");
        if (widthVal == 0) {
          addReq("NSX-2.1-018");
          addReq("NSX-A.2-018");
          diag_.error("E1007", "lex", tokLoc, "cast width must be at least 1");
          advanceByte();
          return {};
        }
        advanceByte(); // consume (
        Token t;
        t.kind = TokKind::WidthCastUnsigned;
        t.text = uintStr + "'(";
        t.loc = tokLoc;
        t.castWidth = widthVal;
        return t;
      }

      int radix = 0;
      if (rch == 'b' || rch == 'B')
        radix = 2;
      else if (rch == 'o' || rch == 'O')
        radix = 8;
      else if (rch == 'd' || rch == 'D')
        radix = 10;
      else if (rch == 'h' || rch == 'H')
        radix = 16;

      if (radix == 0) {
        // e.g. 4' b0011 (whitespace between ' and radix) -> MUST reject per NSX-A.2-014
        // @req NSX-A.2-014
        addReq("NSX-A.2-014");
        diag_.error("E1009", "lex", loc(),
                    "expected radix b/o/d/h or '(' immediately after '\\''");
        consumeInvalidTail();
        return {};
      }
      // @req NSX-A.2-008
      addReq("NSX-A.2-008");
      if (widthVal == 4 && radix == 2) {
        // @req NSX-A.2-011
        addReq("NSX-A.2-011");
      }
      advanceByte(); // consume radix letter
      std::string digits;
      if (!scanBasedDigits(radix, tokLoc, digits))
        return {};
      return buildBitsToken(tokLoc, uintStr + "'" + static_cast<char>(rch) + digits,
                            radix, static_cast<unsigned>(widthVal), true, digits);
    }

    if (!atEnd() && peekByte() == '#') {
      uint64_t widthVal = 0;
      for (char c : uintStr) {
        widthVal = widthVal * 10 + static_cast<uint64_t>(c - '0');
        if (widthVal > 65536)
          break;
      }
      advanceByte(); // #
      skipTrivia();
      if (atEnd() || peekByte() != '(') {
        diag_.error("E1009", "lex", loc(), "expected '(' after '#'");
        return {};
      }
      if (widthVal == 0) {
        addReq("NSX-2.1-018");
        addReq("NSX-A.2-018");
        diag_.error("E1007", "lex", tokLoc, "signed cast width must be at least 1");
        advanceByte();
        return {};
      }
      advanceByte(); // (
      Token t;
      t.kind = TokKind::WidthCastSigned;
      t.text = uintStr + "#(";
      t.loc = tokLoc;
      t.castWidth = widthVal;
      return t;
    }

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
    t.loc = tokLoc;
    return t;
  }

  std::optional<Token> scanSymbol(SourceLoc tokLoc) {
    unsigned char c0 = peekByte();
    unsigned char c1 = peekByte(1);

    auto make2 = [&](TokKind k, const char *s) {
      advanceByte();
      advanceByte();
      return Token{k, s, tokLoc};
    };
    auto make1 = [&](TokKind k, const char *s) {
      advanceByte();
      return Token{k, s, tokLoc};
    };

    if (c0 == ':' && c1 == '=')
      return make2(TokKind::SyncAssign, ":=");
    if (c0 == '+' && c1 == '+')
      return make2(TokKind::PlusPlus, "++");
    if (c0 == '-' && c1 == '-')
      return make2(TokKind::MinusMinus, "--");
    if (c0 == '~' && c1 == '&')
      return make2(TokKind::TildeAmp, "~&");
    if (c0 == '~' && c1 == '^')
      return make2(TokKind::TildeCaret, "~^");
    if (c0 == '~' && c1 == '|')
      return make2(TokKind::TildePipe, "~|");
    if (c0 == '&' && c1 == '&')
      return make2(TokKind::AndAnd, "&&");
    if (c0 == '|' && c1 == '|')
      return make2(TokKind::OrOr, "||");
    if (c0 == '=' && c1 == '=')
      return make2(TokKind::EqEq, "==");
    if (c0 == '!' && c1 == '=')
      return make2(TokKind::BangEq, "!=");
    if (c0 == '<' && c1 == '=')
      return make2(TokKind::LtEq, "<=");
    if (c0 == '>' && c1 == '=')
      return make2(TokKind::GtEq, ">=");
    if (c0 == '<' && c1 == '<')
      return make2(TokKind::Shl, "<<");
    if (c0 == '>' && c1 == '>')
      return make2(TokKind::Shr, ">>");

    switch (c0) {
    case '{': return make1(TokKind::LBrace, "{");
    case '}': return make1(TokKind::RBrace, "}");
    case '(': return make1(TokKind::LParen, "(");
    case ')': return make1(TokKind::RParen, ")");
    case '[': return make1(TokKind::LBracket, "[");
    case ']': return make1(TokKind::RBracket, "]");
    case ',': return make1(TokKind::Comma, ",");
    case ';': return make1(TokKind::Semicolon, ";");
    case ':': return make1(TokKind::Colon, ":");
    case '.': return make1(TokKind::Dot, ".");
    case '=': return make1(TokKind::Assign, "=");
    case '+': return make1(TokKind::Plus, "+");
    case '-': return make1(TokKind::Minus, "-");
    case '*': return make1(TokKind::Star, "*");
    case '/': return make1(TokKind::Slash, "/");
    case '%': return make1(TokKind::Percent, "%");
    case '\'': return make1(TokKind::Apostrophe, "'");
    case '#': return make1(TokKind::Hash, "#");
    case '!': return make1(TokKind::Bang, "!");
    case '~': return make1(TokKind::Tilde, "~");
    case '&': return make1(TokKind::Amp, "&");
    case '^': return make1(TokKind::Caret, "^");
    case '|': return make1(TokKind::Pipe, "|");
    default:
      if (c0 == '<')
        return make1(TokKind::Lt, "<");
      if (c0 == '>')
        return make1(TokKind::Gt, ">");
      return std::nullopt;
    }
  }
};

} // namespace

bool isReservedWord271(const std::string &word) {
  return std::binary_search(kReservedWords.begin(), kReservedWords.end(),
                            word.c_str(), [](const char *a, const char *b) {
                              return std::strcmp(a, b) < 0;
                            });
}

std::vector<Token> tokenize(const std::string &filename,
                            const std::string &source,
                            DiagnosticEngine &diag,
                            std::vector<std::string> &reqIds) {
  if (!isValidUtf8(source, filename, diag)) {
    return {Token{TokKind::Eof, "", {filename, 1, 1}}};
  }
  reqIds.push_back("NSX-1.1-017");
  Scanner scanner(filename, source, diag, reqIds);
  return scanner.run();
}

} // namespace nsx::fe
