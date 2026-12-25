// outline_cmp.hh — shared by outline_compare_test and outline_synth_test:
// load one glyph with FreeType (unscaled, unhinted) and with the first-party
// loader, and say whether they agree point for point.
#pragma once

#include "glyph_outline.hh"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <cstdio>
#include <string>

namespace outlinecmp {

enum class Result { Same, BothRefuse, Different, NotOutline };

// On Different, `why` says what differs (first point only).
// ppem == 0: unscaled (font units). Otherwise FT_Set_Pixel_Sizes must already
// have been called by the caller with the same ppem, and 26.6 results plus the
// advance are compared.
inline Result compareGlyph(FT_Face face, const vfe::sfnt::Font& font, uint32_t g,
                           vfe::sfnt::Outline& mine, std::string& why, uint32_t ppem = 0,
                           const vfe::sfnt::VarView* var = nullptr) {
  using namespace vfe::sfnt;
  const FT_Error fe = FT_Load_Glyph(
      face, g,
      (ppem ? 0 : FT_LOAD_NO_SCALE) | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP | FT_LOAD_NO_AUTOHINT);
  std::string e2;
  const Scale sc = ppem ? Scale::forPpem(ppem, font.unitsPerEm()) : Scale();
  const bool ok = loadOutline(font, g, mine, &e2, sc, var);
  if (!fe && ok) {
    if (long(mine.advance) != long(face->glyph->advance.x)) {
      why = "advance mine=" + std::to_string(mine.advance) + " freetype=" + std::to_string(face->glyph->advance.x);
      return Result::Different;
    }
  }
  if (fe) {
    if (ok) { why = "FreeType refuses, we load"; return Result::Different; }
    return Result::BothRefuse;
  }
  if (face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return Result::NotOutline;
  if (!ok) { why = "we refuse (" + e2 + "), FreeType loads"; return Result::Different; }
  const FT_Outline& o = face->glyph->outline;
  if (size_t(o.n_points) != mine.points.size()) {
    why = "point count mine=" + std::to_string(mine.points.size()) +
          " freetype=" + std::to_string(o.n_points);
    return Result::Different;
  }
  if (size_t(o.n_contours) != mine.contourEnds.size()) {
    why = "contour count";
    return Result::Different;
  }
  for (int c = 0; c < o.n_contours; ++c)
    if (size_t(o.contours[c]) != mine.contourEnds[size_t(c)]) {
      why = "contour ends";
      return Result::Different;
    }
  for (int i = 0; i < o.n_points; ++i) {
    const OutlinePoint& p = mine.points[size_t(i)];
    if (o.points[i].x != p.x || o.points[i].y != p.y || (o.tags[i] & 3) != p.tag) {
      char b[160];
      std::snprintf(b, sizeof b, "point %d mine (%d,%d,t%d) freetype (%ld,%ld,t%d)", i, p.x,
                    p.y, p.tag, long(o.points[i].x), long(o.points[i].y), o.tags[i] & 3);
      why = b;
      return Result::Different;
    }
  }
  return Result::Same;
}

}  // namespace outlinecmp
