// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_PARSER_INTERNAL_H
#define NSX_FRONTEND_PARSER_INTERNAL_H

#include "nsx/Frontend/AST.h"
#include "nsx/Frontend/Diagnostic.h"
#include "nsx/Frontend/Token.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nsx::fe::parser_detail {

class Parser {
public:
  Parser(const std::vector<Token> &tokens, DiagnosticEngine &diag,
         std::vector<std::string> &reqIds, CompatMode compatMode,
         LanguageEdition edition)
      : tokens_(tokens), diag_(diag), reqIds_(reqIds), compatMode_(compatMode),
        edition_(edition) {}

  SourceUnitAST parseUnit();
  SourceUnitAST parseExtendedUnit();

private:
  enum class SyncMode { StructMember, DeclareMember, ModuleStmt };

  const std::vector<Token> &tokens_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
  std::vector<std::string> *activePoisonedNames_ = nullptr;
  CompatMode compatMode_ = CompatMode::Strict;
  LanguageEdition edition_ = LanguageEdition::V1_0;
  size_t idx_ = 0;
  bool seenStmtSemicolon_ = false;
  bool seenSimpleStmt_ = false;
  bool seenActionStmt_ = false;
  bool seenBinaryOp_ = false;
  bool allowCommaAsSimpleStmtTerminator_ = false;
  bool hasSplitGt_ = false;
  Token splitGtTok_{TokKind::Gt, ">", {}};

  void addReq(const char *id) { reqIds_.emplace_back(id); }
  void addReqOnce(bool &flag, const char *id) {
    if (!flag) {
      flag = true;
      reqIds_.emplace_back(id);
    }
  }

  const Token &peek(size_t offset = 0) const {
    if (hasSplitGt_ && offset == 0)
      return splitGtTok_;
    if (idx_ + offset >= tokens_.size())
      return tokens_.back();
    return tokens_[idx_ + offset];
  }

  bool atEnd() const { return peek().kind == TokKind::Eof; }
  bool check(TokKind k) const { return peek().kind == k; }

  const Token &advance() {
    if (hasSplitGt_) {
      hasSplitGt_ = false;
      ++idx_;
      return splitGtTok_;
    }
    const Token &t = peek();
    if (!atEnd())
      ++idx_;
    return t;
  }

  bool match(TokKind k) {
    if (!check(k))
      return false;
    advance();
    return true;
  }

  const SourceLoc &lastConsumedLoc() const {
    if (hasSplitGt_)
      return tokens_[idx_].loc;
    return idx_ > 0 ? tokens_[idx_ - 1].loc : peek().loc;
  }

  void errorAt(const Token &tok, const std::string &code,
               const std::string &msg, std::string reqId = "",
               std::vector<FixItEdit> fixits = {}) {
    diag_.error(code, "parse", tok.loc, msg, std::move(reqId),
                std::move(fixits));
  }

  void errorAtCurrent(const std::string &code, const std::string &msg,
                      std::string reqId = "",
                      std::vector<FixItEdit> fixits = {}) {
    errorAt(peek(), code, msg, std::move(reqId), std::move(fixits));
  }

  bool expect(TokKind k, const std::string &msg) {
    if (check(k)) {
      advance();
      return true;
    }
    errorAtCurrent("E2001", msg);
    return false;
  }

  static std::unique_ptr<ExprAST> makeErrorExpr(const SourceLoc &loc) {
    auto err = std::make_unique<ExprAST>();
    err->kind = ExprAST::Kind::Error;
    err->loc = loc;
    return err;
  }

  // Shared & Edition 1.0 methods (Parser.cpp)
  bool expectSemicolonWithFixIt(const std::string &msg, const char *reqId,
                                const char *fixItDesc);
  bool expectStmtSemicolon(const std::string &msg);
  static bool isKeywordToken(TokKind k);
  std::string parseIdent(const std::string &ctxMsg);
  bool isTopItemBoundary() const;
  bool canStartDeclareMember() const;
  static bool isModuleDeclKeyword(TokKind k);
  static bool isModuleActionKeyword(TokKind k);
  bool isModuleStmtSyncPoint() const;
  static bool isExprRecoveryStopToken(TokKind k);
  void synchronizeTop(SourceUnitAST *unit = nullptr);
  void recordPoisonedIfIdent(std::vector<std::string> *poisoned) const;
  void skipBalancedBraces();
  bool isBracketRecoveryStopPoint() const;
  void recoverCloseBracket(const std::string &msg);
  void recoverCloseParen(const std::string &msg);
  bool shouldStopSyncAtOuterLevel(SyncMode mode, bool hasStartIdx) const;
  void synchronizeUntilBoundary(SyncMode mode, size_t startIdx,
                                std::vector<std::string> *poisoned);
  void synchronizeStructMember(size_t startIdx,
                               std::vector<std::string> &poisoned);
  void synchronizeDeclareMember(size_t startIdx,
                                std::vector<std::string> &poisoned);
  void synchronizeStmt(size_t startIdx = SIZE_MAX,
                       std::vector<std::string> *poisoned = nullptr);
  uint64_t parseUIntText(const Token &tok);

  StructMemberAST parseOneStructMember();
  void parseStructMemberDeclLine(StructDefAST &sd);
  bool beginStructDefHeader(StructDefAST &sd);
  void finishStructDefFooter(StructDefAST &sd, size_t diagBefore);
  StructDefAST parseStructDef();
  std::vector<ParamDeclAST>
  parseParamDecls(std::vector<std::string> *poisoned = nullptr,
                  bool inDeclare = false);
  void parseDeclareModifiers(DeclareAST &d);
  void parseDeclareMember(DeclareAST &d);
  bool beginDeclareHeader(DeclareAST &d);
  void finishDeclareFooter(DeclareAST &d, size_t diagBefore);
  DeclareAST parseDeclare();
  PortDeclAST::Dir parsePortDirKeyword();
  void parsePortSignalListAndSemi(PortDeclAST &p, size_t startIdx,
                                  std::vector<std::string> *poisoned);
  PortDeclAST parsePortDecl(std::vector<std::string> *poisoned = nullptr);
  void parseOneSigBracket(SignalDeclAST &s);
  SignalDeclAST parseSig();
  void parseModuleBodyAndCloseBrace(ModuleAST &m, size_t diagBefore);
  void parseSubmoduleInstanceListAndSemi(DeclItemAST &d, size_t startIdx);
  ModuleAST parseModule();
  void skipInvalidControlPortWidth();
  ControlPortDeclAST parseOneControlPortItem(ControlPortDeclAST::Kind kind,
                                             size_t portsCountBefore);
  std::vector<ControlPortDeclAST>
  parseControlPortDecls(ControlPortDeclAST::Kind kind, size_t portsCountBefore,
                        std::vector<std::string> *poisoned = nullptr,
                        bool inDeclare = false);
  void finishModuleDeclSemicolon(size_t startIdx, bool hadInvalidName,
                                 const std::string &semiMsg);
  DeclItemAST parseSignalListDecl(DeclItemAST::Kind kind,
                                  const std::string &semiMsg);
  MemDeclAST parseOneMemDecl();
  DeclItemAST parseMemDecl();
  ControlPortDeclAST parseOneProcDecl();
  DeclItemAST parseProcNameDecl();
  DeclItemAST parseNameListDecl(DeclItemAST::Kind kind,
                                const std::string &identMsg,
                                const std::string &semiMsg);
  DeclItemAST parseFirstStateDecl();
  bool isStandaloneBraceInitList() const;
  void parseStructVarInitializer(StructVarItemAST &item, bool allowInit,
                                 bool allowMemberInitList = true);
  StructVarItemAST parseOneStructVarItem(bool allowInit,
                                         bool allowMemberInitList = true);
  DeclItemAST parseStructVarDecl();
  SubmodArgAST parseOneSubmodParam(bool &seenPos, bool &seenNamed);
  void parseSubmodInstParams(SubmodInstItemAST &inst);
  SubmodInstItemAST parseOneSubmodInst();
  DeclItemAST parseSubmoduleDecl();
  DeclItemAST parseRegDecl();
  DeclItemAST parseDecl();
  RegDeclAST parseRegDef();
  bool startsDeclToken(bool inSeq = false) const;

  std::vector<std::unique_ptr<StmtAST>> parseLoopBody(const SourceLoc &loc);
  std::unique_ptr<StmtAST> parseForUpdate(bool isSync = true);
  std::unique_ptr<StmtAST> parseSeqStmt();
  std::unique_ptr<StmtAST> parseWhileStmt();
  ForInitItemAST parseOneForInit();
  void parseCompatForInitBlock(StmtAST &fSt);
  void parseForHeaderClauses(StmtAST &fSt);
  std::unique_ptr<StmtAST> parseForStmt();
  std::unique_ptr<StmtAST> parseProcStmt();
  std::unique_ptr<StmtAST> parseStateStmt();
  std::unique_ptr<StmtAST> parseGotoStmt();
  std::unique_ptr<StmtAST> parseFinishStmt();
  void parseSelectionElseBranch(StmtAST &selSt, bool &hasElse);
  std::unique_ptr<StmtAST> parseSelectionStmt();
  std::unique_ptr<StmtAST> parseFuncBodyStmt();
  std::unique_ptr<StmtAST> parseGenerateStmt();
  std::unique_ptr<StmtAST> parseSimInitStmt(const Token &bt);
  std::unique_ptr<StmtAST> parseSimDelayStmt(const Token &bt);
  std::unique_ptr<StmtAST> parseSimTaskStmt(const Token &bt);
  std::unique_ptr<StmtAST> parseReadMemStmt(const Token &bt);
  bool tryParseBuiltinStmt(std::unique_ptr<StmtAST> &out);
  std::unique_ptr<StmtAST> parseReturnStmt();
  std::unique_ptr<StmtAST> parseLhsUnpackAssignStmt();
  bool isLhsConcatAhead() const;
  std::unique_ptr<StmtAST> parseBraceStmt();
  std::unique_ptr<StmtAST> parseIfStmt();
  std::unique_ptr<StmtAST> parsePreIncDecStmt();
  std::unique_ptr<StmtAST> finishCallStmt(const SourceLoc &stmtLoc,
                                          std::unique_ptr<ExprAST> lhs);
  static void populateAssignLhsMetadata(StmtAST &st, const ExprAST &lhs);
  std::unique_ptr<StmtAST> parseAtomLedStmt();
  std::unique_ptr<StmtAST> parseStmt();

  std::unique_ptr<ExprAST> parseExpr();
  std::unique_ptr<ExprAST> makeBinary(BinaryOpKind op, const SourceLoc &loc,
                                      std::unique_ptr<ExprAST> l,
                                      std::unique_ptr<ExprAST> r);
  std::unique_ptr<ExprAST> parseLand();
  std::unique_ptr<ExprAST> parseBor();
  std::unique_ptr<ExprAST> parseBx();
  std::unique_ptr<ExprAST> parseEqual();
  std::unique_ptr<ExprAST> parseRel();
  std::unique_ptr<ExprAST> parseShift();
  std::unique_ptr<ExprAST> parseSum();
  std::unique_ptr<ExprAST> parseProd();
  std::unique_ptr<ExprAST> parseUnary();
  std::vector<CallArgAST> parseCallArgs();
  static bool isConstBuiltinFunc(const std::string &name);
  std::unique_ptr<ExprAST> parseBuiltinAtom();
  std::unique_ptr<ExprAST> parseIdentOrPathPrimary();
  std::unique_ptr<ExprAST> parsePrimaryBase();
  static int parseCompatBasedRadix(char ch);
  static int parseCompatHexDigit(char ch);
  std::unique_ptr<ExprAST> tryParseCompatBasedTailExpr();
  std::unique_ptr<ExprAST> parseWidthCastOperand();
  std::unique_ptr<ExprAST>
  parseAtomWidthOrReplicate(std::unique_ptr<ExprAST> base);
  bool parseAtomPostfixStep(std::unique_ptr<ExprAST> &base);
  std::unique_ptr<ExprAST> parseAtom();

  // Extended language methods (ParserExtensions.cpp)
  void parseExtendedTopItem(SourceUnitAST &unit);
  void synchronizeExtendedTop();
  ImportDeclAST parseImportDecl();
  AttributeAST parseOneAttribute();
  std::vector<AttributeAST> parseAttributeList();
  bool expectCloseGenericAngle();
  size_t scanMatchingGenericAngleEnd(size_t ltIdx,
                                       bool insideOuterGeneric = false) const;
  std::unique_ptr<ExprAST> parseGenericConstArgExpr();
  GenericArgAST parseOneGenericArg(bool allowNamed);
  std::vector<GenericArgAST> parseGenericArgs();
  GenericParamAST parseOneGenericParam(bool allowModuleProto);
  std::vector<GenericParamAST> parseGenericParams(bool allowModuleProto);
  ConstDeclAST parseConstDecl(std::vector<AttributeAST> attrs, bool isPub);
  TypeSpecAST parseTypeSpec(const char *errMsg);
  ConstFuncDefAST parseConstFuncDef(std::vector<AttributeAST> attrs, bool isPub,
                                    bool hasConstKw);
  EnumVariantAST parseOneEnumVariant();
  EnumDefAST parseEnumDef(std::vector<AttributeAST> attrs, bool isPub);
  std::unique_ptr<ExprAST>
  parseBracketWidthSpec(SourceLoc &widthLocOut, const char *closeMsg);
  std::unique_ptr<ExprAST> parseBitTypeWidth(SourceLoc &widthLocOut);
  void parseStructMemberLine(std::vector<StructBodyItemAST> &out,
                               std::vector<std::string> &poisoned);
  std::unique_ptr<ExprAST> parseConstIfHeaderCond();
  void parseBracedStmtsInto(std::vector<std::unique_ptr<StmtAST>> &out,
                            const char *openMsg, const char *closeMsg);
  std::unique_ptr<ConstIfStructAST>
  parseConstIfStruct(std::vector<std::string> &poisoned);
  void parseStructItems(std::vector<StructBodyItemAST> &out,
                          std::vector<std::string> &poisoned);
  StructDefAST parseExtendedStructDef(std::vector<AttributeAST> attrs, bool isPub);
  PortDeclAST parseExtendedPortDecl(std::vector<std::string> *poisoned = nullptr);
  std::unique_ptr<ConstIfDeclareAST> parseConstIfDeclare(DeclareAST &owner);
  void parseDeclareItems(std::vector<DeclareBodyItemAST> &out,
                           DeclareAST &owner);
  DeclareAST parseExtendedDeclare(std::vector<AttributeAST> attrs, bool isPub);
  ModuleAST parseExtendedModule(std::vector<AttributeAST> attrs, bool isPub);
  bool startsBitTypedVarOrMemDecl() const;
  bool startsGenericTypedOrSubmodDecl() const;
  bool startsExtendedDeclToken(bool inSeq = false) const;
  struct TypedMemPrefix {
    std::string typeName;
    SourceLoc typeLoc;
    std::vector<GenericArgAST> typeGenericArgs;
    std::unique_ptr<ExprAST> prefixWidthExpr;
    SourceLoc prefixWidthLoc;
  };
  void parseTypedVarDeclarators(StructVarDeclAST &svd, size_t startIdx);
  void parseTypedMemDeclarators(DeclItemAST &d, TypedMemPrefix pfx,
                                  size_t startIdx);
  DeclItemAST parseBitTypedVarOrMemDecl();
  DeclItemAST parseIdentTypedVarOrMemDecl();
  DeclItemAST parseGenericSubmoduleDecl();
  bool tryParseExtendedDecl(DeclItemAST &out);
  std::unique_ptr<StmtAST> parseConstIfStmt();
  std::unique_ptr<StmtAST> parseConstForStmt();
  std::unique_ptr<StmtAST> parseAttributedStmt();
  bool startsCompoundMatchArmStmt() const;
  MatchStmtArmAST parseOneMatchStmtArm();
  std::unique_ptr<StmtAST> parseMatchStmt(std::vector<AttributeAST> attrs);
  std::vector<std::unique_ptr<ExprAST>> parseMatchTargets();
  std::unique_ptr<ExprAST> parseMatchExpr(std::vector<AttributeAST> attrs);
  std::unique_ptr<ExprAST> parsePatternLiteralExpr(bool allowWildcardQ);
  std::unique_ptr<PatternAST> parsePatternRangeBound();
  std::unique_ptr<PatternAST> parseMatchPatternItem();
  std::unique_ptr<PatternAST> parseMatchPattern();
  std::unique_ptr<ExprAST> parseBitWidthCastExpr();
  std::unique_ptr<ExprAST> parseTypeQueryCall(const Token &bt);
  bool isStructLiteralAhead() const;
  std::unique_ptr<ExprAST>
  parseStructLiteralExpr(std::unique_ptr<ExprAST> typeExpr);
  std::unique_ptr<ExprAST> tryParsePrimaryLead();
};

} // namespace nsx::fe::parser_detail

#endif // NSX_FRONTEND_PARSER_INTERNAL_H
