#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ayther::test::audio_fixture {

enum class LaneKind : uint8_t {
  main_music = 0,
  secondary_music = 1,
  effects = 2,
  voices = 3,
};

enum class MatchRuleKind : uint8_t {
  exact = 0,
  instrument_and_pitch = 1,
  instrument_only = 2,
};

struct FormatHeaderSpec {
  uint16_t version_major = 2;
  uint16_t version_minor = 0;
  std::string fingerprint_contract = "ayther-fp-v1";
  std::string content_identity = "synthetic-pack";
};

struct NoteVariantSpec {
  uint64_t signature = 0;
  uint64_t instrument = 0;
  uint8_t pitch = 255;
  MatchRuleKind match_rule = MatchRuleKind::exact;
};

struct ScoreNoteSpec {
  uint64_t signature = 0;
  uint64_t instrument = 0;
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint8_t channel_type = 0;
  MatchRuleKind match_rule = MatchRuleKind::exact;
  uint8_t pitch = 60;
  int16_t intensity_eighth_db = 0;
  uint64_t start_tick = 0;
  uint64_t end_tick = 1;
  uint32_t part_id = 0;
  std::vector<NoteVariantSpec> variants;
};

struct ScoreSegmentSpec {
  uint32_t id = 0;
  std::string name;
  uint64_t start_tick = 0;
  uint64_t end_tick = 0;
};

struct ScoreTraversalSpec {
  uint32_t id = 0;
  std::vector<uint32_t> segment_ids;
};

struct ScoreLoopSpec {
  uint32_t entry_segment_id = 0;
  uint32_t loop_start_segment_id = 0;
  uint32_t loop_end_segment_id = 0;
};

struct ScoreModel {
  std::string id;
  std::vector<ScoreNoteSpec> notes;
  std::vector<ScoreSegmentSpec> segments;
  std::vector<ScoreTraversalSpec> traversals;
  std::optional<ScoreLoopSpec> loop;
};

struct PartSpec {
  uint32_t id = 0;
  std::string name;
  bool fixed = true;
  bool independent = false;
};

struct ConditionSpec {
  std::string expression;
  uint8_t weight = 1;
};

struct CorrespondencePointSpec {
  uint64_t score_tick = 0;
  uint64_t hd_sample_pos = 0;
};

struct TempoVariantSpec {
  std::string id;
  uint32_t ratio_num = 1;
  uint32_t ratio_den = 1;
  std::vector<CorrespondencePointSpec> correspondence_points;
};

struct AlternativeSpec {
  std::string id;
  std::string sequence_id;
  std::vector<ConditionSpec> conditions;
};

struct PieceSpec {
  std::string id;
  LaneKind lane = LaneKind::main_music;
  std::string score_id;
  std::vector<PartSpec> parts;
  uint8_t priority = 0;
  uint32_t crossfade_ms = 50;
  bool allow_no_variant = false;
  std::vector<AlternativeSpec> alternatives;
};

struct SequenceSpec {
  std::string id;
  std::string piece_id;
  std::string score_id;
  std::string hd_asset_path;
  bool fixed = true;
  bool independent = false;
  uint64_t entry_point_samples = 0;
  uint16_t fade_in_ms = 0;
  uint16_t fade_out_ms = 100;
  int16_t volume_eighth_db = 0;
  std::vector<ConditionSpec> conditions;
  std::vector<CorrespondencePointSpec> correspondence_points;
  std::vector<TempoVariantSpec> tempo_variants;
};

struct UnreplacedScoreSpec {
  std::string id;
  std::string score_id;
  LaneKind lane = LaneKind::main_music;
};

struct SoundFontAssignmentSpec {
  std::string id;
  uint64_t instrument_hash = 0;
  uint16_t bank = 0;
  uint16_t preset = 0;
  int16_t gain_eighth_db = 0;
};

/// In-memory representation of a synthetic audio pack (catalog + scores).
struct SyntheticPackModel {
  FormatHeaderSpec format;
  uint8_t effects_lane_limit = 8;
  std::vector<PieceSpec> pieces;
  std::vector<SequenceSpec> sequences;
  std::vector<UnreplacedScoreSpec> unreplaced_scores;
  std::vector<SoundFontAssignmentSpec> soundfonts;
  std::vector<ScoreModel> scores;

  [[nodiscard]] const PieceSpec *find_piece(const std::string &id) const;
  [[nodiscard]] const ScoreModel *find_score(const std::string &id) const;
  [[nodiscard]] const SequenceSpec *find_sequence(const std::string &id) const;
};

/// Fluent in-memory builder for synthetic audio packs used in AR-0 and AR-1.
class SyntheticPackBuilder {
public:
  SyntheticPackBuilder &set_format(const FormatHeaderSpec &format);
  SyntheticPackBuilder &set_effects_lane_limit(uint8_t limit);
  SyntheticPackBuilder &add_score(ScoreModel score);
  SyntheticPackBuilder &add_piece(PieceSpec piece);
  SyntheticPackBuilder &add_sequence(SequenceSpec sequence);
  SyntheticPackBuilder &add_unreplaced_score(UnreplacedScoreSpec unreplaced);
  SyntheticPackBuilder &add_soundfont(SoundFontAssignmentSpec soundfont);

  [[nodiscard]] const SyntheticPackModel &model() const noexcept {
    return model_;
  }
  [[nodiscard]] SyntheticPackModel build() const;

private:
  SyntheticPackModel model_;
};

} // namespace ayther::test::audio_fixture
