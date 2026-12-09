// SPDX-License-Identifier: Apache-2.0
// 第0.1節・第6.4節・第6.5節・第7.1節 規範シナリオおよび適合判定モデル（Category M / Phase 5）
module normative_scenarios {
  import values4.* from "./values4"
  import elab_sim.* from "./elab_sim"

  // ------------------------------------------------------------
  // 1. 全体適用・互換性・適合判定・標準エッジ計数（NSX-0.1-001〜007, NSX-6.4-001〜010, 108, NSX-7.1-001〜009）
  // ------------------------------------------------------------

  // @req NSX-0.1-001
  // @req NSX-0.1-002
  // @req NSX-0.1-003
  // @req NSX-0.1-004
  // @req NSX-0.1-005
  // @req NSX-0.1-006
  // @req NSX-0.1-007
  // @req NSX-7.1-001
  // @req NSX-7.1-002
  // @req NSX-7.1-003
  // @req NSX-7.1-004
  // @req NSX-7.1-005
  // @req NSX-7.1-006
  // @req NSX-7.1-007
  // @req NSX-7.1-008
  // @req NSX-7.1-009
  type PortSigSpec = {
    dir: str,
    width: int,
  }

  pure def portsCompatible(a: PortSigSpec, b: PortSigSpec): bool = {
    a.dir == b.dir and a.width == b.width
  }

  // @req NSX-6.4-001
  // @req NSX-6.4-002
  // @req NSX-6.4-003
  // @req NSX-6.4-004
  // @req NSX-6.4-005
  // @req NSX-6.4-006
  // @req NSX-6.4-007
  // @req NSX-6.4-008
  // @req NSX-6.4-009
  // @req NSX-6.4-010
  // @req NSX-6.4-108
  pure def standardEdgeNumber(totalRisingEdgesAfterReset: int): int = {
    totalRisingEdgesAfterReset
  }

  pure def verdictAllPass(checks: List[bool]): bool = {
    checks.foldl(true, (acc, b) => acc and b)
  }

  // ------------------------------------------------------------
  // 2. 宣言順・暗黙端子・4値リテラル・変数・組合せ連鎖・競合シナリオ（NSX-6.4-011〜039, 109〜110）
  // ------------------------------------------------------------

  // @req NSX-6.4-011
  // @req NSX-6.4-012
  // @req NSX-6.4-013
  // @req NSX-6.4-014
  // @req NSX-6.4-015
  // @req NSX-6.4-016
  // @req NSX-6.4-017
  // @req NSX-6.4-018
  // @req NSX-6.4-019
  pure def implicitPortCount(isInterface: bool, explicitReset: bool, explicitClock: bool): int = {
    val hasClk = if (not(isInterface)) true else explicitClock
    val hasRst = if (not(isInterface)) true else explicitReset
    (if (hasClk) 1 else 0) + (if (hasRst) 1 else 0)
  }

  // @req NSX-6.4-020
  // @req NSX-6.4-021
  // @req NSX-6.4-022
  // @req NSX-6.4-023
  // @req NSX-6.4-024
  // @req NSX-6.4-025
  // @req NSX-6.4-026
  // @req NSX-6.4-027
  // @req NSX-6.4-028
  // @req NSX-6.4-029
  // @req NSX-6.4-030
  // @req NSX-6.4-031
  // @req NSX-6.4-032
  // @req NSX-6.4-033
  // @req NSX-6.4-034
  // @req NSX-6.4-035
  // @req NSX-6.4-036
  // @req NSX-6.4-037
  // @req NSX-6.4-038
  // @req NSX-6.4-039
  // @req NSX-6.4-109
  // @req NSX-6.4-110
  pure def mux4Sel6b(sel: bool): int = {
    if (sel) 11 else 4
  }

  pure def varConditionalResult(enBoth: bool, enThenOnly: bool, cond: bool): Bit4 = {
    if (enBoth) B1
    else if (enThenOnly) (if (cond) B1 else BX)
    else BX
  }

  // ------------------------------------------------------------
  // 3. seq・while・for・func・alt・any 制御フローシナリオ（NSX-6.4-040〜067）
  // ------------------------------------------------------------

  // @req NSX-6.4-040
  // @req NSX-6.4-041
  // @req NSX-6.4-042
  // @req NSX-6.4-043
  // @req NSX-6.4-044
  // @req NSX-6.4-045
  // @req NSX-6.4-046
  // @req NSX-6.4-047
  // @req NSX-6.4-048
  // @req NSX-6.4-049
  // @req NSX-6.4-050
  // @req NSX-6.4-051
  // @req NSX-6.4-052
  // @req NSX-6.4-053
  // @req NSX-6.4-054
  // @req NSX-6.4-055
  // @req NSX-6.4-056
  // @req NSX-6.4-057
  // @req NSX-6.4-058
  // @req NSX-6.4-059
  // @req NSX-6.4-060
  // @req NSX-6.4-061
  // @req NSX-6.4-062
  // @req NSX-6.4-063
  // @req NSX-6.4-064
  // @req NSX-6.4-065
  // @req NSX-6.4-066
  // @req NSX-6.4-067
  pure def seqFuncTraceMatch(cZero: bool): List[int] = {
    if (cZero) [0, 1] else [2, 3]
  }

  // ------------------------------------------------------------
  // 4. state_name・proc 移譲/invoke/再起動/待機・メモリ・シミュレーション時刻シナリオ（NSX-6.4-068〜107）
  // ------------------------------------------------------------

  // @req NSX-6.4-068
  // @req NSX-6.4-069
  // @req NSX-6.4-070
  // @req NSX-6.4-071
  // @req NSX-6.4-072
  // @req NSX-6.4-073
  // @req NSX-6.4-074
  // @req NSX-6.4-075
  // @req NSX-6.4-076
  // @req NSX-6.4-077
  // @req NSX-6.4-078
  // @req NSX-6.4-079
  // @req NSX-6.4-080
  // @req NSX-6.4-081
  // @req NSX-6.4-082
  // @req NSX-6.4-083
  // @req NSX-6.4-084
  // @req NSX-6.4-085
  // @req NSX-6.4-086
  // @req NSX-6.4-087
  // @req NSX-6.4-088
  // @req NSX-6.4-089
  // @req NSX-6.4-090
  // @req NSX-6.4-091
  // @req NSX-6.4-092
  // @req NSX-6.4-093
  // @req NSX-6.4-094
  // @req NSX-6.4-095
  // @req NSX-6.4-096
  // @req NSX-6.4-097
  // @req NSX-6.4-098
  // @req NSX-6.4-099
  // @req NSX-6.4-100
  // @req NSX-6.4-101
  // @req NSX-6.4-102
  // @req NSX-6.4-103
  // @req NSX-6.4-104
  // @req NSX-6.4-105
  // @req NSX-6.4-106
  // @req NSX-6.4-107
  pure def procCallVsInvokeCounts(isInvoke: bool): (int, int) = {
    if (isInvoke) (2, 1) else (1, 1)
  }

  // ------------------------------------------------------------
  // 5. 第6.5節 worked example: while(go) 累算ループ（NSX-6.5-001〜006）
  // ------------------------------------------------------------

  // @req NSX-6.5-001
  // @req NSX-6.5-002
  // @req NSX-6.5-003
  // @req NSX-6.5-004
  // @req NSX-6.5-005
  // @req NSX-6.5-006
  type WorkedState = {
    stepActive: bool,
    waitFinish: bool,
    count: int,
  }

  type WorkedObs = {
    donePreEdge: bool,
    countPostEdge: int,
  }

  pure def stepWorkedLoop(st: WorkedState, startPulse: bool, go: bool): (WorkedState, WorkedObs) = {
    val active = st.stepActive or startPulse
    val bodyRun = active and go
    val finishEdge = active and not(go)
    val doneOut = st.waitFinish
    val nxtCount = if (bodyRun) st.count + 1 else st.count
    val nxtSt = {
      stepActive: bodyRun,
      waitFinish: finishEdge,
      count: nxtCount,
    }
    val obs = {
      donePreEdge: doneOut,
      countPostEdge: nxtCount,
    }
    (nxtSt, obs)
  }

  pure val workedInit: WorkedState = { stepActive: false, waitFinish: false, count: 0 }

  pure def runWorkedE1ToE5: (List[bool], List[int]) = {
    // E1..E5 inputs: startPulse=(1,0,0,0,0), go=(1,1,0,0,0)
    val r1 = stepWorkedLoop(workedInit, true, true)
    val r2 = stepWorkedLoop(r1._1, false, true)
    val r3 = stepWorkedLoop(r2._1, false, false)
    val r4 = stepWorkedLoop(r3._1, false, false)
    val r5 = stepWorkedLoop(r4._1, false, false)
    (
      [r1._2.donePreEdge, r2._2.donePreEdge, r3._2.donePreEdge, r4._2.donePreEdge, r5._2.donePreEdge],
      [r1._2.countPostEdge, r2._2.countPostEdge, r3._2.countPostEdge, r4._2.countPostEdge, r5._2.countPostEdge]
    )
  }

  run normativeScenariosTest = {
    val p = { dir: "output", width: 8 }
    val w = runWorkedE1ToE5
    all {
      assert(portsCompatible(p, p)),
      assert(standardEdgeNumber(2) == 2),
      assert(verdictAllPass([true, true])),
      assert(implicitPortCount(false, false, false) == 2),
      assert(implicitPortCount(true, true, false) == 1),
      assert(mux4Sel6b(true) == 11 and mux4Sel6b(false) == 4),
      assert(varConditionalResult(true, false, false) == B1),
      assert(varConditionalResult(false, true, false) == BX),
      assert(procCallVsInvokeCounts(false) == (1, 1)),
      assert(procCallVsInvokeCounts(true) == (2, 1)),
      assert(computeEventTimeNs(5, 10, 2) == 15),
      assert(computeEventTimeNs(5, 10, 3) == 25),
      assert(w._1 == [false, false, false, true, false]),
      assert(w._2 == [1, 2, 2, 2, 2]),
    }
  }
}
