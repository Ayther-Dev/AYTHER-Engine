#include "ayther/engine/audio_observation_v2.hpp"

#include "audio_recognition/types.hpp"

#include <cstdio>

namespace ayther::audio_recognition {

[[nodiscard]] const char *
decision_reason_code(const DecisionReason reason) noexcept {
  switch (reason) {
  case DecisionReason::opening_matched:
    return "OBS_OPENING_MATCHED";
  case DecisionReason::completeness_won:
    return "OBS_COMPLETENESS_WON";
  case DecisionReason::priority_tiebreak:
    return "OBS_PRIORITY_TIEBREAK";
  case DecisionReason::self_restart:
    return "OBS_SELF_RESTART";
  case DecisionReason::lane_replacement:
    return "OBS_LANE_REPLACEMENT";
  case DecisionReason::independent_coexists:
    return "OBS_INDEPENDENT_COEXISTS";
  case DecisionReason::independent_covered_by_part:
    return "OBS_INDEPENDENT_COVERED";
  case DecisionReason::effects_limit_reached:
    return "OBS_EFFECTS_LIMIT";
  case DecisionReason::higher_or_equal_priority:
    return "OBS_HIGHER_OR_EQUAL_PRIORITY";
  case DecisionReason::lower_priority_rejected:
    return "OBS_LOWER_PRIORITY_REJECTED";
  case DecisionReason::candidate_limit_128_exceeded:
    return "OBS_CANDIDATE_LIMIT_128";
  case DecisionReason::note_belongs_to_active_piece:
    return "OBS_NOTE_ACTIVE_PIECE";
  case DecisionReason::note_unclaimed_or_multi_lane:
    return "OBS_NOTE_UNCLAIMED_MULTI_LANE";
  }
  return "OBS_UNKNOWN";
}

ayther::engine::AudioObservation2Record
to_observation_v2(const Decision &d, const float game_volume_factor,
                  const int16_t game_volume_eighth_db) {
  ayther::engine::AudioObservation2Record rec;
  rec.frame = d.frame;
  rec.tick = d.tick;
  rec.lane = static_cast<uint8_t>(d.lane);
  rec.piece_id = d.piece_id;
  rec.sequence_id = d.sequence_id;
  rec.part_id = d.part_id;
  rec.kind = static_cast<uint8_t>(d.kind);
  rec.reason_code = decision_reason_code(d.reason);
  rec.score_tick = d.score_tick;
  rec.hd_sample_pos = d.hd_sample_pos;
  rec.candidate_count = d.candidate_count;
  rec.decided_by_priority = d.decided_by_priority;
  rec.game_volume_factor = game_volume_factor;
  rec.game_volume_eighth_db = game_volume_eighth_db;
  return rec;
}

} // namespace ayther::audio_recognition

namespace ayther::engine {

std::string serialize_observation_v2_json(
    const std::vector<AudioObservation2Record> &recs) {
  std::string out = "{\"version\":\"2.0\",\"records\":[";
  char buf[256]{};
  for (size_t i = 0; i < recs.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    const auto &r = recs[i];
    std::snprintf(
        buf, sizeof(buf),
        "{\"frame\":%u,\"tick\":%llu,\"lane\":%u,\"piece_id\":\"%s\","
        "\"sequence_id\":\"%s\",\"part_id\":%u,\"kind\":%u,"
        "\"reason_code\":\"%s\",\"score_tick\":%llu,\"hd_sample_pos\":%llu,"
        "\"candidate_count\":%u,\"decided_by_priority\":%s,"
        "\"game_volume_factor\":%.4f,\"game_volume_eighth_db\":%d}",
        r.frame, static_cast<unsigned long long>(r.tick), r.lane,
        r.piece_id.c_str(), r.sequence_id.c_str(), r.part_id, r.kind,
        r.reason_code.c_str(), static_cast<unsigned long long>(r.score_tick),
        static_cast<unsigned long long>(r.hd_sample_pos), r.candidate_count,
        r.decided_by_priority ? "true" : "false",
        static_cast<double>(r.game_volume_factor), r.game_volume_eighth_db);
    out += buf;
  }
  out += "]}";
  return out;
}

} // namespace ayther::engine
