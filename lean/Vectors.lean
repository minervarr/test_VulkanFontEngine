import FontProofs
open FontProofs

/-- `D steps` for D = 0..64, every 997th D up to 1100000, and k*k-1, k*k, k*k+1 for k = 1..1030. -/
def main : IO Unit := do
  for D in List.range 65 do IO.println s!"{D} {steps D}"
  for i in List.range 1100 do IO.println s!"{i * 997} {steps (i * 997)}"
  for k in List.range 1030 do
    let k := k + 1
    for D in [k * k - 1, k * k, k * k + 1] do IO.println s!"{D} {steps D}"
