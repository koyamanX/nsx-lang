-- SPDX-License-Identifier: Apache-2.0
import NSX.FourState
import NSX.CoreIR

/-!
# firtool 生成 SystemVerilog サブセット IR・4状態シミュレータ・Lean BitVec 変換器

`firtool --format=mlir --verilog` が生成する SystemVerilog モジュールを表し、
4状態シミュレーション (`simSVActions`) と Lean 4 `bv_decide` 用の純粋 `BitVec` 式出力を行う。
-/

namespace NSX.SV

inductive SVEdge where
  | posedge
  | negedge
  deriving DecidableEq, Repr

inductive SVExpr where
  | lit (width : Nat) (valHex : String) (zMaskHex : String := "0") (xMaskHex : String := "0")
      (isSigned : Bool := false)
  | fillLit (ch : Char)
  | ident (name : String)
  | signedCast (arg : SVExpr)
  | unsignedCast (arg : SVExpr)
  | widthCast (width : Nat) (arg : SVExpr)
  | bitSel (base : SVExpr) (idx : Nat)
  | dynBitSel (base : SVExpr) (idx : SVExpr)
  | slice (base : SVExpr) (hi lo : Nat)
  | concat (elems : List SVExpr)
  | rep (count : Nat) (elem : SVExpr)
  | unary (op : String) (arg : SVExpr)
  | bin (op : String) (lhs rhs : SVExpr)
  | ternary (cond tExpr fExpr : SVExpr)
  deriving Repr

inductive SVStmt where
  | block (stmts : List SVStmt)
  | ifElse (cond : SVExpr) (tStmt : SVStmt) (fStmt : Option SVStmt)
  | forLoop (varName : String) (initExpr : SVExpr) (cond : SVExpr) (stepStmt : SVStmt) (body : SVStmt)
  | nonblock (target : String) (rhs : SVExpr)
  | nonblockSlice (target : String) (msb lsb : Nat) (rhs : SVExpr)
  | regBlock (target : String) (rhs : SVExpr)
  | regSliceBlock (target : String) (msb lsb : Nat) (rhs : SVExpr)
  | regDynBitBlock (target : String) (idx : SVExpr) (rhs : SVExpr)
  | memNonblock (target : String) (addr : SVExpr) (rhs : SVExpr)
  | memBlock (target : String) (addr : SVExpr) (rhs : SVExpr)
  | noop
  deriving Repr

structure SVMemDecl where
  name : String
  depth : Nat
  width : Nat
  deriving DecidableEq, Repr

structure SVSens where
  edge : SVEdge
  sig : SVExpr
  deriving Repr

structure SVAlways where
  sens : List SVSens
  body : SVStmt
  deriving Repr

structure SVPort where
  name : String
  dir : String -- "input" | "output" | "inout"
  width : Nat
  deriving DecidableEq, Repr

structure SVWireDecl where
  name : String
  width : Nat
  initExpr? : Option SVExpr
  deriving Repr

structure SVRegDecl where
  name : String
  width : Nat
  deriving DecidableEq, Repr

structure SVContAssign where
  target : String
  expr : SVExpr
  deriving Repr

structure SVModule where
  name : String
  ports : List SVPort
  wires : List SVWireDecl
  regs : List SVRegDecl
  mems : List SVMemDecl := []
  localMems : List SVMemDecl := []
  localVars : List SVRegDecl := []
  staticInitVars : List String := []
  signedVars : List String := []
  assigns : List SVContAssign
  alwaysBlocks : List SVAlways
  initialBlocks : List SVStmt := []
  deriving Repr

partial def SVExpr.renameIdents (f : String → String) : SVExpr → SVExpr
  | .lit w hv zv xv isSig => .lit w hv zv xv isSig
  | .fillLit ch => .fillLit ch
  | .ident nm => .ident (f nm)
  | .signedCast a => .signedCast (a.renameIdents f)
  | .unsignedCast a => .unsignedCast (a.renameIdents f)
  | .widthCast w a => .widthCast w (a.renameIdents f)
  | .bitSel b i => .bitSel (b.renameIdents f) i
  | .dynBitSel b i => .dynBitSel (b.renameIdents f) (i.renameIdents f)
  | .slice b hi lo => .slice (b.renameIdents f) hi lo
  | .concat es => .concat (es.map (·.renameIdents f))
  | .rep n e => .rep n (e.renameIdents f)
  | .unary op a => .unary op (a.renameIdents f)
  | .bin op l r => .bin op (l.renameIdents f) (r.renameIdents f)
  | .ternary c t e => .ternary (c.renameIdents f) (t.renameIdents f) (e.renameIdents f)

partial def SVStmt.renameIdents (f : String → String) : SVStmt → SVStmt
  | .block ss => .block (ss.map (·.renameIdents f))
  | .ifElse c t e? => .ifElse (c.renameIdents f) (t.renameIdents f) (e?.map (·.renameIdents f))
  | .forLoop v ie c st b =>
    .forLoop (f v) (ie.renameIdents f) (c.renameIdents f) (st.renameIdents f) (b.renameIdents f)
  | .nonblock t r => .nonblock (f t) (r.renameIdents f)
  | .nonblockSlice t hi lo r => .nonblockSlice (f t) hi lo (r.renameIdents f)
  | .regBlock t r => .regBlock (f t) (r.renameIdents f)
  | .regSliceBlock t hi lo r => .regSliceBlock (f t) hi lo (r.renameIdents f)
  | .regDynBitBlock t i r => .regDynBitBlock (f t) (i.renameIdents f) (r.renameIdents f)
  | .memNonblock t a r => .memNonblock (f t) (a.renameIdents f) (r.renameIdents f)
  | .memBlock t a r => .memBlock (f t) (a.renameIdents f) (r.renameIdents f)
  | .noop => .noop

def SVModule.widthLookup (m : SVModule) : String → Nat :=
  let map :=
    (m.ports.map fun p => (p.name, p.width)) ++
    (m.wires.map fun w => (w.name, w.width)) ++
    (m.regs.map fun r => (r.name, r.width)) ++
    (m.mems.map fun mm => (mm.name, mm.width)) ++
    (m.localMems.map fun mm => (mm.name, mm.width)) ++
    (m.localVars.map fun lv => (lv.name, lv.width))
  fun nm => (map.find? (·.1 == nm)).map (·.2) |>.getD 1

def SVModule.isMem (m : SVModule) (nm : String) : Bool :=
  m.mems.any (·.name == nm) || m.localMems.any (·.name == nm)

def SVModule.memDepth? (m : SVModule) (nm : String) : Option Nat :=
  match m.mems.find? (·.name == nm) with
  | some mm => some mm.depth
  | none => (m.localMems.find? (·.name == nm)).map (·.depth)

def SVModule.isSignedIdent (m : SVModule) (nm : String) : Bool :=
  m.signedVars.contains nm

partial def SVExpr.isSignedExpr (isSignedId : String → Bool := fun _ => false)
    (isMem : String → Bool := fun _ => false) : SVExpr → Bool
  | .lit _ _ _ _ isSig => isSig
  | .fillLit _ => false
  | .ident nm => isSignedId nm
  | .signedCast _ => true
  | .unsignedCast _ => false
  | .widthCast _ arg => arg.isSignedExpr isSignedId isMem
  | .bitSel base _ | .dynBitSel base _ =>
    match base with
    | .ident nm => isMem nm && isSignedId nm
    | _ => false
  | .slice _ _ _ | .concat _ | .rep _ _ => false
  | .unary op arg =>
    match op with
    | "+" | "-" | "~" => arg.isSignedExpr isSignedId isMem
    | _ => false
  | .bin op l r =>
    match op with
    | "==" | "!=" | "===" | "!==" | "===z" | "===x" | "<" | "<=" | ">" | ">=" | "&&" | "||" => false
    | "<<" | ">>" | "<<<" | ">>>" => l.isSignedExpr isSignedId isMem
    | "+" | "-" | "*" | "/" | "%" | "&" | "|" | "^" | "~^" | "^~" =>
      l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem
    | _ => false
  | .ternary _ t f =>
    t.isSignedExpr isSignedId isMem && f.isSignedExpr isSignedId isMem

partial def SVExpr.selfWidth (widths : String → Nat) (isMem : String → Bool := fun _ => false) : SVExpr → Nat
  | .lit w _ _ _ _ => Nat.max 1 w
  | .fillLit _ => 1
  | .ident nm => widths nm
  | .signedCast arg | .unsignedCast arg => arg.selfWidth widths isMem
  | .widthCast w _ => w
  | .bitSel base _ =>
    match base with
    | .ident nm => if isMem nm then widths nm else 1
    | _ => 1
  | .dynBitSel base _ =>
    match base with
    | .ident nm => if isMem nm then widths nm else 1
    | _ => 1
  | .slice _ hi lo => if hi ≥ lo then hi - lo + 1 else lo - hi + 1
  | .concat es => es.foldl (fun acc e => acc + e.selfWidth widths isMem) 0
  | .rep n e => n * e.selfWidth widths isMem
  | .unary op e =>
    match op with
    | "~" | "-" | "+" => e.selfWidth widths isMem
    | _ => 1
  | .bin op l r =>
    match op with
    | "==" | "!=" | "===" | "!==" | "===z" | "===x" | "<" | "<=" | ">" | ">=" | "&&" | "||" => 1
    | "<<" | ">>" | "<<<" | ">>>" => l.selfWidth widths isMem
    | _ => Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem)
  | .ternary _ t f => Nat.max (t.selfWidth widths isMem) (f.selfWidth widths isMem)

private def resizeVecCtx (isSig : Bool) (v : Vec4) (outW : Nat) : Vec4 :=
  if isSig then Vec4.resizeSigned v outW else Vec4.resizeUnsigned v outW

partial def SVExpr.eval4 (widths : String → Nat) (env : CoreIR.Env4) (ctxW : Nat)
    (isMem : String → Bool := fun _ => false)
    (isSignedId : String → Bool := fun _ => false)
    (e : SVExpr) (ctxSigned? : Option Bool := none) : Vec4 :=
  let ctxSigned := ctxSigned?.getD (e.isSignedExpr isSignedId isMem)
  match e with
  | .lit w hv zv xv isSig =>
    let sw := Nat.max 1 w
    let base := Vec4.fromHexMasks sw hv zv (zv != "0") xv (xv != "0")
    resizeVecCtx (isSig && ctxSigned) base (Nat.max ctxW sw)
  | .fillLit ch =>
    let w := Nat.max 1 ctxW
    if ch == '1' then List.replicate w Bit4.B1
    else if ch == '0' then Vec4.allZero w
    else if ch == 'z' || ch == 'Z' || ch == '?' then Vec4.allZ w
    else Vec4.allX w
  | .ident nm =>
    let sw := widths nm
    resizeVecCtx (isSignedId nm && ctxSigned) (CoreIR.lookupEnv4 env nm sw) (Nat.max ctxW sw)
  | .signedCast arg =>
    let sw := arg.selfWidth widths isMem
    let av := arg.eval4 widths env sw isMem isSignedId (some (arg.isSignedExpr isSignedId isMem))
    resizeVecCtx ctxSigned av (Nat.max ctxW sw)
  | .unsignedCast arg =>
    let sw := arg.selfWidth widths isMem
    let av := arg.eval4 widths env sw isMem isSignedId (some (arg.isSignedExpr isSignedId isMem))
    Vec4.resizeUnsigned av (Nat.max ctxW sw)
  | .widthCast w arg =>
    let sw := arg.selfWidth widths isMem
    let argSig := arg.isSignedExpr isSignedId isMem
    let av := arg.eval4 widths env sw isMem isSignedId (some argSig)
    let resized := resizeVecCtx argSig av w
    resizeVecCtx (argSig && ctxSigned) resized (Nat.max ctxW w)
  | .bitSel base idx =>
    match base with
    | .ident nm =>
      if isMem nm then
        let mw := widths nm
        let v := CoreIR.lookupMem4 env nm mw (Vec4.ofNat 32 idx)
        resizeVecCtx (isSignedId nm && ctxSigned) v (Nat.max ctxW mw)
      else
        let bw := base.selfWidth widths isMem
        let bv := base.eval4 widths env bw isMem isSignedId
        let b := [bv.getD idx Bit4.BX]
        Vec4.resizeUnsigned b (Nat.max ctxW 1)
    | _ =>
      let bw := base.selfWidth widths isMem
      let bv := base.eval4 widths env bw isMem isSignedId
      let b := [bv.getD idx Bit4.BX]
      Vec4.resizeUnsigned b (Nat.max ctxW 1)
  | .dynBitSel base idx =>
    let iw := idx.selfWidth widths isMem
    let iv := idx.eval4 widths env iw isMem isSignedId
    let idxSig := idx.isSignedExpr isSignedId isMem
    match base with
    | .ident nm =>
      if isMem nm then
        let mw := widths nm
        let negIdx := idxSig && (match Vec4.toSignedInt? iv with | some z => z < 0 | none => false)
        let v := if negIdx then Vec4.allX mw else CoreIR.lookupMem4 env nm mw iv
        resizeVecCtx (isSignedId nm && ctxSigned) v (Nat.max ctxW mw)
      else
        let bw := base.selfWidth widths isMem
        let bv := base.eval4 widths env bw isMem isSignedId
        let b := if idxSig then Vec4.bitSelectSigned bv iv else Vec4.bitSelect bv iv
        Vec4.resizeUnsigned b (Nat.max ctxW 1)
    | _ =>
      let bw := base.selfWidth widths isMem
      let bv := base.eval4 widths env bw isMem isSignedId
      let b := if idxSig then Vec4.bitSelectSigned bv iv else Vec4.bitSelect bv iv
      Vec4.resizeUnsigned b (Nat.max ctxW 1)
  | .slice base hi lo =>
    let bw := base.selfWidth widths isMem
    let bv := base.eval4 widths env bw isMem isSignedId
    let sl := Vec4.slice bv hi lo
    Vec4.resizeUnsigned sl (Nat.max ctxW sl.length)
  | .concat es =>
    let parts := es.map fun sub => sub.eval4 widths env (sub.selfWidth widths isMem) isMem isSignedId
    let c := Vec4.concatMany parts
    Vec4.resizeUnsigned c (Nat.max ctxW c.length)
  | .rep n sub =>
    let sw := sub.selfWidth widths isMem
    let ev := sub.eval4 widths env sw isMem isSignedId
    let parts := List.replicate n ev
    let c := Vec4.concatMany parts
    Vec4.resizeUnsigned c (Nat.max ctxW c.length)
  | .unary op arg =>
    let sw := arg.selfWidth widths isMem
    match op with
    | "+" =>
      let w := Nat.max ctxW sw
      let effSig := arg.isSignedExpr isSignedId isMem && ctxSigned
      arg.eval4 widths env w isMem isSignedId (some effSig)
    | "-" =>
      let w := Nat.max ctxW sw
      let effSig := arg.isSignedExpr isSignedId isMem && ctxSigned
      Vec4.sub (Vec4.allZero w) (arg.eval4 widths env w isMem isSignedId (some effSig)) w
    | "~" =>
      let w := Nat.max ctxW sw
      let effSig := arg.isSignedExpr isSignedId isMem && ctxSigned
      Vec4.bitNot (arg.eval4 widths env w isMem isSignedId (some effSig))
    | "!" =>
      let v := arg.eval4 widths env sw isMem isSignedId
      let res := [Bit4.not (Vec4.truth v)]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "&" =>
      let v := arg.eval4 widths env sw isMem isSignedId
      let res := [Vec4.redAnd v]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "|" =>
      let v := arg.eval4 widths env sw isMem isSignedId
      let res := [Vec4.redOr v]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "^" =>
      let v := arg.eval4 widths env sw isMem isSignedId
      let res := [Vec4.redXor v]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "~&" =>
      let v := arg.eval4 widths env sw isMem isSignedId
      let res := [Bit4.not (Vec4.redAnd v)]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "~|" =>
      let v := arg.eval4 widths env sw isMem isSignedId
      let res := [Bit4.not (Vec4.redOr v)]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "~^" | "^~" =>
      let v := arg.eval4 widths env sw isMem isSignedId
      let res := [Bit4.not (Vec4.redXor v)]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | _ => Vec4.allX (Nat.max 1 ctxW)
  | .bin op l r =>
    match op with
    | "===" | "!==" =>
      let cmpW := Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem)
      let bothSig := l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem
      let lv := resizeVecCtx bothSig (l.eval4 widths env cmpW isMem isSignedId (some bothSig)) cmpW
      let rv := resizeVecCtx bothSig (r.eval4 widths env cmpW isMem isSignedId (some bothSig)) cmpW
      let res := [Bit4.ofBool (if op == "===" then lv == rv else lv != rv)]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "===z" | "===x" =>
      let cmpW := Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem)
      let bothSig := l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem
      let lv := resizeVecCtx bothSig (l.eval4 widths env cmpW isMem isSignedId (some bothSig)) cmpW
      let rv := resizeVecCtx bothSig (r.eval4 widths env cmpW isMem isSignedId (some bothSig)) cmpW
      let isWild (b : Bit4) : Bool := b == Bit4.BZ || (op == "===x" && b == Bit4.BX)
      let matched := (lv.zip rv).all fun (lb, rb) => isWild lb || isWild rb || lb == rb
      let res := [Bit4.ofBool matched]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "==" | "!=" | "<" | "<=" | ">" | ">=" =>
      let cmpW := Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem)
      let bothSig := l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem
      let lv := resizeVecCtx bothSig (l.eval4 widths env cmpW isMem isSignedId (some bothSig)) cmpW
      let rv := resizeVecCtx bothSig (r.eval4 widths env cmpW isMem isSignedId (some bothSig)) cmpW
      let res :=
        if (op == "<" || op == "<=" || op == ">" || op == ">=") && bothSig then
          let spred := match op with
            | "<" => "slt"
            | "<=" => "sle"
            | ">" => "sgt"
            | _ => "sge"
          Vec4.cmpSigned spred lv rv
        else
          let pred := match op with
            | "==" => "eq"
            | "!=" => "ne"
            | "<" => "ult"
            | "<=" => "ule"
            | ">" => "ugt"
            | ">=" => "uge"
            | _ => "eq"
          Vec4.cmp pred lv rv
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "&&" =>
      let lv := l.eval4 widths env (l.selfWidth widths isMem) isMem isSignedId
      let rv := r.eval4 widths env (r.selfWidth widths isMem) isMem isSignedId
      let res := [Bit4.and (Vec4.truth lv) (Vec4.truth rv)]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "||" =>
      let lv := l.eval4 widths env (l.selfWidth widths isMem) isMem isSignedId
      let rv := r.eval4 widths env (r.selfWidth widths isMem) isMem isSignedId
      let res := [Bit4.or (Vec4.truth lv) (Vec4.truth rv)]
      Vec4.resizeUnsigned res (Nat.max ctxW 1)
    | "<<" | ">>" | "<<<" | ">>>" =>
      let w := Nat.max ctxW (l.selfWidth widths isMem)
      let effSig := l.isSignedExpr isSignedId isMem && ctxSigned
      let lv := l.eval4 widths env w isMem isSignedId (some effSig)
      let rv := r.eval4 widths env (r.selfWidth widths isMem) isMem isSignedId
      if op == "<<" || op == "<<<" then Vec4.shl lv rv w
      else if op == ">>>" && effSig then Vec4.ashr lv rv w
      else Vec4.shr lv rv w
    | _ =>
      let w := Nat.max ctxW (Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem))
      let effSig := (l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem) && ctxSigned
      let lv := l.eval4 widths env w isMem isSignedId (some effSig)
      let rv := r.eval4 widths env w isMem isSignedId (some effSig)
      match op with
      | "+" => Vec4.add lv rv w
      | "-" => Vec4.sub lv rv w
      | "*" => Vec4.mul lv rv w
      | "/" => if effSig then Vec4.sdiv lv rv w else Vec4.udiv lv rv w
      | "%" => if effSig then Vec4.smod lv rv w else Vec4.umod lv rv w
      | "&" => Vec4.bitwiseBin Bit4.and lv rv w
      | "|" => Vec4.bitwiseBin Bit4.or lv rv w
      | "^" => Vec4.bitwiseBin Bit4.xor lv rv w
      | "~^" | "^~" => Vec4.bitNot (Vec4.bitwiseBin Bit4.xor lv rv w)
      | _ => Vec4.allX w
  | .ternary c t f =>
    let w := Nat.max ctxW (Nat.max (t.selfWidth widths isMem) (f.selfWidth widths isMem))
    let effSig := (t.isSignedExpr isSignedId isMem && f.isSignedExpr isSignedId isMem) && ctxSigned
    let cv := c.eval4 widths env (c.selfWidth widths isMem) isMem isSignedId
    Vec4.mux cv
      (t.eval4 widths env w isMem isSignedId (some effSig))
      (f.eval4 widths env w isMem isSignedId (some effSig)) w

def SVExpr.eval4Target (widths : String → Nat) (env : CoreIR.Env4) (targetW : Nat)
    (isMem : String → Bool := fun _ => false)
    (isSignedId : String → Bool := fun _ => false)
    (e : SVExpr) : Vec4 :=
  Vec4.resizeUnsigned (e.eval4 widths env targetW isMem isSignedId) targetW

structure SVSimState where
  inputs : CoreIR.Env4
  regs : CoreIR.Env4
  mems : List (String × List Vec4) := []
  hasRunNormalTick : Bool := false
  stopped : Bool := false
  deriving Repr

def SVModule.isInoutPort (m : SVModule) (name : String) : Bool :=
  m.ports.any fun p => p.dir == "inout" && p.name == name

inductive SVUpdate where
  | regUpd (name : String) (v : Vec4)
  | regSliceUpd (name : String) (msb lsb : Nat) (v : Vec4)
  | memUpd (name : String) (addr : Vec4) (v : Vec4)
  deriving Repr

def spliceVec4Slice (cur : Vec4) (totalW msb lsb : Nat) (rhs : Vec4) : Vec4 :=
  let base := Vec4.resizeUnsigned cur totalW
  let hi := Nat.max msb lsb
  let lo := Nat.min msb lsb
  let sliceW := hi - lo + 1
  let seg := Vec4.resizeUnsigned rhs sliceW
  (List.range totalW).map fun i =>
    if lo ≤ i && i ≤ hi then seg.getD (i - lo) Bit4.BX
    else base.getD i Bit4.B0

def spliceVec4DynBit (cur : Vec4) (totalW : Nat) (idx : Vec4) (idxSigned : Bool) (rhsBit : Bit4) : Vec4 :=
  let base := Vec4.resizeUnsigned cur totalW
  if idxSigned then
    match Vec4.toSignedInt? idx with
    | some z =>
      if z < 0 then base
      else
        let k := z.toNat
        if k < totalW then base.set k rhsBit else base
    | none =>
      base.map fun cb => if cb == rhsBit then cb else Bit4.BX
  else
    match idx.toNat? with
    | some k =>
      if k < totalW then base.set k rhsBit else base
    | none =>
      base.map fun cb => if cb == rhsBit then cb else Bit4.BX

/-- Executes a procedural SV statement, returning `(envAfterBlocking, blockingUpds, nbaUpds)`
    or throwing an error if loop fuel expires while the loop condition remains true. -/
partial def execSVStmtAux (m : SVModule) (isComb : Bool) (env : CoreIR.Env4) :
    SVStmt → Except String (CoreIR.Env4 × List SVUpdate × List SVUpdate)
  | .noop => pure (env, [], [])
  | .block stmts =>
    stmts.foldlM (fun (curEnv, blkAcc, nbaAcc) s => do
      let (nxtEnv, bU, nU) ← execSVStmtAux m isComb curEnv s
      return (nxtEnv, blkAcc ++ bU, nbaAcc ++ nU)) (env, [], [])
  | .nonblock target rhs =>
    let tw := m.widthLookup target
    let rv := rhs.eval4Target m.widthLookup env tw m.isMem m.isSignedIdent
    pure (env, [], [.regUpd target rv])
  | .nonblockSlice target msb lsb rhs =>
    let sw := if msb ≥ lsb then msb - lsb + 1 else lsb - msb + 1
    let rv := rhs.eval4Target m.widthLookup env sw m.isMem m.isSignedIdent
    pure (env, [], [.regSliceUpd target msb lsb rv])
  | .regBlock target rhs =>
    let tw := m.widthLookup target
    let rv := rhs.eval4Target m.widthLookup env tw m.isMem m.isSignedIdent
    let env' := CoreIR.setEnv4 env target rv
    let isLocal := isComb || m.localVars.any (·.name == target)
    pure (env', if isLocal then [] else [.regUpd target rv], [])
  | .regSliceBlock target msb lsb rhs =>
    let tw := m.widthLookup target
    let sw := if msb ≥ lsb then msb - lsb + 1 else lsb - msb + 1
    let rv := rhs.eval4Target m.widthLookup env sw m.isMem m.isSignedIdent
    let cur := CoreIR.lookupEnv4 env target tw
    let nxt := spliceVec4Slice cur tw msb lsb rv
    let env' := CoreIR.setEnv4 env target nxt
    let isLocal := isComb || m.localVars.any (·.name == target)
    pure (env', if isLocal then [] else [.regSliceUpd target msb lsb rv], [])
  | .regDynBitBlock target idx rhs =>
    let tw := m.widthLookup target
    let iw := idx.selfWidth m.widthLookup m.isMem
    let iv := idx.eval4 m.widthLookup env iw m.isMem m.isSignedIdent
    let idxSig := idx.isSignedExpr m.isSignedIdent m.isMem
    let rv := rhs.eval4Target m.widthLookup env 1 m.isMem m.isSignedIdent
    let cur := CoreIR.lookupEnv4 env target tw
    let nxt := spliceVec4DynBit cur tw iv idxSig (rv.headD Bit4.BX)
    let env' := CoreIR.setEnv4 env target nxt
    let isLocal := isComb || m.localVars.any (·.name == target)
    pure (env', if isLocal then [] else [.regUpd target nxt], [])
  | .memNonblock target addr rhs =>
    let tw := m.widthLookup target
    let aw := addr.selfWidth m.widthLookup m.isMem
    let av := addr.eval4 m.widthLookup env aw m.isMem m.isSignedIdent
    let rv := rhs.eval4Target m.widthLookup env tw m.isMem m.isSignedIdent
    pure (env, [], [.memUpd target av rv])
  | .memBlock target addr rhs =>
    let tw := m.widthLookup target
    let aw := addr.selfWidth m.widthLookup m.isMem
    let av := addr.eval4 m.widthLookup env aw m.isMem m.isSignedIdent
    let rv := rhs.eval4Target m.widthLookup env tw m.isMem m.isSignedIdent
    let addrSig := addr.isSignedExpr m.isSignedIdent m.isMem
    let idxOpt : Option Nat :=
      if addrSig then
        match Vec4.toSignedInt? av with
        | some z => if z < 0 then none else some z.toNat
        | none => none
      else av.toNat?
    let env' := match idxOpt, m.memDepth? target with
      | some idx, some depth =>
        if idx < depth then CoreIR.setEnv4 env s!"__mem_{target}[{idx}]" rv else env
      | _, _ => env
    let isLocal := isComb || m.localMems.any (·.name == target)
    let avForUpd := match idxOpt with
      | some idx => Vec4.ofNat (Nat.max 32 aw) idx
      | none => Vec4.allX (Nat.max 1 aw)
    pure (env', if isLocal then [] else [.memUpd target avForUpd rv], [])
  | .ifElse cond tStmt fStmt? =>
    let cv := cond.eval4 m.widthLookup env (cond.selfWidth m.widthLookup m.isMem) m.isMem m.isSignedIdent
    match Vec4.truth cv with
    | Bit4.B1 => execSVStmtAux m isComb env tStmt
    | _ =>
      match fStmt? with
      | some fs => execSVStmtAux m isComb env fs
      | none => pure (env, [], [])
  | .forLoop varName initExpr cond stepStmt body => do
    let vw := m.widthLookup varName
    let iv := initExpr.eval4Target m.widthLookup env vw m.isMem m.isSignedIdent
    let isLocalVar := isComb || m.localVars.any (·.name == varName)
    let initBlk := if isLocalVar then [] else [SVUpdate.regUpd varName iv]
    let rec loop (fuel : Nat) (curEnv : CoreIR.Env4)
        (blkAcc nbaAcc : List SVUpdate) :
        Except String (CoreIR.Env4 × List SVUpdate × List SVUpdate) := do
      let cv := cond.eval4 m.widthLookup curEnv (cond.selfWidth m.widthLookup m.isMem) m.isMem m.isSignedIdent
      if Vec4.truth cv == Bit4.B1 then
        match fuel with
        | 0 => throw "SV simulation 'for' loop exceeded 65536-iteration fuel bound while loop condition remained true"
        | fuel' + 1 =>
          let (e1, b1, n1) ← execSVStmtAux m isComb curEnv body
          let (e2, b2, n2) ← execSVStmtAux m isComb e1 stepStmt
          loop fuel' e2 (blkAcc ++ b1 ++ b2) (nbaAcc ++ n1 ++ n2)
      else
        return (curEnv, blkAcc, nbaAcc)
    loop 65536 (CoreIR.setEnv4 env varName iv) initBlk []

def execSVStmtSplit (m : SVModule) (env : CoreIR.Env4) (st : SVStmt) :
    Except String (CoreIR.Env4 × List SVUpdate × List SVUpdate) :=
  execSVStmtAux m false env st

def SVModule.evalCombEnv (m : SVModule) (st : SVSimState) : Except String CoreIR.Env4 := do
  let wl := m.widthLookup
  let im := m.isMem
  let isig := m.isSignedIdent
  let undrivenWires : CoreIR.Env4 :=
    m.wires.filterMap fun w =>
      if w.initExpr?.isNone then some (w.name, Vec4.allZ w.width) else none
  let env0 := st.inputs ++ st.regs ++ undrivenWires ++ CoreIR.encodeMemEnv st.mems
  let combBlocks := m.alwaysBlocks.filter (·.sens.isEmpty)
  let isResolved (nm : String) : Bool :=
    m.isInoutPort nm || (m.assigns.filter (·.target == nm)).length ≥ 2
  let resolvedTargets : List String :=
    (m.assigns.map (·.target)).foldl (fun acc t =>
      if isResolved t && !acc.contains t then acc ++ [t] else acc) []
  let simpleAssigns := m.assigns.filter fun a => !isResolved a.target
  let evalPass (env : CoreIR.Env4) : Except String CoreIR.Env4 := do
    let envResetStatic := m.staticInitVars.foldl (fun acc nm =>
      let w := wl nm
      CoreIR.setEnv4 acc nm (CoreIR.lookupEnv4 st.regs nm w)) env
    let envW := m.wires.foldl (fun acc w =>
      match w.initExpr? with
      | some e => CoreIR.setEnv4 acc w.name (e.eval4Target wl acc w.width im isig)
      | none => acc) envResetStatic
    let envC ← combBlocks.foldlM (fun acc ab => do
      let (nxt, _, _) ← execSVStmtAux m true acc ab.body
      return nxt) envW
    let envA := simpleAssigns.foldl (fun acc a =>
      let tw := wl a.target
      CoreIR.setEnv4 acc a.target (a.expr.eval4Target wl acc tw im isig)) envC
    let envR := resolvedTargets.foldl (fun acc t =>
      let tw := wl t
      let base :=
        if m.isInoutPort t then CoreIR.lookupEnv4 st.inputs t tw
        else Vec4.allZ tw
      let drvExprs := (m.assigns.filter (·.target == t)).map (·.expr)
      let res := drvExprs.foldl (fun cur e =>
        Vec4.resolve cur (e.eval4Target wl acc tw im isig) tw) base
      CoreIR.setEnv4 acc t res) envA
    return envR
  let rec fixpoint (fuel : Nat) (cur : CoreIR.Env4) : Except String CoreIR.Env4 := do
    match fuel with
    | 0 => return cur
    | fuel' + 1 =>
      let nxt ← evalPass cur
      if nxt == cur then return nxt else fixpoint fuel' nxt
  fixpoint 8 env0

def setMemWord (mems : List (String × List Vec4)) (nm : String) (idx : Nat) (v : Vec4) :
    List (String × List Vec4) :=
  mems.map fun (mn, words) =>
    if mn == nm && idx < words.length then
      (mn, words.set idx (Vec4.resizeUnsigned v words[idx]!.length))
    else (mn, words)

def applySVUpdates (m : SVModule) (regs : CoreIR.Env4) (mems : List (String × List Vec4))
    (upds : List SVUpdate) : CoreIR.Env4 × List (String × List Vec4) :=
  upds.foldl (fun (rEnv, mEnv) u =>
    match u with
    | .regUpd nm v => (CoreIR.setEnv4 rEnv nm v, mEnv)
    | .regSliceUpd nm msb lsb v =>
      let tw := m.widthLookup nm
      let cur := CoreIR.lookupEnv4 rEnv nm tw
      (CoreIR.setEnv4 rEnv nm (spliceVec4Slice cur tw msb lsb v), mEnv)
    | .memUpd nm av v =>
      match av.toNat? with
      | some idx => (rEnv, setMemWord mEnv nm idx v)
      | none => (rEnv, mEnv)) (regs, mems)

/-- Commits blocking state changes first, then applies queued nonblocking updates. -/
def applySVUpdatesSplit (m : SVModule) (regs : CoreIR.Env4) (mems : List (String × List Vec4))
    (blkUpds nbaUpds : List SVUpdate) : CoreIR.Env4 × List (String × List Vec4) :=
  let (regs1, mems1) := applySVUpdates m regs mems blkUpds
  applySVUpdates m regs1 mems1 nbaUpds

def sensFired (m : SVModule) (env : CoreIR.Env4) (s : SVSens) : Bool :=
  let v := s.sig.eval4 m.widthLookup env (s.sig.selfWidth m.widthLookup m.isMem) m.isMem m.isSignedIdent
  match s.edge with
  | .posedge => Vec4.truth v == Bit4.B1
  | .negedge => Vec4.truth v == Bit4.B0

def applyAsyncBlocks (m : SVModule) (st : SVSimState) : Except String SVSimState := do
  let asyncs := m.alwaysBlocks.filter (fun ab => ab.sens.length ≥ 2)
  if asyncs.isEmpty then return st
  else
    let env ← m.evalCombEnv st
    let (_, blkUpds, nbaUpds) ← asyncs.foldlM (fun (curEnv, bAcc, nAcc) ab => do
      let rstSens := ab.sens.drop 1
      if rstSens.any (sensFired m curEnv ·) then
        let (nxtEnv, bU, nU) ← execSVStmtSplit m curEnv ab.body
        return (nxtEnv, bAcc ++ bU, nAcc ++ nU)
      else
        return (curEnv, bAcc, nAcc)) (env, [], [])
    let (regs', mems') := applySVUpdatesSplit m st.regs st.mems blkUpds nbaUpds
    return { st with regs := regs', mems := mems' }

def sensTransitioned (m : SVModule) (prevEnv nextEnv : CoreIR.Env4) (s : SVSens) : Bool :=
  let w := s.sig.selfWidth m.widthLookup m.isMem
  let vPrev := Vec4.truth (s.sig.eval4 m.widthLookup prevEnv w m.isMem m.isSignedIdent)
  let vNext := Vec4.truth (s.sig.eval4 m.widthLookup nextEnv w m.isMem m.isSignedIdent)
  match s.edge with
  | .posedge => vPrev == Bit4.B0 && vNext == Bit4.B1
  | .negedge => vPrev == Bit4.B1 && vNext == Bit4.B0

def SVModule.stepOnClockTransition (m : SVModule) (prevEnv : CoreIR.Env4) (st : SVSimState) :
    Except String SVSimState := do
  let nextEnv ← m.evalCombEnv st
  let fired := m.alwaysBlocks.filter fun ab =>
    match ab.sens.head? with
    | some s => sensTransitioned m prevEnv nextEnv s
    | none => false
  if fired.isEmpty then return st
  else
    let (_, blkUpds, nbaUpds) ← fired.foldlM (fun (curEnv, bAcc, nAcc) ab => do
      let (nxtEnv, bU, nU) ← execSVStmtSplit m curEnv ab.body
      return (nxtEnv, bAcc ++ bU, nAcc ++ nU)) (nextEnv, [], [])
    let (regs', mems') := applySVUpdatesSplit m st.regs st.mems blkUpds nbaUpds
    return { st with regs := regs', mems := mems' }

def SVModule.stepTickWithClock (m : SVModule) (cfg : CoreIR.CompileConfig) (st : SVSimState) :
    Except String SVSimState := do
  let stEff ← applyAsyncBlocks m st
  let hasTopClk := m.ports.any fun p => p.name == cfg.clockName
  if !hasTopClk then
    return stEff
  else
    let inactiveClk := if cfg.clockEdge == .rising then [Bit4.B0] else [Bit4.B1]
    let activeClk := if cfg.clockEdge == .rising then [Bit4.B1] else [Bit4.B0]
    let envLow ← m.evalCombEnv { stEff with inputs := CoreIR.setEnv4 stEff.inputs cfg.clockName inactiveClk }
    let envHigh ← m.evalCombEnv { stEff with inputs := CoreIR.setEnv4 stEff.inputs cfg.clockName activeClk }
    let envCur ← m.evalCombEnv stEff
    let fired := m.alwaysBlocks.filter fun ab =>
      match ab.sens.head? with
      | some s => sensTransitioned m envLow envHigh s
      | none => false
    let (_, blkUpds, nbaUpds) ← fired.foldlM (fun (curEnv, bAcc, nAcc) ab => do
      let (nxtEnv, bU, nU) ← execSVStmtSplit m curEnv ab.body
      return (nxtEnv, bAcc ++ bU, nAcc ++ nU)) (envCur, [], [])
    let (regs', mems') := applySVUpdatesSplit m stEff.regs stEff.mems blkUpds nbaUpds
    return { stEff with regs := regs', mems := mems' }

def SVModule.stepTick (m : SVModule) (st : SVSimState) : Except String SVSimState := do
  let stEff ← applyAsyncBlocks m st
  let env ← m.evalCombEnv stEff
  let (_, blkUpds, nbaUpds) ← (m.alwaysBlocks.filter fun ab => !ab.sens.isEmpty).foldlM
    (fun (curEnv, bAcc, nAcc) ab => do
      let (nxtEnv, bU, nU) ← execSVStmtSplit m curEnv ab.body
      return (nxtEnv, bAcc ++ bU, nAcc ++ nU)) (env, [], [])
  let (regs', mems') := applySVUpdatesSplit m stEff.regs stEff.mems blkUpds nbaUpds
  return { stEff with regs := regs', mems := mems' }

def SVModule.initState (m : SVModule) (cfg : CoreIR.CompileConfig) (rstBit : Bit4) :
    Except String SVSimState := do
  let inputs := m.ports.filterMap fun p =>
    if p.dir == "input" then
      let v :=
        if p.name == cfg.resetName then [rstBit]
        else Vec4.allZero p.width
      some (p.name, v)
    else if p.dir == "inout" then
      some (p.name, Vec4.allZ p.width)
    else none
  let regs := m.regs.map fun r => (r.name, Vec4.allZero r.width)
  let initMems := m.mems.map fun mm => (mm.name, List.replicate mm.depth (Vec4.allX mm.width))
  let st0 : SVSimState := { inputs := inputs, regs := regs, mems := initMems }
  let env0 ← m.evalCombEnv st0
  let (_, initBlk, initNba) ← m.initialBlocks.foldlM (fun (curEnv, bAcc, nAcc) ib => do
    let (nxtEnv, bU, nU) ← execSVStmtSplit m curEnv ib
    return (nxtEnv, bAcc ++ bU, nAcc ++ nU)) (env0, [], [])
  let (regs1, mems1) := applySVUpdatesSplit m st0.regs st0.mems initBlk initNba
  applyAsyncBlocks m { st0 with regs := regs1, mems := mems1 }

-- Lean BitVec code emission & 2-state soundness validation helpers (`nsx-tv`)

def emitHexBV (w : Nat) (hex : String) : String :=
  let effW := Nat.max 1 w
  let n := Vec4.parseHexNat hex
  s!"({n}#{effW})"

def emitSetWidth (fromW toW : Nat) (e : String) : String :=
  if fromW == toW then e else s!"(BitVec.setWidth {toW} ({e}))"

def emitResizeBV (isSigned : Bool) (fromW toW : Nat) (e : String) : String :=
  if fromW == toW then e
  else if isSigned then s!"(BitVec.signExtend {toW} ({e}))"
  else s!"(BitVec.setWidth {toW} ({e}))"

def emitParity (w : Nat) (e : String) : String :=
  let terms := (List.range w).map fun i => s!"(BitVec.extractLsb' {i} 1 ({e}))"
  match terms with
  | [] => "0#1"
  | t :: ts => ts.foldl (fun acc x => s!"({acc} ^^^ {x})") t

/-- Returns `true` only when `e` is guaranteed to remain strictly 2-state (never producing `X` or `Z`)
    for all 2-state valuations of module inputs and registers. -/
partial def SVExpr.isGuaranteedTwoState (widths : String → Nat)
    (isMem : String → Bool) (isSignedId : String → Bool)
    (isDriven2State : String → Bool) : SVExpr → Bool
  | .lit _ _ zv xv _ => zv == "0" && xv == "0"
  | .fillLit ch => ch == '0' || ch == '1'
  | .ident nm => !isMem nm && isDriven2State nm
  | .signedCast a | .unsignedCast a | .widthCast _ a | .rep _ a =>
    a.isGuaranteedTwoState widths isMem isSignedId isDriven2State
  | .concat es =>
    es.all (·.isGuaranteedTwoState widths isMem isSignedId isDriven2State)
  | .bitSel base idx =>
    let memBase := match base with | .ident nm => isMem nm | _ => false
    !memBase && idx < base.selfWidth widths isMem &&
      base.isGuaranteedTwoState widths isMem isSignedId isDriven2State
  | .slice base hi lo =>
    Nat.max hi lo < base.selfWidth widths isMem &&
      base.isGuaranteedTwoState widths isMem isSignedId isDriven2State
  | .dynBitSel base idx =>
    let memBase := match base with | .ident nm => isMem nm | _ => false
    let bw := base.selfWidth widths isMem
    let iw := idx.selfWidth widths isMem
    !memBase && !idx.isSignedExpr isSignedId isMem && iw < 62 && (1 <<< iw) ≤ bw &&
      base.isGuaranteedTwoState widths isMem isSignedId isDriven2State &&
      idx.isGuaranteedTwoState widths isMem isSignedId isDriven2State
  | .unary op arg =>
    (op == "+" || op == "-" || op == "~" || op == "!" ||
     op == "&" || op == "|" || op == "^" || op == "~&" ||
     op == "~|" || op == "~^" || op == "^~") &&
      arg.isGuaranteedTwoState widths isMem isSignedId isDriven2State
  | .bin op l r =>
    if op == "===z" || op == "===x" then
      let patOk := match r with
        | .lit .. | .fillLit .. => true
        | _ => r.isGuaranteedTwoState widths isMem isSignedId isDriven2State
      l.isGuaranteedTwoState widths isMem isSignedId isDriven2State && patOk
    else
      (op == "+" || op == "-" || op == "*" || op == "&" || op == "|" || op == "^" ||
       op == "~^" || op == "^~" || op == "<<" || op == ">>" || op == "<<<" || op == ">>>" ||
       op == "==" || op == "!=" || op == "===" || op == "!==" ||
       op == "<" || op == "<=" || op == ">" || op == ">=" || op == "&&" || op == "||") &&
        l.isGuaranteedTwoState widths isMem isSignedId isDriven2State &&
        r.isGuaranteedTwoState widths isMem isSignedId isDriven2State
  | .ternary c t f =>
    c.isGuaranteedTwoState widths isMem isSignedId isDriven2State &&
      t.isGuaranteedTwoState widths isMem isSignedId isDriven2State &&
      f.isGuaranteedTwoState widths isMem isSignedId isDriven2State

/-- Validates that an SV expression can be soundly represented in the 2-state `BitVec` emitter,
    rejecting `/`, `%`, 4-state X/Z literals, memory reads, undriven nets, and 4-state `===`/`!==`
    whose operands may assume X/Z values. -/
partial def SVExpr.validate2State (widths : String → Nat)
    (isMem : String → Bool) (isSignedId : String → Bool)
    (isDriven2State : String → Bool) : SVExpr → Except String Unit
  | .lit _ _ zv xv _ =>
    if zv != "0" || xv != "0" then
      throw "SV 4-state X/Z literal cannot be lowered to 2-state BitVec proof"
    else pure ()
  | .fillLit ch =>
    if ch != '0' && ch != '1' then
      throw s!"SV 4-state fill literal ''{ch}' cannot be lowered to 2-state BitVec proof"
    else pure ()
  | .ident nm =>
    if isMem nm then
      throw s!"SV memory identifier '{nm}' cannot be lowered to 2-state BitVec proof"
    else if !isDriven2State nm then
      throw s!"SV undriven or 4-state signal '{nm}' cannot be lowered to 2-state BitVec proof"
    else pure ()
  | .signedCast a | .unsignedCast a | .widthCast _ a | .rep _ a =>
    a.validate2State widths isMem isSignedId isDriven2State
  | .concat es => do
    if es.isEmpty then throw "empty SV concatenation cannot be lowered to 2-state BitVec proof"
    for sub in es do
      sub.validate2State widths isMem isSignedId isDriven2State
  | .bitSel base _ => do
    match base with
    | .ident nm =>
      if isMem nm then throw s!"SV memory read '{nm}[...]' cannot be lowered to 2-state BitVec proof"
    | _ => pure ()
    base.validate2State widths isMem isSignedId isDriven2State
  | .dynBitSel base idx => do
    match base with
    | .ident nm =>
      if isMem nm then throw s!"SV memory read '{nm}[...]' cannot be lowered to 2-state BitVec proof"
    | _ => pure ()
    base.validate2State widths isMem isSignedId isDriven2State
    idx.validate2State widths isMem isSignedId isDriven2State
  | .slice base _ _ =>
    base.validate2State widths isMem isSignedId isDriven2State
  | .unary op arg => do
    if !(op == "+" || op == "-" || op == "~" || op == "!" ||
         op == "&" || op == "|" || op == "^" || op == "~&" ||
         op == "~|" || op == "~^" || op == "^~") then
      throw s!"unsupported SV unary operator '{op}' in 2-state BitVec proof"
    arg.validate2State widths isMem isSignedId isDriven2State
  | .bin op l r => do
    if op == "/" || op == "%" then
      throw s!"SV operator '{op}' is not supported in 2-state BitVec proof generation"
    if op == "===" || op == "!==" then
      l.validate2State widths isMem isSignedId isDriven2State
      r.validate2State widths isMem isSignedId isDriven2State
      if !l.isGuaranteedTwoState widths isMem isSignedId isDriven2State ||
         !r.isGuaranteedTwoState widths isMem isSignedId isDriven2State then
        throw s!"SV 4-state case comparison '{op}' on potentially X/Z operands cannot be lowered to 2-state BitVec proof"
    else if op == "===z" || op == "===x" then
      l.validate2State widths isMem isSignedId isDriven2State
      if !l.isGuaranteedTwoState widths isMem isSignedId isDriven2State then
        throw s!"SV 4-state casez/casex comparison '{op}' on potentially X/Z selector cannot be lowered to 2-state BitVec proof"
      match r with
      | .lit .. | .fillLit .. => pure ()
      | _ =>
        r.validate2State widths isMem isSignedId isDriven2State
        if !r.isGuaranteedTwoState widths isMem isSignedId isDriven2State then
          throw s!"SV 4-state casez/casex pattern in '{op}' on non-literal potentially X/Z operand cannot be lowered to 2-state BitVec proof"
    else if op == "+" || op == "-" || op == "*" || op == "&" || op == "|" || op == "^" ||
            op == "~^" || op == "^~" || op == "<<" || op == ">>" || op == "<<<" || op == ">>>" ||
            op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=" ||
            op == "&&" || op == "||" then
      l.validate2State widths isMem isSignedId isDriven2State
      r.validate2State widths isMem isSignedId isDriven2State
    else
      throw s!"unsupported SV binary operator '{op}' in 2-state BitVec proof"
  | .ternary c t f => do
    c.validate2State widths isMem isSignedId isDriven2State
    t.validate2State widths isMem isSignedId isDriven2State
    f.validate2State widths isMem isSignedId isDriven2State

/-- Emits a Lean `BitVec` expression of exact width `Nat.max ctxW (e.selfWidth widths isMem)`. -/
partial def SVExpr.toLeanBV (widths : String → Nat) (renameIdent : String → String)
    (ctxW : Nat) (e : SVExpr)
    (isMem : String → Bool := fun _ => false)
    (isSignedId : String → Bool := fun _ => false)
    (ctxSigned? : Option Bool := none) : String :=
  let ctxSigned := ctxSigned?.getD (e.isSignedExpr isSignedId isMem)
  match e with
  | .lit w hv _ _ isSig =>
    let sw := Nat.max 1 w
    let outW := Nat.max ctxW sw
    emitResizeBV (isSig && ctxSigned) sw outW (emitHexBV sw hv)
  | .fillLit ch =>
    let w := Nat.max 1 ctxW
    if ch == '1' then s!"(BitVec.allOnes {w})" else s!"0#{w}"
  | .ident nm =>
    let sw := widths nm
    let outW := Nat.max ctxW sw
    emitResizeBV (isSignedId nm && ctxSigned) sw outW (renameIdent nm)
  | .signedCast arg =>
    let sw := arg.selfWidth widths isMem
    let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId (some (arg.isSignedExpr isSignedId isMem))
    emitResizeBV ctxSigned sw (Nat.max ctxW sw) inner
  | .unsignedCast arg =>
    let sw := arg.selfWidth widths isMem
    let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId (some (arg.isSignedExpr isSignedId isMem))
    emitSetWidth sw (Nat.max ctxW sw) inner
  | .widthCast w arg =>
    let sw := arg.selfWidth widths isMem
    let argSig := arg.isSignedExpr isSignedId isMem
    let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId (some argSig)
    let castStr := emitResizeBV argSig sw w inner
    emitResizeBV (argSig && ctxSigned) w (Nat.max ctxW w) castStr
  | .bitSel base idx =>
    let bw := base.selfWidth widths isMem
    let bs := base.toLeanBV widths renameIdent bw isMem isSignedId
    let core := s!"(BitVec.extractLsb' {idx} 1 ({bs}))"
    emitSetWidth 1 (Nat.max ctxW 1) core
  | .dynBitSel base idx =>
    let bw := base.selfWidth widths isMem
    let iw := idx.selfWidth widths isMem
    let idxSig := idx.isSignedExpr isSignedId isMem
    let sw := Nat.max bw iw
    let bs := emitSetWidth bw sw (base.toLeanBV widths renameIdent bw isMem isSignedId)
    let rawIdx := idx.toLeanBV widths renameIdent iw isMem isSignedId
    let is := emitSetWidth iw sw rawIdx
    let shifted := s!"(BitVec.extractLsb' 0 1 (({bs}) >>> ({is})))"
    let core :=
      if idxSig then s!"(if BitVec.slt ({rawIdx}) 0#{iw} then 0#1 else ({shifted}))"
      else shifted
    emitSetWidth 1 (Nat.max ctxW 1) core
  | .slice base hi lo =>
    let bw := base.selfWidth widths isMem
    let bs := base.toLeanBV widths renameIdent bw isMem isSignedId
    if hi ≥ lo then
      let len := hi - lo + 1
      let core := s!"(BitVec.extractLsb' {lo} {len} ({bs}))"
      emitSetWidth len (Nat.max ctxW len) core
    else
      let len := lo - hi + 1
      let bits := (List.range len).map fun k => s!"(BitVec.extractLsb' {hi + k} 1 ({bs}))"
      let cat := match bits with
        | [] => "0#1"
        | hd :: tl => tl.foldl (fun acc b => s!"({acc} ++ {b})") hd
      emitSetWidth len (Nat.max ctxW len) cat
  | .concat es =>
    let sw := e.selfWidth widths isMem
    let parts := es.map fun sub => sub.toLeanBV widths renameIdent (sub.selfWidth widths isMem) isMem isSignedId
    let core := match parts with
      | [] => "0#1"
      | hd :: tl => tl.foldl (fun acc x => s!"({acc} ++ {x})") hd
    emitSetWidth sw (Nat.max ctxW sw) core
  | .rep n sub =>
    let subW := sub.selfWidth widths isMem
    let coreSub := sub.toLeanBV widths renameIdent subW isMem isSignedId
    let sw := n * subW
    let parts := List.replicate n coreSub
    let core := match parts with
      | [] => "0#1"
      | hd :: tl => tl.foldl (fun acc x => s!"({acc} ++ {x})") hd
    emitSetWidth sw (Nat.max ctxW sw) core
  | .unary op arg =>
    let sw := arg.selfWidth widths isMem
    match op with
    | "+" =>
      let w := Nat.max ctxW sw
      let effSig := arg.isSignedExpr isSignedId isMem && ctxSigned
      arg.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
    | "-" =>
      let w := Nat.max ctxW sw
      let effSig := arg.isSignedExpr isSignedId isMem && ctxSigned
      let inner := arg.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
      s!"(-({inner}))"
    | "~" =>
      let w := Nat.max ctxW sw
      let effSig := arg.isSignedExpr isSignedId isMem && ctxSigned
      let inner := arg.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
      s!"(~~~({inner}))"
    | "!" =>
      let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId
      let b1 := s!"(if ({inner}) == 0#{sw} then 1#1 else 0#1)"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "&" =>
      let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId
      let b1 := s!"(if ({inner}) == BitVec.allOnes {sw} then 1#1 else 0#1)"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "|" =>
      let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId
      let b1 := s!"(if ({inner}) != 0#{sw} then 1#1 else 0#1)"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "^" =>
      let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId
      let b1 := emitParity sw inner
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "~&" =>
      let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId
      let b1 := s!"(~~~(if ({inner}) == BitVec.allOnes {sw} then 1#1 else 0#1))"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "~|" =>
      let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId
      let b1 := s!"(~~~(if ({inner}) != 0#{sw} then 1#1 else 0#1))"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "~^" | "^~" =>
      let inner := arg.toLeanBV widths renameIdent sw isMem isSignedId
      let b1 := s!"(~~~({emitParity sw inner}))"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | _ => s!"0#{Nat.max 1 ctxW}"
  | .bin op l r =>
    match op with
    | "===z" | "===x" =>
      let cmpW := Nat.max 1 (Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem))
      let bothSig := l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem
      let ls := l.toLeanBV widths renameIdent cmpW isMem isSignedId (some bothSig)
      let condStr := match r with
        | .lit rw hv zv xv rSig =>
          let sw := Nat.max 1 rw
          let base := Vec4.fromHexMasks sw hv zv (zv != "0") xv (xv != "0")
          let rv := resizeVecCtx (rSig && bothSig) base cmpW
          if op == "===z" && rv.any (· == Bit4.BX) then
            "false"
          else
            let isWild (b : Bit4) : Bool := b == Bit4.BZ || (op == "===x" && b == Bit4.BX)
            let (careMask, patVal, _) := rv.foldl (fun (mAcc, vAcc, bitPos) b =>
              let m' := if isWild b then mAcc else mAcc ||| (1 <<< bitPos)
              let v' := if b == Bit4.B1 then vAcc ||| (1 <<< bitPos) else vAcc
              (m', v', bitPos + 1)) (0, 0, 0)
            let allMask := (1 <<< cmpW) - 1
            if careMask == 0 then "true"
            else if careMask == allMask then s!"({ls}) == ({patVal}#{cmpW})"
            else s!"(({ls}) &&& ({careMask}#{cmpW})) == ({patVal}#{cmpW})"
        | .fillLit ch =>
          if ch == 'z' || ch == 'Z' || ch == '?' || (op == "===x" && (ch == 'x' || ch == 'X')) then
            "true"
          else if ch == 'x' || ch == 'X' then
            "false"
          else
            let rs := r.toLeanBV widths renameIdent cmpW isMem isSignedId (some bothSig)
            s!"({ls}) == ({rs})"
        | _ =>
          let rs := r.toLeanBV widths renameIdent cmpW isMem isSignedId (some bothSig)
          s!"({ls}) == ({rs})"
      let b1 := s!"(if {condStr} then 1#1 else 0#1)"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "==" | "!=" | "===" | "!==" | "<" | "<=" | ">" | ">=" =>
      let cmpW := Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem)
      let bothSig := l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem
      let ls := l.toLeanBV widths renameIdent cmpW isMem isSignedId (some bothSig)
      let rs := r.toLeanBV widths renameIdent cmpW isMem isSignedId (some bothSig)
      let condStr := match op with
        | "==" | "===" => s!"({ls}) == ({rs})"
        | "!=" | "!==" => s!"({ls}) != ({rs})"
        | "<"  => if bothSig then s!"BitVec.slt ({ls}) ({rs})" else s!"BitVec.ult ({ls}) ({rs})"
        | "<=" => if bothSig then s!"BitVec.sle ({ls}) ({rs})" else s!"BitVec.ule ({ls}) ({rs})"
        | ">"  => if bothSig then s!"BitVec.slt ({rs}) ({ls})" else s!"BitVec.ult ({rs}) ({ls})"
        | ">=" => if bothSig then s!"BitVec.sle ({rs}) ({ls})" else s!"BitVec.ule ({rs}) ({ls})"
        | _ => "false"
      let b1 := s!"(if {condStr} then 1#1 else 0#1)"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "&&" =>
      let lw := l.selfWidth widths isMem
      let rw := r.selfWidth widths isMem
      let ls := l.toLeanBV widths renameIdent lw isMem isSignedId
      let rs := r.toLeanBV widths renameIdent rw isMem isSignedId
      let b1 := s!"(if ({ls}) != 0#{lw} && ({rs}) != 0#{rw} then 1#1 else 0#1)"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "||" =>
      let lw := l.selfWidth widths isMem
      let rw := r.selfWidth widths isMem
      let ls := l.toLeanBV widths renameIdent lw isMem isSignedId
      let rs := r.toLeanBV widths renameIdent rw isMem isSignedId
      let b1 := s!"(if ({ls}) != 0#{lw} || ({rs}) != 0#{rw} then 1#1 else 0#1)"
      emitSetWidth 1 (Nat.max ctxW 1) b1
    | "<<" | ">>" | "<<<" | ">>>" =>
      let w := Nat.max ctxW (l.selfWidth widths isMem)
      let effSig := l.isSignedExpr isSignedId isMem && ctxSigned
      let rw := r.selfWidth widths isMem
      let m := Nat.max w rw
      let lsRaw := l.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
      let rsRaw := r.toLeanBV widths renameIdent rw isMem isSignedId
      let rs := emitSetWidth rw m rsRaw
      let sh :=
        if op == "<<" || op == "<<<" then
          let ls := emitSetWidth w m lsRaw
          s!"(({ls}) <<< ({rs}))"
        else if op == ">>>" && effSig then
          let ls := emitResizeBV true w m lsRaw
          s!"(BitVec.sshiftRight' ({ls}) ({rs}))"
        else
          let ls := emitSetWidth w m lsRaw
          s!"(({ls}) >>> ({rs}))"
      emitSetWidth m w sh
    | _ =>
      let w := Nat.max ctxW (Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem))
      let effSig := (l.isSignedExpr isSignedId isMem && r.isSignedExpr isSignedId isMem) && ctxSigned
      let ls := l.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
      let rs := r.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
      match op with
      | "+" => s!"(({ls}) + ({rs}))"
      | "-" => s!"(({ls}) - ({rs}))"
      | "*" => s!"(({ls}) * ({rs}))"
      | "&" => s!"(({ls}) &&& ({rs}))"
      | "|" => s!"(({ls}) ||| ({rs}))"
      | "^" => s!"(({ls}) ^^^ ({rs}))"
      | "~^" | "^~" => s!"(~~~(({ls}) ^^^ ({rs})))"
      | _ => s!"0#{w}"
  | .ternary c t f =>
    let w := Nat.max ctxW (Nat.max (t.selfWidth widths isMem) (f.selfWidth widths isMem))
    let effSig := (t.isSignedExpr isSignedId isMem && f.isSignedExpr isSignedId isMem) && ctxSigned
    let cw := c.selfWidth widths isMem
    let cs := c.toLeanBV widths renameIdent cw isMem isSignedId
    let ts := t.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
    let fs := f.toLeanBV widths renameIdent w isMem isSignedId (some effSig)
    s!"(if ({cs}) != 0#{cw} then ({ts}) else ({fs}))"

/-- Evaluates `e` in an assignment context of destination width `targetW` and truncates
    or extends per IEEE 1800 so the returned Lean expression always has exact type `BitVec targetW`. -/
def SVExpr.toLeanBVForTarget (widths : String → Nat) (renameIdent : String → String)
    (targetW : Nat) (e : SVExpr)
    (isMem : String → Bool := fun _ => false)
    (isSignedId : String → Bool := fun _ => false) : String :=
  let sw := e.selfWidth widths isMem
  let evalW := Nat.max targetW sw
  let raw := e.toLeanBV widths renameIdent targetW isMem isSignedId (some (e.isSignedExpr isSignedId isMem))
  emitSetWidth evalW targetW raw

end NSX.SV
