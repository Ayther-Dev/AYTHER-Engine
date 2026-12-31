#include "session/audio_span_gate.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace ayther::session {

std::vector<uint32_t> build_span_gate(std::span<const AytherAudioEvent> events,
                                      uint32_t start, uint32_t last,
                                      std::span<const uint64_t> member_sigs,
                                      uint32_t tail, uint32_t span_end) {
  if (last <= start || member_sigs.empty() || events.empty())
    return {};
  const uint32_t nframes = last - start;
  std::vector<uint16_t> own_m(nframes, 0), tail_m(nframes, 0),
      foreign_m(nframes, 0), fdac_m(nframes, 0);
  std::unordered_set<uint64_t> member_set(member_sigs.begin(),
                                          member_sigs.end());
  // The same note again after the end of the span is not its own any more.
  const auto own = [&](const AytherAudioEvent &e) {
    return e.start_frame < span_end && member_set.count(e.signature) != 0;
  };
  // The release of a note lasts until something else takes its channel, and
  // does not come back when that ends.
  std::unordered_map<uint32_t, std::vector<uint32_t>> taken;
  for (const AytherAudioEvent &e : events)
    if (!own(e))
      taken[ayther_chan_bit(e.chip, e.channel)].push_back(e.start_frame);
  for (auto &[_, starts] : taken)
    std::sort(starts.begin(), starts.end());
  for (const AytherAudioEvent &e : events) {
    const uint16_t bit =
        static_cast<uint16_t>(ayther_chan_bit(e.chip, e.channel));
    if (own(e)) {
      const uint32_t a0 = (std::max)(e.start_frame, start);
      const uint32_t a1 = (std::min)(e.end_frame, last - 1);
      if (e.start_frame <= e.end_frame && a0 <= a1) {
        for (uint32_t ff = a0; ff <= a1; ++ff)
          own_m[ff - start] |= bit;
      }
      const uint32_t t0 = (std::max)(e.end_frame + 1, start);
      uint32_t t1 = (std::min)(e.end_frame + tail, last - 1);
      if (const auto it = taken.find(ayther_chan_bit(e.chip, e.channel));
          it != taken.end()) {
        const auto next = std::lower_bound(it->second.begin(), it->second.end(),
                                           e.start_frame);
        if (next != it->second.end())
          t1 = (std::min)(t1, *next);
      }
      if (t0 <= t1) {
        for (uint32_t ff = t0; ff <= t1; ++ff)
          tail_m[ff - start] |= bit;
      }
    } else {
      const uint32_t a0 = (std::max)(e.start_frame, start);
      const uint32_t a1 = (std::min)(e.end_frame, last - 1);
      if (e.start_frame <= e.end_frame && a0 <= a1) {
        const bool is_fdac = (e.chip == 0 && e.channel == 5 && e.pitch > 127);
        for (uint32_t ff = a0; ff <= a1; ++ff) {
          foreign_m[ff - start] |= bit;
          if (is_fdac)
            fdac_m[ff - start] |= bit;
        }
      }
    }
  }
  std::vector<uint32_t> gate_per_frame(nframes);
  for (uint32_t k = 0; k < nframes; ++k)
    gate_per_frame[k] = static_cast<uint16_t>(
        (own_m[k] | (tail_m[k] & ~foreign_m[k])) & ~fdac_m[k]);
  return gate_per_frame;
}

void fit_ring_out(std::vector<int16_t> &pcm, size_t least, size_t frame) {
  // One step of 16 bits is the noise of the rounding.
  while (pcm.size() > least && std::abs(pcm.back()) <= 1)
    pcm.pop_back();
  // Less than a frame more is only the edge of the filter.
  pcm.resize(pcm.size() < least + frame ? least : (pcm.size() + 1) / 2 * 2, 0);
}

bool write_wav_s16_stereo(const std::filesystem::path &path, const int16_t *pcm,
                          size_t frames, uint32_t rate) {
  std::ofstream f(path, std::ios::binary);
  if (!f)
    return false;
  const uint32_t data_bytes =
      static_cast<uint32_t>(frames * 2u * sizeof(int16_t));
  auto u32 = [&](uint32_t v) {
    char b[4] = {char(v), char(v >> 8), char(v >> 16), char(v >> 24)};
    f.write(b, 4);
  };
  auto u16 = [&](uint16_t v) {
    char b[2] = {char(v), char(v >> 8)};
    f.write(b, 2);
  };
  f.write("RIFF", 4);
  u32(36u + data_bytes);
  f.write("WAVE", 4);
  f.write("fmt ", 4);
  u32(16u);
  u16(1);
  u16(2); // PCM, 2 canales
  u32(rate);
  u32(rate * 2u * sizeof(int16_t)); // sample rate, byte rate
  u16(static_cast<uint16_t>(2u * sizeof(int16_t)));
  u16(16); // block align, bits/sample
  f.write("data", 4);
  u32(data_bytes);
  if (data_bytes)
    f.write(reinterpret_cast<const char *>(pcm), data_bytes);
  return static_cast<bool>(f);
}

} // namespace ayther::session
