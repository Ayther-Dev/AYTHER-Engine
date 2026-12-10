#include <audio_fixture/note_stream_builder.hpp>

#include <algorithm>
#include <tuple>

namespace ayther::test::audio_fixture {

namespace {

bool event_order(const SyntheticNoteEvent &lhs, const SyntheticNoteEvent &rhs) {
  return std::tie(lhs.frame, lhs.cycle, lhs.chip, lhs.channel, lhs.kind,
                  lhs.pitch, lhs.signature, lhs.instrument,
                  lhs.intensity_eighth_db, lhs.trusted) <
         std::tie(rhs.frame, rhs.cycle, rhs.chip, rhs.channel, rhs.kind,
                  rhs.pitch, rhs.signature, rhs.instrument,
                  rhs.intensity_eighth_db, rhs.trusted);
}

void append_u8(std::vector<uint8_t> &out, const uint8_t v) { out.push_back(v); }

void append_u16_le(std::vector<uint8_t> &out, const uint16_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void append_u32_le(std::vector<uint8_t> &out, const uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void append_u64_le(std::vector<uint8_t> &out, const uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
  }
}

} // namespace

NoteStream::NoteStream(std::vector<SyntheticNoteEvent> events,
                       const uint32_t total_frames)
    : events_(std::move(events)), total_frames_(total_frames) {
  std::stable_sort(events_.begin(), events_.end(), event_order);
  if (!events_.empty()) {
    const uint32_t last_event_frame = events_.back().frame + 1;
    if (last_event_frame > total_frames_) {
      total_frames_ = last_event_frame;
    }
  }
  frame_index_.resize(total_frames_);
  size_t index = 0;
  for (uint32_t frame = 0; frame < total_frames_; ++frame) {
    const size_t start = index;
    while (index < events_.size() && events_[index].frame == frame) {
      ++index;
    }
    frame_index_[frame] = FrameSpan{start, index - start};
  }
}

std::span<const SyntheticNoteEvent>
NoteStream::events_at_frame(const uint32_t frame) const noexcept {
  if (frame >= frame_index_.size()) {
    return {};
  }
  const FrameSpan span = frame_index_[frame];
  return std::span<const SyntheticNoteEvent>(events_.data() + span.offset,
                                             span.count);
}

std::vector<uint8_t> NoteStream::to_canonical_bytes() const {
  std::vector<uint8_t> out;
  out.reserve(8 + events_.size() * 32);
  append_u32_le(out, total_frames_);
  append_u32_le(out, static_cast<uint32_t>(events_.size()));
  for (const auto &ev : events_) {
    append_u8(out, static_cast<uint8_t>(ev.kind));
    append_u32_le(out, ev.frame);
    append_u32_le(out, ev.cycle);
    append_u8(out, ev.chip);
    append_u8(out, ev.channel);
    append_u8(out, ev.pitch);
    append_u16_le(out, static_cast<uint16_t>(ev.intensity_eighth_db));
    append_u64_le(out, ev.signature);
    append_u64_le(out, ev.instrument);
    append_u8(out, ev.trusted ? 1u : 0u);
  }
  return out;
}

NoteStreamBuilder::NoteStreamBuilder(const uint64_t seed) : rng_state_(seed) {}

NoteStreamBuilder &NoteStreamBuilder::set_seed(const uint64_t seed) {
  rng_state_ = seed;
  return *this;
}

uint64_t NoteStreamBuilder::next_random() noexcept {
  // SplitMix64: deterministic across all compilers and architectures.
  rng_state_ += 0x9E3779B97F4A7C15ULL;
  uint64_t z = rng_state_;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31);
}

uint32_t NoteStreamBuilder::random_range(const uint32_t bound) noexcept {
  if (bound <= 1) {
    return 0;
  }
  return static_cast<uint32_t>(next_random() % bound);
}

NoteStreamBuilder &NoteStreamBuilder::add_note(const NoteSpec &spec) {
  const uint32_t end_frame = spec.start_frame + spec.duration_frames;
  SyntheticNoteEvent on_event;
  on_event.kind = NoteEventKind::note_on;
  on_event.frame = spec.start_frame;
  on_event.cycle = spec.start_cycle;
  on_event.chip = spec.chip;
  on_event.channel = spec.channel;
  on_event.pitch = spec.pitch;
  on_event.intensity_eighth_db = spec.intensity_eighth_db;
  on_event.signature = spec.signature;
  on_event.instrument = spec.instrument;
  on_event.trusted = true;

  SyntheticNoteEvent off_event = on_event;
  off_event.kind = NoteEventKind::note_off;
  off_event.frame = end_frame;
  off_event.cycle = spec.end_cycle;

  events_.push_back(on_event);
  events_.push_back(off_event);
  return *this;
}

NoteStreamBuilder &
NoteStreamBuilder::add_event(const SyntheticNoteEvent &event) {
  events_.push_back(event);
  return *this;
}

NoteStreamBuilder &
NoteStreamBuilder::set_min_frames(const uint32_t min_frames) {
  min_frames_ = min_frames;
  return *this;
}

NoteStreamBuilder &NoteStreamBuilder::add_noise(const uint32_t start_frame,
                                                const uint32_t frame_count,
                                                const uint32_t note_count,
                                                const uint8_t chip_mask) {
  if (frame_count == 0 || note_count == 0 || chip_mask == 0) {
    return *this;
  }

  std::vector<uint8_t> chips;
  if ((chip_mask & 0x1u) != 0) {
    chips.push_back(static_cast<uint8_t>(ChipKind::fm));
  }
  if ((chip_mask & 0x2u) != 0) {
    chips.push_back(static_cast<uint8_t>(ChipKind::psg));
  }
  if ((chip_mask & 0x4u) != 0) {
    chips.push_back(static_cast<uint8_t>(ChipKind::pcm));
  }
  if (chips.empty()) {
    return *this;
  }

  for (uint32_t i = 0; i < note_count; ++i) {
    const uint8_t chip =
        chips[random_range(static_cast<uint32_t>(chips.size()))];
    const uint32_t max_ch =
        chip == static_cast<uint8_t>(ChipKind::fm)
            ? 6
            : (chip == static_cast<uint8_t>(ChipKind::psg) ? 4 : 8);
    const uint8_t channel = static_cast<uint8_t>(random_range(max_ch));
    const uint32_t offset = random_range(frame_count);
    const uint32_t duration = 1 + random_range(4);
    const uint64_t inst = 0xDEAD000000000000ULL | (next_random() & 0xFFFFULL);
    const uint64_t sig = next_random();
    const uint8_t pitch = static_cast<uint8_t>(36 + random_range(60));
    const int16_t intensity = -static_cast<int16_t>(random_range(64));

    add_note(NoteSpec{
        .start_frame = start_frame + offset,
        .start_cycle = random_range(500),
        .duration_frames = duration,
        .end_cycle = random_range(500),
        .chip = chip,
        .channel = channel,
        .pitch = pitch,
        .intensity_eighth_db = intensity,
        .signature = sig,
        .instrument = inst,
    });
  }
  return *this;
}

NoteStreamBuilder &
NoteStreamBuilder::add_timing_jitter(const int32_t max_frame_jitter,
                                     const uint32_t max_cycle_jitter) {
  for (auto &ev : events_) {
    if (max_frame_jitter > 0) {
      const int32_t span = max_frame_jitter * 2 + 1;
      const int32_t delta =
          static_cast<int32_t>(random_range(static_cast<uint32_t>(span))) -
          max_frame_jitter;
      const int64_t shifted = static_cast<int64_t>(ev.frame) + delta;
      ev.frame = shifted < 0 ? 0u : static_cast<uint32_t>(shifted);
    }
    if (max_cycle_jitter > 0) {
      ev.cycle += random_range(max_cycle_jitter + 1);
    }
  }
  return *this;
}

NoteStreamBuilder &
NoteStreamBuilder::apply_tempo_change(const uint32_t from_frame,
                                      const uint32_t num, const uint32_t den) {
  if (den == 0) {
    return *this;
  }
  for (auto &ev : events_) {
    if (ev.frame >= from_frame) {
      const uint64_t delta = ev.frame - from_frame;
      ev.frame = from_frame + static_cast<uint32_t>((delta * num) / den);
      ev.cycle =
          static_cast<uint32_t>((static_cast<uint64_t>(ev.cycle) * num) / den);
    }
  }
  return *this;
}

NoteStreamBuilder &
NoteStreamBuilder::insert_pause(const uint32_t at_frame,
                                const uint32_t pause_frames) {
  for (auto &ev : events_) {
    if (ev.frame >= at_frame) {
      ev.frame += pause_frames;
    }
  }
  return *this;
}

NoteStreamBuilder &
NoteStreamBuilder::add_overlay_sfx(const std::vector<NoteSpec> &sfx_notes,
                                   const uint32_t at_frame) {
  for (const auto &note : sfx_notes) {
    NoteSpec shifted = note;
    shifted.start_frame += at_frame;
    add_note(shifted);
  }
  return *this;
}

NoteStreamBuilder &
NoteStreamBuilder::add_jingle(const std::vector<NoteSpec> &jingle_notes,
                              const uint32_t at_frame) {
  for (const auto &note : jingle_notes) {
    NoteSpec shifted = note;
    shifted.start_frame += at_frame;
    add_note(shifted);
  }
  return *this;
}

NoteStream NoteStreamBuilder::build() const {
  return NoteStream(events_, min_frames_);
}

} // namespace ayther::test::audio_fixture
