#include "audio_recognition/tracker.hpp"

#include "audio_recognition/completeness.hpp"
#include "audio_recognition/note_match.hpp"

#include <algorithm>

namespace ayther::audio_recognition {

namespace {

constexpr GameTick kUnknownEndTick = UINT64_MAX;
/// A shorter delay is a shift or a slower tempo, judged by several notes
/// (RF-7.6, RF-7.11).
constexpr GameTick kStopTicks = 10;
/// `fits`: over this many notes, no more than a third may be missing.
constexpr size_t kJudgedNotes = 24;
constexpr size_t kLeastJudgedNotes = 8;

NoVariantPolicy resolve_no_variant(const Catalog &catalog,
                                   const CatalogPiece *piece,
                                   const CatalogSequence *seq) noexcept {
  if (seq != nullptr) {
    return seq->no_variant;
  }
  if (piece != nullptr) {
    const auto &seqs = catalog.sequences();
    for (const size_t si : piece->sequence_indices) {
      return seqs[si].no_variant;
    }
    return piece->no_variant;
  }
  return NoVariantPolicy::hd_unsynced;
}

std::vector<TempoVariant> resolve_variants(const Catalog &catalog,
                                           const CatalogPiece *piece,
                                           const CatalogSequence *seq) {
  if (seq != nullptr) {
    return seq->tempo_variants;
  }
  if (piece != nullptr) {
    const auto &seqs = catalog.sequences();
    for (const size_t si : piece->sequence_indices) {
      if (!seqs[si].tempo_variants.empty()) {
        return seqs[si].tempo_variants;
      }
    }
  }
  return {};
}

} // namespace

ScoreTracker::ScoreTracker(const Catalog &catalog, std::string piece_or_seq_id,
                           const bool is_piece,
                           const GameTick start_cursor_tick,
                           const uint32_t session_fps_num,
                           const uint32_t session_fps_den,
                           const GameTick tolerance_ticks,
                           const std::optional<uint64_t> session_hypothesis_q32)
    : catalog_(catalog), owner_id_(std::move(piece_or_seq_id)),
      is_piece_(is_piece),
      piece_(is_piece_ ? catalog_.find_piece(owner_id_) : nullptr),
      sequence_(is_piece_ ? nullptr : catalog_.find_sequence(owner_id_)),
      score_(piece_ != nullptr ? catalog_.find_score(piece_->score_id)
                               : (sequence_ != nullptr
                                      ? catalog_.find_score(sequence_->score_id)
                                      : nullptr)),
      session_fps_num_(session_fps_num), session_fps_den_(session_fps_den),
      tolerance_ticks_(tolerance_ticks), cursor_tick_(start_cursor_tick),
      tempo_(owner_id_, resolve_no_variant(catalog_, piece_, sequence_),
             resolve_variants(catalog_, piece_, sequence_), tolerance_ticks,
             session_hypothesis_q32) {
  if (score_ == nullptr) {
    active_ = false;
    return;
  }
  note_fulfilled_.assign(score_->notes.size(), false);
  note_excused_.assign(score_->notes.size(), false);
  note_judged_.assign(score_->notes.size(), false);
  last_heard_tick_ = start_cursor_tick;
  for (const auto &n : score_->notes) {
    const GameTick note_end = n.end_tick == kUnknownEndTick
                                  ? n.start_tick
                                  : std::max(n.start_tick, n.end_tick);
    max_score_tick_ = std::max(max_score_tick_, note_end);
    if (n.start_tick + tolerance_ticks_ < start_cursor_tick) {
      note_fulfilled_[static_cast<size_t>(&n - score_->notes.data())] = true;
    }
  }
  init_parts();
}

void ScoreTracker::mark_opening_heard() noexcept {
  if (score_ == nullptr) {
    return;
  }
  for (size_t ni = 0;
       ni < score_->notes.size() && score_->notes[ni].start_tick < cursor_tick_;
       ++ni) {
    note_fulfilled_[ni] = true;
  }
}

void ScoreTracker::init_parts() {
  if (piece_ == nullptr) {
    return;
  }
  parts_.reserve(piece_->parts.size());
  for (const auto &p : piece_->parts) {
    TrackedPartState st;
    st.part_id = p.id;
    st.fixed = p.fixed;
    st.active = p.fixed;
    parts_.push_back(st);
  }
}

std::vector<Decision>
ScoreTracker::enter_heard_parts(const uint32_t frame, const GameTick frame_tick,
                                const std::vector<bool> &heard,
                                const GameTick score_tick,
                                const uint32_t fade_ms) {
  std::vector<Decision> out;
  if (score_ == nullptr) {
    return out;
  }
  for (size_t ni = 0; ni < heard.size() && ni < note_fulfilled_.size(); ++ni) {
    note_fulfilled_[ni] = note_fulfilled_[ni] || heard[ni];
  }
  for (auto &part : parts_) {
    if (part.active) {
      continue;
    }
    std::optional<GameTick> last_heard;
    for (size_t ni = 0; ni < score_->notes.size(); ++ni) {
      const auto &sn = score_->notes[ni];
      if (sn.start_tick > score_tick + tolerance_ticks_) {
        break;
      }
      if (sn.part_id != part.part_id) {
        continue;
      }
      if (ni < heard.size() && heard[ni]) {
        part.active = true;
        last_heard = sn.start_tick;
      } else if (sn.start_tick <= score_tick && last_heard != sn.start_tick) {
        part.active = false; // one about to sound is not missing yet
      }
    }
    if (part.active) {
      out.push_back(part_entry(frame, frame_tick, part.part_id, score_tick));
      out.back().fade_ms = fade_ms;
    }
  }
  return out;
}

void ScoreTracker::leave_parts_ahead(const uint32_t frame,
                                     const GameTick frame_tick,
                                     std::vector<Decision> &out) {
  for (auto &part : parts_) {
    if (part.fixed || !part.active) {
      continue;
    }
    const auto first = std::find_if(
        score_->notes.begin(), score_->notes.end(),
        [&](const ScoreNote &n) { return n.part_id == part.part_id; });
    if (first == score_->notes.end() ||
        first->start_tick <= cursor_tick_ + tolerance_ticks_) {
      continue;
    }
    part.active = false;
    part.first_missing_tick.reset();
    out.push_back(part_entry(frame, frame_tick, part.part_id, cursor_tick_));
    out.back().kind = DecisionKind::close_part;
    out.back().fade_ms = 50;
  }
}

Decision ScoreTracker::part_entry(const uint32_t frame,
                                  const GameTick frame_tick,
                                  const uint32_t part_id,
                                  const GameTick score_tick) const {
  Decision d;
  d.frame = frame;
  d.tick = frame_tick;
  d.lane = piece_ != nullptr ? piece_->lane : LaneKind::main_music;
  d.piece_id = owner_id_;
  d.part_id = part_id;
  d.kind = DecisionKind::part_entry;
  d.score_tick = score_tick;
  return d;
}

std::optional<OccupationKind> ScoreTracker::channel_occupation(
    const uint8_t chip, const uint8_t channel,
    const std::vector<ChannelOccupation> &occupied) const noexcept {
  for (const auto &occ : occupied) {
    if (occ.chip == chip && occ.channel == channel) {
      return occ.kind;
    }
  }
  return std::nullopt;
}

void ScoreTracker::judge(const size_t note, const bool came) {
  if (note_judged_[note]) {
    return;
  }
  note_judged_[note] = true;
  recent_.push_back(came);
  if (recent_.size() > kJudgedNotes) {
    recent_.pop_front();
  }
}

bool ScoreTracker::fits() const noexcept {
  const auto missing =
      static_cast<size_t>(std::count(recent_.begin(), recent_.end(), false));
  return recent_.size() < kLeastJudgedNotes || missing * 3 <= recent_.size();
}

bool ScoreTracker::holds_since(
    const GameTick anchor_tick, const GameTick latest_tick,
    const std::set<std::pair<uint8_t, uint8_t>> &claimed) const {
  if (!active_ || score_ == nullptr || missed_ || !fits()) {
    return false;
  }
  return last_heard_frame_tick_ > anchor_tick ||
         last_heard_frame_tick_ >= latest_tick ||
         std::any_of(sounding_.begin(), sounding_.end(), [&](const auto &s) {
           return s.second > cursor_tick_ && !claimed.contains(s.first);
         });
}

std::optional<GameTick> ScoreTracker::position_after_stop(
    const GameTick frame_tick, const std::vector<NoteEvent> &events,
    const std::vector<ChannelOccupation> &occupied) const {
  if (!missed_ || cursor_tick_ < last_heard_tick_ + kStopTicks) {
    return std::nullopt;
  }
  const auto &notes = score_->notes;
  const auto exactly = [](const ScoreNote &n, const NoteEvent &ev) {
    const auto m = match_note(n, ev);
    return m.matched &&
           m.weight > specificity_weight(MatchRule::instrument_only);
  };
  const auto covered = [&](const ScoreNote &n) {
    return channel_occupation(n.chip, n.channel, occupied).has_value() ||
           std::any_of(
               unexpected_.begin(), unexpected_.end(), [&](const auto &u) {
                 return u.second.chip == n.chip &&
                        u.second.channel == n.channel && !exactly(n, u.second);
               });
  };
  const auto first = static_cast<size_t>(std::distance(
      notes.begin(),
      std::upper_bound(notes.begin(), notes.end(), last_heard_tick_,
                       [](const GameTick tick, const ScoreNote &n) {
                         return tick < n.start_tick;
                       })));
  // From the stop on: the first place that leaves nothing unheard behind.
  for (size_t ni = first;
       ni < notes.size() && notes[ni].start_tick + kStopTicks <= cursor_tick_;
       ++ni) {
    if (note_fulfilled_[ni]) {
      continue;
    }
    const bool now =
        std::any_of(events.begin(), events.end(), [&](const NoteEvent &ev) {
          return ev.kind == NoteEventKind::note_on && exactly(notes[ni], ev);
        });
    if (now) {
      return notes[ni].start_tick;
    }
    const bool heard =
        std::any_of(unexpected_.begin(), unexpected_.end(), [&](const auto &u) {
          return u.first < frame_tick && exactly(notes[ni], u.second);
        });
    // The notes of the same instant may come a frame apart.
    const GameTick at = notes[ni].start_tick;
    const bool chord = std::any_of(
        notes.begin() + static_cast<std::ptrdiff_t>(ni) + 1, notes.end(),
        [&](const ScoreNote &n) {
          return n.start_tick <= at + tolerance_ticks_ &&
                 std::any_of(events.begin(), events.end(),
                             [&](const NoteEvent &ev) {
                               return ev.kind == NoteEventKind::note_on &&
                                      exactly(n, ev);
                             });
        });
    if (!heard && !chord && !note_excused_[ni] && !covered(notes[ni])) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

void ScoreTracker::move_to(const GameTick score_tick) {
  cursor_tick_ = score_tick;
  for (size_t ni = 0; ni < score_->notes.size(); ++ni) {
    const GameTick at = score_->notes[ni].start_tick;
    note_fulfilled_[ni] = at + tolerance_ticks_ < score_tick;
    note_excused_[ni] = false;
    note_judged_[ni] = note_fulfilled_[ni];
  }
  first_missing_tick_.reset();
  unknown_excused_only_since_.reset();
  relocation_.reset();
  missed_ = false;
  // The segment the position is in (RF-7.7).
  current_segment_idx_ = 0;
  while (current_segment_idx_ + 1 < score_->segments.size() &&
         current_segment_idx_ < score_->segment_end_ticks.size() &&
         score_tick > score_->segment_end_ticks[current_segment_idx_]) {
    ++current_segment_idx_;
  }
}

const ScoreNote *ScoreTracker::last_missing_note() const noexcept {
  const ScoreNote *last = nullptr;
  if (score_ == nullptr) {
    return last;
  }
  for (size_t ni = 0; ni < score_->notes.size(); ++ni) {
    const auto &sn = score_->notes[ni];
    if (sn.start_tick + tolerance_ticks_ >= cursor_tick_) {
      break;
    }
    if (!note_fulfilled_[ni] && !note_excused_[ni]) {
      last = &sn;
    }
  }
  return last;
}

GameTick ScoreTracker::deviation_limit_ticks() const noexcept {
  if (session_fps_num_ == 0 || session_fps_den_ == 0) {
    return 15;
  }
  // 250 ms in session frames: ceil(0.25 * fps) = (250 * num + 999 * den) /
  // (1000 * den).
  const uint64_t num = 250ULL * session_fps_num_;
  const uint64_t den = 1000ULL * session_fps_den_;
  return std::max<GameTick>(1, (num + den - 1ULL) / den);
}

void ScoreTracker::advance_cursor_one_frame() noexcept {
  if (score_ == nullptr) {
    return;
  }
  // Advance cursor in capture ticks per session frame:
  // capture_fps / session_fps * (1 / tempo_ratio) when following measured
  // tempo, or 1 capture tick per frame when capture_fps == session_fps.
  uint64_t step_q32 = kQ32One;
  if (score_->capture_fps_num > 0 && score_->capture_fps_den > 0 &&
      session_fps_num_ > 0 && session_fps_den_ > 0) {
    const uint64_t num = static_cast<uint64_t>(score_->capture_fps_num) *
                         static_cast<uint64_t>(session_fps_den_);
    const uint64_t den = static_cast<uint64_t>(score_->capture_fps_den) *
                         static_cast<uint64_t>(session_fps_num_);
    step_q32 = q32_ratio(num, den);
  }
  cursor_frac_q32_ += step_q32;
  const uint64_t whole = cursor_frac_q32_ >> 32;
  cursor_frac_q32_ &= (kQ32One - 1ULL);
  cursor_tick_ += whole;
  if (relocation_.has_value()) {
    relocation_->target_cursor_tick += whole;
  }
}

TrackerStepResult ScoreTracker::process_frame(
    const uint32_t frame, const GameTick frame_tick,
    const std::vector<NoteEvent> &events,
    const std::vector<ChannelOccupation> &occupied_channels,
    SessionTempoState &session_tempo) {
  TrackerStepResult res;
  res.cursor_tick = cursor_tick_;
  res.tempo_mode = tempo_.mode();
  res.active_variant_index = tempo_.active_variant_index();
  if (!active_ || score_ == nullptr) {
    res.active = false;
    return res;
  }
  res.active = true;

  // 1. Check segment end / successors (RF-7.7) and non-looping end (RF-7.8).
  if (!score_->segments.empty() &&
      current_segment_idx_ < score_->segment_end_ticks.size()) {
    const GameTick seg_end = score_->segment_end_ticks[current_segment_idx_];
    if (cursor_tick_ > seg_end) {
      if (current_segment_idx_ + 1 < score_->segments.size()) {
        ++current_segment_idx_;
        Decision trans;
        trans.frame = frame;
        trans.tick = frame_tick;
        trans.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
        trans.piece_id = is_piece_ ? owner_id_ : std::string{};
        trans.sequence_id = is_piece_ ? std::string{} : owner_id_;
        trans.kind = DecisionKind::segment_transition;
        trans.score_tick = cursor_tick_;
        res.decisions.push_back(std::move(trans));
      } else if (score_->loop_region.has_value()) {
        cursor_tick_ = 0;
        std::fill(note_fulfilled_.begin(), note_fulfilled_.end(), false);
        std::fill(note_excused_.begin(), note_excused_.end(), false);
        std::fill(note_judged_.begin(), note_judged_.end(), false);
        last_heard_tick_ = 0;
        last_heard_frame_tick_ = frame_tick;
        sounding_.clear();
        current_segment_idx_ = 0;
        leave_parts_ahead(frame, frame_tick, res.decisions);
        Decision wrap;
        wrap.frame = frame;
        wrap.tick = frame_tick;
        wrap.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
        wrap.piece_id = is_piece_ ? owner_id_ : std::string{};
        wrap.sequence_id = is_piece_ ? std::string{} : owner_id_;
        wrap.kind = DecisionKind::loop_wrap;
        wrap.score_tick = cursor_tick_;
        res.decisions.push_back(std::move(wrap));
      } else {
        active_ = false;
        res.active = false;
        res.closed = true;
        res.end_of_score_tail = true;
        res.detention_tick = cursor_tick_;
        Decision done;
        done.frame = frame;
        done.tick = frame_tick;
        done.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
        done.piece_id = is_piece_ ? owner_id_ : std::string{};
        done.sequence_id = is_piece_ ? std::string{} : owner_id_;
        done.kind = DecisionKind::close_piece;
        done.score_tick = cursor_tick_;
        res.decisions.push_back(std::move(done));
        return res;
      }
    }
  } else if (!score_->loop_region.has_value() &&
             cursor_tick_ > max_score_tick_ &&
             cursor_tick_ - max_score_tick_ > tolerance_ticks_) {
    active_ = false;
    res.active = false;
    res.closed = true;
    res.end_of_score_tail = true;
    res.detention_tick = cursor_tick_;
    Decision done;
    done.frame = frame;
    done.tick = frame_tick;
    done.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
    done.piece_id = is_piece_ ? owner_id_ : std::string{};
    done.sequence_id = is_piece_ ? std::string{} : owner_id_;
    done.kind = DecisionKind::close_piece;
    done.score_tick = cursor_tick_;
    res.decisions.push_back(std::move(done));
    return res;
  }

  if (!started_) {
    started_ = true;
    last_heard_frame_tick_ = frame_tick;
  }
  if (const auto at =
          position_after_stop(frame_tick, events, occupied_channels);
      at.has_value() && tempo_.allows_relocation()) {
    move_to(*at);
    // What was late because of the stop was not missing.
    while (!recent_.empty() && !recent_.back()) {
      recent_.pop_back();
    }
    tempo_.forget_instants();
    leave_parts_ahead(frame, frame_tick, res.decisions);
    Decision rel;
    rel.frame = frame;
    rel.tick = frame_tick;
    rel.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
    rel.piece_id = is_piece_ ? owner_id_ : std::string{};
    rel.sequence_id = is_piece_ ? std::string{} : owner_id_;
    rel.kind = DecisionKind::relocate;
    rel.fade_ms = 50;
    rel.score_tick = cursor_tick_;
    res.decisions.push_back(std::move(rel));
  }

  // 2. Match incoming events against expected notes around `cursor_tick_`
  // (±tolerance_ticks_).
  uint64_t matched_weight_at_cursor = 0;
  bool any_matched_at_cursor = false;
  std::optional<GameTick> matched_score_tick;
  std::vector<bool> part_matched(parts_.size(), false);
  std::vector<NoteEvent> unmatched_events;

  const GameTick min_tick =
      cursor_tick_ > tolerance_ticks_ ? cursor_tick_ - tolerance_ticks_ : 0;
  const GameTick max_tick = cursor_tick_ + tolerance_ticks_;
  const auto it_begin =
      std::lower_bound(score_->notes.begin(), score_->notes.end(), min_tick,
                       [](const ScoreNote &sn, const GameTick tick) {
                         return sn.start_tick < tick;
                       });
  const size_t start_ni =
      static_cast<size_t>(std::distance(score_->notes.begin(), it_begin));

  res.explained.assign(events.size(), false);
  for (size_t ei = 0; ei < events.size(); ++ei) {
    if (events[ei].kind != NoteEventKind::note_on) {
      continue;
    }
    // Apart from the matching below: there, each note is heard only once.
    for (size_t ni = start_ni;
         ni < score_->notes.size() && score_->notes[ni].start_tick <= max_tick;
         ++ni) {
      const auto m = match_note(score_->notes[ni], events[ei]);
      if (m.matched &&
          m.weight > specificity_weight(MatchRule::instrument_only)) {
        res.explained[ei] = true;
        break;
      }
    }
  }

  for (const auto &ev : events) {
    // The end of a note carries its signature, but it is not that note again.
    if (ev.kind != NoteEventKind::note_on) {
      if (ev.kind == NoteEventKind::note_off) {
        sounding_.erase({ev.chip, ev.channel});
      }
      continue;
    }
    sounding_.erase({ev.chip, ev.channel});
    bool matched_this_event = false;
    for (size_t ni = start_ni; ni < score_->notes.size(); ++ni) {
      const auto &sn = score_->notes[ni];
      if (sn.start_tick > max_tick) {
        break;
      }
      if (note_fulfilled_[ni]) {
        continue;
      }
      const auto m = match_note(sn, ev);
      if (m.matched) {
        note_fulfilled_[ni] = true;
        judge(ni, true);
        matched_this_event = true;
        any_matched_at_cursor = true;
        matched_weight_at_cursor += m.weight;
        matched_score_tick = sn.start_tick;
        if (sn.end_tick != kUnknownEndTick) {
          sounding_[{ev.chip, ev.channel}] = sn.end_tick;
        }
        ++provisional_notes_;
        for (size_t pi = 0; pi < parts_.size(); ++pi) {
          if (parts_[pi].part_id == sn.part_id) {
            part_matched[pi] = true;
          }
        }
        break;
      }
    }
    if (!matched_this_event) {
      unmatched_events.push_back(ev);
      unexpected_.emplace_back(frame_tick, ev);
    }
  }
  if (any_matched_at_cursor) {
    last_heard_tick_ = *matched_score_tick;
    last_heard_frame_tick_ = frame_tick;
    missed_ = false;
    std::erase_if(unexpected_, [&](const auto &u) {
      return u.first + kStopTicks < frame_tick;
    });
  }

  // Update TempoMonitor when a note instant matches at cursor, or when a
  // drifted note matches near cursor (so monotonic drift is observed).
  if (matched_score_tick.has_value()) {
    const auto tup =
        tempo_.observe_instant(*matched_score_tick, frame_tick, session_tempo);
    if (tup.changed) {
      Decision td;
      td.frame = frame;
      td.tick = frame_tick;
      td.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
      td.piece_id = is_piece_ ? owner_id_ : std::string{};
      td.sequence_id = is_piece_ ? std::string{} : owner_id_;
      td.kind = DecisionKind::tempo_variant_change;
      td.fade_ms = tup.crossfade_ms;
      td.tempo_mode = tup.mode;
      td.variant_index =
          tup.variant_index ? static_cast<int32_t>(*tup.variant_index) : -1;
      td.score_tick = cursor_tick_;
      res.decisions.push_back(std::move(td));
    }
    res.tempo_mode = tempo_.mode();
    res.active_variant_index = tempo_.active_variant_index();
  }

  // 3. A dynamic part that is out enters on its note (RF-5.5, RF-7.12).
  for (size_t pi = 0; pi < parts_.size(); ++pi) {
    if (!parts_[pi].active && part_matched[pi]) {
      parts_[pi].active = true;
      parts_[pi].first_missing_tick.reset();
      for (size_t ni = 0; ni < score_->notes.size(); ++ni) {
        if (score_->notes[ni].part_id == parts_[pi].part_id &&
            score_->notes[ni].start_tick + tolerance_ticks_ < cursor_tick_) {
          note_fulfilled_[ni] = true;
        }
      }
      res.decisions.push_back(
          part_entry(frame, frame_tick, parts_[pi].part_id, cursor_tick_));
    }
  }

  // 4. Evaluate expected notes, written rests, excused channels, and dynamic
  // part immediate close (RF-7.1..7.5, RF-7.12).
  bool any_expected_in_window = false;
  bool any_unexcused_missing_past_tolerance = false;
  bool any_fulfilled_active_span = false;
  bool all_expected_unknown_excused = true;
  bool any_expected_past_tolerance = false;

  for (size_t ni = 0; ni < score_->notes.size(); ++ni) {
    const auto &sn = score_->notes[ni];
    const bool in_onset_window =
        (sn.start_tick <= cursor_tick_ + tolerance_ticks_) &&
        (cursor_tick_ <= sn.start_tick + tolerance_ticks_);
    const bool due = sn.start_tick <= cursor_tick_ &&
                     cursor_tick_ <= sn.start_tick + tolerance_ticks_ + 1;
    if (due && !note_fulfilled_[ni] && !note_excused_[ni] &&
        channel_occupation(sn.chip, sn.channel, occupied_channels) ==
            OccupationKind::known_shorter) {
      note_excused_[ni] = true;
    }
    const bool past_tolerance =
        !note_fulfilled_[ni] && !note_excused_[ni] &&
        (sn.start_tick + tolerance_ticks_ < cursor_tick_);
    const bool active_span = sn.end_tick != kUnknownEndTick &&
                             (sn.start_tick <= cursor_tick_) &&
                             (cursor_tick_ <= sn.end_tick);

    if (active_span && note_fulfilled_[ni]) {
      any_fulfilled_active_span = true;
    }

    if (in_onset_window || active_span || past_tolerance) {
      any_expected_in_window = true;
    }

    if (past_tolerance) {
      any_expected_past_tolerance = true;
      const auto occ =
          channel_occupation(sn.chip, sn.channel, occupied_channels);
      if (occ == OccupationKind::known_shorter) {
        all_expected_unknown_excused = false;
      } else if (occ == OccupationKind::unknown_or_longer_or_untrusted) {
        // Excused only while other channels follow the score.
      } else {
        all_expected_unknown_excused = false;
        any_unexcused_missing_past_tolerance = true;
        missed_ = missed_ || sn.start_tick > last_heard_tick_;
        judge(ni, false);
      }
    }
  }

  const bool any_sounding_unexcused =
      any_matched_at_cursor || any_fulfilled_active_span;

  if (!any_expected_in_window) {
    res.in_written_rest = true;
    first_missing_tick_.reset();
    unknown_excused_only_since_.reset();
  } else {
    if (any_sounding_unexcused) {
      first_missing_tick_.reset();
      unknown_excused_only_since_.reset();
    } else {
      if (any_unexcused_missing_past_tolerance) {
        if (!first_missing_tick_.has_value()) {
          first_missing_tick_ = cursor_tick_;
        }
      }
      if (any_expected_past_tolerance && all_expected_unknown_excused) {
        if (!unknown_excused_only_since_.has_value()) {
          unknown_excused_only_since_ = cursor_tick_;
        }
      } else {
        unknown_excused_only_since_.reset();
      }
    }
  }

  // Dynamic parts: close immediately on same frame if sin_eventos while piece
  // keeps following the score (RF-7.12).
  if (any_sounding_unexcused) {
    for (auto &part : parts_) {
      if (part.fixed || !part.active) {
        continue;
      }
      bool part_missing_past_tol = false;
      for (size_t ni = 0; ni < score_->notes.size(); ++ni) {
        const auto &sn = score_->notes[ni];
        if (sn.part_id != part.part_id || note_fulfilled_[ni] ||
            note_excused_[ni]) {
          continue;
        }
        if (sn.start_tick + tolerance_ticks_ < cursor_tick_) {
          if (!channel_occupation(sn.chip, sn.channel, occupied_channels)
                   .has_value()) {
            part_missing_past_tol = true;
            break;
          }
        }
      }
      if (part_missing_past_tol) {
        part.active = false;
        Decision cp;
        cp.frame = frame;
        cp.tick = frame_tick;
        cp.lane = piece_ != nullptr ? piece_->lane : LaneKind::main_music;
        cp.piece_id = owner_id_;
        cp.part_id = part.part_id;
        cp.kind = DecisionKind::close_part;
        cp.fade_ms = 100;
        cp.score_tick = cursor_tick_;
        res.decisions.push_back(std::move(cp));
      }
    }
  }

  res.no_events = any_expected_past_tolerance && !any_sounding_unexcused &&
                  !res.in_written_rest;

  // 5. Check 250 ms deviation close (RF-7.4, RF-7.5).
  // The opening note counts too: 3 more make the minimum evidence.
  if (provisional_ && provisional_notes_ >= 3) {
    provisional_ = false;
  }
  const GameTick limit_ticks = provisional_ ? 0 : deviation_limit_ticks();
  const bool missing_expired =
      first_missing_tick_.has_value() &&
      (provisional_ || cursor_tick_ - *first_missing_tick_ > limit_ticks);
  const bool unknown_excused_expired =
      unknown_excused_only_since_.has_value() &&
      (cursor_tick_ - *unknown_excused_only_since_ > limit_ticks);

  if (missing_expired || unknown_excused_expired) {
    active_ = false;
    res.active = false;
    res.closed = true;
    res.detention_tick = last_heard_tick_;
    Decision close_d;
    close_d.frame = frame;
    close_d.tick = frame_tick;
    close_d.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
    close_d.piece_id = is_piece_ ? owner_id_ : std::string{};
    close_d.sequence_id = is_piece_ ? std::string{} : owner_id_;
    close_d.kind = DecisionKind::close_piece;
    close_d.fade_ms = 100;
    close_d.score_tick = cursor_tick_;
    res.decisions.push_back(std::move(close_d));
    return res;
  }

  // 6. Relocation competition (RF-7.6, A-7, regla 11) + tempo drift tracking.
  if (!unmatched_events.empty()) {
    std::optional<GameTick> best_alt_tick;
    uint64_t best_alt_weight = 0;
    for (const auto &ev : unmatched_events) {
      for (const auto &sn : score_->notes) {
        const auto m = match_note(sn, ev);
        if (!m.matched) {
          continue;
        }
        // The same note is written many times: the nearest one.
        const auto away = [&](const GameTick t) {
          return t > cursor_tick_ ? t - cursor_tick_ : cursor_tick_ - t;
        };
        if (!best_alt_tick.has_value() || m.weight > best_alt_weight ||
            (m.weight == best_alt_weight &&
             away(sn.start_tick) < away(*best_alt_tick))) {
          best_alt_tick = sn.start_tick;
          best_alt_weight = m.weight;
        }
      }
    }

    if (best_alt_tick.has_value()) {
      const auto tup =
          tempo_.observe_instant(*best_alt_tick, frame_tick, session_tempo);
      if (tup.changed) {
        Decision td;
        td.frame = frame;
        td.tick = frame_tick;
        td.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
        td.piece_id = is_piece_ ? owner_id_ : std::string{};
        td.sequence_id = is_piece_ ? std::string{} : owner_id_;
        td.kind = DecisionKind::tempo_variant_change;
        td.fade_ms = tup.crossfade_ms;
        td.tempo_mode = tup.mode;
        td.variant_index =
            tup.variant_index ? static_cast<int32_t>(*tup.variant_index) : -1;
        td.score_tick = cursor_tick_;
        res.decisions.push_back(std::move(td));
      }
      res.tempo_mode = tempo_.mode();
      res.active_variant_index = tempo_.active_variant_index();

      // While the rest of the music comes as written, it stays (RF-7.13).
      if (tempo_.allows_relocation() && missed_ &&
          best_alt_weight > matched_weight_at_cursor) {
        if (relocation_.has_value() &&
            (*best_alt_tick >= relocation_->target_cursor_tick
                 ? *best_alt_tick - relocation_->target_cursor_tick
                 : relocation_->target_cursor_tick - *best_alt_tick) <=
                tolerance_ticks_ + 2) {
          ++relocation_->consecutive_instants;
          relocation_->target_cursor_tick = *best_alt_tick;
          relocation_->candidate_weight += best_alt_weight;
        } else {
          relocation_ = RelocationCandidate{*best_alt_tick, 1, best_alt_weight,
                                            matched_weight_at_cursor};
        }

        if (relocation_->consecutive_instants >= 2) {
          move_to(relocation_->target_cursor_tick);
          for (size_t ni = 0; ni < score_->notes.size(); ++ni) {
            note_fulfilled_[ni] =
                (score_->notes[ni].start_tick <= cursor_tick_);
          }
          last_heard_tick_ = cursor_tick_;
          last_heard_frame_tick_ = frame_tick;
          unexpected_.clear();
          leave_parts_ahead(frame, frame_tick, res.decisions);

          Decision rel;
          rel.frame = frame;
          rel.tick = frame_tick;
          rel.lane = piece_ != nullptr ? piece_->lane : sequence_->lane;
          rel.piece_id = is_piece_ ? owner_id_ : std::string{};
          rel.sequence_id = is_piece_ ? std::string{} : owner_id_;
          rel.kind = DecisionKind::relocate;
          rel.fade_ms = 50;
          rel.score_tick = cursor_tick_;
          res.decisions.push_back(std::move(rel));
        }
      }
    }
  }

  advance_cursor_one_frame();
  res.cursor_tick = cursor_tick_;
  return res;
}

} // namespace ayther::audio_recognition
