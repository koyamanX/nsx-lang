-- SPDX-License-Identifier: Apache-2.0
import Lean.Data.Json
import NSX.FourState
import NSX.CoreIR
import NSX.SVIR
import NSX.SVParser

/-!
# NSX Translation Validator & SV シミュレータ (`nsx-tv`)

1. `--prove <core.json> <generated.sv> <trace.json> --out-lean <TV_Mod.lean>`:
   `firtool` が出力した実際の `.sv` をパースし、全出力・全レジスタについて
   `∀ regs inputs rst, svFunc ... = coreFunc ...` を Lean 4 カーネル (`bv_decide`) で証明・検査する。
2. `--sim <generated.sv> <core.json> <request.json>`:
   パースした `.sv` 上で適合試験アクション列 (`drive`, `reset`, `tick`, `sample`) を実行し JSON 結果を出力する。
-/

open NSX
open NSX.CoreIR
open NSX.SV
open NSX.SVParser

private def sanitizeIdent (s : String) : String :=
  let cleaned := s.map fun c => if c.isAlphanum || c == '_' then c else '_'
  "v_" ++ cleaned

private partial def coreExprToLeanBV (envNameMap : String → String) (e : CoreIR.Expr) : String :=
  match e with
  | .const w hv _ _ _ _ => SV.emitHexBV w hv
  | .input _ nm => envNameMap nm
  | .wire _ nm => envNameMap nm
  | .reg _ nm => envNameMap nm
  | .resize w isSigned arg =>
    let aw := arg.width
    let inner := coreExprToLeanBV envNameMap arg
    if aw == w then inner
    else if isSigned then s!"(BitVec.signExtend {w} ({inner}))"
    else s!"(BitVec.setWidth {w} ({inner}))"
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
    let ls := coreExprToLeanBV envNameMap lhs
    let rs := coreExprToLeanBV envNameMap rhs
    let condStr := match pred with
      | "eq" => s!"({ls}) == ({rs})"
      | "ne" => s!"({ls}) != ({rs})"
      | "ult" => s!"BitVec.ult ({ls}) ({rs})"
      | "ule" => s!"BitVec.ule ({ls}) ({rs})"
      | "ugt" => s!"BitVec.ult ({rs}) ({ls})"
      | "uge" => s!"BitVec.ule ({rs}) ({ls})"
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
    | .const _ "1" _ false => coreExprToLeanBV envNameMap gv.value
    | _ =>
      let gs := coreExprToLeanBV envNameMap gv.guard
      let gw := gv.guard.width
      let vs := coreExprToLeanBV envNameMap gv.value
      s!"(if ({gs}) != 0#{gw} then ({vs}) else 0#{w})"
  | gv :: rest =>
    let gs := coreExprToLeanBV envNameMap gv.guard
    let gw := gv.guard.width
    let vs := coreExprToLeanBV envNameMap gv.value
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
        let vs := coreExprToLeanBV envNameMap wr.value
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

private partial def extractSVRegNext (svMod : SVModule) (widths : String → Nat) (rename : String → String)
    (regTarget : String) (st : SVStmt) (fallback : String) : String :=
  match st with
  | .nonblock target rhs =>
    if target == regTarget then rhs.toLeanBV widths rename (widths regTarget)
    else fallback
  | .nonblockSlice target msb lsb rhs =>
    if target != regTarget then fallback
    else
      let tw := widths regTarget
      let hi := Nat.max msb lsb
      let lo := Nat.min msb lsb
      let sw := hi - lo + 1
      let seg := rhs.toLeanBV widths rename sw
      if sw == tw then seg
      else if hi + 1 == tw && lo > 0 then
        s!"(({seg}) ++ (BitVec.extractLsb' 0 {lo} ({fallback})))"
      else if hi + 1 < tw && lo == 0 then
        s!"((BitVec.extractLsb' {hi + 1} {tw - (hi + 1)} ({fallback})) ++ ({seg}))"
      else
        s!"((BitVec.extractLsb' {hi + 1} {tw - (hi + 1)} ({fallback})) ++ ({seg}) ++ (BitVec.extractLsb' 0 {lo} ({fallback})))"
  | .block stmts =>
    stmts.foldl (fun acc sub => extractSVRegNext svMod widths rename regTarget sub acc) fallback
  | .ifElse cond tS fS? =>
    let cw := cond.selfWidth widths
    let cs := cond.toLeanBV widths rename cw
    let tExpr := extractSVRegNext svMod widths rename regTarget tS fallback
    let fExpr := match fS? with
      | some fS => extractSVRegNext svMod widths rename regTarget fS fallback
      | none => fallback
    if tExpr == fallback && fExpr == fallback then fallback
    else s!"(if ({cs}) != 0#{cw} then ({tExpr}) else ({fExpr}))"
  | .forLoop _ _ _ _ _ | .regBlock _ _ | .regSliceBlock _ _ _ _
  | .regDynBitBlock _ _ _ | .memNonblock _ _ _ | .memBlock _ _ _ | .noop => fallback

private structure SymCombState where
  lets : Array String := #[]
  env : List (String × String) := []
  nextId : Nat := 0

private def SymCombState.lookup (st : SymCombState) (baseRename : String → String) (nm : String) : String :=
  (st.env.find? (·.1 == nm)).map (·.2) |>.getD (baseRename nm)

private def SymCombState.bindTemp (st : SymCombState) (w : Nat) (rhs : String) : (String × SymCombState) :=
  let ssa := s!"v_comb_{st.nextId}"
  let line := s!"  let {ssa} : BitVec {w} := {rhs}"
  (ssa, { st with lets := st.lets.push line, nextId := st.nextId + 1 })

private def SymCombState.bindVar (st : SymCombState) (nm : String) (w : Nat) (rhs : String) : SymCombState :=
  let (ssa, st1) := st.bindTemp w rhs
  { st1 with env := (nm, ssa) :: st1.env.filter (·.1 != nm) }

private partial def symExecCombStmt (widths : String → Nat) (baseRename : String → String)
    (st : SymCombState) : SVStmt → SymCombState
  | .noop => st
  | .block stmts => stmts.foldl (symExecCombStmt widths baseRename) st
  | .regBlock target rhs =>
    let tw := widths target
    let valStr := rhs.toLeanBV widths (st.lookup baseRename) tw
    st.bindVar target tw valStr
  | .regSliceBlock target msb lsb rhs =>
    let tw := widths target
    let hi := Nat.max msb lsb
    let lo := Nat.min msb lsb
    let sw := hi - lo + 1
    let seg := rhs.toLeanBV widths (st.lookup baseRename) sw
    let cur := st.lookup baseRename target
    let merged :=
      if sw == tw then seg
      else if hi + 1 == tw && lo > 0 then
        s!"(({seg}) ++ (BitVec.extractLsb' 0 {lo} ({cur})))"
      else if hi + 1 < tw && lo == 0 then
        s!"((BitVec.extractLsb' {hi + 1} {tw - (hi + 1)} ({cur})) ++ ({seg}))"
      else
        s!"((BitVec.extractLsb' {hi + 1} {tw - (hi + 1)} ({cur})) ++ ({seg}) ++ (BitVec.extractLsb' 0 {lo} ({cur})))"
    st.bindVar target tw merged
  | .regDynBitBlock target idx rhs =>
    let tw := widths target
    let rb := rhs.toLeanBV widths (st.lookup baseRename) 1
    let cur := st.lookup baseRename target
    match idx with
    | .lit _ hv _ _ =>
      let bIdx := Vec4.parseHexNat hv
      if bIdx ≥ tw then st
      else if tw ≤ 1 then st.bindVar target tw rb
      else if bIdx + 1 == tw then
        st.bindVar target tw s!"(({rb}) ++ (BitVec.extractLsb' 0 {bIdx} ({cur})))"
      else if bIdx == 0 then
        st.bindVar target tw s!"((BitVec.extractLsb' 1 {tw - 1} ({cur})) ++ ({rb}))"
      else
        st.bindVar target tw s!"((BitVec.extractLsb' {bIdx + 1} {tw - (bIdx + 1)} ({cur})) ++ ({rb}) ++ (BitVec.extractLsb' 0 {bIdx} ({cur})))"
    | _ =>
      let iw := idx.selfWidth widths
      let is := idx.toLeanBV widths (st.lookup baseRename) iw
      let bits := (List.range tw).reverse.map fun k =>
        s!"(if ({is}) == {k}#{iw} then ({rb}) else (BitVec.extractLsb' {k} 1 ({cur})))"
      let merged := match bits with
        | [] => "0#1"
        | hd :: tl => tl.foldl (fun acc b => s!"({acc} ++ {b})") hd
      st.bindVar target tw merged
  | .ifElse cond tS fS? =>
    let cw := cond.selfWidth widths
    let cs := cond.toLeanBV widths (st.lookup baseRename) cw
    let (cVar, stCond) := st.bindTemp cw cs
    let stT := symExecCombStmt widths baseRename stCond tS
    let stF := match fS? with
      | some fs => symExecCombStmt widths baseRename { stT with env := stCond.env } fs
      | none => { stT with env := stCond.env }
    let allKeys := (stT.env.map (·.1) ++ stF.env.map (·.1)).foldl
      (fun acc k => if acc.contains k then acc else acc ++ [k]) []
    allKeys.foldl (fun curSt k =>
      let vt := stT.lookup baseRename k
      let vf := stF.lookup baseRename k
      if vt == vf then
        { curSt with env := (k, vt) :: curSt.env.filter (·.1 != k) }
      else
        curSt.bindVar k (widths k) s!"(if ({cVar}) != 0#{cw} then ({vt}) else ({vf}))")
      { stF with env := stCond.env }
  | .forLoop _ _ cond _ body =>
    let bound : Nat :=
      match cond with
      | .bin "<" _ (.lit _ hv _ _) => Nat.min 32 (Vec4.parseHexNat hv)
      | _ => 2
    (List.range bound).foldl (fun curSt _ => symExecCombStmt widths baseRename curSt body) st
  | _ => st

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
      (svMod.regs.find? (fun r => r.name.startsWith (coreRegName ++ "_"))).map (·.name)

private def findSpecSVMemName (svMod : SVModule) (coreMemName : String) : Option String :=
  if svMod.mems.any (·.name == coreMemName) then some coreMemName
  else
    let alt := normalizeArrayInstPrefix coreMemName
    if svMod.mems.any (·.name == alt) then some alt
    else
      (svMod.mems.find? (fun m => m.name.startsWith (coreMemName ++ "_"))).map (·.name)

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

private def pushProofTactic (ls : Array String) (isEmptyParams : Bool) : Array String :=
  if isEmptyParams then
    ls.push "  decide"
  else
    let ls := ls.push "  first"
    let ls := ls.push "  | bv_decide"
    ls.push "  | (try simp only [BitVec.sub_toAdd, BitVec.add_assoc, BitVec.mul_assoc]; first | done | decide | rfl | bv_decide (config := { acNf := true }))"

private def generateProofFile (coreMod : CoreIR.Module) (svMod : SVModule) : Except String String := do
  -- Identify surviving vs. firtool-elided registers and compute cone of influence
  let mut survivingRegs : List CoreIR.RegDecl := []
  let mut elidedRegs : List CoreIR.RegDecl := []
  let mut svRenamePairs : List (String × String) :=
    (coreMod.ports.filter (·.dir == "input")).map fun p => (p.name, sanitizeIdent p.name)
  for r in coreMod.registers do
    match findSpecSVRegName svMod r.name with
    | some svRName =>
      survivingRegs := survivingRegs ++ [r]
      svRenamePairs := (svRName, sanitizeIdent r.name) :: svRenamePairs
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
  let paramSig :=
    (inParams.map fun p => s!"({sanitizeIdent p.name} : BitVec {p.width})") ++
    (quantifiedRegs.map fun r => s!"({sanitizeIdent r.name} : BitVec {r.width})")
  let paramClause := String.intercalate " " paramSig

  let svBaseRename : String → String := fun nm =>
    (svRenamePairs.find? (·.1 == nm)).map (·.2) |>.getD (sanitizeIdent nm)

  let coreBaseRename : String → String := fun nm => sanitizeIdent nm

  -- Constant elided register bindings + topologically ordered Core wire let-bindings
  let coreConstLets := elidedConst.map fun r =>
    s!"  let {sanitizeIdent r.name} : BitVec {r.width} := {SV.emitHexBV r.width r.initHex}"
  let coreWireLets := coreMod.wires.map fun w =>
    let rhs := coreGuardedToLeanBV coreBaseRename w.width w.drives
    s!"  let {sanitizeIdent w.name} : BitVec {w.width} := {rhs}"
  let corePrefixLets := coreConstLets ++ coreWireLets

  -- Collect SV wire let-bindings (topological in firtool output) and always_comb SSA bindings
  let svWidths := svMod.widthLookup
  let svWireLets := svMod.wires.filterMap fun w =>
    match w.initExpr? with
    | some e => some s!"  let {sanitizeIdent w.name} : BitVec {w.width} := {e.toLeanBV svWidths svBaseRename w.width}"
    | none => none

  let combBlocks := svMod.alwaysBlocks.filter (·.sens.isEmpty)
  let combSt := combBlocks.foldl (fun st ab => symExecCombStmt svWidths svBaseRename st ab.body) {}
  let svCombLets := combSt.lets.toList
  let svCombRename : String → String := combSt.lookup svBaseRename

  let svAssignMap := svMod.assigns.map fun a => (a.target, a.expr)
  let svAssignLets := svMod.assigns.map fun a =>
    let aw := svWidths a.target
    s!"  let {sanitizeIdent a.target} : BitVec {aw} := {a.expr.toLeanBV svWidths svCombRename aw}"
  let svAllPrefixLets := svWireLets ++ svCombLets ++ svAssignLets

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
    let svExprStr ← match svAssignMap.find? (·.1 == o.name) with
      | some (_, e) => pure (e.toLeanBV svWidths svCombRename o.width)
      | none =>
        if combSt.env.any (·.1 == o.name) then
          pure (svCombRename o.name)
        else if svMod.wires.any (·.name == o.name) then
          pure (sanitizeIdent o.name)
        else
          throw s!"output '{o.name}' assignment not found in generated SV"

    let thmName := s!"equiv_out_{sanitizeIdent o.name}"
    theoremNames := theoremNames.push thmName
    lines := lines.push s!"theorem {thmName} {paramClause} :"
    let coreBlock := String.intercalate "\n" (pruneUnusedLets corePrefixLets coreExprStr ++ [s!"  {coreExprStr}"])
    let svBlock := String.intercalate "\n" (pruneUnusedLets svAllPrefixLets svExprStr ++ [s!"  {svExprStr}"])
    lines := lines.push s!"  (\n{svBlock}\n  ) = (\n{coreBlock}\n  ) := by"
    lines := pushProofTactic lines paramSig.isEmpty
    lines := lines.push ""

  -- Constant elided register inductive invariance theorems
  for r in elidedConst do
    let initStr := SV.emitHexBV r.width r.initHex
    let coreNext := coreRegNextToLeanBV coreMod.config coreBaseRename r
    let thmName := s!"equiv_const_reg_{sanitizeIdent r.name}"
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
    let svNext := seqBlocks.foldl
      (fun acc ab => extractSVRegNext svMod svWidths svCombRename svRegName ab.body acc)
      fallback

    let thmName := s!"equiv_reg_{sanitizeIdent r.name}"
    theoremNames := theoremNames.push thmName
    lines := lines.push s!"theorem {thmName} {paramClause} :"
    let coreBlock := String.intercalate "\n" (pruneUnusedLets corePrefixLets coreNext ++ [s!"  {coreNext}"])
    let svBlock := String.intercalate "\n" (pruneUnusedLets svAllPrefixLets svNext ++ [s!"  {svNext}"])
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

  let initRstBit := if coreMod.config.resetPolarity == .activeHigh then Bit4.B0 else Bit4.B1
  let mut st := svMod.initState coreMod.config initRstBit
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
    let op ← match (← IO.ofExcept ((act.getObjVal? "op").bind (·.getStr?))) with
      | s => pure s
    match op with
    | "drive" =>
      if !st.stopped then
        let sigObj ← IO.ofExcept (act.getObjVal? "signals")
        match sigObj with
        | .obj kvs =>
          let kvList := kvs.fold (fun acc nm valJ => (nm, valJ) :: acc) []
          let prevEnv := svMod.evalCombEnv st
          let mut newInputs := st.inputs
          for (nm, valJ) in kvList do
            let w := svMod.widthLookup nm
            let v ← IO.ofExcept (jsonToVec4 w valJ)
            newInputs := CoreIR.setEnv4 newInputs nm v
          let stAsync := SV.applyAsyncBlocks svMod { st with inputs := newInputs }
          let st1 := svMod.stepOnClockTransition prevEnv stAsync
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
        let prevEnv := svMod.evalCombEnv st
        let newInputs := CoreIR.setEnv4 st.inputs coreMod.config.resetName [activeBit]
        let stAsync := SV.applyAsyncBlocks svMod { st with inputs := newInputs }
        let st1 := svMod.stepOnClockTransition prevEnv stAsync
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
          let st1 := svMod.stepTickWithClock coreMod.config st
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
            let st1 := svMod.stepTickWithClock coreMod.config st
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
      let env := svMod.evalCombEnv st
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

  let outObj := Lean.Json.mkObj [
    ("samples", Lean.Json.arr samples),
    ("ports", portsJson),
    ("events", Lean.Json.arr events)
  ]
  IO.println outObj.compress
  return 0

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
