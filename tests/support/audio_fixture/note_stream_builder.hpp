#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace ayther::test::audio_fixture {

enum class ChipKind : uint8_t {
  fm = 0,
  psg = 1,
  pcm = 3,
};

enum class NoteEventKind : uint8_t {
  note_on = 0,
  note_change = 1,
  note_off = 2,
  trust_change = 3,
};

/// A single event in a synthetic note stream.
struct SyntheticNoteEvent {
  NoteEventKind kind = NoteEventKind::note_on;
  uint32_t frame = 0;
  uint32_t cycle = 0;
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint8_t pitch = 255;
  int16_t intensity_eighth_db = 0;
  uint64_t signature = 0;
  uint64_t instrument = 0;
  bool trusted = true;

  auto operator<=>(const SyntheticNoteEvent &) const = default;
};

/// Declarative specification of a synthetic note (emits note_on and note_off).
struct NoteSpec {
  uint32_t start_frame = 0;
  uint32_t start_cycle = 0;
  uint32_t duration_frames = 1;
  uint32_t end_cycle = 0;
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint8_t pitch = 60;
  int16_t intensity_eighth_db = 0;
  uint64_t signature = 0;
  uint64_t instrument = 0;
};

/// Frame-indexed, deterministically ordered stream of synthetic note events.
class NoteStream {
public:
  NoteStream() = default;
  explicit NoteStream(std::vector<SyntheticNoteEvent> events,
                      uint32_t total_frames);

  [[nodiscard]] uint32_t total_frames() const noexcept { return total_frames_; }
  [[nodiscard]] const std::vector<SyntheticNoteEvent> &events() const noexcept {
    return events_;
  }

  [[nodiscard]] std::span<const SyntheticNoteEvent>
  events_at_frame(uint32_t frame) const noexcept;

  template <typename Fn> void for_each_frame(Fn &&fn) const {
    for (uint32_t frame = 0; frame < total_frames_; ++frame) {
      fn(frame, events_at_frame(frame));
    }
  }

  /// Canonical little-endian byte serialization for byte-for-byte determinism
  /// checks (RNF-1).
  [[nodiscard]] std::vector<uint8_t> to_canonical_bytes() const;

private:
  struct FrameSpan {
    size_t offset = 0;
    size_t count = 0;
  };

  std::vector<SyntheticNoteEvent> events_;
  std::vector<FrameSpan> frame_index_;
  uint32_t total_frames_ = 0;
};

/// Builder for synthetic note streams used across audio recognition tests.
class NoteStreamBuilder {
public:
  explicit NoteStreamBuilder(uint64_t seed = 0x517CC1B727220A95ULL);

  NoteStreamBuilder &set_seed(uint64_t seed);
  NoteStreamBuilder &add_note(const NoteSpec &spec);
  NoteStreamBuilder &add_event(const SyntheticNoteEvent &event);
  NoteStreamBuilder &set_min_frames(uint32_t min_frames);

  /// Injects deterministic pseudo-random noise notes across [start_frame,
  /// start_frame + frame_count).
  NoteStreamBuilder &add_noise(uint32_t start_frame, uint32_t frame_count,
                               uint32_t note_count, uint8_t chip_mask = 0x3);

  /// Applies deterministic timing jitter to existing events, preserving
  /// note_on <= note_off ordering.
  NoteStreamBuilder &add_timing_jitter(int32_t max_frame_jitter,
                                       uint32_t max_cycle_jitter);

  /// Scales event timestamps from `from_frame` onward by integer ratio
  /// `num / den` (no floating point, RNF-1).
  NoteStreamBuilder &apply_tempo_change(uint32_t from_frame, uint32_t num,
                                        uint32_t den);

  /// Inserts a host pause at `at_frame`, shifting subsequent events forward.
  NoteStreamBuilder &insert_pause(uint32_t at_frame, uint32_t pause_frames);

  /// Overlays a sound effect pattern starting at `at_frame`.
  NoteStreamBuilder &add_overlay_sfx(const std::vector<NoteSpec> &sfx_notes,
                                     uint32_t at_frame);

  /// Overlays a jingle pattern starting at `at_frame`.
  NoteStreamBuilder &add_jingle(const std::vector<NoteSpec> &jingle_notes,
                                uint32_t at_frame);

  [[nodiscard]] NoteStream build() const;

private:
  uint64_t next_random() noexcept;
  uint32_t random_range(uint32_t bound) noexcept;

  uint64_t rng_state_ = 0x517CC1B727220A95ULL;
  std::vector<SyntheticNoteEvent> events_;
  uint32_t min_frames_ = 0;
};

} // namespace ayther::test::audio_fixture
