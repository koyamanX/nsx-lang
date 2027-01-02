-- SPDX-License-Identifier: Apache-2.0
import Lean.Data.Json
import NSX.FourState
import NSX.CoreIR
import NSX.SVIR
import NSX.SVParser

/-!
# NSX Translation Validator & SV シミュレータ (`nsx-tv`)

1. `--prove <core.json> <generated.sv> <trace.json> --out-lean <TV_Mod.lean>`:
   `firtool` または `-O0` が出力した実際の `.sv` をパースし、全出力・全レジスタについて
   `∀ regs inputs rst, svFunc ... = coreFunc ...` を Lean 4 カーネル (`bv_decide`) で証明・検査する。
2. `--sim <generated.sv> <core.json> <request.json>`:
   パースした `.sv` 上で適合試験アクション列 (`drive`, `reset`, `tick`, `sample`) を実行し JSON 結果を出力する。
-/

open NSX
open NSX.CoreIR
open NSX.SV
open NSX.SVParser

/-- Sanitizes a design signal name into a Lean binder starting with `"v_"`.
    Note: SSA temporaries use `"tv_ssa_"` so they are guaranteed disjoint from all `"v_"` binders. -/
private def sanitizeIdent (s : String) : String :=
  let cleaned := s.map fun c => if c.isAlphanum || c == '_' then c else '_'
  "v_" ++ cleaned

private partial def allocDisjointIdent (base : String) (used : List String) (k : Nat := 0) : String :=
  let cand := if k == 0 then base else s!"{base}__{k}"
  if !used.contains cand then cand
  else allocDisjointIdent base used (k + 1)

private def buildDisjointIdentMap (rawNames : List String) : (String → String) × List String :=
  let (pairs, used) := rawNames.foldl (fun (accPairs, accUsed) raw =>
    if accPairs.any (·.1 == raw) then (accPairs, accUsed)
    else
      let fresh := allocDisjointIdent (sanitizeIdent raw) accUsed
      ((raw, fresh) :: accPairs, fresh :: accUsed)) ([], [])
  let fn : String → String := fun nm =>
    (pairs.find? (·.1 == nm)).map (·.2) |>.getD (sanitizeIdent nm)
  (fn, used)

private partial def validateCoreExpr2State (e : CoreIR.Expr) : Except String Unit := do
  match e with
  | .const _ _ _ hasZ _ hasX =>
    if hasZ || hasX then
      throw "CoreIR 4-state X/Z constant cannot be proved in 2-state BitVec mode"
  | .input _ _ | .wire _ _ | .reg _ _ => pure ()
  | .resize _ _ arg | .slice _ _ _ arg | .notOp _ arg | .reduceOp _ arg =>
    validateCoreExpr2State arg
  | .bitSel _ a b | .binOp _ _ a b | .cmpOp _ a b =>
    validateCoreExpr2State a
    validateCoreExpr2State b
  | .mux _ c t f =>
    validateCoreExpr2State c
    validateCoreExpr2State t
    validateCoreExpr2State f
  | .concat _ args =>
    for a in args do validateCoreExpr2State a
  | .memRead _ nm _ =>
    throw s!"CoreIR memory read '{nm}' is not supported in 2-state BitVec proof mode"
  | .resolve _ _ =>
    throw "CoreIR 4-state tri-state resolution is not supported in 2-state BitVec proof mode"

private def validateCoreGuarded2State (gvs : List CoreIR.GuardedValue) : Except String Unit := do
  for gv in gvs do
    validateCoreExpr2State gv.guard
    validateCoreExpr2State gv.value

private partial def coreExprToLeanBV (envNameMap : String → String) (e : CoreIR.Expr) : String :=
  match e with
  | .const w hv _ _ _ _ => SV.emitHexBV w hv
  | .input _ nm => envNameMap nm
  | .wire _ nm => envNameMap nm
  | .reg _ nm => envNameMap nm
  | .resize w isSigned arg =>
    let aw := arg.width
    let inner := coreExprToLeanBV envNameMap arg
    SV.emitResizeBV isSigned aw w inner
  | .slice _ msb lsb arg =>
    let inner := coreExprToLeanBV envNameMap arg
    if msb ≥ lsb then
      let len := msb - lsb + 1
      s!"(BitVec.extractLsb' {lsb} {len} ({inner}))"
    else
      let len := lsb - msb + 1
      let bits := (List.range len).map fun k => s!"(BitVec.extractLsb' {msb + k} 1 ({inner}))"
      match bits with
      | [] => "0#1"
      | hd :: tl => tl.foldl (fun acc b => s!"({acc} ++ {b})") hd
  | .bitSel _ base idx =>
    let bw := base.width
    let iw := idx.width
    let sw := Nat.max bw iw
    let bs := SV.emitSetWidth bw sw (coreExprToLeanBV envNameMap base)
    let is := SV.emitSetWidth iw sw (coreExprToLeanBV envNameMap idx)
    s!"(BitVec.extractLsb' 0 1 (({bs}) >>> ({is})))"
  | .concat _ args =>
    let parts := args.map (coreExprToLeanBV envNameMap)
    match parts with
    | [] => "0#1"
    | hd :: tl => tl.foldl (fun acc x => s!"({acc} ++ {x})") hd
  | .binOp op w lhs rhs =>
    let ls := coreExprToLeanBV envNameMap lhs
    let rs := coreExprToLeanBV envNameMap rhs
    match op with
    | "add" => s!"(({ls}) + ({rs}))"
    | "sub" => s!"(({ls}) - ({rs}))"
    | "mul" => s!"(({ls}) * ({rs}))"
    | "and" => s!"(({ls}) &&& ({rs}))"
    | "or"  => s!"(({ls}) ||| ({rs}))"
    | "xor" => s!"(({ls}) ^^^ ({rs}))"
    | "shl" | "shr" =>
      let rw := rhs.width
      let m := Nat.max w rw
      let lx := SV.emitSetWidth w m ls
      let rx := SV.emitSetWidth rw m rs
      let shifted := if op == "shl" then s!"(({lx}) <<< ({rx}))" else s!"(({lx}) >>> ({rx}))"
      SV.emitSetWidth m w shifted
    | _ => s!"0#{w}"
  | .notOp _ arg => s!"(~~~({coreExprToLeanBV envNameMap arg}))"
  | .cmpOp pred lhs rhs =>
    let lw := lhs.width
    let rw := rhs.width
    let cmpW := Nat.max lw rw
    let isSigCmp := (pred == "slt" || pred == "sle" || pred == "sgt" || pred == "sge")
    let ls := SV.emitResizeBV isSigCmp lw cmpW (coreExprToLeanBV envNameMap lhs)
    let rs := SV.emitResizeBV isSigCmp rw cmpW (coreExprToLeanBV envNameMap rhs)
    let condStr := match pred with
      | "eq" => s!"({ls}) == ({rs})"
      | "ne" => s!"({ls}) != ({rs})"
      | "ult" => s!"BitVec.ult ({ls}) ({rs})"
      | "ule" => s!"BitVec.ule ({ls}) ({rs})"
      | "ugt" => s!"BitVec.ult ({rs}) ({ls})"
      | "uge" => s!"BitVec.ule ({rs}) ({ls})"
      | "slt" => s!"BitVec.slt ({ls}) ({rs})"
      | "sle" => s!"BitVec.sle ({ls}) ({rs})"
      | "sgt" => s!"BitVec.slt ({rs}) ({ls})"
      | "sge" => s!"BitVec.sle ({rs}) ({ls})"
      | _ => "false"
    s!"(if {condStr} then 1#1 else 0#1)"
  | .reduceOp kind arg =>
    let aw := arg.width
    let inner := coreExprToLeanBV envNameMap arg
    match kind with
    | "and" => s!"(if ({inner}) == BitVec.allOnes {aw} then 1#1 else 0#1)"
    | "or"  => s!"(if ({inner}) != 0#{aw} then 1#1 else 0#1)"
    | "xor" => SV.emitParity aw inner
    | "nand" => s!"(~~~(if ({inner}) == BitVec.allOnes {aw} then 1#1 else 0#1))"
    | "nor"  => s!"(~~~(if ({inner}) != 0#{aw} then 1#1 else 0#1))"
    | "xnor" => s!"(~~~({SV.emitParity aw inner}))"
    | _ => "0#1"
  | .mux _ cond tVal fVal =>
    let cw := cond.width
    let cs := coreExprToLeanBV envNameMap cond
    let ts := coreExprToLeanBV envNameMap tVal
    let fs := coreExprToLeanBV envNameMap fVal
    s!"(if ({cs}) != 0#{cw} then ({ts}) else ({fs}))"
  | .memRead w _ _ => s!"0#{w}"
  | .resolve w _ => s!"0#{w}"

private def coreGuardedToLeanBV (envNameMap : String → String) (w : Nat) : List CoreIR.GuardedValue → String
  | [] => s!"0#{w}"
  | [gv] =>
    match gv.guard with
    | .const _ "1" _ false _ false =>
      SV.emitSetWidth gv.value.width w (coreExprToLeanBV envNameMap gv.value)
    | _ =>
      let gs := coreExprToLeanBV envNameMap gv.guard
      let gw := gv.guard.width
      let vs := SV.emitSetWidth gv.value.width w (coreExprToLeanBV envNameMap gv.value)
      s!"(if ({gs}) != 0#{gw} then ({vs}) else 0#{w})"
  | gv :: rest =>
    let gs := coreExprToLeanBV envNameMap gv.guard
    let gw := gv.guard.width
    let vs := SV.emitSetWidth gv.value.width w (coreExprToLeanBV envNameMap gv.value)
    s!"(if ({gs}) != 0#{gw} then ({vs}) else ({coreGuardedToLeanBV envNameMap w rest}))"

private def coreRegNextToLeanBV (cfg : CoreIR.CompileConfig) (envNameMap : String → String)
    (r : CoreIR.RegDecl) : String :=
  let regSelf := envNameMap r.name
  let writesStr :=
    match r.writes with
    | [] => regSelf
    | _ =>
      r.writes.foldr (fun wr acc =>
        let gs := coreExprToLeanBV envNameMap wr.guard
        let gw := wr.guard.width
        let vs := SV.emitSetWidth wr.value.width r.width (coreExprToLeanBV envNameMap wr.value)
        s!"(if ({gs}) != 0#{gw} then ({vs}) else ({acc}))") regSelf
  if r.hasInit then
    let rstRef := envNameMap cfg.resetName
    let rstCond := match cfg.resetPolarity with
      | .activeHigh => s!"({rstRef}) == 1#1"
      | .activeLow  => s!"({rstRef}) == 0#1"
    let initStr := SV.emitHexBV r.width r.initHex
    s!"(if {rstCond} then ({initStr}) else ({writesStr}))"
  else
    writesStr

/-- Emits a slice-update `BitVec tw` expression matching `spliceVec4Slice`, clipping
    partially overlapping slices and leaving `cur` unchanged for out-of-range slices (`lo ≥ tw`). -/
private def emitSpliceSliceBV (tw msb lsb : Nat) (cur seg : String) : String :=
  let hi := Nat.max msb lsb
  let lo := Nat.min msb lsb
  if tw == 0 || lo ≥ tw then
    cur
  else
    let effHi := Nat.min hi (tw - 1)
    let keepLen := effHi - lo + 1
    let fullSegW := hi - lo + 1
    let segClip :=
      if keepLen == fullSegW then seg
      else s!"(BitVec.extractLsb' 0 {keepLen} ({seg}))"
    if lo == 0 && effHi + 1 == tw then
      segClip
    else if effHi + 1 == tw && lo > 0 then
      s!"(({segClip}) ++ (BitVec.extractLsb' 0 {lo} ({cur})))"
    else if effHi + 1 < tw && lo == 0 then
      s!"((BitVec.extractLsb' {effHi + 1} {tw - (effHi + 1)} ({cur})) ++ ({segClip}))"
    else
      s!"((BitVec.extractLsb' {effHi + 1} {tw - (effHi + 1)} ({cur})) ++ ({segClip}) ++ (BitVec.extractLsb' 0 {lo} ({cur})))"

private partial def extractSVRegNext (svMod : SVModule) (widths : String → Nat)
    (isDriven2State : String → Bool) (rename : String → String)
    (regTarget : String) (st : SVStmt) (fallback : String) : Except String String := do
  let im := svMod.isMem
  let isig := svMod.isSignedIdent
  match st with
  | .nonblock target rhs =>
    if target == regTarget then
      rhs.validate2State widths im isig isDriven2State
      return rhs.toLeanBVForTarget widths rename (widths regTarget) im isig
    else
      return fallback
  | .nonblockSlice target msb lsb rhs =>
    if target != regTarget then
      return fallback
    else
      rhs.validate2State widths im isig isDriven2State
      let tw := widths regTarget
      let hi := Nat.max msb lsb
      let lo := Nat.min msb lsb
      let sw := hi - lo + 1
      let seg := rhs.toLeanBVForTarget widths rename sw im isig
      return emitSpliceSliceBV tw msb lsb fallback seg
  | .block stmts =>
    stmts.foldlM (fun acc sub => extractSVRegNext svMod widths isDriven2State rename regTarget sub acc) fallback
  | .ifElse cond tS fS? =>
    let tExpr ← extractSVRegNext svMod widths isDriven2State rename regTarget tS fallback
    let fExpr ← match fS? with
      | some fS => extractSVRegNext svMod widths isDriven2State rename regTarget fS fallback
      | none => pure fallback
    if tExpr == fallback && fExpr == fallback then
      return fallback
    else
      cond.validate2State widths im isig isDriven2State
      let cw := cond.selfWidth widths im
      let cs := cond.toLeanBVForTarget widths rename cw im isig
      return s!"(if ({cs}) != 0#{cw} then ({tExpr}) else ({fExpr}))"
  | .forLoop _ _ _ _ _ =>
    throw "sequential 'for' loop in clocked always block is not supported for 2-state proof extraction"
  | .regBlock target _ | .regSliceBlock target _ _ _ | .regDynBitBlock target _ _ =>
    if target == regTarget then
      throw s!"blocking assignment to register '{regTarget}' in clocked always block is not supported in 2-state proof extraction"
    else
      return fallback
  | .memNonblock _ _ _ | .memBlock _ _ _ | .noop =>
    return fallback

private structure SymCombState where
  lets : Array String := #[]
  env : List (String × String) := []
  constEnv : CoreIR.Env4 := []
  nextId : Nat := 0

private def SymCombState.lookup (st : SymCombState) (baseRename : String → String) (nm : String) : String :=
  (st.env.find? (·.1 == nm)).map (·.2) |>.getD (baseRename nm)

private def SymCombState.isSignalBound (st : SymCombState) (baseDriven : String → Bool) (nm : String) : Bool :=
  st.env.any (·.1 == nm) || baseDriven nm

private def SymCombState.bindTemp (st : SymCombState) (w : Nat) (rhs : String) : (String × SymCombState) :=
  let ssa := s!"tv_ssa_{st.nextId}"
  let line := s!"  let {ssa} : BitVec {w} := {rhs}"
  (ssa, { st with lets := st.lets.push line, nextId := st.nextId + 1 })

private def SymCombState.setConstOpt (st : SymCombState) (nm : String) (cv? : Option Vec4) : SymCombState :=
  let filtered := st.constEnv.filter (·.1 != nm)
  match cv? with
  | some cv => { st with constEnv := (nm, cv) :: filtered }
  | none => { st with constEnv := filtered }

private def SymCombState.bindVar (st : SymCombState) (nm : String) (w : Nat) (rhs : String)
    (cv? : Option Vec4 := none) : SymCombState :=
  let (ssa, st1) := st.bindTemp w rhs
  let st2 := { st1 with env := (nm, ssa) :: st1.env.filter (·.1 != nm) }
  st2.setConstOpt nm cv?

private partial def exprAllIdentsInConstEnv (isMem : String → Bool) (cenv : CoreIR.Env4) : SVExpr → Bool
  | .lit _ _ zv xv _ => zv == "0" && xv == "0"
  | .fillLit ch => ch == '0' || ch == '1'
  | .ident nm => !isMem nm && cenv.any (·.1 == nm)
  | .signedCast a | .unsignedCast a | .widthCast _ a | .unary _ a | .rep _ a =>
    exprAllIdentsInConstEnv isMem cenv a
  | .bitSel b _ | .slice b _ _ =>
    let memBase := match b with | .ident nm => isMem nm | _ => false
    !memBase && exprAllIdentsInConstEnv isMem cenv b
  | .dynBitSel b i =>
    let memBase := match b with | .ident nm => isMem nm | _ => false
    !memBase && exprAllIdentsInConstEnv isMem cenv b && exprAllIdentsInConstEnv isMem cenv i
  | .concat es => es.all (exprAllIdentsInConstEnv isMem cenv)
  | .bin _ l r => exprAllIdentsInConstEnv isMem cenv l && exprAllIdentsInConstEnv isMem cenv r
  | .ternary c t f =>
    exprAllIdentsInConstEnv isMem cenv c &&
    exprAllIdentsInConstEnv isMem cenv t &&
    exprAllIdentsInConstEnv isMem cenv f

private def tryEvalConst2State (widths : String → Nat) (isMem isSignedId : String → Bool)
    (cenv : CoreIR.Env4) (targetW : Nat) (e : SVExpr) : Option Vec4 :=
  if !exprAllIdentsInConstEnv isMem cenv e then none
  else
    let v := e.eval4Target widths cenv targetW isMem isSignedId
    if v.toNat?.isSome then some v else none

private partial def symExecCombStmt (svMod : SVModule) (widths : String → Nat)
    (baseDriven : String → Bool) (baseRename : String → String)
    (st : SymCombState) : SVStmt → Except String SymCombState
  | .noop => pure st
  | .block stmts =>
    stmts.foldlM (symExecCombStmt svMod widths baseDriven baseRename) st
  | .regBlock target rhs => do
    if svMod.staticInitVars.contains target && !(st.env.any (·.1 == target)) then
      throw s!"static-initialized local variable '{target}' cannot be used in 2-state combinational proof"
    let im := svMod.isMem
    let isig := svMod.isSignedIdent
    rhs.validate2State widths im isig (st.isSignalBound baseDriven)
    let tw := widths target
    let valStr := rhs.toLeanBVForTarget widths (st.lookup baseRename) tw im isig
    let cv? := tryEvalConst2State widths im isig st.constEnv tw rhs
    return st.bindVar target tw valStr cv?
  | .regSliceBlock target msb lsb rhs => do
    if svMod.staticInitVars.contains target && !(st.env.any (·.1 == target)) then
      throw s!"static-initialized local variable '{target}' cannot be used in 2-state combinational proof"
    if !(st.isSignalBound baseDriven target) then
      throw s!"partial slice assignment to uninitialized combinational signal '{target}' in 2-state proof"
    let im := svMod.isMem
    let isig := svMod.isSignedIdent
    rhs.validate2State widths im isig (st.isSignalBound baseDriven)
    let tw := widths target
    let hi := Nat.max msb lsb
    let lo := Nat.min msb lsb
    let sw := hi - lo + 1
    let seg := rhs.toLeanBVForTarget widths (st.lookup baseRename) sw im isig
    let cur := st.lookup baseRename target
    let merged := emitSpliceSliceBV tw msb lsb cur seg
    let cv? :=
      match st.constEnv.find? (·.1 == target), tryEvalConst2State widths im isig st.constEnv sw rhs with
      | some (_, curV), some segV =>
        let nxtV := spliceVec4Slice curV tw msb lsb segV
        if nxtV.toNat?.isSome then some nxtV else none
      | _, _ =>
        if lo == 0 && hi + 1 ≥ tw then
          (tryEvalConst2State widths im isig st.constEnv sw rhs).map fun v => Vec4.resizeUnsigned v tw
        else none
    return st.bindVar target tw merged cv?
  | .regDynBitBlock target idx rhs => do
    if svMod.staticInitVars.contains target && !(st.env.any (·.1 == target)) then
      throw s!"static-initialized local variable '{target}' cannot be used in 2-state combinational proof"
    if !(st.isSignalBound baseDriven target) then
      throw s!"dynamic bit assignment to uninitialized combinational signal '{target}' in 2-state proof"
    let im := svMod.isMem
    let isig := svMod.isSignedIdent
    idx.validate2State widths im isig (st.isSignalBound baseDriven)
    rhs.validate2State widths im isig (st.isSignalBound baseDriven)
    let tw := widths target
    let rb := rhs.toLeanBVForTarget widths (st.lookup baseRename) 1 im isig
    let cur := st.lookup baseRename target
    let idxSig := idx.isSignedExpr isig im
    match tryEvalConst2State widths im isig st.constEnv (idx.selfWidth widths im) idx with
    | some idxV =>
      let bIdx? : Option Nat :=
        if idxSig then
          match Vec4.toSignedInt? idxV with
          | some z => if z < 0 then none else some z.toNat
          | none => none
        else idxV.toNat?
      match bIdx? with
      | none => return st
      | some bIdx =>
        if bIdx ≥ tw then return st
        else
          let merged := emitSpliceSliceBV tw bIdx bIdx cur rb
          let cv? :=
            match st.constEnv.find? (·.1 == target), tryEvalConst2State widths im isig st.constEnv 1 rhs with
            | some (_, curV), some rhsV =>
              let nxtV := spliceVec4DynBit curV tw idxV idxSig (rhsV.headD Bit4.B0)
              if nxtV.toNat?.isSome then some nxtV else none
            | _, _ => none
          return st.bindVar target tw merged cv?
    | none =>
      let iw := idx.selfWidth widths im
      let cmpW := Nat.max (iw + 1) (Nat.log2 tw + 2)
      let rawIdx := idx.toLeanBVForTarget widths (st.lookup baseRename) iw im isig
      let extIdx := SV.emitResizeBV idxSig iw cmpW rawIdx
      let (idxSsa, st1) := st.bindTemp cmpW extIdx
      let bits := (List.range tw).reverse.map fun k =>
        s!"(if ({idxSsa}) == {k}#{cmpW} then ({rb}) else (BitVec.extractLsb' {k} 1 ({cur})))"
      let merged := match bits with
        | [] => "0#1"
        | hd :: tl => tl.foldl (fun acc b => s!"({acc} ++ {b})") hd
      return st1.bindVar target tw merged none
  | .ifElse cond tS fS? => do
    let im := svMod.isMem
    let isig := svMod.isSignedIdent
    cond.validate2State widths im isig (st.isSignalBound baseDriven)
    let cw := cond.selfWidth widths im
    match tryEvalConst2State widths im isig st.constEnv cw cond with
    | some cv =>
      if Vec4.truth cv == Bit4.B1 then
        symExecCombStmt svMod widths baseDriven baseRename st tS
      else
        match fS? with
        | some fs => symExecCombStmt svMod widths baseDriven baseRename st fs
        | none => return st
    | none =>
      let cs := cond.toLeanBVForTarget widths (st.lookup baseRename) cw im isig
      let (cVar, stCond) := st.bindTemp cw cs
      let stT ← symExecCombStmt svMod widths baseDriven baseRename stCond tS
      let stF ← match fS? with
        | some fs =>
          symExecCombStmt svMod widths baseDriven baseRename
            { stT with env := stCond.env, constEnv := stCond.constEnv } fs
        | none =>
          pure { stT with env := stCond.env, constEnv := stCond.constEnv }
      let allKeys := (stT.env.map (·.1) ++ stF.env.map (·.1)).foldl
        (fun acc k => if acc.contains k then acc else acc ++ [k]) []
      allKeys.foldlM (fun curSt k => do
        if !(stT.isSignalBound baseDriven k) || !(stF.isSignalBound baseDriven k) then
          throw s!"combinational signal '{k}' is not assigned on all branches (inferred latch)"
        let vt := stT.lookup baseRename k
        let vf := stF.lookup baseRename k
        let mergedConst? :=
          match stT.constEnv.find? (·.1 == k), stF.constEnv.find? (·.1 == k) with
          | some (_, cvT), some (_, cvF) => if cvT == cvF then some cvT else none
          | _, _ => none
        if vt == vf then
          let s1 := { curSt with env := (k, vt) :: curSt.env.filter (·.1 != k) }
          return s1.setConstOpt k mergedConst?
        else
          return curSt.bindVar k (widths k)
            s!"(if ({cVar}) != 0#{cw} then ({vt}) else ({vf}))" mergedConst?)
        { stF with env := stCond.env, constEnv := stCond.constEnv }
  | .forLoop varName initExpr cond stepStmt body => do
    let im := svMod.isMem
    let isig := svMod.isSignedIdent
    let stInit ← symExecCombStmt svMod widths baseDriven baseRename st (.regBlock varName initExpr)
    let rec unroll (fuel : Nat) (curSt : SymCombState) : Except String SymCombState := do
      cond.validate2State widths im isig (curSt.isSignalBound baseDriven)
      let cw := cond.selfWidth widths im
      let some cv := tryEvalConst2State widths im isig curSt.constEnv cw cond
        | throw "combinational 'for' loop condition is not a compile-time 2-state constant"
      match Vec4.truth cv with
      | Bit4.B0 => return curSt
      | Bit4.B1 =>
        match fuel with
        | 0 => throw "combinational 'for' loop exceeded 1024-iteration unroll bound while condition remained true"
        | fuel' + 1 =>
          let stBody ← symExecCombStmt svMod widths baseDriven baseRename curSt body
          let stStep ← symExecCombStmt svMod widths baseDriven baseRename stBody stepStmt
          unroll fuel' stStep
      | _ => throw "combinational 'for' loop condition evaluated to unknown (X/Z)"
    unroll 1024 stInit
  | .nonblock target _ | .nonblockSlice target _ _ _ =>
    throw s!"nonblocking assignment to '{target}' inside combinational block is not supported in 2-state proof"
  | .memNonblock target _ _ | .memBlock target _ _ =>
    throw s!"memory assignment to '{target}' inside combinational block is not supported in 2-state proof"

private partial def collectSVExprReads (e : SVExpr) (acc : List String) : List String :=
  let add (nm : String) (xs : List String) : List String :=
    if xs.contains nm then xs else xs ++ [nm]
  match e with
  | .lit _ _ _ _ _ | .fillLit _ => acc
  | .ident nm => add nm acc
  | .signedCast a | .unsignedCast a | .widthCast _ a | .unary _ a | .rep _ a =>
    collectSVExprReads a acc
  | .bitSel b _ | .slice b _ _ => collectSVExprReads b acc
  | .dynBitSel b i => collectSVExprReads i (collectSVExprReads b acc)
  | .concat es => es.foldl (fun cur sub => collectSVExprReads sub cur) acc
  | .bin _ l r => collectSVExprReads r (collectSVExprReads l acc)
  | .ternary c t f =>
    collectSVExprReads f (collectSVExprReads t (collectSVExprReads c acc))

private partial def collectSVStmtReadsWrites (st : SVStmt)
    (reads writes : List String) : (List String × List String) :=
  let add (nm : String) (xs : List String) : List String :=
    if xs.contains nm then xs else xs ++ [nm]
  match st with
  | .noop => (reads, writes)
  | .block ss =>
    ss.foldl (fun (r, w) sub => collectSVStmtReadsWrites sub r w) (reads, writes)
  | .ifElse c t f? =>
    let r1 := collectSVExprReads c reads
    let (r2, w2) := collectSVStmtReadsWrites t r1 writes
    match f? with
    | some f => collectSVStmtReadsWrites f r2 w2
    | none => (r2, w2)
  | .forLoop v ie c step body =>
    let r1 := collectSVExprReads ie reads
    let w1 := add v writes
    let r2 := collectSVExprReads c r1
    let (r3, w3) := collectSVStmtReadsWrites body r2 w1
    collectSVStmtReadsWrites step r3 w3
  | .regBlock t rhs | .nonblock t rhs =>
    (collectSVExprReads rhs reads, add t writes)
  | .regSliceBlock t _ _ rhs | .nonblockSlice t _ _ rhs =>
    (collectSVExprReads rhs reads, add t writes)
  | .regDynBitBlock t idx rhs =>
    (collectSVExprReads rhs (collectSVExprReads idx reads), add t writes)
  | .memBlock t addr rhs | .memNonblock t addr rhs =>
    (collectSVExprReads rhs (collectSVExprReads addr reads), add t writes)

private inductive CombUnit where
  | wireInit (w : SVWireDecl) (initExpr : SVExpr)
  | contAssign (a : SVContAssign)
  | combBlock (body : SVStmt)

private instance : Inhabited CombUnit where
  default := .combBlock .noop

private partial def collectSeqReadsForTargets (targets : List String) :
    SVStmt → (Bool × List String)
  | .noop | .memNonblock _ _ _ | .memBlock _ _ _ => (false, [])
  | .nonblock t rhs | .regBlock t rhs =>
    if targets.contains t then (true, collectSVExprReads rhs []) else (false, [])
  | .nonblockSlice t _ _ rhs | .regSliceBlock t _ _ rhs =>
    if targets.contains t then (true, collectSVExprReads rhs []) else (false, [])
  | .regDynBitBlock t idx rhs =>
    if targets.contains t then
      (true, collectSVExprReads rhs (collectSVExprReads idx []))
    else
      (false, [])
  | .block ss =>
    ss.foldl (fun (hit, acc) sub =>
      let (sh, sr) := collectSeqReadsForTargets targets sub
      let merged := sr.foldl (fun xs x => if xs.contains x then xs else xs ++ [x]) acc
      (hit || sh, merged)) (false, [])
  | .ifElse c t f? =>
    let (th, tr) := collectSeqReadsForTargets targets t
    let (fh, fr) := match f? with
      | some f => collectSeqReadsForTargets targets f
      | none => (false, [])
    if !th && !fh then
      (false, [])
    else
      let cr := collectSVExprReads c []
      let merged := (tr ++ fr).foldl (fun xs x => if xs.contains x then xs else xs ++ [x]) cr
      (true, merged)
  | .forLoop v ie c step body =>
    let (bh, br) := collectSeqReadsForTargets targets body
    let (sh, sr) := collectSeqReadsForTargets targets step
    if !bh && !sh && !(targets.contains v) then
      (false, [])
    else
      let base := collectSVExprReads c (collectSVExprReads ie [])
      let merged := (br ++ sr).foldl (fun xs x => if xs.contains x then xs else xs ++ [x]) base
      (true, merged)

private def filterLiveCombUnits (rootSigs : List String) (units : List CombUnit) : List CombUnit :=
  let arr := units.toArray
  let n := arr.size
  let metaArr : Array (List String × List String) := arr.map fun
    | .wireInit w e => (collectSVExprReads e [], [w.name])
    | .contAssign a => (collectSVExprReads a.expr [], [a.target])
    | .combBlock body => collectSVStmtReadsWrites body [] []
  Id.run do
    let mut liveSigs : List String := []
    for s in rootSigs do
      if !liveSigs.contains s then
        liveSigs := liveSigs ++ [s]
    let mut keep : Array Bool := Array.replicate n false
    let mut changed := true
    while changed do
      changed := false
      for i in [:n] do
        if !keep[i]! then
          let (rs, ws) := metaArr[i]!
          if ws.any (fun w => liveSigs.contains w) then
            keep := keep.set! i true
            changed := true
            for r in rs do
              if !liveSigs.contains r then
                liveSigs := liveSigs ++ [r]
    let mut out : List CombUnit := []
    for i in [:n] do
      if keep[i]! then
        out := out ++ [arr[i]!]
    return out

private def topoOrderCombUnits (units : Array CombUnit) : Except String (List CombUnit) := do
  let n := units.size
  if n == 0 then return []
  let metaArr : Array (List String × List String × Bool) := units.map fun
    | .wireInit w e => (collectSVExprReads e [], [w.name], true)
    | .contAssign a => (collectSVExprReads a.expr [], [a.target], true)
    | .combBlock body =>
      let (r, w) := collectSVStmtReadsWrites body [] []
      (r, w, false)

  -- Reject duplicate continuous drivers on the same net
  let mut netDrivers : List String := []
  for i in [:n] do
    let (_, ws, isNetDrv) := metaArr[i]!
    if isNetDrv then
      for t in ws do
        if netDrivers.contains t then
          throw s!"multiple continuous combinational drivers on '{t}' cannot be lowered to 2-state proof"
        netDrivers := t :: netDrivers

  -- Edge j -> i whenever unit i reads a signal written by unit j (j != i),
  -- or j < i and both units write to the same procedural target.
  let mut adj : Array (List Nat) := Array.replicate n []
  let mut inDeg : Array Nat := Array.replicate n 0
  for i in [:n] do
    let (ri, wi, _) := metaArr[i]!
    for j in [:n] do
      if j != i then
        let (_, wj, _) := metaArr[j]!
        let readDep := ri.any (fun r => wj.contains r)
        let writeOrderDep := (j < i) && wi.any (fun w => wj.contains w) &&
          !(metaArr[j]!.1.any (fun r => wi.contains r))
        if readDep || writeOrderDep then
          if !(adj[j]!.contains i) then
            adj := adj.set! j (adj[j]! ++ [i])
            inDeg := inDeg.set! i (inDeg[i]! + 1)

  let mut visited : Array Bool := Array.replicate n false
  let mut order : List Nat := []
  for _ in [:n] do
    let mut pick? : Option Nat := none
    for i in [:n] do
      if pick?.isNone && !visited[i]! && inDeg[i]! == 0 then
        pick? := some i
    match pick? with
    | none =>
      throw "combinational dependency cycle detected across SV wires, continuous assignments, and always_comb blocks"
    | some u =>
      visited := visited.set! u true
      order := order ++ [u]
      for v in adj[u]! do
        inDeg := inDeg.set! v (inDeg[v]! - 1)

  return order.map fun idx => units[idx]!

private def checkTraceJson (coreMod : CoreIR.Module) (svMod : SVModule) (traceJson : Lean.Json) :
    Except String Unit := do
  if coreMod.name != svMod.name then
    throw s!"module name mismatch: CoreIR='{coreMod.name}', SV='{svMod.name}'"
  let tMod ← (← traceJson.getObjVal? "module").getStr?
  if tMod != coreMod.name then
    throw s!"trace module mismatch: trace='{tMod}', CoreIR='{coreMod.name}'"
  let reqs ← (← traceJson.getObjVal? "applied_requirements").getArr?
  if reqs.isEmpty then
    throw "trace applied_requirements is empty"
  let svEls ← (← traceJson.getObjVal? "sv_elements").getArr?
  let jsonStrEq (el : Lean.Json) (k target : String) : Bool :=
    ((el.getObjVal? k).bind (·.getStr?)).toOption == some target
  let findTraceElem (kind name : String) : Option Lean.Json :=
    svEls.find? fun el =>
      jsonStrEq el "kind" kind && jsonStrEq el "name" name
  let requireTraceElem (kind name : String) : Except String Lean.Json := do
    let some el := findTraceElem kind name
      | throw s!"trace sv_elements missing {kind} '{name}'"
    let present ← (← el.getObjVal? "present_in_sv").getBool?
    if !present then
      throw s!"trace sv_elements {kind} '{name}' has present_in_sv=false"
    let svLine ← (← el.getObjVal? "sv_line").getNat?
    if svLine == 0 then
      throw s!"trace sv_elements {kind} '{name}' has sv_line=0"
    return el
  for cp in coreMod.ports do
    match svMod.ports.find? (·.name == cp.name) with
    | none => throw s!"port '{cp.name}' missing in generated SV"
    | some sp =>
      if sp.dir != cp.dir || sp.width != cp.width then
        throw s!"port '{cp.name}' mismatch: CoreIR=({cp.dir}, {cp.width}), SV=({sp.dir}, {sp.width})"
      let _ ← requireTraceElem "port" cp.name
  let coreRegNames := coreMod.registers.map (·.name)
  for cr in coreMod.registers do
    let survived := svMod.regs.any fun sr =>
      sr.name == cr.name ||
      (!coreRegNames.contains sr.name &&
       sr.name.startsWith (cr.name ++ "_") &&
       !(sr.name.drop (cr.name.length + 1)).isEmpty &&
       (sr.name.drop (cr.name.length + 1)).all Char.isDigit)
    if survived then
      let regEl ← requireTraceElem "reg" cr.name
      let alwaysLine ← (← regEl.getObjVal? "always_sv_line").getNat?
      if alwaysLine == 0 then
        throw s!"trace sv_elements reg '{cr.name}' has always_sv_line=0"
  if !svMod.alwaysBlocks.isEmpty then
    let hasAlwaysTrace := svEls.any fun el =>
      jsonStrEq el "kind" "always" &&
      match (el.getObjVal? "sv_line").bind (·.getNat?),
            (el.getObjVal? "sv_end_line").bind (·.getNat?) with
      | .ok sl, .ok eln => sl > 0 && eln >= sl
      | _, _ => false
    if !hasAlwaysTrace then
      throw "trace sv_elements missing 'always' block line range"
  for co in coreMod.outputs do
    let _ ← requireTraceElem "assign" co.name

private def normalizeArrayInstPrefix (s : String) : String :=
  let parts := s.splitOn "__"
  let rec go : List String → String
    | [] => ""
    | [x] => x
    | a :: b :: rest =>
      if !b.isEmpty && b.all Char.isDigit then
        a ++ "_" ++ b ++ (if rest.isEmpty then "" else "__" ++ go rest)
      else
        a ++ "__" ++ go (b :: rest)
  go parts

private def findSpecSVRegName (svMod : SVModule) (coreRegName : String) : Option String :=
  if svMod.regs.any (·.name == coreRegName) then some coreRegName
  else
    let alt := normalizeArrayInstPrefix coreRegName
    if svMod.regs.any (·.name == alt) then some alt
    else
      -- firtool may disambiguate register name e.g. `r_0` if `r` collides with port name `r`
      (svMod.regs.find? (fun r =>
        r.name.startsWith (coreRegName ++ "_") &&
        !(r.name.drop (coreRegName.length + 1)).isEmpty &&
        (r.name.drop (coreRegName.length + 1)).all Char.isDigit)).map (·.name)

private def findSpecSVMemName (svMod : SVModule) (coreMemName : String) : Option String :=
  if svMod.mems.any (·.name == coreMemName) then some coreMemName
  else
    let alt := normalizeArrayInstPrefix coreMemName
    if svMod.mems.any (·.name == alt) then some alt
    else
      (svMod.mems.find? (fun m =>
        m.name.startsWith (coreMemName ++ "_") &&
        !(m.name.drop (coreMemName.length + 1)).isEmpty &&
        (m.name.drop (coreMemName.length + 1)).all Char.isDigit)).map (·.name)

private partial def collectCoreExprRefs (e : CoreIR.Expr)
    (wires regs : Std.HashSet String) : (Std.HashSet String × Std.HashSet String) :=
  match e with
  | .const _ _ _ _ _ _ | .input _ _ => (wires, regs)
  | .wire _ nm => (wires.insert nm, regs)
  | .reg _ nm => (wires, regs.insert nm)
  | .resize _ _ arg | .slice _ _ _ arg | .notOp _ arg | .reduceOp _ arg =>
    collectCoreExprRefs arg wires regs
  | .memRead _ _ addr => collectCoreExprRefs addr wires regs
  | .bitSel _ a b | .binOp _ _ a b | .cmpOp _ a b =>
    let (w1, r1) := collectCoreExprRefs a wires regs
    collectCoreExprRefs b w1 r1
  | .mux _ c t f =>
    let (w1, r1) := collectCoreExprRefs c wires regs
    let (w2, r2) := collectCoreExprRefs t w1 r1
    collectCoreExprRefs f w2 r2
  | .concat _ args | .resolve _ args =>
    args.foldl (fun (w, r) a => collectCoreExprRefs a w r) (wires, regs)

private def collectGuardedRefs (gvs : List CoreIR.GuardedValue)
    (wires regs : Std.HashSet String) : (Std.HashSet String × Std.HashSet String) :=
  gvs.foldl (fun (w, r) gv =>
    let (w1, r1) := collectCoreExprRefs gv.guard w r
    collectCoreExprRefs gv.value w1 r1) (wires, regs)

private def extractIdentTokens (s : String) : List String :=
  let flush (cur : List Char) (acc : List String) : List String :=
    if cur.isEmpty then acc else String.mk cur.reverse :: acc
  let (cur, acc) := s.foldl (fun (cur, acc) c =>
    if c.isAlphanum || c == '_' then (c :: cur, acc)
    else ([], flush cur acc)) ([], [])
  flush cur acc

private def parseLetLhsAndRhs (line : String) : Option (String × String) :=
  match line.splitOn " := " with
  | lhsPart :: rhsParts =>
    let rhs := String.intercalate " := " rhsParts
    let afterLet := (lhsPart.trimLeft.drop 4).trimLeft
    match afterLet.splitOn " " with
    | nm :: _ => if nm.isEmpty then none else some (nm, rhs)
    | [] => none
  | [] => none

private def pruneUnusedLets (lets : List String) (rootExpr : String) : List String :=
  let initUsed := extractIdentTokens rootExpr
  let (_, keptRev) := lets.reverse.foldl (fun (used, acc) line =>
    match parseLetLhsAndRhs line with
    | some (nm, rhs) =>
      if used.contains nm then
        let newUsed := (extractIdentTokens rhs).foldl
          (fun u tok => if u.contains tok then u else tok :: u) used
        (newUsed, line :: acc)
      else
        (used, acc)
    | none => (used, line :: acc)) (initUsed, [])
  keptRev

private def verifyBlockBoundIdents (paramBinders : List String)
    (keptLets : List String) (rootExpr : String) : Except String Unit := do
  let mut bound := paramBinders
  for line in keptLets do
    if let some (lhs, rhs) := parseLetLhsAndRhs line then
      for tok in extractIdentTokens rhs do
        if (tok.startsWith "v_" || tok.startsWith "tv_ssa_") && !bound.contains tok then
          throw s!"unbound or out-of-order identifier '{tok}' in generated Lean proof block"
      bound := lhs :: bound
  for tok in extractIdentTokens rootExpr do
    if (tok.startsWith "v_" || tok.startsWith "tv_ssa_") && !bound.contains tok then
      throw s!"unbound identifier '{tok}' in generated Lean proof expression"

private def pushProofTactic (ls : Array String) (isEmptyParams : Bool) : Array String :=
  if isEmptyParams then
    ls.push "  decide"
  else
    let ls := ls.push "  first"
    let ls := ls.push "  | bv_decide"
    ls.push "  | (try simp only [BitVec.sub_toAdd, BitVec.add_assoc, BitVec.mul_assoc]; first | done | decide | rfl | bv_decide (config := { acNf := true }))"

private def generateProofFile (coreMod : CoreIR.Module) (svMod : SVModule) : Except String String := do
  if !coreMod.memories.isEmpty || !svMod.mems.isEmpty then
    throw "modules with memories are not supported in 2-state BitVec proof mode"
  if !coreMod.inouts.isEmpty || coreMod.ports.any (·.dir == "inout") || svMod.ports.any (·.dir == "inout") then
    throw "modules with inout ports are not supported in 2-state BitVec proof mode"
  if coreMod.hasExternalInstances then
    throw "modules with external instances are not supported in 2-state BitVec proof mode"

  for o in coreMod.outputs do
    validateCoreGuarded2State o.drives
  for w in coreMod.wires do
    validateCoreGuarded2State w.drives
  for r in coreMod.registers do
    if r.initHasZ then
      throw s!"register '{r.name}' has 4-state Z reset value"
    validateCoreGuarded2State r.writes

  -- Build a guaranteed collision-free identifier map for all CoreIR signals
  let allCoreSignalNames :=
    (coreMod.ports.map (·.name)) ++
    (coreMod.registers.map (·.name)) ++
    (coreMod.wires.map (·.name)) ++
    (coreMod.outputs.map (·.name))
  let (coreBaseRename, _) := buildDisjointIdentMap allCoreSignalNames

  -- Identify surviving vs. firtool-elided registers and compute cone of influence
  let mut survivingRegs : List CoreIR.RegDecl := []
  let mut elidedRegs : List CoreIR.RegDecl := []
  let mut svRenamePairs : List (String × String) :=
    (coreMod.ports.filter (·.dir == "input")).map fun p => (p.name, coreBaseRename p.name)
  let mut baseDrivenSVNames : List String :=
    (coreMod.ports.filter (·.dir == "input")).map (·.name)

  for r in coreMod.registers do
    match findSpecSVRegName svMod r.name with
    | some svRName =>
      survivingRegs := survivingRegs ++ [r]
      svRenamePairs := (svRName, coreBaseRename r.name) :: svRenamePairs
      baseDrivenSVNames := svRName :: baseDrivenSVNames
    | none =>
      elidedRegs := elidedRegs ++ [r]

  let mut activeWires : Std.HashSet String := {}
  let mut activeRegs : Std.HashSet String := {}
  for o in coreMod.outputs do
    let (w', r') := collectGuardedRefs o.drives activeWires activeRegs
    activeWires := w'
    activeRegs := r'
  for r in survivingRegs do
    let (w', r') := collectGuardedRefs r.writes activeWires activeRegs
    activeWires := w'
    activeRegs := r'

  let maxFix := coreMod.wires.length + elidedRegs.length + 1
  for _ in List.range maxFix do
    let prevW := activeWires.size
    let prevR := activeRegs.size
    for w in coreMod.wires do
      if activeWires.contains w.name then
        let (w', r') := collectGuardedRefs w.drives activeWires activeRegs
        activeWires := w'
        activeRegs := r'
    for r in elidedRegs do
      if activeRegs.contains r.name then
        let (w', r') := collectGuardedRefs r.writes activeWires activeRegs
        activeWires := w'
        activeRegs := r'
    if activeWires.size == prevW && activeRegs.size == prevR then
      break

  let elidedConst := elidedRegs.filter fun r => activeRegs.contains r.name
  let elidedDead := elidedRegs.filter fun r => !activeRegs.contains r.name
  for r in elidedConst do
    if !r.hasInit then
      throw s!"non-reset register '{r.name}' not found in SV module '{svMod.name}'"

  -- Parameter list: inputs + surviving registers + dead elided registers
  let inParams := coreMod.ports.filter (·.dir == "input")
  let quantifiedRegs := survivingRegs ++ elidedDead
  let paramBinders :=
    (inParams.map fun p => coreBaseRename p.name) ++
    (quantifiedRegs.map fun r => coreBaseRename r.name)
  let paramSig :=
    (inParams.map fun p => s!"({coreBaseRename p.name} : BitVec {p.width})") ++
    (quantifiedRegs.map fun r => s!"({coreBaseRename r.name} : BitVec {r.width})")
  let paramClause := String.intercalate " " paramSig

  let svBaseRename : String → String := fun nm =>
    (svRenamePairs.find? (·.1 == nm)).map (·.2) |>.getD (sanitizeIdent nm)
  let svBaseDriven : String → Bool := fun nm =>
    baseDrivenSVNames.contains nm

  -- Constant elided register bindings + topologically ordered Core wire let-bindings
  let coreConstLets := elidedConst.map fun r =>
    s!"  let {coreBaseRename r.name} : BitVec {r.width} := {SV.emitHexBV r.width r.initHex}"
  let coreWireLets := coreMod.wires.map fun w =>
    let rhs := coreGuardedToLeanBV coreBaseRename w.width w.drives
    s!"  let {coreBaseRename w.name} : BitVec {w.width} := {rhs}"
  let corePrefixLets := coreConstLets ++ coreWireLets

  -- Topologically order all SV combinational units (wire inits, continuous assigns, always_comb blocks)
  let svWidths := svMod.widthLookup
  let svIm := svMod.isMem
  let svIsig := svMod.isSignedIdent

  let wireUnits : List CombUnit := svMod.wires.filterMap fun w =>
    w.initExpr?.map fun e => CombUnit.wireInit w e
  let assignUnits : List CombUnit := svMod.assigns.map CombUnit.contAssign
  let combBlockUnits : List CombUnit :=
    (svMod.alwaysBlocks.filter (·.sens.isEmpty)).map fun ab => CombUnit.combBlock ab.body

  let survivingSVRegNames : List String :=
    survivingRegs.filterMap (fun r => findSpecSVRegName svMod r.name)
  let seqBlocksForRoots := svMod.alwaysBlocks.filter (fun ab => !ab.sens.isEmpty)
  let seqRootReads : List String :=
    seqBlocksForRoots.foldl (fun acc ab =>
      let (_, rs) := collectSeqReadsForTargets survivingSVRegNames ab.body
      rs.foldl (fun xs x => if xs.contains x then xs else xs ++ [x]) acc) []
  let combRootSigs : List String := (coreMod.outputs.map (·.name)) ++ seqRootReads
  let liveCombUnits := filterLiveCombUnits combRootSigs (wireUnits ++ assignUnits ++ combBlockUnits)
  let orderedUnits ← topoOrderCombUnits liveCombUnits.toArray
  let combSt ← orderedUnits.foldlM (fun st unit => do
    match unit with
    | .wireInit w e =>
      e.validate2State svWidths svIm svIsig (st.isSignalBound svBaseDriven)
      let rhs := e.toLeanBVForTarget svWidths (st.lookup svBaseRename) w.width svIm svIsig
      let cv? := tryEvalConst2State svWidths svIm svIsig st.constEnv w.width e
      return st.bindVar w.name w.width rhs cv?
    | .contAssign a =>
      a.expr.validate2State svWidths svIm svIsig (st.isSignalBound svBaseDriven)
      let aw := svWidths a.target
      let rhs := a.expr.toLeanBVForTarget svWidths (st.lookup svBaseRename) aw svIm svIsig
      let cv? := tryEvalConst2State svWidths svIm svIsig st.constEnv aw a.expr
      return st.bindVar a.target aw rhs cv?
    | .combBlock body =>
      symExecCombStmt svMod svWidths svBaseDriven svBaseRename st body) {}

  let svAllPrefixLets := combSt.lets.toList
  let svCombRename : String → String := combSt.lookup svBaseRename
  let svFullDriven : String → Bool := combSt.isSignalBound svBaseDriven

  let mut lines : Array String := #[
    "-- SPDX-License-Identifier: Apache-2.0",
    "import Std.Tactic.BVDecide",
    "set_option linter.unusedVariables false",
    "set_option maxHeartbeats 800000",
    "",
    s!"namespace NSX.TV.{sanitizeIdent coreMod.name}",
    ""
  ]

  let mut theoremNames : Array String := #[]

  -- Output equivalence theorems
  for o in coreMod.outputs do
    let coreExprStr := coreGuardedToLeanBV coreBaseRename o.width o.drives
    if !svFullDriven o.name then
      throw s!"output '{o.name}' assignment not found or undriven in generated SV"
    let rawOutRef := svCombRename o.name
    let svOutW := svWidths o.name
    let svExprStr := SV.emitSetWidth svOutW o.width rawOutRef

    let keptCoreLets := pruneUnusedLets corePrefixLets coreExprStr
    let keptSvLets := pruneUnusedLets svAllPrefixLets svExprStr
    verifyBlockBoundIdents paramBinders keptSvLets svExprStr

    let thmName := s!"equiv_out_{coreBaseRename o.name}"
    theoremNames := theoremNames.push thmName
    lines := lines.push s!"theorem {thmName} {paramClause} :"
    let coreBlock := String.intercalate "\n" (keptCoreLets ++ [s!"  {coreExprStr}"])
    let svBlock := String.intercalate "\n" (keptSvLets ++ [s!"  {svExprStr}"])
    lines := lines.push s!"  (\n{svBlock}\n  ) = (\n{coreBlock}\n  ) := by"
    lines := pushProofTactic lines paramSig.isEmpty
    lines := lines.push ""

  -- Constant elided register inductive invariance theorems
  for r in elidedConst do
    let initStr := SV.emitHexBV r.width r.initHex
    let coreNext := coreRegNextToLeanBV coreMod.config coreBaseRename r
    let thmName := s!"equiv_const_reg_{coreBaseRename r.name}"
    theoremNames := theoremNames.push thmName
    lines := lines.push s!"theorem {thmName} {paramClause} :"
    let coreBlock := String.intercalate "\n" (pruneUnusedLets corePrefixLets coreNext ++ [s!"  {coreNext}"])
    lines := lines.push s!"  ({initStr}) = (\n{coreBlock}\n  ) := by"
    lines := pushProofTactic lines paramSig.isEmpty
    lines := lines.push ""

  -- Register next-state equivalence theorems
  for r in survivingRegs do
    let svRegName ← match findSpecSVRegName svMod r.name with
      | some nm => pure nm
      | none => throw s!"register '{r.name}' missing in SV"
    let coreNext := coreRegNextToLeanBV coreMod.config coreBaseRename r
    let fallback := svBaseRename svRegName
    let seqBlocks := svMod.alwaysBlocks.filter (fun ab => !ab.sens.isEmpty)
    let svNextRaw ← seqBlocks.foldlM
      (fun acc ab => extractSVRegNext svMod svWidths svFullDriven svCombRename svRegName ab.body acc)
      fallback
    let svNext := SV.emitSetWidth (svWidths svRegName) r.width svNextRaw

    let keptCoreLets := pruneUnusedLets corePrefixLets coreNext
    let keptSvLets := pruneUnusedLets svAllPrefixLets svNext
    verifyBlockBoundIdents paramBinders keptSvLets svNext

    let thmName := s!"equiv_reg_{coreBaseRename r.name}"
    theoremNames := theoremNames.push thmName
    lines := lines.push s!"theorem {thmName} {paramClause} :"
    let coreBlock := String.intercalate "\n" (keptCoreLets ++ [s!"  {coreNext}"])
    let svBlock := String.intercalate "\n" (keptSvLets ++ [s!"  {svNext}"])
    lines := lines.push s!"  (\n{svBlock}\n  ) = (\n{coreBlock}\n  ) := by"
    lines := pushProofTactic lines paramSig.isEmpty
    lines := lines.push ""

  for tn in theoremNames do
    lines := lines.push s!"#print axioms {tn}"

  lines := lines.push s!"end NSX.TV.{sanitizeIdent coreMod.name}"
  return String.intercalate "\n" lines.toList ++ "\n"

private def resolveLeanRootDir (explicitRoot? : Option System.FilePath) : IO System.FilePath := do
  if let some p := explicitRoot? then return p
  if ← System.FilePath.pathExists "specs/lean/lakefile.toml" then
    return "specs/lean"
  if ← System.FilePath.pathExists "lakefile.toml" then
    return "."
  return "specs/lean"

private def runProve (corePath svPath tracePath outLeanPath : System.FilePath)
    (leanRoot? : Option System.FilePath) : IO UInt32 := do
  let coreMod ← CoreIR.loadModuleFromFile corePath
  let svText ← IO.FS.readFile svPath
  let svMods ← match SVParser.parseSVModules svText with
    | .ok ms => pure ms
    | .error e =>
      IO.eprintln s!"nsx-tv: SV parse error in {svPath}: {e}"
      return 1
  let svMod ← match svMods.find? (·.name == coreMod.name) with
    | some m => pure m
    | none =>
      IO.eprintln s!"nsx-tv: SV module '{coreMod.name}' not found in {svPath}"
      return 1
  let traceText ← IO.FS.readFile tracePath
  let traceJson ← match Lean.Json.parse traceText with
    | .ok j => pure j
    | .error e =>
      IO.eprintln s!"nsx-tv: invalid trace JSON in {tracePath}: {e}"
      return 1
  if let .error e := checkTraceJson coreMod svMod traceJson then
    IO.eprintln s!"nsx-tv: trace completeness error: {e}"
    return 1

  let proofCode ← match generateProofFile coreMod svMod with
    | .ok code => pure code
    | .error e =>
      IO.eprintln s!"nsx-tv: proof generation failed: {e}"
      return 1

  if let some parent := outLeanPath.parent then
    IO.FS.createDirAll parent
  IO.FS.writeFile outLeanPath proofCode

  let absOut ← IO.FS.realPath outLeanPath
  let leanDir ← resolveLeanRootDir leanRoot?
  let hasLakefile :=
    (← System.FilePath.pathExists (leanDir / "lakefile.toml")) ||
    (← System.FilePath.pathExists (leanDir / "lakefile.lean"))
  if !hasLakefile then
    IO.eprintln s!"nsx-tv: Lean project root unavailable at {leanDir} (missing lakefile)"
    return 2

  let envProbe ← try
    let chk ← IO.Process.output {
      cmd := "lake"
      args := #["env", "lean", "--version"]
      cwd := some leanDir
    }
    pure (some chk)
  catch e =>
    IO.eprintln s!"nsx-tv: failed invoking lake/lean toolchain: {e}"
    pure none

  match envProbe with
  | none => return 2
  | some chk =>
    if chk.exitCode != 0 then
      IO.eprintln s!"nsx-tv: Lean toolchain execution environment unavailable in {leanDir}:"
      IO.eprintln chk.stdout
      IO.eprintln chk.stderr
      return 2

  let resOpt ← try
    let out ← IO.Process.output {
      cmd := "lake"
      args := #["env", "lean", absOut.toString]
      cwd := some leanDir
    }
    pure (some out)
  catch e =>
    IO.eprintln s!"nsx-tv: failed spawning Lean proof check: {e}"
    pure none

  let res ← match resOpt with
    | some r => pure r
    | none => return 2

  if res.exitCode != 0 then
    IO.eprintln s!"nsx-tv: Lean proof verification FAILED for {outLeanPath}:"
    IO.eprintln res.stdout
    IO.eprintln res.stderr
    return 1

  let combined := res.stdout ++ "\n" ++ res.stderr
  if (combined.splitOn "sorryAx").length > 1 then
    IO.eprintln s!"nsx-tv: proof rejected because axiom check detected sorryAx"
    IO.eprintln combined
    return 1

  IO.println s!"nsx-tv PROVED ({coreMod.name}): zero sorryAx via Lean 4 kernel"
  return 0

private def vec4ToJson (v : Vec4) : Lean.Json :=
  match v.toNat? with
  | some n => Lean.Json.num (Lean.JsonNumber.fromNat n)
  | none =>
    if v.all (· == Bit4.BZ) then Lean.Json.str "z" else Lean.Json.str "x"

private def jsonToVec4 (w : Nat) (j : Lean.Json) : Except String Vec4 := do
  match j.getNat? with
  | .ok n => return Vec4.ofNat w n
  | .error _ =>
    match j.getStr? with
    | .ok "z" => return Vec4.allZ w
    | .ok "x" => return Vec4.allX w
    | _ => throw s!"invalid signal drive value: {j}"

private def vec4ToBitsBe (v : Vec4) : String :=
  if v.isEmpty then "0"
  else
    let bs := v.reverse.map fun
      | Bit4.B0 => '0'
      | Bit4.B1 => '1'
      | Bit4.BX => 'x'
      | Bit4.BZ => 'z'
    let dropped := bs.dropWhile (· == '0')
    if dropped.isEmpty then "0" else String.mk dropped

private def formatNatBase (base : Nat) (upper : Bool) (n : Nat) : String :=
  if n == 0 then "0"
  else
    let digs := Nat.toDigits base n
    let mapped := if upper then digs.map Char.toUpper else digs
    String.mk mapped

private def formatVec4Arg (spec : Char) (v : Vec4) : String :=
  match spec with
  | 'b' | 'B' =>
    match v.toNat? with
    | some n => formatNatBase 2 false n
    | none => vec4ToBitsBe v
  | 'o' | 'O' =>
    match v.toNat? with
    | some n => formatNatBase 8 false n
    | none => "x"
  | 'd' | 'D' =>
    match v.toNat? with
    | some n => toString n
    | none => "x"
  | 'x' | 'h' =>
    match v.toNat? with
    | some n => formatNatBase 16 false n
    | none => "x"
  | 'X' | 'H' =>
    match v.toNat? with
    | some n => formatNatBase 16 true n
    | none => "x"
  | 'c' | 'C' =>
    match v.toNat? with
    | some n =>
      let b := n % 256
      if b == 0 then "" else String.singleton (Char.ofNat b)
    | none => "x"
  | 's' | 'S' =>
    match v.toNat? with
    | some n =>
      let numBytes := (v.length + 7) / 8
      let bytes := (List.range numBytes).reverse.filterMap fun idx =>
        let byte := (n >>> (idx * 8)) % 256
        if byte == 0 then none else some (Char.ofNat byte)
      String.mk bytes
    | none => "x"
  | c => String.singleton '%' ++ String.singleton c

private def formatSimString (fmt : String) (args : List Vec4) : String :=
  let rec go (cs : List Char) (rem : List Vec4) (acc : String) : String :=
    match cs with
    | [] => acc
    | '%' :: '%' :: rest => go rest rem (acc ++ "%")
    | '%' :: sp :: rest =>
      match rem with
      | v :: vs => go rest vs (acc ++ formatVec4Arg sp v)
      | [] => go rest [] (acc ++ String.singleton '%' ++ String.singleton sp)
    | c :: rest => go rest rem (acc.push c)
  go fmt.toList args ""

private def parseConfigNat (reqJson : Lean.Json) (key : String) (dflt : Nat) : Nat :=
  match reqJson.getObjVal? "config" with
  | .ok cfgJ =>
    match cfgJ.getObjVal? key with
    | .ok (.str s) => s.toNat?.getD dflt
    | .ok (.num n) => n.toString.toNat?.getD dflt
    | _ => dflt
  | .error _ => dflt

private def hasConfigTiming (reqJson : Lean.Json) : Bool :=
  match reqJson.getObjVal? "config" with
  | .ok cfgJ =>
    match cfgJ.getObjVal? "clock_period_ns", cfgJ.getObjVal? "first_edge_ns" with
    | .ok _, _ => true
    | _, .ok _ => true
    | _, _ => false
  | .error _ => false

private def runSimInner (svMod : SVModule) (coreMod : CoreIR.Module) (reqJson : Lean.Json) :
    IO Lean.Json := do
  let initRstBit := if coreMod.config.resetPolarity == .activeHigh then Bit4.B0 else Bit4.B1
  let mut st ← IO.ofExcept (svMod.initState coreMod.config initRstBit)
  let initialElidedVal (r : CoreIR.RegDecl) : Vec4 :=
    if coreMod.config.resetMode == .async && r.hasReset && r.hasInit &&
       CoreIR.isResetActive4 coreMod.config initRstBit then
      CoreIR.regInitVec r
    else
      Vec4.allZero r.width
  let mut elidedRegs : CoreIR.Env4 :=
    coreMod.registers.filterMap fun r =>
      let svNm := (findSpecSVRegName svMod r.name).getD r.name
      if st.regs.any (·.1 == svNm) then none
      else some (r.name, initialElidedVal r)
  let mut samples : Array Lean.Json := #[]
  let mut events : Array Lean.Json := #[]
  let mut tickIdx : Nat := 0
  let clockPeriodNs := parseConfigNat reqJson "clock_period_ns" 10
  let firstEdgeNs := parseConfigNat reqJson "first_edge_ns" 5
  let emitTimeNs := hasConfigTiming reqJson
  let computeTimeNs (t : Nat) : Nat :=
    if t == 0 then 0 else firstEdgeNs + (t - 1) * clockPeriodNs
  let mkEventJson (t : Nat) (kind text : String) : Lean.Json :=
    let base := [
      ("tick", Lean.Json.num (Lean.JsonNumber.fromNat t)),
      ("kind", Lean.Json.str kind),
      ("text", Lean.Json.str text)
    ]
    if emitTimeNs then
      Lean.Json.mkObj (base ++ [("time_ns", Lean.Json.num (Lean.JsonNumber.fromNat (computeTimeNs t)))])
    else
      Lean.Json.mkObj base
  let mut monitors : Array (Bool × String) :=
    Array.replicate coreMod.simTasks.length (false, "")

  let actionsArr ← match reqJson.getObjVal? "actions" with
    | .ok v =>
      match v.getArr? with
      | .ok a => pure a
      | .error e => throw <| IO.userError e
    | .error _ => pure #[]

  let wipeMemsWith (mems : List (String × List Vec4)) (pred : String → Bool) :
      List (String × List Vec4) :=
    mems.map fun (nm, words) =>
      if pred nm then
        let w := match words.head? with | some v => v.length | none => 1
        (nm, List.replicate words.length (Vec4.allX w))
      else (nm, words)

  let mkCoreState (s : SV.SVSimState) (el : CoreIR.Env4) : CoreIR.SimState4 :=
    let coreRegs := coreMod.registers.map fun r =>
      let svNm := (findSpecSVRegName svMod r.name).getD r.name
      if s.regs.any (·.1 == svNm) then
        (r.name, CoreIR.lookupEnv4 s.regs svNm r.width)
      else
        (r.name, CoreIR.lookupEnv4 el r.name r.width)
    let coreMems := coreMod.memories.map fun mm =>
      let svNm := (findSpecSVMemName svMod mm.name).getD mm.name
      let words := (s.mems.find? (·.1 == svNm)).map (·.2)
        |>.getD (List.replicate mm.depth (Vec4.allX mm.width))
      (mm.name, words)
    { inputs := s.inputs, regs := coreRegs, mems := coreMems : CoreIR.SimState4 }

  let applyAsyncElided (env : CoreIR.Env4) (el : CoreIR.Env4) : CoreIR.Env4 :=
    if coreMod.config.resetMode != .async then el
    else
      el.map fun (nm, curVal) =>
        match coreMod.registers.find? (·.name == nm) with
        | some r =>
          if r.hasReset && r.hasInit &&
             CoreIR.isResetActive4 coreMod.config ((CoreIR.lookupEnv4 env r.resetSignal 1).headD Bit4.BX) then
            (nm, CoreIR.regInitVec r)
          else (nm, curVal)
        | none => (nm, curVal)

  let stepTickElided (sigTicks : String → Bool) (preEnv : CoreIR.Env4) (el : CoreIR.Env4) : CoreIR.Env4 :=
    el.map fun (nm, curVal) =>
      match coreMod.registers.find? (·.name == nm) with
      | some r =>
        if !sigTicks r.clockSignal then
          (nm, curVal)
        else
          let rb := (CoreIR.lookupEnv4 preEnv r.resetSignal 1).headD Bit4.BX
          if r.hasReset && CoreIR.isResetActive4 coreMod.config rb then
            if r.hasInit then (nm, CoreIR.regInitVec r) else (nm, curVal)
          else
            let activeWrites := r.writes.filter fun wr =>
              Vec4.truth (CoreIR.evalExpr4 preEnv wr.guard) == Bit4.B1
            match activeWrites with
            | [] => (nm, curVal)
            | [wr] => (nm, Vec4.resizeUnsigned (CoreIR.evalExpr4 preEnv wr.value) r.width)
            | _ => (nm, Vec4.allX r.width)
      | none => (nm, curVal)

  let isMemRstActive (env : CoreIR.Env4) (svNm : String) : Bool :=
    match coreMod.memories.find? (fun mm => ((findSpecSVMemName svMod mm.name).getD mm.name) == svNm) with
    | some mm =>
      mm.hasReset &&
        let rstBit := (CoreIR.lookupEnv4 env mm.resetSignal 1).headD Bit4.BX
        CoreIR.isResetActive4 coreMod.config rstBit
    | none => false

  for act in actionsArr do
    let op ← IO.ofExcept ((act.getObjVal? "op").bind (·.getStr?))
    match op with
    | "drive" =>
      if !st.stopped then
        let sigObj ← IO.ofExcept (act.getObjVal? "signals")
        match sigObj with
        | .obj kvs =>
          let kvList := kvs.fold (fun acc nm valJ => (nm, valJ) :: acc) []
          let prevEnv ← IO.ofExcept (svMod.evalCombEnv st)
          let mut newInputs := st.inputs
          for (nm, valJ) in kvList do
            let w := svMod.widthLookup nm
            let v ← IO.ofExcept (jsonToVec4 w valJ)
            newInputs := CoreIR.setEnv4 newInputs nm v
          let stAsync ← IO.ofExcept (SV.applyAsyncBlocks svMod { st with inputs := newInputs })
          let st1 ← IO.ofExcept (svMod.stepOnClockTransition prevEnv stAsync)
          let preCore1 := CoreIR.buildWireEnv4 coreMod (mkCoreState st1 elidedRegs)
          elidedRegs := applyAsyncElided preCore1 elidedRegs
          let coreEnv1 := CoreIR.buildWireEnv4 coreMod (mkCoreState st1 elidedRegs)
          let mems' :=
            if coreMod.config.resetMode == .async && st1.hasRunNormalTick then
              wipeMemsWith st1.mems (isMemRstActive coreEnv1)
            else st1.mems
          st := { st1 with mems := mems' }
          for idx in [:coreMod.simTasks.length] do
            if let some t := coreMod.simTasks[idx]? then
              if t.kind == "monitor" && (monitors[idx]!).1 then
                let argVals := t.args.map (CoreIR.evalExpr4 coreEnv1)
                let txt := formatSimString t.formatStr argVals ++ "\n"
                if txt != (monitors[idx]!).2 then
                  monitors := monitors.set! idx (true, txt)
                  events := events.push (mkEventJson tickIdx "monitor" txt)
        | _ => throw <| IO.userError "drive.signals must be an object"
    | "reset" =>
      if !st.stopped then
        let active ← IO.ofExcept ((act.getObjVal? "active").bind (·.getBool?))
        let activeBit :=
          match coreMod.config.resetPolarity with
          | .activeHigh => if active then Bit4.B1 else Bit4.B0
          | .activeLow  => if active then Bit4.B0 else Bit4.B1
        let prevEnv ← IO.ofExcept (svMod.evalCombEnv st)
        let newInputs := CoreIR.setEnv4 st.inputs coreMod.config.resetName [activeBit]
        let stAsync ← IO.ofExcept (SV.applyAsyncBlocks svMod { st with inputs := newInputs })
        let st1 ← IO.ofExcept (svMod.stepOnClockTransition prevEnv stAsync)
        let preCore1 := CoreIR.buildWireEnv4 coreMod (mkCoreState st1 elidedRegs)
        elidedRegs := applyAsyncElided preCore1 elidedRegs
        let coreEnv1 := CoreIR.buildWireEnv4 coreMod (mkCoreState st1 elidedRegs)
        let mems' :=
          if coreMod.config.resetMode == .async && st1.hasRunNormalTick then
            wipeMemsWith st1.mems (isMemRstActive coreEnv1)
          else st1.mems
        st := { st1 with mems := mems' }
        for idx in [:coreMod.simTasks.length] do
          if let some t := coreMod.simTasks[idx]? then
            if t.kind == "monitor" && (monitors[idx]!).1 then
              let argVals := t.args.map (CoreIR.evalExpr4 coreEnv1)
              let txt := formatSimString t.formatStr argVals ++ "\n"
              if txt != (monitors[idx]!).2 then
                monitors := monitors.set! idx (true, txt)
                events := events.push (mkEventJson tickIdx "monitor" txt)
    | "tick" =>
      tickIdx := tickIdx + 1
      if !st.stopped then
        let cs := mkCoreState st elidedRegs
        let coreEnv := CoreIR.buildWireEnv4 coreMod cs
        let hasTopClk := svMod.ports.any fun p => p.name == coreMod.config.clockName
        let inactiveClk := if coreMod.config.clockEdge == .rising then [Bit4.B0] else [Bit4.B1]
        let activeClk := if coreMod.config.clockEdge == .rising then [Bit4.B1] else [Bit4.B0]
        let envLow := CoreIR.buildWireEnv4 coreMod { cs with inputs := CoreIR.setEnv4 cs.inputs coreMod.config.clockName inactiveClk }
        let envHigh := CoreIR.buildWireEnv4 coreMod { cs with inputs := CoreIR.setEnv4 cs.inputs coreMod.config.clockName activeClk }
        let sigTicksOnTop (sigName : String) : Bool :=
          if !hasTopClk then false
          else if sigName == coreMod.config.clockName then true
          else
            let bLo := Vec4.truth (CoreIR.lookupEnv4 envLow sigName 1)
            let bHi := Vec4.truth (CoreIR.lookupEnv4 envHigh sigName 1)
            if coreMod.config.clockEdge == .rising then bLo == Bit4.B0 && bHi == Bit4.B1
            else bLo == Bit4.B1 && bHi == Bit4.B0
        let rstVec := CoreIR.lookupEnv4 coreEnv coreMod.config.resetName 1
        let rstBit := rstVec.headD Bit4.BX
        let rstActive := CoreIR.isResetActive4 coreMod.config rstBit

        -- Evaluate pre-edge simulation tasks (display/write/monitor/finish/stop)
        let mut taskStop := false
        for idx in [:coreMod.simTasks.length] do
          if let some t := coreMod.simTasks[idx]? then
            if Vec4.truth (CoreIR.evalExpr4 coreEnv t.guard) == Bit4.B1 then
              let argVals := t.args.map (CoreIR.evalExpr4 coreEnv)
              match t.kind with
              | "display" =>
                events := events.push (mkEventJson tickIdx "display" (formatSimString t.formatStr argVals ++ "\n"))
              | "write" =>
                events := events.push (mkEventJson tickIdx "write" (formatSimString t.formatStr argVals))
              | "finish" | "stop" =>
                let txt := if t.hasFormat then formatSimString t.formatStr argVals else ""
                events := events.push (mkEventJson tickIdx t.kind txt)
                taskStop := true
              | "monitor" =>
                let txt := formatSimString t.formatStr argVals ++ "\n"
                let (wasArmed, prevTxt) := monitors[idx]!
                if !wasArmed || txt != prevTxt then
                  monitors := monitors.set! idx (true, txt)
                  events := events.push (mkEventJson tickIdx "monitor" txt)
              | _ => pure ()

        let hasRegHazard := coreMod.registers.any fun r =>
          if !sigTicksOnTop r.clockSignal then false
          else
            let rb := (CoreIR.lookupEnv4 coreEnv r.resetSignal 1).headD Bit4.BX
            let rRst := r.hasReset && CoreIR.isResetActive4 coreMod.config rb
            if rRst && r.hasInit then false
            else
              let activeCnt := r.writes.foldl (fun acc wr =>
                if Vec4.truth (CoreIR.evalExpr4 coreEnv wr.guard) == Bit4.B1 then acc + 1 else acc) 0
              activeCnt ≥ 2

        if rstActive then
          if hasRegHazard then
            events := events.push (mkEventJson tickIdx "hazard" "")
          let st1 ← IO.ofExcept (svMod.stepTickWithClock coreMod.config st)
          elidedRegs := stepTickElided sigTicksOnTop coreEnv elidedRegs
          let mems' :=
            if st1.hasRunNormalTick then wipeMemsWith st1.mems (isMemRstActive coreEnv)
            else st1.mems
          st := { st1 with mems := mems', stopped := taskStop }
        else
          let memResults := coreMod.memories.map fun mm =>
            let svNm := (findSpecSVMemName svMod mm.name).getD mm.name
            let memRst := isMemRstActive coreEnv svNm
            if !sigTicksOnTop mm.clockSignal || memRst then
              (svNm, mm.depth, mm.width, false, memRst && st.hasRunNormalTick)
            else
              let memHazard := (List.range mm.depth).any fun idx =>
                let cnt := mm.writes.foldl (fun c wr =>
                  let eb := Vec4.truth (CoreIR.evalExpr4 coreEnv wr.guard)
                  let av := (CoreIR.evalExpr4 coreEnv wr.addr).toNat?
                  if eb == Bit4.B1 && av == some idx then c + 1 else c) 0
                cnt ≥ 2
              let hasInvalid := mm.writes.any fun wr =>
                let eb := Vec4.truth (CoreIR.evalExpr4 coreEnv wr.guard)
                eb != Bit4.B0 && (eb != Bit4.B1 ||
                  match (CoreIR.evalExpr4 coreEnv wr.addr).toNat? with
                  | some idx => idx ≥ mm.depth
                  | none => true)
              (svNm, mm.depth, mm.width, memHazard, hasInvalid)
          let anyMemHazard := memResults.any (fun (_, _, _, h, _) => h)
          if anyMemHazard then
            events := events.push (mkEventJson tickIdx "hazard" "")
            events := events.push (mkEventJson tickIdx "error-stop" "")
            let mems' := st.mems.map fun (svNm, words) =>
              match memResults.find? (fun (nm, _, _, _, _) => nm == svNm) with
              | some (_, d, w, true, _) => (svNm, List.replicate d (Vec4.allX w))
              | _ => (svNm, words)
            st := { st with mems := mems', hasRunNormalTick := true, stopped := true }
          else
            if hasRegHazard then
              events := events.push (mkEventJson tickIdx "hazard" "")
            let st1 ← IO.ofExcept (svMod.stepTickWithClock coreMod.config st)
            elidedRegs := stepTickElided sigTicksOnTop coreEnv elidedRegs
            let mems' := st1.mems.map fun (svNm, words) =>
              match memResults.find? (fun (nm, _, _, _, _) => nm == svNm) with
              | some (_, d, w, _, true) => (svNm, List.replicate d (Vec4.allX w))
              | _ => (svNm, words)
            st := { st1 with mems := mems', hasRunNormalTick := true, stopped := taskStop }

        if !st.stopped then
          let postCoreEnv := CoreIR.buildWireEnv4 coreMod (mkCoreState st elidedRegs)
          for idx in [:coreMod.simTasks.length] do
            if let some t := coreMod.simTasks[idx]? then
              if t.kind == "monitor" && (monitors[idx]!).1 then
                let argVals := t.args.map (CoreIR.evalExpr4 postCoreEnv)
                let txt := formatSimString t.formatStr argVals ++ "\n"
                if txt != (monitors[idx]!).2 then
                  monitors := monitors.set! idx (true, txt)
                  events := events.push (mkEventJson tickIdx "monitor" txt)
    | "sample" =>
      let sigsArr ← IO.ofExcept ((act.getObjVal? "signals").bind (·.getArr?))
      let env ← IO.ofExcept (svMod.evalCombEnv st)
      let mut entries : List (String × Lean.Json) := []
      for sJ in sigsArr do
        let sName ← IO.ofExcept sJ.getStr?
        let sw := svMod.widthLookup sName
        let v := CoreIR.lookupEnv4 env sName sw
        entries := entries ++ [(sName, vec4ToJson v)]
      samples := samples.push (Lean.Json.mkObj entries)
    | other => throw <| IO.userError s!"unknown simulation action '{other}'"

  let portsJson := Lean.Json.mkObj <| svMod.ports.map fun p =>
    (p.name, Lean.Json.arr #[Lean.Json.str p.dir, Lean.Json.num (Lean.JsonNumber.fromNat p.width)])

  return Lean.Json.mkObj [
    ("samples", Lean.Json.arr samples),
    ("ports", portsJson),
    ("events", Lean.Json.arr events)
  ]

private def runSim (svPath corePath reqPath : System.FilePath) : IO UInt32 := do
  let coreMod ← CoreIR.loadModuleFromFile corePath
  let svText ← IO.FS.readFile svPath
  let svMods ← match SVParser.parseSVModules svText with
    | .ok ms => pure ms
    | .error e =>
      IO.eprintln s!"nsx-tv --sim: SV parse error: {e}"
      return 1
  let svMod ← match svMods.find? (·.name == coreMod.name) with
    | some m => pure m
    | none =>
      IO.eprintln s!"nsx-tv --sim: module '{coreMod.name}' not found in {svPath}"
      return 1
  let reqText ← IO.FS.readFile reqPath
  let reqJson ← match Lean.Json.parse reqText with
    | .ok j => pure j
    | .error e =>
      IO.eprintln s!"nsx-tv --sim: invalid request JSON: {e}"
      return 1

  try
    let outObj ← runSimInner svMod coreMod reqJson
    IO.println outObj.compress
    return 0
  catch e =>
    IO.eprintln s!"nsx-tv --sim: execution error: {e}"
    return 1

def main (args : List String) : IO UInt32 := do
  match args with
  | ["--prove", corePath, svPath, tracePath, "--out-lean", outPath] =>
    runProve corePath svPath tracePath outPath none
  | ["--prove", corePath, svPath, tracePath, "--out-lean", outPath, "--lean-dir", leanDir] =>
    runProve corePath svPath tracePath outPath (some leanDir)
  | ["--sim", svPath, corePath, reqPath] =>
    runSim svPath corePath reqPath
  | _ =>
    IO.eprintln "Usage:"
    IO.eprintln "  nsx-tv --prove <core.json> <generated.sv> <trace.json> --out-lean <TV_Mod.lean> [--lean-dir <dir>]"
    IO.eprintln "  nsx-tv --sim <generated.sv> <core.json> <request.json>"
    return 1
