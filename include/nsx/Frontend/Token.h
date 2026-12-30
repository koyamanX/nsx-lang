// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_TOKEN_H
#define NSX_FRONTEND_TOKEN_H

#include "nsx/Frontend/Diagnostic.h"

#include <cstdint>
#include <string>

namespace nsx::fe {

enum class TokKind {
  Eof,
  Ident,
  ReservedUnsupported, // 271 reserved words not in Appendix A subset grammar

  // Appendix A keywords
  KwDeclare,
  KwModule,
  KwInterface,
  KwInput,
  KwOutput,
  KwWire,
  KwReg,
  KwIf,
  KwElse,

  // Phase 2B keywords
  KwAlt,
  KwAny,
  KwMem,
  KwFuncIn,
  KwFuncOut,
  KwFuncSelf,
  KwFunc,
  KwReturn,

  // Phase 2C keywords & literals
  KwInout,
  KwStruct,
  KwParamInt,
  KwParamStr,
  KwSimulation,

  // Phase 3 & 4 control / elaboration keywords
  KwSeq,
  KwWhile,
  KwFor,
  KwGoto,
  KwLabelName,
  KwProc,
  KwProcName,
  KwFinish,
  KwInvoke,
  KwState,
  KwStateName,
  KwFirstState,
  KwInteger,
  KwVariable,
  KwGenerate,
  // Edition 1.1 keywords
  KwEnum,
  KwMatch,
  KwConst,
  KwPub,
  KwIn,
  KwImport,
  KwBit,
  BuiltinIdent,      // 15 reserved built-ins starting with '_'

  // Literals & width casts
  StringLit,         // Double-quoted string literal "..."
  UInt,              // Decimal unsigned integer literal (text holds decimal digits)
  RealLit,           // Floating-point literal (e.g. 3.75, 1e3)
  BitsLit,           // Based bit-string literal (e.g. 4'b0011, 0x9a)
  PatternBitsLit,    // Edition 1.1 pattern bit-string literal with '?' wildcard
  NamedBitsLit,      // Named-width based bit-string literal (e.g. W'h3)
  WidthCastUnsigned, // UINT '   (stores width in castWidth; operand follows)
  WidthCastSigned,   // UINT #   (stores width in castWidth; operand follows)

  // Punctuation & operators
  LBrace,   // {
  RBrace,   // }
  LParen,   // (
  RParen,   // )
  LBracket, // [
  RBracket, // ]
  Comma,    // ,
  Semicolon,// ;
  Colon,    // :
  Dot,      // .
  Assign,   // =
  SyncAssign,// :=
  Plus,     // +
  Minus,    // -
  PlusPlus, // ++
  MinusMinus,// --
  Star,     // *
  Slash,    // /
  Percent,  // %
  Apostrophe,// '
  Hash,     // #
  Bang,     // !
  Tilde,    // ~
  Amp,      // &
  Caret,    // ^
  Pipe,     // |
  TildeAmp, // ~&
  TildeCaret,// ~^
  TildePipe,// ~|
  AndAnd,   // &&
  OrOr,     // ||
  EqEq,     // ==
  BangEq,   // !=
  Lt,       // <
  LtEq,     // <=
  Gt,       // >
  GtEq,     // >=
  Shl,      // <<
  Shr,      // >>
  // Edition 1.1 tokens
  Underscore,  // _
  HashLBracket,// #[
  ColonColon,  // ::
  FatArrow,    // =>
  DotDot,      // ..
  DotDotEq,    // ..=
};

struct Token {
  TokKind kind = TokKind::Eof;
  std::string text;
  SourceLoc loc;

  // For BitsLit:
  unsigned bitWidth = 1;
  std::string hexVal;   // MSB-first hex digits for known bits (or 'z' -> 0 bit)
  std::string zMaskHex; // MSB-first hex digits where 1 indicates 'Z'
  bool hasZ = false;
  std::string qMaskHex; // MSB-first hex digits where 1 indicates '?'
  bool hasWildcardQ = false;

  // For WidthCastUnsigned / WidthCastSigned:
  uint64_t castWidth = 0;

  // For NamedBitsLit (W'h3):
  std::string namedWidthIdent;
  int namedRadix = 0;
  std::string namedDigits;
};

} // namespace nsx::fe

#endif // NSX_FRONTEND_TOKEN_H
