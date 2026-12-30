#include "audio_recognition/trace.hpp"

namespace ayther::audio_recognition {

namespace {

struct DecisionTrace {
  AudioTraceStage stage;
  AudioTraceVerdict verdict;
  std::string_view code;
};

DecisionTrace describe(const DecisionKind kind) noexcept {
  using S = AudioTraceStage;
  using V = AudioTraceVerdict;
  switch (kind) {
  case DecisionKind::open_piece:
    return {S::lane, V::selected, "TRACE_PIECE_OPENED"};
  case DecisionKind::restart_piece:
    return {S::lane, V::selected, "TRACE_PIECE_RESTARTED"};
  case DecisionKind::replace_piece:
    return {S::lane, V::selected, "TRACE_PIECE_REPLACED"};
  case DecisionKind::open_independent:
    return {S::lane, V::selected, "TRACE_INDEPENDENT_OPENED"};
  case DecisionKind::open_effect:
    return {S::lane, V::selected, "TRACE_EFFECT_OPENED"};
  case DecisionKind::drop_effect:
    return {S::lane, V::rejected, "TRACE_EFFECT_REJECTED_PRIORITY"};
  case DecisionKind::cut_effect_copy:
    return {S::lane, V::info, "TRACE_EFFECT_CUT_LIMIT"};
  case DecisionKind::open_voice:
    return {S::lane, V::selected, "TRACE_VOICE_OPENED"};
  case DecisionKind::replace_voice:
    return {S::lane, V::selected, "TRACE_VOICE_REPLACED"};
  case DecisionKind::reject_voice_lower_priority:
    return {S::lane, V::rejected, "TRACE_VOICE_REJECTED_PRIORITY"};
  case DecisionKind::start_crossfade:
    return {S::lane, V::info, "TRACE_CROSSFADE_STARTED"};
  case DecisionKind::candidate_excess:
    return {S::opening, V::rejected, "TRACE_CANDIDATE_LIMIT"};
  case DecisionKind::mute_note:
  case DecisionKind::attribute_note:
    return {S::note, V::info, "TRACE_NOTE"};
  case DecisionKind::restore_state:
    return {S::model, V::info, "TRACE_STATE_RESTORED"};
  case DecisionKind::close_piece:
    return {S::tracking, V::info, "TRACE_PIECE_CLOSED"};
  case DecisionKind::close_part:
    return {S::tracking, V::info, "TRACE_PART_CLOSED"};
  case DecisionKind::close_interruption:
    return {S::lane, V::info, "TRACE_INTERRUPTION_CLOSED"};
  case DecisionKind::close_independent:
    return {S::lane, V::rejected, "TRACE_INDEPENDENT_COVERED"};
  case DecisionKind::segment_transition:
    return {S::tracking, V::info, "TRACE_SEGMENT"};
  case DecisionKind::loop_wrap:
    return {S::tracking, V::info, "TRACE_LOOP"};
  case DecisionKind::relocate:
    return {S::tracking, V::info, "TRACE_RELOCATED"};
  case DecisionKind::tempo_variant_change:
    return {S::tracking, V::info, "TRACE_TEMPO_CHANGED"};
  case DecisionKind::condition_change:
    return {S::tracking, V::info, "TRACE_CONDITION_CHANGED"};
  case DecisionKind::late_entry:
    return {S::late_entry, V::selected, "TRACE_LATE_ENTRY"};
  case DecisionKind::part_entry:
    return {S::tracking, V::info, "TRACE_PART_ENTERED"};
  case DecisionKind::resumption:
    return {S::resumption, V::selected, "TRACE_RESUMED"};
  }
  return {S::model, V::info, "TRACE_UNKNOWN"};
}

} // namespace

AudioTraceNote trace_note(const NoteEvent &ev) noexcept {
  return {ev.signature, ev.instrument, ev.chip, ev.channel, ev.initial_pitch};
}

AudioTraceNote trace_note(const ScoreNote &sn) noexcept {
  return {sn.signature, sn.instrument, sn.chip, sn.channel, sn.pitch};
}

AudioTraceRecord trace_decision(const Decision &d) {
  const DecisionTrace t = describe(d.kind);
  AudioTraceRecord r;
  r.frame = d.frame;
  r.stage = t.stage;
  r.verdict = t.verdict;
  r.code = t.code;
  r.lane = static_cast<uint8_t>(d.lane);
  r.piece_id = d.piece_id;
  r.sequence_id = d.sequence_id;
  r.part_id = d.part_id;
  r.score_tick = d.score_tick;
  r.hd_sample_pos = d.hd_sample_pos;
  r.candidate_count = d.candidate_count;
  if (d.kind == DecisionKind::tempo_variant_change &&
      d.tempo_mode == TempoMode::original_fallback) {
    r.verdict = AudioTraceVerdict::rejected;
    r.code = "TRACE_TEMPO_ORIGINAL";
  }
  return r;
}

} // namespace ayther::audio_recognition
