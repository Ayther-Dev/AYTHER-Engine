// Spec 014, PT-5: resolution and composition of the v2 recognition.
// T-08 (ranks, RF-5.1 criteria, re-evaluation, termination), T-11 (Window
// clipping), T-13 (composition), T-10 part (Pose line clipping) and the
// T-18 determinism digest over the synthetic fixtures F-1..F-4, F-8..F-11.
#include "ayther_components_toml.h"
#include "ayther_core_ffi.h"
#include "session/frame_observation.h"
#include "session/plane_set_match_v2.h"
#include "session/recognition_v2.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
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

constexpr int kPlaneW = 64;
constexpr int kPlaneH = 32;

std::uint64_t hash_for_pos(int px, int py, std::uint8_t salt = 0xA5) {
  std::array<std::uint8_t, 32> tile{};
  tile[0] = static_cast<std::uint8_t>(px & 0xFF);
  tile[1] = static_cast<std::uint8_t>(py & 0xFF);
  tile[2] = salt;
  tile[3] = 0x5A;
  return ayther_plane_cell_content_hash_v2(tile.data());
}

std::uint64_t transparent_hash() {
  const std::array<std::uint8_t, 32> zero{};
  return ayther_plane_cell_content_hash_v2(zero.data());
}

int wrap(int v, int n) { return ((v % n) + n) % n; }

/// A Drawing covering plane cells [x0, x0+w) x [y0, y0+h); member content is
/// keyed by its plane position. `is_transparent(cx, cy)` marks empty members.
DrawingEntryV2
region_drawing(std::uint64_t id, int x0, int y0, int w, int h,
               DrawingOptionsV2 opts = {},
               const std::function<bool(int, int)> &is_transparent = nullptr) {
  std::vector<DrawingMemberV2> members;
  for (int cy = 0; cy < h; ++cy) {
    for (int cx = 0; cx < w; ++cx) {
      DrawingMemberV2 m{};
      m.cx = cx;
      m.cy = cy;
      m.palette = 2;
      const bool t = is_transparent && is_transparent(cx, cy);
      m.transparent = t;
      m.content_hash =
          t ? transparent_hash()
            : hash_for_pos(wrap(x0 + cx, kPlaneW), wrap(y0 + cy, kPlaneH));
      members.push_back(m);
    }
  }
  return make_drawing_entry_v2(id, "D" + std::to_string(id), w, h, opts,
                               std::move(members));
}

/// Appends the observed cells of a region. The screen position of plane cell
/// (px, py) is (px*8 - scroll_x, py*8 - scroll_y) on the unwrapped plane.
void add_region(FrameObservation &obs, int x0, int y0, int w, int h,
                std::uint8_t plane = 0, int scroll_x = 0, int scroll_y = 0,
                const std::function<bool(int, int)> &is_transparent = nullptr) {
  for (int cy = 0; cy < h; ++cy) {
    for (int cx = 0; cx < w; ++cx) {
      ObservedCellV2 c{};
      const int ux = x0 + cx;
      const int uy = y0 + cy;
      c.plane = plane;
      c.plane_x = wrap(ux, kPlaneW);
      c.plane_y = wrap(uy, kPlaneH);
      c.palette = 2;
      c.screen_x = ux * 8 - scroll_x;
      c.screen_y = uy * 8 - scroll_y;
      c.transparent = is_transparent && is_transparent(cx, cy);
      c.content_hash = c.transparent ? transparent_hash()
                                     : hash_for_pos(c.plane_x, c.plane_y);
      obs.cells.push_back(c);
    }
  }
}

ObservedCellV2 *cell_at(FrameObservation &obs, std::uint8_t plane, int px,
                        int py) {
  for (auto &c : obs.cells) {
    if (c.plane == plane && c.plane_x == wrap(px, kPlaneW) &&
        c.plane_y == wrap(py, kPlaneH)) {
      return &c;
    }
  }
  return nullptr;
}

/// The visibility rules of PT-2 (R-2, R-3, R-11) applied to synthetic cells.
void finalize_visibility(FrameObservation &obs) {
  for (auto &c : obs.cells) {
    if (c.transparent) {
      c.visible = false;
      c.visibility_reason = CellVisibilityReason::Transparent;
    } else if (!is_cell_in_active_area(c.screen_x, c.screen_y, obs.mode)) {
      c.visible = false;
      c.visibility_reason = CellVisibilityReason::OffScreen;
    } else if (c.plane == 0 &&
               obs.window.overlaps(c.screen_x, c.screen_y, 8, 8)) {
      c.visible = false;
      c.visibility_reason = CellVisibilityReason::Window;
    } else {
      c.visible = true;
      c.visibility_reason = CellVisibilityReason::Visible;
    }
  }
}

FrameObservation new_obs() {
  FrameObservation obs{};
  obs.mode = VideoMode{true, 320, 224, 224};
  return obs;
}

struct FrameRun {
  ResolutionResultV2 resolved;
  CompositionPlanV2 plan;
  std::uint64_t digest = 0;
};

/// Full Drawing pipeline of one frame: index, match, resolve, compose.
FrameRun run_frame(const DrawingCatalogV2 &catalog, const FrameObservation &obs,
                   std::vector<RecognitionCandidateV2> extra = {}) {
  FrameCellIndexV2 index(obs, kPlaneW, kPlaneH, kPlaneW, kPlaneH);
  const std::vector<std::uint8_t> none(obs.cells.size(), 0);
  std::vector<RecognitionCandidateV2> candidates = std::move(extra);
  for (const auto &entry : catalog.entries()) {
    if (const auto m = match_drawing_v2(entry, index, none)) {
      candidates.push_back(make_drawing_candidate_v2(entry, *m));
    }
  }
  FrameRun run;
  run.resolved = resolve_candidates_v2(std::move(candidates), catalog, index,
                                       obs.cells.size(), obs.sprites.size());
  run.plan = build_composition_plan_v2(obs, run.resolved);
  run.digest = digest_recognition_and_composition_v2(run.resolved, run.plan);
  return run;
}

long long area_of(const std::vector<ScreenRectV2> &rects) {
  long long a = 0;
  for (const auto &r : rects) {
    a += static_cast<long long>(r.width) * r.height;
  }
  return a;
}

bool any_intersects(const std::vector<ScreenRectV2> &rects, ScreenRectV2 cut) {
  return std::any_of(rects.begin(), rects.end(),
                     [&](const ScreenRectV2 &r) { return r.intersects(cut); });
}

// --- IR-5.01 --------------------------------------------------------------

void test_ir501_comparator_four_criteria() {
  auto mk = [](std::uint64_t id, bool complete, std::size_t matched,
               std::uint32_t area) {
    RecognitionCandidateV2 c{};
    c.element_id = id;
    c.complete = complete;
    c.matched_count = matched;
    c.area = area;
    return c;
  };
  // 8 candidates: two blocks (complete / partial), and inside each the
  // matched, area and identifier criteria.
  std::vector<RecognitionCandidateV2> v{
      mk(8, false, 10, 100), mk(3, true, 40, 640),  mk(7, false, 60, 100),
      mk(2, true, 40, 1280), mk(6, false, 60, 200), mk(1, true, 50, 64),
      mk(4, true, 40, 640),  mk(5, false, 10, 100)};
  std::sort(v.begin(), v.end(), is_candidate_better_v2);
  const std::vector<std::uint64_t> expected{1, 2, 3, 4, 6, 7, 5, 8};
  std::vector<std::uint64_t> got;
  for (const auto &c : v) {
    got.push_back(c.element_id);
  }
  check(
      got == expected,
      "IR-5.01 / RF-5.1: 8 candidates ordered by complete, matched, area, id");
  check(deciding_criterion_v2(v[0], v[4]) ==
                TieCriterionV2::CompleteBeforePartial &&
            deciding_criterion_v2(v[0], v[1]) == TieCriterionV2::MoreMatched &&
            deciding_criterion_v2(v[1], v[2]) == TieCriterionV2::LargerArea &&
            deciding_criterion_v2(v[2], v[3]) == TieCriterionV2::LowerId,
        "IR-5.01: each adjacent pair is decided by the expected criterion");
}

// --- IR-5.02 / E-6 --------------------------------------------------------

void test_ir502_e6_keyframe_beats_pose() {
  RecognitionCandidateV2 pose{};
  pose.kind_type = ElementKindV2::Pose;
  pose.rank = kRankPose;
  pose.element_id = 10;
  pose.complete = true;
  pose.matched_count = 4;
  pose.visible_count = 4;
  pose.area = 32 * 32;
  pose.claimed_indices = {0, 1, 2, 3};

  RecognitionCandidateV2 keyframe{};
  keyframe.kind_type = ElementKindV2::Pose;
  keyframe.rank = kRankKeyframe;
  keyframe.element_id = 20;
  keyframe.complete = false; // partial by quorum
  keyframe.quorum_enabled = true;
  keyframe.quorum_percent = 75;
  keyframe.matched_count = 6;
  keyframe.visible_count = 8;
  keyframe.area = 64 * 64;
  keyframe.claimed_indices = {0, 1, 2, 3, 4, 5};

  FrameObservation obs = new_obs();
  FrameCellIndexV2 index(obs);
  const auto res =
      resolve_candidates_v2({pose, keyframe}, DrawingCatalogV2{}, index, 0, 8);
  check(res.accepted.size() == 1 && res.accepted[0].element_id == 20,
        "IR-5.02 / E-6: the partial Keyframe (rank 4) wins over the complete "
        "Pose");
  check(res.losses.size() == 1 && res.losses[0].loser_id == 10 &&
            res.losses[0].winner_id == 20 && res.losses[0].winner_rank == 4 &&
            res.losses[0].criterion == TieCriterionV2::Rank &&
            res.sprite_owners[0].element_id == 20 &&
            res.sprite_owners[0].rank == 4,
        "IR-5.02 / E-6: the Pose is occupied by Keyframe 20 (rank 4)");
}

// --- IR-5.03 / E-5 --------------------------------------------------------

void test_ir503_e5_reclaim_and_reevaluate() {
  DrawingOptionsV2 q90{};
  q90.quorum_enabled = true;
  q90.quorum_percent = 90; // 64 visible -> 58 required

  for (int variant = 1; variant <= 2; ++variant) {
    // A: 8x5 complete (40 significant). B: 8x8 with 60/64.
    // Variant 1 shares 2 cells (B keeps 58/64), variant 2 shares 8 (52/64).
    const int bx = variant == 1 ? 6 : 0;
    DrawingCatalogV2 catalog;
    catalog.add(region_drawing(1, 0, 0, 8, 5));
    catalog.add(region_drawing(2, bx, 4, 8, 8, q90));

    FrameObservation obs = new_obs();
    add_region(obs, 0, 0, 8, 5);
    for (int y = 5; y < 12; ++y) {
      for (int x = 0; x < 14; ++x) {
        if (x < 8 || (x >= bx && x < bx + 8)) {
          add_region(obs, x, y, 1, 1);
        }
      }
    }
    for (int x = 8; x < 14; ++x) {
      if (x >= bx && x < bx + 8) {
        add_region(obs, x, 4, 1, 1);
      }
    }
    // 4 failing cells in B's last row.
    for (int k = 0; k < 4; ++k) {
      cell_at(obs, 0, bx + 4 + k, 11)->content_hash = hash_for_pos(99, k, 0x11);
    }
    finalize_visibility(obs);

    const auto run = run_frame(catalog, obs);
    const bool a_won = std::any_of(
        run.resolved.accepted.begin(), run.resolved.accepted.end(),
        [](const auto &c) { return c.element_id == 1 && c.complete; });
    if (variant == 1) {
      const auto b = std::find_if(
          run.resolved.accepted.begin(), run.resolved.accepted.end(),
          [](const auto &c) { return c.element_id == 2; });
      check(a_won && b != run.resolved.accepted.end() && !b->complete &&
                b->matched_count == 58 && b->visible_count == 64 &&
                run.resolved.losses.empty(),
            "IR-5.03 / E-5 variant 1: A wins, B re-evaluated reaches 58/64 and "
            "is recognized in the rest");
    } else {
      check(a_won && run.resolved.accepted.size() == 1 &&
                run.resolved.losses.size() == 1 &&
                run.resolved.losses[0].loser_id == 2 &&
                run.resolved.losses[0].winner_id == 1 &&
                run.resolved.losses[0].criterion ==
                    TieCriterionV2::CompleteBeforePartial,
            "IR-5.03 / E-5 variant 2: B lost to A by complete match");
    }
  }
}

// --- IR-5.04 / CL-19 ------------------------------------------------------

void test_ir504_chain_of_50_terminates() {
  DrawingOptionsV2 q50{};
  q50.quorum_enabled = true;
  q50.quorum_percent = 50; // 8 visible -> 4 required
  DrawingCatalogV2 catalog;
  for (int i = 0; i < 50; ++i) {
    catalog.add(
        region_drawing(static_cast<std::uint64_t>(i + 1), i, 0, 8, 1, q50));
  }
  FrameObservation obs = new_obs();
  add_region(obs, 0, 0, 57, 1);
  // 57 cells * 8 px exceed 320 px: widen the active area so every member of
  // the chain is visible.
  obs.mode.active_width = 57 * 8;
  finalize_visibility(obs);

  const auto run = run_frame(catalog, obs);
  std::set<std::uint32_t> claimed;
  bool disjoint = true;
  for (const auto &c : run.resolved.accepted) {
    for (const std::uint32_t idx : c.claimed_indices) {
      disjoint = disjoint && claimed.insert(idx).second;
    }
  }
  check(run.resolved.stats.repeated_evaluations == 0 &&
            run.resolved.stats.reevaluations > 0,
        "IR-5.04 / CL-19: chain of 50 overlapping Drawings never repeats an "
        "evaluation");
  check(disjoint && !run.resolved.accepted.empty() &&
            run.resolved.accepted.size() + run.resolved.losses.size() == 50,
        "IR-5.04: the chain terminates with every Drawing accepted or lost, "
        "claims disjoint");
  std::printf(
      "      chain: accepted=%zu lost=%zu evaluations=%zu reevaluations=%zu\n",
      run.resolved.accepted.size(), run.resolved.losses.size(),
      run.resolved.stats.evaluations, run.resolved.stats.reevaluations);
}

// --- IR-5.05 --------------------------------------------------------------

void test_ir505_pipeline_selection() {
  check(select_recognition_pipeline(0) == RecognitionPipeline::LegacyV1 &&
            select_recognition_pipeline(1) == RecognitionPipeline::LegacyV1 &&
            select_recognition_pipeline(2) == RecognitionPipeline::V2,
        "IR-5.05: contract 0/1 keeps the v1 pipeline, contract 2 selects v2");
}

void test_ir505a_read_identity_contract() {
  const char *base = "[pack]\nname = \"p\"\n";
  check(read_identity_contract(base) == 1,
        "IR-5.05a: a manifest without [identity] contract is contract 1");
  check(read_identity_contract(std::string(base) +
                               "[identity]\ncontract = 1\n") == 1,
        "IR-5.05a: contract = 1 reads as 1");
  check(read_identity_contract(std::string(base) +
                               "[identity]\ncontract = 2\n") == 2,
        "IR-5.05a: contract = 2 reads as 2");
  check(read_identity_contract("not [ toml") == 1 &&
            read_identity_contract("[identity]\ncontract = 0\n") == 1 &&
            read_identity_contract("[identity]\ncontract = \"2\"\n") == 1,
        "IR-5.05a: an unreadable manifest or an invalid value keeps v1");
}

// --- IR-5.05b -------------------------------------------------------------

void test_ir505b_v2_tiles_round_trip() {
  ayther::PackPlaneSet v1{};
  v1.id = 0x10;
  v1.name = "Old";
  v1.plane = 0;
  v1.w_cells = 2;
  v1.h_cells = 1;
  v1.asset = "graphics/old.png";
  v1.members = {{0x1111, 0, 0}, {0x2222, 1, 0}};
  const std::string v1_text = ayther::bake_plane_sets_toml({v1}, {});
  const std::string v1_expected =
      "\n[[set]]\nid = \"0x0000000000000010\"\nname = \"Old\"\n"
      "type = \"drawing\"\nplane = 0\nw_cells = 2\nh_cells = 1\n"
      "asset = \"graphics/old.png\"\n"
      "tiles = \"0x0000000000001111:0,0|0x0000000000002222:1,0\"\n";
  check(v1_text.size() >= v1_expected.size() &&
            v1_text.compare(v1_text.size() - v1_expected.size(),
                            v1_expected.size(), v1_expected) == 0 &&
            v1_text.find("contract = 2") == std::string::npos,
        "IR-5.05b: a [[set]] without v2 members is baked byte-identical");

  ayther::PackPlaneSet v2{};
  v2.id = 0x20;
  v2.name = "New";
  v2.plane = 1;
  v2.w_cells = 3;
  v2.h_cells = 1;
  v2.asset = "graphics/new.png";
  const std::uint64_t empty = transparent_hash();
  v2.members_v2 = {{hash_for_pos(1, 1), 0, 0, 2, true, false},
                   {empty, 1, 0, 2, false, false},
                   {hash_for_pos(3, 1), 2, 0, 3, true, true}};
  const std::string v2_text = ayther::bake_plane_sets_toml({v2}, {}, 2);
  std::vector<ayther::PackPlaneSet> sets;
  std::vector<ayther::PackPlaneFont> fonts;
  const std::size_t loaded =
      ayther::parse_plane_sets_toml(v2_text, sets, fonts, 2);
  bool same =
      loaded == 1 && sets[0].members.empty() && sets[0].members_v2.size() == 3;
  for (std::size_t i = 0; same && i < 3; ++i) {
    const auto &a = v2.members_v2[i];
    const auto &b = sets[0].members_v2[i];
    same = a.content == b.content && a.cx == b.cx && a.cy == b.cy &&
           a.palette == b.palette && a.h_flip == b.h_flip &&
           a.v_flip == b.v_flip;
  }
  check(same && v2_text.find("tiles = ") != std::string::npos &&
            v2_text.find("tiles_v2") == std::string::npos,
        "IR-5.05b: contract 2 tiles keep content, position, palette and flips");

  const DrawingCatalogV2 catalog = build_drawing_catalog_v2(sets);
  check(catalog.size() == 1 && catalog.entries()[0].id == 0x20 &&
            catalog.entries()[0].significant_count == 2 &&
            catalog.entries()[0].members[1].transparent &&
            !catalog.entries()[0].members[0].transparent,
        "IR-5.05b: the v2 catalog marks the transparent member");
  std::vector<ayther::PackPlaneSet> v1_sets;
  (void)ayther::parse_plane_sets_toml(v1_text, v1_sets, fonts);
  check(build_drawing_catalog_v2(v1_sets).size() == 0,
        "IR-5.05b: v1 sets do not enter the v2 catalog");
  std::vector<ayther::PackPlaneSet> as_v1;
  (void)ayther::parse_plane_sets_toml(v2_text, as_v1, fonts, 1);
  check(build_drawing_catalog_v2(as_v1).size() == 0,
        "IR-5.05b: without contract 2 the tiles are never read as v2");
}

// --- IR-5.05d -------------------------------------------------------------

void test_ir505d_parse_poses_v2() {
  const std::string text =
      "[[pose]]\nhashes = [\"0x1\"]\nasset = \"graphics/v1.png\"\n"
      "[[pose]]\nid = \"0x42\"\nasset = \"graphics/hero.png\"\nrank = 4\n"
      "members = \"0xAA:2,2:0,0:0|0xBB:1,4:16,0:3|0xCC:1,1:-8,8:4\"\n"
      "[[pose]]\nasset = \"graphics/broken.png\"\nmembers = \"0xAA:2\"\n";
  const auto poses = parse_poses_v2_toml(text);
  check(poses.size() == 1 && poses[0].id == 0x42 &&
            poses[0].asset == "graphics/hero.png" && poses[0].rank == 4,
        "IR-5.05d: only [[pose]] entries with valid members are v2 Poses");
  const auto &m =
      poses.empty() ? std::vector<AytherPoseMemberV2>{} : poses[0].members;
  check(m.size() == 3 && m[1].hash == 0xBB && m[1].w_tiles == 1 &&
            m[1].h_tiles == 4 && m[1].dx == 16 && m[1].h_flip == 1 &&
            m[1].v_flip == 1 && m[2].transparent == 1 && m[2].dx == -8,
        "IR-5.05d: members keeps hash, size, offset, flips and transparency");
  check(!poses.empty() && poses[0].width_px == 32 && poses[0].height_px == 32,
        "IR-5.05d: the Pose box is the union of its members");
}

// --- IR-11.11 ------------------------------------------------------------

void test_ir1111_pose_id_matches_v1() {
  // As the Lab bakes them: `hashes` (v1), `flips` and the v2 `members`, no
  // `id`. The third entry repeats the first one's hashes and flips.
  const std::string text =
      "[[pose]]\nhashes = [\"0x6577cae766d7815f\", \"0xf3d2b912a1607329\"]\n"
      "members = \"0xAA:1,1:0,0:0|0xBB:1,1:8,0:1\"\nflips = \"0|1\"\n"
      "asset = \"graphics/a.png\"\n"
      "[[pose]]\nmembers = \"0xCC:1,1:0,0:0\"\nasset = \"graphics/b.png\"\n"
      "[[pose]]\nhashes = [\"0x6577cae766d7815f\", \"0xf3d2b912a1607329\"]\n"
      "members = \"0xDD:1,1:0,0:0|0xEE:1,1:8,0:0\"\nflips = \"0|1\"\n"
      "asset = \"graphics/c.png\"\n";
  const auto poses = parse_poses_v2_toml(text);
  const std::uint64_t hashes[2] = {0x6577cae766d7815fULL,
                                   0xf3d2b912a1607329ULL};
  const std::uint8_t flips[2] = {0, 1};
  const std::uint64_t v1_key = ayther_pose_key(hashes, flips, 2);
  check(poses.size() == 3 && v1_key > 3 && poses[0].id == v1_key,
        "IR-11.11: a Pose without id takes the v1 identity of its hashes and "
        "flips");
  check(v1_key != ayther_pose_key(hashes, nullptr, 2),
        "IR-11.11: mixed flips are part of the identity, as in v1");
  check(poses.size() == 3 && poses[1].id == 2,
        "IR-11.11: without hashes the Pose keeps its position");
  check(poses.size() == 3 && poses[2].id == 3 && poses[2].v1_key == v1_key,
        "IR-11.11: a repeated v1 identity keeps the position, ids stay unique, "
        "and the entry still knows its v1 identity");
  check(poses.size() == 3 && poses[0].v1_key == v1_key && poses[1].v1_key == 0,
        "IR-11.11: v1_key is 0 for an entry without hashes");
}

// --- IR-5.06 / IR-5.07 / T-13 ---------------------------------------------

void test_ir506_ir507_t13_composition() {
  DrawingOptionsV2 q50{};
  q50.quorum_enabled = true;
  q50.quorum_percent = 50;
  // 4x2 Drawing; members (1,0) and (2,1) are transparent: 6 significant.
  const auto transp = [](int cx, int cy) {
    return (cx == 1 && cy == 0) || (cx == 2 && cy == 1);
  };
  DrawingCatalogV2 catalog;
  catalog.add(region_drawing(5, 10, 10, 4, 2, q50, transp));

  FrameObservation obs = new_obs();
  add_region(obs, 10, 10, 4, 2);
  // Foreign content under the transparent member (1,0); (2,1) stays empty.
  auto *foreign = cell_at(obs, 0, 11, 10);
  foreign->content_hash = hash_for_pos(77, 77, 0x33);
  auto *empty = cell_at(obs, 0, 12, 11);
  empty->transparent = true;
  empty->content_hash = transparent_hash();
  // One significant member altered: 5/6, partial by quorum (needs 4).
  auto *altered = cell_at(obs, 0, 13, 10);
  altered->content_hash = hash_for_pos(88, 88, 0x44);
  finalize_visibility(obs);

  const auto run = run_frame(catalog, obs);
  const auto index_of = [&](const ObservedCellV2 *c) {
    return static_cast<std::size_t>(c - obs.cells.data());
  };
  std::size_t suppressed = 0;
  for (const auto s : run.plan.suppressed_cells) {
    suppressed += s;
  }
  check(run.resolved.accepted.size() == 1 &&
            !run.resolved.accepted[0].complete &&
            run.resolved.accepted[0].matched_count == 5 && suppressed == 5,
        "IR-5.06 / T-13: only the 5 claimed members are suppressed");
  check(run.plan.suppressed_cells[index_of(foreign)] == 0 &&
            run.plan.suppressed_cells[index_of(altered)] == 0,
        "IR-5.06 / T-13: foreign content under a transparent member and the "
        "failing cell keep their original");
  const auto &draw = run.plan.hd_draws[0];
  check(draw.full_rect.x == 80 && draw.full_rect.y == 80 &&
            draw.full_rect.width == 32 && draw.full_rect.height == 16 &&
            draw.visible_rects.size() == 1 &&
            area_of(draw.visible_rects) == 32 * 16,
        "IR-5.07: the HD rectangle is the complete element, also on a partial "
        "match");
}

// --- IR-5.08 / E-10 -------------------------------------------------------

void test_ir508_e10_window_clip() {
  DrawingCatalogV2 catalog;
  catalog.add(region_drawing(7, 2, 2, 6, 4)); // y 16..48 on Plane A
  DrawingEntryV2 plane_b = region_drawing(8, 20, 2, 6, 4);
  catalog.add(plane_b);

  FrameObservation obs = new_obs();
  obs.window = WindowRect{0, 0, 320, 32}; // rows 0..3
  add_region(obs, 2, 2, 6, 4, 0);
  add_region(obs, 20, 2, 6, 4, 1);
  finalize_visibility(obs);

  const auto run = run_frame(catalog, obs);
  const ScreenRectV2 win{0, 0, 320, 32};
  const HdDrawCmdV2 *a = nullptr;
  const HdDrawCmdV2 *b = nullptr;
  for (const auto &d : run.plan.hd_draws) {
    (d.element_id == 7 ? a : b) = &d;
  }
  check(a != nullptr && !any_intersects(a->visible_rects, win) &&
            area_of(a->visible_rects) == 48LL * 32 - 48LL * 16,
        "IR-5.08 / E-10: the Plane A HD is not drawn inside the Window");
  check(b != nullptr && area_of(b->visible_rects) == 48LL * 32,
        "IR-5.08: a Plane B HD is not clipped by the Window");

  // The other three orientations (F-8).
  const std::array<WindowRect, 3> others{WindowRect{0, 40, 320, 184},
                                         WindowRect{0, 0, 32, 224},
                                         WindowRect{40, 0, 280, 224}};
  bool all_clean = true;
  for (const auto &w : others) {
    FrameObservation o = new_obs();
    o.window = w;
    add_region(o, 2, 2, 6, 4, 0);
    finalize_visibility(o);
    DrawingCatalogV2 cat;
    cat.add(region_drawing(7, 2, 2, 6, 4));
    const auto r = run_frame(cat, o);
    const ScreenRectV2 cut{w.x, w.y, w.width, w.height};
    all_clean = all_clean && r.plan.hd_draws.size() == 1 &&
                !any_intersects(r.plan.hd_draws[0].visible_rects, cut);
  }
  check(all_clean,
        "IR-5.08 / F-8: bottom, left and right Windows also clip the HD");
}

// --- IR-5.09 / E-8 --------------------------------------------------------

void test_ir509_e8_pose_line_clip() {
  RecognitionCandidateV2 pose{};
  pose.kind_type = ElementKindV2::Pose;
  pose.rank = kRankPose;
  pose.element_id = 30;
  pose.complete = true;
  pose.matched_count = 5;
  pose.visible_count = 5;
  pose.origin_x = 20;
  pose.origin_y = 40;
  pose.width_px = 80;
  pose.height_px = 16;
  pose.area = 80 * 16;
  for (std::uint32_t i = 0; i < 5; ++i) {
    pose.claimed_indices.push_back(i);
    PoseMemberClipV2 clip{};
    clip.rect = ScreenRectV2{20 + static_cast<int>(i) * 16, 40, 16, 16};
    clip.drawn_y0 = 40;
    clip.drawn_y1 = i == 4 ? 50 : 56; // member 4: lines 0..9 drawn
    pose.pose_clips.push_back(clip);
  }
  FrameObservation obs = new_obs();
  obs.sprites.resize(5);
  FrameCellIndexV2 index(obs);
  const auto res =
      resolve_candidates_v2({pose}, DrawingCatalogV2{}, index, 0, 5);
  const auto plan = build_composition_plan_v2(obs, res);
  const ScreenRectV2 undrawn{84, 50, 16, 6}; // local lines 10..15
  check(plan.hd_draws.size() == 1 &&
            !any_intersects(plan.hd_draws[0].visible_rects, undrawn) &&
            area_of(plan.hd_draws[0].visible_rects) == 80LL * 16 - 16LL * 6,
        "IR-5.09 / E-8: the Pose HD is not drawn on member lines 10..15");
  std::size_t suppressed = 0;
  for (const auto s : plan.suppressed_sprites) {
    suppressed += s;
  }
  check(suppressed == 5, "IR-5.09: the 5 claimed sprites are suppressed");
}

// --- IR-5.10 / T-18 -------------------------------------------------------

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    h ^= (v >> (i * 8)) & 0xFFU;
    h *= 1099511628211ULL;
  }
  return h;
}

/// Digest over the Drawing-side fixtures. F-5..F-7 (Poses) are pinned by the
/// Rust test `pose_match_v2::tests::ir510_pose_fixture_digest`.
std::uint64_t fixtures_digest() {
  std::uint64_t h = 14695981039346656037ULL;
  const auto f1_transparent = [](int cx, int cy) { return cy * 22 + cx < 176; };

  // F-1: 22x18, 176 transparent + 220 significant.
  {
    DrawingCatalogV2 cat;
    cat.add(region_drawing(1, 4, 4, 22, 18, {}, f1_transparent));
    FrameObservation obs = new_obs();
    add_region(obs, 4, 4, 22, 18, 0, 0, 0, f1_transparent);
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  // F-2: the same with 5, 22 and 30 altered cells, quorum 90 %.
  for (const int altered : {5, 22, 30}) {
    DrawingOptionsV2 q90{};
    q90.quorum_enabled = true;
    q90.quorum_percent = 90;
    DrawingCatalogV2 cat;
    cat.add(region_drawing(1, 4, 4, 22, 18, q90, f1_transparent));
    FrameObservation obs = new_obs();
    add_region(obs, 4, 4, 22, 18, 0, 0, 0, f1_transparent);
    int done = 0;
    for (auto &c : obs.cells) {
      if (!c.transparent && done < altered) {
        c.content_hash = hash_for_pos(done, 200, 0x22);
        ++done;
      }
    }
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  // F-3: partially out by each edge and across the plane wrap.
  const std::array<std::array<int, 4>, 5> f3{{{-10, 4, 0, 0},
                                              {4, -10, 0, 0},
                                              {30, 4, 0, 0},
                                              {4, 20, 0, 0},
                                              {60, 4, 60 * 8 - 64, 0}}};
  for (const auto &p : f3) {
    DrawingCatalogV2 cat;
    cat.add(region_drawing(1, p[0], p[1], 22, 18, {}, f1_transparent));
    FrameObservation obs = new_obs();
    add_region(obs, p[0], p[1], 22, 18, 0, p[2], p[3], f1_transparent);
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  // F-4: exact palette rejects another palette; free palette accepts it.
  for (const bool free_palette : {false, true}) {
    DrawingOptionsV2 opts{};
    opts.free_palette = free_palette;
    DrawingCatalogV2 cat;
    cat.add(region_drawing(4, 2, 2, 4, 4, opts));
    FrameObservation obs = new_obs();
    add_region(obs, 2, 2, 4, 4);
    for (auto &c : obs.cells) {
      c.palette = 1;
    }
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  // F-8: Window over a Plane A Drawing, four orientations.
  for (const auto &w :
       {WindowRect{0, 0, 320, 32}, WindowRect{0, 40, 320, 184},
        WindowRect{0, 0, 32, 224}, WindowRect{40, 0, 280, 224}}) {
    DrawingCatalogV2 cat;
    cat.add(region_drawing(7, 2, 2, 6, 4));
    FrameObservation obs = new_obs();
    obs.window = w;
    add_region(obs, 2, 2, 6, 4);
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  // F-9: constant scroll, and a deformed cell displaced inside its row.
  for (const bool deformed : {false, true}) {
    DrawingCatalogV2 cat;
    cat.add(region_drawing(9, 2, 2, 4, 4));
    FrameObservation obs = new_obs();
    add_region(obs, 2, 2, 4, 4, 0, 5, 3);
    if (deformed) {
      auto *c = cell_at(obs, 0, 3, 3);
      c->deformed = true;
      c->screen_x += 3;
    }
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  // F-10: candidates of the same rank sharing members (E-5) and a chain.
  {
    DrawingOptionsV2 q90{};
    q90.quorum_enabled = true;
    q90.quorum_percent = 90;
    DrawingCatalogV2 cat;
    cat.add(region_drawing(1, 0, 0, 8, 5));
    cat.add(region_drawing(2, 0, 4, 8, 8, q90));
    FrameObservation obs = new_obs();
    add_region(obs, 0, 0, 8, 12);
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  // F-11: 8192 Drawings, 4096 observed cells (64 x 64 over both planes).
  {
    DrawingCatalogV2 cat;
    for (int i = 0; i < 8192; ++i) {
      const int x = (i * 7) % 60;
      const int y = (i * 3) % 28;
      cat.add(region_drawing(static_cast<std::uint64_t>(i + 1), x, y, 2, 2));
    }
    FrameObservation obs = new_obs();
    add_region(obs, 0, 0, 64, 32, 0);
    add_region(obs, 0, 0, 64, 32, 1);
    finalize_visibility(obs);
    h = mix(h, run_frame(cat, obs).digest);
  }
  return h;
}

// Pinned on Windows x64 (IR-5.10). Linux x64 must produce the same (IR-5.11).
constexpr std::uint64_t kExpectedFixturesDigest = 0xc03fbd5694eba083ULL;

void test_ir510_fixture_digest() {
  const std::uint64_t first = fixtures_digest();
  const std::uint64_t second = fixtures_digest();
  std::printf("      fixtures digest = 0x%016" PRIx64 "\n", first);
  check(first == second,
        "IR-5.10: two runs over F-1..F-4, F-8..F-11 give the same digest");
  check(first == kExpectedFixturesDigest,
        "IR-5.10 / T-18: the digest equals the pinned summary");
}

} // namespace

int main() {
  test_ir501_comparator_four_criteria();
  test_ir502_e6_keyframe_beats_pose();
  test_ir503_e5_reclaim_and_reevaluate();
  test_ir504_chain_of_50_terminates();
  test_ir505_pipeline_selection();
  test_ir505a_read_identity_contract();
  test_ir505b_v2_tiles_round_trip();
  test_ir505d_parse_poses_v2();
  test_ir1111_pose_id_matches_v1();
  test_ir506_ir507_t13_composition();
  test_ir508_e10_window_clip();
  test_ir509_e8_pose_line_clip();
  test_ir510_fixture_digest();
  return failures == 0 ? 0 : 1;
}
