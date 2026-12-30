#include "audio_recognition/pipeline.hpp"

namespace ayther::audio_recognition {

RecognitionPipeline::RecognitionPipeline(const Catalog &catalog,
                                         const uint32_t session_fps_num,
                                         const uint32_t session_fps_den,
                                         const uint32_t sample_rate,
                                         const GameTick tolerance_ticks)
    : catalog_(catalog), session_fps_num_(session_fps_num),
      session_fps_den_(session_fps_den), sample_rate_(sample_rate),
      tolerance_ticks_(tolerance_ticks), opening_(catalog, tolerance_ticks),
      lanes_(catalog, tolerance_ticks),
      late_entry_(catalog, session_fps_num, session_fps_den, sample_rate,
                  tolerance_ticks),
      memories_(tolerance_ticks),
      game_volume_(session_fps_num, session_fps_den) {
  lifecycle_.state.pack_content_identity = catalog_.content_identity();
}

GameTick RecognitionPipeline::opening_cursor(const std::string &piece_id,
                                             const GameTick anchor_tick,
                                             const GameTick frame_tick) const {
  // The opening's first note sounded at game tick `anchor_tick`, which is
  // the score's first tick: the tracker starts where the score is now, the
  // game time since then in capture ticks (as the tracker advances).
  const CatalogPiece *piece = catalog_.find_piece(piece_id);
  const CatalogScore *score =
      piece != nullptr ? catalog_.find_score(piece->score_id) : nullptr;
  if (score == nullptr || score->notes.empty())
    return 0;
  const GameTick elapsed =
      frame_tick > anchor_tick ? frame_tick - anchor_tick : GameTick{0};
  uint64_t num = 1;
  uint64_t den = 1;
  if (score->capture_fps_num > 0 && score->capture_fps_den > 0 &&
      session_fps_num_ > 0 && session_fps_den_ > 0) {
    num = static_cast<uint64_t>(score->capture_fps_num) * session_fps_den_;
    den = static_cast<uint64_t>(score->capture_fps_den) * session_fps_num_;
  }
  return score->notes.front().start_tick + elapsed * num / den;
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
  game_volume_.reset();
  main_tracker_.reset();
}

void RecognitionPipeline::on_game_reset() {
  reset();
  lifecycle_.on_game_reset();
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

  // 2. Active tracker step (RF-7).
  if (main_tracker_.has_value() && main_tracker_->is_active()) {
    auto step = main_tracker_->process_frame(
        frame, frame_tick, events, occupied_channels, lifecycle_.session_tempo);
    for (auto &d : step.decisions) {
      pending_decisions.push_back(std::move(d));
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
    if (step.closed && lanes_.main_piece().has_value()) {
      const std::string closed_id = lanes_.main_piece()->piece_id;
      const auto *piece = catalog_.find_piece(closed_id);
      if (piece != nullptr) {
        AudioMemoryEntry mem;
        mem.owner_id = closed_id;
        mem.is_piece = true;
        mem.lane = piece->lane;
        mem.score = catalog_.find_score(piece->score_id);
        mem.detention_tick = step.detention_tick;
        mem.closed_frame_tick = frame_tick;
        mem.sample_rate = sample_rate_;
        if (mem.score != nullptr && !mem.score->notes.empty()) {
          mem.max_score_tick = mem.score->notes.back().start_tick;
        }
        memories_.save_memory(std::move(mem));
      }
      lanes_.close_piece(LaneKind::main_music, closed_id);
      main_tracker_.reset();
    }
  }

  // 3. Resumption from memory when no main piece is active (RF-8.2).
  if (!lanes_.main_piece().has_value() && !memories_.entries().empty()) {
    const std::string mem_id = memories_.entries().front().owner_id;
    auto res = memories_.try_resume(frame, frame_tick, mem_id, events);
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
      // The openings already heard are this same pass, not a new start.
      opening_.discard_windows_of(res.owner_id);
      auto open_decs = lanes_.open_piece(frame, frame_tick, res.owner_id);
      for (auto &d : open_decs) {
        pending_decisions.push_back(std::move(d));
      }
      for (auto &d : res.decisions) {
        pending_decisions.push_back(std::move(d));
      }
      main_tracker_.emplace(catalog_, res.owner_id, true, res.score_tick,
                            session_fps_num_, session_fps_den_,
                            tolerance_ticks_,
                            lifecycle_.session_tempo.confirmed_ratio_q32);
    }
  }

  // 4. Opening recognition (RF-5).
  const std::string active_main_id = lanes_.main_piece().has_value()
                                         ? lanes_.main_piece()->piece_id
                                         : std::string{};
  const auto open_res =
      opening_.process_frame(frame, frame_tick, events, active_main_id);
  for (const auto &ex : open_res.excess_decisions) {
    pending_decisions.push_back(ex);
  }
  if (open_res.decided) {
    if (open_res.lane == LaneKind::effects) {
      for (const auto &seq : catalog_.sequences()) {
        if (seq.piece_id == open_res.piece_id || seq.id == open_res.piece_id) {
          auto eff_decs = lanes_.open_effect(frame, frame_tick, seq.id);
          for (auto &d : eff_decs) {
            pending_decisions.push_back(std::move(d));
          }
          break;
        }
      }
    } else if (open_res.lane == LaneKind::voices) {
      for (const auto &seq : catalog_.sequences()) {
        if (seq.piece_id == open_res.piece_id || seq.id == open_res.piece_id) {
          auto v_decs = lanes_.open_voice(frame, frame_tick, seq.id);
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
        pending_decisions.push_back(std::move(d));
      }
      if (open_res.lane == LaneKind::main_music) {
        main_tracker_.emplace(
            catalog_, open_res.piece_id, true,
            opening_cursor(open_res.piece_id, open_res.anchor_tick, frame_tick),
            session_fps_num_, session_fps_den_, tolerance_ticks_,
            lifecycle_.session_tempo.confirmed_ratio_q32);
      }
    }
  } else if (!lanes_.main_piece().has_value()) {
    // 5. Late entry when no main piece is active (RF-6).
    const auto late_res = late_entry_.process_frame(frame, frame_tick, events,
                                                    LaneKind::main_music);
    if (late_res.decided && late_res.is_piece) {
      // The openings already heard are this same pass, not a new start.
      opening_.discard_windows_of(late_res.owner_id);
      memories_.on_piece_started(late_res.lane, late_res.owner_id);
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
                            late_res.score_tick, session_fps_num_,
                            session_fps_den_, tolerance_ticks_,
                            lifecycle_.session_tempo.confirmed_ratio_q32);
    }
  }

  (void)conditions;

  // 6. Arbitrate decisions + mute/attribute notes (RF-7.10, RF-9.4, RF-9.5).
  lanes_.observe_note_events(events);
  out.frame_decisions = lanes_.evaluate_frame(frame, frame_tick, events,
                                              std::move(pending_decisions));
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
