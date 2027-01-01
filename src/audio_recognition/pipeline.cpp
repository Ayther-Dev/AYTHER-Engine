#include "audio_recognition/pipeline.hpp"

#include "audio_recognition/note_match.hpp"

#include <algorithm>

namespace ayther::audio_recognition {

namespace {
/// A dynamic part that enters after its attack (RF-5.5).
constexpr uint32_t kPartEntryFadeMs = 5;
} // namespace

RecognitionPipeline::RecognitionPipeline(const Catalog &catalog,
                                         const uint32_t session_fps_num,
                                         const uint32_t session_fps_den,
                                         const uint32_t sample_rate,
                                         const GameTick tolerance_ticks)
    : catalog_(catalog), session_fps_num_(session_fps_num),
      session_fps_den_(session_fps_den), sample_rate_(sample_rate),
      tolerance_ticks_(tolerance_ticks),
      order_(std::make_unique<OrderTracker>(catalog)),
      opening_(catalog, tolerance_ticks), lanes_(catalog, tolerance_ticks),
      late_entry_(catalog, session_fps_num, session_fps_den, sample_rate,
                  tolerance_ticks),
      memories_(tolerance_ticks),
      game_volume_(session_fps_num, session_fps_den),
      rivals_(catalog, session_fps_num, session_fps_den, tolerance_ticks),
      layers_(catalog, session_fps_num, session_fps_den, tolerance_ticks,
              *order_) {
  opening_.set_order(order_.get());
  lifecycle_.state.pack_content_identity = catalog_.content_identity();
}

GameTick RecognitionPipeline::opening_elapsed(const std::string &piece_id,
                                              const GameTick anchor_tick,
                                              const GameTick frame_tick) const {
  const CatalogPiece *piece = catalog_.find_piece(piece_id);
  const CatalogScore *score =
      piece != nullptr ? catalog_.find_score(piece->score_id) : nullptr;
  if (score == nullptr || score->notes.empty() || frame_tick <= anchor_tick)
    return 0;
  // The cursor is for the next frame; this one is a frame before.
  return opening_cursor(piece_id, anchor_tick + 1, frame_tick) -
         score->notes.front().start_tick;
}

std::vector<bool> RecognitionPipeline::notes_heard_at(
    const std::string &piece_id, const GameTick score_tick,
    const std::vector<NoteEvent> &events) const {
  const CatalogPiece *piece = catalog_.find_piece(piece_id);
  const CatalogScore *score =
      piece != nullptr ? catalog_.find_score(piece->score_id) : nullptr;
  if (score == nullptr) {
    return {};
  }
  std::vector<bool> heard(score->notes.size(), false);
  for (size_t ni = 0; ni < heard.size(); ++ni) {
    const auto &sn = score->notes[ni];
    const GameTick apart = sn.start_tick > score_tick
                               ? sn.start_tick - score_tick
                               : score_tick - sn.start_tick;
    heard[ni] =
        apart <= tolerance_ticks_ &&
        std::any_of(events.begin(), events.end(), [&](const NoteEvent &ev) {
          return ev.kind == NoteEventKind::note_on &&
                 match_note(sn, ev).matched;
        });
  }
  return heard;
}

GameTick RecognitionPipeline::opening_cursor(const std::string &piece_id,
                                             const GameTick anchor_tick,
                                             const GameTick frame_tick) const {
  // The opening's first note sounded at game tick `anchor_tick`, which is
  // the score's first tick. The tracker first runs on the next frame, and
  // compares before it advances: it starts where the score will be then, the
  // game time since the anchor in capture ticks, rounded.
  const CatalogPiece *piece = catalog_.find_piece(piece_id);
  const CatalogScore *score =
      piece != nullptr ? catalog_.find_score(piece->score_id) : nullptr;
  return score != nullptr ? score_cursor(*score, anchor_tick, frame_tick,
                                         session_fps_num_, session_fps_den_)
                          : 0;
}

void RecognitionPipeline::change_to_rival(const uint32_t frame,
                                          const GameTick frame_tick,
                                          const RivalSwitch &to,
                                          std::vector<Decision> &decisions) {
  constexpr uint32_t kDefaultCrossfadeMs = 50;
  const CatalogPiece *piece = catalog_.find_piece(to.piece_id);
  const CatalogScore *score =
      piece != nullptr ? catalog_.find_score(piece->score_id) : nullptr;
  if (score == nullptr || score->notes.empty() ||
      !lanes_.main_piece().has_value()) {
    return;
  }
  const std::string replaced = lanes_.main_piece()->piece_id;
  lanes_.release_held_notes();
  const uint32_t fade_ms =
      piece->crossfade_ms > 0 ? piece->crossfade_ms : kDefaultCrossfadeMs;
  const GameTick first = score->notes.front().start_tick;
  memories_.on_piece_started(LaneKind::main_music, to.piece_id);
  order_->undo_main();
  order_->main_opened(to.piece_id);
  auto p_decs =
      lanes_.open_piece(frame, frame_tick, to.piece_id, true, fade_ms);
  for (auto &d : p_decs) {
    if (d.kind == DecisionKind::replace_piece) {
      d.fade_ms = fade_ms;
      d.score_tick = to.cursor_tick;
      d.opening_elapsed = to.cursor_tick > first ? to.cursor_tick - first : 0;
    }
    decisions.push_back(std::move(d));
  }
  const uint64_t fps = session_fps_den_ > 0
                           ? std::max(1U, session_fps_num_ / session_fps_den_)
                           : 60U;
  crossfade_end_tick_ = frame_tick + (fade_ms * fps + 999U) / 1000U;
  main_tracker_.emplace(catalog_, to.piece_id, true, to.cursor_tick,
                        session_fps_num_, session_fps_den_, tolerance_ticks_,
                        lifecycle_.session_tempo.confirmed_ratio_q32);
  main_tracker_->mark_opening_heard();
  for (auto &d : main_tracker_->enter_heard_parts(frame, frame_tick, to.heard,
                                                  to.cursor_tick, fade_ms)) {
    decisions.push_back(std::move(d));
  }
  verifying_opening_ = false;
  opening_.discard_windows_of(to.piece_id);
  opening_.trust_single_notes();
  late_entry_.reset();
  if (trace_ != nullptr) {
    trace_->push(trace_correction(frame, to, replaced));
  }
}

void RecognitionPipeline::trace_frame(const uint32_t frame,
                                      const std::vector<NoteEvent> &events,
                                      const FrameDecisions &decided,
                                      const std::string &previous_main,
                                      const std::string &previous_voice) {
  std::string new_effect;
  for (const auto &d : decided.decisions) {
    if (d.kind == DecisionKind::open_effect) {
      new_effect = d.sequence_id;
    }
  }
  for (const auto &d : decided.decisions) {
    AudioTraceRecord r = trace_decision(d);
    const auto add_active = [&](const ActiveSequenceState &s) {
      AudioTraceCandidate c;
      c.piece_id = s.sequence_id;
      c.lane = static_cast<uint8_t>(s.lane);
      c.priority = s.priority;
      r.candidates.push_back(std::move(c));
    };
    switch (d.kind) {
    case DecisionKind::replace_piece:
      r.rival_id = previous_main;
      break;
    case DecisionKind::close_piece:
      if (!close_code_.empty()) {
        r.code = close_code_;
      }
      if (close_missing_.has_value()) {
        r.has_expected = true;
        r.expected = trace_note(*close_missing_);
      }
      break;
    case DecisionKind::replace_voice:
      r.rival_id = previous_voice;
      break;
    case DecisionKind::reject_voice_lower_priority:
      r.rival_id = previous_voice;
      if (lanes_.voice().has_value()) {
        add_active(*lanes_.voice());
      }
      break;
    case DecisionKind::drop_effect:
      // The effects that filled the lane, with their priorities.
      for (const auto &e : lanes_.effects()) {
        add_active(e);
      }
      break;
    case DecisionKind::cut_effect_copy:
      r.rival_id = new_effect;
      break;
    default:
      break;
    }
    trace_->push(std::move(r));
  }
  if (!trace_->heard()) {
    return;
  }
  // `attributions` has one entry per event, in order.
  for (size_t i = 0; i < events.size() && i < decided.attributions.size();
       ++i) {
    if (events[i].kind != NoteEventKind::note_on) {
      continue;
    }
    const auto &a = decided.attributions[i];
    AudioTraceRecord r;
    r.frame = frame;
    r.stage = AudioTraceStage::note;
    r.code = !events[i].trusted         ? "TRACE_NOTE_UNTRUSTED"
             : a.owner_piece_id.empty() ? "TRACE_NOTE_UNCLAIMED"
                                        : "TRACE_NOTE_OWNED";
    r.lane = static_cast<uint8_t>(a.lane);
    r.piece_id = a.owner_piece_id;
    r.muted = a.muted;
    r.has_note = true;
    r.note = trace_note(events[i]);
    trace_->push(std::move(r));
  }
}

void RecognitionPipeline::reset() {
  close_code_ = {};
  close_missing_.reset();
  resume_ambiguous_traced_ = false;
  opening_.reset();
  lanes_.reset();
  late_entry_.reset();
  memories_.on_state_restore_or_reset();
  next_section_.on_state_restore_or_reset();
  game_volume_.reset();
  main_tracker_.reset();
  taken_.clear();
  unknown_.clear();
  verifying_opening_ = false;
  rivals_.clear();
  crossfade_end_tick_.reset();
  layers_.reset();
  order_->forget();
}

void RecognitionPipeline::on_game_reset() {
  reset();
  order_->rewind();
  lifecycle_.on_game_reset();
}

void RecognitionPipeline::remember_next_section(const std::string &ended_id,
                                                const GameTick frame_tick) {
  const CatalogPiece *next = catalog_.find_piece(order_->next_after(ended_id));
  const CatalogScore *score =
      next != nullptr ? catalog_.find_score(next->score_id) : nullptr;
  next_section_.on_state_restore_or_reset();
  if (score == nullptr || score->notes.empty()) {
    return;
  }
  AudioMemoryEntry mem;
  mem.owner_id = next->id;
  mem.lane = next->lane;
  mem.score = score;
  mem.detention_tick = score->notes.front().start_tick;
  mem.closed_frame_tick = frame_tick;
  mem.sample_rate = sample_rate_;
  mem.max_score_tick = score->notes.back().start_tick;
  next_section_.save_memory(std::move(mem));
}

void RecognitionPipeline::observe_taken_channels(
    const GameTick frame_tick, const std::vector<NoteEvent> &events,
    const std::vector<bool> &explained) {
  if (!main_tracker_.has_value()) {
    taken_.clear();
    unknown_.clear(); // no music to take them from
    return;
  }
  std::erase_if(taken_, [&](const auto &t) {
    return t.second.ended.has_value() &&
           frame_tick > *t.second.ended + tolerance_ticks_;
  });
  for (size_t ei = 0; ei < events.size(); ++ei) {
    const auto &ev = events[ei];
    const std::pair channel{ev.chip, ev.channel};
    if (ev.kind == NoteEventKind::note_off) {
      if (const auto it = taken_.find(channel); it != taken_.end()) {
        it->second.ended = frame_tick;
      }
    } else if (ev.kind == NoteEventKind::note_on) {
      if (ei < explained.size() && explained[ei]) {
        taken_.erase(channel);
      } else {
        const auto it = taken_.find(channel);
        const GameTick since =
            it != taken_.end() ? it->second.since : frame_tick;
        taken_[channel] = {lanes_.effect_or_voice_plays(ev)
                               ? OccupationKind::known_shorter
                               : OccupationKind::unknown_or_longer_or_untrusted,
                           std::nullopt, since};
      }
    }
  }
}

PipelineFrameResult RecognitionPipeline::process_frame(
    const uint32_t frame, const GameTick frame_tick,
    const std::vector<NoteEvent> &events, const ConditionValues &conditions,
    const std::vector<ChannelOccupation> &occupied_channels,
    const std::vector<ChannelIntensitySample> &intensity_samples) {
  PipelineFrameResult out;
  std::vector<Decision> pending_decisions;
  std::string previous_main;
  std::string previous_voice;
  if (trace_ != nullptr) {
    close_code_ = {};
    close_missing_.reset();
    if (lanes_.main_piece().has_value()) {
      previous_main = lanes_.main_piece()->piece_id;
    }
    if (lanes_.voice().has_value()) {
      previous_voice = lanes_.voice()->sequence_id;
    }
  }

  // 1. Game volume (RF-9.7).
  out.game_volume_factor = game_volume_.process_frame(intensity_samples);
  out.game_volume_eighth_db = game_volume_.current_eighth_db();
  out.hd_playback_allowed = hd_enabled_ && lifecycle_.hd_playback_allowed();

  // The channels another sound took from the music (RF-7.5). The effects and
  // voices of the pack come first: how long they last is known.
  std::vector<ChannelOccupation> occupied = occupied_channels;
  for (const auto &c : lanes_.channels_of_effects(frame_tick)) {
    occupied.push_back(
        {c.chip, c.channel, OccupationKind::known_shorter, c.since});
  }
  for (const auto &[channel, taken] : taken_) {
    occupied.push_back(
        {channel.first, channel.second, taken.kind, taken.since});
  }

  // A channel whose instrument is unknown says nothing, not even that a note is
  // missing (RF-3.1).
  for (const auto &ev : events) {
    if (ev.trusted) {
      unknown_.erase({ev.chip, ev.channel});
    } else if (ev.kind == NoteEventKind::note_on) {
      unknown_.insert({ev.chip, ev.channel});
    }
  }
  for (const auto &[chip, channel] : unknown_) {
    occupied.push_back(
        {chip, channel, OccupationKind::unknown_or_longer_or_untrusted, 0});
  }

  // 2. Active tracker step (RF-7).
  std::vector<bool> explained; // RF-5.2
  if (crossfade_end_tick_.has_value() && frame_tick >= *crossfade_end_tick_) {
    lanes_.finish_main_crossfade();
    crossfade_end_tick_.reset();
  }
  if (main_tracker_.has_value() && main_tracker_->is_active() &&
      rivals_.watching()) {
    if (const auto to = rivals_.process_frame(events); to.has_value()) {
      change_to_rival(frame, frame_tick, *to, pending_decisions);
    }
  }
  if (main_tracker_.has_value() && main_tracker_->is_active()) {
    const bool was_provisional = main_tracker_->is_provisional();
    auto step = main_tracker_->process_frame(
        frame, frame_tick, events, occupied, lifecycle_.session_tempo);
    // Its notes stopped coming, and one it tied with fits better.
    if (step.closed && !step.end_of_score_tail) {
      if (auto to = rivals_.concede(); to.has_value()) {
        step.closed = false;
        step.decisions.clear();
        change_to_rival(frame, frame_tick, *to, pending_decisions);
      }
    }
    const bool jumped = std::any_of(
        step.decisions.begin(), step.decisions.end(), [](const Decision &d) {
          return d.kind == DecisionKind::relocate ||
                 d.kind == DecisionKind::loop_wrap;
        });
    for (auto &d : step.decisions) {
      pending_decisions.push_back(std::move(d));
    }
    explained = std::move(step.explained);
    if (verifying_opening_ && !opening_deviated_) {
      opening_deviated_ = main_tracker_->last_missing_note() != nullptr;
      for (size_t i = 0; i < events.size(); ++i) {
        opening_deviated_ =
            opening_deviated_ ||
            (events[i].kind == NoteEventKind::note_on && events[i].trusted &&
             !(i < explained.size() && explained[i]));
      }
    }
    // It jumped inside its score: its rivals jump with it.
    if (!step.closed && rivals_.watching() && jumped) {
      rivals_.rebase(main_tracker_->cursor_tick());
    }
    // D-8: with no variant for the game's tempo and `no_variant = original`,
    // the HD goes and the original sounds, so the piece mutes nothing.
    if (!step.closed)
      lanes_.set_main_tempo_fallback(step.tempo_mode ==
                                     TempoMode::original_fallback);
    if (step.closed && trace_ != nullptr) {
      close_code_ = step.end_of_score_tail ? "TRACE_CLOSED_END_OF_SCORE"
                                           : "TRACE_CLOSED_NOTES_MISSING";
      if (const ScoreNote *missing = main_tracker_->last_missing_note();
          missing != nullptr && !step.end_of_score_tail) {
        close_missing_ = *missing;
      }
    }
    if (step.closed && step.end_of_score_tail) {
      opening_.discard_explained_windows();
      rivals_.clear();
    }
    if (step.closed && lanes_.main_piece().has_value()) {
      const std::string closed_id = lanes_.main_piece()->piece_id;
      const auto *piece = catalog_.find_piece(closed_id);
      if (!step.end_of_score_tail) {
        lanes_.release_held_notes();
      }
      if (was_provisional && !step.end_of_score_tail) {
        // It was not its start: there is nothing to come back to.
        opening_.distrust_single_note(closed_id);
        order_->undo_main();
      } else if (piece != nullptr) {
        AudioMemoryEntry mem;
        mem.owner_id = closed_id;
        mem.is_piece = true;
        mem.lane = piece->lane;
        mem.score = catalog_.find_score(piece->score_id);
        mem.detention_tick = step.detention_tick;
        // It stopped where it was last heard, not when it was given up.
        mem.closed_frame_tick = main_tracker_->last_heard_frame_tick();
        mem.sample_rate = sample_rate_;
        if (mem.score != nullptr && !mem.score->notes.empty()) {
          mem.max_score_tick = mem.score->notes.back().start_tick;
        }
        memories_.save_memory(std::move(mem));
      }
      if (step.end_of_score_tail) {
        remember_next_section(closed_id, frame_tick);
      }
      lanes_.close_piece(LaneKind::main_music, closed_id);
      main_tracker_.reset();
      verifying_opening_ = false;
    }
  }

  // Goes on with a piece at the position a memory gives.
  const auto resume_main = [&](ResumptionResult &res, const bool next) {
    // The openings already heard are this same pass, not a new start.
    opening_.discard_windows_of(res.owner_id);
    if (next) {
      order_->main_opened(res.owner_id);
    } else {
      order_->main_found(res.owner_id);
    }
    const auto heard = notes_heard_at(res.owner_id, res.score_tick, events);
    const CatalogScore *score =
        catalog_.find_score(catalog_.find_piece(res.owner_id)->score_id);
    explained.assign(events.size(), false);
    for (size_t ei = 0; ei < events.size(); ++ei) {
      for (size_t ni = 0; ni < heard.size() && !explained[ei]; ++ni) {
        explained[ei] = heard[ni] &&
                        events[ei].kind == NoteEventKind::note_on &&
                        match_note(score->notes[ni], events[ei]).matched;
      }
    }
    auto open_decs = lanes_.open_piece(frame, frame_tick, res.owner_id);
    for (auto &d : open_decs) {
      pending_decisions.push_back(std::move(d));
    }
    for (auto &d : res.decisions) {
      pending_decisions.push_back(std::move(d));
    }
    // It first runs on the next frame (see opening_cursor).
    main_tracker_.emplace(catalog_, res.owner_id, true, res.score_tick + 1,
                          session_fps_num_, session_fps_den_, tolerance_ticks_,
                          lifecycle_.session_tempo.confirmed_ratio_q32);
    for (auto &d : main_tracker_->enter_heard_parts(
             frame, frame_tick, heard, res.score_tick, res.fade_ms)) {
      pending_decisions.push_back(std::move(d));
    }
    if (rivals_.chosen_id() == res.owner_id) {
      rivals_.rebase(res.score_tick + 1);
    } else {
      rivals_.clear();
    }
  };

  bool resume_pending = false;
  // 3. Resumption from memory when no main piece is active (RF-8.2).
  if (!lanes_.main_piece().has_value() && !memories_.entries().empty()) {
    const std::string mem_id = memories_.entries().front().owner_id;
    auto res = memories_.try_resume(frame, frame_tick, mem_id, events);
    resume_pending = res.ambiguous_waiting || res.resumed;
    if (trace_ != nullptr) {
      const bool ambiguous_now =
          res.ambiguous_waiting && !resume_ambiguous_traced_;
      resume_ambiguous_traced_ = res.ambiguous_waiting;
      if (ambiguous_now || res.memory_discarded) {
        AudioTraceRecord r;
        r.frame = frame;
        r.stage = AudioTraceStage::resumption;
        r.verdict = res.memory_discarded ? AudioTraceVerdict::rejected
                                         : AudioTraceVerdict::waiting;
        r.code = res.memory_discarded ? "TRACE_RESUME_DISCARDED"
                                      : "TRACE_RESUME_AMBIGUOUS";
        r.piece_id = mem_id;
        trace_->push(std::move(r));
      }
    }
    if (res.resumed) {
      resume_main(res, false);
    }
  }

  // 3b. A section ended and the order says which one follows (D-33): the window
  // goes on there. A sound may cover its start, or the game may stop the music
  // right then, so it is found as after a stop, from its first note on.
  if (main_tracker_.has_value()) {
    if (!next_section_.entries().empty()) {
      next_section_.on_state_restore_or_reset();
    }
  } else if (!next_section_.entries().empty()) {
    auto res = next_section_.try_resume(
        frame, frame_tick, next_section_.entries().front().owner_id, events);
    if (res.resumed) {
      memories_.on_piece_started(LaneKind::main_music, res.owner_id);
      resume_main(res, true);
    }
  }

  // 4. Opening recognition (RF-5).
  const std::string active_main_id = lanes_.main_piece().has_value()
                                         ? lanes_.main_piece()->piece_id
                                         : std::string{};
  const auto open_res = opening_.process_frame(
      frame, frame_tick, events, active_main_id, explained, resume_pending,
      main_tracker_.has_value() ? &*main_tracker_ : nullptr, occupied,
      lanes_.playing_copies());
  for (const auto &ex : open_res.excess_decisions) {
    pending_decisions.push_back(ex);
  }
  // Late entry looks for the music's position when none is followed (RF-6),
  // and also while the opening of the one followed is not verified: a single
  // note may be another one inside the piece.
  const bool following = lanes_.main_piece().has_value();
  // Too many of its notes do not come: it may be in another place. Late entry
  // looks for it, and the piece stays until it is found (RF-7.13).
  const bool misplaced = following && !main_tracker_->fits();
  if (following && !verifying_opening_ && !misplaced) {
    late_entry_.reset();
  }
  const bool opens_music =
      open_res.decided && open_res.lane == LaneKind::main_music;
  // While every note is the expected one it only listens (D-32).
  const bool listen_only = following ? !opening_deviated_ && !misplaced
                                     : opens_music && open_res.provisional;
  late_entry_.set_trace(listen_only ? nullptr : trace_);
  LateEntryResult late_res;
  if ((!following || verifying_opening_ || misplaced) &&
      (!opens_music || open_res.provisional)) {
    uint32_t covered = 0;
    for (const auto &o : occupied) {
      covered |= ayther_chan_bit(o.chip, o.channel);
    }
    // Only pieces: an independent Sequence waits for its next start.
    late_res = late_entry_.process_frame(frame, frame_tick, events,
                                         LaneKind::main_music, true, false,
                                         covered, misplaced);
  }
  bool enter_late = late_res.decided && late_res.is_piece;
  if (enter_late && following) {
    const bool same = late_res.owner_id == active_main_id;
    const GameTick at = main_tracker_->cursor_tick();
    // The tracker already moved to the next frame.
    const GameTick found = late_res.score_tick + 1;
    const bool in_place =
        same && (at > found ? at - found : found - at) <= tolerance_ticks_;
    enter_late =
        !in_place && (misplaced || (opening_deviated_ &&
                                    (same || main_tracker_->is_provisional())));
    verifying_opening_ = verifying_opening_ && !in_place;
  }

  if (open_res.decided && !(opens_music && enter_late)) {
    if (open_res.lane == LaneKind::effects) {
      for (const auto &seq : catalog_.sequences()) {
        if (seq.piece_id == open_res.piece_id || seq.id == open_res.piece_id) {
          auto eff_decs = lanes_.open_effect(frame, frame_tick, seq.id,
                                             open_res.anchor_tick);
          for (auto &d : eff_decs) {
            pending_decisions.push_back(std::move(d));
          }
          break;
        }
      }
    } else if (open_res.lane == LaneKind::voices) {
      for (const auto &seq : catalog_.sequences()) {
        if (seq.piece_id == open_res.piece_id || seq.id == open_res.piece_id) {
          auto v_decs = lanes_.open_voice(frame, frame_tick, seq.id,
                                          open_res.anchor_tick);
          for (auto &d : v_decs) {
            pending_decisions.push_back(std::move(d));
          }
          break;
        }
      }
    } else {
      memories_.on_piece_started(open_res.lane, open_res.piece_id);
      auto p_decs = lanes_.open_piece(frame, frame_tick, open_res.piece_id);
      for (auto &d : p_decs) {
        d.decided_by_priority = open_res.decided_by_priority;
        d.candidate_count = open_res.candidate_count;
        if (d.kind == DecisionKind::open_piece ||
            d.kind == DecisionKind::replace_piece ||
            d.kind == DecisionKind::restart_piece) {
          d.opening_elapsed = opening_elapsed(open_res.piece_id,
                                              open_res.anchor_tick, frame_tick);
        }
        pending_decisions.push_back(std::move(d));
      }
      if (open_res.lane == LaneKind::main_music) {
        order_->main_opened(open_res.piece_id);
        main_tracker_.emplace(
            catalog_, open_res.piece_id, true,
            opening_cursor(open_res.piece_id, open_res.anchor_tick, frame_tick),
            session_fps_num_, session_fps_den_, tolerance_ticks_,
            lifecycle_.session_tempo.confirmed_ratio_q32);
        main_tracker_->mark_opening_heard();
        const GameTick elapsed = opening_elapsed(
            open_res.piece_id, open_res.anchor_tick, frame_tick);
        const CatalogScore *score = catalog_.find_score(
            catalog_.find_piece(open_res.piece_id)->score_id);
        for (auto &d : main_tracker_->enter_heard_parts(
                 frame, frame_tick, open_res.heard,
                 score->notes.front().start_tick + elapsed,
                 elapsed > 0 ? kPartEntryFadeMs : 0)) {
          pending_decisions.push_back(std::move(d));
        }
        std::vector<RivalSeed> rivals;
        for (const auto &r : open_res.rivals) {
          rivals.push_back(
              {r.piece_id,
               opening_cursor(r.piece_id, r.anchor_tick, frame_tick), r.heard,
               r.unexplained});
        }
        rivals_.start({open_res.piece_id, main_tracker_->cursor_tick(),
                       open_res.heard, 0},
                      rivals);
        verifying_opening_ = open_res.provisional;
        opening_deviated_ = false;
        if (open_res.provisional) {
          main_tracker_->set_provisional();
        } else {
          opening_.trust_single_notes();
        }
      }
    }
  }
  if (enter_late) {
    // 5. Late entry (RF-6).
    verifying_opening_ = false;
    opening_.trust_single_notes();
    // The openings already heard are this same pass, not a new start.
    opening_.discard_windows_of(late_res.owner_id);
    memories_.on_piece_started(late_res.lane, late_res.owner_id);
    order_->main_found(late_res.owner_id);
    auto p_decs = lanes_.open_piece(frame, frame_tick, late_res.owner_id);
    for (auto &d : p_decs) {
      pending_decisions.push_back(std::move(d));
    }
    Decision ld;
    ld.frame = frame;
    ld.tick = frame_tick;
    ld.lane = late_res.lane;
    ld.piece_id = late_res.owner_id;
    ld.kind = DecisionKind::late_entry;
    ld.score_tick = late_res.score_tick;
    ld.hd_sample_pos = late_res.hd_sample_pos;
    ld.fade_ms = late_res.fade_ms;
    pending_decisions.push_back(std::move(ld));

    main_tracker_.emplace(catalog_, late_res.owner_id, true,
                          late_res.score_tick + 1, session_fps_num_,
                          session_fps_den_, tolerance_ticks_,
                          lifecycle_.session_tempo.confirmed_ratio_q32);
    for (auto &d : main_tracker_->enter_heard_parts(
             frame, frame_tick, late_res.heard, late_res.score_tick,
             late_res.fade_ms)) {
      pending_decisions.push_back(std::move(d));
    }
    for (auto &r : late_res.rivals) {
      ++r.cursor_tick; // they also run from the next frame
    }
    rivals_.start({late_res.owner_id, late_res.score_tick + 1, {}, 0},
                  late_res.rivals);
  }

  // The notes of a piece that opened on this frame are also its own.
  if (lanes_.main_piece().has_value() &&
      lanes_.main_piece()->started_frame == frame) {
    explained = lanes_.notes_of_main_piece(events);
  }
  observe_taken_channels(frame_tick, events, explained);

  // 5b. The Sequences that sound over the main piece (RF-1.9).
  if (!layers_.empty()) {
    layers_.process_frame(frame, frame_tick, events, std::move(explained),
                          occupied_channels, lifecycle_.session_tempo, lanes_,
                          pending_decisions, trace_);
  }

  (void)conditions;

  // 6. Arbitrate decisions + mute/attribute notes (RF-7.10, RF-9.4, RF-9.5).
  lanes_.observe_note_events(events);
  out.frame_decisions = lanes_.evaluate_frame(frame, frame_tick, events,
                                              std::move(pending_decisions));
  lanes_.hold_muted_notes();
  if (!out.hd_playback_allowed) {
    out.frame_decisions.mute_mask = 0u;
    for (auto &a : out.frame_decisions.attributions) {
      a.muted = false;
    }
  }

  // 7. Live SoundFont routing on uncovered channels (RF-12).
  out.soundfont =
      soundfont_.process_frame(events, out.frame_decisions.mute_mask);
  if (out.hd_playback_allowed) {
    out.frame_decisions.mute_mask |= out.soundfont.mute_mask;
  }

  for (auto &deviation : order_->take_deviations()) {
    if (trace_ != nullptr) {
      AudioTraceRecord r;
      r.frame = frame;
      r.stage = AudioTraceStage::tracking;
      r.code = "TRACE_OUT_OF_ORDER";
      r.piece_id = std::move(deviation.id);
      r.rival_id = std::move(deviation.expected);
      trace_->push(std::move(r));
    }
  }
  if (trace_ != nullptr) {
    trace_frame(frame, events, out.frame_decisions, previous_main,
                previous_voice);
  }

  // 8. Observation 2.0 (only when enabled, zero effect on decisions; RF-16,
  // RNF-1).
  if (observation_enabled_) {
    out.observations.reserve(out.frame_decisions.decisions.size());
    for (const auto &d : out.frame_decisions.decisions) {
      out.observations.push_back(to_observation_v2(d, out.game_volume_factor,
                                                   out.game_volume_eighth_db));
    }
  }

  return out;
}

} // namespace ayther::audio_recognition
