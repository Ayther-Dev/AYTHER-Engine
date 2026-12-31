#include "audio_recognition/rivals.hpp"

#include "audio_recognition/note_match.hpp"
#include "audio_recognition/tempo.hpp"

#include <algorithm>

namespace ayther::audio_recognition {

namespace {

/// How long a channel counts as taken by a sound no follower expects.
constexpr GameTick kTakenTicks = 60;
/// A rival this many errors behind the chosen piece is not playing.
constexpr uint32_t kDropErrors = 4;
/// A note is still held when its score ends it at least this much later: less
/// is how the same note may end in two passes.
constexpr GameTick kHeldTicks = 8;

} // namespace

AudioTraceRecord trace_correction(const uint32_t frame, const RivalSwitch &to,
                                  const std::string &replaced) {
  AudioTraceRecord r;
  r.frame = frame;
  r.stage = AudioTraceStage::tracking;
  r.verdict = AudioTraceVerdict::selected;
  r.code = "TRACE_RIVAL_CONFIRMED";
  r.lane = static_cast<uint8_t>(LaneKind::main_music);
  r.piece_id = to.piece_id;
  r.rival_id = replaced;
  r.score_tick = to.cursor_tick;
  if (to.note.has_value()) {
    r.has_note = true;
    r.note = trace_note(*to.note);
  }
  return r;
}

GameTick score_cursor(const CatalogScore &score, const GameTick anchor_tick,
                      const GameTick frame_tick, const uint32_t session_fps_num,
                      const uint32_t session_fps_den) noexcept {
  if (score.notes.empty())
    return 0;
  const GameTick elapsed =
      (frame_tick > anchor_tick ? frame_tick - anchor_tick : GameTick{0}) + 1;
  uint64_t num = 1;
  uint64_t den = 1;
  if (score.capture_fps_num > 0 && score.capture_fps_den > 0 &&
      session_fps_num > 0 && session_fps_den > 0) {
    num = static_cast<uint64_t>(score.capture_fps_num) * session_fps_den;
    den = static_cast<uint64_t>(score.capture_fps_den) * session_fps_num;
  }
  return score.notes.front().start_tick + (elapsed * num + den / 2) / den;
}

RivalMonitor::RivalMonitor(const Catalog &catalog,
                           const uint32_t session_fps_num,
                           const uint32_t session_fps_den,
                           const GameTick tolerance_ticks)
    : catalog_(catalog), session_fps_num_(session_fps_num),
      session_fps_den_(session_fps_den), tolerance_ticks_(tolerance_ticks) {}

void RivalMonitor::clear() {
  chosen_id_.clear();
  followers_.clear();
  taken_.clear();
  clock_ = 0;
}

void RivalMonitor::place(Follower &f, const GameTick cursor_tick) {
  const auto &notes = f.score->notes;
  f.cursor_tick = cursor_tick;
  f.cursor_frac_q32 = kQ32One / 2; // rounded, as the tracker
  // What sounded before is judged by whoever placed it here.
  f.settled = static_cast<size_t>(std::distance(
      notes.begin(), std::lower_bound(notes.begin(), notes.end(), cursor_tick,
                                      [](const ScoreNote &n, GameTick tick) {
                                        return n.start_tick < tick;
                                      })));
  f.heard.assign(notes.size(), false);
  std::fill(f.heard.begin(),
            f.heard.begin() + static_cast<std::ptrdiff_t>(f.settled), true);
}

std::optional<RivalMonitor::Follower>
RivalMonitor::follow(const RivalSeed &seed) const {
  const auto &pieces = catalog_.pieces();
  const auto it =
      std::find_if(pieces.begin(), pieces.end(), [&](const CatalogPiece &p) {
        return p.id == seed.piece_id;
      });
  if (it == pieces.end()) {
    return std::nullopt;
  }
  Follower f;
  f.piece_index = static_cast<size_t>(std::distance(pieces.begin(), it));
  f.score = catalog_.score_at(it->score_index);
  if (f.score == nullptr || f.score->notes.empty()) {
    return std::nullopt;
  }
  place(f, seed.cursor_tick);
  if (!seed.heard.empty()) {
    f.settled = 0;
    f.opening_notes = seed.heard.size();
    std::fill(f.heard.begin(), f.heard.end(), false);
    for (size_t i = 0; i < seed.heard.size() && i < f.heard.size(); ++i) {
      f.heard[i] = seed.heard[i];
    }
  }
  f.unexplained = seed.unexplained;
  return f;
}

void RivalMonitor::start(const RivalSeed &chosen,
                         const std::vector<RivalSeed> &rivals) {
  clear();
  if (rivals.empty()) {
    return;
  }
  auto leader = follow(chosen);
  if (!leader.has_value()) {
    return;
  }
  chosen_id_ = chosen.piece_id;
  followers_.push_back(std::move(*leader));
  for (const auto &r : rivals) {
    if (auto f = follow(r); f.has_value()) {
      followers_.push_back(std::move(*f));
    }
  }
}

void RivalMonitor::rebase(const GameTick cursor_tick) {
  if (followers_.empty()) {
    return;
  }
  const GameTick from = followers_.front().cursor_tick;
  for (auto &f : followers_) {
    const GameTick shifted = f.cursor_tick + cursor_tick; // unsigned: + first
    f.opening_notes = 0;
    place(f, shifted > from ? shifted - from : 0);
  }
}

void RivalMonitor::settle(Follower &f) const {
  const auto &notes = f.score->notes;
  while (f.settled < notes.size() &&
         notes[f.settled].start_tick + tolerance_ticks_ < f.cursor_tick) {
    const auto &n = notes[f.settled];
    if (!f.heard[f.settled]) {
      const auto t = taken_.find({n.chip, n.channel});
      f.started = f.started && f.settled >= f.opening_notes;
      if (t == taken_.end() || clock_ > t->second + kTakenTicks) {
        ++f.missed;
      }
    }
    ++f.settled;
  }
}

bool RivalMonitor::judge_note_end(const NoteEvent &ev) {
  std::vector<bool> holds(followers_.size(), false);
  bool ends_for_one = false;
  for (size_t i = 0; i < followers_.size(); ++i) {
    const Follower &f = followers_[i];
    const ScoreNote *sounding = nullptr;
    for (size_t n = 0; n < f.score->notes.size() &&
                       f.score->notes[n].start_tick <= f.cursor_tick;
         ++n) {
      const ScoreNote &note = f.score->notes[n];
      if (note.chip == ev.chip && note.channel == ev.channel && f.heard[n]) {
        sounding = &note;
      }
    }
    if (sounding == nullptr) {
      continue;
    }
    // An unknown end is the last tick there is: it says nothing.
    if (sounding->end_tick == UINT64_MAX) {
      return false;
    }
    holds[i] = sounding->end_tick >= f.cursor_tick + kHeldTicks;
    ends_for_one = ends_for_one ||
                   (sounding->end_tick <= f.cursor_tick + tolerance_ticks_ &&
                    f.cursor_tick <= sounding->end_tick + tolerance_ticks_ + 1);
  }
  if (!ends_for_one) {
    return false;
  }
  for (size_t i = 0; i < followers_.size(); ++i) {
    followers_[i].unexplained += holds[i] ? 1U : 0U;
  }
  return holds.front();
}

std::optional<RivalSwitch> RivalMonitor::concede() {
  size_t best = 0;
  for (size_t i = 1; i < followers_.size(); ++i) {
    if (followers_[i].started &&
        followers_[i].errors() < followers_[best].errors()) {
      best = i;
    }
  }
  if (best == 0) {
    return std::nullopt;
  }
  std::swap(followers_[0], followers_[best]);
  chosen_id_ = catalog_.pieces()[followers_[0].piece_index].id;
  return RivalSwitch{chosen_id_, followers_[0].cursor_tick, std::nullopt,
                     followers_[0].heard};
}

std::optional<RivalSwitch>
RivalMonitor::process_frame(const std::vector<NoteEvent> &events) {
  if (!watching()) {
    return std::nullopt;
  }
  ++clock_;
  std::optional<NoteEvent> telling;
  std::vector<bool> explains(followers_.size(), false);
  for (const auto &ev : events) {
    if (ev.kind != NoteEventKind::note_off) {
      continue;
    }
    // Cut short by another note, it did not end by itself.
    const bool cut =
        std::any_of(events.begin(), events.end(), [&](const NoteEvent &o) {
          return o.kind == NoteEventKind::note_on && o.chip == ev.chip &&
                 o.channel == ev.channel;
        });
    if (!cut && judge_note_end(ev)) {
      telling = ev;
    }
  }
  for (const auto &ev : events) {
    if (ev.kind != NoteEventKind::note_on || !ev.trusted) {
      continue;
    }
    bool any = false;
    for (size_t i = 0; i < followers_.size(); ++i) {
      auto &f = followers_[i];
      const auto &notes = f.score->notes;
      explains[i] = false;
      const GameTick low = f.cursor_tick > tolerance_ticks_
                               ? f.cursor_tick - tolerance_ticks_
                               : 0;
      for (auto it = std::lower_bound(notes.begin(), notes.end(), low,
                                      [](const ScoreNote &n, GameTick tick) {
                                        return n.start_tick < tick;
                                      });
           it != notes.end() &&
           it->start_tick <= f.cursor_tick + tolerance_ticks_;
           ++it) {
        if (match_note(*it, ev).matched) {
          explains[i] = true;
          const auto ni = static_cast<size_t>(std::distance(notes.begin(), it));
          if (!f.heard[ni]) {
            f.heard[ni] = true;
            break; // a repeated note takes its own place
          }
        }
      }
      any = any || explains[i];
    }
    if (!any) {
      taken_[{ev.chip, ev.channel}] = clock_;
      continue;
    }
    for (size_t i = 0; i < followers_.size(); ++i) {
      if (!explains[i]) {
        ++followers_[i].unexplained;
        if (i == 0) {
          telling = ev;
        }
      }
    }
  }
  for (auto &f : followers_) {
    settle(f);
  }

  // One note that only the rival expects is enough: it was heard. Notes that
  // did not come say less, so they need to be two.
  const auto &pieces = catalog_.pieces();
  const Follower &chosen = followers_.front();
  size_t best = 0;
  for (size_t i = 1; i < followers_.size(); ++i) {
    const Follower &f = followers_[i];
    const bool ahead = f.started && f.errors() < chosen.errors() &&
                       (f.unexplained < chosen.unexplained ||
                        f.errors() + 2 <= chosen.errors());
    if (!ahead) {
      continue;
    }
    if (best == 0 || f.errors() < followers_[best].errors() ||
        (f.errors() == followers_[best].errors() &&
         pieces[f.piece_index].priority >
             pieces[followers_[best].piece_index].priority)) {
      best = i;
    }
  }
  std::optional<RivalSwitch> out;
  if (best != 0) {
    std::swap(followers_[0], followers_[best]);
    chosen_id_ = pieces[followers_[0].piece_index].id;
    out = RivalSwitch{chosen_id_, followers_[0].cursor_tick, telling,
                      followers_[0].heard};
  }

  const uint32_t limit = followers_.front().errors() + kDropErrors;
  followers_.erase(std::remove_if(followers_.begin() + 1, followers_.end(),
                                  [&](const Follower &f) {
                                    return !f.started || f.errors() >= limit;
                                  }),
                   followers_.end());

  for (auto &f : followers_) {
    uint64_t step_q32 = kQ32One;
    if (f.score->capture_fps_num > 0 && f.score->capture_fps_den > 0 &&
        session_fps_num_ > 0 && session_fps_den_ > 0) {
      step_q32 = q32_ratio(
          static_cast<uint64_t>(f.score->capture_fps_num) * session_fps_den_,
          static_cast<uint64_t>(f.score->capture_fps_den) * session_fps_num_);
    }
    f.cursor_frac_q32 += step_q32;
    f.cursor_tick += f.cursor_frac_q32 >> 32;
    f.cursor_frac_q32 &= kQ32One - 1ULL;
  }
  return out;
}

} // namespace ayther::audio_recognition
