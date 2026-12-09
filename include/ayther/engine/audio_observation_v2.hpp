#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ayther::engine {

inline constexpr uint16_t kObservationVersionMajor = 2;
inline constexpr uint16_t kObservationVersionMinor = 0;

/// Version 2.0 observation record for QA / Minos (M-17, RF-16.1, RF-16.2).
struct AudioObservation2Record {
  uint16_t version_major = kObservationVersionMajor;
  uint16_t version_minor = kObservationVersionMinor;
  uint32_t frame = 0;
  uint64_t tick = 0;
  uint8_t lane = 0;
  std::string piece_id;
  std::string sequence_id;
  uint32_t part_id = 0;
  uint8_t kind = 0;
  std::string reason_code;
  uint64_t score_tick = 0;
  uint64_t hd_sample_pos = 0;
  uint32_t candidate_count = 0;
  bool decided_by_priority = false;
  float game_volume_factor = 1.0f;
  int16_t game_volume_eighth_db = 0;
};

/// Returns a deterministic JSON representation of Observation 2.0 records
/// for reference contract tests (RF-16.2).
[[nodiscard]] std::string
serialize_observation_v2_json(const std::vector<AudioObservation2Record> &recs);

} // namespace ayther::engine
