#include "audio_recognition/catalog.hpp"

#include "audio_recognition/tempo.hpp"

namespace ayther::audio_recognition {

Catalog Catalog::from_ffi(const AytherAudioPack *pack) {
  Catalog cat;
  if (pack == nullptr) {
    return cat;
  }

  char id_buf[256]{};
  const size_t id_len =
      ayther_audio_pack_content_identity(pack, id_buf, sizeof(id_buf));
  cat.content_identity_.assign(id_buf, id_len);
  cat.effects_limit_ = ayther_audio_pack_effects_limit(pack);

  const uint32_t piece_count = ayther_audio_pack_piece_count(pack);
  cat.pieces_.reserve(piece_count);
  for (uint32_t i = 0; i < piece_count; ++i) {
    AytherAudioPackPieceInfo info{};
    if (!ayther_audio_pack_piece_at(pack, i, &info)) {
      continue;
    }
    CatalogPiece p;
    p.id = info.id;
    p.score_id = info.score_id;
    p.lane = static_cast<LaneKind>(info.lane);
    p.priority = info.priority;
    p.no_variant = static_cast<NoVariantPolicy>(info.no_variant);
    p.crossfade_ms = info.crossfade_ms;
    p.alternative_count = info.alternative_count;
    p.parts.reserve(info.part_count);
    for (uint32_t pi = 0; pi < info.part_count; ++pi) {
      AytherAudioPackPartInfo pinfo{};
      if (ayther_audio_pack_piece_part_at(pack, i, pi, &pinfo)) {
        p.parts.push_back(CatalogPart{
            pinfo.id,
            pinfo.name,
            pinfo.fixed != 0,
            pinfo.independent != 0,
        });
      }
    }
    const size_t idx = cat.pieces_.size();
    cat.piece_index_[p.id] = idx;
    if (info.lane < 4) {
      cat.lane_piece_indices_[info.lane].push_back(idx);
    }
    cat.pieces_.push_back(std::move(p));
  }

  const uint32_t seq_count = ayther_audio_pack_sequence_count(pack);
  cat.sequences_.reserve(seq_count);
  for (uint32_t i = 0; i < seq_count; ++i) {
    AytherAudioPackSequenceInfo info{};
    if (!ayther_audio_pack_sequence_at(pack, i, &info)) {
      continue;
    }
    CatalogSequence s;
    s.id = info.id;
    s.piece_id = info.piece_id;
    if (info.has_part_id != 0)
      s.part_id = info.part_id;
    s.is_alternative = info.is_alternative != 0;
    s.score_id = info.score_id;
    s.hd_asset_path = info.hd_asset_path;
    s.entry_point_samples = info.entry_point_samples;
    s.fade_in_ms = info.fade_in_ms;
    s.fade_out_ms = info.fade_out_ms;
    s.volume_eighth_db = info.volume_eighth_db;
    s.fixed = info.fixed != 0;
    s.independent = info.independent != 0;
    s.no_variant = static_cast<NoVariantPolicy>(info.no_variant);
    s.condition_count = info.condition_count;
    s.correspondence_count = info.correspondence_count;
    s.tempo_variant_count = info.tempo_variant_count;
    // The positions the HD audio is placed at (RF-6.3, RF-14.4) and the
    // tempo variants (RF-2.5, D-8).
    for (uint32_t k = 0; k < info.correspondence_count; ++k) {
      CorrespondencePoint pt;
      if (ayther_audio_pack_sequence_correspondence_at(
              pack, i, k, &pt.score_tick, &pt.hd_sample_pos))
        s.correspondence_points.push_back(pt);
    }
    for (uint32_t v = 0; v < info.tempo_variant_count; ++v) {
      AytherAudioPackTempoVariantInfo vi{};
      if (!ayther_audio_pack_sequence_tempo_variant_at(pack, i, v, &vi) ||
          vi.ratio_den == 0)
        continue;
      TempoVariant tv;
      tv.id = vi.id;
      tv.hd_asset_path = vi.hd_asset_path;
      tv.ratio_q32 = q32_ratio(vi.ratio_num, vi.ratio_den);
      for (uint32_t k = 0; k < vi.correspondence_count; ++k) {
        CorrespondencePoint pt;
        if (ayther_audio_pack_sequence_tempo_variant_correspondence_at(
                pack, i, static_cast<int32_t>(v), k, &pt.score_tick,
                &pt.hd_sample_pos))
          tv.correspondence_points.push_back(pt);
      }
      s.tempo_variants.push_back(std::move(tv));
    }
    if (!s.piece_id.empty()) {
      if (const auto *piece = cat.find_piece(s.piece_id)) {
        s.lane = piece->lane;
        s.priority = piece->priority;
      }
    }
    s.max_copies = cat.effects_limit_;
    cat.sequence_index_[s.id] = cat.sequences_.size();
    cat.sequences_.push_back(std::move(s));
  }

  const uint32_t score_count = ayther_audio_pack_score_count(pack);
  cat.scores_.reserve(score_count);
  for (uint32_t i = 0; i < score_count; ++i) {
    AytherAudioPackScoreInfo info{};
    if (!ayther_audio_pack_score_at(pack, i, &info)) {
      continue;
    }
    CatalogScore sc;
    sc.id = info.id;
    sc.capture_fps_num = info.capture_fps_num;
    sc.capture_fps_den = info.capture_fps_den;
    if (info.has_loop != 0) {
      sc.loop_region = ScoreLoop{
          info.loop_entry_segment_id,
          info.loop_start_segment_id,
          info.loop_end_segment_id,
      };
    }

    sc.notes.reserve(info.note_count);
    for (uint32_t ni = 0; ni < info.note_count; ++ni) {
      AytherAudioPackNoteInfo ninfo{};
      if (!ayther_audio_pack_score_note_at(pack, i, ni, &ninfo)) {
        continue;
      }
      ScoreNote note;
      note.signature = ninfo.signature;
      note.instrument = ninfo.instrument;
      note.start_tick = ninfo.start_tick;
      note.end_tick = ninfo.end_tick;
      note.part_id = ninfo.part_id;
      note.intensity_eighth_db = ninfo.intensity_eighth_db;
      note.chip = ninfo.chip;
      note.channel = ninfo.channel;
      note.channel_type = ninfo.channel_type;
      note.match_rule = static_cast<MatchRule>(ninfo.match_rule);
      note.pitch = ninfo.pitch;
      note.variants.reserve(ninfo.variant_count);
      for (uint32_t vi = 0; vi < ninfo.variant_count; ++vi) {
        AytherAudioPackNoteVariantInfo vinfo{};
        if (ayther_audio_pack_score_note_variant_at(pack, i, ni, vi, &vinfo)) {
          note.variants.push_back(NoteVariant{
              vinfo.signature,
              vinfo.instrument,
              vinfo.pitch,
              static_cast<MatchRule>(vinfo.match_rule),
          });
        }
      }
      sc.notes.push_back(std::move(note));
    }

    sc.segments.reserve(info.segment_count);
    sc.segment_start_ticks.reserve(info.segment_count);
    sc.segment_end_ticks.reserve(info.segment_count);
    for (uint32_t si = 0; si < info.segment_count; ++si) {
      AytherAudioPackSegmentInfo sinfo{};
      if (ayther_audio_pack_score_segment_at(pack, i, si, &sinfo)) {
        sc.segments.push_back(ayther::engine::SequenceSegment{
            ayther::engine::SequenceSegmentId{sinfo.id},
            sinfo.name,
        });
        sc.segment_start_ticks.push_back(sinfo.start_tick);
        sc.segment_end_ticks.push_back(sinfo.end_tick);
      }
    }

    sc.traversals.reserve(info.traversal_count);
    for (uint32_t ti = 0; ti < info.traversal_count; ++ti) {
      uint32_t trav_id = 0;
      const uint32_t seg_len = ayther_audio_pack_score_traversal_at(
          pack, i, ti, &trav_id, nullptr, 0);
      ScoreTraversal tr;
      tr.id = trav_id;
      tr.segment_ids.resize(seg_len);
      if (seg_len > 0) {
        ayther_audio_pack_score_traversal_at(pack, i, ti, &trav_id,
                                             tr.segment_ids.data(), seg_len);
      }
      sc.traversals.push_back(std::move(tr));
    }

    cat.score_index_[sc.id] = cat.scores_.size();
    cat.scores_.push_back(std::move(sc));
  }

  const uint32_t order_lanes = ayther_audio_pack_order_lane_count(pack);
  for (uint32_t i = 0; i < order_lanes; ++i) {
    AytherAudioPackOrderLaneInfo info{};
    if (!ayther_audio_pack_order_lane_at(pack, i, &info)) {
      continue;
    }
    CatalogOrderLane lane;
    lane.piece_id = info.piece_id;
    lane.lane = info.lane;
    if (info.has_repeat != 0) {
      lane.repeat = {info.repeat_first, info.repeat_last};
    }
    for (uint32_t b = 0; b < info.block_count; ++b) {
      std::string id(ayther_audio_pack_order_block_at(pack, i, b, nullptr, 0),
                     '\0');
      ayther_audio_pack_order_block_at(pack, i, b, id.data(), id.size() + 1);
      lane.sequences.push_back(std::move(id));
    }
    cat.order_.push_back(std::move(lane));
  }

  cat.resolve_cross_indices();
  return cat;
}

Catalog Catalog::from_data(std::string content_identity,
                           const uint8_t effects_limit,
                           std::vector<CatalogPiece> pieces,
                           std::vector<CatalogSequence> sequences,
                           std::vector<CatalogScore> scores,
                           std::vector<CatalogOrderLane> order) {
  Catalog cat;
  cat.content_identity_ = std::move(content_identity);
  cat.effects_limit_ = effects_limit;
  cat.pieces_ = std::move(pieces);
  cat.sequences_ = std::move(sequences);
  cat.scores_ = std::move(scores);
  cat.order_ = std::move(order);
  for (size_t i = 0; i < cat.pieces_.size(); ++i) {
    cat.piece_index_[cat.pieces_[i].id] = i;
    const uint8_t lane = static_cast<uint8_t>(cat.pieces_[i].lane);
    if (lane < 4) {
      cat.lane_piece_indices_[lane].push_back(i);
    }
  }
  for (size_t i = 0; i < cat.sequences_.size(); ++i) {
    cat.sequence_index_[cat.sequences_[i].id] = i;
  }
  for (size_t i = 0; i < cat.scores_.size(); ++i) {
    cat.score_index_[cat.scores_[i].id] = i;
  }
  cat.resolve_cross_indices();
  return cat;
}

void Catalog::resolve_cross_indices() {
  for (size_t i = 0; i < order_.size(); ++i) {
    for (const auto &id : order_[i].sequences) {
      order_index_.emplace(id, i);
    }
  }
  for (auto &p : pieces_) {
    if (const auto it = score_index_.find(p.score_id);
        it != score_index_.end()) {
      p.score_index = it->second;
    }
    p.sequence_indices.clear();
  }
  for (size_t si = 0; si < sequences_.size(); ++si) {
    auto &s = sequences_[si];
    if (const auto it = score_index_.find(s.score_id);
        it != score_index_.end()) {
      s.score_index = it->second;
    }
    if (!s.independent && !s.piece_id.empty()) {
      if (const auto pit = piece_index_.find(s.piece_id);
          pit != piece_index_.end()) {
        pieces_[pit->second].sequence_indices.push_back(si);
      }
    }
  }
}

std::vector<const CatalogPiece *>
Catalog::pieces_in_lane(const LaneKind lane) const {
  std::vector<const CatalogPiece *> out;
  const uint8_t lane_idx = static_cast<uint8_t>(lane);
  if (lane_idx >= 4) {
    return out;
  }
  out.reserve(lane_piece_indices_[lane_idx].size());
  for (const size_t idx : lane_piece_indices_[lane_idx]) {
    out.push_back(&pieces_[idx]);
  }
  return out;
}

const CatalogPiece *Catalog::find_piece(const std::string &id) const {
  const auto it = piece_index_.find(id);
  return it == piece_index_.end() ? nullptr : &pieces_[it->second];
}

const CatalogSequence *Catalog::find_sequence(const std::string &id) const {
  const auto it = sequence_index_.find(id);
  return it == sequence_index_.end() ? nullptr : &sequences_[it->second];
}

const CatalogScore *Catalog::find_score(const std::string &id) const {
  const auto it = score_index_.find(id);
  return it == score_index_.end() ? nullptr : &scores_[it->second];
}

const CatalogOrderLane *
Catalog::order_lane_of(const std::string &sequence_id) const {
  const auto it = order_index_.find(sequence_id);
  return it == order_index_.end() ? nullptr : &order_[it->second];
}

std::string Catalog::export_catalog_toml(const AytherAudioPack *pack) {
  if (pack == nullptr) {
    return {};
  }
  const size_t len = ayther_audio_pack_export_catalog_toml(pack, nullptr, 0);
  if (len == 0) {
    return {};
  }
  std::string out(len, '\0');
  ayther_audio_pack_export_catalog_toml(pack, out.data(), len + 1);
  return out;
}

} // namespace ayther::audio_recognition
