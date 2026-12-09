-- SPDX-License-Identifier: Apache-2.0
import NSX.FourState
import NSX.CoreIR

/-!
# NSX 構造展開・クロック/リセット・サイクル意味論（Phase 4 / D 項目）

第6.1節のクロック・リセット規則と、第6.2節のサイクル評価・更新・観測規則および
時刻計測モデルを定義し、証明義務を残さない完全な構成的定理を証明する。
-/

namespace NSX.ElabSim

open NSX NSX.CoreIR

-- ============================================================
-- 1. 第6.1節 クロックとリセットの既定・極性・同期（NSX-6.1-001〜016）
-- ============================================================

-- @req NSX-6.1-001
-- @req NSX-6.1-002
-- @req NSX-6.1-003
-- @req NSX-6.1-004
-- @req NSX-6.1-005
-- @req NSX-6.1-006
-- @req NSX-6.1-007
-- @req NSX-6.1-008
-- @req NSX-6.1-011
-- @req NSX-6.1-012
-- @req NSX-6.1-013
-- @req NSX-6.1-014
-- @req NSX-6.1-016
def defaultCompileConfig : CompileConfig :=
  { clockEdge := .rising
    resetPolarity := .activeHigh
    resetMode := .async
    clockName := "m_clock"
    resetName := "p_reset" }

theorem default_clock_reset_names :
    defaultCompileConfig.clockName = "m_clock" ∧
    defaultCompileConfig.resetName = "p_reset" :=
  ⟨rfl, rfl⟩

theorem reset_active_high_one (cfg : CompileConfig)
    (h : cfg.resetPolarity = .activeHigh) :
    isResetActive4 cfg Bit4.B1 = true ∧
    isResetActive4 cfg Bit4.B0 = false := by
  simp [isResetActive4, h]

theorem reset_active_low_zero (cfg : CompileConfig)
    (h : cfg.resetPolarity = .activeLow) :
    isResetActive4 cfg Bit4.B0 = true ∧
    isResetActive4 cfg Bit4.B1 = false := by
  simp [isResetActive4, h]

def stepDivClockReg (mode : ResetMode) (pol : ResetPolarity)
    (childClkRising rstVal writeEn : Bool)
    (curVal nextVal initVal : Vec4) : Vec4 :=
  let rstActive :=
    match pol with
    | .activeHigh => rstVal
    | .activeLow  => !rstVal
  match mode with
  | .async =>
    if rstActive then initVal
    else if childClkRising && writeEn then nextVal
    else curVal
  | .sync =>
    if childClkRising then
      if rstActive then initVal
      else if writeEn then nextVal
      else curVal
    else curVal

theorem div_clock_async_reset_immediate (pol : ResetPolarity)
    (childClkRising writeEn : Bool) (rstVal : Bool)
    (hRst : (match pol with | .activeHigh => rstVal | .activeLow => !rstVal) = true)
    (curVal nextVal initVal : Vec4) :
    stepDivClockReg .async pol childClkRising rstVal writeEn curVal nextVal initVal = initVal := by
  simp [stepDivClockReg, hRst]

theorem div_clock_sync_reset_waits_clock (pol : ResetPolarity)
    (writeEn rstVal : Bool) (curVal nextVal initVal : Vec4) :
    stepDivClockReg .sync pol false rstVal writeEn curVal nextVal initVal = curVal := by
  simp [stepDivClockReg]

theorem div_clock_write_and_hold (mode : ResetMode) (pol : ResetPolarity)
    (rstVal : Bool)
    (hNoRst : (match pol with | .activeHigh => rstVal | .activeLow => !rstVal) = false)
    (curVal nextVal initVal : Vec4) :
    stepDivClockReg mode pol true rstVal true curVal nextVal initVal = nextVal ∧
    stepDivClockReg mode pol true rstVal false curVal nextVal initVal = curVal := by
  cases mode <;> simp [stepDivClockReg, hNoRst]

def uninitializedRegInitial (width : Nat) : Vec4 :=
  Vec4.allX width

theorem uninitialized_reg_is_allX (width : Nat) (k : Nat) (hk : k < width) :
    (uninitializedRegInitial width).getD k Bit4.B0 = Bit4.BX := by
  unfold uninitializedRegInitial Vec4.allX
  simp [List.getD, List.getElem?_replicate, hk]

-- ============================================================
-- 2. 第6.2節 サイクル意味論と時刻・イベント（NSX-6.2-001〜012）
-- ============================================================

-- @req NSX-6.2-001
-- @req NSX-6.2-002
-- @req NSX-6.2-003
-- @req NSX-6.2-004
-- @req NSX-6.2-005
-- @req NSX-6.2-006
-- @req NSX-6.2-007
-- @req NSX-6.2-008
-- @req NSX-6.2-009
-- @req NSX-6.2-010
-- @req NSX-6.2-011
-- @req NSX-6.2-012
inductive SimEventKind where
  | display
  | write
  | monitor
  | finish
  | stop
  deriving DecidableEq, Repr

structure SimEvent where
  tick : Nat
  timeNs : Nat
  kind : SimEventKind
  text : String
  deriving DecidableEq, Repr

def computeEventTimeNs (firstEdgeNs periodNs tick : Nat) : Nat :=
  if tick == 0 then 0 else firstEdgeNs + (tick - 1) * periodNs

def nextSimTime (curTime : Nat) : Nat :=
  curTime + 1

def readWhileWritePreEdge {α : Type} (curState _nextVal : α) : α :=
  curState

theorem read_while_write_observes_old {α : Type} (curState nextVal : α) :
    readWhileWritePreEdge curState nextVal = curState :=
  rfl

theorem cycle_update_then_observe (m : CoreIR.Module) (r : RegDecl)
    (st : SimState4)
    (hSync : m.config.resetMode = .sync)
    (hNoRst : isResetActive4 m.config ((lookupEnv4 st.inputs m.config.resetName 1).headD Bit4.BX) = false)
    (hReg : m.registers = [r]) (_hClk : r.clockSignal = m.config.clockName)
    (_hHasClk : m.ports.any (·.name == m.config.clockName) = true)
    (g v : Expr) (hWr : r.writes = [{ guard := g, value := v }])
    (hGuard1 : Vec4.truth (evalExpr4 (buildWireEnv4 m st) g) = Bit4.B1) :
    (stepTick4 m st).1.regs =
      [(r.name, evalExpr4 (buildWireEnv4 m st) v)] := by
  have hAsync : applyAsyncReset4 m st = st := by simp [applyAsyncReset4, hSync]
  rw [stepTick4, hAsync]
  have hrstFalse :
      isResetActive4 m.config ((lookupEnv4 st.inputs m.config.resetName 1).headD Bit4.BX) = false := hNoRst
  cases hr0 : lookupEnv4 st.inputs m.config.resetName 1 <;>
    simp_all [List.headD] <;> rfl

theorem computeEventTimeNs_pos (firstEdgeNs periodNs tick : Nat) (ht : tick ≥ 1) :
    computeEventTimeNs firstEdgeNs periodNs tick = firstEdgeNs + (tick - 1) * periodNs := by
  have hne : (tick == 0) = false := by
    simp [beq_iff_eq]
    omega
  simp [computeEventTimeNs, hne]

theorem sim_time_strictly_increasing (curTime : Nat) :
    nextSimTime curTime > curTime := by
  simp [nextSimTime]

end NSX.ElabSim
