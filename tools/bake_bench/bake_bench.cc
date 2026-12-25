// bake_bench — T13: how long the Sharp CPU bake takes per glyph, split by stage,
// and a hash of EVERY byte it produces (geometry, advance, coverage). The hash is
// the "same pixels" gate: an optimization must leave it unchanged.
//
//   bake_bench --font FILE [--sizes 12,24,48,120] [--reps 5] [--print-hash]
//
// Single thread, on purpose: the parallel bake (RasterFont::rasterizeJobs) divides
// this work, so per-glyph cost is what is being reduced.
#include "glyph_outline.hh"
#include "cell_key.hh"
#include "glyph_raster.hh"
#include "raster_tuning.hh"
#include "sfnt.hh"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace vfe;
using Clock = std::chrono::steady_clock;
static double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

struct Fnv {
  uint64_t h = 1469598103934665603ull;
  void bytes(const void* p, size_t n) { const uint8_t* b = (const uint8_t*)p; for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; } }
  template <class T> void val(T v) { bytes(&v, sizeof v); }
};

int main(int argc, char** argv) {
  std::string path; std::vector<int> sizes = {12, 24, 48, 120}; int reps = 5;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--font" && i + 1 < argc) path = argv[++i];
    else if (a == "--reps" && i + 1 < argc) reps = std::atoi(argv[++i]);
    else if (a == "--flat-tol" && i + 1 < argc) rasterTuning().flatTol = (float)std::atof(argv[++i]);
    else if (a == "--no-union") rasterTuning().unionOverlaps = false;
    else if (a == "--adaptive") rasterTuning().adaptive = true;
    else if (a == "--geom-bits" && i + 1 < argc) rasterTuning().geomBits = std::atoi(argv[++i]);
    else if (a == "--sizes" && i + 1 < argc) {
      sizes.clear(); std::string s = argv[++i]; size_t p = 0;
      while (p < s.size()) { size_t q = s.find(',', p); if (q == std::string::npos) q = s.size(); sizes.push_back(std::atoi(s.substr(p, q - p).c_str())); p = q + 1; }
    }
  }
  std::ifstream f(path, std::ios::binary);
  if (path.empty() || !f) { std::fprintf(stderr, "usage: bake_bench --font FILE [--sizes a,b] [--reps N]\n"); return 2; }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  sfnt::Font font; std::string err;
  if (!sfnt::Font::parse(bytes.data(), bytes.size(), 0, font, &err)) { std::fprintf(stderr, "font: %s\n", err.c_str()); return 2; }
  RasterFace face;
  if (!face.openFromMemory(bytes.data(), bytes.size())) { std::fprintf(stderr, "RasterFace failed\n"); return 2; }

  std::vector<uint32_t> cps;
  for (uint32_t c = 0x20; c < 0x7F; ++c) cps.push_back(c);
  for (uint32_t c = 0xA0; c < 0x180; ++c) cps.push_back(c);
  cps.erase(std::remove_if(cps.begin(), cps.end(), [&](uint32_t c) { return !face.hasCodepoint(c); }), cps.end());
  constexpr uint32_t kPh = vfe::cellkey::kPhaseCount;

  std::printf("# bake_bench %s: %zu code points x %u phases\n", path.c_str(), cps.size(), kPh);
  std::printf("%5s | %8s %8s %8s %8s | %10s | %s\n", "px", "load us", "emit us", "raster us", "total us", "px/glyph", "hash");
  Fnv all;
  for (int size : sizes) {
    // Stage 1: scaled outline load only (first-party sfnt reader), per glyph (not per phase).
    const sfnt::Scale sc = sfnt::Scale::forPpem((uint32_t)size << rasterTuning().geomBits, font.unitsPerEm());
    std::vector<double> tl, te, tr, split[3]; double splitEdges = 0;
    uint64_t hash = 0; size_t glyphs = 0; double pixels = 0;
    for (int rep = 0; rep < reps; ++rep) {
      auto t0 = Clock::now();
      sfnt::Outline ol;
      for (uint32_t cp : cps) { const uint32_t g = font.glyphForCodepoint(cp); if (g) sfnt::loadOutline(font, g, ol, nullptr, sc); }
      const double load = msSince(t0) * 1000.0 / (double)cps.size();
      // Stage 2: outline -> flattened edges for all phases (includes its own load).
      std::vector<std::vector<OutlineGlyph>> outs(cps.size(), std::vector<OutlineGlyph>(kPh));
      t0 = Clock::now();
      for (size_t i = 0; i < cps.size(); ++i) face.outlinePhases(cps[i], size, outs[i].data(), kPh);
      const double both = msSince(t0) * 1000.0 / (double)cps.size();
      // Stage 3: accumulate + resolve for every phase.
      std::vector<uint8_t> cov; std::vector<int32_t> acc;
      Fnv h; size_t gl = 0; double px = 0;
      t0 = Clock::now();
      for (size_t i = 0; i < cps.size(); ++i)
        for (uint32_t ph = 0; ph < kPh; ++ph) {
          const OutlineGlyph& o = outs[i][ph];
          if (o.w > 0 && o.h > 0) areaRasterize(o.edges, o.w, o.h, cov, acc); else cov.clear();
          h.val(o.w); h.val(o.h); h.val(o.bearingX); h.val(o.bearingY); h.val(o.advance);
          h.bytes(cov.data(), cov.size());
          ++gl; px += (double)o.w * o.h;
        }
      const double ras = msSince(t0) * 1000.0 / (double)cps.size();
      // Stage 3 split: zero-fill of the accumulator, edge accumulation, row resolve.
      double tz = 0, ta = 0, trs = 0, edgesN = 0;
      for (size_t i = 0; i < cps.size(); ++i)
        for (uint32_t ph = 0; ph < kPh; ++ph) {
          const OutlineGlyph& o = outs[i][ph];
          if (o.w <= 0 || o.h <= 0) continue;
          const int stride = areaAccStride(o.w);
          auto a0 = Clock::now();
          acc.assign((size_t)stride * o.h, 0);
          cov.resize((size_t)o.w * o.h);
          auto a1 = Clock::now();
          for (const AreaEdge& e : o.edges) areaAccumulateEdge(acc.data(), o.w, o.h, e);
          auto a2 = Clock::now();
          for (int y = 0; y < o.h; ++y) areaResolveRow(acc.data() + (size_t)y * stride, cov.data() + (size_t)y * o.w, o.w);
          auto a3 = Clock::now();
          tz += std::chrono::duration<double, std::micro>(a1 - a0).count();
          ta += std::chrono::duration<double, std::micro>(a2 - a1).count();
          trs += std::chrono::duration<double, std::micro>(a3 - a2).count();
          edgesN += (double)o.edges.size();
        }
      split[0].push_back(tz / (double)cps.size()); split[1].push_back(ta / (double)cps.size()); split[2].push_back(trs / (double)cps.size());
      splitEdges = edgesN / (double)(cps.size() * kPh);
      tl.push_back(load); te.push_back(std::max(0.0, both - load)); tr.push_back(ras);
      hash = h.h; glyphs = gl; pixels = px;
    }
    auto med = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v.front(); };  // minimum: deterministic work, noise only adds time
    const double L = med(tl), E = med(te), R = med(tr);
    all.val(hash);
    if (std::getenv("BAKE_SPLIT")) std::printf("      raster split us/cp: zero-fill %.2f, accumulate %.2f, resolve %.2f ; edges per glyph-phase %.0f\n", med(split[0]), med(split[1]), med(split[2]), splitEdges);
    std::printf("%5d | %8.2f %8.2f %9.2f %8.2f | %10.0f | %016llx\n", size, L, E, R, L + E + R, pixels / (double)glyphs, (unsigned long long)hash);
  }
  std::printf("# combined hash %016llx\n", (unsigned long long)all.h);
  return 0;
}
