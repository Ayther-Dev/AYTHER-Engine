#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/chip_settings.hpp"
#include "audio_recognition/tempo.hpp"
#include "audio_recognition/types.hpp"

#include <ayther/ayther_core_ffi.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ayther::audio_recognition {

inline constexpr uint32_t kAudioStateMagic = 0x53415941u; // "AYAS" LE
inline constexpr uint16_t kAudioStateVersionMajor = 2;
inline constexpr uint16_t kAudioStateVersionMinor = 0;
inline constexpr size_t kMaxAudioStateBytes = 256u * 1024u; // 256 KiB (RNF-2)

/// Section 3: tracked piece/sequence state.
struct SavedTrackedEntry {
  std::string owner_id;
  bool is_piece = true;
  LaneKind lane = LaneKind::main_music;
  GameTick cursor_tick = 0;
  std::string active_alternative_id;
  std::optional<uint32_t> active_variant_index;
  uint64_t measured_ratio_q32 = kQ32One;
  uint32_t pending_stability_ticks = 0;
  std::vector<uint32_t> active_part_ids;
};

/// Section 4: late-entry hypothesis summary.
struct SavedLateEntryHypothesis {
  std::string owner_id;
  GameTick cursor_tick = 0;
  uint64_t tempo_ratio_q32 = kQ32One;
  uint64_t fulfilled_weight = 0;
  uint32_t distinct_instants = 0;
};

/// Section 5: saved memory + resumption window.
struct SavedMemoryEntry {
  std::string owner_id;
  bool is_piece = true;
  LaneKind lane = LaneKind::main_music;
  GameTick detention_tick = 0;
  uint64_t detention_hd_sample_pos = 0;
  GameTick closed_frame_tick = 0;
  uint64_t measured_ratio_q32 = kQ32One;
  bool has_tempo_correspondence = true;
};

/// Section 7: lane occupation entry.
struct SavedLaneOccupation {
  LaneKind lane = LaneKind::effects;
  std::string sequence_id;
  uint8_t priority = 0;
  uint32_t started_frame = 0;
};

/// Section 8: mixer voice position (NO PCM bytes; RF-13.1, RNF-2).
struct SavedMixerVoice {
  uint64_t key = 0;
  std::string asset_id;
  uint64_t native_sample_pos = 0;
  uint32_t native_sample_rate = 44100;
  uint32_t fade_left_frames = 0;
  float author_gain = 1.0f;
  float bus_gain = 1.0f;
  float game_gain = 1.0f;
  bool looping = false;
};

/// Audio State 2.0 containing all 9 sections of plan.md §2.3 (M-14, RF-13.1).
struct AudioStateV2 {
  // 1. Chip settings snapshot
  AytherChipSettingsSnapshot chip_settings{};
  // 2. Reconstructed chip state
  uint32_t reconstructed_frame = 0;
  uint8_t reconstructed_fm_mask = 0;
  uint8_t reconstructed_psg_mask = 0;
  // 3. Recognition state
  std::vector<SavedTrackedEntry> tracked;
  // 4. Late-entry candidates
  std::vector<SavedLateEntryHypothesis> late_hypotheses;
  // 5. Memories with resumption windows
  std::vector<SavedMemoryEntry> memories;
  // 6. Session tempo hypothesis
  std::optional<uint64_t> session_tempo_hypothesis_q32;
  // 7. Lane occupation
  std::vector<SavedLaneOccupation> lane_occupations;
  // 8. Mixer voices (by position, no PCM)
  std::vector<SavedMixerVoice> mixer_voices;
  // 9. Pack content identity
  std::string pack_content_identity;
};

enum class RestoreOutcome : uint8_t {
  restored = 0,
  missing_audio_state = 1,
  unknown_version = 2,
  corrupted_crc_or_format = 3,
  pack_mismatch = 4,
};

struct AudioStateRestoreResult {
  RestoreOutcome outcome = RestoreOutcome::restored;
  bool clean_fallback_applied = false;
  std::string error_code;
  ChipSettingsRequestResult chip_seed_result;
};

/// Castagnoli CRC32C checksum (DT-7, RNF-5).
[[nodiscard]] uint32_t crc32c(const uint8_t *data, size_t len) noexcept;

/// Serializes `state` into Audio State 2.0 binary format with trailing CRC32C.
bool serialize_audio_state_v2(const AudioStateV2 &state,
                              std::vector<uint8_t> &out);

/// Deserializes and validates Audio State 2.0 against `expected_pack_id`.
/// Prepares a complete copy before returning so live state is never partially
/// mutated (RF-13.2, RF-13.3, RNF-5).
[[nodiscard]] AudioStateRestoreResult restore_audio_state_transactional(
    const uint8_t *data, size_t len, const std::string &expected_pack_id,
    AudioStateV2 &target_state, const ChipSettingsProvider *chip_provider,
    AytherAudioStreamDetectorV2 *detector);

/// Session lifecycle adapter for rewind, speed, game reset, and pack change
/// (M-20, RF-13.4..13.7, regla 15).
class AudioSessionLifecycle {
public:
  void set_rewinding(bool rewinding);
  void set_speed(float multiplier);
  void on_game_reset();
  void on_pack_changed(const std::string &new_pack_identity);

  [[nodiscard]] bool hd_playback_allowed() const noexcept {
    return !rewinding_ && speed_is_one_;
  }
  [[nodiscard]] uint32_t pending_resume_fade_ms() const noexcept {
    return pending_resume_fade_ms_;
  }
  void clear_pending_fade() noexcept { pending_resume_fade_ms_ = 0; }

  AudioStateV2 state;
  SessionTempoState session_tempo;

private:
  bool rewinding_ = false;
  bool speed_is_one_ = true;
  uint32_t pending_resume_fade_ms_ = 0;
};

} // namespace ayther::audio_recognition
