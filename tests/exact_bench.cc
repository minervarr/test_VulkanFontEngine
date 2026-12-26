// SPDX-License-Identifier: AGPL-3.0-only
// exact_bench -- not a ctest. Time of vfe::exact::rasterize on synthetic glyph-like cells, split into its phases.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
#include "area_raster_reference.hh"
#include "exact_cov.hh"
using namespace vfe::exact;
template <class F> static double best_us(F f, int reps) {
    double best = 1e30;
    for (int r = 0; r < 9; ++r) { auto t0 = std::chrono::steady_clock::now(); for (int i = 0; i < reps; ++i) f(); auto t1 = std::chrono::steady_clock::now(); best = std::min(best, std::chrono::duration<double, std::micro>(t1 - t0).count() / reps); }
    return best;
}
// an 'O'-like glyph: two contours of 8 quadratic or cubic arcs each (outer clockwise, inner counter-clockwise)
static std::vector<Seg> glyph(bool cubic, float R) {
    std::vector<Seg> v;
    for (int c = 0; c < 2; ++c) {
        const float r = c ? R * 0.55f : R, dir = c ? -1.0f : 1.0f;
        for (int k = 0; k < 8; ++k) {
            const float a0 = dir * k * 0.785398f, a1 = dir * (k + 1) * 0.785398f;
            Seg s; s.kind = cubic ? kCubic : kQuad;
            const float x0 = r * std::cos(a0), y0 = r * std::sin(a0), x1 = r * std::cos(a1), y1 = r * std::sin(a1);
            s.p[0][0] = x0; s.p[0][1] = y0;
            if (cubic) { const float q = 0.2652f * r * dir; s.p[1][0] = x0 - q * std::sin(a0) / dir; s.p[1][1] = y0 + q * std::cos(a0) / dir; s.p[2][0] = x1 + q * std::sin(a1) / dir; s.p[2][1] = y1 - q * std::cos(a1) / dir; s.p[3][0] = x1; s.p[3][1] = y1; }
            else { const float m = 0.5f * (a0 + a1), rr = r / std::cos(0.392699f); s.p[1][0] = rr * std::cos(m); s.p[1][1] = rr * std::sin(m); s.p[2][0] = x1; s.p[2][1] = y1; }
            v.push_back(s);
        }
    }
    return v;
}
// wide, shallow strokes (italic serifs, underlines, slanted bars): edges that cross many columns per row
static void shallow() {
    for (int px : {32, 64, 128, 256}) {
        std::mt19937 rng(7);
        std::vector<vfe::AreaEdge> e; std::vector<vfe_ref::AreaEdge> r;
        for (int i = 0; i < 24; ++i) {
            const float y = (float)(rng() % (px - 2)) + 0.3f, x0 = (float)(rng() % (px / 4)), x1 = px - 1 - (float)(rng() % (px / 4));
            const float dy = (float)(rng() % 100) / 100.0f * 0.8f;
            e.push_back({x0, y, x1, y + dy}); e.push_back({x1, y + dy, x1, y + 2.0f}); e.push_back({x1, y + 2.0f, x0, y + 2.0f - dy}); e.push_back({x0, y + 2.0f - dy, x0, y});
            for (const auto& q : {e[e.size() - 4], e[e.size() - 3], e[e.size() - 2], e[e.size() - 1]}) r.push_back({q.x0, q.y0, q.x1, q.y1});
        }
        std::vector<uint8_t> cov; std::vector<int32_t> acc;
        const int reps = px <= 64 ? 400 : 100;
        const double a = best_us([&] { vfe_ref::areaRasterize(r, px, px, cov, acc); asm volatile("" ::"r"(cov.data()) : "memory"); }, reps);
        const double b = best_us([&] { vfe::areaRasterize(e, px, px, cov, acc); asm volatile("" ::"r"(cov.data()) : "memory"); }, reps);
        std::printf("shallow strokes %3d px  original %8.2f us   live %8.2f us   x%.2f\n", px, a, b, a / b);
    }
}
int main() {
    shallow();
    for (int px : {16, 32, 64, 128}) {
        for (bool cubic : {false, true}) {
            const auto segs = glyph(cubic, px * 0.45f);
            Xf m; m.tx = px * 0.5f; m.ty = px * 0.5f;
            std::vector<uint8_t> cov; std::vector<int32_t> acc; std::vector<vfe::AreaEdge> scratch;
            const int reps = px <= 32 ? 400 : 100;
            const double total = best_us([&] { rasterize(segs, m, px, px, cov, acc, scratch); asm volatile("" ::"r"(cov.data()) : "memory"); }, reps);
            const double flat = best_us([&] { scratch.clear(); for (const Seg& s : segs) flattenSeg(s, m, scratch); asm volatile("" ::"r"(scratch.data()) : "memory"); }, reps);
            std::vector<uint32_t> starts; scratch.clear();
            for (const Seg& s : segs) { starts.push_back((uint32_t)scratch.size()); flattenSeg(s, m, scratch); }
            std::vector<vfe::AreaEdge> merged;
            const float pad = (float)(vfe::kUnionCoarseStride * vfe::kUnionCoarseStride + 1) * (float)kTol + 1e-3f;
            bool uni = false;
            const double un = best_us([&] { merged.clear(); uni = vfe::areaUnionEdges(scratch, starts, pad, merged); asm volatile("" ::"r"(merged.data()) : "memory"); }, reps);
            std::vector<vfe_ref::AreaEdge> rr; for (const auto& q : scratch) rr.push_back({q.x0, q.y0, q.x1, q.y1});
            const double rasOld = best_us([&] { vfe_ref::areaRasterize(rr, px, px, cov, acc); asm volatile("" ::"r"(cov.data()) : "memory"); }, reps);
            const double ras = best_us([&] { vfe::areaRasterize(scratch, px, px, cov, acc); asm volatile("" ::"r"(cov.data()) : "memory"); }, reps);
            std::printf("      union %.2f us (%s)  areaRasterize original %.2f us  live %.2f us  x%.2f\n", un, uni ? "ran" : "no overlap", rasOld, ras, rasOld / ras);
            std::printf("%3d px %-5s  rasterize %8.2f us   flatten only %7.2f us (%.0f%%)   edges %zu\n", px, cubic ? "cubic" : "quad", total, flat, 100 * flat / total, scratch.size());
        }
    }
}
