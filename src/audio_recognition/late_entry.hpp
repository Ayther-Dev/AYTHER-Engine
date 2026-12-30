#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/tempo.hpp"
#include "audio_recognition/trace.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ayther::audio_recognition {

/// Computes HD sample position for a late-entry or resumption tick (RF-6.3).
/// Uses 1:1 offset when no correspondence points exist, or nearest prior
/// correspondence point at 1x speed without time-stretching.
[[nodiscard]] uint64_t compute_hd_sample_pos(
    uint64_t entry_point_samples, GameTick score_tick, uint32_t sample_rate,
    uint32_t capture_fps_num, uint32_t capture_fps_den,
    const std::vector<CorrespondencePoint> &correspondence_points = {},
    uint64_t loop_duration_samples = 0) noexcept;

struct LateEntryResult {
  bool decided = false;
  std::string owner_id;
  bool is_piece = true;
  LaneKind lane = LaneKind::main_music;
  GameTick score_tick = 0;
  uint64_t hd_sample_pos = 0;
  uint64_t tempo_ratio_q32 = kQ32One;
  std::optional<size_t> variant_index;
  uint32_t fade_ms = 5;
  size_t active_hypotheses = 0;
};

/// Sliding-window late-entry recognizer for music pieces and independent
/// sequences (M-9, A-8, RF-6.1..6.5, regla 16). Effects and voices are never
/// searched (RF-6.5).
class LateEntryRecognizer {
public:
  LateEntryRecognizer(const Catalog &catalog, uint32_t session_fps_num = 60,
                      uint32_t session_fps_den = 1,
                      uint32_t sample_rate = 48000,
                      GameTick tolerance_ticks = 2);

  void reset();

  /// Feeds one frame's note events for late-entry search on `target_lane`
  /// (main_music or secondary_music) and/or independent sequences.
  /// `excused_channels_mask` bits (from `ayther_chan_bit`) ignore notes on
  /// channels occupied by an interruption (RF-8.4).
  [[nodiscard]] LateEntryResult
  process_frame(uint32_t frame, GameTick frame_tick,
                const std::vector<NoteEvent> &events, LaneKind target_lane,
                bool search_pieces = true, bool search_independents = true,
                uint32_t excused_channels_mask = 0);

  [[nodiscard]] size_t hypothesis_count() const noexcept {
    return hypotheses_.size();
  }

  /// Diagnosis: where the search is explained (null: nowhere).
  void set_trace(TraceSink *trace) noexcept { trace_ = trace; }

private:
  struct TargetEntry {
    std::string owner_id;
    bool is_piece = true;
    LaneKind lane = LaneKind::main_music;
    const CatalogScore *score = nullptr;
    uint64_t entry_point_samples = 0;
    bool has_tempo_correspondence = true;
    std::vector<CorrespondencePoint> correspondence_points;
    std::vector<TempoVariant> variants;
  };

  struct Hypothesis {
    size_t target_idx = 0;
    std::optional<size_t> variant_index;
    uint64_t tempo_ratio_q32 = kQ32One;
    GameTick cursor_tick = 0;
    uint64_t cursor_frac_q32 = 0;
    GameTick seeded_frame_tick = 0;
    uint64_t fulfilled_weight = 0;
    uint32_t distinct_instants = 0;
    GameTick last_matched_frame_tick = 0;
    uint64_t matched_mask = 0;
    std::vector<uint32_t> extra_matched;

    bool is_note_matched(const size_t ni) const noexcept {
      if (ni < 64) {
        return (matched_mask & (1ULL << ni)) != 0ULL;
      }
      for (const uint32_t m : extra_matched) {
        if (m == ni) {
          return true;
        }
      }
      return false;
    }
    void mark_note_matched(const size_t ni) {
      if (ni < 64) {
        matched_mask |= (1ULL << ni);
      } else {
        extra_matched.push_back(static_cast<uint32_t>(ni));
      }
    }
  };

  struct NoteRef {
    uint32_t target_idx = 0;
    uint32_t note_idx = 0;
  };
  struct FlatSigRef {
    uint64_t signature = 0;
    uint32_t target_idx = 0;
    uint32_t note_idx = 0;
  };
  struct FlatInstRef {
    uint64_t instrument = 0;
    uint32_t target_idx = 0;
    uint32_t note_idx = 0;
    uint8_t chip = 0;
  };

  void build_targets();
  [[nodiscard]] GameTick window_ticks() const noexcept;
  [[nodiscard]] bool
  is_different_session_fps(const CatalogScore &sc) const noexcept;
  void advance_hypotheses(GameTick frame_tick);
  void trace_search(uint32_t frame, AudioTraceVerdict verdict,
                    std::string_view code);

  const Catalog &catalog_;
  uint32_t session_fps_num_ = 60;
  uint32_t session_fps_den_ = 1;
  uint32_t sample_rate_ = 48000;
  GameTick tolerance_ticks_ = 2;

  std::vector<TargetEntry> targets_;
  std::vector<FlatSigRef> by_signature_;
  std::vector<FlatInstRef> by_instrument_;
  std::vector<Hypothesis> hypotheses_;
  std::optional<GameTick> first_search_tick_;
  bool staggered_variants_active_ = false;

  // Diagnosis only: nothing below takes part in a decision.
  TraceSink *trace_ = nullptr;
  std::string_view last_code_;
  bool targets_traced_ = false;
};

} // namespace ayther::audio_recognition
