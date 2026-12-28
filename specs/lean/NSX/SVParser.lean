-- SPDX-License-Identifier: Apache-2.0
import NSX.SVIR

/-!
# SystemVerilog パーサ（`firtool` `-O2` および `-O0` 1:1 Debug SV 対応）

ANSI ポート付き `module`、`typedef struct packed`、`typedef enum`、
`wire`/`var logic`/`reg`/`logic`/`int`、`assign`、`always` / `always_ff` / `always_comb`、
`initial`、`case`、`for`、エスケープ識別子、階層子モジュールインスタンス展開を解析し `SVModule` を返す。
-/

namespace NSX.SVParser

open NSX.SV

private inductive SVTok where
  | eof
  | ident (s : String)
  | num (width? : Option Nat) (hexVal : String) (zMaskHex : String := "0") (xMaskHex : String := "0")
  | fillLit (ch : Char)
  | castWidth (w : Nat)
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

private def isBasedRadixChar (c : Char) : Bool :=
  c == 'b' || c == 'B' || c == 'o' || c == 'O' ||
  c == 'd' || c == 'D' || c == 'h' || c == 'H'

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
    else if c == '\\' then
      i := i + 1
      let mut id := ""
      while i < n && !chars[i]!.isWhitespace do
        id := id.push chars[i]!
        i := i + 1
      if i < n && chars[i]!.isWhitespace then
        i := i + 1
      toks := toks.push (.ident id)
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
      if i + 1 < n && chars[i]! == '\'' && chars[i + 1]! == '(' then
        i := i + 1
        toks := toks.push (.castWidth (dec.toNat?.getD 1))
      else if i < n && chars[i]! == '\'' then
        i := i + 1
        let width := dec.toNat?
        if i < n && (chars[i]! == 's' || chars[i]! == 'S') then
          i := i + 1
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
      toks := toks.push (.fillLit b)
    else if c == '\'' && i + 1 < n &&
            (isBasedRadixChar chars[i + 1]! ||
             ((chars[i + 1]! == 's' || chars[i + 1]! == 'S') &&
              i + 2 < n && isBasedRadixChar chars[i + 2]!)) then
      i := i + 1
      if i < n && (chars[i]! == 's' || chars[i]! == 'S') then
        i := i + 1
      let radix := chars[i]!
      i := i + 1
      let mut d := ""
      while i < n && (chars[i]!.isAlphanum || chars[i]! == '_' || chars[i]! == '?') do
        d := d.push chars[i]!
        i := i + 1
      let (hv, zv, xv) := parseBasedMasks none radix d
      toks := toks.push (.num none hv zv xv)
    else
      let c1 := if i + 1 < n then chars[i + 1]! else ' '
      let c2 := if i + 2 < n then chars[i + 2]! else ' '
      let tri := String.mk [c, c1, c2]
      let duo := String.mk [c, c1]
      if tri == "===" || tri == "!==" || tri == "<<<" || tri == ">>>" then
        toks := toks.push (.sym tri)
        i := i + 3
      else if duo == "==" || duo == "!=" || duo == "<=" || duo == ">=" ||
              duo == "<<" || duo == ">>" || duo == "&&" || duo == "||" ||
              duo == "~&" || duo == "~|" || duo == "~^" || duo == "^~" ||
              duo == "|=" then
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

private def PState.peekAt (st : PState) (off : Nat) : SVTok :=
  st.toks.getD (st.pos + off) .eof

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

private structure StructFieldInfo where
  name : String
  msb : Nat
  lsb : Nat
  structType? : Option String := none
  deriving Repr

private structure StructDefInfo where
  name : String
  width : Nat
  fields : List StructFieldInfo
  deriving Repr

private structure TypeEnv where
  structs : List StructDefInfo := []
  enums : List (String × Nat) := []
  enumVals : List (String × SVExpr) := []
  varStruct : List (String × String) := []
  structArrays : List (String × String × Nat) := []
  memNames : List String := []
  localMems : List SVMemDecl := []
  localVars : List SVRegDecl := []
  signedVars : List String := []

private def TypeEnv.findStruct? (tenv : TypeEnv) (nm : String) : Option StructDefInfo :=
  tenv.structs.find? (·.name == nm)

private def TypeEnv.findEnumWidth? (tenv : TypeEnv) (nm : String) : Option Nat :=
  (tenv.enums.find? (·.1 == nm)).map (·.2)

private def TypeEnv.findTypeWidth? (tenv : TypeEnv) (nm : String) : Option Nat :=
  match tenv.findStruct? nm with
  | some sd => some sd.width
  | none => tenv.findEnumWidth? nm

private def TypeEnv.isMemOrLocalArray (tenv : TypeEnv) (nm : String) : Bool :=
  tenv.memNames.contains nm || tenv.localMems.any (·.name == nm)

private def parseSignedOpt (st : PState) : Bool × PState :=
  if st.peek == .ident "signed" then (true, st.advance.2)
  else if st.peek == .ident "unsigned" then (false, st.advance.2)
  else (false, st)

private def parseConstNatToken (st : PState) : Except String (Nat × PState) := do
  let (tok, st') := st.advance
  match tok with
  | .num _ hv _ _ => return (Vec4.parseHexNat hv, st')
  | _ => throw s!"expected integer constant, got {repr tok}"

private def parseRangeBounds? (st : PState) : Except String (Option (Nat × Nat) × PState) := do
  match st.peek with
  | .sym "[" =>
    let st1 := st.advance.2
    let (hi, st2) ← parseConstNatToken st1
    let st3 ← expectSym st2 ":"
    let (lo, st4) ← parseConstNatToken st3
    let st5 ← expectSym st4 "]"
    return (some (hi, lo), st5)
  | _ => return (none, st)

private def parseRange? (st : PState) : Except String (Nat × PState) := do
  let (b?, st') ← parseRangeBounds? st
  match b? with
  | some (hi, lo) =>
    let w := if hi ≥ lo then hi - lo + 1 else lo - hi + 1
    return (w, st')
  | none => return (1, st')

mutual

private partial def parseExpr (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (c, st1) ← parseLogOr tenv st
  match st1.peek with
  | .sym "?" =>
    let st2 := st1.advance.2
    let (tE, st3) ← parseExpr tenv st2
    let st4 ← expectSym st3 ":"
    let (fE, st5) ← parseExpr tenv st4
    return (.ternary c tE fE, st5)
  | _ => return (c, st1)

private partial def parseLogOr (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseLogAnd tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "||" do
    s := s.advance.2
    let (rhs, s') ← parseLogAnd tenv s
    lhs := .bin "||" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseLogAnd (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseBitOr tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "&&" do
    s := s.advance.2
    let (rhs, s') ← parseBitOr tenv s
    lhs := .bin "&&" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseBitOr (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseBitXor tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "|" do
    s := s.advance.2
    let (rhs, s') ← parseBitXor tenv s
    lhs := .bin "|" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseBitXor (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseBitAnd tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "^" || s.peek == .sym "~^" || s.peek == .sym "^~" do
    let op := match s.peek with | .sym o => o | _ => "^"
    s := s.advance.2
    let (rhs, s') ← parseBitAnd tenv s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseBitAnd (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseEq tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "&" do
    s := s.advance.2
    let (rhs, s') ← parseEq tenv s
    lhs := .bin "&" lhs rhs
    s := s'
  return (lhs, s)

private partial def parseEq (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseRel tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "==" || s.peek == .sym "!=" || s.peek == .sym "===" || s.peek == .sym "!==" do
    let op := match s.peek with | .sym o => o | _ => "=="
    s := s.advance.2
    let (rhs, s') ← parseRel tenv s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseRel (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseShift tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "<" || s.peek == .sym "<=" || s.peek == .sym ">" || s.peek == .sym ">=" do
    let op := match s.peek with | .sym o => o | _ => "<"
    s := s.advance.2
    let (rhs, s') ← parseShift tenv s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseShift (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseAdd tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "<<" || s.peek == .sym ">>" || s.peek == .sym "<<<" || s.peek == .sym ">>>" do
    let op := match s.peek with | .sym o => o | _ => "<<"
    s := s.advance.2
    let (rhs, s') ← parseAdd tenv s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseAdd (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseMul tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "+" || s.peek == .sym "-" do
    let op := match s.peek with | .sym o => o | _ => "+"
    s := s.advance.2
    let (rhs, s') ← parseMul tenv s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseMul (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (lhs0, s0) ← parseUnary tenv st
  let mut lhs := lhs0
  let mut s := s0
  while s.peek == .sym "*" || s.peek == .sym "/" || s.peek == .sym "%" do
    let op := match s.peek with | .sym o => o | _ => "*"
    s := s.advance.2
    let (rhs, s') ← parseUnary tenv s
    lhs := .bin op lhs rhs
    s := s'
  return (lhs, s)

private partial def parseUnary (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  match st.peek with
  | .sym op =>
    if op == "!" || op == "~" || op == "&" || op == "|" || op == "^" ||
       op == "~&" || op == "~|" || op == "~^" || op == "^~" || op == "+" || op == "-" then
      let (inner, st') ← parseUnary tenv st.advance.2
      return (.unary op inner, st')
    else
      parsePostfix tenv st
  | _ => parsePostfix tenv st

private partial def parsePostfix (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (expr0, s0) ← parsePrimary tenv st
  let mut expr := expr0
  let mut s := s0
  let mut curSt? : Option String :=
    match expr0 with
    | .ident nm => (tenv.varStruct.find? (·.1 == nm)).map (·.2)
    | _ => none

  while s.peek == .sym "[" || s.peek == .sym "." do
    if s.peek == .sym "." then
      let (fname, s1) ← expectIdent s.advance.2
      let some stName := curSt?
        | throw s!"member access '.{fname}' on non-struct expression"
      let some sd := tenv.findStruct? stName
        | throw s!"unknown struct type '{stName}'"
      let some fld := sd.fields.find? (·.name == fname)
        | throw s!"unknown field '{fname}' on struct '{stName}'"
      curSt? := fld.structType?
      if sd.width ≤ 1 && fld.msb == 0 && fld.lsb == 0 then
        pure ()
      else if fld.msb == fld.lsb then
        expr := .bitSel expr fld.lsb
      else
        expr := .slice expr fld.msb fld.lsb
      s := s1
    else
      let sOpen := s.advance.2
      let (t1, sAfter1) := sOpen.advance
      match expr, t1, sAfter1.peek with
      | .ident arrNm, .num _ hv _ _, .sym "]" =>
        let idx1 := Vec4.parseHexNat hv
        match tenv.structArrays.find? (·.1 == arrNm) with
        | some (_, stName, _) =>
          expr := .ident s!"{arrNm}[{idx1}]"
          curSt? := some stName
          s := sAfter1.advance.2
        | none =>
          expr := .bitSel expr idx1
          curSt? := none
          s := sAfter1.advance.2
      | _, .num _ hv _ _, .sym ":" =>
        let idx1 := Vec4.parseHexNat hv
        let s2 := sAfter1.advance.2
        let (idx2Tok, s3) := s2.advance
        let idx2 ← match idx2Tok with
          | .num _ hv2 _ _ => pure (Vec4.parseHexNat hv2)
          | _ => throw "expected slice bound"
        let s4 ← expectSym s3 "]"
        expr := .slice expr idx1 idx2
        curSt? := none
        s := s4
      | _, .num _ hv _ _, .sym "]" =>
        let idx1 := Vec4.parseHexNat hv
        expr := .bitSel expr idx1
        curSt? := none
        s := sAfter1.advance.2
      | _, _, _ =>
        let (idxExpr, s1) ← parseExpr tenv sOpen
        let s2 ← expectSym s1 "]"
        expr := .dynBitSel expr idxExpr
        curSt? := none
        s := s2
  return (expr, s)

private partial def parsePrimary (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  match st.peek with
  | .castWidth w =>
    let s1 ← expectSym st.advance.2 "("
    let (e, s2) ← parseExpr tenv s1
    let s3 ← expectSym s2 ")"
    return (.widthCast (Nat.max 1 w) e, s3)
  | .fillLit ch =>
    return (.fillLit ch, st.advance.2)
  | .ident nm =>
    if nm == "$signed" then
      let s1 ← expectSym st.advance.2 "("
      let (e, s2) ← parseExpr tenv s1
      let s3 ← expectSym s2 ")"
      return (.signedCast e, s3)
    if nm == "$unsigned" then
      let s1 ← expectSym st.advance.2 "("
      let (e, s2) ← parseExpr tenv s1
      let s3 ← expectSym s2 ")"
      return (.unsignedCast e, s3)
    let sAfter := st.advance.2
    if sAfter.peek == .sym "'" && sAfter.peekAt 1 == .sym "(" then
      let w := (tenv.findTypeWidth? nm).getD 1
      let sOpen := sAfter.advance.2.advance.2
      let (e, s2) ← parseExpr tenv sOpen
      let s3 ← expectSym s2 ")"
      return (.widthCast (Nat.max 1 w) e, s3)
    match tenv.enumVals.find? (·.1 == nm) with
    | some (_, ev) => return (ev, sAfter)
    | none => return (.ident nm, sAfter)
  | .num w? hv zv xv => return (.lit w? hv zv xv, st.advance.2)
  | .sym "(" =>
    let (e, s1) ← parseExpr tenv st.advance.2
    let s2 ← expectSym s1 ")"
    return (e, s2)
  | .sym "{" =>
    let s1 := st.advance.2
    match s1.peek with
    | .num _ cntHex _ _ =>
      let sLook := s1.advance.2
      if sLook.peek == .sym "{" then
        let cnt := Vec4.parseHexNat cntHex
        let (inner, s2) ← parseExpr tenv sLook.advance.2
        let s3 ← expectSym s2 "}"
        let s4 ← expectSym s3 "}"
        return (.rep cnt inner, s4)
      else
        parseConcatRest tenv s1
    | _ => parseConcatRest tenv s1
  | other => throw s!"unexpected token in SV expression: {repr other}"

private partial def parseConcatRest (tenv : TypeEnv) (st : PState) : Except String (SVExpr × PState) := do
  let (first, s0) ← parseExpr tenv st
  let mut elems := [first]
  let mut s := s0
  while s.peek == .sym "," do
    s := s.advance.2
    let (e, s') ← parseExpr tenv s
    elems := elems ++ [e]
    s := s'
  s ← expectSym s "}"
  return (.concat elems, s)

end

private def parseTypedef (tenv : TypeEnv) (st : PState) : Except String (TypeEnv × PState) := do
  let s0 := st.advance.2 -- past 'typedef'
  match s0.peek with
  | .ident "struct" =>
    let mut s := s0.advance.2
    if s.peek == .ident "packed" then s := s.advance.2
    let (_, sSign) := parseSignedOpt s
    s ← expectSym sSign "{"
    let mut rawMembers : List (String × Nat × Option String) := []
    while s.peek != .sym "}" && s.peek != .eof do
      match s.peek with
      | .ident mkw =>
        if mkw == "logic" || mkw == "bit" || mkw == "reg" then
          let (_, s1) := parseSignedOpt s.advance.2
          let (mw, s2) ← parseRange? s1
          let (mname, s3) ← expectIdent s2
          s ← expectSym s3 ";"
          rawMembers := rawMembers ++ [(mname, mw, none)]
        else
          let mw ← match tenv.findTypeWidth? mkw with
            | some w => pure w
            | none => throw s!"unknown member type '{mkw}' in struct typedef"
          let st? := (tenv.findStruct? mkw).map (·.name)
          let (mname, s2) ← expectIdent s.advance.2
          s ← expectSym s2 ";"
          rawMembers := rawMembers ++ [(mname, mw, st?)]
      | other => throw s!"unexpected token in struct typedef: {repr other}"
    s ← expectSym s "}"
    let (tname, sName) ← expectIdent s
    s ← expectSym sName ";"
    let totalW := Nat.max 1 (rawMembers.foldl (fun acc (_, w, _) => acc + w) 0)
    let mut remW := totalW
    let mut fields : List StructFieldInfo := []
    for (fname, fw, fst?) in rawMembers do
      let lsb := remW - fw
      let msb := if fw > 0 then lsb + fw - 1 else lsb
      remW := lsb
      fields := fields ++ [{ name := fname, msb := msb, lsb := lsb, structType? := fst? }]
    let sd : StructDefInfo := { name := tname, width := totalW, fields := fields }
    return ({ tenv with structs := tenv.structs ++ [sd] }, s)
  | .ident "enum" =>
    let mut s := s0.advance.2
    let mut ew : Nat := 32
    if s.peek == .ident "logic" || s.peek == .ident "bit" || s.peek == .ident "int" then
      let kw := s.peek
      s := s.advance.2
      let (_, s1) := parseSignedOpt s
      if kw == .ident "int" then
        ew := 32
        s := s1
      else
        let (w, s2) ← parseRange? s1
        ew := w
        s := s2
    s ← expectSym s "{"
    let mut nextVal : Nat := 0
    let mut newEnumVals := tenv.enumVals
    while s.peek != .sym "}" && s.peek != .eof do
      let (ename, s1) ← expectIdent s
      if s1.peek == .sym "=" then
        let (eexpr, s2) ← parseExpr tenv s1.advance.2
        newEnumVals := (ename, eexpr) :: newEnumVals.filter (·.1 != ename)
        match eexpr with
        | .lit _ hv _ _ => nextVal := Vec4.parseHexNat hv + 1
        | _ => nextVal := nextVal + 1
        s := s2
      else
        let hv := Nat.toDigits 16 nextVal |>.asString
        let eexpr := SVExpr.lit (some ew) hv "0" "0"
        newEnumVals := (ename, eexpr) :: newEnumVals.filter (·.1 != ename)
        nextVal := nextVal + 1
        s := s1
      if s.peek == .sym "," then s := s.advance.2
    s ← expectSym s "}"
    let (tname, sName) ← expectIdent s
    s ← expectSym sName ";"
    return ({ tenv with
      enums := (tname, ew) :: tenv.enums.filter (·.1 != tname)
      enumVals := newEnumVals
    }, s)
  | other => throw s!"unsupported typedef in SV: {repr other}"

private def resolveStructChain (tenv : TypeEnv) (startStruct : String) (fields : List String) :
    Except String (Nat × Nat) := do
  let some sd0 := tenv.findStruct? startStruct
    | throw s!"unknown struct '{startStruct}'"
  let mut curSt? : Option String := some startStruct
  let mut baseLo : Nat := 0
  let mut curHi : Nat := sd0.width - 1
  let mut curLo : Nat := 0
  for fn in fields do
    let some stNm := curSt?
      | throw s!"member '.{fn}' on non-struct field"
    let some sd := tenv.findStruct? stNm
      | throw s!"unknown struct '{stNm}'"
    let some fld := sd.fields.find? (·.name == fn)
      | throw s!"unknown field '{fn}' in struct '{stNm}'"
    curLo := baseLo + fld.lsb
    curHi := baseLo + fld.msb
    baseLo := curLo
    curSt? := fld.structType?
  return (curHi, curLo)

private def isLocalDeclLead (tenv : TypeEnv) (st : PState) : Bool :=
  match st.peek with
  | .ident "int" | .ident "integer" | .ident "logic" | .ident "reg" | .ident "var" => true
  | .ident nm => (tenv.findTypeWidth? nm).isSome && (match st.peekAt 1 with | .ident _ => true | _ => false)
  | _ => false

private partial def parseLocalDeclInBlock (tenv : TypeEnv) (st : PState) :
    Except String (List SVStmt × TypeEnv × PState) := do
  let mut env := tenv
  let mut s := st
  let mut initStmts : List SVStmt := []
  match s.peek with
  | .ident "int" | .ident "integer" =>
    s := s.advance.2
    let mut more := true
    while more do
      let (vname, s1) ← expectIdent s
      env := { env with
        localVars := env.localVars ++ [{ name := vname, width := 32 }]
        signedVars := if env.signedVars.contains vname then env.signedVars else env.signedVars ++ [vname]
      }
      if s1.peek == .sym "=" then
        let (ie, s2) ← parseExpr env s1.advance.2
        initStmts := initStmts ++ [.regBlock vname ie]
        s := s2
      else
        s := s1
      if s.peek == .sym "," then s := s.advance.2 else more := false
    s ← expectSym s ";"
    return (initStmts, env, s)
  | .ident "var" | .ident "logic" | .ident "reg" =>
    if s.peek == .ident "var" then s := s.advance.2
    if s.peek == .ident "logic" || s.peek == .ident "reg" then s := s.advance.2
    let (isSig, s1) := parseSignedOpt s
    let (w, s2) ← parseRange? s1
    s := s2
    let mut more := true
    while more do
      let (vname, s3) ← expectIdent s
      if s3.peek == .sym "[" then
        let (depth, s4) ← parseRange? s3
        env := { env with localMems := env.localMems ++ [{ name := vname, depth := depth, width := w }] }
        s := s4
      else
        env := { env with
          localVars := env.localVars ++ [{ name := vname, width := w }]
          signedVars := if isSig && !env.signedVars.contains vname then env.signedVars ++ [vname] else env.signedVars
        }
        if s3.peek == .sym "=" then
          let (ie, s4) ← parseExpr env s3.advance.2
          initStmts := initStmts ++ [.regBlock vname ie]
          s := s4
        else
          s := s3
      if s.peek == .sym "," then s := s.advance.2 else more := false
    s ← expectSym s ";"
    return (initStmts, env, s)
  | .ident tyName =>
    let some w := env.findTypeWidth? tyName
      | throw s!"unknown local variable type '{tyName}'"
    let isStruct := (env.findStruct? tyName).isSome
    s := s.advance.2
    let mut more := true
    while more do
      let (vname, s1) ← expectIdent s
      env := { env with
        localVars := env.localVars ++ [{ name := vname, width := w }]
        varStruct := if isStruct then (vname, tyName) :: env.varStruct else env.varStruct
      }
      if s1.peek == .sym "=" then
        let (ie, s2) ← parseExpr env s1.advance.2
        initStmts := initStmts ++ [.regBlock vname ie]
        s := s2
      else
        s := s1
      if s.peek == .sym "," then s := s.advance.2 else more := false
    s ← expectSym s ";"
    return (initStmts, env, s)
  | other => throw s!"unexpected local declaration token: {repr other}"

private partial def parseAssignNoSemi (tenv : TypeEnv) (st : PState) :
    Except String (SVStmt × PState) := do
  let (target, s1) ← expectIdent st
  if s1.peek == .sym "=" then
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target rhs, s2)
  else if s1.peek == .sym "|=" then
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target (.bin "|" (.ident target) rhs), s2)
  else
    throw s!"expected '=' in loop assignment for '{target}'"

private partial def parseStmt (tenv : TypeEnv) (st : PState) :
    Except String (SVStmt × TypeEnv × PState) := do
  if isLocalDeclLead tenv st then
    let (inits, env', s') ← parseLocalDeclInBlock tenv st
    match inits with
    | [] => return (.noop, env', s')
    | [one] => return (one, env', s')
    | many => return (.block many, env', s')
  match st.peek with
  | .sym ";" => return (.noop, tenv, st.advance.2)
  | .ident "begin" =>
    let mut s := st.advance.2
    if s.peek == .sym ":" then
      let (_, sLbl) ← expectIdent s.advance.2
      s := sLbl
    let mut env := tenv
    let mut items := []
    while s.peek != .ident "end" && s.peek != .eof do
      let (stmt, env', s') ← parseStmt env s
      env := env'
      items := items ++ [stmt]
      s := s'
    match s.peek with
    | .ident "end" => return (.block items, env, s.advance.2)
    | _ => throw "expected 'end' to close SV 'begin' block"
  | .ident "if" =>
    let s1 ← expectSym st.advance.2 "("
    let (cond, s2) ← parseExpr tenv s1
    let s3 ← expectSym s2 ")"
    let (tStmt, env1, s4) ← parseStmt tenv s3
    if s4.peek == .ident "else" then
      let (fStmt, env2, s5) ← parseStmt env1 s4.advance.2
      return (.ifElse cond tStmt (some fStmt), env2, s5)
    else
      return (.ifElse cond tStmt none, env1, s4)
  | .ident "case" | .ident "unique" =>
    let mut s0 := st
    if s0.peek == .ident "unique" then s0 := s0.advance.2
    let (_, sAfterCase) ← expectIdent s0
    let s1 ← expectSym sAfterCase "("
    let (selExpr, s2) ← parseExpr tenv s1
    let mut s ← expectSym s2 ")"
    let mut env := tenv
    let mut arms : List (List SVExpr × SVStmt) := []
    let mut defStmt? : Option SVStmt := none
    while s.peek != .ident "endcase" && s.peek != .eof do
      if s.peek == .ident "default" then
        s := s.advance.2
        if s.peek == .sym ":" then s := s.advance.2
        let (ds, env', s') ← parseStmt env s
        env := env'
        defStmt? := some ds
        s := s'
      else
        let (v0, sv0) ← parseExpr env s
        let mut vals := [v0]
        let mut sc := sv0
        while sc.peek == .sym "," do
          let (vn, svn) ← parseExpr env sc.advance.2
          vals := vals ++ [vn]
          sc := svn
        sc ← expectSym sc ":"
        let (as, env', s') ← parseStmt env sc
        env := env'
        arms := arms ++ [(vals, as)]
        s := s'
    match s.peek with
    | .ident "endcase" =>
      let sEnd := s.advance.2
      let folded := arms.foldr (fun (vals, body) accOpt =>
        let cond := match vals.map (fun v => SVExpr.bin "===" selExpr v) with
          | [] => SVExpr.lit (some 1) "0" "0" "0"
          | hd :: tl => tl.foldl (fun c x => SVExpr.bin "||" c x) hd
        some (SVStmt.ifElse cond body accOpt)) defStmt?
      return (folded.getD .noop, env, sEnd)
    | _ => throw "expected 'endcase'"
  | .ident "for" =>
    let mut env := tenv
    let mut s ← expectSym st.advance.2 "("
    if s.peek == .ident "int" || s.peek == .ident "integer" then
      s := s.advance.2
      let (vn, _) ← expectIdent s
      env := { env with
        localVars := env.localVars ++ [{ name := vn, width := 32 }]
        signedVars := if env.signedVars.contains vn then env.signedVars else env.signedVars ++ [vn]
      }
    let (vname, s1) ← expectIdent s
    let s2 ← expectSym s1 "="
    let (initE, s3) ← parseExpr env s2
    let s4 ← expectSym s3 ";"
    let (condE, s5) ← parseExpr env s4
    let s6 ← expectSym s5 ";"
    let (stepSt, s7) ← parseAssignNoSemi env s6
    let s8 ← expectSym s7 ")"
    let (bodySt, env', s9) ← parseStmt env s8
    return (.forLoop vname initE condE stepSt bodySt, env', s9)
  | .ident target =>
    let s1 := st.advance.2
    if target.startsWith "$" then
      if s1.peek == .sym "(" then
        let mut cur := s1.advance.2
        let mut depth : Nat := 1
        while depth > 0 && cur.peek != .eof do
          let (tok, nxt) := cur.advance
          if tok == .sym "(" then depth := depth + 1
          else if tok == .sym ")" then depth := depth - 1
          cur := nxt
        let sEnd ← expectSym cur ";"
        return (.noop, tenv, sEnd)
      else
        let sEnd ← expectSym s1 ";"
        return (.noop, tenv, sEnd)
    -- Check struct array element target `arr[k]`
    let (effTarget, startSt?, sAfterArr) ←
      match tenv.structArrays.find? (·.1 == target) with
      | some (_, stNm, _) =>
        if s1.peek == .sym "[" then
          let (idx, sIdx) ← parseConstNatToken s1.advance.2
          let sClose ← expectSym sIdx "]"
          pure (s!"{target}[{idx}]", some stNm, sClose)
        else
          pure (target, none, s1)
      | none =>
        pure (target, (tenv.varStruct.find? (·.1 == target)).map (·.2), s1)

    if sAfterArr.peek == .sym "." then
      let some stNm := startSt?
        | throw s!"member assignment on non-struct '{effTarget}'"
      let mut fields : List String := []
      let mut sc := sAfterArr
      while sc.peek == .sym "." do
        let (fn, sn) ← expectIdent sc.advance.2
        fields := fields ++ [fn]
        sc := sn
      let (hi, lo) ← resolveStructChain tenv stNm fields
      if sc.peek == .sym "<=" then
        let (rhs, sR) ← parseExpr tenv sc.advance.2
        let sEnd ← expectSym sR ";"
        return (.nonblockSlice effTarget hi lo rhs, tenv, sEnd)
      else if sc.peek == .sym "=" then
        let (rhs, sR) ← parseExpr tenv sc.advance.2
        let sEnd ← expectSym sR ";"
        return (.regSliceBlock effTarget hi lo rhs, tenv, sEnd)
      else if sc.peek == .sym "|=" then
        let (rhs, sR) ← parseExpr tenv sc.advance.2
        let sEnd ← expectSym sR ";"
        let prevSlice := SVExpr.slice (.ident effTarget) hi lo
        return (.regSliceBlock effTarget hi lo (.bin "|" prevSlice rhs), tenv, sEnd)
      else
        throw s!"expected '<=' or '=' after struct field on '{effTarget}'"
    else if sAfterArr.peek == .sym "[" then
      let sOpen := sAfterArr.advance.2
      let (e1, sAfterE1) ← parseExpr tenv sOpen
      if sAfterE1.peek == .sym ":" then
        let (lo, sAfterLo) ← parseConstNatToken sAfterE1.advance.2
        let hi ← match e1 with
          | .lit _ hv _ _ => pure (Vec4.parseHexNat hv)
          | _ => throw s!"expected constant slice hi on '{effTarget}'"
        let s3 ← expectSym sAfterLo "]"
        if s3.peek == .sym "<=" then
          let (rhs, s4) ← parseExpr tenv s3.advance.2
          let s5 ← expectSym s4 ";"
          return (.nonblockSlice effTarget hi lo rhs, tenv, s5)
        else if s3.peek == .sym "=" then
          let (rhs, s4) ← parseExpr tenv s3.advance.2
          let s5 ← expectSym s4 ";"
          return (.regSliceBlock effTarget hi lo rhs, tenv, s5)
        else
          throw s!"expected '<=' or '=' after slice on '{effTarget}'"
      else
        let s3 ← expectSym sAfterE1 "]"
        if tenv.isMemOrLocalArray effTarget then
          if s3.peek == .sym "<=" then
            let (rhs, s4) ← parseExpr tenv s3.advance.2
            let s5 ← expectSym s4 ";"
            return (.memNonblock effTarget e1 rhs, tenv, s5)
          else if s3.peek == .sym "=" then
            let (rhs, s4) ← parseExpr tenv s3.advance.2
            let s5 ← expectSym s4 ";"
            return (.memBlock effTarget e1 rhs, tenv, s5)
          else
            throw s!"expected '<=' or '=' after memory index on '{effTarget}'"
        else if s3.peek == .sym "=" then
          let (rhs, s4) ← parseExpr tenv s3.advance.2
          let s5 ← expectSym s4 ";"
          return (.regDynBitBlock effTarget e1 rhs, tenv, s5)
        else
          throw s!"expected '=' after bit-select on '{effTarget}'"
    else if sAfterArr.peek == .sym "<=" then
      let (rhs, s2) ← parseExpr tenv sAfterArr.advance.2
      let s3 ← expectSym s2 ";"
      return (.nonblock effTarget rhs, tenv, s3)
    else if sAfterArr.peek == .sym "=" then
      let (rhs, s2) ← parseExpr tenv sAfterArr.advance.2
      let s3 ← expectSym s2 ";"
      return (.regBlock effTarget rhs, tenv, s3)
    else if sAfterArr.peek == .sym "|=" then
      let (rhs, s2) ← parseExpr tenv sAfterArr.advance.2
      let s3 ← expectSym s2 ";"
      return (.regBlock effTarget (.bin "|" (.ident effTarget) rhs), tenv, s3)
    else
      throw s!"expected '<=' or '=' in SV statement for '{effTarget}'"
  | other => throw s!"unexpected token in SV statement: {repr other}"

private partial def parseSensList (tenv : TypeEnv) (st : PState) :
    Except String (List SVSens × PState) := do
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
      let (sigExpr, s2) ← parseExpr tenv s1
      sens := sens ++ [{ edge := edge, sig := sigExpr }]
      s := s2
    else
      let (_, s2) ← parseExpr tenv s
      s := s2
    if s.peek == .ident "or" || s.peek == .sym "," then
      s := s.advance.2
    else
      cont := false
  s ← expectSym s ")"
  return (sens, s)

private partial def parseInstPortConns (tenv : TypeEnv) (st : PState) :
    Except String (List (String × Option SVExpr) × PState) := do
  let mut s ← expectSym st "("
  let mut conns : List (String × Option SVExpr) := []
  while s.peek != .sym ")" && s.peek != .eof do
    if s.peek == .sym "." then
      let (pname, s1) ← expectIdent s.advance.2
      let s2 ← expectSym s1 "("
      if s2.peek == .sym ")" then
        conns := conns ++ [(pname, none)]
        s := s2.advance.2
      else
        let (ce, s3) ← parseExpr tenv s2
        let s4 ← expectSym s3 ")"
        conns := conns ++ [(pname, some ce)]
        s := s4
    else
      let (ce, s1) ← parseExpr tenv s
      conns := conns ++ [("", some ce)]
      s := s1
    if s.peek == .sym "," then s := s.advance.2
  s ← expectSym s ")"
  return (conns, s)

private def skipParenGroup (st : PState) : Except String PState := do
  let mut cur ← expectSym st "("
  let mut depth : Nat := 1
  while depth > 0 && cur.peek != .eof do
    let (tok, nxt) := cur.advance
    if tok == .sym "(" then depth := depth + 1
    else if tok == .sym ")" then depth := depth - 1
    cur := nxt
  return cur

partial def parseSVModules (src : String) : Except String (List SVModule) := do
  let toks ← tokenizeSV src
  let mut st : PState := { toks := toks, pos := 0 }
  let mut globalTenv : TypeEnv := {}
  let mut mods : List SVModule := []

  while st.peek != .eof do
    if st.peek == .ident "typedef" then
      let (gt', st') ← parseTypedef globalTenv st
      globalTenv := gt'
      st := st'
    else
      let (kw, st1) ← expectIdent st
      if kw != "module" then
        throw s!"expected 'module', got '{kw}'"
      let (modName, st2) ← expectIdent st1
      let mut s := st2
      if s.peek == .sym "#" then
        s ← skipParenGroup s.advance.2
      let mut tenv := globalTenv
      let mut ports : List SVPort := []
      if s.peek == .sym "(" then
        s := s.advance.2
        let mut curDir := "input"
        let mut curW := 1
        let mut curStruct? : Option String := none
        while s.peek != .sym ")" && s.peek != .eof do
          match s.peek with
          | .ident nm =>
            if nm == "input" || nm == "output" || nm == "inout" then
              curDir := nm
              curStruct? := none
              s := s.advance.2
              if s.peek == .ident "logic" || s.peek == .ident "wire" || s.peek == .ident "reg" then
                s := s.advance.2
              let (_, sSign) := parseSignedOpt s
              s := sSign
              match s.peek with
              | .ident maybeTy =>
                match tenv.findTypeWidth? maybeTy with
                | some tw =>
                  curW := tw
                  curStruct? := (tenv.findStruct? maybeTy).map (·.name)
                  s := s.advance.2
                | none =>
                  let (w, s') ← parseRange? s
                  curW := w
                  s := s'
              | _ =>
                let (w, s') ← parseRange? s
                curW := w
                s := s'
              let (pname, s'') ← expectIdent s
              ports := ports ++ [{ name := pname, dir := curDir, width := curW }]
              if let some stNm := curStruct? then
                tenv := { tenv with varStruct := (pname, stNm) :: tenv.varStruct }
              s := s''
            else
              s := s.advance.2
              ports := ports ++ [{ name := nm, dir := curDir, width := curW }]
              if let some stNm := curStruct? then
                tenv := { tenv with varStruct := (nm, stNm) :: tenv.varStruct }
          | .sym "," => s := s.advance.2
          | other => throw s!"unexpected token in SV port list: {repr other}"
        s ← expectSym s ")"
      s ← expectSym s ";"

      let mut wires : List SVWireDecl := []
      let mut regs : List SVRegDecl := []
      let mut mems : List SVMemDecl := []
      let mut assigns : List SVContAssign := []
      let mut alwaysBlocks : List SVAlways := []
      let mut initialBlocks : List SVStmt := []

      while s.peek != .ident "endmodule" && s.peek != .eof do
        match s.peek with
        | .ident "typedef" =>
          let (tenv', s') ← parseTypedef tenv s
          tenv := tenv'
          s := s'
        | .ident "wire" =>
          s := s.advance.2
          let (_, sSign) := parseSignedOpt s
          s := sSign
          let mut w : Nat := 1
          let mut wireStruct? : Option String := none
          match s.peek with
          | .ident maybeTy =>
            match tenv.findTypeWidth? maybeTy with
            | some tw =>
              if s.peekAt 1 != .sym "=" && s.peekAt 1 != .sym "," && s.peekAt 1 != .sym ";" then
                w := tw
                wireStruct? := (tenv.findStruct? maybeTy).map (·.name)
                s := s.advance.2
            | none => pure ()
          | _ =>
            let (rw, s1) ← parseRange? s
            w := rw
            s := s1
          let mut more := true
          while more do
            let (wname, s2) ← expectIdent s
            if let some stNm := wireStruct? then
              tenv := { tenv with varStruct := (wname, stNm) :: tenv.varStruct }
            if s2.peek == .sym "=" then
              let (initE, s3) ← parseExpr tenv s2.advance.2
              wires := wires ++ [{ name := wname, width := w, initExpr? := some initE }]
              s := s3
            else
              wires := wires ++ [{ name := wname, width := w, initExpr? := none }]
              s := s2
            if s.peek == .sym "," then s := s.advance.2
            else more := false
          s ← expectSym s ";"
        | .ident "var" | .ident "reg" | .ident "logic" | .ident "int" | .ident "integer" =>
          let isIntKw := (s.peek == .ident "int" || s.peek == .ident "integer")
          if isIntKw then
            s := s.advance.2
          else
            if s.peek == .ident "var" then s := s.advance.2
            if s.peek == .ident "logic" || s.peek == .ident "reg" then s := s.advance.2
          let (isSig, sSign) := parseSignedOpt s
          let (w, s1) ← if isIntKw then pure (32, sSign) else parseRange? sSign
          s := s1
          let mut more := true
          while more do
            let (rname, s2) ← expectIdent s
            if isIntKw || isSig then
              if !tenv.signedVars.contains rname then
                tenv := { tenv with signedVars := tenv.signedVars ++ [rname] }
            if s2.peek == .sym "[" then
              let (depth, s3) ← parseRange? s2
              mems := mems ++ [{ name := rname, depth := depth, width := w }]
              tenv := { tenv with memNames := tenv.memNames ++ [rname] }
              s := s3
            else
              regs := regs ++ [{ name := rname, width := w }]
              if s2.peek == .sym "=" then
                let (initE, s3) ← parseExpr tenv s2.advance.2
                initialBlocks := initialBlocks ++ [.regBlock rname initE]
                s := s3
              else
                s := s2
            if s.peek == .sym "," then s := s.advance.2
            else more := false
          s ← expectSym s ";"
        | .ident "assign" =>
          let (target, s1) ← expectIdent s.advance.2
          let s2 ← expectSym s1 "="
          let (expr, s3) ← parseExpr tenv s2
          let s4 ← expectSym s3 ";"
          assigns := assigns ++ [{ target := target, expr := expr }]
          s := s4
        | .ident "always" | .ident "always_ff" =>
          let (sens, s1) ← parseSensList tenv s.advance.2
          let (body, tenv', s2) ← parseStmt tenv s1
          tenv := tenv'
          alwaysBlocks := alwaysBlocks ++ [{ sens := sens, body := body }]
          s := s2
        | .ident "always_comb" =>
          let (body, tenv', s1) ← parseStmt tenv s.advance.2
          tenv := tenv'
          alwaysBlocks := alwaysBlocks ++ [{ sens := [], body := body }]
          s := s1
        | .ident "initial" =>
          let (ist, tenv', s1) ← parseStmt tenv s.advance.2
          tenv := tenv'
          initialBlocks := initialBlocks ++ [ist]
          s := s1
        | .sym ";" => s := s.advance.2
        | .ident tokName =>
          match tenv.findTypeWidth? tokName with
          | some tw =>
            let isStruct := (tenv.findStruct? tokName).isSome
            s := s.advance.2
            let mut more := true
            while more do
              let (vname, s2) ← expectIdent s
              if s2.peek == .sym "[" then
                let (depth, s3) ← parseRange? s2
                if isStruct then
                  tenv := { tenv with structArrays := (vname, tokName, depth) :: tenv.structArrays }
                  for k in List.range depth do
                    let elemNm := s!"{vname}[{k}]"
                    regs := regs ++ [{ name := elemNm, width := tw }]
                    tenv := { tenv with varStruct := (elemNm, tokName) :: tenv.varStruct }
                else
                  mems := mems ++ [{ name := vname, depth := depth, width := tw }]
                  tenv := { tenv with memNames := tenv.memNames ++ [vname] }
                s := s3
              else
                regs := regs ++ [{ name := vname, width := tw }]
                if isStruct then
                  tenv := { tenv with varStruct := (vname, tokName) :: tenv.varStruct }
                s := s2
              if s.peek == .sym "," then s := s.advance.2
              else more := false
            s ← expectSym s ";"
          | none =>
            -- Module instantiation: ModType [#(...)] instName ( .p(e), ... );
            let mut cur := s.advance.2
            if cur.peek == .sym "#" then
              cur ← skipParenGroup cur.advance.2
            let (instName, cur1) ← expectIdent cur
            let (conns, cur2) ← parseInstPortConns tenv cur1
            s ← expectSym cur2 ";"
            if let some childMod := mods.find? (·.name == tokName) then
              let parentTaken (nm : String) : Bool :=
                ports.any (·.name == nm) || wires.any (·.name == nm) ||
                regs.any (·.name == nm) || mems.any (·.name == nm) ||
                tenv.localVars.any (·.name == nm) || tenv.localMems.any (·.name == nm)
              let mut childMap : List (String × String) := []
              for cp in childMod.ports do
                let conn? := (conns.find? (·.1 == cp.name)).bind (·.2)
                if cp.dir == "inout" then
                  match conn? with
                  | some (.ident parentNet) =>
                    childMap := (cp.name, parentNet) :: childMap
                  | _ =>
                    let pNm := s!"{instName}__port__{cp.name}"
                    wires := wires ++ [{ name := pNm, width := cp.width, initExpr? := none }]
                    childMap := (cp.name, pNm) :: childMap
                else if cp.dir == "input" then
                  let pNm := s!"{instName}__port__{cp.name}"
                  wires := wires ++ [{ name := pNm, width := cp.width, initExpr? := none }]
                  let rhs := conn?.getD (.lit (some cp.width) "0" "0" "0")
                  assigns := assigns ++ [{ target := pNm, expr := rhs }]
                  childMap := (cp.name, pNm) :: childMap
                else
                  let pNm := s!"{instName}__port__{cp.name}"
                  regs := regs ++ [{ name := pNm, width := cp.width }]
                  if let some (.ident parentNet) := conn? then
                    assigns := assigns ++ [{ target := parentNet, expr := .ident pNm }]
                  childMap := (cp.name, pNm) :: childMap

              let mkChildInternalName (cn : String) : String :=
                let cand := s!"{instName}__{cn}"
                if parentTaken cand then s!"{instName}__priv__{cn}" else cand

              for cw in childMod.wires do
                if !(childMap.any (·.1 == cw.name)) then
                  childMap := (cw.name, mkChildInternalName cw.name) :: childMap
              for cr in childMod.regs do
                if !(childMap.any (·.1 == cr.name)) then
                  childMap := (cr.name, mkChildInternalName cr.name) :: childMap
              for cm in childMod.mems do
                if !(childMap.any (·.1 == cm.name)) then
                  childMap := (cm.name, mkChildInternalName cm.name) :: childMap
              for clm in childMod.localMems do
                if !(childMap.any (·.1 == clm.name)) then
                  childMap := (clm.name, mkChildInternalName clm.name) :: childMap
              for clv in childMod.localVars do
                if !(childMap.any (·.1 == clv.name)) then
                  childMap := (clv.name, mkChildInternalName clv.name) :: childMap

              let ren (nm : String) : String :=
                (childMap.find? (·.1 == nm)).map (·.2) |>.getD (mkChildInternalName nm)

              for cw in childMod.wires do
                wires := wires ++ [{
                  name := ren cw.name
                  width := cw.width
                  initExpr? := cw.initExpr?.map (·.renameIdents ren)
                }]
              for cr in childMod.regs do
                regs := regs ++ [{ name := ren cr.name, width := cr.width }]
              for cm in childMod.mems do
                let rnm := ren cm.name
                mems := mems ++ [{ name := rnm, depth := cm.depth, width := cm.width }]
                tenv := { tenv with memNames := tenv.memNames ++ [rnm] }
              for clm in childMod.localMems do
                let rnm := ren clm.name
                tenv := { tenv with localMems := tenv.localMems ++ [{ name := rnm, depth := clm.depth, width := clm.width }] }
              for clv in childMod.localVars do
                tenv := { tenv with localVars := tenv.localVars ++ [{ name := ren clv.name, width := clv.width }] }
              for csv in childMod.signedVars do
                let rsv := ren csv
                if !tenv.signedVars.contains rsv then
                  tenv := { tenv with signedVars := tenv.signedVars ++ [rsv] }
              for ca in childMod.assigns do
                assigns := assigns ++ [{ target := ren ca.target, expr := ca.expr.renameIdents ren }]
              for cab in childMod.alwaysBlocks do
                let rsens := cab.sens.map fun sn => { sn with sig := sn.sig.renameIdents ren }
                alwaysBlocks := alwaysBlocks ++ [{ sens := rsens, body := cab.body.renameIdents ren }]
              for cib in childMod.initialBlocks do
                initialBlocks := initialBlocks ++ [cib.renameIdents ren]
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
        localMems := tenv.localMems
        localVars := tenv.localVars
        signedVars := tenv.signedVars
        assigns := assigns
        alwaysBlocks := alwaysBlocks
        initialBlocks := initialBlocks
      }]

  return mods

end NSX.SVParser
