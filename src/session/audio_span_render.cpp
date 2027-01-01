#include "session/audio_span_render.h"

#include <algorithm>
#include <cmath>
#include <future>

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
                                 std::vector<std::uint32_t> gate_per_frame,
                                 const unsigned threads)
    : span_(span), solo_mask_(solo_mask != 0 ? solo_mask : ~0U),
      gate_(std::move(gate_per_frame)),
      target_((std::min)(span_samples(span.start, span.last, pal),
                         span.max_samples)) {
  // Only the channels that sound in the stretch are synthesized: most of the
  // cost is the frames before it, and a Sequence has a few channels.
  std::uint32_t heard = gate_.empty() ? ~0U : 0U;
  for (const std::uint32_t g : gate_)
    heard |= g;
  heard &= solo_mask_;
  std::vector<std::uint32_t> units; // what can go on a chip of its own
  for (int c = 0; c < ChipMirror::kFmChannels; ++c)
    if ((heard >> c & 1U) != 0)
      units.push_back(1U << c);
  // The PSG advances its four channels at once.
  constexpr std::uint32_t kPsg = ((1U << ChipMirror::kPsgChannels) - 1U)
                                 << ChipMirror::kFmChannels;
  if ((heard & kPsg) != 0)
    units.push_back(heard & kPsg);
  const std::size_t count =
      std::clamp<std::size_t>(units.size(), 1, (std::max)(threads, 1U));
  for (std::size_t i = 0; i < count; ++i) {
    auto lane = std::make_unique<Lane>();
    for (std::size_t u = i; u < units.size(); u += count)
      lane->channels |= units[u];
    lane->mirror.set_pal(pal);
    lane->mirror.set_wanted(lane->channels);
    lanes_.push_back(std::move(lane));
  }
  const double rate = lanes_.front()->mirror.rate();
  rs_.set_rates(rate, double(kRate));
  // The resampler starts one frame early, so that the first samples are
  // filtered with what precedes them, and on the sample of the take the
  // stretch starts at.
  if (span_.start < span_.last) {
    const std::uint64_t from =
        span_.start > 0
            ? (span_.start - 1) * frame_cycles(pal) / kCyclesPerChipSample
            : 0;
    rs_.seek(double(frame_sample(span_.start, pal)) * rate / kRate -
             double(from));
  }
  done_ = target_ == 0;
}

template <typename Channel>
void AudioSpanRender::push_mix(const std::uint32_t gate, const std::size_t n,
                               const Channel &channel) {
  blk_.assign(n * 2, 0.0F);
  for (int c = 0; c < ChipMirror::kChannels; ++c) {
    if ((gate & (1U << c)) == 0)
      continue;
    const float *ch = channel(c);
    if (ch == nullptr)
      continue;
    for (std::size_t i = 0; i < n * 2; ++i)
      blk_[i] += ch[i];
  }
  rs_.push(blk_.data(), n);
}

std::uint32_t AudioSpanRender::gate_of(const std::uint32_t frame) const {
  if (gate_.empty())
    return solo_mask_;
  const std::uint32_t f =
      std::clamp(frame, span_.start, span_.last - 1) - span_.start;
  return f < gate_.size() ? gate_[f] & solo_mask_ : 0U;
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
    for (const auto &lane : lanes_)
      lane->mirror.prime_frame(w, n);
    return;
  }
  for (const auto &lane : lanes_)
    lane->mirror.run_frame(w, n);
  if (before && f + 1 < span_.start)
    return;
  push_mix(gate_of(f), lanes_.front()->mirror.frame_samples(),
           [&](const int c) -> const float * {
             for (const auto &lane : lanes_)
               if (const float *ch = lane->mirror.channel(c))
                 return ch;
             return nullptr;
           });
  if (!before)
    drain();
  done_ = pcm_.size() / 2 >= target_;
}

void AudioSpanRender::run_lane(Lane &lane, const AytherAudioWrite *writes,
                               const std::uint32_t *offsets,
                               const std::uint32_t from,
                               const std::uint32_t to) const {
  for (auto &k : lane.kept)
    k.clear();
  lane.samples.clear();
  for (std::uint32_t f = from; f < to; ++f) {
    const AytherAudioWrite *w = writes + offsets[f];
    const std::uint32_t n = offsets[f + 1] - offsets[f];
    const bool kept = f + 1 >= span_.start;
    if (!kept && span_.start - f > span_.warm_frames) {
      lane.mirror.prime_frame(w, n);
      continue;
    }
    lane.mirror.run_frame(w, n);
    if (!kept)
      continue;
    const std::size_t samples = lane.mirror.frame_samples();
    lane.samples.push_back(samples);
    for (int c = 0; c < ChipMirror::kChannels; ++c)
      if (const float *ch = lane.mirror.channel(c))
        lane.kept[c].insert(lane.kept[c].end(), ch, ch + samples * 2);
  }
}

void AudioSpanRender::run(const AytherAudioWrite *writes,
                          const std::uint32_t *offsets,
                          const std::uint32_t frames) {
  // About a tenth of a second of work at most: it can be stopped in between.
  constexpr std::uint32_t kBlock = 256;
  if (done_)
    return;
  if (next_ >= frames || lanes_.size() == 1) {
    step(writes, offsets, frames);
    return;
  }
  const std::uint32_t from = next_;
  const std::uint32_t to = (std::min)((std::min)(from + kBlock, frames),
                                      (std::max)(span_.last, from + 1));
  {
    std::vector<std::future<void>> others;
    for (std::size_t i = 1; i < lanes_.size(); ++i)
      others.push_back(std::async(std::launch::async, [&, i] {
        run_lane(*lanes_[i], writes, offsets, from, to);
      }));
    run_lane(*lanes_.front(), writes, offsets, from, to);
    for (auto &o : others)
      o.get();
  }
  next_ = to;
  std::size_t at = 0; // where the frame starts in what the lanes kept
  std::size_t k = 0;
  for (std::uint32_t f =
           (std::max)(from, span_.start > 0 ? span_.start - 1 : 0);
       f < to && !done_; ++f, ++k) {
    const std::size_t n = lanes_.front()->samples[k];
    push_mix(gate_of(f), n, [&](const int c) -> const float * {
      for (const auto &lane : lanes_)
        if (!lane->kept[c].empty())
          return lane->kept[c].data() + at * 2;
      return nullptr;
    });
    at += n;
    if (f >= span_.start)
      drain();
    done_ = pcm_.size() / 2 >= target_;
  }
}

bool AudioSpanRender::audible() const noexcept {
  return std::any_of(pcm_.begin(), pcm_.end(),
                     [](const std::int16_t v) { return v != 0; });
}

} // namespace ayther::session
