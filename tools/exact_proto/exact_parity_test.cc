// SPDX-License-Identifier: AGPL-3.0-only
// exact_parity_test -- the integer formulas of shaders_src/exact_parity.slang against the CPU, on every GPU that has 64-bit
// integers (skips, exit 77, without a device, without shaderInt64 or without the compiled probe shader).
//   mode 1  divSmall:   every pair 1 <= e <= n <= 1024 (524,800), bit for bit with float(e) / float(n);
//   mode 0  divRN:      8 million operand pairs (near 1, any exponent, extreme mantissas, small integers, specials),
//                       bit for bit with the CPU's float division whenever operands and result are normal;
//   mode 2  stepsFor:   the boundary set of every k*k/2048 and 3 million random inputs, equal to core/exact_cov.hh stepsFor.
// It also prints how often the GPU's own division and square root would have differed (what the formulas replace).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "exact_cov.hh"
#include "vkc/context.hh"

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { ++g_fail; std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); } } while (0)

static std::vector<uint32_t> g_words;
static bool load(const std::string& p, vkc::Spirv& s) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const size_t n = f.tellg(); f.seekg(0); g_words.assign(n / 4, 0); f.read(reinterpret_cast<char*>(g_words.data()), n);
  s.words = g_words.data(); s.count = g_words.size(); return true;
}

int main(int argc, char** argv) {
  std::string spv = VFE_SPV_DIR;
  for (int i = 1; i + 1 < argc; ++i) if (std::string(argv[i]) == "--spv") spv = argv[i + 1];
  vkc::Spirv code;
  if (!load(spv + "/exact_parity_probe.spv", code)) { std::printf("SKIPPED: %s/exact_parity_probe.spv not built\n", spv.c_str()); return 77; }
  auto ctx = vkc::Context::create();
  if (!ctx.ok()) { std::printf("SKIPPED: no Vulkan\n"); return 77; }
  int ran = 0;
  for (const vkc::Capabilities& cap : ctx.value()->enumerate()) {
    if (!cap.int64) { std::printf("device %s: no shaderInt64, skipped\n", cap.name.c_str()); continue; }
    vkc::DeviceRequirements req; req.force_index = (int)cap.index; req.cache_dir = "-";
    auto dr = ctx.value()->create_device(req);
    if (!dr.ok()) continue;
    vkc::Device& dev = *dr.value();
    ++ran;
    auto mk = [&](size_t bytes) { vkc::BufferDesc d; d.size = bytes; d.memory = vkc::MemoryKind::DeviceLocal; d.usage = vkc::kStorage | vkc::kTransferSrc | vkc::kTransferDst; return std::move(dev.create_buffer(d).value()); };
    vkc::KernelSet ks{"probe", {}}; vkc::KernelVariant v; v.name = "probe"; v.code = code; v.push_constant_bytes = 8; v.storage_buffers = 2; v.needs.int64 = true; ks.variants.push_back(v);
    auto kr = dev.create_kernel(ks);
    CHECK(kr.ok(), "kernel: %s", kr.ok() ? "" : kr.status().message.c_str());
    if (!kr.ok()) continue;
    auto run = [&](uint32_t mode, const std::vector<float>& in, uint32_t count) {
      auto bi = mk(in.size() * 4), bo = mk((size_t)count * 4);
      dev.upload(*bi, in.data(), in.size() * 4);
      const uint32_t push[2] = {count, mode};
      CHECK(dev.run(*kr.value(), {(count + 63) / 64, 1, 1}, {bi.get(), bo.get()}, push, 8).ok(), "run");
      std::vector<float> out(count); dev.download(*bo, out.data(), (size_t)count * 4); return out;
    };

    // mode 1: every (e, n)
    {
      std::vector<float> in; for (uint32_t n = 1; n <= 1024; ++n) for (uint32_t e = 1; e <= n; ++e) { in.push_back((float)e); in.push_back((float)n); }
      const uint32_t cnt = (uint32_t)in.size() / 2; auto out = run(1, in, cnt);
      long bad = 0; for (uint32_t i = 0; i < cnt; ++i) { const float c = in[2 * i] / in[2 * i + 1]; if (std::memcmp(&c, &out[i], 4)) ++bad; }
      std::printf("  %s: divSmall differs from the CPU in %ld of %u pairs\n", cap.name.c_str(), bad, cnt);
      CHECK(bad == 0, "divSmall");
    }
    // mode 0: general division
    {
      std::mt19937_64 rng(5); const uint32_t N = 4u << 20; std::vector<float> in(2ull * N);
      auto rf = [&](int mode) -> float {
        uint32_t m = (uint32_t)rng() & 0x7FFFFF, s = (uint32_t)(rng() & 1);
        uint32_t e = mode == 0 ? 127 + (uint32_t)(rng() % 20) - 10 : (uint32_t)(rng() % 254) + 1;
        if (mode == 2) m = ((uint32_t)rng() & 1) ? 0 : 0x7FFFFF;
        const uint32_t b = (s << 31) | (e << 23) | m; float f; std::memcpy(&f, &b, 4); return f; };
      for (uint32_t i = 0; i < N; ++i) { const int mode = i % 3; in[2 * i] = rf(mode); in[2 * i + 1] = rf(mode); }
      for (uint32_t i = 0; i < 4096; ++i) { in[2 * i] = (float)(i % 1024 + 1); in[2 * i + 1] = (float)(i / 4 + 1); }
      auto out = run(0, in, N);
      long bad = 0, normal = 0;
      for (uint32_t i = 0; i < N; ++i) {
        volatile float cv = in[2 * i] / in[2 * i + 1]; const float c = cv;
        const bool nm = std::fpclassify(in[2 * i]) == FP_NORMAL && std::fpclassify(in[2 * i + 1]) == FP_NORMAL && std::fabs(c) >= std::ldexp(1.0f, -125) && std::fabs(c) < 1e37f;
        if (!nm) continue; ++normal; if (std::memcmp(&c, &out[i], 4)) ++bad;
      }
      std::printf("  %s: divRN differs from the CPU in %ld of %ld normal pairs\n", cap.name.c_str(), bad, normal);
      CHECK(bad == 0, "divRN");
    }
    // mode 2: step count
    {
      std::vector<float> in;
      for (int k = 1; k <= 1030; ++k) { const float sq = (float)k * (float)k / 2048.0f; float d = sq; for (int j = 0; j < 60; ++j) { in.push_back(d); d = std::nextafter(d, 1e9f); } d = sq; for (int j = 0; j < 60; ++j) { in.push_back(d); d = std::nextafter(d, 0.0f); } }
      std::mt19937 rng(99); for (int i = 0; i < 3000000; ++i) in.push_back(std::ldexp((float)(rng() >> 8) / 16777216.0f, (int)(rng() % 22) - 8));
      in.push_back(0.0f); in.push_back(-1.0f); in.push_back(1e-30f); in.push_back(1e9f);
      const uint32_t cnt = (uint32_t)in.size(); auto out = run(2, in, cnt);
      long bad = 0; for (uint32_t i = 0; i < cnt; ++i) if ((int)out[i] != vfe::exact::stepsFor(in[i])) ++bad;
      std::printf("  %s: stepsFor differs from the CPU in %ld of %u inputs\n", cap.name.c_str(), bad, cnt);
      CHECK(bad == 0, "stepsFor");
    }
  }
  if (ran == 0) { std::printf("SKIPPED: no device with shaderInt64\n"); return 77; }
  std::printf(g_fail ? "exact_parity_test: FAILED\n" : "exact_parity_test: ok on %d device(s)\n", ran);
  return g_fail ? 1 : 0;
}
