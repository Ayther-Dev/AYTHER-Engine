#pragma once

// The original audio of a stretch of a take, isolated by channel, from the
// chip mirror. It is what an exported Sequence is made of, so its length is
// exact: a stretch of frames [start, last) gives the samples between both
// frame boundaries on the take's own 44.1 kHz grid. Two stretches that follow
// each other in the take therefore join without a gap or an overlap, and the
// same samples come out whatever stretch they are asked for with.

#include "ayther/voice_router.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace ayther::session {

class AudioSpanRender {
public:
  static constexpr std::uint32_t kRate = 44100;
  /// Render every frame before the stretch: the notes that come from before
  /// reach it exactly as in the take. A preview can ask for less.
  static constexpr std::uint32_t kWarmAll = UINT32_MAX;

  struct Span {
    std::uint32_t start = 0; ///< first frame
    std::uint32_t last = 0;  ///< one past the last frame
    /// Frames before `start` whose audio is generated (and dropped). The ones
    /// before them only set the registers, which leaves the envelopes of the
    /// notes already sounding at their attack.
    std::uint32_t warm_frames = kWarmAll;
    std::size_t max_samples = SIZE_MAX;
  };

  /// `solo_mask` (0 = all) are the channels that may sound, and
  /// `gate_per_frame`, when it is not empty, which ones do on each frame of
  /// the stretch. `threads` is how many `run` may use; the sound is the same
  /// with any number of them.
  AudioSpanRender(const Span &span, bool pal, std::uint32_t solo_mask,
                  std::vector<std::uint32_t> gate_per_frame,
                  unsigned threads = 1);

  /// The first sample of `frame` in the take, at 44.1 kHz.
  [[nodiscard]] static std::uint64_t frame_sample(std::uint32_t frame,
                                                  bool pal) noexcept;
  /// Samples a stretch lasts.
  [[nodiscard]] static std::size_t
  span_samples(std::uint32_t start, std::uint32_t last, bool pal) noexcept;

  /// The next frame `step` needs: every write up to it must be available.
  [[nodiscard]] std::uint32_t next_frame() const noexcept { return next_; }
  [[nodiscard]] bool done() const noexcept { return done_; }

  /// Advances one frame. `offsets` has `cached + 1` entries: the writes of
  /// frame f are [offsets[f], offsets[f + 1]). They may grow between calls.
  void step(const AytherAudioWrite *writes, const std::uint32_t *offsets,
            std::uint32_t cached);
  /// Advances a block of frames of a take that is whole: `frames` of them, all
  /// in `offsets`. The chips of the channels are independent, so each thread
  /// synthesizes some of them and the mix is done in the order of `step`.
  void run(const AytherAudioWrite *writes, const std::uint32_t *offsets,
           std::uint32_t frames);

  /// Interleaved stereo. Complete once `done()`.
  [[nodiscard]] std::vector<std::int16_t> &pcm() noexcept { return pcm_; }
  /// Whether something sounds.
  [[nodiscard]] bool audible() const noexcept;

private:
  /// Some of the channels, on a chip of their own.
  struct Lane {
    ChipMirror mirror;
    std::uint32_t channels = 0;
    /// What `run` keeps of a block: each channel, one frame after another.
    std::vector<float> kept[ChipMirror::kChannels];
    std::vector<std::size_t> samples; ///< of each frame
  };

  [[nodiscard]] std::uint32_t gate_of(std::uint32_t frame) const;
  void run_lane(Lane &lane, const AytherAudioWrite *writes,
                const std::uint32_t *offsets, std::uint32_t from,
                std::uint32_t to) const;
  /// Adds the channels of `gate`; `channel(c)` is the sound of one of them.
  template <typename Channel>
  void push_mix(std::uint32_t gate, std::size_t n, const Channel &channel);
  void drain();

  Span span_;
  std::uint32_t solo_mask_ = 0;
  std::vector<std::uint32_t> gate_;
  std::size_t target_ = 0; ///< samples to deliver
  std::uint32_t next_ = 0;
  bool done_ = false;
  std::vector<std::unique_ptr<Lane>> lanes_;
  StreamResampler rs_;
  std::vector<float> blk_;
  std::vector<std::int16_t> pcm_;
};

} // namespace ayther::session
