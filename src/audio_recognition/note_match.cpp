#include "audio_recognition/note_match.hpp"

namespace ayther::audio_recognition {

namespace {

bool matches_rule(const uint64_t exp_sig, const uint64_t exp_inst,
                  const uint8_t exp_pitch, const MatchRule rule,
                  const NoteEvent &obs) noexcept {
  switch (rule) {
  case MatchRule::exact:
    return obs.signature == exp_sig && obs.initial_pitch == exp_pitch;
  case MatchRule::instrument_and_pitch:
    return obs.instrument == exp_inst && obs.initial_pitch == exp_pitch;
  case MatchRule::instrument_only:
    return obs.instrument == exp_inst;
  }
  return false;
}

} // namespace

NoteMatchResult match_note(const ScoreNote &expected,
                           const NoteEvent &observed) noexcept {
  if (!observed.trusted) {
    return {};
  }

  NoteMatchResult best;
  if (matches_rule(expected.signature, expected.instrument, expected.pitch,
                   expected.match_rule, observed)) {
    best.matched = true;
    best.via_variant = false;
    best.rule = expected.match_rule;
    best.weight = specificity_weight(expected.match_rule);
  }

  for (const auto &var : expected.variants) {
    if (matches_rule(var.signature, var.instrument, var.pitch, var.match_rule,
                     observed)) {
      const uint8_t w = specificity_weight(var.match_rule);
      if (!best.matched || w > best.weight) {
        best.matched = true;
        best.via_variant = true;
        best.rule = var.match_rule;
        best.weight = w;
      }
    }
  }

  return best;
}

} // namespace ayther::audio_recognition
