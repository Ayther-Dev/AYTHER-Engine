#pragma once

#include "audio_recognition/types.hpp"

#include <ayther/engine/audio_trace.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string_view>
#include <utility>

namespace ayther::audio_recognition {

using ayther::engine::AudioTraceCandidate;
using ayther::engine::AudioTraceNote;
using ayther::engine::AudioTraceRecord;
using ayther::engine::AudioTraceStage;
using ayther::engine::AudioTraceVerdict;

/// Bounded queue the model writes its trace to. The model holds a pointer to
/// it only while someone diagnoses; a null pointer costs nothing, and nothing
/// the model decides reads it (RNF-1 of spec 013).
class TraceSink {
public:
  static constexpr std::size_t kCapacity = 16384;
  /// Competitors kept per record.
  static constexpr std::size_t kMaxCandidates = 8;

  /// Marks the records that follow: whether their frame is played. A frame
  /// that is not has no `note` records, which nobody can compare by ear.
  void set_heard(const bool heard) noexcept { heard_ = heard; }
  [[nodiscard]] bool heard() const noexcept { return heard_; }

  void push(AudioTraceRecord record) {
    record.heard = heard_;
    if (records_.size() >= kCapacity) {
      records_.pop_front();
      ++dropped_;
    }
    records_.push_back(std::move(record));
  }

  void clear() noexcept {
    records_.clear();
    dropped_ = 0;
  }

  [[nodiscard]] ayther::engine::AudioTraceBatch drain() {
    ayther::engine::AudioTraceBatch out;
    out.dropped = dropped_;
    out.records.reserve(records_.size());
    for (auto &r : records_) {
      out.records.push_back(std::move(r));
    }
    clear();
    return out;
  }

private:
  std::deque<AudioTraceRecord> records_;
  std::uint64_t dropped_ = 0;
  bool heard_ = true;
};

[[nodiscard]] AudioTraceNote trace_note(const NoteEvent &ev) noexcept;
[[nodiscard]] AudioTraceNote trace_note(const ScoreNote &sn) noexcept;

/// The record of a decision of the model: its stage, verdict and stable code.
[[nodiscard]] AudioTraceRecord trace_decision(const Decision &d);

} // namespace ayther::audio_recognition
