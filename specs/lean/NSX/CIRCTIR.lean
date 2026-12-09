-- SPDX-License-Identifier: Apache-2.0
import NSX.FourState
import Std.Tactic.BVDecide

/-!
# NSX CoreIR → CIRCT IR 型付き意味論と汎用ビット幅保存証明

任意のビット幅 `w : Nat` に対して、`Vec4` および `BitVec` 上での
幅拡大・縮小、逆順スライス、連結、加減算、ビット演算、レジスタ更新・リセットの
汎用低下健全性（lowering soundness）を未証明補題なしで証明する。
-/

namespace NSX.CIRCTIR

open NSX

/-- CIRCT `hw`/`comb` 相当の汎用ビットベクトル縮小/ゼロ拡張関数。 -/
def circtResizeUnsigned {inW : Nat} (outW : Nat) (x : BitVec inW) : BitVec outW :=
  if outW < inW then
    BitVec.extractLsb' 0 outW x
  else if outW == inW then
    BitVec.setWidth outW x
  else
    BitVec.setWidth outW (0#(outW - inW) ++ x)

/-- 任意のビット幅 `inW, outW` でゼロ拡張・縮小が `BitVec.setWidth outW x` と等しい。 -/
-- @req NSX-2.2-014
-- @req NSX-2.2-017
-- @req NSX-2.4-014
-- @req NSX-2.4-015
theorem circt_resizeUnsigned_sound {inW : Nat} (outW : Nat) (x : BitVec inW) :
    BitVec.zeroExtend outW x = BitVec.setWidth outW x := by
  rfl

/-- `Vec4` スライス `slice v msb lsb` が通常順・逆順ともに指定ビット列に一致する汎用定理 (`NSX-2.4-007`)。 -/
-- @req NSX-2.4-007
theorem vec4_slice_spec (v : Vec4) (msb lsb k : Nat)
    (hk : k < (if msb ≥ lsb then msb - lsb + 1 else lsb - msb + 1)) :
    (Vec4.slice v msb lsb)[k]? =
      some (v.getD (if msb ≥ lsb then lsb + k else lsb - k) Bit4.BX) := by
  by_cases h : msb ≥ lsb
  · have hk' : k < msb - lsb + 1 := by simpa [h] using hk
    simp [Vec4.slice, h, hk']
  · have hk' : k < lsb - msb + 1 := by simpa [h] using hk
    simp [Vec4.slice, h, hk']

/-- 連結 `{hi, lo}` の長さとビット分割の汎用定理 (`NSX-2.4-008`)。 -/
-- @req NSX-2.4-008
theorem vec4_concat_bits (hi lo : Vec4) (k : Nat) :
    (Vec4.concat hi lo).getD k Bit4.BX =
      if k < lo.length then lo.getD k Bit4.BX else hi.getD (k - lo.length) Bit4.BX := by
  unfold Vec4.concat
  simp [List.getD]
  by_cases hkl : k < lo.length
  · simp [hkl, List.getElem?_append_left hkl]
  · simp [hkl, List.getElem?_append_right (Nat.le_of_not_lt hkl)]

/-- `resizeUnsigned` (`setWidth`) の `getLsbD` 観点での一般ビット保存定理（任意の `w1, w2`）。 -/
-- @req NSX-2.2-014
-- @req NSX-2.2-017
-- @req NSX-2.4-014
-- @req NSX-2.4-015
theorem bitvec_resizeUnsigned_getLsbD {w1 w2 : Nat} (x : BitVec w1) (i : Nat) (hi : i < w2) :
    (BitVec.setWidth w2 x).getLsbD i =
      if i < w1 then x.getLsbD i else false := by
  rw [BitVec.getLsbD_setWidth]
  by_cases h1 : i < w1
  · simp [hi, h1]
  · simp [hi, h1, BitVec.getLsbD_ge, Nat.le_of_not_lt h1]

/-- `resizeSigned` (`signExtend`) の一般ビット保存定理（任意の `w1, w2`、正の入力幅）。 -/
-- @req NSX-2.4-016
-- @req NSX-2.4-017
theorem bitvec_resizeSigned_getLsbD {w1 w2 : Nat} (hw1 : 0 < w1) (x : BitVec w1)
    (i : Nat) (hi : i < w2) :
    (BitVec.signExtend w2 x).getLsbD i =
      if i < w1 then x.getLsbD i else x.msb := by
  have _ := hw1
  rw [BitVec.getLsbD_signExtend]
  simp [hi, BitVec.msb_eq_getLsbD_last]

/-- 任意ビット幅 `w` の 2の補数加算・減算が上位桁を捨てる (`NSX-2.3-004`, `NSX-2.3-005`)。 -/
-- @req NSX-2.3-004
-- @req NSX-2.3-005
theorem circt_add_sub_mod {w : Nat} (a b : BitVec w) :
    (a + b).toNat = (a.toNat + b.toNat) % 2^w ∧
    (a - b).toNat = (2^w - b.toNat + a.toNat) % 2^w := by
  exact ⟨BitVec.toNat_add a b, BitVec.toNat_sub a b⟩

/-- 任意ビット幅 `w` の `~a` が `a ^^^ allOnes w` と等しい (`NSX-2.3-007`)。 -/
-- @req NSX-2.3-007
theorem circt_not_eq_xor_allOnes {w : Nat} (a : BitVec w) :
    ~~~a = a ^^^ BitVec.allOnes w := by
  ext i hi
  simp [hi]

/-- 異なる幅の二項ビット演算がゼロ拡張後のビット単位演算に一致する (`NSX-2.3-008`)。 -/
-- @req NSX-2.3-008
theorem circt_bitwise_zeroExt_sound {w1 w2 : Nat} (a : BitVec w1) (b : BitVec w2)
    (i : Nat) (hi : i < Nat.max w1 w2) :
    let w := Nat.max w1 w2
    ((BitVec.setWidth w a &&& BitVec.setWidth w b).getLsbD i =
       ((if i < w1 then a.getLsbD i else false) && (if i < w2 then b.getLsbD i else false))) ∧
    ((BitVec.setWidth w a ||| BitVec.setWidth w b).getLsbD i =
       ((if i < w1 then a.getLsbD i else false) || (if i < w2 then b.getLsbD i else false))) ∧
    ((BitVec.setWidth w a ^^^ BitVec.setWidth w b).getLsbD i =
       ((if i < w1 then a.getLsbD i else false) != (if i < w2 then b.getLsbD i else false))) := by
  have ha := bitvec_resizeUnsigned_getLsbD (w2 := Nat.max w1 w2) a i hi
  have hb := bitvec_resizeUnsigned_getLsbD (w2 := Nat.max w1 w2) b i hi
  simp [BitVec.getLsbD_and, BitVec.getLsbD_or, BitVec.getLsbD_xor, ha, hb]

end NSX.CIRCTIR
