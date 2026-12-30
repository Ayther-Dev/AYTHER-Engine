#pragma once

#include "audio_recognition/candidate_filter.hpp"
#include "audio_recognition/completeness.hpp"
#include "audio_recognition/trace.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace ayther::audio_recognition {

struct OpeningResult {
  bool decided = false;
  bool is_restart = false;
  bool decided_by_priority = false;
  std::string piece_id;
  LaneKind lane = LaneKind::main_music;
  GameTick anchor_tick = 0;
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
  [[nodiscard]] OpeningResult
  process_frame(uint32_t frame, GameTick frame_tick,
                const std::vector<NoteEvent> &events,
                const std::string &active_main_piece_id = {});

  void reset();

  /// Drops the pending windows of `piece_id`: the piece was just opened by
  /// another path (late entry, resumption), and the openings it had already
  /// heard belong to that same pass, not to a new start of the piece.
  void discard_windows_of(const std::string &piece_id);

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
    bool stale_traced = false; ///< diagnosis only
  };

  [[nodiscard]] CandidateScore score_of(const PendingWindow &w) const;
  [[nodiscard]] bool is_stale(const PendingWindow &w,
                              GameTick frame_tick) const;
  void trace_near_misses(uint32_t frame, const std::vector<NoteEvent> &events,
                         const std::string &active_main_piece_id);
  void trace_stale(uint32_t frame, GameTick frame_tick);
  void trace_competition(uint32_t frame, GameTick frame_tick,
                         AudioTraceVerdict verdict, std::string_view code);

  const Catalog &catalog_;
  CandidateFilter filter_;
  GameTick tolerance_ticks_ = 2;
  std::vector<PendingWindow> windows_;

  // Diagnosis only: nothing below takes part in a decision.
  TraceSink *trace_ = nullptr;
  std::string_view last_wait_code_;
  /// (piece, signature, pitch) already reported as a different note.
  std::set<std::tuple<size_t, uint64_t, uint8_t>> near_miss_seen_;
};

} // namespace ayther::audio_recognition
