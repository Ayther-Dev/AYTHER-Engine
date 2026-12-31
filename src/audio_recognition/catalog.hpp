#pragma once

#include <ayther/ayther_core_ffi.h>
#include <ayther/engine/music_sequence.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ayther::audio_recognition {

enum class LaneKind : uint8_t {
  main_music = 0,
  secondary_music = 1,
  effects = 2,
  voices = 3,
};

enum class MatchRule : uint8_t {
  exact = 0,
  instrument_and_pitch = 1,
  instrument_only = 2,
};

enum class NoVariantPolicy : uint8_t {
  hd_unsynced = 0,
  original = 1,
};

struct NoteVariant {
  uint64_t signature = 0;
  uint64_t instrument = 0;
  uint8_t pitch = 255;
  MatchRule match_rule = MatchRule::exact;
};

struct ScoreNote {
  uint64_t signature = 0;
  uint64_t instrument = 0;
  uint64_t start_tick = 0;
  uint64_t end_tick = 0;
  uint32_t part_id = 0;
  int16_t intensity_eighth_db = 0;
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint8_t channel_type = 0;
  MatchRule match_rule = MatchRule::exact;
  uint8_t pitch = 255;
  std::vector<NoteVariant> variants;
};

struct ScoreTraversal {
  uint32_t id = 0;
  std::vector<uint32_t> segment_ids;
};

struct ScoreLoop {
  uint32_t entry_segment_id = 0;
  uint32_t loop_start_segment_id = 0;
  uint32_t loop_end_segment_id = 0;
};

struct CatalogScore {
  std::string id;
  uint32_t capture_fps_num = 60;
  uint32_t capture_fps_den = 1;
  std::vector<ScoreNote> notes;
  /// Reuses segment definition from RF-18 (`music_sequence.hpp`).
  std::vector<ayther::engine::SequenceSegment> segments;
  std::vector<uint64_t> segment_start_ticks;
  std::vector<uint64_t> segment_end_ticks;
  std::vector<ScoreTraversal> traversals;
  std::optional<ScoreLoop> loop_region;
};

struct CatalogPart {
  uint32_t id = 0;
  std::string name;
  bool fixed = true;
  bool independent = false;
};

struct CatalogPiece {
  std::string id;
  std::string score_id;
  LaneKind lane = LaneKind::main_music;
  uint8_t priority = 0;
  NoVariantPolicy no_variant = NoVariantPolicy::hd_unsynced;
  uint32_t crossfade_ms = 50;
  std::vector<CatalogPart> parts;
  uint32_t alternative_count = 0;
  size_t score_index = SIZE_MAX;
  std::vector<size_t> sequence_indices;
};

struct CorrespondencePoint {
  uint64_t score_tick = 0;
  uint64_t hd_sample_pos = 0;
};

struct TempoVariant {
  std::string id;
  /// Game ticks per score tick, Q32.32 (below 1.0 the game plays faster).
  uint64_t ratio_q32 = (1ULL << 32);
  std::string hd_asset_path;
  /// Points of the variant recording, in its native samples.
  std::vector<CorrespondencePoint> correspondence_points;
};

struct CatalogSequence {
  std::string id;
  std::string piece_id;
  /// Part of the piece this Sequence plays, when declared.
  std::optional<uint32_t> part_id;
  /// An alternative of its piece targets this Sequence.
  bool is_alternative = false;
  std::string score_id;
  std::string hd_asset_path;
  uint64_t entry_point_samples = 0;
  uint16_t fade_in_ms = 0;
  uint16_t fade_out_ms = 100;
  int16_t volume_eighth_db = 0;
  bool fixed = true;
  bool independent = false;
  bool has_tempo_correspondence = true;
  NoVariantPolicy no_variant = NoVariantPolicy::hd_unsynced;
  uint32_t condition_count = 0;
  uint32_t correspondence_count = 0;
  std::vector<CorrespondencePoint> correspondence_points;
  uint32_t tempo_variant_count = 0;
  std::vector<TempoVariant> tempo_variants;
  LaneKind lane = LaneKind::main_music;
  uint8_t priority = 0;
  uint8_t max_copies = 32;
  size_t score_index = SIZE_MAX;
};

/// A lane of `[ext.order]`: the Sequences of an authored piece that take turns.
struct CatalogOrderLane {
  std::string piece_id;
  uint32_t lane = 0; ///< 0 holds the sections; the others sound over them
  std::vector<std::string> sequences;
  /// First and last of the ones that repeat.
  std::optional<std::pair<uint32_t, uint32_t>> repeat;
};

/// In-memory immutable catalog built from the single Rust FFI
/// (`ayther_audio_pack_*`).
class Catalog {
public:
  static Catalog from_ffi(const AytherAudioPack *pack);
  static Catalog from_data(std::string content_identity, uint8_t effects_limit,
                           std::vector<CatalogPiece> pieces,
                           std::vector<CatalogSequence> sequences,
                           std::vector<CatalogScore> scores,
                           std::vector<CatalogOrderLane> order = {});

  [[nodiscard]] const std::string &content_identity() const noexcept {
    return content_identity_;
  }
  [[nodiscard]] uint8_t effects_limit() const noexcept {
    return effects_limit_;
  }

  [[nodiscard]] const std::vector<CatalogPiece> &pieces() const noexcept {
    return pieces_;
  }
  [[nodiscard]] const std::vector<CatalogSequence> &sequences() const noexcept {
    return sequences_;
  }
  [[nodiscard]] const std::vector<CatalogScore> &scores() const noexcept {
    return scores_;
  }

  /// The author's order, a hint for ties (D-33). Empty in most packs.
  [[nodiscard]] const std::vector<CatalogOrderLane> &order() const noexcept {
    return order_;
  }
  [[nodiscard]] const CatalogOrderLane *
  order_lane_of(const std::string &sequence_id) const;

  [[nodiscard]] std::vector<const CatalogPiece *>
  pieces_in_lane(LaneKind lane) const;
  [[nodiscard]] const CatalogPiece *find_piece(const std::string &id) const;
  [[nodiscard]] const CatalogSequence *
  find_sequence(const std::string &id) const;
  [[nodiscard]] const CatalogScore *find_score(const std::string &id) const;
  [[nodiscard]] const CatalogScore *score_at(size_t index) const noexcept {
    return index < scores_.size() ? &scores_[index] : nullptr;
  }

  /// Exports the loaded catalog TOML with all fields accepted by the reader
  /// (RF-14.6).
  [[nodiscard]] static std::string
  export_catalog_toml(const AytherAudioPack *pack);

private:
  void resolve_cross_indices();

  std::string content_identity_;
  uint8_t effects_limit_ = 8;
  std::vector<CatalogPiece> pieces_;
  std::vector<CatalogSequence> sequences_;
  std::vector<CatalogScore> scores_;
  std::vector<CatalogOrderLane> order_;
  std::unordered_map<std::string, size_t> piece_index_;
  std::unordered_map<std::string, size_t> sequence_index_;
  std::unordered_map<std::string, size_t> score_index_;
  std::unordered_map<std::string, size_t> order_index_;
  std::vector<size_t> lane_piece_indices_[4];
};

} // namespace ayther::audio_recognition
