// outline_compare_test — T7: the first-party glyph outlines (glyf/loca and CFF)
// against FreeType, POINT FOR POINT, on every glyph of every font found under
// argv[1]. FreeType is the oracle (FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING, so
// coordinates are font units and nothing is hinted).
//
// Compared per glyph: contour count, contour end indices, point count, every
// x and y, and every on/off/cubic tag. A glyph FreeType refuses must be
// refused by us too; a glyph we refuse that FreeType loads is a mismatch.
//
// Optional argv[2]: stop after that many glyphs per font (quick runs).
// Links sfnt.cc + glyph_outline.cc + cff_outline.cc + FreeType. Exit: 0 ok,
// 1 mismatch, 77 no fonts.

#undef NDEBUG
#include <cassert>

#include "outline_cmp.hh"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace vfe::sfnt;

namespace {

std::vector<uint8_t> readFile(const fs::path& p) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return {};
  const std::streamsize n = f.tellg();
  f.seekg(0);
  std::vector<uint8_t> b(static_cast<size_t>(n));
  f.read(reinterpret_cast<char*>(b.data()), n);
  return b;
}

long g_glyphs = 0, g_bad = 0, g_bothFail = 0, g_points = 0;

}  // namespace

int main(int argc, char** argv) {
  const fs::path root = argc > 1 ? argv[1] : "assets/fonts";
  const long maxGlyphs = argc > 2 ? std::atol(argv[2]) : -1;
  // argv[3]: pixel size (0 = unscaled), argv[4]: glyph stride (every Nth glyph)
  const uint32_t ppem = argc > 3 ? uint32_t(std::atol(argv[3])) : 0;
  const uint32_t stride = argc > 4 ? uint32_t(std::max<long>(1, std::atol(argv[4]))) : 1;
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file()) continue;
    std::string e = it->path().extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (e == ".otf" || e == ".ttf") files.push_back(it->path());
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) {
    std::printf("outline_compare_test: no fonts under %s (skipped)\n", root.string().c_str());
    return 77;
  }

  FT_Library lib;
  assert(!FT_Init_FreeType(&lib));
  for (const auto& path : files) {
    const auto bytes = readFile(path);
    const std::string name = path.filename().string();
    FT_Face face;
    if (FT_New_Memory_Face(lib, bytes.data(), FT_Long(bytes.size()), 0, &face)) continue;
    Font font;
    std::string err;
    if (!Font::parse(bytes.data(), bytes.size(), 0, font, &err)) {
      std::printf("MISMATCH %s: cannot parse: %s\n", name.c_str(), err.c_str());
      ++g_bad;
      FT_Done_Face(face);
      continue;
    }
    long bad = 0, fontGlyphs = 0;
    Outline mine;
    const uint32_t n = font.numGlyphs();
    if (ppem && FT_Set_Pixel_Sizes(face, 0, ppem)) { FT_Done_Face(face); continue; }
    for (uint32_t g = 0; g < n; g += stride) {
      if (maxGlyphs >= 0 && fontGlyphs >= maxGlyphs) break;
      ++fontGlyphs;
      std::string why;
      const outlinecmp::Result r = outlinecmp::compareGlyph(face, font, g, mine, why, ppem);
      if (r == outlinecmp::Result::BothRefuse) ++g_bothFail;
      else if (r == outlinecmp::Result::Different) {
        ++bad;
        if (bad <= 5) std::printf("MISMATCH %s glyph %u: %s\n", name.c_str(), g, why.c_str());
      } else if (r == outlinecmp::Result::Same) g_points += long(mine.points.size());
    }
    g_glyphs += fontGlyphs;
    g_bad += bad;
    std::printf("%s %-40s glyphs=%-6ld mismatches=%ld\n", bad ? "BAD " : "ok  ", name.c_str(),
                fontGlyphs, bad);
    FT_Done_Face(face);
  }
  FT_Done_FreeType(lib);
  std::printf("outline_compare_test: %zu fonts, %ld glyphs, %ld points compared, %ld refused by both, %ld mismatches\n",
              files.size(), g_glyphs, g_points, g_bothFail, g_bad);
  return g_bad ? 1 : 0;
}
