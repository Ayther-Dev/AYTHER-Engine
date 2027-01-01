// Stream layout (little-endian):
//   magic[4] "AYST" · u32 schema · u32 flags (1 = PAL, 2 = settings,
//   4 = channels sounding at the start, in the high 16 bits)
//   u32 frames · u32 writes · settings (when flagged)
//   u32 raw_size · u32 packed_size · zstd(columns) · u32 crc32 (IEEE)
// Columns, each byte plane together, which is what makes it small: writes per
// frame (3 planes) · cycles since the previous write of the frame (4) ·
// address (2) · chip · data.
#include "ayther_sound_track.h"

#include "ayther/voice_router.h"
#include "ayther_recording.h"
#include "session/audio_span_gate.h"
#include "session/audio_span_render.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <type_traits>

#include <zstd.h>

namespace ayther {
namespace {

constexpr std::array<uint8_t, 4> kMagic = {'A', 'Y', 'S', 'T'};
constexpr uint32_t kFlagPal = 1;
constexpr uint32_t kFlagSettings = 2;
constexpr uint32_t kFlagSounding = 4;
constexpr size_t kSettingsBytes = sizeof(AytherChipSettingsSnapshot);
static_assert(std::is_trivially_copyable_v<AytherChipSettingsSnapshot>);
constexpr size_t kFixedBytes = 20;
constexpr size_t kFrameBytes = 3;
constexpr size_t kWriteBytes = 8;

uint32_t crc32_ieee(std::span<const uint8_t> data) noexcept {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k)
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      t[i] = c;
    }
    return t;
  }();
  uint32_t c = 0xFFFFFFFFu;
  for (const uint8_t b : data)
    c = table[(c ^ b) & 0xFFu] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

void put_u32(std::vector<uint8_t> &out, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint32_t get_u32(const uint8_t *p) noexcept {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

bool well_formed(const SoundTrack &t, const SoundTrackLimits &limits,
                 std::string *error) {
  const auto fail = [&](const char *why) {
    if (error)
      *error = why;
    return false;
  };
  if (t.offsets.empty() || t.offsets.front() != 0 ||
      t.offsets.back() != t.writes.size() ||
      !std::is_sorted(t.offsets.begin(), t.offsets.end()))
    return fail("the frames do not match the writes");
  if (t.offsets.size() - 1 > limits.max_frames)
    return fail("too many frames");
  if (t.writes.size() > limits.max_writes)
    return fail("too many writes");
  for (size_t f = 0; f + 1 < t.offsets.size(); ++f)
    if (t.offsets[f + 1] - t.offsets[f] >= 1u << 24)
      return fail("too many writes in a frame");
  return true;
}

uint32_t flags_of(const SoundTrack &t) noexcept {
  return (t.pal ? kFlagPal : 0u) | (t.settings ? kFlagSettings : 0u) |
         (t.sounding_at_start
              ? kFlagSounding | (uint32_t(*t.sounding_at_start) << 16)
              : 0u);
}

std::vector<uint8_t> columns(const SoundTrack &t) {
  std::vector<uint8_t> raw;
  raw.reserve(t.frames() * kFrameBytes + t.writes.size() * kWriteBytes);
  const auto put = [&](uint32_t v) { raw.push_back(static_cast<uint8_t>(v)); };
  for (int b = 0; b < 3; ++b)
    for (uint32_t f = 0; f < t.frames(); ++f)
      put((t.offsets[f + 1] - t.offsets[f]) >> (8 * b));
  std::vector<uint32_t> steps;
  steps.reserve(t.writes.size());
  for (uint32_t f = 0; f < t.frames(); ++f) {
    uint32_t prev = 0;
    for (uint32_t i = t.offsets[f]; i < t.offsets[f + 1]; ++i) {
      steps.push_back(t.writes[i].cycle - prev); // wraps: read back the same
      prev = t.writes[i].cycle;
    }
  }
  for (int b = 0; b < 4; ++b)
    for (const uint32_t s : steps)
      put(s >> (8 * b));
  for (const auto &w : t.writes)
    put(w.addr);
  for (const auto &w : t.writes)
    put(static_cast<uint32_t>(w.addr) >> 8);
  for (const auto &w : t.writes)
    put(w.chip);
  for (const auto &w : t.writes)
    put(w.data);
  return raw;
}

struct EventsFree {
  void operator()(AytherAudioEventDetector *d) const noexcept {
    ayther_audio_event_free(d);
  }
};
using EventDetector = std::unique_ptr<AytherAudioEventDetector, EventsFree>;

/// Whether each channel moves more than the noise of a silent one over
/// [first, first + n), as the session asks the emulator.
uint32_t sounding(const SoundTrack &t, uint32_t first, uint32_t n) {
  constexpr uint32_t kWarm = 60; // the ones before only set the registers
  constexpr float kNoise = 200.0F / 32767.0F;
  ChipMirror mirror;
  mirror.set_pal(t.pal);
  std::array<float, ChipMirror::kChannels> lo{}, hi{};
  for (uint32_t f = 0; f < first + n; ++f) {
    const AytherAudioWrite *w = t.writes.data() + t.offsets[f];
    const uint32_t count = t.offsets[f + 1] - t.offsets[f];
    if (f + kWarm < first) {
      mirror.prime_frame(w, count);
      continue;
    }
    mirror.run_frame(w, count);
    if (f < first)
      continue;
    for (size_t c = 0; c < lo.size(); ++c)
      if (const float *pcm = mirror.channel(static_cast<int>(c)))
        for (size_t i = 0; i < mirror.frame_samples() * 2; ++i) {
          lo[c] = (std::min)(lo[c], pcm[i]);
          hi[c] = (std::max)(hi[c], pcm[i]);
        }
  }
  uint32_t mask = 0;
  for (size_t c = 0; c < lo.size(); ++c)
    if (hi[c] - lo[c] > kNoise)
      mask |= 1u << c;
  return mask;
}

} // namespace

void SoundTrack::push_frame(const AytherAudioWrite *w, uint32_t n) {
  if (w != nullptr && n > 0)
    writes.insert(writes.end(), w, w + n);
  offsets.push_back(static_cast<uint32_t>(writes.size()));
}

void SoundTrack::start_from_settings() {
  if (!settings || !writes.empty() || offsets.size() != 1)
    return;
  const auto fm = [&](uint16_t reg, uint8_t data) {
    AytherAudioWrite w{};
    w.addr = reg;
    w.data = data;
    writes.push_back(w);
  };
  const auto &s = *settings;
  fm(0x22, s.fm_regs[0x22]);
  fm(0x27, s.fm_regs[0x27] & 0xC0);
  fm(0x2B, s.dac_enabled ? 0x80 : 0x00);
  for (uint16_t bank = 0; bank < 0x200; bank += 0x100) {
    for (uint16_t r = 0x30; r < 0xA0; ++r)
      if ((r & 3) != 3)
        fm(bank | r, s.fm_regs[bank | r]);
    // The high byte of a frequency waits for the low one.
    for (uint16_t r = 0xA0; r < 0xB0; r += 8)
      for (uint16_t c = 0; c < 3; ++c) {
        fm(bank | (r + 4 + c), s.fm_regs[bank | (r + 4 + c)]);
        fm(bank | (r + c), s.fm_regs[bank | (r + c)]);
      }
    for (uint16_t r = 0xB0; r < 0xB7; ++r)
      if ((r & 3) != 3)
        fm(bank | r, s.fm_regs[bank | r]);
  }
  for (uint8_t c = 0; c < 4; ++c) {
    const auto psg = [&](uint32_t data) {
      AytherAudioWrite w{};
      w.chip = 1;
      w.data = static_cast<uint8_t>(data);
      writes.push_back(w);
    };
    const uint32_t latch = 0x80u | (uint32_t(c) << 5);
    if (c < 3) {
      psg(latch | (s.psg_freq[c] & 0x0Fu));
      psg((s.psg_freq[c] >> 4) & 0x3Fu);
    } else {
      psg(latch | (s.psg_freq[c] & 0x07u));
    }
    psg(latch | 0x10u | (s.psg_atten[c] & 0x0Fu));
  }
}

std::optional<AytherChipSettingsSnapshot>
sound_track_settings(const AytherRecording &rec) {
  AytherChipSettingsSnapshot s{};
  if (rec.audio_chip_snapshot.size() == sizeof(s)) {
    std::memcpy(&s, rec.audio_chip_snapshot.data(), sizeof(s));
    return s;
  }
  if (rec.audio_fm_regs.size() != sizeof(s.fm_regs))
    return std::nullopt;
  std::memcpy(s.fm_regs, rec.audio_fm_regs.data(), sizeof(s.fm_regs));
  s.fm_trusted_mask = 0x3f;
  return s;
}

uint64_t sound_track_id(const SoundTrack &track) {
  uint64_t h = 1469598103934665603ull;
  const auto mix = [&](const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ++i)
      h = (h ^ p[i]) * 1099511628211ull;
  };
  const uint32_t f = flags_of(track);
  const uint8_t head[4] = {uint8_t(f), uint8_t(f >> 8), uint8_t(f >> 16),
                           uint8_t(f >> 24)};
  mix(head, sizeof(head));
  if (track.settings)
    mix(reinterpret_cast<const uint8_t *>(&*track.settings), kSettingsBytes);
  const auto raw = columns(track);
  mix(raw.data(), raw.size());
  return h != 0 ? h : 1;
}

bool write_sound_track(const SoundTrack &track, std::vector<uint8_t> &out,
                       std::string *error, const SoundTrackLimits &limits) {
  out.clear();
  if (!well_formed(track, limits, error))
    return false;
  const auto raw = columns(track);
  std::vector<uint8_t> packed(ZSTD_compressBound(raw.size()));
  const size_t n =
      ZSTD_compress(packed.data(), packed.size(), raw.data(), raw.size(), 9);
  if (ZSTD_isError(n)) {
    if (error)
      *error = ZSTD_getErrorName(n);
    return false;
  }
  out.insert(out.end(), kMagic.begin(), kMagic.end());
  put_u32(out, kSoundTrackSchema);
  put_u32(out, flags_of(track));
  put_u32(out, track.frames());
  put_u32(out, static_cast<uint32_t>(track.writes.size()));
  if (track.settings) {
    const auto *p = reinterpret_cast<const uint8_t *>(&*track.settings);
    out.insert(out.end(), p, p + kSettingsBytes);
  }
  put_u32(out, static_cast<uint32_t>(raw.size()));
  put_u32(out, static_cast<uint32_t>(n));
  out.insert(out.end(), packed.begin(),
             packed.begin() + static_cast<std::ptrdiff_t>(n));
  put_u32(out, crc32_ieee(out));
  return true;
}

bool read_sound_track(std::span<const uint8_t> bytes, SoundTrack &out,
                      std::string *error, const SoundTrackLimits &limits) {
  out = SoundTrack{};
  const auto fail = [&](const char *why) {
    out = SoundTrack{};
    if (error)
      *error = why;
    return false;
  };
  if (bytes.size() < kFixedBytes + 12 ||
      !std::equal(kMagic.begin(), kMagic.end(), bytes.begin()))
    return fail("not a sound track");
  if (get_u32(&bytes[4]) != kSoundTrackSchema)
    return fail("written by another version");
  if (crc32_ieee(bytes.first(bytes.size() - 4)) !=
      get_u32(&bytes[bytes.size() - 4]))
    return fail("damaged");
  const uint32_t flags = get_u32(&bytes[8]);
  const uint32_t frames = get_u32(&bytes[12]);
  const uint32_t count = get_u32(&bytes[16]);
  if (frames > limits.max_frames || count > limits.max_writes)
    return fail("over the limits");
  size_t pos = kFixedBytes;
  if (flags & kFlagSettings) {
    if (bytes.size() < pos + kSettingsBytes + 12)
      return fail("truncated");
    std::memcpy(&out.settings.emplace(), &bytes[pos], kSettingsBytes);
    pos += kSettingsBytes;
  }
  const size_t raw_size = get_u32(&bytes[pos]);
  const size_t packed = get_u32(&bytes[pos + 4]);
  pos += 8;
  if (raw_size != frames * kFrameBytes + size_t(count) * kWriteBytes ||
      bytes.size() != pos + packed + 4)
    return fail("truncated");
  std::vector<uint8_t> raw(raw_size);
  const size_t got =
      ZSTD_decompress(raw.data(), raw.size(), bytes.data() + pos, packed);
  if (ZSTD_isError(got) || got != raw_size)
    return fail("damaged");
  out.pal = (flags & kFlagPal) != 0;
  if (flags & kFlagSounding)
    out.sounding_at_start = static_cast<uint16_t>(flags >> 16);
  const uint8_t *p = raw.data();
  out.offsets.reserve(size_t(frames) + 1);
  uint64_t total = 0;
  for (uint32_t f = 0; f < frames; ++f) {
    total += uint32_t(p[f]) | (uint32_t(p[size_t(frames) + f]) << 8) |
             (uint32_t(p[2 * size_t(frames) + f]) << 16);
    if (total > count)
      return fail("damaged");
    out.offsets.push_back(static_cast<uint32_t>(total));
  }
  if (total != count)
    return fail("damaged");
  p += frames * kFrameBytes;
  const size_t n = count;
  out.writes.resize(n);
  for (uint32_t f = 0; f < frames; ++f) {
    uint32_t cycle = 0;
    for (size_t i = out.offsets[f]; i < out.offsets[f + 1]; ++i) {
      cycle += uint32_t(p[i]) | (uint32_t(p[n + i]) << 8) |
               (uint32_t(p[2 * n + i]) << 16) | (uint32_t(p[3 * n + i]) << 24);
      AytherAudioWrite w{};
      w.cycle = cycle;
      w.addr = static_cast<uint16_t>(p[4 * n + i] | (p[5 * n + i] << 8));
      w.chip = p[6 * n + i];
      w.data = p[7 * n + i];
      out.writes[i] = w;
    }
  }
  return true;
}

std::vector<AytherAudioEvent> sound_track_events(const SoundTrack &track) {
  const uint32_t n = track.frames();
  const EventDetector det{ayther_audio_event_new()};
  if (!det || n == 0)
    return {};
  // The steps of AytherSession::start_analyze_audio_events, with the chip
  // mirror in the place of the emulator.
  ayther_audio_event_set_pal(det.get(), track.pal ? 1 : 0);
  ayther_audio_event_set_initial_active(
      det.get(), track.sounding_at_start.value_or(static_cast<uint16_t>(
                     sounding(track, 0, (std::min)(n, 8u)))));
  if (track.settings)
    ayther_audio_event_seed_fm_registers(det.get(), track.settings->fm_regs,
                                         sizeof(track.settings->fm_regs));
  for (uint32_t f = 0; f < n; ++f)
    ayther_audio_event_process_frame(det.get(), f,
                                     track.writes.data() + track.offsets[f],
                                     track.offsets[f + 1] - track.offsets[f]);
  ayther_audio_event_finish(det.get());
  std::vector<AytherAudioEvent> events(ayther_audio_event_count(det.get()));
  events.resize(events.empty() ? 0
                               : ayther_audio_event_get(
                                     det.get(), events.data(),
                                     static_cast<uint32_t>(events.size())));
  // An event that opens on the first frame or lasts the whole track may be a
  // silent channel left open.
  std::optional<uint32_t> at_start, at_middle;
  std::erase_if(events, [&](const AytherAudioEvent &e) {
    const bool brief = e.chip <= 1 && e.start_frame == 0 && e.end_frame == 0;
    const bool whole =
        ((e.chip == 1 && e.channel < 4) || (e.chip == 0 && e.channel == 5)) &&
        e.start_frame == 0 && e.end_frame + 2u >= n;
    if (!brief && !whole)
      return false;
    auto &heard = brief ? at_start : at_middle;
    if (!heard)
      heard = brief ? sounding(track, 0, (std::min)(n, 2u))
                    : sounding(track, n / 2, (std::min)(n - n / 2, 16u));
    return (*heard & ayther_chan_bit(e.chip, e.channel)) == 0;
  });
  return events;
}

uint64_t sound_track_sample(const SoundTrack &track, uint32_t frame) noexcept {
  return session::AudioSpanRender::frame_sample(frame, track.pal);
}

std::vector<int16_t> render_sound_span(const SoundTrack &track,
                                       std::span<const AytherAudioEvent> events,
                                       const SoundSpan &span,
                                       SoundRenderControl *control) {
  // The steps of the session's span job (AytherSession), on the same renderer.
  using session::AudioSpanRender;
  const uint32_t n = track.frames();
  if (span.first >= n || span.last < span.first)
    return {};
  const uint32_t end = (std::min)(span.last, n - 1) + 1;
  uint32_t last = end + (std::min)(span.tail, n - end);
  std::vector<uint32_t> gate;
  if (!span.signatures.empty())
    gate = session::build_span_gate(events, span.first, last, span.signatures,
                                    session::kWholeTail, end);
  // Nothing rings past the end: the span is all there is.
  const size_t after = end - span.first;
  if (span.ring_out && after < gate.size() && gate[after] == 0) {
    last = end;
    gate.resize(after);
  }
  AudioSpanRender::Span s;
  s.start = span.first;
  s.last = last;
  s.max_samples = size_t(kSoundTrackRate) * 300;
  AudioSpanRender render(s, track.pal, span.solo_mask, std::move(gate),
                         control != nullptr ? control->threads : 1);
  while (!render.done()) {
    render.run(track.writes.data(), track.offsets.data(), n);
    if (control == nullptr)
      continue;
    if (control->cancel)
      return {};
    control->progress = float(render.next_frame()) / float(last);
  }
  std::vector<int16_t> pcm = std::move(render.pcm());
  if (span.ring_out) {
    const auto samples = [&](uint32_t a, uint32_t b) {
      return AudioSpanRender::span_samples(a, b, track.pal) * 2;
    };
    session::fit_ring_out(pcm, samples(span.first, end), samples(0, 1));
  }
  return pcm;
}

bool write_sound_wav(const std::filesystem::path &path,
                     std::span<const int16_t> pcm) {
  return session::write_wav_s16_stereo(path, pcm.data(), pcm.size() / 2,
                                       kSoundTrackRate);
}

} // namespace ayther
