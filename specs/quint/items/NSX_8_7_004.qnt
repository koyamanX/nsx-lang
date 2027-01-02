// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-8.7-004 `[SHALL]` 要素数 `N` の内部配列（`wire arr[N][W]`・`T wire arr[N]`、`reg arr[N][W]`・`T reg arr[N]`、および構造体変数のメンバ配列）に対する実行時信号式 `idx` を用いた読み出し `arr[idx]` は、`idx` を高々1回評価した上で、`0 <= idx < N` のとき第 `idx` 要素の値を返し、`idx >= N` のとき値を不定としなければならない。
// END NSX SPEC

// 内部配列に対する動的信号添字読み出しの単一評価・範囲内要素選択・範囲外不定値モデル
module NSX_8_7_004 {
  import values4.* from "../common/values4"

  type DynReadResult = {
    idxEvalCount: int,
    readVal: Vec4,
  }

  // 要素数 3 (N=3)、幅 4 ビットの内部配列に対する動的読み出し arr[idx]
  pure def evalDynArrayRead3(active: bool, idx: int, elems: List[Vec4]): DynReadResult = {
    if (not(active)) {
      { idxEvalCount: 0, readVal: allX(4) }
    } else {
      val v =
        if (0 <= idx and idx < 3) elems[idx]
        else allX(4)
      { idxEvalCount: 1, readVal: v }
    }
  }

  var activeNow: bool
  var idxIn: int

  action init = {
    nondet a = Set(true, false).oneOf()
    nondet i = 0.to(4).oneOf()
    all {
      activeNow' = a,
      idxIn' = i,
    }
  }

  action step = init

  val sampleElems: List[Vec4] = [
    fromIntUnsigned(4, 3),
    fromIntUnsigned(4, 7),
    fromIntUnsigned(4, 12),
  ]

  val nsx_8_7_004_inv = {
    val r = evalDynArrayRead3(activeNow, idxIn, sampleElems)
    (r.idxEvalCount <= 1) and
    (not(activeNow) implies (r.idxEvalCount == 0)) and
    (activeNow implies (
      r.idxEvalCount == 1 and
      ((0 <= idxIn and idxIn < 3) implies (r.readVal == sampleElems[idxIn])) and
      ((idxIn >= 3) implies (r.readVal == allX(4)))
    ))
  }

  run nsx_8_7_004PureTest = {
    val rIn = evalDynArrayRead3(true, 1, sampleElems)
    val rOob = evalDynArrayRead3(true, 3, sampleElems)
    val rIdle = evalDynArrayRead3(false, 1, sampleElems)
    all {
      assert(rIn.idxEvalCount == 1 and rIn.readVal == sampleElems[1]),
      assert(rOob.idxEvalCount == 1 and rOob.readVal == allX(4)),
      assert(rIdle.idxEvalCount == 0),
    }
  }

  run nsx_8_7_004TraceTest = {
    init.expect(nsx_8_7_004_inv)
      .then(step).expect(nsx_8_7_004_inv)
      .then(step).expect(nsx_8_7_004_inv)
  }
}
