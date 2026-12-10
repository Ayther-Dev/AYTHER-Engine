#pragma once

#include "audio_recognition/types.hpp"

#include <cstdint>

namespace ayther::audio_recognition {

struct NoteMatchResult {
  bool matched = false;
  bool via_variant = false;
  MatchRule rule = MatchRule::exact;
  uint8_t weight = 0;
};

/// Returns the specificity weight for `rule` (DT-6: exact=3, instr+pitch=2,
/// instr=1).
[[nodiscard]] constexpr uint8_t
specificity_weight(const MatchRule rule) noexcept {
  switch (rule) {
  case MatchRule::exact:
    return 3;
  case MatchRule::instrument_and_pitch:
    return 2;
  case MatchRule::instrument_only:
    return 1;
  }
  return 0;
}

/// Evaluates whether `observed` matches `expected` or any of its declared
/// variants (A-1, RF-2.2). Uses `observed.initial_pitch` as the reference pitch
/// so vibrato/portamento do not break matches.
[[nodiscard]] NoteMatchResult match_note(const ScoreNote &expected,
                                         const NoteEvent &observed) noexcept;

} // namespace ayther::audio_recognition
