#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace ayther::audio_recognition {

/// Q32.32 fixed-point 1.0 (DT-4, no floating point).
inline constexpr uint64_t kQ32One = (1ULL << 32);

/// 0.5% tempo difference threshold in Q32.32 (D-16: 1.0 / 200).
inline constexpr uint64_t kTempoThresholdQ32 = kQ32One / 200ULL;

/// Number of consecutive note instants required for sustained tempo (D-17).
inline constexpr size_t kTempoWindowInstants = 8;

struct TempoPair {
  GameTick score_tick = 0;
  GameTick observed_tick = 0;
};

/// Computes `(num << 32) / den` in Q32.32 integer arithmetic.
[[nodiscard]] uint64_t q32_ratio(uint64_t num, uint64_t den) noexcept;

/// Computes `|a - b|` for Q32.32 values.
[[nodiscard]] constexpr uint64_t q32_abs_diff(const uint64_t a,
                                              const uint64_t b) noexcept {
  return a >= b ? (a - b) : (b - a);
}

/// Converts a game-tick delta from `capture_fps` to `session_fps` using Q32.32
/// so a compensating 50 Hz game maps to the 60 Hz score (RF-2.4).
[[nodiscard]] GameTick
convert_ticks_to_capture_fps(GameTick session_ticks, uint32_t session_fps_num,
                             uint32_t session_fps_den, uint32_t capture_fps_num,
                             uint32_t capture_fps_den) noexcept;

/// Computes the robust Theil-Sen median slope in Q32.32 over up to the last 8
/// `(score_tick, observed_tick)` pairs (A-6, DT-4). Returns `kQ32One` if fewer
/// than 2 valid pairs are provided.
[[nodiscard]] uint64_t theil_sen_slope_q32(const std::vector<TempoPair> &pairs);

/// Finds a matching tempo variant within `< kTempoThresholdQ32` (RF-2.5).
[[nodiscard]] std::optional<size_t>
find_matching_variant(const std::vector<TempoVariant> &variants,
                      uint64_t ratio_q32) noexcept;

/// Session-level tempo hypothesis and one-time warning registry (RF-2.4,
/// regla 17). Survives memory discard and piece end; cleared on game reset or
/// state restore without audio state.
struct SessionTempoState {
  std::optional<uint64_t> confirmed_ratio_q32;
  std::unordered_set<std::string> warned_ids;

  void reset_all() {
    confirmed_ratio_q32.reset();
    warned_ids.clear();
  }

  /// Marks `id` as warned and returns true only on the first warning (RNF-6).
  bool mark_warned_once(const std::string &id) {
    return warned_ids.insert(id).second;
  }
};

struct TempoUpdate {
  TempoMode mode = TempoMode::score_tempo;
  uint64_t measured_ratio_q32 = kQ32One;
  std::optional<size_t> variant_index;
  bool changed = false;
  bool from_start = false;
  bool emit_warning = false;
  uint32_t crossfade_ms = 0;
};

/// Per-piece/sequence tempo monitor implementing D-17, RF-2.4, RF-2.5, and
/// RF-7.11.
class TempoMonitor {
public:
  TempoMonitor(std::string owner_id, NoVariantPolicy no_variant,
               std::vector<TempoVariant> variants, GameTick tolerance_ticks = 2,
               std::optional<uint64_t> session_hypothesis_q32 = std::nullopt);

  /// Records a matched note instant and updates tempo state.
  [[nodiscard]] TempoUpdate observe_instant(GameTick score_tick,
                                            GameTick observed_tick,
                                            SessionTempoState &session_state);

  /// The music stopped and went on: the time it was stopped is not tempo.
  void forget_instants() noexcept {
    pairs_.clear();
    monotonic_drift_count_ = 0;
    drift_sign_ = 0;
    has_last_drift_ = false;
  }

  [[nodiscard]] TempoMode mode() const noexcept { return mode_; }
  [[nodiscard]] uint64_t measured_ratio_q32() const noexcept {
    return measured_ratio_q32_;
  }
  [[nodiscard]] std::optional<size_t> active_variant_index() const noexcept {
    return active_variant_index_;
  }
  [[nodiscard]] bool allows_relocation() const noexcept {
    return mode_ != TempoMode::hd_unsynced;
  }

private:
  std::string owner_id_;
  NoVariantPolicy no_variant_ = NoVariantPolicy::hd_unsynced;
  std::vector<TempoVariant> variants_;
  GameTick tolerance_ticks_ = 2;

  std::vector<TempoPair> pairs_;
  size_t consecutive_score_tempo_ = 0;
  bool established_score_tempo_ = false;
  size_t monotonic_drift_count_ = 0;
  int8_t drift_sign_ = 0;
  int64_t last_drift_ = 0;
  bool has_last_drift_ = false;

  TempoMode mode_ = TempoMode::score_tempo;
  uint64_t measured_ratio_q32_ = kQ32One;
  std::optional<size_t> active_variant_index_;
};

} // namespace ayther::audio_recognition
