#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/late_entry.hpp"
#include "audio_recognition/tempo.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ayther::audio_recognition {

struct AudioMemoryEntry {
  std::string owner_id;
  bool is_piece = true;
  LaneKind lane = LaneKind::main_music;
  const CatalogScore *score = nullptr;
  GameTick detention_tick = 0;
  uint64_t detention_hd_sample_pos = 0;
  GameTick closed_frame_tick = 0;
  uint64_t measured_ratio_q32 = kQ32One;
  bool has_tempo_correspondence = true;
  bool tempo_unsynced = false;
  uint64_t entry_point_samples = 0;
  std::vector<CorrespondencePoint> correspondence_points;
  uint32_t sample_rate = 48000;
  GameTick loop_duration_ticks = 0;
  GameTick max_score_tick = 0;
  uint32_t channels_mask = 0;
};

struct ResumptionResult {
  bool resumed = false;
  bool ambiguous_waiting = false;
  bool memory_discarded = false;
  std::string owner_id;
  bool is_piece = true;
  LaneKind lane = LaneKind::main_music;
  GameTick score_tick = 0;
  uint64_t hd_sample_pos = 0;
  uint32_t fade_ms = 5;
  std::vector<Decision> decisions;
};

/// Stores detention memories and handles elapsed-interval resumption
/// (M-10, RF-8.1, RF-8.2, RF-8.5, D-29).
class AudioMemoryStore {
public:
  explicit AudioMemoryStore(GameTick tolerance_ticks = 2);

  void save_memory(AudioMemoryEntry entry);
  void on_piece_started(LaneKind lane, const std::string &new_piece_id);
  void on_state_restore_or_reset();

  [[nodiscard]] GameTick
  would_have_reached_tick(const AudioMemoryEntry &mem,
                          GameTick current_frame_tick) const noexcept;
  [[nodiscard]] bool is_window_open(const AudioMemoryEntry &mem,
                                    GameTick current_frame_tick) const noexcept;

  /// Evaluates incoming frame events against stored memories for `owner_id`.
  [[nodiscard]] ResumptionResult
  try_resume(uint32_t frame, GameTick current_frame_tick,
             const std::string &owner_id, const std::vector<NoteEvent> &events,
             bool is_opening_of_same_piece = false,
             bool is_other_lane_piece_started = false);

  [[nodiscard]] const std::vector<AudioMemoryEntry> &entries() const noexcept {
    return entries_;
  }
  [[nodiscard]] bool has_memory(const std::string &owner_id) const noexcept;

private:
  struct AmbiguousCandidate {
    std::string owner_id;
    std::vector<GameTick> candidate_ticks;
    std::vector<uint64_t> weights;
    /// When those ticks were heard: they move on with the game.
    GameTick observed_tick = 0;
  };

  GameTick tolerance_ticks_ = 2;
  std::vector<AudioMemoryEntry> entries_;
  std::optional<AmbiguousCandidate> ambiguous_;
};

struct InterruptionEvalInput {
  bool main_piece_active = false;
  bool main_piece_in_written_rest = false;
  bool main_piece_no_events = false;
  bool main_has_events = false;
  bool main_crossfade_active = false;
  std::vector<std::pair<std::string, bool>>
      independents_no_events; // (seq_id, no_events)
  bool secondary_active = false;
  bool secondary_has_events = false;
  bool secondary_no_events = false;
  bool secondary_score_finished_hd_tail = false;
};

struct InterruptionEvalOutput {
  bool close_main_piece = false;
  std::vector<std::string> close_independents;
  bool close_secondary_interruption = false;
  bool keep_main_crossfade = false;
  std::vector<Decision> decisions;
};

/// Coordinates simultaneous main_music and secondary_music interruptions
/// (RF-8.4, D-21).
[[nodiscard]] InterruptionEvalOutput evaluate_interruption_frame(
    uint32_t frame, GameTick frame_tick, const std::string &main_piece_id,
    const std::string &secondary_piece_id, const InterruptionEvalInput &in);

} // namespace ayther::audio_recognition
