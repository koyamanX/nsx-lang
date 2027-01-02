-- SPDX-License-Identifier: Apache-2.0
/-!
# 4状態ビットとビットベクタ演算（NSX-2.1, NSX-2.2, NSX-2.3, NSX-2.4）

LSB 先頭（インデックス 0 が最下位ビット、インデックス W-1 が最上位ビット）の 4状態ベクトル `Vec4` と、
2状態 `BitVec w` との対応・全幅一般補題を定義する。
-/

namespace NSX

/-- IEEE 1800 / NSX の 4状態論理値（ビット単位）。 -/
inductive Bit4 where
  | B0
  | B1
  | BX
  | BZ
  deriving DecidableEq, Repr, Inhabited

namespace Bit4

/-- `1` を `0`、`0` を `1`、`X`/`Z` を `X` に反転する (`~Z = X`: `NSX-2.3-034`)。 -/
-- @req NSX-2.3-034
def not : Bit4 → Bit4
  | B0 => B1
  | B1 => B0
  | BX => BX
  | BZ => BX

-- @req NSX-2.3-001
-- @req NSX-2.3-019
-- @req NSX-2.3-024
def and : Bit4 → Bit4 → Bit4
  | B0, _ => B0
  | _, B0 => B0
  | B1, B1 => B1
  | _, _ => BX

def or : Bit4 → Bit4 → Bit4
  | B1, _ => B1
  | _, B1 => B1
  | B0, B0 => B0
  | _, _ => BX

def xor : Bit4 → Bit4 → Bit4
  | B0, B0 => B0
  | B0, B1 => B1
  | B1, B0 => B1
  | B1, B1 => B0
  | _, _ => BX

def ofBool (b : Bool) : Bit4 := if b then B1 else B0

/-- 同一強さの双方向（inout）1ビット駆動解決。`BZ` は非駆動、競合は `BX`。 -/
-- @req NSX-3.1-016
-- @req NSX-3.1-017
-- @req NSX-3.1-018
-- @req NSX-3.1-019
-- @req NSX-5.3-036
def resolve : Bit4 → Bit4 → Bit4
  | BZ, b => b
  | a, BZ => a
  | B0, B0 => B0
  | B1, B1 => B1
  | _, _ => BX

@[simp] theorem resolve_bz_left (b : Bit4) : resolve BZ b = b := by cases b <;> rfl
@[simp] theorem resolve_bz_right (a : Bit4) : resolve a BZ = a := by cases a <;> rfl
@[simp] theorem resolve_self_b0 : resolve B0 B0 = B0 := rfl
@[simp] theorem resolve_self_b1 : resolve B1 B1 = B1 := rfl
theorem resolve_comm (a b : Bit4) : resolve a b = resolve b a := by cases a <;> cases b <;> rfl

def toBool? : Bit4 → Option Bool
  | B0 => some false
  | B1 => some true
  | _ => none

end Bit4

/-- LSB 先頭表現の 4状態ベクトル。長さは信号のビット幅に等しい。 -/
abbrev Vec4 := List Bit4

namespace Vec4

-- @req NSX-2.1-004
-- @req NSX-2.1-006
def allZero (w : Nat) : Vec4 := List.replicate w Bit4.B0
def allX (w : Nat) : Vec4 := List.replicate w Bit4.BX
def allZ (w : Nat) : Vec4 := List.replicate w Bit4.BZ

@[simp] theorem length_allZero (w : Nat) : (allZero w).length = w := by simp [allZero]
@[simp] theorem length_allX (w : Nat) : (allX w).length = w := by simp [allX]
@[simp] theorem length_allZ (w : Nat) : (allZ w).length = w := by simp [allZ]

/-- 自然数から LSB 先頭の幅 `w` の 4状態ベクトルを作る。 -/
-- @req NSX-2.1-003
def ofNat (w : Nat) (n : Nat) : Vec4 :=
  (List.range w).map fun i => Bit4.ofBool (Nat.testBit n i)

@[simp] theorem length_ofNat (w n : Nat) : (ofNat w n).length = w := by
  simp [ofNat]

/-- `BitVec w` から LSB 先頭 `Vec4` への全単射埋め込み。 -/
def ofBitVec {w : Nat} (bv : BitVec w) : Vec4 :=
  (List.range w).map fun i => Bit4.ofBool (bv.getLsbD i)

@[simp] theorem length_ofBitVec {w : Nat} (bv : BitVec w) : (ofBitVec bv).length = w := by
  simp [ofBitVec]

def toNat? (v : Vec4) : Option Nat :=
  let rec go (i acc : Nat) : List Bit4 → Option Nat
    | [] => some acc
    | b :: bs =>
      match b with
      | Bit4.B0 => go (i + 1) acc bs
      | Bit4.B1 => go (i + 1) (acc + (1 <<< i)) bs
      | _ => none
  go 0 0 v

def toJsonString (v : Vec4) : String :=
  match v.toNat? with
  | some n => toString n
  | none =>
    if v.all (· == Bit4.BZ) then "\"z\"" else "\"x\""

def toCompliantScalar (v : Vec4) : Except String (Sum Nat String) :=
  match v.toNat? with
  | some n => .ok (.inl n)
  | none =>
    if v.all (· == Bit4.BZ) then .ok (.inr "z") else .ok (.inr "x")

/-- 符号なし幅変換: `outW > v.length` は上位を `0` で埋め、`outW <= v.length` は下位 `outW` ビットを残す。 -/
-- @req NSX-2.2-014
-- @req NSX-2.2-017
-- @req NSX-2.4-014
-- @req NSX-2.4-015
-- @req NSX-3.1-025
-- @req NSX-3.1-029
def resizeUnsigned (v : Vec4) (outW : Nat) : Vec4 :=
  if outW <= v.length then
    v.take outW
  else
    v ++ allZero (outW - v.length)

theorem length_resizeUnsigned (v : Vec4) (outW : Nat) :
    (resizeUnsigned v outW).length = outW := by
  unfold resizeUnsigned
  split
  · simp_all [List.length_take]; omega
  · simp_all [allZero]; omega

/-- 符号付き幅変換 `W#(v)`: 拡張時は最上位ビットを複製し、縮小時は下位 `outW` ビットを取り出す。 -/
-- @req NSX-2.3-003
-- @req NSX-2.4-016
-- @req NSX-2.4-017
def resizeSigned (v : Vec4) (outW : Nat) : Vec4 :=
  if outW <= v.length then
    v.take outW
  else
    let msb := v.getLastD Bit4.BX
    v ++ List.replicate (outW - v.length) msb

theorem length_resizeSigned (v : Vec4) (outW : Nat) :
    (resizeSigned v outW).length = outW := by
  unfold resizeSigned
  split
  · simp_all [List.length_take]; omega
  · simp_all; omega

/-- ビットスライス `a[msb:lsb]`: MSB を `msb`、LSB を `lsb` に並べる（逆順 `msb < lsb` も含む）。 -/
-- @req NSX-2.4-006
-- @req NSX-2.4-007
def slice (v : Vec4) (msb lsb : Nat) : Vec4 :=
  if msb >= lsb then
    let len := msb - lsb + 1
    (List.range len).map fun k => v.getD (lsb + k) Bit4.BX
  else
    let len := lsb - msb + 1
    -- LSB-first list: index 0 of output is bit `lsb`, index `len-1` is bit `msb`.
    (List.range len).map fun k => v.getD (lsb - k) Bit4.BX

theorem length_slice (v : Vec4) (msb lsb : Nat) :
    (slice v msb lsb).length = (if msb >= lsb then msb - lsb + 1 else lsb - msb + 1) := by
  unfold slice
  split <;> simp

/-- MSB 側 `hi`、LSB 側 `lo` の連結 `{hi, lo}`。LSB 先頭リストでは `lo ++ hi` となる。 -/
-- @req NSX-2.4-008
-- @req NSX-2.4-009
def concat (hi lo : Vec4) : Vec4 := lo ++ hi

@[simp] theorem length_concat (hi lo : Vec4) :
    (concat hi lo).length = hi.length + lo.length := by
  simp [concat, Nat.add_comm]

def concatMany (msbFirst : List Vec4) : Vec4 :=
  msbFirst.foldr (fun hi acc => concat hi acc) []

/-- 単一要素の連結 `{a}` の幅と値は要素 `a` に等しい。 -/
-- @req NSX-2.4-024
def concatSingle (a : Vec4) : Vec4 := a

@[simp] theorem concatSingle_eq (a : Vec4) : concatSingle a = a := rfl
@[simp] theorem length_concatSingle (a : Vec4) : (concatSingle a).length = a.length := by
  rfl

/-- 左辺結合展開 `.{hi, lo} = v;` の分配（符号なし幅合わせ後、上位側と下位側に分割する）。 -/
-- @req NSX-3.1-035
def unpackPair (v : Vec4) (hiW loW : Nat) : Vec4 × Vec4 :=
  let r := resizeUnsigned v (hiW + loW)
  (r.drop loW, r.take loW)

theorem length_unpackPair (v : Vec4) (hiW loW : Nat) :
    (unpackPair v hiW loW).1.length = hiW ∧ (unpackPair v hiW loW).2.length = loW := by
  have hlen : (resizeUnsigned v (hiW + loW)).length = hiW + loW :=
    length_resizeUnsigned v (hiW + loW)
  constructor <;> simp [unpackPair, hlen]

theorem concat_unpackPair (v : Vec4) (hiW loW : Nat) :
    let p := unpackPair v hiW loW
    concat p.1 p.2 = resizeUnsigned v (hiW + loW) := by
  simp [unpackPair, concat, List.take_append_drop]

/-- 左辺結合展開 `.{hi, lo} = e;` では、副作用付き右辺評価を1回だけ実行して分配する。 -/
-- @req NSX-3.1-036
def evalUnpackPairOnce {σ : Type} (evalRhs : σ → Vec4 × σ) (st : σ) (hiW loW : Nat) :
    (Vec4 × Vec4) × σ :=
  let res := evalRhs st
  (unpackPair res.1 hiW loW, res.2)

theorem evalUnpackPairOnce_state {σ : Type} (evalRhs : σ → Vec4 × σ) (st : σ) (hiW loW : Nat) :
    (evalUnpackPairOnce evalRhs st hiW loW).2 = (evalRhs st).2 := by
  rfl

/-- 反復連結 `N{v}`。 -/
-- @req NSX-2.4-011
-- @req NSX-2.4-013
def repeatConcat : Nat → Vec4 → Vec4
  | 0, _ => []
  | n + 1, v => v ++ repeatConcat n v

@[simp] theorem length_repeatConcat (n : Nat) (v : Vec4) :
    (repeatConcat n v).length = n * v.length := by
  induction n with
  | zero => simp [repeatConcat]
  | succ k ih => simp [repeatConcat, ih, Nat.succ_mul, Nat.add_comm]

/-- 論理真理値判定: `1` が 1 つ以上あれば真 (`B1`)、全ビット `0` なら偽 (`B0`)、それ以外は `BX`。 -/
-- @req NSX-2.3-018
-- @req NSX-3.2-003
def truth (v : Vec4) : Bit4 :=
  if v.any (· == Bit4.B1) then Bit4.B1
  else if v.all (· == Bit4.B0) then Bit4.B0
  else Bit4.BX

def bitNot (v : Vec4) : Vec4 := v.map Bit4.not

@[simp] theorem length_bitNot (v : Vec4) : (bitNot v).length = v.length := by
  simp [bitNot]

-- @req NSX-2.3-009
def bitwiseBin (f : Bit4 → Bit4 → Bit4) (a b : Vec4) (w : Nat) : Vec4 :=
  let a' := resizeUnsigned a w
  let b' := resizeUnsigned b w
  List.zipWith f a' b'

theorem length_bitwiseBin (f : Bit4 → Bit4 → Bit4) (a b : Vec4) (w : Nat) :
    (bitwiseBin f a b w).length = w := by
  simp [bitwiseBin, length_resizeUnsigned]

def add (a b : Vec4) (w : Nat) : Vec4 :=
  match (resizeUnsigned a w).toNat?, (resizeUnsigned b w).toNat? with
  | some x, some y => ofNat w ((x + y) % (1 <<< w))
  | _, _ => allX w

def sub (a b : Vec4) (w : Nat) : Vec4 :=
  match (resizeUnsigned a w).toNat?, (resizeUnsigned b w).toNat? with
  | some x, some y => ofNat w ((x + (1 <<< w) - y) % (1 <<< w))
  | _, _ => allX w

-- @req NSX-2.3-002
-- @req NSX-2.3-006
def mul (a b : Vec4) (w : Nat) : Vec4 :=
  match (resizeUnsigned a w).toNat?, (resizeUnsigned b w).toNat? with
  | some x, some y => ofNat w ((x * y) % (1 <<< w))
  | _, _ => allX w

-- @req NSX-2.3-014
-- @req NSX-2.3-015
def shl (a b : Vec4) (w : Nat) : Vec4 :=
  match (resizeUnsigned a w).toNat?, b.toNat? with
  | some x, some sh => ofNat w ((x <<< sh) % (1 <<< w))
  | _, _ => allX w

def shr (a b : Vec4) (w : Nat) : Vec4 :=
  match (resizeUnsigned a w).toNat?, b.toNat? with
  | some x, some sh => ofNat w (x >>> sh)
  | _, _ => allX w

-- @req NSX-2.3-011
-- @req NSX-2.3-012
-- @req NSX-2.3-032
def redAnd (v : Vec4) : Bit4 :=
  if v.any (· == Bit4.B0) then Bit4.B0
  else if v.all (· == Bit4.B1) then Bit4.B1
  else Bit4.BX

def redOr (v : Vec4) : Bit4 :=
  if v.any (· == Bit4.B1) then Bit4.B1
  else if v.all (· == Bit4.B0) then Bit4.B0
  else Bit4.BX

def redXor (v : Vec4) : Bit4 :=
  v.foldl Bit4.xor Bit4.B0

-- @req NSX-2.3-016
-- @req NSX-2.3-017
def cmp (pred : String) (a b : Vec4) : Vec4 :=
  let w := Nat.max a.length b.length
  let a' := resizeUnsigned a w
  let b' := resizeUnsigned b w
  match a'.toNat?, b'.toNat? with
  | some x, some y =>
    let res := match pred with
      | "eq" => x == y
      | "ne" => x != y
      | "ult" => x < y
      | "ule" => x <= y
      | "ugt" => x > y
      | "uge" => x >= y
      | _ => false
    [Bit4.ofBool res]
  | _, _ => [Bit4.BX]

-- @req NSX-2.3-021
-- @req NSX-2.3-022
-- @req NSX-2.3-035
-- @req NSX-2.3-036
def mux (cond : Vec4) (tVal fVal : Vec4) (w : Nat) : Vec4 :=
  let t' := resizeUnsigned tVal w
  let f' := resizeUnsigned fVal w
  match truth cond with
  | Bit4.B1 => t'
  | Bit4.B0 => f'
  | _ => List.zipWith (fun tb fb => if tb == fb then tb else Bit4.BX) t' f'

def parseHexChar (c : Char) : Nat :=
  if '0' ≤ c ∧ c ≤ '9' then c.toNat - '0'.toNat
  else if 'a' ≤ c ∧ c ≤ 'f' then 10 + (c.toNat - 'a'.toNat)
  else if 'A' ≤ c ∧ c ≤ 'F' then 10 + (c.toNat - 'A'.toNat)
  else 0

def parseHexNat (s : String) : Nat :=
  s.foldl (fun acc c => acc * 16 + parseHexChar c) 0

def fromHexMask (w : Nat) (valHex zHex : String) (hasZ : Bool) : Vec4 :=
  let vNat := parseHexNat valHex
  if !hasZ then
    ofNat w vNat
  else
    let zNat := parseHexNat zHex
    (List.range w).map fun i =>
      if Nat.testBit zNat i then Bit4.BZ
      else Bit4.ofBool (Nat.testBit vNat i)

-- @req NSX-2.1-020
-- @req NSX-2.1-021
def fromHexMasks (w : Nat) (valHex zHex : String) (hasZ : Bool)
    (xHex : String := "0") (hasX : Bool := false) : Vec4 :=
  let vNat := parseHexNat valHex
  if !hasZ && !hasX then
    ofNat w vNat
  else
    let zNat := if hasZ then parseHexNat zHex else 0
    let xNat := if hasX then parseHexNat xHex else 0
    (List.range w).map fun i =>
      if Nat.testBit xNat i then Bit4.BX
      else if Nat.testBit zNat i then Bit4.BZ
      else Bit4.ofBool (Nat.testBit vNat i)

-- @req NSX-2.4-002
-- @req NSX-2.4-003
-- @req NSX-2.4-023
def bitSelect (v idx : Vec4) : Vec4 :=
  match idx.toNat? with
  | some k => [v.getD k Bit4.BX]
  | none => [Bit4.BX]

/-- 幅 `w` の 4状態ベクトル双方向解決。 -/
-- @req NSX-3.1-017
-- @req NSX-3.1-019
-- @req NSX-5.3-036
def resolve (d1 d2 : Vec4) (w : Nat) : Vec4 :=
  (List.range w).map fun k =>
    Bit4.resolve (d1.getD k Bit4.BZ) (d2.getD k Bit4.BZ)

@[simp] theorem length_resolve (d1 d2 : Vec4) (w : Nat) :
    (resolve d1 d2 w).length = w := by
  simp [resolve]

def udiv (a b : Vec4) (w : Nat) : Vec4 :=
  match (resizeUnsigned a w).toNat?, (resizeUnsigned b w).toNat? with
  | some x, some y => if y == 0 then allX w else ofNat w ((x / y) % (1 <<< w))
  | _, _ => allX w

def umod (a b : Vec4) (w : Nat) : Vec4 :=
  match (resizeUnsigned a w).toNat?, (resizeUnsigned b w).toNat? with
  | some x, some y => if y == 0 then allX w else ofNat w ((x % y) % (1 <<< w))
  | _, _ => allX w

def toSignedInt? (v : Vec4) : Option Int :=
  match v.toNat? with
  | some x =>
    let w := v.length
    if w == 0 then some 0
    else if x >= (1 <<< (w - 1)) then some (Int.ofNat x - Int.ofNat (1 <<< w))
    else some (Int.ofNat x)
  | none => none

def cmpSigned (pred : String) (a b : Vec4) : Vec4 :=
  let w := Nat.max a.length b.length
  let a' := resizeSigned a w
  let b' := resizeSigned b w
  match toSignedInt? a', toSignedInt? b' with
  | some x, some y =>
    let res := match pred with
      | "slt" => x < y
      | "sle" => x <= y
      | "sgt" => x > y
      | "sge" => x >= y
      | _ => false
    [Bit4.ofBool res]
  | _, _ => [Bit4.BX]

def ofSignedInt (w : Nat) (z : Int) : Vec4 :=
  if w == 0 then []
  else
    let m : Int := Int.ofNat (1 <<< w)
    ofNat w (Int.toNat (z.emod m))

def sdiv (a b : Vec4) (w : Nat) : Vec4 :=
  match toSignedInt? (resizeSigned a w), toSignedInt? (resizeSigned b w) with
  | some x, some y =>
    if y == 0 then allX w
    else ofSignedInt w (Int.tdiv x y)
  | _, _ => allX w

def smod (a b : Vec4) (w : Nat) : Vec4 :=
  match toSignedInt? (resizeSigned a w), toSignedInt? (resizeSigned b w) with
  | some x, some y =>
    if y == 0 then allX w
    else ofSignedInt w (Int.tmod x y)
  | _, _ => allX w

def ashr (a b : Vec4) (w : Nat) : Vec4 :=
  let a' := resizeSigned a w
  match toSignedInt? a', b.toNat? with
  | some _, some sh =>
    let signBit := a'.getLastD Bit4.B0
    (List.range w).map fun i =>
      if i + sh < w then a'.getD (i + sh) signBit else signBit
  | _, _ => allX w

def bitSelectSigned (v idx : Vec4) : Vec4 :=
  match toSignedInt? idx with
  | some z =>
    if z < 0 then [Bit4.BX]
    else [v.getD z.toNat Bit4.BX]
  | none => [Bit4.BX]

end Vec4

end NSX
