//! RNF-3 boundary audio pack generator for build-time test fixtures (T-0.06).

use super::types::{
    AUDIO_PACK_FORMAT_MAJOR, AUDIO_PACK_FORMAT_MINOR, Alternative, AudioCatalog, AudioPack,
    ChannelType, Condition, CorrespondencePoint, EffectsLaneConfig, FormatHeader, LaneKind,
    LanesConfig, MAX_ALTERNATIVES_PER_ENTRY, MAX_CONDITIONS_PER_SEQUENCE,
    MAX_CORRESPONDENCE_POINTS, MAX_EFFECTS_LANE_LIMIT, MAX_ENTRIES_PER_PACK,
    MAX_NOTE_VARIANTS_PER_NOTE, MAX_NOTES_PER_PACK, MAX_NOTES_PER_SCORE, MAX_PARTS_PER_PIECE,
    MAX_SEGMENTS_PER_SCORE, MAX_TEMPO_VARIANTS_PER_SEQUENCE, MAX_TRAVERSALS_PER_SCORE, MatchRule,
    NoVariantPolicy, NoteVariant, Part, Piece, Score, ScoreLoop, ScoreNote, ScoreSegment,
    ScoreTraversal, Sequence, TempoVariant,
};

fn make_note(tick: u64, part_id: u32, with_variants: bool) -> ScoreNote {
    let variants = if with_variants {
        (0..MAX_NOTE_VARIANTS_PER_NOTE)
            .map(|v| NoteVariant {
                signature: 0x9000_0000_0000_0000u64 + (v as u64),
                instrument: 0xA001,
                pitch: 60 + (v as u8),
                match_rule: MatchRule::InstrumentAndPitch,
            })
            .collect()
    } else {
        Vec::new()
    };

    ScoreNote {
        signature: 0x1000_0000_0000_0000u64 + tick,
        instrument: 0xA001,
        chip: 0,
        channel: (tick % 6) as u8,
        channel_type: ChannelType::Fm,
        match_rule: MatchRule::Exact,
        pitch: (48 + (tick % 36)) as u8,
        intensity_eighth_db: -8,
        start_tick: tick,
        end_tick: tick + 1,
        part_id,
        intensity_changes: Vec::new(),
        variants,
    }
}

/// Constructs an [`AudioPack`] exercising every RNF-3 maximum limit.
pub fn build_rnf3_max_pack() -> AudioPack {
    let parts: Vec<Part> = (1..=MAX_PARTS_PER_PIECE)
        .map(|i| Part {
            id: i as u32,
            name: format!("part_{i}"),
            fixed: i % 2 == 1,
            independent: false,
        })
        .collect();

    let alternatives: Vec<Alternative> = (0..MAX_ALTERNATIVES_PER_ENTRY)
        .map(|i| Alternative {
            id: format!("alt_{i}"),
            sequence_id: format!("seq_{}", i + 1),
            conditions: vec![Condition {
                expression: format!("mem.u8(0x1000) == {i}"),
                weight: ((i % 8) + 1) as u8,
            }],
        })
        .collect();

    let piece = Piece {
        id: "piece_rnf3_max".to_owned(),
        lane: LaneKind::MainMusic,
        score_id: "score_0".to_owned(),
        parts,
        priority: u8::MAX,
        crossfade_ms: 50,
        no_variant: NoVariantPolicy::HdUnsynced,
        alternatives,
    };

    let conditions: Vec<Condition> = (0..MAX_CONDITIONS_PER_SEQUENCE)
        .map(|i| Condition {
            expression: format!("mem.u8(0x2000) == {i}"),
            weight: ((i % 8) + 1) as u8,
        })
        .collect();

    let correspondence_points: Vec<CorrespondencePoint> = (0..MAX_CORRESPONDENCE_POINTS)
        .map(|i| CorrespondencePoint {
            score_tick: (i as u64) * 10,
            hd_sample_pos: (i as u64) * 7350,
        })
        .collect();

    let tempo_variants: Vec<TempoVariant> = (0..MAX_TEMPO_VARIANTS_PER_SEQUENCE)
        .map(|i| TempoVariant {
            id: format!("tempo_{i}"),
            hd_asset_path: format!("audio/hd/rnf3_tempo_{i}.ogg"),
            ratio_num: 100 + ((i as u32) + 1) * 2,
            ratio_den: 100,
            correspondence_points: correspondence_points.clone(),
        })
        .collect();

    let sequences: Vec<Sequence> = (0..MAX_PARTS_PER_PIECE)
        .map(|i| Sequence {
            id: format!("seq_{i}"),
            piece_id: Some("piece_rnf3_max".to_owned()),
            part_id: Some(i as u32 + 1),
            score_id: "score_0".to_owned(),
            hd_asset_path: format!("audio/hd/rnf3_part_{i}.ogg"),
            fixed: i % 2 == 0,
            independent: false,
            entry_point_samples: 0,
            fade_in_ms: 5,
            fade_out_ms: 100,
            volume_eighth_db: 0,
            no_variant: NoVariantPolicy::HdUnsynced,
            conditions: if i == 0 {
                conditions.clone()
            } else {
                Vec::new()
            },
            correspondence_points: if i == 0 {
                correspondence_points.clone()
            } else {
                Vec::new()
            },
            tempo_variants: tempo_variants.clone(),
        })
        .collect();

    let remaining_entries = MAX_ENTRIES_PER_PACK - 1 - sequences.len();
    let mut all_sequences = sequences;
    for i in 0..remaining_entries {
        all_sequences.push(Sequence {
            id: format!("seq_extra_{i}"),
            piece_id: None,
            part_id: None,
            score_id: format!("score_{}", i % 16),
            hd_asset_path: String::new(),
            fixed: true,
            independent: true,
            entry_point_samples: 0,
            fade_in_ms: 0,
            fade_out_ms: 0,
            volume_eighth_db: 0,
            no_variant: NoVariantPolicy::HdUnsynced,
            conditions: Vec::new(),
            correspondence_points: Vec::new(),
            tempo_variants: Vec::new(),
        });
    }

    // Distribute exactly MAX_NOTES_PER_PACK (1,000,000) across 16 scores:
    // 15 * 65,536 + 16,960 = 1,000,000.
    let mut scores = Vec::with_capacity(16);
    let mut remaining_notes = MAX_NOTES_PER_PACK;
    for score_idx in 0..16usize {
        let count = remaining_notes.min(MAX_NOTES_PER_SCORE);
        remaining_notes -= count;

        let mut notes = Vec::with_capacity(count);
        for n in 0..count {
            notes.push(make_note(
                n as u64,
                ((n % MAX_PARTS_PER_PIECE) + 1) as u32,
                score_idx == 0 && n == 0,
            ));
        }

        let (segments, traversals, loop_region) = if score_idx == 0 {
            let segs: Vec<ScoreSegment> = (0..MAX_SEGMENTS_PER_SCORE)
                .map(|s| ScoreSegment {
                    id: (s as u32) + 1,
                    name: format!("seg_{s}"),
                    start_tick: (s as u64) * 256,
                    end_tick: ((s as u64) + 1) * 256,
                })
                .collect();
            let travs: Vec<ScoreTraversal> = (0..MAX_TRAVERSALS_PER_SCORE)
                .map(|t| ScoreTraversal {
                    id: (t as u32) + 1,
                    segment_ids: vec![1, 2],
                })
                .collect();
            (
                segs,
                travs,
                Some(ScoreLoop {
                    entry_segment_id: 1,
                    loop_start_segment_id: 2,
                    loop_end_segment_id: MAX_SEGMENTS_PER_SCORE as u32,
                }),
            )
        } else {
            (Vec::new(), Vec::new(), None)
        };

        scores.push(Score {
            id: format!("score_{score_idx}"),
            capture_fps_num: 60,
            capture_fps_den: 1,
            notes,
            segments,
            traversals,
            loop_region,
        });
    }

    AudioPack {
        catalog: AudioCatalog {
            format: FormatHeader {
                version_major: AUDIO_PACK_FORMAT_MAJOR,
                version_minor: AUDIO_PACK_FORMAT_MINOR,
                fingerprint_contract: "ayther-fp-v1".to_owned(),
                content_identity: "rnf3-max-fixture".to_owned(),
            },
            lanes: LanesConfig {
                effects: EffectsLaneConfig {
                    max_simultaneous: MAX_EFFECTS_LANE_LIMIT,
                },
            },
            piece: vec![piece],
            sequence: all_sequences,
            soundfont: Vec::new(),
            ext: crate::audio_pack::types::CatalogExtensions::default(),
        },
        scores,
    }
}

/// A pack with one main-music piece, its Sequence and its score made of
/// `notes` (one segment, no loop). Spec 015 AL-0.04: session-level tests
/// build the score from what the detector heard.
pub fn build_single_piece_pack(content_identity: &str, notes: Vec<ScoreNote>) -> AudioPack {
    let end = notes.iter().map(|n| n.end_tick).max().unwrap_or(1).max(1);
    let piece = Piece {
        id: "piece_single".to_owned(),
        lane: LaneKind::MainMusic,
        score_id: "score_single".to_owned(),
        parts: vec![Part {
            id: 1,
            name: "all".to_owned(),
            fixed: true,
            independent: false,
        }],
        priority: 10,
        crossfade_ms: 50,
        no_variant: NoVariantPolicy::HdUnsynced,
        alternatives: Vec::new(),
    };
    let sequence = Sequence {
        id: "seq_single".to_owned(),
        piece_id: Some("piece_single".to_owned()),
        part_id: Some(1),
        score_id: "score_single".to_owned(),
        hd_asset_path: "audio/hd/single.ogg".to_owned(),
        fixed: true,
        independent: false,
        entry_point_samples: 0,
        fade_in_ms: 5,
        fade_out_ms: 100,
        volume_eighth_db: 0,
        no_variant: NoVariantPolicy::HdUnsynced,
        conditions: Vec::new(),
        correspondence_points: Vec::new(),
        tempo_variants: Vec::new(),
    };
    AudioPack {
        catalog: AudioCatalog {
            format: FormatHeader {
                version_major: AUDIO_PACK_FORMAT_MAJOR,
                version_minor: AUDIO_PACK_FORMAT_MINOR,
                fingerprint_contract: "ayther-fp-v1".to_owned(),
                content_identity: content_identity.to_owned(),
            },
            lanes: LanesConfig {
                effects: EffectsLaneConfig {
                    max_simultaneous: MAX_EFFECTS_LANE_LIMIT,
                },
            },
            piece: vec![piece],
            sequence: vec![sequence],
            soundfont: Vec::new(),
            ext: crate::audio_pack::types::CatalogExtensions::default(),
        },
        scores: vec![Score {
            id: "score_single".to_owned(),
            capture_fps_num: 60,
            capture_fps_den: 1,
            notes,
            segments: vec![ScoreSegment {
                id: 1,
                name: "all".to_owned(),
                start_tick: 0,
                end_tick: end,
            }],
            traversals: Vec::new(),
            loop_region: None,
        }],
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::audio_pack::writer::{read_audio_pack, write_audio_pack};

    #[test]
    fn rnf3_max_pack_serializes_and_parses_within_limits() {
        let pack = build_rnf3_max_pack();
        assert_eq!(
            pack.catalog.piece.len() + pack.catalog.sequence.len(),
            MAX_ENTRIES_PER_PACK
        );
        let total_notes: usize = pack.scores.iter().map(|s| s.notes.len()).sum();
        assert_eq!(total_notes, MAX_NOTES_PER_PACK);
        assert_eq!(pack.scores[0].notes.len(), MAX_NOTES_PER_SCORE);
        assert_eq!(pack.scores[0].segments.len(), MAX_SEGMENTS_PER_SCORE);
        assert_eq!(pack.scores[0].traversals.len(), MAX_TRAVERSALS_PER_SCORE);

        let serialized = write_audio_pack(&pack).expect("RNF-3 max pack must serialize");
        let parsed = read_audio_pack(&serialized.catalog_toml, &serialized.scores_bin)
            .expect("RNF-3 max pack must parse back");
        assert_eq!(parsed.scores.len(), pack.scores.len());
        assert_eq!(parsed.scores[0].notes.len(), MAX_NOTES_PER_SCORE);
    }
}
