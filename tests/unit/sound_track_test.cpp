// A sound track: what it keeps comes back the same, a damaged one is refused,
// and what it renders is what the take gives.
#include "ayther_sound_track.h"
#include "session/audio_span_gate.h"
#include "session/audio_span_render.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

struct Frame {
  std::vector<AytherAudioWrite> w;
  void put(uint8_t chip, uint16_t addr, uint8_t data) {
    AytherAudioWrite x{};
    x.cycle = static_cast<uint32_t>(1000 + w.size() * 90);
    x.chip = chip;
    x.addr = addr;
    x.data = data;
    w.push_back(x);
  }
  void tone(uint8_t ch, uint16_t period, uint8_t atten) {
    const auto latch = static_cast<uint8_t>(0x80 | (ch << 5));
    put(1, 0, static_cast<uint8_t>(latch | (period & 15)));
    put(1, 0, static_cast<uint8_t>(period >> 4));
    put(1, 0, static_cast<uint8_t>(latch | 0x10 | atten));
  }
  void off(uint8_t ch) { put(1, 0, static_cast<uint8_t>(0x9F | (ch << 5))); }
  void patch() {
    for (uint16_t op = 0; op < 16; op += 4) {
      put(0, 0x30 + op, 0x01);
      put(0, 0x40 + op, 0x10);
      put(0, 0x50 + op, 0x1F);
      put(0, 0x60 + op, 0x08);
      put(0, 0x70 + op, 0x02);
      put(0, 0x80 + op, 0x4F);
    }
    put(0, 0xB0, 0x07);
    put(0, 0xB4, 0xC0);
    put(0, 0xA4, 0x22);
    put(0, 0xA0, 0x69);
  }
};

/// Two square waves that overlap and an FM note, over two seconds.
ayther::SoundTrack song() {
  ayther::SoundTrack t;
  for (uint32_t f = 0; f < 120; ++f) {
    Frame x;
    if (f == 0) {
      for (uint8_t c = 0; c < 4; ++c)
        x.off(c);
      x.patch();
    }
    if (f == 10)
      x.tone(0, 254, 2);
    if (f == 30)
      x.off(0);
    if (f == 20)
      x.tone(1, 380, 4);
    if (f == 60)
      x.off(1);
    if (f == 40)
      x.put(0, 0x28, 0xF0);
    if (f == 90)
      x.put(0, 0x28, 0x00);
    t.push_frame(x.w.data(), static_cast<uint32_t>(x.w.size()));
  }
  return t;
}

bool same(const ayther::SoundTrack &a, const ayther::SoundTrack &b) {
  return a.pal == b.pal && a.sounding_at_start == b.sounding_at_start &&
         a.offsets == b.offsets &&
         a.settings.has_value() == b.settings.has_value() &&
         (!a.settings ||
          std::memcmp(&*a.settings, &*b.settings, sizeof(*a.settings)) == 0) &&
         a.writes.size() == b.writes.size() &&
         std::equal(a.writes.begin(), a.writes.end(), b.writes.begin(),
                    [](const auto &x, const auto &y) {
                      return x.cycle == y.cycle && x.addr == y.addr &&
                             x.data == y.data && x.chip == y.chip;
                    });
}
} // namespace

int main() {
  using namespace ayther;
  SoundTrack t = song();
  t.settings.emplace().fm_regs[0xB0] = 0x32;

  // -- What is kept -------------------------------------------------------
  std::vector<uint8_t> bytes;
  std::string error;
  SoundTrack back;
  check(write_sound_track(t, bytes, &error), "a track is written");
  check(read_sound_track(bytes, back, &error) && same(t, back),
        "and comes back the same");
  check(sound_track_id(back) == sound_track_id(t), "with the same id");
  SoundTrack odd = t;
  odd.pal = true;
  odd.sounding_at_start = uint16_t{0x203};
  odd.writes.front().cycle = 0xFFFFFFF0u; // out of order: still exact
  check(write_sound_track(odd, bytes) && read_sound_track(bytes, back) &&
            same(odd, back),
        "a PAL track and cycles that go back are exact");
  check(sound_track_id(odd) != sound_track_id(t),
        "another content, another id");
  const SoundTrack none;
  check(write_sound_track(none, bytes) && read_sound_track(bytes, back) &&
            back.empty(),
        "an empty track is valid");

  // -- What is refused ----------------------------------------------------
  (void)write_sound_track(t, bytes);
  size_t taken = 0;
  for (size_t i = 0; i < bytes.size(); ++i) {
    auto bad = bytes;
    bad[i] ^= 0x41;
    taken += read_sound_track(bad, back) ? 1 : 0;
  }
  check(taken == 0, "a changed byte anywhere is refused");
  for (size_t n = 0; n < bytes.size(); ++n)
    taken += read_sound_track(std::span(bytes).first(n), back) ? 1 : 0;
  check(taken == 0 && back.empty(), "a cut one too, and nothing is left");
  SoundTrackLimits small;
  small.max_frames = 10;
  check(!write_sound_track(t, bytes, &error, small) && !error.empty(),
        "past the limits it is not written");
  SoundTrack broken = t;
  broken.offsets[3] = 100000;
  check(!write_sound_track(broken, bytes), "nor when it is malformed");

  // -- Its events ---------------------------------------------------------
  t.settings.reset();
  const auto events = sound_track_events(t);
  const auto find = [&](uint8_t chip, uint8_t ch, uint32_t from) {
    return std::find_if(events.begin(), events.end(), [&](const auto &e) {
      return e.chip == chip && e.channel == ch && e.start_frame == from;
    });
  };
  const auto low = find(1, 0, 10), high = find(1, 1, 20), fm = find(0, 0, 40);
  const bool all =
      low != events.end() && high != events.end() && fm != events.end();
  check(all && events.size() == 3, "each note is an event, and nothing else");
  if (!all)
    return 1;

  // -- What it renders ----------------------------------------------------
  using session::AudioSpanRender;
  const auto direct = [&](uint32_t a, uint32_t b, uint32_t solo,
                          std::vector<uint32_t> gate) {
    AudioSpanRender::Span s;
    s.start = a;
    s.last = b;
    AudioSpanRender r(s, false, solo, std::move(gate));
    while (!r.done())
      r.step(t.writes.data(), t.offsets.data(), t.frames());
    return r.pcm();
  };
  SoundSpan s;
  s.first = 20;
  s.last = 49;
  const auto mix = render_sound_span(t, events, s);
  check(mix == direct(20, 50, 0, {}), "a stretch is the take's own sound");
  check(mix.size() / 2 == sound_track_sample(t, 50) - sound_track_sample(t, 20),
        "and lasts exactly its frames");
  s.signatures = {high->signature};
  const auto one = render_sound_span(t, events, s);
  check(one == direct(20, 50, 0,
                      session::build_span_gate(events, 20, 50, s.signatures,
                                               session::kWholeTail, 50)) &&
            one != mix,
        "a sound alone leaves out the ones around it");
  s.solo_mask = ayther_chan_bit(0, 3);
  s.signatures.clear();
  const auto quiet = render_sound_span(t, events, s);
  check(
      std::all_of(quiet.begin(), quiet.end(), [](int16_t v) { return v == 0; }),
      "a channel with nothing is silent");
  s = {};
  s.first = 40;
  s.last = 95;
  s.tail = 600;
  s.ring_out = true;
  s.signatures = {fm->signature};
  const auto ring = render_sound_span(t, events, s);
  check(ring.size() / 2 >=
            sound_track_sample(t, 96) - sound_track_sample(t, 40),
        "a tail never cuts the stretch");
  {
    // More threads give the same samples: with and without signatures, from
    // the first frame, in one block or several, and past the end.
    bool same = true;
    for (const uint32_t first : {0U, 1U, 20U, 60U})
      for (const bool named : {false, true})
        for (const unsigned threads : {2U, 3U, 16U}) {
          SoundSpan p;
          p.first = first;
          p.last = first + 60;
          if (named)
            p.signatures = {fm->signature, high->signature};
          SoundRenderControl c;
          c.threads = threads;
          const auto lone = render_sound_span(t, events, p);
          same &= !lone.empty() && render_sound_span(t, events, p, &c) == lone;
        }
    SoundTrack longer = t;
    for (uint32_t f = 0; f < 700; ++f)
      longer.push_frame(t.writes.data() + t.offsets[f % t.frames()],
                        t.offsets[f % t.frames() + 1] -
                            t.offsets[f % t.frames()]);
    SoundSpan p;
    p.first = 300;
    p.last = longer.frames() - 1;
    SoundRenderControl c;
    c.threads = 7;
    same &= render_sound_span(longer, events, p, &c) ==
            render_sound_span(longer, events, p);
    check(same, "the threads do not change the sound");
    c.cancel = true;
    check(render_sound_span(longer, events, p, &c).empty(),
          "and it can be stopped");
  }
  s.first = 500;
  s.last = 510;
  check(render_sound_span(t, events, s).empty(),
        "a stretch outside the track gives nothing");

  // -- A track that begins in the middle ----------------------------------
  SoundTrack half;
  auto &set = half.settings.emplace();
  for (uint32_t i = 0; i < t.offsets[1]; ++i)
    if (t.writes[i].chip == 0 && t.writes[i].addr < 0x200)
      set.fm_regs[t.writes[i].addr] = t.writes[i].data;
  std::fill(std::begin(set.psg_atten), std::end(set.psg_atten), uint8_t{15});
  half.start_from_settings();
  for (uint32_t f = 35; f < t.frames(); ++f)
    half.push_frame(t.writes.data() + t.offsets[f],
                    t.offsets[f + 1] - t.offsets[f]);
  const auto late = sound_track_events(half);
  const auto again = std::find_if(late.begin(), late.end(), [](const auto &e) {
    return e.chip == 0 && e.channel == 0 && e.start_frame == 5;
  });
  check(again != late.end() && again->signature == fm->signature,
        "a note whose timbre was set before the track is the same sound");
  SoundSpan h;
  h.first = 5;
  h.last = 40;
  h.solo_mask = 1;
  SoundSpan w = h;
  w.first += 35;
  w.last += 35;
  const auto a = render_sound_span(half, late, h);
  const auto b = render_sound_span(t, events, w);
  const auto peak = [](const std::vector<int16_t> &v) {
    int p = 0;
    for (const int16_t x : v)
      p = (std::max)(p, std::abs(int(x)));
    return p;
  };
  check(peak(b) > 500 && std::abs(peak(a) - peak(b)) < peak(b) / 10,
        "and sounds as loud as in the whole one");
  return failures == 0 ? 0 : 1;
}
