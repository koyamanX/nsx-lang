-- SPDX-License-Identifier: Apache-2.0
import NSX.SVIR

/-!
# firtool 生成 SystemVerilog パーサ

`firtool` が出力する ANSI ポート付き `module`、`wire`/`var logic`/`reg`/`logic`、
`assign`、`always @(posedge ...)` / `always_ff @(posedge ...)`、`ifdef` ブロックを解析し `SVModule` を返す。
-/

namespace NSX.SVParser

open NSX.SV

private inductive SVTok where
  | eof
  | ident (s : String)
  | num (width? : Option Nat) (hexVal : String) (zMaskHex : String := "0") (xMaskHex : String := "0")
  | strLit (s : String)
  | sym (s : String)
  deriving DecidableEq, Repr

private def isIdentStart (c : Char) : Bool :=
  c.isAlpha || c == '_' || c == '$'

private def isIdentCont (c : Char) : Bool :=
  c.isAlphanum || c == '_' || c == '$'

private def parseBasedMasks (width? : Option Nat) (radix : Char) (digits : String) : (String × String × String) :=
  let clean := digits.foldl (fun acc c => if c == '_' then acc else acc.push c) ""
  let bpd := match radix with
    | 'b' | 'B' => 1
    | 'o' | 'O' => 3
    | 'h' | 'H' => 4
    | _ => 1
  if radix == 'd' || radix == 'D' then
    let hasZ := clean.any fun c => c == 'z' || c == 'Z'
    let hasX := clean.any fun c => c == 'x' || c == 'X' || c == '?'
    let w := width?.getD 32
    let allOnes := if w == 0 then 0 else (1 <<< w) - 1
    if hasX then ("0", "0", Nat.toDigits 16 allOnes |>.asString)
    else if hasZ then ("0", Nat.toDigits 16 allOnes |>.asString, "0")
    else
      let natVal := clean.foldl (fun acc c => acc * 10 + (c.toNat - '0'.toNat)) 0
      (Nat.toDigits 16 natVal |>.asString, "0", "0")
  else
    let step := fun (st : Nat × Nat × Nat) (ch : Char) =>
      let (v, z, x) := st
      let full := (1 <<< bpd) - 1
      if ch == 'z' || ch == 'Z' then
        (v <<< bpd, (z <<< bpd) ||| full, x <<< bpd)
      else if ch == 'x' || ch == 'X' || ch == '?' then
        (v <<< bpd, z <<< bpd, (x <<< bpd) ||| full)
      else
        let d :=
          if radix == 'b' || radix == 'B' then (if ch == '1' then 1 else 0)
          else if radix == 'o' || radix == 'O' then (ch.toNat - '0'.toNat)
          else Vec4.parseHexChar ch
        ((v <<< bpd) ||| d, z <<< bpd, x <<< bpd)
    let (v0, z0, x0) := clean.foldl step (0, 0, 0)
    let parsedW := clean.length * bpd
    let targetW := width?.getD parsedW
    let topZ := match clean.toList.head? with | some c => (c == 'z' || c == 'Z') | none => false
    let topX := match clean.toList.head? with | some c => (c == 'x' || c == 'X' || c == '?') | none => false
    let (zf, xf) :=
      if targetW > parsedW then
        let fill := (((1 <<< (targetW - parsedW)) - 1) <<< parsedW)
        ((if topZ then z0 ||| fill else z0), (if topX then x0 ||| fill else x0))
      else
        (z0, x0)
    let maskW := if targetW == 0 then 0 else (1 <<< targetW) - 1
    (Nat.toDigits 16 (v0 &&& maskW) |>.asString,
     Nat.toDigits 16 (zf &&& maskW) |>.asString,
     Nat.toDigits 16 (xf &&& maskW) |>.asString)

private partial def tokenizeSV (src : String) : Except String (Array SVTok) := do
  let chars := src.toList.toArray
  let n := chars.size
  let mut i := 0
  let mut toks : Array SVTok := #[]
  let mut skipDepth : Nat := 0

  while i < n do
    let c := chars[i]!
    if c.isWhitespace then
      i := i + 1
    else if c == '/' && i + 1 < n && chars[i + 1]! == '/' then
      i := i + 2
      while i < n && chars[i]! != '\n' do
        i := i + 1
    else if c == '/' && i + 1 < n && chars[i + 1]! == '*' then
      i := i + 2
      while i + 1 < n && !(chars[i]! == '*' && chars[i + 1]! == '/') do
        i := i + 1
      i := Nat.min n (i + 2)
    else if c == '`' then
      i := i + 1
      let mut dir := ""
      while i < n && isIdentCont chars[i]! do
        dir := dir.push chars[i]!
        i := i + 1
      while i < n && chars[i]! != '\n' do
        i := i + 1
      if dir == "ifdef" || dir == "ifndef" then
        skipDepth := skipDepth + 1
      else if dir == "endif" then
        if skipDepth > 0 then skipDepth := skipDepth - 1
      else if dir == "timescale" then
        pure ()
    else if skipDepth > 0 then
      i := i + 1
    else if c == '"' then
      i := i + 1
      let mut s := ""
      while i < n && chars[i]! != '"' do
        let ch := chars[i]!
        if ch == '\\' && i + 1 < n then
          let esc := chars[i + 1]!
          let mapped :=
            if esc == 'n' then '\n'
            else if esc == 't' then '\t'
            else if esc == 'r' then '\r'
            else esc
          s := s.push mapped
          i := i + 2
        else
          s := s.push ch
          i := i + 1
      if i < n && chars[i]! == '"' then
        i := i + 1
      toks := toks.push (.strLit s)
    else if isIdentStart c then
      let mut id := ""
      while i < n && isIdentCont chars[i]! do
        id := id.push chars[i]!
        i := i + 1
      toks := toks.push (.ident id)
    else if c.isDigit then
      let mut dec := ""
      while i < n && (chars[i]!.isDigit || chars[i]! == '_') do
        if chars[i]! != '_' then dec := dec.push chars[i]!
        i := i + 1
      if i < n && chars[i]! == '\'' then
        i := i + 1
        let width := dec.toNat?
        let radix := if i < n then chars[i]! else 'd'
        i := i + 1
        let mut d := ""
        while i < n && (chars[i]!.isAlphanum || chars[i]! == '_' || chars[i]! == '?') do
          d := d.push chars[i]!
          i := i + 1
        let (hv, zv, xv) := parseBasedMasks width radix d
        toks := toks.push (.num width hv zv xv)
      else
        let nv := dec.toNat?.getD 0
        toks := toks.push (.num none (Nat.toDigits 16 nv |>.asString) "0" "0")
    else if c == '\'' && i + 1 < n &&
            (chars[i + 1]! == '0' || chars[i + 1]! == '1' ||
             chars[i + 1]! == 'z' || chars[i + 1]! == 'Z' ||
             chars[i + 1]! == 'x' || chars[i + 1]! == 'X') then
      i := i + 1
      let b := chars[i]!
      i := i + 1
      if b == '1' then toks := toks.push (.num (some 1) "1" "0" "0")
      else if b == '0' then toks := toks.push (.num (some 1) "0" "0" "0")
      else if b == 'z' || b == 'Z' then toks := toks.push (.num (some 1) "0" "1" "0")
      else toks := toks.push (.num (some 1) "0" "0" "1")
    else
      -- Multi-char operators (3-char then 2-char then 1-char)
      let c1 := if i + 1 < n then chars[i + 1]! else ' '
      let c2 := if i + 2 < n then chars[i + 2]! else ' '
      let tri := String.mk [c, c1, c2]
      let duo := String.mk [c, c1]
      if tri == "===" || tri == "!==" || tri == "<<<" || tri == ">>>" then
        toks := toks.push (.sym tri)
        i := i + 3
      else if duo == "==" || duo == "!=" || duo == "<=" || duo == ">=" ||
              duo == "<<" || duo == ">>" || duo == "&&" || duo == "||" ||
              duo == "~&" || duo == "~|" || duo == "~^" || duo == "^~" then
        toks := toks.push (.sym duo)
        i := i + 2
      else
        toks := toks.push (.sym (String.mk [c]))
        i := i + 1

  toks := toks.push .eof
  return toks

private structure PState where
  toks : Array SVTok
  pos : Nat := 0

private def PState.peek (st : PState) : SVTok :=
  st.toks.getD st.pos .eof

private def PState.advance (st : PState) : SVTok × PState :=
  (st.peek, { st with pos := st.pos + 1 })

private def expectSym (st : PState) (s : String) : Except String PState := do
  let (t, st') := st.advance
  match t with
  | .sym s' => if s' == s then return st' else throw s!"expected '{s}', got '{s'}'"
  | _ => throw s!"expected '{s}', got {repr t}"

private def expectIdent (st : PState) : Except String (String × PState) := do
  let (t, st') := st.advance
  match t with
  | .ident s => return (s, st')
  | _ => throw s!"expected identifier, got {repr t}"

private def parseRange? (st : PState) : Except String (Nat × PState) := do
  match st.peek with
  | .sym "[" =>
    let st1 := st.advance.2
    let (hiTok, st2) := st1.advance
    let hi ← match hiTok with | .num _ hv _ _ => pure (Vec4.parseHexNat hv) | _ => throw "expected range hi"
    let st3 ← expectSym st2 ":"
    let (loTok, st4) := st3.advance
    let lo ← match loTok with | .num _ hv _ _ => pure (Vec4.parseHexNat hv) | _ => throw "expected range lo"
    let st5 ← expectSym st4 "]"
    let w := if hi ≥ lo then hi - lo + 1 else lo - hi + 1
    return (w, st5)
  | _ => return (1, st)

mutual

private partial def parseExpr (st : PState) : Except String (SVExpr × PState) := do
  let (c, st1) ← parseLogOr st
  match st1.peek with
  | .sym "?" =>
    let st2 := st1.advance.2
    let (tE, st3) ← parseExpr st2
    let st4 ← expectSym st3 ":"
    let (fE, st5) ← parseExpr st4
    return (.ternary c tE fE, st5)
  | _ => return (c, st1)

private partial def parseLogOr (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseLogAnd st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "||" do
    s := s.advance.2
    let (rhs, s') ← parseLogAnd s
    lhs := .bin "||" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseLogAnd (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseBitOr st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "&&" do
    s := s.advance.2
    let (rhs, s') ← parseBitOr s
    lhs := .bin "&&" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseBitOr (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseBitXor st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "|" do
    s := s.advance.2
    let (rhs, s') ← parseBitXor s
    lhs := .bin "|" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseBitXor (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseBitAnd st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "^" || s.peek == .sym "~^" || s.peek == .sym "^~" do
    let op := match s.peek with | .sym o => o | _ => "^"
    s := s.advance.2
    let (rhs, s') ← parseBitAnd s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseBitAnd (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseEq st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "&" do
    s := s.advance.2
    let (rhs, s') ← parseEq s
    lhs := .bin "&" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseEq (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseRel st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "==" || s.peek == .sym "!=" || s.peek == .sym "===" || s.peek == .sym "!==" do
    let op := match s.peek with | .sym o => o | _ => "=="
    s := s.advance.2
    let (rhs, s') ← parseRel s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseRel (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseShift st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "<" || s.peek == .sym "<=" || s.peek == .sym ">" || s.peek == .sym ">=" do
    let op := match s.peek with | .sym o => o | _ => "<"
    s := s.advance.2
    let (rhs, s') ← parseShift s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseShift (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseAdd st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "<<" || s.peek == .sym ">>" || s.peek == .sym "<<<" || s.peek == .sym ">>>" do
    let op := match s.peek with | .sym o => o | _ => "<<"
    s := s.advance.2
    let (rhs, s') ← parseAdd s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseAdd (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseMul st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "+" || s.peek == .sym "-" do
    let op := match s.peek with | .sym o => o | _ => "+"
    s := s.advance.2
    let (rhs, s') ← parseMul s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseMul (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseUnary st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "*" do
    s := s.advance.2
    let (rhs, s') ← parseUnary s
    lhs := .bin "*" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseUnary (st : PState) : Except String (SVExpr × PState) := do
  match st.peek with
  | .sym op =>
    if op == "!" || op == "~" || op == "&" || op == "|" || op == "^" ||
       op == "~&" || op == "~|" || op == "~^" || op == "^~" || op == "+" || op == "-" then
      let (inner, st') ← parseUnary st.advance.2
      return (.unary op inner, st')
    else
      parsePostfix st
  | _ => parsePostfix st

private partial def parsePostfix (st : PState) : Except String (SVExpr × PState) := do
  let (expr0, s0) ← parsePrimary st
  let mut expr := expr0
  let mut s := s0
  while s.peek == .sym "[" do
    let sOpen := s.advance.2
    let (t1, sAfter1) := sOpen.advance
    match t1, sAfter1.peek with
    | .num _ hv _ _, .sym ":" =>
      let idx1 := Vec4.parseHexNat hv
      let s2 := sAfter1.advance.2
      let (idx2Tok, s3) := s2.advance
      let idx2 ← match idx2Tok with | .num _ hv2 _ _ => pure (Vec4.parseHexNat hv2) | _ => throw "expected slice bound"
      let s4 ← expectSym s3 "]"
      expr := .slice expr idx1 idx2
      s := s4
    | .num _ hv _ _, .sym "]" =>
      let idx1 := Vec4.parseHexNat hv
      expr := .bitSel expr idx1
      s := sAfter1.advance.2
    | _, _ =>
      let (idxExpr, s1) ← parseExpr sOpen
      let s2 ← expectSym s1 "]"
      expr := .dynBitSel expr idxExpr
      s := s2
  return (expr, s)

private partial def parsePrimary (st : PState) : Except String (SVExpr × PState) := do
  match st.peek with
  | .ident nm =>
    if (nm == "$signed" || nm == "$unsigned") then
      let s1 ← expectSym st.advance.2 "("
      let (e, s2) ← parseExpr s1
      let s3 ← expectSym s2 ")"
      return (e, s3)
    return (.ident nm, st.advance.2)
  | .num w? hv zv xv => return (.lit w? hv zv xv, st.advance.2)
  | .sym "(" =>
    let (e, s1) ← parseExpr st.advance.2
    let s2 ← expectSym s1 ")"
    return (e, s2)
  | .sym "{" =>
    let s1 := st.advance.2
    -- Distinguish `{N{expr}}` replication vs `{e1, e2, ...}` concatenation
    match s1.peek with
    | .num _ cntHex _ _ =>
      let sLook := s1.advance.2
      if sLook.peek == .sym "{" then
        let cnt := Vec4.parseHexNat cntHex
        let (inner, s2) ← parseExpr sLook.advance.2
        let s3 ← expectSym s2 "}"
        let s4 ← expectSym s3 "}"
        return (.rep cnt inner, s4)
      else
        parseConcatRest s1
    | _ => parseConcatRest s1
  | other => throw s!"unexpected token in SV expression: {repr other}"

private partial def parseConcatRest (st : PState) : Except String (SVExpr × PState) := do
  let (first, s0) ← parseExpr st
  let mut elems := [first]
  let mut s := s0
  while s.peek == .sym "," do
    s := s.advance.2
    let (e, s') ← parseExpr s
    elems := elems ++ [e]
    s := s'
  s ← expectSym s "}"
  return (.concat elems, s)

end

private partial def parseStmt (st : PState) : Except String (SVStmt × PState) := do
  match st.peek with
  | .ident "begin" =>
    let mut s := st.advance.2
    let mut items := []
    while s.peek != .ident "end" && s.peek != .eof do
      let (stmt, s') ← parseStmt s
      items := items ++ [stmt]
      s := s'
    match s.peek with
    | .ident "end" => return (.block items, s.advance.2)
    | _ => throw "expected 'end' to close SV 'begin' block"
  | .ident "if" =>
    let s1 ← expectSym st.advance.2 "("
    let (cond, s2) ← parseExpr s1
    let s3 ← expectSym s2 ")"
    let (tStmt, s4) ← parseStmt s3
    if s4.peek == .ident "else" then
      let (fStmt, s5) ← parseStmt s4.advance.2
      return (.ifElse cond tStmt (some fStmt), s5)
    else
      return (.ifElse cond tStmt none, s4)
  | .ident target =>
    let s1 := st.advance.2
    if target.startsWith "$" then
      if s1.peek == .sym "(" then
        let mut cur := s1.advance.2
        let mut depth : Nat := 1
        while depth > 0 && cur.peek != .eof do
          let (tok, nxt) := cur.advance
          if tok == .sym "(" then
            depth := depth + 1
          else if tok == .sym ")" then
            depth := depth - 1
          cur := nxt
        let sEnd ← expectSym cur ";"
        return (.noop, sEnd)
      else
        let sEnd ← expectSym s1 ";"
        return (.noop, sEnd)
    else if s1.peek == .sym "[" then
      let (addrE, s2) ← parseExpr s1.advance.2
      let s3 ← expectSym s2 "]"
      if s3.peek == .sym "<=" then
        let (rhs, s4) ← parseExpr s3.advance.2
        let s5 ← expectSym s4 ";"
        return (.memNonblock target addrE rhs, s5)
      else if s3.peek == .sym "=" then
        let (rhs, s4) ← parseExpr s3.advance.2
        let s5 ← expectSym s4 ";"
        return (.memBlock target addrE rhs, s5)
      else
        throw s!"expected '<=' or '=' after indexed target '{target}'"
    else if s1.peek == .sym "<=" then
      let (rhs, s2) ← parseExpr s1.advance.2
      let s3 ← expectSym s2 ";"
      return (.nonblock target rhs, s3)
    else if s1.peek == .sym "=" then
      let (rhs, s2) ← parseExpr s1.advance.2
      let s3 ← expectSym s2 ";"
      return (.regBlock target rhs, s3)
    else
      throw s!"expected '<=' or '=' in SV statement for '{target}'"
  | other => throw s!"unexpected token in SV statement: {repr other}"

private partial def parseSensList (st : PState) : Except String (List SVSens × PState) := do
  let mut s ← expectSym st "@"
  s ← expectSym s "("
  if s.peek == .sym "*" then
    let sEnd ← expectSym s.advance.2 ")"
    return ([], sEnd)
  let mut sens := []
  let mut cont := true
  while cont do
    if s.peek == .ident "posedge" || s.peek == .ident "negedge" then
      let (edgeNm, s1) ← expectIdent s
      let edge := if edgeNm == "negedge" then SVEdge.negedge else SVEdge.posedge
      let (sigExpr, s2) ← parseExpr s1
      sens := sens ++ [{ edge := edge, sig := sigExpr }]
      s := s2
    else
      let (_, s2) ← parseExpr s
      s := s2
    if s.peek == .ident "or" || s.peek == .sym "," then
      s := s.advance.2
    else
      cont := false
  s ← expectSym s ")"
  return (sens, s)

partial def parseSVModules (src : String) : Except String (List SVModule) := do
  let toks ← tokenizeSV src
  let mut st : PState := { toks := toks, pos := 0 }
  let mut mods := []

  while st.peek != .eof do
    let (kw, st1) ← expectIdent st
    if kw != "module" then
      throw s!"expected 'module', got '{kw}'"
    let (modName, st2) ← expectIdent st1
    let mut s := st2
    let mut ports := []
    if s.peek == .sym "(" then
      s := s.advance.2
      let mut curDir := "input"
      let mut curW := 1
      while s.peek != .sym ")" && s.peek != .eof do
        match s.peek with
        | .ident nm =>
          if nm == "input" || nm == "output" || nm == "inout" then
            curDir := nm
            s := s.advance.2
            -- optional logic/wire
            if s.peek == .ident "logic" || s.peek == .ident "wire" then
              s := s.advance.2
            let (w, s') ← parseRange? s
            curW := w
            let (pname, s'') ← expectIdent s'
            ports := ports ++ [{ name := pname, dir := curDir, width := curW }]
            s := s''
          else
            s := s.advance.2
            ports := ports ++ [{ name := nm, dir := curDir, width := curW }]
        | .sym "," => s := s.advance.2
        | other => throw s!"unexpected token in SV port list: {repr other}"
      s ← expectSym s ")"
    s ← expectSym s ";"

    let mut wires := []
    let mut regs := []
    let mut mems := []
    let mut assigns := []
    let mut alwaysBlocks := []
    let mut initialBlocks := []

    while s.peek != .ident "endmodule" && s.peek != .eof do
      match s.peek with
      | .ident "wire" =>
        s := s.advance.2
        let (w, s1) ← parseRange? s
        s := s1
        let mut more := true
        while more do
          let (wname, s2) ← expectIdent s
          if s2.peek == .sym "=" then
            let (initE, s3) ← parseExpr s2.advance.2
            wires := wires ++ [{ name := wname, width := w, initExpr? := some initE }]
            s := s3
          else
            wires := wires ++ [{ name := wname, width := w, initExpr? := none }]
            s := s2
          if s.peek == .sym "," then s := s.advance.2
          else more := false
        s ← expectSym s ";"
      | .ident "var" | .ident "reg" | .ident "logic" =>
        if s.peek == .ident "var" then s := s.advance.2
        if s.peek == .ident "logic" || s.peek == .ident "reg" then s := s.advance.2
        let (w, s1) ← parseRange? s
        s := s1
        let mut more := true
        while more do
          let (rname, s2) ← expectIdent s
          if s2.peek == .sym "[" then
            let (depth, s3) ← parseRange? s2
            mems := mems ++ [{ name := rname, depth := depth, width := w }]
            s := s3
          else
            regs := regs ++ [{ name := rname, width := w }]
            s := s2
          if s.peek == .sym "," then s := s.advance.2
          else more := false
        s ← expectSym s ";"
      | .ident "assign" =>
        let (target, s1) ← expectIdent s.advance.2
        let s2 ← expectSym s1 "="
        let (expr, s3) ← parseExpr s2
        let s4 ← expectSym s3 ";"
        assigns := assigns ++ [{ target := target, expr := expr }]
        s := s4
      | .ident "always" | .ident "always_ff" =>
        let (sens, s1) ← parseSensList s.advance.2
        let (body, s2) ← parseStmt s1
        alwaysBlocks := alwaysBlocks ++ [{ sens := sens, body := body }]
        s := s2
      | .ident "always_comb" =>
        let (body, s1) ← parseStmt s.advance.2
        alwaysBlocks := alwaysBlocks ++ [{ sens := [], body := body }]
        s := s1
      | .ident "initial" =>
        let (ist, s1) ← parseStmt s.advance.2
        initialBlocks := initialBlocks ++ [ist]
        s := s1
      | .sym ";" => s := s.advance.2
      | .ident _ =>
        -- 外部モジュール等のインスタンス化: ModName [#(...)] instName (...); を読み飛ばす
        let mut cur := s.advance.2
        let mut foundSemi := false
        for _ in List.range 50000 do
          if !foundSemi then
            let (t, nxt) := cur.advance
            cur := nxt
            if let .sym ";" := t then
              foundSemi := true
        if !foundSemi then
          throw "unterminated module instantiation in SV module body"
        s := cur
      | other => throw s!"unexpected token in SV module body: {repr other}"

    let (endKw, sEnd) ← expectIdent s
    if endKw != "endmodule" then
      throw s!"expected 'endmodule', got '{endKw}'"
    st := sEnd
    mods := mods ++ [{
      name := modName
      ports := ports
      wires := wires
      regs := regs
      mems := mems
      assigns := assigns
      alwaysBlocks := alwaysBlocks
      initialBlocks := initialBlocks
    }]

  return mods

end NSX.SVParser
