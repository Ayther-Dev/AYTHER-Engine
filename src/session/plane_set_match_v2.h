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
  /// The significant members by corner layer, and that layer (IR-8.09). The
  /// layer of a member towards a corner is the longest chain of significant
  /// members that dominate it towards that corner, itself included; its
  /// corner layer is the least over the four corners. When the screen clips
  /// the Drawing, the visible part is a rectangle at one corner: if it holds
  /// n significant members, it holds min(n, t) of the layers 1..t.
  std::vector<std::size_t> corner_layer_order;
  std::vector<std::uint32_t> corner_layer_of_order;
  std::size_t significant_count = 0;
  /// The significant members adjacent to each member, left/right/up/down
  /// (DT-13): those of member i are neighbors[neighbor_first[i] ..
  /// neighbor_first[i + 1]). Adjacency does not change with the mirror.
  std::vector<std::uint32_t> neighbor_first;
  std::vector<std::uint32_t> neighbors;
  /// Pairs of adjacent significant members that share no member, by a greedy
  /// matching (a lower bound of the maximum, DT-13). With more of them than
  /// the failures allowed, a fully visible placement that is recognized has a
  /// matching pair.
  std::size_t disjoint_pairs = 0;
  /// Per corner rectangle (DT-13, IR-8.15): the significant members and the
  /// greedy disjoint adjacent pairs of the rectangle of `ex` x `ey` cells at
  /// corner `c` (bit 0: right, bit 1: bottom), at
  /// ((c * height_cells + ey - 1) * width_cells + ex - 1). When the screen
  /// clips a Drawing that fits it, the visible part is such a rectangle.
  std::vector<std::uint16_t> corner_significant;
  std::vector<std::uint16_t> corner_disjoint_pairs;
  /// How close to the screen edges an anchor must be to need the fallback
  /// (DT-13, IR-8.16): one entry per uncovered visible part, kept only when
  /// no other one reaches farther on both axes. An anchor needs the fallback
  /// only if, for some entry, it lies within `x` columns of a left or right
  /// edge and within `y` rows of a top or bottom edge (kNoBand: anywhere on
  /// that axis). `fallback_everywhere`: a fully visible placement is
  /// uncovered. `split_*`: the parts of a placement the plane's wrap splits
  /// into its first and last rows (columns), used only when the plane can.
  struct FallbackBandV2 {
    std::uint16_t x = 0;
    std::uint16_t y = 0;
  };
  static constexpr std::uint16_t kNoBand = 0xFFFFU;
  bool fallback_everywhere = false;
  std::vector<FallbackBandV2> fallback_bands;
  std::vector<FallbackBandV2> split_bands_rows;
  std::vector<FallbackBandV2> split_bands_columns;

  /// The member at each cell of the Drawing, at (cy * width_cells + cx)
  /// (DT-14, IR-8.17): its index, kNoMemberAt for none, kManyMembersAt when
  /// several share the cell. Empty if the entry was not built by
  /// make_drawing_entry_v2.
  static constexpr std::int32_t kNoMemberAt = -1;
  static constexpr std::int32_t kManyMembersAt = -2;
  std::vector<std::int32_t> member_at;

  [[nodiscard]] constexpr int area_cells() const noexcept {
    return width_cells * height_cells;
  }
};

/// Build a DrawingEntryV2 with precomputed significant_indices and
/// significant_count (IR-3.01).
[[nodiscard]] DrawingEntryV2
make_drawing_entry_v2(std::uint64_t id, std::string name, int width_cells,
                      int height_cells, DrawingOptionsV2 options,
                      std::vector<DrawingMemberV2> members);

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
  /// The indexed observation (its video mode and Window), or nullptr.
  [[nodiscard]] const FrameObservation *observation() const noexcept {
    return obs_;
  }
  /// True when every cell of the plane sits at its plane position minus one
  /// scroll, modulo the plane, mapped to [-8, plane - 8) (DT-13): then the
  /// screen position of any plane cell follows from `scroll_x`/`scroll_y`.
  /// Cells between `cell_at(idx)` and the nearest screen edge, the smaller
  /// of both axes (DT-14, IR-8.18): the least `n` for which the cell lies
  /// within `n` cells of a left or right edge, or of a top or bottom edge.
  /// 0 on a plane where the fallback band does not apply (no uniform
  /// scroll, or the Window on plane A). `cells_with_hash` lists the cells
  /// of each hash in increasing edge rank.
  [[nodiscard]] std::uint16_t edge_rank(std::size_t idx) const noexcept {
    return idx < edge_rank_.size() ? edge_rank_[idx] : 0;
  }
  [[nodiscard]] bool uniform_scroll(std::uint8_t plane) const noexcept {
    return plane <= 1 && uniform_[plane];
  }
  [[nodiscard]] int scroll_x(std::uint8_t plane) const noexcept {
    return plane == 1 ? scroll_x_[1] : scroll_x_[0];
  }
  [[nodiscard]] int scroll_y(std::uint8_t plane) const noexcept {
    return plane == 1 ? scroll_y_[1] : scroll_y_[0];
  }

private:
  const FrameObservation *obs_ = nullptr;
  int plane_w_[2] = {64, 64};
  int plane_h_[2] = {32, 32};
  std::unordered_map<std::uint64_t, std::vector<std::size_t>> by_hash_;
  /// Cell index by wrapped plane coordinates, one flat array per plane
  /// (IR-8.11); kNoCell where the frame observed no cell.
  static constexpr std::uint32_t kNoCell = 0xFFFFFFFFU;
  std::vector<std::uint32_t> grid_[2];
  bool uniform_[2] = {false, false};
  std::vector<std::uint16_t> edge_rank_;
  int scroll_x_[2] = {0, 0};
  int scroll_y_[2] = {0, 0};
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

/// Switches to measure the matcher's optimizations against their absence
/// (spec 014, PT-8, RF-17.4, RF-17.5). The defaults are the adopted
/// behaviour; the synthetic bench (tests/perf) turns them off one at a time.
struct MatchTuningV2 {
  /// Anchor on the least frequent member of the frame (IR-8.03). Off: the
  /// first members present, in member order.
  bool least_frequent_anchor = true;
  /// Discard a placement at its first failing member (IR-8.03). Off: every
  /// member is evaluated and the same decision is taken at the end.
  bool early_exit = true;
  /// Never anchor on transparent members (IR-8.04). Off: they can anchor.
  bool skip_transparent_anchors = true;
  /// Also try, from every other significant member present, the placements
  /// where a selected anchor is not visible (IR-8.09): a Drawing clipped by
  /// the screen or the Window whose anchor cell lies outside, with other
  /// content, is still found. Off: only the selected anchors (before PT-8).
  bool cover_clipped = true;
  /// Propose the placements of a catalog from pairs of adjacent members found
  /// in the frame (DT-13, IR-8.16), in match_catalog_v2. Off: every Drawing
  /// runs match_drawing_v2 (the reference).
  bool pair_candidates = true;
  /// With pair_candidates, also try from the anchors the placements no pair
  /// can find (DT-13). Off only to show that the fallback is needed.
  bool pair_fallback = true;
};

struct DrawingEvalStatsV2 {
  std::size_t members_evaluated = 0;
  std::size_t early_exits = 0;
  std::size_t placements = 0;
  /// DT-13 (IR-8.15): placements proposed by pairs, anchor occurrences in
  /// the fallback's screen-edge band, and placements the fallback evaluated.
  std::size_t pair_seeds = 0;
  std::size_t fallback_occurrences = 0;
  std::size_t fallback_placements = 0;
};

/// Select anchor member indices for evaluation (IR-3.03, IR-3.12):
/// - Exact rule: 1 least-frequent significant member.
/// - Quorum rule: K = visibles_est - required + 1 least-frequent significant
///   members (or all significant members when K >= significant_count).
[[nodiscard]] std::vector<std::size_t>
select_anchor_members_v2(const DrawingEntryV2 &entry,
                         const FrameCellIndexV2 &index,
                         const MatchTuningV2 &tuning = {});

/// Evaluate a single DrawingEntryV2 at all candidate anchor placements
/// (IR-3.04..IR-3.16). Returns the best match (Complete before Partial, more
/// matched, smaller origin) if any passes exact or quorum rules.
[[nodiscard]] std::optional<DrawingMatchResultV2>
match_drawing_v2(const DrawingEntryV2 &entry, const FrameCellIndexV2 &index,
                 std::span<const std::uint8_t> consumed_cells,
                 DrawingEvalStatsV2 *stats = nullptr,
                 const MatchTuningV2 &tuning = {});

/// One Drawing placement a pair of adjacent members proposes (DT-13).
struct DrawingPairRefV2 {
  std::uint32_t entry = 0;
  /// Position of the pair's left (or upper) member in the oriented Drawing.
  std::int16_t cx = 0;
  std::int16_t cy = 0;
  bool mirrored = false;
};

/// Index of every pair of adjacent significant members of a catalog, by the
/// content of both members and their direction (DT-13, plan 3.3.1). Built
/// once per catalog; the catalog must outlive no change after it.
class DrawingPairIndexV2 {
public:
  DrawingPairIndexV2() = default;
  explicit DrawingPairIndexV2(const DrawingCatalogV2 &catalog);

  /// The pairs whose left (right == true) or upper member has content
  /// `first` and whose neighbour has content `second`.
  [[nodiscard]] std::span<const DrawingPairRefV2>
  find(std::uint64_t first, std::uint64_t second, bool right) const noexcept;
  [[nodiscard]] std::size_t key_count() const noexcept {
    return by_key_.size();
  }
  /// DT-14 (IR-8.18): the catalog's distinct member contents, and the dense
  /// id of member `m` of entry `e` at `member_ids()[member_first()[e] + m]`,
  /// so a frame resolves each content once instead of once per member.
  [[nodiscard]] std::span<const std::uint64_t> member_hashes() const noexcept {
    return member_hashes_;
  }
  [[nodiscard]] std::span<const std::uint32_t> member_first() const noexcept {
    return member_first_;
  }
  [[nodiscard]] std::span<const std::uint32_t> member_ids() const noexcept {
    return member_ids_;
  }

private:
  std::unordered_map<std::uint64_t, std::vector<DrawingPairRefV2>> by_key_;
  std::vector<std::uint64_t> member_hashes_;
  std::vector<std::uint32_t> member_first_;
  std::vector<std::uint32_t> member_ids_;
};

struct CatalogMatchV2 {
  std::size_t entry_index = 0;
  DrawingMatchResultV2 match;
};

/// What match_catalog_v2 keeps from one frame to the next to recognize
/// incrementally (DT-14, IR-8.19, plan 3.3.2). The result is the same as
/// without it (R-18): a placement whose cells did not change evaluates as
/// before, so each Drawing keeps every placement that passed, re-evaluates
/// only those touching a changed plane position, and picks the best again.
/// The caller invalidates it when the frames stop being consecutive (pack
/// change, state restore, rewind). Fields are the matcher's.
struct DrawingMatchStateV2 {
  /// The comparable state of a plane position: what the evaluation of a
  /// placement reads from the cell there (find_at).
  struct CellState {
    std::uint64_t content_hash = 0;
    std::int16_t screen_x = 0; // only for deformed cells
    std::int16_t screen_y = 0;
    std::uint8_t flags = 0; // present, visible, transparent, flips, deformed
    std::uint8_t palette = 0;
    std::uint8_t reason = 0;
    bool operator==(const CellState &) const noexcept = default;
  };
  /// A placement that passed, with what its evaluation gave.
  struct Passing {
    std::uint8_t plane = 0;
    bool mirrored = false;
    MatchResultKind kind = MatchResultKind::None;
    int origin_px = 0;
    int origin_py = 0;
    std::uint32_t matched_count = 0;
    std::uint32_t visible_count = 0;
  };
  /// More passing placements than this and the Drawing is recomputed whole
  /// every frame, to bound the memory.
  static constexpr std::size_t kMaxPlacements = 64;
  struct PerDrawing {
    bool overflow = false;
    std::vector<Passing> placements;
  };

  bool valid = false;
  const DrawingCatalogV2 *catalog = nullptr;
  const DrawingPairIndexV2 *pairs = nullptr;
  std::size_t entry_count = 0;
  int plane_w[2] = {0, 0};
  int plane_h[2] = {0, 0};
  VideoMode mode{};
  WindowRect window{};
  /// Every plane with cells had one scroll (FrameCellIndexV2::uniform_scroll).
  bool uniform_scroll = false;
  std::vector<CellState> cells[2];
  std::vector<PerDrawing> drawings;

  /// Frames computed whole, frames computed incrementally, Drawings
  /// recomputed whole for overflow, and the changed positions of the last
  /// incremental frame.
  std::uint64_t cold_frames = 0;
  std::uint64_t warm_frames = 0;
  std::uint64_t overflow_recomputes = 0;
  std::size_t last_dirty = 0;

  void invalidate() noexcept { valid = false; }
};

/// Best match of every Drawing of `catalog` that matches the frame, in
/// catalog order. Equal to match_drawing_v2 over each entry (R-18); with
/// tuning.pair_candidates the placements come from `pairs` and, for those
/// no pair can find, from the anchors (DT-13).
/// With `state` (DT-14, IR-8.19) the frame reuses the previous one's work
/// when it can; the result does not change. Without free cells (some
/// consumed), without pair_candidates, or on a cold frame (plan 3.3.2), it
/// computes the whole frame and refreshes the state.
[[nodiscard]] std::vector<CatalogMatchV2> match_catalog_v2(
    const DrawingCatalogV2 &catalog, const DrawingPairIndexV2 &pairs,
    const FrameCellIndexV2 &index, std::span<const std::uint8_t> consumed_cells,
    DrawingEvalStatsV2 *stats = nullptr, const MatchTuningV2 &tuning = {},
    DrawingMatchStateV2 *state = nullptr);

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
[[nodiscard]] NearMatchV2
diagnose_drawing_placement_v2(const DrawingEntryV2 &entry,
                              const FrameCellIndexV2 &index, std::uint8_t plane,
                              int origin_px, int origin_py, int origin_screen_x,
                              int origin_screen_y, bool mirrored,
                              std::span<const std::uint8_t> consumed_cells,
                              std::span<const OccupiedOwner> cell_owners = {});

/// Collect near-matches for a catalog against a frame observation (IR-3.18):
/// - anchored on non-transparent members
/// - deduplicated by (element_id, plane, origin_px, origin_py, mirrored)
/// - sorted by matched_count desc, then element_id asc
/// - capped at 50 items while reporting total_candidates
[[nodiscard]] NearMatchListV2
collect_near_matches_v2(const DrawingCatalogV2 &catalog,
                        const FrameCellIndexV2 &index,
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
