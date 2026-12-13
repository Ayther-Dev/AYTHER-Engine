#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ayther::engine {

/// Member diagnostic status across identity contract v1 and v2 (RF-1.2, RF-1.3).
enum class RecognitionMemberStatus : std::uint8_t {
  // Common to v1 and v2:
  Matched = 0,
  DifferentContent = 1,
  Occupied = 2,
  NotVisible = 3,
  // v2-only states:
  DifferentPalette = 4,
  DifferentFlip = 5,
  ExcusedTransparent = 6,
  TransparentWithScreenContent = 7,
};

struct RecognitionMemberDiag {
  std::size_t member_index = 0;
  int cx = 0;
  int cy = 0;
  int screen_x = 0;
  int screen_y = 0;
  RecognitionMemberStatus status = RecognitionMemberStatus::NotVisible;
  std::uint8_t not_visible_reason = 0;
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

struct RecognitionNearMatch {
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
  std::vector<RecognitionMemberDiag> members;
};

struct RecognitionNearMatchList {
  static constexpr std::size_t kMaxNearMatches = 50;
  std::uint32_t identity_contract_version = 1;
  std::size_t total_candidates = 0;
  std::vector<RecognitionNearMatch> items;
};

/// The criterion that decided between two candidates (RF-1.4): the rank
/// order (R-6), then RF-5.1 inside one rank.
enum class RecognitionTieCriterion : std::uint8_t {
  Rank = 0,
  CompleteBeforePartial = 1,
  MoreMatched = 2,
  LargerArea = 3,
  LowerId = 4,
  Placement = 5, ///< the same element at two places
};

/// A candidate that lost members to another element, and why (RF-1.4).
struct RecognitionLossDiag {
  std::uint64_t loser_id = 0;
  std::uint8_t loser_rank = 0;
  std::uint64_t winner_id = 0;
  std::uint8_t winner_rank = 0;
  RecognitionTieCriterion criterion = RecognitionTieCriterion::Rank;
};

/// The diagnosis of one frame (RF-1): its near-matches and the candidates
/// that lost by tie-break or rank, in resolution order.
struct RecognitionFrameDiag {
  RecognitionNearMatchList near_matches;
  std::vector<RecognitionLossDiag> losses;
};

/// Returns true if `status` is valid under the given pack identity contract
/// version (v1 only permits Matched, DifferentContent, Occupied, NotVisible;
/// v2+ permits all 8 states per RF-1.2 and RF-1.3).
[[nodiscard]] constexpr bool
is_diag_status_valid_for_contract(RecognitionMemberStatus status,
                                  std::uint32_t identity_contract_version) noexcept {
  if (identity_contract_version <= 1) {
    return static_cast<std::uint8_t>(status) <=
           static_cast<std::uint8_t>(RecognitionMemberStatus::NotVisible);
  }
  return static_cast<std::uint8_t>(status) <=
         static_cast<std::uint8_t>(
             RecognitionMemberStatus::TransparentWithScreenContent);
}

/// On-demand diagnostic gate (RF-1.6, RNF-1): when disabled, no evaluation is
/// run and no memory is allocated.
class RecognitionDiagGate {
public:
  void set_enabled(bool enabled) noexcept { enabled_ = enabled; }
  [[nodiscard]] bool enabled() const noexcept { return enabled_; }

  template <typename Fn> void run_if_enabled(Fn &&fn) const {
    if (!enabled_) {
      return;
    }
    fn();
  }

private:
  bool enabled_ = false;
};

} // namespace ayther::engine
