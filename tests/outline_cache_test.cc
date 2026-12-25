// outline_cache_test — the glyph-outline cache that Exact text is built on.
// Same convention as glyph_raster_test: plain assert(), #undef NDEBUG so the
// checks survive an optimized build, fonts directory as argv[1], exit 77 when
// the assets are missing. Links outline_cache.cc + FreeType and nothing else.
//
// Asserted:
//   - a second lookup of the same (face, glyph) is a cache hit and makes NO
//     FreeType call (counted by OutlineCache::Stats::ftLoads);
//   - the transformed bounding box of 'H' under a 90-degree rotation equals
//     the rotated box, pen position included;
//   - advances match FreeType's own, in em.

#undef NDEBUG
#include <cassert>

#include "outline_cache.hh"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> readFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return {};
  const std::streamsize n = f.tellg();
  f.seekg(0);
  std::vector<uint8_t> buf(static_cast<size_t>(n));
  f.read(reinterpret_cast<char*>(buf.data()), n);
  return buf;
}

bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

}  // namespace

int main(int argc, char** argv) {
  const std::string dir = argc > 1 ? argv[1] : "assets/fonts";
  const std::string path = dir + "/newcomputermodern/NewCM10-Regular.otf";
  const std::vector<uint8_t> bytes = readFile(path);
  if (bytes.empty()) {
    std::fprintf(stderr, "outline_cache_test: cannot read %s\n", path.c_str());
    return 77;
  }

  vfe::OutlineCache cache;
  const vfe::FaceId face = cache.addFace(bytes.data(), bytes.size());
  assert(face != vfe::kNoFace);
  assert(cache.addFace(nullptr, 0) == vfe::kNoFace);
  assert(cache.unitsPerEm(face) > 0);

  const uint32_t gidH = cache.glyphIndex(face, 'H');
  assert(gidH != 0);

  // ── cache hit: no FreeType call on the second lookup ─────────────────────
  assert(cache.stats().ftLoads == 0);
  const vfe::GlyphContours* h1 = cache.get(face, gidH);
  assert(h1 && !h1->empty());
  assert(cache.stats().ftLoads == 1 && cache.stats().misses == 1);
  const vfe::GlyphContours* h2 = cache.get(face, gidH);
  assert(h2 == h1);                       // the very same entry
  assert(cache.stats().ftLoads == 1);     // still one load
  assert(cache.stats().hits == 1);
  std::vector<vfe::CurveSeg> tmp;
  assert(cache.transform(face, gidH, vfe::Affine2::textMatrix(20.f), 5, 5, tmp));
  assert(cache.transform(face, gidH, vfe::Affine2::textMatrix(40.f), 9, 9, tmp));
  assert(cache.stats().ftLoads == 1);     // transforms never touch FreeType
  assert(cache.get(face, 0xFFFFFF) == nullptr);   // invalid glyph id
  assert(cache.get(vfe::kNoFace, gidH) == nullptr);

  // ── independent reference: FreeType's own box and advance ────────────────
  FT_Library lib; FT_Face ft;
  assert(!FT_Init_FreeType(&lib));
  assert(!FT_New_Memory_Face(lib, bytes.data(), (FT_Long)bytes.size(), 0, &ft));
  const float upem = (float)ft->units_per_EM;
  assert((uint32_t)ft->units_per_EM == cache.unitsPerEm(face));
  assert(!FT_Load_Glyph(ft, gidH, FT_LOAD_NO_SCALE));
  FT_BBox cbox;
  FT_Outline_Get_CBox(&ft->glyph->outline, &cbox);
  const float bx0 = cbox.xMin / upem, bx1 = cbox.xMax / upem;
  const float by0 = cbox.yMin / upem, by1 = cbox.yMax / upem;
  assert(near(h1->xMin, bx0) && near(h1->xMax, bx1));
  assert(near(h1->yMin, by0) && near(h1->yMax, by1));

  // ── 90-degree rotation: transformed box == rotated box ───────────────────
  // x' = a x + c y + tx, y' = b x + d y + ty with a=0,b=1,c=-1,d=0 maps
  // (x,y) -> (-y, x); size 100 px/em, pen at (30, 70).
  vfe::Affine2 rot;
  rot.a = 0; rot.b = 100; rot.c = -100; rot.d = 0;
  std::vector<vfe::CurveSeg> curves;
  assert(cache.transform(face, gidH, rot, 30.f, 70.f, curves));
  assert(!curves.empty());
  float x0, y0, x1, y1;
  assert(vfe::OutlineCache::bounds(curves, x0, y0, x1, y1));
  assert(near(x0, 30.f - 100.f * by1, 1e-2f));
  assert(near(x1, 30.f - 100.f * by0, 1e-2f));
  assert(near(y0, 70.f + 100.f * bx0, 1e-2f));
  assert(near(y1, 70.f + 100.f * bx1, 1e-2f));
  // The extents exchanged: the rotated width is the upright height.
  assert(near(x1 - x0, 100.f * (by1 - by0), 1e-2f));
  assert(near(y1 - y0, 100.f * (bx1 - bx0), 1e-2f));
  // Every contour is closed: each segment starts where the previous one ended.
  for (size_t i = 1; i < curves.size(); ++i) {
    if (curves[i].contour != curves[i - 1].contour) continue;
    const auto& prev = curves[i - 1];
    const int n = prev.kind == vfe::OutlineSegKind::Line ? 1
                : prev.kind == vfe::OutlineSegKind::Quad ? 2 : 3;
    assert(near(curves[i].p0.x, prev.p[n - 1].x) && near(curves[i].p0.y, prev.p[n - 1].y));
  }

  // The upright, y-flipped matrix: baseline at pen y, ink above it (smaller y).
  curves.clear();
  assert(cache.transform(face, gidH, vfe::Affine2::textMatrix(100.f), 10.f, 200.f, curves));
  assert(vfe::OutlineCache::bounds(curves, x0, y0, x1, y1));
  assert(near(x0, 10.f + 100.f * bx0, 1e-2f) && near(x1, 10.f + 100.f * bx1, 1e-2f));
  assert(near(y0, 200.f - 100.f * by1, 1e-2f) && near(y1, 200.f - 100.f * by0, 1e-2f));

  // ── advances match FreeType's, glyph by glyph ────────────────────────────
  const uint32_t cps[] = {'H', 'a', 'W', 'i', ' ', '0', 'g', 0x00E9, 0x03C0};
  for (uint32_t cp : cps) {
    const uint32_t gid = cache.glyphIndex(face, cp);
    assert(gid == FT_Get_Char_Index(ft, cp));
    if (gid == 0) continue;
    assert(!FT_Load_Glyph(ft, gid, FT_LOAD_NO_SCALE));
    const float want = (float)ft->glyph->metrics.horiAdvance / upem;
    assert(near(cache.advance(face, gid), want));
    assert(want > 0.0f);
  }
  // Kerning (GPOS): the same pairs RasterFont uses. "AV" is -0.111 em in
  // New Computer Modern (see gpos_kern.hh); an unkerned pair and an unknown face
  // are 0. The table is parsed once, on the first call.
  assert(near(cache.kernEm(face, 'A', 'V'), -0.111f, 5e-3f));
  assert(cache.kernEm(face, 'H', 'H') == 0.0f);
  assert(cache.kernEm(face, 0, 'V') == 0.0f);
  assert(cache.kernEm(vfe::kNoFace, 'A', 'V') == 0.0f);
  // Whitespace: a real entry, a real advance, no ink.
  const vfe::GlyphContours* sp = cache.get(face, cache.glyphIndex(face, ' '));
  assert(sp && sp->empty() && sp->advance > 0.0f);

  FT_Done_Face(ft);
  FT_Done_FreeType(lib);
  std::printf("outline_cache_test: ok\n");
  return 0;
}
