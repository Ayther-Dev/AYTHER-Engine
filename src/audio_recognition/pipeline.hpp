#pragma once

#include "audio_recognition/audio_state.hpp"
#include "audio_recognition/catalog.hpp"
#include "audio_recognition/conditions.hpp"
#include "audio_recognition/game_volume.hpp"
#include "audio_recognition/lanes.hpp"
#include "audio_recognition/late_entry.hpp"
#include "audio_recognition/memory.hpp"
#include "audio_recognition/opening.hpp"
#include "audio_recognition/soundfont.hpp"
#include "audio_recognition/trace.hpp"
#include "audio_recognition/tracker.hpp"
#include "audio_recognition/types.hpp"

#include <ayther/engine/audio_observation_v2.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ayther::audio_recognition {

[[nodiscard]] const char *decision_reason_code(DecisionReason reason) noexcept;

[[nodiscard]] ayther::engine::AudioObservation2Record
to_observation_v2(const Decision &d, float game_volume_factor,
                  int16_t game_volume_eighth_db);

struct PipelineFrameResult {
  FrameDecisions frame_decisions;
  float game_volume_factor = 1.0f;
  int16_t game_volume_eighth_db = 0;
  bool hd_playback_allowed = true;
  SoundFontFrameOutput soundfont;
  std::vector<ayther::engine::AudioObservation2Record> observations;
};

/// Unified recognition pipeline used identically by live gameplay, ARP replay,
/// and the Lab public API (M-19, RF-15.1, RF-15.2, RNF-1).
class RecognitionPipeline {
public:
  RecognitionPipeline(const Catalog &catalog, uint32_t session_fps_num = 60,
                      uint32_t session_fps_den = 1,
                      uint32_t sample_rate = 48000,
                      GameTick tolerance_ticks = 2);

  void reset();
  void set_hd_enabled(bool enabled) noexcept { hd_enabled_ = enabled; }
  void set_observation_enabled(bool enabled) noexcept {
    observation_enabled_ = enabled;
  }

  /// Diagnosis: explains every step in `trace` until set to null. It changes
  /// no decision (RF-16.1, RNF-1).
  void set_trace(TraceSink *trace) noexcept {
    trace_ = trace;
    opening_.set_trace(trace);
    late_entry_.set_trace(trace);
  }

  void set_rewinding(bool rewinding) { lifecycle_.set_rewinding(rewinding); }
  void set_speed(float multiplier) { lifecycle_.set_speed(multiplier); }
  void on_game_reset();

  void register_soundfont(SoundFontAssignment assignment) {
    soundfont_.register_assignment(assignment);
  }

  /// Processes one game frame deterministically (independent of audio buffer
  /// size or observer state; RF-15.1, RNF-1).
  [[nodiscard]] PipelineFrameResult process_frame(
      uint32_t frame, GameTick frame_tick, const std::vector<NoteEvent> &events,
      const ConditionValues &conditions = {},
      const std::vector<ChannelOccupation> &occupied_channels = {},
      const std::vector<ChannelIntensitySample> &intensity_samples = {});

  [[nodiscard]] const LaneRouter &lanes() const noexcept { return lanes_; }
  [[nodiscard]] const AudioMemoryStore &memories() const noexcept {
    return memories_;
  }
  [[nodiscard]] const AudioSessionLifecycle &lifecycle() const noexcept {
    return lifecycle_;
  }

private:
  /// The score tick a main piece is at on `frame_tick` when its opening,
  /// whose first note sounded at `anchor_tick`, is recognized.
  [[nodiscard]] GameTick opening_cursor(const std::string &piece_id,
                                        GameTick anchor_tick,
                                        GameTick frame_tick) const;

  void trace_frame(uint32_t frame, const std::vector<NoteEvent> &events,
                   const FrameDecisions &decided,
                   const std::string &previous_main,
                   const std::string &previous_voice);

  const Catalog &catalog_;
  uint32_t session_fps_num_ = 60;
  uint32_t session_fps_den_ = 1;
  uint32_t sample_rate_ = 48000;
  GameTick tolerance_ticks_ = 2;

  bool hd_enabled_ = true;
  bool observation_enabled_ = false;

  OpeningRecognizer opening_;
  LaneRouter lanes_;
  LateEntryRecognizer late_entry_;
  AudioMemoryStore memories_;
  GameVolumeTracker game_volume_;
  LiveSoundFontRouter soundfont_;
  AudioSessionLifecycle lifecycle_;
  std::optional<ScoreTracker> main_tracker_;

  // Diagnosis only: nothing below takes part in a decision.
  TraceSink *trace_ = nullptr;
  std::string_view close_code_;
  std::optional<ScoreNote> close_missing_;
  bool resume_ambiguous_traced_ = false;
};

} // namespace ayther::audio_recognition
