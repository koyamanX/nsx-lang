-- SPDX-License-Identifier: Apache-2.0
import Lean.Data.Json
import NSX.FourState
import NSX.CoreIR

/-!
# Quint ITF トレース対 NSX CoreIR 適合チェッカ (`nsx-itf-check`)

Quint が出力した ITF トレース (`*.itf.json`) の全状態を走査し、
`CoreIR.Module` の状態遷移・観測出力値との完全一致を検証する。
-/

open NSX
open NSX.CoreIR

private def parseITFBit4 (j : Lean.Json) : Except String Bit4 := do
  let tag ← (← j.getObjVal? "tag").getStr?
  match tag with
  | "B0" => return .B0
  | "B1" => return .B1
  | "BX" => return .BX
  | "BZ" => return .BZ
  | _ => throw s!"unknown ITF Bit4 tag: {tag}"

private def parseITFVec4 (j : Lean.Json) : Except String Vec4 := do
  match j.getArr? with
  | .ok arr =>
    let mut bs := []
    for item in arr do
      bs := bs ++ [← parseITFBit4 item]
    return bs
  | .error _ =>
    -- Single scalar Bit4 variable (e.g. `en`, `p_reset`)
    let b ← parseITFBit4 j
    return [b]

private def parseITFBool (j : Lean.Json) : Bool :=
  j.getBool?.toOption.getD false

private def getObjField? (j : Lean.Json) (k : String) : Option Lean.Json :=
  match j.getObjVal? k with
  | .ok v => some v
  | .error _ => none

def checkITFTrace (m : CoreIR.Module) (itfJson : Lean.Json) : Except String Nat := do
  let statesArr ← (← itfJson.getObjVal? "states").getArr?
  if statesArr.isEmpty then
    throw "ITF trace has zero states"

  let rstName := m.config.resetName
  let inputPorts := m.ports.filter (·.dir == "input")

  let mut cur : SimState4 := initState4 m Bit4.B1
  let mut checked := 0

  for i in [0 : statesArr.size] do
    let sj := statesArr[i]!
    -- Check if reset or non-reset inputs changed or if `r` ticked
    let mut newInputs := cur.inputs
    for p in inputPorts do
      if p.name != m.config.clockName then
        if let some pj := getObjField? sj p.name then
          let v ← parseITFVec4 pj
          newInputs := CoreIR.setEnv4 newInputs p.name (Vec4.resizeUnsigned v p.width)

    let nextState : SimState4 := { cur with inputs := newInputs }

    -- Detect clock tick if register values changed while reset was unchanged or if we check
    -- `stepTick4` vs hold (`applyAsyncReset4`). Notice in `NSX_A_3_002`:
    -- state 0: init, state 1: drive(0,0,0), state 2: resetAct(true), state 3: tickAct(hasTicked=true),
    -- state 4: resetAct(false), state 5: drive(3,5,1), state 6: tickAct (r changes 0 -> 8!).
    let mut expectedRegs := nextState.regs
    let mut didTick := false
    if i > 0 then
      let prevSj := statesArr[i - 1]!
      let mut regChangedFromPrev := false
      for r in m.registers do
        if let (some rPrevJ, some rCurJ) := (getObjField? prevSj r.name, getObjField? sj r.name) then
          if (← parseITFVec4 rPrevJ) != (← parseITFVec4 rCurJ) then
            regChangedFromPrev := true
      -- If async reset didn't explain a register change, or reset transitioned off->stay, check tick:
      let afterAsync := CoreIR.applyAsyncReset4 m nextState
      let mut asyncMatches := true
      for r in m.registers do
        if let some rCurJ := getObjField? sj r.name then
          let rv ← parseITFVec4 rCurJ
          if rv != CoreIR.lookupEnv4 afterAsync.regs r.name r.width then
            asyncMatches := false
      if !asyncMatches || (regChangedFromPrev && CoreIR.isResetActive4 m.config (CoreIR.lookupEnv4 newInputs rstName 1 |>.headD .B0)) then
        let (ticked, _) := CoreIR.stepTick4 m nextState
        expectedRegs := ticked.regs
        didTick := true
      else
        expectedRegs := afterAsync.regs

    cur := { inputs := newInputs, regs := expectedRegs }

    -- Compare all register values present in the ITF state
    for r in m.registers do
      if let some rj := getObjField? sj r.name then
        let actualR ← parseITFVec4 rj
        let expR := CoreIR.lookupEnv4 cur.regs r.name r.width
        if actualR != expR then
          throw s!"state {i} register '{r.name}' mismatch (didTick={didTick}): expected {repr expR}, ITF has {repr actualR}"

    -- Compare all output values present in the ITF state
    let outs := CoreIR.sampleOutputs4 m cur
    for o in m.outputs do
      if let some oj := getObjField? sj o.name then
        let actualO ← parseITFVec4 oj
        let expO := (outs.find? (·.1 == o.name)).map (·.2) |>.getD (Vec4.allX o.width)
        if actualO != expO then
          throw s!"state {i} output '{o.name}' mismatch: expected {repr expO}, ITF has {repr actualO}"

    checked := checked + 1

  return checked

def main (args : List String) : IO UInt32 := do
  match args with
  | [corePath, itfPath] =>
    let coreMod ← CoreIR.loadModuleFromFile corePath
    let itfText ← IO.FS.readFile itfPath
    match Lean.Json.parse itfText with
    | .error e =>
      IO.eprintln s!"nsx-itf-check: invalid JSON in {itfPath}: {e}"
      return 1
    | .ok itfJson =>
      match checkITFTrace coreMod itfJson with
      | .error e =>
        IO.eprintln s!"nsx-itf-check FAILED ({coreMod.name}): {e}"
        return 1
      | .ok nStates =>
        IO.println s!"nsx-itf-check OK ({coreMod.name}): verified {nStates} states against ITF trace {itfPath}"
        return 0
  | _ =>
    IO.eprintln "Usage: nsx-itf-check <module.core.json> <trace.itf.json>"
    return 1
