#include "ayther/engine/audio_recognition.hpp"

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/pipeline.hpp"

namespace ayther::engine {

struct RecognitionEngine::Impl {
  audio_recognition::Catalog catalog;
  audio_recognition::TraceSink trace;
  audio_recognition::RecognitionPipeline pipeline;

  Impl(const AytherAudioPack *pack, const uint32_t fps_num,
       const uint32_t fps_den, const uint32_t sample_rate)
      : catalog(audio_recognition::Catalog::from_ffi(pack)),
        pipeline(catalog, fps_num, fps_den, sample_rate) {
    pipeline.set_observation_enabled(true);
  }
};

RecognitionEngine::RecognitionEngine(const AytherAudioPack *pack,
                                     const uint32_t session_fps_num,
                                     const uint32_t session_fps_den,
                                     const uint32_t sample_rate)
    : impl_(std::make_unique<Impl>(pack, session_fps_num, session_fps_den,
                                   sample_rate)) {}

RecognitionEngine::~RecognitionEngine() = default;

void RecognitionEngine::reset() { impl_->pipeline.reset(); }

void RecognitionEngine::set_hd_enabled(const bool enabled) {
  impl_->pipeline.set_hd_enabled(enabled);
}

void RecognitionEngine::set_trace(const bool on) {
  impl_->trace.clear();
  impl_->pipeline.set_trace(on ? &impl_->trace : nullptr);
}

AudioTraceBatch RecognitionEngine::drain_trace() {
  return impl_->trace.drain();
}

RecognitionFrameOutput RecognitionEngine::process_frame(
    const uint32_t frame, const uint64_t frame_tick,
    const std::vector<RecognitionNoteEvent> &events) {
  std::vector<audio_recognition::NoteEvent> domain_events;
  domain_events.reserve(events.size());
  for (const auto &e : events) {
    audio_recognition::NoteEvent de;
    de.signature = e.signature;
    de.instrument = e.instrument;
    de.frame = e.frame;
    de.cycle = e.cycle;
    de.tick = e.tick;
    de.kind = static_cast<audio_recognition::NoteEventKind>(e.kind);
    de.chip = e.chip;
    de.channel = e.channel;
    de.pitch = e.pitch;
    de.initial_pitch = e.initial_pitch;
    de.trusted = e.trusted;
    de.intensity_eighth_db = e.intensity_eighth_db;
    domain_events.push_back(de);
  }

  const auto res =
      impl_->pipeline.process_frame(frame, frame_tick, domain_events);
  RecognitionFrameOutput out;
  out.mute_mask = res.frame_decisions.mute_mask;
  out.game_volume_factor = res.game_volume_factor;
  out.decisions = res.observations;
  return out;
}

} // namespace ayther::engine
