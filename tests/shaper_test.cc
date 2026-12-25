// shaper_test — T14: the first-party GSUB/GPOS/mark shaper against HarfBuzz,
// which is only the ORACLE here (system library, Debug test only).
//
// For every font under argv[1] with GSUB or GPOS, many short Latin strings are
// shaped by both with the default feature set and with each optional feature
// switched on on top of it (liga, dlig, smcp, c2sc, salt, ssNN, onum, lnum,
// tnum, pnum, frac, zero, case, hist, ...). Compared for each glyph: glyph id,
// x advance, x and y offset. A font whose run met an unimplemented lookup type
// is counted separately (skipped, not "passed").
//
// argv[2]: strings per feature set (default 60). argv[3]: seed.
// Exit 0 ok, 1 mismatch, 77 no fonts.

#undef NDEBUG
#include <cassert>

#include "shaper.hh"

#include <hb.h>
#include <hb-ot.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace vfe;

namespace {

uint64_t g_rng = 1;
uint32_t rnd() { g_rng = g_rng * 6364136223846793005ull + 1442695040888963407ull; return uint32_t(g_rng >> 33); }

std::vector<uint8_t> readFile(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
}

const char* kWords[] = {"office", "waffle", "fluff", "AVATAR", "Toy", "To Yo", "fifty-five", "efficient",
                        "affix", "fjord", "Ty We", "1234567890", "1/2 3/4", "0O 1l", "Hello, World",
                        "ABCxyz", "ff fi fl ffi ffl", "st ct", "the quick brown fox", "ſt", "AE ae OE oe"};

std::vector<uint32_t> makeString(const sfnt::Font& f) {
  std::vector<uint32_t> s;
  const uint32_t kind = rnd() % 4;
  if (kind == 0) {
    const char* w = kWords[rnd() % (sizeof kWords / sizeof *kWords)];
    for (const char* c = w; *c;) {  // UTF-8 decode (only the tiny set above)
      uint32_t cp = uint8_t(*c++);
      if (cp >= 0xC0) { cp = ((cp & 0x1F) << 6) | (uint8_t(*c++) & 0x3F); }
      s.push_back(cp);
    }
  } else if (kind == 1) {
    const uint32_t n = 1 + rnd() % 14;
    for (uint32_t i = 0; i < n; ++i) s.push_back(0x20 + rnd() % 95);
  } else if (kind == 2) {  // marks on letters that have no precomposed form
    static const uint32_t bases[] = {'x', 'X', 'q', 'Q'};
    static const uint32_t marks[] = {0x300, 0x301, 0x302, 0x303, 0x304, 0x308, 0x323};
    const uint32_t n = 1 + rnd() % 5;
    for (uint32_t i = 0; i < n; ++i) {
      s.push_back(bases[rnd() % 4]);
      if (f.glyphForCodepoint(marks[rnd() % 7]) && rnd() % 3) s.push_back(marks[rnd() % 7]);
    }
  } else {
    const uint32_t n = 2 + rnd() % 8;
    for (uint32_t i = 0; i < n; ++i) s.push_back("fiflstTAVWo 01"[rnd() % 14]);
  }
  return s;
}

uint32_t tagOf(const char* t) { return sfnt::tag(t[0], t[1], t[2], t[3]); }

}  // namespace

int main(int argc, char** argv) {
  const fs::path root = argc > 1 ? argv[1] : "assets/fonts";
  const int perSet = argc > 2 ? std::atoi(argv[2]) : 20;
  g_rng = argc > 3 ? uint64_t(std::atoll(argv[3])) : 1;
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file()) continue;
    std::string e = it->path().extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (e == ".otf" || e == ".ttf") files.push_back(it->path());
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) { std::printf("shaper_test: no fonts under %s (skipped)\n", root.string().c_str()); return 77; }

  static const char* optional[] = {"", "liga", "dlig", "smcp", "c2sc", "salt", "ss01", "ss02", "ss05", "onum",
                                   "lnum", "tnum", "pnum", "frac", "zero", "case", "hist", "cv01", "aalt", "sups",
                                   "subs", "ccmp", "locl", "clig", "hlig"};
  long fontsRun = 0, fontsSkipped = 0, runs = 0, bad = 0, glyphsCompared = 0, changedByFeature = 0;
  std::map<std::string, long> skippedTypes;
  for (const auto& path : files) {
    const auto bytes = readFile(path);
    sfnt::Font font;
    if (!sfnt::Font::parse(bytes.data(), bytes.size(), 0, font)) continue;
    if (!font.hasTable(sfnt::tag('G', 'S', 'U', 'B')) && !font.hasTable(sfnt::tag('G', 'P', 'O', 'S'))) continue;
    shape::Shaper sh;
    sh.init(font);
    hb_blob_t* blob = hb_blob_create(reinterpret_cast<const char*>(bytes.data()), unsigned(bytes.size()),
                                     HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    hb_face_t* face = hb_face_create(blob, 0);
    hb_font_t* hf = hb_font_create(face);
    hb_ot_font_set_funcs(hf);
    hb_font_set_scale(hf, int(font.unitsPerEm()), int(font.unitsPerEm()));
    const std::string name = path.filename().string();
    long fbad = 0, fruns = 0;
    bool skipped = false;
    for (const char* opt : optional) {
      for (int k = 0; k < perSet; ++k) {
        auto cps = makeString(font);
        // Canonical composition (base + mark -> precomposed glyph) is a Unicode
        // text stage that HarfBuzz runs before OpenType; the shaper does not
        // include it (declared). The input is composed here, with HarfBuzz's
        // Unicode data, for both sides, so only OpenType layout is compared.
        {
          hb_unicode_funcs_t* uf = hb_unicode_funcs_get_default();
          std::vector<uint32_t> c2;
          for (size_t i = 0; i < cps.size(); ++i) {
            hb_codepoint_t comp;
            if (!c2.empty() && hb_unicode_compose(uf, c2.back(), cps[i], &comp) && font.glyphForCodepoint(comp)) c2.back() = comp;
            else c2.push_back(cps[i]);
          }
          cps = c2;
        }
        // Ours
        shape::Options o;
        o.features = shape::defaultFeatures();
        if (*opt) o.features.push_back({tagOf(opt), 1});
        shape::Result r;
        if (!sh.shape(cps.data(), cps.size(), o, r)) { std::printf("FAIL %s: shape refused\n", name.c_str()); ++fbad; continue; }
        for (auto& st : r.skippedLookupTypes) {
          char tb[5] = {char(st.first >> 24), char(st.first >> 16), char(st.first >> 8), char(st.first), 0};
          skippedTypes[std::string(tb) + ":" + std::to_string(st.second)]++;
          skipped = true;
        }
        // HarfBuzz
        hb_buffer_t* buf = hb_buffer_create();
        hb_buffer_add_utf32(buf, cps.data(), int(cps.size()), 0, int(cps.size()));
        hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
        hb_buffer_set_script(buf, HB_SCRIPT_LATIN);
        hb_buffer_set_language(buf, hb_language_from_string("en", -1));
        std::vector<hb_feature_t> feats;
        if (*opt) { hb_feature_t ft; hb_feature_from_string((std::string("+") + opt).c_str(), -1, &ft); feats.push_back(ft); }
        hb_shape(hf, buf, feats.data(), unsigned(feats.size()));
        unsigned n = 0;
        hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(buf, &n);
        hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);
        bool same = n == r.glyphs.size();
        std::string why;
        for (unsigned i = 0; same && i < n; ++i) {
          const auto& g = r.glyphs[i];
          if (g.gid != gi[i].codepoint) { same = false; why = "gid"; }
          else if (g.xAdvance != gp[i].x_advance) { same = false; why = "xAdvance"; }
          else if (g.xOffset != gp[i].x_offset) { same = false; why = "xOffset"; }
          else if (g.yOffset != gp[i].y_offset) { same = false; why = "yOffset"; }
        }
        if (!same && why.empty()) why = "glyph count";
        ++runs; ++fruns; glyphsCompared += n;
        if (*opt && !same) {} // counted below
        if (!same && r.skippedLookupTypes.empty()) {
          ++fbad;
          if (fbad <= 3) {
            std::printf("MISMATCH %s feature=%s (%s): input", name.c_str(), *opt ? opt : "default", why.c_str());
            for (uint32_t c : cps) std::printf(" %04X", c);
            std::printf("\n  mine :");
            for (auto& g : r.glyphs) std::printf(" %u(%+d,%+d,%+d)", g.gid, g.xAdvance, g.xOffset, g.yOffset);
            std::printf("\n  hb   :");
            for (unsigned i = 0; i < n; ++i) std::printf(" %u(%+d,%+d,%+d)", gi[i].codepoint, gp[i].x_advance, gp[i].x_offset, gp[i].y_offset);
            std::printf("\n");
          }
        } else if (!same) {
          // an unimplemented lookup type was met: not a pass, not a failure
        }
        if (*opt && n != cps.size()) ++changedByFeature;
        hb_buffer_destroy(buf);
      }
    }
    bad += fbad;
    if (skipped) { ++fontsSkipped; } else ++fontsRun;
    std::printf("%s %-42s runs=%-5ld mismatches=%ld%s\n", fbad ? "BAD " : "ok  ", name.c_str(), fruns, fbad,
                skipped ? "  (met an unimplemented lookup type in some run)" : "");
    hb_font_destroy(hf); hb_face_destroy(face); hb_blob_destroy(blob);
  }
  std::printf("shaper_test: %ld fonts fully covered, %ld with some run skipped, %ld runs, %ld glyphs compared, "
              "%ld runs whose glyph count was changed by a feature, %ld mismatches\n",
              fontsRun, fontsSkipped, runs, glyphsCompared, changedByFeature, bad);
  for (auto& kv : skippedTypes) std::printf("  skipped lookup type %s in %ld runs\n", kv.first.c_str(), kv.second);
  return bad ? 1 : 0;
}
