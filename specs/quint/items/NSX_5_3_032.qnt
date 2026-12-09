// SPDX-License-Identifier: Apache-2.0
// BEGIN NSX SPEC
// NSX-5.3-032 `[SHALL]` 同じサイクルの末尾で行う複数の書き込みが同じ有効アドレスを指すと書き込みハザードを報告しなければならない。
// END NSX SPEC

// 動的メモリアドレスの並列書込ハザード検出・エラー停止証明（Unit Q5）
module NSX_5_3_032 {
  import values4.* from "../common/values4"
  import rtl_cycle.* from "../common/rtl_cycle"
  import mem_select.* from "../common/mem_select"

  var mem: MemState
  var enA: Bit4
  var enB: Bit4
  var addrA: int
  var addrB: int
  var dataA: Vec4
  var dataB: Vec4
  var stopped: bool

  action init = {
    nondet m0 = 0.to(15).oneOf()
    nondet m1 = 0.to(15).oneOf()
    nondet ea = Set(B0, B1).oneOf()
    nondet eb = Set(B0, B1).oneOf()
    nondet aa = 0.to(1).oneOf()
    nondet ab = 0.to(1).oneOf()
    nondet da = 0.to(15).oneOf()
    nondet db = 0.to(15).oneOf()
    nondet st = Set(true, false).oneOf()
    all {
      mem' = initMem(2, 4, MemInitVals([fromNat(4, m0), fromNat(4, m1)])),
      enA' = ea,
      enB' = eb,
      addrA' = aa,
      addrB' = ab,
      dataA' = fromNat(4, da),
      dataB' = fromNat(4, db),
      stopped' = st,
    }
  }

  action step = {
    nondet ea = Set(B0, B1).oneOf()
    nondet eb = Set(B0, B1).oneOf()
    nondet aa = 0.to(1).oneOf()
    nondet ab = 0.to(1).oneOf()
    nondet da = 0.to(15).oneOf()
    nondet db = 0.to(15).oneOf()
    val res = stepMemAtEdge(
      mem, 2, 4,
      [
        { en: ea, addr: fromNat(1, addrA), data: dataA },
        { en: eb, addr: fromNat(1, addrB), data: dataB },
      ],
      stopped
    )
    all {
      mem' = res.nextMem,
      enA' = ea,
      enB' = eb,
      addrA' = aa,
      addrB' = ab,
      dataA' = fromNat(4, da),
      dataB' = fromNat(4, db),
      stopped' = res.errorStop,
    }
  }

  // @req NSX-5.3-022
  // @req NSX-5.3-031
  // @req NSX-5.3-032
  // @req NSX-5.3-033
  // @req NSX-5.3-034
  val nsx_5_3_032_inv = {
    val res = stepMemAtEdge(
      mem, 2, 4,
      [
        { en: enA, addr: fromNat(1, addrA), data: dataA },
        { en: enB, addr: fromNat(1, addrB), data: dataB },
      ],
      stopped
    )
    // 同一番地への同時書込み iff ハザード・エラー停止、異番地なら同時更新
    (not(stopped) implies (
      (res.writeHazard == (enA == B1 and enB == B1 and addrA == addrB)) and
      (res.errorStop == res.writeHazard) and
      ((enA == B1 and enB == B1 and addrA != addrB) implies (
        res.nextMem[addrA] == dataA and res.nextMem[addrB] == dataB
      ))
    )) and
    (stopped implies (not(res.writeHazard) and res.errorStop and res.nextMem == mem))
  }

  // main-alias-hazard.nsx（NSX-6.4-097〜101）の E1, E2, E3 シナリオを検証
  // @req NSX-6.4-097
  // @req NSX-6.4-098
  // @req NSX-6.4-099
  // @req NSX-6.4-100
  // @req NSX-6.4-101
  run nsx_5_3_032PureTest = {
    val m0 = initMem(2, 4, MemNoInit)
    // E1: a=1, b=1, i=0, j=1 -> m[0]=3, m[1]=9
    val e1 = stepMemAtEdge(
      m0, 2, 4,
      [{ en: B1, addr: [B0], data: fromNat(4, 3) }, { en: B1, addr: [B1], data: fromNat(4, 9) }],
      false
    )
    // E2: a=1, b=0, i=1, j=1 -> m[0]=3, m[1]=3
    val e2 = stepMemAtEdge(
      e1.nextMem, 2, 4,
      [{ en: B1, addr: [B1], data: fromNat(4, 3) }, { en: B0, addr: [B1], data: fromNat(4, 9) }],
      e1.errorStop
    )
    // E3: a=1, b=1, i=0, j=0 -> 書き込みハザード・エラー停止
    val e3 = stepMemAtEdge(
      e2.nextMem, 2, 4,
      [{ en: B1, addr: [B0], data: fromNat(4, 3) }, { en: B1, addr: [B0], data: fromNat(4, 9) }],
      e2.errorStop
    )
    // E4: 停止状態の維持
    val e4 = stepMemAtEdge(
      e3.nextMem, 2, 4,
      [{ en: B0, addr: [B0], data: fromNat(4, 0) }, { en: B0, addr: [B0], data: fromNat(4, 0) }],
      e3.errorStop
    )
    all {
      assert(not(e1.writeHazard) and not(e1.errorStop)),
      assert(e1.nextMem == [fromNat(4, 3), fromNat(4, 9)]),
      assert(not(e2.writeHazard) and not(e2.errorStop)),
      assert(e2.nextMem == [fromNat(4, 3), fromNat(4, 3)]),
      assert(e3.writeHazard and e3.errorStop),
      assert(e4.errorStop),
    }
  }

  run nsx_5_3_032TraceTest = {
    init.expect(nsx_5_3_032_inv)
      .then(step).expect(nsx_5_3_032_inv)
  }
}
