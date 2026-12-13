#pragma once

#include <cstdint>
#include <limits>
#include <vector>

namespace ayther::audio_recognition {

/// Sentinel for channels that lack hardware intensity control (RF-9.7).
inline constexpr int16_t kNoIntensityControl =
    (std::numeric_limits<int16_t>::min)();

/// Silence threshold in 0.125 dB units (-96 dB = -768 eighth-dB).
inline constexpr int16_t kSilenceEighthDb = -768;

struct ChannelIntensitySample {
  uint8_t chip = 0;
  uint8_t channel = 0;
  int16_t observed_eighth_db = 0;
  int16_t score_eighth_db = 0;
  bool has_intensity_control = true;
};

/// Computes the median intensity delta in 0.125 dB across channels that have
/// intensity control, clamped to <= 0 dB (A-11, RF-9.7, D-10).
[[nodiscard]] int16_t median_intensity_delta_eighth_db(
    const std::vector<ChannelIntensitySample> &samples);

/// Converts eighth-dB (clamped <= 0, <= -768 -> 0.0) to linear gain in [0, 1].
[[nodiscard]] float eighth_db_to_linear_gain(int16_t eighth_db) noexcept;

/// Tracks game volume changes with 100 ms smoothing (M-13, A-11, RF-9.7).
class GameVolumeTracker {
public:
  GameVolumeTracker(uint32_t session_fps_num = 60,
                    uint32_t session_fps_den = 1);

  void reset();

  /// Updates the tracked game volume from active channel intensity samples.
  /// Handles volume dropping to zero even without a note-off event (T-MIX-10).
  float process_frame(const std::vector<ChannelIntensitySample> &samples);

  [[nodiscard]] int16_t current_eighth_db() const noexcept {
    return current_eighth_db_;
  }
  [[nodiscard]] int16_t target_eighth_db() const noexcept {
    return target_eighth_db_;
  }
  [[nodiscard]] float gain_factor() const noexcept;

private:
  [[nodiscard]] uint32_t smoothing_frames() const noexcept;

  uint32_t session_fps_num_ = 60;
  uint32_t session_fps_den_ = 1;
  int16_t current_eighth_db_ = 0;
  int16_t start_eighth_db_ = 0;
  int16_t target_eighth_db_ = 0;
  uint32_t smooth_elapsed_ = 0;
  uint32_t smooth_total_ = 0;
};

} // namespace ayther::audio_recognition
