#include "audio_recognition/conditions.hpp"

#include <algorithm>

namespace ayther::audio_recognition {

bool evaluate_conditions(const std::vector<ConditionSpec> &specs,
                         const ConditionValues &values) {
  for (const auto &spec : specs) {
    const auto it = values.find(spec.expression);
    if (it == values.end() || !it->second) {
      return false;
    }
  }
  return true;
}

uint64_t satisfied_condition_weight(const std::vector<ConditionSpec> &specs,
                                    const ConditionValues &values) {
  if (!evaluate_conditions(specs, values)) {
    return 0;
  }
  uint64_t total = 0;
  for (const auto &spec : specs) {
    total += std::clamp<uint8_t>(spec.weight, 1, 8);
  }
  return total;
}

AdaptiveConditionController::AdaptiveConditionController(
    std::string owner_id, const LaneKind lane, std::string base_sequence_id,
    std::vector<ConditionSpec> base_conditions,
    std::vector<AlternativeSpec> alternatives, const uint32_t crossfade_ms,
    const uint32_t session_fps_num, const uint32_t session_fps_den)
    : owner_id_(std::move(owner_id)), lane_(lane),
      base_sequence_id_(std::move(base_sequence_id)),
      base_conditions_(std::move(base_conditions)),
      alternatives_(std::move(alternatives)),
      crossfade_ms_(crossfade_ms > 0 ? crossfade_ms : 100),
      session_fps_num_(session_fps_num), session_fps_den_(session_fps_den),
      active_sequence_id_(base_sequence_id_),
      pending_sequence_id_(base_sequence_id_) {}

void AdaptiveConditionController::add_part_conditions(
    const uint32_t part_id, std::vector<ConditionSpec> conditions,
    const ConditionValues &initial_values) {
  AdaptivePartState p;
  p.part_id = part_id;
  p.hd_allowed = evaluate_conditions(conditions, initial_values);
  p.pending_hd_allowed = p.hd_allowed;
  p.conditions = std::move(conditions);
  parts_.push_back(std::move(p));
}

GameTick AdaptiveConditionController::stability_ticks() const noexcept {
  if (session_fps_num_ == 0 || session_fps_den_ == 0) {
    return 15;
  }
  const uint64_t num = 250ULL * session_fps_num_;
  const uint64_t den = 1000ULL * session_fps_den_;
  return std::max<GameTick>(1, (num + den - 1ULL) / den);
}

std::pair<bool, std::string> AdaptiveConditionController::select_target(
    const ConditionValues &values) const {
  bool best_allowed = evaluate_conditions(base_conditions_, values);
  uint64_t best_weight = satisfied_condition_weight(base_conditions_, values);
  std::string best_seq = base_sequence_id_;

  for (const auto &alt : alternatives_) {
    if (!evaluate_conditions(alt.conditions, values)) {
      continue;
    }
    const uint64_t w = satisfied_condition_weight(alt.conditions, values);
    if (!best_allowed || w > best_weight) {
      best_allowed = true;
      best_weight = w;
      best_seq = alt.sequence_id;
    }
  }
  return {best_allowed, best_seq};
}

AdaptiveStepResult
AdaptiveConditionController::evaluate_on_start(const ConditionValues &values) {
  const auto [allowed, seq] = select_target(values);
  hd_allowed_ = allowed;
  active_sequence_id_ = seq;
  pending_hd_allowed_ = allowed;
  pending_sequence_id_ = seq;
  pending_since_tick_.reset();

  AdaptiveStepResult res;
  res.hd_allowed = hd_allowed_;
  res.active_sequence_id = active_sequence_id_;
  res.crossfade_ms = crossfade_ms_;
  return res;
}

AdaptiveStepResult
AdaptiveConditionController::process_frame(const uint32_t frame,
                                           const GameTick frame_tick,
                                           const ConditionValues &values) {
  AdaptiveStepResult res;
  res.hd_allowed = hd_allowed_;
  res.active_sequence_id = active_sequence_id_;
  res.crossfade_ms = crossfade_ms_;

  // RF-10.4: effects and voices evaluate conditions ONLY at start.
  if (lane_ == LaneKind::effects || lane_ == LaneKind::voices) {
    return res;
  }

  const GameTick stab = stability_ticks();
  const auto [target_allowed, target_seq] = select_target(values);

  if (target_allowed == hd_allowed_ && target_seq == active_sequence_id_) {
    pending_hd_allowed_ = hd_allowed_;
    pending_sequence_id_ = active_sequence_id_;
    pending_since_tick_.reset();
  } else {
    if (target_allowed != pending_hd_allowed_ ||
        target_seq != pending_sequence_id_ ||
        !pending_since_tick_.has_value()) {
      pending_hd_allowed_ = target_allowed;
      pending_sequence_id_ = target_seq;
      pending_since_tick_ = frame_tick;
    } else if (frame_tick - *pending_since_tick_ >= stab) {
      hd_allowed_ = pending_hd_allowed_;
      active_sequence_id_ = pending_sequence_id_;
      pending_since_tick_.reset();

      res.hd_allowed = hd_allowed_;
      res.active_sequence_id = active_sequence_id_;
      res.changed = true;

      Decision d;
      d.frame = frame;
      d.tick = frame_tick;
      d.lane = lane_;
      d.piece_id = owner_id_;
      d.sequence_id = active_sequence_id_;
      d.kind = DecisionKind::condition_change;
      d.fade_ms = crossfade_ms_;
      res.decisions.push_back(std::move(d));
    }
  }

  // Per-part 250 ms condition stability (RF-10.4).
  for (auto &part : parts_) {
    const bool p_allowed = evaluate_conditions(part.conditions, values);
    if (p_allowed == part.hd_allowed) {
      part.pending_hd_allowed = part.hd_allowed;
      part.pending_since_tick.reset();
    } else if (p_allowed != part.pending_hd_allowed ||
               !part.pending_since_tick.has_value()) {
      part.pending_hd_allowed = p_allowed;
      part.pending_since_tick = frame_tick;
    } else if (frame_tick - *part.pending_since_tick >= stab) {
      part.hd_allowed = p_allowed;
      part.pending_since_tick.reset();
      Decision pd;
      pd.frame = frame;
      pd.tick = frame_tick;
      pd.lane = lane_;
      pd.piece_id = owner_id_;
      pd.part_id = part.part_id;
      pd.kind = DecisionKind::condition_change;
      pd.fade_ms = crossfade_ms_;
      res.decisions.push_back(std::move(pd));
    }
  }

  return res;
}

AuthorSettings resolve_author_settings(const Catalog &catalog,
                                       const std::string &sequence_id,
                                       const EntryPath /*path*/) {
  AuthorSettings out;
  const auto *seq = catalog.find_sequence(sequence_id);
  if (seq == nullptr) {
    return out;
  }
  out.found = true;
  out.sequence_id = seq->id;
  out.piece_id = seq->piece_id;
  out.lane = seq->lane;
  out.independent = seq->independent;
  out.fixed = seq->fixed;
  out.priority = seq->priority;
  out.volume_eighth_db = seq->volume_eighth_db;
  out.entry_point_samples = seq->entry_point_samples;
  out.fade_in_ms = seq->fade_in_ms;
  out.fade_out_ms = seq->fade_out_ms;
  out.no_variant = seq->no_variant;
  out.tempo_variants = seq->tempo_variants;
  out.correspondence_points = seq->correspondence_points;
  if (!seq->piece_id.empty()) {
    if (const auto *piece = catalog.find_piece(seq->piece_id)) {
      out.crossfade_ms = piece->crossfade_ms;
      out.lane = piece->lane;
      out.priority = piece->priority;
    }
  }
  return out;
}

} // namespace ayther::audio_recognition
