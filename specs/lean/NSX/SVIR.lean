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
  | lit (width : Option Nat) (valHex : String) (zMaskHex : String := "0") (xMaskHex : String := "0")
  | ident (name : String)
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
  | nonblock (target : String) (rhs : SVExpr)
  | regBlock (target : String) (rhs : SVExpr)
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
  dir : String -- "input" | "output"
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
  assigns : List SVContAssign
  alwaysBlocks : List SVAlways
  initialBlocks : List SVStmt := []
  deriving Repr

def SVModule.widthLookup (m : SVModule) : String → Nat :=
  let map :=
    (m.ports.map fun p => (p.name, p.width)) ++
    (m.wires.map fun w => (w.name, w.width)) ++
    (m.regs.map fun r => (r.name, r.width)) ++
    (m.mems.map fun mm => (mm.name, mm.width))
  fun nm => (map.find? (·.1 == nm)).map (·.2) |>.getD 1

def SVModule.isMem (m : SVModule) (nm : String) : Bool :=
  m.mems.any (·.name == nm)

partial def SVExpr.selfWidth (widths : String → Nat) (isMem : String → Bool := fun _ => false) : SVExpr → Nat
  | .lit (some w) _ _ _ => w
  | .lit none _ _ _ => 32
  | .ident nm => widths nm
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
    | "==" | "!=" | "===" | "!==" | "<" | "<=" | ">" | ">=" | "&&" | "||" => 1
    | "<<" | ">>" | "<<<" | ">>>" => l.selfWidth widths isMem
    | _ => Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem)
  | .ternary _ t f => Nat.max (t.selfWidth widths isMem) (f.selfWidth widths isMem)

partial def SVExpr.eval4 (widths : String → Nat) (env : CoreIR.Env4) (ctxW : Nat)
    (isMem : String → Bool := fun _ => false) : SVExpr → Vec4
  | .lit (some w) hv zv xv =>
    Vec4.fromHexMasks w hv zv (zv != "0") xv (xv != "0")
  | .lit none hv zv xv =>
    let w := if ctxW > 0 then ctxW else 32
    Vec4.fromHexMasks w hv zv (zv != "0") xv (xv != "0")
  | .ident nm => Vec4.resizeUnsigned (CoreIR.lookupEnv4 env nm (widths nm)) (Nat.max ctxW (widths nm))
  | .bitSel base idx =>
    match base with
    | .ident nm =>
      if isMem nm then
        let mw := widths nm
        let v := CoreIR.lookupMem4 env nm mw (Vec4.ofNat 32 idx)
        Vec4.resizeUnsigned v (Nat.max ctxW mw)
      else
        let bv := base.eval4 widths env 0 isMem
        let b := [bv.getD idx Bit4.BX]
        if ctxW > 1 then Vec4.resizeUnsigned b ctxW else b
    | _ =>
      let bv := base.eval4 widths env 0 isMem
      let b := [bv.getD idx Bit4.BX]
      if ctxW > 1 then Vec4.resizeUnsigned b ctxW else b
  | .dynBitSel base idx =>
    match base with
    | .ident nm =>
      if isMem nm then
        let mw := widths nm
        let iv := idx.eval4 widths env (idx.selfWidth widths isMem) isMem
        let v := CoreIR.lookupMem4 env nm mw iv
        Vec4.resizeUnsigned v (Nat.max ctxW mw)
      else
        let bv := base.eval4 widths env 0 isMem
        let iv := idx.eval4 widths env (idx.selfWidth widths isMem) isMem
        let b := Vec4.bitSelect bv iv
        if ctxW > 1 then Vec4.resizeUnsigned b ctxW else b
    | _ =>
      let bv := base.eval4 widths env 0 isMem
      let iv := idx.eval4 widths env (idx.selfWidth widths isMem) isMem
      let b := Vec4.bitSelect bv iv
      if ctxW > 1 then Vec4.resizeUnsigned b ctxW else b
  | .slice base hi lo =>
    let bv := base.eval4 widths env 0 isMem
    let sl := Vec4.slice bv hi lo
    Vec4.resizeUnsigned sl (Nat.max ctxW sl.length)
  | .concat es =>
    let parts := es.map fun e => e.eval4 widths env (e.selfWidth widths isMem) isMem
    let c := Vec4.concatMany parts
    Vec4.resizeUnsigned c (Nat.max ctxW c.length)
  | .rep n e =>
    let sw := e.selfWidth widths isMem
    let ev := e.eval4 widths env sw isMem
    let parts := List.replicate n ev
    let c := Vec4.concatMany parts
    Vec4.resizeUnsigned c (Nat.max ctxW c.length)
  | .unary op arg =>
    let sw := arg.selfWidth widths isMem
    match op with
    | "+" => arg.eval4 widths env (Nat.max ctxW sw) isMem
    | "~" =>
      let w := Nat.max ctxW sw
      Vec4.bitNot (arg.eval4 widths env w isMem)
    | "!" =>
      let v := arg.eval4 widths env sw isMem
      let res := [Bit4.not (Vec4.truth v)]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "&" =>
      let v := arg.eval4 widths env sw isMem
      let res := [Vec4.redAnd v]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "|" =>
      let v := arg.eval4 widths env sw isMem
      let res := [Vec4.redOr v]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "^" =>
      let v := arg.eval4 widths env sw isMem
      let res := [Vec4.redXor v]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "~&" =>
      let v := arg.eval4 widths env sw isMem
      let res := [Bit4.not (Vec4.redAnd v)]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "~|" =>
      let v := arg.eval4 widths env sw isMem
      let res := [Bit4.not (Vec4.redOr v)]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "~^" | "^~" =>
      let v := arg.eval4 widths env sw isMem
      let res := [Bit4.not (Vec4.redXor v)]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | _ => Vec4.allX (Nat.max 1 ctxW)
  | .bin op l r =>
    match op with
    | "==" | "!=" | "<" | "<=" | ">" | ">=" =>
      let cmpW := Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem)
      let lv := l.eval4 widths env cmpW isMem
      let rv := r.eval4 widths env cmpW isMem
      let pred := match op with
        | "==" => "eq"
        | "!=" => "ne"
        | "<" => "ult"
        | "<=" => "ule"
        | ">" => "ugt"
        | ">=" => "uge"
        | _ => "eq"
      let res := Vec4.cmp pred lv rv
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "&&" =>
      let lv := l.eval4 widths env (l.selfWidth widths isMem) isMem
      let rv := r.eval4 widths env (r.selfWidth widths isMem) isMem
      let res := [Bit4.and (Vec4.truth lv) (Vec4.truth rv)]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "||" =>
      let lv := l.eval4 widths env (l.selfWidth widths isMem) isMem
      let rv := r.eval4 widths env (r.selfWidth widths isMem) isMem
      let res := [Bit4.or (Vec4.truth lv) (Vec4.truth rv)]
      if ctxW > 1 then Vec4.resizeUnsigned res ctxW else res
    | "<<" | ">>" | "<<<" | ">>>" =>
      let w := Nat.max ctxW (l.selfWidth widths isMem)
      let lv := l.eval4 widths env w isMem
      let rv := r.eval4 widths env (r.selfWidth widths isMem) isMem
      if op == "<<" || op == "<<<" then Vec4.shl lv rv w
      else Vec4.shr lv rv w
    | _ =>
      let w := Nat.max ctxW (Nat.max (l.selfWidth widths isMem) (r.selfWidth widths isMem))
      let lv := l.eval4 widths env w isMem
      let rv := r.eval4 widths env w isMem
      match op with
      | "+" => Vec4.add lv rv w
      | "-" => Vec4.sub lv rv w
      | "*" => Vec4.mul lv rv w
      | "&" => Vec4.bitwiseBin Bit4.and lv rv w
      | "|" => Vec4.bitwiseBin Bit4.or lv rv w
      | "^" => Vec4.bitwiseBin Bit4.xor lv rv w
      | "~^" | "^~" => Vec4.bitNot (Vec4.bitwiseBin Bit4.xor lv rv w)
      | _ => Vec4.allX w
  | .ternary c t f =>
    let w := Nat.max ctxW (Nat.max (t.selfWidth widths isMem) (f.selfWidth widths isMem))
    let cv := c.eval4 widths env (c.selfWidth widths isMem) isMem
    Vec4.mux cv (t.eval4 widths env w isMem) (f.eval4 widths env w isMem) w

structure SVSimState where
  inputs : CoreIR.Env4
  regs : CoreIR.Env4
  mems : List (String × List Vec4) := []
  hasRunNormalTick : Bool := false
  stopped : Bool := false
  deriving Repr

def SVModule.isInoutPort (m : SVModule) (name : String) : Bool :=
  m.ports.any fun p => p.dir == "inout" && p.name == name

def SVModule.evalCombEnv (m : SVModule) (st : SVSimState) : CoreIR.Env4 :=
  let wl := m.widthLookup
  let im := m.isMem
  let env0 := st.inputs ++ st.regs ++ CoreIR.encodeMemEnv st.mems
  let isResolved (nm : String) : Bool :=
    m.isInoutPort nm || (m.assigns.filter (·.target == nm)).length ≥ 2
  let resolvedTargets : List String :=
    (m.assigns.map (·.target)).foldl (fun acc t =>
      if isResolved t && !acc.contains t then acc ++ [t] else acc) []
  let simpleAssigns := m.assigns.filter fun a => !isResolved a.target
  let evalPass (env : CoreIR.Env4) : CoreIR.Env4 :=
    let envW := m.wires.foldl (fun acc w =>
      match w.initExpr? with
      | some e => CoreIR.setEnv4 acc w.name (e.eval4 wl acc w.width im)
      | none => acc) env
    let envA := simpleAssigns.foldl (fun acc a =>
      let tw := wl a.target
      CoreIR.setEnv4 acc a.target (a.expr.eval4 wl acc tw im)) envW
    resolvedTargets.foldl (fun acc t =>
      let tw := wl t
      let base :=
        if m.isInoutPort t then CoreIR.lookupEnv4 st.inputs t tw
        else Vec4.allZ tw
      let drvExprs := (m.assigns.filter (·.target == t)).map (·.expr)
      let res := drvExprs.foldl (fun cur e =>
        Vec4.resolve cur (e.eval4 wl acc tw im) tw) base
      CoreIR.setEnv4 acc t res) envA
  evalPass (evalPass (evalPass (evalPass env0)))

inductive SVUpdate where
  | regUpd (name : String) (v : Vec4)
  | memUpd (name : String) (addr : Vec4) (v : Vec4)
  deriving Repr

partial def execSVStmt (m : SVModule) (env : CoreIR.Env4) : SVStmt → List SVUpdate
  | .block stmts => stmts.foldl (fun acc s => acc ++ execSVStmt m env s) []
  | .nonblock target rhs =>
    let tw := m.widthLookup target
    [.regUpd target (rhs.eval4 m.widthLookup env tw m.isMem)]
  | .regBlock target rhs =>
    let tw := m.widthLookup target
    [.regUpd target (rhs.eval4 m.widthLookup env tw m.isMem)]
  | .memNonblock target addr rhs =>
    let tw := m.widthLookup target
    let aw := addr.selfWidth m.widthLookup m.isMem
    let av := addr.eval4 m.widthLookup env aw m.isMem
    let rv := rhs.eval4 m.widthLookup env tw m.isMem
    [.memUpd target av rv]
  | .memBlock target addr rhs =>
    let tw := m.widthLookup target
    let aw := addr.selfWidth m.widthLookup m.isMem
    let av := addr.eval4 m.widthLookup env aw m.isMem
    let rv := rhs.eval4 m.widthLookup env tw m.isMem
    [.memUpd target av rv]
  | .noop => []
  | .ifElse cond tStmt fStmt? =>
    let cv := cond.eval4 m.widthLookup env (cond.selfWidth m.widthLookup m.isMem) m.isMem
    match Vec4.truth cv with
    | Bit4.B1 => execSVStmt m env tStmt
    | Bit4.B0 =>
      match fStmt? with
      | some fs => execSVStmt m env fs
      | none => []
    | _ => []

def setMemWord (mems : List (String × List Vec4)) (nm : String) (idx : Nat) (v : Vec4) :
    List (String × List Vec4) :=
  mems.map fun (mn, words) =>
    if mn == nm && idx < words.length then
      (mn, words.set idx (Vec4.resizeUnsigned v words[idx]!.length))
    else (mn, words)

def applySVUpdates (regs : CoreIR.Env4) (mems : List (String × List Vec4)) (upds : List SVUpdate) :
    CoreIR.Env4 × List (String × List Vec4) :=
  upds.foldl (fun (rEnv, mEnv) u =>
    match u with
    | .regUpd nm v => (CoreIR.setEnv4 rEnv nm v, mEnv)
    | .memUpd nm av v =>
      match av.toNat? with
      | some idx => (rEnv, setMemWord mEnv nm idx v)
      | none => (rEnv, mEnv)) (regs, mems)

def sensFired (m : SVModule) (env : CoreIR.Env4) (s : SVSens) : Bool :=
  let v := s.sig.eval4 m.widthLookup env (s.sig.selfWidth m.widthLookup m.isMem) m.isMem
  match s.edge with
  | .posedge => Vec4.truth v == Bit4.B1
  | .negedge => Vec4.truth v == Bit4.B0

def applyAsyncBlocks (m : SVModule) (st : SVSimState) : SVSimState :=
  let asyncs := m.alwaysBlocks.filter (fun ab => ab.sens.length ≥ 2)
  if asyncs.isEmpty then st
  else
    let env := m.evalCombEnv st
    let updates := asyncs.foldl (fun acc ab =>
      let rstSens := ab.sens.drop 1
      if rstSens.any (sensFired m env ·) then
        acc ++ execSVStmt m env ab.body
      else acc) []
    let (regs', mems') := applySVUpdates st.regs st.mems updates
    { st with regs := regs', mems := mems' }

def sensTransitioned (m : SVModule) (prevEnv nextEnv : CoreIR.Env4) (s : SVSens) : Bool :=
  let w := s.sig.selfWidth m.widthLookup m.isMem
  let vPrev := Vec4.truth (s.sig.eval4 m.widthLookup prevEnv w m.isMem)
  let vNext := Vec4.truth (s.sig.eval4 m.widthLookup nextEnv w m.isMem)
  match s.edge with
  | .posedge => vPrev == Bit4.B0 && vNext == Bit4.B1
  | .negedge => vPrev == Bit4.B1 && vNext == Bit4.B0

def SVModule.stepOnClockTransition (m : SVModule) (prevEnv : CoreIR.Env4) (st : SVSimState) : SVSimState :=
  let nextEnv := m.evalCombEnv st
  let fired := m.alwaysBlocks.filter fun ab =>
    match ab.sens.head? with
    | some s => sensTransitioned m prevEnv nextEnv s
    | none => false
  if fired.isEmpty then st
  else
    let updates := fired.foldl (fun acc ab => acc ++ execSVStmt m nextEnv ab.body) []
    let (regs', mems') := applySVUpdates st.regs st.mems updates
    { st with regs := regs', mems := mems' }

def SVModule.stepTickWithClock (m : SVModule) (cfg : CoreIR.CompileConfig) (st : SVSimState) : SVSimState :=
  let stEff := applyAsyncBlocks m st
  let hasTopClk := m.ports.any fun p => p.name == cfg.clockName
  if !hasTopClk then
    stEff
  else
    let inactiveClk := if cfg.clockEdge == .rising then [Bit4.B0] else [Bit4.B1]
    let activeClk := if cfg.clockEdge == .rising then [Bit4.B1] else [Bit4.B0]
    let envLow := m.evalCombEnv { stEff with inputs := CoreIR.setEnv4 stEff.inputs cfg.clockName inactiveClk }
    let envHigh := m.evalCombEnv { stEff with inputs := CoreIR.setEnv4 stEff.inputs cfg.clockName activeClk }
    let envCur := m.evalCombEnv stEff
    let fired := m.alwaysBlocks.filter fun ab =>
      match ab.sens.head? with
      | some s => sensTransitioned m envLow envHigh s
      | none => false
    let updates := fired.foldl (fun acc ab => acc ++ execSVStmt m envCur ab.body) []
    let (regs', mems') := applySVUpdates stEff.regs stEff.mems updates
    { stEff with regs := regs', mems := mems' }

def SVModule.stepTick (m : SVModule) (st : SVSimState) : SVSimState :=
  let stEff := applyAsyncBlocks m st
  let env := m.evalCombEnv stEff
  let updates := m.alwaysBlocks.foldl (fun acc ab => acc ++ execSVStmt m env ab.body) []
  let (regs', mems') := applySVUpdates stEff.regs stEff.mems updates
  { stEff with regs := regs', mems := mems' }

def SVModule.initState (m : SVModule) (cfg : CoreIR.CompileConfig) (rstBit : Bit4) : SVSimState :=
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
  let env0 := m.evalCombEnv st0
  let initUpds := m.initialBlocks.foldl (fun acc st => acc ++ execSVStmt m env0 st) []
  let (regs1, mems1) := applySVUpdates st0.regs st0.mems initUpds
  applyAsyncBlocks m { st0 with regs := regs1, mems := mems1 }

-- Lean BitVec code emission helpers for Translation Validation (`nsx-tv`)

def emitHexBV (w : Nat) (hex : String) : String :=
  let n := Vec4.parseHexNat hex
  s!"({n}#{w})"

def emitSetWidth (fromW toW : Nat) (e : String) : String :=
  if fromW == toW then e else s!"(BitVec.setWidth {toW} ({e}))"

def emitParity (w : Nat) (e : String) : String :=
  let terms := (List.range w).map fun i => s!"(BitVec.extractLsb' {i} 1 ({e}))"
  match terms with
  | [] => "0#1"
  | t :: ts => ts.foldl (fun acc x => s!"({acc} ^^^ {x})") t

partial def SVExpr.toLeanBV (widths : String → Nat) (renameIdent : String → String)
    (ctxW : Nat) (e : SVExpr) : String :=
  match e with
  | .lit (some w) hv _ _ => emitHexBV w hv
  | .lit none hv _ _ => emitHexBV (if ctxW > 0 then ctxW else 32) hv
  | .ident nm =>
    let w := Nat.max ctxW (widths nm)
    emitSetWidth (widths nm) w (renameIdent nm)
  | .bitSel base idx =>
    let bw := base.selfWidth widths
    let bs := base.toLeanBV widths renameIdent bw
    let core := s!"(BitVec.extractLsb' {idx} 1 ({bs}))"
    if ctxW > 1 then emitSetWidth 1 ctxW core else core
  | .dynBitSel base idx =>
    let bw := base.selfWidth widths
    let iw := idx.selfWidth widths
    let sw := Nat.max bw iw
    let bs := emitSetWidth bw sw (base.toLeanBV widths renameIdent bw)
    let is := emitSetWidth iw sw (idx.toLeanBV widths renameIdent iw)
    let core := s!"(BitVec.extractLsb' 0 1 (({bs}) >>> ({is})))"
    if ctxW > 1 then emitSetWidth 1 ctxW core else core
  | .slice base hi lo =>
    let bw := base.selfWidth widths
    let bs := base.toLeanBV widths renameIdent bw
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
    let sw := e.selfWidth widths
    let parts := es.map fun sub => sub.toLeanBV widths renameIdent (sub.selfWidth widths)
    let core := match parts with
      | [] => "0#1"
      | hd :: tl => tl.foldl (fun acc x => s!"({acc} ++ {x})") hd
    emitSetWidth sw (Nat.max ctxW sw) core
  | .rep n sub =>
    let subW := sub.selfWidth widths
    let coreSub := sub.toLeanBV widths renameIdent subW
    let sw := n * subW
    let parts := List.replicate n coreSub
    let core := match parts with
      | [] => "0#1"
      | hd :: tl => tl.foldl (fun acc x => s!"({acc} ++ {x})") hd
    emitSetWidth sw (Nat.max ctxW sw) core
  | .unary op arg =>
    let sw := arg.selfWidth widths
    match op with
    | "+" => arg.toLeanBV widths renameIdent (Nat.max ctxW sw)
    | "~" =>
      let w := Nat.max ctxW sw
      let inner := arg.toLeanBV widths renameIdent w
      s!"(~~~({inner}))"
    | "!" =>
      let inner := arg.toLeanBV widths renameIdent sw
      let b1 := s!"(if ({inner}) == 0#{sw} then 1#1 else 0#1)"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "&" =>
      let inner := arg.toLeanBV widths renameIdent sw
      let b1 := s!"(if ({inner}) == BitVec.allOnes {sw} then 1#1 else 0#1)"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "|" =>
      let inner := arg.toLeanBV widths renameIdent sw
      let b1 := s!"(if ({inner}) != 0#{sw} then 1#1 else 0#1)"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "^" =>
      let inner := arg.toLeanBV widths renameIdent sw
      let b1 := emitParity sw inner
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "~&" =>
      let inner := arg.toLeanBV widths renameIdent sw
      let b1 := s!"(~~~(if ({inner}) == BitVec.allOnes {sw} then 1#1 else 0#1))"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "~|" =>
      let inner := arg.toLeanBV widths renameIdent sw
      let b1 := s!"(~~~(if ({inner}) != 0#{sw} then 1#1 else 0#1))"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "~^" | "^~" =>
      let inner := arg.toLeanBV widths renameIdent sw
      let b1 := s!"(~~~({emitParity sw inner}))"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | _ => s!"0#{Nat.max 1 ctxW}"
  | .bin op l r =>
    match op with
    | "==" | "!=" | "<" | "<=" | ">" | ">=" =>
      let cmpW := Nat.max (l.selfWidth widths) (r.selfWidth widths)
      let ls := l.toLeanBV widths renameIdent cmpW
      let rs := r.toLeanBV widths renameIdent cmpW
      let condStr := match op with
        | "==" => s!"({ls}) == ({rs})"
        | "!=" => s!"({ls}) != ({rs})"
        | "<"  => s!"BitVec.ult ({ls}) ({rs})"
        | "<=" => s!"BitVec.ule ({ls}) ({rs})"
        | ">"  => s!"BitVec.ult ({rs}) ({ls})"
        | ">=" => s!"BitVec.ule ({rs}) ({ls})"
        | _ => "false"
      let b1 := s!"(if {condStr} then 1#1 else 0#1)"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "&&" =>
      let lw := l.selfWidth widths
      let rw := r.selfWidth widths
      let ls := l.toLeanBV widths renameIdent lw
      let rs := r.toLeanBV widths renameIdent rw
      let b1 := s!"(if ({ls}) != 0#{lw} && ({rs}) != 0#{rw} then 1#1 else 0#1)"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "||" =>
      let lw := l.selfWidth widths
      let rw := r.selfWidth widths
      let ls := l.toLeanBV widths renameIdent lw
      let rs := r.toLeanBV widths renameIdent rw
      let b1 := s!"(if ({ls}) != 0#{lw} || ({rs}) != 0#{rw} then 1#1 else 0#1)"
      if ctxW > 1 then emitSetWidth 1 ctxW b1 else b1
    | "<<" | ">>" | "<<<" | ">>>" =>
      let w := Nat.max ctxW (l.selfWidth widths)
      let rw := r.selfWidth widths
      let m := Nat.max w rw
      let ls := emitSetWidth w m (l.toLeanBV widths renameIdent w)
      let rs := emitSetWidth rw m (r.toLeanBV widths renameIdent rw)
      let sh := if op == "<<" || op == "<<<" then s!"(({ls}) <<< ({rs}))"
                else s!"(({ls}) >>> ({rs}))"
      emitSetWidth m w sh
    | _ =>
      let w := Nat.max ctxW (Nat.max (l.selfWidth widths) (r.selfWidth widths))
      let ls := l.toLeanBV widths renameIdent w
      let rs := r.toLeanBV widths renameIdent w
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
    let w := Nat.max ctxW (Nat.max (t.selfWidth widths) (f.selfWidth widths))
    let cw := c.selfWidth widths
    let cs := c.toLeanBV widths renameIdent cw
    let ts := t.toLeanBV widths renameIdent w
    let fs := f.toLeanBV widths renameIdent w
    s!"(if ({cs}) != 0#{cw} then ({ts}) else ({fs}))"

end NSX.SV
