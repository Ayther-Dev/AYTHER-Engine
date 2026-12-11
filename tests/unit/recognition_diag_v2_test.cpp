#include "ayther_core_ffi.h"
#include "engine/recognition_diag.hpp"
#include "explain_lib.hpp"
#include "session/frame_observation.h"
#include "session/plane_set_match.h"
#include "session/plane_set_match_v2.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

namespace {

std::atomic<bool> g_track_allocs{false};
std::atomic<std::size_t> g_alloc_count{0};

} // namespace

void *operator new(std::size_t sz) {
  if (g_track_allocs.load(std::memory_order_relaxed)) {
    g_alloc_count.fetch_add(1, std::memory_order_relaxed);
  }
  void *p = std::malloc(sz == 0 ? 1 : sz);
  if (!p) {
    throw std::bad_alloc();
  }
  return p;
}

void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }

namespace {

using ayther::engine::RecognitionDiagGate;
using ayther::engine::RecognitionMemberStatus;
using ayther::session::CellVisibilityReason;
using ayther::session::DrawingCatalogV2;
using ayther::session::DrawingEntryV2;
using ayther::session::DrawingMemberV2;
using ayther::session::FrameCellIndexV2;
using ayther::session::FrameObservation;
using ayther::session::MemberDiagStatusV2;
using ayther::session::ObservedCellV2;
using ayther::session::OccupiedOwner;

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
  tile[2] = 0x5AU;
  return ayther_plane_cell_content_hash_v2(tile.data());
}

void test_all_8_v2_diag_states_ir317() {
  const std::array<std::uint8_t, 32> zero_tile{};
  const std::uint64_t trans_hash =
      ayther_plane_cell_content_hash_v2(zero_tile.data());

  // 8 members covering all 8 states of RF-1.2
  std::vector<DrawingMemberV2> members;
  for (int i = 0; i < 6; ++i) {
    members.push_back(
        {hash_for_id(static_cast<std::uint32_t>(10 + i)), 1, false, false, i,
         0, false});
  }
  members.push_back({trans_hash, 0, false, false, 6, 0, true});
  members.push_back({trans_hash, 0, false, false, 7, 0, true});

  const auto entry = ayther::session::make_drawing_entry_v2(
      42, "DiagAll8", 8, 1, {}, std::move(members));

  FrameObservation obs{};
  obs.mode = {true, 320, 224, 224};
  // 0: Matched
  obs.cells.push_back({hash_for_id(10), 10, 0, 1, false, false, 2, 2, 16, 16,
                       false, false, true, CellVisibilityReason::Visible});
  // 1: DifferentContent
  obs.cells.push_back({hash_for_id(999), 999, 0, 1, false, false, 3, 2, 24, 16,
                       false, false, true, CellVisibilityReason::Visible});
  // 2: Occupied
  obs.cells.push_back({hash_for_id(12), 12, 0, 1, false, false, 4, 2, 32, 16,
                       false, false, true, CellVisibilityReason::Visible});
  // 3: NotVisible (Window)
  obs.cells.push_back({hash_for_id(13), 13, 0, 1, false, false, 5, 2, 40, 16,
                       false, false, false, CellVisibilityReason::Window});
  // 4: DifferentPalette
  obs.cells.push_back({hash_for_id(14), 14, 0, 3, false, false, 6, 2, 48, 16,
                       false, false, true, CellVisibilityReason::Visible});
  // 5: DifferentFlip
  obs.cells.push_back({hash_for_id(15), 15, 0, 1, true, false, 7, 2, 56, 16,
                       false, false, true, CellVisibilityReason::Visible});
  // 6: ExcusedTransparent (transparent on screen)
  obs.cells.push_back({trans_hash, 0, 0, 0, false, false, 8, 2, 64, 16, false,
                       true, false, CellVisibilityReason::Transparent});
  // 7: TransparentWithScreenContent (non-transparent on screen)
  obs.cells.push_back({hash_for_id(777), 777, 0, 0, false, false, 9, 2, 72, 16,
                       false, false, true, CellVisibilityReason::Visible});

  std::vector<std::uint8_t> consumed(obs.cells.size(), 0);
  std::vector<OccupiedOwner> owners(obs.cells.size());
  consumed[2] = 1;
  owners[2] = {100, 1}; // Pose #100

  FrameCellIndexV2 index(obs);
  const auto diag = ayther::session::diagnose_drawing_placement_v2(
      entry, index, 0, 2, 2, 16, 16, false, consumed, owners);

  check(diag.members.size() == 8, "IR-3.17: evaluates all 8 members without early exit");
  check(diag.members[0].status == MemberDiagStatusV2::Matched, "state 0: Matched");
  check(diag.members[1].status == MemberDiagStatusV2::DifferentContent,
        "state 1: DifferentContent");
  check(diag.members[2].status == MemberDiagStatusV2::Occupied &&
            diag.members[2].occupied_by_id == 100 &&
            diag.members[2].occupied_by_rank == 1,
        "state 2: Occupied with owner id and rank");
  check(diag.members[3].status == MemberDiagStatusV2::NotVisible &&
            diag.members[3].not_visible_reason == CellVisibilityReason::Window,
        "state 3: NotVisible with Window reason");
  check(diag.members[4].status == MemberDiagStatusV2::DifferentPalette,
        "state 4: DifferentPalette");
  check(diag.members[5].status == MemberDiagStatusV2::DifferentFlip,
        "state 5: DifferentFlip");
  check(diag.members[6].status == MemberDiagStatusV2::ExcusedTransparent,
        "state 6: ExcusedTransparent");
  check(diag.members[7].status == MemberDiagStatusV2::TransparentWithScreenContent,
        "state 7: TransparentWithScreenContent");
}

void test_near_match_cap_50_of_120_ir318() {
  DrawingCatalogV2 catalog;
  FrameObservation obs{};
  obs.mode = {true, 320, 224, 224};

  const std::uint64_t anchor_h = hash_for_id(5001);
  const std::uint64_t miss_h = hash_for_id(5002);
  // 120 distinct drawings, each 2x1: cell 0 matches anchor_h, cell 1 fails miss_h
  // Place each at distinct x/y on a 64x32 plane (use 120 distinct elements sharing 1 cell or 120 cells)
  obs.cells.push_back({anchor_h, 1, 0, 0, false, false, 0, 0, 0, 0, false, false,
                       true, CellVisibilityReason::Visible});
  obs.cells.push_back({hash_for_id(9999), 2, 0, 0, false, false, 1, 0, 8, 0,
                       false, false, true, CellVisibilityReason::Visible});

  for (std::uint64_t id = 1; id <= 120; ++id) {
    catalog.add(ayther::session::make_drawing_entry_v2(
        id, "Cand" + std::to_string(id), 2, 1, {},
        {{anchor_h, 0, false, false, 0, 0, false},
         {miss_h, 0, false, false, 1, 0, false}}));
  }

  FrameCellIndexV2 index(obs);
  std::vector<std::uint8_t> consumed(obs.cells.size(), 0);
  const auto list =
      ayther::session::collect_near_matches_v2(catalog, index, consumed);
  check(list.total_candidates == 120 && list.items.size() == 50,
        "IR-3.18 / R-16: 120 candidates capped to 50 items with total=120");
}

void test_public_api_contract_v1_vs_v2_ir319_and_zero_cost_ir320() {
  // IR-3.19: v1 pack only returns v1 states; v2 pack also returns v2 states
  ayther::session::PlaneSetMatchDiag v1_diag{};
  v1_diag.occurrence = ayther::session::PlaneSetMatch{0, 16, 16};
  v1_diag.matched_count = 1;
  v1_diag.visible_count = 2;
  v1_diag.members.push_back(
      {0, 0, 0, 16, 16, ayther::session::PlaneSetMemberStatus::Matched, 1, 1});
  v1_diag.members.push_back(
      {1, 1, 0, 24, 16, ayther::session::PlaneSetMemberStatus::DifferentContent,
       2, 3});
  const auto pub_v1 = ayther::session::to_public_near_match_list_v1(
      std::span<const ayther::session::PlaneSetMatchDiag>(&v1_diag, 1), 1,
      "V1El");
  bool all_v1_valid = true;
  for (const auto &m : pub_v1.items[0].members) {
    if (!ayther::engine::is_diag_status_valid_for_contract(
            m.status, pub_v1.identity_contract_version)) {
      all_v1_valid = false;
    }
  }
  check(pub_v1.identity_contract_version == 1 && all_v1_valid,
        "IR-3.19: v1 pack emits only v1-valid states");

  check(!ayther::engine::is_diag_status_valid_for_contract(
            RecognitionMemberStatus::DifferentPalette, 1) &&
            ayther::engine::is_diag_status_valid_for_contract(
                RecognitionMemberStatus::DifferentPalette, 2),
        "IR-3.19: DifferentPalette is invalid in v1 and valid in v2");

  // IR-3.20: inactive diagnostic performs 0 allocations across 100 frames
  RecognitionDiagGate gate;
  gate.set_enabled(false);
  g_alloc_count.store(0, std::memory_order_relaxed);
  g_track_allocs.store(true, std::memory_order_relaxed);
  for (int f = 0; f < 100; ++f) {
    gate.run_if_enabled([&]() {
      std::vector<int> dummy(100, f);
      (void)dummy;
    });
  }
  g_track_allocs.store(false, std::memory_order_relaxed);
  check(g_alloc_count.load(std::memory_order_relaxed) == 0,
        "IR-3.20: inactive diagnostic allocates 0 times across 100 frames");
}

void test_recognition_explain_v2_ir321() {
  using namespace ayther::tools::recognition_explain;
  DrawingCatalogV2 catalog;
  catalog.add(ayther::session::make_drawing_entry_v2(
      7, "F-2 Test", 3, 1, {},
      {{hash_for_id(201), 0, false, false, 0, 0, false},
       {hash_for_id(202), 1, false, false, 1, 0, false},
       {hash_for_id(203), 0, false, false, 2, 0, false}}));

  FrameObservation obs{};
  obs.mode = {true, 320, 224, 224};
  obs.cells.push_back({hash_for_id(201), 1, 0, 0, false, false, 0, 0, 0, 0,
                       false, false, true, CellVisibilityReason::Visible});
  obs.cells.push_back({hash_for_id(202), 2, 0, 2, false, false, 1, 0, 8, 0,
                       false, false, true, CellVisibilityReason::Visible});
  obs.cells.push_back({hash_for_id(203), 3, 0, 0, true, false, 2, 0, 16, 0,
                       false, false, true, CellVisibilityReason::Visible});

  ExplainArgs args{};
  const auto list = build_explain_reports_v2(obs, catalog, args);
  const auto text = format_explain_report_v2(24813, list);
  check(text.find("Different palette") != std::string::npos &&
            text.find("Different flip") != std::string::npos,
        "IR-3.21 / T-14: recognition_explain v2 lists failing members with v2 states");
}

} // namespace

int main() {
  test_all_8_v2_diag_states_ir317();
  test_near_match_cap_50_of_120_ir318();
  test_public_api_contract_v1_vs_v2_ir319_and_zero_cost_ir320();
  test_recognition_explain_v2_ir321();
  return failures == 0 ? 0 : 1;
}
