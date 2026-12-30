#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/tempo.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ayther::audio_recognition {

enum class OccupationKind : uint8_t {
  known_shorter = 0,
  unknown_or_longer_or_untrusted = 1,
};

struct ChannelOccupation {
  uint8_t chip = 0;
  uint8_t channel = 0;
  OccupationKind kind = OccupationKind::unknown_or_longer_or_untrusted;
};

struct TrackedPartState {
  uint32_t part_id = 0;
  bool fixed = true;
  bool active = true;
  std::optional<GameTick> first_missing_tick;
};

struct TrackerStepResult {
  bool active = false;
  bool closed = false;
  bool end_of_score_tail = false;
  bool in_written_rest = false;
  bool no_events = false;
  GameTick cursor_tick = 0;
  GameTick detention_tick = 0;
  TempoMode tempo_mode = TempoMode::score_tempo;
  std::optional<size_t> active_variant_index;
  std::vector<Decision> decisions;
};

/// Real-time score tracker for a piece or standalone sequence (M-8, A-5, A-7,
/// RF-7.1..7.12, RF-5.5, RF-2.4, RF-2.5).
class ScoreTracker {
public:
  ScoreTracker(const Catalog &catalog, std::string piece_or_seq_id,
               bool is_piece, GameTick start_cursor_tick = 0,
               uint32_t session_fps_num = 60, uint32_t session_fps_den = 1,
               GameTick tolerance_ticks = 2,
               std::optional<uint64_t> session_hypothesis_q32 = std::nullopt);

  /// Advances one game frame and evaluates matches, rests, excused channels,
  /// 250 ms deviation close, relocation, segment successors, tempo, and
  /// dynamic parts.
  [[nodiscard]] TrackerStepResult
  process_frame(uint32_t frame, GameTick frame_tick,
                const std::vector<NoteEvent> &events,
                const std::vector<ChannelOccupation> &occupied_channels,
                SessionTempoState &session_tempo);

  void set_hd_enabled(const bool enabled) noexcept { hd_enabled_ = enabled; }
  [[nodiscard]] bool hd_enabled() const noexcept { return hd_enabled_; }

  [[nodiscard]] bool is_active() const noexcept { return active_; }
  [[nodiscard]] GameTick cursor_tick() const noexcept { return cursor_tick_; }
  [[nodiscard]] GameTick current_hd_position_tick() const noexcept {
    return cursor_tick_;
  }
  [[nodiscard]] const std::vector<TrackedPartState> &parts() const noexcept {
    return parts_;
  }
  /// Diagnosis: the last expected note that was not heard, null if none.
  [[nodiscard]] const ScoreNote *last_missing_note() const noexcept;
  [[nodiscard]] const TempoMonitor &tempo() const noexcept { return tempo_; }

private:
  struct RelocationCandidate {
    GameTick target_cursor_tick = 0;
    uint32_t consecutive_instants = 0;
    uint64_t candidate_weight = 0;
    uint64_t current_weight = 0;
  };

  [[nodiscard]] std::optional<OccupationKind> channel_occupation(
      uint8_t chip, uint8_t channel,
      const std::vector<ChannelOccupation> &occupied) const noexcept;
  [[nodiscard]] GameTick deviation_limit_ticks() const noexcept;
  void advance_cursor_one_frame() noexcept;
  void init_parts();

  const Catalog &catalog_;
  std::string owner_id_;
  bool is_piece_ = true;
  const CatalogPiece *piece_ = nullptr;
  const CatalogSequence *sequence_ = nullptr;
  const CatalogScore *score_ = nullptr;

  uint32_t session_fps_num_ = 60;
  uint32_t session_fps_den_ = 1;
  GameTick tolerance_ticks_ = 2;

  bool active_ = true;
  bool hd_enabled_ = true;
  GameTick cursor_tick_ = 0;
  uint64_t cursor_frac_q32_ = 0;
  GameTick max_score_tick_ = 0;
  size_t current_segment_idx_ = 0;

  std::optional<GameTick> first_missing_tick_;
  std::optional<GameTick> unknown_excused_only_since_;
  std::vector<bool> note_fulfilled_;
  std::vector<TrackedPartState> parts_;
  std::optional<RelocationCandidate> relocation_;
  TempoMonitor tempo_;
};

} // namespace ayther::audio_recognition
