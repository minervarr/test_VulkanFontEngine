// fuzz_test — T8: our own fuzzer for the first-party font reader.
//
// No libFuzzer, no FreeType: a seeded, reproducible mutation loop over
//   * the synthetic fonts of synth_fonts.hh,
//   * a spread of the real fonts under argv[1],
//   * ADVERSARIAL fonts built here: composite fan-out bombs (8^12 expansions),
//     composite loops, runaway subroutine recursion, exponential subroutine
//     fan-out, a seac that names itself, 100 stems.
// Every mutant goes through Font::parse, loadOutline on several glyphs, the
// cmap, hmtx and name lookups.
//
// What "passing" means (all asserted, not just observed):
//   * no crash and no sanitizer report — build with -fsanitize=address,undefined;
//   * the adversarial fonts are REFUSED (they must hit a limit, not succeed);
//   * time per mutant stays under 2 s (a hang would not);
//   * memory per mutant stays bounded: peak live bytes <= 64 MiB and no single
//     allocation > 16 MiB, measured by replacing operator new.
//
// Usage: fuzz_test [fontsDir] [iterations=40000] [seed=1]
// Exit: 0 ok, 1 limit broken, 77 no fonts.

#undef NDEBUG
#include <cassert>

#include "glyph_outline.hh"
#include "synth_fonts.hh"
#include "outline_walk.hh"
#include "shaper.hh"
#include "variation.hh"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <string>
#include <vector>

// ── memory accounting: every allocation of this process goes through here ────
namespace {
size_t g_live = 0, g_peak = 0, g_maxSingle = 0;
constexpr size_t kHdr = 16;
}  // namespace

void* operator new(size_t n) {
  void* p = std::malloc(n + kHdr);
  if (!p) throw std::bad_alloc();
  *static_cast<size_t*>(p) = n;
  g_live += n;
  if (g_live > g_peak) g_peak = g_live;
  if (n > g_maxSingle) g_maxSingle = n;
  return static_cast<char*>(p) + kHdr;
}
void* operator new[](size_t n) { return operator new(n); }
void operator delete(void* q) noexcept {
  if (!q) return;
  void* p = static_cast<char*>(q) - kHdr;
  g_live -= *static_cast<size_t*>(p);
  std::free(p);
}
void operator delete[](void* q) noexcept { operator delete(q); }
void operator delete(void* q, size_t) noexcept { operator delete(q); }
void operator delete[](void* q, size_t) noexcept { operator delete(q); }

namespace fs = std::filesystem;
using namespace vfe::sfnt;
using synth::Bytes;

namespace {

constexpr size_t kPeakLimit = 64u << 20;
constexpr size_t kSingleLimit = 16u << 20;
constexpr double kTimeLimit = 2.0;

uint64_t g_rng = 1;
uint64_t rnd() {
  g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
  return g_rng;
}
size_t rndBelow(size_t n) { return n ? size_t(rnd() % n) : 0; }

Bytes readFile(const fs::path& p) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return {};
  const std::streamsize n = f.tellg();
  f.seekg(0);
  Bytes b(static_cast<size_t>(n));
  f.read(reinterpret_cast<char*>(b.data()), n);
  return b;
}

// ── adversarial seeds ───────────────────────────────────────────────────────

struct Adversary { std::string name; Bytes font; std::vector<uint32_t> glyphs; };

std::vector<Adversary> adversaries() {
  using synth::Tok;
  std::vector<Adversary> out;
  const auto& ops = synth::cffOps();
  auto A = [&](std::vector<Tok> t) { return synth::assemble(t, ops); };

  {  // 8 references per level, 12 levels: 8^12 components if nothing stops it
    std::vector<Bytes> g;
    std::vector<int> lsb;
    g.push_back({});
    g.push_back(synth::simpleGlyph({{{0, 0, true}, {10, 0, true}, {0, 10, true}}}));
    for (int i = 2; i < 14; ++i) {
      std::vector<synth::Comp> c;
      for (int k = 0; k < 8; ++k) c.push_back({0x2, unsigned(i - 1), k, k, {}});
      g.push_back(synth::compositeGlyph(c));
    }
    lsb.assign(g.size(), 0);
    out.push_back({"tt composite fan-out bomb", synth::assembleTrueType(g, lsb), {13}});
  }
  {  // mutual recursion 2 <-> 3 and a self reference
    std::vector<Bytes> g = {{}, synth::simpleGlyph({{{0, 0, true}, {10, 0, true}, {0, 10, true}}}),
                            synth::compositeGlyph({{0x2, 3, 0, 0, {}}}),
                            synth::compositeGlyph({{0x2, 2, 0, 0, {}}}),
                            synth::compositeGlyph({{0x2, 4, 0, 0, {}}})};
    out.push_back({"tt composite loops", synth::assembleTrueType(g, std::vector<int>(g.size(), 0)), {2, 3, 4}});
  }
  {  // runaway recursion: local subr 0 calls itself
    std::vector<Bytes> cs(4, A({"endchar"}));
    cs[1] = A({-107, "callsubr", "endchar"});
    std::vector<Bytes> ls = {A({-107, "callsubr", "return"})};
    out.push_back({"cff self-recursive subr", synth::assembleCff(cs, {}, ls), {1}});
  }
  {  // exponential fan-out: each global subr calls the next one ten times
    std::vector<Bytes> gs;
    for (int i = 0; i < 9; ++i) {
      std::vector<Tok> t;
      for (int k = 0; k < 10; ++k) { t.push_back(Tok(i + 1 - 107)); t.push_back("callgsubr"); }
      t.push_back("return");
      gs.push_back(A(t));
    }
    gs.push_back(A({"return"}));  // leaf draws nothing, so only the work cap can stop it
    std::vector<Bytes> cs(4, A({"endchar"}));
    cs[1] = A({0, 0, "rmoveto", -107, "callgsubr", "endchar"});
    out.push_back({"cff exponential subr fan-out", synth::assembleCff(cs, gs, {}), {1}});
  }
  {  // seac whose base names the glyph itself (ISOAdobe: 'A' = SID 34 = glyph 34)
    std::vector<Bytes> cs(130, A({"endchar"}));
    cs[34] = A({0, 0, 65, 65, "endchar"});
    out.push_back({"cff seac naming itself", synth::assembleCff(cs, {}, {}), {34}});
  }
  {  // 100 stems then a hintmask
    std::vector<Tok> t;
    for (int i = 0; i < 100; ++i) { t.push_back(Tok(1)); t.push_back(Tok(2)); t.push_back("hstem"); }
    t.push_back("hintmask"); t.push_back(0); t.push_back("endchar");
    std::vector<Bytes> cs(4, A({"endchar"}));
    cs[1] = A(t);
    out.push_back({"cff 100 stems", synth::assembleCff(cs, {}, {}), {1}});
  }
  {  // 49 operands
    std::vector<Tok> t;
    for (int i = 0; i < 49; ++i) t.push_back(Tok(i));
    t.push_back("rlineto");
    std::vector<Bytes> cs(4, A({"endchar"}));
    cs[1] = A(t);
    out.push_back({"cff operand stack overflow", synth::assembleCff(cs, {}, {}), {1}});
  }
  return out;
}

// ── exercising one candidate font ───────────────────────────────────────────

struct Stats {
  long mutants = 0, parsed = 0, glyphsTried = 0, glyphsOk = 0;
  double worstSec = 0;
  size_t worstPeak = 0, worstSingle = 0;
  std::map<std::string, long> errors;  // why outlines were refused
  long limitHits = 0;
};

void exercise(const Bytes& b, Stats& st, bool expectRefusal, const std::vector<uint32_t>& forced,
              const char* label) {
  const auto t0 = std::chrono::steady_clock::now();
  g_peak = g_live;
  g_maxSingle = 0;
  ++st.mutants;
  Font f;
  if (Font::parse(b.data(), b.size(), uint32_t(rndBelow(3)) , f)) {
    ++st.parsed;
    std::vector<uint32_t> gl = forced;
    const uint32_t n = f.numGlyphs();
    gl.push_back(0); gl.push_back(n - 1);
    for (int i = 0; i < 6; ++i) gl.push_back(uint32_t(rndBelow(size_t(n) + 4)));
    Outline o;
    for (uint32_t g : gl) {
      std::string err;
      ++st.glyphsTried;
      if (loadOutline(f, g, o, &err)) {
        ++st.glyphsOk;
        // A loaded outline must be internally consistent.
        for (size_t i = 0; i < o.contourEnds.size(); ++i) {
          assert(o.contourEnds[i] < o.points.size());
          assert(i == 0 || o.contourEnds[i] > o.contourEnds[i - 1]);
        }
        // The product loads SCALED (up to RasterFace::kMaxRenderPx = 4096 px) and
        // walks the result; a hostile font must not overflow either step.
        Outline os;
        const Scale hostile = Scale::forPpem(4096, f.unitsPerEm());
        if (loadOutline(f, g, os, nullptr, hostile)) {
          assert(os.points.size() == o.points.size() && os.contourEnds == o.contourEnds);
          struct Null { void moveTo(int32_t, int32_t) {} void lineTo(int32_t, int32_t) {}
                        void conicTo(int32_t, int32_t, int32_t, int32_t) {}
                        void cubicTo(int32_t, int32_t, int32_t, int32_t, int32_t, int32_t) {} } nul;
          vfe::walkOutline(os, nul);
        }
      } else {
        assert(o.points.empty());
        ++st.errors[err];
      }
    }
    if (expectRefusal) {
      bool anyForcedRefused = false;
      for (uint32_t g : forced) {
        Outline o2;
        anyForcedRefused |= !loadOutline(f, g, o2);
      }
      if (!anyForcedRefused) {
        std::printf("FAIL adversary '%s' was ACCEPTED: no limit stopped it\n", label);
        std::exit(1);
      }
    }
    {
      // Layout: shape hostile text with every feature the product knows; it may
      // refuse, it must not crash, leak, or run away (limits are in shaper.cc).
      vfe::shape::Shaper sh;
      sh.init(f);
      vfe::shape::Options opt;
      opt.features = vfe::shape::defaultFeatures();
      for (const char* t : {"liga", "dlig", "smcp", "salt", "ss01", "onum", "frac", "aalt"})
        opt.features.push_back({tag(t[0], t[1], t[2], t[3]), uint32_t(1 + rndBelow(3))});
      uint32_t cps[24];
      const size_t nc = 1 + rndBelow(24);
      for (size_t i = 0; i < nc; ++i)
        cps[i] = rnd() % 5 ? uint32_t(0x20 + rnd() % 0x5F) : uint32_t(0x300 + rnd() % 0x70);
      vfe::shape::Result res;
      sh.shape(cps, nc, opt, res);
      VMetric vm;
      f.vmtx(uint32_t(rnd()), vm);
    }
    {
      // Variations: a hostile fvar/avar/gvar/HVAR may refuse (init false) but
      // must not crash, leak or run away, at an extreme and at a random position.
      vfe::sfnt::VarFont vf;
      if (vf.init(f)) {
        for (int k = 0; k < 3; ++k) {
          std::vector<int32_t> design;
          for (const auto& a : vf.axes())
            design.push_back(k == 0 ? a.minimum : k == 1 ? a.maximum
                                    : int32_t(a.minimum + int64_t(rnd() % 10001) * (int64_t(a.maximum) - a.minimum) / 10000));
          vfe::sfnt::Instance inst;
          if (!vf.instance(design.data(), design.size(), inst)) continue;
          const vfe::sfnt::VarView view{&vf, &inst};
          Outline vo;
          for (int i = 0; i < 6; ++i) {
            const uint32_t g = uint32_t(rndBelow(size_t(f.numGlyphs()) + 2));
            vfe::sfnt::loadOutline(f, g, vo, nullptr, k == 2 ? Scale::forPpem(24, f.unitsPerEm()) : Scale(), &view);
            vf.advanceDelta(g, inst);
          }
        }
      }
    }
    HMetric m;
    f.hmtx(uint32_t(rnd()), m);
    for (int i = 0; i < 12; ++i) f.glyphForCodepoint(uint32_t(rnd() % 0x120000));
    f.glyphForCodepoint(0xFFFF); f.glyphForCodepoint(0x10FFFF);
    for (uint16_t id : {1, 2, 4, 6}) f.name(id);
  }
  Font::faceCount(b.data(), b.size());
  const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  if (sec > st.worstSec)  // keep the slowest mutant so far for profiling
    if (const char* dump = std::getenv("VFE_FUZZ_DUMP"))
      if (FILE* fp = std::fopen(dump, "wb")) { std::fwrite(b.data(), 1, b.size(), fp); std::fclose(fp); }
  st.worstSec = std::max(st.worstSec, sec);
  st.worstPeak = std::max(st.worstPeak, g_peak - (g_peak >= g_live ? 0 : 0));
  st.worstSingle = std::max(st.worstSingle, g_maxSingle);
  if (sec > kTimeLimit || g_peak > kPeakLimit + g_live || g_maxSingle > kSingleLimit) {
    std::printf("FAIL %s: time %.3fs, peak %zu B, largest allocation %zu B\n", label, sec, g_peak,
                g_maxSingle);
    if (const char* dump = std::getenv("VFE_FUZZ_DUMP")) {  // keep the offender for debugging
      if (FILE* fp = std::fopen(dump, "wb")) { std::fwrite(b.data(), 1, b.size(), fp); std::fclose(fp); }
    }
    std::exit(1);
  }
}

// ── mutation ────────────────────────────────────────────────────────────────

struct Region { size_t off, len; bool layout = false; };

std::vector<Region> tablesOf(const Bytes& b) {
  std::vector<Region> r;
  Font f;
  if (!Font::parse(b.data(), b.size(), 0, f)) return r;
  const char* names[] = {"head", "maxp", "hhea", "hmtx", "cmap", "OS/2", "name", "loca", "glyf",
                         "CFF ", "vhea", "vmtx", "GSUB", "GPOS", "GDEF", "fvar", "avar", "gvar", "HVAR"};
  for (const char* n : names) {
    ByteView v = f.table(tag(n[0], n[1], n[2], n[3]));
    if (v.empty()) continue;
    const bool layout = n[0] == 'G' || n[0] == 'f' || n[0] == 'a' || n[0] == 'g' || n[0] == 'H';
    r.push_back({size_t(v.data() - b.data()), v.size(), layout});
  }
  return r;
}

uint8_t interesting() {
  static const uint8_t v[] = {0, 1, 2, 0x7F, 0x80, 0xFE, 0xFF};
  return v[rndBelow(sizeof v)];
}

Bytes mutate(const Bytes& seed, const std::vector<Region>& tables) {
  Bytes b = seed;
  if (b.empty()) return b;
  switch (rndBelow(9)) {
    case 0:  // random bit flips anywhere
      for (size_t k = 1 + rndBelow(8); k--;) b[rndBelow(b.size())] ^= uint8_t(1u << rndBelow(8));
      break;
    case 1:  // a few bytes at the START of one table (headers, INDEX counts, loca)
    case 2: {
      if (tables.empty()) break;
      const Region& r = tables[rndBelow(tables.size())];
      const size_t span = std::min<size_t>(r.len, 64);
      for (size_t k = 1 + rndBelow(6); k--;)
        b[r.off + rndBelow(span)] = rnd() & 1 ? interesting() : uint8_t(rnd());
      break;
    }
    case 3: {  // bytes anywhere inside one table
      if (tables.empty()) break;
      const Region& r = tables[rndBelow(tables.size())];
      for (size_t k = 1 + rndBelow(6); k--;) b[r.off + rndBelow(r.len)] = uint8_t(rnd());
      break;
    }
    case 4: {  // the directory: extreme offsets and lengths
      if (b.size() < 28) break;
      const size_t nt = std::min<size_t>(((b[4] << 8) | b[5]), (b.size() - 12) / 16);
      if (!nt) break;
      const size_t rec = 12 + rndBelow(nt) * 16 + 8 + (rnd() & 4);  // offset or length field
      static const uint32_t big[] = {0, 1, 0x7FFFFFFF, 0xFFFFFFFF, 0xFFFFFFF0, 0x10000};
      const uint32_t v = rnd() & 1 ? big[rndBelow(6)] : uint32_t(rnd());
      for (int k = 0; k < 4; ++k) b[rec + size_t(k)] = uint8_t(v >> (24 - 8 * k));
      break;
    }
    case 5:  // truncate
      b.resize(rndBelow(b.size()));
      break;
    case 7:
    case 8: {  // layout tables only (GSUB/GPOS/GDEF): offsets, counts, coverage
      std::vector<const Region*> lay;
      for (const Region& r : tables) if (r.layout) lay.push_back(&r);
      if (lay.empty()) break;
      const Region& r = *lay[rndBelow(lay.size())];
      for (size_t k = 1 + rndBelow(10); k--;) {
        // Half the time near the start (list headers), half anywhere.
        const size_t at = rnd() & 1 ? rndBelow(std::min<size_t>(r.len, 256)) : rndBelow(r.len);
        b[r.off + at] = rnd() & 1 ? interesting() : uint8_t(rnd());
      }
      break;
    }
    case 6: {  // splice a chunk from elsewhere over a table start
      if (tables.empty()) break;
      const Region& r = tables[rndBelow(tables.size())];
      const size_t len = std::min<size_t>(1 + rndBelow(32), b.size());
      const size_t from = rndBelow(b.size() - len + 1);
      for (size_t k = 0; k < len && r.off + k < b.size(); ++k) b[r.off + k] = seed[from + k];
      break;
    }
  }
  return b;
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path root = argc > 1 ? argv[1] : "assets/fonts";
  const long iterations = argc > 2 ? std::atol(argv[2]) : 40000;
  const uint64_t seed = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 1;
  g_rng = seed * 0x9E3779B97F4A7C15ull + 1;

  Stats st;
  // 1. adversarial fonts: each must be refused, quickly and cheaply.
  for (const auto& a : adversaries()) {
    exercise(a.font, st, /*expectRefusal=*/true, a.glyphs, a.name.c_str());
    // Say WHICH limit stopped it: a refusal for an unrelated reason would make
    // the adversary a vacuous test.
    Font af;
    std::string why = "(parse failed)";
    if (Font::parse(a.font.data(), a.font.size(), 0, af)) {
      Outline o;
      for (uint32_t g : a.glyphs) {
        std::string e;
        if (!loadOutline(af, g, o, &e)) { why = e; break; }
      }
    }
    std::printf("adversary refused: %-32s by '%s' (peak %zu B)\n", a.name.c_str(), why.c_str(), g_peak);
  }

  // 2. seeds: synthetic + a spread of real fonts.
  std::vector<std::pair<std::string, Bytes>> seeds;
  seeds.push_back({"synthetic truetype", synth::buildTrueTypeFont()});
  seeds.push_back({"synthetic cff", synth::buildCffFont()});
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file()) continue;
    const std::string e = it->path().extension().string();
    if ((e == ".otf" || e == ".ttf") && it->file_size() <= (4u << 20)) files.push_back(it->path());
  }
  std::sort(files.begin(), files.end());
  if (files.empty() && seeds.size() == 2 && argc > 1) {
    std::printf("fuzz_test: no fonts under %s (skipped)\n", root.string().c_str());
    return 77;
  }
  const size_t want = std::min<size_t>(files.size(), 16);
  for (size_t i = 0; i < want; ++i) {
    const fs::path& p = files[i * files.size() / want];
    seeds.push_back({p.filename().string(), readFile(p)});
  }

  if (const char* ve = std::getenv("VFE_TEST_VARFONTS_DIR")) {  // variable fonts as seeds (':' separated)
    std::string list = ve, part;
    for (size_t i = 0; i <= list.size(); ++i) {
      if (i < list.size() && list[i] != ':') { part += list[i]; continue; }
      std::error_code ec2;
      size_t taken = 0;
      for (fs::recursive_directory_iterator it(part, ec2), end; !ec2 && it != end && taken < 3; it.increment(ec2)) {
        const std::string e = it->path().extension().string();
        if (it->is_regular_file() && (e == ".ttf" || e == ".otf") && it->file_size() <= (4u << 20)) {
          Font probe;
          Bytes bytes = readFile(it->path());
          if (Font::parse(bytes.data(), bytes.size(), 0, probe) && !probe.table(tag('f', 'v', 'a', 'r')).empty()) {
            seeds.push_back({it->path().filename().string(), std::move(bytes)});
            ++taken;
          }
        }
      }
      part.clear();
    }
  }

  std::vector<std::vector<Region>> regions;
  for (auto& s : seeds) regions.push_back(tablesOf(s.second));

  // 3. the mutation loop.
  for (long i = 0; i < iterations; ++i) {
    const size_t si = rndBelow(seeds.size());
    const Bytes m = mutate(seeds[si].second, regions[si]);
    exercise(m, st, false, {}, seeds[si].first.c_str());
  }

  std::printf("fuzz_test: seed=%llu iterations=%ld seeds=%zu (2 synthetic + %zu real)\n",
              (unsigned long long)seed, iterations, seeds.size(), seeds.size() - 2);
  std::printf("  mutants run: %ld, parsed: %ld, glyph loads tried: %ld, accepted: %ld\n",
              st.mutants, st.parsed, st.glyphsTried, st.glyphsOk);
  std::printf("  worst time per mutant: %.4f s (limit %.1f s)\n", st.worstSec, kTimeLimit);
  std::printf("  worst peak live memory per mutant: %zu B (limit %zu B)\n", st.worstPeak, kPeakLimit);
  std::printf("  largest single allocation: %zu B (limit %zu B)\n", st.worstSingle, kSingleLimit);
  std::printf("  refusal reasons seen:\n");
  for (const auto& [why, n] : st.errors) std::printf("    %8ld  %s\n", n, why.c_str());
  std::printf("fuzz_test: ok\n");
  return 0;
}
