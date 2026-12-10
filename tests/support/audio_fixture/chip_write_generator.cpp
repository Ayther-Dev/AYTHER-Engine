#include <audio_fixture/chip_write_generator.hpp>
#include <audio_fixture/note_stream_builder.hpp>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace ayther::test::audio_fixture {

namespace {

double midi_to_hz(const uint8_t midi_pitch) {
  return 440.0 * std::pow(2.0, (static_cast<double>(midi_pitch) - 69.0) / 12.0);
}

void encode_fm_freq(const uint8_t midi_pitch, const bool pal,
                    uint8_t &out_block, uint16_t &out_fnum) {
  const double clk = pal ? 7600489.0 : 7670453.0;
  const double target_hz = midi_to_hz(midi_pitch);

  int block = 4;
  double fnum_f = target_hz * 144.0 * 1048576.0 /
                  (clk * static_cast<double>(1u << block) / 2.0);
  while (fnum_f > 2047.0 && block < 7) {
    ++block;
    fnum_f *= 0.5;
  }
  while (fnum_f < 512.0 && block > 0) {
    --block;
    fnum_f *= 2.0;
  }
  long rounded = std::lround(fnum_f);
  if (rounded < 1) {
    rounded = 1;
  } else if (rounded > 2047) {
    rounded = 2047;
  }
  out_block = static_cast<uint8_t>(block & 7);
  out_fnum = static_cast<uint16_t>(rounded);
}

uint16_t encode_psg_period(const uint8_t midi_pitch, const bool pal) {
  const double clk = pal ? 3546895.0 : 3579545.0;
  const double target_hz = midi_to_hz(midi_pitch);
  long n = std::lround(clk / (32.0 * target_hz));
  if (n < 1) {
    n = 1;
  } else if (n > 1023) {
    n = 1023;
  }
  return static_cast<uint16_t>(n);
}

uint8_t fm_key_channel_bits(const uint8_t channel) {
  return channel < 3 ? channel : static_cast<uint8_t>(0x04u | (channel - 3u));
}

} // namespace

ChipWriteGenerator &ChipWriteGenerator::set_pal(const bool pal) noexcept {
  pal_ = pal;
  built_ = false;
  return *this;
}

ChipWriteGenerator &
ChipWriteGenerator::add_write(const uint32_t frame,
                              const AytherAudioWrite &write) {
  staged_.push_back(StagedWrite{frame, staged_.size(), write});
  built_ = false;
  return *this;
}

ChipWriteGenerator &
ChipWriteGenerator::set_min_frames(const uint32_t min_frames) {
  min_frames_ = min_frames;
  built_ = false;
  return *this;
}

ChipWriteGenerator &ChipWriteGenerator::add_fm_patch(const uint32_t frame,
                                                     const uint8_t channel,
                                                     const uint8_t algorithm,
                                                     const uint8_t carrier_tl,
                                                     const uint32_t cycle) {
  if (channel >= 6) {
    return *this;
  }
  const uint16_t bank = channel < 3 ? 0x000u : 0x100u;
  const uint16_t idx = static_cast<uint16_t>(channel % 3);

  // Set algorithm (register 0xB0 + idx) and carrier operator 4 TL (0x4C + idx).
  add_write(frame,
            AytherAudioWrite{cycle, static_cast<uint16_t>(bank + 0xB0u + idx),
                             static_cast<uint8_t>(algorithm & 0x07u), 0});
  add_write(frame,
            AytherAudioWrite{cycle, static_cast<uint16_t>(bank + 0x4Cu + idx),
                             static_cast<uint8_t>(carrier_tl & 0x7Fu), 0});
  return *this;
}

ChipWriteGenerator &ChipWriteGenerator::add_fm_note(
    const uint32_t start_frame, const uint32_t duration_frames,
    const uint8_t channel, const uint8_t midi_pitch, const uint8_t carrier_tl,
    const uint32_t start_cycle, const uint32_t end_cycle) {
  if (channel >= 6) {
    return *this;
  }
  const uint16_t bank = channel < 3 ? 0x000u : 0x100u;
  const uint16_t idx = static_cast<uint16_t>(channel % 3);

  uint8_t block = 0;
  uint16_t fnum = 0;
  encode_fm_freq(midi_pitch, pal_, block, fnum);

  const uint8_t a4 =
      static_cast<uint8_t>(((block & 0x07u) << 3) | ((fnum >> 8) & 0x07u));
  const uint8_t a0 = static_cast<uint8_t>(fnum & 0xFFu);

  add_write(start_frame,
            AytherAudioWrite{start_cycle,
                             static_cast<uint16_t>(bank + 0x4Cu + idx),
                             static_cast<uint8_t>(carrier_tl & 0x7Fu), 0});
  add_write(start_frame,
            AytherAudioWrite{start_cycle,
                             static_cast<uint16_t>(bank + 0xA4u + idx), a4, 0});
  add_write(start_frame,
            AytherAudioWrite{start_cycle,
                             static_cast<uint16_t>(bank + 0xA0u + idx), a0, 0});
  add_write(start_frame,
            AytherAudioWrite{
                start_cycle, 0x0028u,
                static_cast<uint8_t>(0xF0u | fm_key_channel_bits(channel)), 0});

  const uint32_t off_frame = start_frame + duration_frames;
  add_write(off_frame, AytherAudioWrite{end_cycle, 0x0028u,
                                        fm_key_channel_bits(channel), 0});
  return *this;
}

ChipWriteGenerator &ChipWriteGenerator::add_psg_note(
    const uint32_t start_frame, const uint32_t duration_frames,
    const uint8_t channel, const uint8_t midi_pitch, const uint8_t atten,
    const uint32_t start_cycle, const uint32_t end_cycle) {
  if (channel >= 4) {
    return *this;
  }
  if (channel < 3) {
    const uint16_t period = encode_psg_period(midi_pitch, pal_);
    const uint8_t latch =
        static_cast<uint8_t>(0x80u | ((channel * 2u) << 4) | (period & 0x0Fu));
    const uint8_t data = static_cast<uint8_t>((period >> 4) & 0x3Fu);
    add_write(start_frame, AytherAudioWrite{start_cycle, 0u, latch, 1});
    add_write(start_frame, AytherAudioWrite{start_cycle, 0u, data, 1});
  } else {
    // Channel 3 is noise; latch register 6.
    add_write(start_frame, AytherAudioWrite{start_cycle, 0u,
                                            static_cast<uint8_t>(0xE4u), 1});
  }

  const uint8_t atten_on = static_cast<uint8_t>(
      0x80u | ((channel * 2u + 1u) << 4) | (atten & 0x0Fu));
  const uint8_t atten_off =
      static_cast<uint8_t>(0x80u | ((channel * 2u + 1u) << 4) | 0x0Fu);
  add_write(start_frame, AytherAudioWrite{start_cycle, 0u, atten_on, 1});
  add_write(start_frame + duration_frames,
            AytherAudioWrite{end_cycle, 0u, atten_off, 1});
  return *this;
}

ChipWriteGenerator &ChipWriteGenerator::add_dac_burst(
    const uint32_t start_frame, const uint32_t duration_frames,
    const uint8_t base_sample, const uint8_t amplitude, const uint32_t cycle) {
  if (duration_frames == 0) {
    return *this;
  }
  add_write(start_frame, AytherAudioWrite{cycle, 0x002Bu, 0x80u, 0});
  const uint8_t hi = static_cast<uint8_t>(
      std::min<int>(255, static_cast<int>(base_sample) + amplitude / 2));
  const uint8_t lo = static_cast<uint8_t>(
      std::max<int>(0, static_cast<int>(base_sample) - amplitude / 2));
  for (uint32_t i = 0; i < duration_frames; ++i) {
    const uint32_t frame = start_frame + i;
    add_write(frame, AytherAudioWrite{cycle, 0x002Au, lo, 0});
    add_write(frame, AytherAudioWrite{cycle + 16, 0x002Au, hi, 0});
  }
  // Ensure 6 frames of silence after the burst to close the DAC block.
  set_min_frames(start_frame + duration_frames + 7);
  return *this;
}

ChipWriteGenerator
ChipWriteGenerator::from_note_stream(const NoteStream &stream, const bool pal) {
  ChipWriteGenerator gen;
  gen.set_pal(pal);
  gen.set_min_frames(stream.total_frames());

  // Pair note_on / note_off events by (chip, channel) to emit note writes.
  struct PendingNote {
    uint32_t start_frame = 0;
    uint32_t start_cycle = 0;
    uint8_t pitch = 60;
    int16_t intensity_eighth_db = 0;
    bool active = false;
  };
  PendingNote pending_fm[6]{};
  PendingNote pending_psg[4]{};

  for (const auto &ev : stream.events()) {
    if (ev.chip == static_cast<uint8_t>(ChipKind::fm) && ev.channel < 6) {
      auto &slot = pending_fm[ev.channel];
      if (ev.kind == NoteEventKind::note_on) {
        slot = PendingNote{ev.frame, ev.cycle, ev.pitch, ev.intensity_eighth_db,
                           true};
      } else if (ev.kind == NoteEventKind::note_off && slot.active) {
        const uint32_t dur =
            ev.frame > slot.start_frame ? (ev.frame - slot.start_frame) : 1u;
        const int tl_raw = std::clamp(-slot.intensity_eighth_db / 6, 0, 127);
        gen.add_fm_note(slot.start_frame, dur, ev.channel, slot.pitch,
                        static_cast<uint8_t>(tl_raw), slot.start_cycle,
                        ev.cycle);
        slot.active = false;
      }
    } else if (ev.chip == static_cast<uint8_t>(ChipKind::psg) &&
               ev.channel < 4) {
      auto &slot = pending_psg[ev.channel];
      if (ev.kind == NoteEventKind::note_on) {
        slot = PendingNote{ev.frame, ev.cycle, ev.pitch, ev.intensity_eighth_db,
                           true};
      } else if (ev.kind == NoteEventKind::note_off && slot.active) {
        const uint32_t dur =
            ev.frame > slot.start_frame ? (ev.frame - slot.start_frame) : 1u;
        const int atten_raw = std::clamp(-slot.intensity_eighth_db / 16, 0, 14);
        gen.add_psg_note(slot.start_frame, dur, ev.channel, slot.pitch,
                         static_cast<uint8_t>(atten_raw), slot.start_cycle,
                         ev.cycle);
        slot.active = false;
      }
    }
  }
  return gen;
}

void ChipWriteGenerator::ensure_built() const {
  if (built_) {
    return;
  }
  std::vector<StagedWrite> sorted = staged_;
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](const StagedWrite &a, const StagedWrite &b) {
                     return std::tie(a.frame, a.write.cycle, a.seq) <
                            std::tie(b.frame, b.write.cycle, b.seq);
                   });

  uint32_t frames = min_frames_;
  if (!sorted.empty()) {
    frames = std::max(frames, sorted.back().frame + 1);
  }

  ordered_writes_.clear();
  ordered_writes_.reserve(sorted.size());
  frame_index_.assign(frames, FrameSpan{});

  size_t idx = 0;
  for (uint32_t f = 0; f < frames; ++f) {
    const size_t start = ordered_writes_.size();
    while (idx < sorted.size() && sorted[idx].frame == f) {
      ordered_writes_.push_back(sorted[idx].write);
      ++idx;
    }
    frame_index_[f] = FrameSpan{start, ordered_writes_.size() - start};
  }

  total_frames_ = frames;
  built_ = true;
}

uint32_t ChipWriteGenerator::total_frames() const noexcept {
  ensure_built();
  return total_frames_;
}

std::span<const AytherAudioWrite>
ChipWriteGenerator::writes_at_frame(const uint32_t frame) const noexcept {
  ensure_built();
  if (frame >= frame_index_.size()) {
    return {};
  }
  const FrameSpan span = frame_index_[frame];
  return std::span<const AytherAudioWrite>(ordered_writes_.data() + span.offset,
                                           span.count);
}

} // namespace ayther::test::audio_fixture
