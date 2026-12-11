#include "ayther_core_ffi.h"
#include "session/frame_observation.h"
#include "session/plane_set_match_v2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

using ayther::session::CellVisibilityReason;
using ayther::session::DrawingEntryV2;
using ayther::session::DrawingEvalStatsV2;
using ayther::session::DrawingMemberV2;
using ayther::session::DrawingOptionsV2;
using ayther::session::FrameCellIndexV2;
using ayther::session::FrameObservation;
using ayther::session::MatchResultKind;
using ayther::session::ObservedCellV2;

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    ++failures;
  }
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

std::uint64_t hash_for_id(std::uint32_t id) {
  std::array<std::uint8_t, 32> tile{};
  tile[0] = static_cast<std::uint8_t>(id & 0xFFU);
  tile[1] = static_cast<std::uint8_t>((id >> 8U) & 0xFFU);
  tile[2] = static_cast<std::uint8_t>((id >> 16U) & 0xFFU);
  tile[3] = 0xA5U; // non-zero so never transparent
  return ayther_plane_cell_content_hash_v2(tile.data());
}

// Build F-1: 22x18 = 396 members, 176 transparent, 220 significant (palette 2)
DrawingEntryV2 make_f1_drawing(DrawingOptionsV2 opts = {}) {
  std::vector<DrawingMemberV2> members;
  members.reserve(22 * 18);
  const std::array<std::uint8_t, 32> zero_tile{};
  const std::uint64_t trans_hash =
      ayther_plane_cell_content_hash_v2(zero_tile.data());
  int idx = 0;
  for (int y = 0; y < 18; ++y) {
    for (int x = 0; x < 22; ++x) {
      DrawingMemberV2 m{};
      m.cx = x;
      m.cy = y;
      m.palette = 2;
      if (idx < 176) {
        m.content_hash = trans_hash;
        m.transparent = true;
      } else {
        m.content_hash = hash_for_id(static_cast<std::uint32_t>(1000 + idx));
        m.transparent = false;
      }
      members.push_back(m);
      ++idx;
    }
  }
  return ayther::session::make_drawing_entry_v2(1, "F-1 Explosion", 22, 18, opts,
                                                std::move(members));
}

FrameObservation make_obs_from_drawing(const DrawingEntryV2 &entry,
                                       int origin_px = 4, int origin_py = 4,
                                       int plane_w = 64, int plane_h = 32) {
  FrameObservation obs{};
  obs.mode = {true, 320, 224, 224};
  for (const auto &m : entry.members) {
    ObservedCellV2 c{};
    c.content_hash = m.content_hash;
    c.plane = 0;
    c.palette = m.palette;
    c.h_flip = m.h_flip;
    c.v_flip = m.v_flip;
    c.plane_x = (origin_px + m.cx) % plane_w;
    c.plane_y = (origin_py + m.cy) % plane_h;
    c.screen_x = c.plane_x * 8;
    c.screen_y = c.plane_y * 8;
    c.transparent = m.transparent;
    c.visible = !m.transparent;
    c.visibility_reason = m.transparent ? CellVisibilityReason::Transparent
                                        : CellVisibilityReason::Visible;
    obs.cells.push_back(c);
  }
  return obs;
}

void test_catalog_index_anchor_and_t03_e1() {
  const auto f1 = make_f1_drawing();
  check(f1.members.size() == 396 && f1.significant_count == 220,
        "IR-3.01: F-1 has 396 members and 220 significant");

  auto obs = make_obs_from_drawing(f1, 60, 2); // wraps around 64-wide plane!
  // Add extra duplicates of significant member 176 so anchor picks a rarer one
  ObservedCellV2 dup = obs.cells[176];
  dup.plane_x = 0;
  dup.plane_y = 30;
  obs.cells.push_back(dup);

  FrameCellIndexV2 index(obs, 64, 32);
  const auto *wrapped_cell = index.find_at(0, 60 + 21, 2);
  check(wrapped_cell != nullptr &&
            wrapped_cell->content_hash == f1.members[21].content_hash,
        "IR-3.02: FrameCellIndexV2 wraps plane coordinates in O(1)");

  const auto anchors = ayther::session::select_anchor_members_v2(f1, index);
  check(anchors.size() == 1 && !f1.members[anchors[0]].transparent &&
            anchors[0] != 176,
        "IR-3.03: anchor is non-transparent and skips higher-frequency member");

  // T-03 / E-1: F-1 recognized, and STILL recognized when transparent cells change!
  std::vector<std::uint8_t> consumed(obs.cells.size(), 0);
  const auto match1 = ayther::session::match_drawing_v2(f1, index, consumed);
  check(match1.has_value() && match1->kind == MatchResultKind::Complete &&
            match1->matched_count == 220 && match1->visible_count == 220 &&
            match1->area_cells == 396,
        "T-03/E-1: F-1 complete match (220/220)");

  // Alter all 176 transparent cells on screen to arbitrary non-transparent content
  for (int i = 0; i < 176; ++i) {
    obs.cells[i].content_hash = hash_for_id(9999);
    obs.cells[i].transparent = false;
    obs.cells[i].visible = true;
    obs.cells[i].visibility_reason = CellVisibilityReason::Visible;
  }
  FrameCellIndexV2 altered_index(obs, 64, 32);
  const auto match2 =
      ayther::session::match_drawing_v2(f1, altered_index, consumed);
  check(match2.has_value() && match2->kind == MatchResultKind::Complete &&
            match2->matched_count == 220,
        "T-03/E-1: F-1 still recognized when transparent cells are altered");
}

void test_early_exit_exact_palette_e4_flip_mirror_deformed() {
  // Exact early exit (IR-3.05): fail on 1st member -> evaluates far fewer than 220
  const auto f1 = make_f1_drawing();
  auto obs = make_obs_from_drawing(f1);
  // Make the 1st significant member (index 176) have wrong content, and
  // ensure anchor is NOT index 176 (by duplicating 176? No, 176 is absent so anchor picks 177).
  obs.cells[176].content_hash = hash_for_id(88888);
  FrameCellIndexV2 idx_fail(obs);
  std::vector<std::uint8_t> consumed(obs.cells.size(), 0);
  DrawingEvalStatsV2 stats{};
  const auto fail_res =
      ayther::session::match_drawing_v2(f1, idx_fail, consumed, &stats);
  check(!fail_res.has_value() && stats.early_exits == 1 &&
            stats.members_evaluated < f1.members.size(),
        "IR-3.05: exact rule early-exits before evaluating all members");

  // IR-3.06: exact palette fails when palette differs
  std::vector<DrawingMemberV2> pal_members;
  for (int i = 0; i < 4; ++i) {
    pal_members.push_back(
        {hash_for_id(static_cast<std::uint32_t>(10 + i)),
         static_cast<std::uint8_t>(i < 2 ? 1 : 2), false, false, i, 0, false});
  }
  const auto exact_pal =
      ayther::session::make_drawing_entry_v2(2, "Pal", 4, 1, {}, pal_members);
  auto pal_obs = make_obs_from_drawing(exact_pal);
  pal_obs.cells[0].palette = 3; // change palette 1 -> 3
  check(!ayther::session::match_drawing_v2(
             exact_pal, FrameCellIndexV2(pal_obs),
             std::vector<std::uint8_t>(pal_obs.cells.size(), 0))
             .has_value(),
        "IR-3.06: default exact palette rejects palette change");

  // IR-3.07 (E-4): free_palette uniform mapping
  DrawingOptionsV2 free_opts{};
  free_opts.free_palette = true;
  const auto free_pal = ayther::session::make_drawing_entry_v2(
      3, "FreePal", 4, 1, free_opts, pal_members);
  // Row 1 of E-4: 1->3 and 2->3 (many-to-one is uniform!)
  auto e4_row1 = make_obs_from_drawing(free_pal);
  for (auto &c : e4_row1.cells) {
    c.palette = 3;
  }
  check(ayther::session::match_drawing_v2(
            free_pal, FrameCellIndexV2(e4_row1),
            std::vector<std::uint8_t>(e4_row1.cells.size(), 0))
            .has_value(),
        "IR-3.07 / E-4 row 1: many-to-one (1->3, 2->3) uniform palette matches");

  // Row 2 of E-4: 1->3 in cell 0 and 1->0 in cell 1 (not a function!)
  auto e4_row2 = e4_row1;
  e4_row2.cells[1].palette = 0;
  check(!ayther::session::match_drawing_v2(
             free_pal, FrameCellIndexV2(e4_row2),
             std::vector<std::uint8_t>(e4_row2.cells.size(), 0))
             .has_value(),
        "IR-3.07 / E-4 row 2: inconsistent mapping (1->3, 1->0) fails");

  // Row 3 of E-4: identity mapping
  auto e4_row3 = make_obs_from_drawing(free_pal);
  check(ayther::session::match_drawing_v2(
            free_pal, FrameCellIndexV2(e4_row3),
            std::vector<std::uint8_t>(e4_row3.cells.size(), 0))
            .has_value(),
        "IR-3.07 / E-4 row 3: identity palette mapping matches");

  // IR-3.08: flip mismatch fails
  auto flip_obs = make_obs_from_drawing(exact_pal);
  flip_obs.cells[2].h_flip = true;
  check(!ayther::session::match_drawing_v2(
             exact_pal, FrameCellIndexV2(flip_obs),
             std::vector<std::uint8_t>(flip_obs.cells.size(), 0))
             .has_value(),
        "IR-3.08: flipped cell fails against non-flipped member");

  // IR-3.09: mirror allowed vs disallowed
  DrawingOptionsV2 mir_opts{};
  mir_opts.allow_mirror = true;
  const auto mir_entry = ayther::session::make_drawing_entry_v2(
      4, "Mirror", 4, 1, mir_opts, pal_members);
  FrameObservation mir_obs{};
  mir_obs.mode = {true, 320, 224, 224};
  for (int i = 0; i < 4; ++i) {
    ObservedCellV2 c{};
    c.content_hash = pal_members[static_cast<std::size_t>(i)].content_hash;
    c.palette = pal_members[static_cast<std::size_t>(i)].palette;
    c.h_flip = !pal_members[static_cast<std::size_t>(i)].h_flip;
    c.plane_x = 10 + (3 - i);
    c.plane_y = 5;
    c.screen_x = c.plane_x * 8;
    c.screen_y = c.plane_y * 8;
    c.visible = true;
    mir_obs.cells.push_back(c);
  }
  const std::vector<std::uint8_t> no_cons(mir_obs.cells.size(), 0);
  check(!ayther::session::match_drawing_v2(exact_pal, FrameCellIndexV2(mir_obs),
                                           no_cons)
             .has_value(),
        "IR-3.09: mirrored drawing rejected when allow_mirror=false");
  const auto mir_res = ayther::session::match_drawing_v2(
      mir_entry, FrameCellIndexV2(mir_obs), no_cons);
  check(mir_res.has_value() && mir_res->mirrored,
        "IR-3.09: mirrored drawing recognized when allow_mirror=true");

  // IR-3.10 (DT-6): deformed cell fails when screen position differs
  auto def_obs = make_obs_from_drawing(exact_pal);
  def_obs.cells[2].deformed = true;
  def_obs.cells[2].screen_x += 4;
  check(!ayther::session::match_drawing_v2(
             exact_pal, FrameCellIndexV2(def_obs),
             std::vector<std::uint8_t>(def_obs.cells.size(), 0))
             .has_value(),
        "IR-3.10 / DT-6: deformed cell with shifted screen_x fails");
}

void test_quorum_e2_k_anchors_early_exit_occupied_and_classification() {
  DrawingOptionsV2 q90{};
  q90.quorum_enabled = true;
  q90.quorum_percent = 90;
  const auto f1_q90 = make_f1_drawing(q90);

  // E-2 row 1: 220 visible, 15 altered -> 205/220 (>= 198) -> Partial!
  auto obs205 = make_obs_from_drawing(f1_q90);
  for (int i = 0; i < 15; ++i) {
    obs205.cells[static_cast<std::size_t>(176 + i)].content_hash =
        hash_for_id(77000 + static_cast<std::uint32_t>(i));
  }
  const std::vector<std::uint8_t> cons205(obs205.cells.size(), 0);
  const auto res205 = ayther::session::match_drawing_v2(
      f1_q90, FrameCellIndexV2(obs205), cons205);
  check(res205.has_value() && res205->kind == MatchResultKind::Partial &&
            res205->matched_count == 205 && res205->visible_count == 220,
        "IR-3.11/3.12/3.16 / E-2 row 1: 205/220 recognized as Partial even when rarest anchors fail");

  // E-2 row 2: 220 visible, 30 altered -> 190/220 (< 198) -> None, and early-exits at failure 23!
  auto obs190 = make_obs_from_drawing(f1_q90);
  for (int i = 0; i < 30; ++i) {
    obs190.cells[static_cast<std::size_t>(176 + i)].content_hash =
        hash_for_id(78000 + static_cast<std::uint32_t>(i));
  }
  DrawingEvalStatsV2 q_stats{};
  const auto res190 = ayther::session::match_drawing_v2(
      f1_q90, FrameCellIndexV2(obs190), cons205, &q_stats);
  check(!res190.has_value() && q_stats.early_exits > 0 &&
            q_stats.members_evaluated < 23 * 396,
        "IR-3.14 / E-2 row 2: 190/220 fails and early-exits when failures > 22");

  // E-2 row 3: 6 visible, 1 altered -> 5/6 (< ceil(0.9*6)=6) -> None
  auto obs6 = make_obs_from_drawing(f1_q90);
  for (std::size_t i = 176 + 6; i < obs6.cells.size(); ++i) {
    obs6.cells[i].visible = false;
    obs6.cells[i].visibility_reason = CellVisibilityReason::OffScreen;
  }
  obs6.cells[176].content_hash = hash_for_id(79000);
  check(!ayther::session::match_drawing_v2(f1_q90, FrameCellIndexV2(obs6), cons205)
             .has_value(),
        "IR-3.13 / E-2 row 3: 5/6 visible fails both exact and 90% quorum");

  // E-2 row 4: 3 visible, all 3 match -> Complete via exact rule even with quorum!
  auto obs3 = make_obs_from_drawing(f1_q90);
  for (std::size_t i = 176 + 3; i < obs3.cells.size(); ++i) {
    obs3.cells[i].visible = false;
    obs3.cells[i].visibility_reason = CellVisibilityReason::OffScreen;
  }
  const auto res3 =
      ayther::session::match_drawing_v2(f1_q90, FrameCellIndexV2(obs3), cons205);
  check(res3.has_value() && res3->kind == MatchResultKind::Complete &&
            res3->matched_count == 3 && res3->visible_count == 3,
        "IR-3.13 / E-2 row 4: 3/3 visible recognized as Complete by exact rule");

  // IR-3.13: 100% quorum identical to exact rule
  DrawingOptionsV2 q100{};
  q100.quorum_enabled = true;
  q100.quorum_percent = 100;
  const auto f1_q100 = make_f1_drawing(q100);
  check(!ayther::session::match_drawing_v2(f1_q100, FrameCellIndexV2(obs205),
                                           cons205)
             .has_value(),
        "IR-3.13: 100% quorum rejects 205/220 just like exact rule");

  // IR-3.15 (T-05): 3 occupied cells count as non-matching in the denominator
  auto obs_occ = make_obs_from_drawing(f1_q90);
  std::vector<std::uint8_t> cons_occ(obs_occ.cells.size(), 0);
  cons_occ[176] = 1;
  cons_occ[177] = 1;
  cons_occ[178] = 1;
  const auto res_occ = ayther::session::match_drawing_v2(
      f1_q90, FrameCellIndexV2(obs_occ), cons_occ);
  check(res_occ.has_value() && res_occ->kind == MatchResultKind::Partial &&
            res_occ->matched_count == 217 && res_occ->visible_count == 220,
        "IR-3.15 / T-05: 3 occupied cells yield 217/220");
}

} // namespace

int main() {
  test_catalog_index_anchor_and_t03_e1();
  test_early_exit_exact_palette_e4_flip_mirror_deformed();
  test_quorum_e2_k_anchors_early_exit_occupied_and_classification();
  return failures == 0 ? 0 : 1;
}
