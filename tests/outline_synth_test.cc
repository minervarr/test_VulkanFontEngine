// outline_synth_test — T7: the paths the bundled fonts never exercise.
//
// The corpus of outline_compare_test is large but narrow: no scaled or rotated
// composite components, no USE_MY_METRICS, no seac, no flex1, no arithmetic
// operators (mutating those in the loader goes unnoticed there). So this test
// BUILDS fonts in memory — a TrueType font whose composites use every flag
// combination, and an OpenType-CFF font whose charstrings use the rarer
// operators — and compares every glyph with FreeType on the same bytes.
//
// Links sfnt.cc + glyph_outline.cc + cff_outline.cc + FreeType. Exit 0 / 1.

#undef NDEBUG
#include <cassert>

#include "outline_cmp.hh"
#include "synth_fonts.hh"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace vfe::sfnt;
using synth::Bytes;
using synth::buildTrueTypeFont;
using synth::buildCffFont;

namespace {

int check(FT_Library lib, const char* label, const Bytes& bytes) {
  FT_Face face;
  const FT_Error fe = FT_New_Memory_Face(lib, bytes.data(), FT_Long(bytes.size()), 0, &face);
  if (fe) { std::printf("FAIL %s: FreeType cannot open the synthetic font (error 0x%02X)\n", label, fe); return 1; }
  Font font;
  std::string err;
  if (!Font::parse(bytes.data(), bytes.size(), 0, font, &err)) {
    std::printf("FAIL %s: our parser refuses it: %s\n", label, err.c_str());
    FT_Done_Face(face);
    return 1;
  }
  int bad = 0, same = 0, both = 0, empty = 0;
  Outline mine;
  for (uint32_t g = 0; g < font.numGlyphs(); ++g) {
    std::string why;
    const auto r = outlinecmp::compareGlyph(face, font, g, mine, why);
    if (r == outlinecmp::Result::Different) { ++bad; std::printf("FAIL %s glyph %u: %s\n", label, g, why.c_str()); }
    else if (r == outlinecmp::Result::BothRefuse) { ++both; std::printf("  %s glyph %u refused by both\n", label, g); }
    else if (mine.points.empty()) ++empty;
    else ++same;
  }
  std::printf("%s %-10s glyphs=%u identical=%d empty=%d refused-by-both=%d mismatches=%d\n",
              bad ? "BAD " : "ok  ", label, font.numGlyphs(), same, empty, both, bad);
  FT_Done_Face(face);
  return bad;
}

}  // namespace

int main(int argc, char** argv) {
  // Optional: `--dump=<dir>` writes the synthetic fonts there for debugging. A
  // bare argument is IGNORED on purpose: CTest passes every engine test the
  // fonts directory, and treating it as a dump target polluted that directory.
  std::string d;
  for (int i = 1; i < argc; ++i)
    if (std::string(argv[i]).rfind("--dump=", 0) == 0) d = std::string(argv[i]).substr(7);
  if (!d.empty()) {
    auto dump = [&](const char* n, const Bytes& b) {
      if (FILE* f = std::fopen((d + "/" + n).c_str(), "wb")) { std::fwrite(b.data(), 1, b.size(), f); std::fclose(f); }
    };
    dump("synth_truetype.ttf", buildTrueTypeFont());
    dump("synth_cff.otf", buildCffFont());
  }
  FT_Library lib;
  assert(!FT_Init_FreeType(&lib));
  int bad = 0;
  bad += check(lib, "truetype", buildTrueTypeFont());
  bad += check(lib, "cff", buildCffFont());
  FT_Done_FreeType(lib);
  std::printf("outline_synth_test: %s\n", bad ? "MISMATCHES" : "all identical to FreeType");
  return bad ? 1 : 0;
}
