// ref_cov.hh — the double-precision coverage REFERENCE (T18). Test/measurement
// code, not product. First party: no FreeType.
//
// What it computes: for a set of curves (any affine matrix over font units or
// pixels) the exact area coverage of every pixel of a w x h cell, in double,
// unquantized, in [0, 255]. The curves are NOT flattened to Sharp's tolerance:
// each is split into n equal pieces with n chosen so the chord never strays more
// than `tol` px from the curve (default 1/4096 px; T18 passes 2^-16; the effect on one pixel's
// coverage is below 0.004/255). Declared: this is a subdivision to a tolerance
// 2^-16 px, not the closed-form integral of the Bezier area; at that tolerance the
// two agree far below one level of an 8-bit coverage. The self-tests in
// tools/fidelity check it against shapes whose area is known in closed form.
#pragma once

#include "exact_cov.hh"

#include <algorithm>
#include <cmath>
#include <vector>

namespace vfe::proto {

struct DEdge { double x0, y0, x1, y1; };

inline void dAccumulate(std::vector<double>& acc, int w, int h, const DEdge& e) {
  if (e.y0 == e.y1) return;
  double p0x = e.x0, p0y = e.y0, p1x = e.x1, p1y = e.y1, dir = 1.0;
  if (p0y > p1y) { std::swap(p0x, p1x); std::swap(p0y, p1y); dir = -1.0; }
  const int stride = w + 1;
  const double dxdy = (p1x - p0x) / (p1y - p0y);
  int yi = (int)std::floor(p0y);
  const int yEnd = (int)std::ceil(p1y);
  double x = p0x;
  if (yi < 0) { x += dxdy * (0.0 - p0y); yi = 0; }
  for (; yi < h && yi < yEnd; ++yi) {
    const double top = yi, bot = top + 1.0;
    const double st = std::max(p0y, top), sb = std::min(p1y, bot);
    const double dy = sb - st;
    if (dy <= 0.0) continue;
    const double xn = x + dxdy * dy, d = dy * dir;
    double x0 = std::min(x, xn), x1 = std::max(x, xn);
    x0 = std::min(std::max(x0, 0.0), (double)w); x1 = std::min(std::max(x1, 0.0), (double)w);
    const double x0f = std::floor(x0), x1c = std::ceil(x1);
    int x0i = std::max((int)x0f, 0), x1i = std::min((int)x1c, w);
    double* row = acc.data() + (size_t)yi * stride;
    auto add = [&](int xi, double v) { if (xi >= 0 && xi <= w) row[xi] += v; };
    if (x1i <= x0i + 1) {
      const double xmf = 0.5 * (x + xn) - x0f;
      add(x0i, d - d * xmf); add(x0i + 1, d * xmf);
    } else {
      const double s = 1.0 / (x1 - x0), x0fr = x0 - x0f;
      const double a0 = 0.5 * s * (1 - x0fr) * (1 - x0fr);
      const double x1fr = x1 - x1c + 1.0, am = 0.5 * s * x1fr * x1fr;
      add(x0i, d * a0);
      if (x1i == x0i + 2) add(x0i + 1, d * (1 - a0 - am));
      else {
        const double a1 = s * (1.5 - x0fr);
        add(x0i + 1, d * (a1 - a0));
        for (int xi = x0i + 2; xi < x1i - 1; ++xi) add(xi, d * s);
        const double a2 = a1 + (double)(x1i - x0i - 3) * s;
        add(x1i - 1, d * (1 - a2 - am));
      }
      add(x1i, d * am);
    }
    x = xn;
  }
}

struct DXf { double a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0; };

inline void dFlatten(const exact::Seg& s, const DXf& m, std::vector<DEdge>& out, double tol) {
  double X[4], Y[4];
  const int np = s.kind == exact::kLine ? 2 : (s.kind == exact::kQuad ? 3 : 4);
  for (int i = 0; i < np; ++i) {
    X[i] = m.a * (double)s.p[i][0] + m.c * (double)s.p[i][1] + m.tx;
    Y[i] = m.b * (double)s.p[i][0] + m.d * (double)s.p[i][1] + m.ty;
  }
  if (s.kind == exact::kLine) { out.push_back({X[0], Y[0], X[1], Y[1]}); return; }
  double dev;
  if (s.kind == exact::kQuad)
    dev = 0.125 * std::hypot(X[0] - 2 * X[1] + X[2], Y[0] - 2 * Y[1] + Y[2]);
  else
    dev = 0.75 * std::max(std::hypot(X[0] - 2 * X[1] + X[2], Y[0] - 2 * Y[1] + Y[2]),
                          std::hypot(X[1] - 2 * X[2] + X[3], Y[1] - 2 * Y[2] + Y[3]));
  int n = dev <= 0 ? 1 : (int)std::ceil(std::sqrt(dev / tol));
  n = std::max(1, std::min(n, 1 << 15));
  double px = X[0], py = Y[0];
  for (int i = 1; i <= n; ++i) {
    const double t = (double)i / n, u = 1 - t;
    double nx, ny;
    if (s.kind == exact::kQuad) {
      nx = u * u * X[0] + 2 * u * t * X[1] + t * t * X[2];
      ny = u * u * Y[0] + 2 * u * t * Y[1] + t * t * Y[2];
    } else {
      nx = u*u*u*X[0] + 3*u*u*t*X[1] + 3*u*t*t*X[2] + t*t*t*X[3];
      ny = u*u*u*Y[0] + 3*u*u*t*Y[1] + 3*u*t*t*Y[2] + t*t*t*Y[3];
    }
    out.push_back({px, py, nx, ny});
    px = nx; py = ny;
  }
}

// Coverage in [0,255] as double (unrounded).
// Coverage of `segs` under the double-precision matrix `m` in a w x h cell.
inline void refCoverageD(const std::vector<exact::Seg>& segs, const DXf& m, int w, int h,
                         std::vector<double>& cov, double tol) {
  std::vector<DEdge> edges;
  for (const exact::Seg& s : segs) dFlatten(s, m, edges, tol);
  std::vector<double> acc((size_t)(w + 1) * h, 0.0);
  for (const DEdge& e : edges) dAccumulate(acc, w, h, e);
  cov.assign((size_t)w * h, 0.0);
  for (int y = 0; y < h; ++y) {
    double sum = 0;
    for (int x = 0; x < w; ++x) {
      sum += acc[(size_t)y * (w + 1) + x];
      cov[(size_t)y * w + x] = std::min(std::fabs(sum), 1.0) * 255.0;
    }
  }
}

inline void refCoverage(const exact::Cell& c, std::vector<double>& cov, double tol = 1.0 / 4096.0) {
  DXf m{c.xf.a, c.xf.b, c.xf.c, c.xf.d, c.xf.tx, c.xf.ty};
  refCoverageD(*c.segs, m, c.w, c.h, cov, tol);
}

// Coverage under the NONZERO WINDING rule by sub-scanlines: for each of `rows` sub-scanlines per
// pixel row, the exact horizontal extent of the region with non-zero winding is added to the
// pixels it touches. Unlike the signed-area accumulation (areas of overlapping contours add or
// cancel), this is the union a designer means when two contours overlap. Error: the sampling in y,
// about (1/rows)^2 of an edge slope per pixel; with rows = 128 below 0.1/255 in these shapes.
// Used only to MEASURE what the area rule gets wrong on overlaps (T21), not as the main reference.
inline void refCoverageNZ(const std::vector<exact::Seg>& segs, const DXf& m, int w, int h,
                          std::vector<double>& cov, double tol, int rows = 128) {
  std::vector<DEdge> edges;
  for (const exact::Seg& s : segs) dFlatten(s, m, edges, tol);
  cov.assign((size_t)w * h, 0.0);
  struct X { double x; int dir; };
  std::vector<std::vector<X>> sub((size_t)h * rows);
  for (const DEdge& e : edges) {
    if (e.y0 == e.y1) continue;
    double x0 = e.x0, y0 = e.y0, x1 = e.x1, y1 = e.y1; int dir = 1;
    if (y0 > y1) { std::swap(x0, x1); std::swap(y0, y1); dir = -1; }
    const double dxdy = (x1 - x0) / (y1 - y0);
    // sub-scanline k has centre (k + 0.5) / rows
    int k0 = (int)std::ceil(y0 * rows - 0.5), k1 = (int)std::ceil(y1 * rows - 0.5);  // [k0, k1)
    k0 = std::max(k0, 0); k1 = std::min(k1, h * rows);
    for (int k = k0; k < k1; ++k) sub[k].push_back({x0 + dxdy * (((k + 0.5) / rows) - y0), dir});
  }
  for (int k = 0; k < h * rows; ++k) {
    auto& v = sub[k];
    if (v.empty()) continue;
    std::sort(v.begin(), v.end(), [](const X& a, const X& b) { return a.x < b.x; });
    const int y = k / rows; int wind = 0;
    for (size_t i = 0; i + 1 < v.size(); ++i) {
      wind += v[i].dir;
      if (wind == 0) continue;
      double xa = std::max(0.0, v[i].x), xb = std::min((double)w, v[i + 1].x);
      if (xb <= xa) continue;
      for (int px = (int)xa; px < w && px < xb; ++px)
        cov[(size_t)y * w + px] += (std::min(xb, px + 1.0) - std::max(xa, (double)px)) / rows * 255.0;
    }
  }
}

}  // namespace vfe::proto
