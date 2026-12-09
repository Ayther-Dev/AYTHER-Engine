#include "audio_recognition/tempo.hpp"

#include <algorithm>
#include <cstdlib>

namespace ayther::audio_recognition {

uint64_t q32_ratio(const uint64_t num, const uint64_t den) noexcept {
  if (den == 0) {
    return kQ32One;
  }
  if (num < (1ULL << 32)) {
    return (num << 32) / den;
  }
  const uint64_t whole = num / den;
  const uint64_t rem = num % den;
  const uint64_t frac =
      (rem < (1ULL << 32)) ? ((rem << 32) / den) : ((rem / (den >> 16)) << 16);
  return (whole << 32) + frac;
}

GameTick convert_ticks_to_capture_fps(const GameTick session_ticks,
                                      const uint32_t session_fps_num,
                                      const uint32_t session_fps_den,
                                      const uint32_t capture_fps_num,
                                      const uint32_t capture_fps_den) noexcept {
  if (session_fps_num == 0 || session_fps_den == 0 || capture_fps_num == 0 ||
      capture_fps_den == 0) {
    return session_ticks;
  }
  if (session_fps_num == capture_fps_num &&
      session_fps_den == capture_fps_den) {
    return session_ticks;
  }
  const uint64_t num = session_ticks * static_cast<uint64_t>(capture_fps_num) *
                       static_cast<uint64_t>(session_fps_den);
  const uint64_t den = static_cast<uint64_t>(session_fps_num) *
                       static_cast<uint64_t>(capture_fps_den);
  return (num + den / 2) / den;
}

uint64_t theil_sen_slope_q32(const std::vector<TempoPair> &pairs) {
  if (pairs.size() < 2) {
    return kQ32One;
  }
  const size_t start = pairs.size() > kTempoWindowInstants
                           ? pairs.size() - kTempoWindowInstants
                           : 0;
  std::vector<uint64_t> slopes;
  slopes.reserve((kTempoWindowInstants * (kTempoWindowInstants - 1)) / 2);

  for (size_t i = start; i < pairs.size(); ++i) {
    for (size_t j = i + 1; j < pairs.size(); ++j) {
      if (pairs[j].score_tick <= pairs[i].score_tick ||
          pairs[j].observed_tick < pairs[i].observed_tick) {
        continue;
      }
      const uint64_t ds = pairs[j].score_tick - pairs[i].score_tick;
      const uint64_t dobs = pairs[j].observed_tick - pairs[i].observed_tick;
      slopes.push_back(q32_ratio(dobs, ds));
    }
  }

  if (slopes.empty()) {
    return kQ32One;
  }
  std::sort(slopes.begin(), slopes.end());
  const size_t mid = slopes.size() / 2;
  if ((slopes.size() % 2) == 1) {
    return slopes[mid];
  }
  return slopes[mid - 1] + (slopes[mid] - slopes[mid - 1]) / 2;
}

std::optional<size_t>
find_matching_variant(const std::vector<TempoVariant> &variants,
                      const uint64_t ratio_q32) noexcept {
  std::optional<size_t> best;
  uint64_t best_diff = kTempoThresholdQ32;
  for (size_t i = 0; i < variants.size(); ++i) {
    const uint64_t diff = q32_abs_diff(variants[i].ratio_q32, ratio_q32);
    if (diff < best_diff) {
      best_diff = diff;
      best = i;
    }
  }
  return best;
}

TempoMonitor::TempoMonitor(std::string owner_id,
                           const NoVariantPolicy no_variant,
                           std::vector<TempoVariant> variants,
                           const GameTick tolerance_ticks,
                           const std::optional<uint64_t> session_hypothesis_q32)
    : owner_id_(std::move(owner_id)), no_variant_(no_variant),
      variants_(std::move(variants)), tolerance_ticks_(tolerance_ticks) {
  if (session_hypothesis_q32.has_value() &&
      q32_abs_diff(*session_hypothesis_q32, kQ32One) >= kTempoThresholdQ32) {
    measured_ratio_q32_ = *session_hypothesis_q32;
    if (auto var = find_matching_variant(variants_, measured_ratio_q32_)) {
      mode_ = TempoMode::variant;
      active_variant_index_ = var;
    } else {
      mode_ = (no_variant_ == NoVariantPolicy::original)
                  ? TempoMode::original_fallback
                  : TempoMode::hd_unsynced;
    }
  }
}

TempoUpdate TempoMonitor::observe_instant(const GameTick score_tick,
                                          const GameTick observed_tick,
                                          SessionTempoState &session_state) {
  TempoUpdate upd;
  upd.mode = mode_;
  upd.measured_ratio_q32 = measured_ratio_q32_;
  upd.variant_index = active_variant_index_;

  if (!pairs_.empty() && pairs_.back().score_tick == score_tick) {
    return upd;
  }

  pairs_.push_back(TempoPair{score_tick, observed_tick});
  if (pairs_.size() > kTempoWindowInstants) {
    pairs_.erase(pairs_.begin());
  }

  const int64_t drift =
      static_cast<int64_t>(observed_tick) - static_cast<int64_t>(score_tick);
  if (has_last_drift_) {
    const int64_t delta = drift - last_drift_;
    const int8_t sign = (delta > 0) ? 1 : (delta < 0 ? -1 : 0);
    if (sign != 0 && (sign == drift_sign_ || drift_sign_ == 0)) {
      drift_sign_ = sign;
      ++monotonic_drift_count_;
    } else if (sign != 0) {
      drift_sign_ = sign;
      monotonic_drift_count_ = 1;
    }
  }
  last_drift_ = drift;
  has_last_drift_ = true;

  if (pairs_.size() < kTempoWindowInstants) {
    if (std::abs(drift) <= static_cast<int64_t>(tolerance_ticks_)) {
      ++consecutive_score_tempo_;
    }
    return upd;
  }

  const uint64_t slope = theil_sen_slope_q32(pairs_);
  const bool differs_from_one =
      q32_abs_diff(slope, kQ32One) >= kTempoThresholdQ32;
  const bool sustained =
      differs_from_one && monotonic_drift_count_ >= (kTempoWindowInstants - 1);

  if (!differs_from_one) {
    ++consecutive_score_tempo_;
    if (consecutive_score_tempo_ >= kTempoWindowInstants) {
      established_score_tempo_ = true;
    }
    if (mode_ != TempoMode::score_tempo) {
      const bool was_original = (mode_ == TempoMode::original_fallback);
      mode_ = TempoMode::score_tempo;
      measured_ratio_q32_ = kQ32One;
      active_variant_index_.reset();
      session_state.confirmed_ratio_q32 = kQ32One;
      upd.mode = mode_;
      upd.measured_ratio_q32 = kQ32One;
      upd.variant_index.reset();
      upd.changed = true;
      upd.crossfade_ms = was_original ? 5U : 50U;
    }
    return upd;
  }

  if (!sustained) {
    return upd;
  }

  const bool from_start = !established_score_tempo_;
  measured_ratio_q32_ = slope;
  session_state.confirmed_ratio_q32 = slope;

  TempoMode next_mode = TempoMode::score_tempo;
  std::optional<size_t> next_var = find_matching_variant(variants_, slope);
  if (next_var.has_value()) {
    next_mode = TempoMode::variant;
  } else {
    next_mode = (no_variant_ == NoVariantPolicy::original)
                    ? TempoMode::original_fallback
                    : TempoMode::hd_unsynced;
  }

  if (next_mode != mode_ || next_var != active_variant_index_) {
    const TempoMode prev_mode = mode_;
    mode_ = next_mode;
    active_variant_index_ = next_var;
    upd.mode = mode_;
    upd.measured_ratio_q32 = slope;
    upd.variant_index = next_var;
    upd.changed = true;
    upd.from_start = from_start;
    if (next_mode == TempoMode::variant) {
      upd.crossfade_ms = (prev_mode == TempoMode::original_fallback) ? 5U : 50U;
    } else if (next_mode == TempoMode::original_fallback) {
      upd.crossfade_ms = 100U;
    } else {
      upd.crossfade_ms = 0U;
    }
    if (!next_var.has_value()) {
      upd.emit_warning = session_state.mark_warned_once(owner_id_);
    }
  }
  return upd;
}

} // namespace ayther::audio_recognition
