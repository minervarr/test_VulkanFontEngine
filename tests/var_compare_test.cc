#include "raster_tuning.hh"
// var_compare_test — T15: variable TrueType instances (fvar + avar + gvar + HVAR)
// against FreeType's FT_Set_Var_Design_Coordinates, point for point and advance
// for advance, unscaled and at several pixel sizes.
//
// Variable fonts are looked for in the directories named by argv[1] and by the
// VFE_TEST_VARFONTS_DIR environment variable (':' separated), recursively.
// None found => exit 77 (skipped). argv[2]: glyph stride (default 3).
// argv[3]: random instances per font (default 24), argv[4]: seed.

#undef NDEBUG
#include <cassert>

#include "outline_cmp.hh"
#include <freetype/ftmm.h>
#include "variation.hh"
#include "glyph_raster.hh"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;
using namespace vfe::sfnt;

namespace {
uint64_t g_rng = 1;
uint32_t rnd() { g_rng = g_rng * 6364136223846793005ull + 1442695040888963407ull; return uint32_t(g_rng >> 33); }

std::vector<uint8_t> readFile(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
}
}  // namespace

int main(int argc, char** argv) {
  vfe::rasterTuning() = vfe::RasterTuning::freetypeParity();   // T20: this test is defined against FreeType's 26.6 grid
  std::vector<fs::path> roots;
  auto addRoots = [&](const char* list) {  // ':'-separated
    std::stringstream ss(list);
    std::string part;
    while (std::getline(ss, part, ':')) if (!part.empty()) roots.push_back(part);
  };
  if (argc > 1 && argv[1][0]) addRoots(argv[1]);
  if (const char* e = std::getenv("VFE_TEST_VARFONTS_DIR")) addRoots(e);
  const unsigned stride = argc > 2 ? unsigned(std::atoi(argv[2])) : 3;
  const int randoms = argc > 3 ? std::atoi(argv[3]) : 24;
  g_rng = argc > 4 ? uint64_t(std::atoll(argv[4])) : 1;

  std::vector<fs::path> files;
  for (const auto& r : roots) {
    std::error_code ec;
    if (fs::is_regular_file(r, ec)) { files.push_back(r); continue; }
    for (fs::recursive_directory_iterator it(r, ec), end; !ec && it != end; it.increment(ec)) {
      if (!it->is_regular_file()) continue;
      std::string e = it->path().extension().string();
      std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      if (e == ".ttf" || e == ".otf") files.push_back(it->path());
    }
  }
  std::sort(files.begin(), files.end());

  FT_Library lib;
  FT_Init_FreeType(&lib);
  long fonts = 0, instances = 0, glyphs = 0, same = 0, bothRefuse = 0, bad = 0;
  for (const auto& path : files) {
    const auto bytes = readFile(path);
    Font font;
    if (!Font::parse(bytes.data(), bytes.size(), 0, font)) continue;
    if (font.table(tag('f', 'v', 'a', 'r')).empty()) continue;
    VarFont vf;
    std::string why;
    if (!vf.init(font, &why)) { std::printf("skip %s: %s\n", path.filename().string().c_str(), why.c_str()); continue; }
    FT_Face face;
    if (FT_New_Memory_Face(lib, bytes.data(), FT_Long(bytes.size()), 0, &face)) continue;
    ++fonts;

    // Design-space positions: default, each axis at min / max / quarter points
    // with the others at default, then random positions (some out of range).
    std::vector<std::vector<int32_t>> sets;
    const auto& ax = vf.axes();
    std::vector<int32_t> def;
    for (auto& a : ax) def.push_back(a.def);
    sets.push_back(def);
    for (size_t i = 0; i < ax.size(); ++i)
      for (int q : {0, 1, 2, 3, 4}) {
        auto s = def;
        s[i] = int32_t(int64_t(ax[i].minimum) + (int64_t(ax[i].maximum) - ax[i].minimum) * q / 4);
        sets.push_back(s);
      }
    for (int r = 0; r < randoms; ++r) {
      auto s = def;
      for (size_t i = 0; i < ax.size(); ++i) {
        const int64_t lo = ax[i].minimum, hi = ax[i].maximum;
        const int64_t span = hi - lo;
        int64_t v = lo + int64_t(rnd() % 10001) * span / 10000;
        if (r % 8 == 7) v = (rnd() & 1) ? lo - 0x20000 : hi + 0x20000;  // clamped by both sides
        s[i] = int32_t(v);
      }
      sets.push_back(s);
    }

    long fbad = 0, finst = 0;
    for (const auto& s : sets) {
      std::vector<FT_Fixed> ftc(s.begin(), s.end());
      if (FT_Set_Var_Design_Coordinates(face, FT_UInt(ftc.size()), ftc.data())) continue;
      Instance inst;
      vf.instance(s.data(), s.size(), inst);
      VarView view{&vf, &inst};
      ++instances;
      ++finst;
      for (uint32_t ppem : {0u, 13u, 24u, 300u}) {
        if (ppem) FT_Set_Pixel_Sizes(face, 0, ppem);
        Outline mine;
        for (uint32_t g = 0; g < font.numGlyphs(); g += stride) {
          std::string w;
          const auto r = outlinecmp::compareGlyph(face, font, g, mine, w, ppem, &view);
          ++glyphs;
          if (r == outlinecmp::Result::Different) {
            ++bad; ++fbad;
            if (fbad <= 6) {
              std::printf("MISMATCH %s glyph %u ppem %u axes", path.filename().string().c_str(), g, ppem);
              for (int32_t v : s) std::printf(" %.3f", v / 65536.0);
              std::printf(": %s\n", w.c_str());
            }
          } else if (r == outlinecmp::Result::Same) ++same;
          else if (r == outlinecmp::Result::BothRefuse) ++bothRefuse;
        }
      }
    }
    std::printf("%s %-34s axes=%zu instances=%ld mismatches=%ld\n", fbad ? "BAD " : "ok  ",
                path.filename().string().c_str(), ax.size(), finst, fbad);
    FT_Done_Face(face);

    // RasterFace::setVariation: the face's advances equal those of the same
    // instance built by hand, and the optical-size axis follows the pixel size.
    {
      vfe::RasterFace rf;
      rf.openFromMemory(bytes.data(), bytes.size());
      const vfe::RasterFace::AxisSetting wght{tag('w', 'g', 'h', 't'), 700};
      std::string why2;
      long checks = 0, rfBad = 0;
      if (!rf.setVariation(&wght, 1, 24, &why2)) {
        std::printf("BAD  %s: setVariation refused: %s\n", path.filename().string().c_str(), why2.c_str());
        ++bad;
      } else {
        std::vector<int32_t> design;
        for (const auto& a : vf.axes()) {
          double v = a.def / 65536.0;
          if (a.tag == wght.tag) v = 700;
          else if (a.tag == tag('o', 'p', 's', 'z')) v = 24;
          v = std::max(a.minimum / 65536.0, std::min(a.maximum / 65536.0, v));
          design.push_back(int32_t(std::lround(v * 65536.0)));
        }
        Instance inst;
        vf.instance(design.data(), design.size(), inst);
        const VarView view{&vf, &inst};
        for (uint32_t cp = 0x21; cp < 0x7F; ++cp) {
          vfe::OutlineGlyph og;
          Outline ol;
          const uint32_t gid = font.glyphForCodepoint(cp);
          if (!gid || !rf.outline(cp, 24, og)) continue;
          if (!loadOutline(font, gid, ol, nullptr, Scale::forPpem(24, font.unitsPerEm()), &view)) continue;
          ++checks;
          if (og.advance != float(ol.advance) / 64.0f) ++rfBad;
        }
        // A bold instance must not be the default one, and a small optical size
        // must differ from a large one on a font that has an 'opsz' axis.
        vfe::RasterFace plain;
        plain.openFromMemory(bytes.data(), bytes.size());
        vfe::OutlineGlyph a1, a2;
        plain.outline('a', 24, a1);
        rf.outline('a', 24, a2);
        const bool boldDiffers = a1.advance != a2.advance || a1.w != a2.w;
        vfe::RasterFace small, large;
        small.openFromMemory(bytes.data(), bytes.size());
        large.openFromMemory(bytes.data(), bytes.size());
        small.setVariation(nullptr, 0, 14);
        large.setVariation(nullptr, 0, 32);
        bool opszDiffers = false, hasOpsz = false;
        for (const auto& a : vf.axes()) hasOpsz |= a.tag == tag('o', 'p', 's', 'z');
        for (uint32_t cp = 0x41; cp < 0x7B && !opszDiffers; ++cp) {
          vfe::OutlineGlyph s1, s2;
          if (small.outline(cp, 24, s1) && large.outline(cp, 24, s2))
            opszDiffers = s1.advance != s2.advance || s1.w != s2.w || s1.h != s2.h;
        }
        std::printf("%s %-34s RasterFace: %ld advances equal=%s, bold differs=%s, opsz %s\n",
                    (rfBad || !boldDiffers || (hasOpsz && !opszDiffers)) ? "BAD " : "ok  ",
                    path.filename().string().c_str(), checks, rfBad ? "NO" : "yes",
                    boldDiffers ? "yes" : "NO", hasOpsz ? (opszDiffers ? "differs" : "SAME") : "n/a");
        if (rfBad || !boldDiffers || (hasOpsz && !opszDiffers)) ++bad;
      }
    }
  }
  FT_Done_FreeType(lib);
  if (!fonts) { std::printf("var_compare_test: no variable fonts found (skipped)\n"); return 77; }
  std::printf("var_compare_test: %ld fonts, %ld instances, %ld glyph loads (%ld identical, %ld both refuse), %ld mismatches\n",
              fonts, instances, glyphs, same, bothRefuse, bad);
  return bad ? 1 : 0;
}
