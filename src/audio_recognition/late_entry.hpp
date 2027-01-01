#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/rivals.hpp"
#include "audio_recognition/tempo.hpp"
#include "audio_recognition/trace.hpp"
#include "audio_recognition/types.hpp"

#include <compare>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ayther::audio_recognition {

/// Places late entry considers at once, over every piece. A drum repeats
/// hundreds of times in one song: with a low limit the first section took them
/// all, and the real place was never looked at.
inline constexpr size_t kMaxLateEntryPlaces = 2048;
/// How far ahead of the next place the best one has to be, in note weight (an
/// exact note is 3): any to enter (RF-6.2), and six notes to leave a place
/// where the music already is (RF-7.13).
inline constexpr uint64_t kEnterMargin = 1;
inline constexpr uint64_t kMoveMargin = 18;

/// Computes HD sample position for a late-entry or resumption tick (RF-6.3).
/// Uses 1:1 offset when no correspondence points exist, or nearest prior
/// correspondence point at 1x speed without time-stretching.
[[nodiscard]] uint64_t compute_hd_sample_pos(
    uint64_t entry_point_samples, GameTick score_tick, uint32_t sample_rate,
    uint32_t capture_fps_num, uint32_t capture_fps_den,
    const std::vector<CorrespondencePoint> &correspondence_points = {},
    uint64_t loop_duration_samples = 0) noexcept;

/// The same for a Sequence and its score. Without correspondence points, the
/// recording starts with the first note, which may not be on tick 0: that is
/// where an opening starts it, so every other way in has to agree.
[[nodiscard]] uint64_t compute_hd_sample_pos(
    uint64_t entry_point_samples, const CatalogScore &score,
    GameTick score_tick, uint32_t sample_rate,
    const std::vector<CorrespondencePoint> &correspondence_points) noexcept;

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
  /// The pieces it tied with, and where each one is on this frame.
  std::vector<RivalSeed> rivals;
  size_t active_hypotheses = 0;
  /// Which notes of its score were the evidence.
  std::vector<bool> heard;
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
                uint32_t excused_channels_mask = 0,
                bool already_placed = false);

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
    /// Weight of the notes written since it was seeded that did not come, on
    /// channels nothing covers, and the first one still to judge.
    uint64_t missing_weight = 0;
    size_t next_to_judge = 0;
    [[nodiscard]] uint64_t net_weight() const noexcept {
      return fulfilled_weight > missing_weight
                 ? fulfilled_weight - missing_weight
                 : 0;
    }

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

  /// Places already considered on this frame, to look a new one up fast.
  struct Place {
    size_t target_idx = 0;
    std::optional<size_t> variant_index;
    GameTick cursor_tick = 0;
    auto operator<=>(const Place &) const = default;
  };
  std::set<Place> places_;
  /// Per target: the one the order writes after it (`targets_.size()`: none).
  std::vector<size_t> next_target_;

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
  /// Among several pieces that fit equally, the index of the one with more
  /// priority (then the first of the catalog), if its position is a single
  /// one. The others go to `rivals`.
  [[nodiscard]] std::optional<size_t>
  break_tie(size_t best_idx, std::vector<RivalSeed> &rivals) const;
  void trace_search(uint32_t frame, AudioTraceVerdict verdict,
                    std::string_view code,
                    std::optional<size_t> chosen = std::nullopt);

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
