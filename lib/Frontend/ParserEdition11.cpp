// SPDX-License-Identifier: Apache-2.0
#include "Edition11Internal.h"
#include "ParserInternal.h"

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Token.h"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nsx::fe::parser_detail {

// @req EBNF-101
// @req NSX-8.1-006
AttributeAST Parser::parseOneAttribute() {
  addReq("EBNF-101");
  addReq("NSX-8.1-006");
  Token openTok = advance(); // '#['
  AttributeAST attr;
  attr.loc = openTok.loc;
  attr.name = parseIdent("expected attribute name after '#['");
  if (match(TokKind::LParen)) {
    attr.hasParens = true;
    if (!check(TokKind::RParen)) {
      SourceLoc aLoc = peek().loc;
      attr.args.push_back(parseIdent("expected attribute argument identifier"));
      attr.argLocs.push_back(aLoc);
      while (match(TokKind::Comma)) {
        SourceLoc nLoc = peek().loc;
        attr.args.push_back(
            parseIdent("expected attribute argument identifier"));
        attr.argLocs.push_back(nLoc);
      }
    }
    recoverCloseParen("expected ')' after attribute arguments");
  }
  recoverCloseBracket("expected ']' to close attribute");
  attr.loc = SourceLoc::span(openTok.loc, lastConsumedLoc());
  return attr;
}

std::vector<AttributeAST> Parser::parseAttributeList() {
  std::vector<AttributeAST> attrs;
  while (check(TokKind::HashLBracket))
    attrs.push_back(parseOneAttribute());
  return attrs;
}

bool Parser::expectCloseGenericAngle11() {
  if (match(TokKind::Gt))
    return true;
  if (check(TokKind::Shr)) {
    splitGtTok11_ = Token{TokKind::Gt, ">", tokens_[idx_].loc};
    splitGtTok11_.loc.column += 1;
    splitGtTok11_.loc.endColumn = splitGtTok11_.loc.column;
    hasSplitGt11_ = true;
    return true;
  }
  if (check(TokKind::GtEq)) {
    splitGtTok11_ = Token{TokKind::Assign, "=", tokens_[idx_].loc};
    splitGtTok11_.loc.column += 1;
    splitGtTok11_.loc.endColumn = splitGtTok11_.loc.column;
    hasSplitGt11_ = true;
    return true;
  }
  errorAtCurrent("E2001", "expected '>' to close generic parameter/argument list");
  return false;
}

namespace {

enum class AngleScanStep11 { Continue, ClosedNext, ClosedHere, Invalid };

AngleScanStep11 stepAngleScanNested11(TokKind k, int &parenDepth,
                                      int &bracketDepth, bool &handled) {
  handled = true;
  if (k == TokKind::LBrace || k == TokKind::RBrace || k == TokKind::Semicolon)
    return AngleScanStep11::Invalid;
  if (k == TokKind::LParen) {
    ++parenDepth;
    return AngleScanStep11::Continue;
  }
  if (k == TokKind::RParen)
    return parenDepth > 0 ? (--parenDepth, AngleScanStep11::Continue)
                          : AngleScanStep11::Invalid;
  if (k == TokKind::LBracket) {
    ++bracketDepth;
    return AngleScanStep11::Continue;
  }
  if (k == TokKind::RBracket)
    return bracketDepth > 0 ? (--bracketDepth, AngleScanStep11::Continue)
                            : AngleScanStep11::Invalid;
  handled = false;
  return AngleScanStep11::Continue;
}

AngleScanStep11 stepAngleScanTop11(TokKind k, bool insideOuterGeneric,
                                   int &angleDepth) {
  if (k == TokKind::Lt) {
    ++angleDepth;
    return AngleScanStep11::Continue;
  }
  if (k == TokKind::Gt) {
    --angleDepth;
    return angleDepth == 0 ? AngleScanStep11::ClosedNext
                           : AngleScanStep11::Continue;
  }
  if (k == TokKind::Shr) {
    if (angleDepth == 1 && insideOuterGeneric)
      return AngleScanStep11::ClosedHere;
    if (angleDepth < 2)
      return AngleScanStep11::Invalid;
    angleDepth -= 2;
    return angleDepth == 0 ? AngleScanStep11::ClosedNext
                           : AngleScanStep11::Continue;
  }
  if (k == TokKind::GtEq) {
    return (angleDepth == 1 && insideOuterGeneric) ? AngleScanStep11::ClosedHere
                                                   : AngleScanStep11::Invalid;
  }
  return AngleScanStep11::Continue;
}

} // namespace

size_t Parser::scanMatchingGenericAngleEnd11(size_t ltIdx,
                                             bool insideOuterGeneric) const {
  if (ltIdx >= tokens_.size() || tokens_[ltIdx].kind != TokKind::Lt)
    return tokens_.size();
  int angleDepth = 0;
  int parenDepth = 0;
  int bracketDepth = 0;
  for (size_t i = ltIdx;
       i < tokens_.size() && tokens_[i].kind != TokKind::Eof; ++i) {
    bool handled = false;
    AngleScanStep11 s = stepAngleScanNested11(tokens_[i].kind, parenDepth,
                                              bracketDepth, handled);
    if (s == AngleScanStep11::Invalid)
      return tokens_.size();
    if (handled || parenDepth > 0 || bracketDepth > 0)
      continue;
    s = stepAngleScanTop11(tokens_[i].kind, insideOuterGeneric, angleDepth);
    if (s == AngleScanStep11::ClosedNext)
      return i + 1;
    if (s == AngleScanStep11::ClosedHere)
      return i;
    if (s == AngleScanStep11::Invalid)
      return tokens_.size();
  }
  return tokens_.size();
}

std::unique_ptr<ExprAST> Parser::parseGenericConstArgExpr11() {
  auto left = parseSum();
  while (check(TokKind::Shl)) {
    Token op = advance();
    auto right = parseSum();
    left = makeBinary(BinaryOpKind::Shl, op.loc, std::move(left),
                      std::move(right));
  }
  return left;
}

// @req EBNF-112
// @req NSX-8.9-002
GenericArgAST Parser::parseOneGenericArg11(bool allowNamed) {
  addReq("EBNF-112");
  addReq("NSX-8.9-002");
  GenericArgAST arg;
  arg.loc = peek().loc;
  if (allowNamed && check(TokKind::Ident) && peek(1).kind == TokKind::Assign) {
    arg.paramName = advance().text;
    advance(); // '='
  }
  if (check(TokKind::KwBit)) {
    arg.isBracketBits = true;
    SourceLoc wLoc;
    arg.widthExpr = parseBitTypeWidth11(wLoc);
    arg.loc = SourceLoc::span(arg.loc, lastConsumedLoc());
    return arg;
  }
  if (check(TokKind::Ident) && peek(1).kind == TokKind::Lt &&
      scanMatchingGenericAngleEnd11(idx_ + 1, /*insideOuterGeneric=*/true) <
          tokens_.size()) {
    arg.targetName = advance().text;
    arg.subArgs = parseGenericArgs11();
    arg.loc = SourceLoc::span(arg.loc, lastConsumedLoc());
    return arg;
  }
  arg.expr = parseGenericConstArgExpr11();
  if (arg.expr && arg.expr->kind == ExprAST::Kind::Ident &&
      arg.expr->genericArgs.empty()) {
    arg.targetName = arg.expr->name;
  }
  arg.loc = SourceLoc::span(arg.loc, lastConsumedLoc());
  return arg;
}

// @req EBNF-112
// @req NSX-8.9-002
std::vector<GenericArgAST> Parser::parseGenericArgs11() {
  addReq("EBNF-112");
  addReq("NSX-8.9-002");
  std::vector<GenericArgAST> args;
  expect(TokKind::Lt, "expected '<' for generic arguments");
  if (check(TokKind::Gt) || check(TokKind::Shr)) {
    errorAtCurrent("E2001", "generic argument list cannot be empty",
                   "NSX-8.9-002");
    expectCloseGenericAngle11();
    return args;
  }
  bool seenPos = false;
  bool seenNamed = false;
  auto recordOrder = [&](const GenericArgAST &a) {
    if (a.paramName.empty())
      seenPos = true;
    else
      seenNamed = true;
  };
  args.push_back(parseOneGenericArg11(/*allowNamed=*/true));
  recordOrder(args.back());
  while (match(TokKind::Comma)) {
    if (check(TokKind::Gt) || check(TokKind::Shr))
      break;
    args.push_back(parseOneGenericArg11(/*allowNamed=*/true));
    recordOrder(args.back());
  }
  if (seenPos && seenNamed) {
    diag_.error("E2001", "parse", args.front().loc,
                "cannot mix positional and named generic arguments",
                "NSX-8.9-002");
  }
  expectCloseGenericAngle11();
  return args;
}

// @req EBNF-112
// @req NSX-8.9-001
GenericParamAST Parser::parseOneGenericParam11(bool allowModuleProto) {
  addReq("EBNF-112");
  addReq("NSX-8.9-001");
  GenericParamAST gp;
  gp.loc = peek().loc;
  if (match(TokKind::KwConst)) {
    gp.kind = GenericParamAST::Kind::ConstInt;
    gp.loc = peek().loc;
    gp.name = parseIdent("expected constant parameter name after 'const'");
    if (match(TokKind::Assign)) {
      gp.hasDefault = true;
      gp.defaultLoc = peek().loc;
      gp.defaultArg.loc = gp.defaultLoc;
      gp.defaultArg.expr = parseGenericConstArgExpr11();
    }
    return gp;
  }
  gp.name = parseIdent("expected generic parameter name");
  if (match(TokKind::Colon)) {
    gp.kind = GenericParamAST::Kind::ModuleProto;
    if (!allowModuleProto) {
      diag_.error("E2001", "parse", gp.loc,
                  "module protocol parameter is only permitted on 'declare' "
                  "or 'module'",
                  "NSX-8.9-001");
    }
    gp.protoLoc = peek().loc;
    gp.protoName = parseIdent("expected protocol 'declare' name after ':'");
    if (check(TokKind::Lt))
      gp.protoArgs = parseGenericArgs11();
    if (match(TokKind::Assign)) {
      gp.hasDefault = true;
      gp.defaultLoc = peek().loc;
      gp.defaultArg = parseOneGenericArg11(/*allowNamed=*/false);
    }
    return gp;
  }
  gp.kind = GenericParamAST::Kind::Type;
  if (match(TokKind::Assign)) {
    gp.hasDefault = true;
    gp.defaultLoc = peek().loc;
    gp.defaultArg = parseOneGenericArg11(/*allowNamed=*/false);
  }
  return gp;
}

// @req EBNF-112
// @req NSX-8.9-001
std::vector<GenericParamAST> Parser::parseGenericParams11(bool allowModuleProto) {
  addReq("EBNF-112");
  addReq("NSX-8.9-001");
  std::vector<GenericParamAST> params;
  expect(TokKind::Lt, "expected '<' for generic parameter list");
  if (check(TokKind::Gt) || check(TokKind::Shr)) {
    errorAtCurrent("E2001", "generic parameter list cannot be empty",
                   "NSX-8.9-001");
    expectCloseGenericAngle11();
    return params;
  }
  params.push_back(parseOneGenericParam11(allowModuleProto));
  while (match(TokKind::Comma)) {
    if (check(TokKind::Gt) || check(TokKind::Shr))
      break;
    params.push_back(parseOneGenericParam11(allowModuleProto));
  }
  expectCloseGenericAngle11();
  return params;
}

void Parser::synchronizeTop11() {
  while (!atEnd() && !check(TokKind::HashLBracket) && !check(TokKind::KwPub) &&
         !check(TokKind::KwImport) && !check(TokKind::KwEnum) &&
         !check(TokKind::KwStruct) && !check(TokKind::KwConst) &&
         !check(TokKind::KwFunc) && !check(TokKind::KwParamInt) &&
         !check(TokKind::KwParamStr) && !check(TokKind::KwDeclare) &&
         !check(TokKind::KwModule)) {
    advance();
  }
}

// @req EBNF-113
// @req NSX-8.10-003
ImportDeclAST Parser::parseImportDecl11() {
  addReq("EBNF-113");
  addReq("NSX-8.10-003");
  ImportDeclAST imp;
  imp.loc = peek().loc;
  expect(TokKind::KwImport, "expected 'import'");
  imp.pkgLoc = peek().loc;
  imp.targetPackage = parseIdent("expected package name after 'import'");
  if (!expect(TokKind::ColonColon, "expected '::' after package name in 'import'")) {
    synchronizeTop11();
    return imp;
  }
  if (match(TokKind::Star)) {
    imp.isGlob = true;
  } else if (match(TokKind::LBrace)) {
    if (check(TokKind::RBrace)) {
      errorAtCurrent("E2001", "'import' symbol group cannot be empty",
                     "NSX-8.10-003");
    } else {
      SourceLoc sLoc = peek().loc;
      imp.symbols.push_back(parseIdent("expected symbol name in 'import' group"));
      imp.symbolLocs.push_back(sLoc);
      while (match(TokKind::Comma)) {
        if (check(TokKind::RBrace))
          break;
        SourceLoc nLoc = peek().loc;
        imp.symbols.push_back(
            parseIdent("expected symbol name in 'import' group"));
        imp.symbolLocs.push_back(nLoc);
      }
    }
    expect(TokKind::RBrace, "expected '}' to close 'import' symbol group");
  } else {
    SourceLoc sLoc = peek().loc;
    imp.symbols.push_back(parseIdent("expected symbol name or '*' after '::'"));
    imp.symbolLocs.push_back(sLoc);
  }
  expect(TokKind::Semicolon, "expected ';' after 'import' declaration");
  imp.loc = SourceLoc::span(imp.loc, lastConsumedLoc());
  return imp;
}

// @req EBNF-100
// @req NSX-8.1-001
void Parser::parseTopItem11(SourceUnitAST &unit) {
  std::vector<AttributeAST> attrs;
  if (check(TokKind::HashLBracket))
    attrs = parseAttributeList();
  bool isPub = match(TokKind::KwPub);

  if (check(TokKind::KwImport)) {
    if (!attrs.empty()) {
      addReq("NSX-8.1-006");
      diag_.error("E2001", "parse", attrs.front().loc,
                  "attributes are not permitted on 'import'", "NSX-8.1-006");
    }
    if (isPub) {
      addReq("NSX-8.10-002");
      diag_.error("E2001", "parse", tokens_[idx_ - 1].loc,
                  "'pub' is not permitted on 'import'", "NSX-8.10-002");
    }
    size_t idx = unit.imports.size();
    unit.imports.push_back(parseImportDecl11());
    unit.order.emplace_back(SourceUnitAST::TopItemKind::Import, idx);
    return;
  }

  if (check(TokKind::KwEnum)) {
    size_t idx = unit.enums.size();
    unit.enums.push_back(parseEnumDef(std::move(attrs), isPub));
    unit.order.emplace_back(SourceUnitAST::TopItemKind::Enum, idx);
    return;
  }
  if (check(TokKind::KwStruct)) {
    size_t idx = unit.structs.size();
    unit.structs.push_back(parseStructDef11(std::move(attrs), isPub));
    unit.order.emplace_back(SourceUnitAST::TopItemKind::Struct, idx);
    return;
  }
  if (check(TokKind::KwDeclare)) {
    size_t idx = unit.declares.size();
    unit.declares.push_back(parseDeclare11(std::move(attrs), isPub));
    unit.order.emplace_back(SourceUnitAST::TopItemKind::Declare, idx);
    return;
  }
  if (check(TokKind::KwModule)) {
    size_t idx = unit.modules.size();
    unit.modules.push_back(parseModule11(std::move(attrs), isPub));
    unit.order.emplace_back(SourceUnitAST::TopItemKind::Module, idx);
    return;
  }
  if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwFunc) {
    size_t idx = unit.constFuncs.size();
    unit.constFuncs.push_back(
        parseConstFuncDef(std::move(attrs), isPub, /*hasConstKw=*/true));
    unit.order.emplace_back(SourceUnitAST::TopItemKind::ConstFunc, idx);
    return;
  }
  if (check(TokKind::KwFunc)) {
    size_t idx = unit.constFuncs.size();
    unit.constFuncs.push_back(
        parseConstFuncDef(std::move(attrs), isPub, /*hasConstKw=*/false));
    unit.order.emplace_back(SourceUnitAST::TopItemKind::ConstFunc, idx);
    return;
  }
  if (check(TokKind::KwConst)) {
    size_t idx = unit.topConsts.size();
    unit.topConsts.push_back(parseConstDecl(std::move(attrs), isPub));
    unit.order.emplace_back(SourceUnitAST::TopItemKind::Const, idx);
    return;
  }
  if (!attrs.empty()) {
    addReq("NSX-8.1-006");
    diag_.error("E2001", "parse", attrs.front().loc,
                "attributes are only permitted on 'enum' or 'match'",
                "NSX-8.1-006");
  }
  if (!isPub && (check(TokKind::KwParamInt) || check(TokKind::KwParamStr))) {
    auto params = parseParamDecls();
    for (auto &pr : params) {
      size_t idx = unit.topParams.size();
      unit.topParams.push_back(std::move(pr));
      unit.order.emplace_back(SourceUnitAST::TopItemKind::Param, idx);
    }
    return;
  }
  errorAtCurrent(
      "E2001",
      "expected 'enum', 'struct', 'const', 'declare', or 'module' at top level");
  synchronizeTop11();
}

// @req EBNF-100
SourceUnitAST Parser::parseUnit11() {
  SourceUnitAST unit;
  unit.edition = LanguageEdition::V1_1;
  addReq("EBNF-100");
  addReq("NSX-8.1-001");
  while (!atEnd()) {
    size_t beforeIdx = idx_;
    parseTopItem11(unit);
    if (idx_ == beforeIdx && !atEnd())
      advance();
  }
  return unit;
}

// @req EBNF-102
// @req NSX-8.2-001
ConstDeclAST Parser::parseConstDecl(std::vector<AttributeAST> attrs,
                                    bool isPub) {
  addReq("EBNF-102");
  addReq("NSX-8.2-001");
  ConstDeclAST cd;
  cd.attrs = std::move(attrs);
  cd.isPub = isPub;
  cd.loc = peek().loc;
  expect(TokKind::KwConst, "expected 'const'");
  if (check(TokKind::KwBit) &&
      (peek(1).kind == TokKind::Lt || peek(1).kind == TokKind::Ident)) {
    cd.hasExplicitWidth = true;
    cd.widthExpr = parseBitTypeWidth11(cd.widthLoc);
  } else if (match(TokKind::KwInteger)) {
    cd.isIntegerType = true;
  } else if (check(TokKind::Ident) && peek(1).kind == TokKind::Lt) {
    size_t afterGt = scanMatchingGenericAngleEnd11(idx_ + 1);
    if (afterGt < tokens_.size() && tokens_[afterGt].kind == TokKind::Ident) {
      cd.typeLoc = peek().loc;
      cd.typeName = advance().text;
      cd.typeGenericArgs = parseGenericArgs11();
    }
  } else if (check(TokKind::Ident) && peek(1).kind == TokKind::Ident) {
    cd.typeLoc = peek().loc;
    cd.typeName = advance().text;
  }
  SourceLoc nameLoc = peek().loc;
  cd.name = parseIdent("expected constant identifier after 'const'");
  if (cd.name != "<invalid>")
    cd.loc = nameLoc;
  if (expect(TokKind::Assign, "expected '=' in 'const' declaration")) {
    cd.valueExpr = parseExpr();
  } else {
    cd.valueExpr = makeErrorExpr(peek().loc);
  }
  expect(TokKind::Semicolon, "expected ';' after 'const' declaration");
  return cd;
}

// @req EBNF-111
TypeSpec11AST Parser::parseTypeSpec11(const char *errMsg) {
  TypeSpec11AST ts;
  ts.loc = peek().loc;
  if (check(TokKind::KwBit)) {
    ts.isBracketBits = true;
    SourceLoc wLoc;
    ts.widthExpr = parseBitTypeWidth11(wLoc);
    ts.loc = SourceLoc::span(ts.loc, lastConsumedLoc());
    return ts;
  }
  if (match(TokKind::KwInteger)) {
    ts.isInteger = true;
    return ts;
  }
  ts.typeName = parseIdent(errMsg);
  if (check(TokKind::Lt))
    ts.genericArgs = parseGenericArgs11();
  return ts;
}

// @req EBNF-111
// @req NSX-8.8-001
ConstFuncDefAST Parser::parseConstFuncDef(std::vector<AttributeAST> attrs,
                                          bool isPub, bool hasConstKw) {
  addReq("EBNF-111");
  addReq("NSX-8.8-001");
  size_t diagBefore = diag_.diags.size();
  ConstFuncDefAST fn;
  fn.attrs = std::move(attrs);
  fn.isPub = isPub;
  fn.loc = peek().loc;
  if (hasConstKw)
    expect(TokKind::KwConst, "expected 'const'");
  expect(TokKind::KwFunc, "expected 'func'");
  SourceLoc nameLoc = peek().loc;
  fn.name = parseIdent("expected function name after 'func'");
  if (fn.name != "<invalid>")
    fn.loc = nameLoc;
  if (check(TokKind::Lt))
    fn.genericParams = parseGenericParams11(/*allowModuleProto=*/false);
  if (expect(TokKind::LParen, "expected '(' after function name")) {
    if (!check(TokKind::RParen)) {
      auto parseOneParam = [&]() {
        ConstFuncParamAST prm;
        prm.type = parseTypeSpec11("expected parameter type in 'const func'");
        prm.loc = peek().loc;
        prm.name = parseIdent("expected parameter name in 'const func'");
        fn.params.push_back(std::move(prm));
      };
      parseOneParam();
      while (match(TokKind::Comma))
        parseOneParam();
    }
    recoverCloseParen("expected ')' after function parameters");
  }
  if (expect(TokKind::Colon, "expected ':' and return type in 'const func'")) {
    fn.returnType = parseTypeSpec11("expected return type after ':'");
  }
  parseBracedStmtsInto(fn.stmts, "expected '{' for 'const func' body",
                       "expected '}' to close 'const func'");
  fn.hasParseError = (diag_.diags.size() > diagBefore);
  return fn;
}

EnumVariantAST Parser::parseOneEnumVariant() {
  EnumVariantAST v;
  v.loc = peek().loc;
  v.name = parseIdent("expected variant name in 'enum'");
  if (match(TokKind::Assign)) {
    v.hasExplicitValue = true;
    v.valueExpr = parseExpr();
  }
  return v;
}

// @req EBNF-105
// @req NSX-8.3-001
EnumDefAST Parser::parseEnumDef(std::vector<AttributeAST> attrs, bool isPub) {
  addReq("EBNF-105");
  addReq("NSX-8.3-001");
  size_t diagBefore = diag_.diags.size();
  EnumDefAST ed;
  ed.attrs = std::move(attrs);
  ed.isPub = isPub;
  ed.loc = peek().loc;
  expect(TokKind::KwEnum, "expected 'enum'");
  SourceLoc nameLoc = peek().loc;
  ed.name = parseIdent("expected enum name after 'enum'");
  if (ed.name != "<invalid>")
    ed.loc = nameLoc;
  if (check(TokKind::Lt))
    ed.genericParams = parseGenericParams11(/*allowModuleProto=*/false);
  if (match(TokKind::Colon)) {
    // @req NSX-8.3-002
    addReq("NSX-8.3-002");
    ed.hasExplicitWidth = true;
    if (check(TokKind::KwBit)) {
      ed.widthExpr = parseBitTypeWidth11(ed.widthLoc);
    } else {
      errorAtCurrent("E2001",
                     "expected 'bit' or 'bit<width>' after ':' in 'enum'",
                     "NSX-8.3-002");
      ed.widthLoc = peek().loc;
      ed.widthExpr = makeErrorExpr(ed.widthLoc);
    }
  }
  if (!expect(TokKind::LBrace, "expected '{' in 'enum' definition")) {
    ed.hasParseError = true;
    return ed;
  }
  if (check(TokKind::RBrace)) {
    errorAtCurrent("E2001", "'enum' definition requires at least one variant",
                   "NSX-8.3-001");
  } else {
    ed.variants.push_back(parseOneEnumVariant());
    while (match(TokKind::Comma)) {
      if (check(TokKind::RBrace))
        break;
      ed.variants.push_back(parseOneEnumVariant());
    }
  }
  expect(TokKind::RBrace, "expected '}' to close 'enum' definition");
  match(TokKind::Semicolon);
  ed.hasParseError = (diag_.diags.size() > diagBefore);
  return ed;
}

std::unique_ptr<ExprAST>
Parser::parseBracketWidthSpec11(SourceLoc &widthLocOut, const char *closeMsg) {
  widthLocOut = peek().loc;
  std::unique_ptr<ExprAST> expr;
  if (check(TokKind::RBracket)) {
    errorAtCurrent("E2001", "expected width expression inside '[]'");
    expr = makeErrorExpr(widthLocOut);
  } else {
    expr = parseExpr();
    if (expr)
      widthLocOut = SourceLoc::span(widthLocOut, expr->loc);
  }
  recoverCloseBracket(closeMsg);
  return expr;
}

// @req EBNF-112
// @req NSX-8.6-007
std::unique_ptr<ExprAST> Parser::parseBitTypeWidth11(SourceLoc &widthLocOut) {
  addReq("EBNF-112");
  addReq("NSX-8.6-007");
  Token bitTok = peek();
  expect(TokKind::KwBit, "expected 'bit'");
  widthLocOut = bitTok.loc;
  if (!match(TokKind::Lt)) {
    auto one = std::make_unique<ExprAST>();
    one->kind = ExprAST::Kind::UIntLit;
    one->loc = bitTok.loc;
    one->uintText = "1";
    return one;
  }
  SourceLoc exprStart = peek().loc;
  std::unique_ptr<ExprAST> expr;
  if (check(TokKind::Gt) || check(TokKind::Shr)) {
    errorAtCurrent("E2001", "expected bitwidth expression inside 'bit<...>'",
                   "NSX-8.6-007");
    expr = makeErrorExpr(exprStart);
  } else {
    expr = parseGenericConstArgExpr11();
    if (expr)
      widthLocOut = SourceLoc::span(bitTok.loc, expr->loc);
  }
  expectCloseGenericAngle11();
  return expr;
}

namespace {

struct StructLinePrefix11 {
  std::string typeName;
  SourceLoc typeLoc;
  std::vector<GenericArgAST> typeGenericArgs;
  bool hasPrefixWidth = false;
  SourceLoc prefixWidthLoc;
  std::unique_ptr<ExprAST> prefixWidthExpr;
};

bool applyStructLinePrefix11(StructLinePrefix11 &pfx, StructMemberAST &m,
                             bool takeFirstExpr,
                             const std::vector<StructBodyItemAST> &out,
                             DiagnosticEngine &diag) {
  bool hasPrefix = !pfx.typeName.empty() || pfx.hasPrefixWidth;
  if (hasPrefix && m.arrayCountExpr) {
    diag.error("E2001", "parse", m.widthLoc,
               "typed struct member cannot specify a second '[width]' "
               "dimension",
               "NSX-8.7-001");
    m.widthExpr = std::move(m.arrayCountExpr);
    m.widthLoc = m.arrayCountLoc;
    m.arrayCountExpr.reset();
  }
  m.typeName = pfx.typeName;
  m.typeLoc = pfx.typeLoc;
  m.typeGenericArgs =
      takeFirstExpr ? std::move(pfx.typeGenericArgs)
                    : ed11_detail::Edition11Lowerer::cloneGenericArgsBasic(
                          out.back().member.typeGenericArgs);
  bool promotedArray = false;
  if (!pfx.typeName.empty() && m.widthExpr) {
    promotedArray = true;
    m.arrayCountExpr = std::move(m.widthExpr);
    m.arrayCountLoc = m.widthLoc;
    return promotedArray;
  }
  if (!pfx.hasPrefixWidth) {
    if (m.arrayCountExpr) {
      m.hasPrefixWidth = true;
      return true;
    }
    return false;
  }
  m.hasPrefixWidth = true;
  if (m.widthExpr) {
    promotedArray = true;
    m.arrayCountExpr = std::move(m.widthExpr);
    m.arrayCountLoc = m.widthLoc;
  }
  m.widthLoc = pfx.prefixWidthLoc;
  m.widthExpr = takeFirstExpr
                    ? std::move(pfx.prefixWidthExpr)
                    : ed11_detail::Edition11Lowerer::cloneExprBasic(
                          out.back().member.widthExpr.get());
  return promotedArray;
}

} // namespace

void Parser::parseStructMemberLine11(std::vector<StructBodyItemAST> &out,
                                     std::vector<std::string> &poisoned) {
  size_t iterStart = idx_;
  StructLinePrefix11 pfx;
  if (check(TokKind::KwBit) &&
      (peek(1).kind == TokKind::Lt || peek(1).kind == TokKind::Ident)) {
    pfx.hasPrefixWidth = true;
    pfx.prefixWidthExpr = parseBitTypeWidth11(pfx.prefixWidthLoc);
  } else if (check(TokKind::Ident) && peek(1).kind == TokKind::Lt &&
             scanMatchingGenericAngleEnd11(idx_ + 1) < tokens_.size()) {
    pfx.typeLoc = peek().loc;
    pfx.typeName = advance().text;
    pfx.typeGenericArgs = parseGenericArgs11();
  } else if (check(TokKind::Ident) && peek(1).kind == TokKind::Ident) {
    pfx.typeLoc = peek().loc;
    pfx.typeName = advance().text;
  }
  StructMemberAST first = parseOneStructMember();
  if (first.name == "<invalid>") {
    synchronizeStructMember(iterStart, poisoned);
    return;
  }
  if (applyStructLinePrefix11(pfx, first, /*takeFirstExpr=*/true, out, diag_)) {
    // @req NSX-8.7-001
    addReq("NSX-8.7-001");
  }
  out.push_back(StructBodyItemAST{false, std::move(first), nullptr});
  bool hadInvalid = false;
  while (match(TokKind::Comma)) {
    if (check(TokKind::RBrace) || check(TokKind::Semicolon)) {
      errorAtCurrent("E2001", "expected member name in struct");
      break;
    }
    StructMemberAST next = parseOneStructMember();
    if (next.name == "<invalid>") {
      hadInvalid = true;
      break;
    }
    if (applyStructLinePrefix11(pfx, next, /*takeFirstExpr=*/false, out, diag_))
      addReq("NSX-8.7-001");
    out.push_back(StructBodyItemAST{false, std::move(next), nullptr});
  }
  bool missingSemi =
      !hadInvalid &&
      !expect(TokKind::Semicolon, "expected ';' after struct member");
  if (hadInvalid ||
      (missingSemi && !check(TokKind::Ident) && !check(TokKind::KwBit))) {
    synchronizeStructMember(iterStart, poisoned);
  }
}

std::unique_ptr<ExprAST> Parser::parseConstIfHeaderCond() {
  expect(TokKind::KwConst, "expected 'const'");
  expect(TokKind::KwIf, "expected 'if' after 'const'");
  if (expect(TokKind::LParen, "expected '(' after 'const if'")) {
    auto cond = parseExpr();
    recoverCloseParen("expected ')' after 'const if' condition");
    return cond;
  }
  return makeErrorExpr(peek().loc);
}

void Parser::parseBracedStmtsInto(std::vector<std::unique_ptr<StmtAST>> &out,
                                  const char *openMsg, const char *closeMsg) {
  if (!expect(TokKind::LBrace, openMsg))
    return;
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t iterStart = idx_;
    auto child = parseStmt();
    if (child)
      out.push_back(std::move(child));
    if (idx_ == iterStart && !atEnd())
      advance();
  }
  expect(TokKind::RBrace, closeMsg);
}

// @req EBNF-103
// @req NSX-8.2-003
std::unique_ptr<ConstIfStructAST>
Parser::parseConstIfStruct(std::vector<std::string> &poisoned) {
  addReq("EBNF-103");
  addReq("NSX-8.2-003");
  auto cif = std::make_unique<ConstIfStructAST>();
  cif->loc = peek().loc;
  cif->cond = parseConstIfHeaderCond();
  if (expect(TokKind::LBrace, "expected '{' in 'const if'")) {
    parseStructItems11(cif->thenItems, poisoned);
    expect(TokKind::RBrace, "expected '}' to close 'const if'");
  }
  if (match(TokKind::KwElse)) {
    if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwIf) {
      StructBodyItemAST nested;
      nested.isConstIf = true;
      nested.constIf = parseConstIfStruct(poisoned);
      cif->elseItems.push_back(std::move(nested));
    } else if (expect(TokKind::LBrace, "expected '{' after 'else'")) {
      parseStructItems11(cif->elseItems, poisoned);
      expect(TokKind::RBrace, "expected '}' to close 'else'");
    }
  }
  return cif;
}

void Parser::parseStructItems11(std::vector<StructBodyItemAST> &out,
                                std::vector<std::string> &poisoned) {
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t iterStart = idx_;
    if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwIf) {
      StructBodyItemAST item;
      item.isConstIf = true;
      item.constIf = parseConstIfStruct(poisoned);
      out.push_back(std::move(item));
    } else {
      parseStructMemberLine11(out, poisoned);
    }
    if (idx_ == iterStart && !atEnd())
      advance();
  }
}

// @req EBNF-103
StructDefAST Parser::parseStructDef11(std::vector<AttributeAST> attrs,
                                      bool isPub) {
  addReq("EBNF-103");
  addReq("EBNF-054");
  addReq("NSX-1.5-017");
  size_t diagBefore = diag_.diags.size();
  StructDefAST sd;
  sd.attrs = std::move(attrs);
  sd.isPub = isPub;
  if (!beginStructDefHeader(sd))
    return sd;
  parseStructItems11(sd.bodyItems, sd.poisonedNames);
  finishStructDefFooter(sd, diagBefore);
  return sd;
}

// @req EBNF-103
PortDeclAST Parser::parsePortDecl11(std::vector<std::string> *poisoned) {
  addReq("EBNF-103");
  addReq("EBNF-004");
  size_t startIdx = idx_;
  PortDeclAST p;
  p.dir = parsePortDirKeyword();
  if (check(TokKind::KwBit) &&
      (peek(1).kind == TokKind::Lt || peek(1).kind == TokKind::Ident)) {
    p.hasPrefixWidth = true;
    p.prefixWidthExpr = parseBitTypeWidth11(p.prefixWidthLoc);
  } else if (check(TokKind::Ident) && peek(1).kind == TokKind::Lt &&
             scanMatchingGenericAngleEnd11(idx_ + 1) < tokens_.size()) {
    p.typeLoc = peek().loc;
    p.typeName = advance().text;
    p.typeGenericArgs = parseGenericArgs11();
  } else if (check(TokKind::Ident) && peek(1).kind == TokKind::Ident) {
    p.typeLoc = peek().loc;
    p.typeName = advance().text;
  }
  parsePortSignalListAndSemi(p, startIdx, poisoned);
  if (p.hasPrefixWidth || !p.typeName.empty()) {
    for (auto &sig : p.signals) {
      if (sig.arrayCountExpr) {
        // @req NSX-8.7-001
        addReq("NSX-8.7-001");
        diag_.error("E2001", "parse", sig.widthLoc,
                    "typed port declaration cannot specify a second '[width]' "
                    "dimension",
                    "NSX-8.7-001");
        sig.widthExpr = std::move(sig.arrayCountExpr);
        sig.widthLoc = sig.arrayCountLoc;
        sig.arrayCountExpr.reset();
      }
    }
  }
  return p;
}

std::unique_ptr<ConstIfDeclareAST>
Parser::parseConstIfDeclare(DeclareAST &owner) {
  addReq("EBNF-103");
  addReq("NSX-8.2-003");
  auto cif = std::make_unique<ConstIfDeclareAST>();
  cif->loc = peek().loc;
  cif->cond = parseConstIfHeaderCond();
  if (expect(TokKind::LBrace, "expected '{' in 'const if'")) {
    parseDeclareItems11(cif->thenItems, owner);
    expect(TokKind::RBrace, "expected '}' to close 'const if'");
  }
  if (match(TokKind::KwElse)) {
    if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwIf) {
      DeclareBodyItemAST nested;
      nested.kind = DeclareBodyItemAST::Kind::ConstIf;
      nested.constIf = parseConstIfDeclare(owner);
      cif->elseItems.push_back(std::move(nested));
    } else if (expect(TokKind::LBrace, "expected '{' after 'else'")) {
      parseDeclareItems11(cif->elseItems, owner);
      expect(TokKind::RBrace, "expected '}' to close 'else'");
    }
  }
  return cif;
}

void Parser::parseDeclareItems11(std::vector<DeclareBodyItemAST> &out,
                                 DeclareAST &owner) {
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t memberStart = idx_;
    if (check(TokKind::KwInput) || check(TokKind::KwOutput) ||
        check(TokKind::KwInout)) {
      DeclareBodyItemAST item;
      item.kind = DeclareBodyItemAST::Kind::Port;
      item.port = parsePortDecl11(&owner.poisonedNames);
      out.push_back(std::move(item));
    } else if (check(TokKind::KwFuncIn) || check(TokKind::KwFuncOut)) {
      auto k = check(TokKind::KwFuncIn) ? ControlPortDeclAST::Kind::FuncIn
                                        : ControlPortDeclAST::Kind::FuncOut;
      advance();
      DeclareBodyItemAST item;
      item.kind = DeclareBodyItemAST::Kind::ControlPort;
      item.controlPorts =
          parseControlPortDecls(k, 0, &owner.poisonedNames, true);
      out.push_back(std::move(item));
    } else if (check(TokKind::KwParamInt) || check(TokKind::KwParamStr)) {
      DeclareBodyItemAST item;
      item.kind = DeclareBodyItemAST::Kind::Param;
      item.params = parseParamDecls(&owner.poisonedNames, true);
      out.push_back(std::move(item));
    } else if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwIf) {
      DeclareBodyItemAST item;
      item.kind = DeclareBodyItemAST::Kind::ConstIf;
      item.constIf = parseConstIfDeclare(owner);
      out.push_back(std::move(item));
    } else if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwFunc) {
      DeclareBodyItemAST item;
      item.kind = DeclareBodyItemAST::Kind::ConstFunc;
      item.constFunc = std::make_unique<ConstFuncDefAST>(
          parseConstFuncDef({}, /*isPub=*/false, /*hasConstKw=*/true));
      out.push_back(std::move(item));
    } else if (check(TokKind::KwConst)) {
      DeclareBodyItemAST item;
      item.kind = DeclareBodyItemAST::Kind::Const;
      item.constDecl = parseConstDecl({}, false);
      out.push_back(std::move(item));
    } else {
      errorAtCurrent("E2001", "expected port, control port, or 'const' in 'declare'");
      synchronizeDeclareMember(memberStart, owner.poisonedNames);
    }
    if (idx_ == memberStart && !atEnd())
      advance();
  }
}

DeclareAST Parser::parseDeclare11(std::vector<AttributeAST> attrs, bool isPub) {
  addReq("EBNF-103");
  addReq("EBNF-001");
  size_t diagBefore = diag_.diags.size();
  DeclareAST d;
  d.attrs = std::move(attrs);
  d.isPub = isPub;
  if (!beginDeclareHeader(d))
    return d;
  parseDeclareItems11(d.bodyItems, d);
  finishDeclareFooter(d, diagBefore);
  return d;
}

ModuleAST Parser::parseModule11(std::vector<AttributeAST> attrs, bool isPub) {
  addReq("EBNF-103");
  addReq("EBNF-002");
  addReq("EBNF-035");
  size_t diagBefore = diag_.diags.size();
  ModuleAST m;
  m.attrs = std::move(attrs);
  m.isPub = isPub;
  m.isEdition11 = true;
  m.loc = peek().loc;
  expect(TokKind::KwModule, "expected 'module'");
  SourceLoc nameLoc = peek().loc;
  m.name = parseIdent("expected module name after 'module'");
  if (m.name != "<invalid>")
    m.loc = nameLoc;
  if (check(TokKind::Lt))
    m.genericParams = parseGenericParams11(/*allowModuleProto=*/true);
  if (match(TokKind::Colon)) {
    // @req EBNF-112
    // @req NSX-8.9-005
    addReq("EBNF-112");
    addReq("NSX-8.9-005");
    m.protoLoc = peek().loc;
    m.protoName = parseIdent("expected protocol 'declare' name after ':'");
    if (check(TokKind::Lt))
      m.protoArgs = parseGenericArgs11();
  }
  if (!expect(TokKind::LBrace, "expected '{' after module header")) {
    m.hasParseError = true;
    m.endLoc = m.loc;
    return m;
  }
  parseModuleBodyAndCloseBrace(m, diagBefore);
  return m;
}

bool Parser::startsBitTypedVarOrMemDecl11() const {
  if (!check(TokKind::KwBit))
    return false;
  size_t afterBit = idx_ + 1;
  if (afterBit < tokens_.size() && tokens_[afterBit].kind == TokKind::Lt)
    afterBit = scanMatchingGenericAngleEnd11(afterBit);
  if (afterBit >= tokens_.size())
    return false;
  TokKind nk = tokens_[afterBit].kind;
  return nk == TokKind::KwWire || nk == TokKind::KwReg ||
         nk == TokKind::KwVariable || nk == TokKind::KwMem;
}

bool Parser::startsGenericTypedOrSubmodDecl11() const {
  if (!check(TokKind::Ident) || peek(1).kind != TokKind::Lt)
    return false;
  size_t afterGt = scanMatchingGenericAngleEnd11(idx_ + 1);
  if (afterGt >= tokens_.size())
    return false;
  TokKind nk = tokens_[afterGt].kind;
  return nk == TokKind::KwWire || nk == TokKind::KwReg ||
         nk == TokKind::KwVariable || nk == TokKind::KwMem ||
         nk == TokKind::Ident;
}

bool Parser::startsDeclToken11(bool inSeq) const {
  if (check(TokKind::KwConst) && peek(1).kind != TokKind::KwIf &&
      peek(1).kind != TokKind::KwFor) {
    return true;
  }
  if (startsBitTypedVarOrMemDecl11() || startsGenericTypedOrSubmodDecl11())
    return true;
  if (check(TokKind::Ident) &&
      (peek(1).kind == TokKind::KwVariable || peek(1).kind == TokKind::KwMem)) {
    return true;
  }
  return startsDeclToken(inSeq);
}

// @req EBNF-109
// @req NSX-8.6-003
void Parser::parseTypedMemDeclarators11(DeclItemAST &d, TypedMemPrefix11 pfx,
                                        size_t startIdx) {
  addReq("EBNF-109");
  addReq("NSX-8.6-003");
  expect(TokKind::KwMem, "expected 'mem'");
  d.kind = DeclItemAST::Kind::Mem;
  bool hasPrefixW = (pfx.prefixWidthExpr != nullptr);
  bool hadInvalid = false;
  auto parseItem = [&](bool first) {
    MemDeclAST md = parseOneMemDecl();
    if (md.name == "<invalid>")
      hadInvalid = true;
    if (md.widthExpr) {
      diag_.error("E2001", "parse", md.widthLoc,
                  "typed 'mem' declaration cannot specify a second '[width]'");
      md.widthExpr.reset();
    }
    md.elemTypeName = pfx.typeName;
    md.elemTypeLoc = pfx.typeLoc;
    md.elemTypeGenericArgs =
        first ? std::move(pfx.typeGenericArgs)
              : ed11_detail::Edition11Lowerer::cloneGenericArgsBasic(
                    d.mems.front().elemTypeGenericArgs);
    md.hasPrefixWidth = hasPrefixW;
    md.prefixWidthLoc = pfx.prefixWidthLoc;
    if (hasPrefixW) {
      md.prefixWidthExpr =
          first ? std::move(pfx.prefixWidthExpr)
                : ed11_detail::Edition11Lowerer::cloneExprBasic(
                      d.mems.front().prefixWidthExpr.get());
    }
    d.mems.push_back(std::move(md));
  };
  parseItem(true);
  while (match(TokKind::Comma))
    parseItem(false);
  finishModuleDeclSemicolon(startIdx, hadInvalid,
                            "expected ';' after typed 'mem' declaration");
}

void Parser::parseTypedVarDeclarators11(StructVarDeclAST &svd,
                                        size_t startIdx) {
  if (match(TokKind::KwReg)) {
    svd.isReg = true;
  } else if (match(TokKind::KwVariable)) {
    svd.isVariable = true;
  } else {
    expect(TokKind::KwWire, "expected 'wire', 'reg', or 'variable'");
  }
  bool allowInit = svd.isReg || svd.isVariable;
  StructVarItemAST first = parseOneStructVarItem(allowInit);
  bool hadInvalid = (first.name == "<invalid>");
  svd.vars.push_back(std::move(first));
  while (match(TokKind::Comma)) {
    StructVarItemAST next = parseOneStructVarItem(allowInit);
    if (next.name == "<invalid>")
      hadInvalid = true;
    svd.vars.push_back(std::move(next));
  }
  finishModuleDeclSemicolon(startIdx, hadInvalid,
                            "expected ';' after typed variable declaration");
}

// @req EBNF-103
// @req NSX-8.6-007
DeclItemAST Parser::parseBitTypedVarOrMemDecl11() {
  addReq("EBNF-103");
  size_t startIdx = idx_;
  SourceLoc typeLoc = peek().loc;
  SourceLoc prefixWidthLoc;
  auto prefixWidthExpr = parseBitTypeWidth11(prefixWidthLoc);
  DeclItemAST d;
  if (check(TokKind::KwMem)) {
    parseTypedMemDeclarators11(
        d, {"", typeLoc, {}, std::move(prefixWidthExpr), prefixWidthLoc},
        startIdx);
    return d;
  }
  d.kind = DeclItemAST::Kind::StructVar;
  d.structVar.typeLoc = typeLoc;
  d.structVar.hasPrefixWidth = true;
  d.structVar.prefixWidthLoc = prefixWidthLoc;
  d.structVar.prefixWidthExpr = std::move(prefixWidthExpr);
  parseTypedVarDeclarators11(d.structVar, startIdx);
  return d;
}

DeclItemAST Parser::parseIdentTypedVarOrMemDecl11() {
  addReq("EBNF-103");
  size_t startIdx = idx_;
  SourceLoc typeLoc = peek().loc;
  std::string typeName = parseIdent("expected type name");
  std::vector<GenericArgAST> gargs;
  if (check(TokKind::Lt))
    gargs = parseGenericArgs11();
  DeclItemAST d;
  if (check(TokKind::KwMem)) {
    parseTypedMemDeclarators11(
        d, {typeName, typeLoc, std::move(gargs), nullptr, SourceLoc{}},
        startIdx);
    return d;
  }
  d.kind = DeclItemAST::Kind::StructVar;
  d.structVar.typeLoc = typeLoc;
  d.structVar.structName = std::move(typeName);
  d.structVar.typeGenericArgs = std::move(gargs);
  parseTypedVarDeclarators11(d.structVar, startIdx);
  return d;
}

// @req EBNF-103
// @req EBNF-112
// @req NSX-8.9-002
DeclItemAST Parser::parseGenericSubmoduleDecl11() {
  addReq("EBNF-103");
  addReq("EBNF-112");
  addReq("NSX-8.9-002");
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = DeclItemAST::Kind::Submodule;
  d.submodule.typeLoc = peek().loc;
  d.submodule.moduleName = parseIdent("expected module type name");
  d.submodule.moduleGenericArgs = parseGenericArgs11();
  parseSubmoduleInstanceListAndSemi(d, startIdx);
  return d;
}

bool Parser::tryParseDecl11(DeclItemAST &out) {
  if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwFunc) {
    out.kind = DeclItemAST::Kind::ConstFunc;
    out.constFunc = std::make_unique<ConstFuncDefAST>(
        parseConstFuncDef({}, /*isPub=*/false, /*hasConstKw=*/true));
    return true;
  }
  if (check(TokKind::KwConst)) {
    out.kind = DeclItemAST::Kind::Const;
    out.constDecl = std::make_unique<ConstDeclAST>(parseConstDecl({}, false));
    return true;
  }
  if (startsBitTypedVarOrMemDecl11()) {
    out = parseBitTypedVarOrMemDecl11();
    return true;
  }
  if (check(TokKind::Ident) && peek(1).kind == TokKind::Lt) {
    size_t afterGt = scanMatchingGenericAngleEnd11(idx_ + 1);
    if (afterGt < tokens_.size()) {
      TokKind nk = tokens_[afterGt].kind;
      if (nk == TokKind::KwWire || nk == TokKind::KwReg ||
          nk == TokKind::KwVariable || nk == TokKind::KwMem) {
        out = parseIdentTypedVarOrMemDecl11();
        return true;
      }
      if (nk == TokKind::Ident) {
        out = parseGenericSubmoduleDecl11();
        return true;
      }
    }
  }
  if (check(TokKind::Ident) &&
      (peek(1).kind == TokKind::KwWire || peek(1).kind == TokKind::KwReg ||
       peek(1).kind == TokKind::KwVariable || peek(1).kind == TokKind::KwMem)) {
    out = parseIdentTypedVarOrMemDecl11();
    return true;
  }
  return false;
}

// @req EBNF-103
// @req EBNF-107
// @req NSX-8.2-003
std::unique_ptr<StmtAST> Parser::parseConstIfStmt() {
  addReq("EBNF-103");
  addReq("EBNF-107");
  addReq("NSX-8.2-003");
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = false;
  auto st = std::make_unique<StmtAST>();
  st->kind = StmtAST::Kind::ConstIf;
  st->loc = peek().loc;
  st->cond = parseConstIfHeaderCond();
  parseBracedStmtsInto(st->stmts, "expected '{' in 'const if'",
                       "expected '}' to close 'const if'");
  if (match(TokKind::KwElse)) {
    st->constIfHasElse = true;
    if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwIf) {
      st->elseStmts.push_back(parseConstIfStmt());
    } else {
      parseBracedStmtsInto(st->elseStmts, "expected '{' after 'else'",
                           "expected '}' to close 'else'");
    }
  }
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return st;
}

// @req EBNF-104
// @req NSX-8.2-005
std::unique_ptr<StmtAST> Parser::parseConstForStmt() {
  addReq("EBNF-104");
  addReq("NSX-8.2-005");
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = false;
  auto st = std::make_unique<StmtAST>();
  st->kind = StmtAST::Kind::ConstFor;
  st->loc = peek().loc;
  expect(TokKind::KwConst, "expected 'const'");
  expect(TokKind::KwFor, "expected 'for' after 'const'");
  if (expect(TokKind::LParen, "expected '(' after 'const for'")) {
    st->lhsLoc = peek().loc;
    st->lhsName = parseIdent("expected loop variable name in 'const for'");
    expect(TokKind::KwIn, "expected 'in' after loop variable in 'const for'");
    st->lhsExpr = parseExpr();
    if (match(TokKind::DotDotEq)) {
      st->constForInclusive = true;
    } else if (!match(TokKind::DotDot)) {
      errorAtCurrent("E2001", "expected '..' or '..=' in 'const for' range");
    }
    st->rhs = parseExpr();
    recoverCloseParen("expected ')' after 'const for' range");
  } else {
    st->lhsExpr = makeErrorExpr(peek().loc);
    st->rhs = makeErrorExpr(peek().loc);
  }
  parseBracedStmtsInto(st->stmts, "expected '{' for 'const for' body",
                       "expected '}' to close 'const for'");
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return st;
}

std::unique_ptr<StmtAST> Parser::parseAttributedStmt11() {
  auto attrs = parseAttributeList();
  if (check(TokKind::KwMatch))
    return parseMatchStmt(std::move(attrs));
  auto st = parseStmt();
  if (!st) {
    if (!attrs.empty()) {
      addReq("NSX-8.1-006");
      diag_.error("E2001", "parse", attrs.front().loc,
                  "attributes in statements are only permitted on 'match'",
                  "NSX-8.1-006");
    }
    return nullptr;
  }
  if ((st->kind == StmtAST::Kind::Assign || st->kind == StmtAST::Kind::Return) &&
      st->rhs && st->rhs->kind == ExprAST::Kind::Match) {
    for (auto &a : attrs)
      st->rhs->attrs.push_back(std::move(a));
    return st;
  }
  st->attrs = std::move(attrs);
  return st;
}

bool Parser::startsCompoundMatchArmStmt() const {
  switch (peek().kind) {
  case TokKind::LBrace:
  case TokKind::Semicolon:
  case TokKind::KwAlt:
  case TokKind::KwAny:
  case TokKind::KwIf:
  case TokKind::KwMatch:
  case TokKind::KwConst:
  case TokKind::KwSeq:
  case TokKind::KwWhile:
  case TokKind::KwFor:
  case TokKind::KwGoto:
    return true;
  case TokKind::HashLBracket: {
    size_t scan = idx_;
    while (scan < tokens_.size() &&
           tokens_[scan].kind == TokKind::HashLBracket) {
      int depth = 0;
      ++scan;
      while (scan < tokens_.size() && tokens_[scan].kind != TokKind::Eof) {
        if (tokens_[scan].kind == TokKind::LBracket)
          ++depth;
        else if (tokens_[scan].kind == TokKind::RBracket) {
          if (depth == 0) {
            ++scan;
            break;
          }
          --depth;
        }
        ++scan;
      }
    }
    return scan < tokens_.size() && tokens_[scan].kind == TokKind::KwMatch;
  }
  default:
    return false;
  }
}

MatchStmtArmAST Parser::parseOneMatchStmtArm() {
  MatchStmtArmAST arm;
  arm.loc = peek().loc;
  arm.pattern = parseMatchPattern();
  expect(TokKind::FatArrow, "expected '=>' after match pattern");
  if (startsCompoundMatchArmStmt()) {
    bool isBlock = check(TokKind::LBrace);
    bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
    allowCommaAsSimpleStmtTerminator_ = false;
    arm.body = parseStmt();
    allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
    if (isBlock) {
      if (!match(TokKind::Comma))
        match(TokKind::Semicolon);
    } else {
      match(TokKind::Comma);
    }
    return arm;
  }
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = true;
  arm.body = parseStmt();
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return arm;
}

// @req EBNF-107
// @req NSX-8.4-001
std::unique_ptr<StmtAST> Parser::parseMatchStmt(std::vector<AttributeAST> attrs) {
  addReq("EBNF-107");
  addReq("NSX-8.4-001");
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = false;
  auto st = std::make_unique<StmtAST>();
  st->kind = StmtAST::Kind::Match;
  st->attrs = std::move(attrs);
  st->loc = peek().loc;
  expect(TokKind::KwMatch, "expected 'match'");
  if (expect(TokKind::LParen, "expected '(' after 'match'")) {
    st->matchTargets = parseMatchTargets();
    recoverCloseParen("expected ')' after 'match' target");
  }
  if (expect(TokKind::LBrace, "expected '{' to open 'match' arms")) {
    if (check(TokKind::RBrace)) {
      errorAtCurrent("E2001", "'match' requires at least one arm",
                     "NSX-8.4-003");
    }
    while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
      size_t armStart = idx_;
      st->matchArms.push_back(parseOneMatchStmtArm());
      if (idx_ == armStart && !atEnd())
        advance();
    }
    expect(TokKind::RBrace, "expected '}' to close 'match' statement");
  }
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return st;
}

std::vector<std::unique_ptr<ExprAST>> Parser::parseMatchTargets() {
  std::vector<std::unique_ptr<ExprAST>> targets;
  targets.push_back(parseExpr());
  while (match(TokKind::Comma))
    targets.push_back(parseExpr());
  return targets;
}

// @req EBNF-107
// @req NSX-8.4-001
std::unique_ptr<ExprAST> Parser::parseMatchExpr(std::vector<AttributeAST> attrs) {
  addReq("EBNF-107");
  addReq("NSX-8.4-001");
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = false;
  auto me = std::make_unique<ExprAST>();
  me->kind = ExprAST::Kind::Match;
  me->attrs = std::move(attrs);
  me->loc = peek().loc;
  expect(TokKind::KwMatch, "expected 'match'");
  if (expect(TokKind::LParen, "expected '(' after 'match'")) {
    me->children = parseMatchTargets();
    recoverCloseParen("expected ')' after 'match' target");
  }
  if (!expect(TokKind::LBrace, "expected '{' to open 'match' expression")) {
    allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
    return me;
  }
  if (check(TokKind::RBrace)) {
    errorAtCurrent("E2001", "'match' expression requires at least one arm",
                   "NSX-8.4-003");
  } else {
    while (!atEnd() && !check(TokKind::RBrace)) {
      MatchExprArmAST arm;
      arm.loc = peek().loc;
      arm.pattern = parseMatchPattern();
      expect(TokKind::FatArrow, "expected '=>' after match pattern");
      arm.body = parseExpr();
      me->matchArms.push_back(std::move(arm));
      if (!match(TokKind::Comma) && !match(TokKind::Semicolon))
        break;
      if (check(TokKind::RBrace))
        break;
    }
  }
  expect(TokKind::RBrace, "expected '}' to close 'match' expression");
  me->loc = SourceLoc::span(me->loc, lastConsumedLoc());
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return me;
}

std::unique_ptr<ExprAST> Parser::parsePatternLiteralExpr(bool allowWildcardQ) {
  SourceLoc startLoc = peek().loc;
  bool neg = match(TokKind::Minus);
  auto maybeNegate = [&](std::unique_ptr<ExprAST> lit, const SourceLoc &endLoc) {
    if (!neg)
      return lit;
    auto un = std::make_unique<ExprAST>();
    un->kind = ExprAST::Kind::Unary;
    un->unaryOp = UnaryOpKind::Negate;
    un->loc = SourceLoc::span(startLoc, endLoc);
    un->children.push_back(std::move(lit));
    return un;
  };
  if (check(TokKind::UInt)) {
    Token t = advance();
    auto lit = std::make_unique<ExprAST>();
    lit->kind = ExprAST::Kind::UIntLit;
    lit->loc = t.loc;
    lit->uintText = t.text;
    return maybeNegate(std::move(lit), t.loc);
  }
  if (check(TokKind::BitsLit)) {
    Token t = advance();
    auto lit = std::make_unique<ExprAST>();
    lit->kind = ExprAST::Kind::BitsLit;
    lit->loc = t.loc;
    lit->bitWidth = t.bitWidth;
    lit->hexVal = t.hexVal;
    lit->zMaskHex = t.zMaskHex;
    lit->hasZ = t.hasZ;
    return maybeNegate(std::move(lit), t.loc);
  }
  if (check(TokKind::NamedBitsLit)) {
    Token t = advance();
    if (neg || (!allowWildcardQ && t.hasWildcardQ)) {
      addReq("NSX-8.4-002");
      errorAt(t, "E2001", "invalid pattern literal bound", "NSX-8.4-002");
      return makeErrorExpr(t.loc);
    }
    auto lit = std::make_unique<ExprAST>();
    lit->kind = ExprAST::Kind::NamedBitsLit;
    lit->loc = t.loc;
    lit->name = t.namedWidthIdent;
    lit->namedRadix = t.namedRadix;
    lit->uintText = t.namedDigits;
    lit->hasWildcardQ = t.hasWildcardQ;
    return lit;
  }
  if (check(TokKind::PatternBitsLit)) {
    Token t = advance();
    if (neg || !allowWildcardQ) {
      addReq("NSX-8.4-002");
      errorAt(t, "E2001",
              "wildcard '?' bit-string pattern cannot be negated or used as a "
              "range bound",
              "NSX-8.4-002");
      return makeErrorExpr(t.loc);
    }
    auto lit = std::make_unique<ExprAST>();
    lit->kind = ExprAST::Kind::PatternBitsLit;
    lit->loc = t.loc;
    lit->bitWidth = t.bitWidth;
    lit->hexVal = t.hexVal;
    lit->zMaskHex = t.zMaskHex;
    lit->hasZ = t.hasZ;
    lit->qMaskHex = t.qMaskHex;
    lit->hasWildcardQ = true;
    return lit;
  }
  errorAtCurrent("E2001", "expected literal or enum variant in match pattern",
                 "NSX-8.4-002");
  return makeErrorExpr(startLoc);
}

std::unique_ptr<PatternAST> Parser::parsePatternRangeBound() {
  auto p = std::make_unique<PatternAST>();
  p->loc = peek().loc;
  if (check(TokKind::Ident) && peek(1).kind == TokKind::ColonColon) {
    p->kind = PatternAST::Kind::EnumVariant;
    p->typeName = advance().text;
    advance(); // '::'
    if (check(TokKind::Lt)) {
      p->typeGenericArgs = parseGenericArgs11();
      expect(TokKind::ColonColon, "expected '::' after generic enum type");
    }
    p->variantName = parseIdent("expected enum variant name after '::'");
    p->loc = SourceLoc::span(p->loc, lastConsumedLoc());
    return p;
  }
  p->kind = PatternAST::Kind::Literal;
  p->litExpr = parsePatternLiteralExpr(/*allowWildcardQ=*/false);
  p->loc = p->litExpr->loc;
  return p;
}

// @req EBNF-108
// @req NSX-8.4-002
std::unique_ptr<PatternAST> Parser::parseMatchPatternItem() {
  addReq("EBNF-108");
  SourceLoc startLoc = peek().loc;
  if (match(TokKind::Underscore)) {
    auto p = std::make_unique<PatternAST>();
    p->kind = PatternAST::Kind::Wildcard;
    p->loc = tokens_[idx_ - 1].loc;
    return p;
  }
  if (match(TokKind::LParen)) {
    auto tup = std::make_unique<PatternAST>();
    tup->kind = PatternAST::Kind::Tuple;
    tup->loc = startLoc;
    tup->items.push_back(parseMatchPattern());
    if (!match(TokKind::Comma)) {
      errorAtCurrent("E2001",
                     "tuple pattern requires at least two comma-separated "
                     "elements");
    } else {
      tup->items.push_back(parseMatchPattern());
      while (match(TokKind::Comma))
        tup->items.push_back(parseMatchPattern());
    }
    recoverCloseParen("expected ')' to close tuple pattern");
    tup->loc = SourceLoc::span(startLoc, lastConsumedLoc());
    return tup;
  }
  if (check(TokKind::Ident)) {
    if (peek(1).kind != TokKind::ColonColon) {
      Token badId = advance();
      addReq("NSX-8.4-002");
      errorAt(badId, "E2001",
              "bare identifier '" + badId.text +
                  "' is not permitted in 'match' pattern",
              "NSX-8.4-002");
      auto err = std::make_unique<PatternAST>();
      err->kind = PatternAST::Kind::Error;
      err->loc = badId.loc;
      return err;
    }
    auto ev = std::make_unique<PatternAST>();
    ev->kind = PatternAST::Kind::EnumVariant;
    ev->loc = startLoc;
    ev->typeName = advance().text;
    advance(); // '::'
    if (check(TokKind::Lt)) {
      ev->typeGenericArgs = parseGenericArgs11();
      expect(TokKind::ColonColon, "expected '::' after generic enum type");
    }
    ev->variantName = parseIdent("expected enum variant name after '::'");
    ev->loc = SourceLoc::span(startLoc, lastConsumedLoc());
    if (match(TokKind::DotDotEq)) {
      auto rng = std::make_unique<PatternAST>();
      rng->kind = PatternAST::Kind::Range;
      rng->loc = startLoc;
      rng->rangeLo = std::move(ev);
      rng->rangeHi = parsePatternRangeBound();
      rng->loc = SourceLoc::span(startLoc, lastConsumedLoc());
      return rng;
    }
    return ev;
  }
  auto litExpr = parsePatternLiteralExpr(/*allowWildcardQ=*/true);
  auto atom = std::make_unique<PatternAST>();
  atom->kind = (litExpr->kind == ExprAST::Kind::Error)
                   ? PatternAST::Kind::Error
                   : PatternAST::Kind::Literal;
  atom->loc = litExpr->loc;
  bool hadWildcard = litExpr->hasWildcardQ;
  atom->litExpr = std::move(litExpr);
  if (match(TokKind::DotDotEq)) {
    if (hadWildcard) {
      addReq("NSX-8.4-002");
      errorAt(tokens_[idx_ - 1], "E2001",
              "wildcard '?' literal cannot be used as a range bound",
              "NSX-8.4-002");
    }
    auto rng = std::make_unique<PatternAST>();
    rng->kind = PatternAST::Kind::Range;
    rng->loc = startLoc;
    rng->rangeLo = std::move(atom);
    rng->rangeHi = parsePatternRangeBound();
    rng->loc = SourceLoc::span(startLoc, lastConsumedLoc());
    return rng;
  }
  return atom;
}

std::unique_ptr<PatternAST> Parser::parseMatchPattern() {
  auto first = parseMatchPatternItem();
  if (!check(TokKind::Pipe))
    return first;
  SourceLoc startLoc = first->loc;
  auto orPat = std::make_unique<PatternAST>();
  orPat->kind = PatternAST::Kind::Or;
  orPat->items.push_back(std::move(first));
  while (match(TokKind::Pipe))
    orPat->items.push_back(parseMatchPatternItem());
  orPat->loc = SourceLoc::span(startLoc, lastConsumedLoc());
  return orPat;
}

// @req EBNF-106
// @req NSX-8.3-006
// @req NSX-8.6-007
std::unique_ptr<ExprAST> Parser::parseBitWidthCastExpr11() {
  addReq("EBNF-106");
  addReq("NSX-8.6-007");
  SourceLoc startLoc = peek().loc;
  SourceLoc wLoc;
  auto wExpr = parseBitTypeWidth11(wLoc);
  if (!check(TokKind::Apostrophe) && !check(TokKind::Hash)) {
    errorAtCurrent("E2001",
                   "expected '\\'' or '#' after 'bit' type in expression");
    return makeErrorExpr(startLoc);
  }
  Token opTok = advance();
  if (opTok.kind == TokKind::Apostrophe &&
      (atEnd() || peek().loc.line != opTok.loc.line ||
       peek().loc.column != opTok.loc.column + 1)) {
    addReq("NSX-A.2-014");
    errorAtCurrent("E1009",
                   "whitespace is not allowed immediately after '\\''");
  }
  auto valExpr = parseWidthCastOperand();
  auto wc = std::make_unique<ExprAST>();
  wc->kind = ExprAST::Kind::WidthCast;
  wc->loc = SourceLoc::span(startLoc, lastConsumedLoc());
  wc->isSignedCast = (opTok.kind == TokKind::Hash);
  wc->isBracketWidthCast = true;
  wc->children.push_back(std::move(wExpr));
  wc->children.push_back(std::move(valExpr));
  return wc;
}

// @req EBNF-110
// @req NSX-8.6-005
// @req NSX-8.6-006
std::unique_ptr<ExprAST> Parser::parseTypeQueryCall11(const Token &bt) {
  addReq("EBNF-110");
  bool isWidthOf = (bt.text == "_widthof");
  addReq(isWidthOf ? "NSX-8.6-005" : "NSX-8.6-006");
  auto node = std::make_unique<ExprAST>();
  node->kind = isWidthOf ? ExprAST::Kind::WidthOf : ExprAST::Kind::Clog2;
  node->loc = bt.loc;
  node->name = bt.text;
  if (!expect(TokKind::LParen, "expected '(' after '" + bt.text + "'"))
    return makeErrorExpr(bt.loc);
  if (isWidthOf && check(TokKind::KwBit)) {
    node->isBracketWidthCast = true;
    SourceLoc wLoc;
    node->children.push_back(parseBitTypeWidth11(wLoc));
  } else if (isWidthOf && check(TokKind::Ident) && peek(1).kind == TokKind::Lt) {
    size_t afterGt = scanMatchingGenericAngleEnd11(idx_ + 1);
    if (afterGt < tokens_.size() && tokens_[afterGt].kind == TokKind::RParen) {
      Token idTok = advance();
      auto te = ed11_detail::Edition11Lowerer::makeIdentExpr(idTok.text,
                                                             idTok.loc);
      te->genericArgs = parseGenericArgs11();
      node->children.push_back(std::move(te));
    } else {
      node->children.push_back(parseExpr());
    }
  } else {
    node->children.push_back(parseExpr());
  }
  recoverCloseParen("expected ')' after '" + bt.text + "' argument");
  node->loc = SourceLoc::span(bt.loc, lastConsumedLoc());
  return node;
}

bool Parser::isStructLiteralAhead11() const {
  if (!check(TokKind::LBrace))
    return false;
  if (peek(1).kind == TokKind::RBrace)
    return true;
  return peek(1).kind == TokKind::Ident &&
         (peek(2).kind == TokKind::Assign || peek(2).kind == TokKind::Comma);
}

// @req EBNF-110
// @req NSX-8.6-004
std::unique_ptr<ExprAST>
Parser::parseStructLiteralExpr11(std::unique_ptr<ExprAST> typeExpr) {
  addReq("EBNF-110");
  addReq("NSX-8.6-004");
  SourceLoc startLoc = typeExpr->loc;
  auto sl = std::make_unique<ExprAST>();
  sl->kind = ExprAST::Kind::StructLit;
  sl->name = typeExpr->name;
  sl->genericArgs = std::move(typeExpr->genericArgs);
  sl->loc = startLoc;
  expect(TokKind::LBrace, "expected '{' in struct literal");
  if (check(TokKind::RBrace)) {
    errorAtCurrent("E2001", "struct literal requires at least one field",
                   "NSX-8.6-004");
  } else {
    auto parseField = [&]() {
      CallArgAST fa;
      fa.loc = peek().loc;
      fa.paramName = parseIdent("expected field name in struct literal");
      if (match(TokKind::Assign)) {
        fa.expr = parseExpr();
      } else {
        fa.expr = ed11_detail::Edition11Lowerer::makeIdentExpr(fa.paramName,
                                                               fa.loc);
      }
      sl->callArgs.push_back(std::move(fa));
    };
    parseField();
    while (match(TokKind::Comma)) {
      if (check(TokKind::RBrace))
        break;
      parseField();
    }
  }
  expect(TokKind::RBrace, "expected '}' to close struct literal");
  sl->loc = SourceLoc::span(startLoc, lastConsumedLoc());
  return sl;
}

std::unique_ptr<ExprAST> Parser::tryParsePrimaryLead11() {
  TokKind k = peek().kind;
  if (k == TokKind::KwMatch)
    return parseMatchExpr({});
  if (k == TokKind::HashLBracket) {
    auto attrs = parseAttributeList();
    return parseMatchExpr(std::move(attrs));
  }
  if (k == TokKind::KwBit &&
      (peek(1).kind == TokKind::Lt || peek(1).kind == TokKind::Apostrophe ||
       peek(1).kind == TokKind::Hash)) {
    return parseBitWidthCastExpr11();
  }
  if (k == TokKind::PatternBitsLit) {
    Token bad = advance();
    addReq("NSX-8.1-005");
    errorAt(bad, "E2001",
            "wildcard '?' in bit-string literal is only permitted in 'match' "
            "patterns",
            "NSX-8.1-005");
    return makeErrorExpr(bad.loc);
  }
  return nullptr;
}

} // namespace nsx::fe::parser_detail
