// area_union_test — the overlap union against closed-form answers.
//
// Shapes are axis-aligned rectangles with fractional sides, so the exact coverage of a pixel is a product of
// interval overlaps. Contours are given explicitly (edges in order), with the winding direction under test.
#include "area_union.hh"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using vfe::AreaEdge;

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { ++g_fail; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

struct Rect { double x0, y0, x1, y1; bool ccw; };

static void addRect(std::vector<AreaEdge>& e, std::vector<uint32_t>& starts, const Rect& r) {
  const float a = (float)r.x0, b = (float)r.y0, c = (float)r.x1, d = (float)r.y1;
  starts.push_back((uint32_t)e.size());
  if (r.ccw) { e.push_back({a, b, c, b}); starts.push_back((uint32_t)e.size()); e.push_back({c, b, c, d}); starts.push_back((uint32_t)e.size()); e.push_back({c, d, a, d}); starts.push_back((uint32_t)e.size()); e.push_back({a, d, a, b}); }
  else       { e.push_back({a, b, a, d}); starts.push_back((uint32_t)e.size()); e.push_back({a, d, c, d}); starts.push_back((uint32_t)e.size()); e.push_back({c, d, c, b}); starts.push_back((uint32_t)e.size()); e.push_back({c, b, a, b}); }
}

static double overlap1(double a0, double a1, double b0, double b1) { return std::max(0.0, std::min(a1, b1) - std::max(a0, b0)); }

// exact coverage (0..255) of pixel (px, py) for the nonzero union of the given rectangles. Two rectangles only
// (inclusion-exclusion with signed windings: a region is inside when its winding is not zero).
static double expectedNZ(const std::vector<Rect>& rs, int px, int py) {
  auto area = [&](const Rect& r) { return overlap1(r.x0, r.x1, px, px + 1) * overlap1(r.y0, r.y1, py, py + 1); };
  auto inter = [&](const Rect& a, const Rect& b) {
    return overlap1(std::max(a.x0, b.x0), std::min(a.x1, b.x1), px, px + 1) * overlap1(std::max(a.y0, b.y0), std::min(a.y1, b.y1), py, py + 1);
  };
  const double A = area(rs[0]), B = area(rs[1]), I = inter(rs[0], rs[1]);
  const int wa = rs[0].ccw ? 1 : -1, wb = rs[1].ccw ? 1 : -1;
  // winding of the overlap is wa + wb; non-zero unless the two cancel
  const double both = (wa + wb != 0) ? I : 0.0;
  return 255.0 * ((A - I) + (B - I) + both);
}

// expectUnion: 1 = must rewrite, 0 = must not, -1 = either is right (the result is checked either way)
static void run(const char* name, const std::vector<Rect>& rs, int expectUnion, bool useCoarse, int W, int H, bool informational = false) {
  std::vector<AreaEdge> edges; std::vector<uint32_t> starts;
  for (const Rect& r : rs) addRect(edges, starts, r);
  std::vector<AreaEdge> merged;
  const bool changed = vfe::areaUnionEdges(edges, useCoarse ? starts : std::vector<uint32_t>(), 0.04f, merged);
  CHECK(expectUnion < 0 || changed == (expectUnion != 0), "%s: union reported %d, expected %d", name, (int)changed, expectUnion);
  const std::vector<AreaEdge>& use = changed ? merged : edges;
  std::vector<uint8_t> cov; vfe::areaRasterize(use, W, H, cov);
  double worst = 0;
  for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
    worst = std::max(worst, std::fabs((double)cov[(size_t)y * W + x] - expectedNZ(rs, x, y)));
  std::printf("%-58s coarse=%d  union=%d  worst error %.3f /255\n", name, (int)useCoarse, (int)changed, worst);
  if (informational) { std::printf("    ^ KNOWN LIMIT, not asserted: a contour nested in another with the same winding and no crossing is not detected\n"); return; }
  CHECK(worst <= 1.0, "%s: worst error %.3f exceeds 1/255 (+ rounding)", name, worst);
}

int main() {
  for (int coarse = 0; coarse < 2; ++coarse) {
    run("two overlapping rectangles, same winding", {{1.25, 1.1, 6.5, 4.4, true}, {3.3, 2.7, 8.6, 7.2, true}}, 1, coarse, 10, 9);
    run("two overlapping rectangles, opposite winding (cancel)", {{1.25, 1.1, 6.5, 4.4, true}, {3.3, 2.7, 8.6, 7.2, false}}, 1, coarse, 10, 9);
    run("a plus sign (crossing at whole and fractional edges)", {{0.5, 3.25, 8.5, 5.75, true}, {3.75, 0.5, 5.25, 8.5, true}}, 1, coarse, 9, 9);
    run("rectangle inside another, same winding", {{1.0, 1.0, 8.0, 8.0, true}, {3.4, 3.1, 5.6, 6.7, true}}, 0, coarse, 9, 9);
    run("rectangles sharing a full side (touching, no gap)", {{0.0, 0.0, 3.5, 4.0, true}, {3.5, 0.0, 7.0, 4.0, true}}, -1, coarse, 8, 5);
    run("two separate rectangles", {{0.5, 0.5, 2.5, 2.5, true}, {4.25, 3.1, 6.6, 6.2, true}}, 0, coarse, 8, 8);
    run("nested same winding, inner edge 0.25 px inside the outer, same pixel", {{1.25, 1.0, 8.0, 8.0, true}, {1.5, 3.1, 5.6, 6.7, true}}, -1, coarse, 9, 9, true);
  }
  // a glyph without overlap must come back untouched
  {
    std::vector<AreaEdge> e; std::vector<uint32_t> s; addRect(e, s, {1, 1, 4, 5, true}); addRect(e, s, {6, 2, 9, 7, true});
    std::vector<AreaEdge> m; const bool c = vfe::areaUnionEdges(e, s, 0.04f, m);
    CHECK(!c && m.empty(), "separate shapes must not be rewritten");
  }
  if (g_fail) { std::printf("%d check(s) failed\n", g_fail); return 1; }
  std::printf("all checks passed\n");
  return 0;
}
