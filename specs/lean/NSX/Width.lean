-- SPDX-License-Identifier: Apache-2.0
/-!
# 幅3つ組 W(E) = (T, V, S) と整形式定理（NSX-2.2）
-/

namespace NSX

structure WidthTriple where
  t : Nat
  v : Nat
  s : Nat
  deriving DecidableEq, Repr

namespace WidthTriple

def valid (w : WidthTriple) : Prop :=
  1 ≤ w.v ∧ w.v ≤ w.s ∧ w.s ≤ w.t

def atom (w : Nat) : WidthTriple := { t := w, v := w, s := w }

def addSub (l r : WidthTriple) : WidthTriple :=
  { t := Nat.max l.t r.t, v := Nat.max l.v r.v, s := Nat.max l.t r.t }

def mul (l r : WidthTriple) : WidthTriple :=
  { t := l.t + r.t, v := Nat.max l.v r.v, s := Nat.max l.v r.v }

def bitBin (l r : WidthTriple) : WidthTriple :=
  { t := Nat.max l.t r.t, v := Nat.max l.v r.v, s := Nat.max l.v r.v }

def bitNot (l : WidthTriple) : WidthTriple :=
  { t := l.t, v := l.v, s := l.v }

def constShift (l : WidthTriple) : WidthTriple :=
  { t := l.t, v := l.t, s := l.t }

def dynShift (l _r : WidthTriple) : WidthTriple :=
  { t := l.t, v := l.v, s := l.v }

def pred : WidthTriple := { t := 1, v := 1, s := 1 }

def cond (a _b : WidthTriple) : WidthTriple :=
  { t := a.t, v := a.t, s := a.t }

def concat2 (hi lo : WidthTriple) : WidthTriple :=
  { t := hi.t + lo.t, v := hi.s + lo.s, s := hi.s + lo.s }

theorem valid_atom {w : Nat} (h : 1 ≤ w) : (atom w).valid := by
  exact ⟨h, Nat.le_refl w, Nat.le_refl w⟩

theorem valid_addSub {l r : WidthTriple} (hl : l.valid) (hr : r.valid) :
    (addSub l r).valid := by
  rcases hl with ⟨hl1, hl2, hl3⟩
  rcases hr with ⟨hr1, hr2, hr3⟩
  simp [addSub, valid, Nat.max_def]
  split <;> split <;> omega

theorem valid_mul {l r : WidthTriple} (hl : l.valid) (hr : r.valid) :
    (mul l r).valid := by
  rcases hl with ⟨hl1, hl2, hl3⟩
  rcases hr with ⟨hr1, hr2, hr3⟩
  simp [mul, valid, Nat.max_def]
  split <;> omega

theorem valid_bitBin {l r : WidthTriple} (hl : l.valid) (hr : r.valid) :
    (bitBin l r).valid := by
  rcases hl with ⟨hl1, hl2, hl3⟩
  rcases hr with ⟨hr1, hr2, hr3⟩
  simp [bitBin, valid, Nat.max_def]
  split <;> split <;> omega

theorem valid_concat2 {hi lo : WidthTriple} (h1 : hi.valid) (h2 : lo.valid) :
    (concat2 hi lo).valid := by
  rcases h1 with ⟨h11, h12, h13⟩
  rcases h2 with ⟨h21, h22, h23⟩
  simp [concat2, valid]
  omega

end WidthTriple

end NSX
