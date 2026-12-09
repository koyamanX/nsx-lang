-- SPDX-License-Identifier: Apache-2.0
import Lean.Data.Json
import NSX.FourState

/-!
# NSX CoreIR AST・JSON 読込・4状態1サイクル操作意味論・2状態 BitVec 評価
-/

namespace NSX.CoreIR

inductive ClockEdge where | rising | falling deriving DecidableEq, Repr
inductive ResetPolarity where | activeHigh | activeLow deriving DecidableEq, Repr
inductive ResetMode where | async | sync deriving DecidableEq, Repr

structure CompileConfig where
  clockEdge : ClockEdge := .rising
  resetPolarity : ResetPolarity := .activeHigh
  resetMode : ResetMode := .async
  clockName : String := "m_clock"
  resetName : String := "p_reset"
  deriving DecidableEq, Repr

structure PortDecl where
  name : String
  dir : String
  width : Nat
  isImplicit : Bool := false
  role : String := ""
  deriving DecidableEq, Repr

inductive Expr where
  | const (width : Nat) (hexVal zMaskHex : String) (hasZ : Bool) (xMaskHex : String := "0") (hasX : Bool := false)
  | input (width : Nat) (name : String)
  | wire (width : Nat) (name : String)
  | reg (width : Nat) (name : String)
  | resize (width : Nat) (isSigned : Bool) (arg : Expr)
  | slice (width : Nat) (msb lsb : Nat) (arg : Expr)
  | bitSel (width : Nat) (base idx : Expr)
  | concat (width : Nat) (args : List Expr)
  | binOp (op : String) (width : Nat) (lhs rhs : Expr)
  | notOp (width : Nat) (arg : Expr)
  | cmpOp (pred : String) (lhs rhs : Expr)
  | reduceOp (kind : String) (arg : Expr)
  | mux (width : Nat) (cond tVal fVal : Expr)
  | memRead (width : Nat) (name : String) (addr : Expr)
  | resolve (width : Nat) (args : List Expr)
  deriving Repr

def Expr.width : Expr → Nat
  | .const w _ _ _ _ _ => w
  | .input w _ => w
  | .wire w _ => w
  | .reg w _ => w
  | .resize w _ _ => w
  | .slice w _ _ _ => w
  | .bitSel _ _ _ => 1
  | .concat w _ => w
  | .binOp _ w _ _ => w
  | .notOp w _ => w
  | .cmpOp _ _ _ => 1
  | .reduceOp _ _ => 1
  | .mux w _ _ _ => w
  | .memRead w _ _ => w
  | .resolve w _ => w

structure GuardedValue where
  guard : Expr
  value : Expr
  deriving Repr

structure WireDecl where
  name : String
  width : Nat
  drives : List GuardedValue
  deriving Repr

structure RegDecl where
  name : String
  width : Nat
  hasInit : Bool
  initHex : String
  initZMaskHex : String
  initHasZ : Bool
  clockSignal : String := ""
  resetSignal : String := ""
  hasReset : Bool := true
  writes : List GuardedValue
  deriving Repr

structure MemWrite where
  guard : Expr
  addr : Expr
  data : Expr
  deriving Repr

structure MemDecl where
  name : String
  depth : Nat
  width : Nat
  hasInit : Bool := false
  initHex : List String := []
  initZMaskHex : List String := []
  initHasZ : List Bool := []
  clockSignal : String := ""
  resetSignal : String := ""
  hasReset : Bool := true
  writes : List MemWrite := []
  deriving Repr

structure OutputDecl where
  name : String
  width : Nat
  drives : List GuardedValue
  deriving Repr

structure SimTask where
  kind : String
  hasFormat : Bool := false
  formatStr : String := ""
  guard : Expr
  args : List Expr := []
  deriving Repr

structure Module where
  name : String
  isInterface : Bool
  config : CompileConfig
  ports : List PortDecl
  wires : List WireDecl
  registers : List RegDecl
  outputs : List OutputDecl
  inouts : List OutputDecl := []
  hasExternalInstances : Bool := false
  requirements : List String
  memories : List MemDecl := []
  simTasks : List SimTask := []
  deriving Repr

private def jsonField? (j : Lean.Json) (k : String) : Option Lean.Json :=
  match j.getObjVal? k with
  | .ok v => some v
  | .error _ => none

private def getStr (j : Lean.Json) (k : String) : Except String String := do
  let v ← j.getObjVal? k
  v.getStr?

private def getNat (j : Lean.Json) (k : String) : Except String Nat := do
  let v ← j.getObjVal? k
  v.getNat?

private def getBool (j : Lean.Json) (k : String) (defaultVal : Bool := false) : Bool :=
  match j.getObjVal? k with
  | .ok v => v.getBool?.toOption.getD defaultVal
  | .error _ => defaultVal

partial def parseExpr (j : Lean.Json) : Except String Expr := do
  let op ← getStr j "op"
  let w ← getNat j "width"
  match op with
  | "const" =>
    let hv ← getStr j "hex_val"
    let zv ← getStr j "z_mask_hex"
    let hz := getBool j "has_z" false
    let xv := (getStr j "x_mask_hex").toOption.getD "0"
    let hx := getBool j "has_x" false
    return .const w hv zv hz xv hx
  | "input" => return .input w (← getStr j "name")
  | "wire" => return .wire w (← getStr j "name")
  | "reg" => return .reg w (← getStr j "name")
  | "resize" =>
    let s := getBool j "signed" false
    let arg ← parseExpr (← j.getObjVal? "arg")
    return .resize w s arg
  | "slice" =>
    let msb ← getNat j "msb"
    let lsb ← getNat j "lsb"
    let arg ← parseExpr (← j.getObjVal? "arg")
    return .slice w msb lsb arg
  | "bit_sel" =>
    let arr ← (← j.getObjVal? "args").getArr?
    if arr.size != 2 then throw "bit_sel requires 2 args"
    return .bitSel w (← parseExpr arr[0]!) (← parseExpr arr[1]!)
  | "concat" =>
    let arr ← (← j.getObjVal? "args").getArr?
    let mut args := []
    for item in arr do
      args := args ++ [← parseExpr item]
    return .concat w args
  | "not" =>
    let arg ← parseExpr (← j.getObjVal? "arg")
    return .notOp w arg
  | "cmp" =>
    let pred ← getStr j "pred"
    let arr ← (← j.getObjVal? "args").getArr?
    if arr.size != 2 then throw "cmp requires 2 args"
    return .cmpOp pred (← parseExpr arr[0]!) (← parseExpr arr[1]!)
  | "reduce" =>
    let k ← getStr j "kind"
    let arg ← parseExpr (← j.getObjVal? "arg")
    return .reduceOp k arg
  | "mux" =>
    let c ← parseExpr (← j.getObjVal? "cond")
    let t ← parseExpr (← j.getObjVal? "true_val")
    let f ← parseExpr (← j.getObjVal? "false_val")
    return .mux w c t f
  | "mem_read" =>
    let nm ← getStr j "name"
    let addr ← parseExpr (← j.getObjVal? "addr")
    return .memRead w nm addr
  | "resolve" =>
    let arr ← (← j.getObjVal? "args").getArr?
    let mut args := []
    for a in arr do
      args := args ++ [← parseExpr a]
    return .resolve w args
  | "add" | "sub" | "mul" | "and" | "or" | "xor" | "shl" | "shr" =>
    let arr ← (← j.getObjVal? "args").getArr?
    if arr.size != 2 then throw s!"{op} requires 2 args"
    return .binOp op w (← parseExpr arr[0]!) (← parseExpr arr[1]!)
  | _ => throw s!"unknown CoreIR op: {op}"

private def parseGuardedList (j : Lean.Json) : Except String (List GuardedValue) := do
  let arr ← j.getArr?
  let mut out := []
  for item in arr do
    let g ← parseExpr (← item.getObjVal? "guard")
    let v ← parseExpr (← item.getObjVal? "value")
    out := out ++ [{ guard := g, value := v }]
  return out

def parseModule (j : Lean.Json) : Except String Module := do
  let name ← getStr j "module"
  let isIface := getBool j "interface" false
  let cfgJ ← j.getObjVal? "config"
  let ce := if (← getStr cfgJ "clock_edge") == "falling" then ClockEdge.falling else ClockEdge.rising
  let rp := if (← getStr cfgJ "reset_polarity") == "active-low" then ResetPolarity.activeLow else ResetPolarity.activeHigh
  let rm := if (← getStr cfgJ "reset_mode") == "sync" then ResetMode.sync else ResetMode.async
  let cn ← getStr cfgJ "clock_name"
  let rn ← getStr cfgJ "reset_name"
  let cfg : CompileConfig := { clockEdge := ce, resetPolarity := rp, resetMode := rm, clockName := cn, resetName := rn }

  let mut ports := []
  for pj in (← (← j.getObjVal? "ports").getArr?) do
    ports := ports ++ [{
      name := ← getStr pj "name"
      dir := ← getStr pj "dir"
      width := ← getNat pj "width"
      isImplicit := getBool pj "implicit" false
      role := (getStr pj "role").toOption.getD ""
    }]

  let mut wires := []
  for wj in (← (← j.getObjVal? "wires").getArr?) do
    wires := wires ++ [{
      name := ← getStr wj "name"
      width := ← getNat wj "width"
      drives := ← parseGuardedList (← wj.getObjVal? "drives")
    }]

  let mut regs := []
  for rj in (← (← j.getObjVal? "registers").getArr?) do
    regs := regs ++ [{
      name := ← getStr rj "name"
      width := ← getNat rj "width"
      hasInit := getBool rj "has_init" false
      initHex := ← getStr rj "init_hex"
      initZMaskHex := ← getStr rj "init_z_mask_hex"
      initHasZ := getBool rj "init_has_z" false
      clockSignal := (getStr rj "clock_signal").toOption.getD cn
      resetSignal := (getStr rj "reset_signal").toOption.getD rn
      hasReset := getBool rj "has_reset" true
      writes := ← parseGuardedList (← rj.getObjVal? "writes")
    }]

  let mut outs := []
  for oj in (← (← j.getObjVal? "outputs").getArr?) do
    outs := outs ++ [{
      name := ← getStr oj "name"
      width := ← getNat oj "width"
      drives := ← parseGuardedList (← oj.getObjVal? "drives")
    }]

  let mut inouts := []
  if let some ioJ := jsonField? j "inouts" then
    for ioj in (← ioJ.getArr?) do
      inouts := inouts ++ [{
        name := ← getStr ioj "name"
        width := ← getNat ioj "width"
        drives := ← parseGuardedList (← ioj.getObjVal? "drives")
      }]

  let hasExtInst := getBool j "has_external_instances" false

  let mut reqs := []
  if let some rqJ := jsonField? j "requirements" then
    for r in (← rqJ.getArr?) do
      reqs := reqs ++ [← r.getStr?]

  let mut mems := []
  if let some mjArr := jsonField? j "memories" then
    for mj in (← mjArr.getArr?) do
      let mut iHex := []
      if let some arr := jsonField? mj "init_hex" then
        for s in (← arr.getArr?) do
          iHex := iHex ++ [← s.getStr?]
      let mut iZ := []
      if let some arr := jsonField? mj "init_z_mask_hex" then
        for s in (← arr.getArr?) do
          iZ := iZ ++ [← s.getStr?]
      let mut iHZ := []
      if let some arr := jsonField? mj "init_has_z" then
        for b in (← arr.getArr?) do
          iHZ := iHZ ++ [b.getBool?.toOption.getD false]
      let mut wList := []
      for wj in (← (← mj.getObjVal? "writes").getArr?) do
        wList := wList ++ [{
          guard := ← parseExpr (← wj.getObjVal? "guard")
          addr  := ← parseExpr (← wj.getObjVal? "addr")
          data  := ← parseExpr (← wj.getObjVal? "data")
        }]
      mems := mems ++ [{
        name := ← getStr mj "name"
        depth := ← getNat mj "depth"
        width := ← getNat mj "width"
        hasInit := getBool mj "has_init" false
        initHex := iHex
        initZMaskHex := iZ
        initHasZ := iHZ
        clockSignal := (getStr mj "clock_signal").toOption.getD cn
        resetSignal := (getStr mj "reset_signal").toOption.getD rn
        hasReset := getBool mj "has_reset" true
        writes := wList
      }]

  let mut simTasks := []
  if let some sjArr := jsonField? j "sim_tasks" then
    for sj in (← sjArr.getArr?) do
      let mut tArgs := []
      if let some aArr := jsonField? sj "args" then
        for aj in (← aArr.getArr?) do
          tArgs := tArgs ++ [← parseExpr aj]
      simTasks := simTasks ++ [{
        kind := ← getStr sj "kind"
        hasFormat := getBool sj "has_format" false
        formatStr := (getStr sj "format").toOption.getD ""
        guard := ← parseExpr (← sj.getObjVal? "guard")
        args := tArgs
      }]

  return {
    name := name
    isInterface := isIface
    config := cfg
    ports := ports
    wires := wires
    registers := regs
    outputs := outs
    inouts := inouts
    hasExternalInstances := hasExtInst
    requirements := reqs
    memories := mems
    simTasks := simTasks
  }

def loadModuleFromFile (path : System.FilePath) : IO Module := do
  let text ← IO.FS.readFile path
  match Lean.Json.parse text with
  | .error e => throw <| IO.userError s!"JSON parse error in {path}: {e}"
  | .ok j =>
    match parseModule j with
    | .error e => throw <| IO.userError s!"CoreIR schema error in {path}: {e}"
    | .ok m => return m

/-- 状態環境（入力・配線・レジスタの 4状態値）での 1式の評価。 -/
abbrev Env4 := List (String × Vec4)

def lookupEnv4 (env : Env4) (name : String) (w : Nat) : Vec4 :=
  match env.find? (·.1 == name) with
  | some (_, v) => Vec4.resizeUnsigned v w
  | none => Vec4.allZero w

def setEnv4 (env : Env4) (name : String) (v : Vec4) : Env4 :=
  (name, v) :: env.filter (·.1 != name)

def encodeMemEnv (mems : List (String × List Vec4)) : Env4 :=
  mems.foldl (fun acc (nm, words) =>
    let entries := (List.range words.length).map fun i =>
      (s!"__mem_{nm}[{i}]", words[i]!)
    acc ++ entries) []

def lookupMem4 (env : Env4) (name : String) (w : Nat) (idxVec : Vec4) : Vec4 :=
  match idxVec.toNat? with
  | some idx =>
    match env.find? (·.1 == s!"__mem_{name}[{idx}]") with
    | some (_, v) => Vec4.resizeUnsigned v w
    | none => Vec4.allX w
  | none => Vec4.allX w

-- @req NSX-2.1-005
-- @req NSX-3.1-013
partial def evalExpr4 (env : Env4) : Expr → Vec4
  | .const w hv zv hz xv hx => Vec4.fromHexMasks w hv zv hz xv hx
  | .input w n => lookupEnv4 env n w
  | .wire w n => lookupEnv4 env n w
  | .reg w n => lookupEnv4 env n w
  | .resize w isSigned arg =>
    let v := evalExpr4 env arg
    if isSigned then Vec4.resizeSigned v w else Vec4.resizeUnsigned v w
  | .slice _ msb lsb arg => Vec4.slice (evalExpr4 env arg) msb lsb
  | .bitSel _ base idx => Vec4.bitSelect (evalExpr4 env base) (evalExpr4 env idx)
  | .concat _ args => Vec4.concatMany (args.map (evalExpr4 env))
  | .binOp op w lhs rhs =>
    let lv := evalExpr4 env lhs
    let rv := evalExpr4 env rhs
    match op with
    | "add" => Vec4.add lv rv w
    | "sub" => Vec4.sub lv rv w
    | "mul" => Vec4.mul lv rv w
    | "and" => Vec4.bitwiseBin Bit4.and lv rv w
    | "or" => Vec4.bitwiseBin Bit4.or lv rv w
    | "xor" => Vec4.bitwiseBin Bit4.xor lv rv w
    | "shl" => Vec4.shl lv rv w
    | "shr" => Vec4.shr lv rv w
    | _ => Vec4.allX w
  | .notOp _ arg => Vec4.bitNot (evalExpr4 env arg)
  | .cmpOp pred lhs rhs => Vec4.cmp pred (evalExpr4 env lhs) (evalExpr4 env rhs)
  | .reduceOp kind arg =>
    let v := evalExpr4 env arg
    let b := match kind with
      | "and" => Vec4.redAnd v
      | "or" => Vec4.redOr v
      | "xor" => Vec4.redXor v
      | "nand" => Bit4.not (Vec4.redAnd v)
      | "nor" => Bit4.not (Vec4.redOr v)
      | "xnor" => Bit4.not (Vec4.redXor v)
      | _ => Bit4.BX
    [b]
  | .mux w c tVal fVal =>
    Vec4.mux (evalExpr4 env c) (evalExpr4 env tVal) (evalExpr4 env fVal) w
  | .memRead w nm addr =>
    lookupMem4 env nm w (evalExpr4 env addr)
  | .resolve w args =>
    args.foldl (fun acc a => Vec4.resolve acc (evalExpr4 env a) w) (Vec4.allZ w)

def evalGuarded4 (env : Env4) (w : Nat) : List GuardedValue → Vec4
  | [] => Vec4.allZero w
  | [gv] =>
    match gv.guard with
    | .const _ "1" _ false => evalExpr4 env gv.value
    | _ => Vec4.mux (evalExpr4 env gv.guard) (evalExpr4 env gv.value) (Vec4.allZero w) w
  | gv :: rest =>
    Vec4.mux (evalExpr4 env gv.guard) (evalExpr4 env gv.value) (evalGuarded4 env w rest) w

def isResetActive4 (cfg : CompileConfig) (rstBit : Bit4) : Bool :=
  match cfg.resetPolarity with
  | .activeHigh => rstBit == Bit4.B1
  | .activeLow => rstBit == Bit4.B0

def regInitVec (r : RegDecl) : Vec4 :=
  if r.hasInit then Vec4.fromHexMask r.width r.initHex r.initZMaskHex r.initHasZ
  else Vec4.allX r.width

structure SimState4 where
  inputs : Env4
  regs : Env4
  mems : List (String × List Vec4) := []
  deriving Repr

def initState4 (m : Module) (rstVal : Bit4) : SimState4 :=
  let inputs := m.ports.filterMap fun p =>
    if p.dir == "input" then
      let v :=
        if p.name == m.config.resetName then [rstVal]
        else Vec4.allZero p.width
      some (p.name, v)
    else none
  let regs := m.registers.map fun r =>
    let v :=
      if m.config.resetMode == .async && isResetActive4 m.config rstVal && r.hasInit then
        regInitVec r
      else
        Vec4.allZero r.width
    (r.name, v)
  let mems := m.memories.map fun mm => (mm.name, List.replicate mm.depth (Vec4.allX mm.width))
  { inputs := inputs, regs := regs, mems := mems }

def applyAsyncReset4 (m : Module) (st : SimState4) : SimState4 :=
  if m.config.resetMode != .async then st
  else
    let rstVec := lookupEnv4 st.inputs m.config.resetName 1
    let rstBit := rstVec.headD Bit4.BX
    if !isResetActive4 m.config rstBit then st
    else
      let regs' := m.registers.map fun r =>
        if r.hasInit then (r.name, regInitVec r)
        else (r.name, lookupEnv4 st.regs r.name r.width)
      { st with regs := regs' }

-- @req NSX-3.1-002
-- @req NSX-3.1-007
def buildWireEnv4 (m : Module) (st : SimState4) : Env4 :=
  let st0 := applyAsyncReset4 m st
  let baseEnv := st0.inputs ++ st0.regs ++ encodeMemEnv st0.mems
  m.wires.foldl (fun env w => setEnv4 env w.name (evalGuarded4 env w.width w.drives)) baseEnv

def sampleOutputs4 (m : Module) (st : SimState4) : Env4 :=
  let env := buildWireEnv4 m st
  m.outputs.map fun o => (o.name, evalGuarded4 env o.width o.drives)

-- @req NSX-2.3-025
-- @req NSX-2.3-026
-- @req NSX-2.3-027
-- @req NSX-3.1-001
-- @req NSX-3.2-001
-- @req NSX-3.2-002
-- @req NSX-3.2-004
-- @req NSX-3.2-005
-- @req NSX-3.2-018
-- @req NSX-3.2-019
def stepTick4 (m : Module) (st : SimState4) : SimState4 × Bool :=
  let stEff := applyAsyncReset4 m st
  let env := buildWireEnv4 m stEff
  let rstVec := lookupEnv4 stEff.inputs m.config.resetName 1
  let rstBit := rstVec.headD Bit4.BX
  let resetActive := isResetActive4 m.config rstBit
  let res := m.registers.map fun r =>
    if resetActive && r.hasInit then
      ((r.name, regInitVec r), false)
    else
      let activeVals := r.writes.filterMap fun wr =>
        match Vec4.truth (evalExpr4 env wr.guard) with
        | Bit4.B1 => some (evalExpr4 env wr.value)
        | _ => none
      let hasMaybe := r.writes.any fun wr => Vec4.truth (evalExpr4 env wr.guard) == Bit4.BX
      if activeVals.length > 1 then
        ((r.name, Vec4.allX r.width), true)
      else if activeVals.length == 1 then
        ((r.name, activeVals.head!), false)
      else if hasMaybe then
        ((r.name, Vec4.allX r.width), false)
      else
        ((r.name, lookupEnv4 stEff.regs r.name r.width), false)
  let regs' := res.map (·.1)
  let conflict := res.any (·.2)
  ({ stEff with regs := regs' }, conflict)

/-- 増減式の 1サイクル評価 (`++r`, `r++`, `--r`, `r--`)。 -/
inductive IncDecKind where
  | preInc | postInc | preDec | postDec
  deriving DecidableEq, Repr

-- @req NSX-2.5-001
-- @req NSX-2.5-002
-- @req NSX-2.5-003
-- @req NSX-2.5-004
-- @req NSX-2.5-005
-- @req NSX-3.1-030
-- @req NSX-3.1-031
-- @req NSX-3.1-032
-- @req NSX-3.1-033
-- @req NSX-3.1-034
def evalIncDec4 (k : IncDecKind) (active : Bool) (rPre : Vec4) (w : Nat) :
    Vec4 × Option Vec4 :=
  let rNorm := Vec4.resizeUnsigned rPre w
  let one := Vec4.ofNat w 1
  let nextVal := match k with
    | .preInc | .postInc => Vec4.add rNorm one w
    | .preDec | .postDec => Vec4.sub rNorm one w
  let exprVal := match k with
    | .preInc | .preDec => nextVal
    | .postInc | .postDec => rNorm
  let writeReq := if active then some nextVal else none
  (exprVal, writeReq)

/-- `alt`/`any` の多ビット条件（最下位ビット判定）。 -/
-- @req NSX-3.2-015
-- @req NSX-3.2-016
def selectCondBit4 (cond : Vec4) : Bit4 :=
  match cond.head? with
  | some Bit4.B1 => Bit4.B1
  | some Bit4.B0 => Bit4.B0
  | _ => Bit4.BX

/-- `alt` 優先選択の有効枝・`else:` 有効化計算。 -/
-- @req NSX-3.2-006
-- @req NSX-3.2-010
def evalAltGuards (conds : List Vec4) : List Bool × Bool :=
  let rec go : List Vec4 → Bool → Bool → List Bool × Bool
    | [], matched, unknown => ([], !matched && !unknown)
    | c :: rest, matched, unknown =>
      if matched then
        let (fs, el) := go rest true unknown
        (false :: fs, el)
      else
        match selectCondBit4 c with
        | Bit4.B1 =>
          let (fs, el) := go rest true unknown
          ((!unknown) :: fs, el)
        | Bit4.B0 =>
          let (fs, el) := go rest false unknown
          (false :: fs, el)
        | _ =>
          let (fs, el) := go rest false true
          (false :: fs, el)
  go conds false false

/-- `any` 並列選択の有効枝・`else:` 有効化計算。 -/
-- @req NSX-3.2-007
-- @req NSX-3.2-010
-- @req NSX-3.2-014
def evalAnyGuards (conds : List Vec4) : List Bool × Bool :=
  let flags := conds.map fun c => selectCondBit4 c == Bit4.B1
  let allFalse := conds.all fun c => selectCondBit4 c == Bit4.B0
  (flags, allFalse)

/-- メモリ 1語更新のクロック立ち上がり遷移。同一番地への同期書込は幅 `w` に符号なし調整して書き込む。 -/
-- @req NSX-3.1-012
-- @req NSX-3.1-014
def stepMemWordAtEdge4 (words : List Vec4) (depth width : Nat)
    (en : Vec4) (addr : Vec4) (data : Vec4) : List Vec4 :=
  match Vec4.truth en, addr.toNat? with
  | Bit4.B1, some idx =>
    if idx < depth then
      let valW := Vec4.resizeUnsigned data width
      (List.range depth).map fun k => if k == idx then valW else words.getD k (Vec4.allX width)
    else
      List.replicate depth (Vec4.allX width)
  | Bit4.B0, _ => words
  | _, _ => List.replicate depth (Vec4.allX width)

end NSX.CoreIR
