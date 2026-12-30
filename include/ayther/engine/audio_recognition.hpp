#pragma once

#include <ayther/ayther_core_ffi.h>
#include <ayther/engine/audio_observation_v2.hpp>
#include <ayther/engine/audio_trace.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ayther::engine {

struct RecognitionNoteEvent {
  uint64_t signature = 0;
  uint64_t instrument = 0;
  uint32_t frame = 0;
  uint32_t cycle = 0;
  uint64_t tick = 0;
  uint8_t kind = 0;
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint8_t pitch = 255;
  uint8_t initial_pitch = 255;
  bool trusted = true;
  int16_t intensity_eighth_db = 0;
};

struct RecognitionFrameOutput {
  uint32_t mute_mask = 0;
  float game_volume_factor = 1.0f;
  std::vector<AudioObservation2Record> decisions;
};

/// Public Lab API for the audio recognition model (M-19, RF-15.2).
/// Installed with `Ayther::engine` so Lab preview and capture run the exact
/// same recognition logic as live gameplay and ARP replay.
class RecognitionEngine {
public:
  RecognitionEngine(const AytherAudioPack *pack, uint32_t session_fps_num = 60,
                    uint32_t session_fps_den = 1, uint32_t sample_rate = 48000);
  ~RecognitionEngine();

  RecognitionEngine(const RecognitionEngine &) = delete;
  RecognitionEngine &operator=(const RecognitionEngine &) = delete;

  void reset();
  void set_hd_enabled(bool enabled);

  /// Diagnosis: with it on, the model explains what it does with the notes in
  /// records read with `drain_trace`. It changes no decision. Off by default;
  /// turning it off discards what was not read.
  void set_trace(bool on);
  [[nodiscard]] AudioTraceBatch drain_trace();

  [[nodiscard]] RecognitionFrameOutput
  process_frame(uint32_t frame, uint64_t frame_tick,
                const std::vector<RecognitionNoteEvent> &events);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace ayther::engine
