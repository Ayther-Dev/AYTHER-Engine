#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/trace.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ayther::audio_recognition {

/// A music piece that fitted what was heard when another one was chosen, and
/// where it would be on the next frame.
struct RivalSeed {
  std::string piece_id;
  GameTick cursor_tick = 0;
  /// Which of its first notes were heard. Empty: it is placed inside its score
  /// and what comes before `cursor_tick` is not judged.
  std::vector<bool> heard;
  /// Notes already heard that only another candidate expected.
  uint32_t unexplained = 0;
};

struct RivalSwitch {
  std::string piece_id;
  /// Where the score of `piece_id` is on this frame.
  GameTick cursor_tick = 0;
  /// The note that only `piece_id` explains, when there is one.
  std::optional<NoteEvent> note;
  /// Which notes of its score were heard.
  std::vector<bool> heard;
};

/// Diagnosis: `to` takes the place of `replaced`, chosen in a tie.
[[nodiscard]] AudioTraceRecord trace_correction(uint32_t frame,
                                                const RivalSwitch &to,
                                                const std::string &replaced);

/// The score tick on the frame after `frame_tick` of a score whose first note
/// sounded at `anchor_tick`: the note sounded a whole frame after the piece's
/// tracker would have started, so it first runs on the next one.
[[nodiscard]] GameTick score_cursor(const CatalogScore &score,
                                    GameTick anchor_tick, GameTick frame_tick,
                                    uint32_t session_fps_num,
                                    uint32_t session_fps_den) noexcept;

/// Follows, next to the piece that plays, the pieces it tied with. The chosen
/// one won by priority, not by what was heard: as soon as the notes say that
/// another one is playing, that one takes its place.
class RivalMonitor {
public:
  RivalMonitor(const Catalog &catalog, uint32_t session_fps_num,
               uint32_t session_fps_den, GameTick tolerance_ticks);

  void start(const RivalSeed &chosen, const std::vector<RivalSeed> &rivals);
  void clear();
  [[nodiscard]] bool watching() const noexcept { return followers_.size() > 1; }
  [[nodiscard]] const std::string &chosen_id() const noexcept {
    return chosen_id_;
  }

  /// Where the chosen piece's score is on the next frame to process.
  [[nodiscard]] GameTick cursor_tick() const noexcept {
    return followers_.empty() ? 0 : followers_.front().cursor_tick;
  }

  /// The chosen piece jumped to `cursor_tick` (relocation, loop, resumption):
  /// every rival moves by the same amount.
  void rebase(GameTick cursor_tick);

  /// One frame of notes. Returns the rival to change to, which becomes the
  /// chosen one; the piece it replaces stays as a rival.
  [[nodiscard]] std::optional<RivalSwitch>
  process_frame(const std::vector<NoteEvent> &events);

  /// The chosen piece closes because its notes do not come: the rival that
  /// fits better, if any. Its cursor is the next frame's.
  [[nodiscard]] std::optional<RivalSwitch> concede();

private:
  struct Follower {
    size_t piece_index = 0;
    const CatalogScore *score = nullptr;
    GameTick cursor_tick = 0;
    uint64_t cursor_frac_q32 = 0;
    std::vector<bool> heard;
    /// Its opening: a note missing here means that it did not start, and a
    /// rival that did not start is dropped.
    size_t opening_notes = 0;
    bool started = true;
    size_t settled = 0;       ///< notes before this one are already judged
    uint32_t missed = 0;      ///< expected and not heard
    uint32_t unexplained = 0; ///< heard, and only another follower expected it
    [[nodiscard]] uint32_t errors() const noexcept {
      return missed + unexplained;
    }
  };

  [[nodiscard]] std::optional<Follower> follow(const RivalSeed &seed) const;
  static void place(Follower &f, GameTick cursor_tick);
  void settle(Follower &f) const;
  /// A note that ends when a follower expects it tells it apart from the ones
  /// that keep holding it. Returns whether it speaks against the chosen one.
  bool judge_note_end(const NoteEvent &ev);

  const Catalog &catalog_;
  uint32_t session_fps_num_ = 60;
  uint32_t session_fps_den_ = 1;
  GameTick tolerance_ticks_ = 2;
  std::string chosen_id_;
  std::vector<Follower> followers_; ///< the chosen one first
  GameTick clock_ = 0;
  /// When a note no follower expects last started on each channel: something
  /// else took it, so the notes missing there say nothing.
  std::map<std::pair<uint8_t, uint8_t>, GameTick> taken_;
};

} // namespace ayther::audio_recognition
