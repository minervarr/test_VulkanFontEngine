// glyph_cells.hh — shared by the T11/T12 tools: turns code points into curve
// lists (font units and Sharp's 26.6) and into cells for any matrix. Header-only,
// tools only (not product code).
#pragma once

#include "exact_cov.hh"
#include "glyph_outline.hh"
#include "outline_walk.hh"
#include "sfnt.hh"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace vfe::proto {

using Cell = exact::Cell;

// ── Glyph geometry ──────────────────────────────────────────────────────────

struct Glyph {
  uint32_t cp = 0, gid = 0;
  std::vector<exact::Seg> unitSegs;    // font units
  std::vector<exact::Seg> sharpSegs;   // 26.6 at the test size (Sharp's own input)
  int32_t sx0 = 0, sy1 = 0;            // 26.6 grid-fitted cell origin (left, top) of the Sharp cell
  int sw = 0, sh = 0;                  // Sharp cell size
  float ux0 = 0, uy0 = 0, ux1 = 0, uy1 = 0;  // control box, font units
};

struct SegSink {
  std::vector<exact::Seg>* out;
  float cx = 0, cy = 0, sx = 0, sy = 0;
  bool open = false;
  void line(float x, float y) {
    exact::Seg s; s.kind = exact::kLine;
    s.p[0][0] = cx; s.p[0][1] = cy; s.p[1][0] = x; s.p[1][1] = y;
    out->push_back(s); cx = x; cy = y;
  }
  void close() { if (open && (cx != sx || cy != sy)) line(sx, sy); open = false; }
  void moveTo(int32_t x, int32_t y) { close(); cx = sx = (float)x; cy = sy = (float)y; open = true; }
  void lineTo(int32_t x, int32_t y) { line((float)x, (float)y); }
  void conicTo(int32_t qx, int32_t qy, int32_t x, int32_t y) {
    exact::Seg s; s.kind = exact::kQuad;
    s.p[0][0] = cx; s.p[0][1] = cy; s.p[1][0] = (float)qx; s.p[1][1] = (float)qy;
    s.p[2][0] = (float)x; s.p[2][1] = (float)y;
    out->push_back(s); cx = (float)x; cy = (float)y;
  }
  void cubicTo(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t x, int32_t y) {
    exact::Seg s; s.kind = exact::kCubic;
    s.p[0][0] = cx; s.p[0][1] = cy; s.p[1][0] = (float)ax; s.p[1][1] = (float)ay;
    s.p[2][0] = (float)bx; s.p[2][1] = (float)by; s.p[3][0] = (float)x; s.p[3][1] = (float)y;
    out->push_back(s); cx = (float)x; cy = (float)y;
  }
};

inline bool segsFrom(const sfnt::Outline& ol, std::vector<exact::Seg>& out) {
  out.clear();
  SegSink k{&out};
  if (!walkOutline(ol, k)) return false;
  k.close();
  return true;
}

inline bool buildGlyph(const sfnt::Font& font, uint32_t cp, int sizePx, Glyph& g) {
  g = Glyph{};
  g.cp = cp;
  g.gid = font.glyphForCodepoint(cp);
  if (!g.gid) return false;
  sfnt::Outline u, sc;
  if (!sfnt::loadOutline(font, g.gid, u, nullptr)) return false;
  if (u.points.empty()) return false;
  if (!sfnt::loadOutline(font, g.gid, sc, nullptr, sfnt::Scale::forPpem((uint32_t)sizePx, font.unitsPerEm()))) return false;
  if (!segsFrom(u, g.unitSegs) || !segsFrom(sc, g.sharpSegs)) return false;
  int32_t bx0 = sc.points[0].x, by0 = sc.points[0].y, bx1 = bx0, by1 = by0;
  for (const auto& p : sc.points) {
    bx0 = std::min(bx0, p.x); bx1 = std::max(bx1, p.x);
    by0 = std::min(by0, p.y); by1 = std::max(by1, p.y);
  }
  g.sx0 = bx0 & ~63;
  const int32_t yMin = by0 & ~63;
  g.sy1 = (by1 + 63) & ~63;
  g.sw = (((bx1 + 63) & ~63) - g.sx0) >> 6;
  g.sh = (g.sy1 - yMin) >> 6;
  g.ux0 = (float)u.points[0].x; g.ux1 = g.ux0; g.uy0 = (float)u.points[0].y; g.uy1 = g.uy0;
  for (const auto& p : u.points) {
    g.ux0 = std::min(g.ux0, (float)p.x); g.ux1 = std::max(g.ux1, (float)p.x);
    g.uy0 = std::min(g.uy0, (float)p.y); g.uy1 = std::max(g.uy1, (float)p.y);
  }
  return g.sw > 0 && g.sh > 0;
}

// Matrix = rotate by `rad` then scale by S (units -> px), y flipped, plus a
// pixel translation; the cell is the grid-fitted box of the transformed control
// box, translation adjusted so the box starts at 0.
inline Cell cellFor(const Glyph& g, double S, double rad, double fracX, double fracY) {
  const double ca = std::cos(rad), sa = std::sin(rad);
  exact::Xf m;
  m.a = float(S * ca);  m.c = float(-S * sa);   // x' = S(cos x - sin y)
  m.b = float(-S * sa); m.d = float(-S * ca);   // y' (down) = -S(sin x + cos y)
  double mnx = 1e30, mxx = -1e30, mny = 1e30, mxy = -1e30;
  const double xs[2] = {g.ux0, g.ux1}, ys[2] = {g.uy0, g.uy1};
  for (double x : xs) for (double y : ys) {
    const double X = m.a * x + m.c * y + fracX, Y = m.b * x + m.d * y + fracY;
    mnx = std::min(mnx, X); mxx = std::max(mxx, X); mny = std::min(mny, Y); mxy = std::max(mxy, Y);
  }
  const double fx = std::floor(mnx), fy = std::floor(mny);
  Cell c;
  c.segs = &g.unitSegs;
  c.xf = m;
  c.xf.tx = float(fracX - fx);
  c.xf.ty = float(fracY - fy);
  c.w = (int)(std::ceil(mxx) - fx);
  c.h = (int)(std::ceil(mxy) - fy);
  return c;
}

// Sharp's own cell: 26.6 points, matrix that reproduces its coordinates exactly.
inline Cell sharpCell(const Glyph& g) {
  Cell c;
  c.segs = &g.sharpSegs;
  c.xf.a = 1.0f / 64.0f; c.xf.d = -1.0f / 64.0f;
  c.xf.tx = -(float)g.sx0 / 64.0f;
  c.xf.ty = (float)g.sy1 / 64.0f;
  c.w = g.sw; c.h = g.sh;
  return c;
}

inline std::vector<uint32_t> utf8cps(const std::string& s) {
  std::vector<uint32_t> out;
  for (size_t i = 0; i < s.size();) {
    uint8_t c = (uint8_t)s[i]; uint32_t cp; int n;
    if (c < 0x80) { cp = c; n = 1; } else if ((c >> 5) == 6) { cp = c & 31; n = 2; } else if ((c >> 4) == 14) { cp = c & 15; n = 3; } else { cp = c & 7; n = 4; }
    for (int k = 1; k < n && i + k < s.size(); ++k) cp = (cp << 6) | ((uint8_t)s[i + k] & 63);
    out.push_back(cp); i += n;
  }
  return out;
}


}  // namespace vfe::proto
