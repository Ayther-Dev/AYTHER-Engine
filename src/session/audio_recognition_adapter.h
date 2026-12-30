#pragma once

// Spec 015 AL-0.05 (spec 013 T-8.01, M-20): the session's adapter to the
// audio recognition model. It feeds each frame's chip writes to the v2 note
// detector, runs the model on the notes, and publishes both (DT-3). It
// decides nothing itself: the session applies the decisions to the mixer.

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/pipeline.hpp"
#include "audio_recognition/types.hpp"

#include <ayther/ayther_core_ffi.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace ayther::session {

/// One frame through the adapter.
struct AudioAdapterFrame {
  std::uint32_t frame = 0;
  /// The notes the model received this frame (DT-3): the same ones the Lab
  /// captures scores from.
  std::vector<audio_recognition::NoteEvent> notes;
  audio_recognition::PipelineFrameResult result;
};

class AudioRecognitionAdapter {
public:
  /// A game tick is one frame of the session (tolerance of the model: 2).
  explicit AudioRecognitionAdapter(audio_recognition::Catalog catalog,
                                   std::uint32_t fps_num = 60,
                                   std::uint32_t fps_den = 1,
                                   std::uint32_t sample_rate = 48000);
  ~AudioRecognitionAdapter();
  AudioRecognitionAdapter(const AudioRecognitionAdapter &) = delete;
  AudioRecognitionAdapter &operator=(const AudioRecognitionAdapter &) = delete;

  /// Back to the state before the first frame (detector and model).
  void reset();
  void set_pal(bool pal);
  /// Seeds the detector with the chip settings of a take or a saved state
  /// (RF-3.2 of spec 013). False if the snapshot is rejected.
  bool seed_chip(const AytherChipSettingsSnapshot &snapshot);
  void set_hd_enabled(bool enabled) { pipeline_.set_hd_enabled(enabled); }
  /// Diagnosis: where the model explains itself (null: nowhere). The sink
  /// outlives the adapter.
  void set_trace(audio_recognition::TraceSink *trace) {
    pipeline_.set_trace(trace);
  }
  void set_observation_enabled(bool enabled) {
    pipeline_.set_observation_enabled(enabled);
  }

  /// Runs one frame. The result stays valid until the next call.
  const AudioAdapterFrame &
  process_frame(std::uint32_t frame, std::span<const AytherAudioWrite> writes);

  [[nodiscard]] const audio_recognition::Catalog &catalog() const noexcept {
    return *catalog_;
  }
  /// The note events of the last frame, as the detector gave them (E-3):
  /// the same ones `AudioAdapterFrame::notes` converts.
  [[nodiscard]] std::span<const AytherAudioNoteEventV2>
  note_events() const noexcept {
    return buffer_;
  }
  /// The sample rate the model computes HD positions with.
  [[nodiscard]] std::uint32_t sample_rate() const noexcept {
    return sample_rate_;
  }

private:
  // The pipeline keeps a reference to the catalog: it lives on the heap so
  // the reference stays valid, and is declared first so it outlives it.
  std::unique_ptr<audio_recognition::Catalog> catalog_;
  audio_recognition::RecognitionPipeline pipeline_;
  AytherAudioStreamDetectorV2 *detector_ = nullptr;
  bool pal_ = false;
  std::uint32_t sample_rate_ = 48000;
  std::vector<AytherAudioNoteEventV2> buffer_;
  AudioAdapterFrame last_;
};

} // namespace ayther::session
