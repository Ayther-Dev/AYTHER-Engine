#pragma once

#include "session/frame_observation.h"
#include "session/plane_set_match_v2.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ayther {
struct PackPlaneSet;
}

namespace ayther::session {

// --- Pipeline selection (IR-5.05) -----------------------------------------

enum class RecognitionPipeline : std::uint8_t {
  LegacyV1 = 1,
  V2 = 2,
};

/// Select the recognition pipeline from the pack identity contract version
/// (RF-16.4, RF-16.5, DT-9). Packs without the key, or with contract 1, keep
/// the untouched v1 pipeline.
[[nodiscard]] constexpr RecognitionPipeline
select_recognition_pipeline(std::uint32_t identity_contract_version) noexcept {
  return identity_contract_version >= 2 ? RecognitionPipeline::V2
                                        : RecognitionPipeline::LegacyV1;
}

/// The `[identity] contract` of a pack manifest (IR-5.05a). A manifest
/// without the key, with a value below 1 or that does not parse is a v1 pack:
/// contract 1. Too-new contracts are rejected earlier by the validator
/// (`pack.identity_contract_too_new`), not here.
[[nodiscard]] std::uint32_t
read_identity_contract(std::string_view manifest_toml) noexcept;

/// Content hash of the all-zero pattern (R-3): the members with this content
/// are transparent and the matcher excuses them.
[[nodiscard]] std::uint64_t transparent_content_hash_v2() noexcept;

/// The v2 Drawing catalog of a pack (IR-5.05b): one entry per `[[set]]` with
/// v2 `tiles` members, in pack order, with the set's v2 options (IR-6.01).
[[nodiscard]] DrawingCatalogV2
build_drawing_catalog_v2(std::span<const PackPlaneSet> sets);

/// A v2 Pose of the pack (IR-5.05d): a `[[pose]]` of pose_substitutions.toml
/// of a contract 2 pack, with `members = "0xhash:w,h:dx,dy:flags|…"`: the v2
/// sprite hash, the size in tiles, the offset in pixels and the flags (bit 0
/// = H flip, bit 1 = V flip, bit 2 = transparent). Its box is the members'
/// union.
struct PackPoseV2 {
  std::uint64_t id = 0;
  /// The identity the v1 channel gives this `[[pose]]` (its `hashes` and
  /// `flips`), 0 without `hashes`. Equal to `id` unless the entry has an `id`
  /// or repeats another entry's v1 identity (IR-11.11).
  std::uint64_t v1_key = 0;
  /// 1-based position of the `[[pose]]` in the file: what
  /// ayther_pose_sub_pack_look asks by.
  std::uint32_t position = 0;
  std::string asset;
  std::uint8_t rank = kRankPoseDefault;
  bool quorum = false;          ///< `quorum` (RF-4.4, IR-6.01)
  std::uint8_t quorum_pct = 90; ///< `quorum_pct`, 50..100 (RF-4.5)
  int width_px = 0;
  int height_px = 0;
  std::vector<AytherPoseMemberV2> members;
  static constexpr std::uint8_t kRankPoseDefault = 3;
};

/// A Pose with these members and their box, without identity or asset.
[[nodiscard]] PackPoseV2
pose_with_members_v2(std::vector<AytherPoseMemberV2> members);

/// The `[[pose]]` entries with `members` (others are v1 only). An entry
/// without `id` takes its v1 identity (`v1_key`), or its 1-based position in
/// the file when it has no `hashes` or an earlier entry has that identity.
[[nodiscard]] std::vector<PackPoseV2>
parse_poses_v2_toml(std::string_view pose_substitutions_toml);

// --- Common candidate (IR-5.01) -------------------------------------------

enum class ElementKindV2 : std::uint8_t {
  Drawing = 0, ///< claims plane cells
  Pose = 1,    ///< claims sprites (Pose rank 3, Keyframe rank 4)
};

/// Ranks of R-6.
inline constexpr std::uint8_t kRankTile = 1;
inline constexpr std::uint8_t kRankDrawing = 2;
inline constexpr std::uint8_t kRankPose = 3;
inline constexpr std::uint8_t kRankKeyframe = 4;

struct ScreenRectV2 {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  [[nodiscard]] constexpr bool empty() const noexcept {
    return width <= 0 || height <= 0;
  }
  [[nodiscard]] constexpr bool
  intersects(const ScreenRectV2 &o) const noexcept {
    return !empty() && !o.empty() && x < o.x + o.width && o.x < x + width &&
           y < o.y + o.height && o.y < y + height;
  }
};

/// One recognized Pose member: its screen rectangle and the hull of lines the
/// VDP draws, [drawn_y0, drawn_y1) in screen px (DT-2).
struct PoseMemberClipV2 {
  ScreenRectV2 rect{};
  int drawn_y0 = 0;
  int drawn_y1 = 0;
};

struct RecognitionCandidateV2 {
  ElementKindV2 kind_type = ElementKindV2::Drawing;
  std::uint8_t rank = kRankDrawing;
  bool complete = false;
  std::size_t matched_count = 0;
  std::size_t visible_count = 0;
  std::uint32_t area = 0; ///< element area in px
  std::uint64_t element_id = 0;
  bool quorum_enabled = false;
  std::uint8_t quorum_percent = 100;
  // Placement
  std::uint8_t plane = 0;
  int origin_x = 0; ///< screen px
  int origin_y = 0;
  int width_px = 0;
  int height_px = 0;
  int origin_px = 0; ///< plane cells (Drawing)
  int origin_py = 0;
  bool mirrored = false;
  std::uint8_t pose_orientation = 0;
  /// Claimed members: cell indices (Drawing) or sprite indices (Pose).
  std::vector<std::uint32_t> claimed_indices;
  std::vector<PoseMemberClipV2> pose_clips;
};

/// Convert a Drawing match into a common candidate.
[[nodiscard]] RecognitionCandidateV2
make_drawing_candidate_v2(const DrawingEntryV2 &entry,
                          const DrawingMatchResultV2 &match);

/// The criterion of RF-5.1 that separates two candidates.
enum class TieCriterionV2 : std::uint8_t {
  Rank = 0,
  CompleteBeforePartial = 1,
  MoreMatched = 2,
  LargerArea = 3,
  LowerId = 4,
  Placement = 5, ///< same element at two places: deterministic geometry
};

[[nodiscard]] const char *tie_criterion_label(TieCriterionV2 c) noexcept;

/// The first criterion where `a` and `b` differ, in R-6 + RF-5.1 order.
[[nodiscard]] TieCriterionV2
deciding_criterion_v2(const RecognitionCandidateV2 &a,
                      const RecognitionCandidateV2 &b) noexcept;

/// RF-5.1 inside one rank: complete before partial, more matched, larger
/// area, smaller identifier; then a deterministic placement order.
[[nodiscard]] bool
is_candidate_better_v2(const RecognitionCandidateV2 &a,
                       const RecognitionCandidateV2 &b) noexcept;

// --- Resolution (IR-5.02..IR-5.04) ----------------------------------------

struct ResolutionStatsV2 {
  std::size_t evaluations = 0;          ///< candidates popped from the queues
  std::size_t reevaluations = 0;        ///< re-evaluations against free members
  std::size_t repeated_evaluations = 0; ///< same placement, same free set
};

/// RF-1.4: why a candidate lost.
struct ResolutionLossDiagV2 {
  std::uint64_t loser_id = 0;
  std::uint8_t loser_rank = 0;
  std::uint64_t winner_id = 0;
  std::uint8_t winner_rank = 0;
  TieCriterionV2 criterion = TieCriterionV2::Rank;
};

struct ResolutionResultV2 {
  std::vector<RecognitionCandidateV2> accepted;
  std::vector<std::uint8_t> consumed_cells;
  std::vector<std::uint8_t> consumed_sprites;
  std::vector<OccupiedOwner> cell_owners;
  std::vector<OccupiedOwner> sprite_owners;
  std::vector<ResolutionLossDiagV2> losses;
  ResolutionStatsV2 stats{};
};

/// Resolve Drawing and Pose candidates by rank, highest first (R-6). Inside a
/// rank the best candidate claims its members; losers that shared members are
/// re-evaluated with the free members, the claimed ones counting as not
/// matched (RF-4.8), and re-inserted in order (RF-5.2). Every acceptance
/// shrinks the free set, so the process terminates; a placement is never
/// evaluated twice against the same free set (CL-19).
///
/// Drawings are re-evaluated with `drawing_catalog` over `cell_index`. Poses
/// keep their matched sprites that are still free over the same denominator.
[[nodiscard]] ResolutionResultV2
resolve_candidates_v2(std::vector<RecognitionCandidateV2> candidates,
                      const DrawingCatalogV2 &drawing_catalog,
                      const FrameCellIndexV2 &cell_index,
                      std::size_t total_cells, std::size_t total_sprites);

// --- Composition (IR-5.06..IR-5.09) ---------------------------------------

struct HdDrawCmdV2 {
  std::uint64_t element_id = 0;
  ElementKindV2 kind_type = ElementKindV2::Drawing;
  std::uint8_t rank = kRankDrawing;
  std::uint8_t plane = 0;
  /// The complete element area, also on a partial match (RF-3.4, RF-4.9).
  ScreenRectV2 full_rect{};
  /// `full_rect` minus the Window (Plane A Drawings) or minus the lines the
  /// VDP does not draw (Poses). The HD is drawn only inside these.
  std::vector<ScreenRectV2> visible_rects;
};

struct CompositionPlanV2 {
  /// 1 = the original of this cell is suppressed (claimed member only).
  std::vector<std::uint8_t> suppressed_cells;
  /// 1 = the original of this sprite is suppressed (claimed member only).
  std::vector<std::uint8_t> suppressed_sprites;
  std::vector<HdDrawCmdV2> hd_draws;
};

/// `rect` minus `cut`: up to 4 disjoint strips covering exactly the rest.
[[nodiscard]] std::vector<ScreenRectV2> subtract_rect(ScreenRectV2 rect,
                                                      ScreenRectV2 cut);

/// `rects` minus `cut`, applied to each rectangle.
[[nodiscard]] std::vector<ScreenRectV2>
subtract_rect(std::span<const ScreenRectV2> rects, ScreenRectV2 cut);

/// Build the v2 composition plan for the accepted elements.
[[nodiscard]] CompositionPlanV2
build_composition_plan_v2(const FrameObservation &obs,
                          const ResolutionResultV2 &resolved);

// --- One frame (IR-5.05c) -------------------------------------------------

/// Plane size in cells from VDP register 0x10 (32, 64 or 128; DT-5).
struct PlaneDimsV2 {
  int width = 64;
  int height = 32;
};
[[nodiscard]] PlaneDimsV2
plane_dims_from_regs(std::span<const std::uint8_t> regs) noexcept;

/// The Pose candidates of one frame: the observed sprites resolved against
/// the v2 Pose catalog (RF-6, R-12), with their claimed sprites and clips.
/// Empty without a catalog or sprites.
[[nodiscard]] std::vector<RecognitionCandidateV2>
pose_candidates_v2(const AytherPoseCatalogV2 *catalog,
                   const FrameObservation &obs);

/// The v2 recognition of one frame. `obs` is owned here because the
/// resolution and the plan index into its cells and sprites.
struct FrameRecognitionV2 {
  FrameObservation obs;
  ResolutionResultV2 resolved;
  CompositionPlanV2 plan;
};

/// Observation → Drawing candidates (+ `extra`, e.g. the Pose candidates) →
/// resolution by ranks (R-6, RF-5) → composition plan (M-8). Depends only on
/// the observation and the catalog (RF-18). `pairs` is the catalog's pair
/// index (DT-13, IR-8.16): the Drawing candidates come from
/// match_catalog_v2, equal to trying every Drawing (R-18).
/// `state` (DT-14, IR-8.19): kept by the caller from frame to frame, it
/// lets the matcher re-evaluate only what changed; the result is the same.
[[nodiscard]] FrameRecognitionV2
recognize_frame_v2(FrameObservation obs, const DrawingCatalogV2 &drawings,
                   const DrawingPairIndexV2 &pairs, PlaneDimsV2 dims,
                   std::vector<RecognitionCandidateV2> extra = {},
                   DrawingMatchStateV2 *state = nullptr);

// --- Determinism digest (IR-5.10, IR-5.11) --------------------------------

/// FNV-1a-64 over the resolution and composition outputs, in a fixed field
/// order with explicit little-endian widths: identical on every platform.
[[nodiscard]] std::uint64_t
digest_recognition_and_composition_v2(const ResolutionResultV2 &resolved,
                                      const CompositionPlanV2 &plan) noexcept;

} // namespace ayther::session
