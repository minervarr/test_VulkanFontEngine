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
  · simp only [hD, ite_false] at h1 h2 ⊢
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
    · simp only [hD, ite_false] at h ⊢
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
    simp only [hA, hB, ite_false]; omega

/-- Anchors that the C++ test reproduces: d = 0 -> 1; D = 1 -> 1; D = 2 -> 2; D = 4 -> 2; D = 5 -> 3;
    the cap is reached at D = 1024^2 and stays. -/
theorem steps_anchors :
    steps 0 = 1 ∧ steps 1 = 1 ∧ steps 2 = 2 ∧ steps 4 = 2 ∧ steps 5 = 3 ∧
    steps (1024 * 1024) = 1024 ∧ steps (1024 * 1024 + 1) = 1024 := by decide +kernel

/-- Finding: past the cap the tolerance is no longer met: D = 1024^2 + 1 gets n = 1024 and n*n < D. -/
theorem cap_breaks_tolerance : steps (1024 * 1024 + 1) * steps (1024 * 1024 + 1) < 1024 * 1024 + 1 := by decide +kernel


/-! ## GPU parity: the integer formulas of shaders_src/exact_parity.slang

  A GPU's float division and square root are not correctly rounded, and an integrated GPU's fma is not fused, so the
  CPU's rounding cannot be copied with float operations. Two integer formulas replace them.

  PROVED here:
    * `divSmall_nearest_0` .. `divSmall_nearest_16`: the integer procedure `divParts` returns the nearest 24-bit mantissa to e/n, ties to
      even, for EVERY pair 1 <= e <= n <= 1024 (exhaustive, decided by the kernel);
    * `sqrtLE_iff`: for every k in 1 .. 1024 and every float x at least k*k, "the round-to-nearest square root of x is at
      most k" holds exactly when x <= k*k + k*2^(floor(log2 k) - 23), which the shader tests with one exact subtraction;
      `sq_mid_not_float`: the midpoint is never a float, so the round-to-even tie cannot occur.
  NOT PROVED: the IEEE-754 bridge (that `/` and `sqrt` return "the nearest representable value, ties to even" is the
  definition of the rounding mode and is taken as given), the case x < k*k (the predicate is then trivially true), and
  that the Slang code equals this model -- tools/exact_proto/exact_parity_test.cc runs the shipped shader against the
  CPU on both GPUs (0 differences in 524,800 pairs for divSmall, 3.46 million for the general divide, 3.12 million for
  the step count).
-/
def sqT (k : Nat) : Nat := k * k * 2 ^ 48 + k * 2 ^ (Nat.log2 k + 25)
def sqP (k : Nat) : Nat := 2 ^ (2 * Nat.log2 k + 25)
def sqMid (k : Nat) : Nat := (k * 2 ^ 24 + 2 ^ Nat.log2 k) ^ 2
def sqC (k : Nat) : Nat := 2 ^ (2 * Nat.log2 k)

/-- the arithmetic facts, for every k that can be a step count -/
theorem sq_facts : (List.range 1025).all (fun k => k == 0 ||
    (sqMid k == sqT k + sqC k && sqT k % sqP k + sqC k < sqP k && sqP k > 0 && sqC k > 0)) = true := by
  decide +kernel

theorem align_iff (P T c X : Nat) (_hP : 0 < P) (hT : T % P + c < P) (hX : X % P = 0) : X ≤ T + c ↔ X ≤ T := by
  have hTa : P * (T / P) + T % P = T := Nat.div_add_mod T P
  have hXa : P * (X / P) + X % P = X := Nat.div_add_mod X P
  rw [hX] at hXa
  generalize T / P = a at hTa
  generalize X / P = j at hXa
  generalize T % P = r at hTa hT
  constructor
  · intro h
    by_cases hj : j ≤ a
    · have := Nat.mul_le_mul_left P hj
      omega
    · have hj1 : a + 1 ≤ j := by omega
      have h1 := Nat.mul_le_mul_left P hj1
      have h2 : P * (a + 1) = P * a + P := Nat.mul_succ P a
      omega
  · intro h; omega

/-- For every k in 1 .. 1024 and every scaled float X (a multiple of P): X <= (midpoint)^2  <->  X <= T. -/
theorem sqrtLE_iff (k : Nat) (hk1 : 1 ≤ k) (hk2 : k ≤ 1024) (X : Nat) (hX : X % sqP k = 0) : X ≤ sqMid k ↔ X ≤ sqT k := by
  have hf := sq_facts
  rw [List.all_eq_true] at hf
  have h := hf k (List.mem_range.mpr (by omega))
  simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  rcases h with h | ⟨⟨⟨h1, h2⟩, h3⟩, h4⟩
  · omega
  · rw [h1]; exact align_iff (sqP k) (sqT k) (sqC k) X h3 h2 hX

/-- The midpoint itself is never a float (so the round-to-even tie cannot occur): its square is not a multiple of P. -/
theorem sq_mid_not_float : (List.range 1025).all (fun k => k == 0 || sqMid k % sqP k != 0) = true := by
  decide +kernel

/-- The integer procedure of `divSmall`: mantissa q and shift k, so that e/n is about q / 2^k. -/
def divParts (e n : Nat) : Nat × Nat :=
  let j := Nat.log2 (n / e)
  let k := 24 + j
  let num := e * 2 ^ k
  let q0 := num / n
  let rem := num % n
  (if 2 * rem > n || (2 * rem == n && q0 % 2 == 1) then q0 + 1 else q0, k)

/-- q is the mantissa of the nearest float to e/n: 2^23 <= q <= 2^24, the error |q/2^k - e/n| is at most half a unit
    of the last place (checked as 2*|q*n - e*2^k| <= n), and at exactly half the mantissa is even. -/
def divNearest (e n : Nat) : Bool :=
  let (q, k) := divParts e n
  let err : Int := (q : Int) * n - (e : Int) * 2 ^ k
  decide (2 ^ 23 ≤ q) && decide (q ≤ 2 ^ 24) && decide (2 * err.natAbs ≤ n) && (!(decide (2 * err.natAbs = n)) || decide (q % 2 = 0))

/-- Exhaustive check in 17 pieces (one theorem per 64 values of n, so that no single kernel evaluation grows too large):
    together they cover every pair 1 <= e <= n <= 1024. -/
theorem divSmall_nearest_0 :
    (List.range' 0 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_1 :
    (List.range' 64 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_2 :
    (List.range' 128 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_3 :
    (List.range' 192 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_4 :
    (List.range' 256 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_5 :
    (List.range' 320 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_6 :
    (List.range' 384 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_7 :
    (List.range' 448 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_8 :
    (List.range' 512 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_9 :
    (List.range' 576 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_10 :
    (List.range' 640 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_11 :
    (List.range' 704 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_12 :
    (List.range' 768 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_13 :
    (List.range' 832 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_14 :
    (List.range' 896 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_15 :
    (List.range' 960 64).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

theorem divSmall_nearest_16 :
    (List.range' 1024 1).all (fun n => (List.range (n + 1)).all (fun e => e == 0 || n == 0 || divNearest e n)) = true := by
  decide +kernel

end FontProofs

#print axioms FontProofs.steps_flat
#print axioms FontProofs.steps_minimal
#print axioms FontProofs.steps_mono
#print axioms FontProofs.steps_anchors
#print axioms FontProofs.divSmall_nearest_0
#print axioms FontProofs.divSmall_nearest_16
#print axioms FontProofs.sqrtLE_iff
#print axioms FontProofs.sq_mid_not_float
