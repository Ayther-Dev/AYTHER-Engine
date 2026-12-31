#include "session/audio_span_render.h"

#include <algorithm>
#include <cmath>

namespace ayther::session {

namespace {

// Lines per frame x M-cycles per line, and the master clock: the same clock
// the mirror runs on.
constexpr std::uint64_t kLineCycles = 3420;
constexpr std::uint64_t frame_cycles(const bool pal) noexcept {
  return (pal ? 313U : 262U) * kLineCycles;
}
constexpr std::uint64_t master_clock(const bool pal) noexcept {
  return pal ? 53203424U : 53693175U;
}
constexpr std::uint64_t kCyclesPerChipSample = 1008;

} // namespace

std::uint64_t AudioSpanRender::frame_sample(const std::uint32_t frame,
                                            const bool pal) noexcept {
  const std::uint64_t clock = master_clock(pal);
  return (frame * frame_cycles(pal) * kRate + clock / 2) / clock;
}

std::size_t AudioSpanRender::span_samples(const std::uint32_t start,
                                          const std::uint32_t last,
                                          const bool pal) noexcept {
  return last <= start ? 0
                       : static_cast<std::size_t>(frame_sample(last, pal) -
                                                  frame_sample(start, pal));
}

AudioSpanRender::AudioSpanRender(const Span &span, const bool pal,
                                 const std::uint32_t solo_mask,
                                 std::vector<std::uint32_t> gate_per_frame)
    : span_(span), solo_mask_(solo_mask != 0 ? solo_mask : ~0U),
      gate_(std::move(gate_per_frame)),
      target_((std::min)(span_samples(span.start, span.last, pal),
                         span.max_samples)) {
  mirror_.set_pal(pal);
  rs_.set_rates(mirror_.rate(), double(kRate));
  // The resampler starts one frame early, so that the first samples are
  // filtered with what precedes them, and on the sample of the take the
  // stretch starts at.
  if (span_.start < span_.last) {
    const std::uint64_t from =
        span_.start > 0
            ? (span_.start - 1) * frame_cycles(pal) / kCyclesPerChipSample
            : 0;
    rs_.seek(double(frame_sample(span_.start, pal)) * mirror_.rate() / kRate -
             double(from));
  }
  done_ = target_ == 0;
}

void AudioSpanRender::push_mix(const std::uint32_t gate) {
  const std::size_t n = mirror_.frame_samples();
  blk_.assign(n * 2, 0.0F);
  for (int c = 0; c < ChipMirror::kChannels; ++c) {
    if ((gate & (1U << c)) == 0)
      continue;
    const float *ch = mirror_.channel(c);
    if (ch == nullptr)
      continue;
    for (std::size_t i = 0; i < n * 2; ++i)
      blk_[i] += ch[i];
  }
  rs_.push(blk_.data(), n);
}

void AudioSpanRender::drain() {
  const std::size_t have = pcm_.size() / 2;
  const std::size_t want = (std::min)(rs_.available(), target_ - have);
  if (want == 0)
    return;
  blk_.assign(want * 2, 0.0F);
  const std::size_t got = rs_.pull(blk_.data(), want);
  for (std::size_t i = 0; i < got * 2; ++i)
    pcm_.push_back(static_cast<std::int16_t>(
        std::clamp(std::lrint(blk_[i] * 32767.0F), -32768L, 32767L)));
}

void AudioSpanRender::step(const AytherAudioWrite *writes,
                           const std::uint32_t *offsets,
                           const std::uint32_t cached) {
  if (done_)
    return;
  const auto gate_of = [&](const std::uint32_t frame) {
    if (gate_.empty())
      return solo_mask_;
    const std::uint32_t f =
        std::clamp(frame, span_.start, span_.last - 1) - span_.start;
    return f < gate_.size() ? gate_[f] & solo_mask_ : 0U;
  };
  if (next_ >= cached) {
    // The take ends here: the filter still needs what follows, silence.
    const std::vector<float> silence(64, 0.0F);
    while (pcm_.size() / 2 < target_) {
      rs_.push(silence.data(), silence.size() / 2);
      drain();
    }
    done_ = true;
    return;
  }
  const std::uint32_t f = next_++;
  const AytherAudioWrite *w = writes + offsets[f];
  const std::uint32_t n = offsets[f + 1] - offsets[f];
  const bool before = f < span_.start;
  // The frame right before always sounds: the filter reaches into it.
  if (before && f + 1 < span_.start && span_.start - f > span_.warm_frames) {
    mirror_.prime_frame(w, n);
    return;
  }
  mirror_.run_frame(w, n);
  if (before && f + 1 < span_.start)
    return;
  push_mix(gate_of(f));
  if (!before)
    drain();
  done_ = pcm_.size() / 2 >= target_;
}

bool AudioSpanRender::audible() const noexcept {
  return std::any_of(pcm_.begin(), pcm_.end(),
                     [](const std::int16_t v) { return v != 0; });
}

} // namespace ayther::session
