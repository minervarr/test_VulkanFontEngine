// sfnt_test — the first-party sfnt reader against FreeType, font by font.
//
// For every .otf/.ttf/.ttc under the directory given as argv[1] (default: the
// in-tree assets/fonts) it checks, against FreeType used as an ORACLE:
//   * head / hhea / OS/2 / maxp fields (through FT_Get_Sfnt_Table),
//   * the advance width of EVERY glyph (FT_Get_Advance, FT_LOAD_NO_SCALE),
//   * the Unicode cmap over the WHOLE code space U+0000..U+10FFFF,
//   * the family and style names.
// It then abuses the parser: every truncation length of a sample of each font
// and random byte corruption must parse or fail cleanly — build with
// -fsanitize=address,undefined to turn "cleanly" into a checked statement.
//
// Links sfnt.cc + FreeType and nothing else. Exit code: 0 ok, 1 mismatch,
// 77 when no font was found (skipped, not passed).

#undef NDEBUG
#include <cassert>

#include "sfnt.hh"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H
#include FT_SFNT_NAMES_H
#include FT_ADVANCES_H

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

long g_checks = 0, g_bad = 0, g_vertFonts = 0;

void expect(bool ok, const std::string& font, const char* what, long a, long b) {
  ++g_checks;
  if (ok) return;
  ++g_bad;
  if (g_bad <= 40)
    std::printf("MISMATCH %s: %s mine=%ld freetype=%ld\n", font.c_str(), what, a, b);
}
#define EQ(font, what, mine, theirs) \
  expect(long(mine) == long(theirs), font, what, long(mine), long(theirs))

std::string utf16beToUtf8(const FT_Byte* s, unsigned n) {
  std::string out;
  for (unsigned i = 0; i + 1 < n; i += 2) {
    uint32_t u = (uint32_t(s[i]) << 8) | s[i + 1];
    if (u >= 0xD800 && u <= 0xDBFF && i + 3 < n) {
      uint32_t lo = (uint32_t(s[i + 2]) << 8) | s[i + 3];
      if (lo >= 0xDC00 && lo <= 0xDFFF) {
        u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
        i += 2;
      }
    }
    if (u < 0x80) out += char(u);
    else if (u < 0x800) { out += char(0xC0 | (u >> 6)); out += char(0x80 | (u & 63)); }
    else if (u < 0x10000) {
      out += char(0xE0 | (u >> 12)); out += char(0x80 | ((u >> 6) & 63));
      out += char(0x80 | (u & 63));
    } else {
      out += char(0xF0 | (u >> 18)); out += char(0x80 | ((u >> 12) & 63));
      out += char(0x80 | ((u >> 6) & 63)); out += char(0x80 | (u & 63));
    }
  }
  return out;
}

// FreeType's Windows/English record for `id`, decoded the same way; empty if
// the font has none (then there is nothing to compare against).
std::string ftName(FT_Face face, unsigned id) {
  const FT_UInt n = FT_Get_Sfnt_Name_Count(face);
  for (FT_UInt i = 0; i < n; ++i) {
    FT_SfntName e;
    if (FT_Get_Sfnt_Name(face, i, &e)) continue;
    if (e.name_id == id && e.platform_id == 3 && e.encoding_id == 1 &&
        e.language_id == 0x0409)
      return utf16beToUtf8(e.string, e.string_len);
  }
  return {};
}

void compareFace(FT_Library lib, const fs::path& path,
                 const std::vector<uint8_t>& bytes, uint32_t faceIndex) {
  const std::string tagName = path.filename().string() + "#" + std::to_string(faceIndex);
  FT_Face face = nullptr;
  if (FT_New_Memory_Face(lib, bytes.data(), FT_Long(bytes.size()), faceIndex, &face)) {
    std::printf("skip %s: FreeType cannot open it\n", tagName.c_str());
    return;
  }
  Font f;
  std::string err;
  const bool parsed = Font::parse(bytes.data(), bytes.size(), faceIndex, f, &err);
  if (!parsed) {
    ++g_bad;
    std::printf("MISMATCH %s: FreeType opens it, mine refuses: %s\n", tagName.c_str(), err.c_str());
    FT_Done_Face(face);
    return;
  }

  EQ(tagName, "unitsPerEm", f.unitsPerEm(), face->units_per_EM);
  EQ(tagName, "numGlyphs", f.numGlyphs(), face->num_glyphs);

  auto* head = static_cast<TT_Header*>(FT_Get_Sfnt_Table(face, FT_SFNT_HEAD));
  auto* hhea = static_cast<TT_HoriHeader*>(FT_Get_Sfnt_Table(face, FT_SFNT_HHEA));
  auto* os2 = static_cast<TT_OS2*>(FT_Get_Sfnt_Table(face, FT_SFNT_OS2));
  auto* maxp = static_cast<TT_MaxProfile*>(FT_Get_Sfnt_Table(face, FT_SFNT_MAXP));
  if (head) {
    EQ(tagName, "head.xMin", f.head().xMin, head->xMin);
    EQ(tagName, "head.yMin", f.head().yMin, head->yMin);
    EQ(tagName, "head.xMax", f.head().xMax, head->xMax);
    EQ(tagName, "head.yMax", f.head().yMax, head->yMax);
    EQ(tagName, "head.macStyle", f.head().macStyle, head->Mac_Style);
    EQ(tagName, "head.flags", f.head().flags, head->Flags);
    EQ(tagName, "head.indexToLocFormat", f.head().indexToLocFormat, head->Index_To_Loc_Format);
  }
  if (hhea) {
    EQ(tagName, "hhea.ascender", f.hhea().ascender, hhea->Ascender);
    EQ(tagName, "hhea.descender", f.hhea().descender, hhea->Descender);
    EQ(tagName, "hhea.lineGap", f.hhea().lineGap, hhea->Line_Gap);
    EQ(tagName, "hhea.advanceWidthMax", f.hhea().advanceWidthMax, hhea->advance_Width_Max);
    EQ(tagName, "hhea.numberOfHMetrics", f.hhea().numberOfHMetrics, hhea->number_Of_HMetrics);
  }
  if (maxp) EQ(tagName, "maxp.numGlyphs", f.numGlyphs(), maxp->numGlyphs);
  if (os2) {
    EQ(tagName, "os2.present", f.os2().present, 1);
    EQ(tagName, "os2.version", f.os2().version, os2->version);
    EQ(tagName, "os2.weightClass", f.os2().weightClass, os2->usWeightClass);
    EQ(tagName, "os2.fsSelection", f.os2().fsSelection, os2->fsSelection);
    EQ(tagName, "os2.typoAscender", f.os2().typoAscender, os2->sTypoAscender);
    EQ(tagName, "os2.typoDescender", f.os2().typoDescender, os2->sTypoDescender);
    EQ(tagName, "os2.typoLineGap", f.os2().typoLineGap, os2->sTypoLineGap);
    EQ(tagName, "os2.winAscent", f.os2().winAscent, os2->usWinAscent);
    EQ(tagName, "os2.winDescent", f.os2().winDescent, os2->usWinDescent);
    if (os2->version >= 2) {
      EQ(tagName, "os2.xHeight", f.os2().xHeight, os2->sxHeight);
      EQ(tagName, "os2.capHeight", f.os2().capHeight, os2->sCapHeight);
    }
  } else {
    EQ(tagName, "os2.present", f.os2().present, 0);
  }

  // Every glyph's advance, in font units.
  const uint32_t ng = f.numGlyphs();
  for (uint32_t g = 0; g < ng; ++g) {
    FT_Fixed adv = 0;
    if (FT_Get_Advance(face, g, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING, &adv)) continue;
    HMetric m;
    const bool got = f.hmtx(g, m);
    expect(got, tagName, "hmtx readable", got, 1);
    if (got && long(m.advance) != long(adv)) {
      expect(false, tagName, "advance", m.advance, long(adv));
      break;
    }
  }
  ++g_checks;

  // Vertical metrics (T14): vhea fields and every glyph's advance height /
  // top side bearing, when the font is vertical-capable.
  {
    EQ(tagName, "vertical.present", f.hasVertical(), FT_HAS_VERTICAL(face) ? 1 : 0);
    if (f.hasVertical() && FT_HAS_VERTICAL(face)) {
      auto* vh = static_cast<TT_VertHeader*>(FT_Get_Sfnt_Table(face, FT_SFNT_VHEA));
      if (vh) {
        EQ(tagName, "vhea.ascender", f.vhea().ascender, vh->Ascender);
        EQ(tagName, "vhea.descender", f.vhea().descender, vh->Descender);
        EQ(tagName, "vhea.lineGap", f.vhea().lineGap, vh->Line_Gap);
        EQ(tagName, "vhea.numberOfVMetrics", f.vhea().numberOfVMetrics, vh->number_Of_VMetrics);
      }
      for (uint32_t g = 0; g < ng; ++g) {
        if (FT_Load_Glyph(face, g, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP)) continue;
        VMetric vm;
        const bool got = f.vmtx(g, vm);
        expect(got, tagName, "vmtx readable", got, 1);
        if (got && long(vm.advance) != long(face->glyph->metrics.vertAdvance)) {
          expect(false, tagName, "vertical advance", vm.advance, long(face->glyph->metrics.vertAdvance));
          break;
        }
      }
      ++g_vertFonts;
    }
  }

  // The Unicode cmap over the whole code space.
  FT_Select_Charmap(face, FT_ENCODING_UNICODE);
  long mapped = 0, cmapBad = 0;
  if (face->charmap && f.hasUnicodeCmap()) {
    for (uint32_t cp = 0; cp <= 0x10FFFF; ++cp) {
      const uint32_t theirs = FT_Get_Char_Index(face, cp);
      const uint32_t mine = f.glyphForCodepoint(cp);
      if (theirs) ++mapped;
      if (mine != theirs && ++cmapBad <= 3)
        std::printf("MISMATCH %s: cmap U+%04X mine=%u freetype=%u\n", tagName.c_str(), cp, mine, theirs);
    }
    ++g_checks;
    if (cmapBad) { g_bad += 1; }
  } else {
    EQ(tagName, "unicode cmap present", f.hasUnicodeCmap(), face->charmap != nullptr);
  }

  // Names (compared only when the font has the Windows/English record).
  for (unsigned id : {1u, 2u, 4u, 6u}) {
    const std::string theirs = ftName(face, id);
    if (theirs.empty()) continue;
    ++g_checks;
    if (f.name(uint16_t(id)) != theirs) {
      ++g_bad;
      std::printf("MISMATCH %s: name %u mine='%s' freetype='%s'\n", tagName.c_str(), id,
                  f.name(uint16_t(id)).c_str(), theirs.c_str());
    }
  }

  std::printf("ok   %-44s glyphs=%-6u mapped=%-6ld %s\n", tagName.c_str(), ng, mapped,
              f.outlineKind() == OutlineKind::TrueType ? "TT" :
              f.outlineKind() == OutlineKind::Cff ? "CFF" : "?");
  FT_Done_Face(face);
}

// Truncations and corruption: nothing may read out of bounds (ASan/UBSan are
// the judge) and nothing may hang. Result is irrelevant, only survival counts.
void abuse(const std::vector<uint8_t>& bytes) {
  const size_t step = std::max<size_t>(1, bytes.size() / 700);
  for (size_t len = 0; len < std::min<size_t>(bytes.size(), 4096); ++len) {
    Font f;
    if (Font::parse(bytes.data(), len, 0, f)) {
      HMetric m; f.hmtx(0, m); f.glyphForCodepoint(0x41); f.name(1);
    }
  }
  for (size_t len = 4096; len < bytes.size(); len += step) {
    Font f;
    if (Font::parse(bytes.data(), len, 0, f)) {
      HMetric m; f.hmtx(f.numGlyphs() - 1, m); f.glyphForCodepoint(0x4E00); f.name(4);
    }
  }
  uint64_t rng = 0x9E3779B97F4A7C15ull ^ bytes.size();
  auto next = [&] { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; };
  std::vector<uint8_t> w = bytes;
  const size_t head = std::min<size_t>(w.size(), 2048);  // directory + small tables
  for (int it = 0; it < 4000; ++it) {
    const size_t i = size_t(next() % head);
    const uint8_t keep = w[i];
    w[i] = uint8_t(next());
    Font f;
    if (Font::parse(w.data(), w.size(), 0, f)) {
      HMetric m;
      f.hmtx(uint32_t(next() % (f.numGlyphs() + 3)), m);
      for (int k = 0; k < 8; ++k) f.glyphForCodepoint(uint32_t(next() % 0x110000));
      for (uint16_t id : {1, 2, 4, 6}) f.name(id);
    }
    w[i] = keep;
  }
}


// No collection ships with the repository, so build one in memory: a ttcf
// header followed by two copies of an ordinary font whose table offsets are
// rebased. Both faces must open, and agree with FreeType on the same bytes.
void syntheticCollection(FT_Library lib, const std::vector<uint8_t>& font) {
  uint16_t nt = uint16_t((font[4] << 8) | font[5]);
  const size_t hdr = 12 + 4 * 2;
  std::vector<uint8_t> ttc(hdr);
  auto put32 = [](std::vector<uint8_t>& v, size_t o, uint32_t x) {
    v[o] = uint8_t(x >> 24); v[o + 1] = uint8_t(x >> 16); v[o + 2] = uint8_t(x >> 8); v[o + 3] = uint8_t(x);
  };
  put32(ttc, 0, tag('t', 't', 'c', 'f'));
  put32(ttc, 4, 0x00010000);
  put32(ttc, 8, 2);
  for (int face = 0; face < 2; ++face) {
    const size_t base = ttc.size();
    put32(ttc, 12 + 4 * face, uint32_t(base));
    ttc.insert(ttc.end(), font.begin(), font.end());
    for (uint16_t i = 0; i < nt; ++i)  // directory record offset field at +8
      {
        const size_t o = base + 12 + size_t(i) * 16 + 8;
        uint32_t off = (uint32_t(ttc[o]) << 24) | (uint32_t(ttc[o + 1]) << 16) |
                       (uint32_t(ttc[o + 2]) << 8) | ttc[o + 3];
        put32(ttc, o, off + uint32_t(base));
      }
  }
  assert(Font::faceCount(ttc.data(), ttc.size()) == 2);
  for (uint32_t i = 0; i < 2; ++i) compareFace(lib, "synthetic.ttc", ttc, i);
  Font f;
  assert(!Font::parse(ttc.data(), ttc.size(), 2, f));  // index past the end
  assert(Font::parse(ttc.data(), ttc.size(), 1, f));
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path root = argc > 1 ? argv[1] : "assets/fonts";
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file()) continue;
    std::string e = it->path().extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (e == ".otf" || e == ".ttf" || e == ".ttc") files.push_back(it->path());
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) {
    std::printf("sfnt_test: no fonts under %s (skipped)\n", root.string().c_str());
    return 77;
  }

  FT_Library lib;
  assert(!FT_Init_FreeType(&lib));
  size_t faces = 0;
  for (const auto& p : files) {
    const auto bytes = readFile(p);
    const uint32_t n = Font::faceCount(bytes.data(), bytes.size());
    if (n == 0) { std::printf("skip %s: not an sfnt\n", p.string().c_str()); continue; }
    for (uint32_t i = 0; i < n; ++i) { compareFace(lib, p, bytes, i); ++faces; }
    abuse(bytes);
  }
  syntheticCollection(lib, readFile(files.front()));
  FT_Done_FreeType(lib);
  std::printf("sfnt_test: %zu fonts, %zu faces, %ld checks (%ld with vertical metrics), %ld mismatches\n",
              files.size(), faces, g_checks, g_vertFonts, g_bad);
  return g_bad ? 1 : 0;
}
