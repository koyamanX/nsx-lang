// SPDX-License-Identifier: Apache-2.0
#include "nsx/Frontend/Parser.h"

#include <cstdlib>

namespace nsx::fe {

namespace {

class Parser {
public:
  Parser(const std::vector<Token> &tokens, DiagnosticEngine &diag,
         std::vector<std::string> &reqIds)
      : tokens_(tokens), diag_(diag), reqIds_(reqIds) {}

  SourceUnitAST parseUnit() {
    SourceUnitAST unit;
    // @req EBNF-031
    // @req EBNF-093
    // @req NSX-A.1-001
    addReq("EBNF-031");
    addReq("EBNF-093");
    addReq("NSX-A.1-001");

    while (!atEnd()) {
      if (check(TokKind::KwStruct)) {
        size_t idx = unit.structs.size();
        unit.structs.push_back(parseStructDef());
        unit.order.push_back({SourceUnitAST::TopItemKind::Struct, idx});
      } else if (check(TokKind::KwParamInt) || check(TokKind::KwParamStr)) {
        auto params = parseParamDecls();
        for (auto &pr : params) {
          size_t idx = unit.topParams.size();
          unit.topParams.push_back(std::move(pr));
          unit.order.push_back({SourceUnitAST::TopItemKind::Param, idx});
        }
      } else if (check(TokKind::KwDeclare)) {
        size_t idx = unit.declares.size();
        unit.declares.push_back(parseDeclare());
        unit.order.push_back({SourceUnitAST::TopItemKind::Declare, idx});
      } else if (check(TokKind::KwModule)) {
        size_t idx = unit.modules.size();
        unit.modules.push_back(parseModule());
        unit.order.push_back({SourceUnitAST::TopItemKind::Module, idx});
      } else {
        errorAtCurrent("E2001", "expected 'struct', 'declare', or 'module' at top level");
        synchronizeTop();
      }
    }
    return unit;
  }

private:
  const std::vector<Token> &tokens_;
  DiagnosticEngine &diag_;
  std::vector<std::string> &reqIds_;
  size_t idx_ = 0;
  bool seenStmtSemicolon_ = false;
  bool seenSimpleStmt_ = false;
  bool seenActionStmt_ = false;
  bool seenBinaryOp_ = false;

  void addReq(const char *id) { reqIds_.push_back(id); }
  void addReqOnce(bool &flag, const char *id) {
    if (!flag) {
      flag = true;
      reqIds_.push_back(id);
    }
  }

  const Token &peek(size_t offset = 0) const {
    if (idx_ + offset >= tokens_.size())
      return tokens_.back();
    return tokens_[idx_ + offset];
  }

  bool atEnd() const { return peek().kind == TokKind::Eof; }
  bool check(TokKind k) const { return peek().kind == k; }

  const Token &advance() {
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

  void errorAt(const Token &tok, const std::string &code,
               const std::string &msg) {
    diag_.error(code, "parse", tok.loc, msg);
  }

  void errorAtCurrent(const std::string &code, const std::string &msg) {
    errorAt(peek(), code, msg);
  }

  bool expect(TokKind k, const std::string &msg) {
    if (check(k)) {
      advance();
      return true;
    }
    errorAtCurrent("E2001", msg);
    return false;
  }

  bool expectStmtSemicolon(const std::string &msg) {
    // @req NSX-1.1-013
    // @req NSX-1.1-014
    // @req NSX-3.4-007
    addReqOnce(seenStmtSemicolon_, "NSX-1.1-013");
    addReqOnce(seenStmtSemicolon_, "NSX-1.1-014");
    addReqOnce(seenStmtSemicolon_, "NSX-3.4-007");
    return expect(TokKind::Semicolon, msg);
  }

  static bool isKeywordToken(TokKind k) {
    switch (k) {
    case TokKind::KwDeclare:
    case TokKind::KwModule:
    case TokKind::KwInterface:
    case TokKind::KwInput:
    case TokKind::KwOutput:
    case TokKind::KwWire:
    case TokKind::KwReg:
    case TokKind::KwIf:
    case TokKind::KwElse:
    case TokKind::KwAlt:
    case TokKind::KwAny:
    case TokKind::KwMem:
    case TokKind::KwFuncIn:
    case TokKind::KwFuncOut:
    case TokKind::KwFuncSelf:
    case TokKind::KwFunc:
    case TokKind::KwReturn:
    case TokKind::KwInout:
    case TokKind::KwStruct:
    case TokKind::KwParamInt:
    case TokKind::KwParamStr:
    case TokKind::KwSimulation:
    case TokKind::KwSeq:
    case TokKind::KwWhile:
    case TokKind::KwFor:
    case TokKind::KwGoto:
    case TokKind::KwLabelName:
    case TokKind::KwProc:
    case TokKind::KwProcName:
    case TokKind::KwFinish:
    case TokKind::KwInvoke:
    case TokKind::KwState:
    case TokKind::KwStateName:
    case TokKind::KwFirstState:
    case TokKind::KwInteger:
    case TokKind::KwVariable:
    case TokKind::KwGenerate:
      return true;
    default:
      return false;
    }
  }

  std::string parseIdent(const std::string &ctxMsg) {
    if (check(TokKind::Ident)) {
      return advance().text;
    }
    if (check(TokKind::ReservedUnsupported) || check(TokKind::BuiltinIdent) ||
        isKeywordToken(peek().kind)) {
      addReq("NSX-A.2-004");
      errorAtCurrent("E2002", "reserved word '" + peek().text +
                                  "' cannot be used as an identifier");
      advance();
      return "<invalid>";
    }
    errorAtCurrent("E2001", ctxMsg);
    return "<invalid>";
  }

  void synchronizeTop() {
    while (!atEnd() && !check(TokKind::KwStruct) &&
           !check(TokKind::KwParamInt) && !check(TokKind::KwParamStr) &&
           !check(TokKind::KwDeclare) && !check(TokKind::KwModule))
      advance();
  }

  void synchronizeStmt() {
    while (!atEnd() && !check(TokKind::Semicolon) && !check(TokKind::RBrace))
      advance();
    if (check(TokKind::Semicolon))
      advance();
  }

  uint64_t parseUIntText(const Token &tok) {
    uint64_t v = 0;
    for (char c : tok.text) {
      if (v > (UINT64_MAX - 9) / 10)
        return UINT64_MAX;
      v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    return v;
  }

  // @req EBNF-054
  // @req NSX-1.5-017
  StructDefAST parseStructDef() {
    addReq("EBNF-054");
    addReq("NSX-1.5-017");
    StructDefAST sd;
    sd.loc = peek().loc;
    expect(TokKind::KwStruct, "expected 'struct'");
    SourceLoc nameLoc = peek().loc;
    sd.name = parseIdent("expected struct name after 'struct'");
    if (sd.name != "<invalid>")
      sd.loc = nameLoc;
    if (!expect(TokKind::LBrace, "expected '{' after struct name"))
      return sd;
    if (check(TokKind::RBrace)) {
      errorAtCurrent("E2001", "struct definition requires at least one member");
    }
    while (!atEnd() && !check(TokKind::RBrace)) {
      auto parseOneMember = [&]() {
        StructMemberAST m;
        m.loc = peek().loc;
        m.name = parseIdent("expected member name in struct");
        if (match(TokKind::LBracket)) {
          m.widthLoc = peek().loc;
          if (check(TokKind::RBracket)) {
            errorAtCurrent("E2001", "expected width expression inside '[]'");
          } else {
            m.widthExpr = parseExpr();
          }
          expect(TokKind::RBracket, "expected ']' after struct member width");
        }
        sd.members.push_back(std::move(m));
      };
      parseOneMember();
      while (match(TokKind::Comma))
        parseOneMember();
      if (!expect(TokKind::Semicolon, "expected ';' after struct member"))
        synchronizeStmt();
    }
    expect(TokKind::RBrace, "expected '}' to close struct definition");
    // @req NSX-1.1-016
    if (!expect(TokKind::Semicolon, "expected ';' after struct '}'"))
      addReq("NSX-1.1-016");
    return sd;
  }

  // @req EBNF-053
  std::vector<ParamDeclAST> parseParamDecls() {
    addReq("EBNF-053");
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
    expect(TokKind::Semicolon, "expected ';' after parameter declaration");
    return out;
  }

  // @req EBNF-001
  // @req EBNF-003
  // @req EBNF-032
  DeclareAST parseDeclare() {
    addReq("EBNF-001");
    addReq("EBNF-032");
    DeclareAST d;
    d.loc = peek().loc;
    expect(TokKind::KwDeclare, "expected 'declare'");
    SourceLoc nameLoc = peek().loc;
    d.name = parseIdent("expected module name after 'declare'");
    if (d.name != "<invalid>")
      d.loc = nameLoc;
    while (check(TokKind::KwInterface) || check(TokKind::KwSimulation)) {
      addReq("EBNF-003");
      if (match(TokKind::KwInterface)) {
        if (d.isInterface || d.isSimulation)
          errorAtCurrent("E2001", "cannot combine or repeat 'interface'/'simulation' in 'declare'");
        d.isInterface = true;
      } else {
        advance();
        if (d.isInterface || d.isSimulation) {
          // @req NSX-1.2-022
          addReq("NSX-1.2-022");
          errorAtCurrent("E2001", "cannot combine or repeat 'interface'/'simulation' in 'declare'");
        }
        d.isSimulation = true;
      }
    }
    if (!expect(TokKind::LBrace, "expected '{' after module name"))
      return d;

    while (!atEnd() && !check(TokKind::RBrace)) {
      if (check(TokKind::KwInput) || check(TokKind::KwOutput) ||
          check(TokKind::KwInout)) {
        d.ports.push_back(parsePortDecl());
      } else if (check(TokKind::KwFuncIn) || check(TokKind::KwFuncOut)) {
        auto k = check(TokKind::KwFuncIn) ? ControlPortDeclAST::Kind::FuncIn
                                          : ControlPortDeclAST::Kind::FuncOut;
        advance();
        auto items = parseControlPortDecls(k, d.ports.size());
        for (auto &cp : items)
          d.controlPorts.push_back(std::move(cp));
      } else if (check(TokKind::KwParamInt) || check(TokKind::KwParamStr)) {
        auto params = parseParamDecls();
        for (auto &pr : params)
          d.params.push_back(std::move(pr));
      } else {
        errorAtCurrent("E2001", "expected port or control port declaration");
        synchronizeStmt();
      }
    }
    // @req NSX-1.1-015
    if (expect(TokKind::RBrace, "expected '}' to close 'declare'"))
      addReq("NSX-1.1-015");
    return d;
  }

  // @req EBNF-004
  // @req EBNF-033
  PortDeclAST parsePortDecl() {
    addReq("EBNF-004");
    addReq("EBNF-033");
    PortDeclAST p;
    if (match(TokKind::KwInput)) {
      p.dir = PortDeclAST::Dir::Input;
    } else if (match(TokKind::KwOutput)) {
      p.dir = PortDeclAST::Dir::Output;
    } else {
      expect(TokKind::KwInout, "expected 'input', 'output', or 'inout'");
      p.dir = PortDeclAST::Dir::Inout;
    }
    p.signals.push_back(parseSig());
    while (match(TokKind::Comma)) {
      p.signals.push_back(parseSig());
    }
    expect(TokKind::Semicolon, "expected ';' after port declaration");
    return p;
  }

  // @req EBNF-005
  // @req EBNF-034
  SignalDeclAST parseSig() {
    addReq("EBNF-005");
    addReq("EBNF-034");
    SignalDeclAST s;
    s.loc = peek().loc;
    s.name = parseIdent("expected signal identifier");
    if (match(TokKind::LBracket)) {
      s.hasExplicitWidth = true;
      s.widthLoc = peek().loc;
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
      } else if (check(TokKind::RBracket)) {
        errorAtCurrent("E2001", "expected bitwidth expression inside '[]'");
        s.width = 1;
      } else {
        s.widthExpr = parseExpr();
        s.width = 1;
      }
      expect(TokKind::RBracket, "expected ']' after bitwidth");
    }
    return s;
  }

  // @req EBNF-002
  // @req EBNF-035
  ModuleAST parseModule() {
    addReq("EBNF-002");
    addReq("EBNF-035");
    ModuleAST m;
    m.loc = peek().loc;
    expect(TokKind::KwModule, "expected 'module'");
    SourceLoc nameLoc = peek().loc;
    m.name = parseIdent("expected module name after 'module'");
    if (m.name != "<invalid>")
      m.loc = nameLoc;
    if (!expect(TokKind::LBrace, "expected '{' after module name"))
      return m;

    while (!atEnd() && !check(TokKind::RBrace)) {
      auto st = parseStmt();
      if (st)
        m.stmts.push_back(std::move(st));
    }
    // @req NSX-1.1-015
    if (expect(TokKind::RBrace, "expected '}' to close 'module'"))
      addReq("NSX-1.1-015");
    return m;
  }

  // @req EBNF-006
  // @req EBNF-081
  // @req EBNF-087
  std::vector<ControlPortDeclAST>
  parseControlPortDecls(ControlPortDeclAST::Kind kind, size_t portsCountBefore) {
    addReq(kind == ControlPortDeclAST::Kind::FuncSelf ? "EBNF-081" : "EBNF-006");
    addReq("EBNF-087");
    std::vector<ControlPortDeclAST> items;

    auto parseOneItem = [&]() {
      ControlPortDeclAST cp;
      cp.kind = kind;
      cp.portsCountBefore = portsCountBefore;
      cp.loc = peek().loc;
      cp.name = parseIdent("expected control port name");
      if (check(TokKind::LBracket)) {
        // @req NSX-1.3-011
        addReq("NSX-1.3-011");
        errorAtCurrent("E2001", "control port cannot have a bitwidth specification");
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
      // @req NSX-1.3-008
      if (match(TokKind::LParen)) {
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
      } else {
        addReq("NSX-1.3-008");
      }
      items.push_back(std::move(cp));
    };

    parseOneItem();
    while (match(TokKind::Comma))
      parseOneItem();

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
    expect(TokKind::Semicolon, "expected ';' after control port declaration");
    return items;
  }

  // @req EBNF-036
  // @req EBNF-037
  // @req EBNF-051
  DeclItemAST parseDecl() {
    addReq("EBNF-036");
    DeclItemAST d;
    if (match(TokKind::KwWire)) {
      d.kind = DeclItemAST::Kind::Wire;
      d.wires.push_back(parseSig());
      while (match(TokKind::Comma))
        d.wires.push_back(parseSig());
      expect(TokKind::Semicolon, "expected ';' after wire declaration");
      return d;
    }
    if (match(TokKind::KwMem)) {
      addReq("EBNF-051");
      d.kind = DeclItemAST::Kind::Mem;
      auto parseOneMem = [&]() -> MemDeclAST {
        MemDeclAST md;
        md.loc = peek().loc;
        md.name = parseIdent("expected memory name after 'mem'");
        expect(TokKind::LBracket, "expected '[' and depth after memory name");
        md.depthLoc = peek().loc;
        md.depthExpr = parseExpr();
        expect(TokKind::RBracket, "expected ']' after memory depth");
        if (match(TokKind::LBracket)) {
          md.widthLoc = peek().loc;
          md.widthExpr = parseExpr();
          expect(TokKind::RBracket, "expected ']' after memory word width");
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
              expect(TokKind::RBrace,
                     "expected '}' after memory initializer list");
            }
          }
        }
        return md;
      };
      d.mems.push_back(parseOneMem());
      while (match(TokKind::Comma))
        d.mems.push_back(parseOneMem());
      expect(TokKind::Semicolon, "expected ';' after memory declaration");
      return d;
    }
    if (match(TokKind::KwFuncSelf)) {
      d.kind = DeclItemAST::Kind::FuncSelf;
      d.funcSelfs = parseControlPortDecls(ControlPortDeclAST::Kind::FuncSelf, 0);
      return d;
    }
    if (match(TokKind::KwProcName)) {
      // @req EBNF-065
      // @req EBNF-086
      // @req NSX-1.4-011
      addReq("EBNF-065");
      addReq("EBNF-086");
      d.kind = DeclItemAST::Kind::ProcName;
      auto parseOneProc = [&]() {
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
        d.procDecls.push_back(std::move(cp));
      };
      parseOneProc();
      while (match(TokKind::Comma))
        parseOneProc();
      expect(TokKind::Semicolon, "expected ';' after 'proc_name' declaration");
      return d;
    }
    if (match(TokKind::KwStateName)) {
      // @req EBNF-069
      // @req NSX-1.4-013
      addReq("EBNF-069");
      d.kind = DeclItemAST::Kind::StateName;
      auto parseOneState = [&]() {
        SignalDeclAST sd;
        sd.loc = peek().loc;
        sd.name = parseIdent("expected state name after 'state_name'");
        d.nameDecls.push_back(std::move(sd));
      };
      parseOneState();
      while (match(TokKind::Comma))
        parseOneState();
      expect(TokKind::Semicolon, "expected ';' after 'state_name' declaration");
      return d;
    }
    if (match(TokKind::KwFirstState)) {
      // @req EBNF-090
      // @req NSX-1.4-014
      addReq("EBNF-090");
      d.kind = DeclItemAST::Kind::FirstState;
      SignalDeclAST sd;
      sd.loc = peek().loc;
      sd.name = parseIdent("expected state name after 'first_state'");
      d.nameDecls.push_back(std::move(sd));
      expect(TokKind::Semicolon, "expected ';' after 'first_state' declaration");
      return d;
    }
    if (match(TokKind::KwLabelName)) {
      // @req EBNF-089
      addReq("EBNF-089");
      d.kind = DeclItemAST::Kind::LabelName;
      auto parseOneLabel = [&]() {
        SignalDeclAST sd;
        sd.loc = peek().loc;
        sd.name = parseIdent("expected label name after 'label_name'");
        d.nameDecls.push_back(std::move(sd));
      };
      parseOneLabel();
      while (match(TokKind::Comma))
        parseOneLabel();
      expect(TokKind::Semicolon, "expected ';' after 'label_name' declaration");
      return d;
    }
    if (match(TokKind::KwInteger)) {
      // @req EBNF-072
      addReq("EBNF-072");
      d.kind = DeclItemAST::Kind::Integer;
      auto parseOneInt = [&]() {
        SignalDeclAST sd;
        sd.loc = peek().loc;
        sd.name = parseIdent("expected integer variable name");
        d.nameDecls.push_back(std::move(sd));
      };
      parseOneInt();
      while (match(TokKind::Comma))
        parseOneInt();
      expect(TokKind::Semicolon, "expected ';' after 'integer' declaration");
      return d;
    }
    if (match(TokKind::KwVariable)) {
      // @req EBNF-072
      addReq("EBNF-072");
      d.kind = DeclItemAST::Kind::Variable;
      d.wires.push_back(parseSig());
      while (match(TokKind::Comma))
        d.wires.push_back(parseSig());
      expect(TokKind::Semicolon, "expected ';' after 'variable' declaration");
      return d;
    }
    if (check(TokKind::Ident) &&
        (peek(1).kind == TokKind::KwWire || peek(1).kind == TokKind::KwReg)) {
      // @req EBNF-080
      addReq("EBNF-080");
      d.kind = DeclItemAST::Kind::StructVar;
      d.structVar.typeLoc = peek().loc;
      d.structVar.structName = parseIdent("expected struct type name");
      d.structVar.isReg = match(TokKind::KwReg);
      if (!d.structVar.isReg)
        expect(TokKind::KwWire, "expected 'wire' or 'reg'");
      auto parseOneStructVar = [&]() {
        StructVarItemAST item;
        item.loc = peek().loc;
        item.name = parseIdent("expected struct variable name");
        if (match(TokKind::LBracket)) {
          item.countLoc = peek().loc;
          if (check(TokKind::RBracket)) {
            errorAtCurrent("E2001", "expected element count inside '[]'");
          } else {
            item.countExpr = parseExpr();
          }
          expect(TokKind::RBracket, "expected ']' after struct array count");
        }
        if (match(TokKind::Assign)) {
          item.hasInit = true;
          item.initLoc = peek().loc;
          if (!d.structVar.isReg) {
            errorAtCurrent("E2001", "struct 'wire' cannot have an initializer");
          }
          if (match(TokKind::LBrace)) {
            addReq("EBNF-080");
            if (item.countExpr) {
              errorAtCurrent("E2001",
                             "struct register array does not accept initializer list");
              while (!atEnd() && !check(TokKind::RBrace))
                advance();
              expect(TokKind::RBrace, "expected '}'");
            } else {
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
          } else {
            item.initExpr = parseExpr();
          }
        }
        d.structVar.vars.push_back(std::move(item));
      };
      parseOneStructVar();
      while (match(TokKind::Comma))
        parseOneStructVar();
      expect(TokKind::Semicolon, "expected ';' after struct variable declaration");
      return d;
    }
    if (check(TokKind::Ident) && peek(1).kind == TokKind::Ident) {
      // @req EBNF-052
      addReq("EBNF-052");
      d.kind = DeclItemAST::Kind::Submodule;
      d.submodule.typeLoc = peek().loc;
      d.submodule.moduleName = parseIdent("expected module type name");
      auto parseOneInst = [&]() {
        SubmodInstItemAST inst;
        inst.loc = peek().loc;
        inst.name = parseIdent("expected instance name");
        if (match(TokKind::LBracket)) {
          inst.countLoc = peek().loc;
          if (check(TokKind::RBracket)) {
            addReq("EBNF-052");
            errorAtCurrent("E2001", "expected instance count inside '[]'");
          } else {
            inst.countExpr = parseExpr();
          }
          expect(TokKind::RBracket, "expected ']' after instance count");
        } else if (match(TokKind::LParen)) {
          inst.hasParams = true;
          bool seenPos = false;
          bool seenNamed = false;
          if (!check(TokKind::RParen)) {
            auto parseOneParam = [&]() {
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
              inst.params.push_back(std::move(a));
            };
            parseOneParam();
            while (match(TokKind::Comma))
              parseOneParam();
          }
          expect(TokKind::RParen, "expected ')' after parameter arguments");
          if (seenPos && seenNamed) {
            // @req NSX-1.5-016
            addReq("NSX-1.5-016");
            diag_.error("E2001", "parse", inst.loc,
                        "cannot mix positional and named parameter arguments");
          }
        }
        d.submodule.instances.push_back(std::move(inst));
      };
      parseOneInst();
      while (match(TokKind::Comma))
        parseOneInst();
      expect(TokKind::Semicolon, "expected ';' after submodule declaration");
      return d;
    }
    expect(TokKind::KwReg, "expected 'reg'");
    addReq("EBNF-037");
    d.kind = DeclItemAST::Kind::Reg;
    d.regs.push_back(parseRegDef());
    while (match(TokKind::Comma))
      d.regs.push_back(parseRegDef());
    expect(TokKind::Semicolon, "expected ';' after reg declaration");
    return d;
  }

  // @req EBNF-094
  RegDeclAST parseRegDef() {
    RegDeclAST r;
    r.sig = parseSig();
    if (match(TokKind::Assign)) {
      addReq("EBNF-094");
      r.hasInit = true;
      r.initLoc = peek().loc;
      if (check(TokKind::LBrace)) {
        errorAtCurrent("E2001", "expected integer expression or bit-string initial value");
      } else {
        r.initExpr = parseExpr();
      }
    }
    return r;
  }

  bool startsDeclToken(bool inSeq = false) const {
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
        if (inSeq && peek(2).kind == TokKind::LParen &&
            peek(3).kind == TokKind::RParen)
          return false;
        return true;
      }
    }
    return false;
  }

  // @req EBNF-019
  // @req NSX-3.4-005
  std::vector<std::unique_ptr<StmtAST>> parseLoopBody(const SourceLoc &loc) {
    addReq("EBNF-019");
    addReq("NSX-3.4-005");
    std::vector<std::unique_ptr<StmtAST>> body;
    if (!expect(TokKind::LBrace, "expected '{' for loop body")) {
      return body;
    }
    while (!atEnd() && !check(TokKind::RBrace)) {
      if (startsDeclToken(/*inSeq=*/true)) {
        errorAtCurrent("E2001", "declarations are not permitted directly in loop body");
      }
      auto s = parseStmt();
      if (s)
        body.push_back(std::move(s));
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
  std::unique_ptr<StmtAST> parseForUpdate(bool isSync = true) {
    // @req EBNF-088
    // @req EBNF-092
    addReq(isSync ? "EBNF-092" : "EBNF-088");
    addReq("NSX-3.4-003");
    SourceLoc uLoc = peek().loc;
    if (check(TokKind::PlusPlus) || check(TokKind::MinusMinus)) {
      Token op = advance();
      std::string name = parseIdent("expected variable name in update");
      auto expr = std::make_unique<ExprAST>();
      expr->kind = ExprAST::Kind::IncDec;
      expr->loc = op.loc;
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
    while (!atEnd() && !check(TokKind::RParen))
      advance();
    return nullptr;
  }

  // @req EBNF-011
  // @req NSX-3.4-001
  std::unique_ptr<StmtAST> parseStmt() {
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
    if (startsDeclToken()) {
      auto st = std::make_unique<StmtAST>();
      st->kind = StmtAST::Kind::Decl;
      st->loc = peek().loc;
      st->declItem = parseDecl();
      return st;
    }
    addReqOnce(seenActionStmt_, "EBNF-011");
    addReqOnce(seenActionStmt_, "NSX-3.4-001");
    if (match(TokKind::KwSeq)) {
      // @req EBNF-016
      // @req NSX-3.4-009
      addReq("EBNF-016");
      addReq("NSX-3.4-009");
      auto seqSt = std::make_unique<StmtAST>();
      seqSt->kind = StmtAST::Kind::Seq;
      seqSt->loc = tokens_[idx_ - 1].loc;
      if (!expect(TokKind::LBrace, "expected '{' after 'seq'"))
        return seqSt;
      bool seenItem = false;
      while (!atEnd() && !check(TokKind::RBrace)) {
        if (!seenItem && startsDeclToken(/*inSeq=*/true)) {
          auto dst = std::make_unique<StmtAST>();
          dst->kind = StmtAST::Kind::Decl;
          dst->loc = peek().loc;
          dst->declItem = parseDecl();
          seqSt->stmts.push_back(std::move(dst));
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
      }
      expect(TokKind::RBrace, "expected '}' to close 'seq'");
      return seqSt;
    }
    if (match(TokKind::KwWhile)) {
      // @req EBNF-018
      addReq("EBNF-018");
      auto wSt = std::make_unique<StmtAST>();
      wSt->kind = StmtAST::Kind::While;
      wSt->loc = tokens_[idx_ - 1].loc;
      expect(TokKind::LParen, "expected '(' after 'while'");
      wSt->cond = parseExpr();
      expect(TokKind::RParen, "expected ')' after 'while' condition");
      wSt->stmts = parseLoopBody(wSt->loc);
      return wSt;
    }
    if (match(TokKind::KwFor)) {
      // @req EBNF-020
      // @req EBNF-021
      // @req EBNF-022
      addReq("EBNF-018");
      addReq("EBNF-020");
      addReq("EBNF-021");
      addReq("EBNF-022");
      auto fSt = std::make_unique<StmtAST>();
      fSt->kind = StmtAST::Kind::For;
      fSt->loc = tokens_[idx_ - 1].loc;
      expect(TokKind::LParen, "expected '(' after 'for'");
      if (match(TokKind::Semicolon)) {
        fSt->forHasSemicolons = true;
      } else {
        auto parseOneInit = [&]() {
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
          fSt->forInits.push_back(std::move(item));
        };
        parseOneInit();
        while (match(TokKind::Comma))
          parseOneInit();
        if (match(TokKind::Semicolon))
          fSt->forHasSemicolons = true;
      }
      if (fSt->forHasSemicolons) {
        if (!check(TokKind::Semicolon))
          fSt->cond = parseExpr();
        expect(TokKind::Semicolon, "expected ';' after 'for' condition");
        if (!check(TokKind::RParen))
          fSt->forUpdateStmt = parseForUpdate();
      }
      expect(TokKind::RParen, "expected ')' after 'for' header");
      fSt->stmts = parseLoopBody(fSt->loc);
      return fSt;
    }
    if (match(TokKind::KwProc)) {
      // @req EBNF-066
      addReq("EBNF-066");
      auto pSt = std::make_unique<StmtAST>();
      pSt->kind = StmtAST::Kind::ProcBody;
      pSt->loc = tokens_[idx_ - 1].loc;
      pSt->lhsLoc = peek().loc;
      pSt->lhsName = parseIdent("expected procedure name after 'proc'");
      pSt->thenBranch = parseStmt();
      return pSt;
    }
    if (match(TokKind::KwState)) {
      // @req EBNF-070
      // @req EBNF-091
      addReq("EBNF-070");
      addReq("EBNF-091");
      auto sSt = std::make_unique<StmtAST>();
      sSt->kind = StmtAST::Kind::StateBody;
      sSt->loc = tokens_[idx_ - 1].loc;
      sSt->lhsLoc = peek().loc;
      sSt->lhsName = parseIdent("expected state name after 'state'");
      sSt->thenBranch = parseStmt();
      return sSt;
    }
    if (match(TokKind::KwGoto)) {
      // @req EBNF-071
      // @req NSX-3.4-010
      addReq("EBNF-071");
      addReq("NSX-3.4-010");
      auto gSt = std::make_unique<StmtAST>();
      gSt->kind = StmtAST::Kind::Goto;
      gSt->loc = tokens_[idx_ - 1].loc;
      gSt->lhsLoc = peek().loc;
      gSt->lhsName = parseIdent("expected state or label name after 'goto'");
      expectStmtSemicolon("expected ';' after 'goto' target");
      return gSt;
    }
    if (match(TokKind::KwFinish)) {
      // @req EBNF-068
      addReq("EBNF-068");
      addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
      auto finSt = std::make_unique<StmtAST>();
      finSt->kind = StmtAST::Kind::Finish;
      finSt->loc = tokens_[idx_ - 1].loc;
      if (match(TokKind::LParen)) {
        if (!check(TokKind::RParen)) {
          errorAtCurrent("E2001", "'finish()' does not take any arguments");
          while (!atEnd() && !check(TokKind::RParen))
            advance();
        }
        expect(TokKind::RParen, "expected ')' after 'finish('");
      } else if (!check(TokKind::Semicolon)) {
        finSt->lhsLoc = peek().loc;
        finSt->lhsName = parseIdent("expected procedure name or ';' after 'finish'");
      }
      expectStmtSemicolon("expected ';' after 'finish'");
      return finSt;
    }
    if (check(TokKind::KwAlt) || check(TokKind::KwAny)) {
      // @req EBNF-013
      addReq("EBNF-013");
      bool isAlt = check(TokKind::KwAlt);
      Token kw = advance();
      auto selSt = std::make_unique<StmtAST>();
      selSt->kind = isAlt ? StmtAST::Kind::Alt : StmtAST::Kind::Any;
      selSt->loc = kw.loc;
      if (!expect(TokKind::LBrace,
                  isAlt ? "expected '{' after 'alt'" : "expected '{' after 'any'")) {
        return selSt;
      }
      bool hasElse = false;
      while (!atEnd() && !check(TokKind::RBrace)) {
        if (match(TokKind::KwElse)) {
          // @req NSX-3.2-008
          // @req NSX-3.2-011
          SourceLoc elseLoc = tokens_[idx_ - 1].loc;
          if (selSt->branches.empty()) {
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
            continue;
          }
          hasElse = true;
          selSt->elseBranch = parseStmt();
          if (!atEnd() && !check(TokKind::RBrace)) {
            addReq("NSX-3.2-008");
            errorAtCurrent("E2001", "'else:' must be the last branch in selection statement");
          }
        } else {
          // @req EBNF-014
          addReq("EBNF-014");
          SourceLoc brLoc = peek().loc;
          auto condExpr = parseExpr();
          if (!expect(TokKind::Colon, "expected ':' after branch condition")) {
            synchronizeStmt();
            continue;
          }
          auto bodyStmt = parseStmt();
          GuardedBranchAST gb;
          gb.cond = std::move(condExpr);
          gb.loc = brLoc;
          gb.body = std::move(bodyStmt);
          selSt->branches.push_back(std::move(gb));
        }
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
    if (match(TokKind::KwFunc)) {
      // @req EBNF-063
      addReq("EBNF-063");
      auto fnSt = std::make_unique<StmtAST>();
      fnSt->kind = StmtAST::Kind::FuncBody;
      fnSt->loc = tokens_[idx_ - 1].loc;
      SourceLoc firstLoc = peek().loc;
      std::string firstName =
          parseIdent("expected control port name after 'func'");
      if (match(TokKind::LBracket)) {
        addReq("NSX-1.3-027");
        fnSt->funcInstName = std::move(firstName);
        fnSt->funcInstLoc = firstLoc;
        fnSt->funcInstIndexExpr = parseExpr();
        expect(TokKind::RBracket, "expected ']' after child instance index");
        expect(TokKind::Dot, "expected '.' after child instance index");
        fnSt->funcNameLoc = peek().loc;
        fnSt->funcName = parseIdent("expected control port name after '.'");
      } else if (match(TokKind::Dot)) {
        addReq("NSX-1.3-027");
        fnSt->funcInstName = std::move(firstName);
        fnSt->funcInstLoc = firstLoc;
        fnSt->funcNameLoc = peek().loc;
        fnSt->funcName = parseIdent("expected control port name after '.'");
      } else {
        fnSt->funcNameLoc = firstLoc;
        fnSt->funcName = std::move(firstName);
      }
      fnSt->thenBranch = parseStmt();
      return fnSt;
    }
    if (match(TokKind::KwGenerate)) {
      // @req EBNF-073
      // @req EBNF-088
      addReq("EBNF-073");
      addReq("EBNF-088");
      auto genSt = std::make_unique<StmtAST>();
      genSt->kind = StmtAST::Kind::Generate;
      genSt->loc = tokens_[idx_ - 1].loc;
      expect(TokKind::LParen, "expected '(' after 'generate'");
      genSt->lhsLoc = peek().loc;
      genSt->lhsName = parseIdent("expected 'integer' variable in 'generate' initializer");
      expect(TokKind::Assign, "expected '=' in 'generate' initializer");
      genSt->rhs = parseExpr();
      expect(TokKind::Semicolon, "expected ';' after 'generate' initializer");
      genSt->cond = parseExpr();
      expect(TokKind::Semicolon, "expected ';' after 'generate' condition");
      genSt->forUpdateStmt = parseForUpdate(/*isSync=*/false);
      expect(TokKind::RParen, "expected ')' after 'generate' header");
      genSt->thenBranch = parseStmt();
      return genSt;
    }
    if (check(TokKind::BuiltinIdent)) {
      Token bt = peek();
      if (bt.text == "_init") {
        // @req EBNF-077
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
      if (bt.text == "_delay") {
        // @req EBNF-078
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
        expect(TokKind::Semicolon, "expected ';' after '_delay'");
        return dSt;
      }
      if (bt.text == "_display" || bt.text == "_write" || bt.text == "_monitor" ||
          bt.text == "_finish" || bt.text == "_stop") {
        // @req EBNF-075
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
          errorAt(bt, "E2001", "'_monitor' requires at least one value expression");
        }
        return simSt;
      }
      if (bt.text == "_readmemb" || bt.text == "_readmemh") {
        // @req EBNF-076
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
        expect(TokKind::RParen, "expected ')' after '" + bt.text + "' arguments");
        expectStmtSemicolon("expected ';' after '" + bt.text + "'");
        if ((rmSt->simArgs.size() < 2 || rmSt->simArgs.size() > 4) &&
            !diag_.hasError) {
          errorAt(bt, "E2001",
                  "'" + bt.text + "' expects 2 to 4 arguments (filename, mem [, start [, end]])");
        }
        return rmSt;
      }
    }
    if (match(TokKind::KwReturn)) {
      // @req EBNF-064
      addReq("EBNF-064");
      addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
      auto retSt = std::make_unique<StmtAST>();
      retSt->kind = StmtAST::Kind::Return;
      retSt->loc = tokens_[idx_ - 1].loc;
      retSt->rhs = parseExpr();
      expectStmtSemicolon("expected ';' after return expression");
      return retSt;
    }
    if (check(TokKind::Dot) && peek(1).kind == TokKind::LBrace) {
      // @req EBNF-057
      // @req NSX-3.1-035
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
        errorAtCurrent("E2001",
                       "left-hand side unpacking '.{...}' only supports '='");
        st->opLoc = advance().loc;
      } else {
        errorAtCurrent("E2001", "expected '=' after '.{...}'");
        synchronizeStmt();
        return nullptr;
      }
      st->rhs = parseExpr();
      expect(TokKind::Semicolon, "expected ';' after assignment");
      return st;
    }
    if (check(TokKind::LBrace)) {
      bool isLhsConcat = false;
      int depth = 0;
      size_t scan = idx_;
      while (scan < tokens_.size() && tokens_[scan].kind != TokKind::Eof) {
        TokKind k = tokens_[scan].kind;
        if (k == TokKind::LBrace) {
          ++depth;
        } else if (k == TokKind::RBrace) {
          --depth;
          if (depth == 0) {
            TokKind nextK = (scan + 1 < tokens_.size()) ? tokens_[scan + 1].kind : TokKind::Eof;
            if (nextK == TokKind::Assign || nextK == TokKind::SyncAssign) {
              isLhsConcat = true;
            }
            break;
          }
        }
        ++scan;
      }
      if (isLhsConcat) {
        // @req NSX-2.2-019
        // @req NSX-3.1-024
        // @req NSX-3.1-026
        // @req NSX-3.1-027
        addReq("NSX-2.2-019");
        addReq("NSX-3.1-024");
        addReq("NSX-3.1-026");
        addReq("NSX-3.1-027");
        errorAtCurrent("E2003", "concatenation is not permitted on the left-hand side of a transfer");
        synchronizeStmt();
        return nullptr;
      }
      // @req EBNF-012
      // @req NSX-3.4-004
      addReq("EBNF-012");
      addReq("NSX-3.4-004");
      Token lbrace = advance();
      auto blk = std::make_unique<StmtAST>();
      blk->kind = StmtAST::Kind::Block;
      blk->loc = lbrace.loc;
      while (!atEnd() && !check(TokKind::RBrace)) {
        auto s = parseStmt();
        if (s)
          blk->stmts.push_back(std::move(s));
      }
      expect(TokKind::RBrace, "expected '}'");
      return blk;
    }
    if (match(TokKind::KwIf)) {
      // @req EBNF-015
      // @req NSX-A.2-025
      addReq("EBNF-015");
      addReq("NSX-A.2-025");
      auto ifSt = std::make_unique<StmtAST>();
      ifSt->kind = StmtAST::Kind::If;
      ifSt->loc = tokens_[idx_ - 1].loc;
      expect(TokKind::LParen, "expected '(' after 'if'");
      ifSt->cond = parseExpr();
      expect(TokKind::RParen, "expected ')' after condition");
      ifSt->thenBranch = parseStmt();
      if (match(TokKind::KwElse)) {
        // @req NSX-3.4-008
        addReq("NSX-3.4-008");
        ifSt->elseBranch = parseStmt();
      }
      return ifSt;
    }
    if (check(TokKind::PlusPlus) || check(TokKind::MinusMinus)) {
      // @req EBNF-059
      // @req NSX-3.1-030
      // @req NSX-3.1-031
      addReq("EBNF-059");
      addReq("NSX-3.1-030");
      addReq("NSX-3.1-031");
      addReqOnce(seenSimpleStmt_, "NSX-3.4-002");
      Token opTok = advance();
      std::string regName = parseIdent("expected register name after increment/decrement");
      expectStmtSemicolon("expected ';' after increment/decrement statement");
      auto expr = std::make_unique<ExprAST>();
      expr->kind = ExprAST::Kind::IncDec;
      expr->loc = opTok.loc;
      expr->name = regName;
      expr->incDecOp = (opTok.kind == TokKind::PlusPlus) ? IncDecKind::PreInc : IncDecKind::PreDec;
      auto st = std::make_unique<StmtAST>();
      st->kind = StmtAST::Kind::IncDec;
      st->loc = opTok.loc;
      st->incDecExpr = std::move(expr);
      return st;
    }

    if (!(check(TokKind::Ident) || check(TokKind::ReservedUnsupported) ||
          isKeywordToken(peek().kind))) {
      errorAtCurrent("E2001", "expected statement or assignment target");
      synchronizeStmt();
      return nullptr;
    }

    SourceLoc stmtLoc = peek().loc;
    auto lhs = parseAtom();
    if (lhs->kind == ExprAST::Kind::Ident && lhs->name == "<invalid>") {
      synchronizeStmt();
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
    if (lhs->kind == ExprAST::Kind::Call) {
      // @req EBNF-067
      // @req EBNF-095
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

    auto st = std::make_unique<StmtAST>();
    st->kind = StmtAST::Kind::Assign;
    st->loc = stmtLoc;
    st->lhsLoc = lhs->loc;
    if (lhs->kind == ExprAST::Kind::Ident) {
      st->lhsName = lhs->name;
    } else if (lhs->kind == ExprAST::Kind::BitSelect &&
               lhs->children[0]->kind == ExprAST::Kind::Ident) {
      st->lhsName = lhs->children[0]->name;
      st->lhsLoc = lhs->children[0]->loc;
      st->lhsHasSingleIndex = true;
    } else if ((lhs->kind == ExprAST::Kind::BitSelect ||
                lhs->kind == ExprAST::Kind::Slice)) {
      const ExprAST *root = lhs.get();
      while (root && (root->kind == ExprAST::Kind::BitSelect ||
                      root->kind == ExprAST::Kind::Slice))
        root = root->children.empty() ? nullptr : root->children[0].get();
      if (root && root->kind == ExprAST::Kind::Ident) {
        st->lhsName = root->name;
        st->lhsLoc = root->loc;
        st->lhsHasBitSelect = true;
      }
    }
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
      synchronizeStmt();
      return nullptr;
    }
    st->rhs = parseExpr();
    expectStmtSemicolon("expected ';' after assignment");
    return st;
  }

  // @req EBNF-039
  // @req NSX-A.2-026
  // @req NSX-A.2-027
  std::unique_ptr<ExprAST> parseExpr() {
    addReq("EBNF-039");
    addReq("NSX-A.2-026");
    addReq("NSX-A.2-027");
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
        return condExpr;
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
  std::unique_ptr<ExprAST> makeBinary(BinaryOpKind op, SourceLoc loc,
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
  std::unique_ptr<ExprAST> parseLand() {
    addReq("EBNF-040");
    auto lhs = parseBor();
    while (check(TokKind::AndAnd)) {
      Token op = advance();
      lhs = makeBinary(BinaryOpKind::LogAnd, op.loc, std::move(lhs), parseBor());
    }
    return lhs;
  }

  // @req EBNF-041
  std::unique_ptr<ExprAST> parseBor() {
    addReq("EBNF-041");
    auto lhs = parseBx();
    while (check(TokKind::Pipe)) {
      Token op = advance();
      lhs = makeBinary(BinaryOpKind::BitOr, op.loc, std::move(lhs), parseBx());
    }
    return lhs;
  }

  // @req EBNF-042
  std::unique_ptr<ExprAST> parseBx() {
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
  std::unique_ptr<ExprAST> parseEqual() {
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
  std::unique_ptr<ExprAST> parseRel() {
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
  std::unique_ptr<ExprAST> parseShift() {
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
  std::unique_ptr<ExprAST> parseSum() {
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
  std::unique_ptr<ExprAST> parseProd() {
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
  std::unique_ptr<ExprAST> parseUnary() {
    addReq("EBNF-048");
    if (check(TokKind::PlusPlus) || check(TokKind::MinusMinus)) {
      // @req EBNF-059
      addReq("EBNF-059");
      addReq("NSX-2.5-001");
      addReq("NSX-2.5-002");
      addReq("NSX-2.5-005");
      Token op = advance();
      std::string name = parseIdent("expected register name after '++'/'--'");
      auto node = std::make_unique<ExprAST>();
      node->kind = ExprAST::Kind::IncDec;
      node->loc = op.loc;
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

  std::vector<CallArgAST> parseCallArgs() {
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

  // @req EBNF-049
  std::unique_ptr<ExprAST> parseAtom() {
    addReq("EBNF-049");
    std::unique_ptr<ExprAST> base;

    if (check(TokKind::Ident) || check(TokKind::ReservedUnsupported) ||
        (isKeywordToken(peek().kind) && peek().kind != TokKind::KwIf &&
         peek().kind != TokKind::KwElse)) {
      Token idTok = peek();
      std::string name = parseIdent("expected identifier");
      base = std::make_unique<ExprAST>();
      base->loc = idTok.loc;
      base->name = name;
      base->kind = ExprAST::Kind::Ident;
    } else if (check(TokKind::BuiltinIdent)) {
      Token bt = advance();
      if (bt.text == "_int" || bt.text == "_real" || bt.text == "_sqrt" ||
          bt.text == "_pow" || bt.text == "_log10" || bt.text == "_time" ||
          bt.text == "_random") {
        if (bt.text == "_int" || bt.text == "_real" || bt.text == "_sqrt" ||
            bt.text == "_pow" || bt.text == "_log10") {
          // @req EBNF-074
          addReq("EBNF-074");
        }
        base = std::make_unique<ExprAST>();
        base->kind = ExprAST::Kind::Ident;
        base->loc = bt.loc;
        base->name = bt.text;
        if (bt.text == "_random" && check(TokKind::LParen)) {
          errorAtCurrent("E2001", "'_random' does not take arguments");
        } else if ((bt.text == "_int" || bt.text == "_real" || bt.text == "_sqrt" ||
                    bt.text == "_pow" || bt.text == "_log10") &&
                   !check(TokKind::LParen)) {
          errorAtCurrent("E2001", "expected '(' after constant function '" + bt.text + "'");
        }
      } else {
        errorAt(bt, "E2001", "'" + bt.text + "' cannot be used in an expression");
        base = std::make_unique<ExprAST>();
        base->kind = ExprAST::Kind::UIntLit;
        base->loc = bt.loc;
        base->uintText = "0";
      }
    } else if (check(TokKind::RealLit)) {
      Token t = advance();
      base = std::make_unique<ExprAST>();
      base->kind = ExprAST::Kind::RealLit;
      base->loc = t.loc;
      base->uintText = t.text;
      base->realVal = std::strtod(t.text.c_str(), nullptr);
    } else if (check(TokKind::NamedBitsLit)) {
      Token t = advance();
      base = std::make_unique<ExprAST>();
      base->kind = ExprAST::Kind::NamedBitsLit;
      base->loc = t.loc;
      base->name = t.namedWidthIdent;
      base->namedRadix = t.namedRadix;
      base->uintText = t.namedDigits;
    } else if (check(TokKind::UInt)) {
      Token t = advance();
      base = std::make_unique<ExprAST>();
      base->kind = ExprAST::Kind::UIntLit;
      base->loc = t.loc;
      base->uintText = t.text;
    } else if (check(TokKind::StringLit)) {
      Token t = advance();
      base = std::make_unique<ExprAST>();
      base->kind = ExprAST::Kind::StringLit;
      base->loc = t.loc;
      base->name = t.text;
    } else if (check(TokKind::BitsLit)) {
      Token t = advance();
      base = std::make_unique<ExprAST>();
      base->kind = ExprAST::Kind::BitsLit;
      base->loc = t.loc;
      base->bitWidth = t.bitWidth;
      base->hexVal = t.hexVal;
      base->zMaskHex = t.zMaskHex;
      base->hasZ = t.hasZ;
    } else if (match(TokKind::LParen)) {
      base = parseExpr();
      base->parenthesized = true;
      expect(TokKind::RParen, "expected ')'");
    } else if (check(TokKind::WidthCastUnsigned) ||
               check(TokKind::WidthCastSigned)) {
      // @req EBNF-060
      addReq("EBNF-060");
      Token ct = advance();
      base = std::make_unique<ExprAST>();
      base->kind = ExprAST::Kind::WidthCast;
      base->loc = ct.loc;
      base->castWidth = static_cast<unsigned>(ct.castWidth);
      base->isSignedCast = (ct.kind == TokKind::WidthCastSigned);
      base->children.push_back(parseExpr());
      expect(TokKind::RParen, "expected ')' after width conversion");
    } else if (match(TokKind::LBrace)) {
      // @req EBNF-049
      // @req EBNF-082
      // @req NSX-3.4-006
      addReq("EBNF-049");
      addReq("EBNF-082");
      addReq("NSX-3.4-006");
      SourceLoc loc = tokens_[idx_ - 1].loc;
      base = std::make_unique<ExprAST>();
      base->kind = ExprAST::Kind::Concat;
      base->loc = loc;
      base->children.push_back(parseExpr());
      while (match(TokKind::Comma))
        base->children.push_back(parseExpr());
      expect(TokKind::RBrace, "expected '}' at end of concatenation");
    } else {
      errorAtCurrent("E2001", "expected expression");
      if (!atEnd())
        advance();
      auto fallback = std::make_unique<ExprAST>();
      fallback->kind = ExprAST::Kind::UIntLit;
      fallback->loc = peek().loc;
      fallback->uintText = "0";
      return fallback;
    }

    // Width cast / replication prefixes from primary integer expression: (e)'(v), (e)#(v), N{v}, (e){v}
    if (base->kind == ExprAST::Kind::UIntLit ||
        base->kind == ExprAST::Kind::Ident || base->parenthesized) {
      if ((check(TokKind::Apostrophe) || check(TokKind::Hash)) &&
          peek(1).kind == TokKind::LParen) {
        addReq("EBNF-060");
        Token opTok = advance();
        advance(); // '('
        auto valExpr = parseExpr();
        expect(TokKind::RParen, "expected ')' after width conversion");
        auto wc = std::make_unique<ExprAST>();
        wc->kind = ExprAST::Kind::WidthCast;
        wc->loc = opTok.loc;
        wc->isSignedCast = (opTok.kind == TokKind::Hash);
        wc->children.push_back(std::move(base));
        wc->children.push_back(std::move(valExpr));
        base = std::move(wc);
      } else if (match(TokKind::LBrace)) {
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
        base = std::move(rep);
      }
    }

    // Postfix chain: .member, (args), [idx], [msb:lsb], ++/--
    while (true) {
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
      } else if (match(TokKind::LParen)) {
        // @req EBNF-062
        // @req NSX-4.1-005
        // @req NSX-4.1-013
        addReq("EBNF-062");
        addReq("NSX-4.1-005");
        addReq("NSX-4.1-013");
        auto callNode = std::make_unique<ExprAST>();
        callNode->kind = ExprAST::Kind::Call;
        callNode->loc = base->loc;
        if (base->kind == ExprAST::Kind::Ident)
          callNode->name = base->name;
        callNode->callee = std::move(base);
        callNode->callArgs = parseCallArgs();
        expect(TokKind::RParen, "expected ')' after call arguments");
        base = std::move(callNode);
      } else if (match(TokKind::LBracket)) {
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
      } else if (base->kind == ExprAST::Kind::Ident &&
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
        base->kind = ExprAST::Kind::IncDec;
        base->incDecOp = (op.kind == TokKind::PlusPlus) ? IncDecKind::PostInc
                                                        : IncDecKind::PostDec;
        base->loc = op.loc;
      } else {
        break;
      }
    }

    return base;
  }
};

} // namespace

SourceUnitAST parseSourceUnit(const std::vector<Token> &tokens,
                              DiagnosticEngine &diag,
                              std::vector<std::string> &reqIds) {
  Parser p(tokens, diag, reqIds);
  return p.parseUnit();
}

} // namespace nsx::fe
