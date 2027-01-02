// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-8.8-004 `[SHALL]` `const func` の呼び出しは、すべての実引数が展開時に確定する定数である場合は展開時に評価して定数値を返し、実行時信号を含む場合はクロックサイクルを消費しない同一サイクルの組合せ論理として実引数を各々高々1回評価し、最初に到達する `return 式;` の値を返さなければならない。
// END NSX SPEC

// const func の展開時定数畳み込みおよび0サイクル組合せインライン評価（単一引数評価・先頭到達 return）モデル
module NSX_8_8_004 {
  type ConstFuncEvalResult = {
    cycleCost: int,
    argEvalCount: int,
    isFoldedConst: bool,
    returnVal: int,
  }

  // 例示 const func: if (x == 0) return 1; else if (x < 4) return x + 10; else return x + 20;
  pure def evalFirstReachedReturn(x: int): int = {
    if (x == 0) 1
    else if (x < 4) x + 10
    else x + 20
  }

  pure def evalConstFuncCallModel(active: bool, allArgsConst: bool, argVal: int): ConstFuncEvalResult = {
    if (allArgsConst) {
      {
        cycleCost: 0,
        argEvalCount: 0,
        isFoldedConst: true,
        returnVal: evalFirstReachedReturn(argVal),
      }
    } else if (not(active)) {
      {
        cycleCost: 0,
        argEvalCount: 0,
        isFoldedConst: false,
        returnVal: 0,
      }
    } else {
      {
        cycleCost: 0,
        argEvalCount: 1,
        isFoldedConst: false,
        returnVal: evalFirstReachedReturn(argVal),
      }
    }
  }

  var activeNow: bool
  var isConstCall: bool
  var argIn: int

  action init = {
    nondet a = Set(true, false).oneOf()
    nondet c = Set(true, false).oneOf()
    nondet x = 0.to(6).oneOf()
    all {
      activeNow' = a,
      isConstCall' = c,
      argIn' = x,
    }
  }

  action step = init

  val nsx_8_8_004_inv = {
    val r = evalConstFuncCallModel(activeNow, isConstCall, argIn)
    (r.cycleCost == 0) and
    (r.argEvalCount <= 1) and
    (isConstCall implies (r.isFoldedConst and r.returnVal == evalFirstReachedReturn(argIn))) and
    ((not(isConstCall) and activeNow) implies (
      not(r.isFoldedConst) and
      r.argEvalCount == 1 and
      r.returnVal == evalFirstReachedReturn(argIn)
    ))
  }

  run nsx_8_8_004PureTest = {
    val cFold = evalConstFuncCallModel(false, true, 2)
    val rtComb = evalConstFuncCallModel(true, false, 2)
    val rtFirst = evalConstFuncCallModel(true, false, 0)
    all {
      assert(cFold.isFoldedConst and cFold.cycleCost == 0 and cFold.returnVal == 12),
      assert(not(rtComb.isFoldedConst) and rtComb.cycleCost == 0 and rtComb.argEvalCount == 1),
      assert(cFold.returnVal == rtComb.returnVal),
      assert(rtFirst.returnVal == 1),
    }
  }

  run nsx_8_8_004TraceTest = {
    init.expect(nsx_8_8_004_inv)
      .then(step).expect(nsx_8_8_004_inv)
      .then(step).expect(nsx_8_8_004_inv)
  }
}
