#pragma once

#include "audio_observation_ids.h"

namespace ayther::audio_qa {
enum class SequenceUse { live_pack, live_authored, replay_table };
struct SequenceContext {
  std::uint64_t session_frame = 0;
  SequenceUse use = SequenceUse::live_pack;
  std::optional<observation::FactId> source;
  std::string_view origin_storage = "caller_owned";
};
struct SequenceInputSource {
  std::optional<observation::FactId> source;
  std::optional<observation::FactId> transformation;
  std::optional<std::uint64_t> index;
  std::optional<std::uint64_t> signature;
  std::string_view origin = "unknown";
};

class SequenceOrigins final {
public:
  static constexpr std::size_t capacity = 4096 + 64;
  void clear() noexcept {
    count_ = 0;
    complete_ = true;
  }
  void add(const SequenceInputSource &row) noexcept {
    if (count_ < capacity) {
      rows_[count_] = row;
      ++count_;
    } else {
      complete_ = false;
    }
  }
  [[nodiscard]] std::span<const SequenceInputSource> rows() const noexcept {
    return std::span{rows_.data(), count_};
  }
  [[nodiscard]] bool complete() const noexcept { return complete_; }

private:
  std::array<SequenceInputSource, capacity> rows_{};
  std::size_t count_ = 0;
  bool complete_ = true;
};

} // namespace ayther::audio_qa
