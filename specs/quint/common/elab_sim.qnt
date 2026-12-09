// SPDX-License-Identifier: Apache-2.0
// クロック・リセット・エラボレーション・シミュレーションタスクモデル（Unit Q7）
//
// 対応する仕様範囲: 第6.1節(001〜005, 013, 015, 016), 第6.2節(010〜012), 第5.1-5.2節, 第6.3節
module elab_sim {
  import values4.* from "./values4"
  import rtl_cycle.* from "./rtl_cycle"

  // ------------------------------------------------------------
  // 1. 共通クロック・クロック/リセット設定・分周子クロック（NSX-6.1-001〜005, 013, 016）
  // ------------------------------------------------------------

  // モジュールのクロック/リセット設定（既定は m_clock / p_reset、interface で抑制可）
  // @req NSX-6.1-001
  // @req NSX-6.1-002
  // @req NSX-6.1-003
  // @req NSX-6.1-004
  // @req NSX-6.1-013
  type ClockResetPolicy = {
    clockName: str,
    resetName: str,
    clockRising: bool,
    resetCfg: ResetConfig,
    isInterface: bool,
  }

  pure val defaultClockResetPolicy: ClockResetPolicy = {
    clockName: "m_clock",
    resetName: "p_reset",
    clockRising: true,
    resetCfg: defaultResetConfig,
    isInterface: false,
  }

  pure def hasImplicitClockResetPorts(p: ClockResetPolicy): bool = {
    not(p.isInterface)
  }

  pure def isActiveClockEdge(p: ClockResetPolicy, prevClk: bool, nextClk: bool): bool = {
    if (p.clockRising) (not(prevClk) and nextClk)
    else (prevClk and not(nextClk))
  }

  // 分周クロック接続された子インスタンスレジスタの更新（NSX-6.1-005, 016）
  // @req NSX-6.1-005
  // @req NSX-6.1-016
  pure def evalChildDivClockReg(
    resetCfg: ResetConfig,
    rstBit: Bit4,
    childClkEdge: bool,
    curVal: Vec4,
    initVal: Vec4,
    writeEn: bool,
    nextVal: Vec4,
    w: int
  ): Vec4 = {
    if (isResetActive(resetCfg, rstBit) and (resetCfg.isAsync or childClkEdge)) {
      resizeUnsigned4(initVal, w)
    } else if (childClkEdge and writeEn) {
      resizeUnsigned4(nextVal, w)
    } else {
      curVal
    }
  }

  // ------------------------------------------------------------
  // 2. 符号付き32ビット整数包装と generate 反復上限
  // ------------------------------------------------------------

  pure val GEN_MAX_ITERS: int = 10000

  pure def wrapSigned32(x: int): int = {
    val m = ((x % 4294967296) + 4294967296) % 4294967296
    if (m >= 2147483648) (m - 4294967296) else m
  }

  pure def canUnrollStep(iterCount: int): bool = {
    iterCount <= GEN_MAX_ITERS
  }

  // ------------------------------------------------------------
  // 3. §6.3 _time / _init / _delay / タスク起動 / 時刻記録（NSX-6.2-010〜012）
  // ------------------------------------------------------------

  // @req NSX-6.2-010
  // @req NSX-6.2-011
  // @req NSX-6.2-012
  type SimEventRecord = {
    tick: int,
    timeNs: int,
    hasTimeNs: bool,
    kind: str,
    text: str,
  }

  pure def computeEventTimeNs(firstEdgeNs: int, clockPeriodNs: int, tick: int): int = {
    firstEdgeNs + (tick - 1) * clockPeriodNs
  }

  // _time カウンタは初期値 0、リセットの影響を受けず毎有効クロック立ち上がりで +1
  pure def nextSimTime(curTime: int): int = curTime + 1

  // _init ステップ遷移: 3回目の立ち上がり(tick == 3)で Step 0 を起動し、_delay(N) は N サイクル消費する
  pure def initFirstFireTick: int = 3

  pure def initNextDelayTick(fireTick: int, delayCycles: int): int = {
    fireTick + delayCycles + 1
  }

  // _monitor 状態機械: TICK 起動時に武装＋初回発火、以降は TICK/DRIVE/RESET の変化毎に発火
  type MonitorState = {
    armed: bool,
    lastText: str,
  }

  pure def stepMonitorOnTick(ms: MonitorState, guardEn: bool, curText: str): { state: MonitorState, emit: bool } = {
    if (not(ms.armed)) {
      if (guardEn) { state: { armed: true, lastText: curText }, emit: true }
      else { state: ms, emit: false }
    } else if (curText != ms.lastText) {
      { state: { armed: true, lastText: curText }, emit: true }
    } else {
      { state: ms, emit: false }
    }
  }

  pure def stepMonitorOnDriveReset(ms: MonitorState, curText: str): { state: MonitorState, emit: bool } = {
    if (ms.armed and curText != ms.lastText) {
      { state: { armed: true, lastText: curText }, emit: true }
    } else {
      { state: ms, emit: false }
    }
  }

  // ------------------------------------------------------------
  // 単体テスト・状態検証
  // ------------------------------------------------------------

  var qTime: int
  var qHalted: bool
  var qMon: MonitorState

  action init = all {
    qTime' = 0,
    qHalted' = false,
    qMon' = { armed: false, lastText: "" },
  }

  action tickStep = all {
    not(qHalted),
    qTime' = nextSimTime(qTime),
    qHalted' = false,
    qMon' = stepMonitorOnTick(qMon, true, "v=0").state,
  }

  action step = tickStep

  val inv_time_nonneg: bool = qTime >= 0

  run elabSimTest = {
    val clkOk = defaultClockResetPolicy.clockName == "m_clock" and
                defaultClockResetPolicy.resetName == "p_reset" and
                hasImplicitClockResetPorts(defaultClockResetPolicy) and
                isActiveClockEdge(defaultClockResetPolicy, false, true) and
                not(isActiveClockEdge(defaultClockResetPolicy, true, false))
    val divRst = evalChildDivClockReg(defaultResetConfig, B1, false, [B1, B1], [B0, B1], false, [B0, B0], 2) == [B0, B1]
    val wrapOk = wrapSigned32(2147483647 + 1) == -2147483648 and wrapSigned32(65536 * 65536) == 0
    val timingOk = computeEventTimeNs(5, 10, 3) == 25 and initNextDelayTick(3, 3) == 7
    val mon0 = stepMonitorOnTick({ armed: false, lastText: "" }, true, "v=0")
    val mon1 = stepMonitorOnDriveReset(mon0.state, "v=1")
    all {
      assert(clkOk),
      assert(divRst),
      assert(wrapOk),
      assert(canUnrollStep(10000) and not(canUnrollStep(10001))),
      assert(timingOk),
      assert(mon0.emit and mon0.state.armed),
      assert(mon1.emit and mon1.state.lastText == "v=1"),
    }
  }
}
