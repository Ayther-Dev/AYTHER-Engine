// Spec 014, T-19 and PT-8: synthetic worst case of the v2 recognition (F-11:
// 8192 elements, frames with 4096 cells and 80 sprites).
//
// Without arguments it is the CTest T-19: it prints the per-frame p95 and
// never fails on time (RF-17.9). The 4 ms budget of RF-17.3 applies to the
// real game (D-18); here the p95 is compared with its reference so that a
// regression shows, and only `--check-regression` turns it into a failure. With
// --variants it measures each matcher optimization against its absence and
// checks that the recognition is equal (R-18), for the evidence of IR-8.03,
// IR-8.04, IR-8.06 and IR-8.07.

#include "ayther_core_ffi.h"
#include "session/frame_observation.h"
#include "session/plane_set_match_v2.h"
#include "session/recognition_v2.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace ayther::session;

// --- Deterministic generator ------------------------------------------------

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
constexpr int kScreenW = 320;
constexpr int kScreenH = 224;
constexpr int kDrawings = 7168;
constexpr int kPoses = 1024; // 7168 + 1024 = 8192 elements (RNF-2)
constexpr int kSprites = 80;
constexpr int kFrames = 12;
/// T-19 sequence (IR-8.19, measurement approved 2026-12-11): 600 frames, a
/// scene cut every 60 (1.7 % cold frames), about 2 % animated cells.
constexpr int kSequenceFrames = 600;
constexpr int kCutEvery = 60;
constexpr int kAnimatedPercent = 2;

std::array<std::uint8_t, 32> random_tile(Rng &rng) {
  std::array<std::uint8_t, 32> t{};
  for (auto &b : t) {
    b = static_cast<std::uint8_t>(rng.next());
  }
  t[0] |= 0x11U; // never transparent
  return t;
}

std::uint64_t transparent_hash() {
  const std::array<std::uint8_t, 32> zero{};
  return ayther_plane_cell_content_hash_v2(zero.data());
}

/// One plane cell of the generated content (before scrolling).
struct PlaneCell {
  std::uint64_t hash = 0;
  std::uint8_t palette = 0;
  bool h_flip = false;
  bool v_flip = false;
  bool transparent = false;
};

struct SpriteGroup {
  std::vector<std::uint64_t> hashes;
  std::vector<std::array<int, 4>> geometry; // dx, dy, w, h (tiles)
};

struct F11 {
  std::vector<PlaneCell> planes[2];
  /// Animated cells of each plane: they show `animated_alt` every other
  /// 8-frame phase (T-19 sequence).
  std::vector<std::size_t> animated[2];
  std::vector<std::uint64_t> animated_alt[2];
  std::vector<SpriteGroup> groups;
  std::vector<FrameObservation> frames;
  DrawingCatalogV2 drawings;
  /// DT-13 pair index of `drawings`, built once with the catalog.
  DrawingPairIndexV2 pairs;
  std::unique_ptr<AytherPoseCatalogV2, decltype(&ayther_pose_catalog_v2_free)>
      poses{nullptr, &ayther_pose_catalog_v2_free};
};

/// Scroll of each plane, in pixels, and whether the animated cells show
/// their alternative content.
struct Motion {
  int sx[2] = {0, 0};
  int sy[2] = {0, 0};
  bool animated = false;
};

FrameObservation frame_at(const F11 &f, const Motion &motion, Rng &rng,
                          const std::vector<SpriteGroup> &groups) {
  FrameObservation obs;
  obs.mode = VideoMode{};
  std::vector<std::uint64_t> alt[2];
  for (int plane = 0; plane < 2; ++plane) {
    alt[plane].assign(f.planes[plane].size(), 0);
    if (motion.animated) {
      for (std::size_t k = 0; k < f.animated[plane].size(); ++k) {
        alt[plane][f.animated[plane][k]] = f.animated_alt[plane][k];
      }
    }
  }
  for (int plane = 0; plane < 2; ++plane) {
    for (int py = 0; py < kPlaneH; ++py) {
      for (int px = 0; px < kPlaneW; ++px) {
        const std::size_t at = static_cast<std::size_t>(py * kPlaneW + px);
        const PlaneCell &c = f.planes[plane][at];
        ObservedCellV2 o{};
        o.content_hash = alt[plane][at] != 0 ? alt[plane][at] : c.hash;
        o.pattern = static_cast<std::uint16_t>(
            c.transparent ? 0 : 1 + (py * kPlaneW + px) % 2000);
        o.plane = static_cast<std::uint8_t>(plane);
        o.palette = c.palette;
        o.h_flip = c.h_flip;
        o.v_flip = c.v_flip;
        o.plane_x = px;
        o.plane_y = py;
        // Wrapped like the VDP: a plane cell sits at its position minus the
        // scroll, modulo the plane, in [-8, plane - 8). The cells off screen
        // stay off screen; only their coordinates follow the wrap.
        const auto wrapped = [](int v, int size) {
          v %= size;
          if (v < 0) {
            v += size;
          }
          return v >= size - 8 ? v - size : v;
        };
        o.screen_x = wrapped(px * 8 - motion.sx[plane], kPlaneW * 8);
        o.screen_y = wrapped(py * 8 - motion.sy[plane], kPlaneH * 8);
        o.transparent = c.transparent;
        if (c.transparent) {
          o.visible = false;
          o.visibility_reason = CellVisibilityReason::Transparent;
        } else if (!is_cell_in_active_area(o.screen_x, o.screen_y, obs.mode)) {
          o.visible = false;
          o.visibility_reason = CellVisibilityReason::OffScreen;
        }
        obs.cells.push_back(o);
      }
    }
  }
  // 80 sprites: groups of the Pose catalog placed on screen, then fillers.
  std::uint8_t slot = 0;
  while (obs.sprites.size() < kSprites) {
    const SpriteGroup &g = groups[static_cast<std::size_t>(
        rng.below(static_cast<int>(groups.size())))];
    const int ox = 16 + rng.below(kScreenW - 64);
    const int oy = 16 + rng.below(kScreenH - 64);
    for (std::size_t k = 0;
         k < g.hashes.size() && obs.sprites.size() < kSprites; ++k) {
      ObservedSpriteV2 s{};
      s.content_hash = g.hashes[k];
      s.slot = slot;
      s.chain_pos = slot;
      ++slot;
      s.width_tiles = static_cast<std::uint8_t>(g.geometry[k][2]);
      s.height_tiles = static_cast<std::uint8_t>(g.geometry[k][3]);
      s.palette = 1;
      s.screen_x = ox + g.geometry[k][0];
      s.screen_y = oy + g.geometry[k][1];
      s.drawn = true;
      s.drawn_y0 = static_cast<std::int16_t>(s.screen_y);
      s.drawn_y1 = static_cast<std::int16_t>(s.screen_y + s.height_tiles * 8);
      obs.sprites.push_back(s);
    }
  }
  return obs;
}

/// F-11 scenarios. `adversarial`: every Drawing and Pose is cut from the
/// content on screen (each one is evaluated at many placements; an upper
/// bound). `pack_like`: the 8192 elements come from 16 scenes that share 32
/// common tiles, and the frame shows one scene, like a whole game's pack.
enum class Scenario { adversarial, pack_like };

const char *scenario_name(Scenario s) {
  return s == Scenario::adversarial ? "adversarial" : "pack-like";
}

F11 build_f11(Scenario scenario) {
  Rng rng{0x014F11ULL};
  F11 f;
  const std::uint64_t blank = transparent_hash();
  const int scenes = scenario == Scenario::adversarial ? 1 : 16;

  // Each scene: its own 352 tiles plus 32 common to every scene. Half of the
  // cells use the common tiles (frequent in the frame), 25 % are transparent.
  std::vector<std::uint64_t> common;
  for (int i = 0; i < 32; ++i) {
    const auto t = random_tile(rng);
    common.push_back(ayther_plane_cell_content_hash_v2(t.data()));
  }
  std::vector<std::vector<PlaneCell>> scene_planes; // [scene * 2 + plane]
  std::vector<std::vector<std::uint64_t>> scene_pools;
  for (int sc = 0; sc < scenes; ++sc) {
    std::vector<std::uint64_t> pool = common;
    for (int i = 0; i < 352; ++i) {
      const auto t = random_tile(rng);
      pool.push_back(ayther_plane_cell_content_hash_v2(t.data()));
    }
    for (int plane = 0; plane < 2; ++plane) {
      std::vector<PlaneCell> cells(static_cast<std::size_t>(kPlaneW * kPlaneH));
      for (PlaneCell &c : cells) {
        if (rng.chance(25)) {
          c.hash = blank;
          c.transparent = true;
          continue;
        }
        const int idx = rng.chance(50) ? rng.below(32) : rng.below(384);
        c.hash = pool[static_cast<std::size_t>(idx)];
        c.palette = static_cast<std::uint8_t>(rng.below(4));
        c.h_flip = rng.chance(10);
        c.v_flip = rng.chance(5);
      }
      scene_planes.push_back(std::move(cells));
    }
    scene_pools.push_back(std::move(pool));
  }
  f.planes[0] = scene_planes[0];
  f.planes[1] = scene_planes[1];

  // Drawings: plane regions of their scene. 1 in 16 are exact copies, the
  // rest differ in 1 to 3 late members (they fail late); some use quorum, a
  // free palette or the mirror.
  for (int d = 0; d < kDrawings; ++d) {
    const int sc = d % scenes;
    const int plane = rng.below(2);
    const int w = 2 + rng.below(11);
    const int h = 2 + rng.below(9);
    const int ox = rng.below(kPlaneW - w);
    const int oy = rng.below(kPlaneH - h);
    const std::vector<PlaneCell> &cells =
        scene_planes[static_cast<std::size_t>(sc * 2 + plane)];
    const std::vector<std::uint64_t> &pool =
        scene_pools[static_cast<std::size_t>(sc)];
    std::vector<DrawingMemberV2> members;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const PlaneCell &c =
            cells[static_cast<std::size_t>((oy + y) * kPlaneW + ox + x)];
        members.push_back(DrawingMemberV2{c.hash, c.palette, c.h_flip, c.v_flip,
                                          x, y, false});
      }
    }
    if ((d / scenes) % 16 != 0) {
      const int changes = 1 + rng.below(3);
      for (int k = 0; k < changes; ++k) {
        const std::size_t at = members.size() - 1 -
                               static_cast<std::size_t>(rng.below(
                                   static_cast<int>(members.size() / 3 + 1)));
        members[at].content_hash =
            pool[static_cast<std::size_t>(rng.below(384))];
      }
    }
    DrawingOptionsV2 opt{};
    if (rng.chance(20)) {
      opt.quorum_enabled = true;
      opt.quorum_percent = static_cast<std::uint8_t>(80 + rng.below(16));
    }
    opt.free_palette = rng.chance(10);
    opt.allow_mirror = rng.chance(10);
    f.drawings.add(make_drawing_entry_v2(
        0x0D000000ULL + static_cast<std::uint64_t>(d),
        "F-11 drawing " + std::to_string(d), w, h, opt, std::move(members)));
  }

  // Poses: groups of 1 to 4 sprites from 160 sprite contents per scene; the
  // frame shows groups of scene 0.
  std::vector<std::vector<std::uint64_t>> sprite_pools;
  for (int sc = 0; sc < scenes; ++sc) {
    std::vector<std::uint64_t> pool;
    for (int i = 0; i < 160; ++i) {
      std::array<std::uint8_t, 128> bytes{};
      for (auto &b : bytes) {
        b = static_cast<std::uint8_t>(rng.next() | 1U);
      }
      pool.push_back(ayther_sprite_pattern_hash_v2(bytes.data(), 128, 2, 2));
    }
    sprite_pools.push_back(std::move(pool));
  }
  std::vector<SpriteGroup> groups;
  f.poses.reset(ayther_pose_catalog_v2_new());
  for (int p = 0; p < kPoses; ++p) {
    const int sc = p % scenes;
    SpriteGroup g;
    const int n = 1 + rng.below(4);
    std::vector<AytherPoseMemberV2> members;
    for (int k = 0; k < n; ++k) {
      const int dx = k * 16;
      const int dy = (k % 2) * 16;
      const std::uint64_t hash =
          sprite_pools[static_cast<std::size_t>(sc)]
                      [static_cast<std::size_t>(rng.below(160))];
      g.hashes.push_back(hash);
      g.geometry.push_back({dx, dy, 2, 2});
      AytherPoseMemberV2 m{};
      m.hash = hash;
      m.dx = static_cast<std::int16_t>(dx);
      m.dy = static_cast<std::int16_t>(dy);
      m.w_tiles = 2;
      m.h_tiles = 2;
      members.push_back(m);
    }
    const bool quorum = rng.chance(20);
    (void)ayther_pose_catalog_v2_add(
        f.poses.get(), 0x0E000000ULL + static_cast<std::uint64_t>(p),
        static_cast<std::uint16_t>(16 * n + 16), 32, 3, quorum ? 1 : 0,
        quorum ? 80 : 100, members.data(),
        static_cast<std::uint32_t>(members.size()));
    if (sc == 0 && (p / scenes) % 8 == 0) {
      groups.push_back(std::move(g));
    }
  }

  for (int frame = 0; frame < kFrames; ++frame) {
    // Plane A scrolls 3 px per frame, plane B 1 px: the cells move between
    // frames and some leave the screen (partial members, R-2).
    Motion m;
    m.sx[0] = frame * 3;
    m.sx[1] = frame;
    f.frames.push_back(frame_at(f, m, rng, groups));
  }
  // T-19 sequence: animated cells, drawn after the 12 frames so they keep
  // their content and digests.
  for (int plane = 0; plane < 2; ++plane) {
    for (std::size_t at = 0; at < f.planes[plane].size(); ++at) {
      if (!f.planes[plane][at].transparent && rng.chance(kAnimatedPercent)) {
        f.animated[plane].push_back(at);
        f.animated_alt[plane].push_back(
            ayther_plane_cell_content_hash_v2(random_tile(rng).data()));
      }
    }
  }
  f.groups = groups;
  f.pairs = DrawingPairIndexV2(f.drawings);
  return f;
}

// --- One frame -------------------------------------------------------------

/// How the bench builds the cell index of a frame (IR-8.07).
enum class IndexMode { shared, per_drawing };

struct FrameOutput {
  std::uint64_t digest = 0;
  double ms = 0.0;
  /// Poses, Drawings, and resolution with composition.
  double stage_ms[3] = {0.0, 0.0, 0.0};
};

FrameOutput recognize(const F11 &f, const FrameObservation &frame,
                      const MatchTuningV2 &tuning, IndexMode index_mode,
                      DrawingEvalStatsV2 *stats = nullptr,
                      DrawingMatchStateV2 *state = nullptr) {
  using clock = std::chrono::steady_clock;
  const auto t0 = clock::now();
  std::vector<RecognitionCandidateV2> candidates =
      pose_candidates_v2(f.poses.get(), frame);
  const auto t_poses = clock::now();
  FrameObservation obs = frame;
  const PlaneDimsV2 dims{kPlaneW, kPlaneH};
  const FrameCellIndexV2 index(obs, dims.width, dims.height, dims.width,
                               dims.height);
  const std::vector<std::uint8_t> none(obs.cells.size(), 0);
  if (index_mode == IndexMode::per_drawing) {
    for (const DrawingEntryV2 &entry : f.drawings.entries()) {
      const FrameCellIndexV2 own(obs, dims.width, dims.height, dims.width,
                                 dims.height);
      if (const auto m = match_drawing_v2(entry, own, none, stats, tuning)) {
        candidates.push_back(make_drawing_candidate_v2(entry, *m));
      }
    }
  } else {
    for (const CatalogMatchV2 &m : match_catalog_v2(
             f.drawings, f.pairs, index, none, stats, tuning, state)) {
      candidates.push_back(make_drawing_candidate_v2(
          f.drawings.entries()[m.entry_index], m.match));
    }
  }
  const auto t_drawings = clock::now();
  const ResolutionResultV2 resolved =
      resolve_candidates_v2(std::move(candidates), f.drawings, index,
                            obs.cells.size(), obs.sprites.size());
  const CompositionPlanV2 plan = build_composition_plan_v2(obs, resolved);
  const auto t1 = clock::now();
  using ms = std::chrono::duration<double, std::milli>;
  FrameOutput out{digest_recognition_and_composition_v2(resolved, plan),
                  ms(t1 - t0).count()};
  out.stage_ms[0] = ms(t_poses - t0).count();
  out.stage_ms[1] = ms(t_drawings - t_poses).count();
  out.stage_ms[2] = ms(t1 - t_drawings).count();
  return out;
}

double percentile(std::vector<double> v, double p) {
  if (v.empty()) {
    return 0.0;
  }
  std::sort(v.begin(), v.end());
  const double rank = p / 100.0 * static_cast<double>(v.size() - 1);
  const auto lo = static_cast<std::size_t>(rank);
  const std::size_t hi = std::min(lo + 1, v.size() - 1);
  return v[lo] + (v[hi] - v[lo]) * (rank - static_cast<double>(lo));
}

struct Measure {
  double median_p95 = 0.0;
  double p50 = 0.0;
  double max = 0.0;
  std::uint64_t digest = 0;
  std::size_t accepted = 0;
};

/// `runs` passes over every frame; the R-18 digest folds every frame.
Measure measure(const std::function<FrameOutput(const FrameObservation &)> &one,
                const std::vector<FrameObservation> &frames, int runs) {
  Measure m;
  std::vector<double> p95s;
  std::vector<double> all;
  for (int r = 0; r < runs; ++r) {
    std::vector<double> samples;
    std::uint64_t digest = 14695981039346656037ULL;
    for (const FrameObservation &frame : frames) {
      const FrameOutput out = one(frame);
      samples.push_back(out.ms);
      digest = (digest ^ out.digest) * 1099511628211ULL;
    }
    if (r == 0) {
      m.digest = digest;
    } else if (digest != m.digest) {
      m.digest = 0; // not deterministic: never equal to a reference
    }
    p95s.push_back(percentile(samples, 95));
    all.insert(all.end(), samples.begin(), samples.end());
  }
  m.median_p95 = percentile(p95s, 50);
  m.p50 = percentile(all, 50);
  m.max = all.empty() ? 0.0 : *std::max_element(all.begin(), all.end());
  return m;
}

// --- F-1 (IR-8.04) ---------------------------------------------------------

/// F-1: one 22x18 Drawing with 44 % transparent cells (palette 2), drawn in
/// the frame among other content.
struct F1 {
  DrawingCatalogV2 drawings;
  FrameObservation frame;
};

F1 build_f1() {
  Rng rng{0x014F01ULL};
  F1 f;
  const std::uint64_t blank = transparent_hash();
  std::vector<std::uint64_t> pool;
  for (int i = 0; i < 64; ++i) {
    const auto t = random_tile(rng);
    pool.push_back(ayther_plane_cell_content_hash_v2(t.data()));
  }
  std::vector<PlaneCell> plane(static_cast<std::size_t>(kPlaneW * kPlaneH));
  for (PlaneCell &c : plane) {
    if (rng.chance(40)) {
      c.hash = blank;
      c.transparent = true;
    } else {
      c.hash = pool[static_cast<std::size_t>(rng.below(64))];
      c.palette = 1;
    }
  }
  std::vector<DrawingMemberV2> members;
  for (int y = 0; y < 18; ++y) {
    for (int x = 0; x < 22; ++x) {
      PlaneCell &c = plane[static_cast<std::size_t>((4 + y) * kPlaneW + 8 + x)];
      if (rng.chance(44)) {
        c = PlaneCell{blank, 2, false, false, true};
      } else {
        c = PlaneCell{pool[static_cast<std::size_t>(rng.below(64))], 2, false,
                      false, false};
      }
      members.push_back(DrawingMemberV2{c.hash, 2, false, false, x, y, false});
    }
  }
  f.drawings.add(
      make_drawing_entry_v2(0xF1, "F-1", 22, 18, {}, std::move(members)));
  for (int py = 0; py < kPlaneH; ++py) {
    for (int px = 0; px < kPlaneW; ++px) {
      const PlaneCell &c = plane[static_cast<std::size_t>(py * kPlaneW + px)];
      ObservedCellV2 o{};
      o.content_hash = c.hash;
      o.palette = c.palette;
      o.plane_x = px;
      o.plane_y = py;
      o.screen_x = px * 8;
      o.screen_y = py * 8;
      o.transparent = c.transparent;
      if (c.transparent) {
        o.visible = false;
        o.visibility_reason = CellVisibilityReason::Transparent;
      } else if (o.screen_x >= kScreenW || o.screen_y >= kScreenH) {
        o.visible = false;
        o.visibility_reason = CellVisibilityReason::OffScreen;
      }
      f.frame.cells.push_back(o);
    }
  }
  return f;
}

// --- Tile hash cache (IR-8.06) ----------------------------------------------

struct VramFrames {
  std::vector<std::vector<std::uint8_t>> vram;
  std::vector<std::uint8_t> vsram = std::vector<std::uint8_t>(80, 0);
  std::vector<std::uint8_t> regs = std::vector<std::uint8_t>(0x20, 0);
};

/// A 64x32 + 64x32 plane layout over 1536 random tiles; each frame scrolls
/// and rewrites 24 tiles (a DMA burst), like a game in motion.
VramFrames build_vram_frames(int count) {
  Rng rng{0x014E06ULL};
  VramFrames v;
  v.regs[0x01] = 0x40;
  v.regs[0x02] = 0x30; // Plane A = 0xC000
  v.regs[0x04] = 0x07; // Plane B = 0xE000
  v.regs[0x0C] = 0x81; // H40
  v.regs[0x0D] = 0x3C; // hscroll = 0xF000
  v.regs[0x10] = 0x01; // 64x32
  std::vector<std::uint8_t> vram(65536, 0);
  for (int t = 1; t < 1536; ++t) {
    const auto tile = random_tile(rng);
    std::memcpy(&vram[static_cast<std::size_t>(t) * 32], tile.data(), 32);
  }
  for (const std::uint32_t base : {0xC000U, 0xE000U}) {
    for (std::uint32_t i = 0; i < 64U * 32U; ++i) {
      const auto pattern =
          static_cast<std::uint16_t>(rng.chance(25) ? 0 : 1 + rng.below(1535));
      const auto word =
          static_cast<std::uint16_t>(pattern | (rng.below(4) << 13));
      vram[base + i * 2] = static_cast<std::uint8_t>(word >> 8);
      vram[base + i * 2 + 1] = static_cast<std::uint8_t>(word);
    }
  }
  for (int f = 0; f < count; ++f) {
    for (int k = 0; k < 24; ++k) {
      const auto tile = random_tile(rng);
      std::memcpy(&vram[static_cast<std::size_t>(1 + rng.below(1535)) * 32],
                  tile.data(), 32);
    }
    const auto h = static_cast<std::uint16_t>(-(f * 3) & 0x3FF);
    vram[0xF000] = static_cast<std::uint8_t>(h >> 8);
    vram[0xF001] = static_cast<std::uint8_t>(h);
    v.vram.push_back(vram);
  }
  return v;
}

bool same_cells(const std::vector<ObservedCellV2> &a,
                const std::vector<ObservedCellV2> &b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    const ObservedCellV2 &x = a[i];
    const ObservedCellV2 &y = b[i];
    if (x.content_hash != y.content_hash || x.pattern != y.pattern ||
        x.plane != y.plane || x.palette != y.palette || x.h_flip != y.h_flip ||
        x.v_flip != y.v_flip || x.plane_x != y.plane_x ||
        x.plane_y != y.plane_y || x.screen_x != y.screen_x ||
        x.screen_y != y.screen_y || x.deformed != y.deformed ||
        x.transparent != y.transparent || x.visible != y.visible ||
        x.visibility_reason != y.visibility_reason ||
        x.priority != y.priority) {
      return false;
    }
  }
  return true;
}

// --- T-19 sequence (IR-8.19) ---------------------------------------------

/// Frame `k` of the T-19 sequence. Every 60 frames a scene cut jumps both
/// planes far away; within a scene: 20 still frames, 20 with plane A at
/// 3 px and plane B at 1 px per frame, and 20 with plane A at 1 px and plane
/// B at 2 px across and 1 px down. Animated cells switch every 8 frames.
FrameObservation sequence_frame(const F11 &f, int k) {
  const int scene = k / kCutEvery;
  const int j = k % kCutEvery;
  Motion m;
  m.sx[0] = scene * 97;
  m.sy[0] = scene * 53;
  m.sx[1] = scene * 41;
  m.sy[1] = scene * 29;
  if (j >= 20) {
    const int a = std::min(j, 39) - 19;
    m.sx[0] += 3 * a;
    m.sx[1] += a;
  }
  if (j >= 40) {
    const int b = j - 39;
    m.sx[0] += b;
    m.sx[1] += 2 * b;
    m.sy[1] += b;
  }
  m.animated = ((k / 8) % 2) == 1;
  Rng rng{0x019A5EULL ^ (static_cast<std::uint64_t>(k) * 0x9E3779B9ULL + 1U)};
  return frame_at(f, m, rng, f.groups);
}

struct SequenceMeasure {
  Measure all;
  double cold_max = 0.0;
  double cold_p50 = 0.0;
  double warm_p95 = 0.0;
};

/// `runs` passes over the sequence, frames generated one at a time (only
/// `one` is timed). The cuts (k % 60 == 0) are the cold frames.
SequenceMeasure measure_sequence(
    const F11 &f,
    const std::function<FrameOutput(const FrameObservation &)> &one, int frames,
    int runs, const std::function<void()> &on_run_start = {}) {
  SequenceMeasure sm;
  std::vector<double> p95s;
  std::vector<double> warm_p95s;
  std::vector<double> all;
  std::vector<double> cold;
  for (int r = 0; r < runs; ++r) {
    std::vector<double> samples;
    std::vector<double> warm;
    std::uint64_t digest = 14695981039346656037ULL;
    if (on_run_start) {
      on_run_start();
    }
    for (int k = 0; k < frames; ++k) {
      const FrameObservation frame = sequence_frame(f, k);
      const FrameOutput out = one(frame);
      samples.push_back(out.ms);
      (k % kCutEvery == 0 ? cold : warm).push_back(out.ms);
      digest = (digest ^ out.digest) * 1099511628211ULL;
    }
    if (r == 0) {
      sm.all.digest = digest;
    } else if (digest != sm.all.digest) {
      sm.all.digest = 0;
    }
    p95s.push_back(percentile(samples, 95));
    warm_p95s.push_back(percentile(warm, 95));
    all.insert(all.end(), samples.begin(), samples.end());
  }
  sm.all.median_p95 = percentile(p95s, 50);
  sm.all.p50 = percentile(all, 50);
  sm.all.max = all.empty() ? 0.0 : *std::max_element(all.begin(), all.end());
  sm.warm_p95 = percentile(warm_p95s, 50);
  sm.cold_p50 = percentile(cold, 50);
  sm.cold_max =
      cold.empty() ? 0.0 : *std::max_element(cold.begin(), cold.end());
  return sm;
}

// --- Modes -----------------------------------------------------------------

/// D-18 (IR-8.17): T-19 is a load test that watches for regressions. These
/// are the p95 measured when IR-8.17 closed (median of 3, 2026-12-11), and the
/// margin above them that counts as a regression.
constexpr double kT19ReferenceP95PackLike = 46.6;
constexpr double kT19ReferenceP95Adversarial = 72.1;
constexpr double kT19RegressionMargin = 0.20;

double t19_reference_p95(Scenario scenario) {
  return scenario == Scenario::pack_like ? kT19ReferenceP95PackLike
                                         : kT19ReferenceP95Adversarial;
}

/// `runs`: 1 under ctest and in CI (a pass over 600 frames is about a
/// minute), 3 for the evidence (`--runs 3`).
int run_t19(int requested_runs, bool check_regression) {
#ifdef NDEBUG
  const int runs = requested_runs;
  const int frames = kSequenceFrames;
#else
  // Debug builds (sanitizers, coverage) only check that it runs.
  (void)requested_runs;
  check_regression = false;
  const int runs = 1;
  const int frames = 2;
#endif
  int result = 0;
  for (const Scenario scenario : {Scenario::pack_like, Scenario::adversarial}) {
    const F11 f = build_f11(scenario);
    std::vector<double> stages[3];
    // DT-14 (IR-8.19): the adopted recognition keeps its state from frame to
    // frame, as the session does; each run starts from a fresh one.
    DrawingMatchStateV2 state;
    const SequenceMeasure sm = measure_sequence(
        f,
        [&](const FrameObservation &frame) {
          const FrameOutput out = recognize(f, frame, MatchTuningV2{},
                                            IndexMode::shared, nullptr, &state);
          for (int k = 0; k < 3; ++k) {
            stages[k].push_back(out.stage_ms[k]);
          }
          return out;
        },
        frames, runs, [&] { state = DrawingMatchStateV2{}; });
    // R-18: one pass without the state gives the same digest.
    const SequenceMeasure stateless = measure_sequence(
        f,
        [&](const FrameObservation &frame) {
          return recognize(f, frame, MatchTuningV2{}, IndexMode::shared);
        },
        frames, 1);
    const Measure &m = sm.all;
    const char *name = scenario_name(scenario);
    DrawingEvalStatsV2 stats;
    (void)recognize(f, f.frames.front(), MatchTuningV2{}, IndexMode::shared,
                    &stats);
    std::printf("T-19 F-11 %s: %d drawings + %d poses, %zu cells, %d sprites, "
                "%d frames x %d "
                "runs (sequence: cut every %d, %d %% animated cells)\n",
                name, kDrawings, kPoses, f.frames.front().cells.size(),
                kSprites, frames, runs, kCutEvery, kAnimatedPercent);
    std::printf(
        "T-19 %s p95 = %.4f ms (median of %d), p50 = %.4f ms, max = %.4f ms\n",
        name, m.median_p95, runs, m.p50, m.max);
    std::printf(
        "T-19 %s p50 by stage: poses %.4f ms, drawings %.4f ms, resolution and "
        "composition %.4f ms\n",
        name, percentile(stages[0], 50), percentile(stages[1], 50),
        percentile(stages[2], 50));
    std::printf(
        "T-19 %s first frame: %zu placements, %zu members evaluated, %zu early "
        "exits\n",
        name, stats.placements, stats.members_evaluated, stats.early_exits);
    std::printf("T-19 %s cold frames (cuts): p50 = %.4f ms, max = %.4f ms; "
                "warm frames p95 = %.4f ms; digest %016llx\n",
                name, sm.cold_p50, sm.cold_max, sm.warm_p95,
                static_cast<unsigned long long>(m.digest));
    std::printf("T-19 %s incremental (DT-14): %llu cold, %llu warm frames, "
                "%llu overflow recomputes (last run); stateless p95 = %.4f "
                "ms, digest %016llx, R-18 %s\n",
                name, static_cast<unsigned long long>(state.cold_frames),
                static_cast<unsigned long long>(state.warm_frames),
                static_cast<unsigned long long>(state.overflow_recomputes),
                stateless.all.median_p95,
                static_cast<unsigned long long>(stateless.all.digest),
                stateless.all.digest == m.digest ? "equal" : "DIFFERENT");
    if (stateless.all.digest != m.digest) {
      result = 1; // a different recognition is a failure, not a time
    }
    const double reference = t19_reference_p95(scenario);
    const double limit = reference * (1.0 + kT19RegressionMargin);
    const bool regressed = m.median_p95 > limit;
    std::printf("T-19 %s non-regression (D-18): p95 %.4f ms vs reference "
                "%.1f ms, limit %.1f ms (+%.0f %%): %s%s\n",
                name, m.median_p95, reference, limit,
                kT19RegressionMargin * 100.0, regressed ? "REGRESSED" : "ok",
                check_regression ? "" : " (informative, RF-17.9)");
    if (regressed && check_regression) {
      result = 1;
    }
  }
  // Under ctest it never blocks on time (RF-17.9); `--check-regression` is
  // for the evidence run on the reference machine.
  return result;
}

void run_f11_variants(Scenario scenario, int runs) {
  const F11 f = build_f11(scenario);
  struct Row {
    const char *task;
    const char *name;
    MatchTuningV2 tuning;
    IndexMode index;
    int runs;
  };
  MatchTuningV2 no_least;
  no_least.least_frequent_anchor = false;
  MatchTuningV2 no_exit;
  no_exit.early_exit = false;
  MatchTuningV2 neither;
  neither.least_frequent_anchor = false;
  neither.early_exit = false;
  MatchTuningV2 transparent_anchor;
  transparent_anchor.skip_transparent_anchors = false;
  MatchTuningV2 transparent_first;
  transparent_first.skip_transparent_anchors = false;
  transparent_first.least_frequent_anchor = false;
  MatchTuningV2 no_cover;
  no_cover.cover_clipped = false;
  MatchTuningV2 no_cover_order;
  no_cover_order.cover_clipped = false;
  no_cover_order.least_frequent_anchor = false;
  // The PT-8 variants before DT-13 run on the reference matcher.
  for (MatchTuningV2 *t : {&no_least, &no_exit, &neither, &transparent_anchor,
                           &transparent_first, &no_cover, &no_cover_order}) {
    t->pair_candidates = false;
  }
  MatchTuningV2 no_pairs;
  no_pairs.pair_candidates = false;
  MatchTuningV2 no_fallback;
  no_fallback.pair_fallback = false;
  const Row rows[] = {
      {"-", "adopted (all on)", {}, IndexMode::shared, runs},
      {"IR-8.15", "reference matcher, no pairs (before DT-13)", no_pairs,
       IndexMode::shared, runs},
      {"IR-8.15", "pairs without the anchor fallback", no_fallback,
       IndexMode::shared, runs},
      {"IR-8.03", "anchor in member order", no_least, IndexMode::shared, runs},
      {"IR-8.03", "no early exit", no_exit, IndexMode::shared, runs},
      {"IR-8.03", "neither", neither, IndexMode::shared, runs},
      {"IR-8.04", "transparent members may anchor", transparent_anchor,
       IndexMode::shared, runs},
      {"IR-8.04", "transparent may anchor, member order", transparent_first,
       IndexMode::shared, runs},
      {"IR-8.09", "no clipped coverage (before IR-8.09)", no_cover,
       IndexMode::shared, runs},
      {"IR-8.09", "no clipped coverage, member order", no_cover_order,
       IndexMode::shared, runs},
      {"IR-8.07", "cell index per Drawing", {}, IndexMode::per_drawing, 1},
  };
  std::printf("## F-11 %s (%d drawings + %d poses, %zu cells, %d sprites, %d "
              "frames)\n\n",
              scenario_name(scenario), kDrawings, kPoses,
              f.frames.front().cells.size(), kSprites, kFrames);
  std::printf("| Task | Variant | Runs | Median p95 (ms) | p50 (ms) | Max (ms) "
              "| R-18 digest | "
              "Equal |\n| --- | --- | --- | --- | --- | --- | --- | --- |\n");
  std::uint64_t reference = 0;
  for (const Row &row : rows) {
    const Measure m = measure(
        [&](const FrameObservation &frame) {
          return recognize(f, frame, row.tuning, row.index);
        },
        f.frames, row.runs);
    if (reference == 0) {
      reference = m.digest;
    }
    std::printf("| %s | %s | %d | %.4f | %.4f | %.4f | `%016" PRIx64
                "` | %s |\n",
                row.task, row.name, row.runs, m.median_p95, m.p50, m.max,
                m.digest, m.digest == reference ? "yes" : "NO");
  }
  std::printf("\n");

  // IR-8.15: where the placements of frame 1 come from.
  std::printf("| Frame 1 | Placements | Pair seeds | Fallback occurrences "
              "| Fallback placements | Members evaluated |\n"
              "| --- | --- | --- | --- | --- | --- |\n");
  const std::pair<const char *, MatchTuningV2> stat_rows[] = {
      {"reference matcher", no_pairs},
      {"pairs (adopted)", {}},
      {"pairs without fallback", no_fallback},
  };
  for (const auto &[name, tuning] : stat_rows) {
    DrawingEvalStatsV2 stats;

    (void)recognize(f, f.frames[1], tuning, IndexMode::shared, &stats);
    std::printf("| %s | %zu | %zu | %zu | %zu | %zu |\n", name,
                stats.placements, stats.pair_seeds, stats.fallback_occurrences,
                stats.fallback_placements, stats.members_evaluated);
  }
  std::printf("\n");
}

int run_variants(int runs) {
  run_f11_variants(Scenario::pack_like, runs);
  run_f11_variants(Scenario::adversarial, runs);
  MatchTuningV2 transparent_anchor;
  transparent_anchor.skip_transparent_anchors = false;
  MatchTuningV2 transparent_first;
  transparent_first.skip_transparent_anchors = false;
  transparent_first.least_frequent_anchor = false;

  // F-1 alone, many frames (IR-8.04).
  const F1 f1 = build_f1();
  const std::vector<FrameObservation> f1_frames(200, f1.frame);
  std::printf("\n## F-1 (22x18, 44 %% transparent), 200 frames\n\n");
  std::printf(
      "| Task | Variant | Median p95 (ms) | p50 (ms) | Matched | Equal |\n"
      "| --- | --- | --- | --- | --- | --- |\n");
  std::uint64_t f1_reference = 0;
  const std::pair<const char *, MatchTuningV2> f1_rows[] = {
      {"adopted (all on)", {}},
      {"transparent members may anchor", transparent_anchor},
      {"transparent may anchor, member order", transparent_first},
  };
  for (const auto &[name, tuning] : f1_rows) {
    std::size_t matched = 0;
    const Measure m = measure(
        [&](const FrameObservation &frame) {
          using clock = std::chrono::steady_clock;
          const auto t0 = clock::now();
          const FrameCellIndexV2 index(frame, kPlaneW, kPlaneH, kPlaneW,
                                       kPlaneH);
          const std::vector<std::uint8_t> none(frame.cells.size(), 0);
          const auto r = match_drawing_v2(f1.drawings.entries().front(), index,
                                          none, nullptr, tuning);
          const auto t1 = clock::now();
          matched += r ? 1 : 0;
          return FrameOutput{
              r ? (r->origin_px * 1000003ULL + r->origin_py) ^ r->matched_count
                : 0,
              std::chrono::duration<double, std::milli>(t1 - t0).count()};
        },
        f1_frames, runs);
    if (f1_reference == 0) {
      f1_reference = m.digest;
    }
    std::printf("| IR-8.04 | %s | %.4f | %.4f | %zu | %s |\n", name,
                m.median_p95, m.p50, matched,
                m.digest == f1_reference ? "yes" : "NO");
  }

  // Tile hash cache (IR-8.06): build_plane_cells_v2 with and without it.
  const int vram_frames = 120;
  const VramFrames v = build_vram_frames(vram_frames);
  const VideoMode mode = compute_video_mode(v.regs);
  const WindowRect window = compute_window_rect(v.regs, mode);
  std::printf("\n## Plane cells from VRAM (%d frames, 24 tiles rewritten per "
              "frame)\n\n",
              vram_frames);
  std::printf("| Task | Variant | Median p95 (ms) | p50 (ms) | Tiles hashed "
              "per frame | Equal |\n"
              "| --- | --- | --- | --- | --- | --- |\n");
  for (const bool use_cache : {false, true}) {
    std::vector<double> p95s;
    std::vector<double> all;
    bool equal = true;
    std::uint64_t hashed = 0;
    for (int r = 0; r < runs; ++r) {
      TileHashCacheV2 cache;
      std::vector<double> samples;
      for (const auto &vram : v.vram) {
        using clock = std::chrono::steady_clock;
        const auto t0 = clock::now();
        const auto cells = build_plane_cells_v2(
            vram, v.vsram, v.regs, mode, window, use_cache ? &cache : nullptr);
        const auto t1 = clock::now();
        samples.push_back(
            std::chrono::duration<double, std::milli>(t1 - t0).count());
        if (use_cache && r == 0) {
          equal =
              equal &&
              same_cells(cells, build_plane_cells_v2(vram, v.vsram, v.regs,
                                                     mode, window, nullptr));
        }
      }
      hashed = cache.recomputed();
      p95s.push_back(percentile(samples, 95));
      all.insert(all.end(), samples.begin(), samples.end());
    }
    std::printf("| IR-8.06 | %s | %.4f | %.4f | %s | %s |\n",
                use_cache ? "with tile hash cache" : "without cache",
                percentile(p95s, 50), percentile(all, 50),
                use_cache ? std::to_string(hashed / vram_frames).c_str()
                          : "every cell",
                equal ? "yes" : "NO");
  }
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "--variants") {
    const int runs = argc >= 3 ? std::max(1, std::atoi(argv[2])) : 5;
    return run_variants(runs);
  }
  int runs = 1;
  bool check_regression = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--runs" && i + 1 < argc) {
      runs = std::max(1, std::atoi(argv[++i]));
    } else if (arg == "--check-regression") {
      check_regression = true;
    }
  }
  return run_t19(runs, check_regression);
}
