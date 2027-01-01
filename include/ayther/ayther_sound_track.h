#pragma once
// ---------------------------------------------------------------------------
// ayther_sound_track.h — the sound of a stretch of play, kept without the
// take or the emulator it came from (spec 017, Índice de sonidos).
//
// A sound TRACK holds every write the game made to its sound chips (YM2612
// and SN76489) over consecutive frames. From it the Engine derives the sound
// events and renders any stretch of them, isolated or whole, with no session,
// core or ROM: the same samples AytherSession::start_export_audio_wav gives
// with the take open. A track is small: about 20 KB per minute of play.
//
// Ownership: the Engine owns the FORMAT, the EVENTS and the RENDER. A frontend
// owns the policy: what is captured, when it is written and what it is called.
//
// The Sega CD PCM chip exposes no writes, so a track has none of its sound.
// A track is material of the game: it never belongs in a pack.
// ---------------------------------------------------------------------------
#include "ayther_core_ffi.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ayther {

struct AytherRecording;

/// Version of the stream written by write_sound_track().
inline constexpr uint32_t kSoundTrackSchema = 1;
/// Sample rate of everything rendered from a track.
inline constexpr uint32_t kSoundTrackRate = 44100;

/// Limits of a track: about 18 hours of play.
struct SoundTrackLimits {
  uint32_t max_frames = 4u * 1000u * 1000u;
  uint32_t max_writes = 64u * 1000u * 1000u;
};

/// The writes of consecutive frames (see the header note).
struct SoundTrack {
  bool pal = false;
  /// The chip settings before the first frame, which name the notes whose
  /// timbre was loaded earlier. Empty when they are unknown.
  std::optional<AytherChipSettingsSnapshot> settings;
  /// The channels that already sounded when it began (ayther_chan_bit), from
  /// AytherSession::channels_sounding_at_start: their notes started before
  /// any write in the track. Without it the track's own sound decides.
  std::optional<uint16_t> sounding_at_start;
  std::vector<AytherAudioWrite> writes;
  /// `frames() + 1` entries: frame f holds writes [offsets[f], offsets[f+1]).
  std::vector<uint32_t> offsets{0};

  [[nodiscard]] uint32_t frames() const noexcept {
    return static_cast<uint32_t>(offsets.size() - 1);
  }
  [[nodiscard]] bool empty() const noexcept { return frames() == 0; }
  /// Adds the writes of the next frame (FrameView::chip_writes).
  void push_frame(const AytherAudioWrite *w, uint32_t n);
  /// Makes the chip start with `settings`: a track that begins in the middle
  /// of the play needs them written on its first frame to sound right. Call
  /// it before the first push_frame().
  void start_from_settings();
};

/// The chip settings a take begins with, or none in a take without them.
[[nodiscard]] std::optional<AytherChipSettingsSnapshot>
sound_track_settings(const AytherRecording &rec);

/// Identity by content: equal tracks have equal ids, whatever they are called
/// and wherever they came from. Never 0.
[[nodiscard]] uint64_t sound_track_id(const SoundTrack &track);

/// Serializes `track`. False, with `error`, past the limits or when malformed.
bool write_sound_track(const SoundTrack &track, std::vector<uint8_t> &out,
                       std::string *error = nullptr,
                       const SoundTrackLimits &limits = {});
/// Parses a stream of write_sound_track(). False, with `error`, on bad magic,
/// newer schema, truncation, a CRC mismatch or a limit; `out` is then empty.
bool read_sound_track(std::span<const uint8_t> bytes, SoundTrack &out,
                      std::string *error = nullptr,
                      const SoundTrackLimits &limits = {});

/// Its sound events, as AytherSession::audio_events of its take: the same
/// detector (AytherSession::kAudioEventAlgo), frames counted in the track.
[[nodiscard]] std::vector<AytherAudioEvent>
sound_track_events(const SoundTrack &track);

/// The first sample of `frame` in the track. A stretch lasts from the sample
/// of its first frame to the one of the frame after its last.
[[nodiscard]] uint64_t sound_track_sample(const SoundTrack &track,
                                          uint32_t frame) noexcept;

/// What to render. The fields are the ones of start_export_audio_wav.
struct SoundSpan {
  uint32_t first = 0;     ///< first frame
  uint32_t last = 0;      ///< last frame, inclusive
  uint32_t tail = 0;      ///< frames after it
  uint32_t solo_mask = 0; ///< channels (ayther_chan_bit); 0 = all
  /// Signatures of the events that sound; empty = every one.
  std::vector<uint64_t> signatures;
  bool ring_out = false; ///< the tail is only what still sounds
};

/// To follow a render from another thread, or to stop it.
struct SoundRenderControl {
  std::atomic<bool> cancel{false};
  std::atomic<float> progress{0.0F}; ///< 0..1
  /// How many threads it may use: the channels are shared out among them. The
  /// samples are the same with any number. To be set before the render.
  unsigned threads = 1;
};

/// Renders `span` as interleaved 16-bit stereo at kSoundTrackRate. `events`
/// are the track's own (sound_track_events). Empty when the stretch is not in
/// the track, or when it was cancelled. It touches nothing but its arguments:
/// it can run on any thread.
[[nodiscard]] std::vector<int16_t>
render_sound_span(const SoundTrack &track,
                  std::span<const AytherAudioEvent> events,
                  const SoundSpan &span, SoundRenderControl *control = nullptr);

/// 16-bit stereo WAV at kSoundTrackRate, as the session's exports write it.
[[nodiscard]] bool write_sound_wav(const std::filesystem::path &path,
                                   std::span<const int16_t> pcm);

} // namespace ayther
