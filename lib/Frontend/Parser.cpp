// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Parser.h"

#include "ParserInternal.h"
#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Token.h"

#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nsx::fe {
namespace parser_detail {

SourceUnitAST Parser::parseUnit() {
  SourceUnitAST unit;
  // @req EBNF-031
  // @req EBNF-093
  // @req NSX-A.1-001
  addReq("EBNF-031");
  addReq("EBNF-093");
  addReq("NSX-A.1-001");

  while (!atEnd()) {
    size_t beforeIdx = idx_;
    if (check(TokKind::KwStruct)) {
      size_t idx = unit.structs.size();
      unit.structs.push_back(parseStructDef());
      unit.order.emplace_back(SourceUnitAST::TopItemKind::Struct, idx);
    } else if (check(TokKind::KwParamInt) || check(TokKind::KwParamStr)) {
      auto params = parseParamDecls();
      for (auto &pr : params) {
        size_t idx = unit.topParams.size();
        unit.topParams.push_back(std::move(pr));
        unit.order.emplace_back(SourceUnitAST::TopItemKind::Param, idx);
      }
    } else if (check(TokKind::KwDeclare)) {
      size_t idx = unit.declares.size();
      unit.declares.push_back(parseDeclare());
      unit.order.emplace_back(SourceUnitAST::TopItemKind::Declare, idx);
    } else if (check(TokKind::KwModule)) {
      size_t idx = unit.modules.size();
      unit.modules.push_back(parseModule());
      unit.order.emplace_back(SourceUnitAST::TopItemKind::Module, idx);
    } else {
      if (peek().text == "enum" || peek().text == "const" ||
          peek().text == "pub") {
        // @req NSX-8.1-001
        addReq("NSX-8.1-001");
      }
      errorAtCurrent("E2001", "expected 'struct', 'declare', or 'module' at top level");
      synchronizeTop(&unit);
    }
    if (idx_ == beforeIdx && !atEnd())
      advance();
  }
  return unit;
}


bool Parser::expectSemicolonWithFixIt(const std::string &msg, const char *reqId,
                              const char *fixItDesc) {
  if (check(TokKind::Semicolon)) {
    advance();
    return true;
  }
  std::vector<FixItEdit> fixits;
  if (idx_ > 0) {
    const SourceLoc &prev = lastConsumedLoc();
    SourceLoc insertPt{prev.file, prev.resolvedEndLine(),
                       prev.resolvedEndColumn()};
    fixits.push_back(FixItEdit::insert(insertPt, ";", fixItDesc));
  }
  errorAtCurrent("E2001", msg, reqId, std::move(fixits));
  return false;
}

bool Parser::expectStmtSemicolon(const std::string &msg) {
  // @req NSX-1.1-013
  // @req NSX-1.1-014
  // @req NSX-3.4-007
  addReqOnce(seenStmtSemicolon_, "NSX-1.1-013");
  addReqOnce(seenStmtSemicolon_, "NSX-1.1-014");
  addReqOnce(seenStmtSemicolon_, "NSX-3.4-007");
  if (allowCommaAsSimpleStmtTerminator_) {
    if (match(TokKind::Comma) || match(TokKind::Semicolon))
      return true;
    if (check(TokKind::RBrace))
      return true;
  }
  return expectSemicolonWithFixIt(msg, "NSX-1.1-013",
                                  "insert ';' at end of statement");
}

bool Parser::isKeywordToken(TokKind k) {
  auto v = static_cast<int>(k);
  return v >= static_cast<int>(TokKind::KwDeclare) &&
         v <= static_cast<int>(TokKind::KwBit);
}

std::string Parser::parseIdent(const std::string &ctxMsg) {
  if (check(TokKind::Ident)) {
    return advance().text;
  }
  if (check(TokKind::Underscore)) {
    addReq("NSX-1.1-004");
    addReq("NSX-8.1-004");
    errorAtCurrent("E2001", "wildcard '_' cannot be used as an identifier",
                   "NSX-1.1-004");
    advance();
    return "<invalid>";
  }
  if (check(TokKind::ReservedUnsupported) || check(TokKind::BuiltinIdent) ||
      isKeywordToken(peek().kind)) {
    if (check(TokKind::KwMatch) || check(TokKind::KwPub) ||
        check(TokKind::KwIn)) {
      // @req NSX-8.1-002
      addReq("NSX-8.1-002");
      errorAtCurrent("E2002",
                     "reserved word '" + peek().text +
                         "' cannot be used as an identifier in Edition 1.1",
                     "NSX-8.1-002");
      advance();
      return "<invalid>";
    }
    addReq("NSX-A.2-004");
    errorAtCurrent("E2002",
                   "reserved word '" + peek().text +
                       "' cannot be used as an identifier",
                   "NSX-A.2-004");
    advance();
    return "<invalid>";
  }
  errorAtCurrent("E2001", ctxMsg);
  return "<invalid>";
}

bool Parser::isTopItemBoundary() const {
  if (edition_ == LanguageEdition::V1_1) {
    if (check(TokKind::KwEnum) && peek(1).kind == TokKind::Ident)
      return true;
    if (check(TokKind::KwPub) &&
        (peek(1).kind == TokKind::KwEnum ||
         peek(1).kind == TokKind::KwStruct ||
         peek(1).kind == TokKind::KwDeclare ||
         peek(1).kind == TokKind::KwModule ||
         peek(1).kind == TokKind::KwConst))
      return true;
  }
  if (check(TokKind::KwStruct) && peek(1).kind == TokKind::Ident &&
      peek(2).kind == TokKind::LBrace)
    return true;
  if (check(TokKind::KwModule) && peek(1).kind == TokKind::Ident &&
      peek(2).kind == TokKind::LBrace)
    return true;
  if (check(TokKind::KwDeclare) && peek(1).kind == TokKind::Ident) {
    TokKind k2 = peek(2).kind;
    return k2 == TokKind::LBrace || k2 == TokKind::KwInterface ||
           k2 == TokKind::KwSimulation;
  }
  return false;
}

bool Parser::canStartDeclareMember() const {
  if (edition_ == LanguageEdition::V1_1 && check(TokKind::KwConst))
    return true;
  return check(TokKind::KwInput) || check(TokKind::KwOutput) ||
         check(TokKind::KwInout) || check(TokKind::KwFuncIn) ||
         check(TokKind::KwFuncOut) || check(TokKind::KwParamInt) ||
         check(TokKind::KwParamStr);
}

bool Parser::isModuleDeclKeyword(TokKind k) {
  switch (k) {
  case TokKind::KwWire:
  case TokKind::KwReg:
  case TokKind::KwMem:
  case TokKind::KwFuncSelf:
  case TokKind::KwProcName:
  case TokKind::KwStateName:
  case TokKind::KwFirstState:
  case TokKind::KwLabelName:
  case TokKind::KwInteger:
  case TokKind::KwVariable:
    return true;
  default:
    return false;
  }
}

bool Parser::isModuleActionKeyword(TokKind k) {
  switch (k) {
  case TokKind::KwSeq:
  case TokKind::KwWhile:
  case TokKind::KwFor:
  case TokKind::KwProc:
  case TokKind::KwState:
  case TokKind::KwGoto:
  case TokKind::KwFinish:
  case TokKind::KwAlt:
  case TokKind::KwAny:
  case TokKind::KwFunc:
  case TokKind::KwGenerate:
  case TokKind::KwReturn:
  case TokKind::KwIf:
  case TokKind::KwMatch:
    return true;
  default:
    return false;
  }
}

bool Parser::isModuleStmtSyncPoint() const {
  return isModuleDeclKeyword(peek().kind) ||
         isModuleActionKeyword(peek().kind) || startsDeclToken();
}

bool Parser::isExprRecoveryStopToken(TokKind k) {
  switch (k) {
  case TokKind::Semicolon:
  case TokKind::RBrace:
  case TokKind::RParen:
  case TokKind::RBracket:
  case TokKind::Comma:
  case TokKind::Colon:
  case TokKind::KwElse:
    return true;
  default:
    return isModuleDeclKeyword(k) ||
           (isModuleActionKeyword(k) && k != TokKind::KwIf);
  }
}

void Parser::synchronizeTop(SourceUnitAST *unit) {
  while (!atEnd() && !check(TokKind::KwStruct) &&
         !check(TokKind::KwParamInt) && !check(TokKind::KwParamStr) &&
         !check(TokKind::KwDeclare) && !check(TokKind::KwModule)) {
    advance();
  }
  (void)unit;
}

void Parser::recordPoisonedIfIdent(std::vector<std::string> *poisoned) const {
  if (poisoned && check(TokKind::Ident))
    poisoned->push_back(peek().text);
}

void Parser::skipBalancedBraces() {
  if (!check(TokKind::LBrace))
    return;
  int depth = 0;
  while (!atEnd()) {
    if (check(TokKind::LBrace)) {
      ++depth;
      advance();
    } else if (check(TokKind::RBrace)) {
      --depth;
      advance();
      if (depth <= 0)
        break;
    } else if (isTopItemBoundary()) {
      break;
    } else {
      advance();
    }
  }
}

bool Parser::isBracketRecoveryStopPoint() const {
  if (canStartDeclareMember() || isModuleStmtSyncPoint())
    return true;
  return check(TokKind::Ident) && peek(1).kind == TokKind::LBracket;
}

void Parser::recoverCloseBracket(const std::string &msg) {
  if (expect(TokKind::RBracket, msg))
    return;
  while (!atEnd() && !check(TokKind::RBracket) &&
         !check(TokKind::Semicolon) && !check(TokKind::Comma) &&
         !check(TokKind::LBrace) && !check(TokKind::RBrace) &&
         !isTopItemBoundary() && !isBracketRecoveryStopPoint()) {
    advance();
  }
  match(TokKind::RBracket);
}

void Parser::recoverCloseParen(const std::string &msg) {
  if (expect(TokKind::RParen, msg))
    return;
  while (!atEnd() && !check(TokKind::RParen) && !check(TokKind::Semicolon) &&
         !check(TokKind::LBrace) && !check(TokKind::RBrace) &&
         !isTopItemBoundary()) {
    advance();
  }
  match(TokKind::RParen);
}

bool Parser::shouldStopSyncAtOuterLevel(SyncMode mode, bool hasStartIdx) const {
  if (check(TokKind::RBrace))
    return true;
  if (mode == SyncMode::DeclareMember)
    return canStartDeclareMember();
  if (mode == SyncMode::ModuleStmt)
    return hasStartIdx && isModuleStmtSyncPoint();
  return false;
}

void Parser::synchronizeUntilBoundary(SyncMode mode, size_t startIdx,
                              std::vector<std::string> *poisoned) {
  int braceDepth = 0;
  const bool hasStartIdx = (startIdx != SIZE_MAX);
  if (hasStartIdx && idx_ == startIdx && !atEnd() &&
      !check(TokKind::RBrace) && !isTopItemBoundary()) {
    if (check(TokKind::Semicolon)) {
      advance();
      return;
    }
    if (check(TokKind::LBrace))
      ++braceDepth;
    recordPoisonedIfIdent(poisoned);
    advance();
  }
  while (!atEnd() && !isTopItemBoundary()) {
    if (braceDepth == 0) {
      if (check(TokKind::Semicolon)) {
        advance();
        return;
      }
      if (shouldStopSyncAtOuterLevel(mode, hasStartIdx))
        return;
    }
    if (check(TokKind::LBrace))
      ++braceDepth;
    else if (check(TokKind::RBrace))
      --braceDepth;
    else
      recordPoisonedIfIdent(poisoned);
    advance();
  }
}

void Parser::synchronizeStructMember(size_t startIdx,
                             std::vector<std::string> &poisoned) {
  synchronizeUntilBoundary(SyncMode::StructMember, startIdx, &poisoned);
}

void Parser::synchronizeDeclareMember(size_t startIdx,
                              std::vector<std::string> &poisoned) {
  synchronizeUntilBoundary(SyncMode::DeclareMember, startIdx, &poisoned);
}

void Parser::synchronizeStmt(size_t startIdx,
                     std::vector<std::string> *poisoned) {
  synchronizeUntilBoundary(SyncMode::ModuleStmt, startIdx, poisoned);
}

uint64_t Parser::parseUIntText(const Token &tok) {
  uint64_t v = 0;
  for (char c : tok.text) {
    if (v > (UINT64_MAX - 9) / 10)
      return UINT64_MAX;
    v = (v * 10) + static_cast<uint64_t>(c - '0');
  }
  return v;
}

StructMemberAST Parser::parseOneStructMember() {
  StructMemberAST m;
  m.loc = peek().loc;
  m.name = parseIdent("expected member name in struct");
  if (match(TokKind::LBracket)) {
    m.widthExpr = parseBracketWidthSpec(
        m.widthLoc, "expected ']' after struct member width");
    if (edition_ == LanguageEdition::V1_1 && match(TokKind::LBracket)) {
      // @req NSX-8.7-001
      addReq("NSX-8.7-001");
      m.arrayCountExpr = std::move(m.widthExpr);
      m.arrayCountLoc = m.widthLoc;
      m.widthExpr = parseBracketWidthSpec(
          m.widthLoc, "expected ']' after struct member width");
    }
  }
  return m;
}

void Parser::parseStructMemberDeclLine(StructDefAST &sd) {
  size_t iterStart = idx_;
  StructMemberAST first = parseOneStructMember();
  if (first.name == "<invalid>") {
    synchronizeStructMember(iterStart, sd.poisonedNames);
    return;
  }
  sd.members.push_back(std::move(first));
  bool hadInvalidName = false;
  while (match(TokKind::Comma)) {
    if (check(TokKind::RBrace) || check(TokKind::Semicolon)) {
      errorAtCurrent("E2001", "expected member name in struct");
      break;
    }
    StructMemberAST next = parseOneStructMember();
    if (next.name == "<invalid>") {
      hadInvalidName = true;
      break;
    }
    sd.members.push_back(std::move(next));
  }
  if (hadInvalidName ||
      !expect(TokKind::Semicolon, "expected ';' after struct member")) {
    if (hadInvalidName || !check(TokKind::Ident))
      synchronizeStructMember(iterStart, sd.poisonedNames);
  }
  if (idx_ == iterStart && !atEnd())
    advance();
}

bool Parser::beginStructDefHeader(StructDefAST &sd) {
  sd.loc = peek().loc;
  expect(TokKind::KwStruct, "expected 'struct'");
  SourceLoc nameLoc = peek().loc;
  sd.name = parseIdent("expected struct name after 'struct'");
  if (sd.name != "<invalid>")
    sd.loc = nameLoc;
  if (edition_ == LanguageEdition::V1_1 && check(TokKind::Lt))
    sd.genericParams = parseGenericParams(/*allowModuleProto=*/false);
  if (!expect(TokKind::LBrace, "expected '{' after struct name")) {
    sd.hasParseError = true;
    return false;
  }
  if (check(TokKind::RBrace))
    errorAtCurrent("E2001", "struct definition requires at least one member");
  return true;
}

void Parser::finishStructDefFooter(StructDefAST &sd, size_t diagBefore) {
  expect(TokKind::RBrace, "expected '}' to close struct definition");
  // @req NSX-1.1-016
  if (!expectSemicolonWithFixIt("expected ';' after struct '}'",
                                "NSX-1.1-016",
                                "insert ';' after struct definition")) {
    addReq("NSX-1.1-016");
  }
  sd.hasParseError = (diag_.diags.size() > diagBefore);
}

// @req EBNF-054
// @req NSX-1.5-017
StructDefAST Parser::parseStructDef() {
  addReq("EBNF-054");
  addReq("NSX-1.5-017");
  size_t diagBefore = diag_.diags.size();
  StructDefAST sd;
  if (!beginStructDefHeader(sd))
    return sd;
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary())
    parseStructMemberDeclLine(sd);
  finishStructDefFooter(sd, diagBefore);
  return sd;
}

// @req EBNF-053
std::vector<ParamDeclAST>
Parser::parseParamDecls(std::vector<std::string> *poisoned,
                bool inDeclare) {
  addReq("EBNF-053");
  size_t startIdx = idx_;
  bool isStr = check(TokKind::KwParamStr);
  if (isStr) {
    // @req NSX-1.5-010
    addReq("NSX-1.5-010");
  }
  advance();
  std::vector<ParamDeclAST> out;
  auto parseOne = [&]() {
    ParamDeclAST p;
    p.isString = isStr;
    p.loc = peek().loc;
    p.name = parseIdent("expected parameter identifier");
    if (match(TokKind::Assign)) {
      p.hasDefault = true;
      p.defaultLoc = peek().loc;
      if (isStr) {
        if (check(TokKind::StringLit)) {
          p.defaultStr = advance().text;
        } else {
          errorAtCurrent("E2001",
                         "expected string literal default for 'param_str'");
        }
      } else {
        p.defaultIntExpr = parseExpr();
      }
    }
    out.push_back(std::move(p));
  };
  parseOne();
  while (match(TokKind::Comma))
    parseOne();
  if (!expect(TokKind::Semicolon,
              "expected ';' after parameter declaration") &&
      inDeclare && poisoned && !canStartDeclareMember() &&
      !check(TokKind::RBrace) && !isTopItemBoundary()) {
    synchronizeDeclareMember(startIdx, *poisoned);
  }
  return out;
}

// @req EBNF-003
void Parser::parseDeclareModifiers(DeclareAST &d) {
  while (check(TokKind::KwInterface) || check(TokKind::KwSimulation)) {
    addReq("EBNF-003");
    if (match(TokKind::KwInterface)) {
      if (d.isInterface || d.isSimulation)
        errorAtCurrent(
            "E2001",
            "cannot combine or repeat 'interface'/'simulation' in 'declare'");
      d.isInterface = true;
      continue;
    }
    advance();
    if (d.isInterface || d.isSimulation) {
      // @req NSX-1.2-022
      addReq("NSX-1.2-022");
      errorAtCurrent(
          "E2001",
          "cannot combine or repeat 'interface'/'simulation' in 'declare'");
    }
    d.isSimulation = true;
  }
}

void Parser::parseDeclareMember(DeclareAST &d) {
  size_t memberStart = idx_;
  if (check(TokKind::KwInput) || check(TokKind::KwOutput) ||
      check(TokKind::KwInout)) {
    d.ports.push_back(parsePortDecl(&d.poisonedNames));
    return;
  }
  if (check(TokKind::KwFuncIn) || check(TokKind::KwFuncOut)) {
    auto k = check(TokKind::KwFuncIn) ? ControlPortDeclAST::Kind::FuncIn
                                      : ControlPortDeclAST::Kind::FuncOut;
    advance();
    auto items =
        parseControlPortDecls(k, d.ports.size(), &d.poisonedNames, true);
    for (auto &cp : items)
      d.controlPorts.push_back(std::move(cp));
    return;
  }
  if (check(TokKind::KwParamInt) || check(TokKind::KwParamStr)) {
    auto params = parseParamDecls(&d.poisonedNames, true);
    for (auto &pr : params)
      d.params.push_back(std::move(pr));
    return;
  }
  errorAtCurrent("E2001", "expected port or control port declaration");
  synchronizeDeclareMember(memberStart, d.poisonedNames);
}

bool Parser::beginDeclareHeader(DeclareAST &d) {
  d.loc = peek().loc;
  expect(TokKind::KwDeclare, "expected 'declare'");
  SourceLoc nameLoc = peek().loc;
  d.name = parseIdent("expected module name after 'declare'");
  if (d.name != "<invalid>")
    d.loc = nameLoc;
  if (edition_ == LanguageEdition::V1_1 && check(TokKind::Lt))
    d.genericParams = parseGenericParams(/*allowModuleProto=*/true);
  parseDeclareModifiers(d);
  if (!expect(TokKind::LBrace, "expected '{' after module name")) {
    d.hasParseError = true;
    d.failedOpenBrace = true;
    d.endLoc = d.loc;
    return false;
  }
  return true;
}

void Parser::finishDeclareFooter(DeclareAST &d, size_t diagBefore) {
  // @req NSX-1.1-015
  SourceLoc closeLoc = peek().loc;
  if (expect(TokKind::RBrace, "expected '}' to close 'declare'")) {
    addReq("NSX-1.1-015");
    d.endLoc = closeLoc;
    d.hasCloseBrace = true;
  } else if (!atEnd()) {
    d.endLoc = peek().loc;
  }
  d.hasParseError = (diag_.diags.size() > diagBefore);
}

// @req EBNF-001
// @req EBNF-032
DeclareAST Parser::parseDeclare() {
  addReq("EBNF-001");
  addReq("EBNF-032");
  size_t diagBefore = diag_.diags.size();
  DeclareAST d;
  if (!beginDeclareHeader(d))
    return d;

  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t iterStart = idx_;
    parseDeclareMember(d);
    if (idx_ == iterStart && !atEnd())
      advance();
  }
  finishDeclareFooter(d, diagBefore);
  return d;
}

PortDeclAST::Dir Parser::parsePortDirKeyword() {
  if (match(TokKind::KwInput))
    return PortDeclAST::Dir::Input;
  if (match(TokKind::KwOutput))
    return PortDeclAST::Dir::Output;
  expect(TokKind::KwInout, "expected 'input', 'output', or 'inout'");
  return PortDeclAST::Dir::Inout;
}

void Parser::parsePortSignalListAndSemi(PortDeclAST &p, size_t startIdx,
                                        std::vector<std::string> *poisoned) {
  p.signals.push_back(parseSig());
  while (match(TokKind::Comma)) {
    if (check(TokKind::Semicolon) || check(TokKind::RBrace) ||
        canStartDeclareMember() || isTopItemBoundary()) {
      errorAtCurrent("E2001", "expected signal identifier");
      break;
    }
    p.signals.push_back(parseSig());
  }
  if (!expect(TokKind::Semicolon, "expected ';' after port declaration") &&
      poisoned && !canStartDeclareMember() && !check(TokKind::RBrace) &&
      !isTopItemBoundary()) {
    synchronizeDeclareMember(startIdx, *poisoned);
  }
}

// @req EBNF-004
// @req EBNF-033
PortDeclAST Parser::parsePortDecl(std::vector<std::string> *poisoned) {
  addReq("EBNF-004");
  addReq("EBNF-033");
  size_t startIdx = idx_;
  PortDeclAST p;
  p.dir = parsePortDirKeyword();
  parsePortSignalListAndSemi(p, startIdx, poisoned);
  return p;
}

void Parser::parseOneSigBracket(SignalDeclAST &s) {
  s.hasExplicitWidth = true;
  s.widthLoc = peek().loc;
  s.widthExpr.reset();
  if (check(TokKind::UInt) && peek(1).kind == TokKind::RBracket) {
    Token wt = advance();
    uint64_t w = parseUIntText(wt);
    s.width = static_cast<int64_t>(w);
  } else if (check(TokKind::Minus) && peek(1).kind == TokKind::UInt &&
             peek(2).kind == TokKind::RBracket) {
    advance();
    Token wt = advance();
    uint64_t w = parseUIntText(wt);
    s.width = -static_cast<int64_t>(w);
    s.widthLoc = SourceLoc::span(s.widthLoc, wt.loc);
  } else if (check(TokKind::RBracket)) {
    errorAtCurrent("E2001", "expected bitwidth expression inside '[]'");
    s.widthExpr = makeErrorExpr(s.widthLoc);
    s.width = 1;
  } else {
    s.widthExpr = parseExpr();
    if (s.widthExpr)
      s.widthLoc = SourceLoc::span(s.widthLoc, s.widthExpr->loc);
    s.width = 1;
  }
  recoverCloseBracket("expected ']' after bitwidth");
}

// @req EBNF-005
// @req EBNF-034
SignalDeclAST Parser::parseSig() {
  addReq("EBNF-005");
  addReq("EBNF-034");
  SignalDeclAST s;
  s.loc = peek().loc;
  s.name = parseIdent("expected signal identifier");
  if (match(TokKind::LBracket)) {
    parseOneSigBracket(s);
    if (edition_ == LanguageEdition::V1_1 && match(TokKind::LBracket)) {
      // @req NSX-8.7-001
      addReq("NSX-8.7-001");
      s.arrayCountLoc = s.widthLoc;
      if (s.widthExpr) {
        s.arrayCountExpr = std::move(s.widthExpr);
      } else {
        auto lit = std::make_unique<ExprAST>();
        lit->kind = ExprAST::Kind::UIntLit;
        lit->loc = s.widthLoc;
        uint64_t mag = s.width < 0 ? static_cast<uint64_t>(-s.width)
                                   : static_cast<uint64_t>(s.width);
        lit->uintText = std::to_string(mag);
        if (s.width < 0) {
          auto neg = std::make_unique<ExprAST>();
          neg->kind = ExprAST::Kind::Unary;
          neg->unaryOp = UnaryOpKind::Negate;
          neg->loc = s.widthLoc;
          neg->children.push_back(std::move(lit));
          s.arrayCountExpr = std::move(neg);
        } else {
          s.arrayCountExpr = std::move(lit);
        }
      }
      parseOneSigBracket(s);
    }
  }
  return s;
}

void Parser::parseModuleBodyAndCloseBrace(ModuleAST &m, size_t diagBefore) {
  auto *prevPoisoned = activePoisonedNames_;
  activePoisonedNames_ = &m.poisonedNames;
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t iterStart = idx_;
    auto st = parseStmt();
    if (st)
      m.stmts.push_back(std::move(st));
    if (idx_ == iterStart && !atEnd())
      advance();
  }
  activePoisonedNames_ = prevPoisoned;

  // @req NSX-1.1-015
  SourceLoc closeLoc = peek().loc;
  if (expect(TokKind::RBrace, "expected '}' to close 'module'")) {
    addReq("NSX-1.1-015");
    m.endLoc = closeLoc;
    m.hasCloseBrace = true;
  } else if (!atEnd()) {
    m.endLoc = peek().loc;
  }
  m.hasParseError = (diag_.diags.size() > diagBefore);
}

// @req EBNF-002
// @req EBNF-035
ModuleAST Parser::parseModule() {
  addReq("EBNF-002");
  addReq("EBNF-035");
  size_t diagBefore = diag_.diags.size();
  ModuleAST m;
  m.loc = peek().loc;
  expect(TokKind::KwModule, "expected 'module'");
  SourceLoc nameLoc = peek().loc;
  m.name = parseIdent("expected module name after 'module'");
  if (m.name != "<invalid>")
    m.loc = nameLoc;
  if (!expect(TokKind::LBrace, "expected '{' after module name")) {
    m.hasParseError = true;
    m.endLoc = m.loc;
    return m;
  }
  parseModuleBodyAndCloseBrace(m, diagBefore);
  return m;
}

void Parser::skipInvalidControlPortWidth() {
  // @req NSX-1.3-011
  addReq("NSX-1.3-011");
  errorAtCurrent("E2001",
                 "control port cannot have a bitwidth specification");
  advance(); // '['
  int depth = 1;
  while (!atEnd() && depth > 0) {
    if (check(TokKind::LBracket))
      ++depth;
    else if (check(TokKind::RBracket))
      --depth;
    advance();
  }
}

ControlPortDeclAST Parser::parseOneControlPortItem(ControlPortDeclAST::Kind kind,
                                           size_t portsCountBefore) {
  ControlPortDeclAST cp;
  cp.kind = kind;
  cp.portsCountBefore = portsCountBefore;
  cp.loc = peek().loc;
  cp.name = parseIdent("expected control port name");
  if (check(TokKind::LBracket)) {
    if (edition_ == LanguageEdition::V1_1) {
      // @req EBNF-109
      // @req NSX-8.7-002
      addReq("EBNF-109");
      addReq("NSX-8.7-002");
      advance(); // '['
      cp.arrayCountExpr = parseBracketWidthSpec(
          cp.arrayCountLoc,
          "expected ']' after control port array element count");
    } else {
      skipInvalidControlPortWidth();
    }
  }
  // @req NSX-1.3-008
  if (!match(TokKind::LParen)) {
    addReq("NSX-1.3-008");
    return cp;
  }
  if (check(TokKind::RParen)) {
    addReq("NSX-1.3-008");
  } else {
    SourceLoc pLoc = peek().loc;
    cp.paramNames.push_back(parseIdent("expected parameter name"));
    cp.paramLocs.push_back(pLoc);
    while (match(TokKind::Comma)) {
      SourceLoc nextLoc = peek().loc;
      cp.paramNames.push_back(parseIdent("expected parameter name"));
      cp.paramLocs.push_back(nextLoc);
    }
  }
  expect(TokKind::RParen, "expected ')' after control port parameter list");
  return cp;
}

// @req EBNF-006
// @req EBNF-081
// @req EBNF-087
std::vector<ControlPortDeclAST>
Parser::parseControlPortDecls(ControlPortDeclAST::Kind kind, size_t portsCountBefore,
                      std::vector<std::string> *poisoned,
                      bool inDeclare) {
  addReq(kind == ControlPortDeclAST::Kind::FuncSelf ? "EBNF-081"
                                                    : "EBNF-006");
  addReq("EBNF-087");
  size_t startIdx = idx_;
  std::vector<ControlPortDeclAST> items;

  items.push_back(parseOneControlPortItem(kind, portsCountBefore));
  while (match(TokKind::Comma))
    items.push_back(parseOneControlPortItem(kind, portsCountBefore));

  // @req NSX-1.3-009
  if (match(TokKind::Colon)) {
    SourceLoc rLoc = peek().loc;
    std::string rName = parseIdent("expected return signal name after ':'");
    if (!items.empty()) {
      items.back().returnName = std::move(rName);
      items.back().returnLoc = rLoc;
    }
  } else {
    addReq("NSX-1.3-009");
  }
  if (!expect(TokKind::Semicolon,
              "expected ';' after control port declaration") &&
      inDeclare && poisoned && !canStartDeclareMember() &&
      !check(TokKind::RBrace) && !isTopItemBoundary()) {
    synchronizeDeclareMember(startIdx, *poisoned);
  }
  return items;
}

void Parser::finishModuleDeclSemicolon(size_t startIdx, bool hadInvalidName,
                               const std::string &semiMsg) {
  if (expect(TokKind::Semicolon, semiMsg))
    return;
  // Preserve exact E2001 pair for `wire w[8] = ...;` whenpeek() is '=' after
  // a valid signal identifier, while recovering immediately on malformed decls.
  if (hadInvalidName || (!check(TokKind::Assign) &&
                         !isModuleStmtSyncPoint() &&
                         !check(TokKind::RBrace) && !isTopItemBoundary())) {
    synchronizeStmt(startIdx, activePoisonedNames_);
  }
}

DeclItemAST Parser::parseSignalListDecl(DeclItemAST::Kind kind,
                                const std::string &semiMsg) {
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = kind;
  SignalDeclAST first = parseSig();
  bool hadInvalid = (first.name == "<invalid>");
  d.wires.push_back(std::move(first));
  while (match(TokKind::Comma)) {
    SignalDeclAST next = parseSig();
    if (next.name == "<invalid>")
      hadInvalid = true;
    d.wires.push_back(std::move(next));
  }
  finishModuleDeclSemicolon(startIdx, hadInvalid, semiMsg);
  return d;
}

MemDeclAST Parser::parseOneMemDecl() {
  MemDeclAST md;
  md.loc = peek().loc;
  md.name = parseIdent("expected memory name after 'mem'");
  if (expect(TokKind::LBracket, "expected '[' and depth after memory name")) {
    md.depthLoc = peek().loc;
    if (check(TokKind::RBracket)) {
      errorAtCurrent("E2001", "expected memory depth inside '[]'");
      md.depthExpr = makeErrorExpr(md.depthLoc);
    } else {
      md.depthExpr = parseExpr();
      md.depthLoc = SourceLoc::span(md.depthLoc, md.depthExpr->loc);
    }
    recoverCloseBracket("expected ']' after memory depth");
  } else {
    md.depthLoc = peek().loc;
    md.depthExpr = makeErrorExpr(md.depthLoc);
  }
  if (match(TokKind::LBracket)) {
    md.widthLoc = peek().loc;
    if (check(TokKind::RBracket)) {
      errorAtCurrent("E2001", "expected memory word width inside '[]'");
      md.widthExpr = makeErrorExpr(md.widthLoc);
    } else {
      md.widthExpr = parseExpr();
      md.widthLoc = SourceLoc::span(md.widthLoc, md.widthExpr->loc);
    }
    recoverCloseBracket("expected ']' after memory word width");
  }
  if (match(TokKind::Assign)) {
    md.hasInit = true;
    md.initLoc = peek().loc;
    if (expect(TokKind::LBrace,
               "expected '{' for memory initializer list")) {
      if (check(TokKind::RBrace)) {
        addReq("EBNF-051");
        errorAtCurrent("E2001", "memory initializer list cannot be empty");
        advance();
      } else {
        md.initVals.push_back(parseExpr());
        while (match(TokKind::Comma))
          md.initVals.push_back(parseExpr());
        expect(TokKind::RBrace, "expected '}' after memory initializer list");
      }
    }
  }
  return md;
}

// @req EBNF-051
DeclItemAST Parser::parseMemDecl() {
  addReq("EBNF-051");
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = DeclItemAST::Kind::Mem;
  MemDeclAST first = parseOneMemDecl();
  bool hadInvalid = (first.name == "<invalid>");
  d.mems.push_back(std::move(first));
  while (match(TokKind::Comma)) {
    MemDeclAST next = parseOneMemDecl();
    if (next.name == "<invalid>")
      hadInvalid = true;
    d.mems.push_back(std::move(next));
  }
  finishModuleDeclSemicolon(startIdx, hadInvalid,
                            "expected ';' after memory declaration");
  return d;
}

ControlPortDeclAST Parser::parseOneProcDecl() {
  ControlPortDeclAST cp;
  cp.kind = ControlPortDeclAST::Kind::FuncSelf;
  cp.loc = peek().loc;
  cp.name = parseIdent("expected procedure name after 'proc_name'");
  if (match(TokKind::LParen)) {
    if (!check(TokKind::RParen)) {
      SourceLoc pLoc = peek().loc;
      cp.paramNames.push_back(parseIdent("expected register formal name"));
      cp.paramLocs.push_back(pLoc);
      while (match(TokKind::Comma)) {
        SourceLoc nLoc = peek().loc;
        cp.paramNames.push_back(parseIdent("expected register formal name"));
        cp.paramLocs.push_back(nLoc);
      }
    }
    expect(TokKind::RParen, "expected ')' after procedure parameter list");
  }
  return cp;
}

// @req EBNF-065
// @req EBNF-086
// @req NSX-1.4-011
DeclItemAST Parser::parseProcNameDecl() {
  addReq("EBNF-065");
  addReq("EBNF-086");
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = DeclItemAST::Kind::ProcName;
  ControlPortDeclAST first = parseOneProcDecl();
  bool hadInvalid = (first.name == "<invalid>");
  d.procDecls.push_back(std::move(first));
  while (match(TokKind::Comma)) {
    ControlPortDeclAST next = parseOneProcDecl();
    if (next.name == "<invalid>")
      hadInvalid = true;
    d.procDecls.push_back(std::move(next));
  }
  finishModuleDeclSemicolon(startIdx, hadInvalid,
                            "expected ';' after 'proc_name' declaration");
  return d;
}

DeclItemAST Parser::parseNameListDecl(DeclItemAST::Kind kind,
                              const std::string &identMsg,
                              const std::string &semiMsg) {
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = kind;
  bool hadInvalid = false;
  auto parseOne = [&]() {
    SignalDeclAST sd;
    sd.loc = peek().loc;
    sd.name = parseIdent(identMsg);
    if (sd.name == "<invalid>")
      hadInvalid = true;
    d.nameDecls.push_back(std::move(sd));
  };
  parseOne();
  while (match(TokKind::Comma))
    parseOne();
  finishModuleDeclSemicolon(startIdx, hadInvalid, semiMsg);
  return d;
}

// @req EBNF-090
// @req NSX-1.4-014
DeclItemAST Parser::parseFirstStateDecl() {
  addReq("EBNF-090");
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = DeclItemAST::Kind::FirstState;
  SignalDeclAST sd;
  sd.loc = peek().loc;
  sd.name = parseIdent("expected state name after 'first_state'");
  bool hadInvalid = (sd.name == "<invalid>");
  d.nameDecls.push_back(std::move(sd));
  finishModuleDeclSemicolon(startIdx, hadInvalid,
                            "expected ';' after 'first_state' declaration");
  return d;
}

bool Parser::isStandaloneBraceInitList() const {
  if (!check(TokKind::LBrace))
    return false;
  unsigned depth = 0;
  for (size_t k = idx_; k < tokens_.size(); ++k) {
    TokKind tk = tokens_[k].kind;
    if (tk == TokKind::Eof)
      return true;
    if (tk == TokKind::LBrace || tk == TokKind::LParen ||
        tk == TokKind::LBracket) {
      ++depth;
      continue;
    }
    if (tk == TokKind::RBrace || tk == TokKind::RParen ||
        tk == TokKind::RBracket) {
      if (depth == 0)
        return true;
      --depth;
      if (depth == 0) {
        TokKind next = (k + 1 < tokens_.size()) ? tokens_[k + 1].kind
                                                : TokKind::Eof;
        return next == TokKind::Comma || next == TokKind::Semicolon ||
               next == TokKind::RBrace || next == TokKind::Eof;
      }
    }
  }
  return true;
}

void Parser::parseStructVarInitializer(StructVarItemAST &item, bool allowInit,
                                       bool allowMemberInitList) {
  item.hasInit = true;
  item.initLoc = peek().loc;
  if (!allowInit)
    errorAtCurrent("E2001", "struct 'wire' cannot have an initializer");
  bool asMemberList = allowMemberInitList && check(TokKind::LBrace) &&
                      (item.countExpr != nullptr || isStandaloneBraceInitList());
  if (!asMemberList) {
    item.initExpr = parseExpr();
    return;
  }
  (void)advance();
  addReq("EBNF-080");
  if (item.countExpr) {
    errorAtCurrent(
        "E2001",
        "struct register array does not accept initializer list");
    while (!atEnd() && !check(TokKind::RBrace))
      advance();
    expect(TokKind::RBrace, "expected '}'");
    return;
  }
  item.hasMemberInitList = true;
  if (!check(TokKind::RBrace)) {
    item.initVals.push_back(parseExpr());
    while (match(TokKind::Comma)) {
      if (check(TokKind::RBrace))
        break;
      item.initVals.push_back(parseExpr());
    }
  } else {
    errorAtCurrent("E2001", "empty struct initializer list");
  }
  expect(TokKind::RBrace, "expected '}' after struct initializer list");
}

StructVarItemAST Parser::parseOneStructVarItem(bool allowInit,
                                               bool allowMemberInitList) {
  StructVarItemAST item;
  item.loc = peek().loc;
  item.name = parseIdent("expected struct variable name");
  if (match(TokKind::LBracket)) {
    item.countLoc = peek().loc;
    if (check(TokKind::RBracket)) {
      errorAtCurrent("E2001", "expected element count inside '[]'");
      item.countExpr = makeErrorExpr(item.countLoc);
    } else {
      item.countExpr = parseExpr();
    }
    recoverCloseBracket("expected ']' after struct array count");
    if (edition_ == LanguageEdition::V1_1 && match(TokKind::LBracket)) {
      // @req NSX-8.7-001
      addReq("NSX-8.7-001");
      errorAt(tokens_[idx_ - 1], "E2001",
              "typed variable declaration cannot specify a second '[width]' "
              "dimension",
              "NSX-8.7-001");
      if (!check(TokKind::RBracket))
        (void)parseExpr();
      recoverCloseBracket("expected ']'");
    }
  }
  if (match(TokKind::Assign))
    parseStructVarInitializer(item, allowInit, allowMemberInitList);
  return item;
}

// @req EBNF-080
DeclItemAST Parser::parseStructVarDecl() {
  addReq("EBNF-080");
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = DeclItemAST::Kind::StructVar;
  d.structVar.typeLoc = peek().loc;
  d.structVar.structName = parseIdent("expected struct type name");
  d.structVar.isReg = match(TokKind::KwReg);
  if (!d.structVar.isReg)
    expect(TokKind::KwWire, "expected 'wire' or 'reg'");
  StructVarItemAST first = parseOneStructVarItem(d.structVar.isReg);
  bool hadInvalid = (first.name == "<invalid>");
  d.structVar.vars.push_back(std::move(first));
  while (match(TokKind::Comma)) {
    StructVarItemAST next = parseOneStructVarItem(d.structVar.isReg);
    if (next.name == "<invalid>")
      hadInvalid = true;
    d.structVar.vars.push_back(std::move(next));
  }
  finishModuleDeclSemicolon(
      startIdx, hadInvalid,
      "expected ';' after struct variable declaration");
  return d;
}

SubmodArgAST Parser::parseOneSubmodParam(bool &seenPos, bool &seenNamed) {
  SubmodArgAST a;
  a.loc = peek().loc;
  if (check(TokKind::Ident) && peek(1).kind == TokKind::Assign) {
    a.paramName = advance().text;
    advance(); // '='
    seenNamed = true;
  } else {
    seenPos = true;
  }
  if (check(TokKind::StringLit)) {
    a.isString = true;
    a.strVal = advance().text;
  } else {
    a.intExpr = parseExpr();
  }
  return a;
}

void Parser::parseSubmodInstParams(SubmodInstItemAST &inst) {
  inst.hasParams = true;
  bool seenPos = false;
  bool seenNamed = false;
  if (!check(TokKind::RParen)) {
    inst.params.push_back(parseOneSubmodParam(seenPos, seenNamed));
    while (match(TokKind::Comma))
      inst.params.push_back(parseOneSubmodParam(seenPos, seenNamed));
  }
  expect(TokKind::RParen, "expected ')' after parameter arguments");
  if (seenPos && seenNamed) {
    // @req NSX-1.5-016
    addReq("NSX-1.5-016");
    diag_.error("E2001", "parse", inst.loc,
                "cannot mix positional and named parameter arguments");
  }
}

SubmodInstItemAST Parser::parseOneSubmodInst() {
  SubmodInstItemAST inst;
  inst.loc = peek().loc;
  inst.name = parseIdent("expected instance name");
  if (match(TokKind::LBracket)) {
    inst.countLoc = peek().loc;
    if (check(TokKind::RBracket)) {
      addReq("EBNF-052");
      errorAtCurrent("E2001", "expected instance count inside '[]'");
      inst.countExpr = makeErrorExpr(inst.countLoc);
    } else {
      inst.countExpr = parseExpr();
    }
    recoverCloseBracket("expected ']' after instance count");
  } else if (match(TokKind::LParen)) {
    parseSubmodInstParams(inst);
  }
  return inst;
}

void Parser::parseSubmoduleInstanceListAndSemi(DeclItemAST &d,
                                               size_t startIdx) {
  SubmodInstItemAST first = parseOneSubmodInst();
  bool hadInvalid = (first.name == "<invalid>");
  d.submodule.instances.push_back(std::move(first));
  while (match(TokKind::Comma)) {
    SubmodInstItemAST next = parseOneSubmodInst();
    if (next.name == "<invalid>")
      hadInvalid = true;
    d.submodule.instances.push_back(std::move(next));
  }
  finishModuleDeclSemicolon(startIdx, hadInvalid,
                            "expected ';' after submodule declaration");
}

// @req EBNF-052
DeclItemAST Parser::parseSubmoduleDecl() {
  addReq("EBNF-052");
  size_t startIdx = idx_;
  DeclItemAST d;
  d.kind = DeclItemAST::Kind::Submodule;
  d.submodule.typeLoc = peek().loc;
  d.submodule.moduleName = parseIdent("expected module type name");
  parseSubmoduleInstanceListAndSemi(d, startIdx);
  return d;
}

// @req EBNF-037
DeclItemAST Parser::parseRegDecl() {
  size_t startIdx = idx_;
  expect(TokKind::KwReg, "expected 'reg'");
  addReq("EBNF-037");
  DeclItemAST d;
  d.kind = DeclItemAST::Kind::Reg;
  RegDeclAST first = parseRegDef();
  bool hadInvalid = (first.sig.name == "<invalid>");
  d.regs.push_back(std::move(first));
  while (match(TokKind::Comma)) {
    RegDeclAST next = parseRegDef();
    if (next.sig.name == "<invalid>")
      hadInvalid = true;
    d.regs.push_back(std::move(next));
  }
  finishModuleDeclSemicolon(startIdx, hadInvalid,
                            "expected ';' after reg declaration");
  return d;
}

// @req EBNF-036
DeclItemAST Parser::parseDecl() {
  if (edition_ == LanguageEdition::V1_1) {
    DeclItemAST extDecl;
    if (tryParseExtendedDecl(extDecl))
      return extDecl;
  }
  addReq("EBNF-036");
  switch (peek().kind) {
  case TokKind::KwWire:
    advance();
    return parseSignalListDecl(DeclItemAST::Kind::Wire,
                               "expected ';' after wire declaration");
  case TokKind::KwMem:
    advance();
    return parseMemDecl();
  case TokKind::KwFuncSelf: {
    advance();
    DeclItemAST d;
    d.kind = DeclItemAST::Kind::FuncSelf;
    d.funcSelfs =
        parseControlPortDecls(ControlPortDeclAST::Kind::FuncSelf, 0);
    return d;
  }
  case TokKind::KwProcName:
    advance();
    return parseProcNameDecl();
  case TokKind::KwStateName:
    advance();
    // @req EBNF-069
    // @req NSX-1.4-013
    addReq("EBNF-069");
    return parseNameListDecl(DeclItemAST::Kind::StateName,
                             "expected state name after 'state_name'",
                             "expected ';' after 'state_name' declaration");
  case TokKind::KwFirstState:
    advance();
    return parseFirstStateDecl();
  case TokKind::KwLabelName:
    advance();
    // @req EBNF-089
    addReq("EBNF-089");
    return parseNameListDecl(DeclItemAST::Kind::LabelName,
                             "expected label name after 'label_name'",
                             "expected ';' after 'label_name' declaration");
  case TokKind::KwInteger:
    advance();
    // @req EBNF-072
    addReq("EBNF-072");
    return parseNameListDecl(DeclItemAST::Kind::Integer,
                             "expected integer variable name",
                             "expected ';' after 'integer' declaration");
  case TokKind::KwVariable:
    advance();
    // @req EBNF-072
    addReq("EBNF-072");
    return parseSignalListDecl(DeclItemAST::Kind::Variable,
                               "expected ';' after 'variable' declaration");
  case TokKind::Ident:
    if (peek(1).kind == TokKind::KwWire || peek(1).kind == TokKind::KwReg)
      return parseStructVarDecl();
    if (peek(1).kind == TokKind::Ident)
      return parseSubmoduleDecl();
    break;
  default:
    break;
  }
  return parseRegDecl();
}

// @req EBNF-094
RegDeclAST Parser::parseRegDef() {
  RegDeclAST r;
  r.sig = parseSig();
  if (match(TokKind::Assign)) {
    addReq("EBNF-094");
    r.hasInit = true;
    r.initLoc = peek().loc;
    if (edition_ != LanguageEdition::V1_1 && check(TokKind::LBrace)) {
      errorAtCurrent("E2001", "expected integer expression or bit-string initial value");
      r.initExpr = makeErrorExpr(r.initLoc);
      skipBalancedBraces();
    } else {
      r.initExpr = parseExpr();
    }
  }
  return r;
}

bool Parser::startsDeclToken(bool inSeq) const {
  if (check(TokKind::KwWire) || check(TokKind::KwReg) ||
      check(TokKind::KwMem) || check(TokKind::KwFuncSelf) ||
      check(TokKind::KwProcName) || check(TokKind::KwStateName) ||
      check(TokKind::KwFirstState) || check(TokKind::KwLabelName) ||
      check(TokKind::KwInteger) || check(TokKind::KwVariable))
    return true;
  if (check(TokKind::Ident)) {
    TokKind k1 = peek(1).kind;
    if (k1 == TokKind::KwWire || k1 == TokKind::KwReg)
      return true;
    if (k1 == TokKind::Ident) {
      return !inSeq || peek(2).kind != TokKind::LParen ||
             peek(3).kind != TokKind::RParen;
    }
  }
  return false;
}

// @req EBNF-019
// @req NSX-3.4-005
std::vector<std::unique_ptr<StmtAST>> Parser::parseLoopBody(const SourceLoc &loc) {
  addReq("EBNF-019");
  addReq("NSX-3.4-005");
  std::vector<std::unique_ptr<StmtAST>> body;
  if (!expect(TokKind::LBrace, "expected '{' for loop body")) {
    return body;
  }
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t iterStart = idx_;
    if ((edition_ == LanguageEdition::V1_1 ? startsExtendedDeclToken(/*inSeq=*/true)
                                           : startsDeclToken(/*inSeq=*/true))) {
      errorAtCurrent("E2001", "declarations are not permitted directly in loop body");
    }
    auto s = parseStmt();
    if (s)
      body.push_back(std::move(s));
    if (idx_ == iterStart && !atEnd())
      advance();
  }
  expect(TokKind::RBrace, "expected '}' to close loop body");
  if (body.empty() && !diag_.hasError) {
    // @req NSX-3.3-023
    addReq("NSX-3.3-023");
    diag_.error("E2001", "parse", loc, "loop body requires at least one statement");
  }
  return body;
}

// @req NSX-3.4-003
std::unique_ptr<StmtAST> Parser::parseForUpdate(bool isSync) {
  // @req EBNF-088
  // @req EBNF-092
  addReq(isSync ? "EBNF-092" : "EBNF-088");
  addReq("NSX-3.4-003");
  SourceLoc uLoc = peek().loc;
  if (check(TokKind::PlusPlus) || check(TokKind::MinusMinus)) {
    Token op = advance();
    SourceLoc idLoc = peek().loc;
    std::string name = parseIdent("expected variable name in update");
    auto expr = std::make_unique<ExprAST>();
    expr->kind = ExprAST::Kind::IncDec;
    expr->loc = op.loc;
    expr->idx1Loc = idLoc;
    expr->name = std::move(name);
    expr->incDecOp =
        (op.kind == TokKind::PlusPlus) ? IncDecKind::PreInc : IncDecKind::PreDec;
    auto st = std::make_unique<StmtAST>();
    st->kind = StmtAST::Kind::IncDec;
    st->loc = uLoc;
    st->incDecExpr = std::move(expr);
    return st;
  }
  if (check(TokKind::Ident) &&
      (peek(1).kind == TokKind::PlusPlus || peek(1).kind == TokKind::MinusMinus)) {
    Token id = advance();
    Token op = advance();
    auto expr = std::make_unique<ExprAST>();
    expr->kind = ExprAST::Kind::IncDec;
    expr->loc = id.loc;
    expr->idx1Loc = id.loc;
    expr->name = id.text;
    expr->incDecOp =
        (op.kind == TokKind::PlusPlus) ? IncDecKind::PostInc : IncDecKind::PostDec;
    auto st = std::make_unique<StmtAST>();
    st->kind = StmtAST::Kind::IncDec;
    st->loc = uLoc;
    st->incDecExpr = std::move(expr);
    return st;
  }
  TokKind assignTok = isSync ? TokKind::SyncAssign : TokKind::Assign;
  if (check(TokKind::Ident) && peek(1).kind == assignTok) {
    Token id = advance();
    SourceLoc opLoc = advance().loc;
    auto rhs = parseExpr();
    auto st = std::make_unique<StmtAST>();
    st->kind = StmtAST::Kind::Assign;
    st->loc = uLoc;
    st->lhsName = id.text;
    st->lhsLoc = id.loc;
    auto lhsE = std::make_unique<ExprAST>();
    lhsE->kind = ExprAST::Kind::Ident;
    lhsE->loc = id.loc;
    lhsE->name = id.text;
    st->lhsExpr = std::move(lhsE);
    st->isSync = isSync;
    st->opLoc = opLoc;
    st->rhs = std::move(rhs);
    return st;
  }
  errorAtCurrent("E2001", isSync ? "invalid 'for' update clause"
                                 : "invalid 'generate' update clause");
  while (!atEnd() && !check(TokKind::RParen) && !check(TokKind::LBrace) &&
         !check(TokKind::RBrace) && !isTopItemBoundary())
    advance();
  return nullptr;
}

// @req EBNF-016
// @req NSX-3.4-009
std::unique_ptr<StmtAST> Parser::parseSeqStmt() {
  Token kw = advance();
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = false;
  addReq("EBNF-016");
  addReq("NSX-3.4-009");
  auto seqSt = std::make_unique<StmtAST>();
  seqSt->kind = StmtAST::Kind::Seq;
  seqSt->loc = kw.loc;
  if (!expect(TokKind::LBrace, "expected '{' after 'seq'")) {
    allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
    return seqSt;
  }
  bool seenItem = false;
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t iterStart = idx_;
    if (!seenItem &&
        (edition_ == LanguageEdition::V1_1 ? startsExtendedDeclToken(/*inSeq=*/true)
                                           : startsDeclToken(/*inSeq=*/true))) {
      auto dst = std::make_unique<StmtAST>();
      dst->kind = StmtAST::Kind::Decl;
      dst->loc = peek().loc;
      dst->declItem = parseDecl();
      seqSt->stmts.push_back(std::move(dst));
      if (idx_ == iterStart && !atEnd())
        advance();
      continue;
    }
    seenItem = true;
    if (check(TokKind::Ident) && peek(1).kind == TokKind::Colon) {
      // @req EBNF-017
      addReq("EBNF-017");
      Token lbl = advance();
      advance(); // ':'
      auto ldef = std::make_unique<StmtAST>();
      ldef->kind = StmtAST::Kind::LabelDef;
      ldef->loc = lbl.loc;
      ldef->lhsName = lbl.text;
      ldef->lhsLoc = lbl.loc;
      seqSt->stmts.push_back(std::move(ldef));
      continue;
    }
    auto s = parseStmt();
    if (s)
      seqSt->stmts.push_back(std::move(s));
    if (idx_ == iterStart && !atEnd())
      advance();
  }
  expect(TokKind::RBrace, "expected '}' to close 'seq'");
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return seqSt;
}

// @req EBNF-018
std::unique_ptr<StmtAST> Parser::parseWhileStmt() {
  Token kw = advance();
  addReq("EBNF-018");
  auto wSt = std::make_unique<StmtAST>();
  wSt->kind = StmtAST::Kind::While;
  wSt->loc = kw.loc;
  if (expect(TokKind::LParen, "expected '(' after 'while'")) {
    wSt->cond = parseExpr();
    recoverCloseParen("expected ')' after 'while' condition");
  } else {
    wSt->cond = makeErrorExpr(peek().loc);
  }
  wSt->stmts = parseLoopBody(wSt->loc);
  return wSt;
}

ForInitItemAST Parser::parseOneForInit() {
  ForInitItemAST item;
  item.loc = peek().loc;
  if (check(TokKind::Ident) && peek(1).kind == TokKind::SyncAssign) {
    item.isAssign = true;
    item.name = advance().text;
    advance(); // ':='
    item.expr = parseExpr();
  } else {
    item.isAssign = false;
    item.expr = parseExpr();
  }
  return item;
}

void Parser::parseCompatForInitBlock(StmtAST &fSt) {
  while (!atEnd() && !check(TokKind::RBrace) && !check(TokKind::RParen) &&
         !isTopItemBoundary()) {
    if (match(TokKind::Semicolon) || match(TokKind::Comma))
      continue;
    size_t initBefore = idx_;
    fSt.forInits.push_back(parseOneForInit());
    if (idx_ == initBefore && !check(TokKind::RBrace) &&
        !check(TokKind::RParen) && !check(TokKind::Semicolon) &&
        !check(TokKind::Comma)) {
      advance();
    }
  }
  expect(TokKind::RBrace, "expected '}' after 'for' initializer block");
  if (match(TokKind::Semicolon))
    fSt.forHasSemicolons = true;
}

void Parser::parseForHeaderClauses(StmtAST &fSt) {
  if (match(TokKind::Semicolon)) {
    fSt.forHasSemicolons = true;
  } else if (compatMode_ == CompatMode::Nsl && match(TokKind::LBrace)) {
    parseCompatForInitBlock(fSt);
  } else {
    fSt.forInits.push_back(parseOneForInit());
    while (match(TokKind::Comma))
      fSt.forInits.push_back(parseOneForInit());
    if (match(TokKind::Semicolon))
      fSt.forHasSemicolons = true;
  }
  if (fSt.forHasSemicolons) {
    if (!check(TokKind::Semicolon))
      fSt.cond = parseExpr();
    expect(TokKind::Semicolon, "expected ';' after 'for' condition");
    if (!check(TokKind::RParen))
      fSt.forUpdateStmt = parseForUpdate();
  }
  recoverCloseParen("expected ')' after 'for' header");
}

// @req EBNF-020
// @req EBNF-021
// @req EBNF-022
std::unique_ptr<StmtAST> Parser::parseForStmt() {
  Token kw = advance();
  addReq("EBNF-018");
  addReq("EBNF-020");
  addReq("EBNF-021");
  addReq("EBNF-022");
  auto fSt = std::make_unique<StmtAST>();
  fSt->kind = StmtAST::Kind::For;
  fSt->loc = kw.loc;
  if (expect(TokKind::LParen, "expected '(' after 'for'"))
    parseForHeaderClauses(*fSt);
  fSt->stmts = parseLoopBody(fSt->loc);
  return fSt;
}

// @req EBNF-066
std::unique_ptr<StmtAST> Parser::parseProcStmt() {
  Token kw = advance();
  addReq("EBNF-066");
  auto pSt = std::make_unique<StmtAST>();
  pSt->kind = StmtAST::Kind::ProcBody;
  pSt->loc = kw.loc;
  pSt->lhsLoc = peek().loc;
  pSt->lhsName = parseIdent("expected procedure name after 'proc'");
  pSt->thenBranch = parseStmt();
  return pSt;
}

// @req EBNF-070
// @req EBNF-091
std::unique_ptr<StmtAST> Parser::parseStateStmt() {
  Token kw = advance();
  addReq("EBNF-070");
  addReq("EBNF-091");
  auto sSt = std::make_unique<StmtAST>();
  sSt->kind = StmtAST::Kind::StateBody;
  sSt->loc = kw.loc;
  sSt->lhsLoc = peek().loc;
  sSt->lhsName = parseIdent("expected state name after 'state'");
  sSt->thenBranch = parseStmt();
  return sSt;
}

// @req EBNF-071
// @req NSX-3.4-010
std::unique_ptr<StmtAST> Parser::parseGotoStmt() {
  Token kw = advance();
  addReq("EBNF-071");
  addReq("NSX-3.4-010");
  auto gSt = std::make_unique<StmtAST>();
  gSt->kind = StmtAST::Kind::Goto;
  gSt->loc = kw.loc;
  gSt->lhsLoc = peek().loc;
  gSt->lhsName = parseIdent("expected state or label name after 'goto'");
  expectStmtSemicolon("expected ';' after 'goto' target");
  return gSt;
}

// @req EBNF-068
std::unique_ptr<StmtAST> Parser::parseFinishStmt() {
  Token kw = advance();
  addReq("EBNF-068");
  addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
  auto finSt = std::make_unique<StmtAST>();
  finSt->kind = StmtAST::Kind::Finish;
  finSt->loc = kw.loc;
  if (match(TokKind::LParen)) {
    if (!check(TokKind::RParen)) {
      errorAtCurrent("E2001", "'finish()' does not take any arguments");
      while (!atEnd() && !check(TokKind::RParen))
        advance();
    }
    expect(TokKind::RParen, "expected ')' after 'finish('");
  } else if (!check(TokKind::Semicolon)) {
    finSt->lhsLoc = peek().loc;
    finSt->lhsName =
        parseIdent("expected procedure name or ';' after 'finish'");
  }
  expectStmtSemicolon("expected ';' after 'finish'");
  return finSt;
}

void Parser::parseSelectionElseBranch(StmtAST &selSt, bool &hasElse) {
  // @req NSX-3.2-008
  // @req NSX-3.2-011
  SourceLoc elseLoc = tokens_[idx_ - 1].loc;
  if (selSt.branches.empty()) {
    addReq("NSX-3.2-008");
    addReq("NSX-3.2-011");
    diag_.error("E2001", "parse", elseLoc,
                "'else:' cannot appear without preceding guarded branches");
  }
  if (hasElse) {
    addReq("NSX-3.2-008");
    diag_.error("E2001", "parse", elseLoc,
                "duplicate 'else:' in selection statement");
  }
  if (!expect(TokKind::Colon, "expected ':' after 'else'")) {
    synchronizeStmt();
    return;
  }
  hasElse = true;
  selSt.elseBranch = parseStmt();
  if (!atEnd() && !check(TokKind::RBrace)) {
    addReq("NSX-3.2-008");
    errorAtCurrent("E2001",
                   "'else:' must be the last branch in selection statement");
  }
}

// @req EBNF-013
std::unique_ptr<StmtAST> Parser::parseSelectionStmt() {
  addReq("EBNF-013");
  bool isAlt = check(TokKind::KwAlt);
  Token kw = advance();
  auto selSt = std::make_unique<StmtAST>();
  selSt->kind = isAlt ? StmtAST::Kind::Alt : StmtAST::Kind::Any;
  selSt->loc = kw.loc;
  if (!expect(TokKind::LBrace,
              isAlt ? "expected '{' after 'alt'"
                    : "expected '{' after 'any'")) {
    return selSt;
  }
  bool hasElse = false;
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t armStart = idx_;
    if (match(TokKind::KwElse)) {
      parseSelectionElseBranch(*selSt, hasElse);
    } else {
      // @req EBNF-014
      addReq("EBNF-014");
      SourceLoc brLoc = peek().loc;
      auto condExpr = parseExpr();
      if (!expect(TokKind::Colon, "expected ':' after branch condition")) {
        synchronizeStmt(armStart);
        continue;
      }
      auto bodyStmt = parseStmt();
      GuardedBranchAST gb;
      gb.cond = std::move(condExpr);
      gb.loc = brLoc;
      gb.body = std::move(bodyStmt);
      selSt->branches.push_back(std::move(gb));
    }
    if (idx_ == armStart && !atEnd())
      advance();
  }
  expect(TokKind::RBrace, "expected '}' to close selection statement");
  if (!hasElse && !selSt->branches.empty()) {
    // @req NSX-3.2-009
    addReq("NSX-3.2-009");
  }
  if (selSt->branches.empty() && !hasElse) {
    addReq("NSX-3.2-011");
    diag_.error("E2001", "parse", kw.loc,
                "selection statement requires at least one guarded branch");
  }
  return selSt;
}

// @req EBNF-063
std::unique_ptr<StmtAST> Parser::parseFuncBodyStmt() {
  Token kw = advance();
  addReq("EBNF-063");
  auto fnSt = std::make_unique<StmtAST>();
  fnSt->kind = StmtAST::Kind::FuncBody;
  fnSt->loc = kw.loc;
  SourceLoc firstLoc = peek().loc;
  std::string firstName =
      parseIdent("expected control port name after 'func'");
  if (match(TokKind::LBracket)) {
    auto firstIdx = parseExpr();
    expect(TokKind::RBracket, "expected ']' after index");
    if (edition_ == LanguageEdition::V1_1 && !check(TokKind::Dot)) {
      // @req EBNF-107
      // @req NSX-8.7-003
      addReq("EBNF-107");
      addReq("NSX-8.7-003");
      fnSt->funcNameLoc = firstLoc;
      fnSt->funcName = std::move(firstName);
      fnSt->funcPortIndexExpr = std::move(firstIdx);
    } else {
      addReq("NSX-1.3-027");
      fnSt->funcInstName = std::move(firstName);
      fnSt->funcInstLoc = firstLoc;
      fnSt->funcInstIndexExpr = std::move(firstIdx);
      expect(TokKind::Dot, "expected '.' after child instance index");
      fnSt->funcNameLoc = peek().loc;
      fnSt->funcName = parseIdent("expected control port name after '.'");
      if (edition_ == LanguageEdition::V1_1 && match(TokKind::LBracket)) {
        addReq("EBNF-107");
        addReq("NSX-8.7-003");
        fnSt->funcPortIndexExpr = parseExpr();
        expect(TokKind::RBracket, "expected ']' after control port index");
      }
    }
  } else if (match(TokKind::Dot)) {
    addReq("NSX-1.3-027");
    fnSt->funcInstName = std::move(firstName);
    fnSt->funcInstLoc = firstLoc;
    fnSt->funcNameLoc = peek().loc;
    fnSt->funcName = parseIdent("expected control port name after '.'");
    if (edition_ == LanguageEdition::V1_1 && match(TokKind::LBracket)) {
      addReq("EBNF-107");
      addReq("NSX-8.7-003");
      fnSt->funcPortIndexExpr = parseExpr();
      expect(TokKind::RBracket, "expected ']' after control port index");
    }
  } else {
    fnSt->funcNameLoc = firstLoc;
    fnSt->funcName = std::move(firstName);
  }
  fnSt->thenBranch = parseStmt();
  return fnSt;
}

// @req EBNF-073
// @req EBNF-088
std::unique_ptr<StmtAST> Parser::parseGenerateStmt() {
  Token kw = advance();
  addReq("EBNF-073");
  addReq("EBNF-088");
  auto genSt = std::make_unique<StmtAST>();
  genSt->kind = StmtAST::Kind::Generate;
  genSt->loc = kw.loc;
  if (expect(TokKind::LParen, "expected '(' after 'generate'")) {
    genSt->lhsLoc = peek().loc;
    genSt->lhsName =
        parseIdent("expected 'integer' variable in 'generate' initializer");
    expect(TokKind::Assign, "expected '=' in 'generate' initializer");
    genSt->rhs = parseExpr();
    expect(TokKind::Semicolon, "expected ';' after 'generate' initializer");
    genSt->cond = parseExpr();
    expect(TokKind::Semicolon, "expected ';' after 'generate' condition");
    genSt->forUpdateStmt = parseForUpdate(/*isSync=*/false);
    recoverCloseParen("expected ')' after 'generate' header");
  } else {
    genSt->rhs = makeErrorExpr(peek().loc);
    genSt->cond = makeErrorExpr(peek().loc);
  }
  genSt->thenBranch = parseStmt();
  return genSt;
}

// @req EBNF-077
std::unique_ptr<StmtAST> Parser::parseSimInitStmt(const Token &bt) {
  addReq("EBNF-077");
  advance();
  auto iniSt = std::make_unique<StmtAST>();
  iniSt->kind = StmtAST::Kind::SimInit;
  iniSt->loc = bt.loc;
  if (!check(TokKind::LBrace)) {
    errorAtCurrent("E2001", "expected '{' after '_init'");
    synchronizeStmt();
    return iniSt;
  }
  iniSt->thenBranch = parseStmt();
  return iniSt;
}

// @req EBNF-078
std::unique_ptr<StmtAST> Parser::parseSimDelayStmt(const Token &bt) {
  addReq("EBNF-078");
  advance();
  auto dSt = std::make_unique<StmtAST>();
  dSt->kind = StmtAST::Kind::SimDelay;
  dSt->loc = bt.loc;
  if (!expect(TokKind::LParen, "expected '(' after '_delay'")) {
    synchronizeStmt();
    return dSt;
  }
  dSt->cond = parseExpr();
  expect(TokKind::RParen, "expected ')' after '_delay' argument");
  expectStmtSemicolon("expected ';' after '_delay'");
  return dSt;
}

// @req EBNF-075
std::unique_ptr<StmtAST> Parser::parseSimTaskStmt(const Token &bt) {
  addReq("EBNF-075");
  addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
  advance();
  auto simSt = std::make_unique<StmtAST>();
  simSt->kind = StmtAST::Kind::SimTask;
  simSt->loc = bt.loc;
  simSt->lhsName = bt.text.substr(1);
  bool isTerm = (bt.text == "_finish" || bt.text == "_stop");
  if (match(TokKind::LParen)) {
    simSt->simHasArgsParen = true;
    if (!check(TokKind::RParen)) {
      simSt->simArgs.push_back(parseExpr());
      while (match(TokKind::Comma))
        simSt->simArgs.push_back(parseExpr());
    }
    expect(TokKind::RParen, "expected ')' after simulation task arguments");
  } else if (!isTerm) {
    errorAtCurrent("E2001", "expected '(' after '" + bt.text + "'");
  }
  expectStmtSemicolon("expected ';' after '" + bt.text + "'");
  if ((bt.text == "_display" || bt.text == "_write") &&
      simSt->simArgs.empty() && !diag_.hasError) {
    errorAt(bt, "E2001", "'" + bt.text + "' requires a format string");
  } else if (bt.text == "_monitor" && simSt->simArgs.size() < 2 &&
             !diag_.hasError) {
    errorAt(bt, "E2001",
            "'_monitor' requires at least one value expression");
  }
  return simSt;
}

// @req EBNF-076
std::unique_ptr<StmtAST> Parser::parseReadMemStmt(const Token &bt) {
  addReq("EBNF-076");
  addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
  advance();
  auto rmSt = std::make_unique<StmtAST>();
  rmSt->kind = StmtAST::Kind::ReadMem;
  rmSt->loc = bt.loc;
  rmSt->lhsName = bt.text.substr(1);
  if (!expect(TokKind::LParen, "expected '(' after '" + bt.text + "'")) {
    synchronizeStmt();
    return rmSt;
  }
  if (!check(TokKind::RParen)) {
    rmSt->simArgs.push_back(parseExpr());
    while (match(TokKind::Comma))
      rmSt->simArgs.push_back(parseExpr());
  }
  expect(TokKind::RParen,
         "expected ')' after '" + bt.text + "' arguments");
  expectStmtSemicolon("expected ';' after '" + bt.text + "'");
  if ((rmSt->simArgs.size() < 2 || rmSt->simArgs.size() > 4) &&
      !diag_.hasError) {
    errorAt(bt, "E2001",
            "'" + bt.text +
                "' expects 2 to 4 arguments (filename, mem [, start [, end]])");
  }
  return rmSt;
}

bool Parser::tryParseBuiltinStmt(std::unique_ptr<StmtAST> &out) {
  Token bt = peek();
  if (bt.text == "_init") {
    out = parseSimInitStmt(bt);
    return true;
  }
  if (bt.text == "_delay") {
    out = parseSimDelayStmt(bt);
    return true;
  }
  if (bt.text == "_display" || bt.text == "_write" ||
      bt.text == "_monitor" || bt.text == "_finish" || bt.text == "_stop") {
    out = parseSimTaskStmt(bt);
    return true;
  }
  if (bt.text == "_readmemb" || bt.text == "_readmemh") {
    out = parseReadMemStmt(bt);
    return true;
  }
  return false;
}

// @req EBNF-064
std::unique_ptr<StmtAST> Parser::parseReturnStmt() {
  Token kw = advance();
  addReq("EBNF-064");
  addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
  auto retSt = std::make_unique<StmtAST>();
  retSt->kind = StmtAST::Kind::Return;
  retSt->loc = kw.loc;
  retSt->rhs = parseExpr();
  expectStmtSemicolon("expected ';' after return expression");
  return retSt;
}

// @req EBNF-057
// @req NSX-3.1-035
std::unique_ptr<StmtAST> Parser::parseLhsUnpackAssignStmt() {
  addReq("EBNF-057");
  addReq("NSX-3.1-035");
  Token dotTok = advance();
  advance(); // consume '{'
  auto st = std::make_unique<StmtAST>();
  st->kind = StmtAST::Kind::Assign;
  st->loc = dotTok.loc;
  st->lhsLoc = dotTok.loc;
  st->isLhsUnpack = true;
  st->isSync = false;
  if (!check(TokKind::RBrace)) {
    st->lhsUnpackTargets.push_back(parseAtom());
    while (match(TokKind::Comma)) {
      if (check(TokKind::RBrace))
        break;
      st->lhsUnpackTargets.push_back(parseAtom());
    }
  }
  if (st->lhsUnpackTargets.size() < 2) {
    errorAt(dotTok, "E2001",
            "left-hand side unpacking '.{...}' requires at least two targets");
  }
  expect(TokKind::RBrace, "expected '}' after '.{...}' targets");
  if (check(TokKind::Assign)) {
    st->opLoc = advance().loc;
  } else if (check(TokKind::SyncAssign)) {
    if (compatMode_ == CompatMode::Nsl) {
      st->isSync = true;
    } else {
      errorAtCurrent("E2001",
                     "left-hand side unpacking '.{...}' only supports '='");
    }
    st->opLoc = advance().loc;
  } else {
    errorAtCurrent("E2001", "expected '=' after '.{...}'");
    synchronizeStmt();
    return nullptr;
  }
  st->rhs = parseExpr();
  expectStmtSemicolon("expected ';' after assignment");
  return st;
}

bool Parser::isLhsConcatAhead() const {
  int depth = 0;
  for (size_t scan = idx_;
       scan < tokens_.size() && tokens_[scan].kind != TokKind::Eof; ++scan) {
    TokKind k = tokens_[scan].kind;
    if (k == TokKind::LBrace) {
      ++depth;
    } else if (k == TokKind::RBrace) {
      --depth;
      if (depth == 0) {
        TokKind nextK = (scan + 1 < tokens_.size()) ? tokens_[scan + 1].kind
                                                    : TokKind::Eof;
        return nextK == TokKind::Assign || nextK == TokKind::SyncAssign;
      }
    }
  }
  return false;
}

std::unique_ptr<StmtAST> Parser::parseBraceStmt() {
  size_t startIdx = idx_;
  if (isLhsConcatAhead()) {
    // @req NSX-2.2-019
    // @req NSX-3.1-024
    // @req NSX-3.1-026
    // @req NSX-3.1-027
    addReq("NSX-2.2-019");
    addReq("NSX-3.1-024");
    addReq("NSX-3.1-026");
    addReq("NSX-3.1-027");
    errorAtCurrent(
        "E2003",
        "concatenation is not permitted on the left-hand side of a transfer");
    synchronizeStmt(startIdx);
    return nullptr;
  }
  // @req EBNF-012
  // @req NSX-3.4-004
  addReq("EBNF-012");
  addReq("NSX-3.4-004");
  Token lbrace = advance();
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = false;
  auto blk = std::make_unique<StmtAST>();
  blk->kind = StmtAST::Kind::Block;
  blk->loc = lbrace.loc;
  while (!atEnd() && !check(TokKind::RBrace) && !isTopItemBoundary()) {
    size_t iterStart = idx_;
    auto s = parseStmt();
    if (s)
      blk->stmts.push_back(std::move(s));
    if (idx_ == iterStart && !atEnd())
      advance();
  }
  expect(TokKind::RBrace, "expected '}'");
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return blk;
}

// @req EBNF-015
// @req NSX-A.2-025
std::unique_ptr<StmtAST> Parser::parseIfStmt() {
  Token kw = advance();
  bool prevAllowComma = allowCommaAsSimpleStmtTerminator_;
  allowCommaAsSimpleStmtTerminator_ = false;
  addReq("EBNF-015");
  addReq("NSX-A.2-025");
  auto ifSt = std::make_unique<StmtAST>();
  ifSt->kind = StmtAST::Kind::If;
  ifSt->loc = kw.loc;
  if (expect(TokKind::LParen, "expected '(' after 'if'")) {
    ifSt->cond = parseExpr();
    recoverCloseParen("expected ')' after condition");
  } else {
    ifSt->cond = makeErrorExpr(peek().loc);
  }
  ifSt->thenBranch = parseStmt();
  if (match(TokKind::KwElse)) {
    // @req NSX-3.4-008
    addReq("NSX-3.4-008");
    ifSt->elseBranch = parseStmt();
  }
  allowCommaAsSimpleStmtTerminator_ = prevAllowComma;
  return ifSt;
}

// @req EBNF-059
// @req NSX-3.1-030
// @req NSX-3.1-031
std::unique_ptr<StmtAST> Parser::parsePreIncDecStmt() {
  addReq("EBNF-059");
  addReq("NSX-3.1-030");
  addReq("NSX-3.1-031");
  addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
  Token opTok = advance();
  SourceLoc idLoc = peek().loc;
  std::string regName =
      parseIdent("expected register name after increment/decrement");
  expectStmtSemicolon("expected ';' after increment/decrement statement");
  auto expr = std::make_unique<ExprAST>();
  expr->kind = ExprAST::Kind::IncDec;
  expr->loc = opTok.loc;
  expr->idx1Loc = idLoc;
  expr->name = regName;
  expr->incDecOp = (opTok.kind == TokKind::PlusPlus) ? IncDecKind::PreInc
                                                     : IncDecKind::PreDec;
  auto st = std::make_unique<StmtAST>();
  st->kind = StmtAST::Kind::IncDec;
  st->loc = opTok.loc;
  st->incDecExpr = std::move(expr);
  return st;
}

// @req EBNF-067
// @req EBNF-095
std::unique_ptr<StmtAST> Parser::finishCallStmt(const SourceLoc &stmtLoc,
                                        std::unique_ptr<ExprAST> lhs) {
  addReq("EBNF-062");
  addReq("EBNF-067");
  addReq("EBNF-068");
  addReq("EBNF-095");
  addReq("NSX-4.1-005");
  addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
  if (lhs->callee && lhs->callee->kind == ExprAST::Kind::MemberAccess &&
      lhs->callee->name == "finish") {
    if (!lhs->callArgs.empty()) {
      diag_.error("E2001", "parse", lhs->loc,
                  "'.finish()' does not take any arguments");
    }
    if (!lhs->callee->children.empty() &&
        lhs->callee->children[0]->kind == ExprAST::Kind::Ident) {
      expectStmtSemicolon("expected ';' after '.finish()'");
      auto finSt = std::make_unique<StmtAST>();
      finSt->kind = StmtAST::Kind::Finish;
      finSt->loc = stmtLoc;
      finSt->lhsName = lhs->callee->children[0]->name;
      finSt->lhsLoc = lhs->callee->children[0]->loc;
      return finSt;
    }
  }
  expectStmtSemicolon("expected ';' after call statement");
  auto callSt = std::make_unique<StmtAST>();
  callSt->kind = StmtAST::Kind::Call;
  callSt->loc = stmtLoc;
  callSt->callExpr = std::move(lhs);
  return callSt;
}

void Parser::populateAssignLhsMetadata(StmtAST &st, const ExprAST &lhs) {
  if (lhs.kind == ExprAST::Kind::Ident) {
    st.lhsName = lhs.name;
    return;
  }
  if (lhs.kind == ExprAST::Kind::BitSelect &&
      lhs.children[0]->kind == ExprAST::Kind::Ident) {
    st.lhsName = lhs.children[0]->name;
    st.lhsLoc = lhs.children[0]->loc;
    st.lhsHasSingleIndex = true;
    return;
  }
  if (lhs.kind != ExprAST::Kind::BitSelect &&
      lhs.kind != ExprAST::Kind::Slice)
    return;
  const ExprAST *root = &lhs;
  while (root && (root->kind == ExprAST::Kind::BitSelect ||
                  root->kind == ExprAST::Kind::Slice))
    root = root->children.empty() ? nullptr : root->children[0].get();
  if (root && root->kind == ExprAST::Kind::Ident) {
    st.lhsName = root->name;
    st.lhsLoc = root->loc;
    st.lhsHasBitSelect = true;
  }
}

std::unique_ptr<StmtAST> Parser::parseAtomLedStmt() {
  size_t stmtStartIdx = idx_;
  if (check(TokKind::KwElse)) {
    errorAtCurrent("E2001", "unexpected 'else' without matching 'if'");
    advance();
    return nullptr;
  }
  if (!(check(TokKind::Ident) || check(TokKind::ReservedUnsupported) ||
        isKeywordToken(peek().kind))) {
    errorAtCurrent("E2001", "expected statement or assignment target");
    synchronizeStmt(stmtStartIdx);
    return nullptr;
  }

  SourceLoc stmtLoc = peek().loc;
  auto lhs = parseAtom();
  if (lhs->kind == ExprAST::Kind::Error ||
      (lhs->kind == ExprAST::Kind::Ident && lhs->name == "<invalid>")) {
    synchronizeStmt(stmtStartIdx);
    return nullptr;
  }
  if (lhs->kind == ExprAST::Kind::IncDec) {
    addReq("EBNF-059");
    addReq("NSX-3.1-030");
    addReq("NSX-3.1-031");
    addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
    expectStmtSemicolon("expected ';' after increment/decrement statement");
    auto incSt = std::make_unique<StmtAST>();
    incSt->kind = StmtAST::Kind::IncDec;
    incSt->loc = stmtLoc;
    incSt->incDecExpr = std::move(lhs);
    return incSt;
  }
  if (lhs->kind == ExprAST::Kind::Call)
    return finishCallStmt(stmtLoc, std::move(lhs));

  auto st = std::make_unique<StmtAST>();
  st->kind = StmtAST::Kind::Assign;
  st->loc = stmtLoc;
  st->lhsLoc = lhs->loc;
  populateAssignLhsMetadata(*st, *lhs);
  st->lhsExpr = std::move(lhs);

  // @req NSX-3.4-002
  addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
  if (check(TokKind::Assign)) {
    // @req EBNF-057
    addReq("EBNF-057");
    st->isSync = false;
    st->opLoc = advance().loc;
  } else if (check(TokKind::SyncAssign)) {
    // @req EBNF-056
    addReq("EBNF-056");
    st->isSync = true;
    st->opLoc = advance().loc;
  } else {
    errorAtCurrent("E2001", "expected '=' or ':=' in assignment statement");
    synchronizeStmt(stmtStartIdx);
    return nullptr;
  }
  st->rhs = parseExpr();
  expectStmtSemicolon("expected ';' after assignment");
  return st;
}

// @req EBNF-011
// @req NSX-3.4-001
std::unique_ptr<StmtAST> Parser::parseStmt() {
  // @req EBNF-038
  addReq("EBNF-038");
  if (match(TokKind::Semicolon)) {
    addReqOnce(seenActionStmt_, "EBNF-011");
    addReq("NSX-3.4-009");
    auto emptySt = std::make_unique<StmtAST>();
    emptySt->kind = StmtAST::Kind::EmptyStep;
    emptySt->loc = tokens_[idx_ - 1].loc;
    return emptySt;
  }
  if ((edition_ == LanguageEdition::V1_1 ? startsExtendedDeclToken()
                                         : startsDeclToken())) {
    auto st = std::make_unique<StmtAST>();
    st->kind = StmtAST::Kind::Decl;
    st->loc = peek().loc;
    st->declItem = parseDecl();
    return st;
  }
  if (edition_ == LanguageEdition::V1_1) {
    if (check(TokKind::HashLBracket))
      return parseAttributedStmt();
    if (check(TokKind::KwMatch))
      return parseMatchStmt({});
    if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwIf)
      return parseConstIfStmt();
    if (check(TokKind::KwConst) && peek(1).kind == TokKind::KwFor)
      return parseConstForStmt();
  }
  addReqOnce(seenActionStmt_, "EBNF-011");
  addReqOnce(seenActionStmt_, "NSX-3.4-001");
  switch (peek().kind) {
  case TokKind::KwSeq:
    return parseSeqStmt();
  case TokKind::KwWhile:
    return parseWhileStmt();
  case TokKind::KwFor:
    return parseForStmt();
  case TokKind::KwProc:
    return parseProcStmt();
  case TokKind::KwState:
    return parseStateStmt();
  case TokKind::KwGoto:
    return parseGotoStmt();
  case TokKind::KwFinish:
    return parseFinishStmt();
  case TokKind::KwAlt:
  case TokKind::KwAny:
    return parseSelectionStmt();
  case TokKind::KwFunc:
    return parseFuncBodyStmt();
  case TokKind::KwGenerate:
    return parseGenerateStmt();
  case TokKind::BuiltinIdent: {
    std::unique_ptr<StmtAST> builtinSt;
    if (tryParseBuiltinStmt(builtinSt))
      return builtinSt;
    break;
  }
  case TokKind::KwReturn:
    return parseReturnStmt();
  case TokKind::Dot:
    if (peek(1).kind == TokKind::LBrace)
      return parseLhsUnpackAssignStmt();
    break;
  case TokKind::LBrace:
    return parseBraceStmt();
  case TokKind::KwIf:
    return parseIfStmt();
  case TokKind::PlusPlus:
  case TokKind::MinusMinus:
    return parsePreIncDecStmt();
  default:
    break;
  }
  return parseAtomLedStmt();
}

// @req EBNF-039
// @req NSX-A.2-026
// @req NSX-A.2-027
std::unique_ptr<ExprAST> Parser::parseExpr() {
  addReq("EBNF-039");
  addReq("NSX-A.2-026");
  addReq("NSX-A.2-027");
  if (edition_ == LanguageEdition::V1_1) {
    if (check(TokKind::HashLBracket)) {
      auto attrs = parseAttributeList();
      return parseMatchExpr(std::move(attrs));
    }
    if (check(TokKind::KwMatch))
      return parseMatchExpr({});
  }
  if (match(TokKind::KwIf)) {
    // @req EBNF-058
    // @req NSX-2.2-013
    // @req NSX-2.3-031
    addReq("EBNF-058");
    addReq("NSX-2.2-013");
    auto condExpr = std::make_unique<ExprAST>();
    condExpr->kind = ExprAST::Kind::Cond;
    condExpr->loc = tokens_[idx_ - 1].loc;
    expect(TokKind::LParen, "expected '(' after 'if' in expression");
    auto c = parseExpr();
    expect(TokKind::RParen, "expected ')' after condition");
    auto t = parseExpr();
    if (!match(TokKind::KwElse)) {
      errorAtCurrent("E2001", "conditional expression requires 'else' branch");
      return makeErrorExpr(condExpr->loc);
    }
    auto f = parseExpr();
    if ((t && t->kind == ExprAST::Kind::Cond) ||
        (f && f->kind == ExprAST::Kind::Cond))
      addReq("NSX-2.3-031");
    condExpr->children.push_back(std::move(c));
    condExpr->children.push_back(std::move(t));
    condExpr->children.push_back(std::move(f));
    return condExpr;
  }
  auto lhs = parseLand();
  while (check(TokKind::OrOr)) {
    Token op = advance();
    auto rhs = parseLand();
    lhs = makeBinary(BinaryOpKind::LogOr, op.loc, std::move(lhs),
                     std::move(rhs));
  }
  return lhs;
}

// @req EBNF-096
// @req NSX-2.3-028
// @req NSX-2.3-030
std::unique_ptr<ExprAST> Parser::makeBinary(BinaryOpKind op, const SourceLoc &loc,
                                    std::unique_ptr<ExprAST> l,
                                    std::unique_ptr<ExprAST> r) {
  addReqOnce(seenBinaryOp_, "EBNF-096");
  addReqOnce(seenBinaryOp_, "NSX-2.3-028");
  addReqOnce(seenBinaryOp_, "NSX-2.3-030");
  auto node = std::make_unique<ExprAST>();
  node->kind = ExprAST::Kind::Binary;
  node->binaryOp = op;
  node->loc = loc;
  node->children.push_back(std::move(l));
  node->children.push_back(std::move(r));
  return node;
}

// @req EBNF-040
std::unique_ptr<ExprAST> Parser::parseLand() {
  addReq("EBNF-040");
  auto lhs = parseBor();
  while (check(TokKind::AndAnd)) {
    Token op = advance();
    lhs = makeBinary(BinaryOpKind::LogAnd, op.loc, std::move(lhs), parseBor());
  }
  return lhs;
}

// @req EBNF-041
std::unique_ptr<ExprAST> Parser::parseBor() {
  addReq("EBNF-041");
  auto lhs = parseBx();
  while (check(TokKind::Pipe)) {
    Token op = advance();
    lhs = makeBinary(BinaryOpKind::BitOr, op.loc, std::move(lhs), parseBx());
  }
  return lhs;
}

// @req EBNF-042
std::unique_ptr<ExprAST> Parser::parseBx() {
  addReq("EBNF-042");
  auto lhs = parseEqual();
  while (check(TokKind::Amp) || check(TokKind::Caret)) {
    Token op = advance();
    auto k = op.kind == TokKind::Amp ? BinaryOpKind::BitAnd : BinaryOpKind::BitXor;
    lhs = makeBinary(k, op.loc, std::move(lhs), parseEqual());
  }
  return lhs;
}

// @req EBNF-043
std::unique_ptr<ExprAST> Parser::parseEqual() {
  addReq("EBNF-043");
  auto lhs = parseRel();
  while (check(TokKind::EqEq) || check(TokKind::BangEq)) {
    Token op = advance();
    auto k = op.kind == TokKind::EqEq ? BinaryOpKind::Eq : BinaryOpKind::Ne;
    lhs = makeBinary(k, op.loc, std::move(lhs), parseRel());
  }
  return lhs;
}

// @req EBNF-044
std::unique_ptr<ExprAST> Parser::parseRel() {
  addReq("EBNF-044");
  auto lhs = parseShift();
  while (check(TokKind::Lt) || check(TokKind::LtEq) || check(TokKind::Gt) ||
         check(TokKind::GtEq)) {
    Token op = advance();
    BinaryOpKind k = BinaryOpKind::Lt;
    if (op.kind == TokKind::LtEq)
      k = BinaryOpKind::Le;
    else if (op.kind == TokKind::Gt)
      k = BinaryOpKind::Gt;
    else if (op.kind == TokKind::GtEq)
      k = BinaryOpKind::Ge;
    lhs = makeBinary(k, op.loc, std::move(lhs), parseShift());
  }
  return lhs;
}

// @req EBNF-045
std::unique_ptr<ExprAST> Parser::parseShift() {
  addReq("EBNF-045");
  auto lhs = parseSum();
  while (check(TokKind::Shl) || check(TokKind::Shr)) {
    Token op = advance();
    auto k = op.kind == TokKind::Shl ? BinaryOpKind::Shl : BinaryOpKind::Shr;
    lhs = makeBinary(k, op.loc, std::move(lhs), parseSum());
  }
  return lhs;
}

// @req EBNF-046
// @req NSX-A.2-028
std::unique_ptr<ExprAST> Parser::parseSum() {
  addReq("EBNF-046");
  addReq("NSX-A.2-028");
  auto lhs = parseProd();
  while (check(TokKind::Plus) || check(TokKind::Minus)) {
    Token op = advance();
    auto k = op.kind == TokKind::Plus ? BinaryOpKind::Add : BinaryOpKind::Sub;
    lhs = makeBinary(k, op.loc, std::move(lhs), parseProd());
  }
  return lhs;
}

// @req EBNF-047
std::unique_ptr<ExprAST> Parser::parseProd() {
  addReq("EBNF-047");
  auto lhs = parseUnary();
  while (check(TokKind::Star) || check(TokKind::Slash) ||
         check(TokKind::Percent)) {
    Token op = advance();
    BinaryOpKind k = BinaryOpKind::Mul;
    if (op.kind == TokKind::Slash)
      k = BinaryOpKind::Div;
    else if (op.kind == TokKind::Percent)
      k = BinaryOpKind::Mod;
    lhs = makeBinary(k, op.loc, std::move(lhs), parseUnary());
  }
  return lhs;
}

// @req EBNF-048
std::unique_ptr<ExprAST> Parser::parseUnary() {
  addReq("EBNF-048");
  if (compatMode_ == CompatMode::Nsl && check(TokKind::KwIf))
    return parseExpr();
  if (check(TokKind::PlusPlus) || check(TokKind::MinusMinus)) {
    // @req EBNF-059
    addReq("EBNF-059");
    addReq("NSX-2.5-001");
    addReq("NSX-2.5-002");
    addReq("NSX-2.5-005");
    Token op = advance();
    SourceLoc idLoc = peek().loc;
    std::string name = parseIdent("expected register name after '++'/'--'");
    auto node = std::make_unique<ExprAST>();
    node->kind = ExprAST::Kind::IncDec;
    node->loc = SourceLoc::span(op.loc, lastConsumedLoc());
    node->idx1Loc = idLoc;
    node->name = name;
    node->incDecOp = (op.kind == TokKind::PlusPlus) ? IncDecKind::PreInc
                                                    : IncDecKind::PreDec;
    return node;
  }
  UnaryOpKind uk;
  bool isUnary = true;
  switch (peek().kind) {
  case TokKind::Bang: uk = UnaryOpKind::Not; break;
  case TokKind::Tilde: uk = UnaryOpKind::BitNot; break;
  case TokKind::Amp: uk = UnaryOpKind::RedAnd; break;
  case TokKind::Caret: uk = UnaryOpKind::RedXor; break;
  case TokKind::Pipe: uk = UnaryOpKind::RedOr; break;
  case TokKind::TildeAmp: uk = UnaryOpKind::RedNand; break;
  case TokKind::TildeCaret: uk = UnaryOpKind::RedXnor; break;
  case TokKind::TildePipe: uk = UnaryOpKind::RedNor; break;
  case TokKind::Plus: uk = UnaryOpKind::Plus; break;
  case TokKind::Minus: uk = UnaryOpKind::Negate; break;
  default: isUnary = false; break;
  }
  if (isUnary) {
    Token op = advance();
    auto node = std::make_unique<ExprAST>();
    node->kind = ExprAST::Kind::Unary;
    node->unaryOp = uk;
    node->loc = op.loc;
    node->children.push_back(parseUnary());
    return node;
  }
  return parseAtom();
}

std::vector<CallArgAST> Parser::parseCallArgs() {
  std::vector<CallArgAST> args;
  if (check(TokKind::RParen))
    return args;
  auto parseOne = [&]() {
    CallArgAST a;
    a.loc = peek().loc;
    if (check(TokKind::Ident) && peek(1).kind == TokKind::Assign) {
      addReq("NSX-4.1-008");
      a.paramName = advance().text;
      advance(); // '='
    }
    a.expr = parseExpr();
    args.push_back(std::move(a));
  };
  parseOne();
  while (match(TokKind::Comma))
    parseOne();
  return args;
}

bool Parser::isConstBuiltinFunc(const std::string &name) {
  return name == "_int" || name == "_real" || name == "_sqrt" ||
         name == "_pow" || name == "_log10";
}

std::unique_ptr<ExprAST> Parser::parseBuiltinAtom() {
  if (edition_ == LanguageEdition::V1_1 &&
      (peek().text == "_widthof" || peek().text == "_clog2")) {
    Token bt = advance();
    return parseTypeQueryCall(bt);
  }
  Token bt = advance();
  bool isConstFn = isConstBuiltinFunc(bt.text);
  if (isConstFn || bt.text == "_time" || bt.text == "_random") {
    if (isConstFn) {
      // @req EBNF-074
      addReq("EBNF-074");
    }
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::Ident;
    base->loc = bt.loc;
    base->name = bt.text;
    if (bt.text == "_random" && check(TokKind::LParen)) {
      errorAtCurrent("E2001", "'_random' does not take arguments");
    } else if (isConstFn && !check(TokKind::LParen)) {
      errorAtCurrent("E2001",
                     "expected '(' after constant function '" + bt.text +
                         "'");
    }
    return base;
  }
  errorAt(bt, "E2001", "'" + bt.text + "' cannot be used in an expression");
  return makeErrorExpr(bt.loc);
}

std::unique_ptr<ExprAST> Parser::parseIdentOrPathPrimary() {
  Token idTok = peek();
  std::string name = parseIdent("expected identifier");
  if (name == "<invalid>")
    return makeErrorExpr(idTok.loc);
  if (edition_ == LanguageEdition::V1_1 && match(TokKind::ColonColon)) {
    if (check(TokKind::Lt)) {
      // @req EBNF-112
      // @req NSX-8.9-002
      addReq("EBNF-112");
      addReq("NSX-8.9-002");
      auto gargs = parseGenericArgs();
      if (match(TokKind::ColonColon)) {
        addReq("EBNF-106");
        addReq("NSX-8.3-001");
        std::string variantName =
            parseIdent("expected enum variant name after '::'");
        auto pr = std::make_unique<ExprAST>();
        pr->kind = ExprAST::Kind::PathRef;
        pr->loc = SourceLoc::span(idTok.loc, lastConsumedLoc());
        pr->name = std::move(name);
        pr->genericArgs = std::move(gargs);
        pr->memberName = std::move(variantName);
        return pr;
      }
      auto tf = std::make_unique<ExprAST>();
      tf->kind = ExprAST::Kind::Ident;
      tf->loc = SourceLoc::span(idTok.loc, lastConsumedLoc());
      tf->name = std::move(name);
      tf->genericArgs = std::move(gargs);
      return tf;
    }
    // @req EBNF-106
    // @req NSX-8.3-001
    addReq("EBNF-106");
    addReq("NSX-8.3-001");
    std::string variantName =
        parseIdent("expected enum variant name after '::'");
    auto pr = std::make_unique<ExprAST>();
    pr->kind = ExprAST::Kind::PathRef;
    pr->loc = SourceLoc::span(idTok.loc, lastConsumedLoc());
    pr->name = std::move(name);
    pr->memberName = std::move(variantName);
    return pr;
  }
  auto base = std::make_unique<ExprAST>();
  base->loc = idTok.loc;
  base->name = name;
  base->kind = ExprAST::Kind::Ident;
  return base;
}

std::unique_ptr<ExprAST> Parser::parsePrimaryBase() {
  if (edition_ == LanguageEdition::V1_1) {
    if (auto leadExpr = tryParsePrimaryLead())
      return leadExpr;
  }
  TokKind k = peek().kind;
  if (k == TokKind::Ident || k == TokKind::ReservedUnsupported ||
      (isKeywordToken(k) && k != TokKind::KwIf && k != TokKind::KwElse)) {
    return parseIdentOrPathPrimary();
  }
  switch (k) {
  case TokKind::BuiltinIdent:
    return parseBuiltinAtom();
  case TokKind::RealLit: {
    Token t = advance();
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::RealLit;
    base->loc = t.loc;
    base->uintText = t.text;
    base->realVal = std::strtod(t.text.c_str(), nullptr);
    return base;
  }
  case TokKind::NamedBitsLit: {
    Token t = advance();
    if (t.hasWildcardQ) {
      addReq("NSX-8.1-005");
      errorAt(t, "E2001",
              "wildcard '?' in bit-string literal is only permitted in 'match' "
              "patterns",
              "NSX-8.1-005");
      return makeErrorExpr(t.loc);
    }
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::NamedBitsLit;
    base->loc = t.loc;
    base->name = t.namedWidthIdent;
    base->namedRadix = t.namedRadix;
    base->uintText = t.namedDigits;
    return base;
  }
  case TokKind::UInt: {
    Token t = advance();
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::UIntLit;
    base->loc = t.loc;
    base->uintText = t.text;
    return base;
  }
  case TokKind::StringLit: {
    Token t = advance();
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::StringLit;
    base->loc = t.loc;
    base->name = t.text;
    return base;
  }
  case TokKind::BitsLit: {
    Token t = advance();
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::BitsLit;
    base->loc = t.loc;
    base->bitWidth = t.bitWidth;
    base->hexVal = t.hexVal;
    base->zMaskHex = t.zMaskHex;
    base->hasZ = t.hasZ;
    return base;
  }
  case TokKind::LParen: {
    advance();
    auto base = parseExpr();
    base->parenthesized = true;
    expect(TokKind::RParen, "expected ')'");
    return base;
  }
  case TokKind::WidthCastUnsigned:
  case TokKind::WidthCastSigned: {
    // @req EBNF-060
    addReq("EBNF-060");
    Token ct = advance();
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::WidthCast;
    base->loc = ct.loc;
    base->castWidth = static_cast<unsigned>(ct.castWidth);
    base->isSignedCast = (ct.kind == TokKind::WidthCastSigned);
    base->children.push_back(parseWidthCastOperand());
    return base;
  }
  case TokKind::LBrace: {
    Token lb = advance();
    // @req EBNF-049
    // @req EBNF-082
    // @req NSX-3.4-006
    addReq("EBNF-049");
    addReq("EBNF-082");
    addReq("NSX-3.4-006");
    auto base = std::make_unique<ExprAST>();
    base->kind = ExprAST::Kind::Concat;
    base->loc = lb.loc;
    base->children.push_back(parseExpr());
    while (match(TokKind::Comma))
      base->children.push_back(parseExpr());
    expect(TokKind::RBrace, "expected '}' at end of concatenation");
    return base;
  }
  default: {
    SourceLoc errLoc = peek().loc;
    errorAtCurrent("E2001", "expected expression");
    if (!atEnd() && !isExprRecoveryStopToken(peek().kind) &&
        !isTopItemBoundary())
      advance();
    return makeErrorExpr(errLoc);
  }
  }
}

int Parser::parseCompatBasedRadix(char ch) {
  switch (ch) {
  case 'b':
  case 'B':
    return 2;
  case 'o':
  case 'O':
    return 8;
  case 'd':
  case 'D':
    return 10;
  case 'h':
  case 'H':
    return 16;
  default:
    return 0;
  }
}

int Parser::parseCompatHexDigit(char ch) {
  if (ch >= '0' && ch <= '9')
    return ch - '0';
  if (ch >= 'a' && ch <= 'f')
    return 10 + (ch - 'a');
  if (ch >= 'A' && ch <= 'F')
    return 10 + (ch - 'A');
  return -1;
}

std::unique_ptr<ExprAST> Parser::tryParseCompatBasedTailExpr() {
  if (compatMode_ != CompatMode::Nsl || !check(TokKind::Ident))
    return nullptr;
  const std::string &txt = peek().text;
  int radix = txt.size() >= 2 ? parseCompatBasedRadix(txt[0]) : 0;
  if (radix == 0)
    return nullptr;
  uint64_t val = 0;
  bool sawDigit = false;
  for (size_t i = 1; i < txt.size(); ++i) {
    if (txt[i] == '_')
      continue;
    int d = parseCompatHexDigit(txt[i]);
    if (d < 0 || d >= radix)
      return nullptr;
    val = (val * static_cast<uint64_t>(radix)) + static_cast<uint64_t>(d);
    sawDigit = true;
  }
  if (!sawDigit)
    return nullptr;
  Token tok = advance();
  auto lit = std::make_unique<ExprAST>();
  lit->kind = ExprAST::Kind::UIntLit;
  lit->loc = tok.loc;
  lit->uintText = std::to_string(val);
  return lit;
}

std::unique_ptr<ExprAST> Parser::parseWidthCastOperand() {
  if (match(TokKind::LParen)) {
    auto valExpr = parseExpr();
    expect(TokKind::RParen, "expected ')' after width conversion");
    return valExpr;
  }
  return parseAtom();
}

std::unique_ptr<ExprAST>
Parser::parseAtomWidthOrReplicate(std::unique_ptr<ExprAST> base) {
  bool canCast =
      (base->kind == ExprAST::Kind::UIntLit ||
       base->kind == ExprAST::Kind::Ident || base->parenthesized ||
       (edition_ == LanguageEdition::V1_1 &&
        (base->kind == ExprAST::Kind::WidthOf ||
         base->kind == ExprAST::Kind::Clog2 ||
         base->kind == ExprAST::Kind::Call)));
  if (!canCast)
    return base;
  if (check(TokKind::Apostrophe) || check(TokKind::Hash)) {
    addReq("EBNF-060");
    Token opTok = advance();
    if (opTok.kind == TokKind::Apostrophe) {
      if (atEnd() || peek().loc.line != opTok.loc.line ||
          peek().loc.column != opTok.loc.column + 1) {
        addReq("NSX-A.2-014");
        errorAtCurrent("E1009",
                       "whitespace is not allowed immediately after '\\''");
      } else {
        addReq("NSX-A.2-012");
      }
    }
    std::unique_ptr<ExprAST> valExpr;
    if (opTok.kind == TokKind::Apostrophe)
      valExpr = tryParseCompatBasedTailExpr();
    if (!valExpr)
      valExpr = parseWidthCastOperand();
    auto wc = std::make_unique<ExprAST>();
    wc->kind = ExprAST::Kind::WidthCast;
    wc->loc = opTok.loc;
    wc->isSignedCast = (opTok.kind == TokKind::Hash);
    wc->children.push_back(std::move(base));
    wc->children.push_back(std::move(valExpr));
    return wc;
  }
  if (edition_ == LanguageEdition::V1_1 &&
      base->kind == ExprAST::Kind::Ident &&
      (isStructLiteralAhead() ||
       (!base->genericArgs.empty() && check(TokKind::LBrace)))) {
    return parseStructLiteralExpr(std::move(base));
  }
  if (match(TokKind::LBrace)) {
    // @req EBNF-061
    // @req NSX-2.4-011
    addReq("EBNF-061");
    addReq("NSX-2.4-011");
    SourceLoc rloc = tokens_[idx_ - 1].loc;
    auto elemExpr = parseExpr();
    expect(TokKind::RBrace, "expected '}' after replication expression");
    auto rep = std::make_unique<ExprAST>();
    rep->kind = ExprAST::Kind::Replicate;
    rep->loc = rloc;
    rep->children.push_back(std::move(base));
    rep->children.push_back(std::move(elemExpr));
    return rep;
  }
  return base;
}

bool Parser::parseAtomPostfixStep(std::unique_ptr<ExprAST> &base) {
  if (match(TokKind::Dot)) {
    // @req EBNF-055
    // @req EBNF-067
    // @req EBNF-068
    addReq("EBNF-055");
    SourceLoc memLoc = peek().loc;
    std::string memName;
    if (check(TokKind::KwInvoke) || check(TokKind::KwFinish)) {
      memName = advance().text;
    } else {
      memName = parseIdent("expected member name after '.'");
    }
    auto ma = std::make_unique<ExprAST>();
    ma->kind = ExprAST::Kind::MemberAccess;
    ma->loc = memLoc;
    ma->name = std::move(memName);
    ma->children.push_back(std::move(base));
    base = std::move(ma);
    return true;
  }
  if (match(TokKind::LParen)) {
    // @req EBNF-062
    // @req NSX-4.1-005
    // @req NSX-4.1-013
    addReq("EBNF-062");
    addReq("NSX-4.1-005");
    addReq("NSX-4.1-013");
    auto callNode = std::make_unique<ExprAST>();
    callNode->kind = ExprAST::Kind::Call;
    SourceLoc callStart = base->loc;
    if (base->kind == ExprAST::Kind::Ident)
      callNode->name = base->name;
    callNode->callee = std::move(base);
    callNode->callArgs = parseCallArgs();
    expect(TokKind::RParen, "expected ')' after call arguments");
    callNode->loc = SourceLoc::span(callStart, lastConsumedLoc());
    base = std::move(callNode);
    return true;
  }
  if (match(TokKind::LBracket)) {
    // @req EBNF-079
    addReq("EBNF-079");
    SourceLoc bLoc = tokens_[idx_ - 1].loc;
    SourceLoc i1Loc = peek().loc;
    auto idx1Expr = parseExpr();
    if (match(TokKind::Colon)) {
      SourceLoc i2Loc = peek().loc;
      auto idx2Expr = parseExpr();
      expect(TokKind::RBracket, "expected ']'");
      auto sl = std::make_unique<ExprAST>();
      sl->kind = ExprAST::Kind::Slice;
      sl->loc = bLoc;
      sl->idx1Loc = i1Loc;
      sl->idx2Loc = i2Loc;
      sl->children.push_back(std::move(base));
      sl->children.push_back(std::move(idx1Expr));
      sl->children.push_back(std::move(idx2Expr));
      base = std::move(sl);
    } else {
      expect(TokKind::RBracket, "expected ']'");
      auto bs = std::make_unique<ExprAST>();
      bs->kind = ExprAST::Kind::BitSelect;
      bs->loc = bLoc;
      bs->idx1Loc = i1Loc;
      bs->children.push_back(std::move(base));
      bs->children.push_back(std::move(idx1Expr));
      base = std::move(bs);
    }
    return true;
  }
  if (base->kind == ExprAST::Kind::Ident &&
      (check(TokKind::PlusPlus) || check(TokKind::MinusMinus))) {
    // @req NSX-2.5-001
    // @req NSX-2.5-003
    // @req NSX-2.5-005
    // @req EBNF-059
    addReq("EBNF-059");
    addReq("NSX-2.5-001");
    addReq("NSX-2.5-003");
    addReq("NSX-2.5-005");
    Token op = advance();
    base->idx1Loc = base->loc;
    base->kind = ExprAST::Kind::IncDec;
    base->incDecOp = (op.kind == TokKind::PlusPlus) ? IncDecKind::PostInc
                                                    : IncDecKind::PostDec;
    base->loc = op.loc;
    return true;
  }
  return false;
}

// @req EBNF-049
std::unique_ptr<ExprAST> Parser::parseAtom() {
  addReq("EBNF-049");
  auto base = parsePrimaryBase();
  if (!base)
    return makeErrorExpr(peek().loc);
  if (base->kind == ExprAST::Kind::Error)
    return base;
  if (base->kind == ExprAST::Kind::Ident && isConstBuiltinFunc(base->name) &&
      check(TokKind::LParen)) {
    parseAtomPostfixStep(base);
  }
  base = parseAtomWidthOrReplicate(std::move(base));
  while (parseAtomPostfixStep(base)) {
  }
  return base;
}
} // namespace parser_detail

SourceUnitAST parseSourceUnit(const std::vector<Token> &tokens,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds,
                              CompatMode compatMode,
                              LanguageEdition edition) {
  parser_detail::Parser p(tokens, diag, reqIds, compatMode, edition);
  return (edition == LanguageEdition::V1_1) ? p.parseExtendedUnit() : p.parseUnit();
}

void tagSourceUnitPackage(SourceUnitAST &unit, const std::string &packageName,
                          bool implicitPubForV10) {
  bool markPub = implicitPubForV10 && unit.edition == LanguageEdition::V1_0;
  for (auto &imp : unit.imports)
    imp.packageName = packageName;
  for (auto &e : unit.enums) {
    e.packageName = packageName;
    if (markPub)
      e.isPub = true;
  }
  for (auto &c : unit.topConsts) {
    c.packageName = packageName;
    if (markPub)
      c.isPub = true;
  }
  for (auto &f : unit.constFuncs) {
    f.packageName = packageName;
    if (markPub)
      f.isPub = true;
  }
  for (auto &s : unit.structs) {
    s.packageName = packageName;
    if (markPub)
      s.isPub = true;
  }
  for (auto &p : unit.topParams)
    p.packageName = packageName;
  for (auto &d : unit.declares) {
    d.packageName = packageName;
    if (markPub)
      d.isPub = true;
  }
  for (auto &m : unit.modules) {
    m.packageName = packageName;
    if (markPub)
      m.isPub = true;
  }
}

void mergeSourceUnitInto(SourceUnitAST &dst, SourceUnitAST &&src) {
  if (src.edition == LanguageEdition::V1_1)
    dst.edition = LanguageEdition::V1_1;
  for (auto &ps : src.poisonedStructs)
    dst.poisonedStructs.push_back(std::move(ps));
  for (auto &pd : src.poisonedDeclares)
    dst.poisonedDeclares.push_back(std::move(pd));
  for (const auto &[kind, idx] : src.order) {
    switch (kind) {
    case SourceUnitAST::TopItemKind::Import:
      dst.order.emplace_back(kind, dst.imports.size());
      dst.imports.push_back(std::move(src.imports[idx]));
      break;
    case SourceUnitAST::TopItemKind::Struct:
      dst.order.emplace_back(kind, dst.structs.size());
      dst.structs.push_back(std::move(src.structs[idx]));
      break;
    case SourceUnitAST::TopItemKind::Param:
      dst.order.emplace_back(kind, dst.topParams.size());
      dst.topParams.push_back(std::move(src.topParams[idx]));
      break;
    case SourceUnitAST::TopItemKind::Const:
      dst.order.emplace_back(kind, dst.topConsts.size());
      dst.topConsts.push_back(std::move(src.topConsts[idx]));
      break;
    case SourceUnitAST::TopItemKind::ConstFunc:
      dst.order.emplace_back(kind, dst.constFuncs.size());
      dst.constFuncs.push_back(std::move(src.constFuncs[idx]));
      break;
    case SourceUnitAST::TopItemKind::Enum:
      dst.order.emplace_back(kind, dst.enums.size());
      dst.enums.push_back(std::move(src.enums[idx]));
      break;
    case SourceUnitAST::TopItemKind::Declare:
      dst.order.emplace_back(kind, dst.declares.size());
      dst.declares.push_back(std::move(src.declares[idx]));
      break;
    case SourceUnitAST::TopItemKind::Module:
      dst.order.emplace_back(kind, dst.modules.size());
      dst.modules.push_back(std::move(src.modules[idx]));
      break;
    }
  }
}

} // namespace nsx::fe
