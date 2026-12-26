/-
  FontProofs -- a Lean 4 model of the curve flattening of vulkan_font_engine's exact path
  (core/exact_cov.hh: `stepsFor`, `segSteps`, `flattenSeg`), which the existing proofs
  (doc-vulkan-font-engine/proofs: cell key, fixed-point accumulator, resolve, union winding) do not cover.

  The C++ computes n = clamp(ceil(sqrt(d / tol)), 1, 1024) with tol = 1/2048. Dividing by 1/2048 is a
  multiplication by 2048, exact in binary floating point, so the model works on D = 2048 * d (a natural number)
  and an exact integer square root. PROVED: statements about this model. NOT PROVED: IEEE-754 rounding of the
  float sqrt, ceil and the int cast; that the C++ equals the model -- tests/exact_math_test.cc compares the
  real code with the values printed by Vectors.lean and measures the float behaviour.
-/
/-- core Lean has no `by_contra`: a local version. -/
macro "by_contra " h:ident : tactic => `(tactic| refine Classical.byContradiction (fun $h => ?_))

namespace FontProofs

/-- ceil(sqrt D) by search: the least k with D <= k*k, looking at k = 0 .. fuel. -/
def ceilSqrt (D : Nat) : Nat → Nat → Nat
  | k, 0 => k
  | k, f + 1 => if D ≤ k * k then k else ceilSqrt D (k + 1) f

/-- stepsFor in the model: d <= 0 gives 1; otherwise clamp(ceil(sqrt D), 1, 1024). -/
def steps (D : Nat) : Nat :=
  if D = 0 then 1 else max 1 (min 1024 (ceilSqrt D 0 1024))

theorem steps_pos (D : Nat) : 1 ≤ steps D := by
  unfold steps; split <;> omega

theorem steps_le_cap (D : Nat) : steps D ≤ 1024 := by
  unfold steps; split <;> omega

/-- ceilSqrt returns a value that squares to at least D, if the search got that far. -/
theorem ceilSqrt_spec (D : Nat) : ∀ f k, D ≤ (k + f) * (k + f) → D ≤ ceilSqrt D k f * ceilSqrt D k f := by
  intro f
  induction f with
  | zero => intro k h; simpa [ceilSqrt] using h
  | succ f ih =>
    intro k h
    unfold ceilSqrt
    split
    · assumption
    · apply ih; have : k + 1 + f = k + (f + 1) := by omega
      rw [this]; exact h

/-- Minimality: no smaller k works, i.e. the result is the least. -/
theorem ceilSqrt_min (D : Nat) : ∀ f k, ∀ j, k ≤ j → j < ceilSqrt D k f → j * j < D := by
  intro f
  induction f with
  | zero => intro k j hk hj; simp [ceilSqrt] at hj; omega
  | succ f ih =>
    intro k j hk hj
    unfold ceilSqrt at hj
    by_cases hD : D ≤ k * k
    · simp [hD] at hj; omega
    · simp [hD] at hj
      by_cases hjk : j = k
      · subst hjk; omega
      · exact ih (k + 1) j (by omega) hj

/-- The flatness guarantee: whenever the cap is not hit (D <= 1024^2), n*n >= D, i.e.
    d / n^2 <= tol -- the chord deviation of the n-step polyline is within the tolerance. -/
theorem steps_flat (D : Nat) (h : D ≤ 1024 * 1024) : D ≤ steps D * steps D := by
  unfold steps
  split
  · omega
  · rename_i hD
    have hs := ceilSqrt_spec D 1024 0 (by simpa using h)
    have hle : ceilSqrt D 0 1024 ≤ 1024 := by
      by_contra hc
      have := ceilSqrt_min D 1024 0 1024 (by omega) (by omega)
      omega
    have hpos : 1 ≤ ceilSqrt D 0 1024 := by
      by_contra hc
      have h0 : ceilSqrt D 0 1024 = 0 := by omega
      rw [h0] at hs; omega
    have : max 1 (min 1024 (ceilSqrt D 0 1024)) = ceilSqrt D 0 1024 := by omega
    rw [this]; exact hs

/-- Not wasteful: when the result is above 1 and under the cap, one step fewer would not be flat. -/
theorem steps_minimal (D : Nat) (h1 : 1 < steps D) (h2 : steps D < 1024) : (steps D - 1) * (steps D - 1) < D := by
  unfold steps at h1 h2 ⊢
  by_cases hD : D = 0
  · simp [hD] at h1
  · simp only [hD, if_false] at h1 h2 ⊢
    have hc : ceilSqrt D 0 1024 < 1025 ∨ 1024 < ceilSqrt D 0 1024 := by omega
    have hmin : ∀ j, j < ceilSqrt D 0 1024 → j * j < D := fun j hj => ceilSqrt_min D 1024 0 j (by omega) hj
    have e : max 1 (min 1024 (ceilSqrt D 0 1024)) = ceilSqrt D 0 1024 := by omega
    rw [e] at h1 h2 ⊢
    exact hmin _ (by omega)

theorem ceilSqrt_le (D : Nat) : ∀ f k, ceilSqrt D k f ≤ k + f := by
  intro f
  induction f with
  | zero => intro k; simp [ceilSqrt]
  | succ f ih =>
    intro k; unfold ceilSqrt; split
    · omega
    · have := ih (k + 1); omega

/-- If the search stopped before the fuel ran out, the result squares to at least D. -/
theorem ceilSqrt_ok (D : Nat) : ∀ f k, ceilSqrt D k f < k + f → D ≤ ceilSqrt D k f * ceilSqrt D k f := by
  intro f
  induction f with
  | zero => intro k h; simp [ceilSqrt] at h
  | succ f ih =>
    intro k h
    unfold ceilSqrt at h ⊢
    by_cases hD : D ≤ k * k
    · simp [hD]
    · simp only [hD, if_false] at h ⊢
      exact ih (k + 1) (by omega)

theorem ceilSqrt_mono (a b : Nat) (h : a ≤ b) : ceilSqrt a 0 1024 ≤ ceilSqrt b 0 1024 := by
  have hb := ceilSqrt_le b 1024 0
  have ha := ceilSqrt_le a 1024 0
  by_cases hc : ceilSqrt b 0 1024 < 1024
  · have hok := ceilSqrt_ok b 1024 0 (by omega)
    by_contra hlt
    have hlt' : ceilSqrt b 0 1024 < ceilSqrt a 0 1024 := by omega
    have := ceilSqrt_min a 1024 0 (ceilSqrt b 0 1024) (by omega) hlt'
    omega
  · omega

/-- Monotone in D: a more curved segment never gets fewer steps. -/
theorem steps_mono (a b : Nat) (h : a ≤ b) : steps a ≤ steps b := by
  have hm := ceilSqrt_mono a b h
  have ha := ceilSqrt_le a 1024 0
  have hb := ceilSqrt_le b 1024 0
  unfold steps
  by_cases hA : a = 0
  · subst hA; simp; split <;> omega
  · have hB : b ≠ 0 := by omega
    simp only [hA, hB, if_false]; omega

/-- Anchors that the C++ test reproduces: d = 0 -> 1; D = 1 -> 1; D = 2 -> 2; D = 4 -> 2; D = 5 -> 3;
    the cap is reached at D = 1024^2 and stays. -/
theorem steps_anchors :
    steps 0 = 1 ∧ steps 1 = 1 ∧ steps 2 = 2 ∧ steps 4 = 2 ∧ steps 5 = 3 ∧
    steps (1024 * 1024) = 1024 ∧ steps (1024 * 1024 + 1) = 1024 := by decide +kernel

/-- Finding: past the cap the tolerance is no longer met: D = 1024^2 + 1 gets n = 1024 and n*n < D. -/
theorem cap_breaks_tolerance : steps (1024 * 1024 + 1) * steps (1024 * 1024 + 1) < 1024 * 1024 + 1 := by decide +kernel

end FontProofs

#print axioms FontProofs.steps_flat
#print axioms FontProofs.steps_minimal
#print axioms FontProofs.steps_mono
#print axioms FontProofs.steps_anchors
