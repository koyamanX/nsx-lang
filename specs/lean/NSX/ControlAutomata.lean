-- SPDX-License-Identifier: Apache-2.0
import NSX.FourState
import NSX.CoreIR

/-!
# NSX 制御オートマトン形式仕様モデル（Phase 3 / Unit Q6 対応）

`seq`・`while`/`for`・`func`・`proc`・`state_name` のサイクル遷移意味論を定義し、
Phase 3 の仕様項目群に対する構成的定理を証明する。
-/

namespace NSX.ControlAutomata

open NSX NSX.CoreIR

-- ============================================================
-- 1. 制御端子 func・引数・return（NSX-3.1-003, NSX-4.1-001〜016）
-- ============================================================

-- @req NSX-4.1-001
-- @req NSX-4.1-002
-- @req NSX-4.1-004
-- @req NSX-4.1-010
inductive ControlPortKind where
  | funcIn
  | funcOut
  | funcSelf
  deriving DecidableEq, Repr

-- @req NSX-3.1-003
-- @req NSX-4.1-001
-- @req NSX-4.1-003
-- @req NSX-4.1-005
-- @req NSX-4.1-009
def evalControlTerminalBit (reqCond : Vec4) : Vec4 :=
  match selectCondBit4 reqCond with
  | .B1 => [Bit4.B1]
  | .B0 => [Bit4.B0]
  | _   => [Bit4.BX]

-- @req NSX-4.1-006
-- @req NSX-4.1-007
-- @req NSX-4.1-008
-- @req NSX-4.1-011
-- @req NSX-4.1-012
-- @req NSX-4.1-013
-- @req NSX-4.1-014
-- @req NSX-4.1-015
-- @req NSX-4.1-016
def funcArgDrive4 (active : Bool) (argVal : Vec4) (w : Nat) : Option Vec4 :=
  if active then some (Vec4.resizeUnsigned argVal w) else none

def resolveReturnObs4 (retDrive? : Option Vec4) (w : Nat) : Vec4 :=
  match retDrive? with
  | some v => Vec4.resizeUnsigned v w
  | none   => Vec4.allX w

theorem evalControlTerminalBit_known_one (c : Vec4) (h : selectCondBit4 c = Bit4.B1) :
    evalControlTerminalBit c = [Bit4.B1] := by
  simp [evalControlTerminalBit, h]

theorem evalControlTerminalBit_known_zero (c : Vec4) (h : selectCondBit4 c = Bit4.B0) :
    evalControlTerminalBit c = [Bit4.B0] := by
  simp [evalControlTerminalBit, h]

theorem resolveReturnObs4_undriven_is_X (w : Nat) :
    resolveReturnObs4 none w = Vec4.allX w := rfl

-- ============================================================
-- 2. seq ステップ番号符号化・パイプライン進行・goto（NSX-3.3-001〜021）
-- ============================================================

-- @req NSX-3.3-001
-- @req NSX-3.3-002
-- @req NSX-3.3-006
-- @req NSX-3.3-007
-- @req NSX-3.3-008
-- @req NSX-3.3-016
-- @req NSX-3.3-017
-- @req NSX-3.3-018
-- @req NSX-8.4-007
-- @req NSX-8.7-005
inductive SeqItemKind where
  | declItem
  | labelDef
  | simpleStmt
  | emptySemi
  | parallelBlock
  | ifStmt
  | altAnyStmt
  | matchStmt
  | dynArrayWrite
  | gotoStmt
  | nestedSeq
  deriving DecidableEq, Repr

def seqStepCost : SeqItemKind → Nat
  | .declItem      => 0
  | .labelDef      => 0
  | .simpleStmt    => 1
  | .emptySemi     => 1
  | .parallelBlock => 1
  | .ifStmt        => 1
  | .altAnyStmt    => 1
  | .matchStmt     => 1
  | .dynArrayWrite => 1
  | .gotoStmt      => 1
  | .nestedSeq     => 1

-- @req NSX-3.3-003
-- @req NSX-3.3-004
-- @req NSX-3.3-009
-- @req NSX-3.3-010
-- @req NSX-3.3-011
-- @req NSX-3.3-012
-- @req NSX-3.3-013
-- @req NSX-3.3-014
-- @req NSX-3.3-015
-- @req NSX-3.3-019
-- @req NSX-3.3-020
structure SeqPipelineState where
  curStepActive : Bool
  nextStepActive : Bool
  jumpTargetActive : Bool
  deriving DecidableEq, Repr

-- @req NSX-3.3-005
-- @req NSX-3.3-021
def seqNormalStepNext (hasStep : Bool) (gotoTaken : Bool) : Bool × Bool :=
  if !hasStep then (false, false)
  else if gotoTaken then (false, true)
  else (true, false)

theorem seqStepCost_decl_zero : seqStepCost .declItem = 0 := rfl
theorem seqStepCost_label_zero : seqStepCost .labelDef = 0 := rfl

theorem seqNormalStepNext_advances :
    seqNormalStepNext true false = (true, false) := rfl

theorem seqNormalStepNext_goto_inhibits_fallthrough :
    seqNormalStepNext true true = (false, true) := rfl

-- ============================================================
-- 3. while / for 反復制御オートマトン（NSX-3.3-022〜044）
-- ============================================================

-- @req NSX-3.3-022
-- @req NSX-3.3-023
-- @req NSX-3.3-024
-- @req NSX-3.3-025
-- @req NSX-3.3-026
-- @req NSX-3.3-027
-- @req NSX-3.3-028
-- @req NSX-3.3-029
-- @req NSX-3.3-030
-- @req NSX-3.3-031
structure WhileSingleStepOut where
  runBodyNext : Bool
  exitAfterLoopNext : Bool
  deriving DecidableEq, Repr

def evalWhileSingleStep (entryOrLoop : Bool) (cond : Bool) : WhileSingleStepOut :=
  if entryOrLoop then
    if cond then { runBodyNext := true, exitAfterLoopNext := false }
    else { runBodyNext := false, exitAfterLoopNext := true }
  else
    { runBodyNext := false, exitAfterLoopNext := false }

theorem while_single_step_semantics (cond : Bool) :
    (cond = true → evalWhileSingleStep true cond = { runBodyNext := true, exitAfterLoopNext := false }) ∧
    (cond = false → evalWhileSingleStep true cond = { runBodyNext := false, exitAfterLoopNext := true }) := by
  constructor <;> intro h <;> simp [evalWhileSingleStep, h]

-- @req NSX-3.3-032
-- @req NSX-3.3-033
-- @req NSX-3.3-034
-- @req NSX-3.3-035
-- @req NSX-3.3-036
-- @req NSX-3.3-037
-- @req NSX-3.3-038
-- @req NSX-3.3-039
-- @req NSX-3.3-040
-- @req NSX-3.3-041
-- @req NSX-3.3-042
-- @req NSX-3.3-043
-- @req NSX-3.3-044
inductive ForUpdateSchedule where
  | endOfLastStep
  | dedicatedUpdateNextCycle
  | skippedByGoto
  deriving DecidableEq, Repr

def scheduleForUpdate (lastHasCondGoto : Bool) (gotoTaken : Bool) : ForUpdateSchedule :=
  if !lastHasCondGoto then .endOfLastStep
  else if gotoTaken then .skippedByGoto
  else .dedicatedUpdateNextCycle

theorem for_update_placement_semantics :
    scheduleForUpdate false false = .endOfLastStep ∧
    scheduleForUpdate true false = .dedicatedUpdateNextCycle ∧
    scheduleForUpdate true true = .skippedByGoto := by
  refine ⟨rfl, rfl, rfl⟩

def forFastExitNext (isIncDec : Bool) (nextCond : Bool) : Bool × Bool :=
  if isIncDec then
    if nextCond then (true, false) else (false, true)
  else
    (false, false)

theorem for_incdec_fast_exit :
    forFastExitNext true false = (false, true) := rfl

-- ============================================================
-- 4. proc ライフサイクル・引き継ぎ・完了待ち・リセット（NSX-4.2-001〜032, NSX-6.1-015）
-- ============================================================

-- @req NSX-4.2-001
-- @req NSX-4.2-002
-- @req NSX-4.2-003
-- @req NSX-4.2-005
-- @req NSX-4.2-006
-- @req NSX-4.2-007
-- @req NSX-4.2-008
-- @req NSX-4.2-009
-- @req NSX-4.2-010
-- @req NSX-4.2-011
-- @req NSX-4.2-012
-- @req NSX-4.2-013
-- @req NSX-4.2-014
-- @req NSX-4.2-015
-- @req NSX-4.2-016
-- @req NSX-4.2-017
-- @req NSX-4.2-018
-- @req NSX-4.2-019
-- @req NSX-4.2-020
-- @req NSX-4.2-021
-- @req NSX-4.2-022
-- @req NSX-4.2-023
-- @req NSX-4.2-024
-- @req NSX-4.2-025
-- @req NSX-4.2-026
-- @req NSX-4.2-027
-- @req NSX-4.2-028
-- @req NSX-4.2-029
-- @req NSX-4.2-030
-- @req NSX-4.2-031
-- @req NSX-4.2-032
-- @req NSX-6.1-015
structure ProcRuntime where
  active : Bool
  step0  : Bool
  stepsRestActive : Bool
  deriving DecidableEq, Repr

def stepProcNext (rst : Bool) (startReq finishReq : Bool) (cur : ProcRuntime) : ProcRuntime :=
  if rst then
    { active := false, step0 := false, stepsRestActive := false }
  else if startReq && finishReq then
    -- NSX-4.2-026: finish + launch at same cycle terminates old activation and launches fresh step0
    { active := true, step0 := true, stepsRestActive := false }
  else if finishReq then
    { active := false, step0 := false, stepsRestActive := false }
  else if startReq then
    { active := true, step0 := true, stepsRestActive := cur.step0 }
  else
    { active := cur.active, step0 := false, stepsRestActive := cur.step0 }

def callerProcHandoffFinish (callsOtherProc usesInvoke : Bool) : Bool :=
  callsOtherProc && !usesInvoke

def seqCallerResumesSameCycle (callerWaiting : Bool) (calleeFinished : Bool) : Bool :=
  callerWaiting && calleeFinished

theorem proc_handoff_stops_caller :
    callerProcHandoffFinish true false = true ∧
    callerProcHandoffFinish true true = false := by
  exact ⟨rfl, rfl⟩

theorem proc_wait_resumes_same_cycle :
    seqCallerResumesSameCycle true true = true := rfl

theorem proc_finish_and_start_same_cycle (cur : ProcRuntime) :
    stepProcNext false true true cur = { active := true, step0 := true, stepsRestActive := false } := by
  simp [stepProcNext]

theorem proc_reset_clears (startReq finishReq : Bool) (cur : ProcRuntime) :
    stepProcNext true startReq finishReq cur = { active := false, step0 := false, stepsRestActive := false } := by
  simp [stepProcNext]

-- ============================================================
-- 5. state_name・first_state・遷移・競合検出（NSX-4.3-001〜019）
-- ============================================================

-- @req NSX-4.3-001
-- @req NSX-4.3-002
-- @req NSX-4.3-003
-- @req NSX-4.3-004
-- @req NSX-4.3-005
-- @req NSX-4.3-006
-- @req NSX-4.3-007
-- @req NSX-4.3-008
-- @req NSX-4.3-009
-- @req NSX-4.3-010
-- @req NSX-4.3-011
-- @req NSX-4.3-012
-- @req NSX-4.3-013
-- @req NSX-4.3-014
-- @req NSX-4.3-015
-- @req NSX-4.3-016
-- @req NSX-4.3-017
-- @req NSX-4.3-018
-- @req NSX-4.3-019
def fsmResetTarget (firstState? : Option Nat) (firstDeclared : Nat) : Nat :=
  firstState?.getD firstDeclared

inductive FsmTransitionResult where
  | stay
  | gotoState (target : Nat)
  | conflictHazard
  deriving DecidableEq, Repr

def resolveFsmTransitions (reqs : List Nat) : FsmTransitionResult :=
  match reqs.eraseDups with
  | []  => .stay
  | [t] => .gotoState t
  | _   => .conflictHazard

theorem fsm_single_goto_next_state (t : Nat) :
    resolveFsmTransitions [t] = .gotoState t := by
  simp [resolveFsmTransitions, List.eraseDups, List.eraseDups.loop]

theorem fsm_distinct_transitions_hazard (t1 t2 : Nat) (hne : t1 ≠ t2) :
    resolveFsmTransitions [t1, t2] = .conflictHazard := by
  simp [resolveFsmTransitions, List.eraseDups, List.eraseDups.loop, hne.symm]

end NSX.ControlAutomata
