#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ayther::engine {

/// The step of the audio recognition model a trace record explains.
enum class AudioTraceStage : std::uint8_t {
  /// The model started over (seek, reset): what follows is a new timeline.
  model = 0,
  /// Openings: which pieces compete for the notes that just started.
  opening = 1,
  /// Late entry: which position of which piece the music may be at.
  late_entry = 2,
  /// Resumption of a piece that stopped being followed.
  resumption = 3,
  /// What a lane did with a decision: replacement, priority, copy limits.
  lane = 4,
  /// The piece being followed: closes, relocations, tempo, parts.
  tracking = 5,
  /// One original note: who owns it and whether it is muted.
  note = 6,
  /// The HD audio itself: started, failed, stopped.
  playback = 7,
};

enum class AudioTraceVerdict : std::uint8_t {
  /// A fact that decides nothing.
  info = 0,
  /// Candidates compete and nothing is decided yet; `code` says why.
  waiting = 1,
  selected = 2,
  rejected = 3,
};

/// One competitor of an opening or late-entry record, with the values it was
/// ranked by.
struct AudioTraceCandidate {
  std::string piece_id;
  std::uint8_t lane = 0;
  std::uint8_t priority = 0;
  /// Opening: the notes it is judged by. Late entry: the notes of the score.
  std::uint32_t expected_notes = 0;
  std::uint32_t fulfilled_notes = 0;
  std::uint64_t fulfilled_weight = 0;
  /// 0 when the stage does not rank by completeness (late entry, lanes).
  std::uint64_t total_weight = 0;
  std::uint32_t distinct_instants = 0;
  std::uint32_t lead_instants = 0;
  /// Game tick of its first note (opening).
  std::uint64_t anchor_tick = 0;
  /// Position in its score (late entry).
  std::uint64_t score_tick = 0;
  /// Its opening went by without completing and it still competes.
  bool stale = false;
  /// Why it is behind the first candidate (`TRACE_LOST_*`); empty for the
  /// first one.
  std::string_view code;
};

/// The original note a record is about.
struct AudioTraceNote {
  std::uint64_t signature = 0;
  std::uint64_t instrument = 0;
  std::uint8_t chip = 0;
  std::uint8_t channel = 0;
  std::uint8_t pitch = 255;
};

/// One fact of the recognition model, for diagnosis. The codes are stable
/// English identifiers with static storage, listed in AUDIO_RECOGNITION.md.
struct AudioTraceRecord {
  std::uint32_t frame = 0;
  AudioTraceStage stage = AudioTraceStage::model;
  AudioTraceVerdict verdict = AudioTraceVerdict::info;
  std::string_view code;
  std::uint8_t lane = 0;
  /// The piece or independent Sequence the record is about.
  std::string piece_id;
  std::string sequence_id;
  std::uint32_t part_id = 0;
  /// The other side of a conflict: the piece replaced, the active voice.
  std::string rival_id;
  std::uint64_t score_tick = 0;
  std::uint64_t hd_sample_pos = 0;
  /// False for a frame that was re-simulated and not played (a seek).
  bool heard = true;
  /// `note` stage: whether the original note is muted.
  bool muted = false;
  /// The note heard, when `has_note`; and the one the score expected, when
  /// `has_expected`.
  bool has_note = false;
  bool has_expected = false;
  AudioTraceNote note;
  AudioTraceNote expected;
  /// `playback` stage: the HD asset.
  std::string asset_path;
  /// Every competitor counted, even when `candidates` holds only the first
  /// ones.
  std::uint32_t candidate_count = 0;
  /// In rank order, the leader first.
  std::vector<AudioTraceCandidate> candidates;
};

/// The records since the last read, in order.
struct AudioTraceBatch {
  std::vector<AudioTraceRecord> records;
  /// Records lost since the last read because the queue was full; the oldest
  /// go first.
  std::uint64_t dropped = 0;
};

} // namespace ayther::engine
