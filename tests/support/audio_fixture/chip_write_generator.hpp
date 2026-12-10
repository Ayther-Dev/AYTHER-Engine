#pragma once

#include <ayther/ayther_core_ffi.h>

#include <cstdint>
#include <span>
#include <vector>

namespace ayther::test::audio_fixture {

class NoteStream;

/// Generates deterministic YM2612 (FM), SN76489 (PSG), and YM2612-DAC
/// register writes (`AytherAudioWrite`) to feed `AytherAudioEventDetector`.
class ChipWriteGenerator {
public:
  ChipWriteGenerator &set_pal(bool pal) noexcept;

  ChipWriteGenerator &add_fm_patch(uint32_t frame, uint8_t channel,
                                   uint8_t algorithm, uint8_t carrier_tl,
                                   uint32_t cycle = 0);

  ChipWriteGenerator &add_fm_note(uint32_t start_frame,
                                  uint32_t duration_frames, uint8_t channel,
                                  uint8_t midi_pitch, uint8_t carrier_tl = 0x10,
                                  uint32_t start_cycle = 0,
                                  uint32_t end_cycle = 0);

  ChipWriteGenerator &add_psg_note(uint32_t start_frame,
                                   uint32_t duration_frames, uint8_t channel,
                                   uint8_t midi_pitch, uint8_t atten = 0,
                                   uint32_t start_cycle = 0,
                                   uint32_t end_cycle = 0);

  ChipWriteGenerator &add_dac_burst(uint32_t start_frame,
                                    uint32_t duration_frames,
                                    uint8_t base_sample = 0x80,
                                    uint8_t amplitude = 0x30,
                                    uint32_t cycle = 0);

  ChipWriteGenerator &add_write(uint32_t frame, const AytherAudioWrite &write);
  ChipWriteGenerator &set_min_frames(uint32_t min_frames);

  /// Converts FM and PSG notes from a `NoteStream` into chip register writes.
  static ChipWriteGenerator from_note_stream(const NoteStream &stream,
                                             bool pal = false);

  [[nodiscard]] uint32_t total_frames() const noexcept;
  [[nodiscard]] std::span<const AytherAudioWrite>
  writes_at_frame(uint32_t frame) const noexcept;

  template <typename Fn> void for_each_frame(Fn &&fn) const {
    ensure_built();
    for (uint32_t frame = 0; frame < total_frames_; ++frame) {
      fn(frame, writes_at_frame(frame));
    }
  }

private:
  struct StagedWrite {
    uint32_t frame = 0;
    size_t seq = 0;
    AytherAudioWrite write{};
  };

  struct FrameSpan {
    size_t offset = 0;
    size_t count = 0;
  };

  void ensure_built() const;

  bool pal_ = false;
  uint32_t min_frames_ = 0;
  std::vector<StagedWrite> staged_;

  mutable bool built_ = false;
  mutable uint32_t total_frames_ = 0;
  mutable std::vector<AytherAudioWrite> ordered_writes_;
  mutable std::vector<FrameSpan> frame_index_;
};

} // namespace ayther::test::audio_fixture
