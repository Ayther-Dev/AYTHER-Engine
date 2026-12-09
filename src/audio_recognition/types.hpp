#pragma once

#include "audio_recognition/catalog.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ayther::audio_recognition {

/// Game-time position in integer ticks (DT-4, no floating point).
using GameTick = uint64_t;

/// Domain note-stream event (equivalent to M-2 v2 stream, without I/O).
enum class NoteEventKind : uint8_t {
  note_on = 0,
  note_change = 1,
  note_off = 2,
  trust_change = 3,
};

struct NoteEvent {
  uint64_t signature = 0;
  uint64_t instrument = 0;
  uint32_t frame = 0;
  uint32_t cycle = 0;
  GameTick tick = 0;
  NoteEventKind kind = NoteEventKind::note_on;
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint8_t pitch = 255;
  uint8_t initial_pitch = 255;
  bool trusted = true;
  int16_t intensity_eighth_db = 0;
};

enum class DecisionKind : uint8_t {
  open_piece = 0,
  restart_piece,
  replace_piece,
  open_independent,
  open_effect,
  drop_effect,
  cut_effect_copy,
  open_voice,
  replace_voice,
  reject_voice_lower_priority,
  start_crossfade,
  candidate_excess,
  mute_note,
  attribute_note,
  restore_state,
  close_piece,
  close_part,
  close_interruption,
  close_independent,
  segment_transition,
  loop_wrap,
  relocate,
  tempo_variant_change,
  condition_change,
  late_entry,
  part_entry,
  resumption,
};

enum class DecisionReason : uint8_t {
  opening_matched = 0,
  completeness_won,
  priority_tiebreak,
  self_restart,
  lane_replacement,
  independent_coexists,
  independent_covered_by_part,
  effects_limit_reached,
  higher_or_equal_priority,
  lower_priority_rejected,
  candidate_limit_128_exceeded,
  note_belongs_to_active_piece,
  note_unclaimed_or_multi_lane,
};

struct Decision {
  uint32_t frame = 0;
  GameTick tick = 0;
  LaneKind lane = LaneKind::main_music;
  std::string piece_id;
  std::string sequence_id;
  uint32_t part_id = 0;
  DecisionKind kind = DecisionKind::open_piece;
  DecisionReason reason = DecisionReason::opening_matched;
  GameTick score_tick = 0;
  uint64_t hd_sample_pos = 0;
  uint32_t candidate_count = 0;
  bool decided_by_priority = false;
  uint32_t fade_ms = 0;
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint64_t note_signature = 0;
};

struct NoteAttribution {
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint64_t signature = 0;
  LaneKind lane = LaneKind::effects;
  bool muted = false;
  std::string owner_piece_id;
};

/// Ordered per-frame decision output produced by the pure recognition domain
/// (RF-7.10).
struct FrameDecisions {
  uint32_t frame = 0;
  GameTick tick = 0;
  uint32_t mute_mask = 0;
  std::vector<Decision> decisions;
  std::vector<NoteAttribution> attributions;
};

} // namespace ayther::audio_recognition
