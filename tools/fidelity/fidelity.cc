// fidelity — T18/T19: how far is the engine's coverage from the EXACT coverage?
//
// The yardstick is the double-precision reference in ref_cov.hh, built from the
// font's own UNSCALED outline (font units, so none of Sharp's 26.6 rounding is
// in it). FreeType is not the yardstick; it is only compared, for information,
// when this tool is built with it (Debug).
//
//   fidelity --selftest
//   fidelity --font FILE [--nz] [--var wght=700,...] [--sizes 12,24,48,120] [--cps latin|ascii]
//            [--tol-sharp-only] [--freetype]
//
// For every size and subpixel phase it rasterizes each code point the way the
// engine's bake does (RasterFace::outlinePhases + areaRasterize) and compares
// every pixel with the reference of the same cell:
//   phase "nominal": the reference is shifted by exactly p/3 px;
//   phase "actual" : shifted by the engine's own 26.6 offset (21/64, 43/64),
//                    which isolates the rasterizer from the phase rounding.
// 'max flat' = engine vs an exact coverage of the engine's OWN 26.6 geometry (flattening+accumulation error);
// 'max geom' = that exact coverage vs the unscaled-units reference (26.6 rounding of the outline, a geometry error).
// Default (hybrid): area reference per glyph, nonzero-union reference for glyphs whose contours overlap, reported
// as a separate group (--area forces the area reference everywhere, as before T24). --nz swaps the yardstick for the nonzero-winding union by sub-scanlines (slow; use small sizes),
// which is what exposes overlapping contours. The reference is unrounded, so even a perfect 8-bit result has max error 0.5.
#include "glyph_cells.hh"
#include "ref_cov.hh"

#include "area_raster.hh"
#include "cell_key.hh"
#include "exact_cov.hh"
#include "glyph_raster.hh"
#include "raster_tuning.hh"
#include "variation.hh"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#ifdef VFE_FIDELITY_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#endif

using namespace vfe;
using namespace vfe::proto;

static constexpr double kRefTol = 1.0 / 65536.0;

// ── Self-test: shapes whose area is known in closed form ────────────────────
static double colIntegral(double apex, double w, double x0, double x1) {
  // integral of 4*apex*x*(w-x)/w^2 over [x0,x1]
  auto F = [&](double x) { return 4.0 * apex / (w * w) * (w * x * x / 2.0 - x * x * x / 3.0); };
  return F(x1) - F(x0);
}

static bool selfTest() {
  bool ok = true;
  auto line = [](exact::Seg& s, double x0, double y0, double x1, double y1) {
    s.kind = exact::kLine; s.p[0][0] = (float)x0; s.p[0][1] = (float)y0; s.p[1][0] = (float)x1; s.p[1][1] = (float)y1;
  };
  // 1. rectangle with fractional sides: coverage = product of overlaps.
  {
    std::vector<exact::Seg> r(4);
    const double P[5][2] = {{0.25, 0.5}, {2.75, 0.5}, {2.75, 2.0}, {0.25, 2.0}, {0.25, 0.5}};
    for (int i = 0; i < 4; ++i) line(r[i], P[i][0], P[i][1], P[i + 1][0], P[i + 1][1]);
    std::vector<double> cov; refCoverageD(r, DXf{}, 3, 2, cov, kRefTol);
    const double ox[3] = {0.75, 1.0, 0.75}, oy[2] = {0.5, 1.0};
    double worst = 0;
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 3; ++x) worst = std::max(worst, std::fabs(cov[y * 3 + x] - 255.0 * ox[x] * oy[y]));
    std::printf("selftest rectangle (known overlaps)            worst error %.3g /255\n", worst);
    ok &= worst < 1e-9;
  }
  // 2. triangle (0,0)-(4,0)-(0,4): pixel (i,j) with i+j<3 is full, i+j==3 half, else empty.
  {
    std::vector<exact::Seg> r(3);
    line(r[0], 0, 0, 4, 0); line(r[1], 4, 0, 0, 4); line(r[2], 0, 4, 0, 0);
    std::vector<double> cov; refCoverageD(r, DXf{}, 4, 4, cov, kRefTol);
    double worst = 0;
    for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) {
      const int s = x + y; const double want = s < 3 ? 255.0 : (s == 3 ? 127.5 : 0.0);
      worst = std::max(worst, std::fabs(cov[y * 4 + x] - want));
    }
    std::printf("selftest triangle (half pixels on diagonal)    worst error %.3g /255\n", worst);
    ok &= worst < 1e-9;
  }
  // 3. quadratic and 4. cubic arches with a closed-form column integral:
  //    y(x) = 4 apex x (w-x) / w^2  (the cubic has evenly spaced control x, so x(t) is linear).
  for (int kind = 0; kind < 2; ++kind) {
    const double w = 10.0, apex = 6.0;
    std::vector<exact::Seg> r(2);
    if (kind == 0) {
      r[0].kind = exact::kQuad;
      r[0].p[0][0] = 0; r[0].p[0][1] = 0; r[0].p[1][0] = (float)(w / 2); r[0].p[1][1] = (float)(2 * apex); r[0].p[2][0] = (float)w; r[0].p[2][1] = 0;
    } else {
      r[0].kind = exact::kCubic;
      const double c = apex * 4.0 / 3.0;   // 3c t(1-t) peaks at 3c/4 = apex
      r[0].p[0][0] = 0; r[0].p[0][1] = 0; r[0].p[1][0] = (float)(w / 3); r[0].p[1][1] = (float)c;
      r[0].p[2][0] = (float)(2 * w / 3); r[0].p[2][1] = (float)c; r[0].p[3][0] = (float)w; r[0].p[3][1] = 0;
    }
    line(r[1], w, 0, 0, 0);
    // y up in the curve, flip to pixel rows: Y = H - y
    const int H = 7;
    DXf m; m.d = -1; m.ty = H;
    std::vector<double> cov; refCoverageD(r, m, 10, H, cov, kRefTol);
    double worst = 0;
    for (int x = 0; x < 10; ++x) {
      double sum = 0; for (int y = 0; y < H; ++y) sum += cov[y * 10 + x] / 255.0;
      worst = std::max(worst, std::fabs(sum - colIntegral(apex, w, x, x + 1)) * 255.0);
    }
    std::printf("selftest %-9s arch, closed-form column area worst error %.3g /255 (column sum)\n", kind ? "cubic" : "quadratic", worst);
    ok &= worst < 0.01;
  }
  // 4b. the nonzero reference on a rectangle with fractional sides (known overlaps).
  {
    std::vector<exact::Seg> r(4);
    const double P[5][2] = {{0.25, 0.5}, {2.75, 0.5}, {2.75, 2.0}, {0.25, 2.0}, {0.25, 0.5}};
    for (int i = 0; i < 4; ++i) line(r[i], P[i][0], P[i][1], P[i + 1][0], P[i + 1][1]);
    std::vector<double> cov; refCoverageNZ(r, DXf{}, 3, 2, cov, kRefTol, 128);
    const double ox[3] = {0.75, 1.0, 0.75}, oy[2] = {0.5, 1.0};
    double worst = 0;
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 3; ++x) worst = std::max(worst, std::fabs(cov[y * 3 + x] - 255.0 * ox[x] * oy[y]));
    std::printf("selftest nonzero-winding reference on a fractional rectangle      worst error %.3g /255\n", worst);
    ok &= worst < 0.5;
  }
  // 5. two overlapping rectangles of the same direction (a "+"): the union is full inside both
  //    contours' overlap, and the nonzero reference must agree with the area one there.
  {
    std::vector<exact::Seg> r(8);
    const double A[5][2] = {{0, 2}, {6, 2}, {6, 4}, {0, 4}, {0, 2}}, B[5][2] = {{2, 0}, {4, 0}, {4, 6}, {2, 6}, {2, 0}};
    for (int i = 0; i < 4; ++i) { line(r[i], A[i][0], A[i][1], A[i + 1][0], A[i + 1][1]); line(r[4 + i], B[i][0], B[i][1], B[i + 1][0], B[i + 1][1]); }
    std::vector<double> nzc, ar; refCoverageNZ(r, DXf{}, 6, 6, nzc, kRefTol, 64); refCoverageD(r, DXf{}, 6, 6, ar, kRefTol);
    double worst = 0; for (size_t i = 0; i < nzc.size(); ++i) worst = std::max(worst, std::fabs(nzc[i] - ar[i]));
    std::printf("selftest nonzero-winding reference vs area on a '+' (whole pixels)  worst difference %.3g /255\n", worst);
    ok &= worst < 0.5;
  }
  std::printf("reference self-test: %s\n", ok ? "PASS" : "FAIL");
  return ok;
}

// ── Measurement ─────────────────────────────────────────────────────────────
struct Acc {
  double maxErr = 0, sumEdge = 0, sumAll = 0; uint64_t nEdge = 0, nPix = 0, glyphs = 0; uint32_t worstCp = 0;
  void add(double e, bool edge) { if (edge) { sumEdge += e; ++nEdge; } sumAll += e; ++nPix; }
};

static std::vector<uint32_t> codepoints(const std::string& set, const RasterFace& face) {
  std::vector<uint32_t> cps;
  for (uint32_t c = 0x21; c < 0x7F; ++c) cps.push_back(c);
  if (set != "ascii") for (uint32_t c = 0xA1; c < 0x180; ++c) cps.push_back(c);
  cps.erase(std::remove_if(cps.begin(), cps.end(), [&](uint32_t c) { return !face.hasCodepoint(c); }), cps.end());
  return cps;
}

static constexpr int NP = (int)vfe::cellkey::kPhaseCount;   // phases per pixel the engine bakes

static uint32_t tagOf(const std::string& s) { return ((uint32_t)(uint8_t)s[0] << 24) | ((uint8_t)s[1] << 16) | ((uint8_t)s[2] << 8) | (uint8_t)s[3]; }

int main(int argc, char** argv) {
  std::string path, var, set = "latin"; std::vector<int> sizes = {12, 24, 48, 120}; bool self = false, ft = false, nz = false, exactMode = false, phaseStudy = false, blendStudy = false, overlapStudy = false, areaRef = false, blendReal = false; double assertMax = -1, assertMaxOv = -1;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--selftest") self = true;
    else if (a == "--font" && i + 1 < argc) path = argv[++i];
    else if (a == "--var" && i + 1 < argc) var = argv[++i];
    else if (a == "--cps" && i + 1 < argc) set = argv[++i];
    else if (a == "--freetype") ft = true;
    else if (a == "--nz") nz = true;
    else if (a == "--area") areaRef = true;
    else if (a == "--blend-real") blendReal = true;
    else if (a == "--assert-max-overlap" && i + 1 < argc) assertMaxOv = std::atof(argv[++i]);
    else if (a == "--exact") exactMode = true;
    else if (a == "--phase-study") phaseStudy = true;
    else if (a == "--blend-study") blendStudy = true;
    else if (a == "--overlap-study") overlapStudy = true;
    else if (a == "--assert-max" && i + 1 < argc) assertMax = std::atof(argv[++i]);
    else if (a == "--flat-tol" && i + 1 < argc) rasterTuning().flatTol = (float)std::atof(argv[++i]);
    else if (a == "--no-union") rasterTuning().unionOverlaps = false;
    else if (a == "--adaptive") rasterTuning().adaptive = true;
    else if (a == "--geom-bits" && i + 1 < argc) rasterTuning().geomBits = std::atoi(argv[++i]);
    else if (a == "--sizes" && i + 1 < argc) {
      sizes.clear(); std::string s = argv[++i]; size_t p = 0;
      while (p < s.size()) { size_t q = s.find(',', p); if (q == std::string::npos) q = s.size(); sizes.push_back(std::atoi(s.substr(p, q - p).c_str())); p = q + 1; }
    }
  }
  if (self) return selfTest() ? 0 : 1;
  if (blendStudy) {
    // What does an 8-bit coverage error do to the final pixel? Blending is defined in linear light
    // (what the canvas does: an sRGB view of the target); the exact coverage a is real-valued, the
    // engine's is round(255 a)/255. Worst final-pixel difference in 8-bit sRGB over all a, per pair.
    auto toLin = [](double c) { c /= 255.0; return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    auto toSrgb = [](double l) { const double c = l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055; return c * 255.0; };
    const int pairs[][2] = {{0, 255}, {255, 0}, {40, 220}, {200, 30}, {128, 255}, {0, 128}};
    std::printf("# blend study: max |final sRGB level (unrounded) exact - from 8-bit coverage| over coverage a, in sRGB levels (/255)\n");
    std::printf("# %-18s | %-22s | %-22s\n", "text over background", "linear-light blend", "blend on the sRGB values");
    for (const auto& pr : pairs) {
      double wl = 0, ws = 0;
      for (int k = 0; k <= 4000; ++k) {
        const double a = k / 4000.0, aq = std::round(a * 255.0) / 255.0;
        const double L1 = toSrgb(toLin(pr[0]) * a + toLin(pr[1]) * (1 - a)), L2 = toSrgb(toLin(pr[0]) * aq + toLin(pr[1]) * (1 - aq));
        const double S1 = pr[0] * a + pr[1] * (1 - a), S2 = pr[0] * aq + pr[1] * (1 - aq);
        wl = std::max(wl, std::fabs(L1 - L2)); ws = std::max(ws, std::fabs(S1 - S2));
      }
      std::printf("  fg %3d on bg %3d    | %8.2f levels        | %8.2f levels\n", pr[0], pr[1], wl, ws);
    }
    return 0;
  }
  std::ifstream f(path, std::ios::binary);
  if (assertMax >= 0 && (path.empty() || !f)) { std::printf("SKIPPED: font not found\n"); return 77; }
  if (path.empty() || !f) { std::fprintf(stderr, "usage: fidelity --selftest | --font FILE [--var wght=700] [--sizes a,b] [--cps latin|ascii] [--freetype]\n"); return 2; }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  sfnt::Font font; std::string err;
  if (!sfnt::Font::parse(bytes.data(), bytes.size(), 0, font, &err)) { std::fprintf(stderr, "font: %s\n", err.c_str()); return 2; }
  RasterFace face;
  if (!face.openFromMemory(bytes.data(), bytes.size())) { std::fprintf(stderr, "RasterFace failed\n"); return 2; }

  // The same variable instance for the engine's face and for the reference outline.
  sfnt::VarFont vf; sfnt::Instance inst; sfnt::VarView view;
  std::vector<RasterFace::AxisSetting> settings;
  if (!var.empty()) {
    if (!vf.init(font, &err)) { std::fprintf(stderr, "not variable: %s\n", err.c_str()); return 2; }
    std::vector<int32_t> design;
    for (const auto& ax : vf.axes()) design.push_back(ax.def);
    size_t p = 0;
    while (p < var.size()) {
      size_t q = var.find(',', p); if (q == std::string::npos) q = var.size();
      const std::string kv = var.substr(p, q - p); const size_t e = kv.find('=');
      const uint32_t tag = tagOf(kv.substr(0, e)); const float val = (float)std::atof(kv.c_str() + e + 1);
      settings.push_back({tag, val});
      for (size_t k = 0; k < vf.axes().size(); ++k) if (vf.axes()[k].tag == tag) design[k] = (int32_t)std::lround(val * 65536.0);
      p = q + 1;
    }
    if (!vf.instance(design.data(), design.size(), inst)) { std::fprintf(stderr, "instance failed\n"); return 2; }
    view.font = &vf; view.instance = &inst;
    std::string why;
    if (!face.setVariation(settings.data(), settings.size(), 0.0f, &why)) { std::fprintf(stderr, "setVariation: %s\n", why.c_str()); return 2; }
  }

  if (ft && !var.empty()) { std::fprintf(stderr, "FreeType comparison is not made for variable instances (its variation API is not driven here)\n"); ft = false; }
#ifdef VFE_FIDELITY_FREETYPE
  FT_Library ftlib = nullptr; FT_Face ftface = nullptr;
  if (ft) { FT_Init_FreeType(&ftlib); if (FT_New_Memory_Face(ftlib, bytes.data(), (FT_Long)bytes.size(), 0, &ftface)) { std::fprintf(stderr, "FreeType could not open the font\n"); return 2; } }
#else
  if (ft) std::fprintf(stderr, "this build has no FreeType oracle (Release); --freetype ignored\n");
  ft = false;
#endif

  const auto cps = codepoints(set, face);
  if (phaseStudy) {
    // Positioning error of an atlas with N horizontal phases: a glyph asked for at fractional x
    // offset f gets the cell baked at the nearest phase p/N; compare both against the exact
    // coverage at f. The cell is a common wide one so only the offset differs.
    std::printf("# phase study %s: worst error and mean error on edge pixels (/255) over %zu code points, 48 offsets f = frac(k * golden ratio)\n", path.c_str(), cps.size());
    std::printf("%5s |", "px"); const int Ns[] = {1, 2, 3, 4, 6, 8, 16, 32}; for (int N : Ns) std::printf("  N=%-2d max  mean |", N); std::printf("\n");
    const double upemd = font.unitsPerEm();
    for (int size : sizes) {
      const double S = (double)size / upemd; double mx[8] = {}, sm[8] = {}; uint64_t cnt[8] = {};
      for (uint32_t cp : cps) {
        const uint32_t gid = font.glyphForCodepoint(cp); if (!gid) continue;
        sfnt::Outline u;
        if (!sfnt::loadOutline(font, gid, u, nullptr, sfnt::Scale::forPpem((uint32_t)font.unitsPerEm(), font.unitsPerEm())) || u.points.empty()) continue;
        for (auto& pt : u.points) { pt.x *= 2; pt.y *= 2; }
        std::vector<exact::Seg> segs; if (!segsFrom(u, segs)) continue;
        double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;
        for (auto& pt : u.points) { x0 = std::min(x0, pt.x * S / 128); x1 = std::max(x1, pt.x * S / 128); y0 = std::min(y0, pt.y * S / 128); y1 = std::max(y1, pt.y * S / 128); }
        const int ox = (int)std::floor(x0) - 1, w = (int)std::ceil(x1) - ox + 2, h = (int)std::ceil(y1) - (int)std::floor(y0) + 1; const int top = (int)std::ceil(y1);
        auto refAt = [&](double f, std::vector<double>& out) { DXf m; m.a = S / 128; m.d = -S / 128; m.tx = f - ox; m.ty = top; refCoverageD(segs, m, w, h, out, 1.0 / 1024.0); };
        for (int k = 0; k < 48; ++k) {
          const double f = std::fmod((k + 1) * 0.6180339887498949, 1.0);   // well spread, not on any phase grid
          std::vector<double> ex; refAt(f, ex);
          for (int ni = 0; ni < 8; ++ni) {
            const int N = Ns[ni]; const double fp = std::floor(f * N + 0.5) / N;  // nearest phase (may be 1.0 = next pixel)
            std::vector<double> q; refAt(fp, q);
            for (size_t i = 0; i < ex.size(); ++i) { const double e = std::fabs(ex[i] - q[i]); if (ex[i] > 0 || q[i] > 0) { mx[ni] = std::max(mx[ni], e); sm[ni] += e; ++cnt[ni]; } }
          }
        }
      }
      std::printf("%5d |", size);
      for (int ni = 0; ni < 8; ++ni) std::printf(" %6.1f %6.2f   |", mx[ni], cnt[ni] ? sm[ni] / cnt[ni] : 0.0);
      std::printf("\n");
    }
    return 0;
  }
  const double upem = font.unitsPerEm();
  const bool hybridMode = !nz && !areaRef;
  std::printf("# fidelity %s%s%s | %zu code points | reference: font units, double, tol 2^-16 px | engine flatTol %g geomBits %d\n", path.c_str(), var.empty() ? "" : " var ", var.c_str(), cps.size(), (double)rasterTuning().flatTol, rasterTuning().geomBits);
  std::printf("# error = |engine byte - unrounded reference| in /255; 'edge' = pixels not fully empty/full in both; even a perfect 8-bit result has max 0.5\n");
  std::printf("%5s %3s | %9s %9s %9s | %9s %9s | %9s %9s | %s%s\n", "px", "ph", "max nom", "mean nom", "worst cp", "max act", "mean act", "max flat", "max geom", "pixels", ft ? " | FT max, FT mean (vs reference, nominal)" : "");

  // --blend-real: worst FINAL sRGB level error of a linear-light blend using the engine's 8-bit and 16-bit coverage,
  // against the same blend with the exact reference coverage. [0] black on white, [1] white on black, [2] 40 on 220.
  double brMax8[3] = {0, 0, 0}, brMax16[3] = {0, 0, 0}, brSum8[3] = {0, 0, 0}, brSum16[3] = {0, 0, 0}; uint64_t brN = 0;
  auto toLinB = [](double c) { c /= 255.0; return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
  auto toSrgbB = [](double l) { const double c = l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055; return c * 255.0; };
  std::map<std::pair<int, int>, Acc> total;
  for (int size : sizes) {
    const double S = (double)size / upem;
    Acc nom[NP], act[NP], fta[NP], flat[NP], geom[NP], exa[NP], exaO[NP], nomO[NP], actO[NP];
    for (uint32_t cp : cps) {
      const uint32_t gid = font.glyphForCodepoint(cp);
      if (!gid) continue;
      sfnt::Outline u;
      // Scale of ppem == unitsPerEm is exactly 64.0 in 16.16, so coordinates come out in 1/64 of a font
      // unit and a variable instance keeps its gvar deltas to that precision (the identity scale would
      // round them to whole font units, an error of the REFERENCE: 0.03 px at 120 px).
      if (!sfnt::loadOutline(font, gid, u, nullptr, sfnt::Scale::forPpem((uint32_t)font.unitsPerEm(), font.unitsPerEm()), var.empty() ? nullptr : &view) || u.points.empty()) continue;
      // walkOutline halves with C integer division for implied on-curve points; in font
      // units that truncation is up to half a unit (0.03 px at 120 px) and would be an error
      // OF THE REFERENCE. Doubling every coordinate makes those halvings exact; the matrix
      // below then uses S/128 (1/64 unit grid, doubled).
      for (auto& pt : u.points) { pt.x *= 2; pt.y *= 2; }
      std::vector<exact::Seg> segs;
      if (!segsFrom(u, segs)) continue;
      std::vector<exact::Seg> segs26;   // the engine's own 26.6 geometry, phase 0
      {
        sfnt::Outline sc;
        if (sfnt::loadOutline(font, gid, sc, nullptr, sfnt::Scale::forPpem((uint32_t)size << rasterTuning().geomBits, font.unitsPerEm()), var.empty() ? nullptr : &view)) segsFrom(sc, segs26);
      }
      OutlineGlyph og[NP];
      if (!face.outlinePhases(cp, size, og, NP)) continue;
      std::vector<uint8_t> cov; std::vector<int32_t> accb;
      // Hybrid yardstick (default): a glyph is measured against the exact AREA reference unless its contours
      // overlap, which the reference itself decides: the nonzero-union coverage (1024 sub-scanlines, independent
      // of the area rule) differs from the area coverage by more than 0.75/255 somewhere in any of the 3 phases. Those glyphs are
      // measured against the union (1024 sub-scanlines, noise about 0.25/255 for horizontal edges) and reported
      // as their own group: the area rule is wrong for them, and so is FreeType's.
      const bool hybrid = !nz && !areaRef;
      const double ovThreshold = std::getenv("FIDELITY_OVTHR") ? std::atof(std::getenv("FIDELITY_OVTHR")) : 0.75;
      bool ov = false;
      for (int ph0 = 0; hybrid && ph0 < NP && !ov; ++ph0) {
        if (og[ph0].w <= 0 || og[ph0].h <= 0) continue;
        DXf m0; m0.a = S / 128; m0.d = -S / 128; m0.tx = (double)ph0 / NP - og[ph0].bearingX; m0.ty = og[ph0].bearingY;
        std::vector<double> a0, n0; refCoverageD(segs, m0, og[ph0].w, og[ph0].h, a0, kRefTol); refCoverageNZ(segs, m0, og[ph0].w, og[ph0].h, n0, 1.0 / 1024.0, 1024);
        for (size_t i = 0; i < a0.size() && !ov; ++i) ov = std::fabs(a0[i] - n0[i]) > ovThreshold;
      }
      for (int ph = 0; ph < NP; ++ph) {
        const OutlineGlyph& o = og[ph];
        if (o.w <= 0 || o.h <= 0) continue;
        areaRasterize(o.edges, o.w, o.h, cov, accb);
        const double unitA = 64.0 * (1 << rasterTuning().geomBits);
        const double offAct = std::floor((ph * unitA + NP / 2) / (double)NP) / unitA;  // phaseOffset26_6 for 3 phases: (ph*64 + 1)/3
        const double offNom = (double)ph / NP;
        for (int variant = 0; variant < 2; ++variant) {
          DXf m; m.a = S / 128; m.d = -S / 128; m.tx = (variant ? offAct : offNom) - o.bearingX; m.ty = o.bearingY;
          std::vector<double> ref;
          if (nz) refCoverageNZ(segs, m, o.w, o.h, ref, 1.0 / 1024.0); else if (ov) refCoverageNZ(segs, m, o.w, o.h, ref, 1.0 / 1024.0, 1024); else refCoverageD(segs, m, o.w, o.h, ref, kRefTol);
          if (std::getenv("FIDELITY_DUMP") && (unsigned)std::atoi(std::getenv("FIDELITY_DUMP")) == cp && ph == 0 && variant == 0) {
            std::vector<double> ar; refCoverageD(segs, m, o.w, o.h, ar, kRefTol);
            std::printf("dump cp %X size %d (engine / area-ref / this-ref)\n", cp, size);
            for (int y = 0; y < o.h; ++y) { for (int x = 0; x < o.w; ++x) std::printf("%3d/%3.0f/%3.0f ", cov[y * o.w + x], ar[y * o.w + x], ref[y * o.w + x]); std::printf("\n"); }
          }
          if (blendReal && variant == 0) {
            std::vector<uint16_t> c16; std::vector<int32_t> acc16; areaRasterize16(o.edges, o.w, o.h, c16, acc16);
            const double fg[3] = {0, 255, 40}, bg[3] = {255, 0, 220};
            for (size_t i = 0; i < ref.size(); ++i) {
              const double a = ref[i] / 255.0, a8 = cov[i] / 255.0, a16 = c16[i] / 65535.0;
              ++brN;
              for (int k = 0; k < 3; ++k) {
                const double f = toLinB(fg[k]), b = toLinB(bg[k]);
                const double exact = toSrgbB(f * a + b * (1 - a));
                const double e8 = std::fabs(toSrgbB(f * a8 + b * (1 - a8)) - exact), e16 = std::fabs(toSrgbB(f * a16 + b * (1 - a16)) - exact);
                brMax8[k] = std::max(brMax8[k], e8); brMax16[k] = std::max(brMax16[k], e16); brSum8[k] += e8; brSum16[k] += e16;
              }
            }
          }
          Acc& A = ov ? (variant ? actO[ph] : nomO[ph]) : (variant ? act[ph] : nom[ph]);
          double gmax = 0;
          for (size_t i = 0; i < ref.size(); ++i) {
            const double e = std::fabs((double)cov[i] - ref[i]);
            const bool edge = (ref[i] > 0 || cov[i] > 0) && (ref[i] < 255 || cov[i] < 255);
            A.add(e, edge); gmax = std::max(gmax, e);
          }
          if (gmax > A.maxErr) { A.maxErr = gmax; A.worstCp = cp; }
          if (variant == 0 && std::getenv("FIDELITY_PROBE") && gmax > std::atof(std::getenv("FIDELITY_PROBE"))) {
            size_t wi = 0; double we = 0;
            for (size_t i = 0; i < ref.size(); ++i) { const double e = std::fabs((double)cov[i] - ref[i]); if (e > we) { we = e; wi = i; } }
            std::printf("  probe size %d ph %d cp %X: max %.2f at (%d,%d) engine %d ref %.2f cell %dx%d\n", size, ph, cp, we, (int)(wi % o.w), (int)(wi / o.w), cov[wi], ref[wi], o.w, o.h);
          }
          ++A.glyphs;
          if (variant == 1 && !segs26.empty() && !ov) {
            // (a) the engine against an EXACT coverage of its own 26.6 geometry: flattening + accumulation only.
            const double unit26 = 64.0 * (1 << rasterTuning().geomBits);
            DXf m26; m26.a = 1.0 / unit26; m26.d = -1.0 / unit26; m26.tx = std::floor((ph * unit26 + NP / 2) / (double)NP) / unit26 - o.bearingX; m26.ty = o.bearingY;
            std::vector<double> r26; refCoverageD(segs26, m26, o.w, o.h, r26, kRefTol);
            double fmax = 0, gmaxv = 0;
            for (size_t i = 0; i < ref.size(); ++i) {
              const double ef = std::fabs((double)cov[i] - r26[i]), eg = std::fabs(r26[i] - ref[i]);
              const bool edge = (ref[i] > 0 || cov[i] > 0) && (ref[i] < 255 || cov[i] < 255);
              flat[ph].add(ef, edge); geom[ph].add(eg, edge); fmax = std::max(fmax, ef); gmaxv = std::max(gmaxv, eg);
            }
            if (fmax > flat[ph].maxErr) { flat[ph].maxErr = fmax; flat[ph].worstCp = cp; }
            if (ph == 0 && std::getenv("FIDELITY_GEOM")) std::printf("  geom size %d cp %X: %.2f flat %.2f\n", size, cp, gmaxv, fmax);
            if (gmaxv > geom[ph].maxErr) { geom[ph].maxErr = gmaxv; geom[ph].worstCp = cp; }
          }
          if (variant == 0 && exactMode) {
            // The exact path (CPU model, what the GPU kernel reproduces): the product's own curve producer
            // plus exact::rasterize, same cell as Sharp's, phase at the NOMINAL offset p/3.
            std::vector<exact::Seg> ec;
            bool ecOv = false;
            if (face.exactCurves(cp, ec, &ecOv)) {
              exact::Xf xf; xf.a = (float)(S / 128); xf.d = -(float)(S / 128); xf.tx = (float)(offNom - o.bearingX); xf.ty = (float)o.bearingY;
              std::vector<uint8_t> ecov; std::vector<int32_t> eacc; std::vector<AreaEdge> escr;
              exact::rasterize(ec, xf, o.w, o.h, ecov, eacc, escr);
              double emax = 0;
              for (size_t i = 0; i < ref.size(); ++i) {
                const double e = std::fabs((double)ecov[i] - ref[i]);
                (ov ? exaO[ph] : exa[ph]).add(e, (ref[i] > 0 || ecov[i] > 0) && (ref[i] < 255 || ecov[i] < 255)); emax = std::max(emax, e);
              }
              { Acc& X = ov ? exaO[ph] : exa[ph]; if (emax > X.maxErr) { X.maxErr = emax; X.worstCp = cp; } }
              if (ov != ecOv) std::printf("  note: cp %X size %d: reference says overlap=%d, exactCurves says %d\n", cp, size, (int)ov, (int)ecOv);
            }
          }
          if (variant == 0 && ft) {
#ifdef VFE_FIDELITY_FREETYPE
            if (!FT_Set_Pixel_Sizes(ftface, 0, size) && !FT_Load_Glyph(ftface, gid, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP)) {
              FT_Outline_Translate(&ftface->glyph->outline, (FT_Pos)((ph * 64 + NP / 2) / NP), 0);
              if (!FT_Render_Glyph(ftface->glyph, FT_RENDER_MODE_NORMAL)) {
                const FT_Bitmap& bm = ftface->glyph->bitmap;
                double fmax = 0;
                for (int y = 0; y < o.h; ++y) for (int x = 0; x < o.w; ++x) {
                  const int bx = x + o.bearingX - ftface->glyph->bitmap_left, by = y + (ftface->glyph->bitmap_top - o.bearingY);
                  double v = (bx >= 0 && bx < (int)bm.width && by >= 0 && by < (int)bm.rows) ? bm.buffer[by * bm.pitch + bx] : 0.0;
                  const double e = std::fabs(v - ref[(size_t)y * o.w + x]);
                  fta[ph].add(e, (ref[(size_t)y * o.w + x] > 0 || v > 0) && (ref[(size_t)y * o.w + x] < 255 || v < 255));
                  fmax = std::max(fmax, e);
                }
                if (fmax > fta[ph].maxErr) { fta[ph].maxErr = fmax; fta[ph].worstCp = cp; }
              }
            }
#endif
          }
        }
      }
    }
    for (int ph = 0; ph < NP; ++ph) {
      std::printf("%5d %3d | %9.3f %9.4f %9X | %9.3f %9.4f | %9.3f %9.3f | %llu", size, ph, nom[ph].maxErr, nom[ph].nEdge ? nom[ph].sumEdge / nom[ph].nEdge : 0.0, nom[ph].worstCp,
                  act[ph].maxErr, act[ph].nEdge ? act[ph].sumEdge / act[ph].nEdge : 0.0, flat[ph].maxErr, geom[ph].maxErr, (unsigned long long)nom[ph].nPix);
      if (ft) std::printf(" | %9.3f %9.4f", fta[ph].maxErr, fta[ph].nEdge ? fta[ph].sumEdge / fta[ph].nEdge : 0.0);
      if (exactMode) std::printf(" | exact path: max %7.3f mean %7.4f", exa[ph].maxErr, exa[ph].nEdge ? exa[ph].sumEdge / exa[ph].nEdge : 0.0);
      if (hybridMode) std::printf(" | overlapping glyphs (vs union): %llu cells, max %7.3f mean %7.4f", (unsigned long long)nomO[ph].glyphs, nomO[ph].maxErr, nomO[ph].nEdge ? nomO[ph].sumEdge / nomO[ph].nEdge : 0.0);
      std::printf("\n");
      Acc& T = total[{0, 0}]; T.maxErr = std::max(T.maxErr, nom[ph].maxErr);
      Acc& U = total[{0, 1}]; U.maxErr = std::max(U.maxErr, act[ph].maxErr);
      Acc& E = total[{0, 2}]; E.maxErr = std::max(E.maxErr, exa[ph].maxErr);
      Acc& EO = total[{0, 4}]; EO.maxErr = std::max(EO.maxErr, exaO[ph].maxErr);
      Acc& O = total[{0, 3}]; O.maxErr = std::max(O.maxErr, nomO[ph].maxErr); O.glyphs += nomO[ph].glyphs;
    }
  }
  std::printf("# worst over all sizes and phases: nominal %.3f /255, actual-offset %.3f /255\n", total[{0, 0}].maxErr, total[{0, 1}].maxErr);
  if (exactMode) std::printf("# exact path (CPU model, product curves, tol %g): worst %.3f /255; overlapping glyphs (flag from exactCurves, contours united): worst %.3f /255\n", (double)exact::kTol, total[{0, 2}].maxErr, total[{0, 4}].maxErr);
  if (blendReal) {
    const char* nm[3] = {"black on white", "white on black", "gray 40 on 220"};
    std::printf("# linear-light blend, final sRGB level error against the exact coverage (%llu pixels): max / mean\n", (unsigned long long)brN);
    for (int k = 0; k < 3; ++k) std::printf("#   %-16s 8-bit coverage: max %.3f mean %.4f | 16-bit coverage: max %.3f mean %.5f\n", nm[k], brMax8[k], brSum8[k] / (double)std::max<uint64_t>(brN, 1), brMax16[k], brSum16[k] / (double)std::max<uint64_t>(brN, 1));
  }
  if (hybridMode) std::printf("# overlapping glyphs (measured against the nonzero union, %llu glyph cells): worst %.3f /255 (the union reference carries about 0.3/255 of its own sampling noise)\n", (unsigned long long)total[{0, 3}].glyphs, total[{0, 3}].maxErr);
  if (assertMaxOv >= 0) {
    const double worstO = total[{0, 3}].maxErr;
    if (worstO > assertMaxOv) { std::printf("ASSERT FAILED: worst error on overlapping glyphs %.3f /255 exceeds %.3f\n", worstO, assertMaxOv); return 1; }
    std::printf("assertion passed: overlapping glyphs worst %.3f /255 <= %.3f\n", worstO, assertMaxOv);
  }
  if (assertMax >= 0) {
    const double worst = total[{0, 0}].maxErr;
    if (worst > assertMax) { std::printf("ASSERT FAILED: worst error %.3f /255 against the exact reference exceeds %.3f\n", worst, assertMax); return 1; }
    std::printf("assertion passed: worst error %.3f /255 <= %.3f\n", worst, assertMax);
  }
  return 0;
}
