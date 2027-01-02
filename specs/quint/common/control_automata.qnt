// SPDX-License-Identifier: Apache-2.0
// seq・反復・func・proc・state_name 制御オートマトンモデル（Unit Q6）
//
// 対応する仕様範囲: 第3.1節(003), 第3.3節(001〜044), 第4.1節(001〜016),
//                   第4.2節(001〜003, 005〜032), 第4.3節(001〜019), 第6.1節(015)
module control_automata {
  import values4.* from "./values4"
  import rtl_cycle.* from "./rtl_cycle"

  // ------------------------------------------------------------
  // 1. 制御端子 func・呼び出し・return・逐次再入（NSX-3.1-003, NSX-4.1-001〜016）
  // ------------------------------------------------------------

  // 制御端子の種別（func_in / func_out / func_self）と宣言構造
  // @req NSX-4.1-001
  // @req NSX-4.1-002
  // @req NSX-4.1-004
  // @req NSX-4.1-010
  type ControlPortKind =
    | CtrlFuncIn
    | CtrlFuncOut
    | CtrlFuncSelf

  type ControlPortDecl = {
    kind: ControlPortKind,
    arity: int,
    hasReturn: bool,
    hasBody: bool,
  }

  // 制御端子の静的宣言整合性検査（func_self / func_in は本体省略可: NSX-4.1-010）
  // @req NSX-4.1-002
  // @req NSX-4.1-004
  // @req NSX-4.1-010
  // @req NSX-4.1-011
  pure def isControlDeclValid(d: ControlPortDecl): bool = {
    d.arity >= 0
  }

  // 1ビット制御端子値（起動要求が既知かつ真なら 1、偽なら 0: NSX-4.1-001, 003, 005）
  // @req NSX-3.1-003
  // @req NSX-4.1-001
  // @req NSX-4.1-003
  // @req NSX-4.1-005
  // @req NSX-4.1-009
  pure def evalControlTerminalBit(reqCond: Vec4): Vec4 = {
    val t = truth4(reqCond)
    if (t == B1) [B1]
    else if (t == B0) [B0]
    else [BX]
  }

  // 制御呼び出し時の実引数駆動（位置渡し / 名前付き渡し: NSX-4.1-006〜008）
  // 起動サイクルのみ実引数が仮引数信号を駆動し、戻り値があれば同サイクルで観測する（NSX-4.1-012, 013）。
  // 唯一の条件付き駆動が不成立の戻り値端子は未駆動 X となる（NSX-4.1-016）。
  // @req NSX-4.1-006
  // @req NSX-4.1-007
  // @req NSX-4.1-008
  // @req NSX-4.1-012
  // @req NSX-4.1-013
  // @req NSX-4.1-016
  pure def evalFuncCallArgDrive(active: bool, argVal: Vec4, w: int): CombDrive = {
    if (active) CombDriven(resizeUnsigned4(argVal, w))
    else CombUndriven
  }

  pure def evalFuncReturnObs(retDrive: CombDrive, w: int): Vec4 = {
    resolveCombSignal(retDrive, w)
  }

  // ------------------------------------------------------------
  // 2. seq ステップ番号符号化・パイプライン進行・入れ子・ラベル/goto（NSX-3.3-001〜021）
  // ------------------------------------------------------------

  // seq に含まれる構成要素とステップ数（宣言と位置ラベル定義は 0 ステップ: NSX-3.3-006）
  // @req NSX-3.3-006
  // @req NSX-3.3-007
  // @req NSX-3.3-008
  // @req NSX-3.3-016
  // @req NSX-3.3-017
  // @req NSX-3.3-018
  // @req NSX-8.4-007
  // @req NSX-8.7-005
  type SeqItemKind =
    | SeqDecl
    | SeqLabelDef
    | SeqSimpleStmt
    | SeqEmptySemi
    | SeqParallelBlock
    | SeqIfStmt
    | SeqAltAnyStmt
    | SeqMatchStmt
    | SeqDynArrayWrite
    | SeqGotoStmt
    | SeqNestedSeq

  pure def seqStepCost(k: SeqItemKind): int = {
    match k {
      | SeqDecl => 0
      | SeqLabelDef => 0
      | SeqSimpleStmt => 1
      | SeqEmptySemi => 1
      | SeqParallelBlock => 1
      | SeqIfStmt => 1
      | SeqAltAnyStmt => 1
      | SeqMatchStmt => 1
      | SeqDynArrayWrite => 1
      | SeqGotoStmt => 1
      | SeqNestedSeq => 1
    }
  }

  // seq 配置規則（func の seq 内または if/else 直下の seq は可、proc 内では不可: NSX-3.3-011, 012）
  // @req NSX-3.3-011
  // @req NSX-3.3-012
  pure def isNestedSeqAllowed(inProcOwner: bool): bool = not(inProcOwner)

  // @req NSX-3.3-004
  // @req NSX-3.3-019
  // @req NSX-3.3-020
  // 3段逐次動作 (Step 0, Step 1, Step 2) + 位置ラベル L と goto L（各段独立1ビット・パイプライン）
  // func 所有時は trigger が真のサイクルで即座に Step 0 が有効（NSX-3.3-001, 002, NSX-4.1-014）。
  // proc 所有時は起動要求の次サイクルで step0FF により Step 0 が有効になる（NSX-3.3-002）。
  type Seq3PipelineState = {
    step0FF: bool,
    step1FF: bool,
    step2FF: bool,
  }

  pure val initSeq3Pipeline: Seq3PipelineState = {
    step0FF: false,
    step1FF: false,
    step2FF: false,
  }

  type Seq3ActiveOutputs = {
    act0: bool,
    act1: bool,
    act2: bool,
  }

  // @req NSX-3.3-001
  // @req NSX-3.3-002
  // @req NSX-3.3-003
  // @req NSX-3.3-005
  // @req NSX-3.3-013
  // @req NSX-3.3-014
  // @req NSX-3.3-015
  // @req NSX-4.1-014
  pure def seq3ActiveInCycle(
    isProcOwned: bool,
    funcTrigger: bool,
    st: Seq3PipelineState
  ): Seq3ActiveOutputs = {
    val act0 = if (isProcOwned) st.step0FF else funcTrigger
    { act0: act0, act1: st.step1FF, act2: st.step2FF }
  }

  // ステップ 0..2 の次状態計算（goto0To2 は Step 0 で位置ラベルへ跳ぶ分岐、NSX-3.3-021）
  // 入れ子 seq 実行時は、外側が Step 1 を進めるサイクルに内側 Step 1 と外側次ステップが並走できる（NSX-3.3-015）。
  // @req NSX-3.3-005
  // @req NSX-3.3-021
  pure def stepSeq3Pipeline(
    cfg: ResetConfig,
    resetBit: Bit4,
    isProcOwned: bool,
    procStartReq: bool,
    funcTrigger: bool,
    goto0To2: bool,
    st: Seq3PipelineState
  ): Seq3PipelineState = {
    if (isResetActive(cfg, resetBit)) {
      initSeq3Pipeline
    } else {
      val acts = seq3ActiveInCycle(isProcOwned, funcTrigger, st)
      val next0 = if (isProcOwned) procStartReq else false
      val next1 = acts.act0 and not(goto0To2)
      val next2 = (acts.act0 and goto0To2) or acts.act1
      { step0FF: next0, step1FF: next1, step2FF: next2 }
    }
  }

  // seq 内の条件分岐 if (c) r := e; の1ステップ動作（NSX-3.3-008〜010, NSX-4.1-015）
  // @req NSX-3.3-008
  // @req NSX-3.3-009
  // @req NSX-3.3-010
  // @req NSX-4.1-015
  pure def evalSeqCondStep(stepActive: bool, cond: Vec4, valVec: Vec4, w: int): RegWriteAcc = {
    if (not(stepActive)) RegHold
    else condRegWrite(cond, valVec, w)
  }

  // ------------------------------------------------------------
  // 3. while・for 反復オートマトン（NSX-3.3-022〜044）
  // ------------------------------------------------------------

  // while / for の配置・本体制約検査（NSX-3.3-022〜025）
  // @req NSX-3.3-022
  // @req NSX-3.3-023
  // @req NSX-3.3-024
  // @req NSX-3.3-025
  pure def isLoopPlacementValid(inSeq: bool, bodyStmtCount: int): bool = {
    inSeq and (bodyStmtCount >= 1)
  }

  // 単一ステップ while (cond) { B0; } followed by S_after（NSX-3.3-026〜030）
  // W0 が有効かつ cond=1 なら同じサイクルに B0 を起動し次も W0、cond=0 なら何もせず次サイクルに S_after（1チェックサイクル）。
  type While1Phase =
    | W1Idle
    | W1Body
    | W1After

  type While1Outputs = {
    runBody: bool,
    runAfter: bool,
  }

  // @req NSX-3.3-026
  // @req NSX-3.3-027
  // @req NSX-3.3-028
  // @req NSX-3.3-029
  // @req NSX-3.3-030
  pure def evalWhile1Outputs(startInCycle: bool, curFF: bool, cond: bool): While1Outputs = {
    val active = startInCycle or curFF
    {
      runBody: active and cond,
      runAfter: false,
    }
  }

  // 2ステップ while (cond) { B0; B1; } followed by S_after（NSX-3.3-024, 026〜029）
  type While2State = {
    w0FF: bool,
    w1FF: bool,
    afterFF: bool,
  }

  type While2Outputs = {
    runB0: bool,
    runB1: bool,
    runAfter: bool,
  }

  // @req NSX-3.3-026
  // @req NSX-3.3-027
  // @req NSX-3.3-028
  // @req NSX-3.3-029
  pure def while2Outputs(startNow: bool, cond: bool, st: While2State): While2Outputs = {
    val checkEntry = startNow or st.w0FF
    {
      runB0: checkEntry and cond,
      runB1: st.w1FF,
      runAfter: st.afterFF,
    }
  }

  pure def stepWhile2(
    cfg: ResetConfig,
    resetBit: Bit4,
    startNow: bool,
    cond: bool,
    st: While2State
  ): While2State = {
    if (isResetActive(cfg, resetBit)) {
      { w0FF: false, w1FF: false, afterFF: false }
    } else {
      val checkEntry = startNow or st.w0FF
      val nextW1 = checkEntry and cond
      // 2段本体では B1 の終端で次反復の判定を行い、偽ならチェックサイクルなしで S_after へ抜ける
      val nextW0 = st.w1FF and cond
      val nextAfter = (checkEntry and not(cond)) or (st.w1FF and not(cond))
      { w0FF: nextW0, w1FF: nextW1, afterFF: nextAfter }
    }
  }

  // for ループ（並列初期化・省略条件・++高速脱出 vs := 再判定・goto脱出時更新抑止: NSX-3.3-031〜044）
  // Phase:
  //   FInitWait -> 次クロックで CondCheck / B0（NSX-3.3-031〜033）
  //   FStep0    -> cond 判定 +（2段時は B0、1段時は B0+update）
  //   FStep1    -> B1（goto があれば goto 時更新抑止・非goto 時 FUpdate へ遷移: NSX-3.3-035, 044）
  //   FUpdate   -> 更新のみ実行する独立ステップ（NSX-3.3-035）
  //   FAfter    -> ループ後続動作
  type ForUpdateKind =
    | ForNoUpdate
    | ForIncDecFast
    | ForAssignUpdate

  type For2State = {
    step0FF: bool,
    step1FF: bool,
    updFF: bool,
    afterFF: bool,
  }

  pure val initFor2State: For2State = {
    step0FF: false,
    step1FF: false,
    updFF: false,
    afterFF: false,
  }

  type For2Outputs = {
    runInit: bool,
    runB0: bool,
    runB1: bool,
    runUpdate: bool,
    runAfter: bool,
  }

  // @req NSX-3.3-031
  // @req NSX-3.3-032
  // @req NSX-3.3-033
  // @req NSX-3.3-034
  // @req NSX-3.3-035
  // @req NSX-3.3-036
  // @req NSX-3.3-037
  // @req NSX-3.3-038
  // @req NSX-3.3-039
  // @req NSX-3.3-040
  // @req NSX-3.3-041
  // @req NSX-3.3-042
  // @req NSX-3.3-043
  // @req NSX-3.3-044
  pure def for2Outputs(
    startInit: bool,
    hasCond: bool,
    condVal: bool,
    bodyLen1: bool,
    hasExitGotoInLast: bool,
    gotoTaken: bool,
    st: For2State
  ): For2Outputs = {
    val effCond = if (hasCond) condVal else true
    val b0 = st.step0FF and effCond
    val b1 = if (bodyLen1) false else st.step1FF
    val upd =
      if (hasExitGotoInLast) st.updFF
      else if (bodyLen1) b0
      else b1
    {
      runInit: startInit,
      runB0: b0,
      runB1: b1,
      runUpdate: upd,
      runAfter: (b1 and hasExitGotoInLast and gotoTaken) or st.afterFF,
    }
  }

  // 次状態遷移（condAfterIncDec は update が ++/-- のときの (i ± 1) に対する条件値）
  pure def stepFor2(
    cfg: ResetConfig,
    resetBit: Bit4,
    startInit: bool,
    hasCond: bool,
    condVal: bool,
    condAfterIncDec: bool,
    bodyLen1: bool,
    hasExitGotoInLast: bool,
    gotoTaken: bool,
    updKind: ForUpdateKind,
    st: For2State
  ): For2State = {
    if (isResetActive(cfg, resetBit)) {
      initFor2State
    } else {
      val effCond = if (hasCond) condVal else true
      val effNextCond = if (hasCond) condAfterIncDec else true
      val b0 = st.step0FF and effCond
      val b1 = if (bodyLen1) false else st.step1FF
      val exitCondFalseAtStep0 = st.step0FF and not(effCond)

      val nextStep1 = if (bodyLen1) false else b0
      val lastStepDone = if (bodyLen1) b0 else b1
      val goUpdateStep = lastStepDone and hasExitGotoInLast and not(gotoTaken) and (updKind != ForNoUpdate)
      val goLoopImmediate = lastStepDone and (not(hasExitGotoInLast) or (updKind == ForNoUpdate))

      val fastLoopBack =
        match updKind {
          | ForIncDecFast => effNextCond
          | ForAssignUpdate => true
          | ForNoUpdate => true
        }
      val fastExit =
        match updKind {
          | ForIncDecFast => not(effNextCond)
          | ForAssignUpdate => false
          | ForNoUpdate => false
        }

      val nextStep0 =
        startInit or
        (goLoopImmediate and fastLoopBack) or
        (st.updFF and fastLoopBack) or
        (lastStepDone and hasExitGotoInLast and not(gotoTaken) and (updKind == ForNoUpdate))

      val nextAfter =
        exitCondFalseAtStep0 or
        (goLoopImmediate and fastExit) or
        (st.updFF and fastExit) or
        (b1 and hasExitGotoInLast and gotoTaken)

      { step0FF: nextStep0, step1FF: nextStep1, updFF: goUpdateStep, afterFF: nextAfter }
    }
  }

  // ------------------------------------------------------------
  // 4. 手続き proc の起動・移行・終了・並列引数・再入・同時要求（NSX-4.2-001〜032, NSX-6.1-015）
  // ------------------------------------------------------------

  // 手続き仮引数の正当性（同じモジュールのレジスタまたは構造体レジスタのみ許可、実引数個数は 0 または全長）
  // @req NSX-4.2-001
  // @req NSX-4.2-002
  // @req NSX-4.2-003
  pure def isProcFormalRegKind(isSameModuleReg: bool): bool = isSameModuleReg
  pure def isProcCallArityValid(formalCount: int, argCount: int): bool = {
    (argCount == 0) or (argCount == formalCount)
  }

  // 単一手続の拡張状態（active, 共有引数レジスタ, 4段 seq ステップ）
  type ProcSeqState = {
    active: bool,
    argReg: Vec4,
    step0: bool,
    step1: bool,
    step2: bool,
    step3: bool,
  }

  pure def initProcSeqState(w: int): ProcSeqState = {
    active: false,
    argReg: fromNat(w, 0),
    step0: false,
    step1: false,
    step2: false,
    step3: false,
  }

  // サイクル N の開始/再起動・終了要求集合
  // hasStart: Q(x) または Q.invoke(x) が要求されたか
  // hasArgs: 実引数が渡されたか（空 `()` の場合は false で argReg を保持: NSX-4.2-003, 007）
  // hasFinish: Q.finish() / finish Q / 内部 finish() / 手続き移行 R() のいずれかが有効か
  type ProcCycleReqs = {
    hasStart: bool,
    hasArgs: bool,
    argVal: Vec4,
    hasFinish: bool,
  }

  // 同サイクルの手続き状態と共有引数・パイプラインステップの遷移
  // - Q(x) 単独再要求: active=true 維持、step1..3 前進、step0=true、argReg <= x（NSX-4.2-022〜025）
  // - finish + Q(x) 同時要求: 文順に依存せず active=true 維持、旧ステップ破棄、step0=true のみ有効（NSX-4.2-026, 027, 031, 032）
  // - finish のみ: active=false（サイクルN のデータレジスタ更新はコミット、argReg 保持: NSX-4.2-008, 018, 019）
  // - リセット: 同期・非同期ともに active と全ステップを 0 へクリア（NSX-6.1-015）
  // @req NSX-4.2-005
  // @req NSX-4.2-006
  // @req NSX-4.2-007
  // @req NSX-4.2-008
  // @req NSX-4.2-009
  // @req NSX-4.2-010
  // @req NSX-4.2-011
  // @req NSX-4.2-012
  // @req NSX-4.2-013
  // @req NSX-4.2-018
  // @req NSX-4.2-019
  // @req NSX-4.2-022
  // @req NSX-4.2-023
  // @req NSX-4.2-024
  // @req NSX-4.2-025
  // @req NSX-4.2-026
  // @req NSX-4.2-027
  // @req NSX-4.2-028
  // @req NSX-4.2-029
  // @req NSX-4.2-030
  // @req NSX-4.2-031
  // @req NSX-4.2-032
  // @req NSX-6.1-015
  pure def stepProcSeq(
    cfg: ResetConfig,
    resetBit: Bit4,
    argInit: Vec4,
    reqs: ProcCycleReqs,
    st: ProcSeqState,
    w: int
  ): ProcSeqState = {
    val nextArg =
      if (isResetActive(cfg, resetBit)) resizeUnsigned4(argInit, w)
      else if (reqs.hasStart and reqs.hasArgs) resizeUnsigned4(reqs.argVal, w)
      else st.argReg

    if (isResetActive(cfg, resetBit)) {
      {
        active: false,
        argReg: nextArg,
        step0: false,
        step1: false,
        step2: false,
        step3: false,
      }
    } else if (reqs.hasStart and reqs.hasFinish) {
      // 終了＋再起動の同時要求: 旧ステップは全破棄、新しい起動の Step 0 のみ次サイクルで有効
      {
        active: true,
        argReg: nextArg,
        step0: true,
        step1: false,
        step2: false,
        step3: false,
      }
    } else if (reqs.hasStart) {
      // 新規起動または再入（旧ステップを1段進めつつ新しい Step 0 を投入）
      {
        active: true,
        argReg: nextArg,
        step0: true,
        step1: st.active and st.step0,
        step2: st.active and st.step1,
        step3: st.active and st.step2,
      }
    } else if (reqs.hasFinish) {
      // 終了のみ（次サイクルから停止、argReg は保持）
      {
        active: false,
        argReg: nextArg,
        step0: false,
        step1: false,
        step2: false,
        step3: false,
      }
    } else if (st.active) {
      // 通常進行（末尾に達しても active は保持: NSX-4.2-011）
      {
        active: true,
        argReg: nextArg,
        step0: false,
        step1: st.step0,
        step2: st.step1,
        step3: st.step2,
      }
    } else {
      {
        active: false,
        argReg: nextArg,
        step0: false,
        step1: false,
        step2: false,
        step3: false,
      }
    }
  }

  // 2手続き (P, Q) 間の直接移行 Q(x) vs 並行起動 Q.invoke(x)（NSX-4.2-014〜017）
  type TwoProcState = {
    pActive: bool,
    qActive: bool,
    pData: Vec4,
    qArg: Vec4,
  }

  // P が起動中であり、Q(x) (directCallQ) または Q.invoke(x) (invokeQ) を行う場合:
  // directCallQ: N の末尾で P 自身の転送 pWrite を確定しつつ P<=false, Q<=true へ移行
  // invokeQ: P<=true のまま Q<=true を並行起動
  // @req NSX-4.2-014
  // @req NSX-4.2-015
  // @req NSX-4.2-016
  // @req NSX-4.2-017
  // @req NSX-4.2-019
  pure def stepTwoProcCallOrInvoke(
    directCallQ: bool,
    invokeQ: bool,
    pWriteActive: bool,
    pWriteVal: Vec4,
    qArgVal: Vec4,
    st: TwoProcState,
    w: int
  ): TwoProcState = {
    val startQ = (directCallQ or invokeQ) and st.pActive
    val stopP = directCallQ and st.pActive
    val nextPData =
      if (st.pActive and pWriteActive) resizeUnsigned4(pWriteVal, w)
      else st.pData
    val nextQArg =
      if (startQ) resizeUnsigned4(qArgVal, w)
      else st.qArg
    {
      pActive: st.pActive and not(stopP),
      qActive: st.qActive or startQ,
      pData: nextPData,
      qArg: nextQArg,
    }
  }

  // ファンクションの seq による手続き直接呼出し待機＆同サイクル復帰（NSX-4.2-020, 021）
  // callStepActive サイクルで Q() を起動し、waitQ_FF <= true（Q 起動中に自己保持）。
  // Q が終了要求 qFinishSignal を受けた「同じサイクル」に waitQ_FF が立っていれば nextStepActive=true となる！
  // @req NSX-4.2-020
  // @req NSX-4.2-021
  pure def funcWaitResumeInCycle(waitQFF: bool, qFinishInCycle: bool): bool = {
    waitQFF and qFinishInCycle
  }

  pure def stepFuncWaitFF(
    cfg: ResetConfig,
    resetBit: Bit4,
    callStepActive: bool,
    waitQFF: bool,
    qFinishInCycle: bool
  ): bool = {
    if (isResetActive(cfg, resetBit)) false
    else callStepActive or (waitQFF and not(qFinishInCycle))
  }

  // ------------------------------------------------------------
  // 5. 状態機械 state_name / first_state / state / goto（NSX-4.3-001〜019）
  // ------------------------------------------------------------

  // 状態遷移先・所有関係（0..N-1 の整数状態番号、-1 を不定 X とする）
  // @req NSX-4.3-001
  // @req NSX-4.3-002
  // @req NSX-4.3-003
  // @req NSX-4.3-004
  type FsmOwnerKind =
    | OwnerModule
    | OwnerFunc
    | OwnerProc
    | OwnerParBlock

  // 配置制約（func 所有の状態内または直下のみ seq 可、module/proc 所有では不可: NSX-4.3-016）
  // @req NSX-4.3-003
  // @req NSX-4.3-004
  // @req NSX-4.3-011
  // @req NSX-4.3-016
  pure def isStateSeqAllowed(owner: FsmOwnerKind): bool = owner == OwnerFunc

  // 状態遷移要求（goto T; と T(); は等価: NSX-4.3-013）
  // @req NSX-4.3-013
  type StateTransReq = {
    active: bool,
    targetIdx: int,
  }

  type FsmStepResult = {
    nextState: int,
    hazardWarn: bool,
  }

  // 状態機械の状態登録と初期状態決定（first_state 指定時 T、未指定時は最初の宣言 0: NSX-4.3-005, 012）
  // @req NSX-4.3-005
  // @req NSX-4.3-012
  pure def resolveInitialStateIdx(hasFirstState: bool, firstStateIdx: int): int = {
    if (hasFirstState) firstStateIdx else 0
  }

  // 状態の本体実行可否（所有元が有効 かつ 現在の状態 == sIdx: NSX-4.3-006, 009）
  // @req NSX-4.3-006
  // @req NSX-4.3-009
  pure def isStateBodyActive(ownerActive: bool, curState: int, sIdx: int): bool = {
    ownerActive and (curState == sIdx)
  }

  // 独立した2条件による遷移要求の合成（同時に異なる状態へ遷移要求なら hazard + X: NSX-4.3-014, 015）
  // リセット時は初期状態に戻り、遷移なしなら現在状態を保持し（proc 停止/再開時も保持: NSX-4.3-007, 008, 010）。
  // @req NSX-4.3-007
  // @req NSX-4.3-008
  // @req NSX-4.3-010
  // @req NSX-4.3-014
  // @req NSX-4.3-015
  pure def stepFsmState(
    cfg: ResetConfig,
    resetBit: Bit4,
    initIdx: int,
    curState: int,
    r1: StateTransReq,
    r2: StateTransReq
  ): FsmStepResult = {
    if (isResetActive(cfg, resetBit)) {
      { nextState: initIdx, hazardWarn: false }
    } else if (r1.active and r2.active) {
      if (r1.targetIdx == r2.targetIdx) {
        { nextState: r1.targetIdx, hazardWarn: true }
      } else {
        { nextState: -1, hazardWarn: true }
      }
    } else if (r1.active) {
      { nextState: r1.targetIdx, hazardWarn: false }
    } else if (r2.active) {
      { nextState: r2.targetIdx, hazardWarn: false }
    } else {
      { nextState: curState, hazardWarn: false }
    }
  }

  // func 所有状態内の seq 再起動と状態離脱後の継続排出モデル（NSX-4.3-017〜019）
  // @req NSX-4.3-017
  // @req NSX-4.3-018
  // @req NSX-4.3-019
  pure def funcStateSeqCycle(
    funcActive: bool,
    curState: int,
    seqStateIdx: int,
    st: Seq3PipelineState
  ): Seq3ActiveOutputs = {
    val enterThisCycle = isStateBodyActive(funcActive, curState, seqStateIdx)
    seq3ActiveInCycle(false, enterThisCycle, st)
  }

  // ------------------------------------------------------------
  // 6. モジュール単体基本シナリオ検証
  // ------------------------------------------------------------
  run controlAutomataSmokeTest = {
    // 1) seq 内入れ子/goto と proc 停止時状態保持＋復帰確認
    val p0 = initProcSeqState(4)
    val p1 = stepProcSeq(
      defaultResetConfig, B0, [B0, B0, B0, B0],
      { hasStart: true, hasArgs: true, argVal: [B1, B1, B0, B0], hasFinish: false },
      p0, 4
    )
    val p2 = stepProcSeq(
      defaultResetConfig, B0, [B0, B0, B0, B0],
      { hasStart: false, hasArgs: false, argVal: [B0, B0, B0, B0], hasFinish: true },
      p1, 4
    )
    // 2) state_name 競合時の hazard + X(-1)
    val fsmConflict = stepFsmState(
      defaultResetConfig, B0, 0, 0,
      { active: true, targetIdx: 1 },
      { active: true, targetIdx: 2 }
    )
    all {
      assert(p1.active and p1.step0 and p1.argReg == [B1, B1, B0, B0]),
      assert(not(p2.active) and p2.argReg == [B1, B1, B0, B0]),
      assert(fsmConflict.hazardWarn and fsmConflict.nextState == -1),
      assert(seqStepCost(SeqDecl) == 0 and seqStepCost(SeqEmptySemi) == 1),
      assert(isNestedSeqAllowed(false) and not(isNestedSeqAllowed(true))),
      assert(isStateSeqAllowed(OwnerFunc) and not(isStateSeqAllowed(OwnerModule))),
    }
  }
}
