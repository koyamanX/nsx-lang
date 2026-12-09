// SPDX-License-Identifier: Apache-2.0
// レジスタの同期更新モデル（NSX-3.1-009〜011、Unit Q1）
//
// 対応する Lean モデル: specs/lean/common/RegisterUpdate.lean
// ここでは「リセット無効・各レジスタへの同時書き込みが高々1つ」である
// 基本サイクルモデルの仕組みを、Quint と Apalache で検証可能な形で定義する。
module register_update {
  // ------------------------------------------------------------
  // 1. 状態・スナップショット・書き込み記述のデータ型
  // ------------------------------------------------------------

  // 2本のレジスタ (a, b) を持つ最小回路の状態
  type RegPair = {
    a: int,
    b: int,
  }

  // サイクル N の入力・安定した組合せ信号・更新前の記憶値のスナップショット
  // Lean 側の `Snapshot` に対応する。
  // @req NSX-3.1-009
  type Snapshot = {
    inputs: int,
    wires: int,
    memory: int,
    regs: RegPair,
  }

  // 書き込み元となる右辺式 e の表現（Apalache で記号検証するため一階の代数データ型にする）
  type RhsExpr =
    | Const(int)
    | ReadInput
    | ReadWire
    | ReadRegA
    | ReadRegB
    | AddRegAInput

  // レジスタへの1サイクル分の書き込み指定（書き込みなし / 式 e を書き込む）
  type WriteSpec =
    | SkipWrite
    | WriteExpr(RhsExpr)

  // サイクル N における (a, b) への書き込み指定の組
  type WritePairSpec = {
    a: WriteSpec,
    b: WriteSpec,
  }

  // サイクル N のスナップショットから右辺式を評価した結果（立ち上がり直前に確定した値）
  type SampledWrite =
    | NoWrite
    | WriteVal(int)

  // サイクル N において (a, b) で評価された書き込み結果
  type SampledPair = {
    a: SampledWrite,
    b: SampledWrite,
  }

  // ------------------------------------------------------------
  // 2. サイクル N のスナップショット評価とエッジ更新（純粋関数）
  // ------------------------------------------------------------

  // サイクル N の入力・組合せ信号・更新前レジスタ値から右辺式 e を求める。
  // @req NSX-3.1-009
  pure def evalRhs(s: Snapshot, expr: RhsExpr): int = {
    match expr {
      | Const(v) => v
      | ReadInput => s.inputs
      | ReadWire => s.wires
      | ReadRegA => s.regs.a
      | ReadRegB => s.regs.b
      | AddRegAInput => s.regs.a + s.inputs
    }
  }

  // 1本のレジスタについて、サイクル N の書き込み右辺をサンプルする。
  // Lean 側の `sample` に対応する。
  // @req NSX-3.1-009
  pure def sampleOne(s: Snapshot, spec: WriteSpec): SampledWrite = {
    match spec {
      | SkipWrite => NoWrite
      | WriteExpr(expr) => WriteVal(evalRhs(s, expr))
    }
  }

  // (a, b) 両方の書き込みを同時にサンプルする（記述順によらず同じ Snapshot s を参照する）。
  // @req NSX-3.1-009
  pure def samplePair(s: Snapshot, writes: WritePairSpec): SampledPair = {
    {
      a: sampleOne(s, writes.a),
      b: sampleOne(s, writes.b),
    }
  }

  // サンプル済み書き込みがあれば新値を取り込み（NSX-3.1-010）、
  // 書き込みがなければ更新前の値を保持する（NSX-3.1-011）。
  // Lean 側の `nextRegisters` に対応する。
  // @req NSX-3.1-010
  // @req NSX-3.1-011
  pure def nextReg(prev: int, sampled: SampledWrite): int = {
    match sampled {
      | WriteVal(v) => v
      | NoWrite => prev
    }
  }

  // サンプル済み結果を用いて、サイクル N の末尾で全レジスタを同時に更新する。
  // @req NSX-3.1-010
  // @req NSX-3.1-011
  pure def applySampled(prev: RegPair, sampled: SampledPair): RegPair = {
    {
      a: nextReg(prev.a, sampled.a),
      b: nextReg(prev.b, sampled.b),
    }
  }

  // 1サイクルの遷移をまとめて実行する補助関数（Snapshot 評価 -> 末尾更新）。
  // @req NSX-3.1-009
  // @req NSX-3.1-010
  // @req NSX-3.1-011
  pure def nextRegisters(s: Snapshot, writes: WritePairSpec): RegPair = {
    applySampled(s.regs, samplePair(s, writes))
  }
}
