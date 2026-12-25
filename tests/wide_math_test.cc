// wide_math_test — the portable 128-bit mul/div (used where __int128 does not exist, e.g. armeabi-v7a) must give EXACTLY
// the quotient the native __int128 gives, over edge cases and a deterministic pseudo-random sweep.
#undef NDEBUG
#include "wide_math.hh"

#include <cassert>
#include <cstdint>
#include <cstdio>

int main() {
#if !defined(__SIZEOF_INT128__)
  std::printf("wide_math_test: this build has no __int128; nothing to compare against\n");
  return 77;
#else
  using namespace vfe::wide;
  uint64_t checked = 0;
  auto check = [&](uint64_t a, uint64_t b, uint64_t add, uint64_t d) {
    assert(mulAddDivPortable(a, b, add, d) == mulAddDivNative(a, b, add, d));
    ++checked;
  };
  auto check16 = [&](uint64_t a, uint64_t add, uint64_t d) {
    assert(shl16AddDivPortable(a, add, d) == shl16AddDivNative(a, add, d));
    ++checked;
  };
  const uint64_t edge[] = {0, 1, 2, 3, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFFull, 0x80000000ull, 0xFFFFFFFFull,
                           0x100000000ull, (1ull << 46) - 1, 1ull << 46, (1ull << 62), 0x7FFFFFFFFFFFFFFFull,
                           0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull};
  for (uint64_t a : edge) for (uint64_t b : edge) for (uint64_t d : edge) {
    if (d == 0) continue;
    check(a, b, d >> 1, d);
    check16(a, d >> 1, d);
  }
  uint64_t x = 0x9E3779B97F4A7C15ull;
  auto next = [&]() { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return x; };
  for (int i = 0; i < 400000; ++i) {
    const uint64_t a = next() >> (next() % 64), b = next() >> (next() % 64);
    uint64_t d = next() >> (next() % 64);
    if (d == 0) d = 1;
    check(a, b, d >> 1, d);
    check16(a, d >> 1, d);
  }
  std::printf("wide_math_test: %llu comparisons, portable == native\n", (unsigned long long)checked);
  return 0;
#endif
}
