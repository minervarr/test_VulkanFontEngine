// synth_fonts.hh — fonts BUILT IN MEMORY, shared by outline_synth_test (which
// compares them with FreeType) and fuzz_test (which uses them as seeds).
// buildTrueTypeFont(): composites with every flag combination.
// buildCffFont():      the rarer Type 2 operators (seac, flex1, arithmetic...).
#pragma once

#undef NDEBUG
#include <cassert>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace synth {

using Bytes = std::vector<uint8_t>;


inline void be16(Bytes& b, unsigned v) { b.push_back(uint8_t(v >> 8)); b.push_back(uint8_t(v)); }
inline void be32(Bytes& b, uint32_t v) { be16(b, v >> 16); be16(b, v & 0xFFFF); }

inline Bytes buildSfnt(uint32_t version, const std::map<std::string, Bytes>& tables) {
  Bytes out;
  be32(out, version);
  const unsigned n = unsigned(tables.size());
  be16(out, n);
  be16(out, 0); be16(out, 0); be16(out, 0);  // searchRange/entrySelector/rangeShift (unused)
  size_t off = 12 + 16 * size_t(n);
  Bytes body;
  for (const auto& [name, data] : tables) {
    for (char c : name) out.push_back(uint8_t(c));
    be32(out, 0);  // checksum: not verified
    be32(out, uint32_t(off + body.size()));
    be32(out, uint32_t(data.size()));
    body.insert(body.end(), data.begin(), data.end());
    while (body.size() % 4) body.push_back(0);
  }
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

inline Bytes headTable() {
  Bytes h;
  be32(h, 0x00010000); be32(h, 0); be32(h, 0); be32(h, 0x5F0F3CF5);
  be16(h, 0); be16(h, 1000);
  for (int i = 0; i < 16; ++i) h.push_back(0);  // created, modified
  be16(h, uint16_t(-1000)); be16(h, uint16_t(-1000)); be16(h, 3000); be16(h, 3000);
  be16(h, 0); be16(h, 8); be16(h, 2); be16(h, 0); be16(h, 0);
  return h;
}

inline Bytes hheaTable(unsigned numGlyphs) {
  Bytes h;
  be32(h, 0x00010000);
  be16(h, 800); be16(h, uint16_t(-200)); be16(h, 0); be16(h, 1000);
  for (int i = 0; i < 11; ++i) be16(h, 0);
  be16(h, numGlyphs);
  return h;
}

inline Bytes hmtxTable(const std::vector<int>& lsb) {
  Bytes h;
  for (int l : lsb) { be16(h, 500); be16(h, uint16_t(l)); }
  return h;
}

// ── TrueType glyph builders ─────────────────────────────────────────────────

struct Pt { int x, y; bool on; };

inline Bytes simpleGlyph(const std::vector<std::vector<Pt>>& contours) {
  Bytes g;
  int xMin = 1 << 30, yMin = 1 << 30, xMax = -(1 << 30), yMax = -(1 << 30);
  std::vector<Pt> all;
  for (auto& c : contours) all.insert(all.end(), c.begin(), c.end());
  for (auto& p : all) {
    xMin = std::min(xMin, p.x); xMax = std::max(xMax, p.x);
    yMin = std::min(yMin, p.y); yMax = std::max(yMax, p.y);
  }
  be16(g, unsigned(contours.size()));
  be16(g, uint16_t(xMin)); be16(g, uint16_t(yMin)); be16(g, uint16_t(xMax)); be16(g, uint16_t(yMax));
  unsigned end = 0;
  for (auto& c : contours) { end += unsigned(c.size()); be16(g, end - 1); }
  be16(g, 0);  // no instructions
  for (auto& p : all) g.push_back(p.on ? 1 : 0);
  int px = 0;
  for (auto& p : all) { be16(g, uint16_t(p.x - px)); px = p.x; }
  int py = 0;
  for (auto& p : all) { be16(g, uint16_t(p.y - py)); py = p.y; }
  return g;
}

struct Comp {
  unsigned flags;  // MORE_COMPONENTS is added automatically
  unsigned glyph;
  int a1, a2;
  std::vector<int> m;  // F2Dot14 matrix values (1, 2 or 4)
};

inline Bytes compositeGlyph(const std::vector<Comp>& comps, int xMin = 0) {
  Bytes g;
  be16(g, uint16_t(-1));
  be16(g, uint16_t(xMin)); be16(g, 0); be16(g, 1000); be16(g, 1000);
  for (size_t i = 0; i < comps.size(); ++i) {
    const Comp& c = comps[i];
    unsigned f = c.flags | (i + 1 < comps.size() ? 0x20u : 0u);
    if (c.m.size() == 1) f |= 0x8; else if (c.m.size() == 2) f |= 0x40; else if (c.m.size() == 4) f |= 0x80;
    be16(g, f); be16(g, c.glyph);
    if (f & 1) { be16(g, uint16_t(c.a1)); be16(g, uint16_t(c.a2)); }
    else { g.push_back(uint8_t(c.a1)); g.push_back(uint8_t(c.a2)); }
    for (int v : c.m) be16(g, uint16_t(v));
  }
  return g;
}

// Wraps glyph records (indexed by glyph id) and left side bearings into a
// complete TrueType font with short loca offsets.
inline Bytes assembleTrueType(const std::vector<Bytes>& glyphs, const std::vector<int>& lsb) {
  Bytes glyf, loca;
  for (auto& g : glyphs) {
    be16(loca, unsigned(glyf.size() / 2));
    glyf.insert(glyf.end(), g.begin(), g.end());
    if (glyf.size() % 2) glyf.push_back(0);
  }
  be16(loca, unsigned(glyf.size() / 2));
  Bytes maxp;
  be32(maxp, 0x00010000); be16(maxp, unsigned(glyphs.size()));
  for (int v : {200, 20, 400, 40, 2, 0, 0, 0, 0, 0, 0, 16, 8}) be16(maxp, unsigned(v));
  return buildSfnt(0x00010000, {{"head", headTable()}, {"hhea", hheaTable(unsigned(glyphs.size()))},
                                {"hmtx", hmtxTable(lsb)}, {"maxp", maxp}, {"loca", loca},
                                {"glyf", glyf}});
}

inline Bytes buildTrueTypeFont() {
  std::vector<Bytes> glyphs;
  std::vector<int> lsb;
  auto add = [&](Bytes g, int l) { glyphs.push_back(std::move(g)); lsb.push_back(l); };
  const std::vector<std::vector<Pt>> base = {
      {{0, 0, true}, {400, 0, true}, {400, 400, false}, {0, 400, true}},
      {{100, 100, true}, {300, 100, true}, {200, 300, true}}};
  add({}, 0);                                  // 0 empty
  add(simpleGlyph(base), 0);                   // 1 base
  add(simpleGlyph({{{50, 0, true}, {350, 0, true}, {200, 300, false}}}), 20);  // 2 xMin 50, lsb 20
  enum { XY = 0x2, WORDS = 0x1, MYMETRICS = 0x200, SCALEDOFF = 0x800 };
  add(compositeGlyph({{XY | WORDS, 1, 100, -50, {}}, {XY, 1, 10, 20, {}}}), 0);          // 3 offsets
  add(compositeGlyph({{XY | WORDS, 1, 200, 200, {0x2000}}}), 0);                          // 4 scale 0.5
  add(compositeGlyph({{XY, 1, 30, 40, {0x3000, 0x6000}}}), 0);                            // 5 xy-scale
  add(compositeGlyph({{XY | WORDS, 1, 500, 100, {0x376D, 0x2000, 0xE000, 0x376D}}}), 0);  // 6 2x2 (rotation-ish)
  add(compositeGlyph({{XY, 1, 0, 0, {}}, {0, 1, 1, 0, {}}}), 0);                          // 7 point matching (1 -> 0)
  add(compositeGlyph({{XY, 2, 0, 0, {}}, {XY | MYMETRICS, 1, 5, 5, {}}}, 40), 0);        // 8 use my metrics: pp1 comes from glyph 1 (0), not this header (40)
  add(compositeGlyph({{XY | WORDS | SCALEDOFF, 1, 100, 100, {0x2000, 0x3000}}}), 0);      // 9 scaled offset
  add(compositeGlyph({{XY, 4, 10, 10, {}}, {XY, 3, 0, 0, {}}}), 0);                       // 10 nested
  add(simpleGlyph({{{101, 33, true}, {-37, 71, true}, {-9, -55, true}, {63, -101, false}}}), 0);  // 11 odd coords
  add(compositeGlyph({{XY, 11, 0, 0, {0x2000}}, {XY, 11, 3, 3, {0xE000}}, {XY, 11, 0, 0, {0x1555}}}), 0);  // 12 tie rounding
  add(compositeGlyph({{XY, 2, 0, 0, {}}}), 0);                                            // 13 composite of the shifted glyph
  add(compositeGlyph({{XY, 14, 0, 0, {}}}), 0);                                           // 14 self reference (loop)
  add(compositeGlyph({{0, 1, 9, 0, {}}}), 0);                                             // 15 bad point-matching index
  add(compositeGlyph({{XY, 2, 0, 0, {}}, {XY, 1, 5, 5, {}}}, 40), 0);                      // 16 same, no flag: header pp1 (40) shifts it
  add(compositeGlyph({{XY | MYMETRICS, 2, 0, 0, {}}}, 40), 0);                            // 17 metrics from the shifted glyph (pp1 30)
  return assembleTrueType(glyphs, lsb);
}

// ── CFF charstring assembler ────────────────────────────────────────────────

struct Tok {
  enum K { Int, Real, Op } k;
  double v = 0;
  std::string op;
  Tok(int i) : k(Int), v(i) {}
  Tok(double d) : k(Real), v(d) {}
  Tok(const char* s) : k(Op), op(s) {}
};

inline Bytes assemble(const std::vector<Tok>& t, const std::map<std::string, int>& ops) {
  Bytes b;
  for (const Tok& x : t) {
    if (x.k == Tok::Op) {
      const int code = ops.at(x.op);
      if (code >= 0x100) { b.push_back(12); b.push_back(uint8_t(code & 0xFF)); }
      else if (x.op == "hintmask" || x.op == "cntrmask") b.push_back(uint8_t(code));
      else b.push_back(uint8_t(code));
    } else if (x.k == Tok::Int || x.v == std::floor(x.v)) {
      const int v = int(x.v);
      if (v >= -107 && v <= 107) b.push_back(uint8_t(v + 139));
      else if (v >= 108 && v <= 1131) { const int w = v - 108; b.push_back(uint8_t(247 + (w >> 8))); b.push_back(uint8_t(w)); }
      else if (v <= -108 && v >= -1131) { const int w = -v - 108; b.push_back(uint8_t(251 + (w >> 8))); b.push_back(uint8_t(w)); }
      else { b.push_back(28); be16(b, uint16_t(v)); }
    } else {
      b.push_back(255);
      be32(b, uint32_t(int32_t(std::lround(x.v * 65536.0))));
    }
  }
  return b;
}

inline Bytes indexOf(const std::vector<Bytes>& items) {
  Bytes b;
  be16(b, unsigned(items.size()));
  if (items.empty()) return b;
  b.push_back(2);  // offSize
  unsigned off = 1;
  be16(b, off);
  for (auto& it : items) { off += unsigned(it.size()); be16(b, off); }
  for (auto& it : items) b.insert(b.end(), it.begin(), it.end());
  return b;
}

inline void dictInt(Bytes& d, int v) { d.push_back(29); be32(d, uint32_t(v)); }

inline const std::map<std::string, int>& cffOps() {
  static const std::map<std::string, int> ops = {
      {"hstem", 1}, {"vstem", 3}, {"vmoveto", 4}, {"rlineto", 5}, {"hlineto", 6}, {"vlineto", 7},
      {"rrcurveto", 8}, {"callsubr", 10}, {"return", 11}, {"endchar", 14}, {"hstemhm", 18},
      {"hintmask", 19}, {"cntrmask", 20}, {"rmoveto", 21}, {"hmoveto", 22}, {"vstemhm", 23},
      {"rcurveline", 24}, {"rlinecurve", 25}, {"vvcurveto", 26}, {"hhcurveto", 27},
      {"callgsubr", 29}, {"vhcurveto", 30}, {"hvcurveto", 31}, {"and", 0x103}, {"or", 0x104},
      {"not", 0x105}, {"abs", 0x109}, {"add", 0x10A}, {"sub", 0x10B}, {"div", 0x10C},
      {"neg", 0x10E}, {"eq", 0x10F}, {"drop", 0x112}, {"put", 0x114}, {"get", 0x115},
      {"ifelse", 0x116}, {"mul", 0x118}, {"sqrt", 0x11A}, {"dup", 0x11B}, {"exch", 0x11C},
      {"index", 0x11D}, {"roll", 0x11E}, {"hflex", 0x122}, {"flex", 0x123}, {"hflex1", 0x124},
      {"flex1", 0x125}};
  return ops;
}

// Wraps charstrings (indexed by glyph id) and subroutines into a complete
// OpenType-CFF font. Layout is fixed so the Top DICT offsets can be computed.
inline Bytes assembleCff(const std::vector<Bytes>& cs, const std::vector<Bytes>& gsubrs,
                         const std::vector<Bytes>& lsubrs) {
  const Bytes name = indexOf({Bytes{'T'}});
  const Bytes strings = indexOf({});
  const Bytes gs = indexOf(gsubrs);
  const Bytes css = indexOf(cs);
  const Bytes ls = indexOf(lsubrs);
  Bytes top;  // fixed-size dict: 5+1 + 5+5+1 bytes
  const size_t topIdxSize = 2 + 1 + 2 * 2 + 17;
  const size_t csOff = 4 + name.size() + topIdxSize + strings.size() + gs.size();
  const size_t privOff = csOff + css.size();
  dictInt(top, int(csOff)); top.push_back(17);
  dictInt(top, 6); dictInt(top, int(privOff)); top.push_back(18);
  assert(top.size() == 17);
  Bytes priv;
  dictInt(priv, 6); priv.push_back(19);  // Subrs offset: right after this DICT
  Bytes cff = {1, 0, 4, 2};
  cff.insert(cff.end(), name.begin(), name.end());
  const Bytes topIdx = indexOf({top});
  assert(topIdx.size() == topIdxSize);
  cff.insert(cff.end(), topIdx.begin(), topIdx.end());
  cff.insert(cff.end(), strings.begin(), strings.end());
  cff.insert(cff.end(), gs.begin(), gs.end());
  cff.insert(cff.end(), css.begin(), css.end());
  assert(cff.size() == privOff);
  cff.insert(cff.end(), priv.begin(), priv.end());
  cff.insert(cff.end(), ls.begin(), ls.end());

  Bytes maxp;
  be32(maxp, 0x00005000); be16(maxp, unsigned(cs.size()));
  return buildSfnt(0x4F54544F, {{"CFF ", cff}, {"head", headTable()},
                                {"hhea", hheaTable(unsigned(cs.size()))},
                                {"hmtx", hmtxTable(std::vector<int>(cs.size(), 0))},
                                {"maxp", maxp}});
}

inline Bytes buildCffFont() {
  const std::map<std::string, int>& ops = cffOps();
  auto A = [&](std::vector<Tok> t) { return assemble(t, ops); };
  std::vector<Bytes> cs(130, A({"endchar"}));
  // Subrs: bias 107 for < 1240 subrs, so subr n is called as (n - 107).
  std::vector<Bytes> lsubrs = {A({10, "hlineto", "return"}), A({-20, "vlineto", "return"}),
                               A({0, -107 + 0, "callsubr", "return"})};  // subr 2 calls subr 0 (nested)
  std::vector<Bytes> gsubrs = {A({30, 30, "rlineto", "return"}),
                               A({-107 + 1, "callsubr", "return"})};
  cs[1] = A({200, 100, "rmoveto", 100, "hlineto", 100, "vlineto", -100, "hlineto", "endchar"});
  // width argument + hint stems + hintmask
  cs[2] = A({50, 10, 20, "hstemhm", 5, 10, "vstemhm", "hintmask", 0, 0, 40, 0, "rmoveto", 80,
             "hlineto", 80, "vlineto", -80, "hlineto", "endchar"});
  cs[3] = A({0, 0, "rmoveto", 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, "flex1",
             "endchar"});                                         // flex1, |dx| > |dy|
  cs[4] = A({0, 0, "rmoveto", 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 11, "flex1",
             "endchar"});                                         // flex1, |dy| >= |dx|
  cs[5] = A({0, 0, "rmoveto", 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, "flex",
             "endchar"});
  cs[6] = A({0, 0, "rmoveto", 10, 20, 30, 40, 50, 60, 70, "hflex", "endchar"});
  cs[7] = A({0, 0, "rmoveto", 10, 20, 30, 40, 50, 60, 70, 80, 90, "hflex1", "endchar"});
  // subr calls: local subr n is addressed as n - 107.
  cs[8] = A({10, 10, "rmoveto", -107, "callsubr", -106, "callsubr", -105, "callsubr", -107, "callgsubr",
             -106, "callgsubr", "endchar"});
  // Arithmetic, storage and stack operators, one family per glyph so a failure
  // names the operator. Every stack is balanced into whole (dx, dy) pairs.
  cs[9] = A({0, 0, "rmoveto", 10, 20, "add", 5, "sub", 100, 7, "div", "rlineto", "endchar"});
  cs[21] = A({0, 0, "rmoveto", 3, 4, "mul", 6, "neg", "abs", "rlineto", "endchar"});
  cs[22] = A({0, 0, "rmoveto", 1, 2, 3, 4, 4, 1, "roll", "rlineto", "rlineto", "endchar"});
  cs[23] = A({0, 0, "rmoveto", 5, "dup", "rlineto", 7, 8, "exch", "rlineto", 4, 5, 1, "index",
              "exch", "drop", "rlineto", "endchar"});
  cs[24] = A({0, 0, "rmoveto", 30, 0, "put", 40, 1, "put", 0, "get", 1, "get", "rlineto",
              "endchar"});
  cs[25] = A({0, 0, "rmoveto", 10, 20, 1, 2, "ifelse", 5, "rlineto", 3, 3, "eq", 7, "rlineto",
              1, 0, "and", 1, 0, "or", "rlineto", 0, "not", 5, "rlineto", 9, "sqrt", 2,
              "rlineto", "endchar"});
  // fractional operands
  cs[10] = A({10.5, 20.25, "rmoveto", 30.75, 0.5, "rlineto", -10.125, 40.5, 0.25, -0.75, 2.5,
              3.5, "rrcurveto", 10.5, "hlineto", "endchar"});
  // zero-length lines and an explicit closing line back to the start
  cs[11] = A({0, 0, "rmoveto", 0, "hlineto", 50, "hlineto", 0, "vlineto", 50, "vlineto", -50,
              "hlineto", 0, "vlineto", -50, "vlineto", "endchar"});
  // curve operators with their optional extra operand
  cs[12] = A({0, 0, "rmoveto", 10, 20, 30, 40, 50, "hvcurveto", 5, 10, 20, 30, 40, 50, 60, 70,
              80, "vhcurveto", 7, 10, 20, 30, 40, "hhcurveto", 8, 10, 20, 30, 40, "vvcurveto",
              10, 20, 30, 40, 50, 60, 70, 80, "rcurveline", 5, 6, 7, 8, 10, 20, 30, 40, 50, 60,
              "rlinecurve", "endchar"});
  // 12 stems => a two-byte hintmask, and counter masks
  cs[13] = A({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, "hstemhm", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10,
              11, 12, "vstemhm", "hintmask", 0, 0, 0, 0, 100, 100, "rmoveto", 20, "hlineto", 20,
              "vlineto", "cntrmask", 0, 0, 0, 0, -20, "hlineto", "endchar"});
  // moveto twice, a lone moveto, drawing a second contour
  cs[14] = A({10, 10, "rmoveto", 20, 20, "rmoveto", 30, "hlineto", 30, "vlineto", 40, 40,
              "rmoveto", 50, 50, "rmoveto", 10, "hlineto", 10, "vlineto", "endchar"});
  // seac: base 'A' (SID 34), accent 'acute' (SID 125), accent offset (30, 40)
  cs[15] = A({30, 40, 65, 194, "endchar"});
  cs[16] = A({700, 30, 40, 65, 194, "endchar"});  // same with a width
  cs[34] = A({100, 100, "rmoveto", 300, "hlineto", -150, 250, "rlineto", "endchar"});
  cs[125] = A({0, 0, "rmoveto", 50, "hlineto", 50, "vlineto", -50, "hlineto", "endchar"});
  // rejected by both: operand stack overflow, runaway recursion, bad subr index
  {
    std::vector<Tok> t;
    for (int i = 0; i < 49; ++i) t.push_back(Tok(i));
    t.push_back("rlineto");
    cs[17] = A(t);
  }
  cs[18] = A({-105, "callsubr", "endchar"});     // subr 2 -> subr 0 -> ... fine (nesting 2)
  cs[19] = A({100, "callsubr", "endchar"});      // index out of range
  cs[20] = A({0, "rmoveto", "endchar"});         // too few operands

  return assembleCff(cs, gsubrs, lsubrs);
}


}  // namespace synth
