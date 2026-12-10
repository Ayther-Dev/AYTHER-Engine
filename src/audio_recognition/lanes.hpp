#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ayther::audio_recognition {

/// Decision application order classes for same-frame arbitration (RF-7.10).
enum class DecisionTier : uint8_t {
  state_restore = 1,
  restart_replace_close = 2,
  transition_loop = 3,
  relocate_tempo_condition = 4,
  late_part_resumption = 5,
  observation = 6,
};

/// Maps a decision kind to its RF-7.10 arbitration tier.
[[nodiscard]] constexpr DecisionTier
decision_tier(const DecisionKind kind) noexcept {
  switch (kind) {
  case DecisionKind::restore_state:
    return DecisionTier::state_restore;
  case DecisionKind::restart_piece:
  case DecisionKind::replace_piece:
  case DecisionKind::cut_effect_copy:
  case DecisionKind::replace_voice:
  case DecisionKind::close_piece:
  case DecisionKind::close_part:
  case DecisionKind::close_interruption:
  case DecisionKind::close_independent:
    return DecisionTier::restart_replace_close;
  case DecisionKind::segment_transition:
  case DecisionKind::loop_wrap:
    return DecisionTier::transition_loop;
  case DecisionKind::relocate:
  case DecisionKind::tempo_variant_change:
  case DecisionKind::condition_change:
    return DecisionTier::relocate_tempo_condition;
  case DecisionKind::open_piece:
  case DecisionKind::open_independent:
  case DecisionKind::open_effect:
  case DecisionKind::drop_effect:
  case DecisionKind::open_voice:
  case DecisionKind::reject_voice_lower_priority:
  case DecisionKind::start_crossfade:
  case DecisionKind::late_entry:
  case DecisionKind::part_entry:
  case DecisionKind::resumption:
    return DecisionTier::late_part_resumption;
  case DecisionKind::candidate_excess:
  case DecisionKind::mute_note:
  case DecisionKind::attribute_note:
    return DecisionTier::observation;
  }
  return DecisionTier::observation;
}

/// Applies each unique decision once in RF-7.10 tier order, preserving game
/// event order within each tier.
[[nodiscard]] std::vector<Decision>
arbitrate_frame_decisions(std::vector<Decision> decisions);

struct ActiveSequenceState {
  std::string sequence_id;
  std::string piece_id;
  uint32_t part_id = 0;
  LaneKind lane = LaneKind::main_music;
  uint32_t started_frame = 0;
  GameTick started_tick = 0;
  uint8_t priority = 0;
  uint8_t max_copies = 32;
  bool hd_playing = true;
  bool fading_out = false;
  uint32_t fade_ms = 0;
  uint32_t instance_id = 0;
};

struct ActivePieceState {
  std::string piece_id;
  bool tracked = false;
  bool fading_out = false;
  uint32_t started_frame = 0;
  GameTick started_tick = 0;
  std::vector<ActiveSequenceState> active_parts;
};

/// Pure domain router for the four lanes (M-11, RF-1.2..1.9, RF-9.4..9.5,
/// RF-7.10).
class LaneRouter {
public:
  explicit LaneRouter(const Catalog &catalog, GameTick tolerance_ticks = 2);

  void reset();

  /// Opens or replaces a piece in `main_music` or `secondary_music`.
  /// When `crossfade` is true on `main_music`, the outgoing piece remains
  /// active without tracking until `finish_main_crossfade()`.
  std::vector<Decision> open_piece(uint32_t frame, GameTick tick,
                                   const std::string &piece_id,
                                   bool crossfade = false,
                                   uint32_t crossfade_ms = 0);

  void finish_main_crossfade();
  void close_piece(LaneKind lane, const std::string &piece_id);

  /// Opens an independent sequence in `main_music`. Rejected if any active
  /// part of the tracked `main_music` piece covers a note of `sequence_id`.
  std::vector<Decision> open_independent(uint32_t frame, GameTick tick,
                                         const std::string &sequence_id);

  /// Opens an effect sequence in `effects` respecting `max_copies`,
  /// `catalog.effects_limit()`, and D-13 priority eviction.
  std::vector<Decision> open_effect(uint32_t frame, GameTick tick,
                                    const std::string &sequence_id);
  void finish_effect(uint32_t instance_id);

  /// Opens a voice sequence in `voices` respecting limit 1 and D-13/regla 9
  /// priority replacement.
  std::vector<Decision> open_voice(uint32_t frame, GameTick tick,
                                   const std::string &sequence_id);
  void finish_voice();

  /// Enables or disables HD playback for an active sequence (RF-1.7).
  void set_sequence_hd_active(const std::string &sequence_id, bool hd_playing);

  /// Evaluates per-note attribution (RF-9.4, RF-9.5), per-note muting (RF-1.7,
  /// RF-1.3), and arbitrates same-frame decisions (RF-7.10).
  [[nodiscard]] FrameDecisions evaluate_frame(
      uint32_t frame, GameTick tick, const std::vector<NoteEvent> &events,
      std::vector<Decision> frame_decisions = {},
      const std::string &leading_candidate_piece_id = {},
      std::optional<LaneKind> leading_candidate_lane = std::nullopt) const;

  [[nodiscard]] const std::optional<ActivePieceState> &
  main_piece() const noexcept {
    return main_piece_;
  }
  [[nodiscard]] const std::optional<ActivePieceState> &
  outgoing_main_crossfade() const noexcept {
    return outgoing_main_crossfade_;
  }
  [[nodiscard]] const std::optional<ActivePieceState> &
  secondary_piece() const noexcept {
    return secondary_piece_;
  }
  [[nodiscard]] const std::vector<ActiveSequenceState> &
  independents() const noexcept {
    return independents_;
  }
  [[nodiscard]] const std::vector<ActiveSequenceState> &
  effects() const noexcept {
    return effects_;
  }
  [[nodiscard]] const std::optional<ActiveSequenceState> &
  voice() const noexcept {
    return voice_;
  }

private:
  [[nodiscard]] bool
  active_main_part_covers(const CatalogSequence &indep_seq) const;
  [[nodiscard]] bool score_matches_note(const std::string &score_id,
                                        const NoteEvent &observed) const;
  [[nodiscard]] bool sequence_mutes_note(const ActiveSequenceState &seq_state,
                                         const NoteEvent &observed) const;
  [[nodiscard]] std::optional<std::pair<LaneKind, std::string>>
  attribute_to_active(const NoteEvent &observed) const;
  [[nodiscard]] std::optional<LaneKind>
  unique_catalog_lane(const NoteEvent &observed) const;
  void build_lane_index();

  struct InstrumentKey {
    uint64_t instrument = 0;
    uint8_t chip = 0;
    bool operator==(const InstrumentKey &other) const noexcept {
      return instrument == other.instrument && chip == other.chip;
    }
  };
  struct InstrumentKeyHash {
    size_t operator()(const InstrumentKey &k) const noexcept {
      return std::hash<uint64_t>{}(k.instrument) ^
             (static_cast<size_t>(k.chip) * 0x9e3779b97f4a7c15ULL);
    }
  };

  const Catalog &catalog_;
  GameTick tolerance_ticks_ = 2;
  std::vector<uint8_t> score_lane_mask_;
  std::unordered_map<uint64_t, std::vector<size_t>> sig_to_scores_;
  std::unordered_map<InstrumentKey, std::vector<size_t>, InstrumentKeyHash>
      inst_to_scores_;
  std::optional<ActivePieceState> main_piece_;
  std::optional<ActivePieceState> outgoing_main_crossfade_;
  std::optional<ActivePieceState> secondary_piece_;
  std::vector<ActiveSequenceState> independents_;
  std::vector<ActiveSequenceState> effects_;
  std::optional<ActiveSequenceState> voice_;
  uint32_t next_instance_id_ = 1;
};

} // namespace ayther::audio_recognition
