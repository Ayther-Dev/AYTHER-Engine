#include "audio_recognition/lanes.hpp"

#include "audio_recognition/note_match.hpp"

#include <ayther/ayther_core_ffi.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace ayther::audio_recognition {

namespace {

constexpr uint32_t kDefaultFadeOutMs = 100;
constexpr uint32_t kRestartFadeMs = 60;

int chan_slot(const uint8_t chip, const uint8_t channel) noexcept {
  if (chip == 0 && channel < 6) {
    return static_cast<int>(channel);
  }
  if (chip == 1 && channel < 4) {
    return 6 + static_cast<int>(channel);
  }
  if (chip == 3 && channel < 8) {
    return 10 + static_cast<int>(channel);
  }
  return -1;
}

bool same_decision_identity(const Decision &a, const Decision &b) noexcept {
  return std::tie(a.kind, a.lane, a.piece_id, a.sequence_id, a.part_id,
                  a.note_signature, a.chip, a.channel) ==
         std::tie(b.kind, b.lane, b.piece_id, b.sequence_id, b.part_id,
                  b.note_signature, b.chip, b.channel);
}

bool scores_overlap(const CatalogScore &part_score,
                    const CatalogScore &indep_score,
                    const GameTick tolerance_ticks) noexcept {
  for (const auto &pn : part_score.notes) {
    for (const auto &in : indep_score.notes) {
      if (pn.chip != in.chip || pn.channel != in.channel) {
        continue;
      }
      const GameTick diff = pn.start_tick >= in.start_tick
                                ? pn.start_tick - in.start_tick
                                : in.start_tick - pn.start_tick;
      if (diff > tolerance_ticks) {
        continue;
      }
      NoteEvent observed{};
      observed.signature = in.signature;
      observed.instrument = in.instrument;
      observed.chip = in.chip;
      observed.channel = in.channel;
      observed.pitch = in.pitch;
      observed.initial_pitch = in.pitch;
      observed.tick = in.start_tick;
      if (match_note(pn, observed).matched) {
        return true;
      }
    }
  }
  return false;
}

std::vector<ActiveSequenceState> build_piece_parts(const Catalog &catalog,
                                                   const CatalogPiece &piece,
                                                   const uint32_t frame,
                                                   const GameTick tick,
                                                   uint32_t &next_instance_id) {
  std::vector<ActiveSequenceState> parts;
  const auto &seqs = catalog.sequences();
  parts.reserve(piece.sequence_indices.size());
  for (const size_t si : piece.sequence_indices) {
    const auto &seq = seqs[si];
    ActiveSequenceState st;
    st.sequence_id = seq.id;
    st.piece_id = piece.id;
    st.lane = piece.lane;
    st.started_frame = frame;
    st.started_tick = tick;
    st.priority = piece.priority;
    st.max_copies = seq.max_copies;
    st.hd_playing = !seq.hd_asset_path.empty() || !piece.parts.empty();
    st.instance_id = next_instance_id++;
    parts.push_back(std::move(st));
  }
  return parts;
}

size_t find_oldest_lowest_priority(
    const std::vector<ActiveSequenceState> &items) noexcept {
  size_t best = 0;
  for (size_t i = 1; i < items.size(); ++i) {
    if (items[i].priority < items[best].priority) {
      best = i;
    } else if (items[i].priority == items[best].priority &&
               std::tie(items[i].started_frame, items[i].instance_id) <
                   std::tie(items[best].started_frame,
                            items[best].instance_id)) {
      best = i;
    }
  }
  return best;
}

} // namespace

std::vector<Decision>
arbitrate_frame_decisions(std::vector<Decision> decisions) {
  std::vector<Decision> unique;
  unique.reserve(decisions.size());
  for (auto &d : decisions) {
    const bool duplicate = std::any_of(
        unique.begin(), unique.end(), [&](const Decision &existing) {
          return same_decision_identity(existing, d);
        });
    if (!duplicate) {
      unique.push_back(std::move(d));
    }
  }
  std::stable_sort(unique.begin(), unique.end(),
                   [](const Decision &a, const Decision &b) {
                     return static_cast<uint8_t>(decision_tier(a.kind)) <
                            static_cast<uint8_t>(decision_tier(b.kind));
                   });
  return unique;
}

LaneRouter::LaneRouter(const Catalog &catalog, const GameTick tolerance_ticks)
    : catalog_(catalog), tolerance_ticks_(tolerance_ticks) {
  build_lane_index();
}

void LaneRouter::build_lane_index() {
  const auto &scores = catalog_.scores();
  score_lane_mask_.assign(scores.size(), 0u);
  score_id_to_idx_.clear();
  score_id_to_idx_.reserve(scores.size());
  score_is_divided_.clear();
  for (size_t i = 0; i < scores.size(); ++i) {
    score_id_to_idx_.emplace(scores[i].id, i);
    uint32_t part = 0;
    bool divided = false;
    for (const auto &n : scores[i].notes) {
      if (n.part_id != 0u) {
        divided = divided || (part != 0u && n.part_id != part);
        part = n.part_id;
      }
    }
    score_is_divided_.push_back(divided);
  }
  auto mark_lane = [&](const std::string &score_id, const LaneKind lane) {
    if (const auto it = score_id_to_idx_.find(score_id);
        it != score_id_to_idx_.end()) {
      score_lane_mask_[it->second] |=
          static_cast<uint8_t>(1u << static_cast<uint8_t>(lane));
    }
  };
  for (const auto &piece : catalog_.pieces()) {
    mark_lane(piece.score_id, piece.lane);
  }
  for (const auto &seq : catalog_.sequences()) {
    mark_lane(seq.score_id, seq.lane);
  }
  for (size_t si = 0; si < scores.size(); ++si) {
    if (score_lane_mask_[si] == 0u) {
      continue;
    }
    const uint32_t usi = static_cast<uint32_t>(si);
    for (const auto &note : scores[si].notes) {
      all_inst_to_scores_.push_back({note.instrument, usi, note.chip});
      if (note.match_rule == MatchRule::exact) {
        sig_to_scores_.push_back({note.signature, usi, note.pitch});
      } else {
        inst_to_scores_.push_back({note.instrument, usi, note.chip});
      }
      for (const auto &var : note.variants) {
        all_inst_to_scores_.push_back({var.instrument, usi, note.chip});
        if (var.match_rule == MatchRule::exact) {
          sig_to_scores_.push_back({var.signature, usi, var.pitch});
        } else {
          inst_to_scores_.push_back({var.instrument, usi, note.chip});
        }
      }
    }
  }
  std::sort(sig_to_scores_.begin(), sig_to_scores_.end(),
            [](const FlatSigScore &a, const FlatSigScore &b) {
              if (a.signature != b.signature)
                return a.signature < b.signature;
              if (a.pitch != b.pitch)
                return a.pitch < b.pitch;
              return a.score_idx < b.score_idx;
            });
  sig_to_scores_.erase(
      std::unique(sig_to_scores_.begin(), sig_to_scores_.end(),
                  [](const FlatSigScore &a, const FlatSigScore &b) {
                    return a.signature == b.signature && a.pitch == b.pitch &&
                           a.score_idx == b.score_idx;
                  }),
      sig_to_scores_.end());
  std::sort(inst_to_scores_.begin(), inst_to_scores_.end(),
            [](const FlatInstScore &a, const FlatInstScore &b) {
              if (a.instrument != b.instrument)
                return a.instrument < b.instrument;
              if (a.chip != b.chip)
                return a.chip < b.chip;
              return a.score_idx < b.score_idx;
            });
  inst_to_scores_.erase(
      std::unique(inst_to_scores_.begin(), inst_to_scores_.end(),
                  [](const FlatInstScore &a, const FlatInstScore &b) {
                    return a.instrument == b.instrument && a.chip == b.chip &&
                           a.score_idx == b.score_idx;
                  }),
      inst_to_scores_.end());
  std::sort(all_inst_to_scores_.begin(), all_inst_to_scores_.end(),
            [](const FlatInstScore &a, const FlatInstScore &b) {
              if (a.instrument != b.instrument)
                return a.instrument < b.instrument;
              if (a.chip != b.chip)
                return a.chip < b.chip;
              return a.score_idx < b.score_idx;
            });
  all_inst_to_scores_.erase(
      std::unique(all_inst_to_scores_.begin(), all_inst_to_scores_.end(),
                  [](const FlatInstScore &a, const FlatInstScore &b) {
                    return a.instrument == b.instrument && a.chip == b.chip &&
                           a.score_idx == b.score_idx;
                  }),
      all_inst_to_scores_.end());
}

void LaneRouter::reset() {
  main_piece_.reset();
  outgoing_main_crossfade_.reset();
  secondary_piece_.reset();
  independents_.clear();
  effects_.clear();
  voice_.reset();
  active_notes_.fill(std::nullopt);
  held_notes_.fill(false);
  next_instance_id_ = 1;
}

void LaneRouter::observe_note_events(const std::vector<NoteEvent> &events) {
  for (const auto &ev : events) {
    const int slot = chan_slot(ev.chip, ev.channel);
    if (slot < 0) {
      continue;
    }
    const size_t idx = static_cast<size_t>(slot);
    if (ev.kind == NoteEventKind::note_on) {
      active_notes_[idx] = ev;
      held_notes_[idx] = false;
    } else if (ev.kind == NoteEventKind::note_change) {
      if (active_notes_[idx].has_value()) {
        // Another pitch is another note of the game, played without a break.
        held_notes_[idx] =
            held_notes_[idx] && active_notes_[idx]->pitch == ev.pitch;
        active_notes_[idx]->pitch = ev.pitch;
        active_notes_[idx]->intensity_eighth_db = ev.intensity_eighth_db;
      } else {
        active_notes_[idx] = ev;
      }
    } else if (ev.kind == NoteEventKind::note_off) {
      active_notes_[idx].reset();
      held_notes_[idx] = false;
    }
  }
}

void LaneRouter::hold_muted_notes() {
  const auto any_mutes = [&](const std::vector<ActiveSequenceState> &list,
                             const NoteEvent &note) {
    return std::any_of(list.begin(), list.end(), [&](const auto &s) {
      return sequence_mutes_note(s, note);
    });
  };
  for (size_t i = 0; i < active_notes_.size(); ++i) {
    if (active_notes_[i].has_value() &&
        ((main_piece_.has_value() &&
          any_mutes(main_piece_->active_parts, *active_notes_[i])) ||
         any_mutes(independents_, *active_notes_[i]))) {
      held_notes_[i] = true;
    }
  }
}

std::vector<Decision> LaneRouter::open_piece(const uint32_t frame,
                                             const GameTick tick,
                                             const std::string &piece_id,
                                             const bool crossfade,
                                             const uint32_t crossfade_ms) {
  std::vector<Decision> out;
  const auto *piece = catalog_.find_piece(piece_id);
  if (piece == nullptr) {
    return out;
  }

  ActivePieceState next_state;
  next_state.piece_id = piece->id;
  next_state.tracked = true;
  next_state.started_frame = frame;
  next_state.started_tick = tick;
  next_state.active_parts =
      build_piece_parts(catalog_, *piece, frame, tick, next_instance_id_);

  if (piece->lane == LaneKind::secondary_music) {
    if (secondary_piece_.has_value()) {
      Decision close_prev;
      close_prev.frame = frame;
      close_prev.tick = tick;
      close_prev.lane = LaneKind::secondary_music;
      close_prev.piece_id = secondary_piece_->piece_id;
      close_prev.kind = DecisionKind::close_interruption;
      close_prev.reason = DecisionReason::lane_replacement;
      out.push_back(std::move(close_prev));
    }
    secondary_piece_ = std::move(next_state);
    Decision opened;
    opened.frame = frame;
    opened.tick = tick;
    opened.lane = LaneKind::secondary_music;
    opened.piece_id = piece->id;
    opened.kind = DecisionKind::open_piece;
    opened.reason = DecisionReason::opening_matched;
    out.push_back(std::move(opened));
    return arbitrate_frame_decisions(std::move(out));
  }

  // main_music lane (M-11, RF-1.2, RF-1.3).
  if (main_piece_.has_value()) {
    const bool is_restart = (main_piece_->piece_id == piece->id);
    if (!is_restart && crossfade) {
      outgoing_main_crossfade_ = std::move(*main_piece_);
      outgoing_main_crossfade_->tracked = false;
      outgoing_main_crossfade_->fading_out = true;
      for (auto &part : outgoing_main_crossfade_->active_parts) {
        part.fading_out = true;
        part.fade_ms = crossfade_ms > 0 ? crossfade_ms : piece->crossfade_ms;
      }
      Decision xf;
      xf.frame = frame;
      xf.tick = tick;
      xf.lane = LaneKind::main_music;
      xf.piece_id = outgoing_main_crossfade_->piece_id;
      xf.kind = DecisionKind::start_crossfade;
      xf.reason = DecisionReason::lane_replacement;
      xf.fade_ms = crossfade_ms > 0 ? crossfade_ms : piece->crossfade_ms;
      out.push_back(std::move(xf));
    }
    Decision d;
    d.frame = frame;
    d.tick = tick;
    d.lane = LaneKind::main_music;
    d.piece_id = piece->id;
    d.kind =
        is_restart ? DecisionKind::restart_piece : DecisionKind::replace_piece;
    d.reason = is_restart ? DecisionReason::self_restart
                          : DecisionReason::lane_replacement;
    out.push_back(std::move(d));
  } else {
    Decision d;
    d.frame = frame;
    d.tick = tick;
    d.lane = LaneKind::main_music;
    d.piece_id = piece->id;
    d.kind = DecisionKind::open_piece;
    d.reason = DecisionReason::opening_matched;
    out.push_back(std::move(d));
  }

  main_piece_ = std::move(next_state);

  // Close any active independent sequence covered by the new piece's parts
  // (RF-1.9).
  for (auto it = independents_.begin(); it != independents_.end();) {
    const auto *seq = catalog_.find_sequence(it->sequence_id);
    if (seq != nullptr && active_main_part_covers(*seq)) {
      Decision close_indep;
      close_indep.frame = frame;
      close_indep.tick = tick;
      close_indep.lane = LaneKind::main_music;
      close_indep.sequence_id = it->sequence_id;
      close_indep.kind = DecisionKind::close_independent;
      close_indep.reason = DecisionReason::independent_covered_by_part;
      close_indep.fade_ms = kDefaultFadeOutMs;
      out.push_back(std::move(close_indep));
      it = independents_.erase(it);
    } else {
      ++it;
    }
  }

  return arbitrate_frame_decisions(std::move(out));
}

void LaneRouter::finish_main_crossfade() { outgoing_main_crossfade_.reset(); }

void LaneRouter::close_piece(const LaneKind lane, const std::string &piece_id) {
  if (lane == LaneKind::main_music && main_piece_.has_value() &&
      main_piece_->piece_id == piece_id) {
    main_piece_.reset();
  } else if (lane == LaneKind::secondary_music &&
             secondary_piece_.has_value() &&
             secondary_piece_->piece_id == piece_id) {
    secondary_piece_.reset();
  }
}

std::vector<Decision>
LaneRouter::open_independent(const uint32_t frame, const GameTick tick,
                             const std::string &sequence_id) {
  std::vector<Decision> out;
  const auto *seq = catalog_.find_sequence(sequence_id);
  if (seq == nullptr || !seq->independent ||
      seq->lane != LaneKind::main_music) {
    return out;
  }

  if (active_main_part_covers(*seq)) {
    Decision d;
    d.frame = frame;
    d.tick = tick;
    d.lane = LaneKind::main_music;
    d.sequence_id = seq->id;
    d.kind = DecisionKind::close_independent;
    d.reason = DecisionReason::independent_covered_by_part;
    d.fade_ms = kDefaultFadeOutMs;
    out.push_back(std::move(d));
    return out;
  }

  for (const auto &existing : independents_) {
    if (existing.sequence_id == seq->id) {
      return out;
    }
  }

  ActiveSequenceState st;
  st.sequence_id = seq->id;
  st.lane = LaneKind::main_music;
  st.started_frame = frame;
  st.started_tick = tick;
  st.hd_playing = true;
  st.instance_id = next_instance_id_++;
  independents_.push_back(std::move(st));

  Decision d;
  d.frame = frame;
  d.tick = tick;
  d.lane = LaneKind::main_music;
  d.sequence_id = seq->id;
  d.kind = DecisionKind::open_independent;
  d.reason = DecisionReason::independent_coexists;
  out.push_back(std::move(d));
  return out;
}

std::vector<bool>
LaneRouter::notes_of_main_piece(const std::vector<NoteEvent> &events) const {
  std::vector<bool> out(events.size(), false);
  const CatalogPiece *piece = main_piece_.has_value()
                                  ? catalog_.find_piece(main_piece_->piece_id)
                                  : nullptr;
  for (size_t i = 0; piece != nullptr && i < events.size(); ++i) {
    out[i] = events[i].kind == NoteEventKind::note_on &&
             score_matches_note(piece->score_id, events[i]);
  }
  return out;
}

void LaneRouter::close_independent(const std::string &sequence_id) {
  std::erase_if(independents_, [&](const ActiveSequenceState &s) {
    return s.sequence_id == sequence_id;
  });
}

std::vector<Decision>
LaneRouter::open_effect(const uint32_t frame, const GameTick tick,
                        const std::string &sequence_id,
                        const std::optional<GameTick> first_note_tick) {
  std::vector<Decision> out;
  const auto *seq = catalog_.find_sequence(sequence_id);
  if (seq == nullptr || seq->lane != LaneKind::effects) {
    return out;
  }

  const uint8_t lane_limit =
      std::clamp<uint8_t>(catalog_.effects_limit(), 1, 32);
  const uint8_t max_copies =
      std::clamp<uint8_t>(seq->max_copies, 1, lane_limit);

  // Check per-sequence simultaneous copy limit first (RF-1.5).
  size_t copy_count = 0;
  size_t oldest_copy_idx = effects_.size();
  for (size_t i = 0; i < effects_.size(); ++i) {
    if (effects_[i].sequence_id == seq->id) {
      ++copy_count;
      if (oldest_copy_idx == effects_.size() ||
          std::tie(effects_[i].started_frame, effects_[i].instance_id) <
              std::tie(effects_[oldest_copy_idx].started_frame,
                       effects_[oldest_copy_idx].instance_id)) {
        oldest_copy_idx = i;
      }
    }
  }

  if (copy_count >= max_copies && oldest_copy_idx < effects_.size()) {
    Decision cut;
    cut.frame = frame;
    cut.tick = tick;
    cut.lane = LaneKind::effects;
    cut.sequence_id = effects_[oldest_copy_idx].sequence_id;
    cut.kind = DecisionKind::cut_effect_copy;
    cut.reason = DecisionReason::effects_limit_reached;
    cut.fade_ms = kRestartFadeMs;
    out.push_back(std::move(cut));
    effects_.erase(effects_.begin() +
                   static_cast<std::ptrdiff_t>(oldest_copy_idx));
  } else if (effects_.size() >= lane_limit) {
    const size_t victim = find_oldest_lowest_priority(effects_);
    if (seq->priority < effects_[victim].priority) {
      Decision drop;
      drop.frame = frame;
      drop.tick = tick;
      drop.lane = LaneKind::effects;
      drop.sequence_id = seq->id;
      drop.kind = DecisionKind::drop_effect;
      drop.reason = DecisionReason::lower_priority_rejected;
      out.push_back(std::move(drop));
      return out;
    }
    Decision cut;
    cut.frame = frame;
    cut.tick = tick;
    cut.lane = LaneKind::effects;
    cut.sequence_id = effects_[victim].sequence_id;
    cut.kind = DecisionKind::cut_effect_copy;
    cut.reason = DecisionReason::effects_limit_reached;
    cut.fade_ms = kRestartFadeMs;
    out.push_back(std::move(cut));
    effects_.erase(effects_.begin() + static_cast<std::ptrdiff_t>(victim));
  }

  ActiveSequenceState st;
  st.sequence_id = seq->id;
  st.piece_id = seq->piece_id;
  st.lane = LaneKind::effects;
  st.started_frame = frame;
  st.started_tick = tick;
  st.first_note_tick = first_note_tick.value_or(tick);
  st.priority = seq->priority;
  st.max_copies = max_copies;
  st.hd_playing = true;
  st.instance_id = next_instance_id_++;
  effects_.push_back(std::move(st));

  Decision opened;
  opened.frame = frame;
  opened.tick = tick;
  opened.lane = LaneKind::effects;
  opened.sequence_id = seq->id;
  opened.kind = DecisionKind::open_effect;
  opened.reason = DecisionReason::opening_matched;
  out.push_back(std::move(opened));
  return arbitrate_frame_decisions(std::move(out));
}

void LaneRouter::finish_effect(const uint32_t instance_id) {
  effects_.erase(std::remove_if(effects_.begin(), effects_.end(),
                                [instance_id](const ActiveSequenceState &s) {
                                  return s.instance_id == instance_id;
                                }),
                 effects_.end());
}

std::vector<Decision>
LaneRouter::open_voice(const uint32_t frame, const GameTick tick,
                       const std::string &sequence_id,
                       const std::optional<GameTick> first_note_tick) {
  std::vector<Decision> out;
  const auto *seq = catalog_.find_sequence(sequence_id);
  if (seq == nullptr || seq->lane != LaneKind::voices) {
    return out;
  }

  if (voice_.has_value()) {
    if (seq->priority < voice_->priority) {
      Decision reject;
      reject.frame = frame;
      reject.tick = tick;
      reject.lane = LaneKind::voices;
      reject.sequence_id = seq->id;
      reject.kind = DecisionKind::reject_voice_lower_priority;
      reject.reason = DecisionReason::lower_priority_rejected;
      out.push_back(std::move(reject));
      return out;
    }
    Decision repl;
    repl.frame = frame;
    repl.tick = tick;
    repl.lane = LaneKind::voices;
    repl.sequence_id = seq->id;
    repl.kind = DecisionKind::replace_voice;
    repl.reason = DecisionReason::higher_or_equal_priority;
    repl.fade_ms = kRestartFadeMs;
    out.push_back(std::move(repl));
  } else {
    Decision opened;
    opened.frame = frame;
    opened.tick = tick;
    opened.lane = LaneKind::voices;
    opened.sequence_id = seq->id;
    opened.kind = DecisionKind::open_voice;
    opened.reason = DecisionReason::opening_matched;
    out.push_back(std::move(opened));
  }

  ActiveSequenceState st;
  st.sequence_id = seq->id;
  st.piece_id = seq->piece_id;
  st.lane = LaneKind::voices;
  st.started_frame = frame;
  st.started_tick = tick;
  st.first_note_tick = first_note_tick.value_or(tick);
  st.priority = seq->priority;
  st.max_copies = 1;
  st.hd_playing = true;
  st.instance_id = next_instance_id_++;
  voice_ = std::move(st);

  return arbitrate_frame_decisions(std::move(out));
}

void LaneRouter::finish_voice() { voice_.reset(); }

void LaneRouter::set_sequence_hd_active(const std::string &sequence_id,
                                        const bool hd_playing) {
  auto update = [&](std::vector<ActiveSequenceState> &list) {
    for (auto &s : list) {
      if (s.sequence_id == sequence_id) {
        s.hd_playing = hd_playing;
      }
    }
  };
  if (main_piece_.has_value()) {
    update(main_piece_->active_parts);
  }
  if (secondary_piece_.has_value()) {
    update(secondary_piece_->active_parts);
  }
  update(independents_);
  update(effects_);
  if (voice_.has_value() && voice_->sequence_id == sequence_id) {
    voice_->hd_playing = hd_playing;
  }
}

void LaneRouter::set_main_tempo_fallback(const bool fallback) {
  if (!main_piece_.has_value())
    return;
  if (fallback)
    release_held_notes();
  const auto *piece = catalog_.find_piece(main_piece_->piece_id);
  for (auto &part : main_piece_->active_parts) {
    const auto *seq = catalog_.find_sequence(part.sequence_id);
    // As build_piece_parts sets it when the piece opens.
    const bool authored =
        seq != nullptr && (!seq->hd_asset_path.empty() ||
                           (piece != nullptr && !piece->parts.empty()));
    part.hd_playing = authored && !fallback;
  }
}

bool LaneRouter::active_main_part_covers(
    const CatalogSequence &indep_seq) const {
  if (!main_piece_.has_value()) {
    return false;
  }
  const auto *indep_score = catalog_.find_score(indep_seq.score_id);
  if (indep_score == nullptr) {
    return false;
  }
  for (const auto &part_state : main_piece_->active_parts) {
    const auto *part_seq = catalog_.find_sequence(part_state.sequence_id);
    if (part_seq == nullptr) {
      continue;
    }
    const auto *part_score = catalog_.find_score(part_seq->score_id);
    if (part_score != nullptr &&
        scores_overlap(*part_score, *indep_score, tolerance_ticks_)) {
      return true;
    }
  }
  return false;
}

bool LaneRouter::score_matches_note(const std::string &score_id,
                                    const NoteEvent &observed) const {
  const auto sit = score_id_to_idx_.find(score_id);
  if (sit == score_id_to_idx_.end()) {
    return false;
  }
  const uint32_t usi = static_cast<uint32_t>(sit->second);
  const auto has_sig = std::binary_search(
      sig_to_scores_.begin(), sig_to_scores_.end(),
      FlatSigScore{observed.signature, usi, observed.initial_pitch},
      [](const FlatSigScore &a, const FlatSigScore &b) {
        if (a.signature != b.signature)
          return a.signature < b.signature;
        if (a.pitch != b.pitch)
          return a.pitch < b.pitch;
        return a.score_idx < b.score_idx;
      });
  if (has_sig) {
    return true;
  }
  const auto has_inst =
      std::binary_search(inst_to_scores_.begin(), inst_to_scores_.end(),
                         FlatInstScore{observed.instrument, usi, observed.chip},
                         [](const FlatInstScore &a, const FlatInstScore &b) {
                           if (a.instrument != b.instrument)
                             return a.instrument < b.instrument;
                           if (a.chip != b.chip)
                             return a.chip < b.chip;
                           return a.score_idx < b.score_idx;
                         });
  if (!has_inst) {
    return false;
  }
  const auto *score = catalog_.score_at(usi);
  if (score == nullptr) {
    return false;
  }
  for (const auto &expected : score->notes) {
    if (match_note(expected, observed).matched) {
      return true;
    }
  }
  return false;
}

bool LaneRouter::score_uses_instrument(const std::string &score_id,
                                       const NoteEvent &observed) const {
  if (observed.instrument == 0u) {
    return false;
  }
  const auto sit = score_id_to_idx_.find(score_id);
  if (sit == score_id_to_idx_.end()) {
    return false;
  }
  const uint32_t usi = static_cast<uint32_t>(sit->second);
  return std::binary_search(
      all_inst_to_scores_.begin(), all_inst_to_scores_.end(),
      FlatInstScore{observed.instrument, usi, observed.chip},
      [](const FlatInstScore &a, const FlatInstScore &b) {
        if (a.instrument != b.instrument)
          return a.instrument < b.instrument;
        if (a.chip != b.chip)
          return a.chip < b.chip;
        return a.score_idx < b.score_idx;
      });
}

bool LaneRouter::part_plays_note(const CatalogSequence &seq,
                                 const NoteEvent &observed) const {
  if (!score_matches_note(seq.score_id, observed) &&
      !score_uses_instrument(seq.score_id, observed)) {
    return false;
  }
  const auto sit = score_id_to_idx_.find(seq.score_id);
  if (!seq.part_id.has_value() || !score_is_divided_[sit->second]) {
    return true;
  }
  // The closest notes of the score say whose it is: first the ones that match
  // it, then the ones of its instrument, and among them the ones on its
  // channel, for two parts that play the same.
  int closest = -1;
  bool own = false;
  bool part_has_notes = false;
  for (const auto &n : catalog_.score_at(sit->second)->notes) {
    const bool of_part = n.part_id == *seq.part_id;
    part_has_notes = part_has_notes || of_part;
    const bool same_instrument =
        n.chip == observed.chip && observed.instrument != 0u &&
        (n.instrument == observed.instrument ||
         std::any_of(n.variants.begin(), n.variants.end(), [&](const auto &v) {
           return v.instrument == observed.instrument;
         }));
    const bool matches = match_note(n, observed).matched;
    if (!matches && !same_instrument) {
      continue;
    }
    const int closeness =
        (matches ? 2 : 0) +
        (n.chip == observed.chip && n.channel == observed.channel ? 1 : 0);
    if (closeness > closest) {
      closest = closeness;
      own = false;
    }
    // A note of no part belongs to all of them.
    own = own || (closeness == closest && (of_part || n.part_id == 0u));
  }
  return own || !part_has_notes;
}

bool LaneRouter::plays_without_hd(const NoteEvent &observed) const {
  const auto silent = [&](const ActiveSequenceState &s) {
    const auto *seq = catalog_.find_sequence(s.sequence_id);
    return seq != nullptr && seq->hd_asset_path.empty() &&
           score_matches_note(seq->score_id, observed);
  };
  const auto any = [&](const std::vector<ActiveSequenceState> &list) {
    return std::any_of(list.begin(), list.end(), silent);
  };
  return (main_piece_.has_value() && any(main_piece_->active_parts)) ||
         (secondary_piece_.has_value() &&
          any(secondary_piece_->active_parts)) ||
         any(independents_) || any(effects_) ||
         (voice_.has_value() && silent(*voice_));
}

bool LaneRouter::sequence_mutes_note(const ActiveSequenceState &seq_state,
                                     const NoteEvent &observed) const {
  if (!seq_state.hd_playing && !seq_state.fading_out) {
    return false;
  }
  const auto *seq = catalog_.find_sequence(seq_state.sequence_id);
  if (seq == nullptr || seq->hd_asset_path.empty()) {
    return false;
  }
  // Sharing an instrument is not enough to take a note that another one, whose
  // original sounds, expects.
  if (!score_matches_note(seq->score_id, observed) &&
      plays_without_hd(observed)) {
    return false;
  }
  return part_plays_note(*seq, observed);
}

std::optional<std::pair<LaneKind, std::string>>
LaneRouter::attribute_to_active(const NoteEvent &observed) const {
  auto check_piece = [&](const std::optional<ActivePieceState> &p)
      -> std::optional<std::pair<LaneKind, std::string>> {
    if (!p.has_value() || !p->tracked) {
      return std::nullopt;
    }
    const auto *piece = catalog_.find_piece(p->piece_id);
    if (piece != nullptr && score_matches_note(piece->score_id, observed)) {
      return std::make_pair(piece->lane, piece->id);
    }
    for (const auto &part : p->active_parts) {
      const auto *seq = catalog_.find_sequence(part.sequence_id);
      if (seq != nullptr && score_matches_note(seq->score_id, observed)) {
        return std::make_pair(part.lane, p->piece_id);
      }
    }
    return std::nullopt;
  };

  if (auto r = check_piece(main_piece_)) {
    return r;
  }
  if (auto r = check_piece(secondary_piece_)) {
    return r;
  }
  for (const auto &indep : independents_) {
    const auto *seq = catalog_.find_sequence(indep.sequence_id);
    if (seq != nullptr && score_matches_note(seq->score_id, observed)) {
      return std::make_pair(LaneKind::main_music, indep.sequence_id);
    }
  }
  for (const auto &eff : effects_) {
    const auto *seq = catalog_.find_sequence(eff.sequence_id);
    if (seq != nullptr && score_matches_note(seq->score_id, observed)) {
      return std::make_pair(LaneKind::effects, eff.sequence_id);
    }
  }
  if (voice_.has_value()) {
    const auto *seq = catalog_.find_sequence(voice_->sequence_id);
    if (seq != nullptr && score_matches_note(seq->score_id, observed)) {
      return std::make_pair(LaneKind::voices, voice_->sequence_id);
    }
  }
  return std::nullopt;
}

std::vector<LaneRouter::HeldChannel>
LaneRouter::channels_of_effects(const GameTick frame_tick) const {
  std::vector<HeldChannel> out;
  const auto add = [&](const ActiveSequenceState &s) {
    const auto *seq = catalog_.find_sequence(s.sequence_id);
    const auto *score =
        seq != nullptr ? catalog_.find_score(seq->score_id) : nullptr;
    if (score == nullptr || score->notes.empty() ||
        frame_tick < s.first_note_tick) {
      return;
    }
    const GameTick base = score->notes.front().start_tick;
    const GameTick now = frame_tick - s.first_note_tick + base;
    std::map<std::pair<uint8_t, uint8_t>, std::pair<GameTick, GameTick>> spans;
    for (const auto &n : score->notes) {
      const GameTick end = n.end_tick == UINT64_MAX ? n.start_tick : n.end_tick;
      const auto [it, added] =
          spans.try_emplace({n.chip, n.channel}, n.start_tick, end);
      it->second.second = std::max(it->second.second, end);
    }
    for (const auto &[channel, span] : spans) {
      if (span.first <= now && now <= span.second) {
        out.push_back({channel.first, channel.second,
                       s.first_note_tick + (span.first - base)});
      }
    }
  };
  std::for_each(effects_.begin(), effects_.end(), add);
  if (voice_.has_value()) {
    add(*voice_);
  }
  return out;
}

std::vector<PlayingCopy> LaneRouter::playing_copies() const {
  std::vector<PlayingCopy> out;
  for (const auto &s : effects_) {
    out.push_back({s.piece_id, s.sequence_id, s.first_note_tick});
  }
  if (voice_.has_value()) {
    out.push_back(
        {voice_->piece_id, voice_->sequence_id, voice_->first_note_tick});
  }
  return out;
}

bool LaneRouter::effect_or_voice_plays(const NoteEvent &observed) const {
  const auto plays = [&](const ActiveSequenceState &s) {
    const auto *seq = catalog_.find_sequence(s.sequence_id);
    return seq != nullptr && score_matches_note(seq->score_id, observed);
  };
  return std::any_of(effects_.begin(), effects_.end(), plays) ||
         (voice_.has_value() && plays(*voice_));
}

std::optional<LaneKind>
LaneRouter::unique_catalog_lane(const NoteEvent &observed) const {
  uint8_t combined_mask = 0u;
  auto check_score = [&](const size_t si) -> bool {
    const uint8_t s_mask = score_lane_mask_[si];
    if (s_mask == 0u || (combined_mask | s_mask) == combined_mask) {
      return true;
    }
    const auto &sc = catalog_.scores()[si];
    for (const auto &sn : sc.notes) {
      if (match_note(sn, observed).matched) {
        combined_mask |= s_mask;
        // Multiple distinct lanes -> not unique.
        if ((combined_mask & (combined_mask - 1u)) != 0u) {
          return false;
        }
        break;
      }
    }
    return true;
  };
  auto it_sig = std::lower_bound(
      sig_to_scores_.begin(), sig_to_scores_.end(),
      FlatSigScore{observed.signature, 0, observed.initial_pitch},
      [](const FlatSigScore &e, const FlatSigScore &k) {
        if (e.signature != k.signature)
          return e.signature < k.signature;
        return e.pitch < k.pitch;
      });
  for (; it_sig != sig_to_scores_.end() &&
         it_sig->signature == observed.signature &&
         it_sig->pitch == observed.initial_pitch;
       ++it_sig) {
    const uint8_t s_mask = score_lane_mask_[it_sig->score_idx];
    if (s_mask != 0u) {
      combined_mask |= s_mask;
      if ((combined_mask & (combined_mask - 1u)) != 0u) {
        return std::nullopt;
      }
    }
  }
  auto it_inst = std::lower_bound(
      inst_to_scores_.begin(), inst_to_scores_.end(),
      std::pair<uint64_t, uint8_t>{observed.instrument, observed.chip},
      [](const FlatInstScore &e, const std::pair<uint64_t, uint8_t> &k) {
        if (e.instrument != k.first)
          return e.instrument < k.first;
        return e.chip < k.second;
      });
  for (; it_inst != inst_to_scores_.end() &&
         it_inst->instrument == observed.instrument &&
         it_inst->chip == observed.chip;
       ++it_inst) {
    if (!check_score(it_inst->score_idx)) {
      return std::nullopt;
    }
  }
  if (combined_mask == 0u) {
    return std::nullopt;
  }
  for (uint8_t l = 0; l < 4; ++l) {
    if (combined_mask == (1u << l)) {
      return static_cast<LaneKind>(l);
    }
  }
  return std::nullopt;
}

FrameDecisions LaneRouter::evaluate_frame(
    const uint32_t frame, const GameTick tick,
    const std::vector<NoteEvent> &events, std::vector<Decision> frame_decisions,
    const std::string &leading_candidate_piece_id,
    const std::optional<LaneKind> leading_candidate_lane) const {
  FrameDecisions result;
  result.frame = frame;
  result.tick = tick;
  result.decisions = arbitrate_frame_decisions(std::move(frame_decisions));
  result.attributions.reserve(events.size());

  const CatalogPiece *incoming_main_piece =
      main_piece_.has_value() ? catalog_.find_piece(main_piece_->piece_id)
                              : nullptr;
  const CatalogPiece *outgoing_main_piece =
      outgoing_main_crossfade_.has_value()
          ? catalog_.find_piece(outgoing_main_crossfade_->piece_id)
          : nullptr;

  const auto note_is_muted = [&](const NoteEvent &ev) -> bool {
    bool muted = false;
    auto check_list = [&](const std::vector<ActiveSequenceState> &list) {
      for (const auto &s : list) {
        if (sequence_mutes_note(s, ev)) {
          muted = true;
          return;
        }
      }
    };

    if (main_piece_.has_value()) {
      check_list(main_piece_->active_parts);
    }
    if (!muted && secondary_piece_.has_value()) {
      check_list(secondary_piece_->active_parts);
    }
    if (!muted) {
      check_list(independents_);
    }
    if (!muted) {
      check_list(effects_);
    }
    if (!muted && voice_.has_value() && sequence_mutes_note(*voice_, ev)) {
      muted = true;
    }
    // Outgoing crossfade mutes notes matching outgoing piece and NOT incoming
    // piece (RF-1.3), except those of a part that has no HD to fade.
    const auto fades = [&](const ActiveSequenceState &s) {
      const auto *seq = catalog_.find_sequence(s.sequence_id);
      return seq != nullptr && !seq->hd_asset_path.empty() &&
             part_plays_note(*seq, ev);
    };
    if (!muted && outgoing_main_piece != nullptr &&
        (outgoing_main_crossfade_->active_parts.empty() ||
         std::any_of(outgoing_main_crossfade_->active_parts.begin(),
                     outgoing_main_crossfade_->active_parts.end(), fades)) &&
        score_matches_note(outgoing_main_piece->score_id, ev)) {
      const bool matches_incoming =
          incoming_main_piece != nullptr &&
          score_matches_note(incoming_main_piece->score_id, ev);
      if (!matches_incoming) {
        muted = true;
      }
    }
    return muted;
  };

  for (const auto &ev : events) {
    NoteAttribution attr;
    attr.chip = ev.chip;
    attr.channel = ev.channel;
    attr.signature = ev.signature;

    // 1. Attribution (RF-9.4, RF-9.5).
    if (auto active_owner = attribute_to_active(ev)) {
      attr.lane = active_owner->first;
      attr.owner_piece_id = active_owner->second;
    } else if (leading_candidate_lane.has_value()) {
      attr.lane = *leading_candidate_lane;
      attr.owner_piece_id = leading_candidate_piece_id;
    } else if (auto unique_lane = unique_catalog_lane(ev)) {
      attr.lane = *unique_lane;
    } else {
      attr.lane = LaneKind::effects;
    }

    // 2. Per-note muting (RF-1.7, RF-1.3).
    const bool muted = note_is_muted(ev);

    attr.muted = muted;
    if (muted) {
      result.mute_mask |= ayther_chan_bit(ev.chip, ev.channel);
    }
    result.attributions.push_back(std::move(attr));
  }

  // Also mute channels whose already-sounding note belongs to an active HD
  // piece or sequence (e.g. notes started during the opening window, sustained
  // chords, PSG legato, or DAC).
  for (size_t i = 0; i < active_notes_.size(); ++i) {
    const auto &active = active_notes_[i];
    if (active.has_value() && (held_notes_[i] || note_is_muted(*active))) {
      result.mute_mask |= ayther_chan_bit(active->chip, active->channel);
    }
  }

  return result;
}

} // namespace ayther::audio_recognition
