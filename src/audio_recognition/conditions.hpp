#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ayther::audio_recognition {

/// Adapter-supplied condition truth table (DT-1: the pure domain never reads
/// game RAM or files directly).
using ConditionValues = std::unordered_map<std::string, bool>;

struct ConditionSpec {
  std::string expression;
  uint8_t weight = 1; // 1..=8 (RNF-3)
};

struct AlternativeSpec {
  std::string id;
  std::string sequence_id;
  std::vector<ConditionSpec> conditions;
};

/// Evaluates a list of conditions (logical AND; empty list is true).
/// Identical across all four lanes (RF-10.1, RF-10.2).
[[nodiscard]] bool evaluate_conditions(const std::vector<ConditionSpec> &specs,
                                       const ConditionValues &values);

/// Returns the sum of satisfied condition weights (clamped 1..=8, D-30, RNF-3)
/// when all conditions pass, or 0 if any condition fails.
[[nodiscard]] uint64_t
satisfied_condition_weight(const std::vector<ConditionSpec> &specs,
                           const ConditionValues &values);

struct AdaptivePartState {
  uint32_t part_id = 0;
  std::vector<ConditionSpec> conditions;
  bool hd_allowed = true;
  bool pending_hd_allowed = true;
  std::optional<GameTick> pending_since_tick;
};

struct AdaptiveStepResult {
  bool hd_allowed = true;
  std::string active_sequence_id;
  bool changed = false;
  uint32_t crossfade_ms = 100;
  std::vector<Decision> decisions;
};

/// Evaluates conditions, alternatives, and 250 ms stability for music pieces
/// and independent sequences (M-12, RF-10.4, D-30).
/// Effects and voices use `evaluate_conditions` only at start.
class AdaptiveConditionController {
public:
  AdaptiveConditionController(std::string owner_id, LaneKind lane,
                              std::string base_sequence_id,
                              std::vector<ConditionSpec> base_conditions,
                              std::vector<AlternativeSpec> alternatives = {},
                              uint32_t crossfade_ms = 100,
                              uint32_t session_fps_num = 60,
                              uint32_t session_fps_den = 1);

  void add_part_conditions(uint32_t part_id,
                           std::vector<ConditionSpec> conditions,
                           const ConditionValues &initial_values);

  /// Evaluates conditions at start (RF-10.1: no 250 ms wait before starting).
  [[nodiscard]] AdaptiveStepResult
  evaluate_on_start(const ConditionValues &values);

  /// Evaluates conditions and alternatives per frame with 250 ms stability
  /// (RF-10.4). Effects and voices ignore mid-playback changes.
  [[nodiscard]] AdaptiveStepResult process_frame(uint32_t frame,
                                                 GameTick frame_tick,
                                                 const ConditionValues &values);

  [[nodiscard]] bool hd_allowed() const noexcept { return hd_allowed_; }
  [[nodiscard]] const std::string &active_sequence_id() const noexcept {
    return active_sequence_id_;
  }
  [[nodiscard]] const std::vector<AdaptivePartState> &parts() const noexcept {
    return parts_;
  }

private:
  [[nodiscard]] GameTick stability_ticks() const noexcept;
  [[nodiscard]] std::pair<bool, std::string>
  select_target(const ConditionValues &values) const;

  std::string owner_id_;
  LaneKind lane_ = LaneKind::main_music;
  std::string base_sequence_id_;
  std::vector<ConditionSpec> base_conditions_;
  std::vector<AlternativeSpec> alternatives_;
  uint32_t crossfade_ms_ = 100;
  uint32_t session_fps_num_ = 60;
  uint32_t session_fps_den_ = 1;

  bool hd_allowed_ = true;
  std::string active_sequence_id_;
  bool pending_hd_allowed_ = true;
  std::string pending_sequence_id_;
  std::optional<GameTick> pending_since_tick_;

  std::vector<AdaptivePartState> parts_;
};

/// All possible recognition entry paths (RF-11.1).
enum class EntryPath : uint8_t {
  exact_opening = 0,
  instrument_match,
  variant_match,
  part_entry,
  late_entry,
  resumption,
  tempo_variant_return,
  hd_reenabled,
};

struct AuthorSettings {
  bool found = false;
  std::string sequence_id;
  std::string piece_id;
  LaneKind lane = LaneKind::main_music;
  bool independent = false;
  bool fixed = true;
  uint8_t priority = 0;
  int16_t volume_eighth_db = 0;
  uint64_t entry_point_samples = 0;
  uint16_t fade_in_ms = 0;
  uint16_t fade_out_ms = 100;
  uint32_t crossfade_ms = 100;
  NoVariantPolicy no_variant = NoVariantPolicy::hd_unsynced;
  std::vector<TempoVariant> tempo_variants;
  std::vector<CorrespondencePoint> correspondence_points;
};

/// Resolves all author settings for `sequence_id` identically across every
/// entry path (RF-11.1).
[[nodiscard]] AuthorSettings
resolve_author_settings(const Catalog &catalog, const std::string &sequence_id,
                        EntryPath path);

} // namespace ayther::audio_recognition
