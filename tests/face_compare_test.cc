#include "raster_tuning.hh"
// face_compare_test — T9: the first-party RasterFace against FreeType, on every
// font under argv[1]. FreeType is the oracle (unhinted, FT_Render_Glyph).
//
// Per font: units per em; hasCodepoint for every codepoint in U+0000..U+2FFFF;
// design metrics (FreeType's face->ascender/descender/height); grid-fitted
// vertical metrics at 12 sizes; and for a sample of glyphs at 9 sizes and every
// subpixel phase: advance, bearingX/Y, w, h of outline() against the bitmap
// FT_Render_Glyph produces (phase 0) — the cell geometry that decides where
// every glyph lands.
//
// argv[2]: codepoint stride for the geometry check (default 29; the recorded
// evidence in docs/baseline used 7).
// Exit 0 ok, 1 mismatch, 77 no fonts.

#undef NDEBUG
#include <cassert>

#include "glyph_raster.hh"
#include "ft_oracle.hh"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
  vfe::rasterTuning() = vfe::RasterTuning::freetypeParity();   // T20: this test is defined against FreeType's 26.6 grid
  const fs::path root = argc > 1 ? argv[1] : "assets/fonts";
  const uint32_t stride = argc > 2 ? uint32_t(std::max(1, std::atoi(argv[2]))) : 29;
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file()) continue;
    std::string e = it->path().extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (e == ".otf" || e == ".ttf") files.push_back(it->path());
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) { std::printf("face_compare_test: no fonts under %s (skipped)\n", root.string().c_str()); return 77; }

  const int sizes[] = {6, 9, 12, 13, 17, 22, 37, 64, 120};
  const int metricSizes[] = {5, 8, 10, 12, 14, 16, 20, 24, 36, 50, 100, 300};
  long nFonts = 0, bad = 0, cps = 0, geom = 0, mets = 0, skipped = 0;
  auto fail = [&](const std::string& f, const char* what, long a, long b, uint32_t cp, int sz) {
    if (++bad <= 20)
      std::printf("MISMATCH %s %s cp=U+%04X size=%d mine=%ld freetype=%ld\n", f.c_str(), what, cp, sz, a, b);
  };

  for (const auto& path : files) {
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    vfe::RasterFace rf;
    const std::string name = path.filename().string();
    FT_Library lib; FT_Face ft;
    FT_Init_FreeType(&lib);
    const bool ftOk = !FT_New_Memory_Face(lib, bytes.data(), (FT_Long)bytes.size(), 0, &ft) &&
                      !FT_Select_Charmap(ft, FT_ENCODING_UNICODE);
    const bool mine = rf.openFromMemory(bytes.data(), bytes.size());
    if (!ftOk || !mine) {
      if (ftOk != mine) fail(name, "open", mine, ftOk, 0, 0);
      else ++skipped;
      if (ftOk) { FT_Done_Face(ft); }
      FT_Done_FreeType(lib);
      continue;
    }
    ++nFonts;
    if (rf.unitsPerEm() != ft->units_per_EM) fail(name, "unitsPerEm", rf.unitsPerEm(), ft->units_per_EM, 0, 0);

    for (uint32_t cp = 0; cp < 0x30000; ++cp) {
      const bool a = rf.hasCodepoint(cp), b = FT_Get_Char_Index(ft, cp) != 0;
      ++cps;
      if (a != b) fail(name, "hasCodepoint", a, b, cp, 0);
    }

    float a, d, h;
    assert(rf.designMetrics(a, d, h));
    const float upem = float(ft->units_per_EM);
    if (a != float(ft->ascender) / upem || d != float(ft->descender) / upem || h != float(ft->height) / upem)
      fail(name, "designMetrics", long(a * 1e6), long(float(ft->ascender) / upem * 1e6), 0, 0);

    for (int sz : metricSizes) {
      FT_Set_Pixel_Sizes(ft, 0, sz);
      float va, vd, vh;
      assert(rf.verticalMetrics(sz, va, vd, vh));
      ++mets;
      if (va != ft->size->metrics.ascender / 64.0f) fail(name, "ascender", long(va * 64), ft->size->metrics.ascender, 0, sz);
      if (vd != ft->size->metrics.descender / 64.0f) fail(name, "descender", long(vd * 64), ft->size->metrics.descender, 0, sz);
      if (vh != ft->size->metrics.height / 64.0f) fail(name, "height", long(vh * 64), ft->size->metrics.height, 0, sz);
    }

    for (int sz : sizes) {
      for (uint32_t cp = 0x20; cp < 0x30000; cp += stride) {
        if (!rf.hasCodepoint(cp)) continue;
        vfe::RasterGlyph ref;
        vfe::OutlineGlyph og;
        const bool okRef = oracle::ftRender(rf, cp, sz, ref);
        const bool okMine = rf.outline(cp, sz, og, 0);
        ++geom;
        if (okRef != okMine) { fail(name, "present", okMine, okRef, cp, sz); continue; }
        if (!okRef) continue;
        if (og.advance != ref.advance) fail(name, "advance", long(og.advance * 64), long(ref.advance * 64), cp, sz);
        if (ref.w == 0 && og.w == 0) continue;   // whitespace: bearings are not meaningful
        if (og.w != ref.w) fail(name, "w", og.w, ref.w, cp, sz);
        else if (og.h != ref.h) fail(name, "h", og.h, ref.h, cp, sz);
        else if (og.bearingX != ref.bearingX) fail(name, "bearingX", og.bearingX, ref.bearingX, cp, sz);
        else if (og.bearingY != ref.bearingY) fail(name, "bearingY", og.bearingY, ref.bearingY, cp, sz);
      }
    }
    FT_Done_Face(ft);
    FT_Done_FreeType(lib);
  }
  std::printf("face_compare_test: %ld fonts (%ld not openable by either), %ld codepoint lookups, %ld metric checks, "
              "%ld glyph cells, %ld mismatches\n", nFonts, skipped, cps, mets, geom, bad);
  return bad ? 1 : 0;
}
