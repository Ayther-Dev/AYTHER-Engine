#include "session/audio_recognition_adapter.h"

#include <utility>

namespace ayther::session {

namespace {

audio_recognition::NoteEvent to_note(const AytherAudioNoteEventV2 &e) {
  audio_recognition::NoteEvent n;
  n.signature = e.signature;
  n.instrument = e.instrument;
  n.frame = e.frame;
  n.cycle = e.cycle;
  n.tick = e.frame;
  n.kind = static_cast<audio_recognition::NoteEventKind>(e.kind);
  n.chip = e.chip;
  n.channel = e.channel;
  n.pitch = e.pitch;
  n.initial_pitch = e.initial_pitch;
  n.trusted = e.trusted != 0;
  n.intensity_eighth_db = e.intensity_eighth_db;
  return n;
}

} // namespace

AudioRecognitionAdapter::AudioRecognitionAdapter(
    audio_recognition::Catalog catalog, std::uint32_t fps_num,
    std::uint32_t fps_den, std::uint32_t sample_rate)
    : catalog_(
          std::make_unique<audio_recognition::Catalog>(std::move(catalog))),
      pipeline_(*catalog_, fps_num, fps_den, sample_rate),
      detector_(ayther_audio_stream_v2_new()), sample_rate_(sample_rate) {}

AudioRecognitionAdapter::~AudioRecognitionAdapter() {
  ayther_audio_stream_v2_free(detector_);
}

void AudioRecognitionAdapter::reset() {
  ayther_audio_stream_v2_reset(detector_);
  ayther_audio_stream_v2_set_pal(detector_, pal_ ? 1U : 0U);
  pipeline_.reset();
  last_ = {};
}

void AudioRecognitionAdapter::set_pal(bool pal) {
  pal_ = pal;
  ayther_audio_stream_v2_set_pal(detector_, pal ? 1U : 0U);
}

bool AudioRecognitionAdapter::seed_chip(
    const AytherChipSettingsSnapshot &snapshot) {
  return ayther_audio_stream_v2_seed_chip(detector_, &snapshot);
}

const AudioAdapterFrame &AudioRecognitionAdapter::process_frame(
    std::uint32_t frame, std::span<const AytherAudioWrite> writes) {
  ayther_audio_stream_v2_process_frame(
      detector_, frame, writes.data(),
      static_cast<std::uint32_t>(writes.size()));
  buffer_.resize(ayther_audio_stream_v2_count(detector_));
  const std::uint32_t got = ayther_audio_stream_v2_get(
      detector_, buffer_.data(), static_cast<std::uint32_t>(buffer_.size()));
  buffer_.resize(got);
  ayther_audio_stream_v2_clear(detector_);

  last_.frame = frame;
  last_.notes.clear();
  last_.notes.reserve(buffer_.size());
  for (const AytherAudioNoteEventV2 &e : buffer_) {
    last_.notes.push_back(to_note(e));
  }
  last_.result = pipeline_.process_frame(frame, frame, last_.notes);
  return last_;
}

} // namespace ayther::session
