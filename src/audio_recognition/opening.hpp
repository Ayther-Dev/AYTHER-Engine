#pragma once

#include "audio_recognition/candidate_filter.hpp"
#include "audio_recognition/completeness.hpp"
#include "audio_recognition/order.hpp"
#include "audio_recognition/trace.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ayther::audio_recognition {

struct OpeningResult {
  bool decided = false;
  bool is_restart = false;
  bool decided_by_priority = false;
  std::string piece_id;
  LaneKind lane = LaneKind::main_music;
  GameTick anchor_tick = 0;
  /// Opened at once with less than the minimum evidence: the tracker drops the
  /// piece at the first expected note that does not come.
  bool provisional = false;
  /// Other main pieces that fit the notes heard, or that may still fit them
  /// within the tolerance, and when their first note sounded. The chosen one
  /// is watched against them.
  struct Rival {
    std::string piece_id;
    GameTick anchor_tick = 0;
    std::vector<bool> heard;
    uint32_t unexplained = 0;
  };
  std::vector<Rival> rivals;
  std::vector<bool> heard; ///< the opening notes heard of the chosen one
  uint32_t candidate_count = 0;
  std::vector<Decision> excess_decisions;
};

/// Opening recognizer with +/-2 frame tolerance, full opening explanation,
/// completeness + margin selection, and self-restart detection (M-7,
/// RF-5.1..5.3).
class OpeningRecognizer {
public:
  OpeningRecognizer(const Catalog &catalog, GameTick tolerance_ticks = 2);

  /// Feeds one frame's note events and returns an opening/restart decision if
  /// a candidate wins by completeness + margin (or full opening).
  /// `explained`, parallel to `events`, marks the notes the followed main
  /// piece expected: an opening made only of them starts nothing (RF-5.2).
  /// `resume_pending`: a closed piece may be coming back with these notes, so
  /// a few of them alone are not the start of another one.
  [[nodiscard]] OpeningResult process_frame(
      uint32_t frame, GameTick frame_tick, const std::vector<NoteEvent> &events,
      const std::string &active_main_piece_id = {},
      const std::vector<bool> &explained = {}, bool resume_pending = false);

  void reset();

  /// Drops the pending windows of `piece_id`: the piece was just opened by
  /// another path (late entry, resumption), and the openings it had already
  /// heard belong to that same pass, not to a new start of the piece.
  void discard_windows_of(const std::string &piece_id);

  /// `piece_id` opened by a single note and it was not its start: until some
  /// music opens or the game falls silent, one note does not open it again.
  void distrust_single_note(const std::string &piece_id);
  void trust_single_notes() noexcept { distrusted_.clear(); }

  /// The followed main piece reached its end: the attempts made only of notes
  /// it expected were part of it, and do not count for what comes next.
  void discard_explained_windows();

  /// Where the music is in the author's order: it breaks ties (D-33).
  void set_order(const OrderTracker *order);

  /// Diagnosis: where the competition is explained (null: nowhere).
  void set_trace(TraceSink *trace) noexcept { trace_ = trace; }

private:
  struct PendingWindow {
    size_t piece_index = 0;
    GameTick anchor_tick = 0;
    uint32_t opening_note_count = 0;
    uint64_t total_weight = 0;
    uint64_t fulfilled_weight = 0;
    uint32_t fulfilled_notes = 0;
    uint32_t distinct_instants = 0;
    uint32_t lead_instants = 0;
    GameTick last_matched_tick = 0;
    std::vector<bool> note_matched;
    /// Some of its notes was not expected by the piece being followed.
    bool unexplained = false;
    uint32_t unexplained_notes = 0;
    /// Notes started since its first one that neither it nor the followed
    /// piece expects.
    uint32_t foreign_notes = 0;
    /// Notes that start together at the opening's first instant.
    uint32_t first_instant_notes = 0;
    uint32_t matched_this_frame = 0;
    /// Kept after a rival opened: it may only win with its whole first chord.
    bool runner_up = false;
    /// Something else was sounding when it began.
    bool buried = false;
    bool stale_traced = false; ///< diagnosis only
  };

  /// `total_weight` is what the piece expects up to `frame_tick` (D-30), not
  /// the whole opening: a piece that starts with one note is complete with it.
  [[nodiscard]] CandidateScore score_of(const PendingWindow &w,
                                        GameTick frame_tick) const;
  /// Every note it expects up to `frame_tick` was heard.
  [[nodiscard]] bool is_complete_so_far(const PendingWindow &w,
                                        GameTick frame_tick) const;
  /// Nothing sounds, nor starts now, that the opening of `w` does not explain.
  [[nodiscard]] bool is_alone(const PendingWindow &w,
                              const std::vector<NoteEvent> &events) const;
  /// Drops the attempts begun inside other music when one of their first notes
  /// is heard with nothing else sounding: that one is the start.
  void restart_buried_windows(const std::vector<NoteEvent> &events);
  /// It holds only notes the followed piece expected: it is remembered, in case
  /// the music leaves that piece, but it is not a candidate (RF-5.2, D-32).
  [[nodiscard]] bool is_held(const PendingWindow &w,
                             const std::string &active_main_piece_id) const;
  /// `ev` is one of its notes still to come, at its time.
  [[nodiscard]] bool expects(const PendingWindow &w, const NoteEvent &ev) const;
  [[nodiscard]] bool is_stale(const PendingWindow &w,
                              GameTick frame_tick) const;
  void trace_near_misses(uint32_t frame, const std::vector<NoteEvent> &events,
                         const std::string &active_main_piece_id,
                         const std::vector<bool> &explained);
  void trace_stale(uint32_t frame, GameTick frame_tick,
                   const std::string &active_main_piece_id);
  void trace_competition(uint32_t frame, GameTick frame_tick,
                         AudioTraceVerdict verdict, std::string_view code,
                         const std::string &active_main_piece_id);

  /// By piece of the catalog: its lane in the order, and the highest priority
  /// of the pieces of that order.
  struct Turn {
    size_t lane = OrderTracker::kNone;
    uint8_t priority = 0;
  };

  const Catalog &catalog_;
  const OrderTracker *order_ = nullptr;
  std::vector<Turn> turns_; ///< empty when no piece has an order
  CandidateFilter filter_;
  GameTick tolerance_ticks_ = 2;
  std::vector<PendingWindow> windows_;
  /// (chip, channel) with a note sounding.
  std::set<std::pair<uint8_t, uint8_t>> sounding_;
  std::set<std::string> distrusted_;
  GameTick last_note_tick_ = 0;

  // Diagnosis only: nothing below takes part in a decision.
  TraceSink *trace_ = nullptr;
  std::string_view last_wait_code_;
  /// (piece, signature, pitch) already reported as a different note.
  std::set<std::tuple<size_t, uint64_t, uint8_t>> near_miss_seen_;
};

} // namespace ayther::audio_recognition
