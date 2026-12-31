#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/lanes.hpp"
#include "audio_recognition/opening.hpp"
#include "audio_recognition/order.hpp"
#include "audio_recognition/rivals.hpp"
#include "audio_recognition/tempo.hpp"
#include "audio_recognition/trace.hpp"
#include "audio_recognition/tracker.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ayther::audio_recognition {

/// Two independent Sequences that share an instrument are one melody: only one
/// of them sounds at a time, unless the author's order says otherwise (see
/// `take_turns`).
[[nodiscard]] bool same_melody(const CatalogScore &a,
                               const CatalogScore &b) noexcept;

/// Recognizes and follows the independent Sequences of `main_music` (RF-1.9):
/// a melody over a loop, for example. They sound together with the main piece,
/// so they compete only with each other, and only for the notes the main piece
/// does not expect. Those of different lanes of an order do not compete at all:
/// they may start on the same frame (D-33).
class LayerRecognizer {
public:
  LayerRecognizer(const Catalog &catalog, uint32_t session_fps_num,
                  uint32_t session_fps_den, GameTick tolerance_ticks,
                  OrderTracker &order);

  void reset();
  void set_trace(TraceSink *trace) noexcept {
    for (auto &v : voices_) {
      v.opening->set_trace(trace);
    }
  }
  [[nodiscard]] bool empty() const noexcept { return voices_.empty(); }

  /// One frame. `explained`, parallel to `events`, marks the notes the main
  /// piece expects. Opens and closes the Sequences in `lanes`.
  void process_frame(uint32_t frame, GameTick frame_tick,
                     const std::vector<NoteEvent> &events,
                     std::vector<bool> explained,
                     const std::vector<ChannelOccupation> &occupied,
                     SessionTempoState &session_tempo, LaneRouter &lanes,
                     std::vector<Decision> &decisions, TraceSink *trace);

private:
  /// The Sequences that compete with each other: a lane of an order, or all
  /// the ones without it.
  struct Voice {
    /// Each one as a piece of one part. On the heap: the recognizer keeps a
    /// reference to it.
    std::unique_ptr<Catalog> catalog;
    std::unique_ptr<OpeningRecognizer> opening;
    /// Chip and channel of every note of its Sequences.
    std::set<std::pair<uint8_t, uint8_t>> channels;
  };

  struct Active {
    std::string id;
    size_t voice = 0;
    ScoreTracker tracker;
    RivalMonitor rivals;
  };

  /// Follows `id`, whose score is at `cursor_tick` on the next frame.
  void open(uint32_t frame, GameTick frame_tick, size_t voice,
            const std::string &id, GameTick cursor_tick, uint32_t fade_ms,
            bool provisional, RivalMonitor rivals, LaneRouter &lanes,
            std::vector<Decision> &decisions,
            const SessionTempoState &session_tempo);
  void close(uint32_t frame, GameTick frame_tick, const std::string &id,
             uint32_t fade_ms, LaneRouter &lanes,
             std::vector<Decision> &decisions);
  /// What nobody expects may be the start of a Sequence of `voice`.
  void look_for_start(uint32_t frame, GameTick frame_tick, size_t voice,
                      const std::vector<NoteEvent> &events,
                      const std::vector<bool> &explained,
                      const SessionTempoState &session_tempo, LaneRouter &lanes,
                      std::vector<Decision> &decisions);
  /// The Sequence at `index` was not the one playing: `to` takes its place.
  void change(uint32_t frame, GameTick frame_tick, size_t index,
              const RivalSwitch &to, LaneRouter &lanes,
              std::vector<Decision> &decisions,
              const SessionTempoState &session_tempo, TraceSink *trace);

  const Catalog &catalog_;
  uint32_t session_fps_num_ = 60;
  uint32_t session_fps_den_ = 1;
  GameTick tolerance_ticks_ = 2;
  OrderTracker &order_;
  std::vector<Voice> voices_;
  /// By pointer: a tracker keeps references, so it cannot be assigned.
  std::vector<std::unique_ptr<Active>> active_;
};

} // namespace ayther::audio_recognition
