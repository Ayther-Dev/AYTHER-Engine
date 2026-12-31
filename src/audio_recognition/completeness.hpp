#pragma once

#include "audio_recognition/types.hpp"

#include <cstdint>
#include <string>

namespace ayther::audio_recognition {

struct CandidateScore {
  std::string piece_id;
  LaneKind lane = LaneKind::main_music;
  uint64_t fulfilled_weight = 0;
  uint64_t total_weight = 0;
  uint32_t fulfilled_notes = 0;
  uint32_t distinct_instants = 0;
  uint32_t lead_instants = 0;
  bool in_resume_window = false;
  uint8_t priority = 0;
  /// The author's order says that it comes now (D-33). Then it counts with the
  /// highest priority of the sections it takes turns with.
  bool expected_next = false;
  uint8_t turns_priority = 0;
};

/// The criterion that separated two candidates.
enum class RankCriterion : uint8_t {
  none = 0, ///< tied
  completeness,
  fulfilled_weight,
  resume_window,
  order,
  priority,
  piece_id,
};

struct RankResult {
  int order = 0; ///< as compare_completeness
  RankCriterion criterion = RankCriterion::none;
};

/// The comparison of `compare_completeness`, with the criterion that decided
/// it: what explains a decision and what takes it are one function.
[[nodiscard]] RankResult rank_candidates(const CandidateScore &a,
                                         const CandidateScore &b) noexcept;

/// Compares two candidates using exact 64x64->128-bit cross-multiplication
/// (DT-4, A-3):
/// 1. completeness (`fulfilled_weight / total_weight`)
/// 2. `fulfilled_weight`
/// 3. `in_resume_window`
/// 4. `priority`, with `expected_next` ahead of the ones it takes turns with
/// 5. `piece_id` (deterministic tie-break)
/// Returns > 0 if `a` ranks strictly higher than `b`, < 0 if lower, 0 if
/// identical.
[[nodiscard]] int compare_completeness(const CandidateScore &a,
                                       const CandidateScore &b) noexcept;

/// Minimum evidence from RF-18.10: >= 4 notes across >= 2 instants
/// (or full opening when the opening itself has < 4 notes).
[[nodiscard]] bool has_minimum_evidence(const CandidateScore &c,
                                        uint32_t opening_note_count) noexcept;

/// Margin A-4 (DT-5, rule 11): leader has >= 2 consecutive instants of lead
/// and meets minimum evidence.
[[nodiscard]] bool has_required_margin(const CandidateScore &leader,
                                       uint32_t opening_note_count) noexcept;

} // namespace ayther::audio_recognition
