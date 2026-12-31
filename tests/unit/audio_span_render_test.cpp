// The original audio of a stretch of a take, as an exported Sequence gets it:
// exact length, and the same samples whatever stretch asks for them.
#include "session/audio_span_render.h"

#include <cstdio>
#include <vector>

namespace {
using ayther::session::AudioSpanRender;

int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

/// The writes of a take, frame by frame.
struct Take {
  std::vector<AytherAudioWrite> writes;
  std::vector<std::uint32_t> offsets{0};

  void fm(std::uint32_t cycle, std::uint16_t reg, std::uint8_t data) {
    AytherAudioWrite w{};
    w.cycle = cycle;
    w.chip = 0;
    w.addr = reg;
    w.data = data;
    writes.push_back(w);
  }
  void psg(std::uint32_t cycle, std::uint8_t data) {
    AytherAudioWrite w{};
    w.cycle = cycle;
    w.chip = 1;
    w.data = data;
    writes.push_back(w);
  }
  void end_frame() {
    offsets.push_back(static_cast<std::uint32_t>(writes.size()));
  }
  std::uint32_t frames() const {
    return static_cast<std::uint32_t>(offsets.size() - 1);
  }
};

/// An FM note with a slow decay held for the whole take, and a square wave.
Take held_note(const std::uint32_t frames) {
  Take t;
  for (std::uint16_t op = 0; op < 16; op += 4) {
    t.fm(0, static_cast<std::uint16_t>(0x30 + op), 0x01); // multiple 1
    t.fm(0, static_cast<std::uint16_t>(0x40 + op), 0x10); // level
    t.fm(0, static_cast<std::uint16_t>(0x50 + op), 0x1F); // attack
    t.fm(0, static_cast<std::uint16_t>(0x60 + op), 0x08); // decay
    t.fm(0, static_cast<std::uint16_t>(0x70 + op), 0x02);
    t.fm(0, static_cast<std::uint16_t>(0x80 + op), 0x4F);
  }
  t.fm(0, 0xB0, 0x07); // four carriers
  t.fm(0, 0xB4, 0xC0); // both sides
  t.fm(0, 0xA4, 0x22);
  t.fm(0, 0xA0, 0x69);
  t.fm(5000, 0x28, 0xF0); // key on, channel 1
  t.psg(0, 0x8E);
  t.psg(0, 0x0F);
  t.psg(0, 0x94);
  t.end_frame();
  while (t.frames() < frames)
    t.end_frame();
  return t;
}

std::vector<std::int16_t> render(const Take &t, const std::uint32_t start,
                                 const std::uint32_t last,
                                 const std::uint32_t mask = 0,
                                 std::vector<std::uint32_t> gate = {}) {
  AudioSpanRender::Span span;
  span.start = start;
  span.last = last;
  AudioSpanRender r(span, false, mask, std::move(gate));
  while (!r.done())
    r.step(t.writes.data(), t.offsets.data(), t.frames());
  return std::move(r.pcm());
}

bool silent(const std::vector<std::int16_t> &pcm) {
  for (const std::int16_t v : pcm)
    if (v != 0)
      return false;
  return true;
}
} // namespace

int main() {
  const Take t = held_note(120);

  const auto whole = render(t, 0, 120);
  check(!silent(whole), "the take sounds");
  // 59.9227 frames per second at 44100 Hz.
  check(whole.size() / 2 == 88314, "120 frames last 88314 samples, no more");

  std::vector<std::int16_t> joined;
  const std::uint32_t cuts[] = {0, 1, 17, 60, 61, 119, 120};
  for (std::size_t i = 0; i + 1 < std::size(cuts); ++i) {
    const auto part = render(t, cuts[i], cuts[i + 1]);
    check(part.size() / 2 ==
              AudioSpanRender::span_samples(cuts[i], cuts[i + 1], false),
          "each stretch lasts what its frames last");
    joined.insert(joined.end(), part.begin(), part.end());
  }
  check(joined == whole,
        "stretches that follow each other are the take, sample by sample");

  const std::uint32_t fm = 1U << 0;
  const std::uint32_t psg = 1U << 6;
  check(!silent(render(t, 30, 60, fm)) && !silent(render(t, 30, 60, psg)),
        "each channel sounds alone");
  check(silent(render(t, 30, 60, 1U << 3)),
        "a channel with no notes is silent");
  check(silent(render(t, 30, 60, fm, std::vector<std::uint32_t>(30, psg))),
        "an event in another channel does not open one that was not asked for");
  std::vector<std::uint32_t> half(30, 0);
  for (std::size_t i = 0; i < 15; ++i)
    half[i] = fm;
  const auto gated = render(t, 30, 60, 0, half);
  const std::size_t cut = AudioSpanRender::span_samples(30, 46, false) * 2;
  check(!silent(gated) &&
            silent({gated.begin() + static_cast<std::ptrdiff_t>(cut),
                    gated.end()}) &&
            gated.size() / 2 == AudioSpanRender::span_samples(30, 60, false),
        "a gate silences its frames and keeps the length");
  check(render(t, 40, 40).empty(), "an empty stretch gives nothing");

  std::printf("%s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
