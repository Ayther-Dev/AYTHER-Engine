// Spec 014, IR-8.14 (DT-13): the pair matcher gives the same recognition as
// the reference matcher (match_drawing_v2 over every Drawing), R-18.
//
// Random catalogs cut from random planes with a small tile alphabet (many
// repeated placements), clipped by the screen and the Window, with quorum,
// free palette, mirror and consumed cells. Without the anchor fallback the
// pair matcher must differ: the fallback is what makes it complete.

#include "ayther_core_ffi.h"
#include "session/frame_observation.h"
#include "session/plane_set_match_v2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace ayther::session;

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    ++failures;
  }
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

struct Rng {
  std::uint64_t s;
  std::uint64_t next() {
    s ^= s << 13U;
    s ^= s >> 7U;
    s ^= s << 17U;
    return s;
  }
  int below(int n) {
    return static_cast<int>(next() % static_cast<std::uint64_t>(n));
  }
  bool chance(int percent) { return below(100) < percent; }
};

constexpr int kPlaneW = 64;
constexpr int kPlaneH = 32;

std::uint64_t tile_hash(std::uint32_t id) {
  std::array<std::uint8_t, 32> tile{};
  tile[0] = static_cast<std::uint8_t>(id & 0xFFU);
  tile[1] = static_cast<std::uint8_t>((id >> 8U) & 0xFFU);
  tile[3] = 0x5AU; // never transparent
  return ayther_plane_cell_content_hash_v2(tile.data());
}

std::uint64_t blank_hash() {
  const std::array<std::uint8_t, 32> zero{};
  return ayther_plane_cell_content_hash_v2(zero.data());
}

struct Cell {
  std::uint64_t hash = 0;
  std::uint8_t palette = 0;
  bool h_flip = false;
  bool v_flip = false;
  bool transparent = false;
};

struct Trial {
  std::vector<Cell> planes[2];
  int alphabet = 3;
  int scroll_x[2] = {0, 0};
  int scroll_y[2] = {0, 0};
  FrameObservation obs;
  DrawingCatalogV2 catalog;
  std::vector<std::uint8_t> consumed;
};

/// Screen coordinate of plane coordinate `p` (pixels) scrolled by `scroll`
/// on a plane `size` pixels long: in [-8, size - 8).
int screen_of(int p, int scroll, int size) {
  int v = (p - scroll) % size;
  if (v < 0) {
    v += size;
  }
  return v >= size - 8 ? v - size : v;
}

Cell random_cell(Rng &rng, int alphabet) {
  Cell c;
  if (rng.chance(20)) {
    c.hash = blank_hash();
    c.transparent = true;
    return c;
  }
  c.hash = tile_hash(static_cast<std::uint32_t>(rng.below(alphabet)));
  c.palette = static_cast<std::uint8_t>(rng.chance(70) ? 0 : rng.below(4));
  c.h_flip = rng.chance(10);
  c.v_flip = rng.chance(5);
  return c;
}

/// The observation of `t.planes` at the trial's scroll and Window. With
/// `row_shift`, plane B's first four rows sit 8 px further right: a per-line
/// scroll, so the plane's scroll is not uniform.
void observe(Trial &t, bool row_shift = false) {
  t.obs.cells.clear();
  for (int plane = 0; plane < 2; ++plane) {
    const int sx = t.scroll_x[plane];
    const int sy = t.scroll_y[plane];
    for (int py = 0; py < kPlaneH; ++py) {
      const int shift = row_shift && plane == 1 && py < 4 ? 8 : 0;
      for (int px = 0; px < kPlaneW; ++px) {
        const Cell &c =
            t.planes[plane][static_cast<std::size_t>(py * kPlaneW + px)];
        ObservedCellV2 o{};
        o.content_hash = c.hash;
        o.plane = static_cast<std::uint8_t>(plane);
        o.palette = c.palette;
        o.h_flip = c.h_flip;
        o.v_flip = c.v_flip;
        o.plane_x = px;
        o.plane_y = py;
        o.screen_x = screen_of(px * 8 + shift, sx, kPlaneW * 8);
        o.screen_y = screen_of(py * 8, sy, kPlaneH * 8);
        o.transparent = c.transparent;
        o.visible = true;
        o.visibility_reason = CellVisibilityReason::Visible;
        if (c.transparent) {
          o.visible = false;
          o.visibility_reason = CellVisibilityReason::Transparent;
        } else if (!is_cell_in_active_area(o.screen_x, o.screen_y,
                                           t.obs.mode)) {
          o.visible = false;
          o.visibility_reason = CellVisibilityReason::OffScreen;
        } else if (plane == 0 &&
                   t.obs.window.overlaps(o.screen_x, o.screen_y, 8, 8)) {
          o.visible = false;
          o.visibility_reason = CellVisibilityReason::Window;
        }
        t.obs.cells.push_back(o);
      }
    }
  }
}

WindowRect random_window(Rng &rng, const VideoMode &mode) {
  if (rng.chance(50)) {
    return WindowRect{0, 0, mode.active_width, 8 * (1 + rng.below(6))};
  }
  return WindowRect{0, 0, 8 * (1 + rng.below(8)), mode.active_height};
}

Trial make_trial(Rng &rng) {
  Trial t;
  const int alphabet = 3 + rng.below(5);
  t.alphabet = alphabet;
  for (auto &plane : t.planes) {
    plane.resize(static_cast<std::size_t>(kPlaneW * kPlaneH));
    for (Cell &c : plane) {
      c = random_cell(rng, alphabet);
    }
  }

  t.obs.mode = VideoMode{};
  if (rng.chance(30)) {
    // A Window band at the top or on the left (plane A only).
    t.obs.window = random_window(rng, t.obs.mode);
  }
  for (int plane = 0; plane < 2; ++plane) {
    t.scroll_x[plane] = rng.below(kPlaneW * 8);
    t.scroll_y[plane] = rng.below(kPlaneH * 8);
  }
  observe(t);

  t.consumed.assign(t.obs.cells.size(), 0);
  if (rng.chance(30)) {
    for (auto &c : t.consumed) {
      c = rng.chance(5) ? 1 : 0;
    }
  }

  for (int d = 0; d < 40; ++d) {
    const int plane = rng.below(2);
    const int w = 1 + rng.below(6);
    const int h = 1 + rng.below(5);
    const int ox = rng.below(kPlaneW);
    const int oy = rng.below(kPlaneH);
    DrawingOptionsV2 opt{};
    if (rng.chance(30)) {
      opt.quorum_enabled = true;
      opt.quorum_percent = static_cast<std::uint8_t>(50 + rng.below(46));
    }
    opt.free_palette = rng.chance(20);
    opt.allow_mirror = rng.chance(25);
    const bool cut_mirrored = opt.allow_mirror && rng.chance(50);
    std::array<std::uint8_t, 4> remap{0, 1, 2, 3};
    if (opt.free_palette && rng.chance(50)) {
      remap = {2, 3, 0, 1};
    }
    std::vector<DrawingMemberV2> members;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const int sx = cut_mirrored ? w - 1 - x : x;
        const Cell &c = t.planes[plane][static_cast<std::size_t>(
            ((oy + y) % kPlaneH) * kPlaneW + (ox + sx) % kPlaneW)];
        DrawingMemberV2 m{};
        m.content_hash = c.hash;
        m.palette = remap[c.palette & 3U];
        m.h_flip = cut_mirrored ? !c.h_flip : c.h_flip;
        m.v_flip = c.v_flip;
        m.cx = x;
        m.cy = y;
        members.push_back(m);
      }
    }
    if (rng.chance(30)) {
      members[static_cast<std::size_t>(
                  rng.below(static_cast<int>(members.size())))]
          .content_hash =
          tile_hash(static_cast<std::uint32_t>(rng.below(alphabet)));
    }
    t.catalog.add(make_drawing_entry_v2(
        0x0DA0000ULL + static_cast<std::uint64_t>(d),
        "pair test " + std::to_string(d), w, h, opt, std::move(members)));
  }
  return t;
}

bool same_match(const CatalogMatchV2 &a, const CatalogMatchV2 &b) {
  const DrawingMatchResultV2 &x = a.match;
  const DrawingMatchResultV2 &y = b.match;
  return a.entry_index == b.entry_index && x.kind == y.kind &&
         x.plane == y.plane && x.origin_px == y.origin_px &&
         x.origin_py == y.origin_py && x.screen_x == y.screen_x &&
         x.screen_y == y.screen_y && x.mirrored == y.mirrored &&
         x.matched_count == y.matched_count &&
         x.visible_count == y.visible_count &&
         x.matched_cell_indices == y.matched_cell_indices;
}

/// Number of Drawings whose result differs between the two runs.
std::size_t differences(const std::vector<CatalogMatchV2> &a,
                        const std::vector<CatalogMatchV2> &b,
                        std::size_t entries) {
  std::vector<const CatalogMatchV2 *> by_a(entries, nullptr);
  std::vector<const CatalogMatchV2 *> by_b(entries, nullptr);
  for (const auto &m : a) {
    by_a[m.entry_index] = &m;
  }
  for (const auto &m : b) {
    by_b[m.entry_index] = &m;
  }
  std::size_t diff = 0;
  for (std::size_t e = 0; e < entries; ++e) {
    if ((by_a[e] == nullptr) != (by_b[e] == nullptr) ||
        (by_a[e] != nullptr && !same_match(*by_a[e], *by_b[e]))) {
      ++diff;
    }
  }
  return diff;
}

void test_random_equivalence() {
  Rng rng{0x0DA7013ULL};
  MatchTuningV2 reference{};
  reference.pair_candidates = false;
  MatchTuningV2 pairs_only{};
  pairs_only.pair_fallback = false;

  constexpr int kTrials = 300;
  std::size_t found = 0;
  std::size_t diff_pairs = 0;
  std::size_t diff_no_fallback = 0;
  DrawingEvalStatsV2 ref_stats;
  DrawingEvalStatsV2 pair_stats;
  for (int trial = 0; trial < kTrials; ++trial) {
    const Trial t = make_trial(rng);
    const FrameCellIndexV2 index(t.obs, kPlaneW, kPlaneH, kPlaneW, kPlaneH);
    const DrawingPairIndexV2 pairs(t.catalog);
    const auto ref = match_catalog_v2(t.catalog, pairs, index, t.consumed,
                                      &ref_stats, reference);
    const auto got =
        match_catalog_v2(t.catalog, pairs, index, t.consumed, &pair_stats);
    const auto bare = match_catalog_v2(t.catalog, pairs, index, t.consumed,
                                       nullptr, pairs_only);
    found += ref.size();
    const std::size_t d = differences(ref, got, t.catalog.size());
    diff_pairs += d;
    diff_no_fallback += differences(ref, bare, t.catalog.size());
  }
  std::printf("  %d trials, %zu Drawings found by the reference\n", kTrials,
              found);
  std::printf("  placements: reference %zu, pairs %zu\n", ref_stats.placements,
              pair_stats.placements);
  std::printf("  differences: pairs %zu, pairs without fallback %zu\n",
              diff_pairs, diff_no_fallback);
  check(found > 1000, "IR-8.14: the trials recognize many Drawings");
  check(diff_pairs == 0,
        "IR-8.14: the pair matcher equals the reference (R-18)");
  check(diff_no_fallback > 0,
        "IR-8.14: without the anchor fallback the pair matcher misses some");
}

/// IR-8.19 (DT-14): with a state kept from frame to frame, the matcher gives
/// in every frame what it gives without one (R-18). Sequences of frames with
/// still and moving scroll (1 to 3 px a frame), edited cells, Window changes,
/// per-line scroll, consumed cells and scene cuts.
void test_sequence_equivalence() {
  Rng rng{0x0DA7019ULL};
  constexpr int kSequences = 60;
  constexpr int kFrames = 40;
  std::size_t found = 0;
  std::size_t diff = 0;
  std::size_t frames = 0;
  DrawingMatchStateV2 totals;
  for (int seq = 0; seq < kSequences; ++seq) {
    Trial t = make_trial(rng);
    const DrawingPairIndexV2 pairs(t.catalog);
    DrawingMatchStateV2 state;
    for (int f = 0; f < kFrames; ++f) {
      bool row_shift = false;
      std::vector<std::uint8_t> consumed(t.obs.cells.size(), 0);
      if (f > 0) {
        for (int plane = 0; plane < 2; ++plane) {
          if (rng.chance(40)) {
            continue; // still
          }
          t.scroll_x[plane] += rng.below(7) - 3;
          t.scroll_y[plane] += rng.below(7) - 3;
        }
        if (rng.chance(50)) {
          const int edits = 1 + rng.below(20);
          for (int e = 0; e < edits; ++e) {
            auto &plane = t.planes[rng.below(2)];
            plane[static_cast<std::size_t>(rng.below(kPlaneW * kPlaneH))] =
                random_cell(rng, t.alphabet);
          }
        }
        if (rng.chance(5)) {
          t.obs.window =
              rng.chance(50) ? WindowRect{} : random_window(rng, t.obs.mode);
        }
        if (rng.chance(4)) {
          // Scene cut: new planes and scroll.
          for (auto &plane : t.planes) {
            for (Cell &c : plane) {
              c = random_cell(rng, t.alphabet);
            }
          }
          for (int plane = 0; plane < 2; ++plane) {
            t.scroll_x[plane] = rng.below(kPlaneW * 8);
            t.scroll_y[plane] = rng.below(kPlaneH * 8);
          }
        }
        row_shift = rng.chance(5);
        if (rng.chance(5)) {
          consumed.assign(t.obs.cells.size(), 0);
          consumed[static_cast<std::size_t>(
              rng.below(static_cast<int>(consumed.size())))] = 1;
        }
      }
      observe(t, row_shift);
      consumed.resize(t.obs.cells.size(), 0);
      const FrameCellIndexV2 index(t.obs, kPlaneW, kPlaneH, kPlaneW, kPlaneH);
      const auto ref = match_catalog_v2(t.catalog, pairs, index, consumed);
      const auto got = match_catalog_v2(t.catalog, pairs, index, consumed,
                                        nullptr, {}, &state);
      found += ref.size();
      diff += differences(ref, got, t.catalog.size());
      ++frames;
    }
    totals.cold_frames += state.cold_frames;
    totals.warm_frames += state.warm_frames;
    totals.overflow_recomputes += state.overflow_recomputes;
  }
  std::printf("  %zu frames, %zu Drawings found; cold %llu, warm %llu, "
              "overflow recomputes %llu\n",
              frames, found,
              static_cast<unsigned long long>(totals.cold_frames),
              static_cast<unsigned long long>(totals.warm_frames),
              static_cast<unsigned long long>(totals.overflow_recomputes));
  std::printf("  differences with the state: %zu\n", diff);
  check(found > 10000, "IR-8.19: the sequences recognize many Drawings");
  check(totals.warm_frames > frames / 2,
        "IR-8.19: most frames reuse the state (the test is not vacuous)");
  check(diff == 0,
        "IR-8.19: with the state, every frame equals the stateless matcher");
}

/// A Drawing clipped to one visible significant member: no pair can find it,
/// only the fallback does.
void test_single_visible_member_needs_fallback() {
  std::vector<DrawingMemberV2> members;
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 2; ++x) {
      members.push_back(DrawingMemberV2{
          tile_hash(static_cast<std::uint32_t>(100 + y * 2 + x)), 0, false,
          false, x, y, false});
    }
  }
  DrawingCatalogV2 catalog;
  catalog.add(make_drawing_entry_v2(0x0DA9001ULL, "corner", 2, 2, {},
                                    std::move(members)));
  FrameObservation obs{};
  obs.mode = VideoMode{};
  // The Drawing's bottom-right member at the screen's top-left corner; the
  // other three are off screen.
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 2; ++x) {
      ObservedCellV2 o{};
      o.content_hash = catalog.entries()[0]
                           .members[static_cast<std::size_t>(y * 2 + x)]
                           .content_hash;
      o.plane_x = 10 + x;
      o.plane_y = 10 + y;
      o.screen_x = -8 + x * 8;
      o.screen_y = -8 + y * 8;
      o.visible = x == 1 && y == 1;
      o.visibility_reason = o.visible ? CellVisibilityReason::Visible
                                      : CellVisibilityReason::OffScreen;
      obs.cells.push_back(o);
    }
  }
  const FrameCellIndexV2 index(obs);
  const DrawingPairIndexV2 pairs(catalog);
  const std::vector<std::uint8_t> none(obs.cells.size(), 0);
  MatchTuningV2 pairs_only{};
  pairs_only.pair_fallback = false;
  const auto with = match_catalog_v2(catalog, pairs, index, none);
  const auto without =
      match_catalog_v2(catalog, pairs, index, none, nullptr, pairs_only);
  check(with.size() == 1 && with[0].match.kind == MatchResultKind::Complete &&
            with[0].match.visible_count == 1,
        "IR-8.14: one visible member is found through the fallback");
  check(without.empty(), "IR-8.14: no pair can find one visible member");
}

void test_pair_index_keys() {
  std::vector<DrawingMemberV2> members;
  for (int x = 0; x < 3; ++x) {
    members.push_back(
        DrawingMemberV2{tile_hash(static_cast<std::uint32_t>(200 + x)), 0,
                        false, false, x, 0, false});
  }
  DrawingOptionsV2 mirror{};
  mirror.allow_mirror = true;
  DrawingCatalogV2 catalog;
  catalog.add(make_drawing_entry_v2(0x0DA9002ULL, "row", 3, 1, mirror,
                                    std::move(members)));
  const DrawingPairIndexV2 pairs(catalog);
  const auto &e = catalog.entries()[0];
  const auto ab =
      pairs.find(e.members[0].content_hash, e.members[1].content_hash, true);
  const auto ba =
      pairs.find(e.members[1].content_hash, e.members[0].content_hash, true);
  check(ab.size() == 1 && !ab[0].mirrored && ab[0].cx == 0,
        "IR-8.14: a horizontal pair is indexed from its left member");
  check(ba.size() == 1 && ba[0].mirrored && ba[0].cx == 1,
        "IR-8.14: the mirrored pair is indexed in mirrored order");
  check(pairs.find(e.members[0].content_hash, e.members[1].content_hash, false)
            .empty(),
        "IR-8.14: a horizontal pair is not a vertical one");
  check(e.disjoint_pairs == 1, "IR-8.14: a row of 3 has 1 disjoint pair");
}

} // namespace

int main() {
  test_pair_index_keys();
  test_single_visible_member_needs_fallback();
  test_random_equivalence();
  test_sequence_equivalence();
  std::printf("%d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
