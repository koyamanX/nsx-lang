-- SPDX-License-Identifier: Apache-2.0
import NSX.SVIR

/-!
# SystemVerilog パーサ（`firtool` `-O2` および `-O0` 1:1 Debug SV 対応）

ANSI ポート付き `module`（パラメータ宣言・オーバーライド対応）、`typedef struct packed`、`typedef enum`、
`wire`/`var logic`/`reg`/`logic`/`int`、`assign`、`always` / `always_ff` / `always_comb`、
`initial`、`case`、`for`、ブロックスコープ静的/自動局所変数、エスケープ識別子、
階層子モジュールインスタンス展開を解析し `SVModule` を返す。
-/

namespace NSX.SVParser

open NSX.SV

private inductive SVTok where
  | eof
  | ident (s : String)
  | num (width : Nat) (hexVal : String) (zMaskHex : String := "0") (xMaskHex : String := "0")
      (isSigned : Bool := false)
  | fillLit (ch : Char)
  | castWidth (w : Nat)
  | strLit (s : String)
  | sym (s : String)
  deriving DecidableEq, Repr

private def isIdentStart (c : Char) : Bool :=
  c.isAlpha || c == '_' || c == '$'

private def isIdentCont (c : Char) : Bool :=
  c.isAlphanum || c == '_' || c == '$'

private def isBasedRadixChar (c : Char) : Bool :=
  c == 'b' || c == 'B' || c == 'o' || c == 'O' ||
  c == 'd' || c == 'D' || c == 'h' || c == 'H'

private def natBitLen (n : Nat) : Nat :=
  if n == 0 then 1 else Nat.log2 n + 1

private def parseBasedMasks (width? : Option Nat) (radix : Char) (digits : String) :
    Except String (Nat × String × String × String) := do
  if !isBasedRadixChar radix then
    throw s!"invalid SystemVerilog literal radix '{radix}'"
  let clean := digits.foldl (fun acc c => if c == '_' then acc else acc.push c) ""
  if clean.isEmpty then
    throw "empty digit sequence in SystemVerilog based literal"
  let bpd := match radix with
    | 'b' | 'B' => 1
    | 'o' | 'O' => 3
    | 'h' | 'H' => 4
    | _ => 1
  if radix == 'd' || radix == 'D' then
    let hasZ := clean.any fun c => c == 'z' || c == 'Z'
    let hasX := clean.any fun c => c == 'x' || c == 'X' || c == '?'
    if hasX || hasZ then
      if clean.length != 1 then
        throw s!"invalid X/Z decimal literal digits '{digits}'"
      let w := match width? with
        | some explicitW => explicitW
        | none => 32
      if w == 0 then throw "zero-width SystemVerilog literal is invalid"
      let allOnes := (1 <<< w) - 1
      let maskHex := Nat.toDigits 16 allOnes |>.asString
      if hasX then return (w, "0", "0", maskHex)
      else return (w, "0", maskHex, "0")
    else
      if !(clean.all Char.isDigit) then
        throw s!"invalid decimal digit in literal '{digits}'"
      let natVal := clean.foldl (fun acc c => acc * 10 + (c.toNat - '0'.toNat)) 0
      let targetW ← match width? with
        | some explicitW =>
          if explicitW == 0 then throw "zero-width SystemVerilog literal is invalid"
          pure explicitW
        | none =>
          pure (Nat.max 32 (natBitLen natVal))
      let maskW := (1 <<< targetW) - 1
      return (targetW, Nat.toDigits 16 (natVal &&& maskW) |>.asString, "0", "0")
  else
    let validDigit (ch : Char) : Bool :=
      if ch == 'x' || ch == 'X' || ch == 'z' || ch == 'Z' || ch == '?' then true
      else if radix == 'b' || radix == 'B' then ch == '0' || ch == '1'
      else if radix == 'o' || radix == 'O' then '0' ≤ ch && ch ≤ '7'
      else ch.isDigit || ('a' ≤ ch && ch ≤ 'f') || ('A' ≤ ch && ch ≤ 'F')
    if !(clean.all validDigit) then
      throw s!"invalid digit in radix-'{radix}' literal '{digits}'"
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
    let targetW ← match width? with
      | some explicitW =>
        if explicitW == 0 then throw "zero-width SystemVerilog literal is invalid"
        pure explicitW
      | none =>
        pure (Nat.max 32 parsedW)
    let topZ := match clean.toList.head? with | some c => (c == 'z' || c == 'Z') | none => false
    let topX := match clean.toList.head? with | some c => (c == 'x' || c == 'X' || c == '?') | none => false
    let (zf, xf) :=
      if targetW > parsedW then
        let fill := (((1 <<< (targetW - parsedW)) - 1) <<< parsedW)
        ((if topZ then z0 ||| fill else z0), (if topX then x0 ||| fill else x0))
      else
        (z0, x0)
    let maskW := (1 <<< targetW) - 1
    return (targetW,
            Nat.toDigits 16 (v0 &&& maskW) |>.asString,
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
    else if c == '(' && i + 1 < n && chars[i + 1]! == '*' &&
            !(i + 2 < n && chars[i + 2]! == ')') then
      -- Skip Verilog `(* ... *)` attribute annotations
      i := i + 2
      while i + 1 < n && !(chars[i]! == '*' && chars[i + 1]! == ')') do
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
        let some cw := dec.toNat?
          | throw s!"invalid cast width '{dec}'"
        if cw == 0 then
          throw "zero-width SystemVerilog cast is invalid"
        i := i + 1
        toks := toks.push (.castWidth cw)
      else if i < n && chars[i]! == '\'' then
        i := i + 1
        let some explicitW := dec.toNat?
          | throw s!"invalid literal width '{dec}'"
        let mut hasS := false
        if i < n && (chars[i]! == 's' || chars[i]! == 'S') then
          hasS := true
          i := i + 1
        if i >= n then
          throw "unexpected end of input after literal tick"
        let radix := chars[i]!
        i := i + 1
        let mut d := ""
        while i < n && (chars[i]!.isAlphanum || chars[i]! == '_' || chars[i]! == '?') do
          d := d.push chars[i]!
          i := i + 1
        let (effW, hv, zv, xv) ← parseBasedMasks (some explicitW) radix d
        toks := toks.push (.num effW hv zv xv hasS)
      else
        let nv := dec.toNat?.getD 0
        let effW := Nat.max 32 (natBitLen nv)
        let maskW := (1 <<< effW) - 1
        toks := toks.push (.num effW (Nat.toDigits 16 (nv &&& maskW) |>.asString) "0" "0" true)
    else if c == '\'' && i + 1 < n &&
            (chars[i + 1]! == '0' || chars[i + 1]! == '1' ||
             chars[i + 1]! == 'z' || chars[i + 1]! == 'Z' ||
             chars[i + 1]! == 'x' || chars[i + 1]! == 'X') &&
            !(i + 2 < n && (chars[i + 2]!.isAlphanum || chars[i + 2]! == '_' || chars[i + 2]! == '?')) then
      i := i + 1
      let b := chars[i]!
      i := i + 1
      toks := toks.push (.fillLit b)
    else if c == '\'' && i + 1 < n &&
            (isBasedRadixChar chars[i + 1]! ||
             ((chars[i + 1]! == 's' || chars[i + 1]! == 'S') &&
              i + 2 < n && isBasedRadixChar chars[i + 2]!)) then
      i := i + 1
      let mut hasS := false
      if i < n && (chars[i]! == 's' || chars[i]! == 'S') then
        hasS := true
        i := i + 1
      let radix := chars[i]!
      i := i + 1
      let mut d := ""
      while i < n && (chars[i]!.isAlphanum || chars[i]! == '_' || chars[i]! == '?') do
        d := d.push chars[i]!
        i := i + 1
      let (effW, hv, zv, xv) ← parseBasedMasks none radix d
      toks := toks.push (.num effW hv zv xv hasS)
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
              duo == "|=" || duo == "+=" || duo == "-=" || duo == "&=" ||
              duo == "^=" || duo == "++" || duo == "--" then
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
  isSigned : Bool := false
  fields : List StructFieldInfo
  deriving Repr

private structure ModAccum where
  nextFreshId : Nat := 0
  usedNames : List String := []
  localMems : List SVMemDecl := []
  localVars : List SVRegDecl := []
  staticRegs : List SVRegDecl := []
  staticMems : List SVMemDecl := []
  staticInits : List SVStmt := []
  staticInitVars : List String := []
  signedVars : List String := []

private structure TypeEnv where
  structs : List StructDefInfo := []
  enums : List (String × Nat × Bool) := []
  enumVals : List (String × SVExpr) := []
  varRename : List (String × String) := []
  varStruct : List (String × String) := []
  structArrays : List (String × String × Nat) := []
  memNames : List String := []
  accum : ModAccum := {}

private def TypeEnv.restoreLexical (outer inner : TypeEnv) : TypeEnv :=
  { outer with accum := inner.accum }

private def TypeEnv.reserveName (tenv : TypeEnv) (nm : String) : TypeEnv :=
  if tenv.accum.usedNames.contains nm then tenv
  else { tenv with accum := { tenv.accum with usedNames := nm :: tenv.accum.usedNames } }

private def TypeEnv.addSignedVar (tenv : TypeEnv) (nm : String) : TypeEnv :=
  if tenv.accum.signedVars.contains nm then tenv
  else { tenv with accum := { tenv.accum with signedVars := tenv.accum.signedVars ++ [nm] } }

private partial def allocUniqueFromList (base : String) (used : List String) (k : Nat := 0) : String :=
  let cand := if k == 0 then base else s!"{base}__{k}"
  if !used.contains cand then cand
  else allocUniqueFromList base used (k + 1)

private def TypeEnv.allocFreshIdent (tenv : TypeEnv) (base : String) : String × TypeEnv :=
  let id := tenv.accum.nextFreshId
  let fresh := allocUniqueFromList base tenv.accum.usedNames
  let acc' : ModAccum := {
    tenv.accum with
    nextFreshId := id + 1
    usedNames := fresh :: tenv.accum.usedNames
  }
  (fresh, { tenv with accum := acc' })

private def TypeEnv.allocScopedLocal (tenv : TypeEnv) (prefixTag srcName : String) : String × TypeEnv :=
  let id := tenv.accum.nextFreshId
  let (fresh, tenv1) := tenv.allocFreshIdent s!"__{prefixTag}_{id}__{srcName}"
  let tenv2 := { tenv1 with varRename := (srcName, fresh) :: tenv1.varRename.filter (·.1 != srcName) }
  (fresh, tenv2)

private def TypeEnv.resolveIdent (tenv : TypeEnv) (nm : String) : String :=
  (tenv.varRename.find? (·.1 == nm)).map (·.2) |>.getD nm

private def TypeEnv.findStruct? (tenv : TypeEnv) (nm : String) : Option StructDefInfo :=
  tenv.structs.find? (·.name == nm)

private def TypeEnv.findEnum? (tenv : TypeEnv) (nm : String) : Option (Nat × Bool) :=
  (tenv.enums.find? (·.1 == nm)).map fun (_, w, s) => (w, s)

private def TypeEnv.findTypeInfo? (tenv : TypeEnv) (nm : String) : Option (Nat × Bool) :=
  match tenv.findStruct? nm with
  | some sd => some (sd.width, sd.isSigned)
  | none => tenv.findEnum? nm

private def TypeEnv.findTypeWidth? (tenv : TypeEnv) (nm : String) : Option Nat :=
  (tenv.findTypeInfo? nm).map (·.1)

private def builtinIntegralTypeInfo? (nm : String) : Option (Nat × Bool) :=
  match nm with
  | "byte" => some (8, true)
  | "shortint" => some (16, true)
  | "int" | "integer" => some (32, true)
  | "longint" => some (64, true)
  | "time" => some (64, false)
  | "bit" | "logic" | "reg" => some (1, false)
  | _ => none

private def TypeEnv.resolveCastType? (tenv : TypeEnv) (nm : String) : Option (Nat × Bool) :=
  match builtinIntegralTypeInfo? nm with
  | some info => some info
  | none => tenv.findTypeInfo? nm

private def TypeEnv.isMemOrLocalArray (tenv : TypeEnv) (nm : String) : Bool :=
  tenv.memNames.contains nm ||
  tenv.accum.localMems.any (·.name == nm) ||
  tenv.accum.staticMems.any (·.name == nm)

private def parseSignedOptWithDefault (dflt : Bool) (st : PState) : Bool × PState :=
  if st.peek == .ident "signed" then (true, st.advance.2)
  else if st.peek == .ident "unsigned" then (false, st.advance.2)
  else (dflt, st)

private def parseSignedOpt (st : PState) : Bool × PState :=
  parseSignedOptWithDefault false st

private partial def checkExprIsConst (e : SVExpr) : Except String Unit := do
  match e with
  | .lit _ _ _ _ _ | .fillLit _ => pure ()
  | .ident nm => throw s!"non-constant identifier '{nm}' in constant expression"
  | .signedCast a | .unsignedCast a | .widthCast _ a | .unary _ a | .rep _ a =>
    checkExprIsConst a
  | .bitSel b _ | .slice b _ _ => checkExprIsConst b
  | .dynBitSel b i => do checkExprIsConst b; checkExprIsConst i
  | .concat es => for sub in es do checkExprIsConst sub
  | .bin _ l r => do checkExprIsConst l; checkExprIsConst r
  | .ternary c t f => do checkExprIsConst c; checkExprIsConst t; checkExprIsConst f

private def vec4ToLitExpr (w : Nat) (isSigned : Bool) (v : Vec4) : SVExpr :=
  let effW := Nat.max 1 w
  let vRes := Vec4.resizeUnsigned v effW
  let (vNat, zNat, xNat) := (List.range effW).foldl (fun (vn, zn, xn) idx =>
    match vRes.getD idx Bit4.BX with
    | Bit4.B0 => (vn, zn, xn)
    | Bit4.B1 => (vn ||| (1 <<< idx), zn, xn)
    | Bit4.BZ => (vn, zn ||| (1 <<< idx), xn)
    | Bit4.BX => (vn, zn, xn ||| (1 <<< idx))) (0, 0, 0)
  let hv := Nat.toDigits 16 vNat |>.asString
  let zv := if zNat == 0 then "0" else Nat.toDigits 16 zNat |>.asString
  let xv := if xNat == 0 then "0" else Nat.toDigits 16 xNat |>.asString
  .lit effW hv zv xv isSigned

private def evalConstVec4 (ctxW : Nat) (e : SVExpr) : Except String Vec4 := do
  checkExprIsConst e
  let sw := e.selfWidth (fun _ => 32)
  let w := Nat.max 1 (Nat.max ctxW sw)
  return e.eval4 (fun _ => 32) [] w

private def evalConstNatExpr (e : SVExpr) : Except String Nat := do
  let v ← evalConstVec4 (e.selfWidth (fun _ => 32)) e
  if e.isSignedExpr then
    match Vec4.toSignedInt? v with
    | some z =>
      if z < 0 then throw s!"negative constant ({z}) where non-negative integer is required"
      return z.toNat
    | none => throw "unknown (X/Z) value in integer constant expression"
  else
    match v.toNat? with
    | some n => return n
    | none => throw "unknown (X/Z) value in integer constant expression"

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
      let (e1, sAfter1) ← parseExpr tenv sOpen
      if sAfter1.peek == .sym ":" then
        let (e2, sAfter2) ← parseExpr tenv sAfter1.advance.2
        let sClose ← expectSym sAfter2 "]"
        let hi ← evalConstNatExpr e1
        let lo ← evalConstNatExpr e2
        expr := .slice expr hi lo
        curSt? := none
        s := sClose
      else
        let sClose ← expectSym sAfter1 "]"
        match expr with
        | .ident arrNm =>
          match tenv.structArrays.find? (·.1 == arrNm) with
          | some (_, stName, _) =>
            let idx1 ← evalConstNatExpr e1
            expr := .ident s!"{arrNm}[{idx1}]"
            curSt? := some stName
            s := sClose
          | none =>
            match evalConstNatExpr e1 with
            | .ok idx1 =>
              expr := .bitSel expr idx1
              curSt? := none
              s := sClose
            | .error _ =>
              expr := .dynBitSel expr e1
              curSt? := none
              s := sClose
        | _ =>
          match evalConstNatExpr e1 with
          | .ok idx1 =>
            expr := .bitSel expr idx1
            curSt? := none
            s := sClose
          | .error _ =>
            expr := .dynBitSel expr e1
            curSt? := none
            s := sClose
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
      let sOpen := sAfter.advance.2.advance.2
      let (e, s2) ← parseExpr tenv sOpen
      let s3 ← expectSym s2 ")"
      if nm == "signed" then
        return (.signedCast e, s3)
      else if nm == "unsigned" then
        return (.unsignedCast e, s3)
      else
        let some (tw, isSig) := tenv.resolveCastType? nm
          | throw s!"unresolved or unsupported cast type '{nm}'"
        let wc := SVExpr.widthCast (Nat.max 1 tw) e
        let casted := if isSig then SVExpr.signedCast wc else SVExpr.unsignedCast wc
        return (casted, s3)
    match tenv.varRename.find? (·.1 == nm) with
    | some (_, freshNm) => return (.ident freshNm, sAfter)
    | none =>
      match tenv.enumVals.find? (·.1 == nm) with
      | some (_, ev) => return (ev, sAfter)
      | none => return (.ident nm, sAfter)
  | .num w hv zv xv isSig => return (.lit w hv zv xv isSig, st.advance.2)
  | .sym "(" =>
    let (e, s1) ← parseExpr tenv st.advance.2
    let s2 ← expectSym s1 ")"
    return (e, s2)
  | .sym "{" =>
    let s1 := st.advance.2
    -- Distinguish `{N{expr}}` replication from `{e1, e2, ...}` concatenation
    let tryRep : Option (Except String (SVExpr × PState)) :=
      match parseExpr tenv s1 with
      | .ok (cntExpr, sLook) =>
        if sLook.peek == .sym "{" then
          some do
            let cnt ← evalConstNatExpr cntExpr
            let (inner, s2) ← parseExpr tenv sLook.advance.2
            let s3 ← expectSym s2 "}"
            let s4 ← expectSym s3 "}"
            return (.rep cnt inner, s4)
        else none
      | .error _ => none
    match tryRep with
    | some res => res
    | none => parseConcatRest tenv s1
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

private def parseRangeBounds? (tenv : TypeEnv) (st : PState) :
    Except String (Option (Nat × Nat) × PState) := do
  match st.peek with
  | .sym "[" =>
    let st1 := st.advance.2
    let (hiE, st2) ← parseExpr tenv st1
    let st3 ← expectSym st2 ":"
    let (loE, st4) ← parseExpr tenv st3
    let st5 ← expectSym st4 "]"
    let hi ← evalConstNatExpr hiE
    let lo ← evalConstNatExpr loE
    return (some (hi, lo), st5)
  | _ => return (none, st)

private def parseRange? (tenv : TypeEnv) (st : PState) : Except String (Nat × PState) := do
  let (b?, st') ← parseRangeBounds? tenv st
  match b? with
  | some (hi, lo) =>
    let w := if hi ≥ lo then hi - lo + 1 else lo - hi + 1
    return (w, st')
  | none => return (1, st')

private def parseTypedef (tenv : TypeEnv) (st : PState) : Except String (TypeEnv × PState) := do
  let s0 := st.advance.2 -- past 'typedef'
  match s0.peek with
  | .ident "struct" =>
    let mut s := s0.advance.2
    if s.peek == .ident "packed" then s := s.advance.2
    let (structSigned, sSign) := parseSignedOpt s
    s ← expectSym sSign "{"
    let mut rawMembers : List (String × Nat × Option String) := []
    while s.peek != .sym "}" && s.peek != .eof do
      match s.peek with
      | .ident mkw =>
        if mkw == "logic" || mkw == "bit" || mkw == "reg" then
          let (_, s1) := parseSignedOpt s.advance.2
          let (mw, s2) ← parseRange? tenv s1
          let (mname, s3) ← expectIdent s2
          s ← expectSym s3 ";"
          rawMembers := rawMembers ++ [(mname, mw, none)]
        else if let some (bw, _) := builtinIntegralTypeInfo? mkw then
          let (_, s1) := parseSignedOpt s.advance.2
          let (mname, s2) ← expectIdent s1
          s ← expectSym s2 ";"
          rawMembers := rawMembers ++ [(mname, bw, none)]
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
    let sd : StructDefInfo := {
      name := tname
      width := totalW
      isSigned := structSigned
      fields := fields
    }
    let tenv' := tenv.reserveName tname
    return ({ tenv' with structs := tenv'.structs.filter (·.name != tname) ++ [sd] }, s)
  | .ident "enum" =>
    let mut s := s0.advance.2
    let mut ew : Nat := 32
    let mut enumSigned : Bool := true
    match s.peek with
    | .ident "logic" | .ident "bit" | .ident "reg" =>
      s := s.advance.2
      let (isSig, s1) := parseSignedOpt s
      let (w, s2) ← parseRange? tenv s1
      ew := w
      enumSigned := isSig
      s := s2
    | .ident kw =>
      if let some (bw, defSig) := builtinIntegralTypeInfo? kw then
        if s.peekAt 1 != .sym "{" then
          s := s.advance.2
          let (isSig, s1) := parseSignedOptWithDefault defSig s
          ew := bw
          enumSigned := isSig
          s := s1
    | _ => pure ()
    s ← expectSym s "{"
    let mut nextVal? : Option Int := some 0
    let mut newEnumVals := tenv.enumVals
    let mut envCur := tenv
    while s.peek != .sym "}" && s.peek != .eof do
      let (ename, s1) ← expectIdent s
      envCur := envCur.reserveName ename
      if s1.peek == .sym "=" then
        let envForExpr := { envCur with enumVals := newEnumVals }
        let (eexpr, s2) ← parseExpr envForExpr s1.advance.2
        let rawV ← evalConstVec4 (Nat.max ew (eexpr.selfWidth (fun _ => 32))) eexpr
        let v := Vec4.resizeUnsigned rawV ew
        let litE := vec4ToLitExpr ew enumSigned v
        newEnumVals := (ename, litE) :: newEnumVals.filter (·.1 != ename)
        nextVal? :=
          if enumSigned then
            (Vec4.toSignedInt? v).map (· + 1)
          else
            v.toNat?.map fun u => Int.ofNat (u + 1)
        s := s2
      else
        let some z := nextVal?
          | throw s!"cannot auto-increment enum member '{ename}' after X/Z value"
        let inRange : Bool :=
          if enumSigned then
            let half : Int := Int.ofNat (1 <<< (ew - 1))
            (-half ≤ z) && (z < half)
          else
            (0 ≤ z) && (z < Int.ofNat (1 <<< ew))
        if !inRange then
          throw s!"auto-incremented enum member '{ename}' value ({z}) overflows {ew}-bit enum"
        let v := Vec4.ofSignedInt ew z
        let litE := vec4ToLitExpr ew enumSigned v
        newEnumVals := (ename, litE) :: newEnumVals.filter (·.1 != ename)
        nextVal? := some (z + 1)
        s := s1
      if s.peek == .sym "," then s := s.advance.2
    s ← expectSym s "}"
    let (tname, sName) ← expectIdent s
    s ← expectSym sName ";"
    envCur := envCur.reserveName tname
    return ({ envCur with
      enums := (tname, ew, enumSigned) :: envCur.enums.filter (·.1 != tname)
      enumVals := newEnumVals
    }, s)
  | other => throw s!"unsupported typedef in SV: {repr other}"

private def parseSingleParamType (tenv : TypeEnv) (st : PState) :
    Except String (Option Nat × Option Bool × PState) := do
  let mut s := st
  match s.peek with
  | .ident "type" =>
    throw "type parameters ('parameter type ...') are not supported"
  | .ident "logic" | .ident "bit" | .ident "reg" =>
    s := s.advance.2
    let (isSig, s1) := parseSignedOpt s
    let (w, s2) ← parseRange? tenv s1
    return (some w, some isSig, s2)
  | .ident kw =>
    if kw == "signed" || kw == "unsigned" then
      let (isSig, s1) := parseSignedOpt s
      let (b?, s2) ← parseRangeBounds? tenv s1
      let w? := b?.map fun (hi, lo) => if hi ≥ lo then hi - lo + 1 else lo - hi + 1
      return (w?, some isSig, s2)
    else if let some (bw, defSig) := builtinIntegralTypeInfo? kw then
      -- Only treat as type keyword if followed by signed/unsigned or parameter identifier
      if s.peekAt 1 != .sym "=" && s.peekAt 1 != .sym "," &&
         s.peekAt 1 != .sym ")" && s.peekAt 1 != .sym ";" then
        s := s.advance.2
        let (isSig, s1) := parseSignedOptWithDefault defSig s
        return (some bw, some isSig, s1)
      else
        return (none, none, s)
    else if let some (tw, tSig) := tenv.findTypeInfo? kw then
      if s.peekAt 1 != .sym "=" && s.peekAt 1 != .sym "," &&
         s.peekAt 1 != .sym ")" && s.peekAt 1 != .sym ";" then
        return (some tw, some tSig, s.advance.2)
      else
        return (none, none, s)
    else
      return (none, none, s)
  | .sym "[" =>
    let (w, s1) ← parseRange? tenv s
    return (some w, some false, s1)
  | _ => return (none, none, s)

private structure ParamOverride where
  name? : Option String
  expr : SVExpr

private def bindEvaluatedParam (tenv : TypeEnv) (pname : String)
    (declW? : Option Nat) (declSig? : Option Bool) (valExpr : SVExpr) :
    Except String TypeEnv := do
  let exprW := valExpr.selfWidth (fun _ => 32)
  let effW := Nat.max 1 (declW?.getD exprW)
  let effSig := declSig?.getD valExpr.isSignedExpr
  let rawV ← evalConstVec4 effW valExpr
  let litE := vec4ToLitExpr effW effSig (Vec4.resizeUnsigned rawV effW)
  let tenv1 := tenv.reserveName pname
  return { tenv1 with enumVals := (pname, litE) :: tenv1.enumVals.filter (·.1 != pname) }

private def parseModuleHeaderParams (modName : String) (tenv0 : TypeEnv)
    (overrides : List ParamOverride) (st : PState) :
    Except String (TypeEnv × PState) := do
  let hasNamedOv := overrides.any (·.name?.isSome)
  let hasPosOv := overrides.any (·.name?.isNone)
  if hasNamedOv && hasPosOv then
    throw s!"cannot mix positional and named parameter overrides on '{modName}'"
  let mut s ← expectSym st "("
  let mut tenv := tenv0
  let mut paramIdx : Nat := 0
  let mut declaredParamNames : List String := []
  let mut curIsLocal := false
  let mut curW? : Option Nat := none
  let mut curSig? : Option Bool := none

  if s.peek == .sym ")" then
    if !overrides.isEmpty then
      throw s!"module '{modName}' accepts 0 parameters, but overrides were supplied"
    return (tenv, s.advance.2)

  let mut more := true
  while more do
    if s.peek == .ident "parameter" || s.peek == .ident "localparam" then
      curIsLocal := (s.peek == .ident "localparam")
      s := s.advance.2
      let (w?, sig?, s1) ← parseSingleParamType tenv s
      curW? := w?
      curSig? := sig?
      s := s1
    else if paramIdx == 0 && declaredParamNames.isEmpty then
      let (w?, sig?, s1) ← parseSingleParamType tenv s
      curW? := w?
      curSig? := sig?
      s := s1

    let (pname, sAfterName) ← expectIdent s
    if sAfterName.peek == .sym "[" then
      throw s!"unpacked array parameter '{pname}' in module '{modName}' is not supported"
    let mut defExpr? : Option SVExpr := none
    if sAfterName.peek == .sym "=" then
      let (de, sAfterDef) ← parseExpr tenv sAfterName.advance.2
      defExpr? := some de
      s := sAfterDef
    else
      s := sAfterName

    let mut chosenExpr? : Option SVExpr := defExpr?
    if !curIsLocal then
      declaredParamNames := declaredParamNames ++ [pname]
      if hasPosOv then
        if h : paramIdx < overrides.length then
          chosenExpr? := some overrides[paramIdx].expr
      else if hasNamedOv then
        if let some ov := overrides.find? (·.name? == some pname) then
          chosenExpr? := some ov.expr
      paramIdx := paramIdx + 1
    else if defExpr?.isNone then
      throw s!"localparam '{pname}' in module '{modName}' requires a default value"

    let some valExpr := chosenExpr?
      | throw s!"parameter '{pname}' in module '{modName}' has no default or override value"
    tenv ← bindEvaluatedParam tenv pname curW? curSig? valExpr

    if s.peek == .sym "," then
      s := s.advance.2
    else
      more := false

  if hasPosOv && overrides.length > paramIdx then
    throw s!"too many positional parameter overrides ({overrides.length}) for module '{modName}' ({paramIdx} parameters)"
  if hasNamedOv then
    let mut seenOv : List String := []
    for ov in overrides do
      if let some onm := ov.name? then
        if seenOv.contains onm then
          throw s!"duplicate parameter override '.{onm}' on '{modName}'"
        seenOv := onm :: seenOv
        if !declaredParamNames.contains onm then
          throw s!"unknown or non-overridable parameter '.{onm}' on module '{modName}'"

  s ← expectSym s ")"
  return (tenv, s)

private def parseBodyParamDecl (tenv0 : TypeEnv) (st : PState) :
    Except String (TypeEnv × PState) := do
  let s0 := st.advance.2 -- past 'parameter' or 'localparam'
  let (w?, sig?, s1) ← parseSingleParamType tenv0 s0
  let mut tenv := tenv0
  let mut s := s1
  let mut more := true
  while more do
    let (pname, s2) ← expectIdent s
    if s2.peek == .sym "[" then
      throw s!"unpacked array parameter '{pname}' is not supported"
    let s3 ← expectSym s2 "="
    let (valE, s4) ← parseExpr tenv s3
    tenv ← bindEvaluatedParam tenv pname w? sig? valE
    s := s4
    if s.peek == .sym "," then s := s.advance.2 else more := false
  s ← expectSym s ";"
  return (tenv, s)

private def parseInstParamOverrides (tenv : TypeEnv) (st : PState) :
    Except String (List ParamOverride × PState) := do
  let mut s ← expectSym st "("
  let mut ovs : List ParamOverride := []
  while s.peek != .sym ")" && s.peek != .eof do
    if s.peek == .sym "." then
      let (pname, s1) ← expectIdent s.advance.2
      let s2 ← expectSym s1 "("
      if s2.peek == .sym ")" then
        throw s!"empty parameter override '.{pname}()' is not supported"
      let (pe, s3) ← parseExpr tenv s2
      let cv ← evalConstVec4 (pe.selfWidth (fun _ => 32)) pe
      let cLit := vec4ToLitExpr (Nat.max 1 cv.length) pe.isSignedExpr cv
      let s4 ← expectSym s3 ")"
      ovs := ovs ++ [{ name? := some pname, expr := cLit }]
      s := s4
    else
      let (pe, s1) ← parseExpr tenv s
      let cv ← evalConstVec4 (pe.selfWidth (fun _ => 32)) pe
      let cLit := vec4ToLitExpr (Nat.max 1 cv.length) pe.isSignedExpr cv
      ovs := ovs ++ [{ name? := none, expr := cLit }]
      s := s1
    if s.peek == .sym "," then s := s.advance.2
  s ← expectSym s ")"
  return (ovs, s)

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
  | .ident "automatic" | .ident "static"
  | .ident "int" | .ident "integer" | .ident "byte" | .ident "shortint" | .ident "longint" | .ident "time"
  | .ident "logic" | .ident "reg" | .ident "bit" | .ident "var" => true
  | .ident nm =>
    (tenv.findTypeWidth? nm).isSome &&
    (match st.peekAt 1 with
     | .ident "automatic" | .ident "static" => true
     | .ident nextId => nextId != ""
     | _ => false)
  | _ => false

private partial def parseLocalDeclInBlock (tenv : TypeEnv) (st : PState) :
    Except String (List SVStmt × TypeEnv × PState) := do
  let mut env := tenv
  let mut s := st
  let mut isAutomatic := false
  if s.peek == .ident "automatic" then
    isAutomatic := true
    s := s.advance.2
  else if s.peek == .ident "static" then
    isAutomatic := false
    s := s.advance.2

  let mut declW : Nat := 1
  let mut declSigned : Bool := false
  let mut declStruct? : Option String := none

  match s.peek with
  | .ident "var" | .ident "logic" | .ident "reg" | .ident "bit" =>
    if s.peek == .ident "var" then s := s.advance.2
    if s.peek == .ident "logic" || s.peek == .ident "reg" || s.peek == .ident "bit" then
      s := s.advance.2
    if s.peek == .ident "automatic" then
      isAutomatic := true
      s := s.advance.2
    else if s.peek == .ident "static" then
      isAutomatic := false
      s := s.advance.2
    let (isSig, s1) := parseSignedOpt s
    let (w, s2) ← parseRange? env s1
    declW := w
    declSigned := isSig
    s := s2
  | .ident kw =>
    if let some (bw, defSig) := builtinIntegralTypeInfo? kw then
      s := s.advance.2
      let (isSig, s1) := parseSignedOptWithDefault defSig s
      if s1.peek == .ident "automatic" then
        isAutomatic := true
        s := s1.advance.2
      else if s1.peek == .ident "static" then
        isAutomatic := false
        s := s1.advance.2
      else
        s := s1
      declW := bw
      declSigned := isSig
    else
      let some (tw, tSig) := env.findTypeInfo? kw
        | throw s!"unknown local variable type '{kw}'"
      declW := tw
      declSigned := tSig
      declStruct? := (env.findStruct? kw).map (·.name)
      s := s.advance.2
      if s.peek == .ident "automatic" then
        isAutomatic := true
        s := s.advance.2
      else if s.peek == .ident "static" then
        isAutomatic := false
        s := s.advance.2
  | other => throw s!"unexpected local declaration token: {repr other}"

  let mut execInits : List SVStmt := []
  let mut more := true
  while more do
    let (vname, s1) ← expectIdent s
    let envBeforeBind := env
    let (freshNm, env1) := env.allocScopedLocal "sv_loc" vname
    env := env1
    if declSigned then
      env := env.addSignedVar freshNm
    if let some stNm := declStruct? then
      env := { env with varStruct := (freshNm, stNm) :: env.varStruct }

    if s1.peek == .sym "[" then
      let (depth, s2) ← parseRange? env s1
      if isAutomatic then
        env := {
          env with
          memNames := freshNm :: env.memNames
          accum := { env.accum with localMems := env.accum.localMems ++ [{ name := freshNm, depth := depth, width := declW }] }
        }
      else
        env := {
          env with
          memNames := freshNm :: env.memNames
          accum := { env.accum with staticMems := env.accum.staticMems ++ [{ name := freshNm, depth := depth, width := declW }] }
        }
      s := s2
    else
      if isAutomatic then
        env := {
          env with
          accum := { env.accum with localVars := env.accum.localVars ++ [{ name := freshNm, width := declW }] }
        }
      else
        env := {
          env with
          accum := { env.accum with staticRegs := env.accum.staticRegs ++ [{ name := freshNm, width := declW }] }
        }
      if s1.peek == .sym "=" then
        let (ie, s2) ← parseExpr envBeforeBind s1.advance.2
        if isAutomatic then
          execInits := execInits ++ [.regBlock freshNm ie]
        else
          env := {
            env with
            accum := {
              env.accum with
              staticInits := env.accum.staticInits ++ [.regBlock freshNm ie]
              staticInitVars := env.accum.staticInitVars ++ [freshNm]
            }
          }
        s := s2
      else
        s := s1
    if s.peek == .sym "," then s := s.advance.2 else more := false

  s ← expectSym s ";"
  return (execInits, env, s)

private partial def parseAssignNoSemi (tenv : TypeEnv) (st : PState) :
    Except String (SVStmt × PState) := do
  if st.peek == .sym "++" || st.peek == .sym "--" then
    let isInc := (st.peek == .sym "++")
    let (rawTarget, s1) ← expectIdent st.advance.2
    let target := tenv.resolveIdent rawTarget
    let op := if isInc then "+" else "-"
    return (.regBlock target (.bin op (.ident target) (.lit 32 "1" "0" "0" true)), s1)
  let (rawTarget, s1) ← expectIdent st
  let target := tenv.resolveIdent rawTarget
  match s1.peek with
  | .sym "=" =>
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target rhs, s2)
  | .sym "|=" =>
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target (.bin "|" (.ident target) rhs), s2)
  | .sym "+=" =>
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target (.bin "+" (.ident target) rhs), s2)
  | .sym "-=" =>
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target (.bin "-" (.ident target) rhs), s2)
  | .sym "&=" =>
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target (.bin "&" (.ident target) rhs), s2)
  | .sym "^=" =>
    let (rhs, s2) ← parseExpr tenv s1.advance.2
    return (.regBlock target (.bin "^" (.ident target) rhs), s2)
  | .sym "++" =>
    return (.regBlock target (.bin "+" (.ident target) (.lit 32 "1" "0" "0" true)), s1.advance.2)
  | .sym "--" =>
    return (.regBlock target (.bin "-" (.ident target) (.lit 32 "1" "0" "0" true)), s1.advance.2)
  | _ =>
    throw s!"expected assignment operator in loop step for '{rawTarget}'"

private partial def parseStmt (tenv : TypeEnv) (st : PState) :
    Except String (SVStmt × TypeEnv × PState) := do
  if st.peek == .ident "typedef" then
    let (env', s') ← parseTypedef tenv st
    return (.noop, env', s')
  if st.peek == .ident "localparam" || st.peek == .ident "parameter" then
    let (env', s') ← parseBodyParamDecl tenv st
    return (.noop, env', s')
  if isLocalDeclLead tenv st then
    let (inits, env', s') ← parseLocalDeclInBlock tenv st
    match inits with
    | [] => return (.noop, env', s')
    | [one] => return (one, env', s')
    | many => return (.block many, env', s')
  match st.peek with
  | .sym ";" => return (.noop, tenv, st.advance.2)
  | .sym "++" | .sym "--" =>
    let (stepSt, s1) ← parseAssignNoSemi tenv st
    let s2 ← expectSym s1 ";"
    return (stepSt, tenv, s2)
  | .ident "begin" =>
    let outerEnv := tenv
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
    | .ident "end" =>
      return (.block items, outerEnv.restoreLexical env, s.advance.2)
    | _ => throw "expected 'end' to close SV 'begin' block"
  | .ident "if" =>
    let outerEnv := tenv
    let s1 ← expectSym st.advance.2 "("
    let (cond, s2) ← parseExpr tenv s1
    let s3 ← expectSym s2 ")"
    let (tStmt, env1, s4) ← parseStmt outerEnv s3
    let envAfterT := outerEnv.restoreLexical env1
    if s4.peek == .ident "else" then
      let (fStmt, env2, s5) ← parseStmt envAfterT s4.advance.2
      return (.ifElse cond tStmt (some fStmt), outerEnv.restoreLexical env2, s5)
    else
      return (.ifElse cond tStmt none, envAfterT, s4)
  | .ident "case" | .ident "casez" | .ident "casex" | .ident "unique" | .ident "priority" =>
    let outerEnv := tenv
    let mut s0 := st
    if s0.peek == .ident "unique" || s0.peek == .ident "priority" then
      s0 := s0.advance.2
    let (ckw, sAfterCase) ← expectIdent s0
    if ckw != "case" then
      throw s!"unsupported case statement variant '{ckw}' (only 2-state/exact 'case' is supported)"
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
        env := outerEnv.restoreLexical env'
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
        env := outerEnv.restoreLexical env'
        arms := arms ++ [(vals, as)]
        s := s'
    match s.peek with
    | .ident "endcase" =>
      let sEnd := s.advance.2
      let folded := arms.foldr (fun (vals, body) accOpt =>
        let cond := match vals.map (fun v => SVExpr.bin "===" selExpr v) with
          | [] => SVExpr.lit 1 "0" "0" "0" false
          | hd :: tl => tl.foldl (fun c x => SVExpr.bin "||" c x) hd
        some (SVStmt.ifElse cond body accOpt)) defStmt?
      return (folded.getD .noop, outerEnv.restoreLexical env, sEnd)
    | _ => throw "expected 'endcase'"
  | .ident "for" =>
    let outerEnv := tenv
    let mut env := tenv
    let mut s ← expectSym st.advance.2 "("
    let mut loopVarName := ""
    let mut initE : SVExpr := .lit 32 "0" "0" "0" true
    if isLocalDeclLead env s then
      if s.peek == .ident "automatic" || s.peek == .ident "static" then
        s := s.advance.2
      let mut lw : Nat := 32
      let mut lSig : Bool := true
      match s.peek with
      | .ident "var" | .ident "logic" | .ident "reg" | .ident "bit" =>
        if s.peek == .ident "var" then s := s.advance.2
        if s.peek == .ident "logic" || s.peek == .ident "reg" || s.peek == .ident "bit" then
          s := s.advance.2
        let (isSig, s1) := parseSignedOpt s
        let (w, s2) ← parseRange? env s1
        lw := w
        lSig := isSig
        s := s2
      | .ident kw =>
        if let some (bw, defSig) := builtinIntegralTypeInfo? kw then
          s := s.advance.2
          let (isSig, s1) := parseSignedOptWithDefault defSig s
          lw := bw
          lSig := isSig
          s := s1
        else
          let some (tw, tSig) := env.findTypeInfo? kw
            | throw s!"unknown for-loop variable type '{kw}'"
          lw := tw
          lSig := tSig
          s := s.advance.2
      | other => throw s!"unexpected token in for-loop declaration: {repr other}"
      let (rawVn, s1) ← expectIdent s
      let s2 ← expectSym s1 "="
      let (ie, s3) ← parseExpr outerEnv s2
      let (freshVn, env1) := env.allocScopedLocal "sv_for" rawVn
      env := env1
      if lSig then env := env.addSignedVar freshVn
      env := {
        env with
        accum := { env.accum with localVars := env.accum.localVars ++ [{ name := freshVn, width := lw }] }
      }
      loopVarName := freshVn
      initE := ie
      s := s3
    else
      let (rawVn, s1) ← expectIdent s
      let s2 ← expectSym s1 "="
      let (ie, s3) ← parseExpr env s2
      loopVarName := env.resolveIdent rawVn
      initE := ie
      s := s3
    let s4 ← expectSym s ";"
    let (condE, s5) ← parseExpr env s4
    let s6 ← expectSym s5 ";"
    let (stepSt, s7) ← parseAssignNoSemi env s6
    let s8 ← expectSym s7 ")"
    let (bodySt, env', s9) ← parseStmt env s8
    return (.forLoop loopVarName initE condE stepSt bodySt, outerEnv.restoreLexical env', s9)
  | .ident rawTarget =>
    let s1 := st.advance.2
    if rawTarget.startsWith "$" then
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
    let target := tenv.resolveIdent rawTarget
    let (effTarget, startSt?, sAfterArr) ←
      match tenv.structArrays.find? (·.1 == target) with
      | some (_, stNm, _) =>
        if s1.peek == .sym "[" then
          let (idxE, sIdx) ← parseExpr tenv s1.advance.2
          let idx ← evalConstNatExpr idxE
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
        let (e2, sAfterLo) ← parseExpr tenv sAfterE1.advance.2
        let hi ← evalConstNatExpr e1
        let lo ← evalConstNatExpr e2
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
        else if s3.peek == .sym "<=" then
          let idx ← evalConstNatExpr e1
          let (rhs, s4) ← parseExpr tenv s3.advance.2
          let s5 ← expectSym s4 ";"
          return (.nonblockSlice effTarget idx idx rhs, tenv, s5)
        else
          throw s!"expected '=' or '<=' after bit-select on '{effTarget}'"
    else if sAfterArr.peek == .sym "<=" then
      let (rhs, s2) ← parseExpr tenv sAfterArr.advance.2
      let s3 ← expectSym s2 ";"
      return (.nonblock effTarget rhs, tenv, s3)
    else if sAfterArr.peek == .sym "=" then
      let (rhs, s2) ← parseExpr tenv sAfterArr.advance.2
      let s3 ← expectSym s2 ";"
      return (.regBlock effTarget rhs, tenv, s3)
    else if sAfterArr.peek == .sym "|=" || sAfterArr.peek == .sym "+=" ||
            sAfterArr.peek == .sym "-=" || sAfterArr.peek == .sym "&=" ||
            sAfterArr.peek == .sym "^=" then
      let op := match sAfterArr.peek with
        | .sym "+=" => "+"
        | .sym "-=" => "-"
        | .sym "&=" => "&"
        | .sym "^=" => "^"
        | _ => "|"
      let (rhs, s2) ← parseExpr tenv sAfterArr.advance.2
      let s3 ← expectSym s2 ";"
      return (.regBlock effTarget (.bin op (.ident effTarget) rhs), tenv, s3)
    else if sAfterArr.peek == .sym "++" || sAfterArr.peek == .sym "--" then
      let op := if sAfterArr.peek == .sym "++" then "+" else "-"
      let s3 ← expectSym sAfterArr.advance.2 ";"
      return (.regBlock effTarget (.bin op (.ident effTarget) (.lit 32 "1" "0" "0" true)), tenv, s3)
    else
      throw s!"expected '<=' or '=' in SV statement for '{rawTarget}'"
  | other => throw s!"unexpected token in SV statement: {repr other}"

private partial def parseSensList (tenv : TypeEnv) (st : PState) :
    Except String (List SVSens × PState) := do
  let mut s ← expectSym st "@"
  if s.peek == .sym "*" then
    return ([], s.advance.2)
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

private inductive InstPortConn where
  | named (portName : String) (expr? : Option SVExpr)
  | positional (expr? : Option SVExpr)

private partial def parseInstPortConns (tenv : TypeEnv) (st : PState) :
    Except String (List InstPortConn × PState) := do
  let mut s ← expectSym st "("
  let mut conns : List InstPortConn := []
  if s.peek == .sym ")" then
    return ([], s.advance.2)
  let mut more := true
  while more do
    if s.peek == .sym "." then
      let (pname, s1) ← expectIdent s.advance.2
      let s2 ← expectSym s1 "("
      if s2.peek == .sym ")" then
        conns := conns ++ [.named pname none]
        s := s2.advance.2
      else
        let (ce, s3) ← parseExpr tenv s2
        let s4 ← expectSym s3 ")"
        conns := conns ++ [.named pname (some ce)]
        s := s4
    else if s.peek == .sym "," || s.peek == .sym ")" then
      conns := conns ++ [.positional none]
    else
      let (ce, s1) ← parseExpr tenv s
      conns := conns ++ [.positional (some ce)]
      s := s1
    if s.peek == .sym "," then
      s := s.advance.2
    else
      more := false
  s ← expectSym s ")"
  let hasNamed := conns.any fun | .named _ _ => true | _ => false
  let hasPos := conns.any fun | .positional _ => true | _ => false
  if hasNamed && hasPos then
    throw "cannot mix positional and named port connections in module instantiation"
  return (conns, s)

private structure ParsedModInfo where
  mod : SVModule
  portDefaults : List (String × SVExpr)
  startPos : Nat
  baseGlobalTenv : TypeEnv

private partial def flattenOutputConcatIdents (e : SVExpr) : Option (List String) :=
  match e with
  | .ident nm => some [nm]
  | .concat es =>
    if es.isEmpty then none
    else
      es.foldr (fun sub acc? =>
        match flattenOutputConcatIdents sub, acc? with
        | some xs, some ys => some (xs ++ ys)
        | _, _ => none) (some [])
  | _ => none

private partial def parseSingleModule (toks : Array SVTok) (globalTenv : TypeEnv)
    (knownMods : List ParsedModInfo) (paramOverrides : List ParamOverride)
    (st0 : PState) : Except String (ParsedModInfo × PState) := do
  let startPos := st0.pos
  let (kw, st1) ← expectIdent st0
  if kw != "module" then
    throw s!"expected 'module', got '{kw}'"
  let (modName, st2) ← expectIdent st1
  let mut tenv := globalTenv.reserveName modName
  let mut s := st2
  if s.peek == .sym "#" then
    let (tenvP, sP) ← parseModuleHeaderParams modName tenv paramOverrides s.advance.2
    tenv := tenvP
    s := sP
  else if !paramOverrides.isEmpty then
    throw s!"module '{modName}' is not parameterized, but parameter overrides were supplied"

  let mut ports : List SVPort := []
  let mut portDefaults : List (String × SVExpr) := []
  if s.peek == .sym "(" then
    s := s.advance.2
    let mut curDir := "input"
    let mut curW := 1
    let mut curSigned := false
    let mut curStruct? : Option String := none
    while s.peek != .sym ")" && s.peek != .eof do
      match s.peek with
      | .ident nm =>
        if nm == "input" || nm == "output" || nm == "inout" then
          curDir := nm
          curStruct? := none
          curSigned := false
          s := s.advance.2
          if s.peek == .ident "var" then s := s.advance.2
          if s.peek == .ident "logic" || s.peek == .ident "wire" ||
             s.peek == .ident "reg" || s.peek == .ident "bit" then
            s := s.advance.2
            let (isSig, sSign) := parseSignedOpt s
            curSigned := isSig
            s := sSign
            let (w, s') ← parseRange? tenv s
            curW := w
            s := s'
          else
            match s.peek with
            | .ident maybeTy =>
              if maybeTy == "signed" || maybeTy == "unsigned" then
                let (isSig, sSign) := parseSignedOpt s
                curSigned := isSig
                let (w, s') ← parseRange? tenv sSign
                curW := w
                s := s'
              else if let some (bw, defSig) := builtinIntegralTypeInfo? maybeTy then
                if s.peekAt 1 != .sym "," && s.peekAt 1 != .sym ")" && s.peekAt 1 != .sym "=" then
                  s := s.advance.2
                  let (isSig, sSign) := parseSignedOptWithDefault defSig s
                  curW := bw
                  curSigned := isSig
                  s := sSign
                else
                  curW := 1
              else if let some (tw, tSig) := tenv.findTypeInfo? maybeTy then
                if s.peekAt 1 != .sym "," && s.peekAt 1 != .sym ")" && s.peekAt 1 != .sym "=" then
                  curW := tw
                  curSigned := tSig
                  curStruct? := (tenv.findStruct? maybeTy).map (·.name)
                  s := s.advance.2
                else
                  curW := 1
              else
                curW := 1
            | _ =>
              let (w, s') ← parseRange? tenv s
              curW := w
              s := s'
          let (pname, sAfterP) ← expectIdent s
          tenv := tenv.reserveName pname
          if curSigned then tenv := tenv.addSignedVar pname
          ports := ports ++ [{ name := pname, dir := curDir, width := curW }]
          if let some stNm := curStruct? then
            tenv := { tenv with varStruct := (pname, stNm) :: tenv.varStruct }
          if sAfterP.peek == .sym "=" then
            if curDir != "input" then
              throw s!"default port value is only valid on input ports, got {curDir} '{pname}'"
            let (defE, sAfterDef) ← parseExpr tenv sAfterP.advance.2
            let cv ← evalConstVec4 curW defE
            portDefaults := (pname, vec4ToLitExpr curW curSigned cv) :: portDefaults
            s := sAfterDef
          else
            s := sAfterP
        else
          s := s.advance.2
          tenv := tenv.reserveName nm
          if curSigned then tenv := tenv.addSignedVar nm
          ports := ports ++ [{ name := nm, dir := curDir, width := curW }]
          if let some stNm := curStruct? then
            tenv := { tenv with varStruct := (nm, stNm) :: tenv.varStruct }
          if s.peek == .sym "=" then
            if curDir != "input" then
              throw s!"default port value is only valid on input ports, got {curDir} '{nm}'"
            let (defE, sAfterDef) ← parseExpr tenv s.advance.2
            let cv ← evalConstVec4 curW defE
            portDefaults := (nm, vec4ToLitExpr curW curSigned cv) :: portDefaults
            s := sAfterDef
      | .sym "," => s := s.advance.2
      | other => throw s!"unexpected token in SV port list: {repr other}"
    s ← expectSym s ")"
  s ← expectSym s ";"

  let mut wires : List SVWireDecl := []
  let mut regs : List SVRegDecl := []
  let mut mems : List SVMemDecl := []
  let mut assigns : List SVContAssign := []
  let mut alwaysBlocks : List SVAlways := []
  let mut userInitialBlocks : List SVStmt := []

  let findParentSignalWidth? (portsL : List SVPort) (wiresL : List SVWireDecl)
      (regsL : List SVRegDecl) (nm : String) : Option Nat :=
    match portsL.find? (·.name == nm) with
    | some p => some p.width
    | none =>
      match wiresL.find? (·.name == nm) with
      | some w => some w.width
      | none => (regsL.find? (·.name == nm)).map (·.width)

  while s.peek != .ident "endmodule" && s.peek != .eof do
    match s.peek with
    | .ident "typedef" =>
      let (tenv', s') ← parseTypedef tenv s
      tenv := tenv'
      s := s'
    | .ident "parameter" | .ident "localparam" =>
      let (tenv', s') ← parseBodyParamDecl tenv s
      tenv := tenv'
      s := s'
    | .ident "wire" =>
      s := s.advance.2
      if s.peek == .ident "logic" then s := s.advance.2
      let (isSig, sSign) := parseSignedOpt s
      s := sSign
      let mut w : Nat := 1
      let mut wireSigned := isSig
      let mut wireStruct? : Option String := none
      match s.peek with
      | .ident maybeTy =>
        match tenv.findTypeInfo? maybeTy with
        | some (tw, tSig) =>
          if s.peekAt 1 != .sym "=" && s.peekAt 1 != .sym "," && s.peekAt 1 != .sym ";" then
            w := tw
            wireSigned := wireSigned || tSig
            wireStruct? := (tenv.findStruct? maybeTy).map (·.name)
            s := s.advance.2
        | none => pure ()
      | _ =>
        let (rw, s1) ← parseRange? tenv s
        w := rw
        s := s1
      let mut more := true
      while more do
        let (wname, s2) ← expectIdent s
        tenv := tenv.reserveName wname
        if wireSigned then tenv := tenv.addSignedVar wname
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
    | .ident "var" | .ident "reg" | .ident "logic" | .ident "bit"
    | .ident "int" | .ident "integer" | .ident "byte" | .ident "shortint" | .ident "longint" | .ident "time" =>
      let mut declW : Nat := 1
      let mut declSigned : Bool := false
      match s.peek with
      | .ident "var" | .ident "reg" | .ident "logic" | .ident "bit" =>
        if s.peek == .ident "var" then s := s.advance.2
        if s.peek == .ident "logic" || s.peek == .ident "reg" || s.peek == .ident "bit" then
          s := s.advance.2
        let (isSig, sSign) := parseSignedOpt s
        let (rw, s1) ← parseRange? tenv sSign
        declW := rw
        declSigned := isSig
        s := s1
      | .ident kw =>
        let (bw, defSig) := (builtinIntegralTypeInfo? kw).getD (32, true)
        s := s.advance.2
        let (isSig, sSign) := parseSignedOptWithDefault defSig s
        declW := bw
        declSigned := isSig
        s := sSign
      | _ => pure ()
      let mut more := true
      while more do
        let (rname, s2) ← expectIdent s
        tenv := tenv.reserveName rname
        if declSigned then
          tenv := tenv.addSignedVar rname
        if s2.peek == .sym "[" then
          let (depth, s3) ← parseRange? tenv s2
          mems := mems ++ [{ name := rname, depth := depth, width := declW }]
          tenv := { tenv with memNames := tenv.memNames ++ [rname] }
          s := s3
        else
          regs := regs ++ [{ name := rname, width := declW }]
          if s2.peek == .sym "=" then
            let (initE, s3) ← parseExpr tenv s2.advance.2
            tenv := {
              tenv with
              accum := { tenv.accum with staticInits := tenv.accum.staticInits ++ [.regBlock rname initE] }
            }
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
      tenv := tenv.restoreLexical tenv'
      alwaysBlocks := alwaysBlocks ++ [{ sens := sens, body := body }]
      s := s2
    | .ident "always_comb" =>
      let (body, tenv', s1) ← parseStmt tenv s.advance.2
      tenv := tenv.restoreLexical tenv'
      alwaysBlocks := alwaysBlocks ++ [{ sens := [], body := body }]
      s := s1
    | .ident "initial" =>
      let (ist, tenv', s1) ← parseStmt tenv s.advance.2
      tenv := tenv.restoreLexical tenv'
      userInitialBlocks := userInitialBlocks ++ [ist]
      s := s1
    | .sym ";" => s := s.advance.2
    | .ident tokName =>
      match tenv.findTypeInfo? tokName with
      | some (tw, tSig) =>
        let isStruct := (tenv.findStruct? tokName).isSome
        s := s.advance.2
        let mut more := true
        while more do
          let (vname, s2) ← expectIdent s
          tenv := tenv.reserveName vname
          if tSig then tenv := tenv.addSignedVar vname
          if s2.peek == .sym "[" then
            let (depth, s3) ← parseRange? tenv s2
            if isStruct then
              tenv := { tenv with structArrays := (vname, tokName, depth) :: tenv.structArrays }
              for k in List.range depth do
                let elemNm := s!"{vname}[{k}]"
                tenv := tenv.reserveName elemNm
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
            if s2.peek == .sym "=" then
              let (initE, s3) ← parseExpr tenv s2.advance.2
              tenv := {
                tenv with
                accum := { tenv.accum with staticInits := tenv.accum.staticInits ++ [.regBlock vname initE] }
              }
              s := s3
            else
              s := s2
          if s.peek == .sym "," then s := s.advance.2
          else more := false
        s ← expectSym s ";"
      | none =>
        -- Module instantiation: ModType [#(...)] instName ( .p(e) | e, ... );
        let mut cur := s.advance.2
        let mut instParamOvs : List ParamOverride := []
        if cur.peek == .sym "#" then
          let (ovs, curAfterP) ← parseInstParamOverrides tenv cur.advance.2
          instParamOvs := ovs
          cur := curAfterP
        let (instName, cur1) ← expectIdent cur
        tenv := tenv.reserveName instName
        let (conns, cur2) ← parseInstPortConns tenv cur1
        s ← expectSym cur2 ";"

        let childInfo? : Option ParsedModInfo ←
          match knownMods.find? (·.mod.name == tokName) with
          | some baseInfo =>
            if instParamOvs.isEmpty then
              pure (some baseInfo)
            else
              let (specInfo, _) ← parseSingleModule toks baseInfo.baseGlobalTenv
                knownMods instParamOvs { toks := toks, pos := baseInfo.startPos }
              pure (some specInfo)
          | none =>
            if !instParamOvs.isEmpty then
              throw s!"cannot elaborate parameterized instantiation of unknown module '{tokName}'"
            if conns.any (fun | .positional _ => true | _ => false) then
              throw s!"cannot resolve positional port connections for unknown module '{tokName}'"
            pure none

        if let some childInfo := childInfo? then
          let childMod := childInfo.mod
          let isPositional := conns.any fun | .positional _ => true | _ => false
          if isPositional then
            if conns.length > childMod.ports.length then
              throw s!"too many positional port connections ({conns.length}) for module '{tokName}' ({childMod.ports.length} ports)"
          else
            let mut seenPorts : List String := []
            for c in conns do
              if let .named pn _ := c then
                if seenPorts.contains pn then
                  throw s!"duplicate port connection '.{pn}' on instance '{instName}'"
                seenPorts := pn :: seenPorts
                if !(childMod.ports.any (·.name == pn)) then
                  throw s!"unknown port '.{pn}' on module '{tokName}'"

          let mut childMap : List (String × String) := []
          let mut idx : Nat := 0
          for cp in childMod.ports do
            let conn? : Option SVExpr :=
              if isPositional then
                if h : idx < conns.length then
                  match conns[idx] with
                  | .positional e? => e?
                  | .named _ e? => e?
                else none
              else
                match conns.find? (fun | .named pn _ => pn == cp.name | .positional _ => false) with
                | some (.named _ e?) => e?
                | some (.positional e?) => e?
                | none => none
            idx := idx + 1

            let cpIsSigned := childMod.signedVars.contains cp.name
            if cp.dir == "inout" then
              match conn? with
              | none =>
                let (pNm, tenv1) := tenv.allocFreshIdent s!"{instName}__port__{cp.name}"
                tenv := if cpIsSigned then tenv1.addSignedVar pNm else tenv1
                wires := wires ++ [{ name := pNm, width := cp.width, initExpr? := none }]
                childMap := (cp.name, pNm) :: childMap
              | some (.ident parentNet) =>
                childMap := (cp.name, parentNet) :: childMap
              | some _ =>
                throw s!"unsupported non-identifier inout port connection on '{instName}.{cp.name}'"
            else if cp.dir == "input" then
              let (pNm, tenv1) := tenv.allocFreshIdent s!"{instName}__port__{cp.name}"
              tenv := if cpIsSigned then tenv1.addSignedVar pNm else tenv1
              wires := wires ++ [{ name := pNm, width := cp.width, initExpr? := none }]
              match conn? with
              | some rhs =>
                assigns := assigns ++ [{ target := pNm, expr := rhs }]
              | none =>
                if let some (_, defE) := childInfo.portDefaults.find? (·.1 == cp.name) then
                  assigns := assigns ++ [{ target := pNm, expr := defE }]
              childMap := (cp.name, pNm) :: childMap
            else
              let (pNm, tenv1) := tenv.allocFreshIdent s!"{instName}__port__{cp.name}"
              tenv := if cpIsSigned then tenv1.addSignedVar pNm else tenv1
              regs := regs ++ [{ name := pNm, width := cp.width }]
              childMap := (cp.name, pNm) :: childMap
              match conn? with
              | none => pure ()
              | some (.ident parentNet) =>
                if (findParentSignalWidth? ports wires regs parentNet).isNone then
                  throw s!"undeclared output connection target '{parentNet}' on '{instName}.{cp.name}'"
                assigns := assigns ++ [{ target := parentNet, expr := .ident pNm }]
              | some (.concat elems) =>
                let some destNames := flattenOutputConcatIdents (.concat elems)
                  | throw s!"unsupported concatenation element in output port connection on '{instName}.{cp.name}'"
                let mut destWidths : List (String × Nat) := []
                for dn in destNames do
                  let some dw := findParentSignalWidth? ports wires regs dn
                    | throw s!"undeclared output connection target '{dn}' on '{instName}.{cp.name}'"
                  destWidths := destWidths ++ [(dn, dw)]
                let totalDestW := destWidths.foldl (fun acc (_, dw) => acc + dw) 0
                let (catNm, tenv2) := tenv.allocFreshIdent s!"{instName}__outcat__{cp.name}"
                tenv := tenv2
                wires := wires ++ [{ name := catNm, width := totalDestW, initExpr? := some (.ident pNm) }]
                let mut rem := totalDestW
                for (dn, dw) in destWidths do
                  let lsb := rem - dw
                  let msb := lsb + dw - 1
                  rem := lsb
                  let sliceE :=
                    if dw == 1 then SVExpr.bitSel (.ident catNm) lsb
                    else SVExpr.slice (.ident catNm) msb lsb
                  assigns := assigns ++ [{ target := dn, expr := sliceE }]
              | some _ =>
                throw s!"unsupported non-identifier output port connection on '{instName}.{cp.name}'"

          for cw in childMod.wires do
            if !(childMap.any (·.1 == cw.name)) then
              let (freshW, tenv1) := tenv.allocFreshIdent s!"{instName}__{cw.name}"
              tenv := tenv1
              childMap := (cw.name, freshW) :: childMap
          for cr in childMod.regs do
            if !(childMap.any (·.1 == cr.name)) then
              let (freshR, tenv1) := tenv.allocFreshIdent s!"{instName}__{cr.name}"
              tenv := tenv1
              childMap := (cr.name, freshR) :: childMap
          for cm in childMod.mems do
            if !(childMap.any (·.1 == cm.name)) then
              let (freshM, tenv1) := tenv.allocFreshIdent s!"{instName}__{cm.name}"
              tenv := tenv1
              childMap := (cm.name, freshM) :: childMap
          for clm in childMod.localMems do
            if !(childMap.any (·.1 == clm.name)) then
              let (freshLM, tenv1) := tenv.allocFreshIdent s!"{instName}__{clm.name}"
              tenv := tenv1
              childMap := (clm.name, freshLM) :: childMap
          for clv in childMod.localVars do
            if !(childMap.any (·.1 == clv.name)) then
              let (freshLV, tenv1) := tenv.allocFreshIdent s!"{instName}__{clv.name}"
              tenv := tenv1
              childMap := (clv.name, freshLV) :: childMap

          let ren (nm : String) : String :=
            (childMap.find? (·.1 == nm)).map (·.2) |>.getD s!"{instName}__{nm}"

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
            tenv := {
              tenv with
              accum := { tenv.accum with localMems := tenv.accum.localMems ++ [{ name := rnm, depth := clm.depth, width := clm.width }] }
            }
          for clv in childMod.localVars do
            tenv := {
              tenv with
              accum := { tenv.accum with localVars := tenv.accum.localVars ++ [{ name := ren clv.name, width := clv.width }] }
            }
          for csiv in childMod.staticInitVars do
            tenv := {
              tenv with
              accum := { tenv.accum with staticInitVars := tenv.accum.staticInitVars ++ [ren csiv] }
            }
          for csv in childMod.signedVars do
            tenv := tenv.addSignedVar (ren csv)
          for ca in childMod.assigns do
            assigns := assigns ++ [{ target := ren ca.target, expr := ca.expr.renameIdents ren }]
          for cab in childMod.alwaysBlocks do
            let rsens := cab.sens.map fun sn => { sn with sig := sn.sig.renameIdents ren }
            alwaysBlocks := alwaysBlocks ++ [{ sens := rsens, body := cab.body.renameIdents ren }]
          for cib in childMod.initialBlocks do
            userInitialBlocks := userInitialBlocks ++ [cib.renameIdents ren]
    | other => throw s!"unexpected token in SV module body: {repr other}"

  let (endKw, sEnd) ← expectIdent s
  if endKw != "endmodule" then
    throw s!"expected 'endmodule', got '{endKw}'"
  let builtMod : SVModule := {
    name := modName
    ports := ports
    wires := wires
    regs := regs ++ tenv.accum.staticRegs
    mems := mems ++ tenv.accum.staticMems
    localMems := tenv.accum.localMems
    localVars := tenv.accum.localVars
    staticInitVars := tenv.accum.staticInitVars
    signedVars := tenv.accum.signedVars
    assigns := assigns
    alwaysBlocks := alwaysBlocks
    initialBlocks := tenv.accum.staticInits ++ userInitialBlocks
  }
  return ({
    mod := builtMod
    portDefaults := portDefaults
    startPos := startPos
    baseGlobalTenv := globalTenv
  }, sEnd)

partial def parseSVModules (src : String) : Except String (List SVModule) := do
  let toks ← tokenizeSV src
  let mut st : PState := { toks := toks, pos := 0 }
  let mut globalTenv : TypeEnv := {}
  let mut parsedInfos : List ParsedModInfo := []

  while st.peek != .eof do
    if st.peek == .ident "typedef" then
      let (gt', st') ← parseTypedef globalTenv st
      globalTenv := gt'
      st := st'
    else
      let (info, st') ← parseSingleModule toks globalTenv parsedInfos [] st
      parsedInfos := parsedInfos ++ [info]
      st := st'

  return parsedInfos.map (·.mod)

end NSX.SVParser
