#pragma once

// Which channels of a stretch belong to some sounds of the take, frame by
// frame: what isolates an exported Sequence. Shared by the session, which
// has the take open, and by a sound track, which needs none.

#include "ayther_core_ffi.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace ayther::session {

/// A preview keeps the release of a note this many frames.
inline constexpr std::uint32_t kPreviewTailFrames = 15;
/// A file keeps the release of a note until another one takes its channel.
inline constexpr std::uint32_t kWholeTail = 1U << 30;

/// One mask of channels per frame of [start, last): the ones where an event
/// of `member_sigs` sounds, or its release while nothing else takes the
/// channel. Empty when there is nothing to isolate. `span_end`: an event
/// that starts there or later is not a member any more.
[[nodiscard]] std::vector<std::uint32_t>
build_span_gate(std::span<const AytherAudioEvent> events, std::uint32_t start,
                std::uint32_t last, std::span<const std::uint64_t> member_sigs,
                std::uint32_t tail = kPreviewTailFrames,
                std::uint32_t span_end = UINT32_MAX);

/// Cuts the silence after a stretch whose last notes ring out: never below
/// `least` samples, and exactly them when less than `frame` more are left.
void fit_ring_out(std::vector<std::int16_t> &pcm, std::size_t least,
                  std::size_t frame);

/// 16-bit stereo WAV.
[[nodiscard]] bool write_wav_s16_stereo(const std::filesystem::path &path,
                                        const std::int16_t *pcm,
                                        std::size_t frames, std::uint32_t rate);

} // namespace ayther::session
