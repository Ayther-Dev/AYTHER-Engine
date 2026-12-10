#include "audio_recognition/game_volume.hpp"

#include <algorithm>
#include <cmath>

namespace ayther::audio_recognition {

int16_t median_intensity_delta_eighth_db(
    const std::vector<ChannelIntensitySample> &samples) {
  std::vector<int16_t> deltas;
  deltas.reserve(samples.size());
  for (const auto &s : samples) {
    if (!s.has_intensity_control ||
        s.observed_eighth_db == kNoIntensityControl ||
        s.score_eighth_db == kNoIntensityControl) {
      continue;
    }
    const int32_t diff = static_cast<int32_t>(s.observed_eighth_db) -
                         static_cast<int32_t>(s.score_eighth_db);
    const int16_t clamped =
        static_cast<int16_t>(std::clamp<int32_t>(diff, kSilenceEighthDb, 0));
    deltas.push_back(clamped);
  }
  if (deltas.empty()) {
    return 0;
  }
  std::sort(deltas.begin(), deltas.end());
  const size_t mid = deltas.size() / 2;
  if ((deltas.size() % 2) == 1) {
    return deltas[mid];
  }
  return static_cast<int16_t>(
      (static_cast<int32_t>(deltas[mid - 1]) + deltas[mid]) / 2);
}

float eighth_db_to_linear_gain(const int16_t eighth_db) noexcept {
  if (eighth_db >= 0) {
    return 1.0f;
  }
  if (eighth_db <= kSilenceEighthDb) {
    return 0.0f;
  }
  const float db = static_cast<float>(eighth_db) * 0.125f;
  return std::clamp(std::pow(10.0f, db / 20.0f), 0.0f, 1.0f);
}

GameVolumeTracker::GameVolumeTracker(const uint32_t session_fps_num,
                                     const uint32_t session_fps_den)
    : session_fps_num_(session_fps_num), session_fps_den_(session_fps_den) {}

void GameVolumeTracker::reset() {
  current_eighth_db_ = 0;
  start_eighth_db_ = 0;
  target_eighth_db_ = 0;
  smooth_elapsed_ = 0;
  smooth_total_ = 0;
}

uint32_t GameVolumeTracker::smoothing_frames() const noexcept {
  if (session_fps_num_ == 0 || session_fps_den_ == 0) {
    return 6;
  }
  const uint64_t num = 100ULL * session_fps_num_;
  const uint64_t den = 1000ULL * session_fps_den_;
  return static_cast<uint32_t>(std::max<uint64_t>(1, (num + den - 1ULL) / den));
}

float GameVolumeTracker::process_frame(
    const std::vector<ChannelIntensitySample> &samples) {
  bool any_controlled = false;
  for (const auto &s : samples) {
    if (s.has_intensity_control &&
        s.observed_eighth_db != kNoIntensityControl) {
      any_controlled = true;
      break;
    }
  }
  if (any_controlled) {
    const int16_t next_target = median_intensity_delta_eighth_db(samples);
    if (next_target != target_eighth_db_) {
      start_eighth_db_ = current_eighth_db_;
      target_eighth_db_ = next_target;
      smooth_elapsed_ = 0;
      smooth_total_ = smoothing_frames();
    }
  }

  if (smooth_total_ > 0 && smooth_elapsed_ < smooth_total_) {
    ++smooth_elapsed_;
    const int32_t delta =
        static_cast<int32_t>(target_eighth_db_) - start_eighth_db_;
    current_eighth_db_ = static_cast<int16_t>(
        start_eighth_db_ + (delta * static_cast<int32_t>(smooth_elapsed_)) /
                               static_cast<int32_t>(smooth_total_));
  } else {
    current_eighth_db_ = target_eighth_db_;
  }
  return gain_factor();
}

float GameVolumeTracker::gain_factor() const noexcept {
  return eighth_db_to_linear_gain(current_eighth_db_);
}

} // namespace ayther::audio_recognition
