#pragma once

#include "ayther_core_ffi.h"
#include "engine/recognition_diag.hpp"
#include "session/frame_observation.h"
#include "session/plane_set_match.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ayther::session {

struct DrawingMemberV2 {
  std::uint64_t content_hash = 0;
  std::uint8_t palette = 0; // 0..3
  bool h_flip = false;
  bool v_flip = false;
  int cx = 0;
  int cy = 0;
  bool transparent = false;
};

struct DrawingOptionsV2 {
  bool free_palette = false;
  bool allow_mirror = false;
  bool quorum_enabled = false;
  std::uint8_t quorum_percent = 100; // 1..100
  std::uint8_t rank = 2;             // Drawing = 2
};

struct DrawingEntryV2 {
  std::uint64_t id = 0;
  std::string name;
  int width_cells = 0;
  int height_cells = 0;
  DrawingOptionsV2 options{};
  std::vector<DrawingMemberV2> members;
  std::vector<std::size_t> significant_indices;
  std::size_t significant_count = 0;

  [[nodiscard]] constexpr int area_cells() const noexcept {
    return width_cells * height_cells;
  }
};

/// Build a DrawingEntryV2 with precomputed significant_indices and
/// significant_count (IR-3.01).
[[nodiscard]] DrawingEntryV2 make_drawing_entry_v2(
    std::uint64_t id, std::string name, int width_cells, int height_cells,
    DrawingOptionsV2 options, std::vector<DrawingMemberV2> members);

class DrawingCatalogV2 {
public:
  void add(DrawingEntryV2 entry) { entries_.push_back(std::move(entry)); }
  void clear() { entries_.clear(); }
  [[nodiscard]] const std::vector<DrawingEntryV2> &entries() const noexcept {
    return entries_;
  }
  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

private:
  std::vector<DrawingEntryV2> entries_;
};

/// Per-frame O(1) index of observed cells by content hash and by wrapped
/// plane coordinates (IR-3.02, DT-5).
class FrameCellIndexV2 {
public:
  FrameCellIndexV2() = default;
  FrameCellIndexV2(const FrameObservation &obs, int plane_w_a = 64,
                   int plane_h_a = 32, int plane_w_b = 64, int plane_h_b = 32);

  [[nodiscard]] std::span<const std::size_t>
  cells_with_hash(std::uint64_t content_hash) const noexcept;

  /// O(1) lookup by plane and wrapped plane coordinates. Returns nullptr if
  /// not present in the frame observation.
  [[nodiscard]] const ObservedCellV2 *
  find_at(std::uint8_t plane, int plane_x, int plane_y,
          std::size_t *out_cell_index = nullptr) const noexcept;

  [[nodiscard]] int plane_width(std::uint8_t plane) const noexcept {
    return plane == 1 ? plane_w_[1] : plane_w_[0];
  }
  [[nodiscard]] int plane_height(std::uint8_t plane) const noexcept {
    return plane == 1 ? plane_h_[1] : plane_h_[0];
  }
  [[nodiscard]] std::size_t cell_count() const noexcept {
    return obs_ ? obs_->cells.size() : 0;
  }
  [[nodiscard]] const ObservedCellV2 &cell_at(std::size_t idx) const noexcept {
    return obs_->cells[idx];
  }

private:
  const FrameObservation *obs_ = nullptr;
  int plane_w_[2] = {64, 64};
  int plane_h_[2] = {32, 32};
  std::unordered_map<std::uint64_t, std::vector<std::size_t>> by_hash_;
  std::unordered_map<std::uint64_t, std::size_t> by_grid_;
};

enum class MatchResultKind : std::uint8_t {
  None = 0,
  Partial = 1,
  Complete = 2,
};

struct DrawingMatchResultV2 {
  MatchResultKind kind = MatchResultKind::None;
  std::uint64_t element_id = 0;
  std::uint8_t plane = 0;
  int origin_px = 0;
  int origin_py = 0;
  int screen_x = 0;
  int screen_y = 0;
  bool mirrored = false;
  std::size_t matched_count = 0;
  std::size_t visible_count = 0;
  int area_cells = 0;
  std::vector<std::uint32_t> matched_cell_indices;
};

struct DrawingEvalStatsV2 {
  std::size_t members_evaluated = 0;
  std::size_t early_exits = 0;
};

/// Select anchor member indices for evaluation (IR-3.03, IR-3.12):
/// - Exact rule: 1 least-frequent significant member.
/// - Quorum rule: K = visibles_est - required + 1 least-frequent significant
///   members (or all significant members when K >= significant_count).
[[nodiscard]] std::vector<std::size_t>
select_anchor_members_v2(const DrawingEntryV2 &entry,
                         const FrameCellIndexV2 &index);

/// Evaluate a single DrawingEntryV2 at all candidate anchor placements
/// (IR-3.04..IR-3.16). Returns the best match (Complete before Partial, more
/// matched, smaller origin) if any passes exact or quorum rules.
[[nodiscard]] std::optional<DrawingMatchResultV2>
match_drawing_v2(const DrawingEntryV2 &entry, const FrameCellIndexV2 &index,
                 std::span<const std::uint8_t> consumed_cells,
                 DrawingEvalStatsV2 *stats = nullptr);

// --- Diagnostic M-6 (IR-3.17..IR-3.20) ------------------------------------

enum class MemberDiagStatusV2 : std::uint8_t {
  Matched = 0,
  DifferentContent = 1,
  Occupied = 2,
  NotVisible = 3,
  DifferentPalette = 4,
  DifferentFlip = 5,
  ExcusedTransparent = 6,
  TransparentWithScreenContent = 7,
};

struct MemberDiagV2 {
  std::size_t member_index = 0;
  int cx = 0;
  int cy = 0;
  int screen_x = 0;
  int screen_y = 0;
  MemberDiagStatusV2 status = MemberDiagStatusV2::NotVisible;
  CellVisibilityReason not_visible_reason = CellVisibilityReason::OffScreen;
  std::uint64_t expected_hash = 0;
  std::uint64_t actual_hash = 0;
  std::uint8_t expected_palette = 0;
  std::uint8_t actual_palette = 0;
  bool expected_h_flip = false;
  bool expected_v_flip = false;
  bool actual_h_flip = false;
  bool actual_v_flip = false;
  std::uint64_t occupied_by_id = 0;
  std::uint8_t occupied_by_rank = 0;
};

struct NearMatchV2 {
  std::uint64_t element_id = 0;
  std::string element_name;
  std::uint8_t rank = 2;
  std::uint8_t plane = 0;
  int screen_x = 0;
  int screen_y = 0;
  int plane_x = 0;
  int plane_y = 0;
  bool mirrored = false;
  std::size_t matched_count = 0;
  std::size_t visible_count = 0;
  std::vector<MemberDiagV2> members;
};

struct OccupiedOwner {
  std::uint64_t element_id = 0;
  std::uint8_t rank = 0;
};

struct NearMatchListV2 {
  static constexpr std::size_t kMaxNearMatches = 50;
  std::size_t total_candidates = 0;
  std::vector<NearMatchV2> items;
};

/// Diagnostic evaluation of one candidate placement without early exit
/// (IR-3.17). Populates all member states defined in RF-1.2.
[[nodiscard]] NearMatchV2 diagnose_drawing_placement_v2(
    const DrawingEntryV2 &entry, const FrameCellIndexV2 &index,
    std::uint8_t plane, int origin_px, int origin_py, int origin_screen_x,
    int origin_screen_y, bool mirrored,
    std::span<const std::uint8_t> consumed_cells,
    std::span<const OccupiedOwner> cell_owners = {});

/// Collect near-matches for a catalog against a frame observation (IR-3.18):
/// - anchored on non-transparent members
/// - deduplicated by (element_id, plane, origin_px, origin_py, mirrored)
/// - sorted by matched_count desc, then element_id asc
/// - capped at 50 items while reporting total_candidates
[[nodiscard]] NearMatchListV2 collect_near_matches_v2(
    const DrawingCatalogV2 &catalog, const FrameCellIndexV2 &index,
    std::span<const std::uint8_t> consumed_cells,
    std::span<const OccupiedOwner> cell_owners = {});

/// Convert v1 or v2 diagnostic results into the public API format,
/// enforcing identity-contract state rules (RF-1.2, RF-1.3).
[[nodiscard]] ayther::engine::RecognitionNearMatchList
to_public_near_match_list_v1(std::span<const PlaneSetMatchDiag> v1_diags,
                             std::uint64_t element_id,
                             const std::string &element_name);

[[nodiscard]] ayther::engine::RecognitionNearMatchList
to_public_near_match_list_v2(const NearMatchListV2 &v2_list);

} // namespace ayther::session
