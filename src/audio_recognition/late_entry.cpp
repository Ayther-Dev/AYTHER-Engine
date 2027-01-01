#include "audio_recognition/late_entry.hpp"

#include "audio_recognition/candidate_filter.hpp"
#include "audio_recognition/completeness.hpp"
#include "audio_recognition/note_match.hpp"
#include "audio_recognition/order.hpp"

#include <ayther/ayther_core_ffi.h>

#include <algorithm>
#include <tuple>

namespace ayther::audio_recognition {

namespace {

uint64_t ticks_to_samples(const GameTick ticks, const uint32_t sample_rate,
                          const uint32_t fps_num,
                          const uint32_t fps_den) noexcept {
  if (fps_num == 0 || fps_den == 0 || sample_rate == 0) {
    return 0;
  }
  const uint64_t num = ticks * static_cast<uint64_t>(sample_rate) *
                       static_cast<uint64_t>(fps_den);
  const uint64_t den = static_cast<uint64_t>(fps_num);
  return (num + den / 2) / den;
}

} // namespace

uint64_t compute_hd_sample_pos(
    const uint64_t entry_point_samples, const GameTick score_tick,
    const uint32_t sample_rate, const uint32_t capture_fps_num,
    const uint32_t capture_fps_den,
    const std::vector<CorrespondencePoint> &correspondence_points,
    const uint64_t loop_duration_samples) noexcept {
  uint64_t pos = 0;
  if (!correspondence_points.empty()) {
    const CorrespondencePoint *best = nullptr;
    for (const auto &pt : correspondence_points) {
      if (pt.score_tick <= score_tick &&
          (best == nullptr || pt.score_tick > best->score_tick)) {
        best = &pt;
      }
    }
    if (best != nullptr) {
      pos = best->hd_sample_pos +
            ticks_to_samples(score_tick - best->score_tick, sample_rate,
                             capture_fps_num, capture_fps_den);
    } else {
      pos = entry_point_samples + ticks_to_samples(score_tick, sample_rate,
                                                   capture_fps_num,
                                                   capture_fps_den);
    }
  } else {
    pos = entry_point_samples + ticks_to_samples(score_tick, sample_rate,
                                                 capture_fps_num,
                                                 capture_fps_den);
  }
  if (loop_duration_samples > 0 && pos >= entry_point_samples) {
    const uint64_t rel = pos - entry_point_samples;
    pos = entry_point_samples + (rel % loop_duration_samples);
  }
  return pos;
}

uint64_t compute_hd_sample_pos(
    const uint64_t entry_point_samples, const CatalogScore &score,
    const GameTick score_tick, const uint32_t sample_rate,
    const std::vector<CorrespondencePoint> &correspondence_points) noexcept {
  const GameTick first =
      correspondence_points.empty() && !score.notes.empty()
          ? std::min(score.notes.front().start_tick, score_tick)
          : 0;
  return compute_hd_sample_pos(entry_point_samples, score_tick - first,
                               sample_rate, score.capture_fps_num,
                               score.capture_fps_den, correspondence_points);
}

LateEntryRecognizer::LateEntryRecognizer(const Catalog &catalog,
                                         const uint32_t session_fps_num,
                                         const uint32_t session_fps_den,
                                         const uint32_t sample_rate,
                                         const GameTick tolerance_ticks)
    : catalog_(catalog), session_fps_num_(session_fps_num),
      session_fps_den_(session_fps_den), sample_rate_(sample_rate),
      tolerance_ticks_(tolerance_ticks) {
  build_targets();
}

void LateEntryRecognizer::build_targets() {
  targets_.clear();
  by_signature_.clear();
  by_instrument_.clear();
  for (const auto &piece : catalog_.pieces()) {
    // RF-6.5: never apply late entry to effects or voices.
    if (piece.lane != LaneKind::main_music &&
        piece.lane != LaneKind::secondary_music) {
      continue;
    }
    const auto *sc = catalog_.score_at(piece.score_index);
    if (sc == nullptr || sc->notes.empty()) {
      continue;
    }
    TargetEntry t;
    t.owner_id = piece.id;
    t.is_piece = true;
    t.lane = piece.lane;
    t.score = sc;
    const auto &seqs = catalog_.sequences();
    for (const size_t si : piece.sequence_indices) {
      const auto &seq = seqs[si];
      t.entry_point_samples = seq.entry_point_samples;
      t.has_tempo_correspondence = seq.has_tempo_correspondence;
      t.correspondence_points = seq.correspondence_points;
      t.variants = seq.tempo_variants;
      break;
    }
    // RF-6.3: sequences without tempo correspondence do not use late entry.
    if (!t.has_tempo_correspondence) {
      continue;
    }
    targets_.push_back(std::move(t));
  }

  for (const auto &seq : catalog_.sequences()) {
    if (!seq.independent || seq.lane != LaneKind::main_music ||
        !seq.has_tempo_correspondence) {
      continue;
    }
    const auto *sc = catalog_.find_score(seq.score_id);
    if (sc == nullptr || sc->notes.empty()) {
      continue;
    }
    TargetEntry t;
    t.owner_id = seq.id;
    t.is_piece = false;
    t.lane = LaneKind::main_music;
    t.score = sc;
    t.entry_point_samples = seq.entry_point_samples;
    t.has_tempo_correspondence = seq.has_tempo_correspondence;
    t.correspondence_points = seq.correspondence_points;
    t.variants = seq.tempo_variants;
    targets_.push_back(std::move(t));
  }

  next_target_.assign(targets_.size(), targets_.size());
  const OrderTracker order(catalog_);
  for (size_t ti = 0; ti < targets_.size(); ++ti) {
    const std::string next = order.written_after(targets_[ti].owner_id);
    const auto it = std::find_if(targets_.begin(), targets_.end(),
                                 [&](const TargetEntry &t) {
                                   return !next.empty() && t.owner_id == next;
                                 });
    next_target_[ti] = static_cast<size_t>(std::distance(targets_.begin(), it));
  }

  for (size_t ti = 0; ti < targets_.size(); ++ti) {
    const auto &notes = targets_[ti].score->notes;
    const uint32_t uti = static_cast<uint32_t>(ti);
    for (size_t ni = 0; ni < notes.size(); ++ni) {
      const auto &note = notes[ni];
      const uint32_t uni = static_cast<uint32_t>(ni);
      if (note.match_rule == MatchRule::exact) {
        by_signature_.push_back({note.signature, uti, uni});
      } else {
        by_instrument_.push_back({note.instrument, uti, uni, note.chip});
      }
      for (const auto &var : note.variants) {
        if (var.match_rule == MatchRule::exact) {
          by_signature_.push_back({var.signature, uti, uni});
        } else {
          by_instrument_.push_back({var.instrument, uti, uni, note.chip});
        }
      }
    }
  }
  std::sort(by_signature_.begin(), by_signature_.end(),
            [](const FlatSigRef &a, const FlatSigRef &b) {
              if (a.signature != b.signature)
                return a.signature < b.signature;
              if (a.target_idx != b.target_idx)
                return a.target_idx < b.target_idx;
              return a.note_idx < b.note_idx;
            });
  std::sort(by_instrument_.begin(), by_instrument_.end(),
            [](const FlatInstRef &a, const FlatInstRef &b) {
              if (a.instrument != b.instrument)
                return a.instrument < b.instrument;
              if (a.chip != b.chip)
                return a.chip < b.chip;
              if (a.target_idx != b.target_idx)
                return a.target_idx < b.target_idx;
              return a.note_idx < b.note_idx;
            });
}

std::optional<size_t>
LateEntryRecognizer::break_tie(const size_t best_idx,
                               std::vector<RivalSeed> &rivals) const {
  const auto &best = hypotheses_[best_idx];
  const auto priority = [&](const size_t hi) -> int {
    const auto *p =
        catalog_.find_piece(targets_[hypotheses_[hi].target_idx].owner_id);
    return p != nullptr ? p->priority : -1;
  };
  std::vector<size_t> tied;
  for (size_t i = 0; i < hypotheses_.size(); ++i) {
    const auto &h = hypotheses_[i];
    if (!targets_[h.target_idx].is_piece ||
        targets_[h.target_idx].lane != LaneKind::main_music) {
      return std::nullopt;
    }
    if (h.net_weight() == best.net_weight() &&
        h.distinct_instants == best.distinct_instants) {
      tied.push_back(i);
    } else if (h.distinct_instants + 1 >= best.distinct_instants) {
      return std::nullopt; // too close: the next note may still change it
    }
  }
  size_t chosen = tied.front();
  for (const size_t i : tied) {
    if (priority(i) > priority(chosen) ||
        (priority(i) == priority(chosen) &&
         hypotheses_[i].target_idx < hypotheses_[chosen].target_idx)) {
      chosen = i;
    }
  }
  for (const size_t i : tied) {
    if (i == chosen) {
      continue;
    }
    if (hypotheses_[i].target_idx == hypotheses_[chosen].target_idx) {
      rivals.clear();
      return std::nullopt; // a repeated bar: where it is matters
    }
    rivals.push_back({targets_[hypotheses_[i].target_idx].owner_id,
                      hypotheses_[i].cursor_tick,
                      {},
                      0});
  }
  if (rivals.empty()) {
    return std::nullopt;
  }
  return chosen;
}

void LateEntryRecognizer::reset() {
  hypotheses_.clear();
  first_search_tick_.reset();
  staggered_variants_active_ = false;
  last_code_ = {};
  targets_traced_ = false;
}

void LateEntryRecognizer::trace_search(const uint32_t frame,
                                       const AudioTraceVerdict verdict,
                                       const std::string_view code,
                                       const std::optional<size_t> chosen) {
  std::vector<size_t> order(hypotheses_.size());
  for (size_t i = 0; i < order.size(); ++i) {
    order[i] = i;
  }
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    return std::make_tuple(hypotheses_[a].net_weight(),
                           hypotheses_[a].distinct_instants) >
           std::make_tuple(hypotheses_[b].net_weight(),
                           hypotheses_[b].distinct_instants);
  });
  if (chosen.has_value()) {
    const auto it = std::find(order.begin(), order.end(), *chosen);
    std::rotate(order.begin(), it, it + 1); // the tie-break put it first
  }
  AudioTraceRecord r;
  r.frame = frame;
  r.stage = AudioTraceStage::late_entry;
  r.verdict = verdict;
  r.code = code;
  r.candidate_count = static_cast<uint32_t>(hypotheses_.size());
  for (size_t i = 0; i < order.size() && i < TraceSink::kMaxCandidates; ++i) {
    const auto &h = hypotheses_[order[i]];
    const auto &t = targets_[h.target_idx];
    AudioTraceCandidate c;
    c.piece_id = t.owner_id;
    c.lane = static_cast<uint8_t>(t.lane);
    c.expected_notes = static_cast<uint32_t>(t.score->notes.size());
    for (size_t ni = 0; ni < t.score->notes.size(); ++ni) {
      c.fulfilled_notes += h.is_note_matched(ni) ? 1u : 0u;
    }
    c.fulfilled_weight = h.fulfilled_weight;
    c.distinct_instants = h.distinct_instants;
    c.score_tick = h.cursor_tick;
    if (i > 0) {
      const auto &lead = hypotheses_[order.front()];
      c.code = h.net_weight() != lead.net_weight() ? "TRACE_LOST_WEIGHT"
               : h.distinct_instants != lead.distinct_instants
                   ? "TRACE_LOST_INSTANTS"
                   : "TRACE_LOST_TIE";
    }
    r.candidates.push_back(std::move(c));
  }
  if (!r.candidates.empty()) {
    r.piece_id = r.candidates.front().piece_id;
    r.lane = r.candidates.front().lane;
    r.score_tick = r.candidates.front().score_tick;
    if (r.candidates.size() > 1) {
      r.rival_id = r.candidates[1].piece_id;
    }
  }
  trace_->push(std::move(r));
}

GameTick LateEntryRecognizer::window_ticks() const noexcept {
  if (session_fps_num_ == 0 || session_fps_den_ == 0) {
    return 120;
  }
  return std::max<GameTick>(1, (2ULL * session_fps_num_) / session_fps_den_);
}

bool LateEntryRecognizer::is_different_session_fps(
    const CatalogScore &sc) const noexcept {
  return sc.capture_fps_num * session_fps_den_ !=
         session_fps_num_ * sc.capture_fps_den;
}

void LateEntryRecognizer::advance_hypotheses(const GameTick frame_tick) {
  const GameTick win = window_ticks();
  for (auto it = hypotheses_.begin(); it != hypotheses_.end();) {
    const auto *sc = targets_[it->target_idx].score;
    uint64_t step_q32 = it->tempo_ratio_q32;
    if (sc->capture_fps_num > 0 && sc->capture_fps_den > 0 &&
        session_fps_num_ > 0 && session_fps_den_ > 0 &&
        (sc->capture_fps_num * session_fps_den_ !=
         session_fps_num_ * sc->capture_fps_den)) {
      const uint64_t fps_q32 = q32_ratio(
          static_cast<uint64_t>(sc->capture_fps_num) * session_fps_den_,
          static_cast<uint64_t>(sc->capture_fps_den) * session_fps_num_);
      step_q32 = (fps_q32 >> 16) * (it->tempo_ratio_q32 >> 16);
    }
    it->cursor_frac_q32 += step_q32;
    it->cursor_tick += (it->cursor_frac_q32 >> 32);
    it->cursor_frac_q32 &= (kQ32One - 1ULL);
    // A song goes from one section to the next: what was heard in the first
    // still counts in the second.
    const size_t next = next_target_[it->target_idx];
    if (next < targets_.size() && !sc->segment_end_ticks.empty() &&
        it->cursor_tick >= sc->segment_end_ticks.back() &&
        !it->variant_index.has_value()) {
      it->cursor_tick -= sc->segment_end_ticks.back();
      it->target_idx = next;
      it->matched_mask = 0;
      it->extra_matched.clear();
      it->next_to_judge = 0;
    }

    // Prune stale hypotheses that haven't matched within the 2 s sliding
    // window (RF-6.2).
    if (frame_tick > it->last_matched_frame_tick + win) {
      it = hypotheses_.erase(it);
    } else {
      ++it;
    }
  }
}

LateEntryResult LateEntryRecognizer::process_frame(
    const uint32_t frame, const GameTick frame_tick,
    const std::vector<NoteEvent> &events, const LaneKind target_lane,
    const bool search_pieces, const bool search_independents,
    const uint32_t excused_channels_mask, const bool already_placed) {
  LateEntryResult res;
  if (target_lane != LaneKind::main_music &&
      target_lane != LaneKind::secondary_music) {
    return res;
  }

  if (trace_ != nullptr && !targets_traced_) {
    targets_traced_ = true;
    // RF-6.3: what this search can never find.
    for (const auto &piece : catalog_.pieces()) {
      if (piece.lane != LaneKind::main_music ||
          std::any_of(
              targets_.begin(), targets_.end(),
              [&](const TargetEntry &t) { return t.owner_id == piece.id; })) {
        continue;
      }
      AudioTraceRecord r;
      r.frame = frame;
      r.stage = AudioTraceStage::late_entry;
      r.code = "TRACE_LATE_NO_CORRESPONDENCE";
      r.lane = static_cast<uint8_t>(piece.lane);
      r.piece_id = piece.id;
      trace_->push(std::move(r));
    }
  }
  if (!first_search_tick_.has_value()) {
    first_search_tick_ = frame_tick;
  }
  const GameTick win = window_ticks();
  if (!staggered_variants_active_ && frame_tick - *first_search_tick_ >= win) {
    staggered_variants_active_ = true;
  }

  // Filter out events on excused/occupied channels (RF-8.4).
  std::vector<NoteEvent> filtered_events;
  filtered_events.reserve(events.size());
  for (const auto &ev : events) {
    if (ev.kind == NoteEventKind::note_on &&
        (excused_channels_mask & ayther_chan_bit(ev.chip, ev.channel)) == 0u) {
      filtered_events.push_back(ev);
    }
  }

  // 1. Update existing hypotheses with incoming events.
  for (auto &h : hypotheses_) {
    const auto &t = targets_[h.target_idx];
    const auto &notes = t.score->notes;
    const GameTick min_tick =
        h.cursor_tick > tolerance_ticks_ ? h.cursor_tick - tolerance_ticks_ : 0;
    const GameTick max_tick = h.cursor_tick + tolerance_ticks_;
    auto it_begin =
        std::lower_bound(notes.begin(), notes.end(), min_tick,
                         [](const ScoreNote &sn, const GameTick tick) {
                           return sn.start_tick < tick;
                         });
    const size_t start_ni =
        static_cast<size_t>(std::distance(notes.begin(), it_begin));
    for (const auto &ev : filtered_events) {
      for (size_t ni = start_ni; ni < notes.size(); ++ni) {
        const auto &sn = notes[ni];
        if (sn.start_tick > max_tick) {
          break;
        }
        if (h.is_note_matched(ni)) {
          continue;
        }
        const auto m = match_note(sn, ev);
        if (m.matched) {
          h.mark_note_matched(ni);
          h.fulfilled_weight += m.weight;
          if (h.last_matched_frame_tick != frame_tick) {
            ++h.distinct_instants;
            h.last_matched_frame_tick = frame_tick;
          }
          break;
        }
      }
    }
  }

  // 1b. What was written since and did not come counts against the place. In a
  // place that only looks like the real one, some notes are missing.
  for (auto &h : hypotheses_) {
    const auto &notes = targets_[h.target_idx].score->notes;
    for (; h.next_to_judge < notes.size() &&
           notes[h.next_to_judge].start_tick + tolerance_ticks_ < h.cursor_tick;
         ++h.next_to_judge) {
      const auto &sn = notes[h.next_to_judge];
      if (!h.is_note_matched(h.next_to_judge) &&
          (excused_channels_mask & ayther_chan_bit(sn.chip, sn.channel)) ==
              0u) {
        h.missing_weight += specificity_weight(sn.match_rule);
      }
    }
  }

  places_.clear();
  if (!filtered_events.empty()) {
    for (const auto &h : hypotheses_) {
      places_.insert({h.target_idx, h.variant_index, h.cursor_tick});
    }
  }

  // 2. Seed new hypotheses from unmatched events via inverted note index.
  for (const auto &ev : filtered_events) {
    if (!ev.trusted || hypotheses_.size() >= kMaxLateEntryPlaces) {
      continue;
    }
    auto process_ref = [&](const NoteRef &ref) {
      if (hypotheses_.size() >= kMaxLateEntryPlaces) {
        return;
      }
      const size_t ti = ref.target_idx;
      const size_t ni = ref.note_idx;
      const auto &t = targets_[ti];
      if (t.lane != target_lane) {
        return;
      }
      if (t.is_piece && !search_pieces) {
        return;
      }
      if (!t.is_piece && !search_independents) {
        return;
      }
      const auto &sn = t.score->notes[ni];
      const auto m = match_note(sn, ev);
      if (!m.matched) {
        return;
      }

      const bool simultaneous_variants =
          staggered_variants_active_ || is_different_session_fps(*t.score);

      auto try_seed = [&](std::optional<size_t> var_idx,
                          const uint64_t ratio_q32) {
        if (hypotheses_.size() >= kMaxLateEntryPlaces) {
          return;
        }
        const Place from{ti, var_idx,
                         sn.start_tick > tolerance_ticks_
                             ? sn.start_tick - tolerance_ticks_
                             : 0};
        const auto near = places_.lower_bound(from);
        if (near != places_.end() && near->target_idx == ti &&
            near->variant_index == var_idx &&
            near->cursor_tick <= sn.start_tick + tolerance_ticks_) {
          return;
        }
        places_.insert({ti, var_idx, sn.start_tick});
        Hypothesis h;
        h.target_idx = ti;
        h.variant_index = var_idx;
        h.tempo_ratio_q32 = ratio_q32;
        h.cursor_tick = sn.start_tick;
        h.seeded_frame_tick = frame_tick;
        h.last_matched_frame_tick = frame_tick;
        h.fulfilled_weight = m.weight;
        h.distinct_instants = 1;
        h.cursor_frac_q32 = kQ32One / 2; // rounded, as the tracker
        h.mark_note_matched(ni);
        // Only what is written after it can be missing.
        while (h.next_to_judge < t.score->notes.size() &&
               t.score->notes[h.next_to_judge].start_tick <=
                   sn.start_tick + tolerance_ticks_) {
          ++h.next_to_judge;
        }
        hypotheses_.push_back(std::move(h));
      };

      try_seed(std::nullopt, kQ32One);
      if (simultaneous_variants) {
        for (size_t vi = 0; vi < t.variants.size(); ++vi) {
          try_seed(vi, t.variants[vi].ratio_q32);
        }
      }
    };

    auto it_sig = std::lower_bound(by_signature_.begin(), by_signature_.end(),
                                   ev.signature,
                                   [](const FlatSigRef &r, const uint64_t sig) {
                                     return r.signature < sig;
                                   });
    for (; it_sig != by_signature_.end() && it_sig->signature == ev.signature;
         ++it_sig) {
      process_ref({it_sig->target_idx, it_sig->note_idx});
    }

    auto it_inst = std::lower_bound(
        by_instrument_.begin(), by_instrument_.end(),
        std::pair<uint64_t, uint8_t>{ev.instrument, ev.chip},
        [](const FlatInstRef &r, const std::pair<uint64_t, uint8_t> &k) {
          if (r.instrument != k.first)
            return r.instrument < k.first;
          return r.chip < k.second;
        });
    for (; it_inst != by_instrument_.end() &&
           it_inst->instrument == ev.instrument && it_inst->chip == ev.chip;
         ++it_inst) {
      process_ref({it_inst->target_idx, it_inst->note_idx});
    }
  }

  // 3. Check for a clear, unambiguous winner (RF-6.2: >= 2 instants and
  // strictly ahead of any runner-up, never deciding while repeated bars remain
  // ambiguous).
  res.active_hypotheses = hypotheses_.size();
  if (!hypotheses_.empty()) {
    size_t best_idx = 0;
    size_t second_idx = hypotheses_.size();
    for (size_t i = 1; i < hypotheses_.size(); ++i) {
      if (std::make_tuple(hypotheses_[i].net_weight(),
                          hypotheses_[i].distinct_instants) >
          std::make_tuple(hypotheses_[best_idx].net_weight(),
                          hypotheses_[best_idx].distinct_instants)) {
        second_idx = best_idx;
        best_idx = i;
      } else if (second_idx == hypotheses_.size() ||
                 std::make_tuple(hypotheses_[i].net_weight(),
                                 hypotheses_[i].distinct_instants) >
                     std::make_tuple(
                         hypotheses_[second_idx].net_weight(),
                         hypotheses_[second_idx].distinct_instants)) {
        second_idx = i;
      }
    }

    const bool enough_evidence = hypotheses_[best_idx].distinct_instants >= 2;
    const uint64_t margin = already_placed ? kMoveMargin : kEnterMargin;
    bool unambiguous = (second_idx == hypotheses_.size()) ||
                       (!already_placed &&
                        hypotheses_[best_idx].distinct_instants >=
                            hypotheses_[second_idx].distinct_instants + 2) ||
                       (hypotheses_[best_idx].net_weight() >=
                            hypotheses_[second_idx].net_weight() + margin &&
                        hypotheses_[best_idx].distinct_instants >= 3);
    bool by_tie = false;
    if (!unambiguous && !already_placed &&
        hypotheses_[best_idx].distinct_instants >= 3) {
      if (const auto chosen = break_tie(best_idx, res.rivals);
          chosen.has_value()) {
        best_idx = *chosen;
        unambiguous = true;
        by_tie = true;
      }
    }
    const auto &best = hypotheses_[best_idx];

    if (enough_evidence && unambiguous) {
      const auto &t = targets_[best.target_idx];
      res.decided = true;
      res.owner_id = t.owner_id;
      res.is_piece = t.is_piece;
      res.lane = t.lane;
      res.score_tick = best.cursor_tick;
      res.tempo_ratio_q32 = best.tempo_ratio_q32;
      res.variant_index = best.variant_index;
      res.fade_ms = 5;
      res.heard.resize(t.score->notes.size());
      for (size_t ni = 0; ni < res.heard.size(); ++ni) {
        res.heard[ni] = best.is_note_matched(ni);
      }
      res.hd_sample_pos = compute_hd_sample_pos(t.entry_point_samples, *t.score,
                                                best.cursor_tick, sample_rate_,
                                                t.correspondence_points);
      if (trace_ != nullptr) {
        trace_search(frame, AudioTraceVerdict::selected,
                     by_tie ? "TRACE_LATE_TIE" : "TRACE_LATE_SELECTED",
                     best_idx);
        last_code_ = {};
      }
      hypotheses_.clear();
      return res;
    }
    if (trace_ != nullptr) {
      const std::string_view code =
          enough_evidence ? "TRACE_LATE_AMBIGUOUS" : "TRACE_LATE_EVIDENCE";
      if (code != last_code_) {
        trace_search(frame, AudioTraceVerdict::waiting, code);
        last_code_ = code;
      }
    }
  } else if (trace_ != nullptr && !last_code_.empty()) {
    // Every position it was considering went 2 s without a match.
    trace_search(frame, AudioTraceVerdict::rejected, "TRACE_LATE_EXPIRED");
    last_code_ = {};
  }

  advance_hypotheses(frame_tick);
  return res;
}

} // namespace ayther::audio_recognition
