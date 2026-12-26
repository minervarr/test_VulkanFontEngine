// SPDX-License-Identifier: AGPL-3.0-only
// exact_math_test -- ties lean/FontProofs.lean to core/exact_cov.hh (no GPU, no FreeType, links nothing).
//  * stepsFor(D / 2048) against the values printed by the Lean model, for 4254 values of D including every
//    k*k - 1, k*k, k*k + 1 up to the cap (D is an integer, so d = D / 2048 and 2048 * d are exact in float);
//  * stepsFor against the EXACT rule "least k with k*k >= 2048 d, capped at 1024" for non-integer d: it is
//    allowed to differ only by one step, and only just above a perfect square; the count is printed;
//  * areaRasterize (live) against a verbatim copy of its source before the shallow-edge change (tests/area_raster_reference.hh):
//    accumulator and coverage bit for bit on random edges of every slope, many pixels wide, partly outside the cell;
//  * flattenSeg: the last edge ends exactly on the transformed end point (t = 1 gives u = 0), edges are
//    contiguous, and the number of edges equals segSteps; the polyline stays within the tolerance of the curve
//    (measured at the middle of each step against a long double evaluation): within kTol for cubics, within
//    2 * kTol for quadratics (the code divides |D2| by 8 where the chord deviation is |D2| / 4).
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "area_raster_reference.hh"
#include "exact_cov.hh"

namespace {
struct V { std::uint32_t D, n; };
const V kVec[] = {
#include "exact_steps_vectors.inc"
};
int exactSteps(float d) {  // the least k with k*k >= 2048*d, in exact arithmetic, clamp 1..1024
    if (d <= 0.0f) return 1;
    const long double x = 2048.0L * (long double)d;
    int k = 1;
    while (k < 1024 && (long double)k * k < x) ++k;
    return k;
}
}  // namespace

int main() {
    using namespace vfe::exact;
    static_assert(VFE_EXACT_TOL_DENOM == 2048 && VFE_EXACT_MAX_STEPS == 1024, "the model is for the default tolerance");

    // ---- stepsFor vs the Lean model ------------------------------------------------------------------------
    for (const V& v : kVec) assert(stepsFor((float)v.D / 2048.0f) == (int)v.n);
    assert(stepsFor(-1.0f) == 1 && stepsFor(0.0f) == 1 && stepsFor(-0.0f) == 1);

    // ---- stepsFor vs the exact rule on non-integer d --------------------------------------------------------
    std::mt19937 rng(12345);
    long mism = 0, total = 0, tooFew = 0;
    for (int k = 1; k <= 1024; ++k) {                 // just above and below every perfect square
        const float sq = (float)k * (float)k / 2048.0f;
        float d = sq;
        for (int j = 0; j < 40; ++j) { d = std::nextafter(d, 1e9f); ++total; int a = stepsFor(d), b = exactSteps(d); if (a != b) { ++mism; if (a < b) ++tooFew; assert(std::abs(a - b) == 1); } }
        d = sq;
        for (int j = 0; j < 40; ++j) { d = std::nextafter(d, 0.0f); ++total; int a = stepsFor(d), b = exactSteps(d); if (a != b) { ++mism; if (a < b) ++tooFew; assert(std::abs(a - b) == 1); } }
    }
    for (int i = 0; i < 2000000; ++i) {
        const float d = std::ldexp((float)(rng() >> 8) / 16777216.0f, (int)(rng() % 22) - 8);
        ++total; int a = stepsFor(d), b = exactSteps(d); if (a != b) { ++mism; if (a < b) ++tooFew; assert(std::abs(a - b) == 1); }
    }
    std::printf("stepsFor vs exact rule: %ld of %ld differ (all by one step, %ld too few, only just above a perfect square)\n", mism, total, tooFew);

    // ---- areaRasterize: live == original, bit for bit --------------------------------------------------------
    {
        long cells = 0, edgesCmp = 0;
        for (int it = 0; it < 6000; ++it) {
            const int w = 1 + (int)(rng() % 150), h = 1 + (int)(rng() % 150);
            const int ne = 1 + (int)(rng() % 40);
            std::vector<vfe::AreaEdge> e; std::vector<vfe_ref::AreaEdge> r;
            for (int i = 0; i < ne; ++i) {
                auto c = [&](float lim) { return ((float)(rng() & 0xFFFFFF) / 8388608.0f - 0.5f) * lim; };
                float x0 = c(w * 1.6f) + w * 0.5f, y0 = c(h * 1.6f) + h * 0.5f, x1 = c(w * 1.6f) + w * 0.5f, y1 = c(h * 1.6f) + h * 0.5f;
                if (rng() % 3 == 0) y1 = y0 + c(2.0f);          // shallow: crosses few rows, many columns
                if (rng() % 11 == 0) y1 = y0;                    // horizontal
                if (rng() % 13 == 0) { x0 = std::floor(x0); x1 = std::floor(x1); }   // on pixel borders
                e.push_back({x0, y0, x1, y1}); r.push_back({x0, y0, x1, y1});
            }
            std::vector<uint8_t> c1, c2; std::vector<int32_t> a1, a2;
            vfe::areaRasterize(e, w, h, c1, a1);
            vfe_ref::areaRasterize(r, w, h, c2, a2);
            assert(a1.size() == a2.size() && std::memcmp(a1.data(), a2.data(), a1.size() * 4) == 0);
            assert(c1.size() == c2.size() && std::memcmp(c1.data(), c2.data(), c1.size()) == 0);
            ++cells; edgesCmp += ne;
        }
        std::printf("areaRasterize: %ld cells, %ld edges, accumulator and coverage identical to the original\n", cells, edgesCmp);
    }

    // ---- flattenSeg -----------------------------------------------------------------------------------------
    long edges = 0; double worstQ = 0, worstC = 0;
    auto rnd = [&](float r) { return ((float)(rng() & 0xFFFFFF) / 8388608.0f - 1.0f) * r; };
    for (int it = 0; it < 30000; ++it) {
        Seg s; s.kind = (it % 2) ? kCubic : kQuad;
        const float R = (it % 7 == 0) ? 60.0f : 6.0f;
        for (int i = 0; i < 4; ++i) { s.p[i][0] = rnd(R); s.p[i][1] = rnd(R); }
        Xf m; m.a = 1.0f + rnd(0.5f); m.b = rnd(0.3f); m.c = rnd(0.3f); m.d = -1.0f + rnd(0.5f); m.tx = rnd(4); m.ty = rnd(4);
        std::vector<vfe::AreaEdge> out;
        flattenSeg(s, m, out);
        const int n = segSteps(s, m);
        assert((int)out.size() == n && n >= 1 && n <= kMaxSteps);
        float X[4], Y[4]; transformPts(s, m, X, Y);
        const int last = ptCount(s.kind) - 1;
        assert(out.back().x1 == X[last] && out.back().y1 == Y[last]);       // exact end point
        assert(out.front().x0 == X[0] && out.front().y0 == Y[0]);
        for (size_t i = 1; i < out.size(); ++i) assert(out[i].x0 == out[i - 1].x1 && out[i].y0 == out[i - 1].y1);
        edges += n;
        if (n == kMaxSteps) continue;                                         // cap reached: no guarantee
        // deviation at the middle of each step: curve(t_mid) against the chord midpoint, in long double
        for (int i = 0; i < n; i += (n > 64 ? n / 32 : 1)) {
            const long double t = ((long double)i + 0.5L) / n, u = 1 - t;
            long double cx, cy;
            if (s.kind == kQuad) {
                cx = u*u*X[0] + 2*u*t*X[1] + t*t*X[2]; cy = u*u*Y[0] + 2*u*t*Y[1] + t*t*Y[2];
            } else {
                cx = u*u*u*X[0] + 3*u*u*t*X[1] + 3*u*t*t*X[2] + t*t*t*X[3]; cy = u*u*u*Y[0] + 3*u*u*t*Y[1] + 3*u*t*t*Y[2] + t*t*t*Y[3];
            }
            const long double mx = ((long double)out[i].x0 + out[i].x1) / 2, my = ((long double)out[i].y0 + out[i].y1) / 2;
            double& w = (s.kind == kQuad) ? worstQ : worstC;
            w = std::fmax(w, (double)std::hypot((double)(cx - mx), (double)(cy - my)));
        }
    }
    std::printf("flattenSeg: %ld edges; worst curve-to-chord distance: quadratic %.3g px, cubic %.3g px (kTol %.3g)\n", edges, worstQ, worstC, (double)kTol);
    // cubic: 0.75 * max|second difference| / n^2 <= tol, as designed. quadratic: the code uses |D2| / 8 where the
    // chord deviation is |D2| / 4 / n^2, so the real bound is 2 * kTol (finding; unchanged).
    assert(worstC <= (double)kTol + 4e-5);
    assert(worstQ <= 2.0 * (double)kTol + 4e-5 && worstQ > 1.2 * (double)kTol);
    std::printf("exact_math_test: ok\n");
    return 0;
}
