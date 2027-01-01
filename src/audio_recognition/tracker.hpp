#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/tempo.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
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
  GameTick since = 0; ///< frame tick at which it was taken
};

struct TrackedPartState {
  uint32_t part_id = 0;
  bool fixed = true;
  bool active = true; ///< a dynamic part starts out of the piece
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
  /// RF-5.2: for each event of the frame, whether the score expected that very
  /// note now. Another note of the same instrument does not count.
  std::vector<bool> explained;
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

  /// The notes before the start cursor made the piece open: they were heard,
  /// and are not missing.
  void mark_opening_heard() noexcept;
  /// The piece starts to be followed at `score_tick` with `heard` (by note of
  /// its score) already heard: the dynamic parts whose last note so far is
  /// among them enter with it. The others enter on their next note (RF-5.5).
  [[nodiscard]] std::vector<Decision>
  enter_heard_parts(uint32_t frame, GameTick frame_tick,
                    const std::vector<bool> &heard, GameTick score_tick,
                    uint32_t fade_ms);
  /// The piece opened with less than the minimum evidence: until it has it,
  /// the first expected note that does not come closes it.
  void set_provisional() noexcept { provisional_ = true; }
  [[nodiscard]] bool is_provisional() const noexcept { return provisional_; }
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
  /// Its window is open and some of it still sounds as written (RF-7.13): a
  /// note came since `anchor_tick`, or the last one the other start heard
  /// (`latest_tick`) was its own too, or one holds on a channel that is not
  /// among `claimed`, and none failed to come since. Notes that another sound
  /// covers do not count as failed.
  [[nodiscard]] bool
  holds_since(GameTick anchor_tick, GameTick latest_tick,
              const std::set<std::pair<uint8_t, uint8_t>> &claimed) const;
  /// It has no note left to start: only its end is missing.
  [[nodiscard]] bool all_notes_due() const noexcept {
    return score_ == nullptr || score_->notes.empty() ||
           cursor_tick_ > score_->notes.back().start_tick;
  }
  /// Of the last notes it had written on channels nothing covers, enough came.
  /// In the wrong place only some do, those that place shares with the real
  /// one.
  [[nodiscard]] bool fits() const noexcept;
  /// Frame tick of the last note that came on time.
  [[nodiscard]] GameTick last_heard_frame_tick() const noexcept {
    return last_heard_frame_tick_;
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
  /// The game stopped the music and it goes on from where it was (D-29): the
  /// score tick it is at, when a note of this frame says so. Everything written
  /// between the stop and that note was heard or was covered.
  [[nodiscard]] std::optional<GameTick>
  position_after_stop(GameTick frame_tick, const std::vector<NoteEvent> &events,
                      const std::vector<ChannelOccupation> &occupied) const;
  void move_to(GameTick score_tick);
  void init_parts();
  /// After a jump back in the score: a dynamic part whose first note is still
  /// ahead leaves until it, instead of sounding before its time (RF-5.5).
  void leave_parts_ahead(uint32_t frame, GameTick frame_tick,
                         std::vector<Decision> &out);
  [[nodiscard]] Decision part_entry(uint32_t frame, GameTick frame_tick,
                                    uint32_t part_id,
                                    GameTick score_tick) const;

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
  bool provisional_ = false;
  uint32_t provisional_notes_ = 0;
  GameTick cursor_tick_ = 0;
  /// Starts at half a tick, so the cursor rounds: at 59.92 against 60 fps the
  /// first steps of 0.999 would otherwise leave it one tick behind.
  uint64_t cursor_frac_q32_ = kQ32One / 2;
  GameTick max_score_tick_ = 0;
  size_t current_segment_idx_ = 0;

  std::optional<GameTick> first_missing_tick_;
  std::optional<GameTick> unknown_excused_only_since_;
  std::vector<bool> note_fulfilled_;
  /// Another sound had its channel when it was due: it is not missing (RF-7.5).
  std::vector<bool> note_excused_;
  /// Where the music was last heard as written, in the score and in the game.
  GameTick last_heard_tick_ = 0;
  GameTick last_heard_frame_tick_ = 0;
  bool started_ = false;
  /// An expected note did not come since then, on a channel nothing covers.
  bool missed_ = false;
  /// The last notes that were due and not covered: whether they came.
  std::deque<bool> recent_;
  std::vector<bool> note_judged_;
  void judge(size_t note, bool came);
  /// Notes started since then that the score did not expect.
  std::vector<std::pair<GameTick, NoteEvent>> unexpected_;
  /// Notes of the score that still sound, by (chip, channel): their end.
  std::map<std::pair<uint8_t, uint8_t>, GameTick> sounding_;
  std::vector<TrackedPartState> parts_;
  std::optional<RelocationCandidate> relocation_;
  TempoMonitor tempo_;
};

} // namespace ayther::audio_recognition
