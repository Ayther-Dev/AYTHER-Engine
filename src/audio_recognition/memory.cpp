#include "audio_recognition/memory.hpp"

#include "audio_recognition/note_match.hpp"

#include <ayther/ayther_core_ffi.h>

#include <algorithm>

namespace ayther::audio_recognition {

namespace {

bool tick_near(const GameTick a, const GameTick b,
               const GameTick tol) noexcept {
  return (a >= b ? a - b : b - a) <= tol;
}

uint64_t elapsed_samples(const GameTick delta_ticks, const uint32_t sample_rate,
                         const uint32_t fps_num,
                         const uint32_t fps_den) noexcept {
  if (fps_num == 0 || fps_den == 0 || sample_rate == 0) {
    return 0;
  }
  const uint64_t num = delta_ticks * static_cast<uint64_t>(sample_rate) *
                       static_cast<uint64_t>(fps_den);
  return (num + fps_num / 2) / fps_num;
}

} // namespace

AudioMemoryStore::AudioMemoryStore(const GameTick tolerance_ticks)
    : tolerance_ticks_(tolerance_ticks) {}

void AudioMemoryStore::save_memory(AudioMemoryEntry entry) {
  for (auto &e : entries_) {
    if (e.owner_id == entry.owner_id) {
      e = std::move(entry);
      return;
    }
  }
  entries_.push_back(std::move(entry));
}

void AudioMemoryStore::on_piece_started(const LaneKind lane,
                                        const std::string &new_piece_id) {
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [&](const AudioMemoryEntry &e) {
                                  // RF-8.1: discard piece memory in the same
                                  // lane, preserve independent memories.
                                  return e.is_piece && e.lane == lane &&
                                         e.owner_id != new_piece_id;
                                }),
                 entries_.end());
  if (ambiguous_.has_value()) {
    ambiguous_.reset();
  }
}

void AudioMemoryStore::on_state_restore_or_reset() {
  entries_.clear();
  ambiguous_.reset();
}

bool AudioMemoryStore::has_memory(const std::string &owner_id) const noexcept {
  return std::any_of(
      entries_.begin(), entries_.end(),
      [&](const AudioMemoryEntry &e) { return e.owner_id == owner_id; });
}

GameTick AudioMemoryStore::would_have_reached_tick(
    const AudioMemoryEntry &mem,
    const GameTick current_frame_tick) const noexcept {
  if (current_frame_tick <= mem.closed_frame_tick) {
    return mem.detention_tick;
  }
  const GameTick elapsed = current_frame_tick - mem.closed_frame_tick;
  // Advance by elapsed * kQ32One / measured_ratio_q32 (or 1:1 when ratio == 1).
  GameTick delta_score = elapsed;
  if (mem.measured_ratio_q32 > 0 && mem.measured_ratio_q32 != kQ32One) {
    delta_score = (elapsed * kQ32One) / mem.measured_ratio_q32;
  }
  GameTick reached = mem.detention_tick + delta_score;
  if (mem.loop_duration_ticks > 0) {
    reached %= mem.loop_duration_ticks;
  }
  return reached;
}

bool AudioMemoryStore::is_window_open(
    const AudioMemoryEntry &mem,
    const GameTick current_frame_tick) const noexcept {
  if (mem.loop_duration_ticks > 0) {
    return true;
  }
  return would_have_reached_tick(mem, current_frame_tick) <=
         mem.max_score_tick + tolerance_ticks_;
}

ResumptionResult AudioMemoryStore::try_resume(
    const uint32_t frame, const GameTick current_frame_tick,
    const std::string &owner_id, const std::vector<NoteEvent> &events,
    const bool is_opening_of_same_piece,
    const bool is_other_lane_piece_started) {
  ResumptionResult res;
  auto it = std::find_if(
      entries_.begin(), entries_.end(),
      [&](const AudioMemoryEntry &e) { return e.owner_id == owner_id; });
  if (it == entries_.end()) {
    return res;
  }

  const AudioMemoryEntry &mem = *it;

  if (is_opening_of_same_piece || is_other_lane_piece_started ||
      !is_window_open(mem, current_frame_tick)) {
    res.memory_discarded = true;
    res.owner_id = owner_id;
    entries_.erase(it);
    ambiguous_.reset();
    return res;
  }

  if (mem.score == nullptr || events.empty()) {
    return res;
  }

  // Filter events to channels owned by this piece/sequence if a mask is set.
  std::vector<NoteEvent> relevant_events;
  for (const auto &ev : events) {
    if (ev.kind == NoteEventKind::note_on &&
        (mem.channels_mask == 0u ||
         (mem.channels_mask & ayther_chan_bit(ev.chip, ev.channel)) != 0u)) {
      relevant_events.push_back(ev);
    }
  }
  if (relevant_events.empty()) {
    return res;
  }

  const GameTick reached = would_have_reached_tick(mem, current_frame_tick);

  // If we already have an ambiguous set of candidates from a previous frame,
  // disambiguate using the next arriving note(s) by completeness (RF-8.2).
  if (ambiguous_.has_value() && ambiguous_->owner_id == owner_id) {
    for (size_t ci = 0; ci < ambiguous_->candidate_ticks.size(); ++ci) {
      // Where this position is by now: it moved with the game since the note
      // that made it a candidate.
      const GameTick now = ambiguous_->candidate_ticks[ci] +
                           (current_frame_tick - ambiguous_->observed_tick);
      for (const auto &ev : relevant_events) {
        uint64_t best = 0;
        for (const auto &sn : mem.score->notes) {
          if (tick_near(sn.start_tick, now, tolerance_ticks_)) {
            const auto m = match_note(sn, ev);
            best = std::max<uint64_t>(best, m.matched ? m.weight : 0u);
          }
        }
        ambiguous_->weights[ci] += best;
      }
    }
    size_t best_ci = 0;
    bool tied = false;
    for (size_t ci = 1; ci < ambiguous_->weights.size(); ++ci) {
      if (ambiguous_->weights[ci] > ambiguous_->weights[best_ci]) {
        best_ci = ci;
        tied = false;
      } else if (ambiguous_->weights[ci] == ambiguous_->weights[best_ci]) {
        tied = true;
      }
    }
    if (!tied && ambiguous_->weights[best_ci] > 0) {
      const GameTick chosen_tick =
          ambiguous_->candidate_ticks[best_ci] +
          (current_frame_tick - ambiguous_->observed_tick);
      res.resumed = true;
      res.owner_id = mem.owner_id;
      res.is_piece = mem.is_piece;
      res.lane = mem.lane;
      res.score_tick = chosen_tick;
      res.fade_ms = 5;
      res.hd_sample_pos = compute_hd_sample_pos(
          mem.entry_point_samples, *mem.score, chosen_tick, mem.sample_rate,
          mem.correspondence_points);
      Decision d;
      d.frame = frame;
      d.tick = current_frame_tick;
      d.lane = mem.lane;
      d.piece_id = mem.is_piece ? mem.owner_id : std::string{};
      d.sequence_id = mem.is_piece ? std::string{} : mem.owner_id;
      d.kind = DecisionKind::resumption;
      d.fade_ms = 5;
      d.score_tick = chosen_tick;
      d.hd_sample_pos = res.hd_sample_pos;
      res.decisions.push_back(std::move(d));
      entries_.erase(it);
      ambiguous_.reset();
      return res;
    }
    res.ambiguous_waiting = true;
    return res;
  }

  // Collect matching notes in the valid resumption region.
  std::vector<GameTick> matched_ticks;
  std::vector<uint64_t> matched_weights;
  bool any_score_match_outside = false;

  // Determine up to 2 note instants after `reached` (RF-8.2).
  GameTick after_reached_limit = reached;
  uint32_t instants_after = 0;
  std::optional<GameTick> last_after_tick;
  for (const auto &sn : mem.score->notes) {
    if (sn.start_tick > reached) {
      if (!last_after_tick.has_value() || sn.start_tick != *last_after_tick) {
        last_after_tick = sn.start_tick;
        ++instants_after;
        after_reached_limit = sn.start_tick;
        if (instants_after >= 2) {
          break;
        }
      }
    }
  }

  for (const auto &ev : relevant_events) {
    for (const auto &sn : mem.score->notes) {
      const auto m = match_note(sn, ev);
      if (!m.matched) {
        continue;
      }
      bool in_valid_region = false;
      if (!mem.has_tempo_correspondence || mem.tempo_unsynced) {
        // RF-8.5: only detention_tick or would_have_reached_tick.
        in_valid_region =
            tick_near(sn.start_tick, mem.detention_tick, tolerance_ticks_) ||
            tick_near(sn.start_tick, reached, tolerance_ticks_);
      } else {
        // RF-8.2: [detention_tick, would_have_reached_tick] + 2 instants after.
        if (mem.detention_tick <= after_reached_limit) {
          in_valid_region =
              (sn.start_tick + tolerance_ticks_ >= mem.detention_tick) &&
              (sn.start_tick <= after_reached_limit + tolerance_ticks_);
        } else {
          // Wrapped around a loop.
          in_valid_region =
              (sn.start_tick + tolerance_ticks_ >= mem.detention_tick) ||
              (sn.start_tick <= after_reached_limit + tolerance_ticks_);
        }
      }

      if (in_valid_region) {
        if (std::find(matched_ticks.begin(), matched_ticks.end(),
                      sn.start_tick) == matched_ticks.end()) {
          matched_ticks.push_back(sn.start_tick);
          matched_weights.push_back(m.weight);
        }
      } else {
        any_score_match_outside = true;
      }
    }
  }

  if (matched_ticks.empty()) {
    // RF-8.1: a position outside the elapsed interval discards memory so RF-6
    // late entry can handle it; unknown notes do NOT discard memory.
    if (any_score_match_outside) {
      res.memory_discarded = true;
      res.owner_id = owner_id;
      entries_.erase(it);
      ambiguous_.reset();
    }
    return res;
  }

  if (matched_ticks.size() > 1) {
    ambiguous_ =
        AmbiguousCandidate{owner_id, std::move(matched_ticks),
                           std::move(matched_weights), current_frame_tick};
    res.ambiguous_waiting = true;
    return res;
  }

  // Unique match: resume immediately on this frame with 5 ms crossfade.
  const GameTick chosen_tick = matched_ticks[0];
  res.resumed = true;
  res.owner_id = mem.owner_id;
  res.is_piece = mem.is_piece;
  res.lane = mem.lane;
  res.score_tick = chosen_tick;
  res.fade_ms = 5;

  if (!mem.has_tempo_correspondence || mem.tempo_unsynced) {
    // RF-8.5: resume from detention HD sample pos (or + elapsed time).
    if (tick_near(chosen_tick, mem.detention_tick, tolerance_ticks_)) {
      res.hd_sample_pos = mem.detention_hd_sample_pos;
    } else {
      const GameTick dt = current_frame_tick >= mem.closed_frame_tick
                              ? current_frame_tick - mem.closed_frame_tick
                              : 0;
      res.hd_sample_pos =
          mem.detention_hd_sample_pos +
          elapsed_samples(dt, mem.sample_rate, mem.score->capture_fps_num,
                          mem.score->capture_fps_den);
    }
  } else {
    res.hd_sample_pos =
        compute_hd_sample_pos(mem.entry_point_samples, *mem.score, chosen_tick,
                              mem.sample_rate, mem.correspondence_points);
  }

  Decision d;
  d.frame = frame;
  d.tick = current_frame_tick;
  d.lane = mem.lane;
  d.piece_id = mem.is_piece ? mem.owner_id : std::string{};
  d.sequence_id = mem.is_piece ? std::string{} : mem.owner_id;
  d.kind = DecisionKind::resumption;
  d.fade_ms = 5;
  d.score_tick = chosen_tick;
  d.hd_sample_pos = res.hd_sample_pos;
  res.decisions.push_back(std::move(d));
  entries_.erase(it);
  return res;
}

InterruptionEvalOutput
evaluate_interruption_frame(const uint32_t frame, const GameTick frame_tick,
                            const std::string &main_piece_id,
                            const std::string &secondary_piece_id,
                            const InterruptionEvalInput &in) {
  InterruptionEvalOutput out;
  out.keep_main_crossfade = in.main_crossfade_active;

  if (in.secondary_active && in.secondary_has_events) {
    // RF-8.4: close main piece / independents immediately (0 ms wait, 100 ms
    // fade) if they lose events while not in a written rest.
    if (in.main_piece_active && in.main_piece_no_events &&
        !in.main_piece_in_written_rest) {
      out.close_main_piece = true;
      Decision d;
      d.frame = frame;
      d.tick = frame_tick;
      d.lane = LaneKind::main_music;
      d.piece_id = main_piece_id;
      d.kind = DecisionKind::close_piece;
      d.fade_ms = 100;
      out.decisions.push_back(std::move(d));
    }
    for (const auto &[seq_id, seq_no_events] : in.independents_no_events) {
      if (seq_no_events) {
        out.close_independents.push_back(seq_id);
        Decision d;
        d.frame = frame;
        d.tick = frame_tick;
        d.lane = LaneKind::main_music;
        d.sequence_id = seq_id;
        d.kind = DecisionKind::close_independent;
        d.fade_ms = 100;
        out.decisions.push_back(std::move(d));
      }
    }
  }

  // RF-8.4: if main_music has events and secondary interruption lost events or
  // finished its score while HD tail is still playing -> turn off secondary
  // with 100 ms fade on the same frame.
  if (in.secondary_active && in.main_has_events &&
      (in.secondary_no_events || in.secondary_score_finished_hd_tail)) {
    out.close_secondary_interruption = true;
    Decision d;
    d.frame = frame;
    d.tick = frame_tick;
    d.lane = LaneKind::secondary_music;
    d.piece_id = secondary_piece_id;
    d.kind = DecisionKind::close_interruption;
    d.fade_ms = 100;
    out.decisions.push_back(std::move(d));
  }

  return out;
}

} // namespace ayther::audio_recognition
