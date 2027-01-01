#include "audio_recognition/opening.hpp"
#include "audio_recognition/note_match.hpp"

#include <algorithm>
#include <unordered_set>

namespace ayther::audio_recognition {

namespace {

/// Notes that make the opening: the first 4. When those 4 start together, the
/// rest of that chord and the next instant too: an opening needs 2 instants to
/// decide, and two pieces may differ only in a late note of the chord.
uint32_t count_opening_notes(const CatalogScore &score) {
  const auto &notes = score.notes;
  const size_t n = std::min<size_t>(notes.size(), 4u);
  if (n < 4 || notes[3].start_tick != notes[0].start_tick) {
    return static_cast<uint32_t>(n);
  }
  size_t end = n;
  while (end < notes.size() && notes[end].start_tick == notes[0].start_tick) {
    ++end;
  }
  if (end == notes.size()) {
    return static_cast<uint32_t>(end); // a single chord: there is no more
  }
  const GameTick next = notes[end].start_tick;
  while (end < notes.size() && notes[end].start_tick == next) {
    ++end;
  }
  return static_cast<uint32_t>(end);
}

/// Ahead by what was heard. When only the author's priority separates two
/// pieces, the notes that follow may still tell them apart.
bool ahead_by_notes(const CandidateScore &a, const CandidateScore &b) {
  const RankResult r = rank_candidates(a, b);
  return r.order > 0 && (r.criterion == RankCriterion::completeness ||
                         r.criterion == RankCriterion::fulfilled_weight);
}

} // namespace

OpeningRecognizer::OpeningRecognizer(const Catalog &catalog,
                                     const GameTick tolerance_ticks)
    : catalog_(catalog), filter_(CandidateFilter::build(catalog)),
      tolerance_ticks_(tolerance_ticks) {}

void OpeningRecognizer::set_order(const OrderTracker *order) {
  order_ = order;
  turns_.clear();
  if (order == nullptr) {
    return;
  }
  const auto &pieces = catalog_.pieces();
  std::vector<Turn> turns(pieces.size());
  bool any = false;
  for (size_t i = 0; i < pieces.size(); ++i) {
    turns[i].lane = order->lane_of(pieces[i].id);
    any = any || turns[i].lane != OrderTracker::kNone;
  }
  if (!any) {
    return;
  }
  for (size_t i = 0; i < pieces.size(); ++i) {
    for (size_t j = 0; j < pieces.size(); ++j) {
      if (order->same_piece(turns[i].lane, turns[j].lane)) {
        turns[i].priority = std::max(turns[i].priority, pieces[j].priority);
      }
    }
  }
  turns_ = std::move(turns);
}

void OpeningRecognizer::reset() {
  windows_.clear();
  sounding_.clear();
  distrusted_.clear();
  last_note_tick_ = 0;
  last_wait_code_ = {};
  near_miss_seen_.clear();
}

CandidateScore OpeningRecognizer::score_of(const PendingWindow &w,
                                           const GameTick frame_tick) const {
  const auto &piece = catalog_.pieces()[w.piece_index];
  CandidateScore cs;
  cs.lane = piece.lane;
  cs.fulfilled_weight = w.fulfilled_weight;
  cs.total_weight = w.total_weight;
  if (const CatalogScore *score = catalog_.score_at(piece.score_index);
      score != nullptr) {
    const GameTick elapsed =
        frame_tick > w.anchor_tick ? frame_tick - w.anchor_tick : 0;
    const GameTick base = score->notes.front().start_tick;
    cs.total_weight = 0;
    for (uint32_t i = 0; i < w.opening_note_count; ++i) {
      if (w.note_matched[i] || (!w.note_covered[i] &&
                                score->notes[i].start_tick - base <= elapsed)) {
        cs.total_weight += specificity_weight(score->notes[i].match_rule);
      }
    }
  }
  cs.fulfilled_notes = w.fulfilled_notes;
  cs.distinct_instants = w.distinct_instants;
  cs.lead_instants = w.lead_instants;
  cs.priority = piece.priority;
  if (!turns_.empty()) {
    const Turn &turn = turns_[w.piece_index];
    cs.expected_next = order_->expects(turn.lane, piece.id);
    cs.turns_priority = turn.priority;
  }
  return cs;
}

bool OpeningRecognizer::is_complete_so_far(const PendingWindow &w,
                                           const GameTick frame_tick) const {
  const CatalogScore *score =
      catalog_.score_at(catalog_.pieces()[w.piece_index].score_index);
  if (score == nullptr || w.fulfilled_notes == 0) {
    return false;
  }
  const GameTick elapsed =
      frame_tick > w.anchor_tick ? frame_tick - w.anchor_tick : 0;
  const GameTick base = score->notes.front().start_tick;
  for (uint32_t i = 0; i < w.opening_note_count; ++i) {
    if (!w.note_matched[i] && !w.note_covered[i] &&
        score->notes[i].start_tick - base <= elapsed) {
      return false;
    }
  }
  return true;
}

bool OpeningRecognizer::is_alone(const PendingWindow &w,
                                 const std::vector<NoteEvent> &events) const {
  const CatalogScore *score =
      catalog_.score_at(catalog_.pieces()[w.piece_index].score_index);
  if (score == nullptr) {
    return false;
  }
  uint32_t started = 0;
  for (const auto &ev : events) {
    started += ev.kind == NoteEventKind::note_on ? 1u : 0u;
  }
  if (started > w.matched_this_frame) {
    return false;
  }
  return std::all_of(sounding_.begin(), sounding_.end(), [&](const auto &ch) {
    for (uint32_t i = 0; i < w.opening_note_count; ++i) {
      if (w.note_matched[i] && score->notes[i].chip == ch.first &&
          score->notes[i].channel == ch.second) {
        return true;
      }
    }
    return false;
  });
}

bool OpeningRecognizer::is_held(const PendingWindow &w,
                                const std::string &active_main_piece_id) const {
  return !active_main_piece_id.empty() && !w.unexplained;
}

bool OpeningRecognizer::is_inside_followed(
    const PendingWindow &w, const std::string &active_main_piece_id,
    const ScoreTracker *followed) const {
  if (followed == nullptr || order_ == nullptr || followed->is_provisional() ||
      followed->all_notes_due()) {
    return false;
  }
  const std::string &id = catalog_.pieces()[w.piece_index].id;
  return id != active_main_piece_id && order_->is_later_section(id) &&
         order_->lane_of(id) == order_->lane_of(active_main_piece_id);
}

bool OpeningRecognizer::is_inside_copy(
    const PendingWindow &w, const std::vector<PlayingCopy> &playing) const {
  const auto &piece = catalog_.pieces()[w.piece_index];
  const CatalogScore *score = catalog_.score_at(piece.score_index);
  if (score == nullptr || w.fulfilled_notes == 0) {
    return false;
  }
  const auto &notes = score->notes;
  const auto near = [&](const GameTick a, const GameTick b) {
    return (a >= b ? a - b : b - a) <= tolerance_ticks_;
  };
  return std::any_of(
      playing.begin(), playing.end(), [&](const PlayingCopy &copy) {
        if ((piece.id != copy.piece_id && piece.id != copy.sequence_id) ||
            w.anchor_tick < copy.first_note_tick) {
          return false;
        }
        const GameTick since = w.anchor_tick - copy.first_note_tick;
        for (uint32_t i = 0; i < w.opening_note_count; ++i) {
          const auto &heard = notes[i];
          if (w.note_matched[i] &&
              std::none_of(notes.begin(), notes.end(), [&](const ScoreNote &n) {
                return near(n.start_tick, heard.start_tick + since) &&
                       n.chip == heard.chip && n.channel == heard.channel &&
                       n.signature == heard.signature &&
                       n.instrument == heard.instrument;
              })) {
            return false;
          }
        }
        return true;
      });
}

bool OpeningRecognizer::waits_for_followed(
    const PendingWindow &w, const std::string &active_main_piece_id,
    const ScoreTracker *followed) const {
  const auto &piece = catalog_.pieces()[w.piece_index];
  if (followed == nullptr || active_main_piece_id.empty() ||
      piece.lane != LaneKind::main_music || followed->is_provisional()) {
    return false;
  }
  std::set<std::pair<uint8_t, uint8_t>> claimed;
  const CatalogScore *score = catalog_.score_at(piece.score_index);
  for (uint32_t i = 0; score != nullptr && i < w.opening_note_count; ++i) {
    if (w.note_matched[i]) {
      claimed.insert({score->notes[i].chip, score->notes[i].channel});
    }
  }
  return followed->holds_since(w.anchor_tick, w.last_matched_tick, claimed);
}

bool OpeningRecognizer::expects(const PendingWindow &w,
                                const NoteEvent &ev) const {
  const CatalogScore *score =
      catalog_.score_at(catalog_.pieces()[w.piece_index].score_index);
  if (score == nullptr) {
    return false;
  }
  const GameTick base = score->notes.front().start_tick;
  for (uint32_t i = 0; i < w.opening_note_count; ++i) {
    const GameTick at = w.anchor_tick + (score->notes[i].start_tick - base);
    if (!w.note_matched[i] &&
        (ev.tick >= at ? ev.tick - at : at - ev.tick) <= tolerance_ticks_ &&
        match_note(score->notes[i], ev).matched) {
      return true;
    }
  }
  return false;
}

bool OpeningRecognizer::is_stale(const PendingWindow &w,
                                 const GameTick frame_tick) const {
  const CatalogScore *score =
      catalog_.score_at(catalog_.pieces()[w.piece_index].score_index);
  if (score == nullptr || w.opening_note_count == 0 ||
      w.fulfilled_notes >= w.opening_note_count) {
    return false;
  }
  const GameTick span = score->notes[w.opening_note_count - 1].start_tick -
                        score->notes.front().start_tick;
  return frame_tick > w.anchor_tick + span + tolerance_ticks_;
}

void OpeningRecognizer::trace_near_misses(
    const uint32_t frame, const std::vector<NoteEvent> &events,
    const std::string &active_main_piece_id,
    const std::vector<bool> &explained) {
  for (size_t ei = 0; ei < events.size(); ++ei) {
    const auto &ev = events[ei];
    if (ev.kind != NoteEventKind::note_on || !ev.trusted ||
        (ei < explained.size() && explained[ei])) {
      continue;
    }
    for (const auto &miss : filter_.near_misses(catalog_, ev)) {
      const auto &piece = catalog_.pieces()[miss.piece_index];
      // The piece being followed, and one that already competes, play their
      // own instruments all the time.
      if (piece.id == active_main_piece_id ||
          std::any_of(windows_.begin(), windows_.end(),
                      [&](const PendingWindow &w) {
                        return w.piece_index == miss.piece_index;
                      }) ||
          !near_miss_seen_
               .insert({miss.piece_index, ev.signature, ev.initial_pitch})
               .second) {
        continue;
      }
      AudioTraceRecord r;
      r.frame = frame;
      r.stage = AudioTraceStage::opening;
      r.verdict = AudioTraceVerdict::rejected;
      r.code = "TRACE_OPENING_NOTE_DIFFERS";
      r.lane = static_cast<uint8_t>(piece.lane);
      r.piece_id = piece.id;
      r.has_note = true;
      r.note = trace_note(ev);
      r.has_expected = true;
      r.expected = trace_note(*miss.expected);
      trace_->push(std::move(r));
    }
  }
}

void OpeningRecognizer::trace_stale(const uint32_t frame,
                                    const GameTick frame_tick,
                                    const std::string &active_main) {
  for (auto &w : windows_) {
    if (w.stale_traced || is_held(w, active_main) || !is_stale(w, frame_tick)) {
      continue;
    }
    w.stale_traced = true;
    const auto &piece = catalog_.pieces()[w.piece_index];
    const CatalogScore *score = catalog_.score_at(piece.score_index);
    AudioTraceRecord r;
    r.frame = frame;
    r.stage = AudioTraceStage::opening;
    r.verdict = AudioTraceVerdict::rejected;
    r.code = "TRACE_OPENING_INCOMPLETE";
    r.lane = static_cast<uint8_t>(piece.lane);
    r.piece_id = piece.id;
    for (uint32_t i = 0; i < w.opening_note_count; ++i) {
      if (!w.note_matched[i]) {
        r.has_expected = true;
        r.expected = trace_note(score->notes[i]);
        r.score_tick = score->notes[i].start_tick;
        break;
      }
    }
    AudioTraceCandidate c;
    c.piece_id = piece.id;
    c.lane = r.lane;
    c.priority = piece.priority;
    c.expected_notes = w.opening_note_count;
    c.fulfilled_notes = w.fulfilled_notes;
    c.fulfilled_weight = w.fulfilled_weight;
    c.total_weight = w.total_weight;
    c.distinct_instants = w.distinct_instants;
    c.lead_instants = w.lead_instants;
    c.anchor_tick = w.anchor_tick;
    c.stale = true;
    r.candidates.push_back(std::move(c));
    r.candidate_count = static_cast<uint32_t>(windows_.size());
    trace_->push(std::move(r));
  }
}

void OpeningRecognizer::trace_competition(const uint32_t frame,
                                          const GameTick frame_tick,
                                          const AudioTraceVerdict verdict,
                                          const std::string_view code,
                                          const std::string &active_main) {
  std::vector<size_t> order;
  for (size_t i = 0; i < windows_.size(); ++i) {
    if (!is_held(windows_[i], active_main)) {
      order.push_back(i);
    }
  }
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    const int o = rank_candidates(score_of(windows_[a], frame_tick),
                                  score_of(windows_[b], frame_tick))
                      .order;
    return o != 0 ? o > 0 : windows_[a].piece_index < windows_[b].piece_index;
  });
  AudioTraceRecord r;
  r.frame = frame;
  r.stage = AudioTraceStage::opening;
  r.verdict = verdict;
  r.code = code;
  r.candidate_count = static_cast<uint32_t>(order.size());
  const CandidateScore leader = score_of(windows_[order.front()], frame_tick);
  for (size_t i = 0; i < order.size() && i < TraceSink::kMaxCandidates; ++i) {
    const auto &w = windows_[order[i]];
    const auto &piece = catalog_.pieces()[w.piece_index];
    AudioTraceCandidate c;
    c.piece_id = piece.id;
    c.lane = static_cast<uint8_t>(piece.lane);
    c.priority = piece.priority;
    c.expected_notes = w.opening_note_count;
    c.fulfilled_notes = w.fulfilled_notes;
    c.fulfilled_weight = w.fulfilled_weight;
    c.total_weight = score_of(w, frame_tick).total_weight;
    c.distinct_instants = w.distinct_instants;
    c.lead_instants = w.lead_instants;
    c.anchor_tick = w.anchor_tick;
    c.stale = is_stale(w, frame_tick);
    if (i > 0) {
      switch (rank_candidates(leader, score_of(w, frame_tick)).criterion) {
      case RankCriterion::none:
        c.code = "TRACE_LOST_TIE";
        break;
      case RankCriterion::completeness:
        c.code = "TRACE_LOST_COMPLETENESS";
        break;
      case RankCriterion::fulfilled_weight:
        c.code = "TRACE_LOST_WEIGHT";
        break;
      case RankCriterion::resume_window:
        c.code = "TRACE_LOST_RESUME_WINDOW";
        break;
      case RankCriterion::order:
        c.code = "TRACE_LOST_ORDER";
        break;
      case RankCriterion::priority:
        c.code = "TRACE_LOST_PRIORITY";
        break;
      case RankCriterion::piece_id:
        c.code = "TRACE_LOST_ID";
        break;
      }
    }
    r.candidates.push_back(std::move(c));
  }
  r.piece_id = r.candidates.front().piece_id;
  r.lane = r.candidates.front().lane;
  if (r.candidates.size() > 1) {
    r.rival_id = r.candidates[1].piece_id;
  }
  trace_->push(std::move(r));
}

void OpeningRecognizer::discard_windows_of(const std::string &piece_id) {
  const auto &pieces = catalog_.pieces();
  std::erase_if(windows_, [&](const PendingWindow &w) {
    return w.piece_index < pieces.size() &&
           pieces[w.piece_index].id == piece_id;
  });
}

void OpeningRecognizer::distrust_single_note(const std::string &piece_id) {
  distrusted_.insert(piece_id);
}

void OpeningRecognizer::discard_explained_windows() {
  std::erase_if(windows_, [&](const PendingWindow &w) {
    return w.fulfilled_notes > 0 && !w.unexplained;
  });
}

void OpeningRecognizer::restart_buried_windows(
    const std::vector<NoteEvent> &events) {
  std::erase_if(windows_, [&](const PendingWindow &w) {
    if (!w.buried) {
      return false;
    }
    const CatalogScore *score =
        catalog_.score_at(catalog_.pieces()[w.piece_index].score_index);
    const auto first_note = [&](const uint8_t chip, const uint8_t channel,
                                const NoteEvent *ev) {
      for (uint32_t i = 0; i < w.first_instant_notes; ++i) {
        const auto &n = score->notes[i];
        if (n.chip == chip && n.channel == channel &&
            (ev == nullptr || match_note(n, *ev).matched)) {
          return true;
        }
      }
      return false;
    };
    uint32_t started = 0;
    for (const auto &ev : events) {
      if (ev.kind != NoteEventKind::note_on) {
        continue;
      }
      if (!first_note(ev.chip, ev.channel, &ev)) {
        return false;
      }
      ++started;
    }
    return started == w.first_instant_notes &&
           std::all_of(sounding_.begin(), sounding_.end(), [&](const auto &c) {
             return first_note(c.first, c.second, nullptr);
           });
  });
}

OpeningResult OpeningRecognizer::process_frame(
    const uint32_t frame, const GameTick frame_tick,
    const std::vector<NoteEvent> &events,
    const std::string &active_main_piece_id, const std::vector<bool> &explained,
    const bool resume_pending, const ScoreTracker *followed,
    const std::vector<ChannelOccupation> &occupied,
    const std::vector<PlayingCopy> &playing) {
  OpeningResult result;
  bool progressed = false; // diagnosis only
  if (trace_ != nullptr) {
    trace_stale(frame, frame_tick, active_main_piece_id);
  }
  // An attempt whose time went by cannot be completed any more. Kept, it would
  // hold the piece's place and hide its real opening.
  std::erase_if(windows_, [&](const PendingWindow &w) {
    // One the followed piece explained to the end is not a start (RF-5.2).
    return is_stale(w, frame_tick) ||
           (w.runner_up && frame_tick > w.anchor_tick + tolerance_ticks_) ||
           (w.fulfilled_notes >= w.opening_note_count &&
            is_held(w, active_main_piece_id));
  });

  // The followed piece played on over a start that waited for it: it was not
  // one.
  constexpr uint32_t kFollowedInstants = 3;
  std::erase_if(windows_, [&](PendingWindow &w) {
    if (!w.deferred || followed == nullptr) {
      return false;
    }
    w.followed_instants +=
        followed->last_heard_frame_tick() == frame_tick ? 1u : 0u;
    return w.followed_instants >= kFollowedInstants;
  });

  for (auto &w : windows_) {
    w.matched_this_frame = 0;
  }
  constexpr GameTick kSilenceTicks = 60;
  if (!distrusted_.empty() && frame_tick > last_note_tick_ + kSilenceTicks) {
    distrusted_.clear();
  }
  for (const auto &ev : events) {
    if (ev.kind == NoteEventKind::note_on) {
      last_note_tick_ = frame_tick;
      sounding_.insert({ev.chip, ev.channel});
    } else if (ev.kind == NoteEventKind::note_off) {
      sounding_.erase({ev.chip, ev.channel});
    }
  }

  restart_buried_windows(events);

  // 1. Seed new candidate windows from note_on events via CandidateFilter.
  for (size_t ei = 0; ei < events.size(); ++ei) {
    const auto &ev = events[ei];
    if (ev.kind != NoteEventKind::note_on || !ev.trusted) {
      continue;
    }
    const FilterResult fres = filter_.query(catalog_, ev);
    for (uint8_t l = 0; l < 4; ++l) {
      if (fres.lane_exceeded[l]) {
        Decision ex;
        ex.frame = frame;
        ex.tick = frame_tick;
        ex.lane = static_cast<LaneKind>(l);
        ex.kind = DecisionKind::candidate_excess;
        ex.reason = DecisionReason::candidate_limit_128_exceeded;
        ex.candidate_count = static_cast<uint32_t>(kMaxCandidatesPerLane);
        result.excess_decisions.push_back(std::move(ex));
      }
    }

    // A note the followed piece does not expect may be a real start: an attempt
    // made only of notes it did expect gives up its place, unless this note
    // continues it.
    if (ei >= explained.size() || !explained[ei]) {
      std::erase_if(windows_, [&](const PendingWindow &w) {
        return w.anchor_tick != ev.tick && is_held(w, active_main_piece_id) &&
               std::find(fres.candidate_piece_indices.begin(),
                         fres.candidate_piece_indices.end(),
                         w.piece_index) != fres.candidate_piece_indices.end() &&
               !expects(w, ev);
      });
    }

    std::unordered_set<size_t> active_pieces;
    active_pieces.reserve(windows_.size() +
                          fres.candidate_piece_indices.size());
    for (const auto &w : windows_) {
      active_pieces.insert(w.piece_index);
    }
    for (const size_t pi : fres.candidate_piece_indices) {
      if (!active_pieces.insert(pi).second) {
        continue;
      }
      const auto &piece = catalog_.pieces()[pi];
      const CatalogScore *score = catalog_.score_at(piece.score_index);
      if (score == nullptr || score->notes.empty()) {
        continue;
      }
      const uint32_t opening_n = count_opening_notes(*score);
      uint64_t total_w = 0;
      for (uint32_t i = 0; i < opening_n; ++i) {
        total_w += specificity_weight(score->notes[i].match_rule);
      }
      PendingWindow w;
      w.piece_index = pi;
      w.anchor_tick = ev.tick;
      w.opening_note_count = opening_n;
      w.total_weight = total_w;
      w.note_matched.assign(opening_n, false);
      w.note_covered.assign(opening_n, false);
      while (w.first_instant_notes < opening_n &&
             score->notes[w.first_instant_notes].start_tick ==
                 score->notes.front().start_tick) {
        ++w.first_instant_notes;
      }
      windows_.push_back(std::move(w));
    }
  }

  if (trace_ != nullptr) {
    trace_near_misses(frame, events, active_main_piece_id, explained);
  }

  // 2. Match incoming trusted note_on events against active candidate windows.
  bool any_instant = false;
  for (size_t ei = 0; ei < events.size(); ++ei) {
    const auto &ev = events[ei];
    const bool expected = ei < explained.size() && explained[ei];
    if (ev.kind != NoteEventKind::note_on || !ev.trusted) {
      continue;
    }
    any_instant = true;
    for (auto &w : windows_) {
      w.foreign_notes += expected ? 0u : 1u; // until it claims it, below
      const auto &piece = catalog_.pieces()[w.piece_index];
      const CatalogScore *score = catalog_.score_at(piece.score_index);
      if (score == nullptr || score->notes.empty()) {
        continue;
      }
      const GameTick score_base = score->notes.front().start_tick;
      for (uint32_t i = 0; i < w.opening_note_count; ++i) {
        if (w.note_matched[i]) {
          continue;
        }
        const auto &exp = score->notes[i];
        const GameTick expected_tick =
            w.anchor_tick + (exp.start_tick - score_base);
        const GameTick diff = ev.tick >= expected_tick
                                  ? (ev.tick - expected_tick)
                                  : (expected_tick - ev.tick);
        if (diff > tolerance_ticks_) {
          continue;
        }
        const auto m = match_note(exp, ev);
        if (m.matched) {
          w.note_matched[i] = true;
          w.fulfilled_notes += 1;
          w.matched_this_frame += 1;
          w.fulfilled_weight += m.weight;
          w.unexplained = w.unexplained || !expected;
          w.unexplained_notes += expected ? 0u : 1u;
          w.foreign_notes -= expected ? 0u : 1u;
          progressed = progressed || !is_held(w, active_main_piece_id);
          if (w.fulfilled_notes == 1 || ev.tick != w.last_matched_tick) {
            w.distinct_instants += 1;
            w.last_matched_tick = ev.tick;
          }
          break;
        }
      }
    }
  }

  std::erase_if(windows_, [&](const PendingWindow &w) {
    return is_inside_copy(w, playing);
  });
  for (auto &w : windows_) {
    const CatalogScore *score =
        catalog_.score_at(catalog_.pieces()[w.piece_index].score_index);
    for (uint32_t i = 0; score != nullptr && i < w.opening_note_count; ++i) {
      const auto &n = score->notes[i];
      if (!w.note_matched[i] && !w.note_covered[i] &&
          w.anchor_tick + (n.start_tick - score->notes.front().start_tick) <=
              frame_tick) {
        w.note_covered[i] = std::any_of(
            occupied.begin(), occupied.end(), [&](const ChannelOccupation &o) {
              return o.chip == n.chip && o.channel == n.channel &&
                     o.since < w.anchor_tick;
            });
      }
    }
  }
  const auto whole_first_chord = [](const PendingWindow &w) {
    for (uint32_t i = 0; i < w.first_instant_notes; ++i) {
      if (!w.note_matched[i] && !w.note_covered[i]) {
        return false;
      }
    }
    return true;
  };

  for (auto &w : windows_) {
    if (w.anchor_tick == frame_tick) {
      w.buried = !is_alone(w, events);
    }
  }

  // 3. Rank candidates by completeness (A-3) in a single linear pass (top 2).
  // What the followed piece explains is not a start of anything (RF-5.2).
  size_t competing = 0;
  size_t best1_wi = SIZE_MAX;
  CandidateScore best1_cs{};
  size_t best2_wi = SIZE_MAX;
  CandidateScore best2_cs{};
  for (size_t wi = 0; wi < windows_.size(); ++wi) {
    auto &w = windows_[wi];
    if (is_held(w, active_main_piece_id)) {
      continue;
    }
    if (is_inside_followed(w, active_main_piece_id, followed)) {
      continue;
    }
    if (waits_for_followed(w, active_main_piece_id, followed)) {
      w.deferred = w.deferred || w.fulfilled_notes == w.opening_note_count ||
                   (w.unexplained_notes >= 2 && whole_first_chord(w));
      continue;
    }
    ++competing;
    CandidateScore cs = score_of(windows_[wi], frame_tick);
    // Equal in everything, priority included: the first one of the catalog.
    const auto before = [&](const CandidateScore &b, const size_t bi) {
      const int order = compare_completeness(cs, b);
      return order > 0 || (order == 0 &&
                           windows_[wi].piece_index < windows_[bi].piece_index);
    };
    if (best1_wi == SIZE_MAX || before(best1_cs, best1_wi)) {
      best2_wi = best1_wi;
      best2_cs = best1_cs;
      best1_wi = wi;
      best1_cs = cs;
    } else if (best2_wi == SIZE_MAX || before(best2_cs, best2_wi)) {
      best2_wi = wi;
      best2_cs = cs;
    }
  }
  if (competing == 0) {
    return result;
  }

  const size_t leader_wi = best1_wi;
  if (any_instant) {
    const bool strictly_ahead =
        best2_wi == SIZE_MAX || compare_completeness(best1_cs, best2_cs) > 0;
    for (size_t wi = 0; wi < windows_.size(); ++wi) {
      if (wi == leader_wi) {
        if (strictly_ahead) {
          windows_[wi].lead_instants += 1;
        }
      } else {
        windows_[wi].lead_instants = 0;
      }
    }
  }

  auto &leader_w = windows_[leader_wi];
  CandidateScore leader_score = best1_cs;
  leader_score.lead_instants = leader_w.lead_instants;

  const bool full_short_opening =
      leader_w.opening_note_count < 4 &&
      leader_w.fulfilled_notes == leader_w.opening_note_count;
  const bool unambiguous_single_instant =
      competing == 1 && leader_w.distinct_instants == 1 &&
      leader_w.fulfilled_notes >= 2 &&
      (active_main_piece_id.empty() ||
       active_main_piece_id != catalog_.pieces()[leader_w.piece_index].id);

  // At once (D-30): it is complete up to now and no other piece is better. A
  // note alone is also heard inside other music, so with something else
  // sounding it takes a second one, and to explain at least half of what
  // started since the first. Between main pieces that tie, priority
  // or the order decides and the others are watched (`rivals`); an effect or a
  // voice is played once and cannot be corrected, so it waits for the telling
  // note.
  const auto &leader_piece = catalog_.pieces()[leader_w.piece_index];
  const bool clear = best2_wi == SIZE_MAX || ahead_by_notes(best1_cs, best2_cs);
  const bool at_once = leader_w.matched_this_frame > 0 &&
                       leader_w.unexplained &&
                       is_complete_so_far(leader_w, frame_tick) &&
                       (clear || leader_piece.lane == LaneKind::main_music);
  const bool whole_chord =
      at_once && leader_w.unexplained_notes >= 2 &&
      whole_first_chord(leader_w) &&
      (leader_piece.lane != LaneKind::main_music ||
       leader_w.fulfilled_notes >= leader_w.foreign_notes) &&
      (leader_w.first_instant_notes >= 4 ||
       !distrusted_.contains(leader_piece.id));
  const bool alone = at_once && !leader_w.runner_up && !resume_pending &&
                     (leader_piece.lane == LaneKind::main_music ||
                      leader_piece.lane == LaneKind::secondary_music) &&
                     active_main_piece_id != leader_piece.id &&
                     !distrusted_.contains(leader_piece.id) &&
                     is_alone(leader_w, events);
  const bool by_evidence =
      !leader_w.runner_up &&
      (full_short_opening || unambiguous_single_instant ||
       has_required_margin(leader_score, leader_w.opening_note_count));

  const bool opens =
      by_evidence || whole_chord || alone ||
      (leader_w.deferred && is_complete_so_far(leader_w, frame_tick));

  if (opens) {
    const auto &piece = catalog_.pieces()[leader_w.piece_index];
    result.decided = true;
    result.is_restart =
        (!active_main_piece_id.empty() && active_main_piece_id == piece.id);
    result.decided_by_priority =
        (best2_wi != SIZE_MAX &&
         best1_cs.fulfilled_weight == best2_cs.fulfilled_weight &&
         best1_cs.total_weight == best2_cs.total_weight &&
         best1_cs.priority != best2_cs.priority &&
         rank_candidates(best1_cs, best2_cs).criterion != RankCriterion::order);
    result.piece_id = piece.id;
    result.lane = piece.lane;
    result.anchor_tick = leader_w.anchor_tick;
    // A chord of 4 notes is not part of anything else.
    result.provisional = !by_evidence && leader_w.first_instant_notes < 4;
    result.heard = leader_w.note_matched;
    if (piece.lane == LaneKind::main_music) {
      for (size_t wi = 0; wi < windows_.size(); ++wi) {
        const auto &w = windows_[wi];
        const auto &other = catalog_.pieces()[w.piece_index];
        if (wi != leader_wi && other.lane == LaneKind::main_music &&
            w.fulfilled_notes > 0 && !is_held(w, active_main_piece_id) &&
            (is_complete_so_far(w, frame_tick) ||
             frame_tick <= w.anchor_tick + tolerance_ticks_)) {
          result.rivals.push_back(
              {other.id, w.anchor_tick, w.note_matched,
               leader_w.fulfilled_notes > w.fulfilled_notes
                   ? leader_w.fulfilled_notes - w.fulfilled_notes
                   : 0u});
        }
      }
    }
    result.candidate_count = static_cast<uint32_t>(competing);
    if (trace_ != nullptr) {
      trace_competition(frame, frame_tick, AudioTraceVerdict::selected,
                        !clear               ? "TRACE_OPENING_TIE"
                        : full_short_opening ? "TRACE_OPENING_SHORT_COMPLETE"
                        : unambiguous_single_instant
                            ? "TRACE_OPENING_ONLY_CANDIDATE"
                        : by_evidence ? "TRACE_OPENING_MARGIN"
                                      : "TRACE_OPENING_COMPLETE",
                        active_main_piece_id);
      last_wait_code_ = {};
    }
    // A rival whose first chord still misses a note keeps its place for the
    // tolerance: that note may come a frame later than the others.
    const size_t won = leader_w.piece_index;
    std::erase_if(windows_, [&](PendingWindow &w) {
      const bool keep =
          !by_evidence && w.piece_index != won &&
          catalog_.pieces()[w.piece_index].lane != LaneKind::main_music &&
          w.first_instant_notes >= 4 &&
          w.fulfilled_notes < w.first_instant_notes &&
          frame_tick <= w.anchor_tick + tolerance_ticks_;
      w.runner_up = true;
      return !keep;
    });
  } else if (trace_ != nullptr) {
    // Why nothing opens yet. Reported when the competition moves or the
    // reason changes, not on every frame.
    const bool tied =
        best2_wi != SIZE_MAX && compare_completeness(best1_cs, best2_cs) == 0;
    const std::string_view code =
        tied ? "TRACE_WAIT_TIE"
        : !has_minimum_evidence(leader_score, leader_w.opening_note_count)
            ? "TRACE_WAIT_EVIDENCE"
            : "TRACE_WAIT_MARGIN";
    if (progressed || code != last_wait_code_) {
      trace_competition(frame, frame_tick, AudioTraceVerdict::waiting, code,
                        active_main_piece_id);
      last_wait_code_ = code;
    }
  }

  return result;
}

} // namespace ayther::audio_recognition
